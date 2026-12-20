#pragma once

#include <cstdint>

namespace esphome::rlcd_duplex {

// ES7210 power registers from Espressif esp_codec_dev. Restore ESPHome's
// configured values, without calling setup() (a transient error there permanently
// marks the component failed). A partial transition must be retried in full.
class MicPower {
 public:
  bool ready(bool on) const { return known_ && on_ == on; }

  template<typename Adc> bool apply(Adc &adc, bool on) {
    if (ready(on)) return true;
    bool ok = true;
    if (on) {
      ok &= adc.write_byte(0x01, 0x34);  // Clock gates for all four channels.
      ok &= adc.write_byte(0x06, 0x04);
      ok &= adc.write_byte(0x40, 0xc3);
      for (uint8_t reg = 0x47; reg <= 0x4a; ++reg) ok &= adc.write_byte(reg, 0x08);
      ok &= adc.write_byte(0x4b, 0x0f);
      ok &= adc.write_byte(0x4c, 0x0f);
      ok &= adc.write_byte(0x00, 0x71);
      ok &= adc.write_byte(0x00, 0x41);
    } else {
      for (uint8_t reg = 0x47; reg <= 0x4c; ++reg) ok &= adc.write_byte(reg, 0xff);
      ok &= adc.write_byte(0x40, 0xc0);
      ok &= adc.write_byte(0x01, 0x7f);
      ok &= adc.write_byte(0x06, 0x07);
    }
    known_ = ok;
    on_ = on;
    return ok;
  }

 private:
  bool known_{true}, on_{true};
};

// Put the ES8311 analog path into standby without resetting the clock dividers,
// format or volume. The amplifier must already be off and playback drained.
class OutputPower {
 public:
  bool ready(bool on) const { return known_ && on_ == on; }

  template<typename Dac> bool apply(Dac &dac, bool on) {
    if (ready(on)) return true;
    bool ok = true;
    if (on) {
      ok &= dac.write_byte(0x0d, 0x01);
      ok &= dac.write_byte(0x0e, 0x02);
      ok &= dac.write_byte(0x12, 0x00);
    } else {
      ok &= dac.write_byte(0x0e, 0xff);
      ok &= dac.write_byte(0x12, 0x02);
      ok &= dac.write_byte(0x0d, 0xfc);
    }
    known_ = ok;
    on_ = on;
    return ok;
  }

 private:
  bool known_{true}, on_{true};
};

}  // namespace esphome::rlcd_duplex
