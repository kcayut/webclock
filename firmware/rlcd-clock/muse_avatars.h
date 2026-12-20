#pragma once

#include "muse_ui.h"
#include <cmath>

namespace rlcd_muse {

// Stable preference IDs, also the order in the on-clock picker.
enum class Avatar : uint8_t { Fish, Robot, Plush, Cloud, Bunny, Spirit, Count };
constexpr size_t avatar_count = static_cast<size_t>(Avatar::Count);

constexpr Avatar avatar_at(size_t index) {
  return index < avatar_count ? static_cast<Avatar>(index) : Avatar::Fish;
}

inline const char *avatar_name(Avatar avatar, deskclock::Language language) {
  static constexpr const char *names[][3] = {
    {"Melody fish", "音符小魚", "リボンの魚"},
    {"Robot", "懸浮機器人", "ロボット"},
    {"Plush Muse", "麻糬 Muse", "ふわふわ Muse"},
    {"Cloud Dot", "雲朵 Dot", "雲の Dot"},
    {"Bunny", "抱心兔", "うさぎ"},
    {"Grok Sprite", "星靈 Grok", "星の Grok"},
  };
  static_assert(std::size(names) == avatar_count);
  return names[static_cast<size_t>(avatar)][static_cast<size_t>(language)];
}

constexpr unsigned swim_frames = 112;
// A full 15,000-byte frame at 1 MHz needs at least 120 ms on this board.
// Advance one pose at a time, including when a transfer or voice task runs late.
class SwimCycle {
 public:
  unsigned advance(uint32_t now, bool quiet) {
    const uint32_t period = quiet ? 640 : 160;
    if (last_ && now - *last_ < period) return frame_;
    if (last_) frame_ = (frame_ + 1) % swim_frames;
    last_ = now;
    return frame_;
  }

 private:
  std::optional<uint32_t> last_;
  unsigned frame_ = 0;
};

template<class Face>
unsigned avatar_frame(Avatar avatar, Face face, uint32_t now, SwimCycle &swim, bool quiet) {
  if (avatar == Avatar::Fish) return swim.advance(now, quiet);
  if (avatar == Avatar::Cloud || face == Face::Error) return 0;
  return face == Face::Idle ? now % 5200 < 360 : now / 420 % 4;
}

// All bitmaps are white ink on black, 88 pixels wide. Keep ink inside [1,89).
template<class Display, class Image, class Color>
void sprite(Display &display, const Image &image, int src_x, int src_y, int y, int height, Color ink) {
  for (int j = 0; j < height; ++j)
    for (int i = 0; i < 88; ++i)
      if (image.get_pixel(src_x + i, src_y + j).is_on()) display.draw_pixel_at(1 + i, y + j, ink);
}

template<class Display, class Image, class Color, class Face>
void draw_companion(Display &display, const Image &fish, const Image &friends, Avatar avatar,
                    int top, Face face, unsigned frame, Color ink, Color paper) {
  if (avatar == Avatar::Bunny) {
    draw_avatar(display, 45, top, face, frame, ink, paper);
    return;
  }
  const int space = 240 - top;
  if (avatar == Avatar::Fish) {
    // Four rows of 28 frames per expression. Move the intact sprite, never
    // scale it. The water column shrinks when the hint strips are open.
    const int k = frame % swim_frames;
    const float angle = 6.2831853f * k / swim_frames;
    const float travel = face == Face::Listening ? .58f : face == Face::Thinking ? .78f :
                         face == Face::Error ? .43f : 1.f;
    const int center = top + space / 2 + 5 + std::lround(
        1.5f * std::sin(5 * angle) - travel * (space / 2 - 40) * std::sin(angle));
    sprite(display, fish, k % 28 * 88, (int(face) * 4 + k / 28) * 64, center - 36, 64, ink);
    for (int i = 0; i < 4; ++i) {
      const int age = (2 * k + i * 28) % swim_frames;
      const int y = 236 - age * (space - 7) / int(swim_frames);
      if (y > center - 40 && y < center + 30) continue;
      const int x = (i % 2 ? 16 : 74) + std::lround(2.7f * std::sin(.0954f * age + i));
      display.circle(x, y, i % 2 ? 2 : 3, ink);
    }
    return;
  }

  // Each column contains tall, medium and compact artwork. Robot, plush
  // and spirit have 2/4/4/4/1 poses each. Cloud has one pose per expression.
  static constexpr int first[] = {0, 2, 6, 10, 14};
  const int base = avatar == Avatar::Robot ? 0 : avatar == Avatar::Plush ? 15 : 30;
  const int pose = face == Face::Error ? 0 : frame % (face == Face::Idle ? 2 : 4);
  const int cell = avatar == Avatar::Cloud ? 45 + int(face) : base + first[int(face)] + pose;
  const int height = space >= 160 ? 160 : space >= 122 ? 122 : 94;
  const int offset = height == 160 ? 0 : height == 122 ? 160 : 282;
  sprite(display, friends, cell % 25 * 88, cell / 25 * 376 + offset,
         top + (space - height) / 2, height, ink);
}

template<class Display, class Atlas, class Color>
void draw_avatar_choices(Display &display, const Atlas &atlas, deskclock::Language lang,
                         int first, size_t cursor, Avatar saved, const char *in_use, Color ink, Color paper) {
  const int height = std::min(33, (276 - first) / int(avatar_count));
  const int status_x = 376 - rlcd_home::message_width<17>(in_use);
  for (size_t i = 0; i < avatar_count; ++i) {
    const int y = first + int(i) * height;
    const auto color = i == cursor ? paper : ink;
    if (i == cursor) display.filled_rectangle(100, y, 288, height - 2, ink);
    const std::string label = std::string(1, char('A' + i)) + "  " + avatar_name(avatar_at(i), lang);
    rlcd_home::draw_clipped<20, true>(display, atlas, label, 110, y + (height - 22) / 2, color, 0, status_x - 8);
    if (avatar_at(i) == saved)
      rlcd_home::draw_clipped<17, true>(display, atlas, in_use, status_x, y + (height - 19) / 2, color);
  }
}

}  // namespace rlcd_muse
