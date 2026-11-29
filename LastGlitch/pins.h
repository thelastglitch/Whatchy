// Watchy V3 (ESP32-S3) pin map, taken from the Watchy library config.h.
#pragma once

#if !defined(ARDUINO_ESP32S3_DEV)
#error "The Last Glitch targets Watchy V3: build with board 'ESP32S3 Dev Module' (esp32:esp32:esp32s3)"
#endif

#define WATCHY_V3_SDA 12
#define WATCHY_V3_SCL 11

#define WATCHY_V3_SS    33
#define WATCHY_V3_MOSI  48
#define WATCHY_V3_MISO  46
#define WATCHY_V3_SCK   47

// Buttons are active LOW on V3.
#define MENU_BTN_PIN  7   // bottom-left
#define BACK_BTN_PIN  6   // top-left
#define UP_BTN_PIN    0   // top-right (needs pull-up)
#define DOWN_BTN_PIN  8   // bottom-right

#define DISPLAY_CS    33
#define DISPLAY_DC    34
#define DISPLAY_RES   35
#define DISPLAY_BUSY  36

#define VIB_MOTOR_PIN 17
#define BATT_ADC_PIN  9
#define USB_DET_PIN   21  // HIGH while USB power is present
#define CHRG_STATUS_PIN 10 // charger status, pulled LOW while charging

#define BMA423_I2C_ADDR 0x18

#define DISPLAY_WIDTH  200
#define DISPLAY_HEIGHT 200
