#pragma once

#include "desk_sync.h"

namespace esphome::webclock {

enum class DeskAccess : uint8_t { Checking, Active, Paused, Revoked };

struct DeskRetention {
  enum Item : uint8_t { Display = 1, Memos = 2, Calendar = 4, Alarms = 8 };
  DeskAccess state{DeskAccess::Checking};
  uint8_t keep{0};
  bool public_memos{false};
  std::string revision, owner, device;
  int64_t server_ms{0};
};

inline const char *retention_state(DeskAccess state) {
  switch (state) {
    case DeskAccess::Active: return "active";
    case DeskAccess::Paused: return "paused";
    case DeskAccess::Revoked: return "revoked";
    default: return "";
  }
}

inline bool retention_notice(int status, JsonVariantConst code) {
  return status == 403 && (code == "sync_paused" || code == "sync_revoked");
}

inline bool retention_string(JsonVariantConst field, size_t limit) {
  const auto value = field.as<JsonString>();
  return !value.isNull() && value.size() && value.size() <= limit &&
      std::none_of(value.c_str(), value.c_str() + value.size(), [](unsigned char c) { return c < 32 || c == 127; });
}

inline bool decode_retention(const JsonDocument &doc, DeskRetention &policy) {
  DeskRetention result;
  const auto state = doc["state"];
  if (state == "active") result.state = DeskAccess::Active;
  else if (state == "paused") result.state = DeskAccess::Paused;
  else if (state == "revoked") result.state = DeskAccess::Revoked;
  else return false;
  const auto rev = doc["revision"].as<JsonString>();
  if (doc.overflowed() || rev.isNull() || rev.size() != 64 ||
      !std::all_of(rev.c_str(), rev.c_str() + rev.size(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
      }) || !retention_string(doc["owner_id"], 256) || !retention_string(doc["device_id"], 256) || !doc["keep"].is<JsonArrayConst>() ||
      !doc["public_memos"].is<bool>() || !(result.server_ms = desk_server_time(doc))) return false;
  result.revision = doc["revision"].as<std::string>();
  result.owner = doc["owner_id"].as<std::string>();
  result.device = doc["device_id"].as<std::string>();
  result.public_memos = doc["public_memos"].as<bool>();
  for (const auto item : doc["keep"].as<JsonArrayConst>()) {
    if (item == "display") result.keep |= DeskRetention::Display;
    else if (item == "memos") result.keep |= DeskRetention::Memos;
    else if (item == "calendar") result.keep |= DeskRetention::Calendar;
    else if (item == "alarms") result.keep |= DeskRetention::Alarms;
    else if (item != "ringtones") return false;
  }
  policy = std::move(result);
  return true;
}

enum class RetentionReply { Legacy, Retry, Reject, Policy };

inline RetentionReply retention_reply(int status, const JsonDocument &doc, bool allow_legacy, DeskRetention &policy) {
  if (status == 200) return decode_retention(doc, policy) ? RetentionReply::Policy : RetentionReply::Reject;
  if (status == 404 && allow_legacy) return RetentionReply::Legacy;
  if (status == 401 || status == 403 || status == 404) return RetentionReply::Reject;
  return RetentionReply::Retry;
}

inline bool restore_desk_retention(const JsonDocument &cache, const std::string &scope, DeskRetention &policy) {
  if (cache["scope"] != scope) return false;
  JsonDocument doc;
  doc.set(cache["policy"]);
  DeskRetention restored;
  if (!decode_retention(doc, restored) || restored.state == DeskAccess::Active) return false;
  policy = std::move(restored);
  return true;
}

enum class RetentionAck { Retry, Refresh, Complete };

inline RetentionAck retention_ack(int status, const JsonDocument &doc) {
  if (status == 409) return RetentionAck::Refresh;
  return status == 200 && doc["status"] == "acknowledged" ? RetentionAck::Complete : RetentionAck::Retry;
}

inline bool same_retention_identity(const DeskRetention &previous, const DeskRetention &next) {
  return previous.owner == next.owner && previous.device == next.device;
}

inline bool same_retention_decision(const DeskRetention &previous, const DeskRetention &next) {
  return same_retention_identity(previous, next) && previous.state == next.state && previous.revision == next.revision &&
         previous.keep == next.keep && previous.public_memos == next.public_memos;
}

inline DeskJournal without_received_daily(const DeskJournal &old, DailySetting local, bool revoked) {
  DeskJournal clean;
  clean.alarm.value = local.value;
  clean.alarm.skip = local.skip;
  if (!revoked) {
    // Keep local edits and their sequence without re-creating a slot or uploading the standalone alarm.
    clean.alarm.binding = old.alarm.binding;
    clean.alarm.generation = old.alarm.generation;
    if (old.alarm.detached()) {
      clean.alarm.base = -2;
      clean.alarm.value %= 1440;
      clean.alarm.skip = 0;
    }
    clean.sequence = old.sequence;
    clean.count = old.count;
    std::copy_n(old.pending.begin(), old.count, clean.pending.begin());
  }
  return clean;
}

inline JsonDocument private_retention_display(const JsonDocument &response) {
  JsonDocument result;
  for (const char *key : {"settings", "is_holiday", "calendar_week", "calendar_month"})
    if (!response[key].isUnbound()) result[key].set(response[key]);
  auto rows = result["events"].to<JsonArray>();
  for (auto row : response["events"].as<JsonArrayConst>()) {
    if (row["kind"] == "calendar" || (row["kind"] == "reminder" && row["audience"] == "paired"))
      rows.add(row);
  }
  return result;
}

inline JsonDocument remaining_control_profile(const std::string &url, const std::string &token) {
  JsonDocument profile;
  profile["url"] = url;
  profile["control"] = token;
  profile["display"] = "";
  profile["local_http"] = url.compare(0, 7, "http://") == 0;
  return profile;
}

inline bool can_add_daily(JsonArrayConst rows, const std::string &id, const DeskAck &daily, bool native) {
  if (!native || id.empty() || rows.size() >= MAX_SCHEDULES || daily.remote.value < 0 || daily.remote.value >= 2880) return false;
  for (auto row : rows) if (row["id"] == id) return false;
  return true;
}

inline void add_retained_daily(JsonArray rows, const std::string &id, const DeskAck &daily, bool native) {
  if (rows.isNull() || !can_add_daily(rows, id, daily, native)) return;
  auto alarm = rows.add<JsonObject>();
  char time[6];
  snprintf(time, sizeof(time), "%02u:%02u", unsigned(daily.remote.value / 60 % 24), unsigned(daily.remote.value % 60));
  alarm["id"] = id;
  alarm["time"] = std::string(time);
  alarm["enabled"] = daily.remote.value >= 1440;
  alarm["browser_volume"] = 100;
  alarm["browser_sound"] = "bell";
  if (daily.ring_minutes) alarm["ring_duration_minutes"] = daily.ring_minutes;
  alarm["rule"].to<JsonObject>();
  auto skipped = alarm["skipped_occurrences"].to<JsonArray>();
  if (daily.consumed_minute) skipped.add(skip_time(daily.consumed_minute));
  if (daily.remote.skip) skipped.add(skip_time(daily.remote.skip));
}

// Rebuild from bounded, decoded rows so the cache never includes private response metadata.
inline JsonDocument retained_display(const DeskTicker &source, uint8_t keep) {
  JsonDocument doc;
  auto rows = doc["events"].to<JsonArray>();
  for (const auto &item : source.messages) {
    const bool memo = item.kind == DeskMessage::Reminder;
    const bool calendar = item.kind == DeskMessage::Calendar;
    if ((memo && (keep & DeskRetention::Memos)) || (calendar && (keep & DeskRetention::Calendar))) {
      auto row = rows.add<JsonObject>();
      row["kind"] = memo ? "reminder" : "calendar";
      row["time"] = item.time;
      row["text"] = item.text;
      if (item.visible_until) row["visible_until"] = item.visible_until;
    }
  }
  if (keep & DeskRetention::Display) {
    doc["settings"]["message_duration"] = source.message_seconds;
    doc["settings"]["message_transition"] = source.transition == DeskTicker::Left ? "left" :
                                          source.transition == DeskTicker::Up ? "up" : "fade";
  }
  if (keep & DeskRetention::Calendar) {
    doc["is_holiday"] = source.holiday;
    if (source.week.front().day) {
      auto week = doc["calendar_week"].to<JsonArray>();
      for (const auto &entry : source.week) {
        auto day = week.add<JsonObject>();
        time_t date = int64_t(entry.day) * 86400;
        struct tm civil{};
        char text[11]{};
        if (!gmtime_r(&date, &civil) || !strftime(text, sizeof(text), "%Y-%m-%d", &civil)) break;
        day["date"] = std::string(text);
        day["text"] = entry.text;
        day["count"] = entry.count;
      }
    }
    if (source.month_start) {
      time_t date = int64_t(source.month_start) * 86400;
      struct tm civil{};
      char text[11]{};
      if (gmtime_r(&date, &civil) && strftime(text, sizeof(text), "%Y-%m-%d", &civil)) {
        doc["calendar_month"]["date"] = std::string(text);
        doc["calendar_month"]["mask"] = source.month_mask;
      }
    }
  }
  return doc;
}

inline bool expire_retained_messages(DeskTicker &ticker, int64_t now_ms) {
  auto &items = ticker.messages;
  const auto removed = std::remove_if(items.begin(), items.end(), [now_ms](const DeskMessage &item) {
    return item.visible_until && (now_ms <= 0 || item.visible_until <= now_ms);
  });
  if (removed == items.end()) return false;
  items.erase(removed, items.end());
  const auto remaining = retained_display(ticker, DeskRetention::Memos | DeskRetention::Calendar | DeskRetention::Display);
  ticker_lines(remaining, false, ticker, true);
  return true;
}

inline void retention_counts(JsonObject counts, JsonVariantConst display, size_t alarms, bool rlcd, int64_t now_ms = 0) {
  if (rlcd) counts["display"] = display["settings"].is<JsonObjectConst>() ? 1 : 0;
  unsigned memos = 0, calendar = 0;
  for (auto row : display["events"].as<JsonArrayConst>()) {
    const auto until = row["visible_until"] | int64_t{0};
    if (until && until <= now_ms) continue;
    memos += row["kind"] == "reminder";
    calendar += row["kind"] == "calendar";
  }
  const auto week = display["calendar_week"].as<JsonArrayConst>();
  if (!week.isNull()) {
    calendar = std::max(calendar, week[0]["count"] | 0u);
    for (size_t day = 1; day < week.size(); ++day) calendar += week[day]["count"] | 0u;
  }
  counts["memos"] = memos;
  counts["calendar"] = calendar;
  counts["alarms"] = alarms;
}

struct RetainedAlarmWindow {
  int64_t start_ms{0}, end_ms{0};

  bool valid() const { return start_ms >= 1577836800000LL && end_ms > start_ms && end_ms - start_ms <= 300000; }
  bool active(int64_t wall) const { return valid() && wall * 1000 >= start_ms && wall * 1000 < end_ms; }
  bool covers(int64_t stamp) const { return valid() && stamp > 0 && stamp * 1000 < end_ms && (stamp + 60) * 1000 > start_ms; }
};

inline bool decode_retained_alarms(JsonVariantConst doc, Snapshot &snapshot, RetainedAlarmWindow &window) {
  const auto start = doc["issued_at"], end = doc["expires_at"];
  if (!revision(doc["revision"]) || !start.is<int64_t>() || !end.is<int64_t>()) return false;
  RetainedAlarmWindow bounds{start.as<int64_t>(), end.as<int64_t>()};
  if (!bounds.valid() || !decode_schedules(doc["schedules"].as<JsonArrayConst>(), snapshot, true)) return false;
  snapshot.schedule_revision = doc["revision"].as<std::string>();
  window = bounds;
  return true;
}

}  // namespace esphome::webclock
