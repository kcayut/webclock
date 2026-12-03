#include "clock_tools.h"
#include <cassert>

int main() {
  using namespace rlcd_tools;
  using namespace std::chrono;
  const auto utc = [](sys_seconds time) { return time.time_since_epoch().count(); };
  const auto ny_spring = sys_days{2026y / March / 8} + 7h;
  const auto ny_fall = sys_days{2026y / November / 1} + 6h;
  assert(cities[6].utc_offset(utc(ny_spring - 1s)) == -5);
  assert(cities[6].utc_offset(utc(ny_spring)) == -4);
  assert(cities[6].utc_offset(utc(ny_fall - 1s)) == -4);
  assert(cities[6].utc_offset(utc(ny_fall)) == -5);
  const auto paris_spring = sys_days{2026y / March / 29} + 1h;
  const auto paris_fall = sys_days{2026y / October / 25} + 1h;
  assert(cities[5].utc_offset(utc(paris_spring - 1s)) == 1);
  assert(cities[5].utc_offset(utc(paris_spring)) == 2);
  assert(cities[5].utc_offset(utc(paris_fall - 1s)) == 2);
  assert(cities[5].utc_offset(utc(paris_fall)) == 1);
  assert(cities[0].utc_offset(utc(ny_spring)) == 8 && cities[1].utc_offset(utc(ny_fall)) == 9);

  Menu menu;
  menu.pages_enabled = true;
  Tools tools;
  Prefs prefs;
  uint64_t tick = UINT32_MAX - 500;
  const auto press = [&](Menu::Key key) { return tools.key(menu, key, tick, prefs); };
  menu.page = Menu::World;
  assert(!press(Menu::Select));
  assert(press(Menu::Confirm) && tools.screen == Tools::Actions);
  assert(press(Menu::Confirm) && tools.selected_city == 1);
  assert(press(Menu::Select) && tools.selected_city == 2);
  assert(press(Menu::Back) && prefs.city_index(0) == 1);
  assert(press(Menu::Confirm) && press(Menu::Select) && press(Menu::Confirm) && prefs.city_index(0) == 2);
  assert(press(Menu::Back) && tools.screen == Tools::Closed);

  menu.page = Menu::Stopwatch;
  assert(press(Menu::Confirm) && press(Menu::Confirm) && tools.stopwatch.running);
  tick += 1100;
  assert(tools.stopwatch.elapsed(tick) == 1100);
  assert(press(Menu::Confirm) && press(Menu::Confirm) && !tools.stopwatch.running);
  tick += 5000;
  assert(tools.stopwatch.elapsed(tick) == 1100);
  assert(press(Menu::Confirm) && press(Menu::Confirm) && tools.stopwatch.running);
  tick += 200;
  assert(tools.stopwatch.elapsed(tick) == 1300);
  assert(press(Menu::Confirm) && press(Menu::Select) && press(Menu::Confirm));
  assert(!tools.stopwatch.running && tools.stopwatch.elapsed(tick) == 0);

  menu.page = Menu::Settings;
  menu.open_page();
  menu.item = Menu::TimerTool;
  prefs.duration_seconds = 10;
  assert(press(Menu::Confirm) && tools.page == Menu::Timer);
  assert(press(Menu::Select) && press(Menu::Select) && press(Menu::Confirm) && tools.screen == Tools::EditDuration);
  assert(press(Menu::Confirm) && press(Menu::Confirm) && press(Menu::Confirm));
  assert(press(Menu::Select) && press(Menu::Confirm) && prefs.duration() == 11);
  assert(press(Menu::Confirm) && tools.timer.phase == Countdown::Running);
  assert(menu.active() && menu.item == Menu::TimerTool);
  tick += 1550;
  assert(tools.timer.seconds(tick, prefs.duration()) == 10);
  assert(press(Menu::Confirm) && tools.row_count() == 2 && press(Menu::Confirm));
  assert(tools.timer.phase == Countdown::Paused && tools.timer.left(tick) == 9450);
  tick += 60000;
  assert(!tools.timer.finish(tick) && tools.timer.left(tick) == 9450);
  menu.close();
  menu.page = Menu::Timer;
  assert(press(Menu::Confirm) && press(Menu::Confirm));
  menu.page = Menu::Week;
  tick += 9449;
  assert(!tools.timer.finish(tick) && tools.timer.seconds(tick, prefs.duration()) == 1);
  assert(tools.timer.finish(tick + 1) && !tools.timer.finish(tick + 5000));
  assert(tools.timer.phase == Countdown::Finished && tools.timer.seconds(tick + 5000, prefs.duration()) == 0);

  menu.page = Menu::Timer;
  prefs.duration_seconds = 1;
  assert(press(Menu::Confirm) && press(Menu::Select) && press(Menu::Select) && press(Menu::Confirm));
  assert(press(Menu::Confirm) && press(Menu::Confirm) && press(Menu::Confirm));
  for (int i = 0; i < 9; ++i) assert(press(Menu::Select));
  assert(tools.duration_draft == 0 && press(Menu::Confirm) && tools.screen == Tools::EditDuration);
  assert(prefs.duration() == 1 && press(Menu::Back) && press(Menu::Back));

  menu.page = Menu::Settings;
  menu.open_page();
  menu.item = Menu::ServerDownload;
  assert(press(Menu::Confirm) && tools.screen == Tools::GetServer);
  assert(press(Menu::Select) && tools.screen == Tools::GetServer);
  assert(press(Menu::Back) && tools.screen == Tools::Closed && menu.item == Menu::ServerDownload);

  menu.close();
  menu.page = Menu::Pomodoro;
  assert(press(Menu::Confirm) && tools.row_count() == 2);
  assert(std::string(tools.action_label(0, prefs, Language::English)) == "Start focus");
  assert(press(Menu::Confirm) && tools.pomodoro.countdown.phase == Countdown::Running);
  assert(tools.timer.phase == Countdown::Finished && prefs.duration() == 1);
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
  assert(press(Menu::Confirm) && std::string(tools.action_label(0, prefs, Language::English)) == "Start break");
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
  simultaneous.timer.toggle(0, 1);
  simultaneous.pomodoro.countdown.toggle(0, 1);
  assert(simultaneous.finish_timers(1000));
  assert(simultaneous.take_alert(false) == Menu::Timer);
  assert(simultaneous.take_alert(true) == Menu::Clock);
  assert(!simultaneous.finish_timers(2000));
  assert(simultaneous.take_alert(false) == Menu::Pomodoro);
  assert(simultaneous.take_alert(false) == Menu::Clock);

  Tools staggered;
  staggered.pomodoro.countdown.toggle(0, 1);
  staggered.timer.toggle(0, 2);
  assert(staggered.finish_timers(1000));
  assert(staggered.take_alert(true) == Menu::Clock);
  assert(staggered.finish_timers(2000));
  assert(staggered.take_alert(false) == Menu::Pomodoro);
  assert(staggered.take_alert(true) == Menu::Clock);
  assert(staggered.take_alert(false) == Menu::Timer);

  menu.close();
  menu.page = Menu::NextAlarms;
  assert(press(Menu::Confirm) && tools.screen == Tools::AlarmActions && tools.row == 0);
  assert(!press(Menu::Confirm) && tools.screen == Tools::Closed);  // Open the daily alarm editor.
  assert(press(Menu::Confirm) && press(Menu::Select) && press(Menu::Confirm));
  assert(tools.screen == Tools::AlarmPreview && press(Menu::Select));
  assert(!tools.finish_preview(tick + 4999, false));
  assert(tools.finish_preview(tick + 5000, false) && tools.screen == Tools::AlarmActions);
  assert(press(Menu::Confirm) && press(Menu::Confirm) && tools.screen == Tools::AlarmActions);
  assert(press(Menu::Confirm) && press(Menu::Back) && tools.screen == Tools::AlarmActions);
  assert(press(Menu::Confirm) && tools.finish_preview(tick, true) && tools.screen == Tools::AlarmActions);

  assert(press(Menu::Confirm));
  tools.timer = {};
  tools.timer.toggle(tick, 1);
  assert(tools.finish_timers(tick + 1000));
  assert(tools.take_alert(false) == Menu::Timer);
  assert(tools.finish_preview(tick + 1000, true));
  assert(press(Menu::Back) && tools.screen == Tools::Closed && menu.page == Menu::NextAlarms);
}
