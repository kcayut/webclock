#pragma once
#include "desk_sync.h"
#include <array>

namespace esphome::webclock {

// One audible session per clock, even for simultaneous schedules. Timer and
// Pomodoro prompts use a different path. No alarm names leave the device.
struct AlarmObservation {
  std::string scope, session;
  uint32_t sequence{}, tick{};
  int64_t stamp{}, changed{};
  const char *event{};
  uint8_t minutes{};
};

struct AlarmSession {
  std::string id;
  uint32_t sequence{}, sampled{};
  int64_t changed{};
  bool active{};

  const char *observe(bool ringing, bool cancelled, uint32_t tick) {
    if (!active && !ringing) return nullptr;
    if (active == ringing && tick - sampled < 6000) return nullptr;
    if (active != ringing) {
      ++sequence;
      changed = 0;
    }
    sampled = tick;
    active = ringing;
    return ringing ? "alarm_started" : cancelled ? "alarm_cancelled" : "alarm_timeout";
  }

  bool finish() {
    if (!active) return false;
    active = false;
    changed = 0;
    ++sequence;
    return true;
  }
};

struct DeskSnooze {
  struct Batch {
    ActiveAlarms rings;
    AlarmSession session;
    uint32_t started, delay;
  };
  std::vector<Batch> remote;
  DeskAlarm daily;
  AlarmSession daily_session;
  uint32_t daily_start{}, daily_delay{}, duration{};

  static bool valid(int minutes) { return minutes == 5 || minutes == 10 || minutes == 15; }

  void defer(ActiveAlarms &rings, const DeskAlarm *local, uint32_t limit, uint32_t tick, uint8_t minutes,
             const AlarmSession &session = {}) {
    if (!valid(minutes)) return;
    if (rings.ringing()) {
      remote.push_back({std::move(rings), session, tick, minutes * 60000u});
      rings.clear();
    }
    if (local) {
      daily_session = session;
      daily = *local;
      daily_start = tick;
      daily_delay = minutes * 60000u;
      duration = limit;
    }
  }

  int64_t next(int64_t now, uint32_t tick, int64_t after) const {
    int64_t result = 0;
    auto consider = [&](uint32_t started, uint32_t delay) {
      const auto elapsed = tick - started;
      if (elapsed >= delay) return;
      const auto stamp = now + (delay - elapsed + 999) / 1000;
      if (stamp >= after && (!result || stamp < result)) result = stamp;
    };
    consider(daily_start, daily_delay);
    for (const auto &batch : remote) consider(batch.started, batch.delay);
    return result;
  }

  void reconcile(const Snapshot *snapshot, bool audible_only) {
    for (auto &batch : remote) batch.rings.reconcile(snapshot, audible_only);
    remote.erase(std::remove_if(remote.begin(), remote.end(),
        [](const Batch &batch) { return !batch.rings.ringing(); }), remote.end());
  }

  // A clock correction or lease renewal can temporarily prevent ringing.
  // Keep a future snooze only while the original assignment still exists.
  // Never replay a deadline missed while authorization or time was invalid.
  void unavailable(uint32_t tick, bool same_assignment) {
    if (!same_assignment) {
      remote.clear();
      return;
    }
    remote.erase(std::remove_if(remote.begin(), remote.end(), [tick](const Batch &batch) {
      return tick - batch.started >= batch.delay;
    }), remote.end());
  }

  bool resume(ActiveAlarms &active, AlarmSession &session, uint32_t tick) {
    bool resumed = false;
    for (auto it = remote.begin(); it != remote.end();) {
      if (tick - it->started < it->delay) { ++it; continue; }
      if (!session.active && !active.ringing()) session = it->session;
      active.resume(it->rings, tick);
      it = remote.erase(it);
      resumed = true;
    }
    return resumed;
  }

  bool take(const DeskAlarm &current, bool allowed, uint32_t tick) {
    if (!daily_delay) return false;
    if (!allowed || daily.binding != current.binding || daily.generation != current.generation ||
        daily.value != current.value || daily.skip != current.skip) {
      daily_delay = 0;
      return false;
    }
    if (tick - daily_start < daily_delay) return false;
    daily_delay = 0;
    return true;
  }
};

struct AlarmSources {
  bool daily{}, local{}, remote{};
  bool active() const { return daily || local || remote; }
};

// The schedule stores decide eligibility. This is the clock's single
// audible session, shared by daily, BLE slots and assigned schedules.
struct AlarmCoordinator {
  AlarmSession session;
  DeskSnooze snooze;
  std::array<AlarmSession, 8> local_sessions{};
  bool cancelled{};
  FireResult failure{FireResult::None};

  void outcome(FireResult result) {
    if (result == FireResult::Skipped || (result == FireResult::Volatile && failure == FireResult::None))
      failure = result;
  }
  FireResult take_failure() {
    const auto result = failure;
    failure = FireResult::None;
    return result;
  }
  AlarmSession last_snoozed;
  AlarmSession cancel_snoozes() {
    snooze = {};
    local_sessions = {};
    auto prior = std::move(last_snoozed);
    last_snoozed = {};
    if (!prior.id.empty()) {
      ++prior.sequence;
      prior.changed = 0;
    }
    return prior;
  }
  void clear_scope() {
    last_snoozed = {};
    snooze.remote.clear();
    snooze.daily_session = {};
    local_sessions = {};
    // Keep a sounding clock sounding without relaying the old session to
    // a different account. A fresh ID is only issued on a new start.
    const bool active = session.active;
    session = {};
    session.active = active;
  }
  const char *observe(AlarmSources sources, uint32_t tick) {
    if (sources.active()) last_snoozed = {};
    const auto event = session.observe(sources.active(), cancelled, tick);
    cancelled = false;
    return event;
  }
  void defer(ActiveAlarms &remote, const DeskAlarm *daily, uint32_t limit,
             uint32_t tick, uint8_t minutes, uint8_t local_mask) {
    if (!DeskSnooze::valid(minutes)) return;
    last_snoozed = session;
    snooze.defer(remote, daily, limit, tick, minutes, session);
    for (size_t i = 0; i < local_sessions.size(); ++i)
      if (local_mask & (1u << i)) local_sessions[i] = session;
    session = {};
  }
  void resume_local(uint8_t mask) {
    for (size_t i = 0; i < local_sessions.size(); ++i) {
      if (!(mask & (1u << i))) continue;
      if (!session.active && session.id.empty()) session = local_sessions[i];
      local_sessions[i] = {};
    }
  }
};
}  // namespace esphome::webclock
