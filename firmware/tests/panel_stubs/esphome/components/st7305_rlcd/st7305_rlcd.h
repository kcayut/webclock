#pragma once
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>

inline void ESP_LOGW(const char *, const char *, ...) {}
namespace esphome::st7305_rlcd {

// Simulate the pinned driver's framebuffer and the controller's RAM address
// counter. Consume actual DC, CS and SPI calls from the production Panel.
struct ST7305RLCD {
  using Image = std::array<uint8_t, 15000>;
  std::function<void()> render;
  Image desired{}, glass{}, pixels{};
  uint32_t now = 0;
  unsigned renders = 0, transfers = 0, count = 0, chunks = 0, wake_commands = 0;
  std::function<bool(unsigned)> drop_chunk;
  bool low = false;

  virtual void setup() {}
  virtual void update() = 0;
  bool failed = false;
  int spi_result = 0;
  bool is_failed() const { return failed; }
  void mark_failed() { failed = true; }
  int take_spi_error_() { int code = spi_result; spi_result = 0; return code; }
  uint32_t millis() const { return now; }
  void low_power_mode() { assert(!low); low = true; }
  void high_power_mode() { assert(low); low = false; }

 protected:
  uint8_t *buffer_ = pixels.data();
  size_t buffer_size_ = pixels.size();
  int width_ = 400, height_ = 300;
  uint8_t col_start_ = 18, col_end_ = 42, row_start_ = 0, row_end_ = 199;
  struct Pin {
    bool data = false;
    void digital_write(bool value) { data = value; }
  } pin, *dc_pin_ = &pin;
  bool selected = false;
  unsigned command = 0, args = 0, x0 = 0, x1 = 0, y0 = 0, y1 = 0;
  void do_update_() { ++renders; pixels = desired; if (render) render(); }
  void send_command_(uint8_t c) {
    assert(!selected);
    if (c == 0x38 || c == 0x29) { assert(!low); ++wake_commands; }
    command = c;
    args = 0;
  }
  void send_data_(uint8_t d) {
    if (command == 0x2A) (args ? x1 : x0) = d;
    if (command == 0x2B) (args ? y1 : y0) = d;
    ++args;
  }
  void enable() { assert(!selected); selected = true; }
  void write_byte(uint8_t cmd) {
    assert(selected && !pin.data && cmd == 0x2C);
    assert(x0 == 18 && x1 == 42 && y0 < y1 && y1 <= 199);
    ++transfers;
    count = chunks = 0;
  }
  void write_array(const uint8_t *data, size_t length) {
    assert(selected && pin.data && length && length % 75 == 0);
    assert(length <= 1200 && reinterpret_cast<uintptr_t>(data) % 4 == 0);
    assert(data != pixels.data() + y0 * 75 + count);
    ++chunks;
    if (drop_chunk && drop_chunk(chunks)) spi_result = 0x101;
    if (spi_result) { count += length; return; }
    const unsigned stride = (x1 - x0 + 1) * 3;
    for (size_t i = 0; i < length; ++i, ++count) {
      unsigned row = y0 + count / stride;
      assert(row <= y1);
      glass.at(row * 75 + (x0 - 18) * 3 + count % stride) = data[i];
    }
  }
  void disable() {
    assert(selected && count == (x1 - x0 + 1) * (y1 - y0 + 1) * 3);
    selected = false;
  }
};
}  // namespace esphome::st7305_rlcd
