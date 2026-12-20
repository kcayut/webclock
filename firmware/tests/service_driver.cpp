// Run the firmware protocol against the Flask test client over stdin/stdout.
#include "desk_sync.h"
#include "desk_link.h"
#include <cstdlib>
#include <cassert>
#include <iostream>
using namespace esphome::webclock;

static JsonDocument read_json() {
  std::string line;
  JsonDocument doc;
  if (!std::getline(std::cin, line) || deserializeJson(doc, line)) std::exit(2);
  return doc;
}
static void send(const JsonDocument &doc) {
  serializeJson(doc, std::cout);
  std::cout << std::endl;
}
int main() {
  assert(!subscribe_legacy_schedules(true, false));
  assert(!subscribe_legacy_schedules(true, true));
  assert(!subscribe_legacy_schedules(false, true));
  assert(subscribe_legacy_schedules(false, false));
  const auto input = read_json();
  JsonDocument output;
  if (input["alarm_snapshot"].is<JsonObjectConst>()) {
    Snapshot snapshot;
    AlarmLease lease;
    lease.started = UINT32_MAX - 150;
    lease.received = lease.started + 100;
    const auto doc = input["alarm_snapshot"].as<JsonObjectConst>();
    const bool ok = decode_managed_alarms(doc, snapshot, lease);
    output["ok"] = ok;
    if (ok) {
      const int64_t now = input["now"].as<int64_t>();
      const auto ring = due(snapshot, now, input["last_fired"].as<int64_t>());
      output["lease_at_expiry"] = lease.active(lease.started + lease.duration);
      output["ready_before_expiry"] = lease.clock_ready(lease.started + lease.duration - 1,
                                                        lease.server_ms / 1000 + lease.duration / 1000 - 1);
      output["wrong_clock_ready"] = lease.clock_ready(lease.received, lease.server_ms / 1000 - 60);
      output["ring"] = ring.due;
      output["volume"] = ring.volume;
      output["next"] = next_alarm(snapshot, now);
    }
  } else if (input["display"].is<JsonObjectConst>()) {
    JsonDocument display(input["display"]);
    DeskTicker ticker;
    const bool scoped = input["scoped"].as<bool>();
    if (input["previous_display"].is<JsonObjectConst>())
      ticker_lines(JsonDocument(input["previous_display"]), scoped, ticker);
    DeskLink link;
    link.set_interval(input["period"] | 30u);
    output["ttl"] = ticker_lines(display, scoped, ticker, input["rlcd"] == true, link.freshness_seconds() * 1000);
    if (ticker.agenda.view) {
      const auto &list = ticker.agenda;
      output["pages"] = list.pages();
      output["more"] = list.more;
      auto rows = output["agenda"].to<JsonArray>();
      for (const auto &item : list.rows) {
        auto row = rows.add<JsonObject>();
        row["date"] = item.date;
        row["time"] = item.time;
        row["text"] = item.text;
      }
    }
    output["line"] = ticker.line(true, true);
    output["reminders"] = ticker.line(true, false);
    output["calendar"] = ticker.line(false, true);
    output["disabled"] = ticker.line(false, false);
    if (ticker.week.front().day) {
      auto week = output["week"].to<JsonArray>();
      for (const auto &day : ticker.week) {
        JsonObject entry = week.add<JsonObject>();
        entry["text"] = day.text;
        entry["count"] = day.count;
      }
    }
  } else {
    DeskAlarm alarm;
    alarm.value = input["value"];
    alarm.base = input["base"];
    alarm.skip = input["skip"] | 0;
    alarm.base_skip = input["base_skip"] | 0;
    alarm.generation = input["generation"] | 0;
    std::string id = input["id"] | "";
    const std::string device = input["native"] == true ? "" : "wc-001122334455";
    auto http = [](const char *method, const std::string &path, const JsonDocument &body, JsonDocument &reply) {
      JsonDocument request;
      request["method"] = method;
      request["path"] = path;
      request["body"] = body;
      send(request);
      auto response = read_json();
      reply.set(response["body"]);
      return response["status"].as<int>();
    };
    if (input["operations"].is<JsonArrayConst>()) {
      DeskJournal journal;
      journal.alarm = alarm;
      journal.alarm.binding = 1;
      journal.sequence = input["sequence"] | 0u;
      for (JsonObjectConst op : input["operations"].as<JsonArrayConst>())
        assert(journal.save(op["value"].as<int>(), op["skip"] | 0, true));
      DeskSyncAck ack;
      const bool ok = send_desk_operations(journal, alarm.generation, device, id, ack, http);
      if (input["while_waiting"].is<int>())
        assert(journal.save(input["while_waiting"].as<int>(), 0, true));
      if (ok) assert(journal.acknowledge(ack.binding, ack.generation, ack.through, ack.detached));
      output["ok"] = ok;
      output["id"] = id;
      output["value"] = journal.alarm.value;
      output["base"] = journal.alarm.base;
      output["sequence"] = journal.sequence;
      auto pending = output["pending"].to<JsonArray>();
      for (uint32_t i = 0; i < journal.count; ++i) pending.add(journal.pending[i].sequence);
      send(output);
      return 0;
    }
    DeskAck ack{alarm, {}};
    int last_minute = input["last_minute"] | 0;
    const bool ok = sync_daily(ack, device, id, input["now"] | 0, http, !input["readonly"].as<bool>());
    if (input["while_waiting"].is<int>()) alarm.save(input["while_waiting"].as<int>());
    if (input["skip_while_waiting"].is<int>()) alarm.skip = input["skip_while_waiting"];
    if (ok) apply_ack(alarm, ack, last_minute);
    if (input["save_after"].is<int>()) alarm.save(input["save_after"].as<int>());
    output["ok"] = ok;
    output["last_minute"] = last_minute;
    output["id"] = id;
    output["value"] = alarm.value;
    output["base"] = alarm.base;
    output["base_skip"] = alarm.base_skip;
    output["skip"] = alarm.skip;
    output["generation"] = alarm.generation;
  }
  send(output);
}
