// Rooftops: an artillery duel over a city skyline.
//
// Two robots stand on rooftops and take turns throwing a bolt at each other.
// Set the throw's angle and power, mind the wind, and let go. A bolt that hits
// a building knocks a hole in it; a bolt that hits a robot wins the round
// (hitting yourself gives the round away). First to 3 rounds wins.
// Each round has a new skyline and new wind.
//
// Controls while aiming:
//   UP / DOWN (right side)  change the value (hold to change it faster)
//   BACK (top-left)         switch between ANGLE and POWER
//   MENU (bottom-left)      throw
//   top two held            quit
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>

namespace rooftops {

static const int16_t W = DISPLAY_WIDTH, H = DISPLAY_HEIGHT;
static const int16_t BAR_H = 18;                     // status bar at the top
static const uint8_t WIN_ROUNDS = 3;
static const uint8_t MAX_HOLES = 24, MAX_BLDG = 12;
static const int8_t HOLE_R = 7;
static const int16_t BOT_W = 10, BOT_H = 15;          // robot size above its roof
static const float G = 60.0f;                         // px/s^2 downwards
static const float V_PER_POWER = 2.0f;                // px/s for each power point
static const float WIND_K = 3.0f;                     // px/s^2 for each wind point
static const float DT = 0.01f;
static const uint32_t IDLE_SLEEP_MS = 600000;

enum Phase : uint8_t { INTRO, AIM, ROUND_END, FINAL };

struct State {
  uint8_t players;            // 1 = against the watch, 2 = two players
  uint8_t turn;               // whose throw (0 = left robot, 1 = right robot)
  uint8_t starter;            // who threw first this round
  uint8_t wins[2];
  uint8_t angle[2], power[2]; // remembered per player
  uint8_t field;              // 0 = angle, 1 = power
  int8_t wind;                // -10..10, positive blows right
  uint8_t phase;
  uint8_t lastWinner;
  bool selfHit;
  bool over;
  uint8_t cpuMiss;            // how far off the watch still aims (shrinks each throw)
  uint32_t seed;              // window pattern of this skyline
  uint8_t nb;                 // buildings
  uint8_t bx[MAX_BLDG + 1];   // building left edges (+ the right end)
  uint8_t top[W];             // roof height (y) for each column
  uint8_t nh;
  uint8_t hx[MAX_HOLES], hy[MAX_HOLES];
  uint8_t rx[2], ry[2];       // robots: centre x, feet y
};
RTC_DATA_ATTR static State s;

static uint32_t rng() { return esp_random(); }
static int32_t rnd(int32_t lo, int32_t hi) { return lo + (int32_t)(rng() % (uint32_t)(hi - lo + 1)); }

// ------------------------------------------------------------------ world

static void newRound() {
  // skyline: buildings of random width and height across the screen
  s.nb = 0;
  int16_t x = 0;
  while (x < W && s.nb < MAX_BLDG) {
    int16_t w = rnd(18, 32);
    if (W - (x + w) < 16 || s.nb == MAX_BLDG - 1) w = W - x;  // no sliver at the end
    int16_t y = rnd(80, 172);
    s.bx[s.nb++] = x;
    for (int16_t i = x; i < x + w && i < W; i++) s.top[i] = y;
    x += w;
  }
  s.bx[s.nb] = W - 1;
  // robots on the second building from each side (a little lower than the
  // tallest ones so a straight shot is rarely free)
  for (uint8_t p = 0; p < 2; p++) {
    uint8_t b = p == 0 ? 1 : s.nb - 2;
    int16_t cx = (s.bx[b] + s.bx[b + 1]) / 2;
    s.rx[p] = cx;
    s.ry[p] = s.top[cx];
  }
  s.nh = 0;
  s.wind = (int8_t)rnd(-10, 10);
  s.seed = rng();
  s.cpuMiss = 22;
  s.selfHit = false;
}

static bool inHole(int16_t x, int16_t y) {
  for (uint8_t i = 0; i < s.nh; i++) {
    int16_t dx = x - s.hx[i], dy = y - s.hy[i];
    if (dx * dx + dy * dy <= HOLE_R * HOLE_R) return true;
  }
  return false;
}

static bool solid(int16_t x, int16_t y) {
  if (x < 0 || x >= W || y < 0 || y >= H) return false;
  return y >= s.top[x] && !inHole(x, y);
}

static int8_t robotAt(int16_t x, int16_t y) {
  for (uint8_t p = 0; p < 2; p++)
    if (abs(x - s.rx[p]) <= BOT_W / 2 + 1 && y <= s.ry[p] && y >= s.ry[p] - BOT_H - 1) return p;
  return -1;
}

static void addHole(int16_t x, int16_t y) {
  if (s.nh >= MAX_HOLES) {  // forget the oldest
    memmove(s.hx, s.hx + 1, MAX_HOLES - 1);
    memmove(s.hy, s.hy + 1, MAX_HOLES - 1);
    s.nh--;
  }
  s.hx[s.nh] = constrain(x, 0, 255);
  s.hy[s.nh] = constrain(y, 0, 255);
  s.nh++;
}

// Where a throw goes. Fills up to maxPts path points (one every few steps) and
// returns: 0/1 = that robot was hit, 2 = hit a building at (*ex, *ey),
// 3 = left the screen or hit the ground.
struct Path { int16_t x[160], y[160]; uint8_t n; };

static uint8_t fly(uint8_t who, uint8_t angle, uint8_t power, int8_t wind, int16_t *ex, int16_t *ey,
                   Path *path) {
  float a = angle * (float)M_PI / 180.0f, v = power * V_PER_POWER;
  float dir = who == 0 ? 1.0f : -1.0f;
  float x = s.rx[who] + dir * 6, y = s.ry[who] - BOT_H;
  float vx = v * cosf(a) * dir, vy = -v * sinf(a);
  if (path) path->n = 0;
  for (uint16_t step = 0; step < 2000; step++) {
    vx += wind * WIND_K * DT;
    vy += G * DT;
    x += vx * DT;
    y += vy * DT;
    int16_t ix = (int16_t)lroundf(x), iy = (int16_t)lroundf(y);
    if (path && step % 6 == 0 && path->n < 160) { path->x[path->n] = ix; path->y[path->n] = iy; path->n++; }
    if (ix < -2 || ix > W + 1 || iy >= H) { *ex = ix; *ey = iy; return 3; }
    if (iy < BAR_H) continue;  // above the screen: still flying
    int8_t r = robotAt(ix, iy);
    if (r >= 0 && !(r == who && step < 40)) { *ex = ix; *ey = iy; return r; }  // not while leaving the hand
    if (solid(ix, iy)) { *ex = ix; *ey = iy; return 2; }
  }
  *ex = (int16_t)x; *ey = (int16_t)y;
  return 3;
}

// The watch's throw: the best of a grid of throws for this wind, then made
// worse by cpuMiss (which shrinks each turn, so it closes in).
static void cpuAim() {
  uint8_t me = 1, them = 0;
  int32_t best = INT32_MAX;
  uint8_t ba = 45, bp = 50;
  for (uint8_t a = 20; a <= 80; a += 4) {
    for (uint8_t p = 20; p <= 100; p += 2) {
      int16_t ex, ey;
      uint8_t r = fly(me, a, p, s.wind, &ex, &ey, nullptr);
      int32_t d;
      if (r == them) d = 0;
      else if (r == me) d = 100000;
      else d = abs(ex - s.rx[them]) * 4 + abs(ey - s.ry[them]);
      if (d < best) { best = d; ba = a; bp = p; }
    }
  }
  int16_t err = s.cpuMiss;
  int16_t p = bp + rnd(-err, err) / 2, a = ba + rnd(-err, err) / 3;
  s.angle[me] = constrain(a, 5, 85);
  s.power[me] = constrain(p, 5, 100);
  s.cpuMiss = s.cpuMiss > 4 ? s.cpuMiss * 2 / 3 : 3;
}

// ------------------------------------------------------------------ drawing

static void drawRobot(uint8_t p) {
  int16_t x = s.rx[p] - BOT_W / 2, y = s.ry[p];  // y = feet
  // legs, body, head with a visor, antenna
  display.fillRect(x + 2, y - 3, 2, 3, GxEPD_BLACK);
  display.fillRect(x + 6, y - 3, 2, 3, GxEPD_BLACK);
  display.fillRect(x, y - 9, BOT_W, 6, GxEPD_BLACK);
  display.drawPixel(x + (p == 0 ? 7 : 2), y - 7, GxEPD_WHITE);  // a light on the chest
  display.drawRect(x + 1, y - 14, 8, 5, GxEPD_BLACK);
  display.drawFastHLine(x + (p == 0 ? 4 : 2), y - 12, 4, GxEPD_BLACK);  // visor looks at the other one
  display.drawFastVLine(x + 5, y - 17, 3, GxEPD_BLACK);
  display.drawPixel(x + 5, y - 18, GxEPD_BLACK);
  // arm raised on the throwing side
  int16_t ax = p == 0 ? x + BOT_W : x - 2;
  display.fillRect(ax, y - 12, 2, 4, GxEPD_BLACK);
}

static void drawCity() {
  display.fillScreen(GxEPD_WHITE);
  for (uint8_t b = 0; b < s.nb; b++) {
    int16_t x0 = s.bx[b], x1 = b + 1 < s.nb ? s.bx[b + 1] - 1 : W - 1, y0 = s.top[x0];
    display.fillRect(x0, y0, x1 - x0 + 1, H - y0, GxEPD_BLACK);
    // windows, some lit (white)
    for (int16_t wy = y0 + 4; wy < H - 4; wy += 7)
      for (int16_t wx = x0 + 3; wx + 2 < x1 - 1; wx += 5) {
        uint32_t h = (uint32_t)(wx * 73856093u) ^ (uint32_t)(wy * 19349663u) ^ s.seed;
        h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
        if (h % 3) display.fillRect(wx, wy, 2, 3, GxEPD_WHITE);
      }
    display.drawFastVLine(x1, y0, H - y0, GxEPD_WHITE);  // a gap between buildings
  }
  for (uint8_t i = 0; i < s.nh; i++) display.fillCircle(s.hx[i], s.hy[i], HOLE_R, GxEPD_WHITE);
  for (uint8_t p = 0; p < 2; p++) drawRobot(p);
}

static const char *name(uint8_t p) {
  if (s.players == 1) return p == 0 ? "YOU" : "CPU";
  return p == 0 ? "P1" : "P2";
}

// Text in the game's font (FreeMonoBold 9 pt: 11 px a character); y = baseline.
static const int16_t CW = 11;
static void text(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

// Bar: score on the outside (the thrower's side shown in a white box),
// wind in the middle.
static void drawBar() {
  display.fillRect(0, 0, W, BAR_H, GxEPD_BLACK);
  char b[24];
  for (uint8_t p = 0; p < 2; p++) {
    if (p == 0) snprintf(b, sizeof(b), "%s %u", name(0), s.wins[0]);
    else snprintf(b, sizeof(b), "%u %s", s.wins[1], name(1));
    int16_t w = (int16_t)strlen(b) * CW, x = p == 0 ? 3 : W - 3 - w;
    bool up = s.phase == AIM && s.turn == p;
    if (up) display.fillRect(x - 2, 1, w + 4, BAR_H - 2, GxEPD_WHITE);
    text(x, 14, b, up ? GxEPD_BLACK : GxEPD_WHITE);
  }
  // wind: an arrow as long as the wind is strong, and its strength
  int16_t cx = W / 2, len = abs(s.wind) * 2 + 4;
  if (s.wind == 0) text(cx - 2 * CW, 14, "CALM", GxEPD_WHITE);
  else {
    snprintf(b, sizeof(b), "%d", abs(s.wind));
    int16_t tw = (int16_t)strlen(b) * CW, total = tw + 3 + len;
    int16_t left = cx - total / 2;
    int16_t d = s.wind > 0 ? 1 : -1;
    int16_t ax0, tx;
    if (d > 0) { tx = left; ax0 = left + tw + 3; }   // "7 --->"
    else { ax0 = left; tx = left + len + 3; }        // "<--- 7"
    text(tx, 14, b, GxEPD_WHITE);
    int16_t tip = d > 0 ? ax0 + len : ax0;
    display.fillRect(ax0, 8, len, 3, GxEPD_WHITE);
    display.fillTriangle(tip + d * 2, 9, tip - d * 4, 3, tip - d * 4, 15, GxEPD_WHITE);
  }
}

// Angle / power readout near the robot whose turn it is, and an aim line.
// The value being changed is shown inverted.
static void drawAim(bool editing) {
  uint8_t p = s.turn;
  int16_t dir = p == 0 ? 1 : -1;
  float a = s.angle[p] * (float)M_PI / 180.0f;
  int16_t hx = s.rx[p] + dir * 6, hy = s.ry[p] - BOT_H;
  int16_t len = 10 + s.power[p] / 4;
  for (int16_t i = 4; i < len; i += 3)
    display.fillRect(hx + (int16_t)(dir * i * cosf(a)) - 1, hy - (int16_t)(i * sinf(a)) - 1, 2, 2, GxEPD_BLACK);
  char l[2][12];
  snprintf(l[0], sizeof(l[0]), "ANG %3u", s.angle[p]);
  snprintf(l[1], sizeof(l[1]), "POW %3u", s.power[p]);
  const int16_t RH = 17;
  int16_t bw = 7 * CW + 8, bh = 2 * RH + 4, bx = p == 0 ? 2 : W - 2 - bw, by = BAR_H + 2;
  display.fillRect(bx, by, bw, bh, GxEPD_WHITE);
  display.drawRect(bx, by, bw, bh, GxEPD_BLACK);
  for (uint8_t i = 0; i < 2; i++) {
    int16_t ry = by + 2 + i * RH;
    bool sel = editing && s.field == i;
    if (sel) display.fillRect(bx + 2, ry, bw - 4, RH, GxEPD_BLACK);
    text(bx + 4, ry + 13, l[i], sel ? GxEPD_WHITE : GxEPD_BLACK);
  }
}

// A box over the middle: a title and up to 4 lines (16 characters each).
static void banner(const char *title, const char *l1, const char *l2, const char *l3,
                   const char *l4 = nullptr) {
  int16_t y0 = 36, h = 132;
  display.fillRect(6, y0, W - 12, h, GxEPD_WHITE);
  display.drawRect(6, y0, W - 12, h, GxEPD_BLACK);
  display.drawRect(8, y0 + 2, W - 16, h - 4, GxEPD_BLACK);
  display.fillRect(8, y0 + 2, W - 16, 24, GxEPD_BLACK);
  screen::centered(title, y0 + 19, &FreeMonoBold9pt7b, GxEPD_WHITE);
  const char *ls[4] = {l1, l2, l3, l4};
  for (uint8_t i = 0; i < 4; i++)
    if (ls[i]) screen::centered(ls[i], y0 + 50 + i * 22, &FreeMonoBold9pt7b);
}

static void render(bool editing) {
  drawCity();
  drawBar();
  if (s.phase == AIM) drawAim(editing);
}

// ------------------------------------------------------------------ the throw

static void boltAt(int16_t x, int16_t y) {  // visible over sky and buildings
  display.fillRect(x - 2, y - 2, 5, 5, GxEPD_WHITE);
  display.fillRect(x - 1, y - 1, 3, 3, GxEPD_BLACK);
}

static void blast(int16_t x, int16_t y, int16_t r) {
  for (int16_t i = 2; i <= r; i += 3) {
    display.drawCircle(x, y, i, (i / 3) & 1 ? GxEPD_WHITE : GxEPD_BLACK);
  }
}

// Animate the current player's throw; returns the fly() result.
static uint8_t throwBolt() {
  static Path path;
  int16_t ex, ey;
  uint8_t who = s.turn;
  uint8_t r = fly(who, s.angle[who], s.power[who], s.wind, &ex, &ey, &path);
  display.epd2.fastPartial = true;
  struct FastOff { ~FastOff() { display.epd2.fastPartial = false; } } fastOff;
  // about 10 frames whatever the flight time; the trail stays as dots
  uint8_t frames = 10, n = path.n;
  for (uint8_t f = 1; f <= frames && n; f++) {
    uint8_t upto = (uint16_t)n * f / frames;
    render(false);
    for (uint8_t i = 0; i + 1 < upto; i++)
      if (path.y[i] >= BAR_H) display.drawPixel(path.x[i], path.y[i], GxEPD_BLACK);
    if (upto) {
      int16_t bx = path.x[upto - 1], by = path.y[upto - 1];
      if (by >= BAR_H) boltAt(bx, by);
      else if (bx >= 0 && bx < W) display.fillTriangle(bx, BAR_H + 1, bx - 3, BAR_H + 5, bx + 3, BAR_H + 5, GxEPD_BLACK);  // off the top
    }
    screen::show(false);
  }
  if (r == 2) {
    addHole(ex, ey);
    render(false);
    blast(ex, ey, HOLE_R + 2);
    screen::show(false);
    hw::buzz(40);
    hw::sleepMs(250);
  } else if (r <= 1) {
    render(false);
    for (uint8_t k = 0; k < 3; k++) {
      blast(s.rx[r], s.ry[r] - BOT_H / 2, 14 + k * 6);
      screen::show(false);
    }
    hw::buzz(250);
  }
  return r;
}

// ------------------------------------------------------------------ API

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  s.players = mode == 1 ? 2 : 1;
  for (uint8_t p = 0; p < 2; p++) { s.angle[p] = 45; s.power[p] = 50; }
  s.starter = 0;
  s.turn = 0;
  newRound();
  s.phase = INTRO;
}

uint32_t score() { return s.wins[0]; }

bool status(char *buf, size_t n) {
  snprintf(buf, n, "%s %u - %u %s", name(0), s.wins[0], s.wins[1], name(1));
  return true;
}

static uint8_t waitKey() {
  uint8_t ev = input::wait(IDLE_SLEEP_MS);
  if (!ev) return 0;
  if (input::quit()) return BTN_ALL;
  return ev;
}

// UP/DOWN change the selected value; holding repeats in bigger steps.
static bool adjust(uint8_t btn) {  // false: the quit gesture was made
  uint8_t p = s.turn;
  int8_t d = btn == BTN_UP ? 1 : -1;
  auto bump = [&](int8_t by) {
    if (s.field == 0) s.angle[p] = constrain((int16_t)s.angle[p] + by, 0, 90);
    else s.power[p] = constrain((int16_t)s.power[p] + by, 1, 100);
  };
  bump(d);
  render(true);
  screen::show(false);
  display.epd2.fastPartial = true;
  while (input::poll() & btn) {
    if (input::heldFor(btn) < 450) { delay(20); continue; }
    if (input::quit()) { display.epd2.fastPartial = false; return false; }
    bump(d * 3);
    render(true);
    screen::show(false);
  }
  display.epd2.fastPartial = false;
  return true;
}

PlayResult play() {
  bool full = playEntryFull;
  for (;;) {
    char a[28], b[28];
    if (s.phase != AIM) {
      render(false);
      if (s.phase == INTRO) {
        banner("ROOFTOPS", "HIT THE ROBOT", "UP/DOWN: change", "BACK: ANG/POW", "MENU: throw");
      } else if (s.phase == ROUND_END) {
        uint8_t w = s.lastWinner;
        snprintf(a, sizeof(a), s.selfHit ? "%s HIT ITSELF" : "%s SCORES!", name(s.selfHit ? 1 - w : w));
        snprintf(b, sizeof(b), "%s %u - %u %s", name(0), s.wins[0], s.wins[1], name(1));
        banner("DIRECT HIT", a, b, "MENU: next");
      } else {
        uint8_t w = s.wins[0] > s.wins[1] ? 0 : 1;
        snprintf(a, sizeof(a), "%s %u - %u %s", name(0), s.wins[0], s.wins[1], name(1));
        const char *t = s.players == 1 ? (w == 0 ? "YOU WIN!" : "CPU WINS") : (w == 0 ? "P1 WINS!" : "P2 WINS!");
        banner(t, a, nullptr, "press a button");
      }
      screen::show(full);
      full = false;
      uint8_t ev = waitKey();
      if (!ev) return PLAY_SLEEP;
      if (ev == BTN_ALL) return PLAY_QUIT;
      if (s.phase == FINAL) { s.over = true; return PLAY_OVER; }
      if (!(ev & BTN_MENU)) continue;
      if (s.phase == ROUND_END) {
        newRound();
        s.starter = 1 - s.starter;  // take turns opening the round
        s.turn = s.starter;
      }
      s.phase = AIM;
      s.field = 0;
      continue;
    }

    // AIM: the watch plays the right robot in 1-player mode
    bool cpu = s.players == 1 && s.turn == 1;
    if (cpu) {
      render(false);
      display.fillRect(W - 6 - 11 * CW, BAR_H + 2, 11 * CW + 6, 20, GxEPD_WHITE);
      text(W - 3 - 11 * CW, BAR_H + 16, "THINKING...");
      screen::show(full);
      full = false;
      cpuAim();
      render(false);
      screen::show(false);
      hw::sleepMs(900);
    } else {
      render(true);
      screen::show(full);
      full = false;
      uint8_t ev = waitKey();
      if (!ev) return PLAY_SLEEP;
      if (ev == BTN_ALL) return PLAY_QUIT;
      if (ev & BTN_BACK) { s.field ^= 1; continue; }
      if (ev & (BTN_UP | BTN_DOWN)) {
        if (!adjust(ev & BTN_UP ? BTN_UP : BTN_DOWN)) return PLAY_QUIT;
        continue;
      }
      if (!(ev & BTN_MENU)) continue;
    }

    uint8_t r = throwBolt();
    if (r <= 1) {
      uint8_t scorer = r == s.turn ? 1 - s.turn : s.turn;
      s.selfHit = r == s.turn;
      s.lastWinner = scorer;
      s.wins[scorer]++;
      s.phase = s.wins[scorer] >= WIN_ROUNDS ? FINAL : ROUND_END;
      if (s.phase == FINAL) {  // show the hit first
        render(false);
        snprintf(a, sizeof(a), "%s %u - %u %s", name(0), s.wins[0], s.wins[1], name(1));
        banner("DIRECT HIT", a, nullptr, nullptr);
        screen::show(false);
        hw::sleepMs(1500);
      }
    } else {
      hw::sleepMs(300);
      s.turn = 1 - s.turn;
    }
  }
}

}  // namespace rooftops
