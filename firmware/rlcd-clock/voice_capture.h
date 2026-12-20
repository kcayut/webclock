#pragma once

#include "wake_log.h"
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
#include <utility>
#include <vector>

namespace rlcd_voice {
using esphome::webclock::VoiceCommand;
using esphome::webclock::VoiceFeedback;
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
  enum Confirmation { NoConfirmation, CommandApplied, ItemSaved, CommandQueued,
                      Uploading, TooQuiet, HeardStop, UploadFailed, NotApplied, TimedOut };
  struct View {
    State state = Waiting;
    uint32_t wakes = 0;
    uint32_t history_revision = 0;
    int status = 0;
    bool listening = false;
    bool pause_alarm = false;
    VoiceIntent intent{};
    Confirmation confirmation = NoConfirmation;
    esphome::webclock::VoiceText feedback{};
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
    current.history_revision = wake_log_.revision();
    current.pause_alarm = !suspended_ && sound_.pause_after_wake(local_sound_, now, local_stop_until_);
    current.listening = !suspended_ && (current.state == Recording || (personal_pause_ && current.pause_alarm) ||
        (local_wake_only_ && wake_log_.recent(0).collecting));
    if (now >= feedback_until_) {
      current.confirmation = NoConfirmation;
      current.feedback = {};
    }
    if (!suspended_ && !captured_sound_.active() && (current.state == Queued || current.state == Sending))
      current.confirmation = current.state == Queued ? Uploading :
          !upload_allowed_ ? UploadFailed : now >= sent_ + 12'000 ? TimedOut : Uploading;
    return current;
  }

  WakeEntry wake_entry(size_t index) {
    std::lock_guard guard(lock_);
    return wake_log_.recent(index);
  }

  WakeEntry find_wake(uint32_t id) {
    std::lock_guard guard(lock_);
    return wake_log_.find(id);
  }

  VoicePcm replay(uint32_t id) {
    std::lock_guard guard(lock_);
    if (suspended_ || view_.state == Recording || view_.state == Queued) return {};
    return wake_log_.replay(id, allocate_audio_);
  }

  void suppress_replay_input(bool playing) {
    std::lock_guard guard(lock_);
    replay_input_ = playing;
    // A subsequent command must not reuse microphone samples from a local replay.
    preroll_size_ = 0;
    if (playing) wake_log_.finish();
  }

  void wake(bool connected, uint64_t now, time_t timestamp, bool personal = false) {
    std::lock_guard guard(lock_);
    if (suspended_ || replay_input_ ||
        (personal_pause_ && sound_.pause_after_wake(local_sound_, now, local_stop_until_))) return;
    ++view_.wakes;
    local_wake_only_ = false;
    wake_log_.begin(timestamp, buffer_ ? allocate_audio_ : nullptr, personal);
    wake_recording_until_ = now + 4000;
    read_preroll_(preroll_size_, [this](const uint8_t *pcm, size_t size) { wake_log_.append(pcm, size); });
    if (!buffer_ || !result_ || local_stop_pending_) return;
    const bool busy = view_.state == Recording || view_.state == Queued || view_.state == Sending;
    if (sound_.active()) {
      personal_pause_ = false;
      local_sound_ = sound_;
      local_stop_until_ = now + 4000;
    } else if (busy) {
      return;
    }
    clear_feedback_();
    if (busy) return;
    view_.status = 0;
    view_.intent = VoiceIntent::None;
    started_ = now;
    captured_sound_ = sound_;
    if (!captured_sound_.active()) wake_cue_until_ = now + 500;
    local_wake_only_ = !connected || !clock_->voice_paired();
    if (local_wake_only_) {
      view_.state = connected ? Unpaired : Offline;
      return;
    }
    // Inference may finish after the first syllable of the command reaches the mic.
    clip_size_ = 0;
    // The personal phrase ends in silence. Never prefix the upload with its microphone history.
    read_preroll_(personal ? 0 : std::min(preroll_size_, upload_preroll), [this](const uint8_t *pcm, size_t size) {
      std::memcpy(buffer_ + header_size + clip_size_, pcm, size);
      clip_size_ += size;
    });
    command_window_ = {};
    preroll_size_ = 0;
    view_.state = Recording;
  }

  void prompt_shown() {
    std::lock_guard guard(lock_);
    if (view_.state == Recording && !captured_sound_.active()) command_window_.prompt_shown();
  }

  // A personal wake during a ring only makes room to hear the stop phrase.
  // Do not open a recording, send a request or arm the built-in English "Stop".
  void listen_for_stop(uint64_t now, const VoiceSoundState &ring) {
    std::lock_guard guard(lock_);
    if (suspended_ || replay_input_ || local_stop_pending_ || !ring.active() || ring.preview || ring != sound_) return;
    const bool paused = ring.pause_after_wake(local_sound_, now, local_stop_until_);
    if (paused && personal_pause_) return;
    clear_feedback_();
    interrupt_recording_();
    personal_pause_ = true;
    local_sound_ = ring;
    if (!paused) local_stop_until_ = now + 4000;
  }

  // A stop phrase heard after an ordinary wake is reserved even when no alarm is playing.
  void discard_stop_phrase(uint64_t now) {
    std::lock_guard guard(lock_);
    if (sound_.active()) return;
    if (view_.state == Recording || view_.state == Queued) confirm_(HeardStop, now);
    interrupt_recording_();
    wake_log_.finish();
    preroll_size_ = 0;
  }

  void local_stop(uint64_t now, const VoiceSoundState *matched_ring = nullptr) {
    std::lock_guard guard(lock_);
    if (suspended_ || !sound_.active()) return;
    if (matched_ring) {
      if (sound_.preview || *matched_ring != sound_) return;
      local_sound_ = *matched_ring;
      clear_feedback_();
    } else if (personal_pause_ || now >= local_stop_until_) return;
    silent_stop_ = matched_ring != nullptr;
    local_stop_until_ = 0;
    local_stop_pending_ = true;
    interrupt_recording_();
  }

  bool filtering_chime(uint64_t now) const { return now < chime_end_; }

  void data(const std::vector<uint8_t> &bytes) {
    std::lock_guard guard(lock_);
    if (!buffer_ || suspended_ || replay_input_) return;
    const size_t length = bytes.size() & ~size_t(1);
    if (!length) return;
    wake_log_.append(bytes.data(), length);
    const size_t recent = std::min(length, preroll_capacity);
    const auto *samples = bytes.data() + length - recent;
    auto *preroll = buffer_ + header_size + clip_capacity;
    const size_t tail = std::min(recent, preroll_capacity - preroll_head_);
    std::memcpy(preroll + preroll_head_, samples, tail);
    std::memcpy(preroll, samples + tail, recent - tail);
    preroll_head_ = (preroll_head_ + recent) % preroll_capacity;
    preroll_size_ = std::min(preroll_capacity, preroll_size_ + recent);
    if (view_.state != Recording) return;
    const size_t count = std::min(length, clip_capacity - clip_size_);
    if (!count) return;
    std::memcpy(buffer_ + header_size + clip_size_, bytes.data(), count);
    clip_size_ += count;
    const bool ringing = captured_sound_.active();
    const size_t active = command_window_.activity(bytes.data(), count, ringing);
    if (command_window_.append(count, active, ringing) || clip_size_ == clip_capacity) {
      view_.state = command_window_.active >= esphome::webclock::voice_min_active_bytes ? Queued : Waiting;
      if (!ringing && view_.state == Waiting) confirm_(TooQuiet, esp_timer_get_time() / 1000);
    }
  }

  void suspend(bool suspended) {
    std::lock_guard guard(lock_);
    if (suspended && !suspended_) clear_feedback_();
    suspended_ = suspended;
    if (!suspended) return;
    upload_allowed_ = false;
    remote_allowed_ = false;
    wake_log_.finish();
    local_stop_until_ = 0;
    interrupt_recording_();
    preroll_size_ = 0;
  }

  void send(bool connected, uint64_t now, const char *language, bool checking_stop) {
    std::lock_guard guard(lock_);
    if (now >= wake_recording_until_) wake_log_.finish();
    const bool poll = connected && !suspended_ && clock_ && clock_->voice_paired();
    if (!poll) upload_allowed_ = false;
    if (remote_allowed_.exchange(poll) != poll && remote_task_) xTaskNotifyGive(remote_task_);
    if (poll && remote_result_ && !remote_task_ && now >= remote_retry_) {
      if (xTaskCreate(poll_, "voice_poll", 8192, this, 1, &remote_task_) != pdPASS) remote_task_ = nullptr;
      remote_retry_ = now + 30'000;
    }
    // A full eight-second clip can be queued before the local matcher hears the final pause.
    if (now - started_ >= 9000 && (view_.state == Recording || (view_.state == Queued && checking_stop))) {
      interrupt_recording_();
      if (!captured_sound_.active()) confirm_(TimedOut, now);
    }
    if (view_.state != Queued || checking_stop) return;
    if (!poll) {
      view_.state = Offline;
      if (!captured_sound_.active()) confirm_(UploadFailed, now);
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
    upload_allowed_ = true;
    sent_ = now;
    upload_turn_ = feedback_turn_;
    language_ = language;
    if (xTaskCreate(upload_, "voice_upload", 8192, this, 2, nullptr) != pdPASS) {
      view_.state = Failed;
      if (!captured_sound_.active()) confirm_(UploadFailed, now);
    }
  }

  template<typename Execute, typename Stop>
  void process(uint64_t now, bool connected, const VoiceSoundState &sound, Execute execute, Stop stop) {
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
      } else {
        captured = captured_sound_;
        command = pending_;
        pending_ = {};
        pcm = std::move(pending_pcm_);
      }
      expired = suspended_ || (!local && (!connected || upload_turn_ != feedback_turn_ ||
                                         now - sent_ >= (captured.active() ? 8000 : 12000)));
    }
    const auto result = expired ? VoiceResult{VoiceStatus::Expired} :
        local ? stop(VoiceSound::All, captured) : execute(command, captured, std::move(pcm));
    if (local) {
      std::lock_guard guard(lock_);
      if (view_.state != Sending) view_.state = result.status == VoiceStatus::Applied ? Applied : Rejected;
      if (result.status == VoiceStatus::Applied) {
        if (!silent_stop_) cue_until_ = now + 1500;
        confirm_(CommandApplied, now);
      }
    } else if (result.status != VoiceStatus::Playing) {
      if (command.tool == VoiceTool::Sound && result.status == VoiceStatus::Applied) {
        std::lock_guard guard(lock_);
        if (local_sound_ == captured) local_stop_until_ = 0;
      }
      xQueueSend(result_, &result, 0);
    }
  }

  void complete_playback(VoiceStatus status) {
    const VoiceResult result{status};
    xQueueSend(result_, &result, 0);
  }

  VoicePcm take_feedback_audio(uint64_t now, bool wake_chime) {
    std::lock_guard guard(lock_);
    if (now >= feedback_until_) feedback_pcm_ = {};
    if (suspended_ || sound_.active() || pending_.id.front()) return {};
    if (now < std::exchange(wake_cue_until_, 0) && wake_chime) {
      auto pcm = chime_();
      if (pcm.data) chime_end_ = now + 320;
      return pcm;
    }
    if (view_.state == Recording || view_.state == Queued) return {};
    if (now < cue_until_) {
      cue_until_ = 0;
      return chime_();
    }
    return std::move(feedback_pcm_);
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
  static constexpr size_t bytes_per_second = WakeLog::bytes_per_second;
  static constexpr size_t clip_capacity = 8 * bytes_per_second;
  static constexpr size_t upload_preroll = bytes_per_second * 35 / 100;
  static constexpr size_t preroll_capacity = bytes_per_second * 3 / 2;
  std::mutex lock_;
  View view_;
  WakeLog wake_log_;
  uint64_t wake_recording_until_ = 0;
  uint8_t *buffer_ = nullptr;
  CommandWindow command_window_;
  size_t clip_size_ = 0, preroll_head_ = 0, preroll_size_ = 0;
  uint64_t started_ = 0, sent_ = 0, local_stop_until_ = 0;
  bool suspended_ = false, replay_input_ = false, local_stop_pending_ = false, local_wake_only_ = false;
  bool silent_stop_ = false, personal_pause_ = false;
  VoiceSoundState sound_, captured_sound_, local_sound_;
  VoiceCommand pending_;
  VoicePcm pending_pcm_;
  QueueHandle_t result_{nullptr};
  const char *language_ = "en";
  esphome::webclock::WebClock *clock_ = nullptr;
  VoiceCommand remote_pending_;
  QueueHandle_t remote_result_{nullptr};
  std::atomic<bool> remote_allowed_{false};
  std::atomic<bool> upload_allowed_{false};
  std::atomic<uint64_t> chime_end_{0};
  uint64_t remote_arrived_ = 0, remote_retry_ = 0;
  int64_t remote_expires_ = 0;
  TaskHandle_t remote_task_{nullptr};
  struct FeedbackRequest {
    std::array<char, 33> id{};
    uint32_t turn = 0;
    uint64_t expires = 0;
  };
  FeedbackRequest feedback_request_;
  VoicePcm feedback_pcm_;
  uint32_t feedback_turn_ = 0, upload_turn_ = 0;
  uint64_t feedback_until_ = 0, cue_until_ = 0, wake_cue_until_ = 0;
  bool feedback_running_ = false;

  static uint8_t *allocate_audio_(size_t size) {
    return static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }

  void read_preroll_(size_t size, auto read) const {
    if (!size) return;
    const auto *preroll = buffer_ + header_size + clip_capacity;
    const size_t start = (preroll_head_ + preroll_capacity - size) % preroll_capacity;
    const size_t tail = std::min(size, preroll_capacity - start);
    read(preroll + start, tail);
    if (tail < size) read(preroll, size - tail);
  }

  void interrupt_recording_() {
    if (view_.state == Recording || view_.state == Queued) view_.state = Interrupted;
  }

  void clear_feedback_() {
    ++feedback_turn_;
    feedback_request_ = {};
    feedback_pcm_ = {};
    feedback_until_ = cue_until_ = wake_cue_until_ = 0;
    view_.feedback = {};
  }

  void confirm_(Confirmation confirmation, uint64_t now) {
    view_.confirmation = confirmation;
    feedback_until_ = now + 5000;
  }

  static VoicePcm chime_() {
    constexpr int samples = 1280;
    constexpr int16_t wave[] = {0, 392, 694, 854, 896, 854, 694, 392, 0, -392, -694, -854, -896, -854, -694, -392};
    VoicePcm pcm;
    pcm.data.reset(static_cast<uint8_t *>(heap_caps_malloc(samples * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    if (!pcm.data) return pcm;
    pcm.size = samples * 2;
    auto *output = reinterpret_cast<int16_t *>(pcm.data.get());
    for (int i = 0; i < samples; ++i) {
      const int envelope = std::min(i * 20, samples - i);
      output[i] = wave[i % std::size(wave)] * envelope / (samples / 2);
    }
    return pcm;
  }

  bool feedback_current_(const FeedbackRequest &request) const {
    return !suspended_ && esphome::webclock::voice_feedback_current(request.turn, feedback_turn_,
                                                                   esp_timer_get_time() / 1000, request.expires);
  }

  void queue_feedback_(const std::array<char, 33> &id, uint32_t turn, uint64_t now) {
    std::lock_guard guard(lock_);
    FeedbackRequest request{id, turn, now + 15'000};
    if (!id.front() || !feedback_current_(request)) return;
    feedback_request_ = request;
    if (!feedback_running_) feedback_running_ = xTaskCreate(feedback_, "voice_feedback", 8192, this, 1, nullptr) == pdPASS;
  }

  static void feedback_(void *argument) {
    auto &self = *static_cast<Capture *>(argument);
    for (;;) {
      FeedbackRequest request;
      {
        std::lock_guard guard(self.lock_);
        request = std::exchange(self.feedback_request_, {});
        if (!request.id.front()) {
          self.feedback_running_ = false;
          break;
        }
      }
      for (;;) {
        {
          std::lock_guard guard(self.lock_);
          if (!self.feedback_current_(request)) break;
        }
        auto reply = self.clock_->fetch_voice_feedback(request.id.data());
        if (reply.status == 202 || reply.status == 204) {
          vTaskDelay(pdMS_TO_TICKS(500));
          continue;
        }
        std::lock_guard guard(self.lock_);
        if (reply.status == 200 && reply.text.front() && self.feedback_current_(request)) {
          self.view_.feedback = reply.text;
          self.feedback_pcm_ = std::move(reply.pcm);
          self.feedback_until_ = esp_timer_get_time() / 1000 + 5000;
        }
        break;
      }
    }
    vTaskDelete(nullptr);
  }

  static void write_size_(uint8_t *target, uint32_t size) {
    for (size_t i = 0; i < 4; ++i) target[i] = (size >> (8 * i)) & 0xff;
  }

  static void upload_(void *argument) {
    auto &self = *static_cast<Capture *>(argument);
    const auto turn = self.upload_turn_;
    const std::string_view wav(reinterpret_cast<const char *>(self.buffer_), header_size + self.clip_size_);
    const auto sounds = self.captured_sound_.sources();
    auto reply = self.clock_->upload_voice(wav, sounds.c_str(), self.language_, self.upload_allowed_);
    VoiceResult result;
    if (reply.command.id[0]) {
      {
        std::lock_guard guard(self.lock_);
        self.pending_ = reply.command;
        self.pending_pcm_ = std::move(reply.pcm);
        if (turn == self.feedback_turn_ && !self.suspended_) self.cue_until_ = esp_timer_get_time() / 1000 + 1500;
      }
      xQueueReceive(self.result_, &result, portMAX_DELAY);
    }
    Confirmation confirmation = NoConfirmation;
    switch (reply.intent) {
      case VoiceIntent::Saved: confirmation = ItemSaved; break;
      case VoiceIntent::Queued: confirmation = CommandQueued; break;
      case VoiceIntent::Answered:
        if (reply.feedback_id.front()) confirmation = CommandApplied;
        break;
      default:
        if (result.status == VoiceStatus::Applied) confirmation = CommandApplied;
        break;
    }
    {
      std::lock_guard guard(self.lock_);
      self.view_.status = reply.status;
      self.view_.intent = reply.intent;
      self.view_.state = reply.command.id[0] ? (result.status == VoiceStatus::Applied ? Applied : Rejected) :
                         reply.status == 200 ? Received : Failed;
      if (turn == self.feedback_turn_ && !self.suspended_) {
        const auto now = esp_timer_get_time() / 1000;
        if (confirmation != NoConfirmation) {
          if (!reply.command.id.front()) self.cue_until_ = now + 1500;
          self.confirm_(confirmation, now);
          self.view_.feedback = reply.answer;
        } else if (!self.captured_sound_.active()) {
          self.confirm_(reply.status == 200 ? NotApplied : UploadFailed, now);
        }
      }
    }
    if (reply.command.id.front()) self.clock_->report_voice_result(reply.command, result);
    if (confirmation != NoConfirmation) self.queue_feedback_(reply.feedback_id, turn, esp_timer_get_time() / 1000);
    vTaskDelete(nullptr);
  }

  static void poll_(void *argument) {
    auto &self = *static_cast<Capture *>(argument);
    std::array<char, 33> last_id{};
    while (true) {
      if (!self.remote_allowed_.load(std::memory_order_relaxed)) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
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
      const int delay_ms = reply.status == 200 ? 1000 : reply.status == 204 ? 15'000 :
                           reply.status == 0 ? 5000 : 60'000;
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(delay_ms));
    }
  }
};

inline Capture capture;

class SpeechPlayback {
 public:
  bool active() const { return bool(pcm_.data); }
  bool replaying() const { return active() && replay_; }

  bool begin(VoicePcm pcm, uint32_t now, esphome::speaker::Speaker &speaker, bool report = true, bool replay = false) {
    if (active() || !pcm.data || !pcm.size) return false;
    pcm_ = std::move(pcm);
    started_ = now;
    offset_ = 0;
    draining_ = false;
    report_ = report;
    replay_ = replay;
    if (replay_) capture.suppress_replay_input(true);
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
    if (replay_) capture.suppress_replay_input(false);
    if (locked_) {
      esp_pm_lock_release(lock_);
      locked_ = false;
    }
    if (report_) capture.complete_playback(status);
  }

  VoicePcm pcm_;
  size_t offset_ = 0;
  uint32_t started_ = 0, drain_started_ = 0;
  bool draining_ = false, locked_ = false, report_ = false, replay_ = false;
  esp_pm_lock_handle_t lock_ = nullptr;
};

inline SpeechPlayback speech;
}  // namespace rlcd_voice
