#pragma once

#include "alarm_core.h"
#include <ArduinoJson.h>
#include <cstring>
#include <set>

namespace esphome::webclock {
inline constexpr size_t MAX_SCHEDULES = 64;

inline bool revision(JsonVariantConst value) {
  if (!value.is<const char *>()) return false;
  const char *text = value.as<const char *>();
  if (strlen(text) != 64) return false;
  return std::all_of(text, text + 64, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
inline bool valid_config(JsonObjectConst cfg) {
  return cfg["schema_version"].is<int>() && cfg["schema_version"].as<int>() == 2 &&
         cfg["timezone"].as<std::string>() == "Asia/Taipei" && revision(cfg["config_revision"]) &&
         revision(cfg["schedule_revision"]) && revision(cfg["holiday_revision"]);
}
inline bool same_config(JsonObjectConst a, JsonObjectConst b) {
  return valid_config(a) && valid_config(b) &&
    a["config_revision"].as<std::string>() == b["config_revision"].as<std::string>() &&
    a["schedule_revision"].as<std::string>() == b["schedule_revision"].as<std::string>() &&
    a["holiday_revision"].as<std::string>() == b["holiday_revision"].as<std::string>();
}
inline bool identifier(JsonVariantConst value, size_t max = 80) {
  if (!value.is<const char *>()) return false;
  std::string s = value.as<std::string>();
  return !s.empty() && s.size() <= max && std::all_of(s.begin(), s.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}
inline bool decode_ring_minutes(JsonObjectConst row, uint8_t &minutes) {
  const auto value = row["ring_duration_minutes"];
  if (value.isUnbound()) return true;
  if (!value.is<int>() || value.as<int>() < 1 || value.as<int>() > 60) return false;
  minutes = value.as<int>();
  return true;
}

inline bool decode_schedules(JsonArrayConst rows, Snapshot &result, bool managed = false) {
  if (rows.isNull() || rows.size() > MAX_SCHEDULES) return false;
  std::set<std::string> ids;
  for (JsonObjectConst row : rows) {
    if (!identifier(row["id"]) || !ids.insert(row["id"].as<std::string>()).second ||
        !row["enabled"].is<bool>() || !row["rule"].is<JsonObjectConst>() ||
        !row["skipped_occurrences"].is<JsonArrayConst>() || !row["calendar_link"].isNull()) return false;
    if (managed ? (!row["skip_holidays"].isNull() || !row["type"].isNull())
                : (!row["skip_holidays"].is<bool>() || row["type"] != "alarm")) return false;
    Schedule schedule;
    schedule.id = row["id"].as<std::string>();
    const auto name = row["name"].as<JsonString>();
    if (!name.isNull() && name.size() <= 480 &&
        std::none_of(name.c_str(), name.c_str() + name.size(), [](unsigned char c) { return c < 32 || c == 127; }))
      schedule.name.assign(name.c_str(), name.size());
    schedule.enabled = row["enabled"].as<bool>();
    schedule.skip_holidays = row["skip_holidays"].as<bool>();
    const std::string when = row["time"].as<std::string>();
    int hour, minute;
    if (when.size() != 5 || when[2] != ':' || !alarm_detail::digits(when, 0, 2, hour) ||
        !alarm_detail::digits(when, 3, 2, minute) || hour > 23 || minute > 59) return false;
    schedule.minute_of_day = hour * 60 + minute;
    if (!row["browser_volume"].is<int>() || row["browser_volume"].as<int>() < 0 ||
        row["browser_volume"].as<int>() > 100) return false;
    schedule.volume = row["browser_volume"].as<int>();
    if (!decode_ring_minutes(row, schedule.ring_minutes)) return false;
    if (!identifier(row["browser_sound"], 32)) return false;
    const std::string sound = row["browser_sound"].as<std::string>();
    static const std::set<std::string> legacy_sounds{"bell", "beep", "digital", "chime", "melody", "pulse", "sonar", "silent"};
    if (!managed && !legacy_sounds.count(sound)) return false;
    schedule.silent = sound == "silent";
    auto rule = row["rule"].as<JsonObjectConst>();
    if (rule.size() > 1) return false;
    if (rule.size()) {
      if (rule["weekdays"].is<JsonArrayConst>()) {
        auto values = rule["weekdays"].as<JsonArrayConst>();
        if (values.size() == 0 || values.size() > 7) return false;
        schedule.rule = Rule::WEEKDAYS;
        for (JsonVariantConst value : values) {
          if (!value.is<int>() || value.as<int>() < 1 || value.as<int>() > 7) return false;
          schedule.weekdays |= 1 << (value.as<int>() - 1);
        }
      } else if (rule["dates"].is<JsonArrayConst>()) {
        auto values = rule["dates"].as<JsonArrayConst>();
        if (values.size() == 0 || values.size() > 366) return false;
        schedule.rule = Rule::DATES;
        for (JsonVariantConst value : values) {
          int32_t day;
          if (!value.is<const char *>() || !parse_date(value.as<std::string>(), day)) return false;
          schedule.dates.push_back(day);
        }
      } else if (!managed && rule["workday_only"].is<bool>() && rule["workday_only"].as<bool>()) schedule.rule = Rule::WORKDAY;
      else if (!managed && rule["holiday_only"].is<bool>() && rule["holiday_only"].as<bool>()) schedule.rule = Rule::HOLIDAY;
      else return false;
    }
    if (schedule.rule == Rule::HOLIDAY && schedule.skip_holidays) return false;
    auto skipped = row["skipped_occurrences"].as<JsonArrayConst>();
    if (skipped.size() > 3660) return false;
    for (JsonVariantConst value : skipped) {
      int64_t stamp;
      if (!value.is<const char *>() || !parse_skip(value.as<std::string>(), stamp)) return false;
      schedule.skipped.push_back(stamp);
    }
    result.schedules.push_back(std::move(schedule));
  }
  return true;
}
inline bool decode(JsonObjectConst bundle, Snapshot &snapshot) {
  auto config = bundle["config"].as<JsonObjectConst>();
  auto schedules = bundle["schedules"].as<JsonObjectConst>();
  auto holidays = bundle["holidays"].as<JsonObjectConst>();
  if (!valid_config(config) || !schedules["schedules"].is<JsonArrayConst>() ||
      schedules["revision"].as<std::string>() != config["schedule_revision"].as<std::string>() ||
      holidays["revision"].as<std::string>() != config["holiday_revision"].as<std::string>() ||
      !holidays["schema_version"].is<int>() || holidays["schema_version"].as<int>() != 1 ||
      holidays["timezone"].as<std::string>() != "Asia/Taipei" || !holidays["days"].is<JsonObjectConst>()) return false;
  Snapshot result;
  result.config_revision = config["config_revision"].as<std::string>();
  result.schedule_revision = config["schedule_revision"].as<std::string>();
  result.holiday_revision = config["holiday_revision"].as<std::string>();
  int32_t end;
  if (!parse_date(holidays["coverage"]["start"].as<std::string>(), result.holiday_start) ||
      !parse_date(holidays["coverage"]["end"].as<std::string>(), end) || end < result.holiday_start ||
      end - result.holiday_start > 3660) return false;
  result.days.assign(end - result.holiday_start + 1, 0);
  for (JsonPairConst item : holidays["days"].as<JsonObjectConst>()) {
    int32_t day;
    if (!parse_date(item.key().c_str(), day) || day < result.holiday_start || day > end) return false;
    const std::string type = item.value()["type"].as<std::string>();
    if (type != "workday" && type != "holiday") return false;
    result.days[day - result.holiday_start] = type == "workday" ? 1 : 2;
  }
  if (std::find(result.days.begin(), result.days.end(), 0) != result.days.end()) return false;
  if (!decode_schedules(schedules["schedules"].as<JsonArrayConst>(), result)) return false;
  snapshot = std::move(result);
  return true;
}

inline bool decode_managed_alarms(JsonObjectConst doc, Snapshot &snapshot, AlarmLease &lease) {
  const auto stamp = doc["server_timestamp"];
  const auto issued = doc["lease"]["issued_at"];
  const auto expires = doc["lease"]["expires_at"];
  if (!revision(doc["revision"]) || doc["timezone"] != "Asia/Taipei" ||
      !stamp.is<int64_t>() || !issued.is<int64_t>() || !expires.is<int64_t>()) return false;
  const int64_t start = stamp.as<int64_t>(), end = expires.as<int64_t>();
  if (start <= 0 || start > 253402300799999LL || issued.as<int64_t>() != start ||
      end <= start || end - start > 300000) return false;
  const std::string token = doc["lease_token"].as<std::string>();
  const auto prefix = std::to_string(end) + ".";
  if (token.size() != prefix.size() + 64 || token.compare(0, prefix.size(), prefix) != 0 ||
      !std::all_of(token.begin() + prefix.size(), token.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
      })) return false;
  Snapshot result;
  if (!decode_schedules(doc["schedules"].as<JsonArrayConst>(), result, true)) return false;
  result.schedule_revision = doc["revision"].as<std::string>();
  if (revision(doc["event_scope"])) result.event_scope = doc["event_scope"].as<std::string>();
  snapshot = std::move(result);
  lease.server_ms = start;
  lease.duration = end - start;
  return true;
}
}  // namespace esphome::webclock
