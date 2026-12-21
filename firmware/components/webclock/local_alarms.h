#pragma once

#include "alarm_core.h"
#include "workdays.h"
#include <ArduinoJson.h>
#include <array>
#include <cstdio>
#include <optional>

namespace esphome::webclock::local {

// These eight slots belong to the physical clock. Neither server assignments
// nor the legacy daily-alarm journal are ever imported here.
constexpr size_t COUNT = 8;
constexpr uint32_t MAX_REV = 0x7fffffff;

inline bool valid_name(std::string_view s) {
  if (s.size() > 48) return false;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = s[i++];
    if (c < 32 || c == 127) return false;
    if (c < 128) continue;
    if (c < 0xc2 || c > 0xf4) return false;
    unsigned n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    if (i + n > s.size()) return false;
    const uint8_t second = s[i];
    if ((c == 0xc2 && second < 0xa0) || (c == 0xe0 && second < 0xa0) ||
        (c == 0xed && second >= 0xa0) || (c == 0xf0 && second < 0x90) ||
        (c == 0xf4 && second >= 0x90)) return false;
    while (n--) if ((uint8_t(s[i++]) & 0xc0) != 0x80) return false;
  }
  return true;
}

struct Value {
  std::string name;
  uint16_t minute{};
  uint8_t days{}, tone{};
  bool enabled{};
  bool operator==(const Value &) const = default;
  bool empty() const { return !days; }

  bool decode(JsonVariantConst item) {
    if (item.isNull()) { *this = {}; return true; }
    const auto label = item["name"].as<JsonString>();
    const auto time = item["time"].as<JsonString>();
    int h, m;
    if (item.size() != 5 || label.isNull() || !valid_name({label.c_str(), label.size()}) ||
        time.isNull() || time.size() != 5 || time.c_str()[2] != ':' ||
        !alarm_detail::digits(time.c_str(), 0, 2, h) || !alarm_detail::digits(time.c_str(), 3, 2, m) ||
        h >= 24 || m >= 60 || !item["days"].is<unsigned>() || item["days"].as<unsigned>() - 1 >= 127 ||
        !item["enabled"].is<bool>() || !item["tone"].is<unsigned>() || item["tone"].as<unsigned>() > 1)
      return false;
    name.assign(label.c_str(), label.size());
    minute = h * 60 + m;
    days = item["days"];
    enabled = item["enabled"];
    tone = item["tone"];
    return true;
  }

  void put(JsonObject target, const char *key) const {
    if (empty()) { target[key] = nullptr; return; }
    auto item = target[key].to<JsonObject>();
    char time[6];
    snprintf(time, sizeof(time), "%02u:%02u", unsigned(minute / 60 % 24), unsigned(minute % 60));
    item["name"] = name;
    item["time"] = time;
    item["days"] = days;
    item["enabled"] = enabled;
    item["tone"] = tone;
  }
};

struct Slot {
  Value value, base; // base is the last observed server value, even on conflict
  uint32_t rev{}, server_rev{};
  // Local only. A slot's revision never rewinds, even on a mirror rebind.
  // Zero identifies an alarm already present before tone binding was added.
  uint32_t created_rev{};
  // Device preference, like the local tone. Never change the five-field server mirror.
  bool skip_holidays{};
  bool conflict{}, pending{};
  bool server_replaced{};  // A conflict after deletion may outlive a reboot.
  // Kept on disk across a mirror rebind. Older books have no provenance.
  char created{'u'}, modified{'u'};
  bool operator==(const Slot &) const = default;

  uint64_t tone_setting(uint8_t tone) const { return (uint64_t(created_rev) << 8) | tone; }
  uint8_t playback_tone(std::optional<uint64_t> setting) const {
    if (value.empty()) return 0;
    if (setting && (*setting >> 8) == created_rev && uint8_t(*setting) <= 7)
      return uint8_t(*setting);  // Explicit zero follows the clock default.
    return value.tone ? 3 : 0;   // The phone may have requested a short beep.
  }

  void advance_revision(bool was_empty) {
    ++rev;
    if (value.empty() || was_empty) skip_holidays = false;
    if (value.empty()) created_rev = 0;
    else if (was_empty) created_rev = rev;
  }

  // Only merge edits to disjoint fields. An absent row is a tombstone:
  // deleting vs editing and two different creations both require a choice.
  void merge(const Value &remote) {
    if (remote == value) { pending = conflict = false; return; }
    if (conflict) return;
    if (!pending) { value = remote; return; }
    if (remote == base) return;
    if (base.empty() || value.empty() || remote.empty()) { conflict = true; return; }
    auto combined = value;
    auto field = [&](auto member) {
      if (value.*member == base.*member) combined.*member = remote.*member;
      else if (remote.*member != base.*member && value.*member != remote.*member) conflict = true;
    };
    field(&Value::minute);
    field(&Value::days);
    field(&Value::tone);
    field(&Value::enabled);
    field(&Value::name);
    if (!conflict) value = combined;
  }
};

inline bool revision(JsonVariantConst v) { return v.is<uint32_t>() && v.as<uint32_t>() <= MAX_REV; }

struct Book {
  std::array<Slot, COUNT> slots{};
  std::string scope;
  bool operator==(const Book &) const = default;

  bool restore(const JsonDocument &doc) {
    const auto rows = doc["slots"].as<JsonArrayConst>();
    if (doc.overflowed() || doc["format"] != 1 || !doc["scope"].is<const char *>() || rows.size() != COUNT)
      return false;
    scope = doc["scope"].as<std::string>();
    if (!scope.empty() && scope.size() != 64) return false;
    for (size_t i = 0; i < COUNT; ++i) {
      const auto row = rows[i];
      auto &s = slots[i];
      if (!revision(row["rev"]) || !revision(row["serverRev"]) || !row["pending"].is<bool>() ||
          !row["conflict"].is<bool>() || row["value"].isUnbound() || row["base"].isUnbound() ||
          !s.value.decode(row["value"]) || !s.base.decode(row["base"])) return false;
      if (row["origin"].is<const char *>()) {
        const auto code = row["origin"].as<std::string>();
        if (code.size() == 2 && (code == "Bb" || code.find_first_not_of("bsu") == std::string::npos)) {
          s.created = code[0];
          s.modified = code[1];
        }
      }
      if (!row["skipHolidays"].isUnbound() && !row["skipHolidays"].is<bool>()) return false;
      s.skip_holidays = !s.value.empty() && (row["skipHolidays"] | false);
      s.rev = row["rev"];
      s.created_rev = 0;
      if (!row["createdRev"].isUnbound()) {
        if (!revision(row["createdRev"]) || row["createdRev"].as<uint32_t>() > s.rev) return false;
        s.created_rev = row["createdRev"];
      }
      s.server_rev = row["serverRev"];
      s.conflict = row["conflict"];
      s.pending = row["pending"];
      if (!row["replaced"].isUnbound() && !row["replaced"].is<bool>()) return false;
      s.server_replaced = row["replaced"] | false;
      if (s.server_replaced && !s.conflict) return false;
      if (!s.pending && (s.conflict || s.value != s.base)) return false;
    }
    return true;
  }

  void encode(JsonDocument &doc, bool disk, bool linked = false) const {
    if (disk) { doc["format"] = 1; doc["scope"] = scope; }
    else {
      doc["linked"] = linked;
      doc["workdaysEnd"] = WORKDAYS_END;
    }
    auto rows = doc["slots"].to<JsonArray>();
    for (const auto &s : slots) {
      auto row = rows.add<JsonObject>();
      row["rev"] = s.rev;
      if (s.skip_holidays) row["skipHolidays"] = true;
      s.value.put(row, "value");
      if (disk) {
        if (s.created_rev) row["createdRev"] = s.created_rev;
        row["origin"] = std::string{s.created, s.modified};
        row["serverRev"] = s.server_rev;
        row["pending"] = s.pending;
        row["conflict"] = s.conflict;
        if (s.server_replaced) row["replaced"] = true;
        s.base.put(row, "base");
      } else {
        row["state"] = !linked ? "local" : s.conflict ? "conflict" : s.pending ? "pending" : "synced";
        if (linked && s.conflict) s.base.put(row, "server");
      }
    }
  }

  bool adjust(size_t index, uint32_t rev, int minute, bool enabled, bool create = false) {
    if (index >= COUNT || minute < 0 || minute >= 1440) return false;
    auto &s = slots[index];
    if (s.value.empty() != create || s.rev != rev || rev >= MAX_REV || s.conflict) return false;
    if (create) {
      s.created = s.base.empty() ? 'b' : 'B';
      s.value.days = 127;  // Every day until the phone sets a weekday mask.
    }
    if (!create && s.value.enabled == enabled && s.value.minute == minute) return true;
    s.value.enabled = enabled;
    s.value.minute = minute;
    s.modified = 'b';
    s.pending = true;
    s.advance_revision(create);
    return true;
  }

  bool remove(size_t index, uint32_t rev) {
    if (index >= COUNT || rev >= MAX_REV) return false;
    auto &s = slots[index];
    if (s.rev != rev || s.value.empty() || s.conflict) return false;
    s.value = {};
    s.created = s.modified = 'u';
    s.pending = true;  // Keep the last server base until the deletion is acknowledged.
    s.advance_revision(false);
    return true;
  }

  const char *edit(JsonObjectConst request, bool linked) {
    const bool filter = !request["skipHolidays"].isUnbound();
    if (filter && (request["op"] != "set" || !request["skipHolidays"].is<bool>())) return "invalid";
    if (request.size() != (filter ? 5u : 4u) || !request["slot"].is<unsigned>() || request["slot"].as<unsigned>() >= COUNT ||
        !revision(request["rev"])) return "invalid";
    auto &s = slots[request["slot"].as<unsigned>()];
    if (request["rev"].as<uint32_t>() != s.rev) return "stale";
    if (s.rev == MAX_REV) return "storage";
    bool new_alarm = s.value.empty();
    if (request["op"] == "set") {
      if (linked && s.conflict) return "conflict";
      Value next;
      if (request["value"].isUnbound() || !next.decode(request["value"])) return "invalid";
      if (next.empty() && filter && request["skipHolidays"].as<bool>()) return "invalid";
      if (next == s.value) {
        if (filter && s.skip_holidays != request["skipHolidays"].as<bool>()) {
          s.skip_holidays = request["skipHolidays"];
          ++s.rev;
        }
        return "ok";
      }
      if (s.value.empty()) s.created = s.base.empty() ? 'b' : 'B';
      s.modified = 'b';
      if (next.empty()) s.created = s.modified = 'u';
      s.value = std::move(next);
      s.pending = true;
    } else if (request["op"] == "resolve" && linked && s.conflict) {
      if (request["use"] == "server") {
        new_alarm |= s.server_replaced;
        if (new_alarm) s.created = 'u';
        s.value = s.base;
        s.modified = 's';
      }
      else if (request["use"] != "local") return "invalid";
      s.pending = s.value != s.base;
    } else return "invalid";
    s.server_replaced = s.conflict = false;
    s.advance_revision(new_alarm);
    if (filter) s.skip_holidays = request["skipHolidays"];
    return "ok";
  }

  std::string origin_codes() const {
    std::string codes;
    for (const auto &s : slots) {
      if (!s.pending || s.conflict || s.value.empty()) codes += "uu";
      else { codes += s.created; codes += s.modified; }
    }
    return codes;
  }

  void changes(JsonDocument &doc) const {
    auto rows = doc["changes"].to<JsonArray>();
    for (size_t i = 0; i < COUNT; ++i) {
      const auto &s = slots[i];
      if (!s.pending || s.conflict) continue;
      auto row = rows.add<JsonObject>();
      row["slot"] = i;
      row["rev"] = s.server_rev;
      s.base.put(row, "base");
      s.value.put(row, "value");
    }
  }

  // Apply only to a disposable candidate. Persist the entire validated
  // response atomically before allowing the scheduler or BLE to see it.
  bool reconcile(const Book &sent, const JsonDocument &response) {
    const auto rows = response["slots"].as<JsonArrayConst>();
    if (response.overflowed() || rows.size() != COUNT || scope != sent.scope) return false;
    const auto deleted = response["deleted_revs"].as<JsonArrayConst>();
    if (!response["deleted_revs"].isUnbound() && deleted.size() != COUNT) return false;
    std::string codes;
    if (!response["origin_codes"].isUnbound()) {
      if (!response["origin_codes"].is<const char *>()) return false;
      codes = response["origin_codes"].as<std::string>();
      if (codes.size() != COUNT * 2 || codes.find_first_not_of("bsu") != std::string::npos) return false;
    }
    for (size_t i = 0; i < COUNT; ++i) {
      auto &s = slots[i];
      const auto &before = sent.slots[i];
      const auto row = rows[i];
      Value remote;
      if (!revision(row["rev"]) || row["value"].isUnbound() || !remote.decode(row["value"])) return false;
      const uint32_t rev = row["rev"];
      if (!rev && !remote.empty()) return false;
      if (deleted.size() && (!revision(deleted[i]) || deleted[i].as<uint32_t>() > rev)) return false;
      const bool replaced = s.server_replaced ||
          (deleted.size() && deleted[i].as<uint32_t>() > s.server_rev && !s.base.empty());
      if (rev == s.server_rev && remote == s.base && (!s.pending || s.conflict || remote != s.value)) {
        if (!s.pending && !codes.empty()) {
          s.created = codes[2 * i];
          s.modified = codes[2 * i + 1];
        }
        continue;
      }
      const auto prior = s;
      // A backup restore may rewind the server counter or reuse a revision.
      // Preserve local data and quarantine only this slot until a user chooses.
      const bool rewound = rev < s.server_rev || (rev == s.server_rev && remote != s.base);
      const bool reused = rev > s.server_rev && remote == s.base && s.pending;
      // Never combine fields from two distinct alarms occupying the same slot.
      // An empty ACK can be our own deletion with a newer creation in flight.
      if ((rewound || reused || (replaced && s.pending && !remote.empty())) && remote != s.value) {
        s.pending = s.conflict = true;
      } else if (before.pending && !before.conflict && remote == before.value) {
        // The user may have edited the clock again while this POST was in flight.
        s.pending = s.value != remote;
      } else {
        s.merge(remote);
      }
      if (!s.pending && !codes.empty()) {
        s.created = codes[2 * i];
        s.modified = codes[2 * i + 1];
      } else if (!s.pending && s.value != prior.value) {
        if (prior.value.empty()) s.created = 's';
        s.modified = 's';
        if (s.value.empty()) s.created = s.modified = 'u';
      }
      if (s.created == 'B' && !s.pending) s.created = 'b';
      // A restored backup can predate the deletion history. When explicitly
      // accepting a rewound mirror, don't bind the current alarm's tone to it.
      s.server_replaced = s.conflict && (replaced || rewound);
      const bool adopted = replaced && !s.pending && !remote.empty();
      s.base = std::move(remote);
      s.server_rev = rev;
      // An ACK of the exact value doesn't invalidate an open phone editor.
      if (adopted || s.value != prior.value || s.conflict != prior.conflict || s.conflict) {
        if (s.rev == MAX_REV) return false;
        s.advance_revision(prior.value.empty() || adopted);
      }
    }
    return true;
  }
};

// Local ringing is deliberately independent of Wi-Fi, lease expiry, remote
// snapshot replacement, and the legacy daily timer.
struct Rings {
  struct Voice {
    uint32_t started{}, duration{}, delay{};
    uint16_t minute{};
    uint8_t days{};
    bool active{};
    uint32_t created_rev{};
  };
  std::array<Voice, COUNT> voices{};
  uint32_t started{};
  LocalHistory history;
  struct Change {
    FireResult result{FireResult::None};
    uint8_t resumed{};
    bool cancelled{};
  };
  static uint64_t key(int64_t stamp, size_t slot) { return uint64_t(stamp) * COUNT + slot; }
  int first{-1};

  void stop() {
    for (auto &v : voices) v.active = false;
    first = -1;
  }
  uint8_t snooze(uint32_t tick, uint8_t minutes) {
    uint8_t deferred = 0;
    for (size_t i = 0; i < COUNT; ++i) {
      auto &v = voices[i];
      if (!v.active) continue;
      deferred |= 1u << i;
      v.started = tick;
      v.delay = uint32_t(minutes) * 60000;
    }
    stop();
    return deferred;
  }

  static int64_t day(int64_t stamp) { return (stamp + 28800) / 86400; }
  static bool matches(const Value &v, int64_t d) { return v.enabled && (v.days & (1 << ((d + 3) % 7))); }

  static bool due(const Slot &slot, int64_t d) {
    return matches(slot.value, d) && (!slot.skip_holidays || workday(d));
  }

  AlarmOccurrence next(const Book &book, int64_t after) const {
    AlarmOccurrence next;
    if (after <= 0 || !alarm_detail::supported_time(after)) return next;
    const int64_t start = day(after);
    for (size_t i = 0; i < COUNT; ++i) {
      const auto &s = book.slots[i];
      if (!s.value.enabled) continue;
      // A Saturday-only filter may not match until the next make-up workday.
      const int64_t horizon = s.skip_holidays ? 366 : 7 * (int64_t(history.keys.size()) + 2);
      for (auto d = start; d <= start + horizon; ++d) {
        const auto t = d * 86400 + s.value.minute * 60 - 28800;
        if (next.stamp && t >= next.stamp) break;
        if (t >= after && due(s, d) && !history.seen(t, key(t, i))) {
          next = {t, s.value.name};
          break;
        }
      }
    }
    return next;
  }

  int64_t next_snooze(int64_t now, uint32_t tick, int64_t after) const {
    int64_t result = 0;
    for (auto &v : voices) if (v.delay && tick - v.started < v.delay) {
      const auto stamp = now + (v.delay - (tick - v.started) + 999) / 1000;
      if (stamp >= after && (!result || stamp < result)) result = stamp;
    }
    return result;
  }

  template<class Save>
  Change tick(const Book &book, int64_t now, uint32_t tick, uint32_t duration, bool muted, Save save) {
    Change change;
    if (muted) {
      change.cancelled = first >= 0;
      voices = {};
      first = -1;
      return change;
    }
    const auto stamp = now - now % 60;
    const auto d = day(now);
    const bool check = now > 0 && alarm_detail::supported_time(now);
    bool fired = false;
    first = -1;
    for (size_t i = 0; i < COUNT; ++i) {
      const auto &a = book.slots[i].value;
      auto &v = voices[i];
      if (!a.enabled || v.days != a.days || v.minute != a.minute || v.created_rev != book.slots[i].created_rev) {
        change.cancelled |= v.active;
        v = {};
      }
      if (v.active && tick - v.started >= v.duration) v.active = false;
      if (v.delay && tick - v.started >= v.delay) {
        v.delay = 0;
        change.resumed |= 1u << i;
        v.active = true;
        started = v.started = tick;
      }
      if (check && due(book.slots[i], d) && (now + 28800) % 86400 / 60 == a.minute &&
          !history.seen(stamp, key(stamp, i))) {
        history.add(stamp, key(stamp, i));
        fired = true;
        started = tick;
        v = {tick, duration, 0, a.minute, a.days, true, book.slots[i].created_rev};
      }
      if (v.active && first < 0) first = i;
    }
    // A readable local alarm still rings if persistence fails.
    if (fired) change.result = save(stamp) ? FireResult::Saved : FireResult::Volatile;
    return change;
  }
};

}  // namespace esphome::webclock::local
