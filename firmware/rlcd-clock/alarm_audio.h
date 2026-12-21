#pragma once

#include "alarm_wav.h"
#include "esphome/components/speaker/speaker.h"
#include "esphome/components/switch/switch.h"
#include "esphome/core/log.h"

#include <atomic>
#include <cstdlib>
#include <driver/sdmmc_host.h>
#include <esp_heap_caps.h>
#include <esp_pm.h>
#include <esp_http_server.h>
#include <esp_timer.h>
#include <cerrno>
#include <esp_vfs_fat.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <sdmmc_cmd.h>

namespace rlcd_audio {

class AlarmAudio {
 public:
  bool receive(httpd_req_t *req, std::string_view boundary, uint64_t session) {
    if (!req->content_len || req->content_len > Upload::limit || writing()) return false;
    clear_upload();
    input_ = static_cast<char *>(heap_caps_malloc(req->content_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!input_) return false;
    const auto deadline = esp_timer_get_time() + 30000000;
    size_t read = 0;
    while (read < req->content_len && esp_timer_get_time() < deadline) {
      const int n = httpd_req_recv(req, input_ + read, std::min<size_t>(16384, req->content_len - read));
      if (n <= 0) break;
      read += n;
    }
    if (read == req->content_len && upload_.parse({input_, read}, boundary, session)) return true;
    clear_upload();
    return false;
  }
  unsigned upload_slot() const { return upload_.slot; }
  int writing() const { return writing_.load(); }
  void clear_upload() {
    if (writing() == 1) return;
    std::free(input_);
    input_ = nullptr;
    upload_ = {};
    writing_ = 0;
  }
  bool save_upload() {
    if (!upload_.slot || writing()) return false;
    writing_ = 1;
    if (xTaskCreate(write_card, TAG, 5120, this, 1, nullptr) == pdPASS) return true;
    writing_ = 0;
    return false;
  }
  bool playing_builtin() const { return pcm_ == FALLBACK.data(); }

  bool update(float level, uint32_t now, esphome::speaker::Speaker &speaker, esphome::switch_::Switch &amp,
              bool preview, bool immediate = false, uint8_t tone = 1, const uint8_t *theme = nullptr, size_t size = 0) {
    const bool beep = tone == 3;
    if (active_ && preview_ && !preview && level > 0.0f) {
      // Discard queued preview audio so the real alarm starts with its own gain and the first sample.
      amp.turn_off();
      speaker.stop();
      wait_for_stop_ = true;
      offset_ = 0;
    }
    preview_ = preview;
    // Overlapping schedules may switch tones without an intervening silent tick.
    const bool change_tone = active_ && tone_ != tone;
    tone_ = tone;
    if (level <= 0.0f || change_tone) {
      if (active_) {
        if (loading_) cancel_read_.store(true);
        amp.turn_off();
        speaker.stop();
        wait_for_stop_ = true;
        std::free(clip_.samples);
        clip_ = {};
        pcm_ = nullptr;
        theme_ = nullptr;
        active_ = false;
        if (locked_) {
          esp_pm_lock_release(lock_);
          locked_ = false;
        }
      }
    }
    if (!active_ && level > 0.0f) {
      active_ = true;
      started_ = now;
      offset_ = 0;
      if (!lock_) esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, TAG, &lock_);
      locked_ = lock_ && esp_pm_lock_acquire(lock_) == ESP_OK;
      speaker.set_audio_stream_info(esphome::audio::AudioStreamInfo(16, 1, SAMPLE_RATE));
      speaker.set_volume(0.75f);  // ES8311 unity gain; volume is applied once to PCM below.
      if (tone == 7) {
        // Stream the bundled 16 kHz PCM directly from flash, even without a card.
        if (valid_theme(theme, size)) {
          theme_ = theme + 44;
          sample_count_ = (size - 44) / 2;
        } else use_fallback();
      } else if (immediate || beep || tone == 2) {
        use_fallback();
      } else if (!loading_) {
        load_tone_ = tone;
        if (!results_) results_ = xQueueCreate(1, sizeof(Clip));
        cancel_read_.store(false);
        if (results_) loading_ = xTaskCreate(load_card, TAG, 4096, this, 1, nullptr) == pdPASS;
      } else {
        // A prior ring still owns the SD driver. Its result belongs to that ring.
        use_fallback();
      }
    }

    if (active_ && immediate && !pcm_ && !theme_) {
      if (loading_) cancel_read_.store(true);
      use_fallback();
    }
    if (loading_) {
      Clip result{};
      const bool in_time = now - started_ < LOAD_TIMEOUT_MS;
      if (xQueueReceive(results_, &result, 0) == pdTRUE) {
        loading_ = false;
        if (active_ && !pcm_ && !theme_ && in_time && result.samples) {
          clip_ = result;
          pcm_ = clip_.samples;
          sample_count_ = clip_.count;
          ESP_LOGI(TAG, "Playing microSD sound");
        } else {
          std::free(result.samples);
        }
      }
      if (active_ && !pcm_ && !theme_ && !in_time) {
        cancel_read_.store(true);
        use_fallback();
      }
    }
    if (active_ && !pcm_ && !theme_ && !loading_) use_fallback();
    if (wait_for_stop_ && speaker.is_stopped()) wait_for_stop_ = false;
    if (active_ && (pcm_ || theme_) && !wait_for_stop_) {
      int16_t frame[512];
      const float gain = std::min(level, 0.25f);
      size_t next = offset_;
      for (auto &sample : frame) {
        const auto raw = theme_ ? static_cast<int16_t>(read_le16(theme_ + next * 2)) : pcm_[next];
        sample = beep && next >= SAMPLE_RATE / 5 ? 0 : static_cast<int16_t>(raw * gain);
        ++next;
        if (next == sample_count_) next = 0;
      }
      const size_t written = speaker.play(reinterpret_cast<const uint8_t *>(frame), sizeof(frame), 0);
      offset_ = (offset_ + written / sizeof(int16_t)) % sample_count_;
      if (written && !amp.state) amp.turn_on();
    }
    return active_ || loading_;
  }

 private:
  struct Clip {
    int16_t *samples{nullptr};
    uint32_t count{0};
  };

  static constexpr const char *TAG = "rlcd_alarm";
  static constexpr uint32_t LOAD_TIMEOUT_MS = 3000;
  static constexpr const char *MOUNT_POINT = "/rlcd_sd";

  bool read_pcm(FILE *file, int16_t *samples, uint32_t bytes) const {
    auto *data = reinterpret_cast<uint8_t *>(samples);
    for (uint32_t offset = 0; offset < bytes;) {
      const uint32_t size = std::min<uint32_t>(bytes - offset, 16 * 1024);
      if (cancel_read_.load() || std::fread(data + offset, 1, size, file) != size) return false;
      offset += size;
    }
    return true;
  }

  static sdmmc_card_t *mount_card() {
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = GPIO_NUM_38;
    slot.cmd = GPIO_NUM_21;
    slot.d0 = GPIO_NUM_39;
    esp_vfs_fat_sdmmc_mount_config_t mount{};
    mount.max_files = 1;
    sdmmc_card_t *card = nullptr;
    const esp_err_t err = esp_vfs_fat_sdmmc_mount(MOUNT_POINT, &host, &slot, &mount, &card);
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "microSD mount failed: %s", esp_err_to_name(err));
      return {};
    }

    return card;
  }

  static void write_card(void *arg) {
    auto &audio = *static_cast<AlarmAudio *>(arg);
    bool ok = false;
    if (!audio.card_busy_.exchange(true)) {
      if (auto *card = mount_card()) {
        ok = audio.upload_.store("/rlcd_sd/WCTONES");
        esp_vfs_fat_sdcard_unmount(MOUNT_POINT, card);
      }
      audio.card_busy_ = false;
    }
    audio.writing_ = ok ? 2 : -1;
    vTaskDelete(nullptr);
  }

  Clip read_card() {
    if (card_busy_.exchange(true)) return {};
    auto *card = mount_card();
    if (!card) { card_busy_ = false; return {}; }
    Clip clip{};
    const auto source = load_tone_ >= 4 ? Upload::play_path("/rlcd_sd/WCTONES", load_tone_ - 3)
                                        : "/rlcd_sd/alarm.wav";
    if (FILE *file = std::fopen(source.c_str(), "rb")) {
      const uint32_t bytes = cancel_read_.load() ? 0 : wav_payload(file);
      if (bytes) {
        auto *samples = static_cast<int16_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (samples && read_pcm(file, samples, bytes))
          clip = {samples, bytes / static_cast<uint32_t>(sizeof(int16_t))};
        else
          std::free(samples);
      }
      std::fclose(file);
    }
    esp_vfs_fat_sdcard_unmount(MOUNT_POINT, card);
    card_busy_ = false;
    return clip;
  }

  static void load_card(void *arg) {
    auto &audio = *static_cast<AlarmAudio *>(arg);
    const Clip result = audio.read_card();
    if (xQueueSend(audio.results_, &result, 0) != pdTRUE) std::free(result.samples);
    vTaskDelete(nullptr);
  }

  void use_fallback() {
    pcm_ = FALLBACK.data();
    sample_count_ = FALLBACK.size();
    if (tone_ != 2 && tone_ != 3 && tone_ != 7) ESP_LOGW(TAG, "Playing built-in chime instead of microSD");
  }

  QueueHandle_t results_{nullptr};
  esp_pm_lock_handle_t lock_{nullptr};
  Clip clip_{};
  const int16_t *pcm_{nullptr};
  const uint8_t *theme_{nullptr};
  size_t sample_count_{0};
  size_t offset_{0};
  uint32_t started_{0};
  bool active_{false};
  bool preview_{false};
  uint8_t tone_{1}, load_tone_{1};
  std::atomic<bool> card_busy_{false};
  std::atomic<int> writing_{0};
  Upload upload_;
  char *input_{};
  bool loading_{false};
  bool locked_{false};
  bool wait_for_stop_{false};
  std::atomic<bool> cancel_read_{false};
};

inline AlarmAudio alarm;

}  // namespace rlcd_audio
