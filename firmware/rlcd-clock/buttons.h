#pragma once

#include <cstdint>

namespace rlcd_buttons {
enum class Context { Page, SinglePage, Settings, Menu, Adjust, BackOnly, ConfirmBack, Ringing, StopPrompt, Unavailable };
enum class Gesture { None, KeyTap, KeyHold, BootTap };
enum class Action { None, Select, Confirm, Back };

constexpr bool in_page(Context context) { return context == Context::Page || context == Context::SinglePage; }

constexpr Action action(Context context, Gesture gesture) {
  if (context == Context::Unavailable) return Action::None;
  switch (gesture) {
    case Gesture::None: break;
    case Gesture::KeyTap:
      if (in_page(context)) return Action::Confirm;
      if (context == Context::Settings || context == Context::Menu || context == Context::Adjust) return Action::Select;
      break;
    case Gesture::KeyHold:
      if (!in_page(context) && context != Context::Ringing) return Action::Back;
      break;
    case Gesture::BootTap:
      if (context == Context::Page) return Action::Select;
      if (context != Context::SinglePage && context != Context::BackOnly) return Action::Confirm;
      break;
  }
  return Action::None;
}

struct Press {
  static constexpr uint32_t hold_ms = 650;
  bool down = false;
  bool armed = false;
  uint32_t started = 0;

  void begin(bool visible, uint32_t now) {
    down = true;
    armed = visible;
    started = now;
  }
  Gesture release(uint32_t now, bool boot) {
    if (!down) return Gesture::None;
    down = false;
    if (!armed) return Gesture::None;
    const bool held = now - started >= hold_ms;
    if (boot) return held ? Gesture::None : Gesture::BootTap;
    return held ? Gesture::KeyHold : Gesture::KeyTap;
  }
};

inline bool hints_visible = false;
inline Press key_press, boot_press;
inline Context (*context)() = [] { return Context::Page; };
}  // namespace rlcd_buttons
