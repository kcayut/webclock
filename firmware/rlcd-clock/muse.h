#pragma once

#include "esphome/components/rlcd_muse/muse_transport.h"
#include "muse_avatars.h"
#include "muse_diagnostics.h"

#include <atomic>
#include <algorithm>
#include <cstring>
#include <driver/usb_serial_jtag.h>
#include <esp_heap_caps.h>
#include <freertos/idf_additions.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <span>
#include <string_view>
#include <vector>

namespace rlcd_muse {

class Muse {
 public:
  enum Screen { Home, Settings, Modes, Avatars, Pairing, PairState, Forget, Replace, Token, Debug };
  enum Row { ModeMenu, PairMenu, TextVoice, BluetoothVoice, LiveVoice, PairStatus, PairPhone, ForgetPhone, SetToken, IdleMenu, DebugMenu, AvatarMenu };
  enum Face { Idle, Listening, Thinking, Speaking, Error };
  Screen screen = Home;
  Avatar avatar = Avatar::Fish;
  bool swimming = false;
  size_t row = 0;
  bool forget_failed = false;
  IdleReturn idle_return;
  PageWifi page_wifi;
  Console console;
  static constexpr uint32_t hold_ms = 350;
  static constexpr uint32_t max_talk_ms = 30000;

  static std::span<const Row> rows(Screen screen, bool paired) {
    static constexpr Row settings[] = {ModeMenu, AvatarMenu, PairPhone, IdleMenu, DebugMenu, PairMenu};
    static constexpr Row modes[] = {TextVoice, BluetoothVoice, LiveVoice};
    static constexpr Row pair[] = {PairStatus, PairPhone, SetToken};
    static constexpr Row unpair[] = {PairStatus, ForgetPhone, SetToken};
    switch (screen) {
      case Settings: return settings;
      case Modes: return modes;
      case Pairing: return paired ? std::span<const Row>(unpair) : std::span<const Row>(pair);
      default: return {};
    }
  }

  void open_menu(Screen target, size_t selection = 0) {
    screen = target;
    row = selection;
  }

  void open_settings(Row item) {
    const auto items = rows(Settings, false);
    open_menu(Settings, std::find(items.begin(), items.end(), item) - items.begin());
  }

  void setup() {
    audio_ = xQueueCreateWithCaps(24, sizeof(Chunk), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mic_lock_ = xSemaphoreCreateMutex();
    instance_ = this;
    muse_init([](const int16_t *pcm, size_t frames) { return instance_->queue_reply(pcm, frames); });
  }

  void key_down(uint32_t now, bool hints_visible) {
    pressed_ = true;
    press_status_ = muse_status();
    key_armed_ = hints_visible || press_status_ == MUSE_UNPAIRED ||
        press_status_ == MUSE_CONFIRM || text_status_ == MUSE_TEXT_UNAVAILABLE;
    held_ = pending_hold_ = false;
    pressed_at_ = now;
  }

  bool key_is_tap(uint32_t now) const { return pressed_ && !held_ && now - pressed_at_ < hold_ms; }

  void key_hold(uint32_t now) {
    if (screen != Home || !pressed_ || held_ || now - pressed_at_ < hold_ms) return;
    held_ = true;
    if (press_status_ == MUSE_UNPAIRED || pairing(press_status_) || pairing(muse_status())) return;
    if (text_mode() && text_status_ == MUSE_TEXT_UNAVAILABLE) {
      muse_text_heartbeat(true);
      return;
    }
    if (hold_ready_) {
      begin_talk(now);
    } else if (muse_paired() && !playing_) {
      pending_hold_ = true;
      if (!transport_ready_ && text_mode()) muse_text_heartbeat(true);
    }
  }

  // A release can open settings or confirm only the prompt visible when pressed.
  bool key_up(uint32_t now) {
    if (!pressed_) return false;
    pressed_ = pending_hold_ = false;
    const auto status = muse_status();
    if (held_ || now - pressed_at_ >= hold_ms) {
      if (talking_) finish_capture(true, now, mic_ended_.exchange(false));
      return press_status_ == MUSE_UNPAIRED && status == MUSE_UNPAIRED;
    }
    if (!key_armed_) return false;
    if (press_status_ == MUSE_UNPAIRED && status == MUSE_UNPAIRED) muse_pair();
    else if (press_status_ == MUSE_CONFIRM && status == MUSE_CONFIRM) muse_confirm();
    else return !pairing(status) && !pairing(press_status_) && press_status_ != MUSE_UNPAIRED;
    return false;
  }

  static bool pairing(muse_status_t status) {
    return status == MUSE_PAIRING || status == MUSE_CONFIRM || status == MUSE_REGISTERING;
  }

  bool shows_avatar(muse_status_t status) const {
    return screen == Home && status != MUSE_UNPAIRED && !pairing(status) &&
           (text_mode() || (muse_paired() && status >= MUSE_DISCONNECTED && status != MUSE_ERROR));
  }

  bool tick(bool on_page, bool audio_ready, bool wifi, uint32_t now, int banner_height,
            muse_caption_width_t caption_width) {
    if (!on_page) {
      pressed_ = false;
      live_request_ = 0;
      reply_view_.clear();
      turn_issue_ = MUSE_LOOKUP_OK;
      if (screen != Token) screen = Home;
    }
    // The paired phone can deliver updated credentials over BLE even during Wi-Fi chat.
    muse_page(on_page && screen != Token);
    const bool text_open = wants_wifi(on_page) && wifi;
    if (talking_ && talk_over_wifi_ && !text_open) mic_on_.store(false);
    muse_text_network(text_open);
    if (text_open && !talking_ && !waiting() && now - heartbeat_at_ >= 5000) {
      heartbeat_at_ = now;
      muse_text_heartbeat(false);
    }
    const auto text_status = muse_text_status();
    auto log = [&](const char *event) {
      console.add(now, event);
      ESP_LOGI("muse", "%s", event);
    };
    const auto status = muse_status();
    if (!ble_started_ && muse_ble_ready()) {
      ble_started_ = true;
      log("BLE host ready");
    }
    const bool wifi_changed = wifi_seen_ != wifi;
    const auto issue = text_status == MUSE_TEXT_UNAVAILABLE ? muse_text_failure() : MUSE_LOOKUP_OK;
    const bool issue_changed = issue != issue_;
    issue_ = issue;
    const auto radio = muse_radio();
    const auto seconds = status == MUSE_PAIRING ? muse_pair_seconds() : 0;
    const bool radio_changed = radio != radio_;
    const bool countdown_changed = seconds != pair_seconds_;
    if (on_page && (!was_open_ || status != ble_status_ || radio_changed))
      log(ble_summary(status).c_str());
    ble_status_ = status;
    radio_ = radio;
    pair_seconds_ = seconds;
    if (on_page && (!was_open_ || wifi_changed)) log(wifi ? "Wi-Fi connected" : "Wi-Fi offline");
    if (text_status != text_status_ || issue_changed || (on_page && !was_open_ && text_mode())) {
      const char *events[] = {"Text off", "Text connecting", "Text ready", "Text unavailable"};
      log(events[text_status]);
      if (text_status == MUSE_TEXT_UNAVAILABLE) log(diagnostic(issue).event);
    }
    wifi_seen_ = wifi;
    was_open_ = on_page;
    text_status_ = text_status;
    if (live_request_ && on_page && screen == Home &&
        (status == MUSE_READY || int32_t(now - live_request_) >= 0)) {
      live_request_ = 0;
      muse_call_start();
    }
    const bool call_open = muse_call_poll();
    const auto call = muse_call_state();
    const bool live = call == MUSE_CALL_LIVE;
    const bool call_changed = call != call_;
    if (call_changed) {
      const auto failure = call_diagnostic(call);
      if (failure.event) log(failure.event);
      else log(call == MUSE_CALL_IDLE ? "Call idle" : call == MUSE_CALL_STARTING ? "Call starting" :
               call == MUSE_CALL_CONNECTING ? "Call connecting" : live ? "Call live" : "Call ended");
      if (!call_open && is_call_active(call_)) end_talk(false, now);
      call_ = call;
      if (!live) caption_logged_ = false;
    }
    const bool can_play = on_page && audio_ready && screen == Home &&
        (text_mode() ? text_open : muse_voice_connected());
    const bool talk_ready = text_mode() ? text_status_ == MUSE_TEXT_READY :
        status == MUSE_READY && (!live_mode() || live);
    transport_ready_ = talk_ready;
    hold_ready_ = can_play && talk_ready && !playing_;
    if (pending_hold_) {
      if (!on_page || !pressed_ || screen != Home || now - pressed_at_ > 5000) pending_hold_ = false;
      else if (hold_ready_) {
        pending_hold_ = false;
        begin_talk(now);
      }
    }
    if (on_page && screen == Home && muse_paired()) link_prompt_.update(talk_ready, now);
    else link_prompt_ = {};
    if ((!can_play && (talking_ || reply_until_)) || (talking_ && !text_mode() && !talk_ready)) {
      end_talk(false, now);
    }
    const auto assistant = muse_assistant();
    bool text_changed = false;
    if (text_mode()) {
      text_changed = update_text(now, can_play);
    } else if (reply_until_ && int32_t(now - reply_until_) >= 0) {
      finish_reply("timeout");
    } else if (reply_until_ && (assistant == MUSE_ASSISTANT_DONE || assistant == MUSE_ASSISTANT_ERROR)) {
      if (!reply_finished_) reply_finished_ = now;
      if (now - reply_finished_ >= 1000 && !playing_ && !buffered_.size && !reply_queued() &&
          (live || !muse_reply_stream_open())) finish_reply(assistant == MUSE_ASSISTANT_DONE ? "done" : "app error");
    }
    if (talking_) {
      const bool capture_lost = mic_ended_.exchange(false);
      const uint32_t limit = talk_over_wifi_ ? 15000 : max_talk_ms;
      if (now - talk_started_ >= limit || capture_lost) finish_capture(talk_ready, now, capture_lost);
    }
    key_hold(now);
    reply_on_.store(!text_mode() && can_play && !talking_ && (reply_until_ || live));
    const bool visible = on_page && shows_avatar(status);
    swimming = visible && avatar == Avatar::Fish;
    // Swimming needs more than the two bits between reply and call flags.
    const bool quiet = idle_return.quiet_ms(now) >= 30000;
    const unsigned frame = visible ? avatar_frame(avatar, face(), now, swim_, quiet) : 0;
    const bool frame_changed = frame != frame_;
    frame_ = frame;
    const unsigned state = on_page ? unsigned(status) | (unsigned(assistant) << 8) |
        (unsigned(talking_) << 16) | (unsigned(playing_) << 17) | (unsigned(reply_until_ != 0) << 18) |
        (unsigned(text_mode()) << 24) |
        (unsigned(text_status_) << 25) | (unsigned(turn_issue_ != MUSE_LOOKUP_OK) << 27) |
        (unsigned(live_mode()) << 28) | (unsigned(live_pending()) << 29) |
        (unsigned(link_prompt_.state()) << 30) : 0;
    const bool captions_changed = muse_captions(caption_width, &caption_version_, captions_);
    if (!caption_logged_ && captions_changed && captions_[0][0]) {
      ESP_LOGI("muse", "Live call subtitles received");
      caption_logged_ = true;
    }
    const int offset = on_page && screen == Home
        ? reply_view_.offset(now, ReplyView::viewport(banner_height)) : 0;
    const bool changed = frame_changed || state != displayed_ || captions_changed || text_changed ||
        offset != reply_scroll_ || (on_page && (wifi_changed || issue_changed || call_changed || radio_changed || countdown_changed));
    reply_scroll_ = offset;
    displayed_ = state;
    return changed;
  }

  void mic(const std::vector<uint8_t> &bytes) {
    if (!mic_on_.load() || bytes.size() != sizeof(mic_pcm_) || xSemaphoreTake(mic_lock_, 0) != pdTRUE) return;
    if (mic_on_.load()) {
      std::memcpy(mic_pcm_, bytes.data(), bytes.size());
      const auto queue = talk_over_wifi_ ? muse_text_pcm : muse_talk_pcm;
      if (!queue(mic_pcm_, sizeof(mic_pcm_) / sizeof(*mic_pcm_))) mic_ended_.store(true);
    }
    xSemaphoreGive(mic_lock_);
  }

  // Keep radio state separate from the rolling events. HTTP retries must not hide a BLE failure.
  static std::string ble_summary(muse_status_t status) {
    switch (status) {
      case MUSE_ERROR: {
        const int code = muse_ble_error_code();
        return std::string(muse_ble_failure()) + (code ? " (" + std::to_string(code) + ")" : "");
      }
      case MUSE_NO_TOKEN: return "BLE setup required";
      case MUSE_OFF: return "Muse BLE off";
      case MUSE_UNPAIRED: return "BLE on, not paired";
      case MUSE_PAIRING:
        switch (muse_radio()) {
          case MUSE_RADIO_ADVERTISING: return "BLE pairing advertised";
          case MUSE_RADIO_LINK: return "BLE phone linked";
          case MUSE_RADIO_RETRY: return "BLE advertising failed";
          default: return "BLE pairing starting";
        }
      case MUSE_CONFIRM: return "BLE awaiting approval";
      case MUSE_REGISTERING: return "BLE registering";
      case MUSE_DISCONNECTED:
        if (muse_radio() == MUSE_RADIO_RETRY) return "BLE advertising failed";
        return muse_radio() == MUSE_RADIO_ADVERTISING ? "BLE waiting for phone" : "BLE on";
      case MUSE_CONNECTING: return muse_ble_ready() ? "BLE phone connecting" : "BLE starting";
      case MUSE_READY: return "BLE phone ready";
    }
    return "BLE status unknown";
  }
  bool wants_wifi(bool on_page) const { return on_page && text_mode() && screen != Token && screen != Forget && screen != Replace && !pairing(muse_status()); }
  muse_lookup_t issue() const { return text_status_ == MUSE_TEXT_UNAVAILABLE ? issue_ : turn_issue_; }
  muse_text_status_t text_status() const { return text_status_; }
  bool talking() const { return talking_; }
  bool playing() const { return playing_; }
  bool waiting() const { return reply_until_ != 0; }
  bool busy_for_idle_return() const {
    const auto status = muse_status();
    return pressed_ || talking() || waiting() || playing() || reply_queued() || live_pending() || call_active() ||
           screen == Token || status == MUSE_PAIRING || status == MUSE_CONFIRM || status == MUSE_REGISTERING;
  }
  muse_call_t call() const { return muse_call_state(); }
  bool call_active() const { return is_call_active(call()); }
  const char *caption(int line) const { return captions_[line]; }
  Row mode() const { return mode_; }
  // A stored preference must not start a live call.
  void set_preference(uint8_t saved) {
    mode_ = saved == 1 ? TextVoice : saved == 2 ? LiveVoice : BluetoothVoice;
  }
  uint8_t preference() const { return mode_ == TextVoice ? 1 : mode_ == LiveVoice ? 2 : 0; }
  // Until the SDK loads the pairing record the Bluetooth setup controls must stay available.
  bool text_mode() const { return mode_ == TextVoice && muse_paired(); }
  bool live_mode() const { return mode_ == LiveVoice && muse_paired(); }
  bool live_pending() const { return live_request_ != 0; }
  LinkPrompt::State link_prompt() const { return link_prompt_.state(); }
  const ReplyView &reply_view() const { return reply_view_; }
  bool reply_queued() const { return audio_ && uxQueueMessagesWaiting(audio_); }
  Face face() const {
    if (talking_) return Listening;
    if (playing_) return Speaking;
    if (text_mode() ? (turn_issue_ != MUSE_LOOKUP_OK || text_status_ == MUSE_TEXT_UNAVAILABLE) :
        (muse_assistant() == MUSE_ASSISTANT_ERROR || call_diagnostic(call()).event != nullptr))
      return Error;
    return waiting() ? Thinking : Idle;
  }
  unsigned frame() const { return frame_; }

  bool play(bool blocked, uint32_t now, esphome::speaker::Speaker &speaker, esphome::switch_::Switch &amp) {
    if (blocked || screen != Home || !reply_on_.load()) {
      if (playing_) stop_playback(speaker, amp);
      buffered_ = {};
      while (audio_ && xQueueReceive(audio_, &buffered_, 0) == pdTRUE) {}
      buffered_ = {};
      offset_ = 0;
      return false;
    }
    const auto turn = generation_.load();
    for (unsigned chunk = 0; chunk < 24; ++chunk) {
      if (!buffered_.size && (!audio_ || xQueueReceive(audio_, &buffered_, 0) != pdTRUE)) break;
      if (buffered_.turn != turn) {
        buffered_ = {};
        offset_ = 0;
        continue;
      }
      speaker.start();
      const auto count = speaker.play(
          reinterpret_cast<const uint8_t *>(buffered_.samples) + offset_, buffered_.size - offset_);
      if (!count) break;
      if (!playing_) {
        playing_ = true;
        amp.turn_on();
      }
      last_audio_ = now;
      offset_ += count;
      if (offset_ < buffered_.size) break;
      offset_ = 0;
      buffered_ = {};
    }
    if (playing_ && now - last_audio_ >= 180 && !speaker.has_buffered_data()) stop_playback(speaker, amp);
    return playing_ || buffered_.size || reply_queued();
  }

  void open_token(uint32_t now) {
    screen = Token;
    token_until_ = now + 120000;
    token_size_ = 0;
    discard_token_ = false;
    muse_page(false);
  }

  void choose_mode(Row selection, uint32_t now) {
    end_talk(false, now);
    live_request_ = 0;
    if (selection != LiveVoice) muse_call_end();
    if (mode_ != selection) {
      muse_text_network(false);
      mode_ = selection;
      turn_issue_ = MUSE_LOOKUP_OK;
      reply_view_.clear();
    }
    if (live_mode() && !call_active()) live_request_ = now + 60000;
    screen = Home;
  }

  void close_token() {
    clear_token();
    open_menu(Pairing, 2);
  }

  bool token_expired(uint32_t now) const { return int32_t(now - token_until_) >= 0; }

  bool poll_token() {
    char bytes[128]{};
    const int count = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), 0);
    for (int i = 0; i < count; ++i) {
      const char ch = bytes[i];
      if (ch == '\r') continue;
      if (ch != '\n') {
        if (!discard_token_ && ch >= 32 && ch <= 126 && token_size_ < sizeof(token_) - 1)
          token_[token_size_++] = ch;
        else discard_token_ = true;
        continue;
      }
      constexpr std::string_view prefix = ">sdk_token=";
      const std::string_view line(token_, token_size_);
      if (!discard_token_ && line.starts_with(prefix)) {
        token_[token_size_] = 0;
        const bool saved = muse_save_token(token_ + prefix.size());
        clear_token();
        volatile char *tmp = bytes;
        for (size_t j = 0; j < sizeof(bytes); ++j) *tmp++ = 0;
        const std::string_view reply = saved ? "\n@sdk_token ok\n" : "\n@sdk_token error\n";
        usb_serial_jtag_write_bytes(reply.data(), reply.size(), pdMS_TO_TICKS(75));
        return saved;
      }
      clear_token();
    }
    return false;
  }

 private:
  static bool is_call_active(muse_call_t state) {
    return state == MUSE_CALL_STARTING || state == MUSE_CALL_CONNECTING || state == MUSE_CALL_LIVE;
  }

  struct Chunk {
    uint32_t turn = 0;
    size_t size = 0;
    int16_t samples[160];
  };

  bool queue_reply(const int16_t *pcm, size_t frames) {
    if (!audio_ || !reply_on_.load()) return false;
    Chunk packet{};
    packet.turn = generation_.load();
    while (frames && reply_on_.load() && packet.turn == generation_.load()) {
      const size_t count = std::min(frames, sizeof(packet.samples) / sizeof(*packet.samples));
      packet.size = count * sizeof(*pcm);
      const int level = muse_volume();
      for (size_t i = 0; i < count; ++i) packet.samples[i] = pcm[i] * level / 100;
      if (xQueueSend(audio_, &packet, pdMS_TO_TICKS(200)) != pdTRUE) return false;
      reply_frames_.fetch_add(count, std::memory_order_relaxed);
      pcm += count;
      frames -= count;
    }
    return frames == 0;
  }

  void turn_failed(muse_lookup_t issue, uint32_t now) {
    // A cancelled turn may emit a second generic error after the timeout.
    if (turn_issue_ != MUSE_LOOKUP_OK) return;
    turn_issue_ = issue;
    const auto event = diagnostic(issue).event;
    console.add(now, event);
    ESP_LOGW("muse", "%s", event);
  }

  bool update_text(uint32_t now, bool active) {
    if (!active) return false;
    char text[160];
    bool changed = false;
    if (reply_until_) muse_text_drain();
    for (auto event = muse_text_next(text, sizeof(text)); event != MUSE_TEXT_NONE;
         event = muse_text_next(text, sizeof(text))) {
      if (!text_full_ && reply_view_.empty() && event == MUSE_TEXT_REPLY && text[0]) {
        reply_view_.set(text, false, now);
        changed = true;
      }
      if (event == MUSE_TEXT_DONE || event == MUSE_TEXT_ERROR) {
        if (event == MUSE_TEXT_ERROR) turn_failed(MUSE_TURN_FAILED, now);
        else if (turn_issue_ == MUSE_LOOKUP_OK) {
          console.add(now, "Text reply complete");
          ESP_LOGI("muse", "Wi-Fi text turn complete");
        }
        if (talking_) end_talk(false, now);
        cancel_reply();
        changed = true;
      }
    }
    bool shortened = false;
    if (const auto *reply = muse_text_reply(&text_revision_, &shortened)) {
      if (!text_full_) {
        ESP_LOGI("muse", "Wi-Fi text reply received");
        reply_view_.clear();
      }
      text_full_ = true;
      reply_view_.set(reply, shortened, now);
      changed = true;
    }
    if (reply_until_ && int32_t(now - reply_until_) >= 0) {
      muse_text_end(false);
      cancel_reply();
      turn_failed(MUSE_TURN_TIMEOUT, now);
      changed = true;
    }
    return changed;
  }

  void begin_talk(uint32_t now) {
    if (!audio_ || !mic_lock_) return;
    if (text_mode() && reply_until_) end_talk(false, now);
    else cancel_reply();
    xSemaphoreTake(mic_lock_, portMAX_DELAY);
    talk_over_wifi_ = text_mode();
    if (text_mode()) {
      reply_view_.clear();
      text_full_ = false;
      turn_issue_ = MUSE_LOOKUP_OK;
    }
    if (talk_over_wifi_ ? muse_text_begin() : muse_talk_begin()) {
      talk_started_ = now;
      talking_ = true;
      mic_ended_.store(false);
      mic_on_.store(true);
    } else {
      link_prompt_.show_offline(now);
      if (text_mode()) turn_failed(MUSE_TURN_START, now);
    }
    xSemaphoreGive(mic_lock_);
  }

  void finish_capture(bool send, uint32_t now, bool lost) {
    if (send) idle_return.touch(now);
    end_talk(send && (!talk_over_wifi_ || !lost), now);
    if (talk_over_wifi_ && lost) turn_failed(MUSE_TURN_AUDIO, now);
  }

  void end_talk(bool send, uint32_t now) {
    if (talking_) {
      mic_on_.store(false);
      xSemaphoreTake(mic_lock_, portMAX_DELAY);
      if (talk_over_wifi_ && mic_ended_.exchange(false)) {
        send = false;
        turn_failed(MUSE_TURN_AUDIO, now);
      }
    }
    if (send) {
      reply_until_ = now + (talk_over_wifi_ ? 180000 : 90000);
      reply_frames_.store(0, std::memory_order_relaxed);
      reply_on_.store(!talk_over_wifi_);
    } else {
      if (reply_until_ && talk_over_wifi_) muse_text_end(false);
      cancel_reply();
    }
    if (talking_) {
      if (talk_over_wifi_) muse_text_end(send);
      else muse_talk_end(send);
      std::memset(mic_pcm_, 0, sizeof(mic_pcm_));
      xSemaphoreGive(mic_lock_);
      talking_ = false;
    }
  }

  void cancel_reply() {
    reply_on_.store(false);
    generation_.fetch_add(1);
    reply_until_ = 0;
    reply_finished_ = 0;
  }

  void finish_reply(const char *reason) {
    char stats[224]{};
    muse_reply_stats(stats, sizeof(stats));
    ESP_LOGI("muse", "Reply %s, %u PCM samples: %s", reason,
             static_cast<unsigned>(reply_frames_.load(std::memory_order_relaxed)), stats);
    cancel_reply();
  }

  void stop_playback(esphome::speaker::Speaker &speaker, esphome::switch_::Switch &amp) {
    amp.turn_off();
    speaker.stop();
    playing_ = false;
  }

  void clear_token() {
    volatile char *next = token_;
    for (size_t i = 0; i < sizeof(token_); ++i) *next++ = 0;
    token_size_ = 0;
    discard_token_ = false;
  }

  static inline Muse *instance_ = nullptr;
  QueueHandle_t audio_ = nullptr;
  SemaphoreHandle_t mic_lock_ = nullptr;
  int16_t mic_pcm_[512];
  Chunk buffered_{};
  size_t offset_ = 0;
  uint32_t displayed_ = 0, pressed_at_ = 0, talk_started_ = 0, reply_until_ = 0, reply_finished_ = 0;
  uint32_t last_audio_ = 0, token_until_ = 0;
  uint32_t caption_version_ = UINT32_MAX;
  char captions_[MUSE_CAPTION_LINES][MUSE_CAPTION_BYTES]{};
  bool caption_logged_ = false, ble_started_ = false;
  Row mode_ = BluetoothVoice;
  uint32_t live_request_ = 0;
  bool hold_ready_ = false, talk_over_wifi_ = false;
  muse_text_status_t text_status_ = MUSE_TEXT_OFF;
  muse_lookup_t issue_ = MUSE_LOOKUP_OK, turn_issue_ = MUSE_LOOKUP_OK;
  muse_status_t ble_status_ = MUSE_OFF;
  muse_radio_t radio_ = MUSE_RADIO_IDLE;
  unsigned pair_seconds_ = 0;
  LinkPrompt link_prompt_;
  uint32_t heartbeat_at_ = 0;
  bool transport_ready_ = false;
  bool text_full_ = false;
  uint32_t text_revision_ = 0;
  int reply_scroll_ = 0;
  ReplyView reply_view_;
  muse_call_t call_ = MUSE_CALL_IDLE;
  SwimCycle swim_;
  unsigned frame_ = 0;
  std::atomic<uint32_t> generation_{0}, reply_frames_{0};
  std::atomic<bool> mic_on_{false}, reply_on_{false}, mic_ended_{false};
  bool pending_hold_ = false, wifi_seen_ = false, was_open_ = false;
  muse_status_t press_status_ = MUSE_OFF;
  bool pressed_ = false, key_armed_ = false, held_ = false, talking_ = false, playing_ = false;
  char token_[108]{};
  size_t token_size_ = 0;
  bool discard_token_ = false;
};

inline Muse muse;

}  // namespace rlcd_muse
