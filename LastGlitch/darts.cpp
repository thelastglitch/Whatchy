// Darts: a dartboard with the standard layout, thrown with one button.
//
// Each throw:
//   1. A marker slides left and right along the bottom: press MENU to stop it.
//   2. A marker slides up and down along the left: press MENU to stop it.
//   The dart lands where the two lines cross.
// Scoring: segment number, x2 in the outer (double) ring, x3 in the inner
// (treble) ring, 25 for the outer bull, 50 for the bullseye.
// A game is 3 rounds of 3 darts; in 2 PLAYERS mode the players alternate
// rounds. The markers get faster each round.
//
// Controls: MENU (bottom-left) stop the marker; hold BACK 1 s to pause;
//           all four together to quit.
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>

namespace darts {

static const int16_t BAR_H = 17;
static const int16_t CX = 104, CY = BAR_H + 1 + 91;   // board centre (room for markers left/bottom)
// Radii scaled from a real board (170 mm to the outer double wire = 66 px),
// with the narrow rings and bulls widened a little so they are visible.
static const int16_t R_BULL = 4, R_OUTER_BULL = 8;
static const int16_t R_TREBLE_IN = 37, R_TREBLE_OUT = 42;
static const int16_t R_DOUBLE_IN = 61, R_DOUBLE_OUT = 66;
static const int16_t R_NUMBERS = 75;
static const uint8_t ORDER[20] = {20, 1, 18, 4, 13, 6, 10, 15, 2, 17, 3, 19, 7, 16, 8, 11, 14, 9, 12, 5};

static const uint8_t ROUNDS = 3, DARTS = 3;
// Marker travel: a little past the outer double ring on every side.
static const int16_t OVERSHOOT = 14;
static const int16_t X_MIN = CX - R_DOUBLE_OUT - OVERSHOOT, X_MAX = CX + R_DOUBLE_OUT + OVERSHOOT;
static const int16_t Y_MIN = max<int16_t>(BAR_H + 4, CY - R_DOUBLE_OUT - OVERSHOOT);
static const int16_t Y_MAX = min<int16_t>(DISPLAY_HEIGHT - 12, CY + R_DOUBLE_OUT + OVERSHOOT);
static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t IDLE_SLEEP_MS = 600000;
static const uint32_t LAND_SHOW_MS = 1200;

enum Phase : uint8_t { INTRO, SLIDE_X, SLIDE_Y, TURN_END, FINAL };

struct State {
  uint8_t players;           // 1 or 2
  uint8_t player, round, dart;
  int16_t fx;                // frozen x of the current throw
  int16_t dx[DARTS], dy[DARTS];
  uint8_t dpts[DARTS];
  uint16_t turnPts;
  uint16_t totals[2];
  uint8_t phase;
  bool over;
};
RTC_DATA_ATTR static State s;

// ------------------------------------------------------------------ scoring

static uint8_t segmentAt(int16_t x, int16_t y) {
  float a = atan2f((float)(x - CX), (float)(CY - y)) * 57.2958f;  // 0 = top, clockwise
  if (a < 0) a += 360;
  return (uint8_t)((a + 9) / 18) % 20;
}

static uint8_t pointsAt(int16_t x, int16_t y, char *label, size_t n) {
  int32_t ddx = x - CX, ddy = y - CY, d2 = ddx * ddx + ddy * ddy;
  if (d2 <= R_BULL * R_BULL) { snprintf(label, n, "BULLSEYE 50"); return 50; }
  if (d2 <= R_OUTER_BULL * R_OUTER_BULL) { snprintf(label, n, "BULL 25"); return 25; }
  if (d2 > R_DOUBLE_OUT * R_DOUBLE_OUT) { snprintf(label, n, "MISS"); return 0; }
  uint8_t num = ORDER[segmentAt(x, y)];
  if (d2 >= R_DOUBLE_IN * R_DOUBLE_IN) { snprintf(label, n, "D%u  %u", num, num * 2); return num * 2; }
  if (d2 >= R_TREBLE_IN * R_TREBLE_IN && d2 <= R_TREBLE_OUT * R_TREBLE_OUT) {
    snprintf(label, n, "T%u  %u", num, num * 3);
    return num * 3;
  }
  snprintf(label, n, "%u", num);
  return num;
}

// ------------------------------------------------------------------ drawing

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

// Board colours on a black/white panel: dark segments = 75% grey, light
// segments = white; their double/treble rings = black ("red") and 50% grey
// ("green"); bull = black, outer bull = 50% grey.
// ink: the colour value that means "black" on the target (GxEPD_BLACK is 0,
// but a 1-bit canvas needs 1 to set a pixel).
static void drawBoardTo(Adafruit_GFX &g, uint16_t ink) {
  const int32_t rb2 = R_BULL * R_BULL, ro2 = R_OUTER_BULL * R_OUTER_BULL;
  const int32_t ti2 = R_TREBLE_IN * R_TREBLE_IN, to2 = R_TREBLE_OUT * R_TREBLE_OUT;
  const int32_t di2 = R_DOUBLE_IN * R_DOUBLE_IN, do2 = R_DOUBLE_OUT * R_DOUBLE_OUT;
  for (int16_t y = CY - R_DOUBLE_OUT; y <= CY + R_DOUBLE_OUT; y++) {
    for (int16_t x = CX - R_DOUBLE_OUT; x <= CX + R_DOUBLE_OUT; x++) {
      int32_t ddx = x - CX, ddy = y - CY, d2 = ddx * ddx + ddy * ddy;
      if (d2 > do2) continue;
      bool on;
      bool grey50 = ((x + y) & 1) == 0;
      if (d2 <= rb2) on = true;
      else if (d2 <= ro2) on = grey50;
      else {
        bool dark = (segmentAt(x, y) & 1) == 0;            // 20, 18, 13 ... are dark
        bool ring = d2 >= di2 || (d2 >= ti2 && d2 <= to2);
        if (ring) on = dark ? true : grey50;
        else on = dark ? !((x & 1) && (y & 1)) : false;
      }
      if (on) g.drawPixel(x, y, ink);
    }
  }
  // wires
  g.drawCircle(CX, CY, R_DOUBLE_OUT, ink);
  g.drawCircle(CX, CY, R_DOUBLE_IN, ink);
  g.drawCircle(CX, CY, R_TREBLE_OUT, ink);
  g.drawCircle(CX, CY, R_TREBLE_IN, ink);
  g.drawCircle(CX, CY, R_OUTER_BULL, ink);
  // numbers around the board
  for (uint8_t i = 0; i < 20; i++) {
    float a = i * 18 * 0.0174533f;
    int16_t nx = CX + (int16_t)(R_NUMBERS * sinf(a)), ny = CY - (int16_t)(R_NUMBERS * cosf(a));
    char b[4];
    snprintf(b, sizeof(b), "%u", ORDER[i]);
    g.setFont(nullptr);
    g.setTextSize(1);
    g.setTextColor(ink);
    g.setCursor(nx - (int16_t)strlen(b) * 3, ny - 4);
    g.print(b);
  }
}

// The board is drawn once into a 1-bit canvas and then copied each frame,
// which keeps the frames (and so the markers) as fast as the panel allows.
static GFXcanvas1 *boardCache = nullptr;

static void drawBoard() {
  if (!boardCache) {
    boardCache = new GFXcanvas1(DISPLAY_WIDTH, DISPLAY_HEIGHT);
    if (boardCache) { boardCache->fillScreen(0); drawBoardTo(*boardCache, 1); }
  }
  if (boardCache) display.drawBitmap(0, 0, boardCache->getBuffer(), DISPLAY_WIDTH, DISPLAY_HEIGHT, GxEPD_BLACK);
  else drawBoardTo(display, GxEPD_BLACK);
}

static void drawDart(int16_t x, int16_t y) {
  // seen from the front: a point with four flights around it
  display.fillCircle(x, y, 6, GxEPD_WHITE);
  display.drawLine(x - 5, y - 5, x + 5, y + 5, GxEPD_BLACK);
  display.drawLine(x - 5, y + 5, x + 5, y - 5, GxEPD_BLACK);
  display.drawLine(x - 4, y - 5, x + 5, y + 4, GxEPD_BLACK);
  display.drawLine(x - 5, y + 4, x + 4, y - 5, GxEPD_BLACK);
  display.fillCircle(x, y, 2, GxEPD_BLACK);
}

// The dart from behind (flights in an X), radius r.
static void drawDartTail(int16_t x, int16_t y, int16_t r) {
  static const int8_t DX[4] = {1, -1, -1, 1}, DY[4] = {1, 1, -1, -1};
  int16_t t = r > 9 ? 2 : 1;
  for (uint8_t pass = 0; pass < 2; pass++) {
    uint16_t c = pass == 0 ? GxEPD_WHITE : GxEPD_BLACK;
    int16_t w = pass == 0 ? t + 1 : t;
    for (uint8_t i = 0; i < 4; i++) {
      int16_t ex = x + DX[i] * r * 7 / 10, ey = y + DY[i] * r * 7 / 10;
      for (int16_t o = -w; o <= w; o++) {
        display.drawLine(x + o, y, ex + o, ey, c);
        display.drawLine(x, y + o, ex, ey + o, c);
      }
    }
  }
  int16_t nr = max<int16_t>(2, r / 4);
  display.fillCircle(x, y, nr + 1, GxEPD_WHITE);
  display.fillCircle(x, y, nr, GxEPD_BLACK);
}

// Short lines bursting out of the impact point.
static void drawImpact(int16_t x, int16_t y) {
  for (uint8_t i = 0; i < 8; i++) {
    float a = i * 0.7854f + 0.39f;
    int16_t x0 = x + (int16_t)(9 * cosf(a)), y0 = y + (int16_t)(9 * sinf(a));
    int16_t x1 = x + (int16_t)(15 * cosf(a)), y1 = y + (int16_t)(15 * sinf(a));
    display.drawLine(x0, y0, x1, y1, GxEPD_WHITE);
    display.drawLine(x0 + 1, y0, x1 + 1, y1, GxEPD_BLACK);
    display.drawLine(x0, y0 + 1, x1, y1 + 1, GxEPD_BLACK);
  }
}

static void drawBar(const char *msg) {
  display.fillRect(0, 0, DISPLAY_WIDTH, BAR_H, GxEPD_BLACK);
  char b[24];
  if (msg) snprintf(b, sizeof(b), "%s", msg);
  else if (s.players == 2) snprintf(b, sizeof(b), "P%u R%u D%u", s.player + 1, s.round + 1, s.dart + 1);
  else snprintf(b, sizeof(b), "R%u D%u", s.round + 1, s.dart + 1);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_WHITE);
  display.setCursor(3, 13);
  display.print(b);
  if (s.players == 2) snprintf(b, sizeof(b), "%u-%u", s.totals[0], s.totals[1]);
  else snprintf(b, sizeof(b), "%u", s.totals[0]);
  screen::rightAligned(b, DISPLAY_WIDTH - 3, 13, &FreeMonoBold9pt7b, GxEPD_WHITE);
}

// Markers: an up-pointing arrow on the bottom edge, a right-pointing arrow on
// the left edge, each with a dashed guide line across the board.
static void drawXMarker(int16_t x, bool frozen) {
  for (int16_t y = BAR_H + 2; y < DISPLAY_HEIGHT - 9; y += frozen ? 2 : 4) {
    display.drawPixel(x - 1, y, GxEPD_WHITE);
    display.drawPixel(x, y, GxEPD_BLACK);
    display.drawPixel(x + 1, y, GxEPD_WHITE);
  }
  display.fillTriangle(x, DISPLAY_HEIGHT - 10, x - 6, DISPLAY_HEIGHT - 1, x + 6, DISPLAY_HEIGHT - 1, GxEPD_BLACK);
}

// Faint outlines where a marker was in the last frames, so the motion reads
// smoothly even though the panel only updates ~3 times a second.
static void drawMarkerTrail(const int16_t *pos, uint8_t n, bool vertical) {
  for (uint8_t i = 0; i < n; i++) {
    int16_t p = pos[i];
    if (vertical) {
      for (int16_t k = -5; k <= 5; k += 2) display.drawPixel(i ? 1 : 3, p + k, GxEPD_BLACK);
      display.drawPixel(i ? 4 : 7, p, GxEPD_BLACK);
    } else {
      int16_t y = DISPLAY_HEIGHT - (i ? 2 : 4);
      for (int16_t k = -5; k <= 5; k += 2) display.drawPixel(p + k, y, GxEPD_BLACK);
      display.drawPixel(p, DISPLAY_HEIGHT - (i ? 5 : 8), GxEPD_BLACK);
    }
  }
}

static void drawYMarker(int16_t y) {
  for (int16_t x = 10; x < DISPLAY_WIDTH - 2; x += 4) {
    display.drawPixel(x, y - 1, GxEPD_WHITE);
    display.drawPixel(x, y, GxEPD_BLACK);
    display.drawPixel(x, y + 1, GxEPD_WHITE);
  }
  display.fillTriangle(9, y, 0, y - 6, 0, y + 6, GxEPD_BLACK);
}

static void render(const char *barMsg = nullptr) {
  display.fillScreen(GxEPD_WHITE);
  drawBar(barMsg);
  drawBoard();
  display.drawFastHLine(X_MIN, DISPLAY_HEIGHT - 1, X_MAX - X_MIN, GxEPD_BLACK);  // marker tracks
  display.drawFastVLine(0, Y_MIN, Y_MAX - Y_MIN, GxEPD_BLACK);
  for (uint8_t i = 0; i < s.dart; i++) drawDart(s.dx[i], s.dy[i]);
}

// Throw: the dart flies in from below (big, near) and shrinks onto the board.
static void animateThrow(int16_t hx, int16_t hy) {
  static const float T[3] = {0.35f, 0.65f, 0.88f};
  const float sx = CX, sy = DISPLAY_HEIGHT + 20.0f;
  for (uint8_t f = 0; f < 3; f++) {
    float t = T[f];
    float x = sx + (hx - sx) * t, y = sy + (hy - sy) * t - 25 * sinf(t * 3.1416f);  // slight arc
    render();
    drawXMarker(s.fx, true);
    drawYMarker(hy);
    drawDartTail((int16_t)x, (int16_t)y, (int16_t)(20 - 14 * t));
    screen::show(false);
  }
}

static void overlay(const char *title, const char *l1, const char *l2, const char *l3) {
  display.fillRoundRect(22, 64, 156, 96, 6, GxEPD_WHITE);
  display.drawRoundRect(22, 64, 156, 96, 6, GxEPD_BLACK);
  display.drawRoundRect(24, 66, 152, 92, 5, GxEPD_BLACK);
  screen::centered(title, 88, &FreeMonoBold9pt7b);
  display.drawFastHLine(38, 95, 124, GxEPD_BLACK);
  if (l1) screen::centered(l1, 114, &FreeMonoBold9pt7b);
  const char *ls[2] = {l2, l3};
  for (uint8_t i = 0; i < 2; i++)
    if (ls[i]) smallText((DISPLAY_WIDTH - (int16_t)strlen(ls[i]) * 6) / 2, 128 + i * 12, ls[i]);
}

// --------------------------------------------------------------- the markers

// Triangle wave between lo and hi; speed in px/s.
static int16_t sweep(uint32_t t, int16_t lo, int16_t hi, float speed, uint32_t phaseMs) {
  float span = hi - lo;
  float p = fmodf((t + phaseMs) / 1000.0f * speed, 2 * span);
  return lo + (int16_t)(p < span ? p : 2 * span - p);
}

// Marker speed; the markers use the panel's quicker refresh (see slide()),
// so each frame still moves them only a few pixels.
static float markerSpeed() { return 30 + 5 * s.round; }  // ~9 px per frame

// MENU presses are also caught during the e-paper refresh (sampled every
// ~10 ms), so a quick tap is never missed.
static volatile bool menuLatched = false;
static uint8_t lastBtns = 0;
static void sampleButtons() {
  uint8_t b = input::poll();
  if ((b & BTN_MENU) && !(lastBtns & BTN_MENU)) menuLatched = true;
  lastBtns = b;
}

// Runs one sliding marker until MENU is pressed. Returns the position shown
// on screen at that moment (what the player saw), or -1 to leave play().
static int16_t slide(bool vertical, PlayResult &leaveWith) {
  uint32_t t0 = millis(), phaseMs = esp_random() % 4000, backStart = 0, lastPress = millis();
  int16_t shown = -1;
  int16_t trail[2] = {0, 0};
  uint8_t trailN = 0;
  menuLatched = false;
  lastBtns = input::poll();
  displayBusySampler = sampleButtons;
  display.epd2.fastPartial = true;   // quicker frames while the marker slides
  struct FastOff { ~FastOff() { display.epd2.fastPartial = false; } } fastOff;
  for (;;) {
    sampleButtons();
    uint32_t now = millis();
    if (lastBtns) lastPress = now;
    if (input::quit()) { leaveWith = PLAY_QUIT; break; }
    if (lastBtns == BTN_BACK) {
      if (!backStart) backStart = now;
      else if (now - backStart >= PAUSE_HOLD_MS) { leaveWith = PLAY_PAUSED; break; }
    } else backStart = 0;
    if (now - lastPress > IDLE_SLEEP_MS) { leaveWith = PLAY_SLEEP; break; }
    if (menuLatched && shown >= 0) { displayBusySampler = nullptr; return shown; }

    int16_t pos = vertical ? sweep(now - t0, Y_MIN, Y_MAX, markerSpeed(), phaseMs)
                           : sweep(now - t0, X_MIN, X_MAX, markerSpeed(), phaseMs);
    render();
    if (vertical) { drawXMarker(s.fx, true); drawMarkerTrail(trail, trailN, true); drawYMarker(pos); }
    else { drawMarkerTrail(trail, trailN, false); drawXMarker(pos, false); }
    shown = pos;
    trail[1] = trail[0]; trail[0] = pos;
    if (trailN < 2) trailN++;
    screen::show(false);
  }
  displayBusySampler = nullptr;
  return -1;
}

// --------------------------------------------------------------------- API

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  s.players = mode == 1 ? 2 : 1;
  s.phase = INTRO;
}

uint32_t score() { return s.totals[0]; }

bool status(char *buf, size_t n) {
  if (s.players == 2) {
    uint16_t a = s.totals[0], b = s.totals[1];
    if (s.over && a != b) snprintf(buf, n, "P%u WINS %u-%u", a > b ? 1 : 2, max(a, b), min(a, b));
    else snprintf(buf, n, "P1 %u - P2 %u", a, b);
    return true;
  }
  if (s.over) return false;
  snprintf(buf, n, "ROUND %u  %u PTS", s.round + 1, s.totals[0]);
  return true;
}

static uint8_t waitKey() {
  uint8_t ev = input::wait(IDLE_SLEEP_MS);
  if (!ev) return 0;
  if (input::quit()) return BTN_ALL;
  return ev;
}

PlayResult play() {
  bool full = playEntryFull;
  for (;;) {
    char a[24], b[24], c[24];
    if (s.phase == INTRO || s.phase == TURN_END || s.phase == FINAL) {
      render();
      bool two = s.players == 2;
      if (s.phase == INTRO) {
        if (two) overlay("DARTS", "2 PLAYERS", "3 rounds of 3 darts each", "P1: MENU to throw");
        else overlay("DARTS", "3 rounds x 3", "MENU stops each marker", "MENU to start");
      } else if (s.phase == TURN_END) {
        snprintf(a, sizeof(a), "%u POINTS", s.turnPts);
        if (two) snprintf(b, sizeof(b), "P1 %u   P2 %u", s.totals[0], s.totals[1]);
        else snprintf(b, sizeof(b), "TOTAL %u", s.totals[0]);
        uint8_t np = two ? 1 - s.player : 0;
        if (two) snprintf(c, sizeof(c), "P%u: MENU to throw", np + 1);
        else snprintf(c, sizeof(c), "MENU: next round");
        char t[16];
        if (two) snprintf(t, sizeof(t), "P%u ROUND %u", s.player + 1, s.round + 1);
        else snprintf(t, sizeof(t), "ROUND %u", s.round + 1);
        overlay(t, a, b, c);
      } else {
        if (two) {
          uint16_t p1 = s.totals[0], p2 = s.totals[1];
          snprintf(a, sizeof(a), "%u - %u", p1, p2);
          overlay(p1 == p2 ? "DRAW!" : (p1 > p2 ? "PLAYER 1 WINS" : "PLAYER 2 WINS"), a, "all darts thrown", "press a button");
        } else {
          snprintf(a, sizeof(a), "TOTAL %u", s.totals[0]);
          overlay("GAME OVER", a, "9 darts thrown", "press a button");
        }
      }
      screen::show(full);
      full = false;
      uint8_t ev = waitKey();
      if (!ev) return PLAY_SLEEP;
      if (ev == BTN_ALL) return PLAY_QUIT;
      if (s.phase == FINAL) { s.over = true; return PLAY_OVER; }
      if (ev & BTN_BACK) return PLAY_PAUSED;
      if (ev & BTN_MENU) {
        if (s.phase == TURN_END) {
          // next turn: other player in 2P (round advances after both threw)
          if (s.players == 2 && s.player == 0) s.player = 1;
          else { s.player = 0; s.round++; }
          s.dart = 0;
          s.turnPts = 0;
        }
        s.phase = SLIDE_X;
      }
      continue;
    }

    PlayResult r = PLAY_PAUSED;
    if (s.phase == SLIDE_X) {
      int16_t x = slide(false, r);
      if (x < 0) return r;
      s.fx = x;
      s.phase = SLIDE_Y;
    }
    if (s.phase == SLIDE_Y) {
      int16_t y = slide(true, r);
      if (y < 0) return r;
      // the dart lands where the two lines cross
      char label[24];
      uint8_t pts = pointsAt(s.fx, y, label, sizeof(label));
      animateThrow(s.fx, y);  // before the dart is added to the board
      s.dx[s.dart] = s.fx;
      s.dy[s.dart] = y;
      s.dpts[s.dart] = pts;
      s.dart++;
      s.turnPts += pts;
      s.totals[s.player] += pts;
      hw::buzz(pts >= 50 ? 120 : 35);
      render(label);
      drawImpact(s.fx, y);
      drawDart(s.fx, y);
      screen::show(false);
      hw::sleepMs(LAND_SHOW_MS);
      if (s.dart < DARTS) { s.phase = SLIDE_X; continue; }
      bool last = s.round + 1 >= ROUNDS && (s.players == 1 || s.player == 1);
      s.phase = last ? FINAL : TURN_END;
      if (last) {  // show the turn summary first, then the result
        render();
        snprintf(a, sizeof(a), "%u POINTS", s.turnPts);
        overlay("LAST ROUND", a, nullptr, nullptr);
        screen::show(false);
        hw::sleepMs(LAND_SHOW_MS);
      }
    }
  }
}

}  // namespace darts
