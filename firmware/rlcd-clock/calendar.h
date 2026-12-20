#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <string>

#include "calendar_data.h"
#if __has_include("esphome/components/webclock/desk_sync.h")
#include "esphome/components/webclock/desk_sync.h"
#else
#include "desk_sync.h"
#endif

namespace rlcd_calendar {

struct Month {
  std::chrono::sys_days first;
  int weekday, days;

  constexpr Month(int year, int month)
      : first(std::chrono::year(year) / month / 1),
        weekday(std::chrono::weekday(first).c_encoding()),
        days(unsigned((std::chrono::year(year) / month / std::chrono::last).day())) {}

  constexpr int rows() const { return (weekday + days + 6) / 7; }
};

// Resolve pagination before sizing the button strip. The same rows are
// consumed by the renderer, including when a weekly summary is all we have.
struct MemoList {
  std::vector<const esphome::webclock::DeskMessage *> memos;
  std::vector<const esphome::webclock::CalendarDay *> upcoming;
  bool remote{}, more{};
  size_t total{}, pages{1};

  void measure(const esphome::webclock::DeskTicker &data, int32_t today, bool reminders, bool calendar,
               bool retained, bool expanded, bool syncing) {
    using esphome::webclock::DeskAgenda;
    *this = {};
    if (retained || !data.week.front().day || data.week.front().day == today)
      for (const auto &message : data.messages)
        if (message.visible(reminders, calendar)) memos.push_back(&message);
    const auto filter = DeskAgenda::filter(reminders, calendar);
    if (!expanded || !filter) return;
    const auto &agenda = data.agenda;
    remote = agenda.view == filter && (!syncing || !agenda.rows.empty());
    if (!remote && calendar)
      for (const auto &entry : data.week)
        if (entry.day > today && entry.count) upcoming.push_back(&entry);
    const auto available = remote ? agenda.rows.size() : memos.size() + upcoming.size();
    total = std::min(available, DeskAgenda::batch);
    pages = remote ? agenda.pages() : std::max(size_t{1}, (total + DeskAgenda::page_size - 1) / DeskAgenda::page_size);
    more = remote ? agenda.more : available > total;
  }
};

struct Almanac {
  int month{}, day{};
  const char *term{};
};

constexpr Almanac almanac(int year, int month, int day) {
  const int index = year - first_almanac_year;
  if (index < 0 || index >= int(std::size(years))) return {};

  const auto &data = years[index];
  const auto first = Month(year, 1).first;
  const int ordinal = (Month(year, month).first - first).count() + day;
  Almanac result;
  for (const auto &start : data.moons) {
    if (!start.month || start.day > ordinal) break;
    result = {start.month, ordinal - start.day + 1, nullptr};
  }
  constexpr const char *terms[] = {"小寒", "大寒", "立春", "雨水", "驚蟄", "春分", "清明", "穀雨",
      "立夏", "小滿", "芒種", "夏至", "小暑", "大暑", "立秋", "處暑", "白露", "秋分",
      "寒露", "霜降", "立冬", "小雪", "大雪", "冬至"};
  const int term = (month - 1) * 2;
  for (int i = term; i < term + 2; ++i)
    if (data.terms[i] == day) result.term = terms[i];
  return result;
}

inline std::string lunar_label(const Almanac &date) {
  constexpr const char *days[] = {"", "初一", "初二", "初三", "初四", "初五", "初六", "初七", "初八", "初九", "初十",
      "十一", "十二", "十三", "十四", "十五", "十六", "十七", "十八", "十九", "二十", "廿一", "廿二", "廿三", "廿四",
      "廿五", "廿六", "廿七", "廿八", "廿九", "三十"};
  constexpr const char *months[] = {"", "正月", "二月", "三月", "四月", "五月", "六月", "七月", "八月", "九月", "十月", "冬月", "臘月"};
  if (date.day != 1) return days[date.day];
  if (date.month < 0) return std::string("閏") + months[-date.month];
  return months[date.month];
}

struct MemoScroll {
  uint32_t started{}, revision{};
  bool visible{};
  int page{-1}, longest{}, position{};

  void begin(bool showing, uint32_t next_revision, uint32_t now, int next_page = -1) {
    if (!visible || revision != next_revision || page != next_page) {
      started = now;
      position = 0;
    }
    visible = showing;
    revision = next_revision;
    page = next_page;
    longest = 0;
  }

  int offset(int text_width, int available, uint32_t now) {
    const int distance = text_width - available;
    if (distance <= 0) return 0;
    longest = std::max(longest, distance);
    return page < 0 ? travel(distance, 3, now) : std::min(position, distance);
  }

  bool advance(uint32_t now) {
    if (!longest) return false;
    if (page < 0) return true;  // The month sidebar scrolls each row independently.
    // One pass for the entire list. Do not redraw during the pauses at either end.
    const int next = travel(longest, 10, now);
    if (next == position) return false;
    position = next;
    return true;
  }

 private:
  int travel(int distance, int pixels_per_step, uint32_t now) const {
    constexpr int pause_steps = 4;
    const int travel_steps = (distance + pixels_per_step - 1) / pixels_per_step;
    const int step = (now - started) / 250 % (travel_steps + 2 * pause_steps);
    return std::clamp((step - pause_steps) * pixels_per_step, 0, distance);
  }
};

inline MemoScroll memo_scroll, service_scroll;

}  // namespace rlcd_calendar
