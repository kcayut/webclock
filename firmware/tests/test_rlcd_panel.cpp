#include "../components/rlcd_panel/rlcd_panel.h"
#include <cassert>
#include <iostream>
#include <random>

using esphome::rlcd_panel::Panel;
using esphome::rlcd_panel::FrameWindow;

// Same pixel coordinates as the pinned Waveshare landscape lookup table.
static void invert(Panel &p, int x, int y) {
  const int flipped = 299 - y;
  p.desired.at((x / 2) * 75 + flipped / 4) ^= 0x80 >> ((flipped % 4) * 2 + x % 2);
}

static void refresh(Panel &p, unsigned expected) {
  const unsigned before = p.transfers;
  p.update();
  assert(p.transfers == before + (expected != 0));
  if (expected) assert(p.count == expected);
  assert(p.glass == p.desired && p.pixels == p.desired);
}

static void test_regions() {
  Panel p;
  p.set_partial_updates(true);
  p.setup();
  refresh(p, 15000);
  refresh(p, 0);
  for (int x : {0, 1, 398, 399})
    for (int y : {0, 11, 12, 287, 288, 299}) {
      invert(p, x, y);
      refresh(p, 150);
    }
  // A ticker or status bar spanning the screen always uses full addressing.
  for (unsigned i = 0; i < 2; ++i) {
    for (int x = 12; x < 388; ++x)
      for (int y = 231; y <= 260; ++y) invert(p, x, y);
    refresh(p, 15000);
  }
  for (int x = 0; x < 400; ++x)
    for (int y = 0; y < 29; ++y) invert(p, x, y);
  refresh(p, 15000);
  invert(p, 0, 0);
  invert(p, 399, 299);
  refresh(p, 15000);
  // An otherwise sparse change reaching exactly 75% uses full recovery.
  invert(p, 0, 0);
  invert(p, 299, 299);
  refresh(p, 15000);
  p.set_view({1});
  refresh(p, 15000);
  p.set_view({1});
  refresh(p, 0);
  for (unsigned i = 0; i < 120; ++i) {
    invert(p, 50, 50);
    refresh(p, 150);
  }
  refresh(p, 0);
  invert(p, 50, 50);
  refresh(p, 15000);
}

static void test_modes_and_fallback(bool enabled, bool memory) {
  psram_available = memory;
  Panel p;
  p.set_partial_updates(enabled);
  p.setup();
  refresh(p, 15000);
  const unsigned small = enabled && memory ? 150 : 15000;
  invert(p, 40, 55);
  refresh(p, small);
  unsigned before = p.transfers;
  p.now = UINT32_MAX - 30;
  assert(p.set_idle(true));
  invert(p, 0, 0);
  p.update();
  p.now += 20;
  assert(p.set_idle(true) && p.low);
  invert(p, 399, 299);
  p.update();
  assert(before == p.transfers);
  p.now += 100;
  assert(!p.set_idle(true) && p.transfers == before + 1 && p.count == 15000);
  assert(p.low && p.glass == p.desired);
  invert(p, 99, 60);
  refresh(p, small);
  p.set_view({2});
  refresh(p, 15000);
  assert(p.low);
  refresh(p, memory ? 0 : 15000);
  p.desired.fill(0xff);
  refresh(p, 15000);
  assert(p.low);
  before = p.transfers;
  assert(p.set_idle(false));
  p.now += 300;
  assert(p.set_idle(false));
  assert(p.transfers == before);
  p.now += 20;
  assert(!p.set_idle(false) && !p.low && p.count == 15000 && p.transfers == before + 1);
  psram_available = true;
}

static void test_sweep() {
  Panel p;
  p.set_partial_updates(true);
  p.setup();
  refresh(p, 15000);
  // Every addressable 24-bit cell, all byte positions and both orientations
  // of thin rectangles. Compare the entire simulated glass after each frame.
  for (size_t i = 0; i < FrameWindow::BYTES; ++i) {
    p.desired[i] ^= 0xff;
    p.update();
    assert(p.glass == p.desired);
  }
  std::mt19937 rng(7305);
  for (int i = 0; i < 500; ++i) {
    const int x = rng() % 400, y = rng() % 300;
    const int end_x = i % 3 == 0 ? x : x + rng() % (400 - x);
    const int end_y = i % 3 == 1 ? y : y + rng() % (300 - y);
    for (int col = x; col <= end_x; ++col)
      for (int row = y; row <= end_y; ++row) invert(p, col, row);
    p.update();
    assert(p.glass == p.desired);
  }
}

// Partial windows left stale minute digits on a physical 400x300 panel.
// Do not rely on the simulated window addressing to clear old digits.
static void test_default_minute_change() {
  Panel p;
  p.setup();
  invert(p, 240, 100);
  invert(p, 340, 160);
  refresh(p, 15000);
  for (int i = 0; i < 4; ++i) {
    if (i == 1) {
      assert(p.set_idle(true));
      p.now += 20;
      assert(p.set_idle(true));
      p.now += 100;
      assert(!p.set_idle(true) && p.low);
    }
    p.now += 60000;
    invert(p, 240 + i, 100);
    invert(p, 241 + i, 100);
    invert(p, 340 + i, 160);
    invert(p, 341 + i, 160);
    refresh(p, 15000);
  }
}

static void test_failed_transfer() {
  Panel p;
  p.setup();
  p.set_partial_updates(true);
  p.now = UINT32_MAX - 99;
  p.render = [&] { p.set_hints(2); p.set_prompt(41); };
  p.desired.fill(0xff);
  p.drop_chunk = [](unsigned chunk) { return chunk == 3; };
  p.update();
  assert(p.chunks == 13 && p.wake_commands == 2 && p.glass != p.desired);
  assert(p.pending() && p.sent_hints() == Panel::NO_HINTS && !p.prompt_sent(41));
  p.now += 249;
  p.set_idle(false);
  p.update();
  assert(p.transfers == 1 && p.pending());
  p.drop_chunk = {};
  ++p.now;
  p.set_idle(false);
  assert(!p.pending() && p.transfers == 2 && p.count == 15000 && p.glass == p.desired);
  assert(p.sent_hints() == 2 && p.prompt_sent(41));
  // A failed partial frame must not advance the cache or wake receipt.
  invert(p, 8, 8);
  p.drop_chunk = [](unsigned chunk) { return chunk == 1; };
  p.update();
  assert(!p.prompt_sent(41) && p.pending() && p.glass != p.desired);
  p.drop_chunk = {};
  p.now += 250;
  refresh(p, 15000);
  refresh(p, 0);
}

static void test_in_flight_updates() {
  struct SlowPanel : Panel {
    bool waiting{};
    void submit_() override { assert(!waiting); waiting = true; }
    void complete() { assert(waiting); waiting = false; transmit_(); }
  } p;
  p.setup();
  uint32_t wake = 0, review = 0;
  p.render = [&] {
    if (wake) p.set_prompt(wake);
    p.set_hints(wake ? 10 | (review << 8) : 2);
  };
  p.update();
  const auto first = p.desired;
  for (int i = 0; i < 12; ++i) {
    invert(p, i, i);
    p.update();
  }
  assert(p.renders == 1 && p.pending() && p.pixels == first);
  assert(p.set_idle(true) && !p.low);
  p.complete();
  assert(p.glass == first && p.sent_hints() == 2 && p.set_idle(true));
  p.now += 20;
  assert(p.set_idle(true) && p.low);
  wake = 12;
  p.update();
  assert(!p.prompt_sent(wake) && !p.waiting);
  p.now += 100;
  assert(p.set_idle(false) && !p.low);
  p.now += 300;
  assert(p.set_idle(false));
  p.now += 20;
  assert(!p.set_idle(false) && p.waiting && !p.prompt_sent(wake));
  assert(p.sent_hints() == 2);
  p.complete();
  assert(p.sent_hints() == 10);
  assert(p.glass == p.desired && p.renders == 2 && p.prompt_sent(12));
  p.update();
  assert(!p.waiting && p.transfers == 2);
  ++wake;
  p.update();
  assert(p.waiting && !p.prompt_sent(13));
  p.complete();
  assert(p.prompt_sent(13) && !p.prompt_sent(12));
  // Identical pixels and button mapping, different training selection.
  review = 0x1234;
  p.update();
  assert(p.waiting && p.sent_hints() == 10);
  p.complete();
  assert(p.sent_hints() == 0x12340a);
  p.now += 59999;
  p.update();
  assert(!p.waiting);
  p.now += 1;
  p.update();
  assert(p.waiting);
  p.complete();
  assert(p.count == 15000);
}

int main() {
  test_failed_transfer();
  test_in_flight_updates();
  test_default_minute_change();
  test_regions();
  test_modes_and_fallback(true, true);
  test_modes_and_fallback(false, true);
  test_modes_and_fallback(true, false);
  test_sweep();
  std::cout << "RLCD differential SPI and full-frame fallback passed\n";
}
