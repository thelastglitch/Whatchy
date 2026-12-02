// Time keeping on the ESP32-S3's built-in RTC, clocked by the Watchy's
// 32.768 kHz crystal (switched on at every boot: the prebuilt ESP32 core
// defaults to the much less accurate internal RC oscillator).
#pragma once
#include <Arduino.h>
#include <time.h>

namespace wclock {
  void begin();                     // call early in setup(), every boot
  bool crystalOk();                 // the 32 kHz crystal is running
  bool isSet();                     // a sensible date has been set
  void now(struct tm &t);
  void set(const struct tm &t);     // seconds are taken from t
  bool use24h();
  void setUse24h(bool on);
  uint32_t secondsToNextMinute();
  // Carry the time over a software restart (used when USB transfer ends).
  void saveForRestart();
  void restoreAfterRestart();   // call right after begin(); no-op if nothing saved
  // First boot of a newly flashed firmware: set the clock from the local time
  // stamped in at build time (buildtime.cpp). Returns true if it did.
  bool applyBuildTime();
  // Time zone (minutes east of UTC) used by internet time sync. Set from the
  // computer's zone when flashing; adjustable in Settings.
  int16_t tzMinutes();
  void setTzMinutes(int16_t m);
  void changeTimeZone(int16_t m);   // also shifts the current time by the difference

  // Internet time sync bookkeeping.
  struct SyncInfo {
    int64_t when;        // local time of the last attempt (0 = never)
    int32_t errorMs;     // how far the clock was off: + = it was fast
    bool ok;             // the last attempt succeeded
    int32_t driftMsDay;  // errorMs spread over the time since the sync before: ms per day
    bool driftOk;        // driftMsDay is known (two good syncs at least an hour apart)
    int64_t goodWhen;    // local time of the last successful sync (0 = never)
  };
  void recordSync(int64_t when, int32_t errorMs, bool ok);
  SyncInfo lastSync();
  // Daily automatic sync: minute of the day, or -1 = off.
  int16_t autoSyncMinute();
  void setAutoSyncMinute(int16_t m);
  bool autoSyncDue();               // today's sync time has passed and it hasn't run today
  void markAutoSyncDone();
}
