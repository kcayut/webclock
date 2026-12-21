#pragma once

#include "ui_language.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <string>

namespace deskclock {
// Stored in ESPHome preferences on each desk clock.
struct DisplayPrefs {
  enum TimeStyle : uint8_t { H24, H12, HideTime };
  enum DateStyle : uint8_t { Full, Short, HideDate, FullWithWeekday, YearDate, DateOnly, WeekdayOnly };
  TimeStyle time_style = H24;
  DateStyle date_style = Full;
  bool alarms = true, reminders = true, calendar = true, battery = true;

  int hour(int h) const { return time_style == H12 ? (h + 11) % 12 + 1 : h; }
  const char *date_pattern() const { return date_style == Short ? "%m / %d" : "%Y / %m / %d"; }

  bool rlcd_show_date() const { return date_style != HideDate && date_style != WeekdayOnly; }
  bool rlcd_show_year() const { return date_style == FullWithWeekday || date_style == YearDate; }
  bool rlcd_show_weekday() const { return date_style != HideDate && date_style != YearDate && date_style != DateOnly; }
  void cycle_rlcd_date() {
    switch (date_style) {
      case Full:
      case Short: date_style = DateOnly; break;
      case DateOnly: date_style = FullWithWeekday; break;
      case FullWithWeekday: date_style = YearDate; break;
      case YearDate: date_style = WeekdayOnly; break;
      case WeekdayOnly: date_style = HideDate; break;
      default: date_style = Short; break;
    }
  }
};

struct Menu {
  enum Item {
    Time, Alarm, BleSetup, Usb, Display, AlarmDuration, PhonePair, UnpairServer, StatusBar, Connection, PageVisibility,
    LanguageSelection, VoiceSettings, RetainedAlarms, About, CheckUpdate, DisplaySettings, SystemSettings, Count
  };
  enum Screen { Home, List, Preferences, ClockList, CalendarPreferences };
  // Page values are also the bit positions in the saved visibility mask.
  enum Page { Clock, NextAlarms, Week, World, Stopwatch, Timer, Pomodoro, Settings, Muse, PageCount };
  static_assert(PageCount <= 16);
  static constexpr uint16_t all_pages = (1u << PageCount) - 1;
  static constexpr std::array page_order{Clock, NextAlarms, Week, World, Stopwatch, Timer, Pomodoro, Muse, Settings};
  static_assert(page_order.size() == PageCount && page_order.back() == Settings);
  static constexpr int configurable_pages = page_order.size() - 1;
  static constexpr Page configurable_page(int row) { return page_order[row]; }
  enum Key { Select, Confirm, Back };
  enum Option { UiLanguage, TimeFormat, DateFormat, AlarmStatus, Reminders, Calendar, Battery, Order, Sizes, AlarmSize, HomeMemos, Motion, Power };

  Screen screen = Home;
  Item item = Time;
  Option option = UiLanguage;
  Page page = Clock;
  bool pages_enabled = false;
  bool server_paired = false;
  bool retained_alarms = false;
  int retained_alarm_row = -1;
  bool (*tool_key)(Key) = nullptr;
  Screen preferences_parent = List;
  static constexpr Item rlcd_items[] = {DisplaySettings, Connection, VoiceSettings, LanguageSelection, SystemSettings};
  static constexpr Option rlcd_options[] = {TimeFormat, DateFormat, Order, Sizes, AlarmSize, HomeMemos, Motion, Power};

  bool active() const { return screen != Home; }
  bool handle_tool(Key key) const { return tool_key && tool_key(key); }
  uint16_t visible_pages() const { return visible_pages_; }
  int visible_page_count() const { return std::popcount(visible_pages_); }
  bool page_visible(Page target) const { return (visible_pages_ & (1u << target)) != 0; }
  void restore_visible_pages(uint16_t mask) {
    visible_pages_ = (mask | (1u << Settings)) & all_pages;
    if (!page_visible(page)) page_by(1);
  }
  void set_page_visible(Page target, bool visible) {
    const auto bit = 1u << target;
    restore_visible_pages(visible ? visible_pages_ | bit : visible_pages_ & ~bit);
  }
  bool page_by(int direction) {
    if (!pages_enabled || direction == 0) return false;
    const int step = direction > 0 ? 1 : -1;
    int index = std::find(page_order.begin(), page_order.end(), page) - page_order.begin();
    Page next;
    do {
      index = (index + step + PageCount) % PageCount;
      next = page_order[index];
      if (next == page) return false;
    } while (!page_visible(next));
    page = next;
    return true;
  }
  bool preferences() const { return screen == Preferences || screen == CalendarPreferences; }
  int row_count() const {
    if (screen == ClockList || screen == CalendarPreferences) return 2;
    if (preferences()) return pages_enabled ? int(sizeof(rlcd_options) / sizeof(*rlcd_options)) : int(Battery);
    return pages_enabled ? int(sizeof(rlcd_items) / sizeof(*rlcd_items)) : int(server_paired ? UnpairServer : PhonePair) + 1 + retained_alarms;
  }
  Item list_item(int row) const {
    if (screen == ClockList) return row ? Display : Time;
    if (pages_enabled) return rlcd_items[row];
    if (retained_alarms && row == int(server_paired ? UnpairServer : PhonePair) + 1) return RetainedAlarms;
    return static_cast<Item>(row);
  }
  Option preference(int row) const {
    if (screen == CalendarPreferences) return static_cast<Option>(Reminders + row);
    return pages_enabled ? rlcd_options[row] : static_cast<Option>(row);
  }
  int selected() const {
    if (screen == ClockList) return item == Display;
    if (screen == CalendarPreferences) return option - Reminders;
    for (int row = 0; row < row_count(); ++row) {
      if (preferences() ? preference(row) == option : list_item(row) == item) return row;
    }
    return 0;
  }
  void open() { screen = List; item = list_item(0); }
  void open_page() {
    if (pages_enabled && page == Clock) { screen = ClockList; item = Time; }
    else if (pages_enabled && page == Week) { screen = CalendarPreferences; option = Calendar; }
    else open();
  }
  void open_preferences() { preferences_parent = screen; screen = Preferences; option = preference(0); }
  void next() {
    int row = (selected() + 1) % row_count();
    if (preferences()) option = preference(row);
    else item = list_item(row);
  }
  void back() { screen = screen == Preferences ? preferences_parent : Home; }
  void close() { screen = Home; }

  std::string row_label(int row, const DisplayPrefs &p, Language language) const {
    static constexpr Text items[] = {Text::SetTime, Text::DailyAlarm, Text::BleSetup, Text::UsbPair, Text::Display,
                                     Text::AlarmDuration, Text::PhonePair, Text::UnpairServer};
    if (!preferences()) {
      const auto entry = list_item(row);
      if (entry == RetainedAlarms)
        return language == Language::TraditionalChinese ? "遠端鬧鐘" :
               language == Language::Japanese ? "リモートアラーム" : "Remote alarms";
      return entry <= UnpairServer ? translate(language, items[entry]) : "";
    }
    row = preference(row);
    if (row > Battery) return {};
    static constexpr Text options[] = {Text::Language, Text::Time, Text::Date, Text::AlarmStatus,
                                       Text::Reminders, Text::Calendar, Text::Battery};
    std::string label = std::string(translate(language, options[row])) + "  ";
    if (row == UiLanguage) return label + language_name(language);
    Text value = Text::Hidden;
    switch (row) {
      case TimeFormat: value = p.time_style == DisplayPrefs::H24 ? Text::Hours24 : p.time_style == DisplayPrefs::H12 ? Text::Hours12 : Text::Hidden; break;
      case DateFormat:
        if (pages_enabled) {
          if (!p.rlcd_show_date() && p.rlcd_show_weekday()) return label + translate(language, Text::Weekday);
          if (p.rlcd_show_date())
            label += p.rlcd_show_year() ? (language == Language::English ? "Y/M/D" : "年/月/日") :
                                         (language == Language::English ? "M/D" : "月/日");
          else label += translate(language, Text::Hidden);
          if (p.rlcd_show_date() && p.rlcd_show_weekday()) {
            label += " + ";
            label += translate(language, Text::Weekday);
          }
          return label;
        }
        value = p.date_style == DisplayPrefs::HideDate ? Text::Hidden :
            p.date_style == DisplayPrefs::Short ? Text::ShortDate : Text::FullDate;
        break;
      case AlarmStatus: value = p.alarms ? Text::Shown : Text::Hidden; break;
      case Reminders: value = p.reminders ? Text::Shown : Text::Hidden; break;
      case Calendar: value = p.calendar ? Text::Shown : Text::Hidden; break;
      case Battery: value = p.battery ? Text::Shown : Text::Hidden; break;
      default: break;
    }
    return label + translate(language, value);
  }

  void change(DisplayPrefs &p, Language &language) {
    switch (option) {
      case UiLanguage: language = next_language(language); break;
      case TimeFormat: p.time_style = static_cast<DisplayPrefs::TimeStyle>((p.time_style + 1) % 3); break;
      case DateFormat:
        if (pages_enabled) p.cycle_rlcd_date();
        else p.date_style = static_cast<DisplayPrefs::DateStyle>((p.date_style + 1) % 3);
        break;
      case AlarmStatus: p.alarms = !p.alarms; break;
      case Reminders: p.reminders = !p.reminders; break;
      case Calendar: p.calendar = !p.calendar; break;
      case Battery: p.battery = !p.battery; break;
      default: break;
    }
  }

 private:
  uint16_t visible_pages_ = all_pages;
};

inline Menu menu;
}  // namespace deskclock
