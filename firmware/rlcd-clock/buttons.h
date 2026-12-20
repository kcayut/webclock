#pragma once

#include <array>
#include <cstdint>
#ifdef ESP_PLATFORM
#include <driver/gpio.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#endif

namespace rlcd_buttons {
enum class Context {
  Page, SinglePage, MusePage, MuseMenu, MuseBackOnly, MuseConfirmBack, Settings, Menu, Adjust,
  BackOnly, ConfirmBack, Recording, VoiceGuide, PairingGuide, PairingReview, Ringing, Alarm, Snooze, StopPrompt, Unavailable
};
enum class Gesture { None, KeyTap, KeyHold, BootTap };
enum class Action { None, Select, Confirm, Back, Snooze, NextPairingPage };

constexpr bool alarm_hints(Context context) {
  return context == Context::Alarm || context == Context::Snooze || context == Context::StopPrompt;
}

constexpr bool in_page(Context context) {
  return context == Context::Page || context == Context::SinglePage || context == Context::MusePage;
}

constexpr Action action(Context context, Gesture gesture) {
  if (context == Context::Unavailable) return Action::None;
  switch (gesture) {
    case Gesture::None: break;
    case Gesture::KeyTap:
      if (context == Context::Alarm || context == Context::Snooze) return Action::Snooze;
      if (in_page(context)) return Action::Confirm;
      if (context == Context::Settings || context == Context::Menu || context == Context::MuseMenu ||
          context == Context::Adjust) return Action::Select;
      break;
    case Gesture::KeyHold:
      if (!in_page(context) && context != Context::Ringing && context != Context::Alarm) return Action::Back;
      break;
    case Gesture::BootTap:
      if (context == Context::Page || context == Context::MusePage) return Action::Select;
      if (context == Context::PairingGuide) return Action::NextPairingPage;
      if (context != Context::SinglePage && context != Context::BackOnly && context != Context::MuseBackOnly)
        return Action::Confirm;
      break;
  }
  return Action::None;
}

struct Press {
  static constexpr uint32_t hold_ms = 650;
  bool down = false;
  bool armed = false;
  bool reset_on_hold = false;
  uint32_t started = 0;
  Context context_at_press = Context::Unavailable;
  uint32_t review_at_press{};

  void begin(bool visible, uint32_t now, Context context = Context::Unavailable, uint32_t review = 0) {
    down = true;
    reset_on_hold = false;
    armed = visible || alarm_hints(context) || context == Context::PairingReview || context == Context::Recording || context == Context::VoiceGuide;
    started = now;
    context_at_press = context;
    review_at_press = review;
  }
  bool reset_requested(uint32_t now, Context context) const {
    return down && reset_on_hold && context == context_at_press && now - started >= hold_ms;
  }
  Gesture release(uint32_t now, bool boot, Context context = Context::Unavailable, bool keep_back = false,
                  uint32_t review = 0) {
    if (!down) return Gesture::None;
    down = false;
    const bool held = now - started >= hold_ms;
    // A second button may have changed the selected result during a tap.
    if (context_at_press != context || review_at_press != review) {
      // Recording and download can finish while the user is holding Back.
      if (keep_back && held && !boot &&
          (context_at_press == Context::Recording || context_at_press == Context::BackOnly ||
           context_at_press == Context::ConfirmBack) &&
          (context == Context::Menu || context == Context::ConfirmBack)) return Gesture::KeyHold;
      return Gesture::None;
    }
    // With hints hidden, only a navigation hold can act on the first press.
    if (!armed && (boot || !held || context == Context::StopPrompt ||
                   action(context, Gesture::KeyHold) != Action::Back)) return Gesture::None;
    if (boot) return held ? Gesture::None : Gesture::BootTap;
    return held ? Gesture::KeyHold : Gesture::KeyTap;
  }
};

// Keep the leading edge through debounce, even if a whole tap occurs during an SPI frame.
struct StopwatchKey {
  bool raw = false, stable = false;
  uint64_t changed = 0;
  std::array<uint64_t, 4> presses{};
  unsigned count = 0;

  void sample(bool down, uint64_t now) {
    if (down != raw) { raw = down; changed = now; }
    if (raw == stable || now - changed < 25) return;
    stable = raw;
    if (stable && count < presses.size()) presses[count++] = changed;
  }
};

#ifdef ESP_PLATFORM
class StopwatchInput {
 public:
  bool active() const { return running_; }

  StopwatchKey read(bool visible) {
    if (visible != visible_) {
      visible_ = visible;
      if (!visible) {
        if (running_) esp_timer_stop(timer_);
        running_ = false;
        return {};
      }
      if (!timer_) {
        const esp_timer_create_args_t config{.callback = sample_, .arg = this, .dispatch_method = ESP_TIMER_TASK,
                                             .name = "stopwatch_key", .skip_unhandled_events = false};
        if (esp_timer_create(&config, &timer_) != ESP_OK) return {};
      }
      portENTER_CRITICAL(&lock_);
      key_ = {};
      key_.raw = key_.stable = pressed_();  // Ignore a hold carried in from another page.
      portEXIT_CRITICAL(&lock_);
      running_ = esp_timer_start_periodic(timer_, 5000) == ESP_OK;
    }
    if (!running_) return {};
    portENTER_CRITICAL(&lock_);
    const auto result = key_;
    key_.count = 0;
    portEXIT_CRITICAL(&lock_);
    return result;
  }

 private:
  static bool pressed_() { return !gpio_get_level(GPIO_NUM_18); }
  static void sample_(void *arg) {
    auto &self = *static_cast<StopwatchInput *>(arg);
    portENTER_CRITICAL(&self.lock_);
    self.key_.sample(pressed_(), esp_timer_get_time() / 1000);
    portEXIT_CRITICAL(&self.lock_);
  }
  esp_timer_handle_t timer_ = nullptr;
  portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
  StopwatchKey key_;
  bool visible_ = false, running_ = false;
};

inline StopwatchInput stopwatch_input;
#endif

inline uint8_t snooze_minutes = 0;
inline bool hints_visible = false;
inline Press key_press, boot_press;
inline Context (*context)() = [] { return Context::Page; };
}  // namespace rlcd_buttons
