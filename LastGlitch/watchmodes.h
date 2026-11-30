// Stopwatch, timer and alarm screens (top-left button on the watch face).
#pragma once
#include <Arduino.h>

namespace modes {
  enum Result : uint8_t { M_NEXT, M_IDLE, M_QUIT };  // next mode / back to clock / quit gesture
  Result stopwatch();
  Result timer();
  Result alarmList();
}
