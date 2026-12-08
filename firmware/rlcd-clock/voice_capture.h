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
using esphome::webclock::VoiceCommand;
using esphome::webclock::VoiceIntent;
using esphome::webclock::VoiceResult;
using esphome::webclock::VoiceSound;
using esphome::webclock::VoiceSoundState;
using esphome::webclock::VoiceStatus;
using esphome::webclock::VoiceTool;
using esphome::webclock::VoiceVerb;

class Capture {
 public:
  enum State {
    Waiting, Recording, Queued, Sending, Received, Failed, Offline, Unpaired, Interrupted, Unavailable, Applied, Rejected
  };
  struct View {
    State state = Waiting;
    uint32_t wakes = 0;
    int status = 0;
    bool listening = false;
    VoiceIntent intent{};
    bool operator==(const View &) const = default;
  };

  void setup(esphome::webclock::WebClock &clock) {
    clock_ = &clock;
    result_ = xQueueCreate(1, sizeof(VoiceResult));
    buffer_ = static_cast<uint8_t *>(heap_caps_malloc(header_size + clip_capacity + preroll_capacity,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buffer_ || !result_) view_.state = Unavailable;
  }

  View view(uint64_t now) {
    std::lock_guard guard(lock_);
    View current = view_;
    current.listening = !suspended_ && (current.state == Recording || now < local_stop_until_ ||
        ((current.state == Offline || current.state == Unpaired) && now - started_ < 2000));
    return current;
  }

  void wake(bool connected, uint64_t now) {
    std::lock_guard guard(lock_);
    if (!buffer_ || !result_ || suspended_ || local_stop_pending_) return;
    const bool busy = view_.state == Recording || view_.state == Queued || view_.state == Sending;
    if (sound_.active()) {
      local_sound_ = sound_;
      local_stop_until_ = now + 4000;
    } else if (busy) {
      return;
    }
    ++view_.wakes;
    if (busy) return;
    view_.status = 0;
    view_.intent = VoiceIntent::None;
    started_ = now;
    captured_sound_ = sound_;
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

  void local_stop(uint64_t now) {
    std::lock_guard guard(lock_);
    if (suspended_ || !sound_.active() || now >= local_stop_until_) return;
    local_stop_until_ = 0;
    local_stop_pending_ = true;
    if (view_.state == Recording || view_.state == Queued) view_.state = Interrupted;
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
    const bool stop_only = captured_sound_.active();
    const size_t minimum = stop_only ? bytes_per_second * 7 / 10 : 2 * bytes_per_second;
    const size_t quiet = stop_only ? bytes_per_second * 3 / 10 : bytes_per_second * 7 / 10;
    if (clip_size_ == clip_capacity || (stop_only && recorded_ >= 3 * bytes_per_second) ||
        (recorded_ >= minimum && recorded_ - last_voice_ >= quiet)) {
      view_.state = Queued;
    }
  }

  void suspend(bool suspended) {
    std::lock_guard guard(lock_);
    suspended_ = suspended;
    if (!suspended) return;
    local_stop_until_ = 0;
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
    sent_ = now;
    if (xTaskCreate(upload_, "voice_upload", 8192, this, 2, nullptr) != pdPASS) view_.state = Failed;
  }

  template<typename Execute>
  void process(uint64_t now, bool connected, const VoiceSoundState &sound, Execute execute) {
    VoiceCommand command;
    VoiceSoundState captured;
    bool expired, local;
    {
      std::lock_guard guard(lock_);
      sound_ = sound;
      local = local_stop_pending_;
      if (!local && !pending_.id[0]) return;
      if (local) {
        local_stop_pending_ = false;
        captured = local_sound_;
        command.tool = VoiceTool::Sound;
        command.verb = VoiceVerb::Stop;
        command.sound = VoiceSound::All;
      } else {
        captured = captured_sound_;
        command = pending_;
        pending_ = {};
      }
      expired = suspended_ || (!local && (!connected || now - sent_ >= (captured.active() ? 8000 : 12000)));
    }
    const auto result = expired ? VoiceResult{VoiceStatus::Expired} : execute(command, captured);
    if (local) {
      std::lock_guard guard(lock_);
      if (view_.state != Sending) view_.state = result.status == VoiceStatus::Applied ? Applied : Rejected;
    } else {
      xQueueSend(result_, &result, 0);
    }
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
  uint64_t started_ = 0, sent_ = 0, local_stop_until_ = 0;
  bool suspended_ = false, local_stop_pending_ = false;
  VoiceSoundState sound_, captured_sound_, local_sound_;
  VoiceCommand pending_;
  QueueHandle_t result_{nullptr};
  esphome::webclock::WebClock *clock_ = nullptr;

  static void write_size_(uint8_t *target, uint32_t size) {
    for (size_t i = 0; i < 4; ++i) target[i] = (size >> (8 * i)) & 0xff;
  }

  static void upload_(void *argument) {
    auto &self = *static_cast<Capture *>(argument);
    const std::string_view wav(reinterpret_cast<const char *>(self.buffer_), header_size + self.clip_size_);
    const auto sounds = self.captured_sound_.sources();
    const auto reply = self.clock_->upload_voice(wav, sounds.c_str());
    VoiceResult result;
    if (reply.command.id[0]) {
      {
        std::lock_guard guard(self.lock_);
        self.pending_ = reply.command;
      }
      xQueueReceive(self.result_, &result, portMAX_DELAY);
      self.clock_->report_voice_result(reply.command, result);
    }
    {
      std::lock_guard guard(self.lock_);
      self.view_.status = reply.status;
      self.view_.intent = reply.intent;
      self.view_.state = reply.command.id[0] ? (result.status == VoiceStatus::Applied ? Applied : Rejected) :
                         reply.status == 200 ? Received : Failed;
    }
    vTaskDelete(nullptr);
  }
};

inline Capture capture;
}  // namespace rlcd_voice
