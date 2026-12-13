#pragma once

#include <atomic>
#include <cstdint>

namespace esphome::webclock {

// The worker schedules requests. Only the settings page needs the last successful contact.
class DeskLink {
 public:
  static constexpr uint32_t GRACE = 30;
  uint32_t finish(bool success, bool denied, uint32_t seconds) {
    if (success && !denied) {
      failures_ = 0;
      last_ = seconds;
      restricted_ = false;
      return 30000;
    }
    if (denied) restricted_ = true;
    if (restricted_) return 300000;
    constexpr uint32_t delays[] = {5000, 15000, 30000, 60000, 120000, 300000};
    const auto delay = delays[failures_];
    if (failures_ + 1u < sizeof(delays) / sizeof(delays[0])) ++failures_;
    return delay;
  }
  uint32_t age(uint32_t seconds) const {
    const auto last = last_.load();
    return last == UINT32_MAX ? UINT32_MAX : seconds - last;
  }
  bool restricted() const { return restricted_; }
  bool recent(uint32_t seconds) const { return !restricted() && age(seconds) < 30 + GRACE; }

 private:
  uint8_t failures_{0};
  std::atomic<uint32_t> last_{UINT32_MAX};
  std::atomic<bool> restricted_{false};
};

struct WifiIcon {
  bool shown{false};
  uint32_t seen{0};

  bool update(bool enabled, bool connected, uint32_t seconds) {
    if (connected) seen = seconds;
    const bool visible = enabled && (connected || (shown && seconds - seen < DeskLink::GRACE));
    if (shown == visible) return false;
    shown = visible;
    return true;
  }
};

}  // namespace esphome::webclock
