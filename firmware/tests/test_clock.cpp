#include "../core/local_alarm.h"
#include "../core/menu.h"
#include "../core/rtc.h"
#include "../views/ticker.h"
#include <cassert>
#include "phone_pairing.h"
#include "desk_link.h"
#include "desk_sync.h"
#include "ble_settings.h"

namespace ble = esphome::webclock::ble;

static void test_ble_recovery() {
  struct TestWifi {
    struct Profile {
      std::string ssid, psk;
      const auto &get_ssid() const { return ssid; }
      const auto &get_password() const { return psk; }
    } active, saved;
    bool disabled{true}, fail{false};
    int saves{0};
    bool is_disabled() const { return disabled; }
    void clear_sta() { active = {}; }
    void enable() { disabled = false; active = saved; }
    void disable() { disabled = true; }
    Profile get_sta() const { return active; }
    void save_wifi_sta(const std::string &name, const std::string &password) {
      ++saves;
      active = {name, password};
      if (!fail) saved = active;
    }
  };
  JsonDocument attempt;
  attempt["url"] = "https://clock.example";
  attempt["attempt"] = std::string(32, 'a');
  esphome::webclock::PhonePairing staged{"https://clock.example", "", "AB2345"};
  ble::stage_wifi(attempt, staged);
  assert(attempt["wifi"].isNull());
  staged.wifi_ssid = "Cafe";
  staged.wifi_psk = "abcdefgh";
  staged.wifi_origin = std::string(64, 'b');
  ble::stage_wifi(attempt, staged);
  std::string flash;
  serializeJson(attempt, flash);
  assert(flash.find("AB2345") == std::string::npos);
  JsonDocument restored;
  assert(!deserializeJson(restored, flash));
  esphome::webclock::PhonePairing pending;
  assert(ble::pending_wifi(restored, pending) && pending.code.empty() && pending.resume_id == std::string(32, 'a'));
  using Resume = ble::Resume;
  assert(ble::resume_action(pending, false, false, staged.wifi_origin) == Resume::VerifyIdentity);
  assert(ble::resume_action(pending, true, false, staged.wifi_origin) == Resume::SaveWifi);
  assert(ble::resume_action(pending, true, false, "newer network") == Resume::Superseded);
  assert(ble::resume_action(pending, false, false, "newer network") == Resume::VerifyCurrent);
  auto origin = [&](const TestWifi::Profile &ap) {
    return ap.ssid == "Old" && ap.psk == "old-wifi" ? staged.wifi_origin : "newer network";
  };
  TestWifi boot;
  boot.saved = {"Old", "old-wifi"};
  boot.fail = true;
  assert(!ble::commit_wifi(boot, pending, origin) && boot.saved.ssid == "Old");
  boot.fail = false;
  assert(ble::commit_wifi(boot, pending, origin) && boot.saved.ssid == "Cafe" && boot.saved.psk == "abcdefgh");
  assert(ble::resume_action(pending, true, ble::matches_wifi(boot, pending), "installed") == Resume::Complete);
  assert(ble::commit_wifi(boot, pending, origin) && boot.saves == 2);
  boot.saved = {"USB", "new-secret"};
  assert(ble::commit_wifi(boot, pending, origin) && boot.saves == 2 && boot.active.ssid == "USB");
  boot.saved = {"Old", "new-secret"};
  assert(ble::commit_wifi(boot, pending, origin) && boot.saves == 2 && boot.active.psk == "new-secret");
  boot.saved = {};
  assert(!ble::commit_wifi(boot, pending, origin) && boot.saves == 2);
  restored["url"] = "http://clock.example";
  assert(!ble::pending_wifi(restored, pending));
  restored.remove("wifi");
  assert(!ble::pending_wifi(restored, pending));
}

static void test_desk_poll_plan() {
  using namespace esphome::webclock;
  for (const auto next : {AlarmFetch::Applied, AlarmFetch::Ready, AlarmFetch::Failed, AlarmFetch::Changed}) {
    int attempts = 0;
    bool cleared = false;
    const bool ready = refresh_alarm_offer([&] {
      return ++attempts == 1 ? AlarmFetch::Changed : next;
    }, [&] { cleared = true; });
    assert(attempts == 2 && ready == (next == AlarmFetch::Ready));
    assert(cleared == (next == AlarmFetch::Failed || next == AlarmFetch::Changed));
  }
  constexpr uint32_t start = UINT32_MAX - 17000;
  for (const unsigned period : {30, 45, 60, 120, 180}) {
    DeskLink link;
    link.set_interval(period);
    DeskPollPlan plan;
    const auto ttl = link.freshness_seconds() * 1000;
    assert(ttl == (period + 30) * 1000);
    for (uint32_t jitter : {0u, 500u, 999u}) {
      plan = {};
      for (uint32_t elapsed = 0; elapsed < 3600000; ) {
        const auto tick = start + elapsed;
        const auto work = plan.due(tick, 0, true);
        assert(work.alarms || work.display || work.status);
        assert(work.local == bool(work.alarms));
        if (work.display && plan.display.runs) {
          assert(tick - plan.display.started >= period * 1000);
          assert(tick - plan.display.started + 5000 < ttl);
        }
        if (work.alarms && plan.alarms.runs)
          assert(tick - plan.alarms.started >= 30000 && tick - plan.alarms.started < 36000);
        plan.display.finish(work.display, tick, tick+5000, period*1000, true, 300000);
        plan.alarms.finish(work.alarms, tick, tick+5000, 30000, true, 30000);
        plan.status.finish(work.status, tick, tick+5000, 60000, true, 0);
        elapsed += 5000 + plan.wait_ms(tick + 5000, true) + jitter;
      }
      assert(plan.alarms.runs <= 120 && plan.status.runs <= 60);
      if (!jitter) {
        assert(plan.alarms.runs == 120 && plan.status.runs == 60);
        assert(plan.display.runs == 3600u / period);
      }
    }
  }
  DeskLink contact;
  contact.finish(true, false, 10);
  contact.finish(true, false, 21, false);
  assert(contact.age(25) == 15);
  contact.finish(false, true, 27, false);
  contact.finish(true, false, 30, false);
  assert(contact.restricted() && contact.age(30) == 20);
  DeskPollPlan plan;
  const auto first = plan.due(start, 0, true);
  plan.alarms.finish(first.alarms, start, start, 30000, true, 30000);
  plan.status.finish(first.status, start, start, 60000, true, 0);
  plan.display.finish(first.display, start, start, 45000, true, 300000);
  const auto local = plan.due(start + 1, DeskRequest::Local, true);
  assert(local.local && !local.alarms && !local.status && !local.display);
  const auto manual = plan.due(start + 1, DeskRequest::All, true);
  assert(manual.local && manual.alarms && manual.status && manual.display);
  const auto memo = plan.due(start + 1, DeskRequest::Display, true);
  assert(memo.display && !memo.alarms && !memo.local && !memo.status);
  assert(plan.wait_ms(start+32000,true) == 1);
  for (uint32_t delay : {5000, 15000, 30000, 60000, 120000, 300000}) {
    plan.display.finish(DeskJob::Requested, start, start+50, 45000, false, 300000);
    assert(plan.wait_ms(start+50, true) == std::min(delay, 29950u));
    assert(!plan.due(start+49+delay,0,true).display && plan.due(start+50+delay,0,true).display == DeskJob::Retry);
    assert(plan.due(start+30000,0,true).alarms == DeskJob::Periodic);
  }
  for (uint32_t delay : {5000, 15000, 30000, 30000}) {
    plan.alarms.finish(DeskJob::Requested, start, start+50, 30000, false, 30000);
    assert(plan.wait_ms(start+50, true) == delay);
  }
  plan.display.finish(DeskJob::Requested, start, start, 45000, true, 300000);
  assert(!plan.display.retry.failures && plan.alarms.retry.failures);
  JsonDocument doc;
  for (int status : {0, 200, 304, 408, 429, 500, 503}) assert(retry_display(status, doc));
  for (int status : {401, 403, 404, 409}) assert(!retry_display(status, doc));
  doc["events"].to<JsonArray>();
  assert(!retry_display(200, doc));  // Explicit deletion
  DeskTicker text;
  assert(ticker_lines(doc, false, text, true, 150000) == 150000 && !text.has_content());
  text.messages = {{DeskMessage::Reminder, "", "due", 1000},
                   {DeskMessage::Reminder, "", "stay", 0},
                   {DeskMessage::Calendar, "12:00", "meeting", 2000},
                   {DeskMessage::Untyped, "", "legacy", 0}};
  text.agenda.view = 3;
  text.month_mask = 7;
  assert(text.next_expiry() == 1000);
  text.expire_live(1000);
  assert(text.messages.size() == 3 && text.reminders == "stay" && text.calendar == "12:00 meeting");
  assert(text.all == "stay / 12:00 meeting / legacy" && text.next_expiry() == 2000);
  text.expire_live(2001);
  assert(text.messages.size() == 2 && text.next_expiry() == 0 && text.agenda.view == 3 && text.month_mask == 7);
}

int main() {
  test_desk_poll_plan();
  using namespace deskclock;
  test_ble_recovery();
  ble::Settings settings;
  std::string wifi("\x01\x04\x08\xff\xff\0\0\0\0", 9);
  assert(!settings.decode(wifi));
  wifi += "Cafeabcdefgh";
  assert(settings.decode(wifi) && settings.ssid == "Cafe" && settings.psk == "abcdefgh");
  assert(!settings.decode(wifi.substr(0, wifi.size() - 1)));
  std::string combined("\1\4\x08\xff\xff\x6b\x49\xd2\0", 9);
  const std::string invite = R"({"url":"https://clock.example","group":"","code":"AB2345"})";
  combined += "Cafeabcdefgh" + invite;
  assert(settings.decode(combined) && settings.ssid == "Cafe" && settings.psk == "abcdefgh" &&
         settings.alarm == ble::KEEP_ALARM && settings.timestamp == 1800000000 && settings.pairing == invite);
  assert(!ble::valid_wifi("abc\r\n", "") && !ble::valid_wifi("abc", "short"));
  assert(!ble::valid_wifi("abc", std::string(64, 'g')) && ble::valid_wifi("abc", std::string(64, 'a')));
  wifi[3] = 0;
  assert(!settings.decode(wifi));  // No simultaneous alarm and network changes.
  std::string alarm_packet("\1\0\0\7\x62\0\0\0\0", 9);
  assert(settings.decode(alarm_packet) && settings.alarm == 1890);
  esphome::webclock::DeskAlarm daily;
  daily.save(1890, 12345);
  assert(daily.matches(settings.alarm) && daily.skip == 12345 && !daily.matches(450));
  daily.base = -2;
  assert(!daily.matches(settings.alarm));
  assert(!settings.decode(alarm_packet + "{}"));
  assert(!settings.decode(std::string("\1\0\0\x0b\x40\0\0\0\0", 9)));
  assert(settings.decode(std::string("\1\0\0\xff\xff\x69\0\0\0", 9)));
  assert(!settings.decode(std::string("\2\0\0\xff\xff\x69\0\0\0", 9)));
  ble::Frame frame;
  uint8_t packet[20] = {0, 37};
  assert(!frame.append(packet, 2));
  assert(frame.append(packet, 20) && !frame.complete());
  assert(!frame.append(packet, 20));
  assert(frame.append(packet, 19) && frame.complete());
  assert(!frame.append(packet, 1));
  frame.size = 0;
  packet[0] = 0xff;
  assert(!frame.append(packet, 20));
  esphome::webclock::DeskLink link;
  assert(!link.recent(0) && !link.restricted());
  for (auto expected : {5000u, 15000u, 30000u, 60000u, 120000u, 300000u, 300000u})
    assert(link.finish(false, false, 10) == expected);
  assert(link.finish(true, false, 100) == 30000 && link.recent(159) && !link.recent(160));
  assert(link.finish(false, false, 130) == 5000 && link.age(130) == 30);
  assert(link.finish(false, true, 131) == 300000 && !link.recent(131) && link.restricted());
  assert(link.finish(false, false, 132) == 300000 && link.restricted());
  assert(link.finish(true, false, 133) == 30000 && !link.restricted());
  assert(link.set_interval(180) && !link.set_interval(180) && !link.set_interval(300));
  assert(link.finish(true, false, 200) == 180000 && link.recent(409) && !link.recent(410));
  assert(link.finish(false, false, 380) == 5000);
  assert(link.finish(false, true, 385) == 300000 && !link.recent(385));
  esphome::webclock::WifiIcon icon;
  assert(!icon.update(true, false, 1) && !icon.shown);
  assert(icon.update(true, true, 5) && icon.shown);
  assert(!icon.update(true, false, 34) && icon.shown);
  assert(icon.update(true, false, 35) && !icon.shown);
  assert(icon.update(true, true, UINT32_MAX - 4) && !icon.update(true, false, 1));
  assert(icon.update(false, false, 2) && !icon.shown);
  int saved = 1439;
  Editor edit;
  edit.begin(saved, 0, 0);
  int skip = 0;
  edit.select();            // enable, retain 23:59 until saved
  edit.confirm(saved, skip, 0);
  edit.select();            // 23 -> 0
  edit.confirm(saved, skip, 0);
  edit.select();            // 5 -> 0 tens
  edit.confirm(saved, skip, 0);
  edit.select();            // 9 -> 0 units
  assert(saved == 1439);
  edit.confirm(saved, skip, 0);
  assert(saved == 1440 && edit.field == Editor::Clock);
  edit.begin(saved, skip, 0);
  edit.select();
  edit.cancel();
  assert(saved == 1440 && edit.field == Editor::Clock);
  assert(due(saved, 0, 0, 5, 100, 99));
  assert(!due(saved, 0, 0, 6, 100, 99));
  assert(due(saved, 0, 0, 59, 100, 99, 0, 60));
  assert(!due(saved, 0, 1, 0, 101, 99, 0, 60));
  assert(!due(saved, 0, 0, 59, 100, 100, 0, 60));
  assert(due(saved, 0, 0, 12, 100, 1540, 0, 60));  // Clock corrected to an earlier, distinct occurrence.
  assert(!due(saved, 0, 0, 59, 100, 99, 100, 60));
  assert(!due(saved, 0, 0, 1, 100, 100));
  assert(!due(0, 0, 0, 1, 101, 100));
  assert(due(1441, 0, 1, 0, 101, 100)); // same day, reprogrammed for a later time
  saved = 1440; // midnight Taipei
  const int midnight = 1440 * 20000 - 480;
  assert(next_daily_alarm(0, 0, midnight * 60LL) == 0);
  assert(next_daily_alarm(saved, 0, midnight * 60LL) == midnight * 60LL);
  assert(next_daily_alarm(saved, midnight, midnight * 60LL - 1) == (midnight + 1440) * 60LL);
  edit.begin(saved, skip, midnight - 1);
  edit.select();
  assert(edit.action == Editor::Skip && edit.target == midnight);
  edit.select(false);
  assert(edit.action == Editor::EditTime);
  edit.select(false);
  assert(edit.action == Editor::Skip);
  assert(edit.confirm(saved, skip, midnight - 1) && skip == midnight && saved == 1440);
  assert(!due(saved, 0, 0, 0, midnight, 0, skip));
  assert(due(saved, 0, 0, 0, midnight + 1440, 0, skip));
  edit.begin(saved, skip, midnight - 1);
  edit.select();
  assert(edit.action == Editor::Resume && edit.confirm(saved, skip, midnight - 1) && skip == 0);
  edit.begin(saved, skip, midnight - 1);
  edit.select();
  assert(!edit.confirm(saved, skip, midnight) && skip == 0); // expired preview
  edit.select();
  assert(edit.target == midnight + 1440);
  edit.select();
  assert(edit.action == Editor::Disable && edit.confirm(saved, skip, midnight) && saved == 0);
  saved = 1500;
  edit.begin(saved, 0, 0); // no clock: can cancel, cannot choose a date
  edit.select();
  assert(edit.action == Editor::Disable && edit.confirm(saved, skip, 0) && saved == 60);
  uint8_t date[] = {0, 0, 0, bcd(22), 0, bcd(11), bcd(26)};
  assert(rtc_epoch(date) == 1795305600); // Sunday, UTC
  date[0] = 0x80;                         // oscillator-stop flag
  assert(rtc_epoch(date) == 0);
  date[0] = 0x1a;
  assert(rtc_epoch(date) == 0);
  date[0] = 0;
  date[3] = bcd(29);
  date[5] = bcd(2);
  assert(rtc_epoch(date) == 0);
  date[6] = bcd(28);
  assert(rtc_epoch(date) > 0);

  ManualClock c{ManualClock::Year, 2028, 2, 29, 8, 0};
  c.select();
  assert(c.year == 2029 && c.day == 28);
  c = {ManualClock::Year, 2099, 12, 31, 23, 59};
  c.select();
  assert(c.year == 2020);
  c.field = ManualClock::Day; c.select();
  assert(c.day == 1);
  c = {ManualClock::Month, 2026, 1, 31, 8, 0};
  c.select();
  assert(c.month == 2 && c.day == 28);
  c = {ManualClock::Units, 2026, 11, 22, 8, 9};
  c.select();
  assert(c.minute == 0 && c.epoch() == 1795305600);

  assert(tile_index(U'●') != tile_index('?') && tile_index(U'×') != tile_index('?'));
  Ticker t;
  t.reset(1000);
  assert(!t.advance("早安", 9000));
  std::string message;
  for (int i = 0; i < 30; ++i) message += "鐘";
  assert(!t.advance(message, 16999));
  assert(t.advance(message, 17000) && t.start == 24);
  assert(t.advance(message, 25000) && t.start == 0);
  size_t pos = 0;
  assert(next_char(message, pos) == U'鐘' && pos == 3);
  assert(tile_index(U'鐘') != tile_index('?') && tile_index(0x1f4cc) == tile_index('?'));

  Menu nav;
  assert(!nav.active() && nav.item == Menu::Time);
  assert(!nav.page_by(1) && nav.page == Menu::Clock);
  nav.pages_enabled = true;
  assert(nav.page_by(-1) && nav.page == Menu::Settings);
  assert(nav.page_by(-1) && nav.page == Menu::Muse);
  assert(nav.page_by(-1) && nav.page == Menu::Pomodoro);
  assert(nav.page_by(-1) && nav.page == Menu::Timer);
  assert(nav.page_by(1) && nav.page == Menu::Pomodoro);
  assert(nav.page_by(1) && nav.page == Menu::Muse);
  assert(nav.page_by(1) && nav.page == Menu::Settings);
  assert(nav.page_by(1) && nav.page == Menu::Clock);
  nav.open_page();
  assert(nav.screen == Menu::ClockList && nav.row_count() == 2 && nav.item == Menu::Time);
  nav.next();
  assert(nav.item == Menu::Display);
  nav.open_preferences();
  nav.back();
  assert(nav.screen == Menu::ClockList);
  nav.back();
  assert(nav.page_by(1) && nav.page == Menu::NextAlarms);
  assert(nav.page_by(1) && nav.page == Menu::Week);
  nav.open_page();
  assert(nav.preferences() && nav.option == Menu::Calendar && nav.row_count() == 2);
  DisplayPrefs calendar_prefs;
  Language calendar_language{};
  nav.change(calendar_prefs, calendar_language);
  assert(!calendar_prefs.calendar && calendar_prefs.reminders);
  nav.next();
  assert(nav.option == Menu::Reminders);
  nav.change(calendar_prefs, calendar_language);
  assert(!calendar_prefs.reminders);
  nav.back();
  assert(!nav.active() && nav.page == Menu::Week);
  assert(nav.page_by(-1) && nav.page == Menu::NextAlarms);
  nav.page = Menu::Settings;
  nav.open_page();
  assert(nav.active() && nav.item == Menu::StatusBar && nav.row_count() == 7);
  nav.next(); assert(nav.item == Menu::PageVisibility);
  nav.next(); assert(nav.item == Menu::VoiceSettings);
  nav.next(); assert(nav.item == Menu::Connection);
  nav.next(); assert(nav.item == Menu::LanguageSelection);
  nav.next(); assert(nav.item == Menu::CheckUpdate);
  nav.next(); assert(nav.item == Menu::About);
  nav.next(); assert(nav.item == Menu::StatusBar);
  nav.back();
  nav.page = Menu::Clock;
  nav.open_page();
  nav.next(); assert(nav.item == Menu::Display);
  DisplayPrefs prefs;
  assert(prefs.hour(0) == 0 && prefs.alarms && prefs.reminders && prefs.calendar);
  static_assert(sizeof(DisplayPrefs) == 6, "Preserve existing display preferences on firmware updates");
  Language lang{};
  assert(lang == Language::English && nav.row_label(nav.selected(), prefs, lang) == "Display settings");
  nav.open_preferences();
  assert(nav.row_count() == 8 && nav.selected() == 0 && nav.option == Menu::TimeFormat);
  assert(nav.row_label(0, prefs, lang) == "Time  24-hour");
  nav.change(prefs, lang);
  assert(prefs.hour(0) == 12 && prefs.hour(12) == 12 && prefs.hour(13) == 1);
  nav.change(prefs, lang); assert(prefs.time_style == DisplayPrefs::HideTime);
  nav.change(prefs, lang); assert(prefs.time_style == DisplayPrefs::H24);
  nav.next(); assert(nav.row_label(nav.selected(), prefs, lang) == "Date  M/D + Weekday");
  nav.change(prefs, lang); assert(prefs.date_style == DisplayPrefs::DateOnly && !prefs.rlcd_show_weekday());
  nav.change(prefs, lang); assert(prefs.date_style == DisplayPrefs::FullWithWeekday &&
                                 prefs.rlcd_show_year() && prefs.rlcd_show_weekday());
  nav.change(prefs, lang); assert(prefs.date_style == DisplayPrefs::YearDate &&
                                 prefs.rlcd_show_year() && !prefs.rlcd_show_weekday());
  nav.change(prefs, lang); assert(prefs.date_style == DisplayPrefs::WeekdayOnly &&
                                 !prefs.rlcd_show_date() && prefs.rlcd_show_weekday());
  nav.change(prefs, lang); assert(prefs.date_style == DisplayPrefs::HideDate);
  nav.change(prefs, lang); assert(prefs.date_style == DisplayPrefs::Short);
  for (int i = 2; i < nav.row_count(); ++i) { nav.next(); assert(nav.selected() == i); }
  nav.next(); assert(nav.selected() == 0);
  nav.back(); assert(nav.screen == Menu::ClockList && nav.item == Menu::Display);
  nav.back(); assert(!nav.active());
  Menu visible;
  visible.pages_enabled = true;
  assert(visible.visible_page_count() == Menu::PageCount);
  visible.set_page_visible(Menu::NextAlarms, false);
  assert(visible.page_by(1) && visible.page == Menu::Week);
  assert(visible.page_by(-1) && visible.page == Menu::Clock);
  visible.set_page_visible(Menu::Clock, false);
  assert(visible.page == Menu::Week && visible.visible_page_count() == Menu::PageCount - 2);
  Menu restored;
  restored.pages_enabled = true;
  restored.restore_visible_pages(visible.visible_pages());
  assert(restored.page == Menu::Week && !restored.page_visible(Menu::NextAlarms));
  restored.restore_visible_pages(0);
  assert(restored.page == Menu::Settings && restored.visible_page_count() == 1);
  assert(!restored.page_by(1) && !restored.page_by(-1));
  restored.set_page_visible(Menu::Settings, false);
  assert(restored.page_visible(Menu::Settings) && restored.visible_page_count() == 1);
  assert(Menu::configurable_page(Menu::configurable_pages - 1) == Menu::Muse);
  restored.restore_visible_pages(1u << Menu::PageCount);
  assert(restored.page == Menu::Settings && restored.visible_page_count() == 1);
  restored.set_page_visible(Menu::Clock, true);
  assert(restored.page_by(1) && restored.page == Menu::Clock);
  assert(restored.page_by(-1) && restored.page == Menu::Settings);
  restored.restore_visible_pages(Menu::all_pages);
  restored.page = Menu::Pomodoro;
  assert(restored.page_by(1) && restored.page == Menu::Muse);
  restored.set_page_visible(Menu::Muse, false);
  assert(restored.page == Menu::Settings);
  restored.page = Menu::Pomodoro;
  assert(restored.page_by(1) && restored.page == Menu::Settings);
  assert(restored.page_by(1) && restored.page == Menu::Clock);
  Menu legacy;
  legacy.open_page();
  assert(legacy.screen == Menu::List && legacy.row_count() == 7);
  legacy.next();
  legacy.next();
  assert(legacy.item == Menu::BleSetup);
  legacy.item = Menu::Display;
  legacy.next(); assert(legacy.item == Menu::AlarmDuration);
  legacy.next(); assert(legacy.item == Menu::PhonePair);
  legacy.next(); assert(legacy.item == Menu::Time);
  legacy.server_paired = true;
  legacy.item = Menu::PhonePair;
  legacy.next(); assert(legacy.row_count() == 8 && legacy.item == Menu::UnpairServer);
  legacy.next(); assert(legacy.item == Menu::Time);
  legacy.open_preferences();
  assert(legacy.option == Menu::UiLanguage && legacy.row_label(0, prefs, lang) == "Language  English");
  legacy.change(prefs, lang); assert(legacy.row_label(0, prefs, lang) == "語言  繁體中文");
  legacy.change(prefs, lang); assert(legacy.row_label(0, prefs, lang) == "言語  日本語");
  legacy.change(prefs, lang); assert(lang == Language::English);

  uint8_t saved_minutes = 10;
  RingDurationEditor duration{RingDurationEditor::Tens, 60};
  duration.select(); assert(duration.value == 1);
  duration.confirm(saved_minutes); assert(saved_minutes == 10 && duration.field == RingDurationEditor::Units);
  duration.select(); assert(duration.value == 2);
  duration.confirm(saved_minutes); assert(saved_minutes == 2 && duration.field == RingDurationEditor::Closed);

  RingCancel ring;
  assert(!ring.confirm() && ring.open);
  assert(ring.confirm() && !ring.open);

  using esphome::webclock::valid_phone_pairing;
  const std::string group(32, 'a');
  assert(valid_phone_pairing({"https://clock.example.test:8443/desk", group, "ABC234"}));
  assert(valid_phone_pairing({"https://clock.example.test:8443/desk", "", "ABC234"}));
  assert(!valid_phone_pairing({"http://clock.example.test", group, "ABC234"}));
  assert(!valid_phone_pairing({"https://clock.example.test@other.example", group, "ABC234"}));
  assert(!valid_phone_pairing({"https://clock.example.test/?redirect=y", group, "ABC234"}));
  assert(!valid_phone_pairing({"https://clock.example.test", "other-owner", "ABC234"}));
  assert(!valid_phone_pairing({"https://clock.example.test", group, "OOO000"}));
  const std::string ca(320, 'A');
  assert(valid_phone_pairing({"https://clock.local", group, "ABC234", ca}));
  assert(valid_phone_pairing({"https://clock.local", "", "ABC234", ca}));
  assert(valid_phone_pairing({"https://192.168.1.20:8443", group, "ABC234", ca}));
  assert(!valid_phone_pairing({"https://192.168.1.256", group, "ABC234", ca}));
  assert(!valid_phone_pairing({"https://192.168.1.20.1", group, "ABC234", ca}));
  assert(!valid_phone_pairing({"https://clock.example.test", group, "ABC234", ca}));
  assert(!ring.confirm() && ring.open);
  ring.reset();
  assert(!ring.confirm() && ring.open);
  assert(ring.confirm() && !ring.open);

  assert(line_width("跳過下一次 11/23 07:30") < 560);
  assert(line_width("恢復響鈴 11/23 07:30") < 560);
  // Both panels use the same 14x16 atlas, at native or double pixel size.
  struct Atlas {
    struct Pixel { bool is_on() const { return true; } };
    Pixel get_pixel(int, int) const { return {}; }
  } atlas;
  struct Screen {
    int scale, pixels = 0;
    void filled_rectangle(int x, int y, int w, int h, int) {
      assert(w == scale && h == scale);
      assert(x >= 0 && x + w <= scale * 28 && y >= 0 && y + h <= scale * 16);
      pixels += w * h;
    }
  };
  for (int scale : {1, 2}) {
    Screen screen{scale};
    draw_line(screen, atlas, "鬧鐘", 0, 0, 1, 0, scale);
    assert(screen.pixels == 2 * 14 * 16 * scale * scale);
  }
  assert(line_width("選單") == 2 * 28);
  assert(line_width("USB 配對") == 6 * 28);
}
