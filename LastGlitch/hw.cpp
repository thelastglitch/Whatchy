#include "hw.h"
#include "screen.h"
#include "alarms.h"
#include <Wire.h>
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"

static const uint8_t BTN_PINS[4] = {MENU_BTN_PIN, BACK_BTN_PIN, UP_BTN_PIN, DOWN_BTN_PIN};
static const uint64_t BTN_WAKE_MASK =
    BIT64(MENU_BTN_PIN) | BIT64(BACK_BTN_PIN) | BIT64(UP_BTN_PIN) | BIT64(DOWN_BTN_PIN);
static const uint32_t DEBOUNCE_MS = 15;

static uint8_t readButtons() {
  uint8_t m = 0;
  for (uint8_t i = 0; i < 4; i++)
    if (digitalRead(BTN_PINS[i]) == LOW) m |= (1 << i);
  return m;
}

namespace hw { void lightSleep(uint32_t fallbackMs); }

static bool powerWatch = false;
static uint8_t powerSeen = 0;
static const uint32_t POWER_POLL_MS = 1000;  // backup poll while watching

// Light sleep until any button changes from the given state, or ms elapse
// (ms == 0 means no timer). Also wakes on USB plug/unplug if watched.
static void sleepUntilChange(uint8_t state, uint32_t ms) {
  if (powerWatch) {
    gpio_wakeup_enable((gpio_num_t)USB_DET_PIN, (powerSeen & 1) ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
    if (!ms || ms > POWER_POLL_MS) ms = POWER_POLL_MS;
  }
  for (uint8_t i = 0; i < 4; i++)
    gpio_wakeup_enable((gpio_num_t)BTN_PINS[i],
                       (state & (1 << i)) ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  if (ms) esp_sleep_enable_timer_wakeup((uint64_t)ms * 1000ULL);
  else esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
  hw::lightSleep(ms && ms < 10 ? ms : 10);
  for (uint8_t i = 0; i < 4; i++) gpio_wakeup_disable((gpio_num_t)BTN_PINS[i]);
  if (powerWatch) gpio_wakeup_disable((gpio_num_t)USB_DET_PIN);
}

namespace hw {

static esp_sleep_wakeup_cause_t wakeCause;

void begin() {
  setCpuFrequencyMhz(80);
  wakeCause = esp_sleep_get_wakeup_cause();

  // Pins used as deep-sleep wake sources come back as RTC IO; hand them back
  // to the digital GPIO matrix.
  for (uint8_t i = 0; i < 4; i++) rtc_gpio_deinit((gpio_num_t)BTN_PINS[i]);
  rtc_gpio_deinit((gpio_num_t)USB_DET_PIN);
  pinMode(USB_DET_PIN, INPUT);
  pinMode(CHRG_STATUS_PIN, INPUT_PULLUP);
  pinMode(MENU_BTN_PIN, INPUT);
  pinMode(BACK_BTN_PIN, INPUT);
  pinMode(UP_BTN_PIN, INPUT_PULLUP);
  pinMode(DOWN_BTN_PIN, INPUT);

  pinMode(VIB_MOTOR_PIN, OUTPUT);
  digitalWrite(VIB_MOTOR_PIN, LOW);
}

bool wokeFromButton() { return wakeCause == ESP_SLEEP_WAKEUP_EXT1; }
bool usbPlugged() { return digitalRead(USB_DET_PIN) == HIGH; }
bool charging() { return usbPlugged() && digitalRead(CHRG_STATUS_PIN) == LOW; }
bool wokeFromTimer() { return wakeCause == ESP_SLEEP_WAKEUP_TIMER; }
uint8_t powerState() { return (usbPlugged() ? 1 : 0) | (charging() ? 2 : 0); }

uint8_t wakeButtons() {
  if (!wokeFromButton()) return 0;
  uint64_t bits = esp_sleep_get_ext1_wakeup_status();
  uint8_t m = 0;
  for (uint8_t i = 0; i < 4; i++)
    if (bits & BIT64(BTN_PINS[i])) m |= (1 << i);
  return m;
}

// The stock Watchy firmware enables the accelerometer and step counter. A soft
// reset returns the BMA423 to its power-on default (sensor suspended).
void resetAccelerometer() {
  Wire.begin(WATCHY_V3_SDA, WATCHY_V3_SCL);
  Wire.beginTransmission(BMA423_I2C_ADDR);
  Wire.write(0x7E);  // CMD register
  Wire.write(0xB6);  // soft reset
  Wire.endTransmission();
  Wire.end();
}

uint16_t batteryMilliVolts() {
  // Average several readings; divider on the V3 battery ADC: (360k + 100k) / 360k
  uint32_t sum = 0;
  for (uint8_t i = 0; i < 16; i++) sum += analogReadMilliVolts(BATT_ADC_PIN);
  return sum / 16 * 460 / 360;
}

// LiPo resting-voltage curve as measured by Watchy's ADC (the stock firmware
// also treats ~4.0 V as a full battery).
uint8_t batteryPercent() {
  static const uint16_t MV[]  = {4000, 3950, 3880, 3810, 3750, 3700, 3650, 3600, 3500, 3300};
  static const uint8_t  PCT[] = { 100,   90,   80,   65,   50,   35,   20,   10,    5,    0};
  int mv = batteryMilliVolts();
  if (mv >= MV[0]) return 100;
  for (uint8_t i = 1; i < sizeof(MV) / sizeof(MV[0]); i++)
    if (mv >= MV[i])
      return PCT[i] + (PCT[i - 1] - PCT[i]) * (mv - MV[i]) / (MV[i - 1] - MV[i]);
  return 0;
}

void buzz(uint16_t ms) {
  digitalWrite(VIB_MOTOR_PIN, HIGH);
  sleepMs(ms);
  digitalWrite(VIB_MOTOR_PIN, LOW);
}

void lightSleep(uint32_t fallbackMs) {
  if (esp_light_sleep_start() != ESP_OK) delay(fallbackMs ? fallbackMs : 1);
}

static uint32_t pulseEnd = 0;
static bool pulsing = false;

void pulse(uint16_t ms) {
  digitalWrite(VIB_MOTOR_PIN, HIGH);
  pulseEnd = millis() + ms;
  pulsing = true;
}

void pulseService() {
  if (pulsing && (int32_t)(millis() - pulseEnd) >= 0) motorOff();
}

void motorOff() {
  digitalWrite(VIB_MOTOR_PIN, LOW);
  pulsing = false;
}

void sleepMs(uint32_t ms) {
  if (!ms) return;
  esp_sleep_enable_timer_wakeup((uint64_t)ms * 1000ULL);
  lightSleep(ms);
}

void deepSleep(uint32_t timerSec) {
  // ext1 wakes on "any low", so wait until every button is released first
  // (give up after 3 s and just leave a stuck button out of the wake mask).
  uint64_t wakeMask = BTN_WAKE_MASK;
  uint32_t start = millis();
  uint8_t s;
  while ((s = readButtons()) != 0) {
    if (millis() - start > 3000) {
      for (uint8_t i = 0; i < 4; i++)
        if (s & (1 << i)) wakeMask &= ~BIT64(BTN_PINS[i]);
      break;
    }
    sleepUntilChange(s, 100);
  }

  display.hibernate();
  digitalWrite(VIB_MOTOR_PIN, LOW);

  // also wake for the next alarm / hourly chime / end of the timer
  uint32_t ev = alarms::secondsToNext();
  if (ev && (!timerSec || ev < timerSec)) timerSec = ev;

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext1_wakeup(wakeMask, ESP_EXT1_WAKEUP_ANY_LOW);
  if (timerSec) esp_sleep_enable_timer_wakeup((uint64_t)timerSec * 1000000ULL);
  // The UP button (GPIO0) relies on an internal pull-up, which needs the RTC
  // peripheral domain powered during deep sleep.
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  rtc_gpio_set_direction((gpio_num_t)UP_BTN_PIN, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pulldown_dis((gpio_num_t)UP_BTN_PIN);
  rtc_gpio_pullup_en((gpio_num_t)UP_BTN_PIN);
  esp_deep_sleep_start();
}

}  // namespace hw

namespace input {

static uint8_t heldMask = 0;
static uint8_t pending = 0;
static uint32_t pressedAt[4];

static void markPressed(uint8_t m) {
  uint32_t now = millis();
  for (uint8_t i = 0; i < 4; i++)
    if (m & (1 << i)) pressedAt[i] = now;
}

void inject(uint8_t mask) { pending |= mask; }

uint8_t held() { return heldMask; }

void refresh() { heldMask &= readButtons(); }

void watchPower(bool on) {
  powerWatch = on;
  powerSeen = hw::powerState();
}

uint8_t poll() {
  uint8_t s = readButtons();
  markPressed(s & ~heldMask);  // so heldFor() works in poll-driven games too
  return heldMask = s;
}

static const uint32_t QUIT_HOLD_MS = 700;
static bool quitFlag = false;

static uint32_t topHeldFor() {
  if ((heldMask & BTN_TOP) != BTN_TOP) return 0;
  uint32_t a = heldFor(BTN_BACK), b = heldFor(BTN_UP);
  return a < b ? a : b;
}

bool quit() {
  if (quitFlag) { quitFlag = false; return true; }
  return topHeldFor() >= QUIT_HOLD_MS;
}

void waitRelease(uint32_t timeoutMs) {
  uint32_t start = millis();
  uint8_t s;
  while ((s = readButtons()) != 0 && millis() - start < timeoutMs) {
    heldMask = s;
    sleepUntilChange(s, 50);
  }
  heldMask = readButtons();
}

uint32_t heldFor(uint8_t button) {
  if (!(heldMask & button)) return 0;
  for (uint8_t i = 0; i < 4; i++)
    if (button == (1 << i)) return millis() - pressedAt[i];
  return 0;
}

uint8_t wait(uint32_t timeoutMs) {
  uint32_t start = millis();
  for (;;) {
    uint32_t evMs = alarms::msToNext();
    if (evMs == 0) { alarms::service(true); continue; }  // alarm / chime / timer due
    if (pending) {
      uint8_t p = pending;
      pending = 0;
      heldMask |= p;
      markPressed(p);
      return p;
    }
    if (powerWatch && hw::powerState() != powerSeen) {
      hw::sleepMs(100);  // let the connector / charger settle
      powerSeen = hw::powerState();
      return EV_POWER;
    }
    uint8_t s = readButtons();
    uint8_t pressed = s & ~heldMask;
    bool changed = s != heldMask;
    heldMask = s;
    if (pressed) {
      markPressed(pressed);
      hw::sleepMs(DEBOUNCE_MS);
      return pressed;
    }
    if (changed) hw::sleepMs(DEBOUNCE_MS);  // release bounce

    // top two buttons held long enough: report the quit gesture
    uint32_t top = topHeldFor();
    if (top >= QUIT_HOLD_MS) { quitFlag = true; return EV_QUIT; }

    uint32_t elapsed = millis() - start;
    uint32_t remaining = 0;
    if (timeoutMs != WAIT_FOREVER) {
      if (elapsed >= timeoutMs) return 0;
      remaining = timeoutMs - elapsed;
    }
    if (top) {  // wake up in time to notice the hold
      uint32_t left = QUIT_HOLD_MS - top;
      if (!remaining || left < remaining) remaining = left;
    }
    if (evMs != 0xFFFFFFFFu && (!remaining || evMs < remaining)) remaining = evMs + 1;
    sleepUntilChange(heldMask, remaining);
  }
}

}  // namespace input
