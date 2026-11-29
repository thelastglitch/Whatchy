// Low-power hardware layer: buttons, sleep, battery, vibration.
//
// Power model:
//  - CPU runs at 80 MHz; WiFi and Bluetooth are never started.
//  - While waiting for input (and while the e-paper refreshes) the chip is in
//    light sleep, woken by a button edge or a timer.
//  - After an idle timeout the chip enters deep sleep; any button wakes it and
//    the app resumes from state kept in RTC memory.
#pragma once
#include <Arduino.h>
#include "pins.h"

enum : uint8_t {
  BTN_MENU = 1 << 0,
  BTN_BACK = 1 << 1,
  BTN_UP   = 1 << 2,
  BTN_DOWN = 1 << 3,
  BTN_ALL  = 0x0F,
  EV_POWER = 0x10,  // returned by input::wait when USB/charging state changes (if watched)
  EV_QUIT  = 0x20,  // returned by input::wait when the top two buttons are held (quit)
  BTN_TOP  = BTN_BACK | BTN_UP,
};

static const uint32_t WAIT_FOREVER = 0xFFFFFFFFu;

namespace hw {
  void begin();                 // call first in setup()
  bool wokeFromButton();        // true if this boot is a deep-sleep wake by button
  bool wokeFromUsb();           // true if woken by USB being plugged in or out
  bool wokeFromTimer();         // periodic menu re-check of battery/USB
  bool usbPlugged();
  bool charging();              // USB present and the charger reports charging
  uint8_t powerState();         // bit0 USB present, bit1 charging
  uint8_t wakeButtons();        // which button(s) caused the deep-sleep wake
  void resetAccelerometer();    // put the BMA423 back in its low-power default state
  uint16_t batteryMilliVolts();
  uint8_t batteryPercent();
  void buzz(uint16_t ms);
  // Non-blocking haptic tick: starts the motor and returns; pulseService()
  // (called often, e.g. every physics step) switches it off when due.
  void pulse(uint16_t ms);
  void pulseService();
  void motorOff();
  void sleepMs(uint32_t ms);    // light sleep, no button wake
  // Enter light sleep with the wake sources already configured. If the chip
  // refuses (rare), fall back to an idle FreeRTOS wait so we never spin.
  void lightSleep(uint32_t fallbackMs);
  // timerSec: also wake after this many seconds (0 = buttons only);
  // usbWake: also wake when USB is plugged in or pulled out.
  [[noreturn]] void deepSleep(uint32_t timerSec = 0, bool usbWake = false);
}

namespace input {
  // Light-sleeps until a button is newly pressed or the timeout passes.
  // Returns the mask of newly pressed buttons, or 0 on timeout.
  uint8_t wait(uint32_t timeoutMs);
  uint8_t held();                    // buttons currently held (as last seen)
  uint32_t heldFor(uint8_t button);  // ms the given button has been held, 0 if not held
  void inject(uint8_t mask);         // queue a press (used for the deep-sleep wake button)
  void refresh();                    // forget buttons that have since been released
  uint8_t poll();                    // read buttons now (for games that track holds every frame)
  void watchPower(bool on);          // make wait() also return EV_POWER on USB/charge changes
  // Quit gesture: the top two buttons held together for a moment. Non-blocking;
  // also true once after wait() returned EV_QUIT.
  bool quit();
  void waitRelease(uint32_t timeoutMs);  // light-sleep until no button is held
}
