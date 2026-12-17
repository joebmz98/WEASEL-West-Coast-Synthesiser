#pragma once
#include "Arduino.h"
// I2C stub: every AW9523 answers; writes are recorded as an LED log by the harness
namespace sim { void i2cByte(uint8_t addr, uint8_t b, bool start); }
class TwoWire {
  uint8_t addr_ = 0;
public:
  void begin() {}
  void setClock(uint32_t) {}
  void beginTransmission(uint8_t a) { addr_ = a; sim::i2cByte(a, 0, true); }
  size_t write(uint8_t b) { sim::i2cByte(addr_, b, false); return 1; }
  // Every AW9523 acknowledges writes. Reads (the WEASEL KEYS CAP1188s) get no answer:
  // the simulated WEASEL has no keyboard plugged in.
  uint8_t endTransmission(bool stop = true) { (void)stop; return 0; }
  uint8_t requestFrom(uint8_t, uint8_t) { return 0; }
  int available() { return 0; }
  int read() { return -1; }
};
extern TwoWire Wire;
