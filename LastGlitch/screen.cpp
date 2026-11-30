#include "screen.h"
#include "hw.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeMonoBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

GxEPD2_BW<WatchyDisplay, WatchyDisplay::HEIGHT> display(WatchyDisplay{});
extern bool displayFullInit;  // Display.cpp (RTC memory): true until the first full refresh

static const uint16_t BLACK = GxEPD_BLACK;
static const uint16_t WHITE = GxEPD_WHITE;

// GxEPD2_BW keeps its frame buffer private; this standard explicit-
// instantiation idiom gives read/write access to it without touching the
// library (used to save and restore a screen around an alarm).
typedef GxEPD2_BW<WatchyDisplay, WatchyDisplay::HEIGHT> DisplayT;
typedef uint8_t (DisplayT::*BufPtr)[screen::FRAME_BYTES];
struct BufTag { friend BufPtr bufMember(BufTag); };
template <BufPtr M> struct BufRob { friend BufPtr bufMember(BufTag) { return M; } };
template struct BufRob<&DisplayT::_buffer>;

namespace screen {

void saveFrame(uint8_t *dst) { memcpy(dst, display.*bufMember(BufTag()), FRAME_BYTES); }
void restoreFrame(const uint8_t *src) { memcpy(display.*bufMember(BufTag()), src, FRAME_BYTES); }

void begin() {
  display.init(0, displayFullInit, 2, true);
  display.setFullWindow();
  display.setTextWrap(false);
}

void show(bool full) { display.display(!full); }

static void textBox(Adafruit_GFX &g, const char *text, const GFXfont *font, int16_t &w) {
  int16_t x1, y1;
  uint16_t tw, th;
  g.setFont(font);
  g.getTextBounds(text, 0, 0, &x1, &y1, &tw, &th);
  w = tw + x1;
}

void centered(const char *text, int16_t baselineY, const GFXfont *font, uint16_t color) {
  int16_t x1, y1;
  uint16_t tw, th;
  display.setFont(font);
  display.getTextBounds(text, 0, 0, &x1, &y1, &tw, &th);
  display.setTextColor(color);
  display.setCursor((DISPLAY_WIDTH - (int16_t)tw) / 2 - x1, baselineY);
  display.print(text);
}

void rightAligned(const char *text, int16_t rightX, int16_t baselineY, const GFXfont *font, uint16_t color) {
  int16_t w;
  textBox(display, text, font, w);
  display.setTextColor(color);
  display.setCursor(rightX - w, baselineY);
  display.print(text);
}

// ---------------------------------------------------------------- boot logo

static uint32_t rngState;
static uint32_t rnd(uint32_t n) {
  rngState = rngState * 1664525u + 1013904223u;
  return (rngState >> 8) % n;
}

static void canvasCentered(GFXcanvas1 &c, const char *text, int16_t baselineY, const GFXfont *font) {
  int16_t x1, y1;
  uint16_t tw, th;
  c.setFont(font);
  c.getTextBounds(text, 0, 0, &x1, &y1, &tw, &th);
  c.setCursor((DISPLAY_WIDTH - (int16_t)tw) / 2 - x1, baselineY);
  c.print(text);
}

static void shiftRows(GFXcanvas1 &c, int16_t y0, int16_t h, int16_t dx) {
  static bool row[DISPLAY_WIDTH];
  for (int16_t y = y0; y < y0 + h && y < DISPLAY_HEIGHT; y++) {
    for (int16_t x = 0; x < DISPLAY_WIDTH; x++) row[x] = c.getPixel(x, y);
    for (int16_t x = 0; x < DISPLAY_WIDTH; x++)
      c.drawPixel((x + dx + DISPLAY_WIDTH) % DISPLAY_WIDTH, y, row[x]);
  }
}

static void invertBand(GFXcanvas1 &c, int16_t x0, int16_t y0, int16_t w, int16_t h) {
  for (int16_t y = y0; y < y0 + h; y++)
    for (int16_t x = x0; x < x0 + w; x++) c.drawPixel(x, y, !c.getPixel(x, y));
}

// intensity 0 = clean, higher = more corrupted
static void drawLogoFrame(GFXcanvas1 &c, uint8_t intensity, uint32_t seed) {
  rngState = seed;
  c.fillScreen(0);
  c.setTextColor(1);
  canvasCentered(c, "THE", 62, &FreeMonoBold12pt7b);
  canvasCentered(c, "LAST", 104, &FreeSansBold18pt7b);
  canvasCentered(c, "GLITCH", 146, &FreeSansBold18pt7b);

  // Signature tear through "GLITCH" that stays in the final frame.
  shiftRows(c, 126, 5, 4);
  shiftRows(c, 136, 3, -3);

  for (uint8_t i = 0; i < intensity * 3; i++)
    shiftRows(c, 40 + rnd(115), 2 + rnd(9), (int16_t)rnd(intensity * 12 + 1) - intensity * 6);
  for (uint8_t i = 0; i < intensity; i++)
    invertBand(c, rnd(120), 40 + rnd(115), 40 + rnd(80), 2 + rnd(4));
  for (uint8_t i = 0; i < intensity * 12; i++)
    c.fillRect(rnd(200), 30 + rnd(140), 1 + rnd(4), 1 + rnd(3), rnd(2));

  // Scanline accents
  for (int16_t x = 30; x < 170; x += 2) c.drawPixel(x, 160, 1);
  c.setFont(nullptr);
  c.setTextSize(1);
  const char *tag = "POCKET  CONSOLE";
  c.setCursor((DISPLAY_WIDTH - 15 * 6) / 2, 172);
  c.print(tag);
}

void bootLogo() {
  GFXcanvas1 *c = new GFXcanvas1(DISPLAY_WIDTH, DISPLAY_HEIGHT);
  if (!c) return;
  static const uint8_t frames[] = {3, 5, 0};
  for (uint8_t f = 0; f < sizeof(frames); f++) {
    drawLogoFrame(*c, frames[f], 0xC0FFEEu + f * 7919u);
    display.fillScreen(WHITE);
    display.drawBitmap(0, 0, c->getBuffer(), DISPLAY_WIDTH, DISPLAY_HEIGHT, BLACK);
    show(f == 0);  // full refresh first to clean the panel, then fast partials
  }
  delete c;
}

void bootNote(const char *text) {
  int16_t w = strlen(text) * 6 + 12;
  display.fillRect((DISPLAY_WIDTH - w) / 2, 180, w, 14, GxEPD_WHITE);
  display.drawRect((DISPLAY_WIDTH - w) / 2, 180, w, 14, GxEPD_BLACK);
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor((DISPLAY_WIDTH - w) / 2 + 6, 183);
  display.print(text);
  show(false);
}

// --------------------------------------------------------------------- menu

static void smallText(int16_t x, int16_t y, const char *s, uint16_t color = BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(color);
  display.setCursor(x, y);
  display.print(s);
}

void menu(const char *const *items, uint8_t count, uint8_t selected, const uint32_t *best) {
  display.fillScreen(WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, BLACK);
  centered("THE LAST GLITCH", 18, &FreeMonoBold9pt7b, WHITE);
  // little glitch nicks in the header bar
  display.fillRect(12, 4, 6, 2, WHITE);
  display.fillRect(178, 20, 9, 2, WHITE);

  // Up to 5 rows are visible; the list scrolls to keep the selection shown.
  const uint8_t VISIBLE = 5;
  const int16_t top = count >= VISIBLE ? 32 : 36;
  const int16_t rowH = count >= VISIBLE ? 27 : (count > 3 ? 28 : 30);
  uint8_t shown = count < VISIBLE ? count : VISIBLE;
  uint8_t first = selected >= shown ? selected - shown + 1 : 0;
  for (uint8_t r = 0; r < shown; r++) {
    uint8_t i = first + r;
    int16_t y = top + r * rowH;
    bool sel = i == selected;
    uint16_t fg = sel ? WHITE : BLACK;
    if (sel) display.fillRoundRect(6, y, count > shown ? 184 : 188, rowH - 2, 4, BLACK);
    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(fg);
    display.setCursor(16, y + rowH / 2 + 5);
    display.print(items[i]);
    if (best && best[i]) {
      char buf[16];
      snprintf(buf, sizeof(buf), "HI %lu", (unsigned long)best[i]);
      smallText(186 - strlen(buf) * 6, y + rowH / 2 - 4, buf, fg);
    }
  }
  if (count > shown) {  // side scrollbar: track + thumb showing the visible part
    const int16_t tx = DISPLAY_WIDTH - 4, ty = top, th = shown * rowH - 2;
    for (int16_t y = ty; y < ty + th; y += 2) display.drawPixel(tx + 1, y, BLACK);
    int16_t thumbH = max<int16_t>(10, th * shown / count);
    int16_t thumbY = ty + (int32_t)(th - thumbH) * first / (count - shown);
    display.fillRoundRect(tx, thumbY, 3, thumbH, 1, BLACK);
  }

  // Battery: large icon with fill level, percentage, and USB/charging state.
  display.drawFastHLine(0, 170, DISPLAY_WIDTH, BLACK);
  uint8_t pct = hw::batteryPercent();
  bool usb = hw::usbPlugged(), chg = hw::charging();
  const int16_t bx = 4, by = 177, bw = 38, bh = 19;
  display.drawRoundRect(bx, by, bw, bh, 3, BLACK);
  display.drawRoundRect(bx + 1, by + 1, bw - 2, bh - 2, 2, BLACK);
  display.fillRect(bx + bw, by + 6, 3, 7, BLACK);  // terminal nub
  int16_t fillW = ((bw - 6) * pct + 50) / 100;
  display.fillRect(bx + 3, by + 3, fillW, bh - 6, BLACK);
  if (usb) {  // lightning bolt in a white window over the fill
    int16_t cx = bx + bw / 2;
    display.fillRect(cx - 7, by + 2, 14, bh - 4, WHITE);
    display.fillTriangle(cx + 3, by + 3, cx - 5, by + 10, cx + 1, by + 10, BLACK);
    display.fillTriangle(cx - 1, by + 8, cx + 5, by + 8, cx - 3, by + 16, BLACK);
  }
  char buf[8];
  snprintf(buf, sizeof(buf), "%u%%", pct);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(BLACK);
  display.setCursor(bx + bw + 8, 192);
  display.print(buf);
  // right side: state on top (small), battery voltage below (bold)
  const char *st = chg ? "CHARGING" : (usb ? "FULL" : "BATTERY");
  smallText(DISPLAY_WIDTH - 4 - strlen(st) * 6, 175, st);
  uint16_t mv = hw::batteryMilliVolts();
  snprintf(buf, sizeof(buf), "%u.%02uV", mv / 1000, (mv % 1000) / 10);
  rightAligned(buf, DISPLAY_WIDTH - 4, 196, &FreeMonoBold9pt7b);
  show();
}

void list(const char *title, const char *const *items, uint8_t count, uint8_t selected,
          const char *leftHint, const char *rightHint) {
  display.fillScreen(WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, BLACK);
  centered(title, 18, &FreeMonoBold9pt7b, WHITE);
  const uint8_t VISIBLE = 5;
  const int16_t top = 32, rowH = 28;
  uint8_t shown = count < VISIBLE ? count : VISIBLE;
  uint8_t first = selected >= shown ? selected - shown + 1 : 0;
  bool scroll = count > shown;
  int16_t w = scroll ? 184 : 192;
  for (uint8_t r = 0; r < shown; r++) {
    uint8_t i = first + r;
    int16_t y = top + r * rowH;
    bool sel = i == selected;
    if (sel) display.fillRoundRect(4, y, w, rowH - 4, 5, BLACK);
    else display.drawRoundRect(4, y, w, rowH - 4, 5, BLACK);
    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(sel ? WHITE : BLACK);
    display.setCursor(12, y + 17);
    display.print(items[i]);
  }
  if (scroll) {
    const int16_t tx = DISPLAY_WIDTH - 5, th = shown * rowH - 4;
    for (int16_t y = top; y < top + th; y += 2) display.drawPixel(tx + 1, y, BLACK);
    int16_t thumbH = max<int16_t>(10, th * shown / count);
    int16_t thumbY = top + (int32_t)(th - thumbH) * first / (count - shown);
    display.fillRoundRect(tx, thumbY, 3, thumbH, 1, BLACK);
  }
  display.drawFastHLine(0, 178, DISPLAY_WIDTH, BLACK);
  smallText(4, 186, leftHint);
  smallText(DISPLAY_WIDTH - 4 - (int16_t)strlen(rightHint) * 6, 186, rightHint);
  show();
}

void message(const char *title, const char *l1, const char *l2, const char *l3, const char *l4) {
  display.fillScreen(WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, BLACK);
  centered(title, 18, &FreeMonoBold9pt7b, WHITE);
  if (!l3 && !l4) {
    if (l1) centered(l1, 90, &FreeMonoBold9pt7b);
    if (l2) centered(l2, 116, &FreeMonoBold9pt7b);
  } else {
    const char *ls[4] = {l1, l2, l3, l4};
    for (uint8_t i = 0; i < 4; i++)
      if (ls[i]) centered(ls[i], 62 + i * 28, &FreeMonoBold9pt7b);
  }
  display.drawFastHLine(0, 178, DISPLAY_WIDTH, BLACK);
  smallText(4, 186, "press a button");
  show();
}

void modeSelect(const char *game, const char *const *modes, uint8_t count, uint8_t selected,
                const char *leftHint, const char *rightHint) {
  display.fillScreen(WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, BLACK);
  centered(game, 18, &FreeMonoBold9pt7b, WHITE);
  display.fillRect(150, 4, 10, 2, WHITE);  // glitch nick
  const int16_t rowH = count > 2 ? 36 : 40;
  const int16_t top = count > 2 ? 34 : 60;
  for (uint8_t i = 0; i < count; i++) {
    int16_t y = top + i * rowH;
    bool sel = i == selected;
    if (sel) display.fillRoundRect(20, y, 160, rowH - 6, 5, BLACK);
    else display.drawRoundRect(20, y, 160, rowH - 6, 5, BLACK);
    centered(modes[i], y + (rowH - 6) / 2 + 5, &FreeMonoBold9pt7b, sel ? WHITE : BLACK);
  }
  display.drawFastHLine(0, 180, DISPLAY_WIDTH, BLACK);
  smallText(4, 187, leftHint);
  smallText(DISPLAY_WIDTH - 4 - (int16_t)strlen(rightHint) * 6, 187, rightHint);
  show();
}

void gameOver(const char *game, uint32_t score, uint32_t best, bool newBest, const char *status) {
  char buf[24];
  display.fillScreen(WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 98, BLACK);
  centered("GAME", 44, &FreeSansBold18pt7b, WHITE);
  centered("OVER", 84, &FreeSansBold18pt7b, WHITE);
  display.fillRect(0, 60, 40, 3, WHITE);  // glitch tear
  display.fillRect(150, 70, 50, 2, WHITE);
  if (status) {
    centered(status, 132, &FreeMonoBold9pt7b);
  } else {
  snprintf(buf, sizeof(buf), "SCORE %lu", (unsigned long)score);
  centered(buf, 122, &FreeMonoBold9pt7b);
  if (newBest) centered("NEW BEST!", 144, &FreeMonoBold9pt7b);
  else {
    snprintf(buf, sizeof(buf), "BEST %lu", (unsigned long)best);
    centered(buf, 144, &FreeMonoBold9pt7b);
  }
  }
  smallText(30, 168, "MENU   play again");
  smallText(30, 182, "BACK   main menu");
  show();
}

}  // namespace screen
