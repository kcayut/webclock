#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace esphome::rlcd_panel {

// Landscape RAM stores a pair of screen X pixels in each 75-byte row.
// Never narrow CASET: keep the same column origin, direction and stride
// as a full frame. Only the optional strip path changes the row range.
struct FrameWindow {
  static constexpr size_t ROWS = 200, STRIDE = 75, BYTES = ROWS * STRIDE;
  size_t first = 0, end = ROWS;  // Exclusive end.

  bool empty() const { return first == end; }
  bool full() const { return first == 0 && end == ROWS; }
  size_t size() const { return (end - first) * STRIDE; }

  static FrameWindow changes(const uint8_t *before, const uint8_t *after) {
    FrameWindow w;
    auto same = [&](size_t row) {
      return std::memcmp(before + row * STRIDE, after + row * STRIDE, STRIDE) == 0;
    };
    while (w.first < ROWS && same(w.first)) ++w.first;
    if (w.empty()) return w;
    while (same(w.end - 1)) --w.end;
    if (w.end - w.first == 1) {
      if (w.end < ROWS) ++w.end;
      else --w.first;
    }
    return w;
  }
};

}  // namespace esphome::rlcd_panel
