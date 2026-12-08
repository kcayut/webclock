#include "rlcd_audio.h"

#include "esphome/core/log.h"

#include <cstring>
#include <esp_heap_caps.h>
#include <esp_timer.h>

namespace esphome::rlcd_duplex {

static const char *const TAG = "rlcd_audio";

constexpr int16_t alarm_sample(int16_t sample, bool ducking) { return ducking ? sample / 6 : sample; }

static_assert(alarm_sample(-1200, false) == -1200);
static_assert(alarm_sample(-1200, true) == -200);
static_assert(alarm_sample(0, true) == 0);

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
  this->state_ = this->duplex_->listening_.load() ? microphone::STATE_RUNNING : microphone::STATE_STOPPED;
}

RlcdSpeaker::RlcdSpeaker(DuplexAudio *duplex) : duplex_(duplex) {
  this->audio_stream_info_ = audio::AudioStreamInfo(16, 1, SAMPLE_RATE);
}

void RlcdSpeaker::start() {
  if (!this->duplex_->is_failed() && this->state_ == speaker::STATE_STOPPED) this->state_ = speaker::STATE_RUNNING;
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
  this->stopped_at_ = millis();
  this->state_ = speaker::STATE_STOPPING;
}

void RlcdSpeaker::loop() {
  // The amp turns off immediately. Wait for old DMA samples before letting a new alarm enable it.
  constexpr uint32_t drain_ms = (DuplexAudio::DMA_BUFFERS + 1) * DuplexAudio::SAMPLES * 1000 / SAMPLE_RATE;
  if (this->state_ == speaker::STATE_STOPPING && millis() - this->stopped_at_ >= drain_ms)
    this->state_ = speaker::STATE_STOPPED;
}

bool RlcdSpeaker::has_buffered_data() const {
  return !this->duplex_->is_failed() && !xStreamBufferIsEmpty(this->duplex_->playback_);
}

void RlcdSpeaker::set_ducking(bool ducking) { this->duplex_->ducking_.store(ducking); }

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
    i2s_channel_disable(this->tx_);
    i2s_channel_disable(this->rx_);
    this->cleanup_();
    return;
  }
  ESP_LOGI(TAG, "Duplex I2S ready, echo cancellation %s", this->aec_ != nullptr ? "enabled" : "unavailable");
}

esp_err_t DuplexAudio::init_i2s_() {
  i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  channels.dma_desc_num = DMA_BUFFERS;
  channels.dma_frame_num = SAMPLES;
  esp_err_t err = i2s_new_channel(&channels, &this->tx_, &this->rx_);
  if (err != ESP_OK) return err;

  // Both codecs share the same clock pins and use Philips 16-bit stereo slots.
  const i2s_std_config_t config = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {.mclk = GPIO_NUM_16, .bclk = GPIO_NUM_9, .ws = GPIO_NUM_45, .dout = GPIO_NUM_8, .din = GPIO_NUM_10},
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

  // Arm the RX slave before enabling the TX clock so their first DMA frames start together.
  err = i2s_channel_enable(this->rx_);
  if (err != ESP_OK) return err;
  err = i2s_channel_enable(this->tx_);
  if (err != ESP_OK) i2s_channel_disable(this->rx_);
  return err;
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
  portENTER_CRITICAL_ISR(&self.playback_reset_lock_);
  const size_t count = xStreamBufferReceiveFromISR(self.playback_, self.next_playback_, sizeof(Frame::samples), &wake) /
                       sizeof(int16_t);
  portEXIT_CRITICAL_ISR(&self.playback_reset_lock_);
  const bool ducking = self.ducking_.load(std::memory_order_relaxed);
  bool audible = false;
  for (size_t i = 0; i < SAMPLES; ++i) {
    self.tx_frame_.samples[i] = stereo[2 * i];  // The DMA buffer still holds the audio just sent to the DAC.
    audible |= stereo[2 * i] != 0;
    stereo[2 * i] = i < count ? alarm_sample(self.next_playback_[i], ducking) : 0;
    stereo[2 * i + 1] = 0;
  }
  self.tx_frame_.audible = audible;
  xQueueSendFromISR(self.reference_queue_, &self.tx_frame_, &wake);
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
    if (!this->listening_.load() || this->microphone_ == nullptr) continue;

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
    this->microphone_->data_callbacks_.call(pcm);
  }
}

}  // namespace esphome::rlcd_duplex
