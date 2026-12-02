#include "clock.h"
#include "hw.h"
#include "alarms.h"
#include <Preferences.h>
#include <sys/time.h>
#include "soc/rtc.h"
#include "esp_private/esp_clk.h"
#include "esp_rtc_time.h"
#include "esp_system.h"
#include "esp_timer.h"

extern const int64_t BUILD_LOCAL_EPOCH;  // buildtime.cpp, written right before flashing
extern const int16_t BUILD_TZ_MINUTES;   // the flashing computer's UTC offset

namespace wclock {

static bool xtal = false;

// Every boot (including deep-sleep wakes) the core re-selects the internal RC
// oscillator; switch the RTC slow clock to the 32 kHz crystal. The system
// time stays continuous: esp_clk_slowclk_cal_set() first banks the time
// counted so far at the old rate, and the ticks counted during deep sleep
// (on the crystal) are banked at the crystal's rate on the next boot.
void begin() {
  if (!rtc_clk_32k_enabled()) rtc_clk_32k_enable(true);
  uint32_t cal = rtc_clk_cal(RTC_CAL_32K_XTAL, 1024);
  for (uint8_t i = 0; cal == 0 && i < 15; i++) {  // a cold crystal needs ~1 s to start
    hw::sleepMs(100);
    cal = rtc_clk_cal(RTC_CAL_32K_XTAL, 1024);
  }
  if (cal == 0) { xtal = false; return; }         // no crystal: stay on the RC oscillator
  esp_rtc_get_time_us();                           // bank time at the old rate
  rtc_clk_slow_src_set(SOC_RTC_SLOW_CLK_SRC_XTAL32K);
  esp_clk_slowclk_cal_set(cal);
  xtal = true;
}

bool crystalOk() { return xtal; }

void now(struct tm &t) {
  time_t s = time(nullptr);
  localtime_r(&s, &t);
}

bool isSet() {
  struct tm t;
  now(t);
  return t.tm_year + 1900 >= 2025;
}

void set(const struct tm &in) {
  struct tm t = in;
  t.tm_isdst = 0;
  struct timeval tv = {mktime(&t), 0};
  settimeofday(&tv, nullptr);
  alarms::replan();
}

bool use24h() {
  Preferences p;
  p.begin("clock", true);
  bool v = p.getBool("24h", true);
  p.end();
  return v;
}

void setUse24h(bool on) {
  Preferences p;
  p.begin("clock", false);
  p.putBool("24h", on);
  p.end();
}

// RTC_NOINIT memory survives a software restart; the calibration state the
// system clock relies on may not, so the time is carried over explicitly.
RTC_NOINIT_ATTR static uint32_t savedMagic;
RTC_NOINIT_ATTR static int64_t savedUs;
static const uint32_t SAVED_MAGIC = 0x7153C10Cu;

void saveForRestart() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  savedUs = (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
  savedMagic = SAVED_MAGIC;
}

void restoreAfterRestart() {
  bool ok = savedMagic == SAVED_MAGIC && esp_reset_reason() == ESP_RST_SW;
  savedMagic = 0;
  if (!ok) return;
  // + time since this boot started + ~0.3 s spent in the ROM/bootloader
  int64_t us = savedUs + esp_timer_get_time() + 300000;
  struct timeval tv = {(time_t)(us / 1000000), (suseconds_t)(us % 1000000)};
  settimeofday(&tv, nullptr);
}

bool applyBuildTime() {
  if (BUILD_LOCAL_EPOCH <= 0) return false;
  Preferences p;
  p.begin("clock", false);
  int64_t applied = p.getLong64("build", 0);
  bool fresh = applied != BUILD_LOCAL_EPOCH;
  if (!fresh) { p.end(); return false; }
  p.putLong64("build", BUILD_LOCAL_EPOCH);
  // Keep the zone chosen in Settings across firmware updates; only a watch
  // that never had one takes the flashing computer's zone.
  bool hasTz = p.isKey("tz");
  int16_t tz = hasTz ? p.getShort("tz", 0) : BUILD_TZ_MINUTES;
  if (!hasTz) p.putShort("tz", tz);
  p.end();
  // The stamp is the computer's local time (and already includes the expected
  // build + upload time): move it into the watch's zone, then add the time
  // since this boot began.
  int64_t local = BUILD_LOCAL_EPOCH + (int64_t)(tz - BUILD_TZ_MINUTES) * 60;
  int64_t us = local * 1000000LL + esp_timer_get_time();
  struct timeval tv = {(time_t)(us / 1000000), (suseconds_t)(us % 1000000)};
  settimeofday(&tv, nullptr);
  return true;
}

int16_t tzMinutes() {
  Preferences p;
  p.begin("clock", true);
  int16_t v = p.getShort("tz", 0);
  p.end();
  return v;
}

void setTzMinutes(int16_t m) {
  Preferences p;
  p.begin("clock", false);
  p.putShort("tz", m);
  p.end();
}

void changeTimeZone(int16_t m) {
  int16_t old = tzMinutes();
  if (m == old) return;
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  tv.tv_sec += (time_t)(m - old) * 60;
  settimeofday(&tv, nullptr);
  setTzMinutes(m);
  alarms::replan();
}

void recordSync(int64_t when, int32_t errorMs, bool ok) {
  Preferences p;
  p.begin("clock", false);
  p.putLong64("syncAt", when);
  p.putBool("syncOk", ok);
  if (ok) {
    p.putInt("syncErr", errorMs);
    // drift rate: this error over the time since the last good sync
    int64_t prev = p.getLong64("syncGood", 0);
    int64_t span = when - prev;
    bool driftOk = prev > 0 && span >= 3600 && errorMs > -1000000000 && errorMs < 1000000000;
    p.putBool("driftOk", driftOk);
    if (driftOk) p.putInt("drift", (int32_t)((int64_t)errorMs * 86400 / span));
    p.putLong64("syncGood", when);
  }
  p.end();
}

SyncInfo lastSync() {
  Preferences p;
  p.begin("clock", true);
  SyncInfo s = {p.getLong64("syncAt", 0), p.getInt("syncErr", 0), p.getBool("syncOk", false),
                p.getInt("drift", 0), p.getBool("driftOk", false), p.getLong64("syncGood", 0)};
  p.end();
  return s;
}

int16_t autoSyncMinute() {
  Preferences p;
  p.begin("clock", true);
  int16_t v = p.getShort("autoAt", 3 * 60);  // default: 03:00 every day
  p.end();
  return v;
}

void setAutoSyncMinute(int16_t m) {
  Preferences p;
  p.begin("clock", false);
  p.putShort("autoAt", m);
  p.end();
}

static int32_t dayKey(const struct tm &t) { return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday; }

bool autoSyncDue() {
  int16_t at = autoSyncMinute();
  if (at < 0 || !isSet()) return false;
  struct tm t;
  now(t);
  if (t.tm_hour * 60 + t.tm_min < at) return false;
  Preferences p;
  p.begin("clock", true);
  int32_t done = p.getInt("autoDay", 0);
  p.end();
  return done != dayKey(t);
}

void markAutoSyncDone() {
  struct tm t;
  now(t);
  Preferences p;
  p.begin("clock", false);
  p.putInt("autoDay", dayKey(t));
  p.end();
}

uint32_t secondsToNextMinute() {
  struct tm t;
  now(t);
  return 60 - t.tm_sec;
}

}  // namespace wclock
