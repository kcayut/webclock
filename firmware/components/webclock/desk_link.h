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
  uint32_t finish(bool success, bool denied, uint32_t seconds, bool fetched = true) {
    if (!fetched && !denied) return restricted_ ? 300000 : interval() * 1000;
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

// All deadlines belong to the network worker. A notification only names
// extra work and cannot move another job's deadline.
struct DeskRequest {
  static constexpr uint8_t Display = 1, Alarms = 2, Local = 4, Status = 8, All = Display | Alarms | Local | Status;
};

struct DeskJob {
  enum Cause : uint8_t { Skip, First, Periodic, Retry, Requested };
  uint32_t started{0}, delay{0}, runs{0};
  DeskRetry retry;
  Cause last{Skip};

  Cause due(uint32_t now, bool requested) const {
    if (requested) return Requested;
    if (last == Skip) return First;
    if (now - started < delay) return Skip;
    return retry.failures ? Retry : Periodic;
  }
  void finish(Cause cause, uint32_t start, uint32_t now, uint32_t period, bool success, uint32_t limit) {
    if (!cause) return;
    last = cause;
    ++runs;
    started = success ? start : now;
    if (success) retry = {};
    delay = success ? period : std::min(limit, retry.next());
  }
  uint32_t remaining(uint32_t now) const {
    const auto elapsed = now - started;
    // A different job may have used the rest of our time slice.
    return elapsed >= delay ? 1u : delay - elapsed;
  }
};

struct DeskPollPlan {
  static constexpr uint32_t ALARM_MS = 30000, STATUS_MS = 60000;
  DeskJob display, alarms, status;
  struct Work {
    DeskJob::Cause display, alarms, status;
    bool local;
  };
  Work due(uint32_t now, uint8_t requests, bool paired) const {
    const auto alarm = alarms.due(now, requests & DeskRequest::Alarms);
    return {display.due(now, requests & DeskRequest::Display), alarm,
            paired ? status.due(now, requests & DeskRequest::Status) : DeskJob::Skip,
            paired && (alarm || (requests & DeskRequest::Local))};
  }
  uint32_t wait_ms(uint32_t now, bool paired) const {
    const auto wait = std::min(display.remaining(now), alarms.remaining(now));
    return paired ? std::min(wait, status.remaining(now)) : wait;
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
