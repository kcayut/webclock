#pragma once

#include <algorithm>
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

struct DeskRetry {
  uint8_t failures{0};
  uint32_t next() {
    constexpr uint32_t delays[] = {5000, 15000, 30000, 60000, 120000, 300000};
    const auto delay = delays[failures];
    if (failures + 1u < sizeof(delays) / sizeof(delays[0])) ++failures;
    return delay;
  }
};

// The worker schedules requests. Only the settings page needs the last successful contact.
class DeskLink {
 public:
  static constexpr uint32_t GRACE = 30;
  uint32_t interval() const { return period_.load(); }
  uint32_t freshness_seconds() const { return interval() + GRACE; }
  bool set_interval(uint32_t seconds) {
    if (seconds < 30 || seconds > 180) return false;
    return period_.exchange(seconds) != seconds;
  }
  uint32_t finish(bool success, bool denied, uint32_t seconds) {
    if (success && !denied) {
      retry_ = {};
      last_ = seconds;
      restricted_ = false;
      return interval() * 1000;
    }
    if (denied) restricted_ = true;
    if (restricted_) return 300000;
    return retry_.next();
  }
  uint32_t age(uint32_t seconds) const {
    const auto last = last_.load();
    return last == UINT32_MAX ? UINT32_MAX : seconds - last;
  }
  bool restricted() const { return restricted_; }
  bool recent(uint32_t seconds) const { return !restricted() && age(seconds) < freshness_seconds(); }

 private:
  std::atomic<uint32_t> period_{30};
  DeskRetry retry_;
  std::atomic<uint32_t> last_{UINT32_MAX};
  std::atomic<bool> restricted_{false};
};

// A reminder refresh must not determine when we can learn of an alarm
// scheduled for the next minute. Keep one worker, but track two deadlines.
struct DeskPollPlan {
  static constexpr uint32_t ALARM_MS = 30000;
  uint32_t display_started{0}, display_delay{0};
  DeskRetry display_retry, alarm_retry;
  uint32_t alarm_delay{ALARM_MS};
  bool refresh{true};

  bool display_due(uint32_t now) const {
    return refresh || now - display_started >= display_delay;
  }
  void displayed(uint32_t started, uint32_t now, uint32_t seconds, bool success) {
    refresh = false;
    // Successful intervals run start-to-start. Retry delays start on failure.
    display_started = success ? started : now;
    if (success) display_retry = {};
    display_delay = success ? seconds * 1000 : display_retry.next();
  }
  void alarms_finished(bool success) {
    if (success) alarm_retry = {};
    alarm_delay = success ? ALARM_MS : std::min(ALARM_MS, alarm_retry.next());
  }
  // Independent deadlines: a display outage must not stop alarm renewal,
  // and a successful alarm poll must not cancel display retry backoff.
  uint32_t wait_ms(uint32_t now, uint32_t cycle_started) const {
    auto remaining = [now](uint32_t started, uint32_t period) {
      const auto elapsed = now - started;
      return elapsed >= period ? 1000u : period - elapsed;
    };
    return std::min({remaining(display_started, display_delay), remaining(cycle_started, ALARM_MS), alarm_delay});
  }
};

// A valid snapshot can be installed while the RTC is still catching up
// or the acknowledgement is in transit. Neither makes it a deletion.
enum class AlarmFetch { Failed, Changed, Applied, Ready };

template<class Fetch, class Invalidate>
bool refresh_alarm_offer(Fetch fetch, Invalidate invalidate) {
  auto result = fetch();
  if (result == AlarmFetch::Changed) {
    result = fetch();
    if (result == AlarmFetch::Failed || result == AlarmFetch::Changed) invalidate();
  }
  return result == AlarmFetch::Ready;
}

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
