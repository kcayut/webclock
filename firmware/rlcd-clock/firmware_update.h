#pragma once

#include "firmware_release.h"
#include <esp_heap_caps.h>
#include <memory>
#include "release_key.h"
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_flash.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <esp_system.h>
#include "esphome/core/log.h"
#include "esphome/components/ota/ota_backend.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <strings.h>

#if !defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) || !defined(USE_OTA_ROLLBACK) || defined(USE_SAFE_MODE_BOOT_IS_GOOD_ON_SHUTDOWN)
#error RLCD updates require bootloader rollback and a stable boot before confirmation
#endif
// The clock uses its own setup portal. Never expose ESPHome's unsigned /update handler.
#if defined(USE_WIFI_AP) || defined(USE_WEB_SERVER)
#error Do not enable an ESPHome fallback AP or web server on the RLCD
#endif

namespace rlcd_update {

inline bool flash_matches(uint32_t offset, size_t length, const std::array<uint8_t, 32> &expected) {
  uint8_t buffer[1024];
  std::array<uint8_t, 32> actual{};
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  bool ok = mbedtls_sha256_starts(&sha, 0) == 0;
  for (size_t pos = 0; ok && pos < length; pos += sizeof(buffer)) {
    const auto bytes = std::min(sizeof(buffer), length - pos);
    ok = esp_flash_read(esp_flash_default_chip, buffer, offset + pos, bytes) == ESP_OK &&
         mbedtls_sha256_update(&sha, buffer, bytes) == 0;
  }
  ok = ok && mbedtls_sha256_finish(&sha, actual.data()) == 0;
  mbedtls_sha256_free(&sha);
  return ok && actual == expected;
}

// The running application's SDK flags alone cannot prove that the installed bootloader can roll back.
inline bool rollback_loader() {
  constexpr char expected[] = "03f90b60145aa4f48694ef8340a18b6d7a98e1bd336a7156c7838007b936a512";
  std::array<uint8_t, 32> known{};
  return decode(expected, known.data(), known.size()) && flash_matches(0, 0x5180, known);
}

inline bool verify(std::string_view message, const uint8_t *signature, size_t length) {
  mbedtls_pk_context key;
  mbedtls_pk_init(&key);
  uint8_t digest[32];
  const bool valid = mbedtls_pk_parse_public_key(&key, reinterpret_cast<const uint8_t *>(release_key),
                                                sizeof(release_key)) == 0 &&
      mbedtls_sha256(reinterpret_cast<const uint8_t *>(message.data()), message.size(), digest, 0) == 0 &&
      mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, digest, sizeof(digest), signature, length) == 0;
  mbedtls_pk_free(&key);
  return valid;
}

inline const esp_partition_t *inactive_slot() {
  const auto *running = esp_ota_get_running_partition();
  const auto *target = esp_ota_get_next_update_partition(nullptr);
  const auto slot = [](const esp_partition_t *p) {
    return p && p->size == slot_bytes &&
        ((p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 && p->address == 0x10000) ||
         (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1 && p->address == 0x690000));
  };
  if (!slot(running) || !slot(target) || running == target || esp_ota_get_boot_partition() != running)
    return nullptr;
  esp_ota_img_states_t state{};
  return esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_VALID ? target : nullptr;
}

// A release is selected only after the whole stream, digest and ESP image have all passed.
struct Image {
  esp_ota_handle_t handle{};
  mbedtls_sha256_context hash{};
  void abort() {
    if (handle) esp_ota_abort(handle);
    handle = 0;
    mbedtls_sha256_free(&hash);
  }
  bool begin(const esp_partition_t *target) {
    mbedtls_sha256_init(&hash);
    return mbedtls_sha256_starts(&hash, 0) == 0 &&
           esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle) == ESP_OK;
  }
  bool write(const uint8_t *data, size_t size) {
    return mbedtls_sha256_update(&hash, data, size) == 0 && esp_ota_write(handle, data, size) == ESP_OK;
  }
  State finish(const esp_partition_t *target, const Release &expected) {
    std::array<uint8_t, 32> result{};
    if (mbedtls_sha256_finish(&hash, result.data()) || result != expected.digest) return State::Invalid;
    const auto error = esp_ota_end(handle);
    handle = 0;
    return error == ESP_OK && flash_matches(target->address, expected.size, expected.digest)
        ? State::Verified : State::WriteError;
  }
};

struct Connection {
  std::string location;
  esp_http_client_handle_t client{};
  ~Connection() { if (client) esp_http_client_cleanup(client); }
  int64_t open(const std::string &url) {
    esp_http_client_config_t config{};
    config.url = url.c_str();
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.timeout_ms = 12000;
    config.disable_auto_redirect = true;
    config.buffer_size = 4096;
    config.user_data = this;
    config.event_handler = [](esp_http_client_event_t *event) -> esp_err_t {
      if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value &&
          !strcasecmp(event->header_key, "Location") && allowed_url(event->header_value))
        static_cast<Connection *>(event->user_data)->location = event->header_value;
      return ESP_OK;
    };
    client = esp_http_client_init(&config);
    if (!client || esp_http_client_open(client, 0) != ESP_OK) return -1;
    return esp_http_client_fetch_headers(client);
  }
};

class Updater : public esphome::ota::OTAGlobalStateListener {
 public:
  State state = State::Checking;
  Release release;
  unsigned percent = 0;
  bool restored = false;

  bool (*low_power)() = nullptr;

  bool (*save_settings)() = nullptr;

  void boot() {
    esphome::ota::get_global_ota_callback()->add_global_state_listener(this);
    loader_ok_ = rollback_loader();
    const auto *current = esp_ota_get_running_partition();
    esp_ota_img_states_t status{};
    if (!current || esp_ota_get_state_partition(current, &status) != ESP_OK) return;
    ESP_LOGI("rlcd_update", "Running %s, %u KiB, state %u", current->label, unsigned(current->size / 1024), unsigned(status));
    pending_ = status == ESP_OTA_IMG_PENDING_VERIFY;
    const auto *other = esp_ota_get_next_update_partition(nullptr);
    restored = other && esp_ota_get_state_partition(other, &status) == ESP_OK &&
        (status == ESP_OTA_IMG_ABORTED || status == ESP_OTA_IMG_INVALID);
  }

  bool healthy(bool ready) {
    startup_checked_ = true;
    if (!ready && pending_) {
      ESP_LOGE("rlcd_update", "Display or saved settings unavailable on first boot, reverting");
      const auto error = esp_ota_mark_app_invalid_rollback_and_reboot();
      ESP_LOGE("rlcd_update", "Rollback failed: %s", esp_err_to_name(error));
      if (esp_ota_check_rollback_is_possible()) esp_restart();
    }
    return ready;
  }

  void confirmed() {
    esp_ota_img_states_t status{};
    if (pending_ && (esp_ota_get_state_partition(esp_ota_get_running_partition(), &status) != ESP_OK ||
                     status != ESP_OTA_IMG_VALID)) {
      ESP_LOGE("rlcd_update", "Boot confirmation failed");
      if (esp_ota_check_rollback_is_possible()) esp_restart();
      return;
    }
    ready_ = loader_ok_ && inactive_slot();
    pending_ = false;
    ESP_LOGI("rlcd_update", "Stable boot, rollback loader: %d, OTA ready: %d", loader_ok_, ready_);
  }

  // Private builds also support authenticated LAN uploads. Stop the pull writer before ESPHome begins.
  void on_ota_global_state(esphome::ota::OTAState event, float, uint8_t, esphome::ota::OTAComponent *) override {
    if (event != esphome::ota::OTA_STARTED) return;
    if (pending_ || state == State::Restart) esp_restart();
    cancel();
    std::lock_guard guard(flash_);
    image_.abort();
  }

  void check(const char *version, bool online, bool time_set) {
    if (staged(state) || state == State::Restart || (running_ && !cancel_)) return;
    // Back followed immediately by re-entry can race an HTTP read that is
    // still draining. Never reuse that request or its candidate image.
    if (!running_) installed_ = version;
    recheck_ = false;
    if (!online) state = State::Offline;
    else if (!time_set) state = State::NeedTime;
    else if (running_) {
      recheck_ = true;
      state = State::Checking;
    } else start_(false);
  }

  void install(bool online) {
    if (running_ || state != State::Confirm) return;
    if (!online) state = State::Offline;
    else if (low_power && low_power()) state = State::LowPower;
    else if (!startup_checked_) state = State::Booting;
    else if (!ready_ || !(target_ = inactive_slot())) state = State::NeedUSB;
    else start_(true);
  }

  void cancel() {
    recheck_ = false;
    cancel_ = true;
    if (staged(state)) state = State::Cancelled;
  }

  // Only the main loop may select a verified boot image. Ringing does not
  // interrupt a check or download. Pending snoozes retain their live context.
  bool poll(bool open, bool ringing, bool snoozing, bool setup) {
    if (!open && (running_ || staged(state))) cancel();
    const uint32_t now = esp_timer_get_time() / 1000;
    if (staged(state)) {
      const auto next = gate_.next(state, now, ringing, snoozing, setup);
      if (next == state) return false;
      if (next == State::Restart && low_power && low_power()) {
        gate_.since = now;
        if (state == State::WaitPower) return false;
        state = State::WaitPower;
      } else state = next == State::Restart ? activate_() : next;
      ESP_LOGI("rlcd_update", "Restart gate state %u", unsigned(state));
      return true;
    }
    if (!running_) return false;
    if (!done_.load()) {
      const unsigned value = progress_.load();
      if (value == percent) return false;
      percent = value;
      return true;
    }
    running_ = false;
    if (cancel_) {
      if (recheck_ && open) start_(false);
      else if (state == State::Checking || state == State::Transfer) state = State::Cancelled;
      return true;
    }
    state = result_;
    if (state == State::Verified) {
      percent = 100;
      gate_.since = now;
      state = gate_.next(state, now, ringing, snoozing, setup);
    }
    if (state == State::Available) {
      release = std::move(candidate_);
#ifdef USE_WEBCLOCK_STATIC_PROFILE
      state = State::Private;
#endif
    }
    return true;
  }

 private:
  void run_worker() {
    result_ = download_();
    {
      std::lock_guard guard(flash_);
      image_.abort();
    }
    ESP_LOGI("rlcd_update", "%s result %u, cancelled=%d, stack free minimum %u",
             target_ ? "Install" : "Check", unsigned(result_), int(cancel_.load()),
             unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    done_ = true;
  }

  RestartGate gate_;
  bool recheck_ = false;
  State activate_() {
    if (!target_ || target_ != inactive_slot()) return State::WriteError;
    if (!save_settings || !save_settings()) {
      ESP_LOGE("rlcd_update", "Settings not saved, keeping current firmware");
      return State::SaveError;
    }
    return esp_ota_set_boot_partition(target_) == ESP_OK ? State::Restart : State::WriteError;
  }

  bool running_ = false, ready_ = false, pending_ = false, loader_ok_ = false, startup_checked_ = false;
  std::mutex flash_;
  Image image_;
  const char *installed_{};
  const esp_partition_t *target_{};
  std::atomic<bool> done_{false}, cancel_{false};
  std::atomic<unsigned> progress_{0};
  Release candidate_;
  State result_{};

  void start_(bool install) {
    if (!install) {
      target_ = nullptr;
      release = {};
    }
    recheck_ = false;
    running_ = true;
    cancel_ = done_ = false;
    progress_ = percent = 0;
    state = install ? State::Transfer : State::Checking;
    if (xTaskCreate(worker_, "rlcd_update", 12288, this, 1, nullptr) == pdPASS) return;
    ESP_LOGW("rlcd_update", "Cannot start %s worker, largest internal block %u",
             install ? "install" : "check", unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    state = State::NoMemory;
    running_ = false;
  }

  static void worker_(void *arg) {
    static_cast<Updater *>(arg)->run_worker();
    vTaskDelete(nullptr);
  }

  State download_() {
    // Keep the HTTP chunk in external RAM. Flash writes still run on a
    // dedicated internal stack so alarm sync can proceed during downloads.
    constexpr size_t chunk = 4096;
    std::unique_ptr<char, decltype(&heap_caps_free)> buffer(
        static_cast<char *>(heap_caps_malloc(chunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
    if (!buffer) {
      ESP_LOGW("rlcd_update", "Cannot allocate 4 KiB download buffer in PSRAM");
      return State::NoMemory;
    }
    auto *buf = buffer.get();
    std::string url = target_ ? release.url() : manifest_url;
    const int64_t deadline = esp_timer_get_time() + (target_ ? 300'000'000 : 45'000'000);
    for (int hop = 0; hop < 4 && !cancel_ && esp_timer_get_time() < deadline; ++hop) {
      Connection connection;
      const auto length = connection.open(url);
      if (length < 0) break;
      const auto status = esp_http_client_get_status_code(connection.client);
      if (status == 301 || status == 302 || status == 307 || status == 308) {
        if (connection.location.empty()) break;
        url = std::move(connection.location);
        continue;
      }
      if (status == 404 && !target_) return State::Missing;
      if (status != 200) break;
      if (length <= 0 || (target_ ? length != release.size : length > int64_t(manifest_limit))) return State::Invalid;
      if (target_) {
        std::lock_guard guard(flash_);
        if (cancel_ || !image_.begin(target_)) return State::WriteError;
      }
      size_t received = 0;
      while (received < size_t(length)) {
        if (cancel_ || esp_timer_get_time() >= deadline) return State::NetworkError;
        const int count = esp_http_client_read(connection.client, buf + (target_ ? 0 : received),
                                               std::min(chunk, size_t(length) - received));
        if (count <= 0) return State::NetworkError;
        received += count;
        if (target_) {
          std::lock_guard guard(flash_);
          if (cancel_ || !image_.write(reinterpret_cast<uint8_t *>(buf), count)) return State::WriteError;
          progress_ = std::min(99u, unsigned(received * 100 / release.size));
        }
      }
      if (!esp_http_client_is_complete_data_received(connection.client)) return State::NetworkError;
      if (!target_) return parse({buf, received}, installed_, candidate_, verify);
      std::lock_guard guard(flash_);
      return cancel_ ? State::Cancelled : image_.finish(target_, release);
    }
    return State::NetworkError;
  }
};

inline Updater updater;

}  // namespace rlcd_update
