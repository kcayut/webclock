#include "rlcd_audio.h"

#include "esphome/core/log.h"

#include <cstring>
#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>

namespace esphome::rlcd_duplex {

static const char *const TAG = "rlcd_audio";
static constexpr gpio_num_t MCLK = GPIO_NUM_16;

// Allow IRQ latency and FIFO skew, then resynchronize when an interrupt is missed.
constexpr bool frame_before(int64_t first, int64_t second) { return first + 16000 <= second; }

static_assert(frame_before(100000, 132000));
static_assert(!frame_before(100000, 101000));
static_assert(!frame_before(101000, 100000));

RlcdMicrophone::RlcdMicrophone(DuplexAudio *duplex) : duplex_(duplex) {
  this->audio_stream_info_ = audio::AudioStreamInfo(16, 1, SAMPLE_RATE);
}

void RlcdMicrophone::start() {
  if (!this->duplex_->is_failed()) this->duplex_->listening_.store(true);
}

void RlcdMicrophone::stop() { this->duplex_->listening_.store(false); }

void RlcdMicrophone::loop() {
  // Wake-word start/stop may run on another task. Only the main loop owns I2C and I2S transitions.
  if (this->duplex_->is_failed()) return;
  const bool ready = this->duplex_->update_power_();
  this->state_ = ready && this->duplex_->rx_on_ ? microphone::STATE_RUNNING : microphone::STATE_STOPPED;
}

RlcdSpeaker::RlcdSpeaker(DuplexAudio *duplex) : duplex_(duplex) {
  this->audio_stream_info_ = audio::AudioStreamInfo(16, 1, SAMPLE_RATE);
}

void RlcdSpeaker::start() {
  if (this->duplex_->is_failed() || this->state_ != speaker::STATE_STOPPED) return;
  this->duplex_->playback_active_ = true;
  this->duplex_->update_power_();
  if (this->duplex_->tx_on_ && this->duplex_->output_power_.ready(true)) this->state_ = speaker::STATE_RUNNING;
  else this->duplex_->playback_active_ = false;
}

size_t RlcdSpeaker::play(const uint8_t *data, size_t length, TickType_t ticks_to_wait) {
  this->start();
  if (this->state_ != speaker::STATE_RUNNING || this->audio_stream_info_ != audio::AudioStreamInfo(16, 1, SAMPLE_RATE))
    return 0;
  return xStreamBufferSend(this->duplex_->playback_, data, length & ~size_t(1), ticks_to_wait);
}

void RlcdSpeaker::stop() {
  if (this->state_ != speaker::STATE_RUNNING) return;
  portENTER_CRITICAL(&this->duplex_->playback_reset_lock_);
  xStreamBufferReset(this->duplex_->playback_);
  portEXIT_CRITICAL(&this->duplex_->playback_reset_lock_);
  this->set_paused(false);
  this->stopped_at_ = millis();
  this->state_ = speaker::STATE_STOPPING;
}

void RlcdSpeaker::loop() {
  // The amp turns off immediately. Wait for old DMA samples before letting a new alarm enable it.
  constexpr uint32_t drain_ms = (DuplexAudio::DMA_BUFFERS + 1) * DuplexAudio::SAMPLES * 1000 / SAMPLE_RATE;
  if (this->state_ == speaker::STATE_STOPPING && millis() - this->stopped_at_ >= drain_ms) {
    this->state_ = speaker::STATE_STOPPED;
    this->duplex_->playback_active_ = false;
  }
}

bool RlcdSpeaker::has_buffered_data() const {
  return !this->duplex_->is_failed() && !xStreamBufferIsEmpty(this->duplex_->playback_);
}

void RlcdSpeaker::set_paused(bool paused) { this->duplex_->paused_.store(paused, std::memory_order_relaxed); }

void DuplexAudio::setup() {
  this->reference_queue_ = xQueueCreate(3, sizeof(Frame));
  this->mic_queue_ = xQueueCreate(3, sizeof(Frame));
  this->playback_ = xStreamBufferCreate(SAMPLE_RATE * sizeof(int16_t) * 120 / 1000, 1);
  if (!this->reference_queue_ || !this->mic_queue_ || !this->playback_) {
    ESP_LOGE(TAG, "Unable to allocate audio buffers");
    this->cleanup_();
    return;
  }

  aec_config_t aec_config = {
    .mic_num = 1,
    .ref_num = 1,
    .out_num = 1,
    .filter_length = 4,
    .sample_rate = SAMPLE_RATE,
    .caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
    .mode = AEC_MODE_FD_LOW_COST,
    .nlp_level = AEC_NLP_LEVEL_NORMAL,
  };
  this->aec_ = aec_create_from_config(&aec_config);
  if (this->aec_ == nullptr || aec_get_chunksize(this->aec_) != SAMPLES) {
    ESP_LOGW(TAG, "Acoustic echo cancellation unavailable");
    if (this->aec_ != nullptr) aec_destroy(this->aec_);
    this->aec_ = nullptr;
  }

  const esp_err_t err = this->init_i2s_();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "I2S setup failed: %s", esp_err_to_name(err));
    this->cleanup_();
    return;
  }
  if (xTaskCreate([](void *arg) { static_cast<DuplexAudio *>(arg)->capture_(); }, TAG, 8192, this, 4, nullptr) != pdPASS) {
    ESP_LOGE(TAG, "Unable to start audio capture task");
    this->cleanup_();
    return;
  }
  ESP_LOGI(TAG, "Duplex I2S ready, echo cancellation %s", this->aec_ != nullptr ? "enabled" : "unavailable");
}

esp_err_t DuplexAudio::init_i2s_() {
  // A warm reset may have left the clock pin held in standby.
  esp_err_t release = gpio_hold_dis(MCLK);
  if (release != ESP_OK) return release;
  i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  channels.dma_desc_num = DMA_BUFFERS;
  channels.dma_frame_num = SAMPLES;
  esp_err_t err = i2s_new_channel(&channels, &this->tx_, &this->rx_);
  if (err != ESP_OK) return err;

  // Both codecs share the same clock pins and use Philips 16-bit stereo slots.
  const i2s_std_config_t config = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {.mclk = MCLK, .bclk = GPIO_NUM_9, .ws = GPIO_NUM_45, .dout = GPIO_NUM_8, .din = GPIO_NUM_10},
  };
  err = i2s_channel_init_std_mode(this->tx_, &config);
  if (err != ESP_OK) return err;
  err = i2s_channel_init_std_mode(this->rx_, &config);
  if (err != ESP_OK) return err;

  const i2s_event_callbacks_t callbacks = {.on_recv = on_received_, .on_sent = on_sent_};
  err = i2s_channel_register_event_callback(this->tx_, &callbacks, this);
  if (err != ESP_OK) return err;
  err = i2s_channel_register_event_callback(this->rx_, &callbacks, this);
  if (err != ESP_OK) return err;

  return ESP_OK;
}

bool DuplexAudio::update_power_() {
  const bool mic = this->wants_input();
  const bool tx = mic || this->playback_active_;  // TX supplies the shared clock even during capture only.
  if (this->retry_at_ && int32_t(millis() - this->retry_at_) < 0 && !(tx && !this->tx_on_)) return false;
  if (!this->retry_at_ && mic == this->rx_on_ && tx == this->tx_on_ &&
      this->mclk_held_ == !tx && (!this->adc_ || this->mic_power_.ready(mic)) &&
      (!this->dac_ || this->output_power_.ready(tx))) return true;
  auto channel = [](i2s_chan_handle_t handle, bool &running, bool enable) {
    if (running == enable) return true;
    if ((enable ? i2s_channel_enable(handle) : i2s_channel_disable(handle)) != ESP_OK) return false;
    running = enable;
    return true;
  };
  // Disabling an IDF channel leaves MCLK running. Hold the pad only while
  // both directions are idle and release it before restoring the codecs.
  if (tx && this->mclk_held_) {
    if (gpio_hold_dis(MCLK) != ESP_OK) return false;
    this->mclk_held_ = false;
  }
  // Arm RX before starting the shared clock. An ADC/RX fault must not prevent a ringing alarm.
  bool ok = channel(this->rx_, this->rx_on_, mic);
  ok &= channel(this->tx_, this->tx_on_, tx);
  if (this->adc_) ok &= this->mic_power_.apply(*this->adc_, mic);
  this->capture_ready_.store(mic && ok);
  if (this->dac_) ok &= this->output_power_.apply(*this->dac_, tx);
  if (!tx && !this->tx_on_ && !this->rx_on_ && !this->mclk_held_) {
    this->mclk_held_ = gpio_hold_en(MCLK) == ESP_OK;
    ok &= this->mclk_held_;
  }
  if (!ok) {
    if (!this->retry_at_ || int32_t(millis() - this->retry_at_) >= 0)
      ESP_LOGW(TAG, "Audio power transition failed (mic=%d tx=%d)", mic, tx);
    this->retry_at_ = millis() + 1000;
    return false;
  }
  this->retry_at_ = 0;
  return true;
}

void DuplexAudio::cleanup_() {
  if (this->rx_ != nullptr) i2s_del_channel(this->rx_);
  if (this->tx_ != nullptr) i2s_del_channel(this->tx_);
  if (this->reference_queue_ != nullptr) vQueueDelete(this->reference_queue_);
  if (this->mic_queue_ != nullptr) vQueueDelete(this->mic_queue_);
  if (this->playback_ != nullptr) vStreamBufferDelete(this->playback_);
  if (this->aec_ != nullptr) aec_destroy(this->aec_);
  this->mark_failed();
}

bool IRAM_ATTR DuplexAudio::on_received_(i2s_chan_handle_t, i2s_event_data_t *event, void *arg) {
  auto &self = *static_cast<DuplexAudio *>(arg);
  self.rx_frame_.timestamp = esp_timer_get_time();
  const auto *stereo = static_cast<const int16_t *>(event->dma_buf);
  for (size_t i = 0; i < SAMPLES; ++i) self.rx_frame_.samples[i] = stereo[2 * i + 1];
  BaseType_t wake = pdFALSE;
  xQueueSendFromISR(self.mic_queue_, &self.rx_frame_, &wake);
  return wake == pdTRUE;
}

bool IRAM_ATTR DuplexAudio::on_sent_(i2s_chan_handle_t, i2s_event_data_t *event, void *arg) {
  auto &self = *static_cast<DuplexAudio *>(arg);
  self.tx_frame_.timestamp = esp_timer_get_time();
  auto *stereo = static_cast<int16_t *>(event->dma_buf);
  BaseType_t wake = pdFALSE;
  size_t count = 0;
  // Pause consumption only. The alarm's existing expiry still shuts the amp off and clears the queue.
  if (!self.paused_.load(std::memory_order_relaxed)) {
    portENTER_CRITICAL_ISR(&self.playback_reset_lock_);
    count = xStreamBufferReceiveFromISR(self.playback_, self.next_playback_, sizeof(Frame::samples), &wake) /
            sizeof(int16_t);
    portEXIT_CRITICAL_ISR(&self.playback_reset_lock_);
  }
  bool audible = false;
  for (size_t i = 0; i < SAMPLES; ++i) {
    self.tx_frame_.samples[i] = stereo[2 * i];  // The DMA buffer still holds the audio just sent to the DAC.
    audible |= stereo[2 * i] != 0;
    stereo[2 * i] = i < count ? self.next_playback_[i] : 0;
    stereo[2 * i + 1] = 0;
  }
  self.tx_frame_.audible = audible;
  if (self.wants_input()) xQueueSendFromISR(self.reference_queue_, &self.tx_frame_, &wake);
  return wake == pdTRUE;
}

void DuplexAudio::capture_() {
  Frame mic{}, reference{};
  alignas(16) int16_t cancelled[SAMPLES];
  std::vector<uint8_t> pcm(sizeof(mic.samples));
  unsigned tail_frames = 0;
  while (true) {
    xQueueReceive(this->mic_queue_, &mic, portMAX_DELAY);
    while (frame_before(reference.timestamp, mic.timestamp)) {
      if (xQueueReceive(this->reference_queue_, &reference, pdMS_TO_TICKS(10)) != pdTRUE) break;
    }
    if (!this->wants_input() || !this->capture_ready_.load() || this->microphone_ == nullptr) continue;

    const int16_t *samples = mic.samples;
    const bool paired = !frame_before(reference.timestamp, mic.timestamp) &&
                        !frame_before(mic.timestamp, reference.timestamp);
    if (paired && reference.audible) tail_frames = 5;
    if (this->aec_ != nullptr && paired && tail_frames > 0) {
      aec_process(this->aec_, mic.samples, reference.samples, cancelled);
      samples = cancelled;
      --tail_frames;
    }
    std::memcpy(pcm.data(), samples, sizeof(mic.samples));
    this->microphone_->speaker_audible_ = paired && reference.audible;
    this->microphone_->data_callbacks_.call(pcm);
  }
}

}  // namespace esphome::rlcd_duplex
