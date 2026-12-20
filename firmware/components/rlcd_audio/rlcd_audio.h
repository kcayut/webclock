#pragma once

#include "esphome/components/microphone/microphone.h"
#include "esphome/components/i2c/i2c.h"
#include "mic_power.h"
#include "esphome/components/speaker/speaker.h"
#include "esphome/core/component.h"

#include <atomic>
#include <driver/i2s_std.h>
#include <esp_aec.h>
#include <esp_attr.h>
#include <freertos/queue.h>
#include <freertos/stream_buffer.h>

namespace esphome::rlcd_duplex {

inline constexpr uint32_t SAMPLE_RATE = 16000;

class DuplexAudio;

class RlcdMicrophone final : public microphone::Microphone, public Component {
 public:
  explicit RlcdMicrophone(DuplexAudio *duplex);
  // Only meaningful inside the synchronous data callback on the capture task.
  bool speaker_audible() const { return speaker_audible_; }
  void start() override;
  void stop() override;
  void loop() override;

 private:
  friend class DuplexAudio;
  bool speaker_audible_{false};
  DuplexAudio *duplex_;
};

class RlcdSpeaker final : public speaker::Speaker, public Component {
 public:
  explicit RlcdSpeaker(DuplexAudio *duplex);
  size_t play(const uint8_t *data, size_t length) override { return this->play(data, length, 0); }
  size_t play(const uint8_t *data, size_t length, TickType_t ticks_to_wait) override;
  void start() override;
  void stop() override;
  void loop() override;
  bool has_buffered_data() const override;
  void set_paused(bool paused);

 private:
  DuplexAudio *duplex_;
  uint32_t stopped_at_{0};
};

class DuplexAudio final : public Component {
 public:
  void setup() override;
  void set_microphone(RlcdMicrophone *microphone) { this->microphone_ = microphone; }
  // Push-to-talk can use the mic without loading wake-word inference.
  void manual_input(bool enabled) { manual_input_.store(enabled); }
  bool manual_only() const { return manual_input_.load() && !listening_.load(); }
  bool wants_input() const { return listening_.load() || manual_input_.load(); }
  void set_codecs(i2c::I2CDevice *adc, i2c::I2CDevice *dac) {
    this->adc_ = adc;
    this->dac_ = dac;
  }

 private:
  friend class RlcdMicrophone;
  friend class RlcdSpeaker;

  static constexpr size_t SAMPLES = 512;  // ESP-SR full-duplex AEC uses 32 ms frames.
  static constexpr uint32_t DMA_BUFFERS = 3;

  struct Frame {
    alignas(16) int16_t samples[SAMPLES];
    int64_t timestamp;
    bool audible;
  };

  esp_err_t init_i2s_();
  bool update_power_();
  MicPower mic_power_;
  OutputPower output_power_;
  i2c::I2CDevice *adc_{nullptr}, *dac_{nullptr};
  bool mclk_held_{false};
  bool playback_active_{false}, tx_on_{false}, rx_on_{false};
  std::atomic<bool> manual_input_{false}, capture_ready_{false};
  uint32_t retry_at_{0};
  void cleanup_();
  void capture_();
  static bool IRAM_ATTR on_received_(i2s_chan_handle_t, i2s_event_data_t *event, void *arg);
  static bool IRAM_ATTR on_sent_(i2s_chan_handle_t, i2s_event_data_t *event, void *arg);

  i2s_chan_handle_t tx_{nullptr}, rx_{nullptr};
  QueueHandle_t reference_queue_{nullptr}, mic_queue_{nullptr};
  StreamBufferHandle_t playback_{nullptr};
  portMUX_TYPE playback_reset_lock_ = portMUX_INITIALIZER_UNLOCKED;
  RlcdMicrophone *microphone_{nullptr};
  aec_handle_t *aec_{nullptr};
  Frame tx_frame_{}, rx_frame_{};
  int16_t next_playback_[SAMPLES];
  std::atomic<bool> listening_{false}, paused_{false};
};

}  // namespace esphome::rlcd_duplex
