// =============================================================================
// leds.h — 4x AW9523 LED drivers over I2C
//
// The panel code builds a whole frame (clear(), then set() / setLevel() for
// every lit LED), and flush() writes only the LEDs whose value changed.
// Each LED has a level, 0..1 of the panel brightness, so indicators can fade
// (envelope, pulsar, LPG modulation, random voltage, clock). On the prototype
// boards (GPIO outputs) a level of half or more is simply "on".
// =============================================================================
#pragma once
#include "Arduino.h"
#include <Wire.h>
#include "config.h"
#include "hardware.h"

namespace weasel
{
class Leds
{
 public:
  // 400 kHz cuts the time LED updates block the main loop by 4x. The AW9523
  // supports 400 kHz; drop back to 100000 if the LEDs misbehave (long wires /
  // weak pull-ups).
  static const uint32_t kI2cClockHz = 400000;

  // LED current (LED mode only, WEASEL_LED_SINK_WIRING 1). The AW9523 sinks a
  // regulated current in LED mode, so brightness is set here (as long as it stays
  // below what the series resistors allow: 330R, or 47R on earlier boards). Full scale per pin, by ISEL:
  //   0 = 37 mA, 1 = 27.75 mA, 2 = 18.5 mA, 3 = 9.25 mA
  // Pin current = full scale * brightness / 256. ISEL 2 makes 100 % roughly the
  // resistor-limited current with 47R; with 330R the limit is roughly 4 mA (~20-25 %).
  static const uint8_t kLedCurrentRange = 2;
  static_assert(WEASEL_LED_BRIGHTNESS_PERCENT >= 0 && WEASEL_LED_BRIGHTNESS_PERCENT <= 100,
                "WEASEL_LED_BRIGHTNESS_PERCENT must be 0-100");
  // 0-255 DIM value; call forceWrite() after changing it
  uint8_t brightness = (uint8_t)((WEASEL_LED_BRIGHTNESS_PERCENT * 255 + 50) / 100);

  bool chipPresent[kLedChipCount] = { false };

  // Call first thing in setup(): until the chips are set up their pins drive LOW,
  // which on the final board turns every LED fully on.
  WEASEL_NOINLINE void begin()
  {
    Wire.begin();
    Wire.setClock(kI2cClockHz);  // must come after begin() - begin() resets it to 100 kHz
    for (int chip = 0; chip < kLedChipCount; chip++)
    {
      // A chip still powering up may not answer at once: try for up to ~50 ms
      for (int attempt = 0; attempt < 10 && !chipPresent[chip]; attempt++)
      {
        chipPresent[chip] = initChip(kLedChipAddress[chip]);
        if (!chipPresent[chip]) delay(5);
      }
#if WEASEL_DEBUG
      if (!chipPresent[chip])
      {
        Serial.print("AW9523 not found at 0x");
        Serial.println(kLedChipAddress[chip], HEX);
      }
#endif
    }
    force_ = true;
  }

  void clear() { memset(frame_, 0, sizeof(frame_)); }

  // Lights entry `index` of a group fully (out-of-range indexes are ignored)
  inline void set(const LedLocation* group, int size, int index)
  {
    if (index < 0 || index >= size) return;
    const LedLocation& l = group[index];
    frame_[l.chip][l.port * 8 + l.bit] = 255;
  }
  template <int N>
  inline void set(const LedLocation (&group)[N], int index) { set(group, N, index); }

  // One LED at a level, 0..1 of the panel brightness (clamped)
  inline void setLevel(const LedLocation& l, float level)
  {
    if (!(level > 0.0f)) level = 0.0f;  // (also catches NaN)
    if (level > 1.0f) level = 1.0f;
    frame_[l.chip][l.port * 8 + l.bit] = (uint8_t)(level * 255.0f + 0.5f);
  }

  void forceWrite() { force_ = true; }

  // Power-up "vactrol bloom", 2 s: each LED of `list` pings once at a random moment in
  // the first 1.2 s - a 30 ms rise, then a slow exponential decay like a vactrol / LPG
  // pluck - at the panel brightness, and all are off again at 2 s. Every LED lights,
  // so one that never does is a hardware fault (LED, its resistor, a joint). The random
  // timing is a fixed sequence (seed 7), the same at every power-up.
  WEASEL_NOINLINE void bloom(const LedLocation* list, int count, void (*idle)())
  {
    static const int kMaxLeds = 64;
    static const float kSpreadMs = 1200.0f;     // pings start somewhere in 0 .. 1.2 s
    static const float kAttackMs = 30.0f;
    static const float kDecayMs = 220.0f;       // time constant of the fall
    static const unsigned long kTotalMs = 2000;
    static const unsigned long kFrameMs = 5;
    if (count > kMaxLeds) count = kMaxLeds;
    uint16_t startMs[kMaxLeds];
    uint32_t seed = 7;
    for (int i = 0; i < count; i++)
    {
      seed = (seed * 1103515245u + 12345u) & 0x7fffffffu;
      startMs[i] = (uint16_t)((float)seed / 2147483647.0f * kSpreadMs);
    }
    const unsigned long start = millis();
    for (unsigned long t = 0; t < kTotalMs; t = millis() - start)
    {
      for (int i = 0; i < count; i++)
      {
        const float u = (float)t - (float)startMs[i];
        const float level = (u < 0.0f) ? 0.0f : (u < kAttackMs) ? u / kAttackMs : expf(-(u - kAttackMs) / kDecayMs);
        setLevel(list[i], level);
      }
      flush(idle);
      const unsigned long elapsed = millis() - start;  // ~200 frames a second, timed from the start
      if (elapsed < t + kFrameMs) delay(t + kFrameMs - elapsed);
    }
    clear();
    flush(idle);
  }
  template <int N>
  void bloom(const LedLocation (&list)[N], void (*idle)()) { bloom(list, N, idle); }

  // Writes the LEDs that changed. `idle` runs after each chip that was written
  // (don't let MIDI clock wait behind all four).
  WEASEL_NOINLINE void flush(void (*idle)())
  {
    for (int chip = 0; chip < kLedChipCount; chip++)
    {
      if (!chipPresent[chip]) continue;
#if !WEASEL_LED_SINK_WIRING
      uint8_t p[2] = { 0, 0 };
      for (int i = 0; i < 16; i++)
        if (frame_[chip][i] >= 128) p[i >> 3] |= (uint8_t)(1 << (i & 7));
      if (!force_ && p[0] == writtenBits_[chip][0] && p[1] == writtenBits_[chip][1]) continue;
      Wire.beginTransmission(kLedChipAddress[chip]);
      Wire.write(kRegOutput);
      Wire.write(p[0]);
      Wire.write(p[1]);
      if (Wire.endTransmission() == 0)
      {
        writtenBits_[chip][0] = p[0];
        writtenBits_[chip][1] = p[1];
      }
#else
      // One DIM register per LED whose current changed (all 16 on a forced write)
      bool any = false;
      for (int i = 0; i < 16; i++)
      {
        uint8_t dim = (uint8_t)(((uint16_t)frame_[chip][i] * brightness + 127) / 255);
        if (!force_ && dim == writtenDim_[chip][i]) continue;
        if (writeRegister(kLedChipAddress[chip], dimRegister(i >> 3, i & 7), dim)) writtenDim_[chip][i] = dim;
        any = true;
      }
      if (!any) continue;
#endif
      idle();
    }
    force_ = false;
  }

 private:
  static const uint8_t kRegOutput = 0x02;
  static const uint8_t kRegConfig = 0x04;
  static const uint8_t kRegGlobalCtrl = 0x11;
  static const uint8_t kRegLedModeP0 = 0x12;  // 0 = LED (constant-current sink) mode, 1 = GPIO
  static const uint8_t kRegDimBase = 0x20;    // 0x20..0x2F, one 0-255 current level per pin
  static const uint8_t kRegSoftwareReset = 0x7F;

  static bool writeRegister(uint8_t address, uint8_t reg, uint8_t value)
  {
    Wire.beginTransmission(address);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
  }

  // DIM (current) register of a pin: 0x20-0x23 = P1_0..P1_3, 0x24-0x2B = P0_0..P0_7,
  // 0x2C-0x2F = P1_4..P1_7
  static inline uint8_t dimRegister(int port, int bit)
  {
    if (port == 0) return kRegDimBase + 4 + bit;
    return (bit < 4) ? kRegDimBase + bit : kRegDimBase + 8 + bit;
  }

  static bool initChip(uint8_t address)
  {
    Wire.beginTransmission(address);
    Wire.write(kRegSoftwareReset);
    Wire.write(0x00);
    if (Wire.endTransmission() != 0) return false;

#if WEASEL_LED_SINK_WIRING
    // After a reset every pin is a GPIO output driving LOW, which on the final board
    // turns its LED fully on. First thing: drive them all HIGH (port 0 open-drain
    // released, port 1 at 3V3), which turns every LED off.
    Wire.beginTransmission(address);
    Wire.write(kRegOutput);
    Wire.write(0xFF);
    Wire.write(0xFF);
    if (Wire.endTransmission() != 0) return false;
#else
    delay(10);
#endif

#if !WEASEL_LED_SINK_WIRING
    // Prototype: all pins GPIO outputs (default after reset), Port 0 push-pull, all off
    Wire.beginTransmission(address);
    Wire.write(kRegGlobalCtrl);
    Wire.write(1 << 4);  // GPOMD: Port 0 push-pull (Port 1 is always push-pull)
    if (Wire.endTransmission() != 0) return false;

    Wire.beginTransmission(address);
    Wire.write(kRegConfig);
    Wire.write(0x00);
    Wire.write(0x00);
    if (Wire.endTransmission() != 0) return false;

    Wire.beginTransmission(address);
    Wire.write(kRegOutput);
    Wire.write(0x00);
    Wire.write(0x00);
    if (Wire.endTransmission() != 0) return false;

    return true;
#else
    // Global control: current range (ISEL bits 1:0). GPOMD is irrelevant in LED mode.
    Wire.beginTransmission(address);
    Wire.write(kRegGlobalCtrl);
    Wire.write(kLedCurrentRange & 0x03);
    if (Wire.endTransmission() != 0) return false;

    // All LEDs off (DIM = 0), then all 16 pins to LED mode (0x12 = port 0, 0x13 = port 1)
    for (int i = 0; i < 16; i++)
    {
      if (!writeRegister(address, kRegDimBase + i, 0x00)) return false;
    }
    if (!writeRegister(address, kRegLedModeP0, 0x00)) return false;
    if (!writeRegister(address, kRegLedModeP0 + 1, 0x00)) return false;

    return true;
#endif
  }

  uint8_t frame_[kLedChipCount][16] = { { 0 } };  // desired level [chip][port * 8 + bit], 0-255
#if !WEASEL_LED_SINK_WIRING
  uint8_t writtenBits_[kLedChipCount][2] = { { 0 } };  // last outputs sent [chip][port]
#else
  uint8_t writtenDim_[kLedChipCount][16] = { { 0 } };  // last DIM sent [chip][pin]
#endif
  bool force_ = true;
};
}  // namespace weasel
