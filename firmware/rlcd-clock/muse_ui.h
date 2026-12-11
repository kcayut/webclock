#pragma once

#include "home.h"

namespace rlcd_muse {

class ReplyView {
 public:
  static constexpr int font_size = 24;
  static constexpr int letter_spacing = 1;
  static constexpr int line_height = 30;
  static constexpr int left = 125;
  static constexpr int right = 378;
  static constexpr int bottom = 274;
  static constexpr int top(int banner_height) { return banner_height + 80; }
  static constexpr int viewport(int banner_height) {
    const int available = bottom - top(banner_height);
    return available - (available - font_size) % line_height;
  }
  static constexpr uint32_t start_pause_ms = 2200;
  static constexpr uint32_t end_pause_ms = 3200;
  static constexpr uint32_t ms_per_pixel = 65;

  void clear() {
    text_.clear();
    lines_.clear();
  }

  void set(const char *text, bool shortened, uint32_t now) {
    if (text_.empty()) started_ = now;
    text_ = text;
    if (shortened) text_ += "…";
    lines_.clear();
    for (size_t pos = 0; pos < text_.size();) {
      const auto newline = text_.find('\n', pos);
      const auto end = newline == std::string::npos ? text_.size() : newline;
      while (pos < end) {
        const size_t start = pos;
        size_t word_break = start;
        int width = 0;
        while (pos < end) {
          size_t after = pos;
          const auto character = deskclock::next_char(text_, after);
          width += rlcd_home::advance_width<font_size>(character) + letter_spacing;
          if (width > right - left) {
            if (word_break != start) pos = word_break;
            break;
          }
          if (character == ' ') word_break = pos;
          pos = after;
        }
        lines_.push_back({start, pos - start});
        while (pos < end && text_[pos] == ' ') ++pos;
      }
      if (end == pos && pos < text_.size()) {
        if (pos == 0 || text_[pos - 1] == '\n') lines_.push_back({pos, 0});
        ++pos;
      }
    }
  }

  bool empty() const { return lines_.empty(); }
  size_t count() const { return lines_.size(); }
  std::string_view line(size_t index) const {
    const auto &line = lines_[index];
    return std::string_view(text_).substr(line.start, line.length);
  }
  int height() const { return empty() ? 0 : (int(count()) - 1) * line_height + font_size; }

  int offset(uint32_t now, int viewport) const {
    const int overflow = height() - viewport;
    if (overflow <= 0) return 0;
    const uint32_t travel = overflow * ms_per_pixel;
    const uint32_t phase = (now - started_) % (start_pause_ms + travel + end_pause_ms);
    return phase < start_pause_ms ? 0 : std::min<int>(overflow, (phase - start_pause_ms) / ms_per_pixel);
  }

 private:
  struct Line {
    size_t start, length;
  };
  std::string text_;
  std::vector<Line> lines_;
  uint32_t started_ = 0;
};

template<class Display, class Atlas, class Color>
void draw_reply(Display &display, const Atlas &atlas, const ReplyView &reply,
                int banner_height, uint32_t now, Color ink) {
  const int top = ReplyView::top(banner_height);
  const int viewport = ReplyView::viewport(banner_height);
  const int bottom = top + viewport;
  const int offset = reply.offset(now, viewport);
  const int first = offset / ReplyView::line_height;
  int y = top - offset % ReplyView::line_height;
  display.start_clipping(ReplyView::left, top, ReplyView::right, bottom);
  for (size_t row = first; row < reply.count() && y < bottom; ++row, y += ReplyView::line_height)
    rlcd_home::draw_clipped<ReplyView::font_size, false, ReplyView::letter_spacing>(
        display, atlas, reply.line(row), ReplyView::left, y, ink, 0, ReplyView::right);
  display.end_clipping();
  if (reply.height() > viewport) {
    constexpr int track_x = 387;
    const int thumb = std::max(18, viewport * viewport / reply.height());
    const int position = top + offset * (viewport - thumb) / (reply.height() - viewport);
    display.line(track_x, top, track_x, bottom - 1, ink);
    display.filled_rectangle(track_x - 2, position, 5, thumb, ink);
  }
}

}  // namespace rlcd_muse
