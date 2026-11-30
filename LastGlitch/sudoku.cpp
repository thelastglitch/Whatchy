// Sudoku: fill the grid so every row, column and 3x3 box holds 1-9 once.
//
// Puzzles are made on the watch: a random solved grid, then numbers are
// taken away one by one as long as the puzzle still has exactly one
// solution. EASY keeps 40 numbers, MEDIUM 32, HARD as few as 25.
//
// Controls:
//   DOWN / UP (right side)   next / previous empty cell
//                            (hold: move a whole row down / up)
//   MENU (bottom-left)       choose a number for the cell (1-9, X = clear)
//                            then UP/DOWN pick, MENU set, BACK cancel
//   BACK (top-left)          check: crosses out wrong numbers for a moment
//   top two held             quit
// The game is kept in RTC memory, so it survives deep sleep.
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeMonoBold12pt7b.h>
#include <Fonts/FreeMono12pt7b.h>

namespace sudoku {

static const int16_t GX = 10, GY = 2, CELL = 20;   // grid origin, cell size
static const uint32_t IDLE_SLEEP_MS = 120000;
static const uint32_t HOLD_MS = 400;
static const uint8_t CLUES[3] = {40, 32, 25};
static const char *const LEVEL[3] = {"EASY", "MED", "HARD"};

struct State {
  uint8_t sol[81];       // the solution
  uint8_t cell[81];      // shown numbers (0 = empty)
  uint8_t given[11];     // bit per cell: a clue (cannot be changed)
  uint8_t level;
  uint8_t cursor;
  bool ready;            // a puzzle has been made
  bool over;
  uint16_t checks;       // times BACK (check) was used
  uint32_t playedMs;     // time spent solving (awake)
};
RTC_DATA_ATTR static State s;

static bool isGiven(uint8_t i) { return s.given[i >> 3] & (1 << (i & 7)); }

// ------------------------------------------------------------ generator

static uint8_t g[81];
static uint16_t rowM[9], colM[9], boxM[9];
static inline uint8_t boxOf(uint8_t i) { return (i / 27) * 3 + (i % 9) / 3; }

static void place(uint8_t i, uint8_t d) {
  uint16_t b = 1 << d;
  g[i] = d; rowM[i / 9] |= b; colM[i % 9] |= b; boxM[boxOf(i)] |= b;
}
static void unplace(uint8_t i) {
  uint16_t b = ~(1 << g[i]);
  rowM[i / 9] &= b; colM[i % 9] &= b; boxM[boxOf(i)] &= b; g[i] = 0;
}
static void loadMasks() {
  memset(rowM, 0, sizeof(rowM)); memset(colM, 0, sizeof(colM)); memset(boxM, 0, sizeof(boxM));
  for (uint8_t i = 0; i < 81; i++) if (g[i]) { uint8_t d = g[i]; g[i] = 0; place(i, d); }
}

// The empty cell with the fewest candidates (-1: grid full, -2: a dead end).
static int16_t bestCell(uint16_t &mask) {
  int16_t best = -1;
  uint8_t bestN = 10;
  for (uint8_t i = 0; i < 81; i++) {
    if (g[i]) continue;
    uint16_t m = ~(rowM[i / 9] | colM[i % 9] | boxM[boxOf(i)]) & 0x3FE;
    uint8_t n = __builtin_popcount(m);
    if (!n) return -2;
    if (n < bestN) { bestN = n; best = i; mask = m; if (n == 1) break; }
  }
  return best;
}

// Number of solutions, counting no further than `limit`.
static uint8_t countSolutions(uint8_t limit) {
  uint16_t m = 0;
  int16_t i = bestCell(m);
  if (i == -1) return 1;
  if (i < 0) return 0;
  uint8_t count = 0;
  for (uint8_t d = 1; d <= 9 && count < limit; d++) {
    if (!(m & (1 << d))) continue;
    place(i, d);
    count += countSolutions(limit - count);
    unplace(i);
  }
  return count;
}

// Fill the grid with a random complete solution.
static bool fillRandom() {
  uint16_t m = 0;
  int16_t i = bestCell(m);
  if (i == -1) return true;
  if (i < 0) return false;
  uint8_t ds[9], n = 0;
  for (uint8_t d = 1; d <= 9; d++) if (m & (1 << d)) ds[n++] = d;
  for (uint8_t k = n; k > 1; k--) { uint8_t j = esp_random() % k; uint8_t t = ds[k - 1]; ds[k - 1] = ds[j]; ds[j] = t; }
  for (uint8_t k = 0; k < n; k++) {
    place(i, ds[k]);
    if (fillRandom()) return true;
    unplace(i);
  }
  return false;
}

static void generate() {
  display.fillScreen(GxEPD_WHITE);
  screen::centered("SUDOKU", 80, &FreeMonoBold12pt7b);
  screen::centered("making a puzzle...", 112, &FreeMonoBold9pt7b);
  screen::show(false);

  memset(g, 0, sizeof(g));
  loadMasks();
  fillRandom();
  memcpy(s.sol, g, 81);
  // take numbers away in random order while the solution stays unique
  uint8_t order[81];
  for (uint8_t i = 0; i < 81; i++) order[i] = i;
  for (uint8_t k = 81; k > 1; k--) { uint8_t j = esp_random() % k; uint8_t t = order[k - 1]; order[k - 1] = order[j]; order[j] = t; }
  uint8_t clues = 81, target = CLUES[s.level];
  for (uint8_t k = 0; k < 81 && clues > target; k++) {
    uint8_t i = order[k], d = g[i];
    unplace(i);
    if (countSolutions(2) == 1) clues--;
    else place(i, d);
  }
  memcpy(s.cell, g, 81);
  memset(s.given, 0, sizeof(s.given));
  for (uint8_t i = 0; i < 81; i++) if (g[i]) s.given[i >> 3] |= 1 << (i & 7);
  s.cursor = 0;
  while (s.cursor < 80 && isGiven(s.cursor)) s.cursor++;
  s.ready = true;
}

// ------------------------------------------------------------ drawing

static void cellText(uint8_t i, const GFXfont *f, uint16_t color) {
  char t[2] = {(char)('0' + s.cell[i]), 0};
  int16_t x0 = GX + (i % 9) * CELL, y0 = GY + (i / 9) * CELL;
  int16_t x1, y1; uint16_t w, h;
  display.setFont(f);
  display.getTextBounds(t, 0, 0, &x1, &y1, &w, &h);
  display.setTextColor(color);
  display.setCursor(x0 + (CELL - (int16_t)w) / 2 - x1 + 1, y0 + (CELL - (int16_t)h) / 2 - y1 + 1);
  display.print(t);
}

static uint8_t emptyCount() {
  uint8_t n = 0;
  for (uint8_t i = 0; i < 81; i++) if (!s.cell[i]) n++;
  return n;
}

// picker < 0: normal footer; 0..9: the number picker (9 = X, clear).
static void render(bool full, bool showErrors, int8_t picker, const char *banner = nullptr) {
  display.fillScreen(GxEPD_WHITE);
  uint8_t curVal = s.cell[s.cursor];
  for (uint8_t i = 0; i < 81; i++) {
    int16_t x0 = GX + (i % 9) * CELL, y0 = GY + (i / 9) * CELL;
    bool cur = i == s.cursor && !s.over;
    if (cur) display.fillRect(x0 + 2, y0 + 2, CELL - 3, CELL - 3, GxEPD_BLACK);
    if (!s.cell[i]) continue;
    uint16_t c = cur ? GxEPD_WHITE : GxEPD_BLACK;
    cellText(i, isGiven(i) ? &FreeMonoBold12pt7b : &FreeMono12pt7b, c);
    if (!cur && curVal && s.cell[i] == curVal)          // same number as the cursor's
      display.fillRect(x0 + 6, y0 + CELL - 3, CELL - 11, 2, GxEPD_BLACK);
    if (showErrors && !isGiven(i) && s.cell[i] != s.sol[i]) {
      display.drawLine(x0 + 3, y0 + 3, x0 + CELL - 3, y0 + CELL - 3, c);
      display.drawLine(x0 + 4, y0 + 3, x0 + CELL - 2, y0 + CELL - 3, c);
    }
  }
  for (uint8_t k = 0; k <= 9; k++) {  // grid lines, thick around the boxes
    int16_t x = GX + k * CELL, y = GY + k * CELL;
    if (k % 3 == 0) {
      display.fillRect(x - 1, GY - 1, 3, 9 * CELL + 3, GxEPD_BLACK);
      display.fillRect(GX - 1, y - 1, 9 * CELL + 3, 3, GxEPD_BLACK);
    } else {
      display.drawFastVLine(x, GY, 9 * CELL, GxEPD_BLACK);
      display.drawFastHLine(GX, y, 9 * CELL, GxEPD_BLACK);
    }
  }
  if (picker >= 0) {
    for (uint8_t k = 0; k < 10; k++) {
      int16_t x = k * 20;
      bool sel = k == picker;
      if (sel) display.fillRect(x, 185, 20, 15, GxEPD_BLACK);
      char t[2] = {(char)(k < 9 ? '1' + k : 'X'), 0};
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
      display.setCursor(x + 4, 197);
      display.print(t);
    }
  } else {
    char b[40];
    uint32_t sec = s.playedMs / 1000;
    uint8_t left = emptyCount();
    if (left) snprintf(b, sizeof(b), "%s %lu:%02lu  %u left  BACK=check", LEVEL[s.level],
                       (unsigned long)(sec / 60), (unsigned long)(sec % 60), left);
    else snprintf(b, sizeof(b), "%s %lu:%02lu  full: BACK=check", LEVEL[s.level],
                  (unsigned long)(sec / 60), (unsigned long)(sec % 60));
    display.setFont(nullptr);
    display.setTextSize(1);
    display.setTextColor(GxEPD_BLACK);
    display.setCursor((DISPLAY_WIDTH - (int16_t)strlen(b) * 6) / 2, 189);
    display.print(b);
  }
  if (banner) {
    display.fillRect(30, 70, 140, 44, GxEPD_WHITE);
    display.drawRect(30, 70, 140, 44, GxEPD_BLACK);
    display.drawRect(32, 72, 136, 40, GxEPD_BLACK);
    screen::centered(banner, 99, &FreeMonoBold12pt7b);
  }
  screen::show(full);
}

// ------------------------------------------------------------ moves

static void nextEmpty(int8_t dir) {
  for (uint8_t k = 0; k < 81; k++) {
    s.cursor = (s.cursor + 81 + dir) % 81;
    if (!isGiven(s.cursor)) return;
  }
}

static bool solved() { return !memcmp(s.cell, s.sol, 81); }

// Number picker for the cursor cell: 0 unchanged, 1 changed, 2 quit gesture.
static uint8_t pick() {
  int8_t k = s.cell[s.cursor] ? s.cell[s.cursor] - 1 : 0;
  for (;;) {
    render(false, false, k);
    uint8_t ev = input::wait(IDLE_SLEEP_MS);
    if (!ev) return 0;
    if (input::quit()) return 2;
    if (ev & BTN_DOWN) k = (k + 1) % 10;
    if (ev & BTN_UP) k = (k + 9) % 10;
    if (ev & BTN_BACK) return 0;
    if (ev & BTN_MENU) {
      uint8_t v = k < 9 ? k + 1 : 0;
      bool changed = s.cell[s.cursor] != v;
      s.cell[s.cursor] = v;
      return changed ? 1 : 0;
    }
  }
}

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  s.level = mode < 3 ? mode : 0;
}

PlayResult play() {
  uint8_t wake = playWakeButtons;
  playWakeButtons = 0;
  if (s.over) return PLAY_OVER;
  if (!s.ready) { generate(); wake = 0; }
  bool full = playEntryFull || !wake;
  uint32_t since = millis();
  auto leave = [&](PlayResult r) { s.playedMs += millis() - since; return r; };
  bool draw = !wake;

  for (;;) {
    if (draw) { s.playedMs += millis() - since; since = millis(); render(full, false, -1); full = false; }
    draw = true;
    // holding UP / DOWN moves a row at a time
    input::refresh();
    uint8_t h = input::held();
    if ((h == BTN_UP || h == BTN_DOWN) && input::heldFor(h) >= HOLD_MS) {
      s.cursor = (s.cursor + (h == BTN_DOWN ? 9 : 72)) % 81;
      continue;
    }
    uint8_t ev = wake ? wake : input::wait(IDLE_SLEEP_MS);
    wake = 0;
    if (!ev) return leave(PLAY_SLEEP);
    if (input::quit()) return leave(PLAY_QUIT);
    if (ev & BTN_DOWN) nextEmpty(1);
    else if (ev & BTN_UP) nextEmpty(-1);
    else if (ev & BTN_BACK) {  // check: cross out wrong numbers for a moment
      if (s.checks < 65535) s.checks++;
      render(false, true, -1);
      input::wait(2500);
      input::refresh();
    } else if ((ev & BTN_MENU) && !isGiven(s.cursor)) {
      uint8_t r = pick();
      if (r == 2) return leave(PLAY_QUIT);
      if (r == 1 && solved()) {
        s.playedMs += millis() - since;
        s.over = true;
        render(false, false, -1, "SOLVED!");
        hw::buzz(80);
        hw::sleepMs(120);
        hw::buzz(80);
        input::waitRelease(3000);
        input::wait(30000);
        return PLAY_OVER;
      }
    }
  }
}

uint32_t score() { return 0; }

bool status(char *buf, size_t n) {
  uint32_t sec = s.playedMs / 1000;
  static const char *const NAME[3] = {"EASY", "MEDIUM", "HARD"};
  if (s.over) snprintf(buf, n, "%s %lu:%02lu", NAME[s.level], (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  else snprintf(buf, n, "%s unsolved", NAME[s.level]);
  return true;
}

}  // namespace sudoku
