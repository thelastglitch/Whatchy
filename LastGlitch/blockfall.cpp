// Blockfall: a falling-block puzzle game.
//
// Controls (Watchy V3):
//   MENU  (bottom-left)   move left
//   DOWN  (bottom-right)  move right
//   BACK  (top-left)      rotate; hold ~1 s to pause
//   UP    (top-right)     hard drop (piece drops and locks instantly)
//   all four together     quit to the main menu
//
// All game state lives in RTC memory, so a paused game survives deep sleep.
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>

namespace blockfall {

static const uint8_t COLS = 10, ROWS = 20;
static const uint16_t FULL_ROW = (1 << COLS) - 1;
static const int16_t CELL = 9;                 // 8 px block + 1 px gap
static const int16_t BX = 6, BY = 10;          // board origin on screen
static const int16_t PX = 108;                 // side panel x

static const uint32_t PAUSE_HOLD_MS = 900;
static const uint32_t IDLE_SLEEP_MS = 600000;   // left alone: sleep with the board on screen

// Standard marathon rules: start at level 1, level up every 10 lines.
// Time per row drop = (0.8 - (level-1) * 0.007)^(level-1) seconds.
static const uint16_t GRAVITY_MS[15] = {1000, 793, 618, 473, 355, 262, 190, 135, 94, 64, 43, 28, 18, 11, 7};
static const uint8_t LINES_PER_LEVEL = 10;
static const uint8_t MAX_LEVEL = 99;
// Once a piece touches down it locks after 0.5 s; moving or rotating it
// restarts that timer, at most 15 times per piece.
static const uint32_t LOCK_DELAY_MS = 500;
static const uint8_t MAX_LOCK_RESETS = 15;

// 7 pieces x 4 rotations, 4x4 grid, bit 15 = row 0 col 0.
static const uint16_t SHAPES[7][4] = {
  {0x0F00, 0x2222, 0x00F0, 0x4444},  // I
  {0x8E00, 0x6440, 0x0E20, 0x44C0},  // J
  {0x2E00, 0x4460, 0x0E80, 0xC440},  // L
  {0x6600, 0x6600, 0x6600, 0x6600},  // O
  {0x6C00, 0x4620, 0x06C0, 0x8C40},  // S
  {0x4E00, 0x4640, 0x0E40, 0x4C40},  // T
  {0xC600, 0x2640, 0x0C60, 0x4C80},  // Z
};

struct State {
  uint16_t rows[ROWS];   // bit c set = cell filled
  uint8_t piece, rot, next;
  int8_t x, y;
  uint8_t bag[7], bagPos;
  uint32_t score;
  uint16_t lines;
  uint8_t level;
  bool backToBack;       // last line clear was a 4-line clear
};
RTC_DATA_ATTR static State s;

static inline bool cellAt(uint16_t shape, uint8_t r, uint8_t c) {
  return shape & (0x8000 >> (r * 4 + c));
}

static bool fits(uint8_t piece, uint8_t rot, int8_t x, int8_t y) {
  uint16_t sh = SHAPES[piece][rot];
  for (uint8_t r = 0; r < 4; r++)
    for (uint8_t c = 0; c < 4; c++) {
      if (!cellAt(sh, r, c)) continue;
      int8_t bx = x + c, by = y + r;
      if (bx < 0 || bx >= COLS || by >= ROWS) return false;
      if (by >= 0 && (s.rows[by] & (1 << bx))) return false;
    }
  return true;
}

static uint8_t drawFromBag() {
  if (s.bagPos >= 7) {
    for (uint8_t i = 0; i < 7; i++) s.bag[i] = i;
    for (uint8_t i = 6; i > 0; i--) {
      uint8_t j = esp_random() % (i + 1);
      uint8_t t = s.bag[i]; s.bag[i] = s.bag[j]; s.bag[j] = t;
    }
    s.bagPos = 0;
  }
  return s.bag[s.bagPos++];
}

static bool spawn() {
  s.piece = s.next;
  s.next = drawFromBag();
  s.rot = 0;
  s.x = 3;
  s.y = 0;
  return fits(s.piece, s.rot, s.x, s.y);
}

static uint32_t gravityMs() {
  uint8_t i = s.level - 1;
  return GRAVITY_MS[i < 15 ? i : 14];
}

static bool tryMove(int8_t dx, int8_t dy) {
  if (!fits(s.piece, s.rot, s.x + dx, s.y + dy)) return false;
  s.x += dx;
  s.y += dy;
  return true;
}

static void rotate() {
  uint8_t r = (s.rot + 1) & 3;
  static const int8_t kicks[] = {0, -1, 1, -2, 2};
  for (int8_t k : kicks)
    if (fits(s.piece, r, s.x + k, s.y)) { s.x += k; s.rot = r; return; }
  if (fits(s.piece, r, s.x, s.y - 1)) { s.y--; s.rot = r; }  // floor kick
}

// Locks the current piece, clears lines, spawns the next one.
// Returns false on game over. Sets levelUp if the level changed.
static bool lockPiece(bool &levelUp) {
  uint16_t sh = SHAPES[s.piece][s.rot];
  bool above = false;
  for (uint8_t r = 0; r < 4; r++)
    for (uint8_t c = 0; c < 4; c++) {
      if (!cellAt(sh, r, c)) continue;
      int8_t by = s.y + r;
      if (by < 0) above = true;
      else s.rows[by] |= 1 << (s.x + c);
    }

  uint8_t cleared = 0;
  for (int8_t y = ROWS - 1; y >= 0; y--) {
    if (s.rows[y] == FULL_ROW) {
      cleared++;
      for (int8_t k = y; k > 0; k--) s.rows[k] = s.rows[k - 1];
      s.rows[0] = 0;
      y++;  // re-check the row that moved down
    }
  }
  if (cleared) {
    // Single 100, double 300, triple 500, four lines 800 (x level);
    // back-to-back four-line clears score 1.5x.
    static const uint16_t pts[5] = {0, 100, 300, 500, 800};
    uint32_t pts4 = (uint32_t)pts[cleared] * s.level;
    if (cleared == 4) {
      if (s.backToBack) pts4 = pts4 * 3 / 2;
      s.backToBack = true;
      hw::buzz(40);
    } else {
      s.backToBack = false;
    }
    s.score += pts4;
    s.lines += cleared;
    uint16_t lvl = s.lines / LINES_PER_LEVEL + 1;
    if (lvl > MAX_LEVEL) lvl = MAX_LEVEL;
    levelUp = lvl != s.level;
    s.level = lvl;
  }
  if (above) return false;
  return spawn();
}

static int8_t ghostY() {
  int8_t y = s.y;
  while (fits(s.piece, s.rot, s.x, y + 1)) y++;
  return y;
}

// ---------------------------------------------------------------- rendering

static void block(int16_t x, int16_t y, int16_t size) {
  display.fillRect(x, y, size, size, GxEPD_BLACK);
  display.fillRect(x + 2, y + 2, 2, 2, GxEPD_WHITE);  // highlight
}

static void label(int16_t y, const char *text) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(PX, y);
  display.print(text);
}

static void value(int16_t y, uint32_t v) {
  char buf[12];
  snprintf(buf, sizeof(buf), "%lu", (unsigned long)v);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(PX, y);
  display.print(buf);
}

static const int8_t NO_TRAIL = 127;
static int8_t trailFrom = NO_TRAIL;  // hard-drop start row, drawn as speed lines

// Speed lines above the falling piece, from where the drop started to where
// the piece is now; denser near the piece, sparser toward the start.
static void drawTrail(uint16_t sh) {
  for (uint8_t c = 0; c < 4; c++) {
    int8_t top = -1;
    for (uint8_t r = 0; r < 4 && top < 0; r++)
      if (cellAt(sh, r, c)) top = r;
    if (top < 0) continue;
    int16_t px = BX + (s.x + c) * CELL;
    int16_t y0 = BY + (trailFrom + top) * CELL;
    int16_t y1 = BY + (s.y + top) * CELL - 2;
    if (y0 < BY) y0 = BY;
    int16_t len = y1 - y0;
    if (len <= 0) continue;
    for (int16_t y = y0; y <= y1; y++) {
      int16_t d = (y - y0) * 3 / len;      // 0 = far from piece, 2 = close
      uint8_t step = d == 0 ? 4 : (d == 1 ? 2 : 1);
      if ((y - y0) % step) continue;
      display.drawPixel(px + 1, y, GxEPD_BLACK);
      display.drawPixel(px + 4, y, GxEPD_BLACK);
      display.drawPixel(px + 6, y, GxEPD_BLACK);
    }
  }
}

static void render(bool full) {
  display.fillScreen(GxEPD_WHITE);

  // Board frame
  display.drawRect(BX - 3, BY - 3, COLS * CELL + 5, ROWS * CELL + 5, GxEPD_BLACK);
  display.drawRect(BX - 2, BY - 2, COLS * CELL + 3, ROWS * CELL + 3, GxEPD_BLACK);

  for (uint8_t y = 0; y < ROWS; y++)
    for (uint8_t x = 0; x < COLS; x++)
      if (s.rows[y] & (1 << x)) block(BX + x * CELL, BY + y * CELL, CELL - 1);

  uint16_t sh = SHAPES[s.piece][s.rot];
  int8_t gy = ghostY();
  if (trailFrom != NO_TRAIL) drawTrail(sh);
  for (uint8_t r = 0; r < 4; r++)
    for (uint8_t c = 0; c < 4; c++) {
      if (!cellAt(sh, r, c)) continue;
      int16_t px = BX + (s.x + c) * CELL;
      if (gy != s.y && gy + r >= 0)
        display.drawRect(px, BY + (gy + r) * CELL, CELL - 1, CELL - 1, GxEPD_BLACK);
      if (s.y + r >= 0) block(px, BY + (s.y + r) * CELL, CELL - 1);
    }

  // Side panel
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(PX - 2, 20);
  display.print("BLOCK");
  display.setCursor(PX - 2, 36);
  display.print("FALL");
  display.fillRect(PX + 46, 28, 30, 2, GxEPD_BLACK);  // glitch dash

  label(48, "NEXT");
  uint16_t nsh = SHAPES[s.next][0];
  for (uint8_t r = 0; r < 4; r++)
    for (uint8_t c = 0; c < 4; c++)
      if (cellAt(nsh, r, c)) block(PX + 4 + c * 9, 60 + r * 9, 8);

  label(104, "SCORE");
  value(126, s.score);
  label(136, "LINES");
  value(158, s.lines);
  label(168, "LEVEL");
  value(190, s.level);

  screen::show(full);
}

// --------------------------------------------------------------------- API

void newGame(uint8_t) {
  memset(&s, 0, sizeof(s));
  s.level = 1;
  s.bagPos = 7;
  s.next = drawFromBag();
  spawn();
}

uint32_t score() { return s.score; }

PlayResult play() {
  render(playEntryFull);  // full refresh on entry clears ghosting from earlier screens

  uint32_t lastInput = millis();
  uint32_t nextFall = millis() + gravityMs();
  uint32_t lockAt = 0;          // when the grounded piece locks (0 = airborne)
  uint8_t lockResets = 0;
  int8_t lowestY = s.y;
  bool rotHoldArmed = false;
  bool dirty = false, full = false;

  // Lock the piece; returns false on game over.
  auto lockNow = [&]() -> bool {
    bool levelUp = false;
    if (!lockPiece(levelUp)) return false;
    full |= levelUp;
    lockAt = 0;
    lockResets = 0;
    lowestY = s.y;
    nextFall = millis() + gravityMs();
    dirty = true;
    return true;
  };
  // After a successful move/rotate: restart the lock timer if grounded.
  auto moved = [&]() {
    dirty = true;
    if (lockAt && lockResets < MAX_LOCK_RESETS) {
      lockResets++;
      lockAt = millis() + LOCK_DELAY_MS;
    }
  };
  auto gameOver = [&]() -> PlayResult {
    render(false);
    hw::buzz(120);
    return PLAY_OVER;
  };

  for (;;) {
    // Gravity runs in real time: if the panel refresh took longer than one
    // drop interval (fast levels), the piece falls several rows at once.
    uint32_t now = millis();
    while ((int32_t)(now - nextFall) >= 0) {
      if (!tryMove(0, 1)) { nextFall = now + gravityMs(); break; }
      nextFall += gravityMs();
      dirty = true;
    }
    if (s.y > lowestY) { lowestY = s.y; lockResets = 0; }  // new depth reached

    bool grounded = !fits(s.piece, s.rot, s.x, s.y + 1);
    if (!grounded) lockAt = 0;
    else if (!lockAt) lockAt = now + LOCK_DELAY_MS;
    if (lockAt && (int32_t)(now - lockAt) >= 0 && !lockNow()) return gameOver();

    if (dirty) {
      render(full);
      dirty = full = false;
      input::refresh();  // drop buttons released while the panel was refreshing
      continue;          // re-run gravity for the time spent refreshing
    }

    if (input::quit()) return PLAY_QUIT;
    if (rotHoldArmed && input::held() == BTN_BACK && input::heldFor(BTN_BACK) >= PAUSE_HOLD_MS) return PLAY_PAUSED;

    now = millis();
    if (now - lastInput > IDLE_SLEEP_MS) return PLAY_SLEEP;

    int32_t timeout = (int32_t)(nextFall - now);
    if (lockAt) timeout = min<int32_t>(timeout, (int32_t)(lockAt - now));
    if (rotHoldArmed && input::heldFor(BTN_BACK))
      timeout = min<int32_t>(timeout, PAUSE_HOLD_MS - input::heldFor(BTN_BACK));
    if (timeout < 0) timeout = 0;

    uint8_t ev = input::wait(timeout);
    if (!ev) continue;
    lastInput = millis();

    if (input::quit()) return PLAY_QUIT;
    if ((ev & BTN_MENU) && tryMove(-1, 0)) moved();
    if ((ev & BTN_DOWN) && tryMove(1, 0)) moved();
    if (ev & BTN_BACK) {
      uint8_t r0 = s.rot;
      rotate();
      if (s.rot != r0) moved();
      rotHoldArmed = true;
    }
    if (ev & BTN_UP) {  // hard drop: 2 points per row
      int8_t y0 = s.y, gy = ghostY();
      s.score += 2 * (gy - y0);
      // Animate: one mid-air frame for long drops, then the landing frame,
      // both with speed lines (each e-paper frame takes ~0.3 s).
      if (gy - y0 >= 2) {
        trailFrom = y0;
        if (gy - y0 >= 6) { s.y = y0 + (gy - y0) / 2; render(false); }
        s.y = gy;
        render(false);
        trailFrom = NO_TRAIL;
      }
      s.y = gy;
      if (!lockNow()) return gameOver();
    }
  }
}

}  // namespace blockfall
