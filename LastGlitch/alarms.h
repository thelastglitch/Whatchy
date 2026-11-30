// Alarms, hourly chime, countdown timer and stopwatch.
//
// Everything that has to happen at a set time (an alarm, the hourly chime,
// the end of the timer) is an "event". Every deep sleep also sets a timer for
// the next event (hw::deepSleep asks secondsToNext()), and input::wait wakes
// up for it, so events fire whatever screen the watch is on.
#pragma once
#include <Arduino.h>

namespace alarms {
  static const uint8_t COUNT = 5;
  enum Repeat : uint8_t { ONCE, DAILY, WEEKDAYS, WEEKENDS, REPEAT_COUNT };
  extern const char *const REPEAT_NAME[REPEAT_COUNT];

  struct Alarm {
    bool on;
    uint8_t hour, minute;
    uint8_t repeat;
  };

  Alarm get(uint8_t i);
  void set(uint8_t i, const Alarm &a);   // saves and re-plans
  bool chime();                          // vibrate on the hour, 09:00-21:00
  void setChime(bool on);
  // Next enabled alarm (local epoch seconds), 0 = none. For the watch face.
  int64_t nextAlarmAt();

  // Call after the clock was changed (set, synced, time zone).
  void replan();
  // Seconds until the next event (0 = none). Used for every deep sleep.
  uint32_t secondsToNext();
  // Milliseconds until the next event, for light-sleep waits (WAIT_FOREVER-like
  // 0xFFFFFFFF when nothing is planned).
  uint32_t msToNext();
  // Fire whatever is due: vibrate for the chime, or show the alarm / timer
  // screen until a button is pressed. Returns true if a screen was shown
  // (the caller's screen was restored afterwards when awake = true).
  bool service(bool awake);

  // ---- countdown timer (state kept in RTC memory)
  enum TimerState : uint8_t { T_SET, T_RUN, T_PAUSE };
  TimerState timerState();
  uint32_t timerSetSec();                // the chosen duration
  void timerSetDuration(uint32_t sec);
  uint32_t timerLeftMs();                // running / paused: time left
  void timerStart();                     // from T_SET or T_PAUSE
  void timerPause();
  void timerReset();                     // back to T_SET
  int64_t timerEndsAt();                 // local epoch seconds while running, else 0

  // ---- stopwatch
  bool swRunning();
  uint32_t swElapsedMs();
  void swStartStop();
  void swReset();
  void swLap();
  uint8_t swLaps();                      // laps taken
  uint32_t swLastLapMs();                // length of the last lap

  int64_t monoMs();                      // monotonic ms, runs through deep sleep
}
