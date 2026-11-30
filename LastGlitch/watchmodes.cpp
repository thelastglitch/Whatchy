// Watch modes reached with the top-left button from the watch face:
//   CLOCK -> STOPWATCH -> TIMER -> ALARMS -> CLOCK
// Each mode screen stays awake (light sleep between updates) and goes back
// to the clock face after a while without a button press; the stopwatch and
// the timer keep running in the background (shown on the watch face).
#include "watchmodes.h"
#include "alarms.h"
#include "screen.h"
#include "hw.h"
#include "clock.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

namespace modes {

static const uint32_t IDLE_MS = 60000;        // nothing running: back to the clock
static const uint32_t RUN_IDLE_MS = 300000;   // something running on screen
static const uint32_t HOLD_MS = 400;
static const int32_t TIMER_STEP = 30, TIMER_MAX = 99 * 60 + 30;  // 0:30 .. 99:30

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

// Title bar with four dots showing which mode this is (clock = 0).
static void header(const char *title, uint8_t idx) {
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
  screen::centered(title, 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
  for (uint8_t i = 0; i < 4; i++) {
    int16_t x = 8 + i * 8;
    if (i == idx) display.fillCircle(x, 13, 3, GxEPD_WHITE);
    else display.drawCircle(x, 13, 2, GxEPD_WHITE);
  }
  display.fillRect(170, 20, 18, 2, GxEPD_WHITE);  // glitch nick
}

static void footer(const char *hint) {
  display.drawFastHLine(0, 180, DISPLAY_WIDTH, GxEPD_BLACK);
  smallText((DISPLAY_WIDTH - (int16_t)strlen(hint) * 6) / 2, 187, hint);
}

static void fmtMS(char *out, size_t n, uint32_t ms) {  // "MM:SS" of the minutes in this hour
  uint32_t s = ms / 1000;
  snprintf(out, n, "%02lu:%02lu", (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
}

static void fmtClock(char *out, size_t n, int64_t epoch) {
  time_t t = (time_t)epoch;
  struct tm tm;
  localtime_r(&t, &tm);
  if (wclock::use24h()) snprintf(out, n, "%02d:%02d", tm.tm_hour, tm.tm_min);
  else snprintf(out, n, "%d:%02d %s", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min,
                tm.tm_hour < 12 ? "AM" : "PM");
}

// Waits for a button, waking at the next whole second when `tick` (to update
// a running display). Returns the buttons, 0 on a tick, or 0xFF when idle long.
static uint8_t waitTick(bool tick, uint32_t sinceMs, uint32_t elapsedMs) {
  uint32_t idle = tick ? RUN_IDLE_MS : IDLE_MS;
  uint32_t passed = millis() - sinceMs;
  if (passed >= idle) return 0xFF;
  uint32_t t = idle - passed;
  if (tick) t = min<uint32_t>(t, 1000 - elapsedMs % 1000 + 5);
  uint8_t ev = input::wait(t);
  if (!ev && millis() - sinceMs >= idle) return 0xFF;
  return ev;
}

// ---------------------------------------------------------------- stopwatch

static void drawStopwatch() {
  header("STOPWATCH", 1);
  uint32_t e = alarms::swElapsedMs();
  bool run = alarms::swRunning();
  char b[24];
  if (e >= 3600000UL) {
    snprintf(b, sizeof(b), "%lu H", (unsigned long)(e / 3600000UL));
    screen::centered(b, 50, &FreeMonoBold9pt7b);
  }
  fmtMS(b, sizeof(b), e);
  screen::centered(b, 116, &DSEG7_Classic_Bold_53);
  if (!run && e) {  // stopped: hundredths too
    snprintf(b, sizeof(b), ".%02lu", (unsigned long)(e % 1000 / 10));
    screen::rightAligned(b, 194, 146, &FreeSansBold18pt7b);
    smallText(6, 134, "STOPPED");
  } else if (run) {
    smallText(6, 134, "RUNNING");
  }
  if (alarms::swLaps()) {
    uint32_t l = alarms::swLastLapMs();
    snprintf(b, sizeof(b), "LAP %u %lu:%02lu.%lu", alarms::swLaps(), (unsigned long)(l / 60000),
             (unsigned long)(l / 1000 % 60), (unsigned long)(l % 1000 / 100));
    screen::centered(b, 172, &FreeMonoBold9pt7b);
  }
  footer(run ? "BACK next MENU stop DOWN lap" : (e ? "BACK next MENU go DOWN reset" : "BACK next   MENU start"));
  screen::show(false);
}

Result stopwatch() {
  uint32_t since = millis();
  for (;;) {
    drawStopwatch();
    uint8_t ev = waitTick(alarms::swRunning(), since, alarms::swElapsedMs());
    if (ev == 0xFF) return M_IDLE;
    if (!ev) continue;  // tick
    since = millis();
    if (input::quit()) return M_QUIT;
    if (ev & BTN_BACK) return M_NEXT;
    if (ev & BTN_MENU) alarms::swStartStop();
    if (ev & BTN_DOWN) {
      if (alarms::swRunning()) alarms::swLap();
      else alarms::swReset();
    }
  }
}

// ---------------------------------------------------------------- timer

static void drawTimer() {
  header("TIMER", 2);
  alarms::TimerState st = alarms::timerState();
  uint32_t left = alarms::timerLeftMs();
  char b[24];
  // round up while running so it never shows 00:00 before the end
  uint32_t shown = st == alarms::T_SET ? left : (left + 999) / 1000 * 1000;
  if (shown >= 3600000UL) {
    snprintf(b, sizeof(b), "%lu H", (unsigned long)(shown / 3600000UL));
    screen::centered(b, 50, &FreeMonoBold9pt7b);
  }
  fmtMS(b, sizeof(b), shown);
  screen::centered(b, 116, &DSEG7_Classic_Bold_53);
  if (st == alarms::T_RUN) {
    char t[16];
    fmtClock(t, sizeof(t), alarms::timerEndsAt());
    snprintf(b, sizeof(b), "ENDS %s", t);
    screen::centered(b, 152, &FreeMonoBold9pt7b);
    footer("BACK next MENU pause DOWN stop");
  } else if (st == alarms::T_PAUSE) {
    screen::centered("PAUSED", 152, &FreeMonoBold9pt7b);
    footer("BACK next MENU go DOWN reset");
  } else {
    screen::centered("UP/DOWN: 30 sec", 152, &FreeMonoBold9pt7b);
    footer("BACK next   MENU start");
  }
  screen::show(false);
}

Result timer() {
  uint32_t since = millis();
  for (;;) {
    drawTimer();
    alarms::TimerState st = alarms::timerState();
    // holding UP/DOWN while setting keeps stepping by 5 minutes
    if (st == alarms::T_SET) {
      input::refresh();
      uint8_t h = input::held();
      if ((h == BTN_UP || h == BTN_DOWN) && input::heldFor(h) >= HOLD_MS) {
        int32_t sec = (int32_t)alarms::timerSetSec() + (h == BTN_UP ? 300 : -300);
        alarms::timerSetDuration(constrain(sec, TIMER_STEP, TIMER_MAX));
        since = millis();
        continue;
      }
    }
    uint8_t ev = waitTick(st == alarms::T_RUN, since, 1000 - alarms::timerLeftMs() % 1000);
    if (ev == 0xFF) return M_IDLE;
    if (!ev) continue;
    since = millis();
    if (input::quit()) return M_QUIT;
    if (ev & BTN_BACK) return M_NEXT;
    st = alarms::timerState();
    if (st == alarms::T_SET) {
      int32_t sec = alarms::timerSetSec();
      if (ev & BTN_UP) sec += TIMER_STEP;
      if (ev & BTN_DOWN) sec -= TIMER_STEP;
      if (sec < TIMER_STEP) sec = TIMER_MAX;   // wrap around
      if (sec > TIMER_MAX) sec = TIMER_STEP;
      alarms::timerSetDuration(sec);
      if (ev & BTN_MENU) alarms::timerStart();
    } else if (st == alarms::T_RUN) {
      if (ev & BTN_MENU) alarms::timerPause();
      else if (ev & BTN_DOWN) alarms::timerReset();
    } else {
      if (ev & BTN_MENU) alarms::timerStart();
      else if (ev & BTN_DOWN) alarms::timerReset();
    }
  }
}

// ---------------------------------------------------------------- alarms

static void fmtHM(char *out, size_t n, uint8_t h, uint8_t m) {
  if (wclock::use24h()) snprintf(out, n, "%02d:%02d", h, m);
  else snprintf(out, n, "%2d:%02d%s", h % 12 ? h % 12 : 12, m, h < 12 ? "AM" : "PM");
}

static void checkBox(int16_t x, int16_t y, bool on, uint16_t c) {
  display.drawRect(x, y, 13, 13, c);
  display.drawRect(x + 1, y + 1, 11, 11, c);
  if (on) display.fillRect(x + 4, y + 4, 5, 5, c);
}

static const uint8_t ROWS = alarms::COUNT + 1;  // + hourly chime

static void drawAlarmList(uint8_t sel) {
  header("ALARMS", 3);
  const int16_t top = 30, rowH = 24;
  for (uint8_t i = 0; i < ROWS; i++) {
    int16_t y = top + i * rowH;
    bool s = i == sel;
    uint16_t fg = s ? GxEPD_WHITE : GxEPD_BLACK;
    if (s) display.fillRoundRect(2, y, 196, rowH - 2, 4, GxEPD_BLACK);
    char b[16];
    if (i < alarms::COUNT) {
      alarms::Alarm a = alarms::get(i);
      checkBox(8, y + 5, a.on, fg);
      fmtHM(b, sizeof(b), a.hour, a.minute);
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(fg);
      display.setCursor(28, y + 16);
      display.print(b);
      const char *r = alarms::REPEAT_NAME[a.repeat];
      smallText(192 - (int16_t)strlen(r) * 6, y + 8, r, fg);
    } else {
      checkBox(8, y + 5, alarms::chime(), fg);
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(fg);
      display.setCursor(28, y + 16);
      display.print("HOURLY");
      smallText(116, y + 8, "9AM - 9PM", fg);
    }
  }
  footer("BACK next MENU edit UP/DN pick");
  screen::show(false);
}

// Edit one alarm: ON/OFF, hour, minute, repeat. MENU on OFF saves at once.
static void editAlarm(uint8_t idx) {
  alarms::Alarm a = alarms::get(idx);
  if (!a.on) a.on = true;  // opening an alarm to edit it usually means "use it"
  static const char *const NAMES[4] = {"ON/OFF", "HOUR", "MINUTE", "REPEAT"};
  uint8_t f = 0;
  for (;;) {
    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
    char b[24];
    snprintf(b, sizeof(b), "ALARM %u", idx + 1);
    screen::centered(b, 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
    struct Box { int16_t x, y, w, h; };
    const Box B[4] = {{50, 34, 100, 30}, {30, 74, 64, 44}, {106, 74, 64, 44}, {30, 128, 140, 30}};
    for (uint8_t i = 0; i < 4; i++) {
      bool s = i == f;
      if (s) display.fillRoundRect(B[i].x, B[i].y, B[i].w, B[i].h, 5, GxEPD_BLACK);
      else display.drawRoundRect(B[i].x, B[i].y, B[i].w, B[i].h, 5, GxEPD_BLACK);
      const GFXfont *font = &FreeMonoBold9pt7b;
      if (i == 0) snprintf(b, sizeof(b), "%s", a.on ? "ON" : "OFF");
      else if (i == 1) {
        if (wclock::use24h()) snprintf(b, sizeof(b), "%02d", a.hour);
        else snprintf(b, sizeof(b), "%d%s", a.hour % 12 ? a.hour % 12 : 12, a.hour < 12 ? "a" : "p");
        font = &FreeSansBold18pt7b;
      } else if (i == 2) { snprintf(b, sizeof(b), "%02d", a.minute); font = &FreeSansBold18pt7b; }
      else snprintf(b, sizeof(b), "%s", alarms::REPEAT_NAME[a.repeat]);
      int16_t x1, y1; uint16_t w, h;
      display.setFont(font);
      display.getTextBounds(b, 0, 0, &x1, &y1, &w, &h);
      display.setTextColor(s ? GxEPD_WHITE : GxEPD_BLACK);
      display.setCursor(B[i].x + (B[i].w - (int16_t)w) / 2 - x1, B[i].y + (B[i].h + (int16_t)h) / 2);
      display.print(b);
    }
    display.fillRect(98, 88, 4, 4, GxEPD_BLACK);  // colon
    display.fillRect(98, 102, 4, 4, GxEPD_BLACK);
    snprintf(b, sizeof(b), "editing: %s", NAMES[f]);
    smallText((DISPLAY_WIDTH - (int16_t)strlen(b) * 6) / 2, 166, b);
    display.drawFastHLine(0, 178, DISPLAY_WIDTH, GxEPD_BLACK);
    smallText(4, 182, "UP/DOWN change  MENU next");
    smallText(4, 192, f == 3 || !a.on ? "MENU saves  BACK back" : "BACK previous / cancel");
    screen::show(false);

    int8_t step = 0;
    input::refresh();
    uint8_t h = input::held();
    if ((h == BTN_UP || h == BTN_DOWN) && input::heldFor(h) >= HOLD_MS && (f == 1 || f == 2)) {
      step = h == BTN_UP ? (f == 2 ? 5 : 1) : (f == 2 ? -5 : -1);
    } else {
      uint8_t ev = input::wait(60000);
      if (!ev) return;
      if (ev & BTN_MENU) {
        if (f == 3 || !a.on) { alarms::set(idx, a); hw::buzz(40); return; }
        f++;
        continue;
      }
      if (ev & BTN_BACK) { if (f == 0) return; f--; continue; }
      if (ev & BTN_UP) step = 1;
      if (ev & BTN_DOWN) step = -1;
    }
    if (!step) continue;
    switch (f) {
      case 0: a.on = !a.on; break;
      case 1: a.hour = (a.hour + 24 + step) % 24; break;
      case 2: a.minute = (a.minute + 60 + step) % 60; break;
      case 3: a.repeat = (a.repeat + alarms::REPEAT_COUNT + (step > 0 ? 1 : -1)) % alarms::REPEAT_COUNT; break;
    }
  }
}

Result alarmList() {
  static uint8_t sel = 0;
  uint32_t since = millis();
  for (;;) {
    drawAlarmList(sel);
    uint8_t ev = waitTick(false, since, 0);
    if (ev == 0xFF) return M_IDLE;
    if (!ev) continue;
    since = millis();
    if (input::quit()) return M_QUIT;
    if (ev & BTN_BACK) return M_NEXT;
    if (ev & BTN_UP) sel = (sel + ROWS - 1) % ROWS;
    if (ev & BTN_DOWN) sel = (sel + 1) % ROWS;
    if (ev & BTN_MENU) {
      if (sel < alarms::COUNT) editAlarm(sel);
      else alarms::setChime(!alarms::chime());
      since = millis();
    }
  }
}

}  // namespace modes
