#include "alarms.h"
#include "hw.h"
#include "screen.h"
#include "clock.h"
#include <Preferences.h>
#include <sys/time.h>
#include "esp_rtc_time.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

namespace alarms {

const char *const REPEAT_NAME[REPEAT_COUNT] = {"ONCE", "DAILY", "MON-FRI", "SAT-SUN"};

static const uint8_t CHIME_FIRST = 9, CHIME_LAST = 21;   // 9 AM .. 9 PM, both included
static const uint8_t KIND_CHIME = COUNT;
static const uint32_t RING_MS = 60000;                   // ring for up to a minute
static const int64_t LATE_OK = 300;                      // fire up to 5 min late

int64_t monoMs() { return (int64_t)(esp_rtc_get_time_us() / 1000); }

// ------------------------------------------------------------ settings

struct Cfg {
  uint32_t magic;
  Alarm a[COUNT];
  bool chime;
};
static const uint32_t CFG_MAGIC = 0xA1A2B5E1u;
RTC_DATA_ATTR static Cfg cfg;            // cached copy of the NVS settings

static void load() {
  if (cfg.magic == CFG_MAGIC) return;
  Preferences p;
  p.begin("alarms", true);
  for (uint8_t i = 0; i < COUNT; i++) cfg.a[i] = {false, 7, 0, DAILY};
  if (p.getBytesLength("list") == sizeof(cfg.a)) p.getBytes("list", cfg.a, sizeof(cfg.a));
  cfg.chime = p.getBool("chime", false);
  p.end();
  for (uint8_t i = 0; i < COUNT; i++) {  // sanitize
    cfg.a[i].hour %= 24;
    cfg.a[i].minute %= 60;
    if (cfg.a[i].repeat >= REPEAT_COUNT) cfg.a[i].repeat = DAILY;
  }
  cfg.magic = CFG_MAGIC;
}

static void save() {
  Preferences p;
  p.begin("alarms", false);
  p.putBytes("list", cfg.a, sizeof(cfg.a));
  p.putBool("chime", cfg.chime);
  p.end();
}

Alarm get(uint8_t i) { load(); return cfg.a[i % COUNT]; }
bool chime() { load(); return cfg.chime; }

void set(uint8_t i, const Alarm &a) {
  load();
  cfg.a[i % COUNT] = a;
  save();
  replan();
}

void setChime(bool on) {
  load();
  cfg.chime = on;
  save();
  replan();
}

// ------------------------------------------------------------ planning

RTC_DATA_ATTR static int64_t nextAt = 0;     // local epoch seconds, 0 = nothing planned
RTC_DATA_ATTR static uint8_t nextKind = 0;   // alarm index, or KIND_CHIME
RTC_DATA_ATTR static bool planned = false;

static bool dayMatches(uint8_t repeat, int wday) {
  switch (repeat) {
    case WEEKDAYS: return wday >= 1 && wday <= 5;
    case WEEKENDS: return wday == 0 || wday == 6;
    default: return true;  // ONCE / DAILY
  }
}

// First time strictly after `after` that alarm a rings.
static int64_t alarmAfter(const Alarm &a, time_t after) {
  struct tm base;
  localtime_r(&after, &base);
  for (int d = 0; d <= 7; d++) {
    struct tm t = base;
    t.tm_mday += d;
    t.tm_hour = a.hour;
    t.tm_min = a.minute;
    t.tm_sec = 0;
    t.tm_isdst = 0;
    time_t at = mktime(&t);  // normalizes the day overflow and sets tm_wday
    if (at > after && dayMatches(a.repeat, t.tm_wday)) return at;
  }
  return 0;
}

static int64_t chimeAfter(time_t after) {
  time_t h = (after / 3600 + 1) * 3600;  // next whole hour (the watch keeps local time)
  for (uint8_t i = 0; i < 24; i++, h += 3600) {
    struct tm t;
    localtime_r(&h, &t);
    if (t.tm_hour >= CHIME_FIRST && t.tm_hour <= CHIME_LAST) return h;
  }
  return 0;
}

static void planAfter(time_t after) {
  load();
  nextAt = 0;
  planned = true;
  if (!wclock::isSet()) return;
  for (uint8_t i = 0; i < COUNT; i++) {
    if (!cfg.a[i].on) continue;
    int64_t at = alarmAfter(cfg.a[i], after);
    if (at && (!nextAt || at < nextAt)) { nextAt = at; nextKind = i; }
  }
  if (cfg.chime) {
    int64_t at = chimeAfter(after);
    if (at && (!nextAt || at < nextAt)) { nextAt = at; nextKind = KIND_CHIME; }  // an alarm wins a tie
  }
}

void replan() { planAfter(time(nullptr)); }

static void ensurePlanned() {
  if (!planned) replan();
  // the clock moved back a lot (set by hand): plan again
  if (nextAt && nextAt - (int64_t)time(nullptr) > 8 * 86400) replan();
}

int64_t nextAlarmAt() {
  load();
  if (!wclock::isSet()) return 0;
  time_t now = time(nullptr);
  int64_t best = 0;
  for (uint8_t i = 0; i < COUNT; i++) {
    if (!cfg.a[i].on) continue;
    int64_t at = alarmAfter(cfg.a[i], now - 1);
    if (at && (!best || at < best)) best = at;
  }
  return best;
}

// ------------------------------------------------------------ timer state

RTC_DATA_ATTR static uint8_t tState = T_SET;
RTC_DATA_ATTR static uint32_t tSetSec = 5 * 60;
RTC_DATA_ATTR static int64_t tEndMono = 0;    // while running
RTC_DATA_ATTR static uint32_t tLeft = 0;      // while paused

TimerState timerState() { return (TimerState)tState; }
uint32_t timerSetSec() { return tSetSec; }
void timerSetDuration(uint32_t sec) { tSetSec = sec; }

uint32_t timerLeftMs() {
  if (tState == T_RUN) {
    int64_t left = tEndMono - monoMs();
    return left > 0 ? (uint32_t)left : 0;
  }
  if (tState == T_PAUSE) return tLeft;
  return tSetSec * 1000;
}

void timerStart() {
  uint32_t ms = tState == T_PAUSE ? tLeft : tSetSec * 1000;
  tEndMono = monoMs() + ms;
  tState = T_RUN;
}

void timerPause() {
  if (tState != T_RUN) return;
  tLeft = timerLeftMs();
  tState = T_PAUSE;
}

void timerReset() { tState = T_SET; }

int64_t timerEndsAt() {
  if (tState != T_RUN) return 0;
  return (int64_t)time(nullptr) + (timerLeftMs() + 999) / 1000;
}

// ------------------------------------------------------------ stopwatch

RTC_DATA_ATTR static bool swRun = false;
RTC_DATA_ATTR static int64_t swStart = 0;     // mono ms when the current run began
RTC_DATA_ATTR static uint32_t swAccum = 0;    // ms from earlier runs
RTC_DATA_ATTR static uint8_t swLapN = 0;
RTC_DATA_ATTR static uint32_t swLapMark = 0;  // elapsed at the last lap
RTC_DATA_ATTR static uint32_t swLapLen = 0;

bool swRunning() { return swRun; }
uint32_t swElapsedMs() { return swAccum + (swRun ? (uint32_t)(monoMs() - swStart) : 0); }

void swStartStop() {
  if (swRun) { swAccum = swElapsedMs(); swRun = false; }
  else { swStart = monoMs(); swRun = true; }
}

void swReset() { swRun = false; swAccum = 0; swLapN = 0; swLapMark = 0; swLapLen = 0; }

void swLap() {
  uint32_t e = swElapsedMs();
  swLapLen = e - swLapMark;
  swLapMark = e;
  if (swLapN < 255) swLapN++;
}

uint8_t swLaps() { return swLapN; }
uint32_t swLastLapMs() { return swLapLen; }

// ------------------------------------------------------------ waking up

uint32_t msToNext() {
  ensurePlanned();
  int64_t best = -1;
  if (nextAt) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    int64_t nowMs = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    best = nextAt * 1000 - nowMs;
  }
  if (tState == T_RUN) {
    int64_t t = tEndMono - monoMs();
    if (best < 0 || t < best) best = t;
  }
  if (best < 0 && !nextAt && tState != T_RUN) return 0xFFFFFFFFu;
  return best < 0 ? 0 : (uint32_t)min<int64_t>(best, 0xFFFFFFF0LL);
}

uint32_t secondsToNext() {
  uint32_t ms = msToNext();
  if (ms == 0xFFFFFFFFu) return 0;
  return ms / 1000 + 1;  // wake just after it is due
}

// ------------------------------------------------------------ ringing

static void fmtHM(char *out, size_t n, uint8_t h, uint8_t m) {
  if (wclock::use24h()) snprintf(out, n, "%02d:%02d", h, m);
  else snprintf(out, n, "%d:%02d", h % 12 ? h % 12 : 12, m);
}

// Full-screen alert that vibrates until a button is pressed (or a minute).
static void ring(const char *title, const char *big, const char *line) {
  static uint8_t saved[screen::FRAME_BYTES];
  uint8_t rot = display.getRotation();
  screen::saveFrame(saved);
  display.setRotation(0);
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 40, GxEPD_BLACK);
  screen::centered(title, 31, &FreeSansBold18pt7b, GxEPD_WHITE);
  display.fillRect(0, 22, 36, 2, GxEPD_WHITE);  // glitch nicks
  display.fillRect(150, 30, 40, 2, GxEPD_WHITE);
  screen::centered(big, 122, &DSEG7_Classic_Bold_53);
  if (line) screen::centered(line, 156, &FreeMonoBold9pt7b);
  display.drawFastHLine(0, 178, DISPLAY_WIDTH, GxEPD_BLACK);
  screen::centered("any button: stop", 194, &FreeMonoBold9pt7b);
  screen::show(false);

  uint8_t prev = input::poll();
  uint32_t start = millis();
  static const uint16_t PATTERN[] = {400, 200, 400, 1000};  // on, off, on, off (ms)
  bool stop = false;
  while (!stop && millis() - start < RING_MS) {
    for (uint8_t k = 0; k < 4 && !stop; k++) {
      if (k % 2 == 0) digitalWrite(VIB_MOTOR_PIN, HIGH);
      uint32_t t0 = millis();
      while (millis() - t0 < PATTERN[k]) {
        hw::sleepMs(50);
        uint8_t s = input::poll();
        if (s & ~prev) { stop = true; break; }
        prev = s;
      }
      hw::motorOff();
    }
  }
  hw::motorOff();
  input::waitRelease(3000);
  input::refresh();
  screen::restoreFrame(saved);
  display.setRotation(rot);
}

static void chimeBuzz() {
  hw::buzz(70);
  hw::sleepMs(160);
  hw::buzz(70);
}

static bool inService = false;

bool service(bool awake) {
  if (inService) return false;
  inService = true;
  bool shown = false;

  if (tState == T_RUN && monoMs() >= tEndMono) {
    tState = T_SET;
    char line[24];
    uint32_t s = tSetSec;
    if (s >= 60) snprintf(line, sizeof(line), "%lu MIN TIMER", (unsigned long)(s / 60));
    else snprintf(line, sizeof(line), "%lu SEC TIMER", (unsigned long)s);
    ring("TIME'S UP", "00:00", line);
    shown = true;
  }

  ensurePlanned();
  time_t now = time(nullptr);
  if (nextAt && now >= nextAt) {
    int64_t at = nextAt;
    uint8_t kind = nextKind;
    if (now - at <= LATE_OK) {
      if (kind == KIND_CHIME) chimeBuzz();
      else {
        Alarm &a = cfg.a[kind];
        if (a.repeat == ONCE) { a.on = false; save(); }
        char big[8], line[16];
        fmtHM(big, sizeof(big), a.hour, a.minute);
        snprintf(line, sizeof(line), "ALARM %u", kind + 1);
        ring("ALARM", big, line);
        shown = true;
      }
    }
    planAfter(max<int64_t>(at, time(nullptr)));
  }

  if (shown && awake) screen::show(false);  // put the previous screen back
  inService = false;
  return shown;
}

}  // namespace alarms
