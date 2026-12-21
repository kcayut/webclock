#pragma once

#include "display_controls.h"
#include "clock_tools.h"
#include "rtc.h"

namespace rlcd_voice {

// All rows share one origin, including the optional footer when the hint bar disappears.
struct PhraseResultLayout {
  int top;
  int version() const { return top + 2; }
  int center() const { return top + 58; }
  int status() const { return top + 94; }
  int replay() const { return top + 118; }
  int save() const { return top + 158; }
  int footer() const { return top + 198; }
  bool show_footer(bool hints) const { return !hints && footer() + 20 <= 298; }
  static constexpr int button_height = 36;
};

inline void begin_button(rlcd_buttons::Press &press, rlcd_buttons::Context controls, uint32_t now,
                         const rlcd_tools::Tools &tools, uint32_t review, uint32_t sent, bool ready = false) {
  // A hidden alarm menu still allows a navigation hold. Leave the press
  // unarmed so revealing the hints cannot also confirm or change a setting.
  if (rlcd_display::needs_receipt(controls, review) &&
      (!rlcd_buttons::hints_visible || sent != rlcd_display::hint_id(controls, review))) {
    press = {};
    if (!rlcd_buttons::hints_visible && rlcd_display::alarm_menu_review(tools))
      press.begin(false, now, controls, review);
    return;
  }
  press.begin(rlcd_buttons::hints_visible || tools.voice_keys_ready() || ready, now, controls, review);
}

inline rlcd_buttons::Gesture release_button(rlcd_buttons::Press &press, uint32_t now, bool boot,
    rlcd_buttons::Context controls, bool keep_back, uint32_t review, uint32_t sent) {
  const auto gesture = press.release(now, boot, controls, keep_back, review);
  // A queued SPI transfer may have completed between the two edges.
  if (review && gesture != rlcd_buttons::Gesture::KeyHold &&
      (!rlcd_buttons::hints_visible || sent != rlcd_display::hint_id(controls, review)))
    return rlcd_buttons::Gesture::None;
  return gesture;
}

inline bool editing(const rlcd_tools::Tools &tools) {
  using rlcd_tools::Tools;
  return deskclock::manual.field != deskclock::ManualClock::Idle ||
         deskclock::editor.field != deskclock::Editor::Clock ||
         deskclock::ring_duration_editor.field != deskclock::RingDurationEditor::Closed ||
         tools.choosing_preset() || tools.editing_time() || tools.editing_world() ||
         tools.screen == Tools::SlotTime || tools.screen == Tools::AlarmDelete || tools.screen == Tools::TimerName || tools.screen == Tools::ConfirmTimer ||
         tools.screen == Tools::VoiceTrainingMenu || tools.screen == Tools::VoiceTraining ||
         tools.screen == Tools::VoiceMode || tools.screen == Tools::PageVisibility ||
         tools.screen == Tools::LanguageSettings || tools.screen == Tools::Firmware;
}

inline esphome::webclock::VoiceResult page_action(deskclock::Menu &menu, rlcd_tools::Tools &tools,
    const esphome::webclock::VoiceCommand &command, uint64_t now, const rlcd_tools::Prefs &prefs) {
  using deskclock::Menu;
  using rlcd_tools::Tools;
  using namespace esphome::webclock;
  if (editing(tools) || tools.screen == Tools::AlarmPreview) return {VoiceStatus::InvalidState};

  VoiceResult result{VoiceStatus::Applied};
  if (command.tool == VoiceTool::Display) {
    if (command.verb == VoiceVerb::Next) {
      // A physical Select in a submenu would move the cursor instead of turning the page.
      if (!menu.page_by(1)) return {VoiceStatus::InvalidState};
    } else {
      constexpr std::array pages{Menu::Clock, Menu::World, Menu::NextAlarms, Menu::Week, Menu::Timer,
                                 Menu::Pomodoro, Menu::Stopwatch, Menu::Settings, Menu::Settings};
      static_assert(pages.size() == voice_pages.size());
      const auto index = static_cast<size_t>(command.page);
      if (command.verb != VoiceVerb::ShowPage || index >= pages.size()) return {VoiceStatus::InvalidState};
      menu.page = pages[index];
    }
  } else {
    if (command.tool > VoiceTool::Stopwatch || !voice_supported(command.tool, command.verb))
      return {VoiceStatus::InvalidState};
    result = tools.voice_action(command, now, prefs);
    if (result.status != VoiceStatus::Applied) return result;
    menu.page = command.tool == VoiceTool::Timer ? Menu::Timer :
                command.tool == VoiceTool::Pomodoro ? Menu::Pomodoro : Menu::Stopwatch;
  }
  // An explicitly requested hidden page lasts only until the next navigation.
  menu.close();
  tools.screen = Tools::Closed;
  if (command.verb == VoiceVerb::ShowPage && command.page == VoicePage::Voice) {
    menu.open();
    menu.item = Menu::VoiceSettings;
    tools.row = 0;
    tools.screen = rlcd_tools::Tools::VoiceSettings;
  }
  return result;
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
  if (editing(tools)) return false;
  switch (tools.screen) {
    case Tools::Closed:
      if (menu.page == Menu::Muse) return false;
      if (!menu.active() || menu.preferences()) return true;
      return menu.item != Menu::Connection && menu.item != Menu::Usb && menu.item != Menu::PhonePair &&
             menu.item != Menu::Time && menu.item != Menu::Alarm && menu.item != Menu::AlarmDuration &&
             menu.item != Menu::VoiceSettings && menu.item != Menu::SystemSettings && menu.item != Menu::CheckUpdate;
    case Tools::Actions:
      return tools.row == 0;  // Changing settings and resetting timers require a physical key.
    case Tools::AlarmSound: return tools.row == 1;
    case Tools::StatusBar:
    case Tools::PageList:
    case Tools::CalendarMemos: return true;
    default: return false;
  }
}

}  // namespace rlcd_voice
