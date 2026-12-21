#include "buttons.h"
#include "display_controls.h"
#include "../components/rlcd_audio/mic_power.h"
#include "alarm_session.h"
#include "local_alarms.h"
#include "calendar.h"
#include "clock_tools.h"
#include "alarm_menu.h"
#include "desk_sync.h"
#include "home.h"
#include "idle_power.h"
#include "../components/rlcd_panel/panel_mode.h"
#include "local_settings.h"
#include "muse_avatars.h"
#include "muse_diagnostics.h"
#include "voice_ui.h"
#include <cassert>
#include <limits>

static void test_display_controls() {
  using namespace rlcd_buttons;
  using namespace rlcd_display;
  // Cross-check the policies and pixel reservations from the original
  // 400 x 300 renderer, including its special cases in settings and Muse.
  for (unsigned c = 0; c <= unsigned(Context::Unavailable); ++c) {
    const auto context = Context(c);
    for (unsigned flags = 0; flags < 512; ++flags) {
      const bool settings = flags & 1, pairing = flags & 2, guided = flags & 4, voice = flags & 8;
      const bool timed = flags & 16, stopwatch = flags & 32, paused = flags & 64;
      const bool muse = flags & 128, syncing = flags & 256;
      const Frame f{.controls = context, .settings = device_settings(context, settings, pairing),
                    .guided = guided, .voice = voice, .timed_visible = timed, .stopwatch = stopwatch,
                    .paused = paused, .muse_talk = muse};
      const bool alarm = context == Context::Alarm || context == Context::StopPrompt || context == Context::Snooze;
      const bool device = settings && !pairing && context != Context::Ringing && !alarm;
      const bool fixed = alarm || context == Context::PairingReview;
      const bool visible = fixed || (guided && device && context != Context::Unavailable && !voice) ||
                           (timed && context != Context::Unavailable && !(device && voice));
      assert(f.visible() == visible && f.settings == device);
      assert((f.policy() == HintPolicy::Fixed) ==
             (fixed || (guided && device && context != Context::Unavailable && !voice)));
      const bool two = (action(context, Gesture::KeyTap) != Action::None &&
                        (action(context, Gesture::KeyHold) != Action::None || muse)) || (stopwatch && paused);
      assert(f.two_rows() == two);
      const int step = device ? 13 : 14;
      const int h = !visible ? 0 : !two ? 24 : device ? 29 : 24 + step;
      assert(f.button_height() == h && f.height(syncing) == (voice ? h + 28 : std::max(h, syncing ? 24 : 0)));
      if (visible) assert(f.top() + (two ? f.step() : 0) + 12 <= f.button_height());
      const auto layout = f.layout(syncing);
      assert(layout.hint_height == f.height(syncing));
      assert(layout.status_y() - 15 == layout.hint_height && layout.header_y() == layout.hint_height + 29);
      assert(layout.header_y() < 100 && layout.body_y(276, false) == 276);
      const auto alarms = layout.alarms();
      assert(alarms.top == layout.header_y() + 45 && alarms.step >= 29 && alarms.y(4) <= 258);
      const auto memos = layout.memos(esphome::webclock::DeskAgenda::page_size);
      assert(memos.top == layout.header_y() && memos.step >= 25 && memos.y(7) <= 272);
      const auto wifi = layout.settings(Tools::WifiRowCount);
      assert(wifi.top == layout.header_y() + 44 && wifi.y(Tools::WifiRowCount) <= 298);
    }
  }
  static_assert(Rows(99, 298, 0).step == 0 && Rows(298, 99, 3).step == 0);
  Frame memo{.controls = Context::Menu, .timed_visible = true};
  rlcd_calendar::MemoList view;
  esphome::webclock::DeskTicker data;
  data.agenda.view = 3;
  for (int count : {0, 1, 7, 8, 56, 0}) {
    data.agenda.rows.resize(count);
    view.measure(data, 1, true, true, false, true, false);
    memo.hide_left_tap = view.pages <= 1;
    assert(memo.height(false) == (count <= 7 ? 24 : 38));
    assert(memo.height(true) == memo.height(false));
    assert(memo.hold_left() && memo.tap_right() && memo.tap_left() == (count > 7));
  }
  // The last server page disappears on disconnect. Reconnect with no memos,
  // then with a full batch, and switch the active filter while still syncing.
  Tools browser;
  browser.show_memo_pages(8);
  browser.memo_page = 7;
  data.messages.push_back({esphome::webclock::DeskMessage::Reminder, "09:00", "Meeting"});
  data.week[1] = {2, "09:00 Lunch", 1};
  data.agenda = {};
  auto refresh = [&](bool calendar, bool syncing) {
    view.measure(data, 1, true, calendar, false, true, syncing);
    browser.show_memo_pages(view.pages);
    memo.hide_left_tap = view.pages <= 1;
  };
  refresh(true, false);
  assert(!view.remote && view.total == 2 && browser.memo_page == 0 && !memo.tap_left());
  data.agenda.view = 3;
  refresh(true, true);
  assert(!view.remote && view.total == 2);
  refresh(true, false);
  assert(view.remote && !view.total && browser.memo_pages == 1);
  data.agenda.rows.resize(esphome::webclock::DeskAgenda::batch);
  refresh(true, true);
  assert(view.remote && browser.memo_pages == 8 && memo.tap_left());
  browser.memo_page = 7;
  refresh(false, true);
  assert(!view.remote && view.total == 1 && browser.memo_page == 0 && !memo.tap_left());
  memo.timed_visible = false;
  assert(memo.height(true) == 24 && memo.height(false) == 0);
  // Use the shipped ticker advances, including the narrowed columns when
  // the calendar's sync status occupies the middle of the hint bar.
  for (const std::string &unit : {std::string("W"), std::string("鬧鐘"), std::string("アラーム")}) {
    std::string longest;
    for (int i = 0; i < 128; ++i) longest += unit;
    for (int width : {136, 176}) {
      const auto line = rlcd_home::fit_message<12>(longest, width);
      assert(line.ends_with("…") && rlcd_home::message_width<12>(line) <= width);
      const int center = width == 136 ? 80 : 100;
      const int edge = center + (rlcd_home::message_width<12>(line) + 1) / 2;
      assert(center - width / 2 >= 12 && edge < 200);
      if (width == 136) {
        for (const auto label : {"Syncing", "同步中", "同期中"})
          assert(2 * edge + rlcd_home::message_width<20>(label) <= 400);
      }
    }
    const auto feedback = rlcd_home::fit_message<20>(longest, 376);
    assert(feedback.ends_with("…") && rlcd_home::message_width<20>(feedback) <= 376);
  }
  Press downloading;
  downloading.begin(true, 0, Context::BackOnly, 2);
  assert(downloading.release(700, false, Context::Menu, true, 3) == Gesture::KeyHold);
  // A down edge from setup must never acknowledge a newly arrived alarm.
  Press key;
  key.begin(true, 100, Context::Menu);
  assert(key.release(150, true, Context::Alarm) == Gesture::None);
  for (auto controls : {Context::Alarm, Context::Snooze, Context::StopPrompt, Context::PairingReview}) {
    Frame f{.controls = controls};
    for (auto ms : {0u, 3001u, 30001u}) {
      f.timed_visible = ms < 3000;
      assert(f.visible() && f.receipt() == uint32_t(controls));
    }
  }
  assert(!Frame{.controls = Context::Ringing}.visible());
  assert(!Frame{.controls = Context::PairingGuide}.visible());
}

static void test_desk_alarm_session() {
  using namespace esphome::webclock;
  using namespace rlcd_buttons;
  Press left;
  left.begin(false, 1000, Context::Alarm);
  assert(action(Context::Alarm, left.release(1100, false, Context::Alarm)) == Action::Snooze);
  for (const auto state : {Context::Alarm, Context::Snooze, Context::StopPrompt}) {
    Press right;
    right.begin(false, 1000, state);
    assert(action(state, right.release(1100, true, state)) == Action::Confirm);
  }
  assert(action(Context::Alarm, Gesture::KeyTap) == Action::Snooze);
  assert(action(Context::Alarm, Gesture::BootTap) == Action::Confirm);
  assert(action(Context::Snooze, Gesture::KeyTap) == Action::Snooze);
  assert(action(Context::Snooze, Gesture::KeyHold) == Action::Back);
  assert(action(Context::Snooze, Gesture::BootTap) == Action::Confirm);
  assert(action(Context::Ringing, Gesture::KeyTap) == Action::None);
  for (const std::string &name : {std::string(256, 'W'), std::string(256, 'i') + "起床鬧鐘",
                                 std::string(256, 'M') + "アラーム"}) {
    const auto fitted = rlcd_home::fit_message<22>(name, 376);
    assert(fitted.ends_with("…") && rlcd_home::message_width<22>(fitted) <= 376);
    const auto error = rlcd_home::fit_message<20>(name, 376);
    assert(error.ends_with("…") && rlcd_home::message_width<20>(error) <= 376);
  }
  assert(voice_manifest().find("sound.snooze@1") != std::string::npos);
  const uint32_t tick = UINT32_MAX - 200;
  AlarmCoordinator manager;
  manager.session.id = "one";
  assert(std::string(manager.observe({false, true, false}, tick)) == "alarm_started");
  assert(!manager.observe({true, true, true}, tick + 1));
  assert(!manager.observe({false, false, true}, tick + 2));
  assert(manager.session.finish() && manager.session.sequence == 2);
  ActiveAlarms empty;
  manager.defer(empty, nullptr, 60000, tick, 5, 3);
  assert(manager.session.id.empty());
  auto cancelled = manager;
  auto prior = cancelled.cancel_snoozes();
  assert(prior.id == "one" && prior.sequence == 3 && !prior.changed);
  assert(cancelled.local_sessions[0].id.empty() && cancelled.cancel_snoozes().id.empty());
  manager.resume_local(2);
  assert(manager.session.id == "one");
  assert(std::string(manager.observe({false, true, false}, tick + 300000)) == "alarm_started");
  assert(manager.session.sequence == 3 && manager.last_snoozed.id.empty());
  manager.clear_scope();
  assert(manager.session.active && manager.session.id.empty() && manager.local_sessions[0].id.empty());
  manager.cancelled = true;
  assert(std::string(manager.observe({}, tick + 300001)) == "alarm_cancelled");
  manager.outcome(FireResult::Skipped);
  manager.outcome(FireResult::Volatile);
  assert(manager.take_failure() == FireResult::Skipped && manager.take_failure() == FireResult::None);
  AlarmSession session;
  assert(!session.observe(false, false, tick));
  assert(std::string(session.observe(true, false, tick)) == "alarm_started" && session.sequence == 1);
  assert(!session.observe(true, false, tick + 5999));
  assert(session.observe(true, false, tick + 6000) && session.sequence == 1);
  assert(session.finish() && session.sequence == 2 && !session.finish());
  assert(!session.observe(false, false, tick + 8000));
  assert(session.observe(true, false, tick + 300000) && session.sequence == 3);
  assert(std::string(session.observe(false, false, tick + 360000)) == "alarm_timeout");
  assert(session.observe(true, false, 123));
  assert(std::string(session.observe(false, true, 124)) == "alarm_cancelled");
  DeskAlarm daily;
  daily.value = 1500;
  Snapshot data;
  Schedule row;
  row.minute_of_day = 480;
  row.id = "wake";
  row.ring_minutes = 1;
  data.schedules.push_back(row);
  DeskSnooze overlapping;
  ActiveAlarms live;
  live.start(data, 0, tick, true);
  session.id = "A";
  overlapping.defer(live, nullptr, 0, tick, 15, session);
  live.start(data, 0, tick + 300000, true);
  session.id = "B";
  overlapping.defer(live, nullptr, 0, tick + 300000, 5, session);
  session = {};
  assert(overlapping.next(1000, tick + 300000, 1000) == 1300);
  assert(overlapping.next(1000, tick + 300000, 1301) == 1600);
  assert(overlapping.resume(live, session, tick + 600000) && live.size() == 1 && session.id == "B");
  live.clear();
  assert(!overlapping.resume(live, session, tick + 899999));
  assert(overlapping.resume(live, session, tick + 900000) && live.size() == 1 && session.id == "A");
  for (int minutes : {5, 10, 15}) {
    const auto end = tick + minutes * 60000u;
    DeskSnooze later;
    ActiveAlarms alarms;
    alarms.start(data, 0, tick, true);
    assert(alarms.ringing());
    later.defer(alarms, &daily, 1234, tick, minutes);
    assert(!alarms.ringing() && later.remote.size() == 1 && later.duration == 1234);
    later.unavailable(tick + 2000, true);
    assert(later.remote.size() == 1);
    later.reconcile(&data, true);
    assert(!later.take(daily, true, end - 1) && !later.resume(alarms, session, end - 1));
    assert(later.take(daily, true, end) && !later.take(daily, true, end + 1));
    assert(later.resume(alarms, session, end));
    assert(later.remote.empty() && alarms.expire(end + 59999) && !alarms.expire(end + 60000));
    alarms.start(data, 0, tick, true);
    later.defer(alarms, &daily, 1234, tick, minutes);
    later.unavailable(end, true);
    assert(later.remote.empty() && !later.resume(alarms, session, end + 1));
    alarms.start(data, 0, tick, true);
    later.defer(alarms, &daily, 1234, tick, minutes);
    later.unavailable(tick + 1, false);
    assert(later.remote.empty());
    alarms.start(data, 0, tick, true);
    later.defer(alarms, &daily, 1234, tick, minutes);
    later.reconcile(nullptr, true);
    assert(later.remote.empty());
    assert(!later.take(daily, false, tick + 1) && !later.take(daily, true, end));
    later.defer(alarms, &daily, 1234, tick, minutes);
    ++daily.generation;
    assert(!later.take(daily, true, end));
  }
}

static void test_audio_power() {
  struct Codec {
    std::array<uint8_t, 256> registers{};
    int writes = 0, fail = -1;
    bool write_byte(uint8_t reg, uint8_t value) {
      if (++writes == fail) return false;
      registers[reg] = value;
      return true;
    }
  };
  using namespace esphome::rlcd_duplex;
  for (int fault = 1; fault <= 11; ++fault) {
    Codec adc, dac;
    MicPower input;
    OutputPower output;
    assert(input.apply(adc, true) && !adc.writes);
    assert(input.apply(adc, false) && output.apply(dac, false));
    assert(adc.registers[0x06] == 7 && adc.registers[0x4b] == 255 && dac.registers[0x12] == 2);
    assert(input.apply(adc, false) && adc.writes == 9);
    dac.fail = dac.writes + 2;
    assert(!output.apply(dac, true) && !output.ready(true));
    assert(output.apply(dac, true) && dac.registers[0x12] == 0 && input.ready(false));
    adc.fail = adc.writes + fault;
    assert(!input.apply(adc, true) && !input.ready(true) && !input.ready(false));
    assert(input.apply(adc, true) && adc.registers[0] == 0x41 && adc.registers[0x06] == 4);
    assert(adc.registers[0x01] == 0x34 && adc.registers[0x4c] == 15);
    adc.fail = adc.writes + 1;
    assert(!input.apply(adc, false) && input.apply(adc, true));
    assert(input.apply(adc, false) && output.apply(dac, false));
  }
}

static void test_local_settings() {
  using namespace rlcd_settings;
  Setup web;
  web.session = UINT64_MAX;
  web.current.language = Language::TraditionalChinese;
  web.alarm = 420;
  web.minutes = 5;
  const std::string session = "session=" + std::to_string(web.session) + "\r\n";
  const auto settings = session + "group=settings\r\nwake=1\r\nmode=2\r\nidle=15\r\nlang=2\r\n"
      "time=1\r\ndate=4\r\nwifi=1\r\nmemos=1\r\np7=1\r\ncity0=2\r\ncity1=0\r\ncity2=5\r\ncity3=255\r\ncity4=255\r\ncity5=255\r\nworlddate=1\r\nseconds=5999\r\n";
  auto face = settings;
  face.insert(face.find("wifi="), "order=1\r\nsizes=2\r\nnextalarm=3\r\nticker=0\r\nmotion=2\r\n");
  assert(web.decode(face) && web.draft.face.date_first && web.draft.face.sizes == 2 &&
         web.draft.face.alarm == 3 && !web.draft.face.memos && web.draft.face.pages(false));
  face.replace(face.find("sizes=2"), 7, "sizes=3");
  assert(!web.decode(face));
  auto power = settings;
  power.insert(power.find("mode="), "balanced=1\r\nnormal_sync=45\r\nbalanced_sync=180\r\n");
  assert(web.decode(power) && web.draft.power.balanced && web.draft.power.seconds() == 180);
  assert(web.draft.power.normal_seconds == 45 && web.current.power.seconds() == 30);
  for (const auto bad : {"0", "1", "99", "181", "300", "-1", "30\r\nnormal_sync=45"}) {
    auto invalid = power;
    invalid.replace(invalid.find("=45") + 1, 2, bad);
    assert(!web.decode(invalid));
  }
  for (auto language : {Language::English, Language::TraditionalChinese, Language::Japanese}) {
    web.current.language = language;
    const auto html = web.html();
    assert(html.find("enctype=multipart/form-data>") < html.find("name=slot" + std::to_string(web.session)));
    assert(html.find("name=slot" + std::to_string(web.session)) < html.find("name=wav "));
    assert(html.find("name=wav ") < html.find("name=order>"));
    assert(html.find("name=order>") < html.find("name=motion>"));
    assert(html.find("name=motion>") < html.find("name=battery "));
    assert(html.find("name=balanced>") < html.find("name=normal_sync>"));
    assert(html.find("name=balanced_sync>") < html.find("name=mode>"));
    assert(html.find("value=120 selected>") != std::string::npos);
  }
  web.current.language = Language::TraditionalChinese;
  auto quiet = settings;
  quiet.insert(quiet.find("mode="), "chime=0\r\n");
  assert(web.decode(quiet) && !web.draft.chime && web.current.chime);
  assert(web.decode(settings) && web.draft.chime && web.kind == Setup::Settings);
  const auto &p = web.draft;
  assert(p.wake == Local && p.mode == 2 && p.idle == 15 && p.language == Language::Japanese);
  assert(p.display.time_style == DisplayPrefs::H12 && p.display.date_style == DisplayPrefs::YearDate);
  assert(!p.display.battery && !p.environment && p.wifi_icon && p.display.reminders && !p.display.alarms);
  assert(p.pages == ((1u << Menu::Settings) | (1u << Menu::Muse)));
  assert(p.world.slots[0] == 2 && p.world.count == 3 && p.world.date && !p.world.difference && p.tools.duration() == 5999);
  assert(web.current.wake == Paired && web.current.pages == Menu::all_pages && web.alarm == 420);
  for (const auto &[before, after] : std::array<std::pair<std::string, std::string>, 12>{{
      {session, "session=12\r\n"}, {"idle=15", "idle=16"}, {"mode=2", "mode=99"}, {"wake=1", "wake=3"},
      {"lang=2", "lang=-1"}, {"wifi=1", "wifi=1\r\nwifi=1"}, {"city1=0", "city1=99999"},
      {"seconds=5999", "seconds=6000"}, {"p7=1", "p8=1"}, {"memos=1", "unpair=1"}, {"city2=5", "city2=2"}, {"city3=255", "city3=1"}}}) {
    auto bad = settings;
    bad.replace(bad.find(before), before.size(), after);
    assert(!web.decode(bad) && web.kind == Setup::None);
  }
  assert(!web.decode(settings + "group=alarm\r\n") && !web.decode(settings + '\0'));
  auto world_form = settings.substr(0, settings.find("city0="));
  for (unsigned i = 0; i < 6; ++i) world_form += "city" + std::to_string(i) + "=255\r\n";
  world_form += "worlddiff=1\r\nseconds=300\r\n";
  assert(!web.decode(world_form));
  world_form.replace(world_form.find("city5=255"), 9, "city5=11");
  assert(web.decode(world_form) && web.draft.world.count == 1 && web.draft.world.slots[0] == 11);
  assert(web.draft.world.difference && !web.draft.world.date);
  assert(web.html().find("name=city5") != std::string::npos);
  const auto alarm = session + "group=alarm\r\nenabled=1\r\nhour=7\r\nminute=30\r\nring=";
  assert(web.html().find("value=alarm>") != std::string::npos);
  assert(web.html().find("停鈴詞") != std::string::npos);
  assert(web.decode(alarm + "60\r\n") && web.kind == Setup::Alarm);
  assert(web.next_alarm == 1440 + 450 && web.next_minutes == 60 && web.alarm == 420);
  assert(!web.decode(alarm + "0\r\n") && !web.decode(alarm + "61\r\n"));
  web.paired = true;
  assert(!web.decode(alarm + "5\r\n") && web.html().find("value=alarm>") == std::string::npos);
  const auto token = "mgst_" + std::string(43, 'A');
  const auto submit = session + "group=token\r\ntoken=";
  assert(web.decode(submit + token + "\r\n") && web.kind == Setup::Token);
  assert(web.token == token && web.html().find(token) == std::string::npos);
  web.clear();
  assert(web.kind == Setup::None && std::all_of(std::begin(web.token), std::end(web.token), [](char c) { return !c; }));
  assert(!web.decode(submit + token.substr(0, 47) + "B\r\n") && !web.token[0]);
  assert(!web.decode(submit + token + "\r\nmode=1\r\n") && !web.token[0]);
  rlcd_tools::Tools tools;
  assert(!tools.has_timer_progress());
  tools.stopwatch.toggle(10);
  tools.stopwatch.toggle(20);
  assert(tools.has_timer_progress());
  tools.stopwatch = {};
  tools.timers.slots[0].clock.toggle(0, 1);
  assert(tools.has_timer_progress() && tools.timers.slots[0].clock.finish(1000) && !tools.has_timer_progress());
  tools.pomodoro.stage = rlcd_tools::Pomodoro::ShortBreak;
  web.can_restart = !tools.has_timer_progress();
  assert(!web.can_restart && !web.decode(submit + token + "\r\n") && !web.token[0]);
  assert(web.html().find("type=password") == std::string::npos && web.decode(settings));
}

static void test_voice_navigation() {
  using namespace rlcd_tools;
  using namespace esphome::webclock;
  Menu menu;
  menu.pages_enabled = true;
  menu.restore_visible_pages(0xa7);  // Clock, alarms, calendar, countdown and settings.
  Tools tools;
  Prefs prefs;
  const VoiceCommand calendar{.tool = VoiceTool::Display, .verb = VoiceVerb::ShowPage, .page = VoicePage::Calendar};
  const VoiceCommand next{.tool = VoiceTool::Display, .verb = VoiceVerb::Next};
  const VoiceCommand start{.tool = VoiceTool::Timer, .verb = VoiceVerb::Start, .seconds = 30};
  const auto apply = [&](VoiceCommand command) {
    return rlcd_voice::page_action(menu, tools, command, 1000, prefs).status == VoiceStatus::Applied;
  };
  for (auto screen : {Tools::Closed, Tools::VoiceSettings, Tools::VoiceGuide, Tools::VoiceHistory, Tools::ServerInfo, Tools::VoiceWake,
                      Tools::VoicePhrase, Tools::About, Tools::Connection, Tools::PageList, Tools::CalendarMemos,
                      Tools::AlarmActions, Tools::Actions, Tools::AlarmList, Tools::StatusBar}) {
    menu.page = Menu::Settings;
    menu.open();
    tools.screen = screen;
    assert(apply(calendar) && menu.page == Menu::Week && !menu.active() && tools.screen == Tools::Closed);
  }
  menu.open();
  tools.screen = Tools::CalendarMemos;
  assert(apply(next) && menu.page == Menu::Timer && !menu.active() && tools.screen == Tools::Closed);
  menu.open();
  for (auto edit : {Tools::SlotTime, Tools::PickCity, Tools::EditDuration, Tools::TimerName, Tools::ConfirmTimer,
                    Tools::PickPreset, Tools::EditPresets, Tools::EditTimerPreset, Tools::EditFocus,
                    Tools::WorldList, Tools::CityActions, Tools::PickRegion, Tools::MoveCity, Tools::ConfirmCity,
                    Tools::PageVisibility, Tools::LanguageSettings, Tools::Firmware,
                    Tools::VoiceTrainingMenu, Tools::VoiceTraining, Tools::VoiceMode, Tools::AlarmPreview}) {
    tools.screen = edit;
    assert(!rlcd_voice::confirm_display(menu, tools));
    assert(!apply(calendar) && !apply(next) && !apply(start));
    assert(menu.page == Menu::Timer && menu.active() && tools.screen == edit && !tools.has_timer_progress());
  }
  tools.screen = Tools::Closed;
  deskclock::editor.field = deskclock::Editor::Enabled;
  assert(!apply(next) && !apply(calendar) && !rlcd_voice::confirm_display(menu, tools));
  deskclock::editor.cancel();
  deskclock::manual.field = deskclock::ManualClock::Hour;
  assert(!apply(calendar));
  deskclock::manual.field = deskclock::ManualClock::Idle;
  deskclock::ring_duration_editor.field = deskclock::RingDurationEditor::Units;
  assert(!apply(start));
  deskclock::ring_duration_editor.field = deskclock::RingDurationEditor::Closed;
  menu.page = Menu::Settings;
  tools.screen = Tools::VoiceHistory;
  assert(apply(start) && menu.page == Menu::Timer && !menu.active() && tools.screen == Tools::Closed);
  assert(tools.timers.slots[0].clock.seconds(2000, prefs.duration()) == 29);
  assert(apply(calendar) && !apply(start) && menu.page == Menu::Week);
  for (auto page : {VoicePage::Pomodoro, VoicePage::World, VoicePage::Stopwatch}) {
    assert(apply({.tool = VoiceTool::Display, .verb = VoiceVerb::ShowPage, .page = page}));
    assert(!menu.page_visible(menu.page) && menu.visible_pages() == 0xa7);
    assert(apply(next) && menu.page_visible(menu.page));
  }
  assert(tools.pomodoro.countdown.phase == Countdown::Ready && !tools.stopwatch.begun);
  assert(apply({.tool = VoiceTool::Pomodoro, .verb = VoiceVerb::Start}) && menu.page == Menu::Pomodoro);
  assert(apply({.tool = VoiceTool::Stopwatch, .verb = VoiceVerb::Start}) && menu.page == Menu::Stopwatch);
  assert(menu.visible_pages() == 0xa7 && apply(next) && menu.page == Menu::Timer);
  menu.restore_visible_pages(0);
  menu.open();
  assert(!apply(next) && menu.active());
  assert(apply(calendar) && apply(next) && menu.page == Menu::Settings && !menu.page_visible(Menu::Week));
}

static void test_timer_buttons() {
  using namespace rlcd_tools;
  Menu menu;
  menu.pages_enabled = true;
  menu.page = Menu::Timer;
  Prefs prefs;
  ToolSettings settings;
  prefs.duration_seconds = 60;
  Tools tools;
  auto &timers = tools.timers;
  auto &first = timers.slots[0];
  auto &second = timers.slots[1];
  const auto press = [&](Menu::Key key) { assert(tools.key(menu, key, 100, prefs, settings)); };
  const auto select = [&](int n) {
    for (int i = 0; i < n; ++i) press(Menu::Select);
    press(Menu::Confirm);
  };
  select(0);
  select(3);
  assert(tools.screen == Tools::TimerName);
  select(1);
  assert(first.label == 1 && tools.row == 0);
  select(0);
  assert(first.clock.phase == Countdown::Running);
  select(0);
  select(2);
  assert(tools.screen == Tools::PickPreset && !second.used);
  press(Menu::Back);
  assert(timers.count() == 1 && tools.screen == Tools::Actions);
  select(2);
  select(0);
  assert(tools.screen == Tools::EditDuration && !second.used);
  for (int i = 0; i < 3; ++i) press(Menu::Confirm);
  select(1);
  assert(tools.screen == Tools::Actions && tools.row == 0 && timers.selected == 1);
  assert(prefs.duration() == 60 && second.duration(prefs) == 61);
  select(2);
  select(1);
  assert(second.label == 2 && !timers.label_available(1));
  select(0);
  assert(first.clock.active() && second.clock.active());
  select(0);
  assert(tools.screen == Tools::TimerList && tools.row == 1);
  select(1);
  assert(tools.screen == Tools::PickPreset && tools.draft_slot == 2);
  press(Menu::Back);
  assert(tools.screen == Tools::TimerList && timers.count() == 2);
  select(1);
  assert(timers.selected == 0 && tools.screen == Tools::Actions);
  select(1);
  assert(tools.screen == Tools::ConfirmTimer && first.clock.active());
  press(Menu::Back);
  assert(tools.screen == Tools::Actions && first.clock.active());
  select(2);
  assert(tools.screen == Tools::ConfirmTimer && !rlcd_voice::confirm_display(menu, tools));
  press(Menu::Confirm);
  assert(!first.used && timers.selected == 1 && timers.count() == 1);
  assert(tools.timer_page_seconds(Menu::Timer, 1100, prefs) == 60);
  assert(second.clock.active() && timers.title(1, Language::English) == "2  Tea");
}

static void test_world_clock() {
  using namespace rlcd_tools;
  using namespace std::chrono;
  Prefs prefs;
  ToolSettings settings;
  auto &world = settings.world;
  world.restore(prefs);
  assert(world.count == 3 && world.slots[0] == 1 && world.slots[1] == 4 && world.slots[2] == 6);
  WorldClock legacy;
  Prefs old;
  old.city_indices = {2, 1, 3};
  legacy.restore(old);
  assert(legacy.count == 2 && legacy.slots[0] == 2 && legacy.slots[1] == 3);
  assert(legacy.representative(0) == 3 && legacy.representative(1) == 2);
  assert(legacy.representative(4) == 4);
  assert(!legacy.set(2, 0) && !legacy.set(2, 1) && !legacy.set(2, 99));
  legacy.slots.fill(WorldClock::empty);
  legacy.restore(prefs);
  assert(legacy.slots[0] == 1 && legacy.count == 3);
  std::array<bool, cities.size()> used{};
  for (const auto &region : world.regions) {
    for (auto city : region) {
      assert(city < cities.size() && !used[city]);
      for (unsigned j = 0; j < used.size(); ++j)
        assert(!used[j] || cities[city].standard_minutes != cities[j].standard_minutes ||
               cities[city].season != cities[j].season);
      used[city] = true;
    }
  }
  const auto winter = sys_days{2026y/January/10}.time_since_epoch() / 1s;
  const auto summer = sys_days{2026y/July/10}.time_since_epoch() / 1s;
  assert(cities[10].utc_minutes(winter) == 330 && cities[11].utc_minutes(summer) == 345);
  assert(cities[22].utc_minutes(winter) == 660 && cities[22].utc_minutes(summer) == 600);
  assert(cities[23].utc_minutes(winter) == 630 && cities[23].utc_minutes(summer) == 570);
  assert(cities[24].utc_minutes(winter) == 780 && cities[24].utc_minutes(summer) == 720);

  Tools tools;
  Menu menu;
  menu.page = Menu::World;
  const auto press = [&](Menu::Key key) { assert(tools.key(menu, key, 0, prefs, settings)); };
  const auto select = [&](int n = 0) {
    while (n-- > 0) press(Menu::Select);
    press(Menu::Confirm);
  };
  select(); select(1); select(1);
  assert(!world.date && world.difference);
  select(1); select(3); select();
  assert(tools.screen == Tools::PickCity && tools.world_rows(world) == 5);
  select();
  assert(world.slots[3] == 0 && world.count == 4 && tools.screen == Tools::WorldList);
  select(1); select(3); select(2);
  select(1); select(); select(2);
  assert(world.count == 6 && world.slots[4] == 22 && world.slots[5] == 11);
  assert(tools.world_rows(world) == 6 && !world.set(6, 8));
  select(); select(1); select(1);
  assert(world.slots[0] == 11 && world.slots[1] == 1 && world.slots[5] == 22);
  select(); select(2);
  assert(tools.screen == Tools::ConfirmCity && !rlcd_voice::confirm_display(menu, tools));
  press(Menu::Back);
  assert(world.count == 6 && tools.screen == Tools::CityActions);
  select(); select();
  assert(world.count == 5 && world.slots[0] == 1 && tools.screen == Tools::WorldList);
  select(); select(); select(1); select();
  assert(world.slots[0] == 5 && tools.screen == Tools::WorldList);
  for (unsigned i = 0; i < 6; ++i) world.remove(0);
  assert(world.count == 1 && world.slots[0] == 22);
  select();
  assert(tools.world_rows(world) == 1);
}

static void test_stopwatch_key() {
  using namespace rlcd_tools;
  using namespace rlcd_buttons;
  Tools tools;
  StopwatchKey key;
  const uint64_t base = UINT32_MAX - 20;
  // An entire 40 ms tap can fall between display updates. Bounce must not toggle twice.
  for (unsigned ms = 0; ms <= 250; ms += 5) {
    const bool down = ms == 5 || (ms >= 20 && ms < 60) || (ms >= 135 && ms < 190);
    key.sample(down, base + ms);
  }
  assert(key.count == 2 && key.presses[0] == base + 20 && key.presses[1] == base + 135);
  tools.stopwatch.toggle(key.presses[0]);
  tools.drawn_stopwatch_at = base;
  assert(!tools.stopwatch_refresh(base + 249, false) && tools.stopwatch_refresh(base + 250, false));
  tools.stopwatch_reset_prompt();
  assert(tools.screen == Tools::Closed);
  tools.stopwatch.toggle(key.presses[1]);
  assert(tools.stopwatch.paused() && tools.stopwatch.elapsed(base + 10000) == 115);
  assert(!tools.stopwatch_refresh(base + 800, false) && tools.stopwatch_refresh(base + 800, true));
  Press right;
  const uint32_t held = UINT32_MAX - 20;
  right.begin(false, held, Context::Page);
  assert(!right.reset_requested(held + 800, Context::Page));
  right.reset_on_hold = true;
  assert(!right.reset_requested(held + 649, Context::Page) && !right.reset_requested(held + 700, Context::Ringing));
  assert(right.reset_requested(held + 650, Context::Page));
  Menu menu;
  menu.page = Menu::Stopwatch;
  Prefs prefs;
  ToolSettings settings;
  tools.stopwatch_reset_prompt();
  assert(tools.screen == Tools::Actions && tools.row == 1 && !rlcd_voice::confirm_display(menu, tools));
  assert(tools.key(menu, Menu::Back, base + 810, prefs, settings) && tools.stopwatch.saved == 115);
  tools.stopwatch.toggle(base + 900);
  tools.stopwatch.toggle(base + 3600985);
  assert(tools.stopwatch.saved == 3600200);
  tools.stopwatch_reset_prompt();
  assert(tools.key(menu, Menu::Confirm, base + 3602000, prefs, settings) && !tools.stopwatch.begun);
  tools.stopwatch.toggle(base + 3601990);
  assert(!tools.stopwatch.begun);
  tools.stopwatch.toggle(base + 3602020);
  tools.stopwatch.toggle(base + 3602010);
  assert(tools.stopwatch.running && tools.stopwatch.elapsed(base + 3602010) == 0);
  assert(tools.stopwatch.elapsed(base + 3602070) == 50);
}

static void test_presets() {
  using namespace rlcd_tools;
  using namespace esphome::webclock;
  Menu menu;
  menu.pages_enabled = true;
  menu.page = Menu::Timer;
  Tools tools;
  Prefs prefs;
  ToolSettings settings;
  auto &presets = settings.presets;
  presets.seconds = {0, 6000};
  presets.profiles[0][0] = 0;
  presets.profiles[1][2] = 100;
  presets.selected = 255;
  presets.validate();
  assert(presets.seconds == TimerPresets{}.seconds && presets.selected == 0);
  assert(presets.profiles == TimerPresets{}.profiles);
  uint64_t now = 100;
  const auto press = [&](Menu::Key key) { assert(tools.key(menu, key, now, prefs, settings)); };
  const auto select = [&](int n = 0) {
    while (n-- > 0) press(Menu::Select);
    press(Menu::Confirm);
  };
  select(); select(1); select(1);
  const auto &slots = tools.timers.slots;
  assert(slots[0].clock.seconds(now, 0) == 270 && prefs.duration() == 300);
  now += 1000;
  select(); select(2); select(2);
  assert(slots[0].clock.seconds(now, 0) == 269 && slots[1].clock.seconds(now, 0) == 750);
  select(); select(1); select(3); select();  // Edit the first preset while adding a third timer.
  assert(tools.screen == Tools::EditTimerPreset && tools.duration_draft == 270);
  press(Menu::Select); press(Menu::Back);
  assert(presets.seconds[0] == 270 && tools.screen == Tools::EditPresets);
  select(); select(); select(); select(); select(1);
  assert(tools.screen == Tools::PickPreset && presets.seconds[0] == 271 && !slots[2].used);
  assert(slots[0].preset == 270 && slots[1].preset == 750 && prefs.duration() == 300);
  select();
  assert(slots[2].clock.seconds(now, 0) == 271 && tools.timers.count() == 3);
  assert(tools.finish_timers(now + 269000) && tools.take_alert(false) == Menu::Timer);
  assert(tools.alert_slot == 0 && slots[1].clock.active() && slots[2].clock.active());

  menu.page = Menu::Pomodoro;
  select(); select(1); select(); select(1);
  assert(tools.screen == Tools::EditFocus && tools.focus_draft == presets.profiles[1]);
  select(1); press(Menu::Back);
  assert(presets.profiles[1][0] == 15 && tools.screen == Tools::EditPresets);
  select(); select(9); select(5);
  assert(tools.field == 1 && !tools.focus_draft[0]);  // 00 minutes cannot be saved.
  select(1); select(); select(1); select(9);
  assert(presets.profiles[1][0] == 15 && tools.field == 5);
  select(1);
  assert((presets.profiles[1] == TimerPresets::Minutes{1, 4, 1}));
  assert(tools.screen == Tools::PickPreset && tools.preset_row == 2 && presets.selected == 0);
  select();
  auto &pomodoro = tools.pomodoro;
  assert(presets.selected == 1 && pomodoro.countdown.seconds(now, 0) == 60);
  for (int round = 1; round <= Pomodoro::Rounds; ++round) {
    assert(pomodoro.round == round && pomodoro.stage == Pomodoro::Focus);
    if (round > 1) { select(); select(); }
    now += 60000;
    assert(pomodoro.finish(now) && !pomodoro.ready());
    select(); select();
    const int rest = round == Pomodoro::Rounds ? 60 : 240;
    assert(pomodoro.countdown.seconds(now, 0) == rest);
    now += rest * 1000;
    assert(pomodoro.finish(now));
  }
  assert(pomodoro.ready() && pomodoro.duration() == 60);
  select(); select(); select(); select(1);
  assert(pomodoro.ready() && pomodoro.duration() == 60);
  Tools reboot;
  presets.validate();
  reboot.pomodoro.minutes = presets.profiles[presets.selected];
  assert(reboot.voice_action({.tool = VoiceTool::Pomodoro, .verb = VoiceVerb::Start}, now, prefs).seconds == 60);
  assert(reboot.voice_action({.tool = VoiceTool::Pomodoro, .verb = VoiceVerb::Reset}, now, prefs).seconds == 60);
  assert(reboot.pomodoro.ready() && presets.seconds[0] == 271);
}

static void test_preset_list_changes() {
  using namespace rlcd_tools;
  for (auto page : {Menu::Pomodoro, Menu::Timer}) {
    for (auto screen : {Tools::PickPreset, Tools::EditPresets}) {
      TimerPresets p;
      p.profiles.fill({25, 5, 15});
      p.seconds.fill(300);
      Tools t;
      t.page = page;
      t.screen = screen;
      t.preset_row = t.preset_rows(p) - 1;
      assert(t.reconcile_preset(p));
      p = {};
      t.preset_key(Menu::Confirm, 100, Prefs{}, p);
      assert(t.screen == screen && t.preset_row == 0 && t.pomodoro.ready());
      p.profiles.fill({});
      p.seconds.fill(0);
      t.preset_row = 7;
      assert(!t.reconcile_preset(p) && t.preset_row == 0 && t.preset_rows(p) >= 1);
      t.preset_key(Menu::Confirm, 105, Prefs{}, p);
      assert(t.screen == (screen == Tools::EditPresets
          ? (page == Menu::Timer ? Tools::EditTimerPreset : Tools::EditFocus)
          : (page == Menu::Timer ? Tools::EditDuration : Tools::EditPresets)));
    }
  }
}

static void test_preset_upgrade_and_slots() {
  using namespace rlcd_tools;
  Prefs prefs;
  LegacyToolSettings old;
  old.seconds = {271, 754};
  old.profiles = {{{25, 5, 15}, {40, 7, 15}, {50, 10, 30}}};
  old.selected = 1;
  old.world.slots = {2, 3, 6, 10, 11, 22};
  old.world.count = 6;
  old.world.difference = 1;
  ToolSettings settings;
  settings.restore(prefs, old);
  auto &p = settings.presets;
  assert(p.count(false) == 2 && p.count(true) == 3 && p.seconds[1] == 754);
  assert(p.selected == 1 && p.profiles[1] == old.profiles[1]);
  assert(settings.world.slots == old.world.slots && settings.world.difference);
  for (bool focus : {false, true}) {
    Tools t;
    Menu menu;
    menu.page = focus ? Menu::Pomodoro : Menu::Timer;
    t.pomodoro.minutes = p.profiles[p.selected];
    const auto key = [&](Menu::Key k) { assert(t.key(menu, k, 123, prefs, settings)); };
    const auto pick = [&](int index) {
      for (int i = 0; t.preset_row != index; ++i) { assert(i < 8); key(Menu::Select); }
      key(Menu::Confirm);
    };
    key(Menu::Confirm);
    key(Menu::Select);
    key(Menu::Confirm);
    for (unsigned count = p.count(focus); count < TimerPresets::capacity; ++count) {
      pick(focus ? 0 : t.preset_rows(p) - 1);
      assert(t.screen == Tools::EditPresets && t.preset_rows(p) == count + 1);
      pick(count);
      assert(t.editing_time());
      key(Menu::Select);
      key(Menu::Back);
      assert(p.count(focus) == count);
      pick(count);
      for (int i = 0; i < (focus ? 5 : 3); ++i) key(Menu::Confirm);
      key(Menu::Select);
      key(Menu::Confirm);
      assert(t.screen == Tools::PickPreset && t.preset_row == count + 1 && p.count(focus) == count + 1);
      assert(!t.has_timer_progress());
    }
    pick(focus ? 0 : t.preset_rows(p) - 1);
    assert(t.preset_rows(p) == 6);
    key(Menu::Back);
    pick(6);
    assert(t.screen == Tools::Closed && t.has_timer_progress());
    if (focus) assert(p.selected == 5 && p.profiles[5][2] == 16);
    else assert(t.timers.slots[0].preset == 301 && prefs.duration() == 300);
  }
  settings.world.move(0, 1);
  settings.restore(prefs, old);
  assert(p.count(true) == 6 && p.count(false) == 6 && p.seconds[0] == 271);
  assert(p.selected == 5 && p.profiles[5][2] == 16 && settings.world.slots[0] == 3);
  p.seconds[2] = 6000;
  p.profiles[3][2] = 0;
  p.validate();
  assert(p.count(false) == 2 && p.count(true) == 3 && !p.selected);
}

static void test_parallel_timers() {
  using namespace rlcd_tools;
  using namespace esphome::webclock;
  Tools tools;
  Prefs prefs;
  auto &timers = tools.timers;
  const auto voice = [&](VoiceVerb verb, uint64_t now, uint16_t seconds, uint8_t slot, uint8_t label, bool more = false) {
    return tools.voice_action({.tool=VoiceTool::Timer, .verb=verb, .seconds=seconds, .slot=slot, .label=label,
                               .additional=more}, now, prefs).status == VoiceStatus::Applied;
  };
  assert(voice(VoiceVerb::Start, 0, 2, 0, 1));
  assert(!voice(VoiceVerb::Start, 0, 3, 0, 1));
  assert(voice(VoiceVerb::Start, 0, 3, 0, 3));
  assert(!voice(VoiceVerb::Pause, 500, 0, 0, 0));
  assert(!voice(VoiceVerb::Reset, 500, 0, 0, 0));
  assert(!voice(VoiceVerb::Reset, 500, 0, 0, 4));
  assert(voice(VoiceVerb::Pause, 500, 0, 1, 0));
  assert(voice(VoiceVerb::Resume, 1500, 0, 0, 1));
  assert(!voice(VoiceVerb::Start, 1501, 2, 0, 0));
  assert(voice(VoiceVerb::Start, 2000, 1, 0, 0, true));
  assert(!voice(VoiceVerb::Start, 2000, 4, 0, 0, true));
  assert(!voice(VoiceVerb::Start, 2000, 1, 4, 0));
  assert(!voice(VoiceVerb::Start, 2000, 1, 2, 1));
  assert(timers.count() == 3 && timers.next_row(2) == 0);
  for (const auto &s : timers.slots) assert(s.clock.left(2800) == 200);
  tools.pomodoro.countdown.toggle(2000, 1);
  tools.page = Menu::Timer;
  tools.screen = Tools::ConfirmTimer;
  assert(!tools.finish_timers(2999));
  assert(tools.finish_timers(3400) && tools.screen == Tools::Closed);
  assert(!tools.finish_timers(4000));
  bool sounding = true;
  tools.alert_page = tools.take_alert(false);
  assert(tools.alert_page == Menu::Timer && tools.alert_slot == 0);
  tools.alert_started = 4000;
  tools.sync_alert(sounding, 4000, 0, false);
  assert(tools.alert_page == Menu::Timer && sounding);
  tools.sync_alert(sounding, 4000, 1, false);  // A daily alarm took over in the same tick.
  assert(tools.alert_page == Menu::Clock && sounding);
  tools.alert_page = tools.take_alert(false);
  assert(tools.alert_page == Menu::Timer && tools.alert_slot == 0);
  tools.sync_alert(sounding, 4000, 0, true);  // A server alarm interrupts only the prompt.
  assert(tools.alert_page == Menu::Clock && !sounding);
  for (unsigned i = 0; i < 3; ++i) {
    assert(tools.take_alert(true) == Menu::Clock);
    assert(tools.take_alert(false) == Menu::Timer && tools.alert_slot == i);
  }
  assert(tools.take_alert(false) == Menu::Pomodoro && tools.take_alert(false) == Menu::Clock);
  assert(voice(VoiceVerb::Start, 5000, 3, 2, 0));
  assert(voice(VoiceVerb::Reset, 6000, 0, 0, 3));
  assert(timers.slots[1].clock.phase == Countdown::Ready && timers.slots[0].clock.phase == Countdown::Finished);
  assert(voice(VoiceVerb::Start, 6001, 3, 0, 0, true) == false);
  assert(voice(VoiceVerb::Start, 6002, 5, 0, 3));
  assert(timers.slots[1].duration(prefs) == 5 && prefs.duration() == 300);
}

static void test_phrase_result_layout() {
  for (int hint : {0, 28, 29}) {
    const rlcd_voice::PhraseResultLayout rows{hint + 29 + 44};
    assert(rows.version() > hint + 29 + 41);
    assert(rows.version() + 20 < rows.center() - 32);
    assert(rows.center() + 12 + 20 < rows.status());
    assert(rows.status() + 20 < rows.replay());
    assert(rows.replay() + rows.button_height < rows.save());
    assert(rows.save() + rows.button_height <= 298);
    assert(rows.show_footer(hint == 29) == (hint == 0));
    if (rows.show_footer(hint == 29)) {
      assert(rows.save() + rows.button_height < rows.footer());
      assert(rows.footer() + 20 <= 298);
    }
  }
  for (const std::string unit : {"語", "あ", "W"}) {
    std::string text;
    for (int i = 0; i < 48; ++i) text += unit;
    assert(rlcd_home::message_width<20>(rlcd_home::fit_message<20>(text, 376)) <= 376);
    assert(rlcd_home::message_width<20>(text.substr(0, unit.size() * 16)) <= 376);
  }
}

static void test_background_checks() {
  struct Poller {
    unsigned starts = 0, stops = 0, updates = 0;
    void update() { ++updates; }
    uint32_t period = 60000;
    void start_poller() { ++starts; }
    void stop_poller() { ++stops; }
    void set_update_interval(uint32_t ms) { period = ms; }
    uint32_t get_update_interval() const { return period; }
  } desk, status, display, voice, battery;
  rlcd_power::Background tasks;
  const uint32_t start = UINT32_MAX - 500;
  auto pause = [&](bool value, uint32_t tick, int64_t minute) {
    return tasks.set_paused(value, tick, minute, desk, status, display);
  };
  assert(!pause(false, start, 23) && !tasks.due(start, 23));
  assert(pause(true, start, 23));
  // Idle screen while listening, including paired operation with no Wi-Fi.
  for (auto mode : {rlcd_settings::Local, rlcd_settings::Paired}) {
    assert(rlcd_settings::voice_enabled(mode));
    assert(!rlcd_settings::voice_online(mode, false));
    assert(rlcd_settings::voice_online(mode, true) == (mode == rlcd_settings::Paired));
    tasks.schedule_voice(rlcd_settings::voice_enabled(mode), true, voice);
    tasks.schedule_voice(rlcd_settings::voice_enabled(mode), false, voice);
    assert(tasks.paused && !tasks.voice_paused && !voice.stops);
  }
  assert(!rlcd_settings::voice_enabled(rlcd_settings::Off));
  assert(!rlcd_settings::voice_online(rlcd_settings::Off, true));
  tasks.schedule_voice(false, true, voice);
  assert(!tasks.voice_paused);  // stopping
  tasks.schedule_voice(false, false, voice);
  tasks.schedule_voice(false, false, voice);
  assert(tasks.voice_paused && voice.stops == 1);
  tasks.schedule_voice(true, false, voice);
  assert(tasks.paused && !tasks.voice_paused && voice.updates == 1);
  unsigned checks = 0;
  for (uint32_t ms = 100; ms <= 10000; ms += 100) {
    if (tasks.due(start + ms, 23)) ++checks;
    assert(!pause(true, start + ms, 23));
  }
  assert(checks == 10);
  assert(tasks.due(start + 10100, 24));  // next minute just after a status check
  assert(!tasks.due(start + 10200, 24));
  assert(tasks.due(start + 10300, -1) && tasks.due(start + 10400, 12));
  assert(pause(false, start + 10500, 12));
  assert(!tasks.due(start + 11500, 12) && !pause(false, start + 11500, 12));
  for (auto p : {desk, status, display, voice}) assert(p.starts == 1 && p.stops == 1);

  rlcd_power::set_sample_period(battery, false);
  assert(!battery.stops && !battery.starts);
  rlcd_power::set_sample_period(battery, true);
  rlcd_power::set_sample_period(battery, true);
  assert(battery.period == 300000 && battery.stops == 1 && battery.starts == 1);
  rlcd_power::set_sample_period(battery, false);
  assert(battery.period == 60000 && battery.stops == 2 && battery.starts == 2);
}

static void test_idle_power() {
  rlcd_power::Idle power;
  const uint32_t start = UINT32_MAX - 100;
  assert(power.update(start, true, true) == 16);
  assert(power.update(start + 4999, true, false) == 16);
  assert(power.update(start + 5000, true, false) == 50);
  assert(power.update(start + 29999, true, false) == 50 && !power.paged);
  assert(power.update(start + 30000, true, false) == 100 && power.paged);
  assert(power.update(start + 31000, true, true) == 16 && !power.paged);
  assert(power.update(start + 61000, true, false) == 100 && power.paged);
  assert(power.update(start + 62000, false, false) == 16 && !power.paged);
  assert(power.update(start + 99000, false, false) == 16);

  using esphome::rlcd_panel::PanelMode;
  struct Driver {
    std::string commands;
    void restore_voltages() { commands += 'V'; }
    void low_power_mode() { commands += 'L'; }
    void high_power_mode() { commands += 'H'; }
  };
  for (bool interrupt : {false, true}) {
    Driver driver;
    PanelMode mode;
    mode.tick(driver, false, start);
    assert(!mode.switching() && driver.commands.empty());
    mode.tick(driver, true, start);
    mode.tick(driver, !interrupt, start + 19);
    assert(mode.switching() && driver.commands == "V");
    mode.tick(driver, !interrupt, start + 20);
    mode.tick(driver, !interrupt, start + 119);
    assert(mode.switching() && driver.commands == "VL");
    mode.tick(driver, !interrupt, start + 120);
    if (!interrupt) {
      assert(mode.phase == PanelMode::Low);
      mode.tick(driver, true, start + 3120);
      assert(!mode.switching() && driver.commands == "VL");
    }
    const auto wake = start + (interrupt ? 120 : 3220);
    mode.tick(driver, false, wake);
    mode.tick(driver, false, wake + 299);
    assert(mode.switching() && driver.commands == "VLH");
    mode.tick(driver, false, wake + 300);
    mode.tick(driver, false, wake + 319);
    assert(mode.switching() && driver.commands == "VLHV");
    mode.tick(driver, false, wake + 320);
    assert(!mode.switching() && mode.phase == PanelMode::High);
  }
}

// Make every pixel of every glyph visible to exercise worst-case native bounds.
struct SolidAtlas {
  bool is_on() const { return true; }
  SolidAtlas get_pixel(int, int) const { return {}; }
};

struct IdleRow {
  int badge_right = 0, last = 0;
  void start_clipping(int l, int t, int r, int b) {
    assert(l == 12 && t == 225 && r == 388 && b == 264);
  }
  void filled_rectangle(int x, int y, int w, int h, bool) {
    assert(x >= 12 && x + w <= 388 && y >= 225 && y + h <= 264);
    badge_right = x + w;
  }
  void draw_pixel_at(int x, int y, bool ink) {
    assert(x >= 12 && x < 388 && y >= 225 && y < 264);
    if (ink) {
      assert(x >= badge_right);
      last = std::max(last, x);
    } else assert(x < badge_right);
  }
  void end_clipping() {}
};

static void test_idle_ticker() {
  using namespace esphome::webclock;
  using namespace rlcd_home;
  using deskclock::Language;
  deskclock::DisplayPrefs prefs;
  prefs.time_style = deskclock::DisplayPrefs::H12;
  const uint32_t start = UINT32_MAX - 100;
  for (auto lang : {Language::TraditionalChinese, Language::English, Language::Japanese}) {
    DeskTicker data;
    data.transition = DeskTicker::Up;
    data.message_seconds = 10;
    data.messages.push_back({DeskMessage::Reminder, "23:59", "OK"});
    Carousel c;
    assert(c.update(data, 1, prefs, lang, start));
    assert(c.y == 45);
    assert(c.update(data, 1, prefs, lang, start, true));
    assert(c.y == 0 && c.line("OK") == "OK");
    assert(!c.page_due(start + 60000));
    assert(!c.update(data, 1, prefs, lang, start + 60000, true));
    DeskTicker full_row;
    full_row.messages.push_back({DeskMessage::Reminder, "", "一二三四五六七八九十甲乙    "});
    Carousel exact;
    assert(exact.update(full_row, 1, prefs, lang, start, true));
    assert(exact.text_width == 360 && !exact.update(full_row, 1, prefs, lang, start + 3000, true));
    for (const char *sample : {"很長的行事曆提醒測試", "This is a long alarm message. ",
                               "明日は予定があります。", "WWWWWWWWWWWWWWWWWWWW"}) {
      std::string text;
      while (text.size() + std::string_view(sample).size() <= 2042) text += sample;
      data.messages[0].text = text;
      data.messages.resize(1);
      data.messages.push_back({DeskMessage::Reminder, "", "next"});
      uint32_t now = start;
      Carousel pages;
      std::string reconstructed;
      do {
        assert(pages.update(data, 2, prefs, lang, now, true));
        if (pages.current != 0) break;
        const auto piece = pages.line(text);
        assert(!piece.empty() && !pages.time.empty());
        assert((static_cast<uint8_t>(piece.front()) & 0xc0) != 0x80);
        assert(piece.front() != ' ' && piece.back() != ' ');
        reconstructed.append(text, pages.first, pages.end - pages.first);
        const int width = message_width(pages.time) + 24 + message_width<30>(piece);
        assert(width == pages.text_width && 12 + pages.x + width <= 388 && pages.x >= 0 && pages.y == 0);
        IdleRow row;
        draw_message(row, SolidAtlas{}, pages, text, true, false);
        assert(row.last == 12 + pages.x + width - 1);
        assert(!pages.update(data, 2, prefs, lang, now + 2999, true));
        assert(!pages.page_due(now + 2999) && pages.page_due(now + 3000));
        now += 3000;
      } while (reconstructed.size() <= text.size());
      assert(reconstructed == text && pages.current == 1 && pages.line("next") == "next");
      assert(pages.update(data, 2, prefs, lang, now + 3000, true) && pages.first == 0);
      assert(pages.update(data, 2, prefs, lang, now + 6000, true) && pages.first > 0);
      assert(pages.update(data, 2, prefs, lang, now + 6001) && pages.line(text) == text && pages.y == 45);
      assert(pages.update(DeskTicker{}, 3, prefs, lang, now + 7000, true) && pages.visible.empty());
      assert(!pages.page_due(now + 12000));
    }
  }
}

static void test_face_layout() {
  using namespace rlcd_home;
  FacePrefs p;
  for (int hints : {0, 24, 28, 29, 38, 52, 66}) for (bool first : {false, true})
    for (int sizes : {0, 1, 2}) for (int status : {0, 27, 28, 38, 49}) {
      p.date_first = first;
      p.sizes = sizes;
      p.alarm = 3;
      const int large = p.alarm_height(29 + hints, true, true);
      Layout tight(p, 29 + hints, true, true, true, large + 6);
      assert(tight.time.height >= large && tight.date.height >= large);
      Layout full(p, 29 + hints, true, true, true, status);
      Layout empty(p, 29 + hints, true, true, false, status);
      assert(empty.time.height == full.time.height + 27);
      assert(empty.date.height == full.date.height + 27);
      for (auto l : {full, empty}) {
        const auto &a = first ? l.date : l.time;
        const auto &b = first ? l.time : l.date;
        assert(a.top >= 29 + hints && a.top + a.height < b.top);
        assert(a.height >= 18 && b.height >= 18 && b.top + b.height < l.status.top);
        assert(l.status.top + l.status.height <= 279);
      }
    }
  assert(!p.pages(false) && p.pages(true));
  p.motion = FacePrefs::Scroll;
  assert(!p.pages(true) && !p.can_rest(true) && p.can_rest(false));
  p.motion = FacePrefs::Pages;
  assert(p.pages(false) && p.can_rest(true));
  rlcd_tools::AlarmMenu edit;
  assert(!edit.blink(0, 2, false) && !edit.blink(1049, 2, false));
  assert(edit.blink(1050, 2, false) && edit.blink_off);
  assert(edit.blink(1200, 2, false) && !edit.blink_off);
  assert(edit.blink(2250, 2, false) && edit.blink(2260, 3, false) && !edit.blink_off);
  rlcd_muse::IdleReturn window;
  assert(!window.elapsed(true, UINT32_MAX - 400, 5));
  assert(!window.elapsed(true, 61000, 5));
  assert(!window.elapsed(true, 300000, 5, true));
  assert(!window.elapsed(true, 599999, 5));
  assert(window.elapsed(true, 600000, 5));
  assert(!window.elapsed(true, 600000, 0));
  struct Bounds {
    int top, bottom = 0;
    void draw_pixel_at(int x, int y, int c) { filled_rectangle(x, y, 1, 1, c); }
    void filled_rectangle(int x, int y, int w, int h, int) {
      assert(w > 0 && h > 0);
      assert(x >= 0 && x + w <= rlcd_muse::ReplyView::left && y >= top && y + h <= 240);
      bottom = std::max(bottom, y + h);
    }
    void filled_circle(int x, int y, int r, int c) { filled_rectangle(x-r, y-r, 2*r+1, 2*r+1, c); }
    void circle(int x, int y, int r, int c) { filled_circle(x, y, r, c); }
    void line(int x, int y, int u, int v, int c) {
      filled_rectangle(x,y,1,1,c);
      filled_rectangle(u,v,1,1,c);
    }
  };
  struct Sheet {
    int width, height;
    struct Pixel { bool is_on() const { return true; } };
    Pixel get_pixel(int x, int y) const {
      assert(x >= 0 && x < width && y >= 0 && y < height);
      return {};
    }
  };
  using rlcd_muse::Avatar;
  enum class Face { Idle, Listening, Thinking, Speaking, Error };
  static_assert(rlcd_muse::avatar_at(0) == Avatar::Fish);
  static_assert(rlcd_muse::avatar_at(255) == Avatar::Fish);
  static_assert(rlcd_muse::avatar_count == 6);
  rlcd_muse::SwimCycle swim;
  assert(rlcd_muse::avatar_frame(Avatar::Fish, Face::Idle, 0, swim, false) == 0);
  assert(swim.advance(159, false) == 0);
  assert(swim.advance(160, false) == 1);
  assert(swim.advance(799, true) == 1);
  assert(swim.advance(800, true) == 2);
  assert(swim.advance(5000, false) == 3);
  for (unsigned n = 1; n <= 109; ++n) assert(swim.advance(5000 + 160 * n, false) == (3 + n) % 112);
  assert(swim.advance(UINT32_MAX - 80, false) == 1 && swim.advance(79, false) == 2);
  for (auto lang : {deskclock::Language::English, deskclock::Language::TraditionalChinese,
                    deskclock::Language::Japanese}) {
    const char *status = lang == deskclock::Language::English ? "In use" : "使用中";
    for (size_t i = 0; i < rlcd_muse::avatar_count; ++i) {
      const auto label = std::string(1, char('A' + i)) + "  " + rlcd_muse::avatar_name(rlcd_muse::avatar_at(i), lang);
      assert(110 + rlcd_home::message_width<20>(label) + 8 <= 376 - rlcd_home::message_width<17>(status));
    }
  }
  for (int hint : {0, 24, 28, 38, 52, 66}) {
    for (size_t i = 0; i < rlcd_muse::avatar_count; ++i) {
      const auto avatar = rlcd_muse::avatar_at(i);
      for (auto face : {Face::Idle, Face::Listening, Face::Speaking, Face::Thinking, Face::Error})
        for (unsigned frame = 0; frame < (avatar == Avatar::Fish ? rlcd_muse::swim_frames : 4); ++frame) {
          Bounds bounds{rlcd_muse::ReplyView::top(hint)};
          rlcd_muse::draw_companion(bounds, Sheet{2464, 1280}, Sheet{2200, 752}, avatar,
                                    bounds.top, face, frame, 1, 0);
          assert(bounds.bottom > bounds.top);
          if (avatar == Avatar::Bunny) assert(bounds.bottom == 240);
        }
    }
  }
  for (int hint : {0, 24, 28, 38, 52, 66}) {
    const int top = rlcd_muse::ReplyView::top(hint);
    const int step = std::min(31, (277 - top) / 6);
    assert(step - 3 > 16 && top + 5 * step + 16 <= 277);
    for (auto label : {"BLE on, waiting for phone", "BLE pairing GATT failed (12345)",
                       "4294967s  Refresh HTTP 401", "4294967s  BLE pairing init failed (-1)"})
      assert(rlcd_home::message_width<16>(label) <= 360);
  }
  assert(muse_classify_failure(MUSE_LOOKUP_REVOKED, "token timeout") == MUSE_LOOKUP_REVOKED);
  assert(muse_classify_failure(MUSE_LOOKUP_SAVE, "HTTP") == MUSE_LOOKUP_SAVE);
  assert(muse_classify_failure(MUSE_LOOKUP_OK, "Socket timeout") == MUSE_CHAT_TIMEOUT);
  assert(muse_classify_failure(MUSE_LOOKUP_OK, "clock check failed") == MUSE_CHAT_CLOCK);
  assert(muse_classify_failure(MUSE_LOOKUP_OK, "unreachable") == MUSE_CHAT_SERVICE);
  assert(muse_classify_failure(MUSE_LOOKUP_OK, "Can't reach chat.example") == MUSE_CHAT_TLS);
  const char *tls = "Can't reach clock.example";
  assert(muse_classify_failure(MUSE_LOOKUP_DENIED, tls) == MUSE_LOOKUP_DENIED);
  assert(muse_classify_failure(MUSE_LOOKUP_OK, "Can't reach Muse's server") == MUSE_CHAT_SERVICE);
  assert(std::string(rlcd_muse::diagnostic(muse_classify_failure(MUSE_LOOKUP_OK, tls)).event) == "Chat TLS failed");
  for (auto issue : {MUSE_TURN_TIMEOUT, MUSE_TURN_START, MUSE_TURN_AUDIO, MUSE_TURN_FAILED})
    assert(rlcd_muse::diagnostic(issue).event);
  for (auto call : {MUSE_CALL_LIVE, MUSE_CALL_IDLE, MUSE_CALL_STARTING, MUSE_CALL_CONNECTING})
    assert(!rlcd_muse::call_diagnostic(call).event);
  for (auto call : {MUSE_CALL_NO_PHONE, MUSE_CALL_NO_CLIENT, MUSE_CALL_SETUP, MUSE_CALL_TIMEOUT, MUSE_CALL_FAILED})
    assert(rlcd_muse::call_diagnostic(call).event);
  rlcd_muse::Console console;
  for (int i = 0; i <= 5; ++i) console.add(i * 1000, "Text ready");
  assert(console.lines.front() == "5s  Text ready" && console.lines.back() == "1s  Text ready");
  rlcd_muse::ReplyView view;
  view.set("一二三四五六七八九十十一二", false, 0);
  assert(view.line(0) == "一二三四五六七八九十十一" && view.line(1) == "二");
}

int main() {
  test_face_layout();
  test_background_checks();
  test_idle_power();
  test_idle_ticker();
  using deskclock::Language;
  for (auto lang : {Language::English, Language::TraditionalChinese, Language::Japanese}) {
    const std::string settings = rlcd_tools::title(deskclock::Menu::Settings, lang);
    const std::string language = rlcd_tools::language_title(lang);
    assert(settings == rlcd_tools::localized(lang, "Device settings", "裝置設定", "端末設定"));
    assert(language.find("Language") != std::string::npos);
    assert((language == "Language") == (lang == Language::English));
    assert(rlcd_home::message_width<24>(settings) <= 345);
    assert(rlcd_home::message_width<24>(language) <= 345);
  }
  for (int header : {29, 57, 58, 86}) {
    const rlcd_tools::ServiceRows rows{header};
    assert(rows.top(0) > header + 41 && rows.top(6) + 20 <= 300);
    for (int i = 1; i < 7; ++i) assert(rows.top(i) - rows.top(i - 1) >= 23);
  }
  {
    rlcd_calendar::MemoScroll scroll;
    scroll.begin(true, 0, 0, 0);
    const int width = rlcd_home::message_width<20>(std::string(272, 'W'));
    assert(scroll.offset(width, 376, 0) == 0);
    assert(scroll.advance(250 * (4 + (width - 376 + 9) / 10)));
    assert(scroll.offset(width, 376, 0) == width - 376);
    scroll.begin(false, 0, 1, 0);
    assert(!scroll.advance(2));
  }
  test_display_controls();
  test_desk_alarm_session();
  test_phrase_result_layout();
  test_local_settings();
  test_audio_power();
  test_voice_navigation();
  test_timer_buttons();
  test_world_clock();
  test_stopwatch_key();
  test_presets();
  test_preset_list_changes();
  test_preset_upgrade_and_slots();
  test_parallel_timers();
  using namespace rlcd_tools;
  using namespace std::chrono;
  using esphome::webclock::DeskTicker;
  using rlcd_buttons::action;
  using rlcd_buttons::Action;
  using rlcd_buttons::Context;
  using rlcd_buttons::Gesture;
  assert(action(Context::MusePage, Gesture::BootTap) == Action::Select);
  assert(action(Context::MusePage, Gesture::KeyTap) == Action::Confirm);
  assert(action(Context::MusePage, Gesture::KeyHold) == Action::None);
  assert(action(Context::Menu, Gesture::KeyHold) == Action::Back);
  Tools about;
  for (auto exit : {Menu::Confirm, Menu::Back}) {
    about.row = 0;
    about.screen = Tools::About;
    for (size_t i = 0; i < std::size(support_links); ++i) {
      assert(about.row == i && about.screen == Tools::About);
      const std::string_view url = support_links[i].url;
      assert(url.starts_with("https://") && url.size() <= 84);  // QR version 5, ECC M
      about.about_key(Menu::Select);
    }
    assert(about.row == 0);
    about.about_key(exit);
    assert(about.screen == Tools::SystemSettings && about.row == Tools::AboutEntry);
  }
  assert(action(Context::MuseMenu, Gesture::KeyTap) == Action::Select);
  assert(action(Context::MuseBackOnly, Gesture::BootTap) == Action::None);
  assert(action(Context::MuseConfirmBack, Gesture::BootTap) == Action::Confirm);
  for (const auto context : {Context::MusePage, Context::MuseMenu, Context::MuseConfirmBack, Context::MuseBackOnly}) {
    rlcd_buttons::Press press;
    press.begin(false, 0, context);
    assert(press.release(100, true, context) == Gesture::None);
    press.begin(true, 110, context);
    assert(press.release(210, true, context) == Gesture::BootTap);
  }
  rlcd_buttons::Press hidden_key;
  hidden_key.begin(false, 0, Context::MuseMenu);
  assert(hidden_key.release(100, false, Context::MuseMenu) == Gesture::None);
  hidden_key.begin(false, 0, Context::MuseMenu);
  assert(hidden_key.release(700, false, Context::MuseMenu) == Gesture::KeyHold);
  for (const auto context : {Context::Menu, Context::Settings, Context::BackOnly, Context::Adjust, Context::MuseMenu,
                             Context::PairingGuide, Context::PairingReview, Context::ConfirmBack, Context::VoiceGuide}) {
    hidden_key.begin(false, 0, context);
    assert(hidden_key.release(650, false, context) == Gesture::KeyHold);
    assert(hidden_key.release(651, false, context) == Gesture::None);
    hidden_key.begin(false, 0, context);
    assert(action(context, hidden_key.release(649, false, context)) == Action::None);
  }
  for (const auto context : {Context::Page, Context::SinglePage, Context::MusePage, Context::Unavailable,
                             Context::Ringing}) {
    hidden_key.begin(false, 0, context);
    assert(hidden_key.release(800, false, context) == Gesture::None);
  }
  for (uint32_t start : {0u, 125u, 250u, UINT32_MAX - 400}) {
    hidden_key.begin(true, start, Context::Settings);
    assert(action(Context::Settings, hidden_key.release(start + 75, false, Context::Settings)) == Action::Select);
    assert(hidden_key.release(start + 76, false, Context::Settings) == Gesture::None);
  }
  hidden_key.begin(true, UINT32_MAX - 400, Context::Menu);
  assert(hidden_key.release(248, false, Context::Menu) == Gesture::KeyTap);
  hidden_key.begin(true, UINT32_MAX - 400, Context::Menu);
  assert(hidden_key.release(249, false, Context::Menu) == Gesture::KeyHold);
  hidden_key.begin(true, UINT32_MAX - 400, Context::Menu);
  assert(hidden_key.release(250, false, Context::Ringing) == Gesture::None);
  hidden_key.begin(false, 0, Context::Menu);
  assert(hidden_key.release(700, true, Context::Menu) == Gesture::None);
  using Radio = rlcd_muse::PageWifi;
  Radio radio;
  assert(radio.update(true, false, true, true) == Radio::Keep);    // provisioning
  assert(radio.update(true, false, true, false) == Radio::Start);
  assert(radio.update(true, false, false, false) == Radio::Keep);
  assert(radio.update(false, false, false, true) == Radio::Keep);
  assert(radio.update(false, false, false, false) == Radio::Stop);
  assert(radio.update(false, false, false, false) == Radio::Keep);
  assert(radio.update(true, false, true, false) == Radio::Start);
  assert(radio.update(false, true, false, false) == Radio::Keep); // now enabled globally
  assert(radio.update(true, true, false, false) == Radio::Keep);
  assert(radio.update(false, true, false, false) == Radio::Keep);
  rlcd_muse::IdleReturn auto_return;
  assert(!auto_return.elapsed(true, 0, 30));
  assert(!auto_return.elapsed(true, 1799999, 30));
  assert(auto_return.elapsed(true, 1800000, 30));
  auto_return.touch(1800000);
  assert(!auto_return.elapsed(true, 1859999, 1));
  assert(auto_return.elapsed(true, 1860000, 1));
  assert(!auto_return.elapsed(true, 1860000, 0));
  assert(!auto_return.elapsed(false, 1860000, 1));
  assert(!auto_return.elapsed(true, UINT32_MAX - 59998, 1));
  assert(auto_return.elapsed(true, 1, 1));  // millis() rollover
  assert(rlcd_muse::IdleReturn::next_minutes(30) == 60);
  assert(rlcd_muse::IdleReturn::next_minutes(60) == 0);
  assert(rlcd_muse::IdleReturn::next_minutes(0) == 1);
  using Link = rlcd_muse::LinkPrompt;
  Link link;
  link.update(true, 0);
  assert(link.state() == Link::Checking);
  link.update(true, 3000);
  assert(link.state() == Link::Connected);
  link.update(false, 4000);
  link.update(true, 5200);
  assert(link.state() == Link::Connected);
  link.update(false, 6000);
  link.update(false, 8999);
  assert(link.state() == Link::Connected);
  link.update(false, 9000);
  assert(link.state() == Link::Offline);
  link.update(true, 9100);
  link.update(false, 9500);
  link.update(true, 10000);
  link.update(true, 14999);
  assert(link.state() == Link::Offline);
  link.update(true, 15000);
  assert(link.state() == Link::Connected);
  link.show_offline(16000);
  assert(link.state() == Link::Offline);
  link.update(true, 21999);
  assert(link.state() == Link::Offline);
  link.update(true, 22000);
  assert(link.state() == Link::Connected);
  for (auto text : {"Voice off", "語音已停用", "音声オフ"})
    assert(rlcd_home::message_width<22>(text) <= 360);
  for (auto text : {"Enable in Voice settings", "請在語音設定開啟語音功能", "音声設定でオンにしてください"})
    assert(rlcd_home::message_width<18>(text) <= 360);
  for (int hints : {0, 24, 38, 66}) {
    const int top = rlcd_muse::ReplyView::top(hints);
    assert(top + 14 > hints + 29 + 41 && top + 14 + 22 < top + 53 && top + 53 + 18 < 277);
  }
  rlcd_muse::ReplyView reply;
  reply.set("桌鐘已收到回覆。", false, 100);
  assert(reply.count() == 1 && reply.offset(5000, 140) == 0);
  const std::string paragraph = "繁體中文回覆留在桌鐘上，長文字會慢慢往上捲動。";
  reply.set(paragraph.c_str(), false, 100);
  const auto paragraph_lines = reply.count();
  const std::string long_reply = paragraph + "\n\n" + paragraph + paragraph + paragraph + paragraph;
  reply.clear();
  reply.set(long_reply.c_str(), false, 100);
  assert(reply.line(paragraph_lines).empty());
  const int overflow = reply.height() - 140;
  assert(overflow > 0 && reply.offset(2250, 140) == 0 && reply.offset(3800, 140) > 0);
  const int travel = rlcd_muse::ReplyView::ms_per_pixel * overflow;
  assert(reply.offset(2310 + travel, 140) == overflow);
  assert(reply.offset(5500 + travel, 140) == 0);
  for (size_t i = 0; i < reply.count(); ++i)
    assert(rlcd_home::message_width<rlcd_muse::ReplyView::font_size>(reply.line(i)) <=
           rlcd_muse::ReplyView::right - rlcd_muse::ReplyView::left);
  using namespace esphome::webclock;
  AlarmChangeNotice notice;
  assert(!notice.show(0));
  notice.trigger();
  assert(!notice.expire(6000));  // The clock page has not drawn this notice yet.
  assert(notice.show(6000) && notice.show(10999));
  assert(!notice.expire(10999) && notice.expire(11000));
  assert(!notice.show(11000) && !notice.expire(12000));
  notice.trigger();
  assert(notice.show(UINT32_MAX - 2000) && notice.show(2998));
  assert(notice.expire(2999));
  constexpr int64_t day_start = 172800 - 28800;
  constexpr int64_t remote_at = day_start + 360 * 60;
  constexpr int64_t local_at = day_start + 420 * 60;
  const auto no_alarm = next_desk_alarm(420, 0, 0, day_start, {});
  assert(!no_alarm.stamp && no_alarm.name.empty());
  const auto first_alarm = next_desk_alarm(1440 + 420, 0, 0, day_start, {remote_at, "App alarm"});
  assert(first_alarm.stamp == remote_at && first_alarm.name == "App alarm");
  const auto second_alarm = next_desk_alarm(1440 + 420, 0, 0, first_alarm.stamp + 1, {local_at + 60, "App alarm"});
  assert(second_alarm.stamp == local_at && second_alarm.name.empty());
  const auto same_alarm = next_desk_alarm(1440 + 420, 0, 0, day_start, {local_at, "App alarm"});
  assert(same_alarm.stamp == local_at && same_alarm.name == "App alarm");
  assert(next_desk_alarm(1440 + 420, local_at / 60, 0, day_start, {}).stamp == local_at + 86400);
  assert(next_desk_alarm(1440 + 420, 0, local_at / 60, local_at - 2, {}).stamp == local_at + 86400);
  assert(next_desk_alarm(1440 + 420, 0, local_at / 60, local_at - 86400, {}).stamp == local_at - 86400);
  assert(!next_desk_alarm(1440 + 420, 0, 0, 0, {}).stamp);
  int server_skip_minute = 0;
  esphome::webclock::DeskAlarm daily;
  daily.value = 1440 + 420;
  esphome::webclock::apply_ack(daily, {daily, {daily.value, int(local_at / 60 + 1440)}, int(local_at / 60)},
                              server_skip_minute);
  assert(server_skip_minute == local_at / 60);
  assert(next_desk_alarm(daily.value, daily.skip, local_at / 60 + 1440, day_start, {}, server_skip_minute).stamp ==
         local_at + 2 * 86400);
  const esphome::webclock::DeskConsumedSkip consumed{daily.binding, daily.generation, server_skip_minute};
  assert(consumed.for_alarm(daily) == server_skip_minute);
  daily.base = -2;
  assert(!consumed.for_alarm(daily));
  daily.save(daily.value);
  assert(!consumed.for_alarm(daily));
  AlarmMenu remote_menu;
  std::vector<AlarmItem> rows{{"morning", "", 420, true}, {"evening", "", 600, true}};
  remote_menu.selected = "morning";
  assert(remote_menu.index(rows) == 0);
  std::reverse(rows.begin(), rows.end());
  assert(remote_menu.index(rows) == 1);
  rows.pop_back();
  assert(remote_menu.index(rows) == rows.size());
  Tools voice_clock;
  Prefs voice_prefs;
  VoiceCommand command{.tool = VoiceTool::Timer, .verb = VoiceVerb::Start, .seconds = 210};
  const auto started = voice_clock.voice_action(command, 0, voice_prefs);
  assert(started.status == VoiceStatus::Applied && started.seconds == 210 && voice_prefs.duration() == 300);
  assert(voice_clock.voice_action(command, 1000, voice_prefs).status == VoiceStatus::InvalidState);
  command.verb = VoiceVerb::Pause;
  command.seconds = 0;
  assert(voice_clock.voice_action(command, 2000, voice_prefs).seconds == 208);
  command.verb = VoiceVerb::Resume;
  assert(voice_clock.voice_action(command, 4000, voice_prefs).seconds == 208);
  command.verb = VoiceVerb::Status;
  assert(voice_clock.voice_action(command, 5000, voice_prefs).seconds == 207);
  command = {.tool = VoiceTool::Pomodoro, .verb = VoiceVerb::Start};
  auto segment = voice_clock.voice_action(command, 0, voice_prefs);
  assert(segment.seconds == 1500 && segment.round == 1 && std::string_view(segment.stage) == "focus");
  command = {.tool = VoiceTool::Stopwatch, .verb = VoiceVerb::Start};
  assert(voice_clock.voice_action(command, 0, voice_prefs).status == VoiceStatus::Applied);
  command.verb = VoiceVerb::Pause;
  assert(voice_clock.voice_action(command, 0, voice_prefs).status == VoiceStatus::Applied);
  command.verb = VoiceVerb::Resume;
  assert(voice_clock.voice_action(command, 0, voice_prefs).status == VoiceStatus::Applied);
  assert(VoiceSoundState::match(VoiceSound::Prompt, VoiceSound::Timer));
  assert(!VoiceSoundState::match(VoiceSound::Prompt, VoiceSound::Alarm));
  assert((VoiceSoundState{.local = VoiceSound::Timer, .server = true}.sources() == "alarm,timer"));
  const VoiceSoundState ringing{.local = VoiceSound::Alarm, .local_start = 1000};
  const VoiceSoundState next_ring{.local = VoiceSound::Alarm, .local_start = 2000};
  assert(!ringing.pause_after_wake(ringing, 1100, 0));
  assert(ringing.pause_after_wake(ringing, 5099, 5100));
  assert(!ringing.pause_after_wake(ringing, 5100, 5100));
  assert(!VoiceSoundState{}.pause_after_wake(ringing, 2000, 5100));
  assert(!next_ring.pause_after_wake(ringing, 2000, 5100));
  assert(voice_manifest().find("timer.start@1") != std::string::npos);
  assert(voice_manifest().find("sound.stop@1") != std::string::npos);
  const auto manifest = voice_manifest();
  for (const auto action : {"display.next@1", "display.confirm@1", "display.show_page@1", "clock.speak_time@1",
                            "alarm.create@1", "calendar.create@1", "reminder.create@1", "feedback.show@1"})
    assert(manifest.find(action) != std::string::npos);
  assert(!voice_supported(VoiceTool::Display, VoiceVerb::Start));
  assert(!voice_supported(VoiceTool::Clock, VoiceVerb::Stop));
  assert(!voice_supported(VoiceTool::Timer, VoiceVerb::Confirm));
  assert(remote_voice_fresh(2000, 501, 1'800'000'000'000, 1'800'000'010'000));
  assert(!remote_voice_fresh(2000, 500, 1'800'000'000'000, 1'800'000'010'000));
  assert(!remote_voice_fresh(2000, 501, 1'800'000'010'000, 1'800'000'010'000));
  assert(!remote_voice_fresh(2000, 501, 0, 1'800'000'010'000));
  assert(voice_feedback_current(1, 1, 1000, 1001));
  assert(!voice_feedback_current(1, 2, 1000, 1001));
  assert(!voice_feedback_current(1, 1, 1001, 1001));
  std::array<uint8_t, 3200> signal{};
  assert(voice_activity_bytes(signal.data(), signal.size()) == 0);
  for (size_t i = 0; i < signal.size(); i += 2) { signal[i] = 0x00; signal[i + 1] = 0x08; }
  assert(voice_activity_bytes(signal.data(), signal.size()) == 0);
  for (size_t i = 1; i < signal.size(); i += 2) signal[i] = i % 4 < 2 ? 0x08 : 0xf8;
  assert(voice_activity_bytes(signal.data(), signal.size()) == 0);
  for (size_t i = 1; i < signal.size(); i += 2) signal[i] = i % 64 < 32 ? 0x08 : 0xf8;
  assert(voice_activity_bytes(signal.data(), signal.size()) == signal.size());
  assert(signal.size() < voice_min_active_bytes);
  Menu voice_menu;
  const auto show_page = [&](VoicePage page) {
    const VoiceCommand show{.tool = VoiceTool::Display, .verb = VoiceVerb::ShowPage, .page = page};
    return rlcd_voice::page_action(voice_menu, voice_clock, show, 0, voice_prefs).status == VoiceStatus::Applied;
  };
  assert(show_page(VoicePage::Calendar) && voice_menu.page == Menu::Week);
  assert(show_page(VoicePage::Alarm) && voice_menu.page == Menu::NextAlarms);
  assert(rlcd_voice::confirm_display(voice_menu, voice_clock));
  assert(show_page(VoicePage::Voice));
  using Tools = rlcd_tools::Tools;
  assert(voice_menu.page == Menu::Settings && voice_menu.item == Menu::VoiceSettings);
  assert(voice_clock.screen == Tools::VoiceSettings && voice_clock.row == 0);
  assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
  assert(voice_clock.row == Tools::VoiceModeEntry);
  uint8_t mode = rlcd_settings::Paired;
  for (auto key : {Menu::Back, Menu::Confirm}) {
    voice_clock.voice_key(Menu::Confirm, 0, false);
    assert(voice_clock.screen == Tools::VoiceMode && voice_clock.voice_screen());
    assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
    voice_clock.field = mode;
    rlcd_settings::voice_mode_key(voice_clock, Menu::Select, mode);
    assert(voice_clock.field == rlcd_settings::Off && mode == rlcd_settings::Paired);
    rlcd_settings::voice_mode_key(voice_clock, key, mode);
    assert(voice_clock.screen == Tools::VoiceSettings);
    assert(mode == (key == Menu::Confirm ? rlcd_settings::Off : rlcd_settings::Paired));
  }
  for (auto next : {rlcd_settings::Local, rlcd_settings::Paired}) {
    voice_clock.voice_key(Menu::Confirm, 0, false);
    rlcd_settings::voice_mode_key(voice_clock, Menu::Select, mode);
    rlcd_settings::voice_mode_key(voice_clock, Menu::Confirm, mode);
    assert(mode == next);
  }
  const auto zh = deskclock::Language::TraditionalChinese;
  assert(std::string(rlcd_settings::wake_label(zh, rlcd_settings::Off)) == "停用");
  assert(std::string(rlcd_settings::phrase_name(zh, false, false)) == "Hey Jarvis");
  assert(std::string(rlcd_settings::phrase_name(zh, true, false)) == "Stop");
  assert(std::string(rlcd_settings::phrase_name(zh, false, true)) == "自訂喚醒詞");
  assert(std::string(rlcd_settings::phrase_name(zh, true, true)) == "自訂停鈴詞");
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(voice_clock.row == Tools::TrainingEntry && Tools::TrainingEntry == Tools::VoiceModeEntry + 1);
  voice_clock.voice_key(Menu::Confirm, 0, false);
  assert(voice_clock.screen == Tools::VoiceTrainingMenu && voice_clock.voice_screen() && !voice_clock.voice_hints());
  assert(voice_clock.voice_keys_ready());
  for (auto row : {Tools::WakePhraseEntry, Tools::StopPhraseEntry}) {
    assert(voice_clock.row == size_t(row) && !rlcd_voice::confirm_display(voice_menu, voice_clock));
    voice_clock.voice_key(Menu::Confirm, 0, false);
    assert(voice_clock.screen == Tools::VoicePhrase && voice_clock.voice_screen() && !voice_clock.voice_hints());
    assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
    voice_clock.screen = Tools::VoiceTrainingMenu;
    voice_clock.voice_key(Menu::Select, 0, false);
  }
  assert(voice_clock.row == Tools::ServerTrainingEntry);
  voice_clock.voice_key(Menu::Confirm, 0, false);
  assert(voice_clock.voice_screen() && voice_clock.screen == Tools::VoiceTraining && voice_clock.voice_hints());
  assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
  voice_clock.voice_key(Menu::Back, 0, false);
  assert(voice_clock.screen == Tools::VoiceTrainingMenu && voice_clock.row == Tools::ServerTrainingEntry);
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(voice_clock.row == Tools::ReceiveTrainingEntry);
  rlcd_buttons::Press result_key;
  const auto menu_review = rlcd_display::review_id(voice_clock, false);
  assert(menu_review);
  rlcd_voice::begin_button(result_key, Context::Menu, 100, voice_clock, menu_review, UINT32_MAX);
  assert(!result_key.down);
  voice_clock.voice_key(Menu::Confirm, 0, false);
  assert(voice_clock.screen == Tools::VoicePhrase && !voice_clock.voice_hints());
  for (auto controls : {Context::Menu, Context::BackOnly, Context::ConfirmBack}) {
    const auto result = rlcd_display::review_id(voice_clock, true, 3, 0);
    assert(result != menu_review);
    rlcd_voice::begin_button(result_key, controls, 100, voice_clock, result, UINT32_MAX);
    rlcd_buttons::hints_visible = true;
    assert(result_key.release(900, false, controls, true) == Gesture::None);
    auto sent = rlcd_display::hint_id(controls, menu_review);
    rlcd_voice::begin_button(result_key, controls, 950, voice_clock, result, sent);
    assert(!result_key.down);
    sent = rlcd_display::hint_id(controls, rlcd_display::review_id(voice_clock, true, 3, 1));
    rlcd_voice::begin_button(result_key, controls, 980, voice_clock, result, sent);
    assert(!result_key.down);
    sent = rlcd_display::hint_id(controls, result);
    rlcd_voice::begin_button(result_key, controls, 1000, voice_clock, result, sent);
    assert(rlcd_voice::release_button(result_key, 1100, true, controls, false, result, sent) == Gesture::BootTap);
    rlcd_voice::begin_button(result_key, controls, 1120, voice_clock, result, sent);
    const auto changed = rlcd_display::review_id(voice_clock, true, 3, 1);
    assert(rlcd_voice::release_button(result_key, 1180, true, controls, false, changed, sent) == Gesture::None);
    rlcd_voice::begin_button(result_key, controls, 1200, voice_clock, result, sent);
    assert(rlcd_voice::release_button(result_key, 1240, true, controls, false, result,
             rlcd_display::hint_id(controls, changed)) == Gesture::None);
    rlcd_buttons::hints_visible = false;
  }
  rlcd_voice::begin_button(result_key, Context::ConfirmBack, 1200, voice_clock, rlcd_display::review_id(voice_clock, false), UINT32_MAX);
  assert(result_key.release(1300, true, Context::ConfirmBack) == Gesture::BootTap);
  voice_clock.screen = Tools::VoiceTrainingMenu;
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(voice_clock.row == Tools::WakePhraseEntry);
  voice_clock.voice_key(Menu::Back, 0, false);
  assert(voice_clock.screen == Tools::VoiceSettings && voice_clock.row == Tools::TrainingEntry);
  assert(!voice_clock.voice_hints() && voice_clock.voice_keys_ready());
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(voice_clock.row == Tools::VoiceGuideEntry);
  assert(!voice_clock.voice_key(Menu::Confirm, 0, false));
  assert(voice_clock.screen == Tools::VoiceGuide && voice_clock.voice_screen() && voice_clock.row == 0);
  assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
  for (int page : {1, 2, 0}) {
    assert(!voice_clock.voice_key(Menu::Confirm, 42, true));
    assert(voice_clock.screen == Tools::VoiceGuide && voice_clock.row == page);
  }
  voice_clock.voice_key(Menu::Back, 0, false);
  assert(voice_clock.screen == Tools::VoiceSettings && voice_clock.row == Tools::VoiceGuideEntry);
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(voice_clock.row == Tools::ChimeEntry);
  assert(!voice_clock.voice_key(Menu::Confirm, 0, false) && voice_clock.screen == Tools::VoiceSettings);
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(!voice_clock.voice_key(Menu::Confirm, 0, false) && voice_clock.screen == Tools::VoiceHistory);
  assert(!voice_clock.voice_key(Menu::Confirm, 0, false) && voice_clock.screen == Tools::VoiceHistory);
  voice_clock.voice_key(Menu::Select, 0, true);
  assert(voice_clock.row == 1);
  assert(!voice_clock.voice_key(Menu::Confirm, 42, false) && voice_clock.screen == Tools::VoiceWake &&
         voice_clock.selected_wake == 42);
  assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
  assert(voice_clock.voice_key(Menu::Confirm, 0, false));
  voice_clock.voice_key(Menu::Back, 0, false);
  assert(voice_clock.screen == Tools::VoiceHistory && voice_clock.row == 1);
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(voice_clock.row == 0);
  voice_clock.voice_key(Menu::Back, 0, false);
  assert(voice_clock.screen == Tools::VoiceSettings && voice_clock.row == Tools::HistoryEntry);
  voice_clock.voice_key(Menu::Select, 0, false);
  assert(voice_clock.row == Tools::VoiceModeEntry);
  voice_clock.voice_key(Menu::Back, 0, false);
  assert(voice_clock.screen == Tools::Closed);
  assert(rlcd_voice::server_origin("https://[::1]:8443/application?token=secret") == "https://[::1]:8443");
  assert(rlcd_voice::server_origin("https://name:secret@example.com").empty());
  const std::string long_origin = "https://" + std::string(63, 'W') + "." + std::string(32, 'W');
  std::string_view address = long_origin;
  for (int i = 0; i < 3; ++i) {
    const auto line = rlcd_home::take_ascii_line<12>(address, 376);
    assert(!line.empty() && rlcd_home::message_width<12>(std::string(line)) <= 376);
  }
  assert(address.empty());
  voice_menu.open();
  for (auto item : {Menu::Connection, Menu::Usb, Menu::PhonePair, Menu::Alarm, Menu::Time, Menu::VoiceSettings, Menu::SystemSettings, Menu::CheckUpdate}) {
    voice_menu.item = item;
    assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
  }
  for (auto screen : {Tools::Connection, Tools::Wifi, Tools::Pairing, Tools::GetServer, Tools::AlarmPreview}) {
    voice_clock.screen = screen;
    assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
  }
  voice_clock.screen = Tools::Actions;
  voice_clock.page = Menu::Timer;
  voice_clock.row = 1;
  assert(!rlcd_voice::confirm_display(voice_menu, voice_clock));
  voice_clock.row = 0;
  assert(rlcd_voice::confirm_display(voice_menu, voice_clock));
  constexpr rlcd_calendar::Month december(2026, 12), leap_february(2028, 2), six_rows(2026, 8);
  static_assert(december.weekday == 2 && december.days == 31 && december.rows() == 5);
  static_assert(leap_february.days == 29 && six_rows.rows() == 6);
  assert(rlcd_calendar::lunar_label(rlcd_calendar::almanac(2026, 12, 1)) == "廿三");
  assert(rlcd_calendar::lunar_label(rlcd_calendar::almanac(2026, 12, 9)) == "冬月");
  assert(rlcd_calendar::lunar_label(rlcd_calendar::almanac(2025, 7, 25)) == "閏六月");
  assert(std::string(rlcd_calendar::almanac(2026, 12, 22).term) == "冬至");
  assert(!rlcd_calendar::almanac(2100, 1, 1).day);
  rlcd_calendar::MemoScroll memo_scroll;
  memo_scroll.begin(true, 1, 1000);
  assert(memo_scroll.offset(64, 64, 3000) == 0 && !memo_scroll.advance(3000));
  assert(memo_scroll.offset(76, 64, 1250) == 0 && memo_scroll.advance(1250));
  assert(memo_scroll.offset(76, 64, 2250) == 3);
  assert(memo_scroll.offset(76, 64, 3000) == 12);
  assert(memo_scroll.offset(76, 64, 4000) == 0);
  memo_scroll.begin(false, 1, 4000);
  assert(!memo_scroll.advance(4000));
  memo_scroll.begin(true, 1, 5000);
  assert(memo_scroll.offset(76, 64, 5000) == 0);
  memo_scroll.begin(true, 2, 8000);
  assert(memo_scroll.offset(76, 64, 8000) == 0);
  // Both long titles move together. The shorter one waits at the end for the longer one.
  auto draw_list = [&](uint32_t now, int short_x, int long_x) {
    memo_scroll.begin(true, 2, now, 0);
    assert(memo_scroll.offset(64, 64, now) == 0);
    assert(memo_scroll.offset(76, 64, now) == short_x);
    assert(memo_scroll.offset(124, 64, now) == long_x);
  };
  draw_list(10000, 0, 0);
  assert(!memo_scroll.advance(11000) && memo_scroll.advance(11250));
  draw_list(11250, 10, 10);
  assert(memo_scroll.advance(11500));
  draw_list(11500, 12, 20);
  assert(memo_scroll.advance(12500) && !memo_scroll.advance(13250));
  draw_list(13250, 12, 60);
  assert(memo_scroll.advance(13500));
  draw_list(13500, 0, 0);
  assert(memo_scroll.advance(15000));
  memo_scroll.begin(true, 2, 15000, 1);
  assert(memo_scroll.offset(124, 64, 15000) == 0 && memo_scroll.advance(16500));
  memo_scroll.begin(true, 3, 16500, 1);
  assert(memo_scroll.offset(124, 64, 16500) == 0);
  memo_scroll.begin(false, 3, 17500);
  assert(!memo_scroll.advance(18000));
  assert(rlcd_home::message_width<16>("產品評審") == 64);
  assert(rlcd_home::fit_message<20>("語音回覆", 80) == "語音回覆");
  assert(rlcd_home::fit_message<20>("語音回覆", 60) == "語音…");
  DeskTicker marked;
  DeskTicker revised;
  revised.agenda.view = 3;
  revised.agenda.rows.push_back({"2026-12-16", "09:00", "新備忘"});
  assert(marked.same_messages(revised) && !(marked == revised));
  revised.agenda = {};
  revised.week[0] = {1, "新行程", 1};
  assert(marked.same_messages(revised) && !(marked == revised));
  JsonDocument month;
  assert(!deserializeJson(month, R"({"events":[],"calendar_month":{"date":"2026-12-01","mask":1073741829}})"));
  const int32_t december_start = december.first.time_since_epoch().count();
  assert(esphome::webclock::ticker_lines(month, false, marked, true) == 60000);
  assert(marked.calendar_marked(december_start, 0) && marked.calendar_marked(december_start, 2));
  assert(!marked.calendar_marked(december_start, 8) && marked.calendar_marked(december_start, 30));
  assert(!marked.calendar_marked(december_start - 30, 0));
  month["calendar_month"]["date"] = "2026-12-02";
  assert(esphome::webclock::ticker_lines(month, false, marked, true) == 60000 && !marked.month_start);
  marked.week[0] = {december_start + 8, "09:00 會議", 1};
  assert(marked.calendar_marked(december_start, 8));
  Tools calendar;
  Prefs calendar_prefs;
  ToolSettings settings;
  Menu calendar_menu;
  calendar_menu.pages_enabled = true;
  calendar_menu.page = Menu::Week;
  assert(calendar.key(calendar_menu, Menu::Confirm, 0, calendar_prefs, settings) && calendar.screen == Tools::CalendarMemos);
  auto advance = [&] { assert(calendar.key(calendar_menu, Menu::Select, 0, calendar_prefs, settings)); };
  advance();
  assert(!calendar.memo_page && !calendar.memo_pages);
  esphome::webclock::AgendaSync sync;
  assert(sync.select(3) && sync.pending(3));
  const auto earlier = sync.requested.load();
  assert(!sync.select(3) && sync.select(0) && sync.select(3));
  sync.finished = earlier;
  assert(!sync.receive() && sync.pending(3));
  assert(calendar.key(calendar_menu, Menu::Select, 15000, calendar_prefs, settings));
  assert(!calendar.memo_page && !calendar.memo_pages);
  sync.finished = sync.requested.load();
  assert(sync.receive() && !sync.pending(3) && !sync.receive());
  calendar.show_memo_pages(1);
  advance();
  assert(!calendar.memo_page);
  calendar.show_memo_pages(2);
  advance();
  assert(calendar.memo_page == 1);
  calendar.show_memo_pages(8);  // The full list replaces the summary while reading page two.
  assert(calendar.memo_page == 1);
  for (unsigned i = 2; i <= 8; ++i) {
    advance();
    calendar.show_memo_pages(8);
    assert(calendar.memo_page == i % 8);
  }
  advance();
  assert(sync.select(0) && sync.select(3) && sync.pending(3));
  calendar.show_memo_pages(8);  // The cached list stays readable during a refresh.
  assert(calendar.memo_page == 1);
  advance();
  assert(calendar.memo_page == 2);
  sync.finished = sync.requested.load();
  assert(sync.receive());
  calendar.show_memo_pages(8);
  assert(calendar.memo_page == 2);
  calendar.show_memo_pages(1);
  assert(!calendar.memo_page);
  assert(calendar.key(calendar_menu, Menu::Back, 0, calendar_prefs, settings) && calendar.screen == Tools::Closed);
  assert(calendar.key(calendar_menu, Menu::Confirm, 0, calendar_prefs, settings) && calendar.memo_page == 0);
  assert(!calendar.key(calendar_menu, Menu::Confirm, 0, calendar_prefs, settings) && calendar.screen == Tools::Closed);
  static_assert(action(Context::Page, Gesture::KeyTap) == Action::Confirm);
  static_assert(action(Context::Page, Gesture::BootTap) == Action::Select);
  static_assert(action(Context::Page, Gesture::KeyHold) == Action::None);
  static_assert(action(Context::SinglePage, Gesture::KeyTap) == Action::Confirm);
  static_assert(action(Context::SinglePage, Gesture::BootTap) == Action::None);
  static_assert(action(Context::SinglePage, Gesture::KeyHold) == Action::None);
  for (const auto context : {Context::Settings, Context::Menu, Context::Adjust}) {
    assert(action(context, Gesture::KeyTap) == Action::Select);
    assert(action(context, Gesture::BootTap) == Action::Confirm);
    assert(action(context, Gesture::KeyHold) == Action::Back);
  }
  for (const auto context : {Context::BackOnly, Context::ConfirmBack, Context::PairingGuide, Context::Ringing, Context::StopPrompt,
                             Context::Unavailable}) {
    assert(action(context, Gesture::KeyTap) == Action::None);
  }
  assert(action(Context::BackOnly, Gesture::BootTap) == Action::None);
  assert(action(Context::BackOnly, Gesture::KeyHold) == Action::Back);
  assert(action(Context::PairingReview, Gesture::BootTap) == Action::Confirm);
  assert(action(Context::PairingReview, Gesture::KeyHold) == Action::Back);
  rlcd_buttons::Press press_state;
  press_state.begin(false, 1000, Context::VoiceGuide);
  assert(action(Context::VoiceGuide, press_state.release(1100, true, Context::VoiceGuide)) == Action::Confirm);
  for (const auto context : {Context::Ringing, Context::ConfirmBack, Context::PairingReview}) {
    press_state.begin(false, 1000, Context::VoiceGuide);
    assert(press_state.release(1100, true, context) == Gesture::None);
  }
  press_state.begin(false, 1000, Context::ConfirmBack);
  assert(press_state.release(1100, true, Context::ConfirmBack) == Gesture::None);
  press_state.begin(false, 1000, Context::Recording);
  assert(press_state.release(1100, true, Context::Recording) == Gesture::BootTap);
  press_state.begin(true, 1000, Context::Recording);
  assert(press_state.release(1100, true, Context::ConfirmBack) == Gesture::None);
  press_state.begin(true, 1000, Context::Recording);
  assert(press_state.release(1750, false, Context::ConfirmBack, true) == Gesture::KeyHold);
  press_state.begin(false, 1000, Context::BackOnly);
  assert(press_state.release(1750, false, Context::Menu, true) == Gesture::KeyHold);
  press_state.begin(true, 1000, Context::Recording);
  assert(press_state.release(1750, false, Context::Ringing, true) == Gesture::None);
  assert(action(Context::Recording, Gesture::BootTap) == Action::Confirm);
  assert(action(Context::Recording, Gesture::KeyHold) == Action::Back);
  press_state.begin(false, 1000, Context::PairingReview);
  assert(press_state.release(1100, true, Context::PairingReview) == Gesture::BootTap);
  press_state.begin(false, 1000, Context::PairingReview);
  assert(press_state.release(1800, false, Context::PairingReview) == Gesture::KeyHold);
  press_state.begin(false, 1000, Context::PairingReview);
  assert(press_state.release(1100, true, Context::Ringing) == Gesture::None);
  assert(action(Context::ConfirmBack, Gesture::BootTap) == Action::Confirm);
  assert(action(Context::ConfirmBack, Gesture::KeyHold) == Action::Back);
  assert(action(Context::PairingGuide, Gesture::BootTap) == Action::NextPairingPage);
  assert(action(Context::PairingGuide, Gesture::KeyHold) == Action::Back);
  assert(action(Context::Ringing, Gesture::BootTap) == Action::Confirm);
  assert(action(Context::Ringing, Gesture::KeyHold) == Action::None);
  assert(action(Context::StopPrompt, Gesture::KeyHold) == Action::Back);
  press_state.begin(false, 100);
  assert(press_state.release(200, false) == Gesture::None);
  press_state.begin(true, 300);
  assert(press_state.release(300 + 650, false) == Gesture::KeyHold);
  press_state.begin(true, 1000);
  assert(press_state.release(1100, true) == Gesture::BootTap);
  press_state.begin(true, 1000, Context::PairingGuide);
  assert(press_state.release(1100, true, Context::PairingGuide) == Gesture::BootTap);
  press_state.begin(true, 1000, Context::PairingGuide);
  assert(press_state.release(1100, true, Context::ConfirmBack) == Gesture::None);
  press_state.begin(false, 1200);
  assert(press_state.release(1300, true) == Gesture::None);
  press_state.begin(true, UINT32_MAX - 400);
  assert(press_state.release(400, false) == Gesture::KeyHold);
  PowerPrefs power;
  assert(power.seconds() == 30);
  power.cycle();
  assert(power.seconds() == 45);
  power.balanced = true;
  assert(power.seconds() == 120);
  power.cycle();
  assert(power.seconds() == 180);
  power.cycle();
  assert(power.seconds() == 30);
  power.balanced = false;
  assert(power.seconds() == 45);
  ServerClock clock;
  assert(clock.waiting_for_first_sync(true, true, 29999) && !clock.active(true, 0));
  assert(!clock.waiting_for_first_sync(true, true, 30000));
  assert(!clock.waiting_for_first_sync(false, true, 0) && !clock.waiting_for_first_sync(true, false, 0));
  clock.mark_applied(UINT32_MAX - 500);
  assert(clock.active(true, 500) && !clock.active(false, 500));
  assert(!clock.active(true, 90000));
  clock.sync_seconds = 180;
  assert(clock.active(true, 180000) && !clock.active(true, 240000));
  clock.applied = false;
  assert(!clock.waiting_for_first_sync(true, true, 0) && !clock.active(true, 500));
  JsonDocument time_sample;
  time_sample["server_timestamp"] = 1796392080000LL;
  assert(esphome::webclock::desk_server_time(time_sample) == 1796392080000LL);
  time_sample["server_timestamp"] = 1796392080;
  assert(!esphome::webclock::desk_server_time(time_sample));
  time_sample["server_timestamp"] = "1796392080000";
  assert(!esphome::webclock::desk_server_time(time_sample));
  assert(rlcd_home::battery_bars(std::numeric_limits<float>::quiet_NaN()) == -1);
  assert(rlcd_home::battery_bars(0.f) == -1 && rlcd_home::battery_bars(5.f) == -1);
  assert(rlcd_home::battery_bars(3.49f) == 0 && rlcd_home::battery_bars(3.50f) == 1);
  assert(rlcd_home::battery_bars(3.70f) == 2 && rlcd_home::battery_bars(3.90f) == 3);
  assert(rlcd_home::battery_bars(4.10f) == 4 && rlcd_home::battery_bars(4.20f) == 4);
  JsonDocument fixture;
  assert(!deserializeJson(fixture, R"({
    "events":[{"text":"喝水","time":"14:30","kind":"reminder"},
              {"text":"A calendar entry wide enough to scroll","kind":"calendar"},
              {"text":"Legacy notice"}],
    "settings":{"message_duration":3,"message_transition":"up"},
    "is_holiday":true
  })"));
  DeskTicker home;
  assert(esphome::webclock::ticker_lines(fixture, false, home, true) == 60000);
  assert(home.holiday && home.transition == DeskTicker::Up && home.messages.size() == 3);
  rlcd_home::Carousel carousel;
  deskclock::DisplayPrefs display;
  display.time_style = deskclock::DisplayPrefs::H12;
  assert(rlcd_home::reminder_hour("00:00") == 0 && rlcd_home::reminder_hour("23:59") == 23);
  for (const auto *bad : {"", "24:00", "13:60", "ab:cd", "12-00", "12:3", "12:34x"})
    assert(rlcd_home::reminder_hour(bad) == -1);
  const uint32_t display_start = UINT32_MAX - 100;
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, display_start));
  assert(carousel.current == 0 && carousel.time == "下午 02:30" && carousel.y == 45);
  assert(carousel.text_width == rlcd_home::message_width(carousel.time) + 24 + 2 * 30);
  assert(carousel.x == (carousel.width - carousel.text_width) / 2);
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, display_start + 500));
  assert(!carousel.update(home, 1, display, Language::TraditionalChinese, display_start + 700));
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, display_start + 3000));
  assert(carousel.current == 1 && carousel.x == 0 && carousel.duration > 3000);
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, display_start + 3500));
  assert(carousel.x == 0 && carousel.y == 0);
  const auto scroll_start = display_start + 3000;
  const auto scroll_end = scroll_start + carousel.duration;
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, scroll_start + 1750));
  assert(carousel.x == -12);
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, scroll_end - 1500));
  assert(carousel.current == 1 && carousel.x + carousel.text_width == carousel.width);
  assert(!carousel.update(home, 1, display, Language::TraditionalChinese, scroll_end - 1));
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, scroll_end));
  assert(carousel.current == 2);
  display.calendar = false;
  assert(carousel.update(home, 1, display, Language::TraditionalChinese, scroll_end + 250));
  assert(carousel.visible.size() == 1 && carousel.current == 0);
  home.messages[0].text = std::string(2000, 'W');
  assert(carousel.update(home, 2, display, Language::TraditionalChinese, scroll_end + 500));
  const auto repeat = carousel.started + carousel.duration;
  assert(carousel.duration > 1000000);
  assert(carousel.update(home, 2, display, Language::TraditionalChinese, repeat - 1000));
  assert(carousel.x + carousel.text_width == carousel.width);
  assert(carousel.update(home, 2, display, Language::TraditionalChinese, repeat));
  assert(carousel.current == 0 && carousel.x == 0);
  assert(carousel.update(DeskTicker{}, 3, display, Language::TraditionalChinese, repeat + 250));
  assert(carousel.visible.empty());
  // Toggling just the clock page must not wait for a new server revision.
  assert(carousel.update(home, 3, display, Language::Japanese, 0, true));
  assert(carousel.page_due(3000));
  assert(carousel.update(home, 3, display, Language::Japanese, 3000, true, false));
  assert(carousel.visible.empty() && !carousel.page_due(9000));
  assert(!carousel.update(home, 3, display, Language::Japanese, 9000, true, false));
  assert(carousel.update(home, 3, display, Language::Japanese, 9000, true, true));
  assert(!carousel.visible.empty() && carousel.first == 0);
  assert(carousel.update(home, 3, display, Language::Japanese, 9250, false, true));
  assert(!carousel.paged && !carousel.page_due(15000));
  assert(rlcd_home::message_width("21:00") + 24 +
         rlcd_home::message_width("Drink water") < rlcd_home::Carousel::width);
  assert(rlcd_home::message_width("鬧鐘設定") == 4 * rlcd_home::tile_size);
  assert(std::string(rlcd_home::weekday(4, Language::Japanese)) == "水曜日");

  const auto utc = [](sys_seconds time) { return time.time_since_epoch().count(); };
  const auto ny_spring = sys_days{2026y / March / 8} + 7h;
  const auto ny_fall = sys_days{2026y / November / 1} + 6h;
  assert(cities[6].utc_minutes(utc(ny_spring - 1s)) == -300);
  assert(cities[6].utc_minutes(utc(ny_spring)) == -240);
  assert(cities[6].utc_minutes(utc(ny_fall - 1s)) == -240);
  assert(cities[6].utc_minutes(utc(ny_fall)) == -300);
  const auto paris_spring = sys_days{2026y / March / 29} + 1h;
  const auto paris_fall = sys_days{2026y / October / 25} + 1h;
  assert(cities[5].utc_minutes(utc(paris_spring - 1s)) == 60);
  assert(cities[5].utc_minutes(utc(paris_spring)) == 120);
  assert(cities[5].utc_minutes(utc(paris_fall - 1s)) == 120);
  assert(cities[5].utc_minutes(utc(paris_fall)) == 60);
  assert(cities[0].utc_minutes(utc(ny_spring)) == 480 && cities[1].utc_minutes(utc(ny_fall)) == 540);

  Menu menu;
  menu.pages_enabled = true;
  Tools tools;
  Prefs prefs;
  uint64_t tick = UINT32_MAX - 500;
  const auto press = [&](Menu::Key key) { return tools.key(menu, key, tick, prefs, settings); };
  menu.page = Menu::World;
  assert(!press(Menu::Select));
  assert(press(Menu::Confirm) && tools.screen == Tools::Actions);
  settings.world.restore(prefs);
  assert(press(Menu::Confirm) && tools.screen == Tools::WorldList);
  assert(press(Menu::Select) && tools.row == 1);
  assert(press(Menu::Back) && settings.world.slots[0] == 1);
  assert(press(Menu::Select) && press(Menu::Confirm) && !settings.world.date);
  assert(press(Menu::Back) && tools.screen == Tools::Closed);

  menu.page = Menu::Stopwatch;
  assert(press(Menu::Confirm) && press(Menu::Confirm) && tools.stopwatch.running);
  assert(tools.timer_page_running(menu.page));
  assert(tools.timer_page_seconds(menu.page, tick + 999, prefs) == 0);
  assert(tools.timer_page_seconds(menu.page, tick + 1000, prefs) == 1);
  tick += 1100;
  assert(tools.stopwatch.elapsed(tick) == 1100);
  assert(press(Menu::Confirm) && press(Menu::Confirm) && !tools.stopwatch.running);
  assert(!tools.timer_page_running(menu.page));
  tick += 5000;
  assert(tools.stopwatch.elapsed(tick) == 1100);
  assert(press(Menu::Confirm) && press(Menu::Confirm) && tools.stopwatch.running);
  tick += 200;
  assert(tools.stopwatch.elapsed(tick) == 1300);
  assert(press(Menu::Confirm) && press(Menu::Select) && press(Menu::Confirm));
  assert(!tools.stopwatch.running && tools.stopwatch.elapsed(tick) == 0);

  menu.page = Menu::Timer;
  prefs.duration_seconds = 10;
  assert(press(Menu::Confirm) && tools.page == Menu::Timer);
  assert(press(Menu::Select) && press(Menu::Confirm) && tools.screen == Tools::PickPreset);
  assert(press(Menu::Confirm) && tools.screen == Tools::EditDuration);
  assert(press(Menu::Confirm) && press(Menu::Confirm) && press(Menu::Confirm));
  assert(press(Menu::Select) && press(Menu::Confirm) && prefs.duration() == 11);
  assert(press(Menu::Confirm) && tools.timers.slots[0].clock.phase == Countdown::Running);
  assert(!menu.active() && menu.page == Menu::Timer);
  assert(tools.timer_page_seconds(menu.page, tick + 999, prefs) == 11);
  assert(tools.timer_page_seconds(menu.page, tick + 1000, prefs) == 10);
  tick += 1550;
  assert(tools.timers.slots[0].clock.seconds(tick, prefs.duration()) == 10);
  assert(press(Menu::Confirm) && tools.row_count() == 4 && press(Menu::Confirm));
  assert(tools.timers.slots[0].clock.phase == Countdown::Paused && tools.timers.slots[0].clock.left(tick) == 9450);
  tick += 60000;
  assert(!tools.timers.slots[0].clock.finish(tick) && tools.timers.slots[0].clock.left(tick) == 9450);
  menu.close();
  menu.page = Menu::Timer;
  assert(press(Menu::Confirm) && press(Menu::Confirm));
  menu.page = Menu::Week;
  assert(!tools.timer_page_seconds(menu.page, tick, prefs));
  tick += 9449;
  assert(!tools.timers.slots[0].clock.finish(tick) && tools.timers.slots[0].clock.seconds(tick, prefs.duration()) == 1);
  assert(tools.timers.slots[0].clock.finish(tick + 1) && !tools.timers.slots[0].clock.finish(tick + 5000));
  assert(tools.timers.slots[0].clock.phase == Countdown::Finished && tools.timers.slots[0].clock.seconds(tick + 5000, prefs.duration()) == 0);

  menu.page = Menu::Timer;
  prefs.duration_seconds = 1;
  assert(press(Menu::Confirm) && press(Menu::Select) && press(Menu::Confirm));
  assert(press(Menu::Confirm));
  assert(press(Menu::Confirm) && press(Menu::Confirm) && press(Menu::Confirm));
  for (int i = 0; i < 9; ++i) assert(press(Menu::Select));
  assert(tools.duration_draft == 0 && press(Menu::Confirm) && tools.screen == Tools::EditDuration);
  assert(prefs.duration() == 1 && press(Menu::Back) && press(Menu::Back) && press(Menu::Back));

  using LinkAction = Tools::LinkAction;
  Tools guide;
  for (const bool usb : {true, false}) {
    const int pages = usb ? 3 : 1;
    for (int i = 1; i <= pages; ++i) {
      guide.next_pairing_guide(usb);
      assert(guide.pairing_guide_page == i);
    }
    guide.next_pairing_guide(usb);
    assert(guide.pairing_guide_page == 0);
  }
  for (int page : {1, 2, 3, 0}) {
    guide.next_pairing_guide(false, true);
    assert(guide.pairing_guide_page == page);
  }
  tools.screen = Tools::DisplaySettings;
  tools.row = 0;
  tools.link_key(Menu::Confirm);
  assert(tools.screen == Tools::PageList && !tools.row);
  tools.screen = Tools::DisplaySettings;
  tools.link_key(Menu::Select);
  tools.link_key(Menu::Confirm);
  assert(tools.screen == Tools::StatusBar && !tools.row);
  tools.screen = Tools::SystemSettings;
  assert(tools.link_key(Menu::Confirm) == LinkAction::TogglePower);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::CycleInterval);
  tools.link_key(Menu::Select);
  tools.link_key(Menu::Confirm);
  assert(tools.screen == Tools::Firmware && !tools.row);
  tools.screen = Tools::SystemSettings;
  tools.row = Tools::AboutEntry;
  tools.link_key(Menu::Confirm);
  assert(tools.screen == Tools::About && !tools.row);
  tools.about_key(Menu::Back);
  tools.link_key(Menu::Select);
  assert(tools.screen == Tools::SystemSettings && tools.row == Tools::PowerEntry);
  tools.link_key(Menu::Back);
  assert(tools.screen == Tools::Closed);
  tools.screen = Tools::Connection;
  tools.sync_requested = UINT32_MAX - 1000;
  assert(tools.sync_feedback(500) && !tools.sync_feedback(1500));
  tools.row = Tools::BleEntry;
  assert(tools.link_key(Menu::Confirm) == LinkAction::SetupBle);
  tools.link_key(Menu::Select);
  assert(tools.row == Tools::WifiEntry);
  assert(tools.link_key(Menu::Confirm) == LinkAction::None && tools.screen == Tools::Wifi);
  assert(tools.link_key(Menu::Confirm) == LinkAction::DisconnectWifi);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::ReconnectWifi);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::SetupWifi);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::DisconnectWifi);
  tools.link_key(Menu::Back);
  assert(tools.screen == Tools::Connection && tools.row == Tools::WifiEntry);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::SetupDevice && tools.screen == Tools::Connection);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::None && tools.screen == Tools::ServerSettings);
  assert(tools.link_key(Menu::Confirm) == LinkAction::None && tools.screen == Tools::Pairing);
  assert(tools.link_key(Menu::Confirm) == LinkAction::PairUsb);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::PairPhone);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::PairManually);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::PairUsb);
  tools.link_key(Menu::Select, true);
  assert(tools.link_key(Menu::Confirm, true) == LinkAction::PairPhone);
  tools.link_key(Menu::Select, true);
  assert(tools.link_key(Menu::Confirm, true) == LinkAction::PairManually);
  tools.link_key(Menu::Select, true);
  assert(tools.link_key(Menu::Confirm, true) == LinkAction::Unpair);
  assert(tools.link_key(Menu::Confirm) == LinkAction::None);
  tools.link_key(Menu::Select, true);
  assert(tools.link_key(Menu::Confirm, true) == LinkAction::PairUsb);
  tools.link_key(Menu::Back);
  assert(tools.screen == Tools::ServerSettings && tools.row == Tools::PairingEntry);
  tools.link_key(Menu::Select);
  assert(tools.row == Tools::ServerEntry && tools.link_key(Menu::Confirm) == LinkAction::None);
  assert(tools.screen == Tools::ServerInfo && tools.link_screen() && !tools.voice_screen() && !tools.row);
  tools.link_key(Menu::Confirm);
  assert(tools.screen == Tools::ServerInfo && tools.row == 1);
  tools.link_key(Menu::Back);
  assert(tools.screen == Tools::ServerSettings && tools.row == Tools::ServerEntry);
  tools.link_key(Menu::Select);
  assert(tools.link_key(Menu::Confirm) == LinkAction::None && tools.screen == Tools::GetServer);
  assert(tools.link_key(Menu::Select) == LinkAction::None && tools.screen == Tools::GetServer);
  tools.link_key(Menu::Back);
  assert(tools.screen == Tools::ServerSettings && tools.row == Tools::DownloadEntry);
  tools.link_key(Menu::Back);
  assert(tools.screen == Tools::Connection && tools.row == Tools::ServerSettingsEntry);
  tools.link_key(Menu::Select);
  assert(tools.row == Tools::BleEntry);
  tools.link_key(Menu::Back);
  assert(tools.screen == Tools::Closed && !tools.link_screen());

  menu.close();
  menu.page = Menu::Pomodoro;
  assert(press(Menu::Confirm) && tools.row_count() == 2);
  assert(std::string(tools.action_label(0, Language::English)) == "Start focus");
  assert(press(Menu::Confirm) && tools.pomodoro.countdown.phase == Countdown::Running);
  assert(tools.timers.slots[0].clock.phase == Countdown::Finished && prefs.duration() == 1);
  const auto start = tick;
  tick += 1000;
  assert(press(Menu::Confirm) && press(Menu::Confirm));
  assert(tools.pomodoro.countdown.phase == Countdown::Paused);
  tick += 5000;
  assert(!tools.pomodoro.finish(tick) && tools.pomodoro.countdown.left(tick) == 1499000);
  assert(press(Menu::Confirm) && press(Menu::Confirm));
  menu.page = Menu::Clock;
  tick = start + 1505000;
  assert(tools.pomodoro.finish(tick));
  assert(!tools.pomodoro.finish(tick + 1000));
  assert(tools.pomodoro.stage == Pomodoro::ShortBreak && tools.pomodoro.round == 1);
  menu.page = Menu::Pomodoro;
  assert(press(Menu::Confirm) && std::string(tools.action_label(0, Language::English)) == "Start break");
  assert(press(Menu::Confirm));
  tick += 300000;
  assert(tools.pomodoro.finish(tick) && tools.pomodoro.round == 2);
  for (int round = 2; round <= Pomodoro::Rounds; ++round) {
    auto &pomodoro = tools.pomodoro;
    assert(pomodoro.stage == Pomodoro::Focus && pomodoro.round == round);
    assert(press(Menu::Confirm) && press(Menu::Confirm));
    tick += 1500000;
    assert(pomodoro.finish(tick));
    assert(pomodoro.stage == (round == Pomodoro::Rounds ? Pomodoro::LongBreak : Pomodoro::ShortBreak));
    const auto duration = pomodoro.duration();
    assert(duration == (round == Pomodoro::Rounds ? 900 : 300));
    assert(press(Menu::Confirm) && press(Menu::Confirm));
    tick += duration * 1000;
    assert(pomodoro.finish(tick));
  }
  assert(tools.pomodoro.round == 1 && tools.pomodoro.stage == Pomodoro::Focus);
  assert(press(Menu::Confirm) && press(Menu::Confirm));
  assert(press(Menu::Confirm) && press(Menu::Select) && press(Menu::Confirm));
  assert(tools.pomodoro.round == 1 && tools.pomodoro.countdown.phase == Countdown::Ready);
  assert(!tools.pomodoro.finish(tick + 1500000));

  Tools simultaneous;
  simultaneous.timers.slots[0].clock.toggle(0, 1);
  simultaneous.pomodoro.countdown.toggle(0, 1);
  assert(simultaneous.finish_timers(1000));
  assert(simultaneous.take_alert(false) == Menu::Timer);
  assert(simultaneous.take_alert(true) == Menu::Clock);
  assert(!simultaneous.finish_timers(2000));
  assert(simultaneous.take_alert(false) == Menu::Pomodoro);
  assert(simultaneous.take_alert(false) == Menu::Clock);

  Tools staggered;
  staggered.pomodoro.countdown.toggle(0, 1);
  staggered.timers.slots[0].clock.toggle(0, 2);
  assert(staggered.finish_timers(1000));
  assert(staggered.take_alert(true) == Menu::Clock);
  assert(staggered.finish_timers(2000));
  assert(staggered.take_alert(false) == Menu::Pomodoro);
  assert(staggered.take_alert(true) == Menu::Clock);
  assert(staggered.take_alert(false) == Menu::Timer);

  menu.close();
  menu.page = Menu::NextAlarms;
  struct Service {
    struct Local {
      esphome::webclock::local::Book data;
      const auto &book() const { return data; }
    } local_alarms;
    std::vector<esphome::webclock::Schedule> remote_alarms() const { return {}; }
    bool muted = false, snoozing = true;
    void clear_desk_save_error() {}
    void cancel_snoozes() { snoozing = false; }
    int next_snooze(int, uint32_t, int) const { return snoozing; }
    bool alarms_muted() const { return muted; }
    void set_alarms_muted(bool value) { muted = value; }
    bool private_sync_allowed() const { return true; }
    int default_tone = 7, slot_tone = 0, saved_minute = -1;
    unsigned revision = 3;
    int tone(const std::string &key) const { return key == "default" ? default_tone : slot_tone; }
    void set_tone(const std::string &key, int value) {
      (key == "default" ? default_tone : slot_tone) = value;
    }
    void toggle_remote_alarm(std::string) {}
    bool fail_save = false;
    bool remove_slot(int slot, unsigned rev) {
      return !fail_save && local_alarms.data.remove(slot, rev);
    }
    bool adjust_slot(int slot, unsigned rev, int minute, bool enabled, bool create) {
      if (create) return local_alarms.data.adjust(slot, rev, minute, enabled, true);
      if (slot != 2 || rev != revision) return false;
      saved_minute = minute;
      return true;
    }
  } service;
  AlarmMenu alarm_menu;
  std::vector<AlarmItem> items{{"daily", "", 375, false}};
  auto alarm_key = [&](Menu::Key key) {
    alarm_menu.key(tools, key, service, items, 0, 1, 5, tick,
        [&](int value) { items[0].enabled = value >= 1440; }, [] {});
  };
  assert(daily_alarm_value(-1, 375) == 375 && daily_alarm_value(-1, -1) == 420);
  assert(press(Menu::Confirm) && tools.screen == Tools::AlarmActions && tools.row == Tools::ToggleAlarm);
  // A server-only schedule disappears before the button is released. Never
  // change a displayed "pause all" into a write enabling the daily alarm.
  items.push_back({"r:once", "Shared", 420, true});
  assert(alarm_menu.reconcile(tools, items, false, service.muted));
  const auto before_sync = rlcd_display::review_id(tools, false);
  items.pop_back();
  alarm_key(Menu::Confirm);
  assert(!service.muted && !items[0].enabled && tools.alarm_changed);
  assert(rlcd_display::review_id(tools, false) != before_sync);
  // A redraw can detect the change before release too, even when the row
  // index stays the same. The old frame receipt can no longer authorize it.
  const auto before_mute = rlcd_display::review_id(tools, false);
  service.muted = true;
  assert(!alarm_menu.reconcile(tools, items, false, service.muted));
  assert(alarm_menu.master == AlarmMenu::Master::Resume);
  assert(before_mute != rlcd_display::review_id(tools, false));
  service.muted = false;
  assert(!alarm_menu.reconcile(tools, items, false, service.muted));
  assert(alarm_menu.reconcile(tools, items, false, service.muted));
  alarm_key(Menu::Confirm);
  assert(items[0].enabled && tools.screen == Tools::AlarmActions);
  alarm_key(Menu::Confirm);
  assert(service.muted && tools.screen == Tools::AlarmActions && items[0].enabled);
  alarm_key(Menu::Confirm);
  assert(!service.muted && items[0].enabled);
  tools.row = Tools::CancelSnooze;
  alarm_key(Menu::Confirm);
  assert(!service.snoozing && tools.row == 0 && items[0].enabled);
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmList);
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmDetail);
  alarm_key(Menu::Confirm);
  assert(!items[0].enabled && tools.screen == Tools::AlarmDetail);
  alarm_key(Menu::Back);
  alarm_key(Menu::Back);
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmSound);
  assert(rlcd_display::review_id(tools, false) != 0);
  alarm_key(Menu::Confirm);
  assert(service.default_tone == 1);  // The default itself cannot inherit.
  alarm_key(Menu::Confirm);
  assert(service.default_tone == 2);
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmPreview && press(Menu::Select));
  assert(!tools.finish_preview(tick + 4999, false));
  assert(tools.finish_preview(tick + 5000, false) && tools.screen == Tools::AlarmSound);
  alarm_key(Menu::Confirm);
  assert(press(Menu::Back) && tools.screen == Tools::AlarmSound);
  alarm_key(Menu::Confirm);
  tools.timers.slots[0].clock = {};
  tools.timers.slots[0].clock.toggle(tick, 1);
  assert(tools.finish_timers(tick + 1000));
  assert(tools.take_alert(false) == Menu::Timer);
  assert(tools.finish_preview(tick + 1000, true));
  alarm_key(Menu::Back);
  alarm_key(Menu::Back);
  assert(tools.screen == Tools::Closed && menu.page == Menu::NextAlarms);

  items.push_back({"s2", "Wake", 375, true, 2, 3});
  tools.screen = Tools::AlarmList;
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  assert(alarm_menu.selected == "s2" && tools.screen == Tools::AlarmDetail);
  tools.row = 3;
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmPreview && alarm_menu.preview_tone == 2);
  assert(press(Menu::Back) && tools.screen == Tools::AlarmDetail);
  tools.row = 2;
  alarm_key(Menu::Confirm);
  assert(service.slot_tone == 1 && service.default_tone == 2);
  tools.row = 1;
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::SlotTime);
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  alarm_key(Menu::Confirm);
  items[1].revision = ++service.revision;  // Simulate a simultaneous phone edit.
  alarm_key(Menu::Confirm);
  assert(service.saved_minute == -1 && tools.screen == Tools::AlarmList && tools.alarm_changed);
  assert(alarm_menu.selected == "daily");
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  alarm_key(Menu::Confirm);
  alarm_key(Menu::Confirm);
  assert(service.saved_minute == 435 && tools.screen == Tools::AlarmDetail);
  for (int i = 0; i < 8; ++i) {
    items = AlarmItem::list(service, 375, Language::TraditionalChinese);
    assert(items.back().vacant && items.back().slot == i);
    alarm_menu.select(items.back());
    tools.screen = Tools::AlarmList;
    alarm_key(Menu::Confirm);
    assert(tools.screen == Tools::SlotTime);
    alarm_key(Menu::Back);
    assert(tools.screen == Tools::AlarmList && service.local_alarms.data.slots[i].value.empty());
    alarm_key(Menu::Confirm);
    alarm_key(Menu::Confirm);
    alarm_key(Menu::Confirm);
    alarm_key(Menu::Confirm);
    assert(tools.screen == Tools::AlarmDetail);
    const auto &v = service.local_alarms.data.slots[i].value;
    assert(v.enabled && v.minute == 420 && v.days == 127);
  }
  items = AlarmItem::list(service, 375, Language::Japanese);
  assert(items.size() == 9 && !items.back().vacant);
  const auto refresh = [&] { items = AlarmItem::list(service, 375, Language::TraditionalChinese); };
  const auto phone = [&](const esphome::webclock::local::Value &v) {
    auto &book = service.local_alarms.data;
    JsonDocument cmd;
    auto obj = cmd.to<JsonObject>();
    obj["op"] = "set"; obj["slot"] = 0; obj["rev"] = book.slots[0].rev;
    v.put(obj, "value");
    assert(std::string(book.edit(obj, true)) == "ok");
    refresh();
  };
  const auto old = service.local_alarms.data.slots[0].value;
  tools.screen = Tools::AlarmList;
  alarm_menu.select(items[1]);
  const auto list_review = rlcd_display::review_id(tools, false);
  {
    using namespace rlcd_buttons;
    Press back;
    for (bool hold : {false, true}) {
      hints_visible = false;
      rlcd_voice::begin_button(back, Context::Menu, 0, tools, list_review, uint32_t(Context::Unavailable));
      hints_visible = true;
      auto gesture = rlcd_voice::release_button(back, hold ? 720 : 130, false, Context::Menu, false, list_review,
                                               rlcd_display::hint_id(Context::Menu, list_review));
      assert(gesture == (hold ? Gesture::KeyHold : Gesture::None));
    }
  }
  phone({});
  phone(old);
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmList && tools.alarm_changed && alarm_menu.selected == "daily");
  assert(list_review != rlcd_display::review_id(tools, false));
  alarm_menu.select(items[1]);
  alarm_key(Menu::Confirm);
  phone({});
  assert(!alarm_menu.reconcile(tools, items, false, service.muted));
  assert(tools.screen == Tools::AlarmList && tools.alarm_changed && alarm_menu.selected == "daily");
  phone(old);
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  tools.row = 2;
  phone({});
  auto newer = old;
  newer.name = "Replacement";
  phone(newer);
  const auto previous = service.slot_tone;
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmList && tools.alarm_changed && service.slot_tone == previous);
  tools.screen = Tools::AlarmActions;
  tools.row = Tools::CancelSnooze;
  const bool was_muted = service.muted;
  alarm_key(Menu::Confirm);
  assert(tools.row == Tools::ToggleAlarm && tools.alarm_changed && service.muted == was_muted);
  assert(rlcd_display::review_id(tools, false) != 0);

  // Confirmations are opt-in, per alarm, and require a delivered frame.
  auto enter_delete = [&] {
    alarm_menu.select(items[1]);
    tools.screen = Tools::AlarmList;
    alarm_key(Menu::Confirm);
    for (int j = 0; j < 4; ++j) alarm_key(Menu::Select);
    alarm_key(Menu::Confirm);
    assert(tools.screen == Tools::AlarmDelete && !tools.row);
  };
  enter_delete();
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmDetail && tools.row == 4);
  alarm_key(Menu::Confirm);
  alarm_key(Menu::Select);
  const auto prior_delete_review = rlcd_display::review_id(tools, false);
  alarm_key(Menu::Back);
  assert(service.local_alarms.data.slots[0].value == newer);
  enter_delete();
  const auto cancel = rlcd_display::review_id(tools, false);
  alarm_key(Menu::Select);
  const auto deleting = rlcd_display::review_id(tools, false);
  assert(cancel != deleting && prior_delete_review != deleting && rlcd_voice::editing(tools));
  rlcd_buttons::Press button;
  rlcd_buttons::hints_visible = true;
  const auto ctx = rlcd_buttons::Context::Menu;
  rlcd_voice::begin_button(button, ctx, 0, tools, deleting, rlcd_display::hint_id(ctx, cancel));
  assert(!button.down);
  rlcd_voice::begin_button(button, ctx, 0, tools, deleting, rlcd_display::hint_id(ctx, deleting));
  assert(button.down);
  phone({});
  phone(old);
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmList && tools.alarm_changed && service.local_alarms.data.slots[0].value == old);
  enter_delete();
  alarm_key(Menu::Select);
  service.fail_save = true;
  alarm_key(Menu::Confirm);
  assert(tools.screen == Tools::AlarmDelete && !tools.row && service.local_alarms.data.slots[0].value == old);
  service.fail_save = false;
  alarm_key(Menu::Select);
  alarm_key(Menu::Confirm);
  refresh();
  assert(tools.screen == Tools::AlarmList && alarm_menu.selected == "daily");
  assert(items.back().vacant && items.back().slot == 0);
  assert(!items.front().removable() && !items.back().removable());
  assert(!(AlarmItem{"r:shared", "Shared", 360, true}.removable()));
  assert(!(AlarmItem{"s1", "Changed", 360, true, 1, 1, true}.removable()));
}
