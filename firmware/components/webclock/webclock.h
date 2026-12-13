#pragma once

#include "esphome/core/defines.h"
#include "alarm_core.h"
#ifdef USE_WEBCLOCK_DESK
#include "desk_sync.h"
#include "desk_link.h"
#include "phone_pairing.h"
#include "voice_protocol.h"
#include <atomic>
#endif
#include "esphome/core/component.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/output/float_output.h"
#include "esphome/components/display/display.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <memory>
#include <string>
#include <string_view>

namespace esphome::webclock {

class WebClock : public Component {
 public:
  void set_clock(time::RealTimeClock *clock) { clock_ = clock; }
  void set_buzzer(output::FloatOutput *buzzer) { buzzer_ = buzzer; }
  void set_server_url(const std::string &value) { server_url_ = value; }
  void set_api_token(const std::string &value) { api_token_ = value; }
  void set_device_name(const std::string &value) { device_name_ = value; }
  void set_volume_limit(float value) { volume_limit_ = value; }
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }
  void draw(display::Display &screen);
  void stop();
  float ring_volume() const { return ringing_ ? ring_level_ : 0.0f; }
  bool is_ringing() const { return ringing_; }

#ifdef USE_WEBCLOCK_DESK
  void set_desk_tokens(const std::string &control, const std::string &display) {
    control_token_ = control; display_token_ = display;
  }
  void set_usb_desk_profile(const std::string &url, const std::string &control, const std::string &display,
                            const std::string &control_url, const std::string &ca);
  void start_phone_pairing(PhonePairing pairing);
  bool pending_phone_wifi(PhonePairing &pairing, bool &accepted) const;
  static bool finish_phone_wifi(bool accepted);
  static std::string wifi_origin(const std::string &ssid, const std::string &psk);
  void start_server_unpair(bool local_only = false);
  PhonePairState phone_pair_state() const { return phone_pair_state_.load(); }
  bool desk_tick(DeskAlarm &state, int legacy_value, DeskConsumedSkip &server_skip, DeskRingOverride &ring_override);
  bool save_desk_alarm(DeskAlarm &state, int value, int skip, DeskEdit kind);
  bool desk_save_error() const { return desk_save_error_; }
  void clear_desk_save_error() { desk_save_error_ = false; }
  bool take_desk_rule_change() {
    const bool changed = desk_rule_changed_;
    desk_rule_changed_ = false;
    return changed;
  }
  const std::string &ticker() const { return ticker_.all; }
  const std::string &ticker(bool reminders, bool calendar) const { return ticker_.line(reminders, calendar); }
  const DeskTicker &desk_content() const { return ticker_; }
  uint32_t reminder_revision() const { return reminder_revision_; }
  void enable_rlcd_display() { rlcd_display_ = true; }
  void set_desk_time_handler(void (*handler)(int64_t, uint32_t)) { desk_time_handler_ = handler; }
  bool has_desk_time_source() const { return !server_url_.empty() && (!display_token_.empty() || !control_token_.empty()); }
  void request_sync() { if (sync_worker_) xTaskNotifyGive(sync_worker_); }
  const DeskLink &link() const { return link_; }
  void enable_phone_alarm_sync() { phone_alarm_sync_ = true; }
  std::string_view voice_server_url() const { return server_url_; }
  bool voice_paired() const { return !display_token_.empty() && server_url_.starts_with("https://"); }
  uint32_t server_ring_start() const { return ring_started_; }
  VoiceReply upload_voice(std::string_view wav, const char *sounds, const char *language) const;
  VoiceReply poll_voice() const;
  VoiceFeedback fetch_voice_feedback(std::string_view id) const;
  void report_voice_result(const VoiceCommand &command, const VoiceResult &result) const;
  bool has_phone_alarms() const {
    return phone_alarm_sync_ && !display_token_.empty() && server_url_.starts_with("https://");
  }
  bool phone_alarms_ready() const { return has_phone_alarms() && remote_alarms_ready_; }
  AlarmOccurrence next_remote_alarm(int64_t now, bool audible_only = true) const {
    return !alarms_muted_ && remote_alarms_ready_ && snapshot_
        ? next_alarm_occurrence(*snapshot_, std::max(now, last_fired_ + 1), audible_only) : AlarmOccurrence{};
  }
  bool alarms_muted() const { return alarms_muted_; }
  bool set_alarms_muted(bool muted);
  const std::vector<Schedule> &remote_alarms() const;
  bool remote_alarms_ready() const { return remote_alarms_ready_; }
  bool toggle_remote_alarm(const std::string &id);
  bool server_ring_late() const { return server_ring_late_; }
#endif
 protected:
#ifdef USE_WEBCLOCK_DESK
  bool usb_desk_only_{false};
  std::string control_url_, server_ca_;
  const std::string &control_server_() const { return control_url_.empty() ? server_url_ : control_url_; }
  static void phone_pair_entry_(void *arg);
  PhonePairState pair_phone_(const PhonePairing &pairing);
  PhonePairState unpair_server_(bool remote, bool local_only = false);
  void handle_unpair_notice_(std::string_view code);
  std::atomic<PhonePairState> phone_pair_state_{PhonePairState::Idle};
  enum class UnpairRequest { None, Server, LocalOnly };
  std::atomic<UnpairRequest> unpair_requested_{UnpairRequest::None};
  PhonePairing phone_pairing_;
  struct TickerUpdate {
    DeskTicker *content;
    uint32_t deadline, received_at;
    int64_t server_time;
  };
  bool sync_desk_();
  DeskLink link_;
  bool access_refused_{false};
  bool sync_phone_alarms_(bool &reported);
  void report_phone_status_(std::string &pending_sync, bool synced, bool &named);
  bool persist_desk_(const DeskJournal &journal, const char *key = "desk_alarm_v1");
  void restore_desk_(DeskAlarm &state, int legacy_value);
  std::atomic<bool> daily_sync_{false};
  DeskJournal desk_journal_;
  bool desk_loaded_{false}, desk_storage_ready_{false}, desk_save_error_{false}, desk_rule_changed_{false};
  std::string control_token_, display_token_, mirror_id_;
  std::string alarm_pref_scope_;
  void restore_remote_alarm_mutes_();
  bool save_alarm_mute_(const char *key, bool muted);
  bool alarms_muted_{false};
  DeskTicker ticker_;
  uint64_t binding_{0};
  uint32_t mirror_generation_{0}, ticker_deadline_{0};
  bool phone_alarm_sync_{false}, remote_alarms_ready_{false}, alarm_page_dirty_{false}, rlcd_display_{false};
  bool server_ring_late_{false};
  uint32_t reminder_revision_{0};
  void (*desk_time_handler_)(int64_t, uint32_t) = nullptr;
  QueueHandle_t desk_out_{nullptr}, desk_in_{nullptr}, ticker_in_{nullptr};
#endif
  // Network/JSON work stays on a worker; only the ESPHome loop touches output/display.
  struct Update { Snapshot *snapshot; bool authorized; AlarmLease lease; };
  static void task_entry_(void *arg);
  TaskHandle_t sync_worker_{nullptr};
  void sync_task_();
  bool publish_(const Snapshot *snapshot, bool authorized, AlarmLease lease = {});
  bool record_fire_(int64_t stamp);
  time::RealTimeClock *clock_{nullptr};
  output::FloatOutput *buzzer_{nullptr};
  std::string server_url_, api_token_, device_name_, device_id_, scope_;
  QueueHandle_t updates_{nullptr}, applied_{nullptr};
  std::unique_ptr<Snapshot> snapshot_;
  AlarmLease alarm_lease_;
  bool authorized_{false}, ringing_{false}, storage_ready_{false};
  ActiveAlarms active_rings_;
  float volume_limit_{0.25f}, ring_level_{0};
  float output_level_{-1};
  uint32_t ring_started_{0};
  int64_t last_fired_{0};
};
}  // namespace esphome::webclock
