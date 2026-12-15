#pragma once
#include "voice_phrase.h"
#include "voice_capture.h"

namespace rlcd_voice {

// A physical press authorizes one take only. Training can never send a normal command.
class Training {
 public:
  enum State { Ready, Connecting, Listening, Sending, Done, Failed, NeedMode, Offline, NeedPair, NeedPlan,
               NoMemory, NoMic, Quiet, InvalidWord, Interrupted, Cancelling };
  State state() const { return state_.load(); }
  bool recording() const { return state() == Listening; }

  void prompt_shown() {
    std::lock_guard guard(lock_);
    if (recording()) shown_prompt_ = true;
  }

  void begin(esphome::webclock::WebClock &clock, bool paired_mode, bool online, bool mic_ready) {
    std::lock_guard guard(lock_);
    if (running_) {
      if (!allowed_) state_ = Cancelling;
      return;
    }
    if (!paired_mode) { state_ = NeedMode; return; }
    if (!online) { state_ = Offline; return; }
    if (!clock.voice_paired() || !clock.private_sync_allowed()) { state_ = NeedPair; return; }
    if (!mic_ready) { state_ = NoMic; return; }
    clock_ = &clock;
    state_ = Connecting;
    running_ = allowed_ = true;
    if (xTaskCreate(run_, "voice_training", 8192, this, 1, nullptr) != pdPASS) {
      running_ = allowed_ = false;
      state_ = NoMemory;
    }
  }
  void cancel(State reason = Ready) {
    std::lock_guard guard(lock_);
    allowed_ = false;
    state_ = running_ && reason == Ready ? Cancelling : reason;
  }
  bool tick(bool practice, bool enabled) {
    if (!practice && state() != Ready && state() != Cancelling) cancel();
    else if (!enabled && allowed_) cancel(Interrupted);
    auto current = state();
    return std::exchange(shown_, current) != current;
  }
  void feed(const uint8_t *data, size_t size) {
    std::lock_guard guard(lock_);
    if (!recording() || !shown_prompt_) return;
    size = std::min(size, limit - length_);
    std::memcpy(buffer_ + length_, data, size);
    length_ += size;
    const auto active = esphome::webclock::voice_activity_bytes(data, size);
    if (active) { last_ = length_; spoken_ += active; }
    if (length_ == limit || (!last_ && length_ >= 4 * second) ||
        (last_ && length_ - last_ >= second * 9 / 10))
      state_ = spoken_ >= esphome::webclock::voice_min_active_bytes ? Sending : Quiet;
  }

 private:
  static constexpr size_t second = 32000, limit = 8 * second;
  std::mutex lock_;
  std::atomic<State> state_{Ready};
  State shown_{Ready};
  bool running_{false}, shown_prompt_{false};
  std::atomic<bool> allowed_{false};
  esphome::webclock::WebClock *clock_{};
  uint8_t *buffer_{};
  size_t length_{}, last_{}, spoken_{};

  State record_() {
    int status = 0;
    const auto ticket = clock_->training_ticket(status);
    if (!allowed_) return Interrupted;
    if (ticket.empty()) {
      if (status == 401 || status == 403) return NeedPair;
      return status == 409 ? NeedPlan : Offline;
    }
    std::unique_ptr<uint8_t, decltype(&std::free)> data(
        static_cast<uint8_t *>(heap_caps_malloc(limit, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), &std::free);
    if (!data) return NoMemory;
    {
      std::lock_guard guard(lock_);
      if (!allowed_) return Interrupted;
      shown_prompt_ = false;
      buffer_ = data.get();
      length_ = spoken_ = last_ = 0;
      state_ = Listening;
    }
    const auto start = esp_timer_get_time();
    while (recording() && esp_timer_get_time() - start < 9500000) vTaskDelay(pdMS_TO_TICKS(30));
    {
      std::lock_guard guard(lock_);
      buffer_ = nullptr;
      if (state() != Sending) {
        if (recording()) state_ = NoMic;
        return state();
      }
    }
    std::string_view body(reinterpret_cast<const char *>(data.get()), length_);
    if (ticket[0] != 'c') {
      std::unique_ptr<PhraseSample> sample(new (std::nothrow) PhraseSample{});
      if (!sample) return NoMemory;
      if (!training_take(*sample, data.get(), length_)) return InvalidWord;
      // A single 993-byte feature array followed by the compact clip.
      std::memcpy(data.get(), &sample->profile.samples.front(), sizeof(Phrase));
      std::memcpy(data.get() + sizeof(Phrase), sample->clip.data(), sample->audio_size());
      body = {reinterpret_cast<const char *>(data.get()), sizeof(Phrase) + sample->audio_size()};
    }
    return clock_->upload_training(ticket.c_str(), body, allowed_) == 204 ? Done : Failed;
  }

  static void run_(void *ctx) {
    auto &self = *static_cast<Training *>(ctx);
    const auto result = self.record_();
    {
      std::lock_guard guard(self.lock_);
      if (self.allowed_) self.state_ = result;
      else if (self.state() == Cancelling) self.state_ = Ready;
      self.allowed_ = false;
      self.running_ = false;
    }
    vTaskDelete(nullptr);
  }
};
inline Training training;
}  // namespace rlcd_voice
