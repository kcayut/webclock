#include "../components/webclock/alarm_core.h"

#include <cassert>
#include <iostream>

using namespace esphome::webclock;

static int32_t day(const std::string &value) {
  int32_t result;
  assert(parse_date(value, result));
  return result;
}

static int64_t stamp(const std::string &value) {
  int64_t result;
  assert(parse_skip(value, result));
  return result;
}

int main() {
  assert(day("1970-01-01") == 0);
  assert(day("1969-12-31") == -1);
  assert(day("2000-03-01") - day("2000-02-28") == 2);
  assert(day("1900-03-01") - day("1900-02-28") == 1);
  assert(day("0001-01-01") == -719162);
  assert(day("9999-12-31") == 2932896);
  int32_t parsed_day = 42;
  for (const auto *bad : {"0000-01-01", "1900-02-29", "2026-02-29", "2026-04-31", "2026-13-01",
                          "2026-00-01", "2026-01-00", "2026-1-01", "2026-01-01x", "202a-01-01"}) {
    assert(!parse_date(bad, parsed_day));
    assert(parsed_day == 42);
  }
  const int64_t monday = stamp("2026-10-05T00:00:00+08:00");
  assert(monday == static_cast<int64_t>(day("2026-10-04")) * 86400 + 16 * 3600);
  assert(stamp("2026-10-05T00:00:00.000000+08:00") == monday);
  assert(stamp("2026-10-05T00:00:00.001+08:00") == NON_MINUTE_SKIP);
  assert(stamp("2026-10-04T23:59:59.999999+08:00") == NON_MINUTE_SKIP);
  assert(stamp("2026-10-05T00:00:01+08:00") == monday + 1);
  int64_t parsed_stamp = 42;
  for (const auto *bad : {"2026-10-05T00:00:00Z", "2026-10-05T00:00:00+00:00", "2026-10-05T00:00:00",
                          "2026-10-05T00:00:00.+08:00", "2026-10-05T00:00:00.0000001+08:00",
                          "2026-10-05T00:00:00.a+08:00", "2026-10-05 00:00:00+08:00",
                          "2026-10-05T24:00:00+08:00", "2026-10-05T00:60:00+08:00",
                          "2026-10-05T00:00:60+08:00", "2026-02-29T00:00:00+08:00"}) {
    assert(!parse_skip(bad, parsed_stamp));
    assert(parsed_stamp == 42);
  }

  assert(!past_resume(480, 480, false) && past_resume(455, 480, false));
  assert(!past_resume(455, 480, true) && !past_resume(480, -1, false));
  Snapshot snapshot;
  snapshot.holiday_start = day("2026-10-03");
  snapshot.days = {1, 2, 1, 0};  // Saturday workday, Sunday holiday, Monday workday, unknown Tuesday.
  Schedule schedule;
  schedule.id = "wake";
  schedule.rule = Rule::WEEKDAYS;
  schedule.weekdays = 1;  // Monday only, despite Sunday in UTC.
  assert(matches(snapshot, schedule, monday));
  assert(!matches(snapshot, schedule, monday - 86400));
  assert(!matches(snapshot, schedule, monday + 60));
  assert(!matches(snapshot, schedule, monday + 1));
  schedule.weekdays = 1 << 6;
  assert(matches(snapshot, schedule, monday - 86400));
  schedule.weekdays = 1 << 3;
  assert(matches(snapshot, schedule, stamp("1970-01-01T00:00:00+08:00")));
  schedule.weekdays = 1 << 2;
  assert(matches(snapshot, schedule, stamp("1969-12-31T00:00:00+08:00")));

  schedule.rule = Rule::WORKDAY;
  assert(matches(snapshot, schedule, monday - 2 * 86400));  // No weekend guessing.
  assert(!matches(snapshot, schedule, monday - 86400));
  assert(!matches(snapshot, schedule, monday + 86400));
  assert(!matches(snapshot, schedule, monday + 2 * 86400));
  schedule.rule = Rule::HOLIDAY;
  assert(matches(snapshot, schedule, monday - 86400));
  assert(!matches(snapshot, schedule, monday));
  assert(!matches(snapshot, schedule, monday + 86400));
  schedule.rule = Rule::DAILY;
  assert(matches(snapshot, schedule, monday + 2 * 86400));
  {
    Snapshot plan;
    plan.schedules = {schedule};
    ActiveAlarms playing;
    RemoteHistory history;
    int writes = 0;
    auto fire = [&](int64_t time, bool saved = true, std::string_view scope = "alpha") {
      return playing.start_due(plan, time, 60, 100, true, history, scope,
          [&](int64_t) { ++writes; return saved; });
    };
    assert(fire(monday + 86400) == FireResult::Saved);
    playing.clear();
    assert(fire(monday + 20) == FireResult::Saved);
    assert(fire(monday + 86400 + 5) == FireResult::None);
    assert(next_alarm_occurrence(plan, monday, true, 7, &history, "alpha").stamp == monday + 172800);
    auto other = schedule;
    other.id = "second";
    plan.schedules.push_back(other);
    assert(next_alarm_occurrence(plan, monday, true, 7, &history, "alpha").stamp == monday);
    assert(fire(monday + 25, false) == FireResult::Skipped);
    assert(playing.size() == 1 && fire(monday + 26) == FireResult::None && writes == 3);
    assert(fire(monday + 27, true, "beta") == FireResult::Saved && writes == 4);
    assert(playing.size() == 3);
    auto reboot = history;
    reboot.import_marker(monday);
    assert(!reboot.legacy && reboot.seen(monday, remote_key("alpha", "wake", monday)));
    history = {};
    history.import_marker(monday + 86400);
    assert(fire(monday + 86400) == FireResult::None);
    assert(fire(monday) == FireResult::Saved);
    plan.schedules.clear();
    for (int i = 0; i < 64; ++i) {
      other.id = std::to_string(i);
      plan.schedules.push_back(other);
    }
    history = {};
    for (int i = 0; i < 8; ++i) {
      playing.clear();
      assert(fire(monday + 86400 * i) == FireResult::Saved && playing.size() == 64);
    }
    playing.clear();
    assert(fire(monday) == FireResult::None && !playing.ringing());
    assert(next_alarm_occurrence(plan, monday, true, 10, &history, "alpha").stamp == monday + 8 * 86400);
  }
  schedule.skip_holidays = true;
  assert(matches(snapshot, schedule, monday));
  assert(!matches(snapshot, schedule, monday - 86400));
  assert(!matches(snapshot, schedule, monday + 86400));
  schedule.rule = Rule::DATES;
  schedule.dates = {day("2026-10-05"), day("2026-10-06")};
  assert(matches(snapshot, schedule, monday));
  assert(!matches(snapshot, schedule, monday + 86400));
  schedule.skip_holidays = false;
  assert(matches(snapshot, schedule, monday + 86400));
  assert(!matches(snapshot, schedule, monday + 2 * 86400));
  schedule.skipped = {NON_MINUTE_SKIP, monday + 1};
  assert(matches(snapshot, schedule, monday));
  schedule.skipped.push_back(monday);
  assert(!matches(snapshot, schedule, monday));
  schedule.skipped.clear();
  schedule.enabled = false;
  assert(!matches(snapshot, schedule, monday));
  schedule.enabled = true;
  schedule.minute_of_day = 1440;
  assert(!matches(snapshot, schedule, monday));
  schedule.minute_of_day = 0;

  snapshot.schedules = {schedule};
  Ring ring = due(snapshot, monday, monday - 60);
  assert(ring.due && ring.volume == 100);
  assert(due(snapshot, monday + 5, monday - 60).due);
  assert(!due(snapshot, monday + 6, monday - 60).due);
  assert(due(snapshot, monday + 59, monday - 60, 60).due);
  assert(!due(snapshot, monday + 60, monday - 60, 60).due);
  assert(!due(snapshot, monday + 59, monday, 60).due);
  assert(!due(snapshot, monday, monday).due);

  // The local mute affects the selected ID even when a refreshed rule is still enabled.
  Snapshot synced = snapshot;
  synced.schedules.front().muted_on_device = true;
  assert(!due(synced, monday, monday - 60).due);
  assert(!next_alarm_occurrence(synced, monday).stamp);
  ActiveAlarms muted_alarm;
  muted_alarm.start(snapshot, monday, 0, true);
  assert(muted_alarm.ringing());
  muted_alarm.reconcile(&synced, true);
  assert(!muted_alarm.ringing());
  synced.schedules.push_back(schedule);
  synced.schedules.back().id = "other";
  assert(due(synced, monday, monday - 60).volume == 100);
  assert(next_alarm_occurrence(synced, monday).stamp == monday);
  assert(!due(snapshot, monday, monday + 86400).due);  // Clock rollback must not replay.
  snapshot.schedules[0].volume = 0;
  ring = due(snapshot, monday, monday - 60);
  assert(ring.due && ring.volume == 0);
  assert(!next_alarm(snapshot, monday) && next_alarm(snapshot, monday, false) == monday);
  snapshot.schedules[0].volume = 100;
  snapshot.schedules[0].silent = true;
  ring = due(snapshot, monday, monday - 60);
  assert(ring.due && ring.volume == 0);
  assert(!next_alarm(snapshot, monday) && next_alarm(snapshot, monday, false) == monday);
  schedule.volume = 35;
  snapshot.schedules.push_back(schedule);
  schedule.volume = 70;
  snapshot.schedules.push_back(schedule);
  ring = due(snapshot, monday, monday - 60);
  assert(ring.due && ring.volume == 70);
  assert(next_alarm(snapshot, monday) == monday);
  assert(!due(snapshot, std::numeric_limits<int64_t>::min(), 0).due);
  assert(!due(snapshot, std::numeric_limits<int64_t>::max(), 0).due);
  assert(!matches(snapshot, schedule, NON_MINUTE_SKIP));
  snapshot.schedules.clear();
  assert(!due(snapshot, monday, monday - 60).due);

  Schedule weekly, dated;
  weekly.name = "Weekly";
  weekly.rule = Rule::WEEKDAYS;
  weekly.weekdays = 1;
  weekly.skipped = {monday, monday + 7 * 86400};
  dated.name = "Date alarm";
  dated.rule = Rule::DATES;
  dated.dates = {day("2026-12-05"), day("2026-10-20")};
  snapshot.schedules = {dated, weekly};
  assert(!next_alarm(snapshot, monday));  // The service driver's seven-day forecast stays bounded.
  const auto following = next_alarm_occurrence(snapshot, monday);
  assert(following.stamp == monday + 14 * 86400 && following.name == "Weekly");
  const auto later = next_alarm_occurrence(snapshot, following.stamp + 1);
  assert(later.stamp == monday + 15 * 86400 && later.name == "Date alarm");
  snapshot.schedules[0].silent = true;
  assert(next_alarm_occurrence(snapshot, following.stamp + 1).stamp == monday + 21 * 86400);
  assert(next_alarm_occurrence(snapshot, following.stamp + 1, false).stamp == later.stamp);

  Schedule short_ring, long_ring;
  short_ring.id = "short";
  short_ring.name = "Morning";
  short_ring.ring_minutes = 1;
  long_ring.id = "long";
  long_ring.name = "Breakfast";
  long_ring.volume = 25;
  snapshot.schedules = {short_ring, long_ring};
  ActiveAlarms active;
  const uint32_t start = UINT32_MAX - 3000;
  active.start(snapshot, monday, start, true);
  assert(active.name(snapshot.schedules) == "Morning" && active.name({}).empty());
  assert(active.name({dated}).empty());
  assert(active.expire(start + 59999) == 100 && active.ringing());
  assert(active.audible_id() == "short");
  assert(active.expire(start + 60000) == 25 && active.ringing());
  assert(active.audible_id() == "long");
  assert(active.name(snapshot.schedules) == "Breakfast");
  assert(active.expire(start + 599999) == 25 && active.ringing());
  assert(active.expire(start + 600000) == 0 && !active.ringing());
  assert(active.name(snapshot.schedules).empty());
  active.start(snapshot, monday, 0, true);
  snapshot.schedules[0].enabled = false;
  active.reconcile(&snapshot, true);
  assert(active.expire(1) == 25);
  assert(active.name(snapshot.schedules) == "Breakfast");
  active.reconcile(nullptr, true);
  assert(!active.ringing());
  // Legacy snapshots may include an active but silent schedule at the same minute.
  snapshot.schedules[0].enabled = true;
  snapshot.schedules[0].silent = true;
  active.start(snapshot, monday, 0, false);
  assert(active.expire(1) == 25 && active.name(snapshot.schedules) == "Breakfast");
  snapshot.schedules[1].volume = 0;
  active.reconcile(&snapshot, false);
  assert(active.name(snapshot.schedules).empty());
  std::cout << "alarm_core checks passed\n";
}
