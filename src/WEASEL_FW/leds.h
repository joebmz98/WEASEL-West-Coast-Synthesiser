// =============================================================================
// leds.h — 4x AW9523 LED drivers over I2C
//
// The panel code builds a whole frame (clear(), then set() for every lit LED),
// and flush() writes only the chips whose outputs changed.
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
  // below what the 47R series resistors allow). Full scale per pin, by ISEL:
  //   0 = 37 mA, 1 = 27.75 mA, 2 = 18.5 mA, 3 = 9.25 mA
  // Pin current = full scale * brightness / 256. ISEL 2 makes 100 % roughly the
  // resistor-limited current, so WEASEL_LED_BRIGHTNESS_PERCENT reads naturally.
  static const uint8_t kLedCurrentRange = 2;
  static_assert(WEASEL_LED_BRIGHTNESS_PERCENT >= 0 && WEASEL_LED_BRIGHTNESS_PERCENT <= 100,
                "WEASEL_LED_BRIGHTNESS_PERCENT must be 0-100");
  // 0-255 DIM value; call forceWrite() after changing it
  uint8_t brightness = (uint8_t)((WEASEL_LED_BRIGHTNESS_PERCENT * 255 + 50) / 100);

  bool chipPresent[kLedChipCount] = { false };

  WEASEL_NOINLINE void begin()
  {
    Wire.begin();
    Wire.setClock(kI2cClockHz);  // must come after begin() - begin() resets it to 100 kHz
    for (int chip = 0; chip < kLedChipCount; chip++)
    {
      chipPresent[chip] = initChip(kLedChipAddress[chip]);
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

  // Lights entry `index` of a group (out-of-range indexes are ignored)
  inline void set(const LedLocation* group, int size, int index)
  {
    if (index < 0 || index >= size) return;
    const LedLocation& l = group[index];
    frame_[l.chip][l.port] |= (1 << l.bit);
  }
  template <int N>
  inline void set(const LedLocation (&group)[N], int index) { set(group, N, index); }

  void forceWrite() { force_ = true; }

  // Writes the chips whose outputs changed. `idle` runs after each chip write
  // (each is ~0.5 ms of I2C: don't let MIDI clock wait behind all four).
  WEASEL_NOINLINE void flush(void (*idle)())
  {
    for (int chip = 0; chip < kLedChipCount; chip++)
    {
      if (!chipPresent[chip]) continue;
      if (!force_ && frame_[chip][0] == written_[chip][0] && frame_[chip][1] == written_[chip][1]) continue;

      const uint8_t p0 = frame_[chip][0];
      const uint8_t p1 = frame_[chip][1];
#if !WEASEL_LED_SINK_WIRING
      Wire.beginTransmission(kLedChipAddress[chip]);
      Wire.write(kRegOutput);
      Wire.write(p0);
      Wire.write(p1);
      bool ok = (Wire.endTransmission() == 0);
#else
      // One DIM register per LED that changed (all 16 on a forced write)
      bool ok = true;
      for (int port = 0; port < 2; port++)
      {
        uint8_t changed = force_ ? 0xFF : (uint8_t)(frame_[chip][port] ^ written_[chip][port]);
        for (int b = 0; b < 8; b++)
        {
          if (!((changed >> b) & 1)) continue;
          bool on = (frame_[chip][port] >> b) & 1;
          ok &= writeRegister(kLedChipAddress[chip], dimRegister(port, b), on ? brightness : 0);
        }
      }
#endif
      if (ok)
      {
        written_[chip][0] = p0;
        written_[chip][1] = p1;
      }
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

    delay(10);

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

  uint8_t frame_[kLedChipCount][2] = { { 0 } };    // desired state [chip][port]
  uint8_t written_[kLedChipCount][2] = { { 0 } };  // last state sent to the chip
  bool force_ = true;
};
}  // namespace weasel
