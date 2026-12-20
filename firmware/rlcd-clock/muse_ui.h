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

// Only undo a connection started for this page. USB/phone setup owns the radio while active.
class PageWifi {
 public:
  enum Action { Keep, Start, Stop };
  Action update(bool requested, bool enabled, bool disabled, bool setup) {
    if (enabled) temporary_ = false;
    if (setup) return Keep;
    if (requested && disabled && !temporary_) {
      temporary_ = !enabled;
      return Start;
    }
    if (!requested && temporary_) {
      temporary_ = false;
      if (!disabled) return Stop;
    }
    return Keep;
  }

 private:
  bool temporary_ = false;
};

class IdleReturn {
 public:
  static constexpr std::array<uint8_t, 6> choices{1, 5, 15, 30, 60, 0};
  static uint8_t next_minutes(uint8_t minutes) {
    const auto current = std::find(choices.begin(), choices.end(), minutes);
    return current == choices.end() ? 30 : choices[(current - choices.begin() + 1) % choices.size()];
  }

  void touch(uint32_t now) { last_action_ = now; }
  uint32_t quiet_ms(uint32_t now) const { return last_action_ ? now - *last_action_ : 0; }

  bool elapsed(bool on_page, uint32_t now, uint8_t minutes, bool busy = false) {
    if (!on_page) {
      last_action_.reset();
      return false;
    }
    if (!last_action_ || busy) touch(now);
    return minutes && quiet_ms(now) >= uint32_t(minutes) * 60000u;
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

// The rabbit keeps its feet just above the key prompt. Only its ears and
// apron stretch when a hint or voice strip changes the available height.
template<class Display, class Color, class Face>
void draw_avatar(Display &display, int x, int top, Face face, unsigned frame, Color ink, Color paper) {
  constexpr int bottom = 239;
  const int y = (top + bottom) / 2 - 3;
  const bool listening = face == Face::Listening, thinking = face == Face::Thinking;
  const bool beat = frame == 1 || frame == 2;
  auto oval = [&](int cx, int cy, int rx, int ry, Color color, int lean = 0) {
    for (int v = -ry; v <= ry; ++v) {
      int w = rx;
      // Sample at the inner pixel edge so the tips of long ears stay rounded.
      const int edge = std::max(0, 2 * std::abs(v) - 1);
      while (4 * w * w * ry * ry > rx * rx * (4 * ry * ry - edge * edge)) --w;
      display.filled_rectangle(cx - w - v * lean / ry, cy + v, 2 * w + 1, 1, color);
    }
  };
  auto puff = [&](int cx, int cy, int rx, int ry) {
    oval(cx, cy, rx, ry, ink);
    oval(cx, cy, rx - 2, ry - 2, paper);
  };
  // Soft ears, one cocked towards the speaker.
  for (int side : {-1, 1}) {
    const int tip = top + 1 + (side < 0 ? (listening && beat ? 0 : 6) : 0);
    const int length = (y - 7 - tip) / 2;
    const int lean = side * (side < 0 ? 6 : 3);
    const int cx = x + side * 14 + lean, cy = tip + length;
    oval(cx, cy, 10, length, ink, lean);
    oval(cx, cy, 7, length - 3, paper, lean);
    oval(cx, cy + 2, 3, length - 7, ink, lean - side);
  }
  const int chest = y + 12, middle = (chest + bottom - 6) / 2;
  const int body = middle - chest;
  puff(x, middle, 22, body);
  if (body >= 28) {
    for (int side : {-1, 1}) puff(x + side * 7, y + 22, 8, 7);
    display.filled_circle(x, y + 25, 3, ink);
    for (int i : {-1, 0, 1}) puff(x + i * 11, bottom - 18, 7, 6);
    oval(x, bottom - 22, 17, 6, paper);
  }
  for (int side : {-1, 1}) {
    puff(x + side * 12, bottom - 7, 11, 7);
    for (int toe : {-2, 2}) display.filled_rectangle(x + side * 13 + toe, bottom - 5, 1, 3, ink);
  }
  const int heart = (y + 22 + bottom - 12) / 2;
  const int r = std::min(8, (bottom - 12 - y - 22) / 3);
  for (int side : {-1, 1}) {
    display.filled_circle(x + side * (r - 1), heart - r / 2, r, ink);
    puff(x + side * 17, heart + (listening && beat ? -3 : 0), 8, 8);
  }
  for (int i = 0; i < 2 * r - 1; ++i) {
    const int w = 2 * r - 2 - i;
    display.filled_rectangle(x - w, heart - r / 2 + i, 2 * w + 1, 1, ink);
  }
  display.filled_circle(x - r, heart - r + 1, 1, paper);
  // Round cheeks and a little blossom at the base of the ear.
  for (int inset : {0, 3}) {
    const auto color = inset ? paper : ink;
    oval(x, y, 31 - inset, 24 - inset, color);
    oval(x, y + 6, 33 - inset, 18 - inset, color);
  }
  for (int side : {-1, 1}) {
    display.filled_circle(x + 22 + side * 5, y - 18, 4, ink);
    display.filled_circle(x + 22, y - 18 + side * 5, 4, ink);
  }
  display.filled_circle(x + 22, y - 18, 4, ink);
  display.filled_circle(x + 22, y - 18, 2, paper);

  for (int side : {-1, 1}) {
    const int eye = x + side * 13 + (thinking ? (beat ? 2 : -2) : 0);
    const int level = y + (thinking ? -3 : 0);
    if (face == Face::Idle && frame) {
      oval(eye, level, 6, 3, ink);
      oval(eye, level - 2, 6, 3, paper);
    } else {
      oval(eye, level, listening ? 7 : 6, 8, ink);
      display.filled_circle(eye - 2, level - 3, 2, paper);
      display.filled_circle(eye + 2, level + 3, 1, paper);
    }
    for (int i : {-4, 0, 4}) {
      int cheek = x + side * 19 + i;
      display.line(cheek - 1, y + 13, cheek + 1, y + 9, ink);
    }
    if (face == Face::Error) {
      for (int i = 0; i < 2; ++i)
        display.line(eye - 4, y - 13 - side + i, eye + 4, y - 13 + side + i, ink);
    }
  }
  if (face == Face::Speaking || listening || thinking) {
    const int h = face == Face::Speaking ? (beat ? 6 : 4) : 3;
    oval(x, y + 10, h - 1, h, ink);
    if (face == Face::Speaking) oval(x, y + 10 + h / 2, h - 3, 1, paper);
  } else if (face == Face::Error) {
    oval(x, y + 12, 5, 4, ink);
    oval(x, y + 15, 6, 4, paper);
  } else {
    for (int side : {-1, 1}) {
      oval(x + side * 3, y + 8, 4, 4, ink);
      oval(x + side * 3, y + 6, 3, 4, paper);
    }
    oval(x, y + 6, 2, 1, ink);
  }
  if (thinking) {
    for (int i = 0; i < 3; ++i)
      display.filled_circle(x - 8 + 8 * i, y - 32 - (i == int(frame) ? 3 : 0), i == int(frame) ? 3 : 2, ink);
  }
  if (listening) {
    for (int side : {-1, 1})
      for (int i : {0, 1}) {
        const int h = 3 + 2 * ((int(frame) + 2 * i) % 4);
        display.filled_rectangle(x + side * (36 + i * 4) - 1, y - h, 3, h * 2 + 1, ink);
      }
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
