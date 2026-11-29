#include "accel.h"
#include "hw.h"
#include <Wire.h>

namespace accel {

static const uint8_t REG_CHIP_ID = 0x00, REG_DATA = 0x12, REG_ACC_CONF = 0x40,
                     REG_ACC_RANGE = 0x41, REG_PWR_CONF = 0x7C, REG_PWR_CTRL = 0x7D;
static const uint8_t CHIP_ID_BMA423 = 0x13;
static bool active = false;

static bool writeReg(uint8_t reg, uint8_t v) {
  Wire.beginTransmission(BMA423_I2C_ADDR);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}

static bool readRegs(uint8_t reg, uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(BMA423_I2C_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)BMA423_I2C_ADDR, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

bool begin() {
  Wire.begin(WATCHY_V3_SDA, WATCHY_V3_SCL, 400000);
  uint8_t id = 0;
  if (!readRegs(REG_CHIP_ID, &id, 1) || id != CHIP_ID_BMA423) {
    Wire.end();
    return false;
  }
  writeReg(REG_PWR_CONF, 0x00);   // leave advanced power save while configuring
  hw::sleepMs(2);
  writeReg(REG_ACC_CONF, 0x27);   // 50 Hz, 4-sample averaging, low-power mode
  writeReg(REG_ACC_RANGE, 0x00);  // +/-2 g
  writeReg(REG_PWR_CTRL, 0x04);   // accelerometer on
  hw::sleepMs(5);
  writeReg(REG_PWR_CONF, 0x03);   // advanced power save back on
  active = true;
  return true;
}

void end() {
  if (!active) return;
  writeReg(REG_PWR_CONF, 0x00);
  hw::sleepMs(1);
  writeReg(REG_PWR_CTRL, 0x00);   // accelerometer off
  writeReg(REG_PWR_CONF, 0x03);   // suspend
  Wire.end();
  active = false;
}

bool read(int16_t &x, int16_t &y, int16_t &z) {
  if (!active) return false;
  uint8_t b[6];
  if (!readRegs(REG_DATA, b, 6)) return false;
  // 12-bit, left-aligned; +/-2 g range => 1024 LSB per g
  int16_t rx = (int16_t)((b[1] << 8) | b[0]) >> 4;
  int16_t ry = (int16_t)((b[3] << 8) | b[2]) >> 4;
  int16_t rz = (int16_t)((b[5] << 8) | b[4]) >> 4;
  x = (int32_t)rx * 1000 / 1024;
  y = (int32_t)ry * 1000 / 1024;
  z = (int32_t)rz * 1000 / 1024;
  return true;
}

// Screen axes from the raw sensor axes. Confirmed on a Watchy V3 (the signs
// are the opposite of what the Watchy library's getDirection() naming
// suggests): right edge down -> -rawY, bottom edge down -> +rawX.
bool readTilt(int16_t &tx, int16_t &ty) {
  int16_t x, y, z;
  if (!read(x, y, z)) return false;
  tx = -y;
  ty = x;
  return true;
}

void averageTilt(int16_t &tx, int16_t &ty) {
  int32_t sx = 0, sy = 0;
  uint8_t n = 0;
  for (uint8_t i = 0; i < 8; i++) {
    int16_t a, b;
    if (readTilt(a, b)) { sx += a; sy += b; n++; }
    hw::sleepMs(20);
  }
  tx = n ? sx / n : 0;
  ty = n ? sy / n : 0;
}

}  // namespace accel
