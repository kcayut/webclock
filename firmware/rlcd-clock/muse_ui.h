#pragma once

#include "home.h"
#include <optional>

namespace rlcd_muse {

class LinkPrompt {
 public:
  enum State { Checking, Connected, Offline };

  State state() const { return state_; }

  void update(bool ready, uint32_t now) {
    if (!observed_at_ || observed_ != ready) {
      observed_ = ready;
      observed_at_ = now;
    }
    const auto stable_for = now - *observed_at_;
    if (ready && stable_for >= 3000 && (state_ != Offline || now - offline_at_ >= 6000))
      state_ = Connected;
    if (!ready && stable_for >= 3000) show_offline(now);
  }

  void show_offline(uint32_t now) {
    if (state_ == Offline) return;
    state_ = Offline;
    offline_at_ = now;
  }

 private:
  State state_ = Checking;
  bool observed_ = false;
  std::optional<uint32_t> observed_at_;
  uint32_t offline_at_ = 0;
};

class IdleReturn {
 public:
  static constexpr std::array<uint8_t, 6> choices{1, 5, 15, 30, 60, 0};
  static uint8_t next_minutes(uint8_t minutes) {
    const auto current = std::find(choices.begin(), choices.end(), minutes);
    return current == choices.end() ? 30 : choices[(current - choices.begin() + 1) % choices.size()];
  }

  void touch(uint32_t now) { last_action_ = now; }

  bool elapsed(bool on_page, uint32_t now, uint8_t minutes, bool busy = false) {
    if (!on_page) {
      last_action_.reset();
      return false;
    }
    if (!last_action_ || busy) touch(now);
    return minutes && now - *last_action_ >= uint32_t(minutes) * 60000u;
  }

 private:
  std::optional<uint32_t> last_action_;
};

// Only record fixed state labels. Never keep transcripts or connection credentials.
struct Console {
  std::array<std::string, 5> lines{};
  void add(uint32_t now, const char *event) {
    for (size_t i = lines.size() - 1; i; --i) lines[i] = std::move(lines[i - 1]);
    lines[0] = std::to_string(now / 1000) + "s  " + event;
  }
};

template<class Display, class Color, class Face>
void draw_avatar(Display &display, int x, int y, Face face, unsigned frame, Color ink, Color paper) {
  // Keep the rapid changes small enough to read on the reflective panel.
  if (face == Face::Listening || face == Face::Thinking) y -= frame == 1 || frame == 2 ? 3 : 0;
  // Tall capsule with a visor, antenna and three animated level lights.
  display.filled_rectangle(x - 1, y - 35, 3, 12, ink);
  display.filled_circle(x, y - 36, 4, ink);
  for (int inset : {0, 3}) {
    const auto color = inset ? paper : ink;
    const int radius = 22 - inset;
    display.filled_circle(x, y - 5, radius, color);
    display.filled_circle(x, y + 32, radius, color);
    display.filled_rectangle(x - radius, y - 5, radius * 2 + 1, 38, color);
  }
  display.filled_rectangle(x - 19, y + 18, 39, 3, ink);
  for (int i = -1; i <= 1; ++i) {
    const int height = face == Face::Speaking || face == Face::Listening ?
        5 + ((int(frame) + i + 1) % 4) * 4 : 5;
    display.filled_rectangle(x + i * 9 - 2, y + 34 - height / 2, 5, height, ink);
  }

  const int gaze = face == Face::Thinking ? int(frame / 2) * 4 - 2 : 0;
  for (int eye : {-9, 9}) {
    const int pupil = x + eye + gaze;
    if (face == Face::Idle && frame)
      display.filled_rectangle(pupil - 4, y - 6, 9, 3, ink);
    else
      display.filled_circle(pupil, y - 5, face == Face::Listening ? 5 : 4, ink);
    display.filled_rectangle(x + eye + (eye < 0 ? -6 : 2), y + 5, 5, 2, ink);
  }
  if (face == Face::Speaking) {
    const int radius = frame == 1 ? 7 : frame == 3 ? 3 : 5;
    display.filled_circle(x, y + 9, radius, ink);
  } else if (face == Face::Listening) {
    display.circle(x, y + 10, 4, ink);
    const int pulse = 4 + int(frame) * 3;
    display.filled_rectangle(x - 30, y - pulse / 2, 3, pulse, ink);
    display.filled_rectangle(x + 28, y - pulse / 2, 3, pulse, ink);
  } else if (face == Face::Thinking) {
    for (unsigned i = 0; i < 3; ++i)
      display.filled_circle(x + 10 + 8 * i, y - 28 - (i == frame ? 3 : 0), i == frame ? 3 : 2, ink);
    display.filled_circle(x + 1, y + 10, 3, ink);
  } else if (face == Face::Error) {
    display.line(x - 5, y + 13, x, y + 8, ink);
    display.line(x, y + 8, x + 5, y + 13, ink);
  } else {
    display.line(x - 6, y + 8, x - 2, y + 12, ink);
    display.line(x - 2, y + 12, x + 2, y + 12, ink);
    display.line(x + 2, y + 12, x + 6, y + 8, ink);
  }
}

class ReplyView {
 public:
  static constexpr int font_size = 22;
  static constexpr int letter_spacing = 1;
  static constexpr int line_height = 30;
  static constexpr int left = 91;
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
