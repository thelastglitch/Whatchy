// Watch face and the date/time editor.
#include "screen.h"
#include "hw.h"
#include "clock.h"
#include "alarms.h"
#include "esp_sleep.h"
#include <Preferences.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeMonoBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include "DSEG7_Classic_Bold_53.h"   // after screen.h: one shared copy

static const char *const DAYS[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
static const char *const MONTHS[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                       "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

// Battery level icon, 44x22 (bolt while USB is plugged in).
static void batteryIcon(int16_t x, int16_t y) {
  uint8_t pct = hw::batteryPercent();
  display.drawRoundRect(x, y, 44, 22, 4, GxEPD_BLACK);
  display.drawRoundRect(x + 1, y + 1, 42, 20, 3, GxEPD_BLACK);
  display.fillRect(x + 44, y + 7, 4, 8, GxEPD_BLACK);
  display.fillRect(x + 4, y + 4, (36 * pct + 50) / 100, 14, GxEPD_BLACK);
  if (hw::usbPlugged()) {  // lightning bolt
    int16_t cx = x + 22;
    display.fillRect(cx - 8, y + 2, 16, 18, GxEPD_WHITE);
    display.fillTriangle(cx + 3, y + 3, cx - 5, y + 11, cx + 1, y + 11, GxEPD_BLACK);
    display.fillTriangle(cx - 1, y + 10, cx + 5, y + 10, cx - 3, y + 19, GxEPD_BLACK);
  }
}

// The time drawn through a 1-bit canvas with rows torn sideways, an inverted
// band and some noise: one "glitch" frame shown before the clean time.
// strength: 3 = heavy ... 1 = light
static void drawGlitchedTime(const char *text, int16_t top, uint32_t seed, uint8_t strength) {
  const int16_t H = 64;
  GFXcanvas1 *c = new GFXcanvas1(DISPLAY_WIDTH, H);
  if (!c) return;
  c->fillScreen(0);
  c->setFont(&DSEG7_Classic_Bold_53);
  c->setTextColor(1);  // 1 = ink on a canvas
  int16_t x1, y1; uint16_t w, h;
  c->getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
  c->setCursor((DISPLAY_WIDTH - (int16_t)w) / 2 - x1, 58);
  c->print(text);
  uint32_t r = seed * 2654435761u + 1;
  auto rnd = [&](uint32_t n) { r = r * 1664525u + 1013904223u; return (r >> 8) % n; };
  static bool row[DISPLAY_WIDTH];
  for (uint8_t band = 0; band < 2 + strength * 2; band++) {  // tear bands of rows sideways
    int16_t y0 = rnd(H - 6), bh = 2 + rnd(7), dx = (int16_t)rnd(strength * 8 + 1) - strength * 4;
    for (int16_t y = y0; y < y0 + bh && y < H; y++) {
      for (int16_t x = 0; x < DISPLAY_WIDTH; x++) row[x] = c->getPixel(x, y);
      for (int16_t x = 0; x < DISPLAY_WIDTH; x++) c->drawPixel((x + dx + DISPLAY_WIDTH) % DISPLAY_WIDTH, y, row[x]);
    }
  }
  for (uint8_t k = 0; k < strength; k++) {               // inverted strips
    int16_t iy = rnd(H - 8), ix = rnd(100);
    for (int16_t y = iy; y < iy + 2 + strength; y++)
      for (int16_t x = ix; x < ix + 40 + (int16_t)rnd(60); x++) c->drawPixel(x, y, !c->getPixel(x, y));
  }
  for (uint8_t i = 0; i < 10 * strength; i++) c->fillRect(rnd(DISPLAY_WIDTH), rnd(H), 1 + rnd(4), 1 + rnd(2), rnd(2));
  display.drawBitmap(0, top, c->getBuffer(), DISPLAY_WIDTH, H, GxEPD_BLACK);
  delete c;
}

// Fill a short "HH:MM" (or "7:30p", to fit beside the battery) for a local epoch time.
static void fmtAt(char *out, size_t n, int64_t epoch) {
  time_t e = (time_t)epoch;
  struct tm t;
  localtime_r(&e, &t);
  if (wclock::use24h()) snprintf(out, n, "%02d:%02d", t.tm_hour, t.tm_min);
  else snprintf(out, n, "%d:%02d%c", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, t.tm_hour < 12 ? 'a' : 'p');
}

// A small label over a value, centred on cx (beside the battery).
static void labelValue(int16_t cx, const char *label, const char *value) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(cx - (int16_t)strlen(label) * 3, 166);
  display.print(label);
  int16_t x1, y1; uint16_t w, h;
  display.setFont(&FreeMonoBold9pt7b);
  display.getTextBounds(value, 0, 0, &x1, &y1, &w, &h);
  display.setCursor(cx - (int16_t)w / 2 - x1, 192);
  display.print(value);
}

// Left of the battery: a running timer (when it ends) or stopwatch;
// right of it: the next alarm.
static void statusLines(bool set) {
  char at[12];
  int64_t end = alarms::timerEndsAt();
  bool sw = alarms::swRunning();
  if (end) {
    fmtAt(at, sizeof(at), end);
    labelValue(37, sw ? "TIMER + SW" : "TIMER", at);
  } else if (alarms::timerState() == alarms::T_PAUSE) {
    labelValue(37, sw ? "TIMER + SW" : "TIMER", "PAUSED");
  } else if (sw) {
    labelValue(37, "STOPWATCH", "ON");
  }
  int64_t al = set ? alarms::nextAlarmAt() : 0;
  if (al) { fmtAt(at, sizeof(at), al); labelValue(163, "ALARM", at); }
}

namespace screen {

void fmtError(char *out, size_t n, int32_t ms) {
  int32_t a = ms < 0 ? -ms : ms;
  char sign = ms < 0 ? '-' : '+';
  if (a >= 1000000000) snprintf(out, n, "RESET");                       // clock had been unset
  else if (a < 9950) snprintf(out, n, "%c%ld.%lds", sign, (long)((a + 50) / 1000), (long)((a + 50) / 100 % 10));
  else if (a < 600000) snprintf(out, n, "%c%lds", sign, (long)((a + 500) / 1000));
  else if (a < 86400000) snprintf(out, n, "%c%ldm", sign, (long)(a / 60000));
  else snprintf(out, n, "%c%ldd", sign, (long)(a / 86400000));
}

// How long ago, in whole units: "JUST NOW", "25 MIN AGO", "4 HOURS AGO", "2 DAYS AGO".
static void fmtAgo(char *out, size_t n, int64_t secs) {
  if (secs < 0) secs = 0;
  if (secs < 60) { snprintf(out, n, "JUST NOW"); return; }
  if (secs < 3600) { snprintf(out, n, "%ld MIN AGO", (long)(secs / 60)); return; }
  bool days = secs >= 86400;
  long whole = (long)(secs / (days ? 86400 : 3600));
  snprintf(out, n, "%ld %s%s AGO", whole, days ? "DAY" : "HOUR", whole == 1 ? "" : "S");
}

static void syncLine(char *out, size_t n) {
  wclock::SyncInfo si = wclock::lastSync();
  if (!si.when) { snprintf(out, n, "NOT SYNCED YET"); return; }
  char when[24];
  fmtAgo(when, sizeof(when), (int64_t)time(nullptr) - si.when);
  if (!si.ok) { snprintf(out, n, "SYNC FAILED %s", when); return; }
  snprintf(out, n, "SYNCED %s", when);
}

static void drawFace(const struct tm &t, uint8_t glitch) {  // glitch: 0 none, 1..3
  bool set = wclock::isSet();
  bool h24 = wclock::use24h();
  display.fillScreen(GxEPD_WHITE);

  // date
  char b[24];
  if (set) snprintf(b, sizeof(b), "%s %d %s", DAYS[t.tm_wday], t.tm_mday, MONTHS[t.tm_mon]);
  else snprintf(b, sizeof(b), "SET THE TIME");
  centered(b, 34, &FreeMonoBold12pt7b);
  display.fillRect(20, 44, 160, 2, GxEPD_BLACK);
  display.fillRect(20 + (t.tm_min * 7) % 120, 44, 18, 2, GxEPD_WHITE);  // a little glitch

  // time
  int hour = t.tm_hour;
  if (!h24) { hour %= 12; if (!hour) hour = 12; }
  if (set) snprintf(b, sizeof(b), h24 ? "%02d:%02d" : "%d:%02d", hour, t.tm_min);
  else snprintf(b, sizeof(b), "--:--");
  if (glitch) drawGlitchedTime(b, 60, t.tm_hour * 60 + t.tm_min + glitch * 7919, glitch);
  else {
    centered(b, 118, &DSEG7_Classic_Bold_53);
    int16_t ty = 72 + (t.tm_min * 13) % 40;            // resting tears, moving each minute
    display.fillRect(10, ty, 180, 2, GxEPD_WHITE);
    display.fillRect(60 + (t.tm_min * 11) % 80, ty + 9, 30, 1, GxEPD_WHITE);
  }
  if (!h24 && set) rightAligned(t.tm_hour < 12 ? "AM" : "PM", DISPLAY_WIDTH - 4, 62, &FreeMonoBold12pt7b);

  // when the time was last synced from the internet
  char sl[48];
  syncLine(sl, sizeof(sl));
  smallText((DISPLAY_WIDTH - (int16_t)strlen(sl) * 6) / 2, 126, sl);

  // brand and battery
  centered("THE LAST GLITCH", 148, &FreeMonoBold9pt7b);
  display.fillRect(18 + (t.tm_min * 5) % 140, 141, 14, 2, GxEPD_WHITE);
  display.drawFastHLine(0, 158, DISPLAY_WIDTH, GxEPD_BLACK);
  batteryIcon((DISPLAY_WIDTH - 48) / 2, 168);
  statusLines(set);
}

// ------------------------------------------------------------- analog face

bool analogFace() {
  Preferences p;
  p.begin("clock", true);
  bool v = p.getBool("analog", false);
  p.end();
  return v;
}

bool glitchOn() {
  Preferences p;
  p.begin("clock", true);
  bool v = p.getBool("glitch", true);
  p.end();
  return v;
}

void setGlitchOn(bool on) {
  Preferences p;
  p.begin("clock", false);
  p.putBool("glitch", on);
  p.end();
}

void setAnalogFace(bool on) {
  Preferences p;
  p.begin("clock", false);
  p.putBool("analog", on);
  p.end();
}

static const int16_t ACX = 100, ACY = 100;   // dial centre

// A tapered hand: wide at the centre (tail behind it), narrow at the tip.
static void hand(float deg, float len, float w, float tail, uint16_t c) {
  float a = deg * (float)M_PI / 180.0f;
  float dx = sinf(a), dy = -cosf(a);      // along the hand (0 deg = 12 o'clock)
  float px = -dy, py = dx;                // across it
  float bx = ACX - dx * tail, by = ACY - dy * tail;
  float tx = ACX + dx * len, ty = ACY + dy * len;
  float tw = w * 0.35f;
  int16_t x0 = bx + px * w, y0 = by + py * w, x1 = bx - px * w, y1 = by - py * w;
  int16_t x2 = tx - px * tw, y2 = ty - py * tw, x3 = tx + px * tw, y3 = ty + py * tw;
  display.fillTriangle(x0, y0, x1, y1, x2, y2, c);
  display.fillTriangle(x0, y0, x2, y2, x3, y3, c);
}

// Sync status for the analog face: two arrows chasing round a circle, with a
// tick if the clock was set from the internet in the last 24 hours, else a cross.
static void arcArrow(int16_t cx, int16_t cy, int16_t r, float from, float to) {  // degrees, clockwise from 12
  for (float d = from; d <= to; d += 2) {
    float a = d * (float)M_PI / 180.0f;
    for (float rr = r - 1; rr <= r + 1; rr += 0.5f)
      display.drawPixel(cx + (int16_t)lroundf(rr * sinf(a)), cy - (int16_t)lroundf(rr * cosf(a)), GxEPD_BLACK);
  }
  float a = to * (float)M_PI / 180.0f;
  float px = cx + r * sinf(a), py = cy - r * cosf(a);
  float tx = cosf(a), ty = sinf(a);   // clockwise direction
  float nx = sinf(a), ny = -cosf(a);  // outwards
  display.fillTriangle(px + tx * 5, py + ty * 5, px - tx * 2 + nx * 5, py - ty * 2 + ny * 5,
                       px - tx * 2 - nx * 5, py - ty * 2 - ny * 5, GxEPD_BLACK);
}

static void syncIcon(int16_t cx, int16_t cy) {
  wclock::SyncInfo si = wclock::lastSync();
  bool fresh = si.goodWhen && (int64_t)time(nullptr) - si.goodWhen <= 86400;
  const int16_t R = 11;
  arcArrow(cx, cy, R, 200, 335);
  arcArrow(cx, cy, R, 20, 155);
  for (int8_t o = -1; o <= 1; o++) {
    if (fresh) {  // tick
      display.drawLine(cx - 5, cy + o, cx - 2, cy + 3 + o, GxEPD_BLACK);
      display.drawLine(cx - 2, cy + 3 + o, cx + 5, cy - 4 + o, GxEPD_BLACK);
    } else {      // cross
      display.drawLine(cx - 4 + o, cy - 4, cx + 4 + o, cy + 4, GxEPD_BLACK);
      display.drawLine(cx + 4 + o, cy - 4, cx - 4 + o, cy + 4, GxEPD_BLACK);
    }
  }
}

static void drawAnalog(const struct tm &t) {
  bool set = wclock::isSet();
  display.fillScreen(GxEPD_WHITE);
  display.drawCircle(ACX, ACY, 98, GxEPD_BLACK);
  display.drawCircle(ACX, ACY, 97, GxEPD_BLACK);
  for (uint8_t i = 0; i < 60; i++) {  // minute marks; thick bars at the hours
    float a = i * 6 * (float)M_PI / 180.0f, sx = sinf(a), cy = -cosf(a);
    if (i % 5 == 0) {
      for (int8_t o = -1; o <= 1; o++)  // 3 px wide
        display.drawLine(ACX + sx * 84 - cy * o, ACY + cy * 84 + sx * o,
                         ACX + sx * 94 - cy * o, ACY + cy * 94 + sx * o, GxEPD_BLACK);
    } else {
      display.fillRect(ACX + sx * 92 - 1, ACY + cy * 92 - 1, 2, 2, GxEPD_BLACK);
    }
  }
  centered("12", 42, &FreeSansBold18pt7b);
  centered("6", 182, &FreeSansBold18pt7b);
  display.setFont(&FreeSansBold18pt7b);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(20, 113);
  display.print("9");
  // "3" balances the "9"; the date and battery sit in the corners outside the dial
  {
    int16_t x1, y1; uint16_t w, h;
    display.getTextBounds("3", 0, 0, &x1, &y1, &w, &h);
    display.setCursor(180 - (int16_t)w - x1, 113);
    display.print("3");
  }
  char b[24];
  if (set) {
    // weekday top-left and day of month top-right, each in a box (the corners
    // outside the dial hold about 38x22 px)
    for (uint8_t k = 0; k < 2; k++) {
      int16_t x0 = k == 0 ? 0 : 162;
      display.drawRect(x0, 0, 38, 22, GxEPD_BLACK);
      display.drawRect(x0 + 1, 1, 36, 20, GxEPD_BLACK);
      if (k == 0) { snprintf(b, sizeof(b), "%s", DAYS[t.tm_wday]); display.setFont(&FreeMonoBold9pt7b); }
      else { snprintf(b, sizeof(b), "%d", t.tm_mday); display.setFont(&FreeMonoBold12pt7b); }
      int16_t x1, y1; uint16_t w, h;
      display.getTextBounds(b, 0, 0, &x1, &y1, &w, &h);
      display.setCursor(x0 + 19 - (int16_t)w / 2 - x1, 11 - (int16_t)h / 2 - y1);
      display.print(b);
    }
  }
  // the brand under the 12: the small 6x8 font, drawn twice 1 px apart (bold)
  for (int8_t o = 0; o <= 1; o++) smallText(ACX - 45 + o, 58, "THE LAST GLITCH");
  display.fillRect(ACX - 30 + (t.tm_min * 7) % 50, 68, 12, 1, GxEPD_BLACK);  // a little glitch
  syncIcon(15, 185);
  // battery in the bottom-right corner, larger
  int16_t bx = 162, by = 183;
  uint8_t pct = hw::batteryPercent();
  display.drawRect(bx, by, 34, 17, GxEPD_BLACK);
  display.drawRect(bx + 1, by + 1, 32, 15, GxEPD_BLACK);
  display.fillRect(bx + 34, by + 5, 3, 7, GxEPD_BLACK);
  display.fillRect(bx + 3, by + 3, (28 * pct + 50) / 100, 11, GxEPD_BLACK);
  if (hw::usbPlugged()) {  // a white bolt with a black edge
    int16_t cx = bx + 17, cy = by + 8;
    display.fillTriangle(cx + 3, cy - 7, cx - 5, cy + 1, cx + 1, cy + 1, GxEPD_WHITE);
    display.fillTriangle(cx - 1, cy - 1, cx + 5, cy - 1, cx - 3, cy + 7, GxEPD_WHITE);
    display.drawLine(cx + 3, cy - 7, cx - 5, cy + 1, GxEPD_BLACK);
    display.drawLine(cx + 5, cy - 1, cx - 3, cy + 7, GxEPD_BLACK);
  }
  // the next alarm / running timer under the centre
  char line[32] = "", at[12];
  int64_t end = alarms::timerEndsAt();
  if (end) { fmtAt(at, sizeof(at), end); snprintf(line, sizeof(line), "TMR %s", at); }
  else if (alarms::swRunning()) snprintf(line, sizeof(line), "SW ON");
  int64_t al = set ? alarms::nextAlarmAt() : 0;
  if (al) {
    fmtAt(at, sizeof(at), al);
    size_t l = strlen(line);
    snprintf(line + l, sizeof(line) - l, "%sALM %s", l ? "  " : "", at);
  }
  if (!set) snprintf(line, sizeof(line), "SET THE TIME");
  if (line[0]) smallText(ACX - (int16_t)strlen(line) * 3, 132, line);
  // hands (10:10 when the time is not set), white edges so they read over the marks
  float mDeg = set ? t.tm_min * 6.0f : 60.0f;
  float hDeg = set ? (t.tm_hour % 12) * 30.0f + t.tm_min * 0.5f : 305.0f;
  hand(hDeg, 54, 7, 14, GxEPD_WHITE);
  hand(mDeg, 84, 5.5f, 16, GxEPD_WHITE);
  hand(hDeg, 52, 5, 12, GxEPD_BLACK);
  hand(mDeg, 82, 3.5f, 14, GxEPD_BLACK);
  display.fillCircle(ACX, ACY, 7, GxEPD_BLACK);
  display.fillCircle(ACX, ACY, 2, GxEPD_WHITE);
}

// Glitch frame for the analog face: bands of rows torn sideways (in whole
// bytes of the frame buffer) and a few inverted strips.
static void tearFrame(uint32_t seed, uint8_t strength) {
  static uint8_t f[FRAME_BYTES];
  const uint8_t RB = DISPLAY_WIDTH / 8;   // bytes per row
  saveFrame(f);
  uint32_t r = seed * 2654435761u + 1;
  auto rnd = [&](uint32_t n) { r = r * 1664525u + 1013904223u; return (r >> 8) % n; };
  uint8_t row[RB];
  for (uint8_t band = 0; band < 2 + strength * 2; band++) {
    int16_t y0 = 10 + rnd(170), bh = 2 + rnd(8), dx = 1 + rnd(strength);
    if (rnd(2)) dx = RB - dx;
    for (int16_t y = y0; y < y0 + bh && y < DISPLAY_HEIGHT; y++) {
      memcpy(row, f + y * RB, RB);
      for (uint8_t x = 0; x < RB; x++) f[y * RB + (x + dx) % RB] = row[x];
    }
  }
  for (uint8_t k = 0; k < strength; k++) {
    int16_t y0 = 10 + rnd(170), x0 = rnd(RB - 6), w = 3 + rnd(6);
    for (int16_t y = y0; y < y0 + 2 + strength && y < DISPLAY_HEIGHT; y++)
      for (int16_t x = x0; x < x0 + w && x < RB; x++) f[y * RB + x] ^= 0xFF;
  }
  restoreFrame(f);
}

void watchFace(bool full, bool animate) {
  struct tm t;
  wclock::now(t);
  if (!glitchOn()) animate = false;  // Settings > WATCH FACE > GLITCH: saves about a third of the battery
  if (analogFace()) {
    if (animate && !full) {
      for (uint8_t g = 3; g >= 1; g--) {
        drawAnalog(t);
        tearFrame(t.tm_hour * 60 + t.tm_min + g * 7919, g);
        show(false);
      }
    }
    drawAnalog(t);
    show(full);
    return;
  }
  if (animate && !full) {  // minute change: heavy, medium, light glitch, then clean
    for (uint8_t g = 3; g >= 1; g--) {
      drawFace(t, g);
      show(false);
    }
  }
  drawFace(t, 0);
  show(full);
}

// ----------------------------------------------------------- time editor

static int daysIn(int month, int year) {  // month 0..11
  static const uint8_t D[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month == 1 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) return 29;
  return D[month];
}

bool editTimeZone() {
  int16_t tz = wclock::tzMinutes();
  for (;;) {
    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
    centered("TIME ZONE", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
    char b[16];
    snprintf(b, sizeof(b), "UTC%c%d:%02d", tz < 0 ? '-' : '+', abs(tz) / 60, abs(tz) % 60);
    display.fillRoundRect(20, 70, 160, 44, 6, GxEPD_BLACK);
    centered(b, 101, &FreeSansBold18pt7b, GxEPD_WHITE);
    smallText(14, 134, "Saving shifts the clock by the");
    smallText(14, 146, "difference. Used by time sync.");
    display.drawFastHLine(0, 166, DISPLAY_WIDTH, GxEPD_BLACK);
    smallText(4, 172, "UP/DOWN +/- 30 min");
    smallText(4, 186, "MENU save   BACK cancel");
    show(false);
    input::refresh();
    uint8_t h = input::held();
    if ((h == BTN_UP || h == BTN_DOWN) && input::heldFor(h) >= 400) {
      tz += h == BTN_UP ? 30 : -30;
      tz = constrain(tz, -12 * 60, 14 * 60);
      continue;
    }
    uint8_t ev = input::wait(60000);
    if (!ev || (ev & BTN_BACK)) return false;
    if (ev & BTN_UP) tz += 30;
    if (ev & BTN_DOWN) tz -= 30;
    tz = constrain(tz, -12 * 60, 14 * 60);
    if (ev & BTN_MENU) { wclock::changeTimeZone(tz); return true; }  // shifts the clock too
  }
}

// Daily auto-sync time: OFF or 00:00..23:45 in 15-minute steps.
bool editAutoSync() {
  int16_t m = wclock::autoSyncMinute();
  for (;;) {
    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
    centered("AUTO SYNC", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
    char b[16];
    if (m < 0) snprintf(b, sizeof(b), "OFF");
    else snprintf(b, sizeof(b), "%02d:%02d", m / 60, m % 60);
    display.fillRoundRect(30, 70, 140, 44, 6, GxEPD_BLACK);
    centered(b, 101, &FreeSansBold18pt7b, GxEPD_WHITE);
    smallText(14, 134, "Internet time sync once a day");
    smallText(14, 146, "at this time (needs Wi-Fi).");
    display.drawFastHLine(0, 166, DISPLAY_WIDTH, GxEPD_BLACK);
    smallText(4, 172, "UP/DOWN +/- 15 min (or OFF)");
    smallText(4, 186, "MENU save   BACK cancel");
    show(false);
    input::refresh();
    uint8_t h = input::held();
    int8_t step = 0;
    if ((h == BTN_UP || h == BTN_DOWN) && input::heldFor(h) >= 400) step = h == BTN_UP ? 1 : -1;
    else {
      uint8_t ev = input::wait(60000);
      if (!ev || (ev & BTN_BACK)) return false;
      if (ev & BTN_MENU) { wclock::setAutoSyncMinute(m); return true; }
      if (ev & BTN_UP) step = 1;
      if (ev & BTN_DOWN) step = -1;
    }
    if (step) {  // OFF -> 00:00 -> ... -> 23:45 -> OFF
      int16_t slot = m < 0 ? -1 : m / 15;
      slot += step;
      if (slot > 95) slot = -1;
      if (slot < -1) slot = 95;
      m = slot < 0 ? -1 : slot * 15;
    }
  }
}

bool editDateTime() {
  struct tm t;
  wclock::now(t);
  if (!wclock::isSet()) { memset(&t, 0, sizeof(t)); t.tm_year = 2026 - 1900; t.tm_mday = 1; t.tm_hour = 12; }
  int v[5] = {t.tm_hour, t.tm_min, t.tm_mday, t.tm_mon + 1, t.tm_year + 1900};
  static const char *const NAMES[5] = {"HOUR", "MINUTE", "DAY", "MONTH", "YEAR"};
  uint8_t f = 0;
  for (;;) {
    // clamp
    v[0] = (v[0] + 24) % 24;
    v[1] = (v[1] + 60) % 60;
    if (v[3] < 1) v[3] = 12;
    if (v[3] > 12) v[3] = 1;
    if (v[4] < 2025) v[4] = 2099;
    if (v[4] > 2099) v[4] = 2025;
    int dim = daysIn(v[3] - 1, v[4]);
    if (v[2] < 1) v[2] = dim;
    if (v[2] > dim) v[2] = 1;

    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
    centered("SET TIME & DATE", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
    // time  HH:MM
    char b[8];
    struct Field { int16_t x, y, w, h; };
    const Field F[5] = {{38, 44, 54, 40}, {108, 44, 54, 40}, {14, 104, 44, 30}, {70, 104, 44, 30}, {126, 104, 62, 30}};
    for (uint8_t i = 0; i < 5; i++) {
      bool sel = i == f;
      if (sel) display.fillRoundRect(F[i].x, F[i].y, F[i].w, F[i].h, 5, GxEPD_BLACK);
      else display.drawRoundRect(F[i].x, F[i].y, F[i].w, F[i].h, 5, GxEPD_BLACK);
      snprintf(b, sizeof(b), i == 4 ? "%04d" : "%02d", v[i]);
      const GFXfont *font = i < 2 ? &FreeSansBold18pt7b : &FreeMonoBold12pt7b;
      int16_t x1, y1; uint16_t w, h;
      display.setFont(font);
      display.getTextBounds(b, 0, 0, &x1, &y1, &w, &h);
      display.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
      display.setCursor(F[i].x + (F[i].w - (int16_t)w) / 2 - x1, F[i].y + (F[i].h + (int16_t)h) / 2);
      display.print(b);
    }
    display.fillRect(98, 56, 4, 4, GxEPD_BLACK);  // colon
    display.fillRect(98, 70, 4, 4, GxEPD_BLACK);
    smallText(58, 124, "/");
    smallText(116, 124, "/");
    char hint[32];
    snprintf(hint, sizeof(hint), "editing: %s", NAMES[f]);
    smallText((DISPLAY_WIDTH - (int16_t)strlen(hint) * 6) / 2, 146, hint);
    display.drawFastHLine(0, 166, DISPLAY_WIDTH, GxEPD_BLACK);
    smallText(4, 172, "UP/DOWN change  MENU next");
    smallText(4, 186, f == 4 ? "MENU on YEAR saves" : "BACK previous / cancel");
    show(false);

    // holding UP/DOWN keeps stepping (one step per screen update)
    input::refresh();
    uint8_t h = input::held();
    if ((h == BTN_UP || h == BTN_DOWN) && input::heldFor(h) >= 400) {
      v[f] += h == BTN_UP ? 1 : -1;
      continue;
    }
    uint8_t ev = input::wait(60000);
    if (!ev) return false;
    if (ev & (BTN_UP | BTN_DOWN)) {
      v[f] += (ev & BTN_UP) ? 1 : -1;
      continue;
    }
    if (ev & BTN_MENU) {
      if (f < 4) { f++; continue; }
      struct tm n;
      memset(&n, 0, sizeof(n));
      n.tm_hour = v[0]; n.tm_min = v[1]; n.tm_sec = 0;
      n.tm_mday = v[2]; n.tm_mon = v[3] - 1; n.tm_year = v[4] - 1900;
      wclock::set(n);
      hw::buzz(40);
      return true;
    }
    if (ev & BTN_BACK) {
      if (f == 0) return false;
      f--;
    }
  }
}

}  // namespace screen
