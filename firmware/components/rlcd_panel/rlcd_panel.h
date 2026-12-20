#pragma once
#include "esphome/components/st7305_rlcd/st7305_rlcd.h"
#include "frame_window.h"
#include "panel_mode.h"
#include <esp_heap_caps.h>
#include <memory>

namespace esphome::rlcd_panel {

class Panel : public st7305_rlcd::ST7305RLCD {
 public:
  void set_partial_updates(bool enabled) { partial_ = enabled; }

  void setup() override {
    ST7305RLCD::setup();
    if (is_failed() || !partial_) return;
    if (width_ == 400 && height_ == 300 && buffer_size_ == FrameWindow::BYTES &&
        col_start_ == 0x12 && col_end_ == 0x2A && row_start_ == 0 && row_end_ == 0xC7) {
      previous_.reset(static_cast<uint8_t *>(heap_caps_malloc(buffer_size_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    }
    if (!previous_) ESP_LOGW("rlcd_panel", "Partial updates unavailable, using full frames");
  }

  using View = std::array<uint8_t, 6>;
  void set_view(View view) {
    if (view != view_) valid_ = false;
    view_ = view;
  }

  bool set_idle(bool idle) {
    if (is_failed()) return false;
    mode_.tick(*this, idle, millis());
    if (mode_.switching()) {
      valid_ = false;
      pending_ = true;
    } else if (pending_) {
      update();
    }
    return mode_.switching();
  }

  void update() override {
    if (is_failed()) return;
    pending_ = mode_.switching();
    if (pending_) return;
    do_update_();
    FrameWindow window;
    if (partial_ && valid_ && previous_) {
      window = FrameWindow::changes(previous_.get(), buffer_);
      if (window.empty()) return;
    }
    // SPI has no panel acknowledgement. Periodically resynchronize a changing
    // image without scheduling extra redraws on an otherwise static clock.
    const bool full = window.empty() || window.size() >= FrameWindow::BYTES * 3 / 4 || partial_count_ >= 120;
    if (full && mode_.phase == PanelMode::High) {
      write_display_();
    } else {
      // Upstream write_display_ unconditionally enters high power mode.
      // In 1 Hz mode even a full fallback must only write RAM.
      write_ram_(full ? nullptr : &window);
    }
    partial_count_ = full ? 0 : partial_count_ + 1;
    if (previous_) {
      std::memcpy(previous_.get(), buffer_, buffer_size_);
      valid_ = true;
    }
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
  void write_ram_(const FrameWindow *window) {
    send_command_(0x2A);
    send_data_(window ? col_start_ + window->x0 : col_start_);
    send_data_(window ? col_start_ + window->x1 - 1 : col_end_);
    send_command_(0x2B);
    send_data_(window ? row_start_ + window->y0 : row_start_);
    send_data_(window ? row_start_ + window->y1 - 1 : row_end_);
    dc_pin_->digital_write(false);
    enable();
    write_byte(0x2C);
    dc_pin_->digital_write(true);
    if (window) {
      window->stream(buffer_, [this](const uint8_t *data, size_t size) { write_array(data, size); });
    } else {
      write_array(buffer_, buffer_size_);
    }
    disable();
  }

  std::unique_ptr<uint8_t, decltype(&heap_caps_free)> previous_{nullptr, heap_caps_free};
  View view_{};
  bool partial_{false}, valid_{false};
  uint8_t partial_count_{0};
  PanelMode mode_;
  bool pending_{false};
};

}  // namespace esphome::rlcd_panel
