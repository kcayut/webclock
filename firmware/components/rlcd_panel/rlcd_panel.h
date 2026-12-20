#pragma once
#include "esphome/components/st7305_rlcd/st7305_rlcd.h"
#include "frame_window.h"
#include "panel_mode.h"
#include <esp_heap_caps.h>
#include <memory>
#include <array>
#include <atomic>
#ifdef ESP_PLATFORM
#include "esphome/core/application.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace esphome::rlcd_panel {

class Panel : public st7305_rlcd::ST7305RLCD {
 public:
  void set_partial_updates(bool enabled) { partial_ = enabled; }

  void setup() override {
    ST7305RLCD::setup();
    if (is_failed()) return;
    if (width_ == 400 && height_ == 300 && buffer_size_ == FrameWindow::BYTES &&
        col_start_ == 0x12 && col_end_ == 0x2A && row_start_ == 0 && row_end_ == 0xC7) {
      previous_.reset(static_cast<uint8_t *>(heap_caps_malloc(buffer_size_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    }
    if (!previous_) ESP_LOGW("rlcd_panel", "No frame cache, sending every full frame");
#ifdef ESP_PLATFORM
    if (xTaskCreate(writer_, "rlcd_spi", 4096, this, 1, &worker_) != pdPASS) {
      worker_ = nullptr;
      ESP_LOGW("rlcd_panel", "No SPI worker, using synchronous updates");
    }
#endif
  }

  using View = std::array<uint8_t, 6>;
  void set_view(View view) {
    if (view != view_) valid_ = false;
    view_ = view;
  }

  // The render lambda attaches a wake ID to the frame that actually
  // contains the prompt. A queued frame is not yet a displayed prompt.
  void set_prompt(uint32_t wake) { prompt_ = wake; }
  static constexpr uint32_t NO_HINTS = UINT32_MAX;
  void set_hints(uint32_t hints) { hints_ = hints; }
  uint32_t sent_hints() const { return sent_hints_; }
  bool prompt_sent(uint32_t wake) const {
    return wake && wake == sent_prompt_ && mode_.phase == PanelMode::High;
  }
  bool pending() const { return pending_; }

  bool set_idle(bool idle) {
    if (is_failed()) return false;
    // Only the owner of the framebuffer may touch SPI, including power commands.
    if (busy_) {
      const bool changing = idle != (mode_.phase == PanelMode::Low);
      if (changing) pending_ = true;
      return changing;
    }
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
    // Render only on the main loop. While SPI owns the buffer, coalesce
    // all requests into one redraw from the latest application state.
    pending_ = busy_ || mode_.switching();
    if (pending_) return;
    prompt_ = 0;
    hints_ = NO_HINTS;
    do_update_();
    window_ = {};
    // SPI has no panel acknowledgement. Even an identical redraw is a
    // recovery opportunity after a minute. Do not schedule extra wakeups.
    if (valid_ && previous_ && millis() - last_full_ < 60000) {
      const auto diff = FrameWindow::changes(previous_.get(), buffer_);
      if (diff.empty() && sent_prompt_ == prompt_ && sent_hints_ == hints_) return;
      if (partial_ && !diff.empty() && diff.size() < FrameWindow::BYTES * 3 / 4 && partial_count_ < 120)
        window_ = diff;
    }
    if (window_.full()) last_full_ = millis();
    busy_ = true;
    submit_();
  }

 protected:
  virtual void submit_() {
#ifdef ESP_PLATFORM
    if (worker_) {
      xTaskNotifyGive(worker_);
      return;
    }
#endif
    transmit_();
  }

  void transmit_() {
    if (window_.full() && mode_.phase == PanelMode::High) write_display_();
    else write_ram_();
    partial_count_ = window_.full() ? 0 : partial_count_ + 1;
    if (previous_) {
      std::memcpy(previous_.get(), buffer_, buffer_size_);
      valid_ = true;
    }
    sent_prompt_ = mode_.phase == PanelMode::High ? prompt_ : 0;
    sent_hints_ = hints_;
    busy_ = false;
  }

 public:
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
#ifdef ESP_PLATFORM
  static void writer_(void *arg) {
    auto *panel = static_cast<Panel *>(arg);
    while (true) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      panel->transmit_();
      App.wake_loop_any_context();
    }
  }
  TaskHandle_t worker_{nullptr};
#endif

  void write_ram_() {
    // Upstream write_display_ enters high power mode. Stay in 1 Hz mode
    // for idle writes and always send whole, contiguous RAM rows.
    send_command_(0x2A);
    send_data_(col_start_);
    send_data_(col_end_);
    send_command_(0x2B);
    send_data_(window_.full() ? row_start_ : row_start_ + window_.first);
    send_data_(window_.full() ? row_end_ : row_start_ + window_.end - 1);
    dc_pin_->digital_write(false);
    enable();
    write_byte(0x2C);
    dc_pin_->digital_write(true);
    if (window_.full()) write_array(buffer_, buffer_size_);
    else write_array(buffer_ + window_.first * FrameWindow::STRIDE, window_.size());
    disable();
  }

  std::atomic<bool> busy_{false};
  FrameWindow window_;
  uint32_t prompt_{0};
  std::atomic<uint32_t> sent_prompt_{0};
  uint32_t hints_{NO_HINTS};
  std::atomic<uint32_t> sent_hints_{NO_HINTS};
  uint32_t last_full_{0};
  std::unique_ptr<uint8_t, decltype(&heap_caps_free)> previous_{nullptr, heap_caps_free};
  View view_{};
  bool partial_{false}, valid_{false};
  uint8_t partial_count_{0};
  PanelMode mode_;
  bool pending_{false};
};

}  // namespace esphome::rlcd_panel
