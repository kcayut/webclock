#pragma once

#include <cstdint>

namespace rlcd_buttons {
enum class Context {
  Page, SinglePage, MusePage, MuseMenu, MuseBackOnly, MuseConfirmBack, Settings, Menu, Adjust,
  BackOnly, ConfirmBack, Recording, VoiceGuide, PairingGuide, PairingReview, Ringing, StopPrompt, Unavailable
};
enum class Gesture { None, KeyTap, KeyHold, BootTap };
enum class Action { None, Select, Confirm, Back, NextPairingPage };

constexpr bool in_page(Context context) {
  return context == Context::Page || context == Context::SinglePage || context == Context::MusePage;
}

constexpr Action action(Context context, Gesture gesture) {
  if (context == Context::Unavailable) return Action::None;
  switch (gesture) {
    case Gesture::None: break;
    case Gesture::KeyTap:
      if (in_page(context)) return Action::Confirm;
      if (context == Context::Settings || context == Context::Menu || context == Context::MuseMenu ||
          context == Context::Adjust) return Action::Select;
      break;
    case Gesture::KeyHold:
      if (!in_page(context) && context != Context::Ringing) return Action::Back;
      break;
    case Gesture::BootTap:
      if (context == Context::Page || context == Context::MusePage) return Action::Select;
      if (context == Context::PairingGuide) return Action::NextPairingPage;
      if (context != Context::SinglePage && context != Context::BackOnly && context != Context::MuseBackOnly)
        return Action::Confirm;
      break;
  }
  return Action::None;
}

struct Press {
  static constexpr uint32_t hold_ms = 650;
  bool down = false;
  bool armed = false;
  uint32_t started = 0;
  Context context_at_press = Context::Unavailable;

  void begin(bool visible, uint32_t now, Context context = Context::Unavailable) {
    down = true;
    armed = visible || context == Context::PairingReview || context == Context::Recording || context == Context::VoiceGuide;
    started = now;
    context_at_press = context;
  }
  Gesture release(uint32_t now, bool boot, Context context = Context::Unavailable, bool keep_back = false) {
    if (!down) return Gesture::None;
    down = false;
    const bool held = now - started >= hold_ms;
    if (context_at_press != context) {
      // Recording and download can finish while the user is holding Back.
      if (keep_back && held && !boot &&
          (context_at_press == Context::Recording || context_at_press == Context::BackOnly ||
           context_at_press == Context::ConfirmBack) &&
          (context == Context::Menu || context == Context::ConfirmBack)) return Gesture::KeyHold;
      return Gesture::None;
    }
    // With hints hidden, only a navigation hold can act on the first press.
    if (!armed && (boot || !held || context == Context::StopPrompt ||
                   action(context, Gesture::KeyHold) != Action::Back)) return Gesture::None;
    if (boot) return held ? Gesture::None : Gesture::BootTap;
    return held ? Gesture::KeyHold : Gesture::KeyTap;
  }
};

inline bool hints_visible = false;
inline Press key_press, boot_press;
inline Context (*context)() = [] { return Context::Page; };
}  // namespace rlcd_buttons
