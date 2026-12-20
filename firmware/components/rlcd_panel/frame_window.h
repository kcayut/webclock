#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace esphome::rlcd_panel {

// Waveshare 400x300 landscape LUT, MADCTL 0x48, DTFORM 0x11.
// RAM is ordered in pairs of screen X pixels. Within each pair the 75
// bytes run from the bottom up. Each ST7305 column holds 3 bytes (2x12).
// Coordinates here are offsets in RAM order, with exclusive upper bounds.
struct FrameWindow {
  static constexpr size_t COLS = 25, ROWS = 200, CELL = 3;
  static constexpr size_t STRIDE = COLS * CELL, BYTES = ROWS * STRIDE;
  size_t x0 = COLS, x1 = 0, y0 = ROWS, y1 = 0;

  bool empty() const { return y1 == 0; }
  size_t size() const { return empty() ? 0 : (x1 - x0) * (y1 - y0) * CELL; }

  static FrameWindow changes(const uint8_t *before, const uint8_t *after) {
    FrameWindow w;
    for (size_t row = 0; row < ROWS; ++row, before += STRIDE, after += STRIDE) {
      if (std::memcmp(before, after, STRIDE) == 0) continue;
      w.y0 = std::min(w.y0, row);
      w.y1 = row + 1;
      size_t first = 0, last = STRIDE - 1;
      while (before[first] == after[first]) ++first;
      while (before[last] == after[last]) --last;
      w.x0 = std::min(w.x0, first / CELL);
      w.x1 = std::max(w.x1, last / CELL + 1);
    }
    if (!w.empty()) {
      // Keep both start addresses strictly below their inclusive ends.
      if (w.x1 == w.x0 + 1) { if (w.x1 < COLS) ++w.x1; else --w.x0; }
      if (w.y1 == w.y0 + 1) { if (w.y1 < ROWS) ++w.y1; else --w.y0; }
    }
    return w;
  }

  // Keep CS asserted across batches. A narrow rectangle is not contiguous
  // in the framebuffer; batch its rows to avoid one SPI transfer per pair.
  template<class Write>
  void stream(const uint8_t *frame, Write write) const {
    if (empty()) return;
    const uint8_t *src = frame + y0 * STRIDE + x0 * CELL;
    const size_t width = (x1 - x0) * CELL;
    if (width == STRIDE) {
      write(src, size());
      return;
    }
    alignas(4) std::array<uint8_t, 600> batch;
    size_t used = 0;
    for (size_t row = y0; row < y1; ++row) {
      std::memcpy(batch.data() + used, src + (row - y0) * STRIDE, width);
      used += width;
      if (used + width > batch.size() || row + 1 == y1) {
        write(batch.data(), used);
        used = 0;
      }
    }
  }
};

}  // namespace esphome::rlcd_panel
