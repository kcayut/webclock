#pragma once

#include "voice_phrase.h"
#include <atomic>
#include <nvs.h>

namespace rlcd_voice {

inline PersonalWords words;
inline constexpr const char *profile_keys[] = {"wake_v1", "stop_v1"};

inline void load_words() {
  nvs_handle_t handle;
  if (nvs_open_from_partition("webclock", "voice_words", NVS_READONLY, &handle) != ESP_OK) return;
  for (size_t i = 0; i < std::size(profile_keys); ++i) {
    auto &profile = words.profiles[i];
    size_t size = 0;
    if (nvs_get_blob(handle, profile_keys[i], nullptr, &size) != ESP_OK) continue;
    if (size == sizeof(PhraseProfile)) {  // Profiles saved before replay was supported.
      if (nvs_get_blob(handle, profile_keys[i], static_cast<PhraseProfile *>(&profile), &size) != ESP_OK ||
          size != sizeof(PhraseProfile) || !profile.valid()) profile = {};
    } else if (size <= sizeof(PhraseSample)) {
      std::unique_ptr<PhraseSample> sample(new (std::nothrow) PhraseSample);
      if (sample && nvs_get_blob(handle, profile_keys[i], sample.get(), &size) == ESP_OK && sample->valid(size, i)) {
        if (profile.load(*sample)) words.saved[i] = std::move(sample);
        else profile = {};
      }
    }
  }
  nvs_close(handle);
}

inline bool save_word(bool stop, const PhraseProfile *profile, const PhraseSample *sample) {
  if (profile && (!sample || !sample->valid(sample->size(), stop))) return false;
  nvs_handle_t handle;
  if (nvs_open_from_partition("webclock", "voice_words", NVS_READWRITE, &handle) != ESP_OK) return false;
  const auto *key = profile_keys[stop];
  // Replace the template and its recording together, never as separate keys.
  auto result = profile ? nvs_set_blob(handle, key, sample, sample->size()) : nvs_erase_key(handle, key);
  if (!profile && result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  return result == ESP_OK;
}

// The worker owns the buffer until completion. Only the physical editor can accept it.
class PhraseDownload {
 public:
  using Clock = esphome::webclock::WebClock;
  const std::string &receipt() const { return receipt_; }
  bool start(Clock &clock) { return begin_(clock, words.stop, 0); }
  bool has_next() const { return !next_.empty(); }
  bool can_skip_conflict() const {
    return words.pulling && !words.stop && words.notice == PersonalWords::TooSimilar && has_next();
  }
  void pull(Clock &clock, bool paired, bool online, bool more = false) {
    words.request_results(paired, online && clock.voice_paired() && clock.private_sync_allowed(), more);
    if (words.step != PersonalWords::Download) return;
    if (running_ || sample_) {
      words.received(nullptr, SIZE_MAX, 0);
      return;
    }
    // Manual review takes over from the background offer.
    clock.take_phrase_offer();
    if (!more) next_.clear();
    if (!begin_(clock, more, 0, true)) words.received(nullptr, SIZE_MAX, 0);
  }

  bool poll(Clock &clock, uint64_t now, bool allowed, bool idle) {
    if (!allowed) {
      clock.take_phrase_offer();
      discard_ = true;
    }
    if (running_) return false;
    if (sample_) {
      if (discard_ || (deadline_ && now >= deadline_)) {
        sample_.reset();
        return false;
      }
      if (deadline_) {
        if (!idle) return false;
        words.offer(stop_, std::move(sample_), bytes_, now, label_);
        return words.incoming();
      }
      if (words.step != PersonalWords::Download) {
        sample_.reset();
        return false;
      }
      words.received(std::move(sample_), bytes_, now, label_);
      if (words.notice == PersonalWords::AlreadySaved && has_next()) pull(clock, true, true, true);
      return true;
    }
    if (idle && allowed) {
      const auto offer = clock.take_phrase_offer();
      if (offer != Clock::PhraseOffer::None)
        begin_(clock, offer == Clock::PhraseOffer::Stop, now + 120000);
    }
    return false;
  }

 private:
  bool begin_(Clock &clock, bool stop, uint64_t deadline, bool pull = false) {
    if (running_ || sample_ || !clock.voice_paired() || !clock.private_sync_allowed()) return false;
    sample_.reset(new (std::nothrow) PhraseSample);
    if (!sample_) return false;
    if (!deadline && !pull) {
      training_ = words.take_training();
      if (!training_) { sample_.reset(); return false; }
    }
    clock_ = &clock;
    stop_ = stop;
    pull_ = pull;
    deadline_ = deadline;
    discard_ = false;
    running_ = true;
    if (xTaskCreate(fetch_, "phrase_download", 8192, this, 1, nullptr) == pdPASS) return true;
    sample_.reset();
    training_.reset();
    running_ = false;
    return false;
  }

  std::atomic<bool> running_{false};
  Clock *clock_ = nullptr;
  uint64_t deadline_ = 0;
  bool discard_ = false;
  std::unique_ptr<PhraseSample> sample_;
  std::unique_ptr<PhraseTraining> training_;
  std::string receipt_, next_;
  esphome::webclock::PhraseLabel label_;
  bool pull_ = false;
  size_t bytes_ = 0;
  bool stop_ = false;
  static void fetch_(void *arg) {
    auto &self = *static_cast<PhraseDownload *>(arg);
    self.bytes_ = self.clock_->fetch_phrase(self.stop_, self.training_ ? self.training_->body() : std::string_view{},
                                           self.sample_.get(), sizeof(PhraseSample), self.receipt_, self.label_,
                                           self.pull_ ? &self.next_ : nullptr);
    if (self.pull_ && self.bytes_ && self.bytes_ != SIZE_MAX &&
        ((self.stop_ && !self.sample_->is_word(true)) ||
         (!self.next_.empty() && !self.sample_->is_word(false))))
      self.bytes_ = SIZE_MAX;
    self.training_.reset();
    self.running_ = false;
    vTaskDelete(nullptr);
  }
};

inline PhraseDownload download;

}  // namespace rlcd_voice
