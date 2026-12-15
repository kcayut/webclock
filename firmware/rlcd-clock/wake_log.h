#pragma once

#if __has_include("esphome/components/webclock/voice_protocol.h")
#include "esphome/components/webclock/voice_protocol.h"
#else
#include "voice_protocol.h"
#endif
#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>

namespace rlcd_voice {

struct WakeEntry {
  uint32_t id = 0;
  time_t timestamp = 0;
  size_t bytes = 0;
  bool collecting = false;
  bool personal = false;
};

class WakeLog {
 public:
  static constexpr size_t limit = 6;
  static constexpr size_t bytes_per_second = 32'000;
  static constexpr size_t clip_limit = 4 * bytes_per_second;
  using Allocate = uint8_t *(*)(size_t);

  void begin(time_t timestamp, Allocate allocate, bool personal = false) {
    finish();
    newest_ = (newest_ + 1) % limit;
    auto &slot = slots_[newest_];
    slot = {};
    if (++next_id_ == 0) ++next_id_;
    if (allocate) slot.pcm.data.reset(allocate(clip_limit));
    slot.entry = {next_id_, timestamp, 0, bool(slot.pcm.data), personal};
    ++revision_;
  }

  void append(const uint8_t *data, size_t size) {
    auto &slot = slots_[newest_];
    if (!slot.entry.collecting) return;
    const size_t count = std::min(size & ~size_t(1), clip_limit - slot.entry.bytes);
    if (!count) return;
    std::memcpy(slot.pcm.data.get() + slot.entry.bytes, data, count);
    slot.entry.bytes += count;
    if (slot.entry.bytes == clip_limit) finish();
  }

  void finish() {
    auto &slot = slots_[newest_];
    if (!slot.entry.collecting) return;
    slot.entry.collecting = false;
    if (!slot.entry.bytes) slot.pcm = {};
    ++revision_;
  }

  WakeEntry recent(size_t index) const {
    return index < limit ? slots_[(newest_ + limit - index) % limit].entry : WakeEntry{};
  }

  WakeEntry find(uint32_t id) const {
    const auto *slot = lookup_(id);
    return slot ? slot->entry : WakeEntry{};
  }

  esphome::webclock::VoicePcm replay(uint32_t id, Allocate allocate) const {
    const auto *slot = lookup_(id);
    if (!slot || slot->entry.collecting || !slot->entry.bytes) return {};
    esphome::webclock::VoicePcm copy;
    copy.data.reset(allocate(slot->entry.bytes));
    if (copy.data) {
      copy.size = slot->entry.bytes;
      std::memcpy(copy.data.get(), slot->pcm.data.get(), copy.size);
    }
    return copy;
  }

  uint32_t revision() const { return revision_; }

 private:
  struct Slot {
    WakeEntry entry;
    esphome::webclock::VoicePcm pcm;
  };
  std::array<Slot, limit> slots_;
  size_t newest_ = limit - 1;
  uint32_t next_id_ = 0, revision_ = 0;

  const Slot *lookup_(uint32_t id) const {
    if (!id) return nullptr;
    for (const auto &slot : slots_)
      if (slot.entry.id == id) return &slot;
    return nullptr;
  }
};

// Estimate the 1 kHz echo in both phases over four cycles. Preserve simultaneous
// speech for both the local stop matcher and the upload, including higher harmonics.
inline void suppress_chime(uint8_t *pcm, size_t bytes) {
  constexpr int sine[] = {0, 49, 91, 118, 128, 118, 91, 49, 0, -49, -91, -118, -128, -118, -91, -49};
  int16_t block[64];
  for (; bytes >= sizeof(block); pcm += sizeof(block), bytes -= sizeof(block)) {
    std::memcpy(block, pcm, sizeof(block));
    int in_phase = 0, quadrature = 0;
    for (size_t i = 0; i < std::size(block); ++i) {
      in_phase += block[i] * sine[i % 16];
      quadrature += block[i] * sine[(i + 4) % 16];
    }
    in_phase /= 32 * 128;
    quadrature /= 32 * 128;
    for (size_t i = 0; i < std::size(block); ++i) {
      const int echo = (in_phase * sine[i % 16] + quadrature * sine[(i + 4) % 16]) / 128;
      block[i] = std::clamp(block[i] - echo, -32768, 32767);
    }
    std::memcpy(pcm, block, sizeof(block));
  }
}

// Count post-wake PCM only. The microphone can run while the panel is still drawing.
struct CommandWindow {
  static constexpr size_t second = WakeLog::bytes_per_second;
  size_t recorded{}, last_voice{}, active{}, wait_until{}, active_at_prompt{};
  int floor = 55;

  size_t activity(const uint8_t *pcm, size_t bytes, bool ringing) {
    return esphome::webclock::voice_activity_bytes(pcm, bytes, ringing ? nullptr : &floor, active != 0);
  }

  void prompt_shown() {
    if (wait_until) return;
    wait_until = recorded + second * 275 / 100;
    active_at_prompt = active;
  }

  bool append(size_t bytes, size_t voiced, bool ringing) {
    recorded += bytes;
    if (voiced) {
      last_voice = recorded;
      active += voiced;
    }
    const auto quiet = recorded - last_voice;
    if (ringing) return recorded >= 3 * second || (recorded >= second * 7 / 10 && quiet >= second * 3 / 10);
    // A clear command after the prompt need not wait out the extra time to start speaking.
    const bool spoken = active - active_at_prompt >= esphome::webclock::voice_min_active_bytes;
    return wait_until && (recorded >= wait_until || spoken) && recorded >= 2 * second && quiet >= second * 12 / 10;
  }
};

}  // namespace rlcd_voice
