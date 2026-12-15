#pragma once
#include "voice_phrase.h"
#include "voice_capture.h"

namespace rlcd_voice {

// A physical press authorizes one take only. Training can never send a normal command.
class Training {
 public:
  enum State { Ready, Connecting, Listening, Sending, Done, Failed };
  State state() const { return state_.load(); }
  bool recording() const { return state() == Listening; }

  void begin(esphome::webclock::WebClock &clock, bool enabled) {
    std::lock_guard guard(lock_);
    if (running_) return;
    if (!enabled || !clock.voice_paired() || !clock.private_sync_allowed()) { state_ = Failed; return; }
    clock_ = &clock;
    state_ = Connecting;
    running_ = allowed_ = true;
    if (xTaskCreate(run_, "voice_training", 12288, this, 1, nullptr) != pdPASS) {
      running_ = allowed_ = false;
      state_ = Failed;
    }
  }
  void cancel() {
    std::lock_guard guard(lock_);
    allowed_ = false;
    state_ = Ready;
  }
  bool tick(bool enabled) {
    if (!enabled && allowed_) cancel();
    auto current = state();
    return std::exchange(shown_, current) != current;
  }
  void feed(const uint8_t *data, size_t size) {
    std::lock_guard guard(lock_);
    if (!recording()) return;
    size = std::min(size, limit - length_);
    std::memcpy(buffer_ + length_, data, size);
    length_ += size;
    const auto active = esphome::webclock::voice_activity_bytes(data, size);
    if (active) { last_ = length_; spoken_ += active; }
    if (length_ == limit || (!last_ && length_ >= 4 * second) ||
        (last_ && length_ - last_ >= second * 9 / 10))
      state_ = spoken_ >= esphome::webclock::voice_min_active_bytes ? Sending : Failed;
  }

 private:
  static constexpr size_t second = 32000, limit = 8 * second;
  std::mutex lock_;
  std::atomic<State> state_{Ready};
  State shown_{Ready};
  bool running_{false};
  std::atomic<bool> allowed_{false};
  esphome::webclock::WebClock *clock_{};
  uint8_t *buffer_{};
  size_t length_{}, last_{}, spoken_{};

  bool record_() {
    const auto ticket = clock_->training_ticket();
    if (ticket.empty() || !allowed_) return false;
    std::unique_ptr<uint8_t, decltype(&std::free)> data(
        static_cast<uint8_t *>(heap_caps_malloc(limit, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), &std::free);
    if (!data) return false;
    {
      std::lock_guard guard(lock_);
      if (!allowed_) return false;
      buffer_ = data.get();
      length_ = spoken_ = last_ = 0;
      state_ = Listening;
    }
    const auto start = esp_timer_get_time();
    while (recording() && esp_timer_get_time() - start < 9500000) vTaskDelay(pdMS_TO_TICKS(30));
    {
      std::lock_guard guard(lock_);
      buffer_ = nullptr;
      if (state() != Sending) { state_ = Failed; return false; }
    }
    std::string_view body(reinterpret_cast<const char *>(data.get()), length_);
    if (ticket[0] != 'c') {
      std::unique_ptr<PhraseSample> sample(new (std::nothrow) PhraseSample{});
      if (!sample || !training_take(*sample, data.get(), length_)) return false;
      // A single 993-byte feature array followed by the compact clip.
      std::memcpy(data.get(), &sample->profile.samples.front(), sizeof(Phrase));
      std::memcpy(data.get() + sizeof(Phrase), sample->clip.data(), sample->audio_size());
      body = {reinterpret_cast<const char *>(data.get()), sizeof(Phrase) + sample->audio_size()};
    }
    return clock_->upload_training(ticket.c_str(), body, allowed_) == 204;
  }

  static void run_(void *ctx) {
    auto &self = *static_cast<Training *>(ctx);
    const bool ok = self.record_();
    {
      std::lock_guard guard(self.lock_);
      self.state_ = !self.allowed_ ? Ready : ok ? Done : Failed;
      self.running_ = false;
    }
    vTaskDelete(nullptr);
  }
};
inline Training training;
}  // namespace rlcd_voice
