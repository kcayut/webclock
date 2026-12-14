#pragma once

#include "voice_phrase.h"
#include <nvs.h>

namespace rlcd_voice {

inline PersonalWords words;
inline constexpr const char *profile_keys[] = {"wake_v1", "stop_v1"};

inline void load_words() {
  nvs_handle_t handle;
  if (nvs_open_from_partition("webclock", "voice_words", NVS_READONLY, &handle) != ESP_OK) return;
  for (size_t i = 0; i < std::size(profile_keys); ++i) {
    auto &profile = words.profiles[i];
    size_t size = sizeof(profile);
    if (nvs_get_blob(handle, profile_keys[i], &profile, &size) != ESP_OK ||
        size != sizeof(profile) || !profile.valid()) profile = {};
  }
  nvs_close(handle);
}

inline bool save_word(bool stop, const PhraseProfile *profile) {
  nvs_handle_t handle;
  if (nvs_open_from_partition("webclock", "voice_words", NVS_READWRITE, &handle) != ESP_OK) return false;
  const auto *key = profile_keys[stop];
  auto result = profile ? nvs_set_blob(handle, key, profile, sizeof(*profile)) : nvs_erase_key(handle, key);
  if (!profile && result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  return result == ESP_OK;
}

}  // namespace rlcd_voice
