#pragma once

#include "alarm_history.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace esphome {
namespace webclock {

enum class Rule { DAILY, WEEKDAYS, DATES, WORKDAY, HOLIDAY };
inline constexpr uint8_t DEFAULT_RING_MINUTES = 10;
inline constexpr int DEFAULT_ALARM_WINDOW = 6;

struct Schedule {
  std::string id;
  uint16_t minute_of_day{0};
  bool enabled{true};
  Rule rule{Rule::DAILY};
  uint8_t weekdays{0};  // Bit 0 is ISO Monday, bit 6 is Sunday.
  bool skip_holidays{false};
  bool silent{false};
  uint8_t volume{100};
  uint8_t ring_minutes{DEFAULT_RING_MINUTES};
  std::vector<int32_t> dates;   // Taipei civil dates as days since 1970-01-01.
  std::vector<int64_t> skipped;  // Exact UTC seconds; see NON_MINUTE_SKIP below.
  std::string name;
  bool muted_on_device{false};

  bool enabled_on_device() const { return enabled && !muted_on_device; }
};

struct Snapshot {
  std::string config_revision;
  std::string schedule_revision;
  std::string holiday_revision;
  std::string event_scope;
  std::vector<Schedule> schedules;
  int32_t holiday_start{0};
  std::vector<uint8_t> days;  // Consecutive days: 0 unknown, 1 workday, 2 holiday.
};

struct Ring {
  bool due{false};
  uint8_t volume{0};
};

struct AlarmLease {
  int64_t server_ms{0};
  uint32_t started{0}, received{0}, duration{0};

  bool active(uint32_t now) const { return now - started < duration; }
  bool clock_ready(uint32_t now, int64_t wall) const {
    const auto expected = (server_ms + uint32_t(now - received)) / 1000;
    return active(now) && wall >= expected - 15 && wall <= expected + 15;
  }
};

// Valid fractional skips cannot equal a schema 2 fixed alarm's whole minute.
// Preserve that distinction instead of truncating fractions and skipping a ring.
constexpr int64_t NON_MINUTE_SKIP = std::numeric_limits<int64_t>::min();

namespace alarm_detail {

inline bool digits(const std::string &value, size_t start, size_t count, int &out) {
  if (start > value.size() || count > value.size() - start)
    return false;
  int parsed = 0;
  for (size_t i = start; i < start + count; ++i) {
    if (value[i] < '0' || value[i] > '9')
      return false;
    parsed = parsed * 10 + value[i] - '0';
  }
  out = parsed;
  return true;
}

// Gregorian civil-date conversion; caller validates the date first.
inline int32_t civil_day(int year, int month, int day) {
  year -= month <= 2;
  const int era = year / 400;
  const int year_of_era = year - era * 400;
  const int day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const int day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + day_of_era - 719468;
}

inline int64_t floor_div(int64_t value, int64_t divisor) {
  return value / divisor - (value % divisor < 0 ? 1 : 0);
}

inline bool supported_time(int64_t utc) {
  const int64_t first = static_cast<int64_t>(civil_day(1, 1, 1)) * 86400 - 28800;
  const int64_t last = (static_cast<int64_t>(civil_day(9999, 12, 31)) + 1) * 86400 - 28800;
  return utc >= first && utc < last;
}

}  // namespace alarm_detail

inline bool parse_date(const std::string &value, int32_t &out) {
  if (value.size() != 10 || value[4] != '-' || value[7] != '-')
    return false;
  int year, month, day;
  if (!alarm_detail::digits(value, 0, 4, year) || !alarm_detail::digits(value, 5, 2, month) ||
      !alarm_detail::digits(value, 8, 2, day) || year < 1 || month < 1 || month > 12 || day < 1)
    return false;
  constexpr int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  if (day > month_days[month - 1] + (month == 2 && leap ? 1 : 0))
    return false;
  out = alarm_detail::civil_day(year, month, day);
  return true;
}

inline bool parse_skip(const std::string &value, int64_t &out) {
  if (value.size() < 25 || value.size() > 32 || value[10] != 'T' || value[13] != ':' ||
      value[16] != ':' || value.compare(value.size() - 6, 6, "+08:00") != 0)
    return false;
  int32_t day;
  int hour, minute, second;
  if (!parse_date(value.substr(0, 10), day) || !alarm_detail::digits(value, 11, 2, hour) ||
      !alarm_detail::digits(value, 14, 2, minute) || !alarm_detail::digits(value, 17, 2, second) ||
      hour > 23 || minute > 59 || second > 59)
    return false;
  const size_t zone = value.size() - 6;
  bool fractional = false;
  if (zone != 19) {
    if (value[19] != '.' || zone < 21 || zone > 26)
      return false;
    for (size_t i = 20; i < zone; ++i) {
      if (value[i] < '0' || value[i] > '9')
        return false;
      fractional = fractional || value[i] != '0';
    }
  }
  out = fractional ? NON_MINUTE_SKIP : static_cast<int64_t>(day) * 86400 + hour * 3600 + minute * 60 +
                                         second - 28800;
  return true;
}

inline bool matches(const Snapshot &snapshot, const Schedule &schedule, int64_t occurrence_utc) {
  if (!schedule.enabled_on_device() || schedule.minute_of_day >= 1440 || occurrence_utc % 60 != 0 ||
      !alarm_detail::supported_time(occurrence_utc))
    return false;
  const int64_t local = occurrence_utc + 28800;
  const int32_t day = static_cast<int32_t>(alarm_detail::floor_div(local, 86400));
  const int minute = static_cast<int>((local - static_cast<int64_t>(day) * 86400) / 60);
  if (minute != schedule.minute_of_day ||
      std::find(schedule.skipped.begin(), schedule.skipped.end(), occurrence_utc) != schedule.skipped.end())
    return false;
  const int64_t index = static_cast<int64_t>(day) - snapshot.holiday_start;
  const uint8_t kind = index >= 0 && static_cast<uint64_t>(index) < snapshot.days.size()
                           ? snapshot.days[static_cast<size_t>(index)]
                           : 0;
  if (schedule.skip_holidays && kind != 1)
    return false;
  switch (schedule.rule) {
    case Rule::DAILY:
      return true;
    case Rule::WEEKDAYS: {
      // 1970-01-01 was Thursday; normalize modulo for dates before the epoch.
      const int weekday = ((day + 3) % 7 + 7) % 7;
      return (schedule.weekdays & (1U << weekday)) != 0;
    }
    case Rule::DATES:
      return std::find(schedule.dates.begin(), schedule.dates.end(), day) != schedule.dates.end();
    case Rule::WORKDAY:
      return kind == 1;
    case Rule::HOLIDAY:
      return kind == 2;
  }
  return false;
}

inline Ring due(const Snapshot &snapshot, int64_t now, int64_t last_fired, int window = DEFAULT_ALARM_WINDOW) {
  Ring result;
  if (!alarm_detail::supported_time(now))
    return result;
  const int64_t minute = alarm_detail::floor_div(now, 60) * 60;
  // ponytail: aggregate same-minute alarms once; per-alarm playback needs a queue.
  if (now - minute >= window || last_fired >= minute)
    return result;
  for (const auto &schedule : snapshot.schedules) {
    if (matches(snapshot, schedule, minute)) {
      result.due = true;
      const uint8_t volume = schedule.silent ? 0 : std::min<uint8_t>(schedule.volume, 100);
      result.volume = std::max(result.volume, volume);
    }
  }
  return result;
}

class ActiveAlarms {
  struct Entry {
    std::string id;
    int64_t occurrence;
    uint32_t started;
    uint8_t minutes, volume;
  };
  std::vector<Entry> entries_;

 public:
  bool ringing() const { return !entries_.empty(); }
  std::string_view audible_id() const {
    for (const auto &entry : entries_) if (entry.volume) return entry.id;
    return {};
  }
  size_t size() const { return entries_.size(); }
  std::string_view name(const std::vector<Schedule> &rows) const {
    for (const auto &row : rows) {
      if (!row.name.empty() && std::any_of(entries_.begin(), entries_.end(),
          [&](const Entry &entry) { return entry.volume && entry.id == row.id; })) return row.name;
    }
    return {};
  }
  void clear() { entries_.clear(); }

  void resume(ActiveAlarms &pending, uint32_t tick) {
    for (auto &entry : pending.entries_) {
      entry.started = tick;
      entries_.push_back(std::move(entry));
    }
    pending.clear();
  }

  void start(const Snapshot &snapshot, int64_t occurrence, uint32_t tick, bool audible_only) {
    for (const auto &row : snapshot.schedules) {
      const auto volume = row.silent ? uint8_t(0) : row.volume;
      if ((!audible_only || volume) && matches(snapshot, row, occurrence))
        entries_.push_back({row.id, occurrence, tick, row.ring_minutes, volume});
    }
  }

  // Admit only unseen occurrences. A failed save suppresses this batch in
  // RAM, but must leave earlier alarms and snoozes playing.
  template<class Save>
  FireResult start_due(const Snapshot &snapshot, int64_t now, int window, uint32_t tick, bool audible_only,
                       RemoteHistory &history, std::string_view scope, Save save) {
    if (!alarm_detail::supported_time(now) || now % 60 >= window) return FireResult::None;
    const auto stamp = now - now % 60;
    const auto prior = entries_.size();
    for (const auto &row : snapshot.schedules) {
      const auto volume = row.silent ? uint8_t(0) : row.volume;
      if ((audible_only && !volume) || !matches(snapshot, row, stamp)) continue;
      const auto key = remote_key(scope, row.id, stamp);
      if (history.seen(stamp, key)) continue;
      history.add(stamp, key);
      entries_.push_back({row.id, stamp, tick, row.ring_minutes, volume});
    }
    if (prior == entries_.size()) return FireResult::None;
    if (save(stamp)) return FireResult::Saved;
    entries_.resize(prior);
    return FireResult::Skipped;
  }

  void reconcile(const Snapshot *snapshot, bool audible_only) {
    if (!snapshot) { clear(); return; }
    const auto &rows = snapshot->schedules;
    for (auto entry = entries_.begin(); entry != entries_.end();) {
      const auto row = std::find_if(rows.begin(), rows.end(), [&](const Schedule &item) { return item.id == entry->id; });
      if (row == rows.end() || !matches(*snapshot, *row, entry->occurrence) ||
          (audible_only && (row->silent || !row->volume))) {
        entry = entries_.erase(entry);
      } else {
        entry->volume = row->silent ? 0 : row->volume;
        entry->minutes = row->ring_minutes;
        ++entry;
      }
    }
  }

  uint8_t expire(uint32_t tick) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [tick](const Entry &entry) {
      return tick - entry.started >= uint32_t(entry.minutes) * 60000;
    }), entries_.end());
    uint8_t volume = 0;
    for (const auto &entry : entries_) volume = std::max(volume, entry.volume);
    return volume;
  }
};

struct AlarmOccurrence {
  int64_t stamp{0};
  std::string_view name;
};

inline AlarmOccurrence next_alarm_occurrence(const Snapshot &snapshot, int64_t now, bool audible_only = true,
                                              int64_t horizon_days = std::numeric_limits<int32_t>::max(),
                                              const RemoteHistory *history = nullptr, std::string_view scope = {}) {
  if (!alarm_detail::supported_time(now)) return {};
  constexpr int64_t day_seconds = 86400, taipei_offset = 28800;
  const auto first_day = alarm_detail::floor_div(now + taipei_offset, day_seconds);
  const auto limit = now + horizon_days * day_seconds;
  AlarmOccurrence next;
  for (const auto &schedule : snapshot.schedules) {
    if (!schedule.enabled_on_device() || schedule.minute_of_day >= 1440 ||
        (audible_only && (schedule.silent || !schedule.volume))) continue;
    const auto consider = [&](int64_t day) {
      const auto stamp = day * day_seconds - taipei_offset + schedule.minute_of_day * 60;
      if (stamp < now || stamp > limit || (next.stamp && stamp > next.stamp) ||
          !matches(snapshot, schedule, stamp) ||
          (history && history->seen(stamp, remote_key(scope, schedule.id, stamp)))) return false;
      if (!next.stamp || stamp < next.stamp || (next.name.empty() && !schedule.name.empty()))
        next = {stamp, schedule.name};
      return true;
    };
    if (schedule.rule == Rule::DATES) {
      for (const auto day : schedule.dates) consider(day);
    } else {
      const bool calendar = schedule.skip_holidays || schedule.rule == Rule::WORKDAY || schedule.rule == Rule::HOLIDAY;
      const int64_t start = calendar ? std::max(first_day, int64_t(snapshot.holiday_start)) : first_day;
      // Each skip can remove at most one occurrence from a daily or weekly rule.
      const int64_t end = calendar ? int64_t(snapshot.holiday_start) + int64_t(snapshot.days.size()) - 1
          : start + (schedule.rule == Rule::WEEKDAYS ? 7 : 1) *
              (int64_t(schedule.skipped.size()) + 1 + (history ? int64_t(history->keys.size()) + 1 : 0));
      for (auto day = start; day <= end && day <= first_day + horizon_days; ++day) {
        if (next.stamp && day > alarm_detail::floor_div(next.stamp + taipei_offset, day_seconds)) break;
        if (consider(day)) break;
      }
    }
  }
  return next;
}

inline int64_t next_alarm(const Snapshot &snapshot, int64_t now, bool audible_only = true) {
  return next_alarm_occurrence(snapshot, now, audible_only, 7).stamp;
}

}  // namespace webclock
}  // namespace esphome
