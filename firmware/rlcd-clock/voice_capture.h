#pragma once

#include "esphome/components/speaker/speaker.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/webclock/webclock.h"
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include <esp_pm.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sys/time.h>
#include <vector>

namespace rlcd_voice {
using esphome::webclock::VoiceCommand;
using esphome::webclock::VoiceIntent;
using esphome::webclock::VoicePcm;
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
    bool pause_alarm = false;
    VoiceIntent intent{};
    bool operator==(const View &) const = default;
  };

  void setup(esphome::webclock::WebClock &clock) {
    clock_ = &clock;
    result_ = xQueueCreate(1, sizeof(VoiceResult));
    remote_result_ = xQueueCreate(1, sizeof(VoiceResult));
    buffer_ = static_cast<uint8_t *>(heap_caps_malloc(header_size + clip_capacity + preroll_capacity,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buffer_ || !result_) view_.state = Unavailable;
  }

  View view(uint64_t now) {
    std::lock_guard guard(lock_);
    View current = view_;
    current.pause_alarm = !suspended_ && sound_.pause_after_wake(local_sound_, now, local_stop_until_);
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

  void send(bool connected, uint64_t now, const char *language) {
    std::lock_guard guard(lock_);
    const bool poll = connected && !suspended_ && clock_ && clock_->voice_paired();
    remote_allowed_.store(poll, std::memory_order_relaxed);
    if (poll && remote_result_ && !remote_started_ && now >= remote_retry_) {
      remote_started_ = xTaskCreate(poll_, "voice_poll", 8192, this, 1, nullptr) == pdPASS;
      remote_retry_ = now + 30'000;
    }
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
    language_ = language;
    if (xTaskCreate(upload_, "voice_upload", 8192, this, 2, nullptr) != pdPASS) view_.state = Failed;
  }

  template<typename Execute>
  void process(uint64_t now, bool connected, const VoiceSoundState &sound, Execute execute) {
    VoiceCommand command;
    VoicePcm pcm;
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
        pcm = std::move(pending_pcm_);
      }
      expired = suspended_ || (!local && (!connected || now - sent_ >= (captured.active() ? 8000 : 12000)));
    }
    const auto result = expired ? VoiceResult{VoiceStatus::Expired} : execute(command, captured, std::move(pcm));
    if (local) {
      std::lock_guard guard(lock_);
      if (view_.state != Sending) view_.state = result.status == VoiceStatus::Applied ? Applied : Rejected;
    } else if (result.status != VoiceStatus::Playing) {
      xQueueSend(result_, &result, 0);
    }
  }

  void complete_playback(VoiceStatus status) {
    const VoiceResult result{status};
    xQueueSend(result_, &result, 0);
  }

  template<typename Execute>
  void process_remote(uint64_t now, bool connected, Execute execute) {
    VoiceCommand command;
    bool expired;
    {
      std::lock_guard guard(lock_);
      if (!remote_pending_.id[0]) return;
      command = remote_pending_;
      remote_pending_ = {};
      timeval wall{};
      gettimeofday(&wall, nullptr);
      const int64_t epoch_ms = int64_t(wall.tv_sec) * 1000 + wall.tv_usec / 1000;
      expired = suspended_ || !connected ||
                !esphome::webclock::remote_voice_fresh(now, remote_arrived_, epoch_ms, remote_expires_);
    }
    const auto result = expired ? VoiceResult{VoiceStatus::Expired} : execute(command, {}, {});
    xQueueSend(remote_result_, &result, 0);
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
  VoicePcm pending_pcm_;
  QueueHandle_t result_{nullptr};
  const char *language_ = "en";
  esphome::webclock::WebClock *clock_ = nullptr;
  VoiceCommand remote_pending_;
  QueueHandle_t remote_result_{nullptr};
  std::atomic<bool> remote_allowed_{false};
  uint64_t remote_arrived_ = 0, remote_retry_ = 0;
  int64_t remote_expires_ = 0;
  bool remote_started_ = false;

  static void write_size_(uint8_t *target, uint32_t size) {
    for (size_t i = 0; i < 4; ++i) target[i] = (size >> (8 * i)) & 0xff;
  }

  static void upload_(void *argument) {
    auto &self = *static_cast<Capture *>(argument);
    const std::string_view wav(reinterpret_cast<const char *>(self.buffer_), header_size + self.clip_size_);
    const auto sounds = self.captured_sound_.sources();
    auto reply = self.clock_->upload_voice(wav, sounds.c_str(), self.language_);
    VoiceResult result;
    if (reply.command.id[0]) {
      {
        std::lock_guard guard(self.lock_);
        self.pending_ = reply.command;
        if (self.last_voice_ != 0) self.pending_pcm_ = std::move(reply.pcm);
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

  static void poll_(void *argument) {
    auto &self = *static_cast<Capture *>(argument);
    std::array<char, 33> last_id{};
    while (true) {
      if (!self.remote_allowed_.load(std::memory_order_relaxed)) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
      const auto reply = self.clock_->poll_voice();
      if (reply.command.id[0] && reply.command.id != last_id) {
        last_id = reply.command.id;
        {
          std::lock_guard guard(self.lock_);
          self.remote_arrived_ = esp_timer_get_time() / 1000;
          self.remote_expires_ = reply.expires_at_ms;
          self.remote_pending_ = reply.command;
        }
        VoiceResult result;
        xQueueReceive(self.remote_result_, &result, portMAX_DELAY);
        self.clock_->report_voice_result(reply.command, result);
      }
      const int delay_ms = reply.status == 200 || reply.status == 204 ? 1000 :
                           reply.status == 0 ? 5000 : 60'000;
      vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
  }
};

inline Capture capture;

class SpeechPlayback {
 public:
  bool active() const { return bool(pcm_.data); }

  bool begin(VoicePcm pcm, uint32_t now, esphome::speaker::Speaker &speaker) {
    if (active() || !pcm.data || !pcm.size) return false;
    pcm_ = std::move(pcm);
    started_ = now;
    offset_ = 0;
    draining_ = false;
    if (!lock_) esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "voice_speech", &lock_);
    locked_ = lock_ && esp_pm_lock_acquire(lock_) == ESP_OK;
    speaker.set_audio_stream_info(esphome::audio::AudioStreamInfo(16, 1, 16000));
    speaker.set_volume(0.75f);  // ES8311 unity gain; use the same peak limit as alarms.
    return true;
  }

  bool update(bool blocked, uint32_t now, esphome::speaker::Speaker &speaker, esphome::switch_::Switch &amp) {
    if (!active()) return false;
    if (blocked || now - started_ >= 6000) {
      amp.turn_off();
      speaker.stop();
      finish_(blocked ? VoiceStatus::InvalidState : VoiceStatus::Expired);
      return false;
    }
    if (offset_ < pcm_.size) {
      int16_t frame[512];
      const size_t count = std::min(sizeof(frame), pcm_.size - offset_);
      std::memcpy(frame, pcm_.data.get() + offset_, count);
      for (size_t i = 0; i < count / sizeof(frame[0]); ++i) frame[i] /= 4;
      const size_t written = speaker.play(reinterpret_cast<const uint8_t *>(frame), count, 0);
      offset_ += written;
      if (written && !amp.state) amp.turn_on();
    } else if (!speaker.has_buffered_data()) {
      if (!draining_) {
        draining_ = true;
        drain_started_ = now;
      }
      // Three 32 ms DMA buffers and the frame just handed off by the speaker.
      if (now - drain_started_ >= 128) {
        amp.turn_off();
        finish_(VoiceStatus::Applied);
        return false;
      }
    }
    return true;
  }

 private:
  void finish_(VoiceStatus status) {
    pcm_ = {};
    if (locked_) {
      esp_pm_lock_release(lock_);
      locked_ = false;
    }
    capture.complete_playback(status);
  }

  VoicePcm pcm_;
  size_t offset_ = 0;
  uint32_t started_ = 0, drain_started_ = 0;
  bool draining_ = false, locked_ = false;
  esp_pm_lock_handle_t lock_ = nullptr;
};

inline SpeechPlayback speech;
}  // namespace rlcd_voice
