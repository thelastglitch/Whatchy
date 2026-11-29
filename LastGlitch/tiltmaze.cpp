// Tilt Maze: roll a marble to the goal by tilting the watch.
//
// 10 levels; each one is a bigger maze (5x5 up to 12x12) with more pits.
// Falling into a pit sends the marble back to the start while the clock runs.
// Each level's best time is saved.
//
// Controls:
//   tilt the watch                 roll the marble
//   MENU (bottom-left)             start level / set the current tilt as "level"
//   BACK (top-left)                hold 1 s to pause (press on the intro)
//   all four together              quit to the main menu
//
// Accelerometer axes: X runs along the screen's vertical, Y along its
// horizontal (from the Watchy library; signs confirmed on a V3, see below).
// Library reference: BMA423's +X to the bottom edge, +Y to the left edge,
// +Z out of the back. This follows from BMA423::getDirection()
// (y > 0 => RIGHT_EDGE down, x < 0 => BOTTOM_EDGE down, z > 0 => DISP_DOWN)
// and the axis remap in Watchy::_bmaConfig() (device x = -Y, y = -X, z = -Z,
// i.e. x right, y towards 12 o'clock, z out of the screen).
#include "games.h"
#include "hw.h"
#include "screen.h"
#include "accel.h"
#include <Preferences.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

namespace tiltmaze {

static const uint8_t LEVELS = 10;
static const uint8_t MAX_N = 12;
static const uint8_t MAX_PITS = 24;
static const int16_t BAR_H = 17;

// physics (pixels, seconds, milli-g)
static const float GAIN = 0.45f;       // px/s^2 per mg of tilt
static const int16_t DEADZONE = 25;    // mg
static const float DRAG = 1.5f;        // 1/s
static const float MAX_V = 130;        // px/s
static const float BOUNCE = 0.35f;
static const float WALL_HALF = 1.5f;   // walls are 3 px thick

// haptic tick on wall hits: stronger hit = longer pulse
static const float HAPTIC_MIN_V = 18;      // px/s into the wall; softer hits are silent
static const uint8_t HAPTIC_MIN_MS = 8, HAPTIC_MAX_MS = 28;
static const uint32_t HAPTIC_GAP_MS = 70;  // no ticks closer together than this

static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t IDLE_SLEEP_MS = 600000;

enum Phase : uint8_t { INTRO, PLAY, DONE, ALL_DONE };
enum : uint8_t { WN = 1, WE = 2, WS = 4, WW = 8 };

struct State {
  uint8_t level;               // 1..LEVELS
  uint8_t n;                   // maze is n x n cells
  uint8_t walls[MAX_N * MAX_N];
  uint8_t pitCount, pits[MAX_PITS];
  float bx, by, vx, vy;
  int16_t neutralX, neutralY;  // tilt that counts as "level" (screen axes, mg)
  uint32_t elapsed;            // ms on the clock for this level
  uint16_t falls;
  uint8_t phase;
  uint8_t cleared;             // highest level cleared this run
  uint32_t lastTime;
  bool newBest, over;
};
RTC_DATA_ATTR static State s;

// geometry (derived from s.n)
static int16_t cs, ox, oy;
static float ballR;

static void geometry() {
  cs = (DISPLAY_HEIGHT - BAR_H - 1) / s.n;
  ox = (DISPLAY_WIDTH - s.n * cs) / 2;
  oy = BAR_H + 1 + (DISPLAY_HEIGHT - BAR_H - 1 - s.n * cs) / 2;
  ballR = max(3.0f, cs * 0.26f);
}

// ------------------------------------------------------------ persistence

static uint32_t bestTime(uint8_t level) {
  char key[8];
  snprintf(key, sizeof(key), "tm%u", level);
  Preferences p;
  p.begin("glitch", true);
  uint32_t v = p.getUInt(key, 0);
  p.end();
  return v;
}

static void saveBestTime(uint8_t level, uint32_t ms) {
  char key[8];
  snprintf(key, sizeof(key), "tm%u", level);
  Preferences p;
  p.begin("glitch", false);
  p.putUInt(key, ms);
  p.end();
}

static uint8_t unlockedLevel() {
  Preferences p;
  p.begin("glitch", true);
  uint8_t v = p.getUChar("tm_unl", 1);
  p.end();
  return v < 1 ? 1 : (v > LEVELS ? LEVELS : v);
}

static void saveUnlocked(uint8_t level) {
  if (level <= unlockedLevel()) return;
  Preferences p;
  p.begin("glitch", false);
  p.putUChar("tm_unl", level);
  p.end();
}

// ----------------------------------------------------------- maze design

static uint32_t rng;
static uint32_t rnd(uint32_t n) {
  rng = rng * 1664525u + 1013904223u;
  return (rng >> 8) % n;
}

static inline uint8_t &cell(uint8_t x, uint8_t y) { return s.walls[y * s.n + x]; }

// Each level has a fixed design (fixed seed), so best times are comparable.
static void buildLevel(uint8_t level) {
  s.level = level;
  s.n = min<uint8_t>(MAX_N, 4 + level);
  uint8_t n = s.n;
  rng = 0x5EED0000u + level * 7919u;
  memset(s.walls, WN | WE | WS | WW, sizeof(s.walls));

  // depth-first "recursive backtracker" maze
  static uint8_t stack[MAX_N * MAX_N];
  static bool seen[MAX_N * MAX_N];
  memset(seen, 0, sizeof(seen));
  uint16_t sp = 0;
  stack[sp++] = 0;
  seen[0] = true;
  static const int8_t DX[4] = {0, 1, 0, -1}, DY[4] = {-1, 0, 1, 0};
  static const uint8_t BIT[4] = {WN, WE, WS, WW}, OPP[4] = {WS, WW, WN, WE};
  while (sp) {
    uint8_t c = stack[sp - 1], x = c % n, y = c / n;
    uint8_t opts[4], k = 0;
    for (uint8_t d = 0; d < 4; d++) {
      int8_t nx = x + DX[d], ny = y + DY[d];
      if (nx >= 0 && ny >= 0 && nx < n && ny < n && !seen[ny * n + nx]) opts[k++] = d;
    }
    if (!k) { sp--; continue; }
    uint8_t d = opts[rnd(k)];
    uint8_t nx = x + DX[d], ny = y + DY[d];
    cell(x, y) &= ~BIT[d];
    cell(nx, ny) &= ~OPP[d];
    seen[ny * n + nx] = true;
    stack[sp++] = ny * n + nx;
  }

  // solution path (BFS from start to goal)
  static uint8_t parent[MAX_N * MAX_N];
  static bool onPath[MAX_N * MAX_N];
  memset(parent, 0xFF, sizeof(parent));
  memset(onPath, 0, sizeof(onPath));
  uint8_t q[MAX_N * MAX_N];
  uint16_t qh = 0, qt = 0;
  q[qt++] = 0;
  parent[0] = 0;
  while (qh < qt) {
    uint8_t c = q[qh++], x = c % n, y = c / n;
    for (uint8_t d = 0; d < 4; d++) {
      if (cell(x, y) & BIT[d]) continue;
      uint8_t nc = (y + DY[d]) * n + (x + DX[d]);
      if (parent[nc] != 0xFF) continue;
      parent[nc] = c;
      q[qt++] = nc;
    }
  }
  uint8_t goal = n * n - 1;
  for (uint8_t c = goal;; c = parent[c]) { onPath[c] = true; if (c == 0) break; }

  // Pits go in cells off the solution path, preferring side branches that
  // open right onto it (easy to roll into by accident).
  uint8_t near[MAX_N * MAX_N], far[MAX_N * MAX_N], nn = 0, nf = 0;
  for (uint8_t c = 1; c < goal; c++) {
    if (onPath[c]) continue;
    uint8_t x = c % n, y = c / n;
    bool adj = false;
    for (uint8_t d = 0; d < 4; d++)
      if (!(cell(x, y) & BIT[d]) && onPath[(y + DY[d]) * n + (x + DX[d])]) adj = true;
    if (adj) near[nn++] = c; else far[nf++] = c;
  }
  uint8_t want = min<uint8_t>(MAX_PITS, 1 + level * 2);
  s.pitCount = 0;
  while (s.pitCount < want && (nn || nf)) {
    uint8_t *list = nn ? near : far;
    uint8_t &cnt = nn ? nn : nf;
    uint8_t i = rnd(cnt);
    s.pits[s.pitCount++] = list[i];
    list[i] = list[--cnt];
  }
}

static void resetBall() {
  s.bx = ox + cs / 2.0f;
  s.by = oy + cs / 2.0f;
  s.vx = s.vy = 0;
}

static void startLevel(uint8_t level) {
  buildLevel(level);
  geometry();
  resetBall();
  s.elapsed = 0;
  s.falls = 0;
  s.phase = INTRO;
}

// --------------------------------------------------------------- input

// Tilt in screen axes (mg): +x = right edge down, +y = bottom edge down.
static bool readTilt(int16_t &tx, int16_t &ty) { return accel::readTilt(tx, ty); }

static void captureNeutral() { accel::averageTilt(s.neutralX, s.neutralY); }

// ----------------------------------------------------------------- drawing

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

static void fmtTime(char *buf, size_t n, uint32_t ms) {
  snprintf(buf, n, "%lu:%02lu.%lu", (unsigned long)(ms / 60000), (unsigned long)(ms / 1000 % 60),
           (unsigned long)(ms / 100 % 10));
}

static void drawPit(int16_t cx, int16_t cy, int16_t r) {
  for (int16_t y = -r; y <= r; y++)
    for (int16_t x = -r; x <= r; x++)
      if (x * x + y * y <= r * r && ((cx + x + cy + y) & 1) == 0)
        display.drawPixel(cx + x, cy + y, GxEPD_BLACK);
  display.drawCircle(cx, cy, r, GxEPD_BLACK);
  display.fillCircle(cx, cy, r / 2, GxEPD_BLACK);  // darker centre: depth
}

static void drawMaze() {
  uint8_t n = s.n;
  for (uint8_t y = 0; y < n; y++)
    for (uint8_t x = 0; x < n; x++) {
      int16_t px = ox + x * cs, py = oy + y * cs;
      uint8_t w = cell(x, y);
      if (w & WN) display.fillRect(px - 1, py - 1, cs + 3, 3, GxEPD_BLACK);
      if (w & WW) display.fillRect(px - 1, py - 1, 3, cs + 3, GxEPD_BLACK);
      if (x == n - 1 && (w & WE)) display.fillRect(px + cs - 1, py - 1, 3, cs + 3, GxEPD_BLACK);
      if (y == n - 1 && (w & WS)) display.fillRect(px - 1, py + cs - 1, cs + 3, 3, GxEPD_BLACK);
    }
  int16_t pr = cs * 0.30f;
  for (uint8_t i = 0; i < s.pitCount; i++) {
    uint8_t c = s.pits[i];
    drawPit(ox + (c % n) * cs + cs / 2, oy + (c / n) * cs + cs / 2, pr);
  }
  // goal: target with a flag
  int16_t gx = ox + (n - 1) * cs + cs / 2, gy = oy + (n - 1) * cs + cs / 2;
  display.drawCircle(gx, gy, pr, GxEPD_BLACK);
  display.drawCircle(gx, gy, pr - 1, GxEPD_BLACK);
  display.fillCircle(gx, gy, max<int16_t>(2, pr / 3), GxEPD_BLACK);
  display.drawFastVLine(gx + pr / 2, gy - pr - 3, pr + 3, GxEPD_BLACK);
  display.fillTriangle(gx + pr / 2, gy - pr - 3, gx + pr / 2, gy - pr + 2, gx + pr / 2 + 6, gy - pr, GxEPD_BLACK);
}

static int16_t trailX[2], trailY[2];
static uint8_t trailN = 0;

static void drawBall() {
  for (uint8_t i = 0; i < trailN; i++) {
    int16_t r = i == 0 ? (int16_t)(ballR * 0.7f) : (int16_t)(ballR * 0.4f);
    for (int16_t a = 0; a < 360; a += 45) {
      float rad = a * 0.0174533f;
      display.drawPixel(trailX[i] + (int16_t)(r * cosf(rad)), trailY[i] + (int16_t)(r * sinf(rad)), GxEPD_BLACK);
    }
  }
  int16_t x = (int16_t)s.bx, y = (int16_t)s.by, r = (int16_t)ballR;
  display.fillCircle(x, y, r, GxEPD_BLACK);
  int16_t h = max<int16_t>(1, r / 3);
  display.fillRect(x - r / 2, y - r / 2, h + 1, h + 1, GxEPD_WHITE);  // shine
}

static void drawBar() {
  display.fillRect(0, 0, DISPLAY_WIDTH, BAR_H, GxEPD_BLACK);
  char b[16];
  snprintf(b, sizeof(b), "LV%u", s.level);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_WHITE);
  display.setCursor(3, 13);
  display.print(b);
  if (s.falls) {
    snprintf(b, sizeof(b), "pits %u", s.falls);
    smallText(62, 5, b, GxEPD_WHITE);
  }
  fmtTime(b, sizeof(b), s.elapsed);
  screen::rightAligned(b, DISPLAY_WIDTH - 3, 13, &FreeMonoBold9pt7b, GxEPD_WHITE);
}

// Box in the middle of the maze with up to 4 lines of text.
static void overlay(const char *title, const char *l1, const char *l2, const char *l3) {
  display.fillRoundRect(14, 56, 172, 104, 6, GxEPD_WHITE);
  display.drawRoundRect(14, 56, 172, 104, 6, GxEPD_BLACK);
  display.drawRoundRect(16, 58, 168, 100, 5, GxEPD_BLACK);
  screen::centered(title, 84, &FreeMonoBold9pt7b);
  display.drawFastHLine(30, 92, 140, GxEPD_BLACK);
  if (l1) screen::centered(l1, 110, &FreeMonoBold9pt7b);
  const char *ls[2] = {l2, l3};
  for (uint8_t i = 0; i < 2; i++)
    if (ls[i]) smallText((DISPLAY_WIDTH - (int16_t)strlen(ls[i]) * 6) / 2, 128 + i * 12, ls[i]);
}

static void render(bool /*full*/ = false, bool withBall = true) {
  display.fillScreen(GxEPD_WHITE);
  drawBar();
  drawMaze();
  if (withBall) drawBall();
}

static void rememberTrail() {
  trailX[1] = trailX[0]; trailY[1] = trailY[0];
  trailX[0] = (int16_t)s.bx; trailY[0] = (int16_t)s.by;
  if (trailN < 2) trailN++;
}

// ----------------------------------------------------------------- physics

enum Event : uint8_t { EV_NONE, EV_PIT, EV_GOAL };
static uint32_t physLast, lastRead;
static int16_t tiltX, tiltY;
static Event pendingEvent = EV_NONE;
static uint32_t lastActive;
static float impactV = 0;          // strongest wall hit in the current step
static uint32_t lastTick = 0;
// The screen lags the physics by one refresh, so a hit's tick is queued and
// played only once the frame showing that hit is on the panel.
static uint16_t queuedTickMs = 0;
// The panel changes visibly partway through a ~300 ms partial refresh; the
// tick for the frame being shown fires this long after the refresh starts.
static const uint32_t HAPTIC_SYNC_MS = 120;
static uint16_t frameTickMs = 0;   // tick waiting for the current refresh
static uint32_t frameShownAt = 0;

static void fireFrameTick() {
  if (!frameTickMs) return;
  uint32_t now = millis();
  if (now - lastTick >= HAPTIC_GAP_MS) {
    hw::pulse(frameTickMs);
    lastTick = now;
  }
  frameTickMs = 0;
}
static int16_t activeTiltX, activeTiltY;

static void collideWalls() {
  uint8_t n = s.n;
  int cx = (int)((s.bx - ox) / cs), cy = (int)((s.by - oy) / cs);
  cx = constrain(cx, 0, n - 1);
  cy = constrain(cy, 0, n - 1);
  uint8_t w = cell(cx, cy);
  float left = ox + cx * cs, top = oy + cy * cs;
  float right = left + cs, bottom = top + cs;
  float r = ballR + WALL_HALF;
  if ((w & WW) && s.bx - r < left) { s.bx = left + r; if (s.vx < 0) { impactV = max(impactV, -s.vx); s.vx = -s.vx * BOUNCE; } }
  if ((w & WE) && s.bx + r > right) { s.bx = right - r; if (s.vx > 0) { impactV = max(impactV, s.vx); s.vx = -s.vx * BOUNCE; } }
  if ((w & WN) && s.by - r < top) { s.by = top + r; if (s.vy < 0) { impactV = max(impactV, -s.vy); s.vy = -s.vy * BOUNCE; } }
  if ((w & WS) && s.by + r > bottom) { s.by = bottom - r; if (s.vy > 0) { impactV = max(impactV, s.vy); s.vy = -s.vy * BOUNCE; } }

  // wall ends at the cell corners act as round posts
  for (uint8_t k = 0; k < 4; k++) {
    float px = (k & 1) ? right : left, py = (k & 2) ? bottom : top;
    float dx = s.bx - px, dy = s.by - py;
    float d2 = dx * dx + dy * dy;
    if (d2 >= r * r || d2 < 0.0001f) continue;
    float d = sqrtf(d2), nx = dx / d, ny = dy / d;
    s.bx = px + nx * r;
    s.by = py + ny * r;
    float vn = s.vx * nx + s.vy * ny;
    if (vn < 0) { impactV = max(impactV, -vn); s.vx -= (1 + BOUNCE) * vn * nx; s.vy -= (1 + BOUNCE) * vn * ny; }
  }
}

static Event checkCells() {
  uint8_t n = s.n;
  float pr = cs * 0.30f;
  for (uint8_t i = 0; i < s.pitCount; i++) {
    uint8_t c = s.pits[i];
    float dx = s.bx - (ox + (c % n) * cs + cs / 2.0f), dy = s.by - (oy + (c / n) * cs + cs / 2.0f);
    if (dx * dx + dy * dy < pr * pr * 0.55f) return EV_PIT;
  }
  float gx = ox + (n - 1) * cs + cs / 2.0f, gy = oy + (n - 1) * cs + cs / 2.0f;
  float dx = s.bx - gx, dy = s.by - gy;
  if (dx * dx + dy * dy < pr * pr) return EV_GOAL;
  return EV_NONE;
}

// Advance the marble to "now". Also runs every ~10 ms while the e-paper
// refreshes, so the ball keeps rolling smoothly between frames.
static void hapticTick(uint32_t) {
  if (impactV >= HAPTIC_MIN_V) {
    float k = (impactV - HAPTIC_MIN_V) / (MAX_V - HAPTIC_MIN_V);
    if (k > 1) k = 1;
    uint16_t ms = HAPTIC_MIN_MS + (uint16_t)(k * (HAPTIC_MAX_MS - HAPTIC_MIN_MS));
    if (ms > queuedTickMs) queuedTickMs = ms;
  }
  impactV = 0;
}

// Draw the current state and push it to the panel; once it is visible, play
// the tick for any wall hit that this frame shows.
static void showFrame(bool full) {
  uint16_t tick = queuedTickMs;  // hits up to this snapshot
  queuedTickMs = 0;
  render(full);
  frameTickMs = tick;            // fired from stepPhysics() during the refresh
  frameShownAt = millis();
  screen::show(full);
  fireFrameTick();               // in case the refresh finished sooner
}

static void stepPhysics() {
  hw::pulseService();
  if (frameTickMs && millis() - frameShownAt >= HAPTIC_SYNC_MS) fireFrameTick();
  uint32_t now = millis();
  if (now - lastRead >= 20) {
    lastRead = now;
    int16_t x, y;
    if (readTilt(x, y)) {
      tiltX = x - s.neutralX;
      tiltY = y - s.neutralY;
      if (abs(tiltX - activeTiltX) > 80 || abs(tiltY - activeTiltY) > 80) {
        activeTiltX = tiltX; activeTiltY = tiltY; lastActive = now;
      }
    }
  }
  float dt = (now - physLast) / 1000.0f;
  physLast = now;
  if (dt > 0.5f) dt = 0.5f;
  if (s.phase != PLAY || pendingEvent != EV_NONE) return;
  s.elapsed += (uint32_t)(dt * 1000);

  float ax = abs(tiltX) > DEADZONE ? tiltX * GAIN : 0;
  float ay = abs(tiltY) > DEADZONE ? tiltY * GAIN : 0;
  const float STEP = 0.003f;
  while (dt > 0) {
    float h = dt < STEP ? dt : STEP;
    dt -= h;
    s.vx += (ax - DRAG * s.vx) * h;
    s.vy += (ay - DRAG * s.vy) * h;
    float sp = sqrtf(s.vx * s.vx + s.vy * s.vy);
    if (sp > MAX_V) { s.vx *= MAX_V / sp; s.vy *= MAX_V / sp; }
    s.bx += s.vx * h;
    s.by += s.vy * h;
    collideWalls();
    Event e = checkCells();
    if (e != EV_NONE) { pendingEvent = e; impactV = 0; return; }
  }
  hapticTick(now);
}

// --------------------------------------------------------------------- API

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  startLevel(mode == 1 ? unlockedLevel() : 1);
}

uint32_t score() { return s.cleared; }

bool status(char *buf, size_t n) {
  if (s.over) return false;
  char t[12];
  fmtTime(t, sizeof(t), s.elapsed);
  snprintf(buf, n, "LEVEL %u  %s", s.level, t);
  return true;
}

static PlayResult leave(PlayResult r) {
  displayBusySampler = nullptr;
  hw::motorOff();
  accel::end();
  return r;
}

// Wait for a button on an intro/result screen. Returns the press, 0 on idle.
static uint8_t waitKey() {
  for (;;) {
    uint8_t ev = input::wait(IDLE_SLEEP_MS);
    if (!ev) return 0;
    if (input::quit()) return BTN_ALL;
    return ev;
  }
}

PlayResult play() {
  geometry();
  bool full = playEntryFull;
  if (!accel::begin()) {
    render(full);
    overlay("NO SENSOR", "Accelerometer", "not responding.", "Press a button.");
    screen::show(full);
    input::wait(IDLE_SLEEP_MS);
    return leave(PLAY_QUIT);
  }

  for (;;) {
    char a[24], b[24], c[24];
    if (s.phase == INTRO) {
      render(full);
      full = false;
      snprintf(a, sizeof(a), "LEVEL %u", s.level);
      uint32_t best = bestTime(s.level);
      if (best) { char t[12]; fmtTime(t, sizeof(t), best); snprintf(b, sizeof(b), "BEST %s", t); }
      else snprintf(b, sizeof(b), "%ux%u, %u pits", s.n, s.n, s.pitCount);
      overlay(a, b, "MENU: start", "hold BACK: pause");
      screen::show(false);
      uint8_t ev = waitKey();
      if (!ev) return leave(PLAY_SLEEP);
      if (ev == BTN_ALL) return leave(PLAY_QUIT);
      if (ev & BTN_BACK) return leave(PLAY_PAUSED);
      if (ev & BTN_MENU) {
        captureNeutral();
        resetBall();
        s.elapsed = 0;
        s.falls = 0;
        s.phase = PLAY;
        trailN = 0;
      }
      continue;
    }

    if (s.phase == DONE || s.phase == ALL_DONE) {
      render(false);
      char t[12];
      fmtTime(t, sizeof(t), s.lastTime);
      snprintf(b, sizeof(b), "TIME %s", t);
      if (s.newBest) snprintf(c, sizeof(c), "NEW BEST TIME!");
      else { char bt[12]; fmtTime(bt, sizeof(bt), bestTime(s.level)); snprintf(c, sizeof(c), "best %s", bt); }
      if (s.phase == ALL_DONE) {
        overlay("ALL CLEAR!", b, c, "press a button");
      } else {
        snprintf(a, sizeof(a), "LEVEL %u CLEAR", s.level);
        overlay(a, b, c, "MENU: next   BACK: end");
      }
      screen::show(false);
      uint8_t ev = waitKey();
      if (!ev) return leave(PLAY_SLEEP);
      if (ev == BTN_ALL) return leave(PLAY_QUIT);
      if (s.phase == ALL_DONE || (ev & BTN_BACK)) { s.over = true; return leave(PLAY_OVER); }
      if (ev & BTN_MENU) startLevel(s.level + 1);
      continue;
    }

    // ---- rolling ----
    physLast = lastRead = millis();
    lastActive = millis();
    activeTiltX = tiltX = 0;
    activeTiltY = tiltY = 0;
    pendingEvent = EV_NONE;
    queuedTickMs = 0;
    uint32_t backStart = 0;
    displayBusySampler = stepPhysics;
    showFrame(full);
    full = false;
    rememberTrail();

    for (;;) {
      stepPhysics();
      uint8_t btn = input::poll();
      uint32_t now = millis();
      if (btn) lastActive = now;
      if (input::quit()) return leave(PLAY_QUIT);
      if (btn == BTN_BACK) {
        if (!backStart) backStart = now;
        else if (now - backStart >= PAUSE_HOLD_MS) return leave(PLAY_PAUSED);
      } else backStart = 0;
      if (btn == BTN_MENU) { captureNeutral(); lastRead = 0; }
      if (now - lastActive > IDLE_SLEEP_MS) return leave(PLAY_SLEEP);

      if (pendingEvent == EV_PIT) {
        hw::motorOff();
        queuedTickMs = frameTickMs = 0;
        hw::buzz(80);
        s.falls++;
        resetBall();
        trailN = 0;
        pendingEvent = EV_NONE;
      } else if (pendingEvent == EV_GOAL) {
        pendingEvent = EV_NONE;
        displayBusySampler = nullptr;
        hw::motorOff();
        hw::buzz(60);
        s.lastTime = s.elapsed;
        uint32_t best = bestTime(s.level);
        s.newBest = !best || s.elapsed < best;
        if (s.newBest) saveBestTime(s.level, s.elapsed);
        if (s.level > s.cleared) s.cleared = s.level;
        if (s.level < LEVELS) saveUnlocked(s.level + 1);
        s.phase = s.level >= LEVELS ? ALL_DONE : DONE;
        break;
      }
      showFrame(false);
      rememberTrail();
    }
  }
}

}  // namespace tiltmaze
