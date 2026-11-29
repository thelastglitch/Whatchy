// Codebreak: crack the watch's secret 4-digit code.
//
// Difficulty (chosen before the game):
//   NATURAL        digits 1-6, repeats allowed
//   SUPER NATURAL  like NATURAL, but the history hides your old guesses (*)
//                  and their results; only the last guess is shown, at the top
//   LEGEND   digits 0-9, repeats allowed (12 tries instead of 10)
//   UNREAL   like LEGEND, but the history hides your old guesses (shown as *)
//            and their results; only the last guess is shown, at the top
// After each guess: a filled peg = right digit in the right place,
// a hollow peg = right digit in the wrong place.
//
// Controls:
//   UP (top-right) / DOWN (bottom-right)   change digit (hold to repeat)
//   MENU (bottom-left)                     next position; on OK: submit
//   BACK (top-left)                        previous position; hold 1 s to pause
//   all four together                      quit to the main menu
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

namespace codebreak {

// Picker order: NATURAL, SUPER NATURAL, LEGEND, UNREAL.
enum Mode : uint8_t { NATURAL, SUPER_NATURAL, LEGEND, UNREAL };
static const char *const MODE_SHORT[4] = {"NATURAL", "SUPER NAT", "LEGEND", "UNREAL"};
static const uint16_t MODE_MULT[4] = {200, 350, 500, 800};
static bool hiddenHistory();
static const uint8_t MAX_TRIES = 12;
static const uint8_t OK_POS = 4;  // cursor position of the OK button
static const uint8_t EMPTY = 0xFF;  // an input box with no digit yet

static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t REPEAT_DELAY_MS = 450;

struct State {
  uint8_t mode;
  uint8_t secret[4];
  uint8_t guess[MAX_TRIES][4];
  uint8_t exact[MAX_TRIES], near[MAX_TRIES];
  uint8_t tries;
  uint8_t cur[4];
  uint8_t cursor;
  bool over, won;
  uint32_t score;
};
RTC_DATA_ATTR static State s;

static bool wide() { return s.mode >= LEGEND; }             // LEGEND and UNREAL
static bool hiddenHistory() { return s.mode == SUPER_NATURAL || s.mode == UNREAL; }
static uint8_t lo() { return wide() ? 0 : 1; }
static uint8_t hi() { return wide() ? 9 : 6; }
static uint8_t maxTries() { return wide() ? 12 : 10; }
static uint8_t span() { return hi() - lo() + 1; }

static void stepDigit(int8_t dir) {
  if (s.cursor >= 4) return;
  uint8_t &d = s.cur[s.cursor];
  if (d == EMPTY) d = dir > 0 ? lo() : hi();       // first press fills the box
  else d = lo() + (d - lo() + span() + dir) % span();
}

static bool allFilled() {
  for (uint8_t i = 0; i < 4; i++) if (s.cur[i] == EMPTY) return false;
  return true;
}

static void clearInput() {
  memset(s.cur, EMPTY, sizeof(s.cur));
  s.cursor = 0;
}

static uint8_t firstEmpty() {
  for (uint8_t i = 0; i < 4; i++) if (s.cur[i] == EMPTY) return i;
  return OK_POS;
}

static void evaluate(const uint8_t *g, uint8_t &exact, uint8_t &near) {
  uint8_t cs[10] = {0}, cg[10] = {0};
  exact = near = 0;
  for (uint8_t i = 0; i < 4; i++) {
    if (g[i] == s.secret[i]) exact++;
    else { cs[s.secret[i]]++; cg[g[i]]++; }
  }
  for (uint8_t d = 0; d < 10; d++) near += min(cs[d], cg[d]);
}

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  s.mode = mode > UNREAL ? NATURAL : mode;
  for (uint8_t i = 0; i < 4; i++) s.secret[i] = lo() + esp_random() % span();
  clearInput();
}

uint32_t score() { return s.score; }

bool status(char *buf, size_t n) {
  if (s.over) return false;  // finished games use the normal score/best screen
  snprintf(buf, n, "%s  TRY %u/%u", MODE_SHORT[s.mode], s.tries + 1, maxTries());
  return true;
}

// ---------------------------------------------------------------- drawing

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

static void digitAt(int16_t x, int16_t baseline, uint8_t d, const GFXfont *f, uint16_t c) {
  char b[2] = {(char)('0' + d), 0};
  display.setFont(f);
  display.setTextColor(c);
  display.setCursor(x, baseline);
  display.print(b);
}

static void drawRow(uint8_t i) {
  uint8_t per = (maxTries() + 1) / 2;
  int16_t x0 = i < per ? 3 : 102;
  int16_t y = 133 - (i % per) * 19;  // fills bottom-up from the input row, left column first
  // try number (last digit only: 10 shows as 0), in the same bold font
  char num[2] = {(char)('0' + (i + 1) % 10), 0};
  int16_t x1, y1; uint16_t tw, th;
  display.setFont(&FreeMonoBold9pt7b);
  display.getTextBounds(num, 0, 0, &x1, &y1, &tw, &th);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(x0 + 11 - (int16_t)tw - x1, y + 15);
  display.print(num);
  if (i >= s.tries) {
    for (uint8_t k = 0; k < 4; k++) display.drawPixel(x0 + 24 + k * 14, y + 10, GxEPD_BLACK);
    return;
  }
  for (uint8_t k = 0; k < 4; k++) {
    int16_t bx = x0 + 18 + k * 14;  // gap after the try number
    display.drawRoundRect(bx, y + 1, 13, 17, 2, GxEPD_BLACK);
    if (hiddenHistory()) {  // hidden guess
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(GxEPD_BLACK);
      display.setCursor(bx + 1, y + 17);
      display.print('*');
    } else {
      digitAt(bx + 1, y + 15, s.guess[i][k], &FreeMonoBold9pt7b, GxEPD_BLACK);
    }
  }
  if (hiddenHistory()) return;  // no results in the history either
  // feedback pegs in a 2x2 grid
  uint8_t e = s.exact[i], n = s.near[i];
  for (uint8_t p = 0; p < 4; p++) {
    int16_t px = x0 + 80 + (p % 2) * 9, py = y + 5 + (p / 2) * 9;
    if (p < e) display.fillCircle(px, py, 3, GxEPD_BLACK);
    else if (p < e + n) display.drawCircle(px, py, 3, GxEPD_BLACK);
    else display.drawPixel(px, py, GxEPD_BLACK);
  }
}

static void render(bool full, const char *note = nullptr) {
  display.fillScreen(GxEPD_WHITE);

  // Top bar: the last guess and its result in large print (title before the
  // first guess).
  const int16_t BAR_H = 34;
  display.fillRect(0, 0, DISPLAY_WIDTH, BAR_H, GxEPD_BLACK);
  if (s.tries == 0) {
    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(GxEPD_WHITE);
    display.setCursor(4, 22);
    display.print("CODEBREAK");
    char hdr[24];
    snprintf(hdr, sizeof(hdr), "%s %u-%u", MODE_SHORT[s.mode], lo(), hi());
    smallText(DISPLAY_WIDTH - 4 - strlen(hdr) * 6, 15, hdr, GxEPD_WHITE);
    display.fillRect(112, 27, 20, 2, GxEPD_WHITE);  // glitch nick
  } else {
    uint8_t last = s.tries - 1;
    for (uint8_t k = 0; k < 4; k++)
      digitAt(6 + k * 23, 29, s.guess[last][k], &FreeSansBold18pt7b, GxEPD_WHITE);
    uint8_t e = s.exact[last], n = s.near[last];
    // Pegs on a white panel so they read exactly like the list below:
    // filled black = right digit, right place; ring = right digit, wrong place.
    display.fillRoundRect(106, 4, 90, BAR_H - 8, 5, GxEPD_WHITE);
    for (uint8_t p = 0; p < 4; p++) {
      int16_t px = 121 + p * 20, py = BAR_H / 2;
      if (p < e) display.fillCircle(px, py, 7, GxEPD_BLACK);
      else if (p < e + n) {
        display.drawCircle(px, py, 7, GxEPD_BLACK);
        display.drawCircle(px, py, 6, GxEPD_BLACK);
      } else display.fillCircle(px, py, 1, GxEPD_BLACK);
    }
  }

  for (uint8_t i = 0; i < maxTries(); i++) drawRow(i);
  display.drawFastVLine(99, BAR_H + 2, 152 - BAR_H - 2, GxEPD_BLACK);
  display.drawFastHLine(0, 153, DISPLAY_WIDTH, GxEPD_BLACK);
  display.drawFastHLine(0, 155, DISPLAY_WIDTH, GxEPD_BLACK);

  // input row (or the revealed code at the end)
  const uint8_t *shown = s.over ? s.secret : s.cur;
  for (uint8_t k = 0; k < 4; k++) {
    int16_t bx = 8 + k * 34;
    bool sel = !s.over && s.cursor == k;
    if (sel) display.fillRoundRect(bx, 160, 30, 36, 4, GxEPD_BLACK);
    else display.drawRoundRect(bx, 160, 30, 36, 4, GxEPD_BLACK);
    if (shown[k] == EMPTY)  // empty box: a short dash where the digit goes
      display.fillRect(bx + 9, 186, 12, 2, sel ? GxEPD_WHITE : GxEPD_BLACK);
    else
      digitAt(bx + 5, 190, shown[k], &FreeSansBold18pt7b, sel ? GxEPD_WHITE : GxEPD_BLACK);
  }
  if (s.over) {
    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(GxEPD_BLACK);
    display.setCursor(146, 176);
    display.print(s.won ? "WIN" : "CODE");
    smallText(146, 184, "press");
    smallText(146, 192, "a key");
  } else {
    bool sel = s.cursor == OK_POS;
    bool enabled = allFilled();
    display.setFont(&FreeMonoBold9pt7b);
    if (sel) {
      display.fillRoundRect(146, 160, 48, 36, 4, GxEPD_BLACK);
      display.setTextColor(GxEPD_WHITE);
    } else if (enabled) {
      display.drawRoundRect(146, 160, 48, 36, 4, GxEPD_BLACK);
      display.setTextColor(GxEPD_BLACK);
    } else {  // disabled: dotted outline, greyed-out text
      for (int16_t x = 150; x < 190; x += 3) { display.drawPixel(x, 160, GxEPD_BLACK); display.drawPixel(x, 195, GxEPD_BLACK); }
      for (int16_t y = 164; y < 192; y += 3) { display.drawPixel(146, y, GxEPD_BLACK); display.drawPixel(193, y, GxEPD_BLACK); }
      display.setTextColor(GxEPD_BLACK);
    }
    display.setCursor(159, 183);
    display.print("OK");
    if (!sel && !enabled)  // knock out every other pixel of the text: grey
      for (int16_t y = 170; y < 186; y++)
        for (int16_t x = 156; x < 184; x++)
          if ((x + y) & 1) display.drawPixel(x, y, GxEPD_WHITE);
  }
  screen::show(full);
}

// ---------------------------------------------------------------- game loop

static void submit() {
  uint8_t i = s.tries;
  memcpy(s.guess[i], s.cur, 4);
  evaluate(s.cur, s.exact[i], s.near[i]);
  s.tries++;
  clearInput();  // fresh, empty boxes for the next guess
  if (s.exact[i] == 4) {
    s.over = s.won = true;
    s.score = (uint32_t)(maxTries() - s.tries + 1) * MODE_MULT[s.mode];
  } else if (s.tries >= maxTries()) {
    s.over = true;
    s.score = 0;
  }
}

PlayResult play() {
  if (s.over) return PLAY_OVER;
  render(playEntryFull);
  bool backArmed = false;
  bool dirty = false;

  for (;;) {
    if (dirty) {
      render(false);
      dirty = false;
      input::refresh();
      if (s.over) {
        hw::buzz(s.won ? 60 : 150);
        input::wait(WAIT_FOREVER);  // show the code until a button is pressed
        return PLAY_OVER;
      }
    }
    if (input::quit()) return PLAY_QUIT;

    // No idle sleep in this game: it waits (in light sleep) as long as needed.
    uint32_t now = millis();
    if (backArmed && input::held() == BTN_BACK && input::heldFor(BTN_BACK) >= PAUSE_HOLD_MS)
      return PLAY_PAUSED;

    // hold UP/DOWN to auto-repeat
    uint8_t h = input::held();
    if ((h == BTN_UP || h == BTN_DOWN) && input::heldFor(h) >= REPEAT_DELAY_MS) {
      stepDigit(h == BTN_UP ? 1 : -1);
      dirty = true;
      continue;
    }

    uint32_t timeout = WAIT_FOREVER;
    if (backArmed && input::heldFor(BTN_BACK)) {
      uint32_t hf = input::heldFor(BTN_BACK);
      timeout = hf >= PAUSE_HOLD_MS ? 0 : PAUSE_HOLD_MS - hf;
    }
    if (h == BTN_UP || h == BTN_DOWN) {
      uint32_t hf = input::heldFor(h);
      timeout = min<uint32_t>(timeout, hf >= REPEAT_DELAY_MS ? 0 : REPEAT_DELAY_MS - hf);
    }

    uint8_t ev = input::wait(timeout);
    if (!ev) continue;
    if (input::quit()) return PLAY_QUIT;

    if (ev & BTN_UP) { stepDigit(1); dirty = true; }
    if (ev & BTN_DOWN) { stepDigit(-1); dirty = true; }
    if (ev & BTN_BACK) {
      backArmed = true;
      if (s.cursor > 0) { s.cursor--; dirty = true; }
    }
    if (ev & BTN_MENU) {
      if (s.cursor == OK_POS) {
        if (allFilled()) submit();
        else s.cursor = firstEmpty();
      } else if (s.cursor < 3) {
        s.cursor++;
      } else {
        s.cursor = allFilled() ? OK_POS : firstEmpty();  // OK only once all 4 are set
      }
      dirty = true;
    }
  }
}

}  // namespace codebreak
