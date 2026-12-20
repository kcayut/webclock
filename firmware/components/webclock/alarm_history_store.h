#pragma once
#include "alarm_history.h"
#include <nvs.h>

namespace esphome::webclock {

// Each NVS namespace owns a distinct journal. Read v1 markers but never
// interpret a missing v2 blob as a reason to erase existing schedules.
template<size_t N>
bool load_history(nvs_handle_t handle, const char *key, FireHistory<N> &history, int64_t marker = 0) {
  size_t size = sizeof(history);
  const auto result = nvs_get_blob(handle, key, &history, &size);
  const bool ok = result == ESP_ERR_NVS_NOT_FOUND ||
                  (result == ESP_OK && size == sizeof(history) && history.cursor < N);
  if (!ok) history = {};
  history.import_marker(marker);
  return ok;
}

template<size_t N>
bool save_history(nvs_handle_t handle, const char *key, const FireHistory<N> &history, const char *legacy = nullptr) {
  return nvs_set_blob(handle, key, &history, sizeof(history)) == ESP_OK &&
         (!legacy || nvs_set_i64(handle, legacy, history.latest) == ESP_OK) && nvs_commit(handle) == ESP_OK;
}

}  // namespace esphome::webclock
