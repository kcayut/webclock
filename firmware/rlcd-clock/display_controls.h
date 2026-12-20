#pragma once

#include "buttons.h"
#include "clock_tools.h"
#if __has_include("esphome/components/webclock/alarm_session.h")
#include "esphome/components/webclock/alarm_session.h"
#else
#include "alarm_session.h"
#endif

namespace rlcd_display {
using rlcd_buttons::Action;
using rlcd_buttons::Context;
using rlcd_buttons::Gesture;
using rlcd_tools::Tools;

enum class HintPolicy { Hidden, Timed, Fixed };
constexpr int status_height = 29;

// Bottom is exclusive. The footer and any action notes keep their own space.
struct Rows {
  int top, step;

  constexpr Rows(int first, int bottom, int count, int limit = 300)
      : top(first), step(count > 0 ? std::clamp((bottom - first) / count, 0, limit) : 0) {}
  constexpr int y(int row) const { return top + step * row; }
  constexpr int center(int row) const { return y(row) + step / 2; }
};

struct Layout {
  int hint_height;
  constexpr int status_y() const { return hint_height + 15; }
  constexpr int header_y() const { return hint_height + status_height; }
  constexpr int body_y(int y, bool home) const {
    const int inset = home ? hint_height : header_y();
    return y + inset * std::clamp(276 - y, 0, 235) / 235;
  }
  constexpr Rows alarms() const { return {header_y() + 45, 258, 4, 52}; }
  constexpr Rows memos(int count) const { return {header_y(), 272, count, 32}; }
  constexpr Rows settings(int count, int bottom = 298) const { return {header_y() + 44, bottom, count}; }
};

// The visibility timeout never determines which gesture a page accepts.
constexpr HintPolicy hint_policy(Context controls, bool settings, bool guided, bool voice) {
  if (alarm_hints(controls) || controls == Context::PairingReview) return HintPolicy::Fixed;
  if (controls == Context::Unavailable || (settings && voice)) return HintPolicy::Hidden;
  return settings && guided ? HintPolicy::Fixed : HintPolicy::Timed;
}

constexpr bool device_settings(Context controls, bool settings, bool pairing) {
  return settings && !pairing && controls != Context::Ringing && !alarm_hints(controls);
}

constexpr bool alarm_menu_review(const Tools &tools) {
  return tools.screen == Tools::AlarmList || tools.screen == Tools::AlarmDetail ||
         tools.screen == Tools::AlarmDelete || tools.screen == Tools::AlarmActions || tools.screen == Tools::AlarmSound;
}

// Different screens can share a Context. Carry the step and selection
// through the SPI completion receipt.
inline uint32_t review_id(const Tools &tools, bool incoming, uint8_t step = 0, uint8_t selection = 0) {
  // A queued list redraw must not turn a second tap into a toggle or deletion.
  if (alarm_menu_review(tools)) return 0x800000u | (tools.alarm_view & 0x7fffffu);
  if (tools.screen == Tools::VoiceTrainingMenu && tools.row == Tools::ReceiveTrainingEntry) return 1;
  if (tools.screen != Tools::VoicePhrase || !incoming) return 0;
  return 2u | (uint32_t(step) << 2) | (uint32_t(selection) << 10);
}

constexpr uint32_t hint_id(Context controls, uint32_t review) {
  return uint32_t(controls) | (review << 8);
}

constexpr bool needs_receipt(Context controls, uint32_t review) {
  return review && (controls == Context::Menu || controls == Context::ConfirmBack || controls == Context::BackOnly);
}

template<class Words>
uint32_t selected_review(Context controls, const Tools &tools, const Words &words) {
  const auto review = review_id(tools, words.pulling || words.incoming(), words.step, words.action);
  return needs_receipt(controls, review) ? review : 0;
}

// Capture on the main loop only when the panel can actually render. A busy
// transfer coalesces redraws and must not preserve an outdated page or wake.
struct Frame {
  using View = std::array<uint8_t, 6>;
  View view{};
  Context controls{Context::Unavailable};
  esphome::webclock::AlarmSources alarms{};
  bool timer_alarm{}, settings{}, guided{}, voice{}, timed_visible{};
  bool stopwatch{}, paused{}, muse_talk{}, word_training{}, hide_left_tap{};
  uint32_t wake{}, review{};

  constexpr HintPolicy policy() const { return hint_policy(controls, settings, guided, voice); }
  constexpr bool visible() const {
    return policy() == HintPolicy::Fixed || (policy() == HintPolicy::Timed && timed_visible);
  }
  constexpr Action left() const { return action(controls, Gesture::KeyTap); }
  constexpr Action hold() const { return action(controls, Gesture::KeyHold); }
  constexpr Action right() const { return action(controls, Gesture::BootTap); }
  constexpr bool tap_left() const { return !hide_left_tap && left() != Action::None; }
  constexpr bool hold_left() const { return hold() != Action::None || muse_talk; }
  constexpr bool tap_right() const { return right() != Action::None; }
  constexpr bool reset() const { return stopwatch && paused; }
  constexpr bool two_rows() const { return (tap_left() && hold_left()) || reset(); }
  constexpr int top() const { return settings && two_rows() ? 3 : 8; }
  constexpr int step() const { return settings ? 13 : 14; }
  constexpr int button_height() const {
    return !visible() ? 0 : !two_rows() ? 24 : settings ? status_height : 24 + step();
  }
  constexpr int height(bool syncing) const {
    return voice ? button_height() + 28 : std::max(button_height(), syncing ? 24 : 0);
  }
  constexpr Layout layout(bool syncing) const { return {height(syncing)}; }
  constexpr uint32_t receipt() const {
    return visible() ? hint_id(controls, review) : uint32_t(Context::Unavailable);
  }
};

// ESPHome supplies the live page, alarm and voice values in clock.yaml.
inline Frame (*capture)(bool, bool, uint32_t) = [](bool, bool, uint32_t) { return Frame{}; };
}  // namespace rlcd_display
