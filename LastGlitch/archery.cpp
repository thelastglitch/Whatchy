// Archery: aim at a 5-ring target (10/8/6/4/2 points) by tilting the watch.
//
// - The aim is heavy (it drifts with momentum) and sways on its own, like a
//   tired arm holding a bow.
// - Each arrow has a 10 s countdown; when it reaches 0 the arrow is released at
//   wherever the cross is.
// - Wind (shown with direction and strength) pushes the arrow in flight, so
//   aim upwind to compensate.
// - 6 arrows per player, 10 points max each; wind speed 0.0 - 7.0, any direction.
// - After each shot the aim point is shown next to the hole, so you can see
//   how far the wind (and the last wobble) carried the arrow.
// - 1 PLAYER, or 2 PLAYERS taking turns after every arrow (P1 solid holes,
//   P2 ring holes).
//
// Controls:
//   tilt the watch       move the aim
//   MENU (bottom-left)   start / next arrow / set the current tilt as "level"
//   BACK (top-left)      hold 1 s to pause
//   all four together    quit to the main menu
#include "games.h"
#include "hw.h"
#include "screen.h"
#include "accel.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

namespace archery {

static const int16_t BAR_H = 17;
static const int16_t CX = DISPLAY_WIDTH / 2, CY = BAR_H + 1 + (DISPLAY_HEIGHT - BAR_H - 1) / 2;
static const int16_t TARGET_R = 84;
static const uint8_t ARROWS = 6;          // per player
static const uint8_t MAX_SHOTS = ARROWS * 2;
static const uint8_t RINGS = 5;          // scoring 10 / 8 / 6 / 4 / 2 from the centre

// heavy aim
static const float GAIN = 0.32f;        // px/s^2 per mg of tilt
static const int16_t DEADZONE = 15;
static const float DRAG = 2.0f;         // 1/s
static const float MAX_V = 120;         // px/s
// hand sway: a random push that changes smoothly (Ornstein-Uhlenbeck noise)
static const float SWAY_PULL = 1.6f;    // how quickly the push decays
static const float SWAY_FORCE = 8;      // strength of the random push

static const uint32_t COUNTDOWN_MS = 10000;
static const uint32_t RESULT_DELAY_MS = 1500;  // look at the hit before the score box
static const float WIND_PX = 6.0f;      // arrow drift in px per unit of wind
static const uint8_t MAX_WIND_TENTHS = 70;  // wind speed range 0.0 - 7.0
static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t IDLE_SLEEP_MS = 600000;

enum Phase : uint8_t { INTRO, AIM, RESULT, FINAL };

struct State {
  uint8_t players;            // 1 or 2
  uint8_t arrow;              // shots taken so far (both players together)
  uint8_t scores[MAX_SHOTS];
  int16_t hx[MAX_SHOTS], hy[MAX_SHOTS];
  int16_t aimX, aimY;         // where the last shot was aimed
  uint32_t totals[2];
  uint8_t windTenths;         // wind speed x10 (e.g. 21 = 2.1)
  uint16_t windDeg;           // direction the wind blows TOWARD, 0..359 (0 = right, 90 = down)
  float ax, ay, vx, vy;       // aim position/velocity
  float nx, ny;               // sway push
  int16_t neutralX, neutralY;
  uint32_t left;              // countdown ms
  uint32_t total;             // player 1's total (the 1-player score)
  uint8_t phase;
  bool over;
};
RTC_DATA_ATTR static State s;

static float frand() { return (esp_random() & 0xFFFF) / 65535.0f; }

static uint8_t shotsTotal() { return ARROWS * s.players; }
static uint8_t shooter() { return s.arrow % s.players; }               // who aims next
static uint8_t lastShooter() { return (s.arrow - 1) % s.players; }     // who just shot
static uint8_t arrowNo() { return min<uint8_t>(s.arrow / s.players + 1, ARROWS); }

static void newArrow() {
  s.windTenths = esp_random() % (MAX_WIND_TENTHS + 1);  // 0.0 .. 7.0
  s.windDeg = esp_random() % 360;
  float a = frand() * 6.2832f, r = 25 + frand() * 30;  // start off-centre
  s.ax = CX + r * cosf(a);
  s.ay = CY + r * sinf(a);
  s.vx = s.vy = s.nx = s.ny = 0;
  s.left = COUNTDOWN_MS;
}

static uint8_t ringScore(float x, float y) {
  float d = sqrtf((x - CX) * (x - CX) + (y - CY) * (y - CY));
  if (d >= TARGET_R) return 0;
  return 10 - 2 * (uint8_t)(d / (TARGET_R / (float)RINGS));  // 10, 8, 6, 4, 2
}

// ---------------------------------------------------------------- drawing

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

// Ring bands (outside -> in): white, dark grey, mid grey, light grey, white.
// No solid black, so the cross and arrow holes stay easy to see.
static bool bandPixel(uint8_t band, int16_t x, int16_t y) {
  switch (band) {
    case 1: return !((x & 1) && (y & 1));                 // dark grey 75% (3-4)
    case 2: return ((x + y) & 1) == 0;                    // mid grey 50% (5-6)
    case 3: return ((x & 1) == 0) && ((y & 1) == 0);      // light grey 25% (7-8)
    default: return false;                                // white (1-2, 9-10)
  }
}

// Target centred at (cx, cy) with outer radius R (R < TARGET_R for the
// "far away" frames of the arrow flight).
static void drawTarget(int16_t cx, int16_t cy, int16_t R) {
  const float ringW = R / (float)RINGS;
  int32_t r2[RINGS];                                      // outer radius^2 of each ring
  for (uint8_t k = 0; k < RINGS; k++) { int32_t r = (int32_t)((k + 1) * ringW); r2[k] = r * r; }
  for (int16_t y = max<int16_t>(BAR_H + 1, cy - R); y <= min<int16_t>(DISPLAY_HEIGHT - 1, cy + R); y++) {
    for (int16_t x = max<int16_t>(0, cx - R); x <= min<int16_t>(DISPLAY_WIDTH - 1, cx + R); x++) {
      int32_t dx = x - cx, dy = y - cy, d2 = dx * dx + dy * dy;
      if (d2 > r2[RINGS - 1]) continue;
      uint8_t ring = 0;                                   // 0 = centre ring
      while (ring < RINGS - 1 && d2 > r2[ring]) ring++;
      uint8_t band = RINGS - 1 - ring;                    // 0 outer .. 4 centre
      if (bandPixel(band, x, y)) display.drawPixel(x, y, GxEPD_BLACK);
    }
  }
  // one line at the edge of each ring
  for (uint8_t k = 1; k <= RINGS; k++) display.drawCircle(cx, cy, (int16_t)(k * ringW), GxEPD_BLACK);
  display.drawCircle(cx, cy, R, GxEPD_BLACK);
  display.drawFastHLine(cx - 2, cy, 5, GxEPD_BLACK);      // centre mark
  display.drawFastVLine(cx, cy - 2, 5, GxEPD_BLACK);
}

static void drawHole(int16_t x, int16_t y, uint8_t player) {
  display.fillCircle(x, y, 5, GxEPD_WHITE);
  if (player == 0) {               // P1: solid hole
    display.fillCircle(x, y, 4, GxEPD_BLACK);
    display.drawPixel(x - 1, y - 1, GxEPD_WHITE);
  } else {                         // P2: ring
    display.drawCircle(x, y, 4, GxEPD_BLACK);
    display.drawCircle(x, y, 3, GxEPD_BLACK);
    display.drawPixel(x, y, GxEPD_BLACK);
  }
}

// Where the last arrow was aimed: a small dashed cross, joined to the hole by
// a dotted line so the drift is easy to see.
static void drawAimMark(int16_t ax, int16_t ay, int16_t hx, int16_t hy) {
  int16_t dx = hx - ax, dy = hy - ay;
  int16_t n = max(abs(dx), abs(dy));
  for (int16_t i = 0; i <= n; i += 3) {
    int16_t x = ax + dx * i / max<int16_t>(n, 1), y = ay + dy * i / max<int16_t>(n, 1);
    display.fillRect(x - 1, y - 1, 3, 3, GxEPD_WHITE);
    display.drawPixel(x, y, GxEPD_BLACK);
  }
  display.fillRect(ax - 8, ay - 1, 17, 3, GxEPD_WHITE);
  display.fillRect(ax - 1, ay - 8, 3, 17, GxEPD_WHITE);
  for (int16_t k = -7; k <= 7; k++) {
    if (abs(k) < 2 || (abs(k) & 1)) continue;
    display.drawPixel(ax + k, ay, GxEPD_BLACK);
    display.drawPixel(ax, ay + k, GxEPD_BLACK);
  }
}

static void drawCross(int16_t x, int16_t y) {
  const int16_t L = 13, G = 3;
  // white halo so the cross shows on any ring colour
  display.fillRect(x - L - 1, y - 1, L - G + 2, 3, GxEPD_WHITE);
  display.fillRect(x + G - 1, y - 1, L - G + 2, 3, GxEPD_WHITE);
  display.fillRect(x - 1, y - L - 1, 3, L - G + 2, GxEPD_WHITE);
  display.fillRect(x - 1, y + G - 1, 3, L - G + 2, GxEPD_WHITE);
  display.drawFastHLine(x - L, y, L - G, GxEPD_BLACK);
  display.drawFastHLine(x + G + 1, y, L - G, GxEPD_BLACK);
  display.drawFastVLine(x, y - L, L - G, GxEPD_BLACK);
  display.drawFastVLine(x, y + G + 1, L - G, GxEPD_BLACK);
  display.drawCircle(x, y, 7, GxEPD_WHITE);
  display.drawCircle(x, y, 6, GxEPD_BLACK);
}

// Wind badge in the bottom-left corner: arrow pointing where it blows + strength.
static void drawWind() {
  const int16_t bx = 2, by = DISPLAY_HEIGHT - 40, bw = 56, bh = 38;
  display.fillRoundRect(bx, by, bw, bh, 5, GxEPD_WHITE);
  display.drawRoundRect(bx, by, bw, bh, 5, GxEPD_BLACK);
  smallText(bx + 16, by + 3, "WIND");
  int16_t cx = bx + 12, cy = by + 24;
  if (s.windTenths == 0) {
    display.drawCircle(cx, cy, 5, GxEPD_BLACK);
  } else {
    float a = s.windDeg * 0.0174533f, c = cosf(a), sn = sinf(a);
    int16_t x0 = cx - (int16_t)(8 * c), y0 = cy - (int16_t)(8 * sn);
    int16_t x1 = cx + (int16_t)(8 * c), y1 = cy + (int16_t)(8 * sn);
    display.drawLine(x0, y0, x1, y1, GxEPD_BLACK);
    display.drawLine(x0 + (sn != 0 ? 1 : 0), y0 + (c != 0 ? 1 : 0), x1 + (sn != 0 ? 1 : 0), y1 + (c != 0 ? 1 : 0), GxEPD_BLACK);
    // arrow head
    float la = a + 2.6f, ra = a - 2.6f;
    display.fillTriangle(x1, y1, x1 + (int16_t)(6 * cosf(la)), y1 + (int16_t)(6 * sinf(la)),
                         x1 + (int16_t)(6 * cosf(ra)), y1 + (int16_t)(6 * sinf(ra)), GxEPD_BLACK);
  }
  char b[6];
  snprintf(b, sizeof(b), "%u.%u", s.windTenths / 10, s.windTenths % 10);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(bx + 23, by + 30);
  display.print(b);
}

static void drawBar() {
  display.fillRect(0, 0, DISPLAY_WIDTH, BAR_H, GxEPD_BLACK);
  char b[20];
  // during the result the bar still describes the arrow just shot
  uint8_t idx = s.phase == AIM || s.phase == INTRO ? s.arrow : s.arrow - 1;
  uint8_t who = idx % s.players, no = min<uint8_t>(idx / s.players + 1, ARROWS);
  if (s.players == 1) snprintf(b, sizeof(b), "ARROW %u/%u", no, ARROWS);
  else snprintf(b, sizeof(b), "P%u %u/%u", who + 1, no, ARROWS);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_WHITE);
  display.setCursor(3, 13);
  display.print(b);
  if (s.players == 1) snprintf(b, sizeof(b), "%lu", (unsigned long)s.totals[0]);
  else snprintf(b, sizeof(b), "%lu-%lu", (unsigned long)s.totals[0], (unsigned long)s.totals[1]);
  screen::rightAligned(b, DISPLAY_WIDTH - 3, 13, &FreeMonoBold9pt7b, GxEPD_WHITE);
}

static void render(bool withCross, int8_t countdown = -1, bool aimMark = false) {
  display.fillScreen(GxEPD_WHITE);
  drawBar();
  drawTarget(CX, CY, TARGET_R);
  if (aimMark && s.arrow) drawAimMark(s.aimX, s.aimY, s.hx[s.arrow - 1], s.hy[s.arrow - 1]);
  for (uint8_t i = 0; i < s.arrow; i++) drawHole(s.hx[i], s.hy[i], i % s.players);
  drawWind();
  if (countdown >= 0) {  // big countdown in the top-right corner
    char b[4];
    snprintf(b, sizeof(b), "%d", countdown);
    display.fillRoundRect(DISPLAY_WIDTH - 46, BAR_H + 3, 44, 32, 5, GxEPD_WHITE);
    display.drawRoundRect(DISPLAY_WIDTH - 46, BAR_H + 3, 44, 32, 5, GxEPD_BLACK);
    display.setFont(&FreeSansBold18pt7b);
    int16_t x1, y1; uint16_t w, h;
    display.getTextBounds(b, 0, 0, &x1, &y1, &w, &h);
    display.setTextColor(GxEPD_BLACK);
    display.setCursor(DISPLAY_WIDTH - 24 - (int16_t)w / 2 - x1, BAR_H + 19 + (int16_t)h / 2);
    display.print(b);
  }
  if (withCross) drawCross((int16_t)s.ax, (int16_t)s.ay);
}

// The arrow seen from behind (nock + four fletching vanes), radius r.
static void drawArrowTail(int16_t x, int16_t y, int16_t r) {
  static const int8_t DX[4] = {1, -1, -1, 1}, DY[4] = {1, 1, -1, -1};
  int16_t t = r > 10 ? 2 : 1;  // vane half-thickness
  for (uint8_t i = 0; i < 4; i++) {  // white outline first
    int16_t ex = x + DX[i] * r * 7 / 10, ey = y + DY[i] * r * 7 / 10;
    for (int16_t o = -t - 1; o <= t + 1; o++) {
      display.drawLine(x + o, y, ex + o, ey, GxEPD_WHITE);
      display.drawLine(x, y + o, ex, ey + o, GxEPD_WHITE);
    }
  }
  for (uint8_t i = 0; i < 4; i++) {
    int16_t ex = x + DX[i] * r * 7 / 10, ey = y + DY[i] * r * 7 / 10;
    for (int16_t o = -t; o <= t; o++) {
      display.drawLine(x + o, y, ex + o, ey, GxEPD_BLACK);
      display.drawLine(x, y + o, ex, ey + o, GxEPD_BLACK);
    }
  }
  int16_t nr = max<int16_t>(2, r / 4);
  display.fillCircle(x, y, nr + 1, GxEPD_WHITE);
  display.fillCircle(x, y, nr, GxEPD_BLACK);
}

// Arrow flight with the camera following the arrow: the arrow stays big in
// the middle of the view while the target rushes in from far away (small)
// until it fills the screen at the moment of impact.
static void animateFlight(float hitX, float hitY) {
  static const float Z[4] = {0.18f, 0.32f, 0.52f, 0.78f};   // target scale per frame
  static const float T[4] = {0.15f, 0.35f, 0.6f, 0.85f};    // progress of the flight
  for (uint8_t f = 0; f < 4; f++) {
    float z = Z[f], t = T[f];
    // where the arrow is drawn: from screen centre to the real hit point
    float px = CX + (hitX - CX) * t, py = CY + (hitY - CY) * t;
    // world -> screen: the hit point stays under the arrow
    int16_t tx = (int16_t)(px + (CX - hitX) * z), ty = (int16_t)(py + (CY - hitY) * z);
    display.fillScreen(GxEPD_WHITE);
    drawBar();
    drawTarget(tx, ty, (int16_t)(TARGET_R * z));
    for (uint8_t i = 0; i < s.arrow; i++) {
      int16_t hx = (int16_t)(px + (s.hx[i] - hitX) * z), hy = (int16_t)(py + (s.hy[i] - hitY) * z);
      display.fillCircle(hx, hy, max<int16_t>(1, (int16_t)(3 * z)), GxEPD_BLACK);
    }
    drawWind();
    drawArrowTail((int16_t)px, (int16_t)py, (int16_t)(22 - 12 * t));
    screen::show(false);
  }
}

static void overlay(const char *title, const char *l1, const char *l2, const char *l3) {
  display.fillRoundRect(24, 66, 152, 92, 6, GxEPD_WHITE);
  display.drawRoundRect(24, 66, 152, 92, 6, GxEPD_BLACK);
  display.drawRoundRect(26, 68, 148, 88, 5, GxEPD_BLACK);
  screen::centered(title, 90, &FreeMonoBold9pt7b);
  display.drawFastHLine(40, 97, 120, GxEPD_BLACK);
  if (l1) screen::centered(l1, 116, &FreeMonoBold9pt7b);
  const char *ls[2] = {l2, l3};
  for (uint8_t i = 0; i < 2; i++)
    if (ls[i]) smallText((DISPLAY_WIDTH - (int16_t)strlen(ls[i]) * 6) / 2, 130 + i * 12, ls[i]);
}

// ----------------------------------------------------------------- physics

static uint32_t physLast, lastRead;
static int16_t tiltX, tiltY;

static float gauss() {  // approx. normal(0,1)
  return (frand() + frand() + frand() + frand() - 2.0f) * 1.732f;
}

static void stepPhysics() {
  uint32_t now = millis();
  if (now - lastRead >= 20) {
    lastRead = now;
    int16_t x, y;
    if (accel::readTilt(x, y)) { tiltX = x - s.neutralX; tiltY = y - s.neutralY; }
  }
  float dt = (now - physLast) / 1000.0f;
  physLast = now;
  if (dt > 0.5f) dt = 0.5f;
  if (s.phase != AIM) return;
  uint32_t ms = (uint32_t)(dt * 1000);
  s.left = s.left > ms ? s.left - ms : 0;

  float fx = abs(tiltX) > DEADZONE ? tiltX * GAIN : 0;
  float fy = abs(tiltY) > DEADZONE ? tiltY * GAIN : 0;
  const float STEP = 0.005f;
  while (dt > 0) {
    float h = dt < STEP ? dt : STEP;
    dt -= h;
    float sq = sqrtf(h);
    s.nx += -SWAY_PULL * s.nx * h + SWAY_FORCE * sq * gauss();
    s.ny += -SWAY_PULL * s.ny * h + SWAY_FORCE * sq * gauss();
    s.vx += (fx + s.nx - DRAG * s.vx) * h;
    s.vy += (fy + s.ny - DRAG * s.vy) * h;
    float sp = sqrtf(s.vx * s.vx + s.vy * s.vy);
    if (sp > MAX_V) { s.vx *= MAX_V / sp; s.vy *= MAX_V / sp; }
    s.ax = constrain(s.ax + s.vx * h, 4.0f, DISPLAY_WIDTH - 5.0f);
    s.ay = constrain(s.ay + s.vy * h, BAR_H + 4.0f, DISPLAY_HEIGHT - 5.0f);
  }
}

// --------------------------------------------------------------------- API

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  s.players = mode == 1 ? 2 : 1;
  s.phase = INTRO;
  newArrow();
}

uint32_t score() { return s.totals[0]; }

bool status(char *buf, size_t n) {
  if (s.players == 2) {  // 2-player games show the match score, no high score
    uint32_t a = s.totals[0], b = s.totals[1];
    if (s.over && a != b) snprintf(buf, n, "P%u WINS %lu-%lu", a > b ? 1 : 2, (unsigned long)max(a, b), (unsigned long)min(a, b));
    else snprintf(buf, n, "P1 %lu - P2 %lu", (unsigned long)a, (unsigned long)b);
    return true;
  }
  if (s.over) return false;
  snprintf(buf, n, "ARROW %u/%u  %lu PTS", arrowNo(), ARROWS, (unsigned long)s.totals[0]);
  return true;
}

static PlayResult leave(PlayResult r) {
  displayBusySampler = nullptr;
  accel::end();
  return r;
}

static uint8_t waitKey() {
  uint8_t ev = input::wait(IDLE_SLEEP_MS);
  if (!ev) return 0;
  if (input::quit()) return BTN_ALL;
  return ev;
}

PlayResult play() {
  bool full = playEntryFull;
  if (!accel::begin()) {
    render(false);
    overlay("NO SENSOR", "Accelerometer", "not responding.", "Press a button.");
    screen::show(full);
    input::wait(IDLE_SLEEP_MS);
    return leave(PLAY_QUIT);
  }

  for (;;) {
    char a[24], b[24], c[28];
    if (s.phase == INTRO || s.phase == RESULT || s.phase == FINAL) {
      render(false, -1, s.phase == RESULT || s.phase == FINAL);
      bool two = s.players == 2;
      if (s.phase == INTRO) {
        if (two) overlay("ARCHERY", "2 PLAYERS", "6 arrows each, take turns", "P1: MENU to shoot");
        else overlay("ARCHERY", "6 arrows", "MENU: draw the bow", "mind the wind!");
      } else if (s.phase == RESULT) {
        uint8_t last = s.scores[s.arrow - 1];
        snprintf(a, sizeof(a), "%u POINT%s", last, last == 1 ? "" : "S");
        if (two) snprintf(b, sizeof(b), "P1 %lu   P2 %lu", (unsigned long)s.totals[0], (unsigned long)s.totals[1]);
        else snprintf(b, sizeof(b), "TOTAL %lu", (unsigned long)s.totals[0]);
        if (two) snprintf(c, sizeof(c), "P%u: MENU to shoot", shooter() + 1);
        else snprintf(c, sizeof(c), "MENU: next arrow");
        char t[16];
        if (two) snprintf(t, sizeof(t), last == 10 ? "P%u BULLSEYE!" : (last ? "P%u HIT" : "P%u MISSED"), lastShooter() + 1);
        else snprintf(t, sizeof(t), "%s", last == 10 ? "BULLSEYE!" : (last ? "HIT" : "MISSED"));
        overlay(t, a, b, c);
      } else if (two) {
        uint32_t p1 = s.totals[0], p2 = s.totals[1];
        snprintf(a, sizeof(a), "%lu - %lu", (unsigned long)p1, (unsigned long)p2);
        overlay(p1 == p2 ? "DRAW!" : (p1 > p2 ? "PLAYER 1 WINS" : "PLAYER 2 WINS"), a, "all arrows shot", "press a button");
      } else {
        snprintf(a, sizeof(a), "TOTAL %lu/%u", (unsigned long)s.totals[0], ARROWS * 10);
        c[0] = 0;
        for (uint8_t i = 0; i < ARROWS; i++) {
          char t[4];
          snprintf(t, sizeof(t), i ? " %u" : "%u", s.scores[i]);
          strncat(c, t, sizeof(c) - strlen(c) - 1);
        }
        overlay("ALL ARROWS", a, c, "press a button");
      }
      screen::show(full);
      full = false;
      uint8_t ev = waitKey();
      if (!ev) return leave(PLAY_SLEEP);
      if (ev == BTN_ALL) return leave(PLAY_QUIT);
      if (s.phase == FINAL) { s.over = true; return leave(PLAY_OVER); }
      if (ev & BTN_BACK) return leave(PLAY_PAUSED);
      if (ev & BTN_MENU) {
        if (s.phase == RESULT) newArrow();
        accel::averageTilt(s.neutralX, s.neutralY);
        s.phase = AIM;
      }
      continue;
    }

    // ---- aiming ----
    physLast = lastRead = millis();
    tiltX = tiltY = 0;
    uint32_t backStart = 0;
    displayBusySampler = stepPhysics;
    render(true, (s.left + 999) / 1000);
    screen::show(full);
    full = false;

    for (;;) {
      stepPhysics();
      uint8_t btn = input::poll();
      uint32_t now = millis();
      if (input::quit()) return leave(PLAY_QUIT);
      if (btn == BTN_BACK) {
        if (!backStart) backStart = now;
        else if (now - backStart >= PAUSE_HOLD_MS) return leave(PLAY_PAUSED);
      } else backStart = 0;
      if (btn == BTN_MENU) { accel::averageTilt(s.neutralX, s.neutralY); lastRead = 0; }

      if (s.left == 0) {  // release!
        displayBusySampler = nullptr;
        float wa = s.windDeg * 0.0174533f;
        float wind = s.windTenths / 10.0f;
        float hx = s.ax + wind * WIND_PX * cosf(wa) + gauss() * 1.5f;
        float hy = s.ay + wind * WIND_PX * sinf(wa) + gauss() * 1.5f;
        animateFlight(hx, hy);
        uint8_t sc = ringScore(hx, hy);
        uint8_t who = shooter();
        s.aimX = (int16_t)s.ax;
        s.aimY = (int16_t)s.ay;
        s.hx[s.arrow] = (int16_t)constrain(hx, 2.0f, DISPLAY_WIDTH - 3.0f);
        s.hy[s.arrow] = (int16_t)constrain(hy, BAR_H + 2.0f, DISPLAY_HEIGHT - 3.0f);
        s.scores[s.arrow] = sc;
        s.arrow++;
        s.totals[who] += sc;
        s.total = s.totals[0];
        hw::buzz(sc == 10 ? 120 : 40);
        render(false, -1, true);    // the hole next to where you aimed, before the score box
        screen::show(false);
        hw::sleepMs(RESULT_DELAY_MS);
        s.phase = s.arrow >= shotsTotal() ? FINAL : RESULT;
        break;
      }
      render(true, (s.left + 999) / 1000);
      screen::show(false);
    }
  }
}

}  // namespace archery
