#pragma once

#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esphome/core/application.h"
#include <atomic>

namespace rlcd_power {

// GPIO light-sleep wake uses the same interrupt type register as ESPHome's
// edge detector. Own the interrupts here and leave debounce/actions to GPIO
// binary sensors in polling mode. A wake forces a component pass immediately.
class WakeKeys {
 public:
  bool setup() {
    const auto err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return false;
    for (auto pin : pins_) {
      if (gpio_set_intr_type(pin, GPIO_INTR_ANYEDGE) != ESP_OK ||
          gpio_isr_handler_add(pin, interrupt_, reinterpret_cast<void *>(uintptr_t(pin))) != ESP_OK)
        return false;
    }
    ready_ = esp_sleep_enable_gpio_wakeup() == ESP_OK;
    return ready_;
  }

  bool active() {
    if (triggered_.exchange(false)) return true;
    for (auto pin : pins_) if (gpio_get_level(pin) == 0) return true;
    return false;
  }

  bool arm(bool slow) {
    if (!ready_ || slow == armed_) return ready_;
    bool ok = true;
    for (auto pin : pins_) gpio_intr_disable(pin);
    armed_ = slow;
    for (auto pin : pins_) {
      if (slow) {
        if (gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL) != ESP_OK) ok = false;
      } else {
        gpio_wakeup_disable(pin);
        gpio_set_intr_type(pin, GPIO_INTR_ANYEDGE);
      }
      gpio_intr_enable(pin);
    }
    if (!ok) {
      // Restore normal edge interrupts and keep fast polling on failure.
      arm(false);
      ready_ = false;
      ESP_LOGW("rlcd_power", "GPIO wake unavailable, keeping 16 ms loop");
    }
    return ready_;
  }

 private:
  static void interrupt_(void *arg) {
    // A held low level must not keep retriggering while the loop wakes up.
    if (armed_) gpio_intr_disable(static_cast<gpio_num_t>(reinterpret_cast<uintptr_t>(arg)));
    triggered_ = true;
    esphome::App.wake_loop_any_context();
  }
  static constexpr gpio_num_t pins_[]{GPIO_NUM_1, GPIO_NUM_2, GPIO_NUM_17, GPIO_NUM_18, GPIO_NUM_0};
  static inline std::atomic<bool> triggered_{false}, armed_{false};
  bool ready_{false};
};

inline WakeKeys keys;
}  // namespace rlcd_power
