#pragma once

#include "esphome/components/webclock/webclock.h"
#include <esp_heap_caps.h>
#include <freertos/task.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace rlcd_voice {
class Capture {
 public:
  enum State { Waiting, Recording, Queued, Sending, Received, Failed, Offline, Unpaired, Interrupted, Unavailable };
  struct View {
    State state = Waiting;
    uint32_t wakes = 0;
    int status = 0;
    bool listening = false;
    bool operator==(const View &) const = default;
  };

  void setup(esphome::webclock::WebClock &clock) {
    clock_ = &clock;
    buffer_ = static_cast<uint8_t *>(heap_caps_malloc(header_size + clip_capacity + preroll_capacity,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buffer_) view_.state = Unavailable;
  }

  View view(uint64_t now) {
    std::lock_guard guard(lock_);
    View current = view_;
    current.listening = !suspended_ && (current.state == Recording ||
        ((current.state == Offline || current.state == Unpaired) && now - started_ < 2000));
    return current;
  }

  void wake(bool connected, uint64_t now) {
    std::lock_guard guard(lock_);
    if (!buffer_ || suspended_ || view_.state == Recording || view_.state == Queued || view_.state == Sending) return;
    ++view_.wakes;
    view_.status = 0;
    started_ = now;
    if (!connected || !clock_->voice_paired()) {
      view_.state = connected ? Unpaired : Offline;
      return;
    }
    // Inference may finish after the first syllable of the command reaches the mic.
    const auto *preroll = buffer_ + header_size + clip_capacity;
    const size_t start = (preroll_head_ + preroll_capacity - preroll_size_) % preroll_capacity;
    const size_t tail = std::min(preroll_size_, preroll_capacity - start);
    std::memcpy(buffer_ + header_size, preroll + start, tail);
    std::memcpy(buffer_ + header_size + tail, preroll, preroll_size_ - tail);
    clip_size_ = preroll_size_;
    recorded_ = last_voice_ = 0;
    preroll_size_ = 0;
    view_.state = Recording;
  }

  void data(const std::vector<uint8_t> &bytes) {
    std::lock_guard guard(lock_);
    if (!buffer_ || view_.state == Queued || view_.state == Sending || suspended_) return;
    const size_t length = bytes.size() & ~size_t(1);
    if (!length) return;
    if (view_.state != Recording) {
      const size_t count = std::min(length, preroll_capacity);
      const auto *samples = bytes.data() + length - count;
      auto *preroll = buffer_ + header_size + clip_capacity;
      const size_t tail = std::min(count, preroll_capacity - preroll_head_);
      std::memcpy(preroll + preroll_head_, samples, tail);
      std::memcpy(preroll, samples + tail, count - tail);
      preroll_head_ = (preroll_head_ + count) % preroll_capacity;
      preroll_size_ = std::min(preroll_capacity, preroll_size_ + count);
      return;
    }
    const size_t count = std::min(length, clip_capacity - clip_size_);
    if (!count) return;
    std::memcpy(buffer_ + header_size + clip_size_, bytes.data(), count);
    clip_size_ += count;
    recorded_ += count;
    uint32_t level = 0;
    for (size_t i = 0; i < count; i += 2) {
      const int16_t sample = uint16_t(bytes[i]) | (uint16_t(bytes[i + 1]) << 8);
      level += std::abs(int(sample));
    }
    if (level / (count / 2) >= 250) last_voice_ = recorded_;
    if (clip_size_ == clip_capacity ||
        (recorded_ >= 2 * bytes_per_second && recorded_ - last_voice_ >= bytes_per_second * 7 / 10)) {
      view_.state = Queued;
    }
  }

  void suspend(bool suspended) {
    std::lock_guard guard(lock_);
    suspended_ = suspended;
    if (!suspended) return;
    if (view_.state == Recording || view_.state == Queued) view_.state = Interrupted;
    preroll_size_ = 0;
  }

  void send(bool connected, uint64_t now) {
    std::lock_guard guard(lock_);
    if (view_.state == Recording && now - started_ >= 9000) view_.state = Interrupted;
    if (view_.state != Queued) return;
    if (!connected) {
      view_.state = Offline;
      return;
    }
    static constexpr uint8_t wav_header[] = {
        'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0, 0x80, 0x3e, 0, 0,
        0x00, 0x7d, 0, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
    static_assert(sizeof(wav_header) == header_size);
    std::memcpy(buffer_, wav_header, header_size);
    write_size_(buffer_ + 4, clip_size_ + header_size - 8);
    write_size_(buffer_ + 40, clip_size_);
    view_.state = Sending;
    if (xTaskCreate(upload_, "voice_upload", 8192, this, 2, nullptr) != pdPASS) view_.state = Failed;
  }

 private:
  static constexpr size_t header_size = 44;
  static constexpr size_t bytes_per_second = 32'000;
  static constexpr size_t clip_capacity = 8 * bytes_per_second;
  static constexpr size_t preroll_capacity = bytes_per_second * 35 / 100;
  std::mutex lock_;
  View view_;
  uint8_t *buffer_ = nullptr;
  size_t clip_size_ = 0, recorded_ = 0, last_voice_ = 0, preroll_head_ = 0, preroll_size_ = 0;
  uint64_t started_ = 0;
  bool suspended_ = false;
  esphome::webclock::WebClock *clock_ = nullptr;

  static void write_size_(uint8_t *target, uint32_t size) {
    for (size_t i = 0; i < 4; ++i) target[i] = (size >> (8 * i)) & 0xff;
  }

  static void upload_(void *argument) {
    auto &self = *static_cast<Capture *>(argument);
    const std::string_view wav(reinterpret_cast<const char *>(self.buffer_), header_size + self.clip_size_);
    const int status = self.clock_->upload_voice(wav);
    {
      std::lock_guard guard(self.lock_);
      self.view_.status = status;
      self.view_.state = status == 200 ? Received : Failed;
    }
    vTaskDelete(nullptr);
  }
};

inline Capture capture;
}  // namespace rlcd_voice
