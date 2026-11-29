// Gem Roll: tilt the watch to roll a heavy steel ball around an open field,
// collect every diamond, and avoid the pits and the edge of the screen.
//
// - The ball is heavy: it takes a moment to get going and keeps rolling.
// - Touching the hazard border or dropping into a pit costs a life (3 per
//   game); the ball restarts in the middle, collected diamonds stay collected.
// - Each level adds diamonds and pits (pits also get a little bigger).
// - Score: 10 x level per diamond, plus a speed bonus when a level is cleared.
//
// Controls:
//   tilt the watch       roll the ball
//   MENU (bottom-left)   start the level / set the current tilt as "level"
//   BACK (top-left)      hold 1 s to pause (press on the intro)
//   all four together    quit to the main menu
#include "games.h"
#include "hw.h"
#include "screen.h"
#include "accel.h"
#include <Fonts/FreeMonoBold9pt7b.h>

namespace gemroll {

static const int16_t BAR_H = 17;
// Playfield; touching its edge is fatal. The hazard band is drawn outside it.
static const int16_t FX0 = 4, FY0 = BAR_H + 4, FX1 = DISPLAY_WIDTH - 5, FY1 = DISPLAY_HEIGHT - 5;
static const int16_t START_X = DISPLAY_WIDTH / 2, START_Y = (FY0 + FY1) / 2;

static const uint8_t MAX_GEMS = 12, MAX_PITS = 18;
static const uint8_t LIVES = 3;

// heavy ball: weak acceleration, little drag (keeps its momentum)
static const float BALL_R = 6.5f;
static const float GAIN = 0.26f;       // px/s^2 per mg of tilt
static const int16_t DEADZONE = 20;    // mg
static const float DRAG = 0.55f;       // 1/s
static const float MAX_V = 115;        // px/s

static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t IDLE_SLEEP_MS = 600000;
static const uint32_t HAPTIC_SYNC_MS = 120;  // gem tick: this long into the refresh
static const uint16_t GEM_TICK_MS = 20;      // short buzz when a diamond is collected

enum Phase : uint8_t { INTRO, PLAY, CLEAR };

struct Item { int16_t x, y; };

struct State {
  uint8_t level, lives;
  uint8_t gemCount, pitCount;
  Item gems[MAX_GEMS], pits[MAX_PITS];
  uint16_t gemTaken;          // bit per gem
  int16_t pitR;
  float bx, by, vx, vy;
  int16_t neutralX, neutralY;
  uint32_t elapsed;           // ms on this level
  uint32_t score, bonus;
  uint8_t phase;
  bool over;
};
RTC_DATA_ATTR static State s;

// ----------------------------------------------------------------- levels

static uint32_t rng;
static int16_t rndRange(int16_t lo, int16_t hi) {
  rng = rng * 1664525u + 1013904223u;
  return lo + (int16_t)((rng >> 8) % (uint32_t)(hi - lo + 1));
}

static int32_t dist2(int16_t ax, int16_t ay, int16_t bx, int16_t by) {
  int32_t dx = ax - bx, dy = ay - by;
  return dx * dx + dy * dy;
}

// Fixed design per level (fixed seed). Pits are spaced so the ball can always
// pass between them, and never sit on top of a diamond or the start.
static void buildLevel(uint8_t level) {
  s.level = level;
  rng = 0xD1A40000u + level * 7919u;
  s.pitR = 9 + min<uint8_t>(level, 4) / 2;          // 9..11 px
  uint8_t wantGems = min<uint8_t>(MAX_GEMS, 3 + level);
  uint8_t wantPits = min<uint8_t>(MAX_PITS, 2 + level * 2);
  const int16_t gap = 2 * (int16_t)BALL_R + 4;      // clear lane between hazards

  // pits first, evenly spread
  s.pitCount = 0;
  for (uint16_t tries = 0; tries < 3000 && s.pitCount < wantPits; tries++) {
    int16_t x = rndRange(FX0 + s.pitR + gap, FX1 - s.pitR - gap);
    int16_t y = rndRange(FY0 + s.pitR + gap, FY1 - s.pitR - gap);
    if (dist2(x, y, START_X, START_Y) < (int32_t)(s.pitR + 28) * (s.pitR + 28)) continue;
    int16_t dp = 2 * s.pitR + gap;
    bool ok = true;
    for (uint8_t i = 0; i < s.pitCount && ok; i++)
      if (dist2(x, y, s.pits[i].x, s.pits[i].y) < (int32_t)dp * dp) ok = false;
    if (ok) s.pits[s.pitCount++] = {x, y};
  }

  // diamonds in the open spaces, safely collectable (away from pit edges)
  s.gemCount = 0;
  int16_t dg = s.pitR + 12;
  for (uint16_t tries = 0; tries < 3000 && s.gemCount < wantGems; tries++) {
    int16_t x = rndRange(FX0 + 16, FX1 - 16), y = rndRange(FY0 + 16, FY1 - 16);
    if (dist2(x, y, START_X, START_Y) < 30 * 30) continue;
    bool ok = true;
    for (uint8_t i = 0; i < s.pitCount && ok; i++)
      if (dist2(x, y, s.pits[i].x, s.pits[i].y) < (int32_t)dg * dg) ok = false;
    for (uint8_t i = 0; i < s.gemCount && ok; i++)
      if (dist2(x, y, s.gems[i].x, s.gems[i].y) < 22 * 22) ok = false;
    if (ok) s.gems[s.gemCount++] = {x, y};
  }
  s.gemTaken = 0;
}

static void resetBall() {
  s.bx = START_X;
  s.by = START_Y;
  s.vx = s.vy = 0;
}

static void startLevel(uint8_t level) {
  buildLevel(level);
  resetBall();
  s.elapsed = 0;
  s.bonus = 0;
  s.phase = INTRO;
}

static uint8_t gemsLeft() {
  uint8_t n = 0;
  for (uint8_t i = 0; i < s.gemCount; i++) if (!(s.gemTaken & (1 << i))) n++;
  return n;
}

// ---------------------------------------------------------------- drawing

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

static void drawGem(int16_t x, int16_t y, int16_t r, uint16_t c) {
  // cut-diamond silhouette: table on top, point at the bottom, facet lines
  int16_t top = y - r * 2 / 3, mid = y - r / 4, bot = y + r;
  display.drawLine(x - r / 2, top, x + r / 2, top, c);
  display.drawLine(x - r / 2, top, x - r, mid, c);
  display.drawLine(x + r / 2, top, x + r, mid, c);
  display.drawLine(x - r, mid, x + r, mid, c);
  display.drawLine(x - r, mid, x, bot, c);
  display.drawLine(x + r, mid, x, bot, c);
  display.drawLine(x - r / 4, top, x - r / 3, mid, c);
  display.drawLine(x + r / 4, top, x + r / 3, mid, c);
  display.drawLine(x - r / 3, mid, x, bot, c);
  display.drawLine(x + r / 3, mid, x, bot, c);
}

static void drawPit(int16_t cx, int16_t cy, int16_t r) {
  for (int16_t y = -r; y <= r; y++)
    for (int16_t x = -r; x <= r; x++)
      if (x * x + y * y <= r * r && ((cx + x + cy + y) & 1) == 0)
        display.drawPixel(cx + x, cy + y, GxEPD_BLACK);
  display.drawCircle(cx, cy, r, GxEPD_BLACK);
  display.fillCircle(cx, cy, r / 2, GxEPD_BLACK);
}

// Warning-stripe band around the field (the deadly edge).
static void drawHazard() {
  for (int16_t x = 0; x < DISPLAY_WIDTH; x++) {
    for (int16_t t = 0; t < 3; t++) {
      if (((x + t) / 3) & 1) {
        display.drawPixel(x, BAR_H + 1 + t, GxEPD_BLACK);
        display.drawPixel(x, DISPLAY_HEIGHT - 1 - t, GxEPD_BLACK);
      }
    }
  }
  for (int16_t y = BAR_H + 1; y < DISPLAY_HEIGHT; y++) {
    for (int16_t t = 0; t < 3; t++) {
      if (((y + t) / 3) & 1) {
        display.drawPixel(t, y, GxEPD_BLACK);
        display.drawPixel(DISPLAY_WIDTH - 1 - t, y, GxEPD_BLACK);
      }
    }
  }
}

static int16_t trailX[2], trailY[2];
static uint8_t trailN = 0;

static void drawBall() {
  for (uint8_t i = 0; i < trailN; i++) {
    int16_t r = i == 0 ? 4 : 2;
    for (int16_t a = 0; a < 360; a += 45) {
      float rad = a * 0.0174533f;
      display.drawPixel(trailX[i] + (int16_t)(r * cosf(rad)), trailY[i] + (int16_t)(r * sinf(rad)), GxEPD_BLACK);
    }
  }
  // heavy steel ball: solid with a bright highlight and a rim shadow
  int16_t x = (int16_t)s.bx, y = (int16_t)s.by, r = (int16_t)BALL_R;
  display.fillCircle(x, y, r, GxEPD_BLACK);
  display.fillCircle(x - 2, y - 2, 2, GxEPD_WHITE);
  display.drawPixel(x + 2, y + 3, GxEPD_WHITE);
}

static void drawBar() {
  display.fillRect(0, 0, DISPLAY_WIDTH, BAR_H, GxEPD_BLACK);
  char b[16];
  snprintf(b, sizeof(b), "LV%u", s.level);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_WHITE);
  display.setCursor(3, 13);
  display.print(b);
  drawGem(62, 8, 6, GxEPD_WHITE);
  snprintf(b, sizeof(b), "%u/%u", s.gemCount - gemsLeft(), s.gemCount);
  display.setCursor(72, 13);
  display.print(b);
  for (uint8_t i = 0; i < s.lives; i++) {
    int16_t cx = DISPLAY_WIDTH - 9 - i * 13;
    display.fillCircle(cx, 8, 4, GxEPD_WHITE);
    display.drawPixel(cx - 1, 7, GxEPD_BLACK);
  }
}

static void render() {
  display.fillScreen(GxEPD_WHITE);
  drawBar();
  drawHazard();
  for (uint8_t i = 0; i < s.pitCount; i++) drawPit(s.pits[i].x, s.pits[i].y, s.pitR);
  for (uint8_t i = 0; i < s.gemCount; i++)
    if (!(s.gemTaken & (1 << i))) drawGem(s.gems[i].x, s.gems[i].y, 7, GxEPD_BLACK);
  drawBall();
}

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

static void rememberTrail() {
  trailX[1] = trailX[0]; trailY[1] = trailY[0];
  trailX[0] = (int16_t)s.bx; trailY[0] = (int16_t)s.by;
  if (trailN < 2) trailN++;
}

// ----------------------------------------------------------------- physics

enum Event : uint8_t { EV_NONE, EV_PIT, EV_EDGE, EV_CLEAR };
static uint32_t physLast, lastRead, lastActive;
static int16_t tiltX, tiltY, activeTiltX, activeTiltY;
static Event pendingEvent = EV_NONE;
static uint16_t queuedTick = 0, frameTick = 0;   // gem pickup ticks, synced to the frame
static uint32_t frameShownAt = 0;

static void fireFrameTick() {
  if (frameTick) hw::pulse(frameTick);
  frameTick = 0;
}

static void stepPhysics() {
  hw::pulseService();
  if (frameTick && millis() - frameShownAt >= HAPTIC_SYNC_MS) fireFrameTick();
  uint32_t now = millis();
  if (now - lastRead >= 20) {
    lastRead = now;
    int16_t x, y;
    if (accel::readTilt(x, y)) {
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
  const float fall = s.pitR * 0.75f;
  while (dt > 0) {
    float h = dt < STEP ? dt : STEP;
    dt -= h;
    s.vx += (ax - DRAG * s.vx) * h;
    s.vy += (ay - DRAG * s.vy) * h;
    float sp = sqrtf(s.vx * s.vx + s.vy * s.vy);
    if (sp > MAX_V) { s.vx *= MAX_V / sp; s.vy *= MAX_V / sp; }
    s.bx += s.vx * h;
    s.by += s.vy * h;

    if (s.bx - BALL_R <= FX0 || s.bx + BALL_R >= FX1 || s.by - BALL_R <= FY0 || s.by + BALL_R >= FY1) {
      pendingEvent = EV_EDGE;
      return;
    }
    for (uint8_t i = 0; i < s.pitCount; i++) {
      float dx = s.bx - s.pits[i].x, dy = s.by - s.pits[i].y;
      if (dx * dx + dy * dy < fall * fall) { pendingEvent = EV_PIT; return; }
    }
    const float grab = BALL_R + 6;
    for (uint8_t i = 0; i < s.gemCount; i++) {
      if (s.gemTaken & (1 << i)) continue;
      float dx = s.bx - s.gems[i].x, dy = s.by - s.gems[i].y;
      if (dx * dx + dy * dy < grab * grab) {
        s.gemTaken |= 1 << i;
        s.score += 10 * s.level;
        queuedTick = GEM_TICK_MS;
        if (!gemsLeft()) { pendingEvent = EV_CLEAR; return; }
      }
    }
  }
}

static void showFrame(bool full) {
  uint16_t tick = queuedTick;
  queuedTick = 0;
  render();
  frameTick = tick;
  frameShownAt = millis();
  screen::show(full);
  fireFrameTick();
}

// --------------------------------------------------------------------- API

void newGame(uint8_t) {
  memset(&s, 0, sizeof(s));
  s.lives = LIVES;
  startLevel(1);
}

uint32_t score() { return s.score; }

bool status(char *buf, size_t n) {
  if (s.over) return false;
  snprintf(buf, n, "LEVEL %u  SCORE %lu", s.level, (unsigned long)s.score);
  return true;
}

static PlayResult leave(PlayResult r) {
  displayBusySampler = nullptr;
  hw::motorOff();
  accel::end();
  return r;
}

static uint8_t waitKey() {
  uint8_t ev = input::wait(IDLE_SLEEP_MS);
  if (!ev) return 0;
  if (input::quit()) return BTN_ALL;
  return ev;
}

static void fmtTime(char *buf, size_t n, uint32_t ms) {
  snprintf(buf, n, "%lu:%02lu", (unsigned long)(ms / 60000), (unsigned long)(ms / 1000 % 60));
}

PlayResult play() {
  bool full = playEntryFull;
  if (!accel::begin()) {
    render();
    overlay("NO SENSOR", "Accelerometer", "not responding.", "Press a button.");
    screen::show(full);
    input::wait(IDLE_SLEEP_MS);
    return leave(PLAY_QUIT);
  }

  for (;;) {
    char a[24], b[24], c[24];
    if (s.phase == INTRO) {
      render();
      snprintf(a, sizeof(a), "LEVEL %u", s.level);
      snprintf(b, sizeof(b), "%u gems  %u pits", s.gemCount, s.pitCount);
      overlay(a, b, "MENU: start", "hold BACK: pause");
      screen::show(full);
      full = false;
      uint8_t ev = waitKey();
      if (!ev) return leave(PLAY_SLEEP);
      if (ev == BTN_ALL) return leave(PLAY_QUIT);
      if (ev & BTN_BACK) return leave(PLAY_PAUSED);
      if (ev & BTN_MENU) {
        accel::averageTilt(s.neutralX, s.neutralY);
        resetBall();
        s.phase = PLAY;
        trailN = 0;
      }
      continue;
    }

    if (s.phase == CLEAR) {
      render();
      char t[10];
      fmtTime(t, sizeof(t), s.elapsed);
      snprintf(a, sizeof(a), "LEVEL %u CLEAR", s.level);
      snprintf(b, sizeof(b), "BONUS %lu", (unsigned long)s.bonus);
      snprintf(c, sizeof(c), "time %s  score %lu", t, (unsigned long)s.score);
      overlay(a, b, c, "MENU: next level");
      screen::show(false);
      uint8_t ev = waitKey();
      if (!ev) return leave(PLAY_SLEEP);
      if (ev == BTN_ALL) return leave(PLAY_QUIT);
      if (ev & BTN_BACK) return leave(PLAY_PAUSED);
      if (ev & BTN_MENU) startLevel(s.level + 1);
      continue;
    }

    // ---- rolling ----
    physLast = lastRead = lastActive = millis();
    activeTiltX = tiltX = 0;
    activeTiltY = tiltY = 0;
    pendingEvent = EV_NONE;
    queuedTick = frameTick = 0;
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
      if (btn == BTN_MENU) { accel::averageTilt(s.neutralX, s.neutralY); lastRead = 0; }
      if (now - lastActive > IDLE_SLEEP_MS) return leave(PLAY_SLEEP);

      if (pendingEvent == EV_PIT || pendingEvent == EV_EDGE) {
        displayBusySampler = nullptr;
        hw::motorOff();
        hw::buzz(90);
        render();  // show where it went wrong
        overlay(pendingEvent == EV_PIT ? "IN THE PIT!" : "HIT THE EDGE!",
                s.lives > 1 ? "-1 life" : "no lives left", nullptr, nullptr);
        screen::show(false);
        hw::sleepMs(900);
        if (--s.lives == 0) { s.over = true; return leave(PLAY_OVER); }
        resetBall();
        trailN = 0;
        pendingEvent = EV_NONE;
        queuedTick = frameTick = 0;
        physLast = millis();
        displayBusySampler = stepPhysics;
        showFrame(false);
        rememberTrail();
        continue;
      }
      if (pendingEvent == EV_CLEAR) {
        displayBusySampler = nullptr;
        pendingEvent = EV_NONE;
        hw::motorOff();
        hw::buzz(60);
        uint32_t secs = s.elapsed / 1000;
        s.bonus = (secs < 90 ? 90 - secs : 0) * s.level;
        s.score += s.bonus;
        s.phase = CLEAR;
        break;
      }
      showFrame(false);
      rememberTrail();
    }
  }
}

}  // namespace gemroll
