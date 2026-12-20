#pragma once

#include "sync_codec.h"
#include <array>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace esphome::webclock {

// USB pairing grants the device its own daily slot. A second, legacy snapshot
// of that slot would still ring after an offline edit or cancellation.
inline bool subscribe_legacy_schedules(bool usb_paired, bool group_display) {
  return !usb_paired && !group_display;
}

// Persist the local value and its last acknowledged ancestor together.
// -1 = new daily slot, -2 = deleted or converted into a server-managed rule.
// The original "daily" preference retains this layout for firmware upgrades.
struct LegacyDeskAlarm {
  int value{-1}, base{-1};
  uint32_t generation{0};
  uint64_t binding{0};
};

struct DeskAlarm : LegacyDeskAlarm {
  int skip{0}, base_skip{0};  // Exact epoch minutes, zero means no skip.
  bool detached() const { return base == -2; }
  bool matches(int next) const { return !detached() && value == next; }
  void save(int next, int next_skip = 0) {
    if (detached()) { ++generation; base = -1; }
    skip = next_skip;
    value = next;
  }
};

struct DailySetting {
  int value, skip;
  bool operator==(const DailySetting &other) const { return value == other.value && skip == other.skip; }
};
struct DeskRingOverride {
  uint64_t binding{0};
  uint32_t generation{0};
  uint8_t minutes{0};
  bool applies(const DeskAlarm &alarm) const {
    return binding && binding == alarm.binding && generation == alarm.generation && alarm.base >= 0 &&
           minutes >= 1 && minutes <= 60;
  }
};
struct DeskConsumedSkip {
  uint64_t binding{0};
  uint32_t generation{0};
  int minute{0};
  int for_alarm(const DeskAlarm &alarm) const {
    return alarm.binding == binding && alarm.generation == generation && alarm.base != -2 ? minute : 0;
  }
};
struct DeskAck { DeskAlarm sent; DailySetting remote; int consumed_minute{0}; uint8_t ring_minutes{0}; };

enum class DeskEdit : uint8_t { Set, Skip, Resume };

struct DeskOperation {
  uint64_t binding;
  uint32_t sequence, generation;
  int value, skip;
  DeskEdit kind;
};

struct DeskJournal {
  DeskAlarm alarm;
  uint32_t sequence{0}, count{0};
  std::array<DeskOperation, 64> pending{};

  bool save(int value, int skip, bool paired, DeskEdit kind = DeskEdit::Set) {
    if (paired && (count == pending.size() || sequence == UINT32_MAX)) return false;
    const int occurrence = kind == DeskEdit::Resume ? alarm.skip : skip;
    alarm.save(value, skip);
    if (paired) pending[count++] = {alarm.binding, ++sequence, alarm.generation, value, occurrence, kind};
    return true;
  }

  bool acknowledge(uint64_t binding, uint32_t generation, uint32_t through, bool detached) {
    auto begin = pending.begin(), end = begin + count;
    auto accepted = std::find_if(begin, end, [&](const DeskOperation &op) {
      return op.binding == binding && op.generation == generation && op.sequence == through;
    });
    if (accepted == end) return false;
    if (alarm.binding == binding && alarm.generation == generation) {
      alarm.base = detached ? -2 : accepted->value;
      alarm.base_skip = detached || accepted->kind == DeskEdit::Resume ? 0 : accepted->skip;
      if (detached && !std::any_of(accepted + 1, end, [&](const DeskOperation &op) {
            return op.binding == binding && op.generation == generation;
          })) {
        alarm.value %= 1440;
        alarm.skip = 0;
      }
    }
    count = std::remove_if(begin, end, [&](const DeskOperation &op) {
      return op.binding == binding && op.generation == generation && op.sequence <= through;
    }) - begin;
    return true;
  }
};

struct DeskSyncAck {
  DeskAck poll;
  uint64_t binding{0};
  uint32_t generation{0}, through{0}, sequence{0};
  bool detached{false};
};

inline void apply_ack(DeskAlarm &state, const DeskAck &ack, int &server_skip_minute) {
  if (state.binding != ack.sent.binding || state.generation != ack.sent.generation ||
      state.base != ack.sent.base || state.base_skip != ack.sent.base_skip) return;
  if (ack.consumed_minute) server_skip_minute = ack.consumed_minute;
  const bool unedited = state.value == ack.sent.value && state.skip == ack.sent.skip;
  if (ack.remote.value == -2 && !unedited) {
    ++state.generation;
    state.base = -1;
    state.base_skip = 0;
    return;
  }
  if (unedited) {
    state.value = ack.remote.value == -2 ? state.value % 1440 : ack.remote.value;
    state.skip = ack.remote.skip;
  }
  state.base = ack.remote.value;
  state.base_skip = ack.remote.skip;
}

inline std::string skip_time(int minute) {
  time_t taipei = int64_t(minute) * 60 + 8 * 3600;
  struct tm civil{};
  char stamp[32];
  if (!gmtime_r(&taipei, &civil) || !strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:00+08:00", &civil))
    return {};
  return stamp;
}

template<class Call>
bool ensure_mirror(const std::string &device, uint32_t generation, std::string &item_id, Call call) {
  if (!item_id.empty()) return true;
  JsonDocument body, doc;
  // Native slots derive their identity and fixed initial fields from the device Bearer.
  if (device.empty()) {
    body["generation"] = generation;
  } else {
    body["request_id"] = device + "-daily-" + std::to_string(generation);
    auto row = body["schedule"].to<JsonObject>();
    row["name"] = "桌鐘每日鬧鐘 " + device;
    row["time"] = "07:00";
    row["enabled"] = false;
  }
  int status = call("POST", device.empty() ? "/daily-alarm" : "/schedules", body, doc);
  if ((status != 200 && status != 201) || !identifier(doc["schedule"]["id"])) return false;
  item_id = doc["schedule"]["id"].as<std::string>();
  return true;
}

template<class Call>
bool send_desk_operations(const DeskJournal &journal, uint32_t generation, const std::string &device,
                          std::string &item_id, DeskSyncAck &ack, Call call) {
  if (!ensure_mirror(device, generation, item_id, call)) return false;
  JsonDocument body, doc;
  if (!device.empty()) body["device_id"] = device;
  body["generation"] = generation;
  auto operations = body["operations"].to<JsonArray>();
  for (uint32_t i = 0; i < journal.count; ++i) {
    const auto &op = journal.pending[i];
    if (op.binding != journal.alarm.binding || op.generation != generation) continue;
    auto row = operations.add<JsonObject>();
    row["sequence"] = op.sequence;
    row["value"] = op.value;
    row["skip"] = op.skip;
    row["kind"] = op.kind == DeskEdit::Skip ? "skip" : op.kind == DeskEdit::Resume ? "resume" : "set";
  }
  if (body.overflowed() || operations.size() == 0 || call("POST", device.empty() ? "/daily-alarm" : "/desk-operations", body, doc) != 200 ||
      doc.overflowed() || doc["item_id"] != item_id || !doc["receipts"].is<JsonArrayConst>()) return false;
  auto receipts = doc["receipts"].as<JsonArrayConst>();
  if (receipts.size() != operations.size()) return false;
  size_t position = 0;
  for (JsonObjectConst receipt : receipts) {
    const auto order = operations[position++]["sequence"].as<uint32_t>();
    const auto result = receipt["result"];
    if (!receipt["sequence"].is<uint32_t>() || receipt["sequence"].as<uint32_t>() != order ||
        (result != "applied" && result != "superseded" && result != "detached" && result != "skip_expired")) return false;
    ack.through = order;
    ack.detached = result == "detached";
  }
  if (position != operations.size()) return false;
  ack.binding = journal.alarm.binding;
  ack.generation = generation;
  return true;
}

// Returns false on transport/validation/revision failure: keep pending state for retry.
template<class Call>
bool sync_daily(DeskAck &ack, const std::string &device, std::string &item_id, int now_minute, Call call,
                bool allow_write = true) {
  const auto &state = ack.sent;
  if (state.detached() || state.value < 0 || state.value >= 2880 ||
      !ensure_mirror(device, state.generation, item_id, call)) return false;
  auto &result = ack.remote;
  JsonDocument body, doc;
  if (device.empty()) allow_write = false;
  const auto path = device.empty() ? "/daily-alarm?generation=" + std::to_string(state.generation) :
      allow_write ? "/schedules/" + item_id :
      "/desk-operations?device_id=" + device + "&generation=" + std::to_string(state.generation);
  int status = call("GET", path, JsonDocument{}, doc);
  if (status == 404 && doc["code"] == (allow_write ? "not_found" : "desk_slot_detached")) {
    result = {-2, 0};
    return true;
  }
  auto row = doc["schedule"].as<JsonObjectConst>();
  if (status != 200 || !revision(doc["revision"]) || row["id"] != item_id ||
      !row["enabled"].is<bool>() || !row["time"].is<const char *>() ||
      !row["skip_holidays"].is<bool>() || !row["browser_volume"].is<int>() ||
      !row["browser_sound"].is<const char *>() || row["type"] != "alarm" || !row["rule"].is<JsonObjectConst>() ||
      !row["skipped_occurrences"].is<JsonArrayConst>() || !decode_ring_minutes(row, ack.ring_minutes)) return false;
  std::string when = row["time"].as<std::string>();
  int hour, minute;
  if (when.size() != 5 || when[2] != ':' || !alarm_detail::digits(when,0,2,hour) ||
      !alarm_detail::digits(when,3,2,minute) || hour >= 24 || minute >= 60) return false;
  if (row["rule"].size() || !row["calendar_link"].isNull() || row["skip_holidays"] == true ||
      !row["targets"].isNull() ||
      row["browser_sound"] == "silent" || row["browser_volume"] == 0) {
    result = {-2, 0};  // Never turn a restricted or silent web rule into an audible daily alarm.
    return true;
  }
  const auto skips = row["skipped_occurrences"].as<JsonArrayConst>();
  if (now_minute <= 0 && (skips.size() || state.skip || state.base_skip)) return false;
  result = {hour * 60 + minute + (row["enabled"].as<bool>() ? 1440 : 0), 0};
  for (JsonVariantConst entry : skips) {
    int64_t stamp;
    if (!entry.is<const char *>() || !parse_skip(entry.as<std::string>(), stamp)) return false;
    if (stamp < int64_t(now_minute) * 60) continue;
    // Skip records refer to an exact occurrence. A time edit can leave the old one in history.
    if (stamp % 60 != 0 || (stamp / 60 + 480) % 1440 != hour * 60 + minute) continue;
    if (stamp / 60 > std::numeric_limits<int>::max()) { result = {-2, 0}; return true; }
    // Web can already skip tomorrow during today's skipped minute.
    if (result.skip == now_minute) ack.consumed_minute = now_minute;
    else if (result.skip) { result = {-2, 0}; return true; }
    result.skip = stamp / 60;
  }
  auto active = [now_minute](int skip) { return skip >= now_minute ? skip : 0; };
  const DailySetting ancestor{state.base == -1 ? 420 : state.base, active(state.base_skip)};
  const DailySetting local{state.value, active(state.skip)};
  if (!allow_write || !(result == ancestor) || result == local) return true;
  body.clear();
  body["revision"] = doc["revision"].as<std::string>();
  if (local.skip != result.skip) {
    auto list = body["schedule"]["skipped_occurrences"].to<JsonArray>();
    const auto previous = skip_time(result.skip);
    for (JsonVariantConst entry : skips) {
      // Resume keeps history. A new skip prunes past dates like the web UI.
      if ((!local.skip && entry != previous) ||
          (ack.consumed_minute && entry == skip_time(ack.consumed_minute)))
        list.add(entry);
    }
    if (local.skip) {
      const auto stamp = skip_time(local.skip);
      if (stamp.empty()) return false;
      list.add(stamp);
    }
  }
  char time[6];
  snprintf(time, sizeof(time), "%02u:%02u", unsigned(state.value / 60 % 24), unsigned(state.value % 60));
  body["schedule"]["time"] = time;
  body["schedule"]["enabled"] = state.value >= 1440;
  status = call("PATCH", path, body, doc);
  if (status != 200 || !revision(doc["revision"]) || doc["schedule"]["id"] != item_id ||
      doc["schedule"]["time"] != time || doc["schedule"]["enabled"] != (state.value >= 1440)) return false;
  if (body["schedule"]["skipped_occurrences"].is<JsonArrayConst>() &&
      doc["schedule"]["skipped_occurrences"] != body["schedule"]["skipped_occurrences"]) return false;
  result = local;
  return true;
}

struct CalendarDay {
  int32_t day{0};
  std::string text;
  unsigned count{0};

  bool operator==(const CalendarDay &other) const {
    return day == other.day && text == other.text && count == other.count;
  }
};

struct DeskMessage {
  enum Kind { Untyped, Reminder, Calendar } kind;
  std::string time, text;
  int64_t visible_until{0};

  bool visible(bool reminders, bool calendar) const {
    return kind == Reminder ? reminders : kind == Calendar ? calendar : reminders && calendar;
  }
  bool operator==(const DeskMessage &other) const {
    return kind == other.kind && time == other.time && text == other.text && visible_until == other.visible_until;
  }
};

// Only the live, paired calendar view receives future memos. This is never an offline snapshot.
struct DeskAgenda {
  static constexpr size_t page_size = 7, batch = 8 * page_size;
  struct Row {
    std::string date, time, text;
    bool operator==(const Row &other) const {
      return date == other.date && time == other.time && text == other.text;
    }
  };
  uint32_t view{0};
  bool more{false};
  std::vector<Row> rows;

  bool operator==(const DeskAgenda &other) const {
    return view == other.view && more == other.more && rows == other.rows;
  }
  size_t pages() const { return rows.empty() ? 1 : 1 + (rows.size() - 1) / page_size; }
  static uint32_t filter(bool reminders, bool calendar) { return (reminders ? 1u : 0u) | (calendar ? 2u : 0u); }
  static DeskAgenda decode(JsonObjectConst data) {
    DeskAgenda list;
    list.view = data["view"] | 0u;
    const auto total = data["total"] | UINT32_MAX;
    const auto items = data["rows"].as<JsonArrayConst>();
    if (!list.view || list.view > 3 || total == UINT32_MAX || (data["offset"] | UINT32_MAX) != 0 ||
        items.isNull() || items.size() != std::min<size_t>(batch, total)) return {};
    // Older servers report the unbounded total. Page only through the rows actually received.
    list.more = total > batch || (total == batch && data["more"] == true);
    list.rows.reserve(items.size());
    for (JsonObjectConst item : items) {
      const auto date = item["date"].as<JsonString>(), time = item["time"].as<JsonString>();
      const auto text = item["text"].as<JsonString>();
      int32_t day;
      int hour, minute;
      if (date.isNull() || (date.size() && (date.size() != 10 || !parse_date(date.c_str(), day))) ||
          time.isNull() || (time.size() && (time.size() != 5 || time.c_str()[2] != ':' ||
            !alarm_detail::digits(time.c_str(), 0, 2, hour) || !alarm_detail::digits(time.c_str(), 3, 2, minute) ||
            hour > 23 || minute > 59)) || text.isNull() || !text.size() || text.size() > 384 ||
          std::any_of(text.c_str(), text.c_str() + text.size(), [](unsigned char c) { return c < 32 || c == 127; }))
        return {};
      list.rows.push_back({date.c_str(), time.c_str(), text.c_str()});
    }
    return list;
  }
};

struct DeskTicker {
  static bool append(std::string &line, const std::string &entry, bool &truncated) {
    if (truncated) return false;
    if (line.size() + entry.size() + 3 > 8192) {
      truncated = true;
      return false;
    }
    if (!line.empty()) line += " / ";
    line += entry;
    return true;
  }

  std::string all, reminders, calendar;
  std::array<CalendarDay, 7> week{};
  int32_t month_start{0};
  uint32_t month_mask{0};
  std::vector<DeskMessage> messages;
  DeskAgenda agenda;
  enum Transition { Fade, Left, Up } transition{Fade};
  unsigned message_seconds{5};
  bool holiday{false};

  bool has_content() const { return !all.empty() || week.front().day || month_start || holiday || agenda.view; }

  // Live rows have individual display deadlines. Expire only those rows,
  // preserving agenda pages, calendar marks, public rows and formatting.
  int64_t next_expiry() const {
    int64_t next = 0;
    for (const auto &item : messages)
      if (item.visible_until && (!next || item.visible_until < next)) next = item.visible_until;
    return next;
  }

  void expire_live(int64_t now_ms) {
    messages.erase(std::remove_if(messages.begin(), messages.end(), [now_ms](const DeskMessage &item) {
      return item.visible_until && item.visible_until <= now_ms;
    }), messages.end());
    all.clear();
    reminders.clear();
    calendar.clear();
    bool a = false, r = false, c = false;
    for (const auto &item : messages) {
      const auto &entry = item.time.empty() ? item.text : item.time + " " + item.text;
      append(all, entry, a);
      if (item.kind == DeskMessage::Reminder) append(reminders, entry, r);
      if (item.kind == DeskMessage::Calendar) append(calendar, entry, c);
    }
  }

  bool calendar_marked(int32_t first, int offset) const {
    if (first == month_start) return month_mask & (uint32_t{1} << offset);
    for (const auto &entry : week)
      if (entry.day == first + offset) return entry.count != 0;
    return false;
  }

  bool same_messages(const DeskTicker &other) const {
    return message_seconds == other.message_seconds && transition == other.transition && messages == other.messages;
  }

  const std::string &line(bool show_reminders, bool show_calendar) const {
    if (show_reminders && show_calendar) return all;
    if (show_reminders) return reminders;
    if (show_calendar) return calendar;
    static const std::string empty;
    return empty;
  }

  bool operator==(const DeskTicker &other) const {
    return all == other.all && reminders == other.reminders && calendar == other.calendar &&
           week == other.week && month_start == other.month_start && month_mask == other.month_mask &&
           agenda == other.agenda && holiday == other.holiday && same_messages(other);
  }
};

inline int64_t desk_server_time(const JsonDocument &doc) {
  const auto stamp = doc["server_timestamp"];
  if (!stamp.is<int64_t>()) return 0;
  const int64_t milliseconds = stamp.as<int64_t>();
  return milliseconds >= 1577836800000LL && milliseconds < 4102444800000LL ? milliseconds : 0;
}

// Only a complete snapshot (including events: []) replaces the display.
// A transient failure neither deletes messages nor renews the prior lease.
inline bool retry_display(int status, const JsonDocument &doc) {
  return !status || status == 304 || status == 408 || status == 429 || status >= 500 ||
         (status == 200 && (doc.overflowed() || !doc["events"].is<JsonArrayConst>()));
}

// Milliseconds from the start of the request, including transport and queue latency.
inline uint32_t ticker_lines(const JsonDocument &doc, bool scoped, DeskTicker &ticker, bool carousel = false,
                             uint32_t duration = 60000) {
  ticker = {};
  if (doc.overflowed() || !doc["events"].is<JsonArrayConst>()) return 0;
  if (scoped) {
    const auto issued = doc["lease"]["issued_at"], expires = doc["lease"]["expires_at"];
    const int64_t stamp = doc["server_timestamp"] | int64_t{0};
    if (doc["schema_version"] != 3 || stamp <= 0 || !issued.is<int64_t>() ||
        !expires.is<int64_t>() || issued.as<int64_t>() != stamp || expires.as<int64_t>() <= stamp) return 0;
    duration = std::min<int64_t>(duration, expires.as<int64_t>() - stamp);
  }
  if (carousel) {
    const auto settings = doc["settings"];
    const int seconds = settings["message_duration"] | 5;
    ticker.message_seconds = seconds >= 1 && seconds <= 300 ? seconds : 5;
    if (settings["message_transition"] == "left") ticker.transition = DeskTicker::Left;
    if (settings["message_transition"] == "up") ticker.transition = DeskTicker::Up;
    ticker.holiday = doc["is_holiday"] == true;
  }
  bool all_truncated = false, reminders_truncated = false, calendar_truncated = false;
  for (JsonObjectConst event : doc["events"].as<JsonArrayConst>()) {
    if (!event["text"].is<const char *>()) continue;
    std::string entry = event["text"].as<std::string>();
    if (entry.empty()) continue;
    const std::string time = event["time"].is<const char *>() ? event["time"].as<std::string>() : "";
    if (!time.empty()) entry = time + " " + entry;
    if (entry.size() > 2048) {
      size_t end = 2048;
      while ((uint8_t(entry[end]) & 0xc0) == 0x80) --end;
      entry.resize(end);
    }
    bool retained = DeskTicker::append(ticker.all, entry, all_truncated);
    // Older servers omit the kind. Keep those entries in the combined view.
    const auto kind = event["kind"] == "reminder" ? DeskMessage::Reminder :
                      event["kind"] == "calendar" ? DeskMessage::Calendar : DeskMessage::Untyped;
    if (kind == DeskMessage::Reminder) retained = DeskTicker::append(ticker.reminders, entry, reminders_truncated) || retained;
    if (kind == DeskMessage::Calendar) retained = DeskTicker::append(ticker.calendar, entry, calendar_truncated) || retained;
    if (carousel && retained) {
      const size_t prefix = time.empty() ? 0 : time.size() + 1;
      if (prefix < entry.size())
        ticker.messages.push_back({kind, time, entry.substr(prefix), event["visible_until"] | int64_t{0}});
    }
    if (all_truncated && reminders_truncated && calendar_truncated) break;
  }
  auto days = doc["calendar_week"].as<JsonArrayConst>();
  if (days.size() == ticker.week.size()) {
    std::array<CalendarDay, 7> week{};
    size_t index = 0;
    for (JsonObjectConst entry : days) {
      auto &day = week[index];
      auto label = entry["text"].as<JsonString>();
      if (!parse_date(entry["date"].as<std::string>(), day.day) ||
          (index && day.day != week[index - 1].day + 1) ||
          label.isNull() || label.size() > 262 || !entry["count"].is<unsigned>()) break;
      day.text = label.c_str();
      day.count = entry["count"].as<unsigned>();
      ++index;
    }
    if (index == week.size()) ticker.week = std::move(week);
  }
  if (carousel) {
    if (scoped) ticker.agenda = DeskAgenda::decode(doc["agenda"].as<JsonObjectConst>());
    const auto month = doc["calendar_month"];
    const auto date = month["date"].as<std::string>();
    const auto mask = month["mask"];
    if (date.size() == 10 && date.compare(8, 2, "01") == 0 &&
        mask.is<uint32_t>() && mask.as<uint32_t>() <= 0x7fffffffu && parse_date(date, ticker.month_start))
      ticker.month_mask = mask.as<uint32_t>();
  }
  return duration;
}
}  // namespace esphome::webclock
