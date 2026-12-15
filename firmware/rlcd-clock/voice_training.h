#pragma once
#include "voice_phrase.h"
#ifdef ESP_PLATFORM
#include "voice_capture.h"
#endif

namespace rlcd_voice {

// Keep the training session warm on this screen. Only a second physical press submits audio.
class Training {
 public:
  enum State { Ready, Connecting, Listening, Sending, Done, Failed, NeedMode, Offline, NeedPair, NeedPlan,
               NoMemory, NoMic, Quiet, InvalidWord, Interrupted, Cancelling };
  State state() const { return state_.load(); }
  bool recording() const { return state() == Listening; }

  void press() {
    std::lock_guard guard(lock_);
    if (!allowed_ || state() == Sending) return;
    if (!prepared_) { retry_ = true; return; }
    if (recording()) {
      state_ = spoken_ >= esphome::webclock::voice_min_active_bytes ? Sending : Quiet;
    } else {
      length_ = spoken_ = quiet_ = 0;
      state_ = Listening;
    }
  }

  void cancel(State reason = Ready) {
    std::lock_guard guard(lock_);
    allowed_ = false;
    prepared_ = false;
    state_ = running_ && reason == Ready ? Cancelling : reason;
  }

  bool tick(esphome::webclock::WebClock &clock, bool practice, bool paired, bool online, bool mic, bool blocked) {
    if (!practice) {
      if (allowed_ || state() != Ready) cancel();
      shown_ = Ready;
      return false;
    }
    if (blocked) cancel(Interrupted);
    else if (!paired) cancel(NeedMode);
    else if (!online && !recording() && state() != Sending) cancel(Offline);
    else if (!clock.voice_paired() || !clock.private_sync_allowed()) cancel(NeedPair);
    else if (!mic) cancel(NoMic);
    else if (!allowed_) {
      std::lock_guard guard(lock_);
      if (!running_) {
        clock_ = &clock;
        state_ = Connecting;
        running_ = allowed_ = true;
        if (xTaskCreate(run_, "voice_training", 8192, this, 1, nullptr) != pdPASS) {
          running_ = allowed_ = false;
          state_ = NoMemory;
        }
      }
    }
    const auto current = state();
    return std::exchange(shown_, current) != current;
  }

  void feed(const uint8_t *data, size_t size) {
    std::lock_guard guard(lock_);
    if (!recording() || !size) return;
    const auto active = esphome::webclock::voice_activity_bytes(data, size);
    // Keep the gaps between syllables but don't spend memory on a wait for the next press.
    if (!active && (!spoken_ || quiet_ >= 10 * Spectrum::bytes)) return;
    if (length_ + size > capacity_) {
      const size_t next = std::max(length_ + size, capacity_ + 65536);
      auto *p = static_cast<uint8_t *>(heap_caps_realloc(buffer_, next, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      if (!p) { state_ = NoMemory; return; }
      buffer_ = p;
      capacity_ = next;
    }
    std::memcpy(buffer_ + length_, data, size);
    length_ += size;
    quiet_ = active ? 0 : quiet_ + size;
    spoken_ += active;
  }

 private:
  std::mutex lock_;
  std::atomic<State> state_{Ready};
  State shown_{Ready};
  bool running_{false}, prepared_{false};
  std::atomic<bool> allowed_{false}, retry_{false};
  esphome::webclock::WebClock *clock_{};
  uint8_t *buffer_{};
  size_t capacity_{}, length_{}, spoken_{}, quiet_{};

  State send_(const std::string &ticket, std::string &next) {
    if (ticket[0] != 'c') {
      std::unique_ptr<PhraseSample> sample(new (std::nothrow) PhraseSample{});
      if (!sample) return NoMemory;
      if (!training_take(*sample, buffer_, length_)) return InvalidWord;
      std::memcpy(buffer_, &sample->profile.samples.front(), sizeof(Phrase));
      std::memcpy(buffer_ + sizeof(Phrase), sample->clip.data(), sample->audio_size());
      length_ = sizeof(Phrase) + sample->audio_size();
    }
    std::string_view body(reinterpret_cast<const char *>(buffer_), length_);
    for (unsigned part = 0; allowed_; ++part) {
      // Leave enough audio for the final recognizer call, even at the packet boundary.
      const bool more = body.size() > 256000;
      const size_t bytes = more ? 240 * Spectrum::bytes : body.size();
      const auto stage = (more ? "more-" : "end-") + std::to_string(part);
      const int status = clock_->upload_training(ticket.c_str(), body.substr(0, bytes), allowed_, stage.c_str(), next);
      if (!more) return status == 204 ? Done : Failed;
      if (status != 202) return Failed;
      body.remove_prefix(bytes);
    }
    return Interrupted;
  }

  void session_() {
    std::string ticket;
    int64_t refresh = 0;
    while (allowed_) {
      const auto now = esp_timer_get_time();
      if (state() == Sending) {
        std::string next;
        const auto result = send_(ticket, next);
        std::lock_guard guard(lock_);
        if (!allowed_) break;
        if (result == Done || result == Failed) {
          ticket = std::move(next);
          prepared_ = !ticket.empty();
          refresh = prepared_ ? esp_timer_get_time() + 15000000 : result == Done ? esp_timer_get_time() + 6000000 : 0;
        }
        state_ = result;
      } else if (retry_.exchange(false) || now >= refresh) {
        int status = 0;
        auto renewed = clock_->training_ticket(status, ticket, recording());
        std::lock_guard guard(lock_);
        if (!allowed_) break;
        if (renewed.empty()) {
          // Never rebind a recording to a different plan during a failed heartbeat.
          if (!recording() && state() != Sending) {
            ticket.clear();
            prepared_ = false;
            if (status != 409 || state() != Done)
              state_ = status == 409 ? NeedPlan : status == 401 || status == 403 ? NeedPair : Offline;
          }
          refresh = now + 6000000;
        } else {
          if (!prepared_) state_ = Ready;
          ticket = std::move(renewed);
          prepared_ = true;
          refresh = now + 15000000;
        }
      }
      vTaskDelay(pdMS_TO_TICKS(40));
    }
    std::lock_guard guard(lock_);
    std::free(buffer_);
    buffer_ = nullptr;
    capacity_ = length_ = 0;
    if (state() == Cancelling) state_ = Ready;
    running_ = false;
  }

  static void run_(void *ctx) {
    static_cast<Training *>(ctx)->session_();
    vTaskDelete(nullptr);
  }
};
inline Training training;
}  // namespace rlcd_voice
