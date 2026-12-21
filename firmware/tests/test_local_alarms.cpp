#include "local_alarms.h"
#include <cassert>
#include <iostream>
using namespace esphome::webclock::local;
using esphome::webclock::AlarmOccurrence;

static const Value work{"起床", 420, 31, 0, true};

static std::string edit(Book &book, const Value &value, unsigned rev, unsigned id = 0) {
  JsonDocument doc;
  auto request = doc.to<JsonObject>();
  request["op"] = "set";
  request["slot"] = id;
  request["rev"] = rev;
  value.put(request, "value");
  return book.edit(request, true);
}

static JsonDocument snapshot(uint32_t rev, const Value &v) {
  JsonDocument doc;
  auto rows = doc["slots"].to<JsonArray>();
  for (size_t i = 0; i < COUNT; ++i) {
    auto row = rows.add<JsonObject>();
    row["rev"] = i ? 0 : rev;
    (i ? Value{} : v).put(row, "value");
  }
  return doc;
}

static void resolve(Book &a, const char *choice) {
  JsonDocument cmd;
  cmd["slot"] = 0;
  cmd["op"] = "resolve";
  cmd["rev"] = a.slots[0].rev;
  cmd["use"] = choice;
  assert(std::string(a.edit(cmd.as<JsonObjectConst>(), true)) == "ok");
}

static Book restart(const Book &before) {
  JsonDocument doc;
  before.encode(doc, true);
  std::string text;
  serializeJson(doc, text);
  assert(!deserializeJson(doc, text));
  Book restored;
  assert(restored.restore(doc) && restored == before);
  return restored;
}

static void test_tone_binding() {
  Book book;
  assert(edit(book, work, 0) == "ok");
  const auto first = book.slots[0].tone_setting(6);
  assert(book.adjust(0, 1, 490, false));
  book = restart(book);
  assert(book.slots[0].playback_tone(first) == 6);
  assert(book.slots[0].playback_tone(book.slots[0].tone_setting(7)) == 7);
  assert(edit(book, {}, 2) == "ok");
  assert(book.slots[0].playback_tone(first) == 0);
  book = restart(book);
  auto beep = work;
  beep.tone = 1;
  assert(edit(book, beep, 3) == "ok");
  assert(book.slots[0].playback_tone(first) == 3);
  const auto follow_default = book.slots[0].tone_setting(0);
  assert(book.slots[0].playback_tone(follow_default) == 0);
  auto sent = book;
  assert(book.reconcile(sent, snapshot(1, beep)));
  assert(restart(book).slots[0].playback_tone(follow_default) == 0);
  JsonDocument phone;
  book.encode(phone, false, true);
  assert(phone["slots"][0]["createdRev"].isUnbound());

  // Existing nonempty alarms must keep their 1.9.8 byte settings.
  JsonDocument old;
  book.encode(old, true);
  old["slots"][0].remove("createdRev");
  Book legacy;
  assert(legacy.restore(old) && legacy.slots[0].playback_tone(5) == 5);
  assert(legacy.adjust(0, 4, 490, true));
  assert(restart(legacy).slots[0].playback_tone(5) == 5);
  assert(edit(legacy, {}, 5) == "ok");
  assert(legacy.adjust(0, 6, 420, true, true));
  assert(restart(legacy).slots[0].playback_tone(5) == 0);

  // Multiple normal edits can also advance the mirror by two revisions.
  auto remote = beep;
  remote.name = "New";
  auto revised = book;
  assert(revised.reconcile(book, snapshot(3, remote)));
  assert(restart(revised).slots[0].playback_tone(follow_default) == 0);

  // A deletion and recreation missed while offline, even with identical fields.
  auto replacement = snapshot(3, beep);
  auto deleted = replacement["deleted_revs"].to<JsonArray>();
  for (size_t i = 0; i < COUNT; ++i) deleted.add(i ? 0 : 2);
  auto same = book;
  assert(same.reconcile(book, replacement));
  assert(restart(same).slots[0].playback_tone(follow_default) == 3);
  const auto adopted = same;
  assert(same.reconcile(adopted, replacement) && same == adopted);

  // A local edit must be kept separate until the user picks which alarm to keep.
  auto edited = book;
  assert(edited.adjust(0, 4, 425, true));
  sent = edited;
  assert(edited.reconcile(sent, replacement) && edited.slots[0].conflict);
  auto keep = restart(edited);
  resolve(keep, "local");
  assert(keep.slots[0].playback_tone(follow_default) == 0);
  edited = restart(edited);
  resolve(edited, "server");
  assert(edited.slots[0].playback_tone(follow_default) == 3);
  deleted[0] = 4;
  assert(!edited.reconcile(edited, replacement));

  // The server acknowledges our own deletion while a newer alarm is pending.
  auto in_flight = book;
  assert(edit(in_flight, {}, 4) == "ok");
  sent = in_flight;
  assert(edit(in_flight, work, 5) == "ok");
  const auto newer_tone = in_flight.slots[0].tone_setting(5);
  auto deletion = snapshot(2, {});
  deleted[0] = 2;
  deletion["deleted_revs"] = deleted;
  assert(in_flight.reconcile(sent, deletion));
  assert(in_flight.slots[0].pending && !in_flight.slots[0].conflict);
  assert(in_flight.slots[0].value == work && in_flight.slots[0].rev == 6);
  auto created = snapshot(3, work);
  created["deleted_revs"] = deleted;
  sent = in_flight;
  assert(in_flight.reconcile(sent, created));
  assert(!in_flight.slots[0].pending && in_flight.slots[0].playback_tone(newer_tone) == 5);

  // A backup from before the replacement may have no deletion metadata.
  sent = in_flight;
  assert(in_flight.reconcile(sent, snapshot(1, beep)));
  assert(in_flight.slots[0].conflict);
  keep = restart(in_flight);
  resolve(keep, "local");
  assert(keep.slots[0].playback_tone(newer_tone) == 5);
  in_flight = restart(in_flight);
  resolve(in_flight, "server");
  assert(in_flight.slots[0].playback_tone(newer_tone) == 3);

  // Server deletion, including a conflict resolved in favour of deletion.
  for (bool conflict : {false, true}) {
    auto mirror = book;
    if (conflict) assert(mirror.adjust(0, 4, 421, true));
    sent = mirror;
    assert(mirror.reconcile(sent, snapshot(2, {})));
    if (conflict) {
      assert(mirror.slots[0].conflict && mirror.slots[0].playback_tone(follow_default) == 0);
      resolve(mirror, "server");
    }
    assert(mirror.slots[0].value.empty());
    sent = mirror;
    assert(mirror.reconcile(sent, snapshot(3, beep)));
    assert(restart(mirror).slots[0].playback_tone(follow_default) == 3);
  }
}

static void test_sync() {
  Book a;
  assert(edit(a, work, 0) == "ok" && edit(a, {}, 0) == "stale");
  assert(edit(a, work, 0, 8) == "invalid");
  a = restart(a);
  assert(a.origin_codes() == "bbuuuuuuuuuuuuuu");
  Book from_server;
  assert(from_server.reconcile(Book{}, snapshot(1, work)));
  assert(edit(from_server, Value{"early", 400, 31, 0, true}, 1) == "ok");
  assert(restart(from_server).origin_codes().substr(0, 2) == "sb");
  assert(edit(from_server, {}, 2) == "ok");
  assert(edit(from_server, work, 3) == "ok");
  assert(restart(from_server).origin_codes().substr(0, 2) == "Bb");
  auto replacement = snapshot(3, work);
  replacement["origin_codes"] = "ssuuuuuuuuuuuuuu";
  assert(from_server.reconcile(from_server, replacement));
  assert(from_server.slots[0].created == 's' && from_server.slots[0].modified == 's');
  JsonDocument out;
  a.changes(out);
  assert(out["changes"].size() == 1 && out["changes"][0]["rev"] == 0);
  auto sent = a;
  assert(a.reconcile(sent, snapshot(1, work)));
  auto &s = a.slots[0];
  assert(s.rev == 1 && s.server_rev == 1 && !s.conflict && !s.pending);
  // A server change to name and an offline time edit can coexist.
  auto later = work;
  later.minute = 450;
  auto remote = work;
  remote.name = "朝の予定";
  assert(edit(a, later, 1) == "ok");
  sent = a;
  assert(a.reconcile(sent, snapshot(2, remote)));
  assert(!s.conflict && s.pending && s.value.name == remote.name && s.value.minute == 450 && s.rev == 3);
  sent = a;
  remote.minute = 480;
  assert(a.reconcile(sent, snapshot(3, remote)));
  assert(s.conflict && s.base.minute == 480 && s.value.minute == 450);
  assert(edit(a, {}, s.rev) == "conflict");
  a.changes(out);
  assert(!out["changes"].size());
  a = restart(a);
  JsonDocument phone;
  a.encode(phone, false, true);
  assert(phone["slots"][0]["state"] == "conflict" && phone["slots"][0]["server"]["time"] == "08:00");
  auto b = a;
  resolve(b, "server");
  assert(!b.slots[0].pending && !b.slots[0].conflict && b.slots[0].value == remote);
  resolve(a, "local");
  assert(s.pending && !s.conflict && s.value.minute == 450 && s.server_rev == 3);
  // Server deletion vs pending local edit must never resurrect automatically.
  sent = a;
  assert(a.reconcile(sent, snapshot(4, {})) && s.conflict && s.base.empty());
  resolve(a, "server");
  assert(s.value.empty() && !s.pending && s.server_rev == 4);
  assert(edit(a, work, s.rev) == "ok");
  sent = a;
  // Newer edit while the POST is in flight must survive its ACK.
  assert(edit(a, later, s.rev) == "ok");
  assert(a.reconcile(sent, snapshot(5, work)));
  assert(s.value == later && s.base == work && s.pending && !s.conflict);
  sent = a;
  assert(a.reconcile(sent, snapshot(6, later)) && !s.pending);
  assert(edit(a, {}, s.rev) == "ok");
  sent = a;
  assert(a.reconcile(sent, snapshot(7, work)) && s.conflict && s.value.empty());
  auto restored = a;
  auto previous = snapshot(6, later);
  previous["slots"][1]["rev"] = 1;
  work.put(previous["slots"][1].as<JsonObject>(), "value");
  assert(restored.reconcile(sent, previous));
  assert(restored.slots[0].conflict && restored.slots[0].value.empty() && restored.slots[0].base == later);
  assert(restored.slots[1].value == work && !restored.slots[1].conflict);
  assert(a.reconcile(sent, snapshot(7, remote)) && s.conflict && s.base == remote);
  auto chosen = a;
  resolve(chosen, "local");
  chosen.changes(out);
  assert(out["changes"][0]["base"]["time"] == "08:00" && out["changes"][0]["value"].isNull());
  auto malformed = snapshot(8, later);
  malformed["slots"][7].remove("value");
  auto copy = a;
  assert(!copy.reconcile(sent, malformed));
  Book fresh;
  assert(fresh.reconcile(Book{}, snapshot(1, work)));
  assert(fresh.slots[0].value == work && !fresh.slots[0].pending);
  auto stale = fresh;
  stale.scope.assign(64, 'f');
  assert(!fresh.reconcile(stale, snapshot(2, later)));
}

static void test_values() {
  for (const auto *str : {R"({"op":"set","slot":0,"rev":0})",
                           R"({"op":"set","slot":0,"rev":0,"value":{}})",
                           R"({"op":"set","slot":0,"rev":0,"value":{"name":"","time":"24:00","tone":0,"days":1,"enabled":true}})",
                           R"({"op":"set","slot":0,"rev":0,"value":{"name":"a\u0000b","time":"00:00","tone":0,"days":1,"enabled":true}})"}) {
    JsonDocument request;
    assert(!deserializeJson(request, str));
    Book book;
    assert(std::string(book.edit(request.as<JsonObjectConst>(), false)) == "invalid");
    assert(book == Book{});
  }
  Book a;
  for (size_t i = 0; i < COUNT; ++i) {
    Value item{std::string(48, '"'), 1439, 127, 1, true};
    assert(edit(a, item, 0, i) == "ok");
    a.slots[i].conflict = true;
    a.slots[i].base = item;
    a.slots[i].base.minute--;
  }
  JsonDocument phone;
  a.encode(phone, false, true);
  assert(measureJson(phone) < 6100);
  restart(a);
  auto invalid = work;
  invalid.days = 128;
  assert(edit(a, invalid, 0, 0) == "stale");
  Book b;
  assert(edit(b, invalid, 0) == "invalid");
  invalid = work;
  invalid.name = std::string(49, 'a');
  assert(edit(b, invalid, 0) == "invalid");
  assert(valid_name("朝🌤") && !valid_name("\xc2\x81") && !valid_name("\xed\xa0\x80") && !valid_name("\xff"));
}

static void test_rings() {
  constexpr int64_t monday = 1736118000; // 2025-01-06 07:00 Taipei
  Book book;
  assert(edit(book, work, 0) == "ok");
  auto weekend = work;
  weekend.days = 96;
  weekend.tone = 1;
  assert(edit(book, weekend, 0, 1) == "ok");
  Rings rings;
  auto count = 0;
  auto save = [&](int64_t stamp) { ++count; return stamp == monday; };
  assert(rings.next(book, monday - 30).stamp == monday);
  assert(rings.next(book, monday + 4 * 86400 + 1).stamp == monday + 5 * 86400);
  rings.tick(book, -1, 0, 60000, false, save);
  assert(!count && rings.first == -1);
  rings.tick(book, monday, 100, 60000, false, save);
  assert(rings.first == 0 && count == 1);
  const auto marker = rings.history;
  assert(rings.snooze(UINT32_MAX - 100, 5) == 1);
  assert(rings.first == -1 && rings.next_snooze(monday, UINT32_MAX - 100, monday) == monday + 300);
  auto replaced = book;
  auto pending = rings;
  assert(!replaced.remove(COUNT, 1) && !replaced.remove(0, 0) && !replaced.remove(2, 0));
  assert(replaced == book);
  replaced.slots[0].conflict = true;
  assert(!replaced.remove(0, 1));
  replaced.slots[0].conflict = false;
  assert(replaced.remove(0, 1));
  replaced = restart(replaced);
  assert(replaced.slots[0].value.empty() && replaced.slots[0].pending && replaced.slots[1] == book.slots[1]);
  JsonDocument out;
  replaced.changes(out);
  assert(out["changes"][0]["slot"] == 0 && out["changes"][0]["value"].isNull());
  assert(edit(replaced, work, 2) == "ok");
  assert(!pending.tick(replaced, monday + 300, 300000, 60000, false, save).resumed);
  assert(pending.first == -1);
  assert(rings.tick(book, monday + 300, 300000, 60000, false, save).resumed == 1);
  assert(rings.first == 0);
  rings.tick(book, monday + 360, 360000, 60000, false, save);
  assert(rings.first == -1);
  Rings reboot;
  reboot.history = marker;
  reboot.tick(book, monday + 22, 1, 60000, false, save);
  assert(count == 1 && reboot.first == -1);
  Rings full;
  const auto failed = full.tick(book, monday, 0, 60000, false, [](int64_t) { return false; });
  assert(failed.result == esphome::webclock::FireResult::Volatile);
  assert(full.first == 0);
  full.stop();
  full.tick(book, monday + 2, 2000, 60000, false, save);
  assert(full.first == -1);
  Rings rewind;
  auto ok = [](int64_t) { return true; };
  rewind.tick(book, monday + 86400, 0, 60000, false, ok);
  rewind.stop();
  assert(rewind.next(book, monday).stamp == monday);
  rewind.tick(book, monday, 2, 60000, false, ok);
  assert(rewind.first == 0);
  rewind.stop();
  rewind.tick(book, monday + 86400, 3, 60000, false, ok);
  assert(rewind.first == -1 && rewind.next(book, monday).stamp == monday + 172800);
  Rings overlap;
  assert(edit(book, work, 0, 2) == "ok");
  overlap.tick(book, monday, 0, 60000, false, save);
  assert(count == 2 && overlap.voices[0].active && overlap.voices[2].active);
  assert(edit(book, {}, 1, 0) == "ok");
  assert(reboot.next(book, monday).stamp == monday);
  reboot.tick(book, monday, 10, 60000, false, ok);
  assert(reboot.first == 2);
  assert(overlap.tick(book, monday, 10, 60000, false, save).cancelled);
  assert(overlap.first == 2);
  overlap.tick(book, monday, 20, 60000, true, save);
  assert(overlap.first == -1 && count == 2);
}

// The host runner routes these real wire messages through the Python server.
static void round_trip() {
  Book book;
  auto exchange = [&]() {
    JsonDocument request, response;
    book.changes(request);
    std::string text;
    serializeJson(request, text);
    std::cout << text << std::endl;
    assert(std::getline(std::cin, text) && !deserializeJson(response, text));
    Book sent = book;
    assert(book.reconcile(sent, response));
    book = restart(book);
  };
  for (unsigned i = 0; i < COUNT; ++i) assert(edit(book, work, 0, i) == "ok");
  exchange();
  for (const auto &s : book.slots) assert(s.server_rev == 1 && !s.pending);
  Value later = work;
  later.minute += 15;
  assert(edit(book, later, 1, 0) == "ok");
  assert(edit(book, {}, 1, 1) == "ok");
  assert(edit(book, {}, 1, 2) == "ok");
  exchange();
  const auto &a = book.slots[0], &b = book.slots[1], &c = book.slots[2];
  assert(a.value.name == "平日" && a.value.minute == 435 && !a.conflict && a.pending);
  assert(b.conflict && b.value.empty() && b.base.minute == 480);
  assert(c.value.empty() && !c.pending && c.server_rev == 2);
  exchange();
  assert(!a.pending && a.server_rev == 3 && b.conflict);
}

static void test_workdays() {
  Book book;
  JsonDocument cmd;
  auto req = cmd.to<JsonObject>();
  req["op"] = "set";
  req["slot"] = 0;
  req["rev"] = 0;
  req["skipHolidays"] = true;
  Value daily = work;
  daily.days = 127;
  daily.put(req, "value");
  assert(std::string(book.edit(req, false)) == "ok");
  book = restart(book);
  JsonDocument phone;
  book.encode(phone, false);
  assert(phone["workdaysEnd"] == "2027-12-31" && phone["slots"][0]["skipHolidays"] == true);
  assert(std::string(book.edit(req, false)) == "stale");
  assert(edit(book, daily, 1) == "ok" && book.slots[0].skip_holidays);
  Rings rings;
  constexpr auto christmas = 1798153200LL;  // 2026-12-25 07:00 Taipei
  assert(!workday(Rings::day(christmas)));
  assert(workday(Rings::day(1738969200LL)));  // 2025-02-08 make-up Saturday
  assert(!workday(22000));
  Book saturday = book;
  saturday.slots[0].value.days = 32;
  constexpr int64_t makeup = 1738969200LL;
  assert(rings.next(saturday, makeup - 356 * 86400).stamp == makeup);
  assert(rings.next(book, christmas).stamp == christmas + 3 * 86400);
  auto tick = [&](int64_t now) { rings.tick(book, now, 1, 60000, false, [](int64_t) { return true; }); };
  tick(christmas);
  assert(rings.first < 0);
  tick(christmas + 3 * 86400);
  assert(rings.first == 0);
  req["rev"] = 1;
  req["skipHolidays"] = false;
  assert(std::string(book.edit(req, false)) == "ok" && book.slots[0].rev == 2);
  assert(!book.slots[0].skip_holidays && rings.next(book, christmas).stamp == christmas);
  req["rev"] = 2;
  req["skipHolidays"] = true;
  assert(std::string(book.edit(req, false)) == "ok");
  assert(book.remove(0, 3) && !book.slots[0].skip_holidays);
}

int main(int argc, char **) {
  test_workdays();
  Book created;
  for (unsigned i = 0; i < COUNT; ++i) {
    assert(created.adjust(i, 0, 420 + i, true, true));
    const auto &alarm = created.slots[i];
    assert(alarm.value.days == 127 && alarm.value.enabled && alarm.rev == 1 && alarm.pending);
    assert(alarm.created == 'b' && !created.adjust(i, 1, 500, true, true));
  }
  assert(!created.adjust(COUNT, 0, 420, true, true));
  Book updated;
  assert(!updated.adjust(0, 0, 430, false));
  assert(edit(updated, work, 0) == "ok");
  assert(!updated.adjust(0, 0, 430, false));
  assert(updated.adjust(0, 1, 420, true) && updated.slots[0].rev == 1);
  assert(updated.adjust(0, 1, 430, false));
  auto &slot = updated.slots[0];
  assert(slot.pending && slot.rev == 2 && slot.value.minute == 430 && !slot.value.enabled);
  assert(slot.value.name == work.name && slot.value.days == work.days);
  assert(!updated.adjust(0, 2, 1440, false));
  slot.conflict = true;
  assert(!updated.adjust(0, 2, 435, true));
  if (argc > 1) { round_trip(); return 0; }
  test_values();
  test_tone_binding();
  test_sync();
  test_rings();
  std::cout << "Local alarm sync, persistence, conflicts and ringing passed\n";
}
