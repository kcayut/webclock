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
}
