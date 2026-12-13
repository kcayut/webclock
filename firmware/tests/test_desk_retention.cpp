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
  assert(!restore_desk_retention(cache, "first-server-other-credential", other));
  assert(!restore_desk_retention(cache, "other-server-first-credential", other));
  cache["policy"]["state"] = "active";
  assert(!restore_desk_retention(cache, "first-server-first-credential", other));
  cache["policy"]["state"] = "revoked";
  assert(restore_desk_retention(cache, "first-server-first-credential", other) && other.state == DeskAccess::Revoked);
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
  assert(ticker_lines(private_retention_display(response), false, display, true));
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
  assert(can_add_daily(rows, "daily", daily));
  add_retained_daily(rows, "daily", daily);
  assert(!can_add_daily(rows, "daily", daily));
  add_retained_daily(rows, "daily", daily);
  Snapshot snapshot;
  RetainedAlarmWindow window;
  assert(decode_retained_alarms(alarms, snapshot, window));
  assert(snapshot.schedules.size() == 1 && snapshot.schedules[0].ring_minutes == 12);
  assert(!due(snapshot, stamp + 60, 0).due);
  assert(window.active(stamp) && window.active(stamp + 299) && !window.active(stamp + 300));
  assert(!window.active(stamp - 1) && !window.covers(stamp + 300));
  assert(!window.covers(next_alarm_occurrence(snapshot, stamp).stamp));
  daily.remote = {1440 + (minute + 1) % 1440, 0};
  add_retained_daily(rows, "future", daily);
  Snapshot next;
  assert(decode_retained_alarms(alarms, next, window));
  assert(window.covers(next_alarm_occurrence(next, stamp).stamp) && due(next, stamp + 120, 0).due);
  assert(!due(next, stamp + 120, stamp + 120).due);
  alarms["expires_at"] = paused.server_ms + 300001;
  Snapshot invalid;
  assert(!decode_retained_alarms(alarms, invalid, window));
}
