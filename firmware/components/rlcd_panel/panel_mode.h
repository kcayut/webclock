#pragma once
#include <cstdint>

namespace esphome::rlcd_panel {

// ST7305 section 7.11. Complete the current sequence even if the user presses
// a key midway through it. Never block the main loop or send a frame mid-switch.
struct PanelMode {
  enum Phase { High, LowVoltage, EnteringLow, Low, LeavingLow, HighVoltage };
  Phase phase{High};
  uint32_t since{0};

  bool switching() const { return phase != High && phase != Low; }

  template<class Driver>
  void tick(Driver &driver, bool idle, uint32_t now) {
    const uint32_t elapsed = now - since;
    switch (phase) {
      case LowVoltage:
        if (elapsed < 20) return;
        driver.low_power_mode();
        phase = EnteringLow;
        break;
      case EnteringLow:
        if (elapsed < 100) return;
        phase = Low;
        [[fallthrough]];
      case Low:
        if (idle) return;
        driver.high_power_mode();
        phase = LeavingLow;
        break;
      case LeavingLow:
        if (elapsed < 300) return;
        driver.restore_voltages();
        phase = HighVoltage;
        break;
      case HighVoltage:
        if (elapsed < 20) return;
        phase = High;
        [[fallthrough]];
      case High:
        if (!idle) return;
        driver.restore_voltages();
        phase = LowVoltage;
        break;
    }
    since = now;
  }
};
}  // namespace esphome::rlcd_panel
