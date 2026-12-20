#pragma once
#include "esphome/components/st7305_rlcd/st7305_rlcd.h"
#include "panel_mode.h"

namespace esphome::rlcd_panel {

class Panel : public st7305_rlcd::ST7305RLCD {
 public:
  bool set_idle(bool idle) {
    if (is_failed()) return false;
    mode_.tick(*this, idle, millis());
    if (pending_ && !mode_.switching()) update();
    return mode_.switching();
  }

  void update() override {
    if (is_failed()) return;
    pending_ = mode_.switching();
    if (pending_) return;
    if (mode_.phase == PanelMode::High) {
      ST7305RLCD::update();
      return;
    }
    // Upstream write_display_ sends 0x38 unconditionally. Preserve 1 Hz
    // scanout across minute changes and reminder pages by writing RAM only.
    do_update_();
    send_command_(0x2A);
    send_data_(col_start_);
    send_data_(col_end_);
    send_command_(0x2B);
    send_data_(row_start_);
    send_data_(row_end_);
    dc_pin_->digital_write(false);
    enable();
    write_byte(0x2C);
    dc_pin_->digital_write(true);
    write_array(buffer_, buffer_size_);
    disable();
  }

  // Reapply both voltage banks and their selector from the pinned
  // Waveshare 400x300 initialization, without changing the panel bias.
  void restore_voltages() {
    for (auto reg : {0xC1, 0xC2, 0xC4, 0xC5}) {
      send_command_(reg);
      const uint8_t value = reg == 0xC1 ? 0x69 : reg == 0xC4 ? 0x4B : 0x19;
      for (int i = 0; i < 4; ++i) send_data_(value);
    }
    send_command_(0xC9);
    send_data_(0x00);
  }

 private:
  PanelMode mode_;
  bool pending_{false};
};

}  // namespace esphome::rlcd_panel
