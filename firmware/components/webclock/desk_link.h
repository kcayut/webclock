#pragma once

#include <atomic>
#include <cstdint>

namespace esphome::webclock {

// A request can still be in flight when the calendar is reopened with the same filter.
struct AgendaSync {
  std::atomic<uint32_t> requested{0}, finished{0};
  uint32_t received{0};

  static uint32_t view(uint32_t ticket) { return ticket & 3u; }
  bool select(uint32_t filter) {
    const auto previous = requested.load();
    if (view(previous) == filter) return false;
    requested = ((previous & ~3u) + 4u) | filter;
    return true;
  }
  bool pending(uint32_t filter) const { return view(received) != filter || received != requested.load(); }
  bool receive() {
    const auto done = finished.load();
    if (done == received || done != requested.load()) return false;
    received = done;
    return view(done) != 0;
  }
};

// The worker schedules requests. Only the settings page needs the last successful contact.
class DeskLink {
 public:
  static constexpr uint32_t GRACE = 30;
  uint32_t interval() const { return period_.load(); }
  bool set_interval(uint32_t seconds) {
    if (seconds < 30 || seconds > 180) return false;
    return period_.exchange(seconds) != seconds;
  }
  uint32_t finish(bool success, bool denied, uint32_t seconds) {
    if (success && !denied) {
      failures_ = 0;
      last_ = seconds;
      restricted_ = false;
      return interval() * 1000;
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
  bool recent(uint32_t seconds) const { return !restricted() && age(seconds) < interval() + GRACE; }

 private:
  std::atomic<uint32_t> period_{30};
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
