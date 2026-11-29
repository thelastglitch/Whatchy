// Minimal BMA423 accelerometer driver (raw acceleration only, no feature
// engine). Kept in suspend mode except while a game needs it.
#pragma once
#include <Arduino.h>

namespace accel {
  bool begin();             // power up in low-power 50 Hz mode; false if not found
  void end();               // back to suspend (~1 uA)
  // Raw acceleration in milli-g on the sensor's own axes.
  bool read(int16_t &x, int16_t &y, int16_t &z);
  // Tilt in screen axes (milli-g): +x when the right edge is lower,
  // +y when the bottom edge is lower.
  bool readTilt(int16_t &tx, int16_t &ty);
  // Average of 8 tilt readings over ~160 ms (for "this angle is level").
  void averageTilt(int16_t &tx, int16_t &ty);
}
