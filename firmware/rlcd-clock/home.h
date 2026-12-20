#pragma once

#include "menu.h"
#include "ticker.h"
#include "ticker_metrics.h"
#include <algorithm>
#include <string_view>
#include <vector>

namespace rlcd_home {

inline const char *weekday(unsigned day, deskclock::Language language) {
  static constexpr const char *names[][7] = {
    {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"},
    {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"},
    {"日曜日", "月曜日", "火曜日", "水曜日", "木曜日", "金曜日", "土曜日"},
  };
  return day >= 1 && day <= 7 ? names[static_cast<unsigned>(language)][day - 1] : "";
}

template<class Font>
int time_width(const Font &face, const char *time) {
  int width = 0;
  for (auto c = time; *c; ++c) width += face.find_glyph(*c)->advance;
  return width;
}

template<class Display, class Font, class Color>
void draw_time(Display &display, const Font &face, const char *time, int x, int top, int height, Color ink,
               int width = 0, int hidden = -1) {
  const auto &zero = *face.find_glyph('0');
  constexpr int scale_unit = 256;
  const int horizontal_scale = width ? width * scale_unit / time_width(face, time) : scale_unit;
  int pen_x = 0;
  for (auto c = time; *c; ++c) {
    const auto &glyph = *face.find_glyph(*c);
    const int index = c - time;
    const bool hide = hidden == index || (hidden == 5 && index < 2);
    for (int row = 0; !hide && row < glyph.height; ++row) {
      const int source_y = glyph.offset_y - zero.offset_y + row;
      const int y = source_y * height / zero.height;
      const int rows = (source_y + 1) * height / zero.height - y;
      if (rows == 0) continue;
      for (int col = 0; col < glyph.width; ++col) {
        const int bit = row * glyph.width + col;
        if (!(glyph.data[bit / 8] & (0x80 >> (bit % 8)))) continue;
        const int column = (pen_x + glyph.offset_x + col) * horizontal_scale;
        for (int pixel = column / scale_unit; pixel < (column + horizontal_scale) / scale_unit; ++pixel)
          display.vertical_line(x + pixel, top + y, rows, ink);
      }
    }
    pen_x += glyph.advance;
  }
}

// Keep these separate from the original six-byte DisplayPrefs in flash.
struct FacePrefs {
  enum Motion : uint8_t { Auto, Scroll, Pages };
  uint8_t sizes = 0, alarm = 1, motion = Auto;
  bool date_first = false, memos = true;

  bool pages(bool idle) const { return motion == Pages || (idle && motion == Auto); }
  int alarm_height(int header, bool message, bool both_rows) const {
    const int preferred = alarm == 3 ? 43 : alarm == 2 ? 32 : 21;
    // Even with a voice strip, keep the smaller clock row readable.
    const int limit = std::max(21, (225 - header - 22) * 3 / 13);
    return message && both_rows ? std::min(preferred, limit) : preferred;
  }
  bool can_rest(bool moving) const { return !memos || motion != Scroll || !moving; }
  void change(deskclock::Menu::Option option, uint8_t &balanced) {
    using Menu = deskclock::Menu;
    switch (option) {
      case Menu::Order: date_first = !date_first; break;
      case Menu::Sizes: sizes = (sizes + 1) % 3; break;
      case Menu::AlarmSize: alarm = (alarm + 1) % 4; break;
      case Menu::HomeMemos: memos = !memos; break;
      case Menu::Motion: motion = (motion + 1) % 3; break;
      case Menu::Power: balanced = !balanced; break;
      default: break;
    }
  }
};

struct Layout {
  struct Row { int top{}, height{}; int center() const { return top + height / 2; } };
  Row time, date, status;
  Layout(const FacePrefs &p, int header, bool clock, bool caption, bool message, int status_height) {
    const int top = header + 5;
    const int bottom = message ? 225 : 279;
    status = {bottom - status_height, status_height};
    const int space = status.top - top - 4;
    if (!clock || !caption) {
      if (clock) time = {top, space};
      if (caption) date = {top, space};
      return;
    }
    // The extra 54 pixels with no ticker go equally to both rows.
    const int available = space - 7;
    const int extra = message ? 0 : 27;
    const int small = (available - 2 * extra) * 30 / 100 + extra;
    time.height = p.sizes == 0 ? available - small : p.sizes == 1 ? small : available / 2;
    date.height = available - time.height;
    time.top = p.date_first ? top + date.height + 7 : top;
    date.top = p.date_first ? top : top + time.height + 7;
  }
};

// Measure the ink, including English descenders. Both runs share the same
// row and width budget even for a full year and a holiday background.
struct Run {
  int width{}, top{1000}, bottom{};
  int height() const { return std::max(1, bottom - top); }
  template<class Font>
  Run(const Font &face, std::string_view s) {
    for (size_t i = 0; i < s.size();) {
      const auto &g = *face.find_glyph(deskclock::next_char(s, i));
      width += g.advance;
      top = std::min(top, int(g.offset_y));
      bottom = std::max(bottom, int(g.offset_y + g.height));
    }
  }

  template<class Display, class Font, class Color>
  void draw(Display &d, const Font &face, std::string_view s, int x, int center, int w, int h, Color ink) const {
    int pen = 0;
    for (size_t i = 0; i < s.size();) {
      const auto &g = *face.find_glyph(deskclock::next_char(s, i));
      for (int r = 0; r < g.height; ++r) {
        const int sy = g.offset_y - top + r;
        const int y = sy * h / height(), rows = (sy + 1) * h / height() - y;
        if (!rows) continue;
        for (int c = 0; c < g.width; ++c) {
          const int bit = r * g.width + c;
          if (!(g.data[bit / 8] & (0x80 >> (bit % 8)))) continue;
          const int sx = pen + g.offset_x + c;
          for (int col = sx * w / width; col < (sx + 1) * w / width; ++col)
            if (col >= 0 && col < w) d.vertical_line(x + col, center - h / 2 + y, rows, ink);
        }
      }
      pen += g.advance;
    }
  }
};

inline int battery_bars(float volts) {
  if (!(volts >= 2.5f && volts <= 4.35f)) return -1;
  // Coarse single-cell estimate from voltage, including while USB is connected.
  return (volts >= 3.5f) + (volts >= 3.7f) + (volts >= 3.9f) + (volts >= 4.1f);
}

inline int reminder_hour(std::string_view value) {
  if (value.size() != 5 || value[2] != ':') return -1;
  for (int i : {0, 1, 3, 4}) if (value[i] < '0' || value[i] > '9') return -1;
  const int hour = (value[0] - '0') * 10 + value[1] - '0';
  return hour < 24 && value[3] <= '5' ? hour : -1;
}

inline std::string reminder_time(const std::string &value, const deskclock::DisplayPrefs &prefs,
                                 deskclock::Language language) {
  if (prefs.time_style != deskclock::DisplayPrefs::H12) return value;
  const int hour = reminder_hour(value);
  if (hour < 0) return value;
  const int display_hour = prefs.hour(hour);
  std::string time = value;
  time[0] = '0' + display_hour / 10;
  time[1] = '0' + display_hour % 10;
  using deskclock::Text;
  const std::string period = deskclock::translate(language, hour < 12 ? Text::Am : Text::Pm);
  return language == deskclock::Language::English ? time + " " + period : period + " " + time;
}

template<int Size = tile_size>
inline int advance_width(uint32_t code) {
  const int width = code >= 0x20 && code <= 0x7e ? ascii_widths[code - 0x20] : tile_size;
  return (width * Size + tile_size - 1) / tile_size;
}

template<int Size = tile_size>
inline int message_width(std::string_view text) {
  size_t pos = 0;
  int width = 0;
  while (pos < text.size()) width += advance_width<Size>(deskclock::next_char(text, pos));
  return width;
}

template<int Size>
std::string fit_message(const std::string &text, int width) {
  if (message_width<Size>(text) <= width) return text;
  size_t pos = 0, end = 0;
  width -= advance_width<Size>(0x2026);
  while (pos < text.size()) {
    width -= advance_width<Size>(deskclock::next_char(text, pos));
    if (width < 0) break;
    end = pos;
  }
  return text.substr(0, end) + "…";
}

template<int Size>
std::string_view take_ascii_line(std::string_view &remaining, int width) {
  size_t length = 0;
  for (unsigned char ch : remaining) {
    width -= advance_width<Size>(ch);
    if (width < 0) break;
    ++length;
  }
  const auto line = remaining.substr(0, length);
  remaining.remove_prefix(length);
  return line;
}

struct Carousel {
  static constexpr int width = 376;
  static constexpr int font_size = 30;
  static constexpr uint32_t hold_ms = 1500, pixels_per_second = 48;
  std::vector<size_t> visible;
  size_t current{0};
  uint32_t revision{0}, started{0}, duration{0};
  unsigned preferences{0};
  std::string time;
  int x{0}, y{0};
  int text_width{0};
  bool paged{false};
  size_t first{0}, end{0};

  bool page_due(uint32_t now) const {
    return paged && !visible.empty() && duration && now - started >= duration;
  }

  std::string_view line(std::string_view text) const {
    if (!paged) return text;
    auto part = text.substr(first, end - first);
    while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
    return part;
  }

  template<class Data>
  bool page(const Data &data, const deskclock::DisplayPrefs &prefs, deskclock::Language language,
            uint32_t now, bool reset) {
    if (reset) {
      first = 0;
    } else {
      if (!page_due(now)) return false;
      if (end < data.messages[visible[current]].text.size()) {
        first = end;
      } else {
        current = (current + 1) % visible.size();
        first = 0;
      }
    }
    const auto &event = data.messages[visible[current]];
    const std::string_view text = event.text;
    time = reminder_time(event.time, prefs, language);
    int badge = time.empty() ? 0 : message_width(time) + 24;
    if (badge > width - font_size) {
      time.clear();
      badge = 0;
    }
    // Use the exact same advances as draw_clipped. Break English at spaces
    // when possible, and allow CJK and long unbroken words to fill the row.
    size_t word = first;
    bool previous_ascii = false;
    int used = badge;
    end = first;
    while (end < text.size()) {
      size_t next = end;
      const auto code = deskclock::next_char(text, next);
      const bool ascii = code > ' ' && code < 127;
      used += advance_width<font_size>(code);
      if (used > width) {
        if (word > first && ascii && previous_ascii) end = word;
        break;
      }
      if (!ascii) word = next;
      previous_ascii = ascii;
      end = next;
    }
    // Keep separators with the preceding page, but exclude them from
    // centering. A space immediately after a full row must not get a page.
    while (end < text.size() && text[end] == ' ') ++end;
    duration = visible.size() > 1 || first || end < text.size() ? 3000 : 0;
    text_width = badge + message_width<font_size>(line(text));
    x = (width - text_width) / 2;
    y = 0;
    started = now;
    return true;
  }

  template<class Data>
  bool update(const Data &data, uint32_t next_revision, const deskclock::DisplayPrefs &prefs,
              deskclock::Language language, uint32_t now, bool idle = false, bool enabled = true) {
    const unsigned selection = unsigned(prefs.reminders) | (unsigned(prefs.calendar) << 1) |
                               (unsigned(prefs.time_style) << 2) | (unsigned(language) << 4) | (unsigned(!enabled) << 6);
    const bool reset = next_revision != revision || selection != preferences || paged != idle;
    paged = idle;
    if (reset) {
      revision = next_revision;
      preferences = selection;
      visible.clear();
      for (size_t i = 0; i < data.messages.size(); ++i)
        if (enabled && data.messages[i].visible(prefs.reminders, prefs.calendar)) visible.push_back(i);
      current = 0;
      started = now;
    }
    if (visible.empty()) return reset;
    if (paged) return page(data, prefs, language, now, reset);
    const bool advance = !reset && now - started >= duration && (visible.size() > 1 || text_width > width);
    if (advance) {
      current = (current + 1) % visible.size();
      started = now;
    }
    if (reset || advance) {
      const auto &event = data.messages[visible[current]];
      time = reminder_time(event.time, prefs, language);
      text_width = message_width<font_size>(event.text) + (time.empty() ? 0 : message_width(time) + 24);
      duration = data.message_seconds * 1000u;
      if (text_width > width) {
        const uint32_t travel_ms = ((text_width - width) * 1000u + pixels_per_second - 1) / pixels_per_second;
        duration = std::max(duration, hold_ms * 2 + travel_ms);
      }
    }
    const uint32_t elapsed = now - started;
    const int remaining = 500 - std::min<uint32_t>(500, elapsed);
    // Start with the first character visible. Keep the last one on screen before rotating.
    const uint32_t moving = elapsed > hold_ms ? elapsed - hold_ms : 0;
    const int next_x = text_width > width ? -std::min(text_width - width, int(moving * pixels_per_second / 1000))
                       : (width - text_width) / 2 + (data.transition == Data::Left ? width * remaining / 500 : 0);
    const int next_y = data.transition == Data::Up ? 45 * remaining / 500 : 0;
    const bool changed = reset || advance || next_x != x || next_y != y;
    x = next_x;
    y = next_y;
    return changed;
  }
};
inline Carousel carousel;

template<int Size = tile_size, bool Bold = false, int Spacing = 0, class Display, class Atlas, class Color>
void draw_clipped(Display &display, const Atlas &atlas, std::string_view text, int x, int y,
                  Color ink, size_t pos = 0, int right = 388, int left = 12) {
  while (pos < text.size() && x < right) {
    const auto code = deskclock::next_char(text, pos);
    const int width = advance_width<Size>(code);
    if (x + width > left) {
      const int tile = deskclock::tile_index(code);
      const int tile_x = tile % tile_columns * tile_size;
      const int tile_y = tile / tile_columns * tile_size;
      const int first = std::max(0, left - x), end = std::min(width, right - x);
      for (int row = 0; row < Size; ++row)
        for (int col = first; col < end; ++col) {
          if (!atlas.get_pixel(tile_x + col * tile_size / Size, tile_y + row * tile_size / Size).is_on()) continue;
          display.draw_pixel_at(x + col, y + row, ink);
          if constexpr (Bold) {
            if (col + 1 < width && x + col + 1 < right) display.draw_pixel_at(x + col + 1, y + row, ink);
          }
        }
    }
    x += width + Spacing;
  }
}

template<class Display, class Atlas, class Color>
void draw_message(Display &it, const Atlas &atlas, const Carousel &carousel, std::string_view text,
                  Color ink, Color paper) {
  int x = 12 + carousel.x;
  const int y = 234 + carousel.y;
  it.start_clipping(12, 225, 388, 264);
  if (!carousel.time.empty()) {
    const int w = message_width(carousel.time);
    it.filled_rectangle(x, y - 3, w + 12, 30, ink);
    draw_clipped(it, atlas, carousel.time, x + 6, y, paper);
    x += w + 24;
  }
  constexpr int size = Carousel::font_size;
  draw_clipped<size, true>(it, atlas, carousel.line(text), x, y + (tile_size - size) / 2, ink);
  it.end_clipping();
}

}  // namespace rlcd_home
