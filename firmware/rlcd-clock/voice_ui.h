#pragma once

#include "clock_tools.h"

namespace rlcd_voice {

inline bool show_page(deskclock::Menu &menu, rlcd_tools::Tools &tools, esphome::webclock::VoicePage page) {
  using deskclock::Menu;
  constexpr std::array pages{Menu::Clock, Menu::World, Menu::NextAlarms, Menu::Week, Menu::Timer,
                             Menu::Pomodoro, Menu::Stopwatch, Menu::Settings, Menu::Settings};
  static_assert(pages.size() == esphome::webclock::voice_pages.size());
  const auto target = pages[static_cast<size_t>(page)];
  if (!menu.page_visible(target)) return false;
  menu.page = target;
  if (page == esphome::webclock::VoicePage::Voice) {
    menu.open();
    menu.item = Menu::VoiceSettings;
    tools.row = 0;
    tools.screen = rlcd_tools::Tools::VoiceSettings;
  }
  return true;
}

inline std::string_view server_origin(std::string_view url) {
  const size_t scheme = url.starts_with("https://") ? 8 : url.starts_with("http://") ? 7 : 0;
  const auto origin = url.substr(0, url.find_first_of("/?#\\", scheme));
  if (!scheme || origin.size() <= scheme || std::any_of(origin.begin(), origin.end(), [](unsigned char ch) {
        return ch <= 32 || ch >= 127 || ch == '@';
      })) return {};
  return origin;
}

inline bool confirm_display(const deskclock::Menu &menu, const rlcd_tools::Tools &tools) {
  using deskclock::Menu;
  using Tools = rlcd_tools::Tools;
  switch (tools.screen) {
    case Tools::Closed:
      if (menu.page == Menu::Muse) return false;
      if (!menu.active() || menu.preferences()) return true;
      return menu.item != Menu::Connection && menu.item != Menu::Usb && menu.item != Menu::PhonePair &&
             menu.item != Menu::Time && menu.item != Menu::Alarm && menu.item != Menu::AlarmDuration &&
             menu.item != Menu::VoiceSettings;
    case Tools::Actions: return tools.page == Menu::World || tools.row != 1;  // Reset requires a physical key.
    case Tools::AlarmActions: return tools.row == Tools::TestAlarm;
    case Tools::PickCity:
    case Tools::EditDuration:
    case Tools::StatusBar:
    case Tools::LanguageSettings:
    case Tools::PageList:
    case Tools::PageVisibility:
    case Tools::CalendarMemos: return true;
    default: return false;
  }
}

}  // namespace rlcd_voice
