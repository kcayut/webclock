#pragma once
#include "clock_tools.h"
#include "home.h"

namespace rlcd_tools {

struct AlarmItem {
  std::string key;
  std::string_view name;
  int minute;
  bool enabled;
  int slot = -1;
  uint32_t revision = 0;
  bool locked = false, vacant = false;

  bool daily() const { return key == "daily"; }
  bool removable() const { return slot >= 0 && !locked && !vacant; }
  bool assigned() const { return slot < 0 && !daily(); }

  template<class Service>
  static std::vector<AlarmItem> list(const Service &service, int saved, Language lang) {
    std::vector<AlarmItem> result;
    result.push_back({"daily", deskclock::translate(lang, deskclock::Text::DailyAlarm), saved % 1440, saved >= 1440});
    int index = 0;
    std::optional<AlarmItem> add;
    for (const auto &slot : service.local_alarms.book().slots) {
      const auto &v = slot.value;
      if (!v.empty()) result.push_back({"s" + std::to_string(index), v.name, v.minute, v.enabled,
                                        index, slot.rev, slot.conflict});
      else if (!add && !slot.conflict)
        add = AlarmItem{"s" + std::to_string(index), localized(lang, "+ Add alarm", "+ 新增鬧鐘", "+ アラーム追加"),
                        420, false, index, slot.rev, false, true};
      ++index;
    }
    if (add) result.push_back(*add);
    for (const auto &row : service.remote_alarms()) {
      const bool audible = row.enabled && !row.silent && row.volume;
      result.push_back({"r:" + row.id, row.name, row.minute_of_day, audible && !row.muted_on_device,
                        -1, 0, !audible || !service.private_sync_allowed()});
    }
    return result;
  }
};

inline const char *tone_label(Language lang, int value) {
  switch (value) {
    case 1: return "alarm.wav";
    case 2: return localized(lang, "Chime", "提示音", "チャイム");
    case 3: return localized(lang, "Beep", "短音", "短音");
    case 4: return "WAV 1";
    case 5: return "WAV 2";
    case 6: return "WAV 3";
    case 7: return "WebClock";
    default: return localized(lang, "Default", "跟隨預設", "既定");
  }
}

// Reserve the status and time first. The name (including the add action) gets the rest.
template<int Size, class Display, class Font, class Atlas, class Color>
void draw_alarm_row(Display &display, const Font &font, const Font &small, const Atlas &atlas,
                    const std::string &name, std::string_view time, std::string_view state,
                    int y, int height, Color color) {
  const int center = y + height / 2;
  int right = 372;
  auto trailing = [&](const auto &face, std::string_view value) {
    if (value.empty()) return;
    const rlcd_home::Run run(face, value);
    right -= run.width;
    run.draw(display, face, value, right, center, run.width, std::min(run.height(), height - 2), color);
    right -= 12;
  };
  trailing(small, state);
  trailing(font, time);
  constexpr int left = 28;
  bool native = true;
  for (size_t pos = 0; pos < name.size() && native;)
    native = font.find_glyph(deskclock::next_char(name, pos)) != nullptr;
  if (native) {
    const rlcd_home::Run run(font, name);
    if (run.width <= right - left && run.height() <= height - 2) {
      run.draw(display, font, name, left, center, run.width, run.height(), color);
      return;
    }
  }
  // User-defined names can contain glyphs outside the menu font subset.
  const auto label = rlcd_home::fit_message<Size>(name, right - left);
  rlcd_home::draw_clipped<Size, true>(display, atlas, label, left, center - Size / 2, color, 0, right, left);
}

struct AlarmMenu {
  enum class Master { Unset, EnableDaily, Pause, Resume };
  Master master = Master::Unset;
  std::string selected = "daily";
  deskclock::Editor slot_editor;
  uint32_t slot_rev{};
  bool creating{};
  uint8_t preview_tone = 1;
  bool blink_off = false;
  uint32_t blink_start = 0;
  int last_digit = -1;

  bool blink(uint32_t now, int digit, bool key) {
    if (key || digit != last_digit) blink_start = now;
    last_digit = digit;
    const bool off = digit > 0 && (now - blink_start) % 1200 >= 1050;
    if (off == blink_off) return false;
    blink_off = off;
    return true;
  }

  void select(const AlarmItem &item) {
    selected = item.key;
    slot_rev = item.revision;
    creating = item.vacant;
  }

  size_t index(const std::vector<AlarmItem> &rows) const {
    return std::find_if(rows.begin(), rows.end(), [&](const auto &item) { return item.key == selected; }) - rows.begin();
  }

  static bool active(Tools::Screen screen) {
    return screen == Tools::AlarmActions || screen == Tools::AlarmSound ||
           screen == Tools::AlarmList || screen == Tools::AlarmDetail || screen == Tools::SlotTime ||
           screen == Tools::AlarmDelete;
  }

  // Check both when rendering and before dispatching a key. A new alarm can
  // occupy the same slot while a frame or a button press is in flight.
  bool reconcile(Tools &tools, const std::vector<AlarmItem> &rows, bool snoozing, bool muted) {
    if (tools.screen == Tools::AlarmActions) {
      // Sync can change the meaning of the first row without changing the
      // cursor. Bind the action to the same frame as the displayed label.
      const auto previous = master;
      master = muted ? Master::Resume : any_enabled(rows) ? Master::Pause : Master::EnableDaily;
      const bool changed = tools.row == Tools::ToggleAlarm && previous != Master::Unset && previous != master;
      if (!changed && (tools.row != Tools::CancelSnooze || snoozing)) return true;
      tools.row = Tools::ToggleAlarm;
    } else {
      master = Master::Unset;
      if (!active(tools.screen) || tools.screen == Tools::AlarmSound) return true;
      const auto i = index(rows);
      if (i < rows.size()) {
        const auto &item = rows[i];
        if (tools.screen == Tools::AlarmDelete) {
          if (item.removable() && item.revision == slot_rev) return true;
        } else if (item.slot < 0 || (item.revision == slot_rev && item.vacant == creating)) return true;
      }
      selected = "daily";
      tools.screen = Tools::AlarmList;
      tools.row = Tools::ListEntry;
    }
    ++tools.alarm_view;
    tools.alarm_changed = true;
    return false;
  }

  static bool any_enabled(const std::vector<AlarmItem> &rows) {
    return std::any_of(rows.begin(), rows.end(), [](const auto &item) { return item.enabled; });
  }

  template<class Service, class Save, class Upload>
  void key(Tools &tools, Menu::Key key, Service &service, const std::vector<AlarmItem> &rows,
           int skip, int minute, int duration, uint64_t now, Save save, Upload upload) {
    service.clear_desk_save_error();
    auto &screen = tools.screen;
    auto &row = tools.row;
    const bool snoozing = service.next_snooze(1, uint32_t(now), 1) != 0;
    if (!reconcile(tools, rows, snoozing, service.alarms_muted())) return;
    ++tools.alarm_view;
    tools.alarm_changed = false;
    const auto i = index(rows);
    if (screen == Tools::AlarmActions) {
      const auto action = master;
      master = Master::Unset;  // The next frame reflects our own action.
      if (key == Menu::Back) screen = Tools::Closed;
      else if (key == Menu::Select) row = (row + 1) % (snoozing ? 4 : 3);
      else if (row == Tools::ToggleAlarm) {
        if (action == Master::Resume) service.set_alarms_muted(false);
        else if (action == Master::Pause) service.set_alarms_muted(true);
        else if (action == Master::EnableDaily) save(rows.front().minute + 1440);
      } else if (row == Tools::ListEntry) {
        selected = "daily";
        screen = Tools::AlarmList;
      } else if (row == Tools::SoundEntry) {
        screen = Tools::AlarmSound;
        row = 0;
      } else {
        if (snoozing) service.cancel_snoozes();
        row = 0;
      }
      return;
    }
    if (screen == Tools::AlarmList) {
      if (key == Menu::Back) { screen = Tools::AlarmActions; row = Tools::ListEntry; }
      else if (key == Menu::Select) select(rows[(i + 1) % rows.size()]);
      else if (rows[i].vacant) {
        creating = true;
        slot_rev = rows[i].revision;
        slot_editor.begin(1440 + rows[i].minute, 0, 0);
        slot_editor.field = deskclock::Editor::Hour;
        screen = Tools::SlotTime;
        row = 0;
      } else { slot_rev = rows[i].revision; screen = Tools::AlarmDetail; row = 0; }
      return;
    }
    if (screen == Tools::AlarmDelete) {
      if (key == Menu::Select) row = !row;
      else if (key == Menu::Back || !row) { screen = Tools::AlarmDetail; row = 4; }
      else if (key == Menu::Confirm && service.remove_slot(rows[i].slot, slot_rev)) {
        screen = Tools::AlarmList;
        selected = "daily";
        row = Tools::ListEntry;
      } else row = 0;
      return;
    }
    const bool defaults = screen == Tools::AlarmSound;
    if (screen == Tools::SlotTime) {
      const auto &item = rows[i];
      if (key == Menu::Back || item.slot < 0 || creating != item.vacant) {
        screen = creating || item.vacant ? Tools::AlarmList : Tools::AlarmDetail;
        return;
      }
      if (key == Menu::Select) slot_editor.select();
      else if (slot_editor.field == deskclock::Editor::Units) {
        if (service.adjust_slot(item.slot, slot_rev, slot_editor.draft % 1440, creating || item.enabled, creating)) {
          slot_rev = service.local_alarms.book().slots[item.slot].rev;
          creating = false;
          screen = Tools::AlarmDetail;
        }
      } else slot_editor.field = deskclock::Editor::Field(slot_editor.field + 1);
      return;
    }
    if (key == Menu::Back) {
      screen = defaults ? Tools::AlarmActions : Tools::AlarmList;
      row = defaults ? Tools::SoundEntry : Tools::ListEntry;
      return;
    }
    const auto &item = rows[defaults ? 0 : i];
    const bool removable = !defaults && item.removable();
    if (key == Menu::Select) { row = (row + 1) % (removable ? 5 : 4); return; }
    if (row == 4 && removable) {
      screen = Tools::AlarmDelete;
      row = 0;
      return;
    }
    const std::string target = defaults ? "default" : selected;
    if (row == (defaults ? 0 : 2)) {
      if (!defaults && item.assigned() && !service.private_sync_allowed()) return;
      auto next = (service.tone(target) + 1) % 8;
      service.set_tone(target, defaults && !next ? 1 : next);
    } else if (row == (defaults ? 1 : 3)) {
      preview_tone = service.tone(target);
      if (!preview_tone) preview_tone = service.tone("default");
      tools.preview_parent = screen;
      tools.preview_started = now;
      screen = Tools::AlarmPreview;
    } else if (defaults) {
      if (row == 2) deskclock::ring_duration_editor = {deskclock::RingDurationEditor::Tens, duration};
      else upload();
    } else if (!row && !item.locked) {
      if (item.daily()) save(item.minute + (item.enabled ? 0 : 1440));
      else if (item.slot >= 0) {
        if (service.adjust_slot(item.slot, slot_rev, item.minute, !item.enabled, false))
          slot_rev = service.local_alarms.book().slots[item.slot].rev;
      }
      else service.toggle_remote_alarm(item.key.substr(2));
    } else if (row == 1 && !item.locked) {
      if (item.daily()) {
        auto &edit = deskclock::editor;
        edit.begin(item.minute + (item.enabled ? 1440 : 0), skip, minute);
        if (!item.enabled) edit.field = deskclock::Editor::Hour;
      } else if (item.slot >= 0) {
        creating = false;
        slot_rev = item.revision;
        slot_editor.begin(item.minute + (item.enabled ? 1440 : 0), 0, 0);
        slot_editor.field = deskclock::Editor::Hour;
        screen = Tools::SlotTime;
      }
    }
  }
};
inline AlarmMenu alarms;
}  // namespace rlcd_tools
