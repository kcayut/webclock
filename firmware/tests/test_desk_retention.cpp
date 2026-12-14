#include "desk_retention.h"
#include <cassert>

using namespace esphome::webclock;

int main() {
  JsonDocument response;
  assert(!deserializeJson(response, R"({
    "state": "paused",
    "revision": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
    "owner_id": "owner-a", "device_id": "desk-a",
    "keep": ["memos", "alarms", "ringtones"],
    "public_memos": true, "server_timestamp": 1788830100000
  })"));

  DeskRetention paused, other;
  assert(decode_retention(response, paused));
  assert(paused.state == DeskAccess::Paused && paused.public_memos &&
         paused.keep == (DeskRetention::Memos | DeskRetention::Alarms));
  JsonDocument cache;
  cache["scope"] = "first-server-first-credential";
  cache["policy"].set(response);
  assert(restore_desk_retention(cache, "first-server-first-credential", other));
  assert(other.state == DeskAccess::Paused);
  other.server_ms += 1000;
  assert(same_retention_decision(paused, other));
  other.keep = DeskRetention::Alarms;
  assert(!same_retention_decision(paused, other));
  other = paused;
  other.revision[0] = 'a';
  assert(!same_retention_decision(paused, other));
  assert(!restore_desk_retention(cache, "first-server-other-credential", other));
  assert(!restore_desk_retention(cache, "other-server-first-credential", other));
  cache["policy"]["state"] = "active";
  assert(!restore_desk_retention(cache, "first-server-first-credential", other));
  cache["policy"]["state"] = "revoked";
  assert(restore_desk_retention(cache, "first-server-first-credential", other) && other.state == DeskAccess::Revoked);
  assert(!same_retention_decision(paused, other));
  response["state"] = "active";
  assert(decode_retention(response, other) && other.state == DeskAccess::Active);
  assert(same_retention_identity(paused, other));
  response["device_id"] = "deskb";
  response["state"] = "revoked";
  assert(decode_retention(response, other) && other.state == DeskAccess::Revoked);
  assert(!same_retention_identity(paused, other));
  response["public_memos"] = "true";
  assert(!decode_retention(response, other));
  response["public_memos"] = false;
  response["keep"][0] = "everything";
  assert(!decode_retention(response, other));
  assert(retention_reply(404, response, true, other) == RetentionReply::Legacy);
  assert(retention_reply(404, response, false, other) == RetentionReply::Reject);
  assert(retention_reply(401, response, true, other) == RetentionReply::Reject);
  assert(retention_reply(403, response, true, other) == RetentionReply::Reject);
  assert(retention_reply(0, response, true, other) == RetentionReply::Retry);
  assert(retention_reply(503, response, true, other) == RetentionReply::Retry);
  assert(retention_reply(200, response, true, other) == RetentionReply::Reject);

  JsonDocument reply;
  assert(retention_ack(409, reply) == RetentionAck::Refresh);
  assert(retention_ack(200, reply) == RetentionAck::Retry);
  reply["status"] = "acknowledged";
  assert(retention_ack(200, reply) == RetentionAck::Complete);
  assert(retention_ack(401, reply) == RetentionAck::Retry);

  assert(!deserializeJson(response, R"({"code":"sync_paused"})"));
  assert(retention_notice(403, response["code"]));
  assert(!retention_notice(401, response["code"]));
  response["code"] = "sync_revoked";
  assert(retention_notice(403, response["code"]));
  response["code"] = "device_unpaired";
  assert(!retention_notice(403, response["code"]));

  assert(!deserializeJson(response, R"({
    "settings": {"message_duration": 9, "message_transition": "left", "other": "discard"},
    "events": [
      {"kind": "reminder", "text": "broadcast", "audience": "public"},
      {"kind": "reminder", "text": "private memo", "audience": "paired", "time": "12:00", "visible_until": 1788830100000},
      {"kind": "reminder", "text": "unclassified"},
      {"kind": "calendar", "text": "appointment"},
      {"text": "unknown"}
    ],
    "calendar_month": {"date": "2026-09-01", "mask": 2},
    "agenda": {"view": 3, "offset": 0, "total": 1,
               "rows": [{"date": "2027-01-30", "time": "", "text": "future private memo"}]},
    "calendar_week": [
      {"date": "2026-09-08", "text": "today", "count": 1},
      {"date": "2026-09-09", "text": "tomorrow", "count": 2},
      {"date": "2026-09-10", "text": "", "count": 0},
      {"date": "2026-09-11", "text": "", "count": 0},
      {"date": "2026-09-12", "text": "", "count": 0},
      {"date": "2026-09-13", "text": "", "count": 0},
      {"date": "2026-09-14", "text": "", "count": 0}
    ]
  })"));
  DeskTicker display;
  assert(private_retention_display(response)["agenda"].isUnbound());
  assert(ticker_lines(private_retention_display(response), false, display, true));
  assert(!display.agenda.view);
  assert(display.messages.size() == 2 && display.message_seconds == 9);
  assert(display.all.find("broadcast") == std::string::npos);
  assert(display.all.find("unclassified") == std::string::npos);
  assert(display.week[1].text == "tomorrow");

  const auto retained = retained_display(display, DeskRetention::Display | DeskRetention::Calendar | DeskRetention::Memos);
  assert(retained["settings"]["other"].isNull());
  cache["display"].set(retained);
  std::string wire;
  assert(serializeJson(cache, wire));
  JsonDocument reboot;
  assert(!deserializeJson(reboot, wire));
  JsonDocument stored_display;
  stored_display.set(reboot["display"]);
  DeskTicker restored;
  assert(ticker_lines(stored_display, false, restored, true) && restored == display);
  const auto narrowed = retained_display(restored, DeskRetention::Calendar);
  assert(narrowed["events"].size() == 1 && narrowed["events"][0]["text"] == "appointment");
  assert(narrowed["settings"].isNull() && narrowed["calendar_month"]["mask"] == 2);
  const auto only_memos = retained_display(restored, DeskRetention::Memos);
  assert(only_memos["events"].size() == 1 && only_memos["calendar_week"].isNull());
  response["events"][1].remove("audience");
  assert(private_retention_display(response)["events"].size() == 1);

  JsonDocument ack;
  retention_counts(ack.to<JsonObject>(), retained.as<JsonVariantConst>(), 3, true);
  assert(ack["display"] == 1 && ack["memos"] == 1 && ack["calendar"] == 3 && ack["alarms"] == 3);
  assert(ack["ringtones"].isUnbound());
  assert(!expire_retained_messages(restored, paused.server_ms - 1));
  assert(expire_retained_messages(restored, paused.server_ms));
  assert(restored.messages.size() == 1 && restored.reminders.empty() && restored.all == "appointment");
  assert(restored.week[1].text == "tomorrow" && restored.message_seconds == 9);
  assert(!expire_retained_messages(restored, paused.server_ms + 1));
  retention_counts(ack.to<JsonObject>(), retained.as<JsonVariantConst>(), 3, true, paused.server_ms);
  assert(ack["memos"] == 0 && ack["calendar"] == 3);
  ack.clear();
  retention_counts(ack.to<JsonObject>(), {}, 0, false);
  assert(ack["display"].isUnbound() && ack["calendar"] == 0 && ack["memos"] == 0 && ack["alarms"] == 0);

  DeskJournal bound;
  bound.alarm.binding = 123;
  bound.alarm.generation = 4;
  bound.alarm.base = 1800;
  bound.alarm.base_skip = 5555;
  assert(bound.save(1900, 0, true));
  const auto narrowed_daily = without_received_daily(bound, {420, 0}, false);
  assert(narrowed_daily.alarm.binding == 123 && narrowed_daily.alarm.generation == 4);
  assert(narrowed_daily.alarm.value == 420 && narrowed_daily.alarm.base == -1 && !narrowed_daily.alarm.base_skip);
  assert(narrowed_daily.sequence == 1 && narrowed_daily.count == 1 && narrowed_daily.pending[0].value == 1900);
  const auto revoked_daily = without_received_daily(bound, {480, 0}, true);
  assert(revoked_daily.alarm.value == 480 && !revoked_daily.alarm.binding && !revoked_daily.count);
  assert(!revoked_daily.pending[0].value);
  DeskJournal detached;
  detached.alarm.binding = 99;
  detached.alarm.generation = 3;
  detached.alarm.base = -2;
  assert(detached.alarm.detached());
  detached = without_received_daily(detached, {1920, 12345}, false);
  assert(detached.alarm.detached() && detached.alarm.value == 480 && !detached.alarm.skip);
  assert(detached.save(1840, 0, true));
  assert(!detached.alarm.detached() && detached.alarm.generation == 4);
  assert(detached.count == 1 && detached.pending[0].generation == 4 && detached.pending[0].binding == 99);
  JsonDocument alarms;
  const auto stamp = paused.server_ms / 1000;
  alarms["issued_at"] = paused.server_ms;
  alarms["expires_at"] = paused.server_ms + 300000;
  alarms["revision"] = paused.revision;
  auto rows = alarms["schedules"].to<JsonArray>();
  DeskAck daily;
  const int minute = (stamp / 60 + 480 + 1) % 1440;
  daily.remote = {1440 + minute, int(stamp / 60 + 1)};
  daily.ring_minutes = 12;
  const auto usb = remaining_control_profile("http://192.168.1.20", "program-A");
  assert(usb["url"] == "http://192.168.1.20" && usb["control"] == "program-A" && usb["local_http"] == true);
  assert(usb["display"] == "" && usb["ca"].isUnbound() && usb["control_url"].isUnbound());
  assert(remaining_control_profile("https://clock.local", "program-A")["local_http"] == false);
  assert(!can_add_daily(rows, "usb-A", daily, false));
  add_retained_daily(rows, "usb-A", daily, false);
  assert(rows.size() == 0);
  assert(can_add_daily(rows, "daily", daily, true));
  add_retained_daily(rows, "daily", daily, true);
  assert(!can_add_daily(rows, "daily", daily, true));
  add_retained_daily(rows, "daily", daily, true);
  Snapshot snapshot;
  RetainedAlarmWindow window;
  assert(decode_retained_alarms(alarms, snapshot, window));
  assert(snapshot.schedules.size() == 1 && snapshot.schedules[0].ring_minutes == 12);
  assert(!due(snapshot, stamp + 60, 0).due);
  assert(window.active(stamp) && window.active(stamp + 299) && !window.active(stamp + 300));
  assert(!window.active(stamp - 1) && !window.covers(stamp + 300));
  assert(!window.covers(next_alarm_occurrence(snapshot, stamp).stamp));
  daily.remote = {1440 + (minute + 1) % 1440, 0};
  add_retained_daily(rows, "future", daily, true);
  Snapshot next;
  assert(decode_retained_alarms(alarms, next, window));
  assert(window.covers(next_alarm_occurrence(next, stamp).stamp) && due(next, stamp + 120, 0).due);
  assert(!due(next, stamp + 120, stamp + 120).due);
  alarms["expires_at"] = paused.server_ms + 300001;
  Snapshot invalid;
  assert(!decode_retained_alarms(alarms, invalid, window));
}
