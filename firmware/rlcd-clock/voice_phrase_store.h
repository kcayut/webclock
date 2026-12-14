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
    if (size == sizeof(profile)) {  // Profiles saved before replay was supported.
      if (nvs_get_blob(handle, profile_keys[i], &profile, &size) != ESP_OK ||
          size != sizeof(profile) || !profile.valid()) profile = {};
    } else if (size <= sizeof(PhraseSample)) {
      std::unique_ptr<PhraseSample> sample(new (std::nothrow) PhraseSample);
      if (sample && nvs_get_blob(handle, profile_keys[i], sample.get(), &size) == ESP_OK && sample->valid(size, i)) {
        profile = sample->profile;
        words.saved[i] = std::move(sample);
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
  bool start(esphome::webclock::WebClock &clock) {
    if (running_ || !clock.voice_paired() || !clock.private_sync_allowed()) return false;
    training_ = words.take_training();
    if (words.action == PersonalWords::ServerRecord && !training_) return false;
    sample_.reset(new (std::nothrow) PhraseSample);
    if (!sample_) { training_.reset(); return false; }
    clock_ = &clock;
    stop_ = words.stop;
    running_ = true;
    if (xTaskCreate(fetch_, "phrase_download", 8192, this, 1, nullptr) == pdPASS) return true;
    sample_.reset();
    training_.reset();
    running_ = false;
    return false;
  }

  bool poll(uint64_t now) {
    if (running_ || !sample_) return false;
    words.received(std::move(sample_), bytes_, now);
    return true;
  }

 private:
  std::atomic<bool> running_{false};
  esphome::webclock::WebClock *clock_ = nullptr;
  std::unique_ptr<PhraseSample> sample_;
  std::unique_ptr<PhraseTraining> training_;
  size_t bytes_ = 0;
  bool stop_ = false;
  static void fetch_(void *arg) {
    auto &self = *static_cast<PhraseDownload *>(arg);
    self.bytes_ = self.clock_->fetch_phrase(self.stop_, self.training_ ? self.training_->body() : std::string_view{},
                                           self.sample_.get(), sizeof(PhraseSample));
    self.training_.reset();
    self.running_ = false;
    vTaskDelete(nullptr);
  }
};

inline PhraseDownload download;

}  // namespace rlcd_voice
