#pragma once

#include "esphome/core/defines.h"
#include "alarm_core.h"
#ifdef USE_WEBCLOCK_MUSE
#include "local_alarm_store.h"
#endif
#ifdef USE_WEBCLOCK_DESK
#include "desk_retention.h"
#include "alarm_session.h"
#include "desk_link.h"
#include "phone_pairing.h"
#include "voice_protocol.h"
#include <atomic>
#include <mutex>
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
  float ring_volume() const { return local_ringing_() ? volume_limit_ : ringing_ ? ring_level_ : 0.0f; }
  bool is_ringing() const { return ringing_ || local_ringing_(); }
#ifdef USE_WEBCLOCK_MUSE
  local::Store local_alarms;
#endif

#ifdef USE_WEBCLOCK_DESK
  AlarmSources alarm_sources(bool daily) const { return {daily, local_ringing_(), ringing_}; }
  void observe_alarm(bool daily);
  void dismiss_alarm();
  bool claim_daily(int minute);
  const DailyHistory &daily_history() const { return daily_history_; }
  FireResult take_alarm_failure() { return alarm_.take_failure(); }
  void snooze_alarm(uint8_t minutes, const DeskAlarm *daily, uint32_t duration);
  void cancel_snoozes();
#ifdef USE_WEBCLOCK_MUSE
  bool has_pending_snooze() const {
    if (alarm_.snooze.daily_delay || !alarm_.snooze.remote.empty()) return true;
    for (const auto &voice : local_alarms.rings.voices) if (voice.delay) return true;
    return false;
  }
  bool remove_slot(unsigned slot, uint32_t rev);
  bool adjust_slot(unsigned slot, uint32_t rev, int minute, bool enabled, bool create);
  uint8_t tone(const std::string &key) const;
  bool set_tone(const std::string &key, uint8_t value);
  uint8_t playback_tone(bool daily, bool timer) const;
  std::string_view audible_schedule() const { return active_rings_.audible_id(); }
#endif
  int64_t next_snooze(int64_t now, uint32_t tick, int64_t after) const {
    auto next = alarm_.snooze.next(now, tick, after);
#ifdef USE_WEBCLOCK_MUSE
    const auto local = local_alarms.rings.next_snooze(now, tick, after);
    if (local && (!next || local < next)) next = local;
#endif
    return next;
  }
  bool resume_daily(const DeskAlarm &daily, int minute, uint32_t &duration);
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
  bool desk_storage_ready() const {
    return desk_loaded_ && desk_storage_ready_ && (server_url_.empty() || storage_ready_);
  }
  void clear_desk_save_error() { desk_save_error_ = false; }
  bool take_desk_rule_change() {
    const bool changed = desk_rule_changed_;
    desk_rule_changed_ = false;
    return changed;
  }
  const std::string &ticker() const { return ticker_.all; }
  const std::string &ticker(bool reminders, bool calendar) const { return ticker_.line(reminders, calendar); }
  const DeskTicker &desk_content() const { return ticker_; }
  void show_agenda(bool reminders, bool calendar) {
    const auto view = DeskAgenda::filter(reminders, calendar);
    if (!agenda_.select(view)) return;
    if (view && voice_paired() && private_sync_allowed()) request_sync(DeskRequest::Display);
    else ticker_dirty_ = true;
  }
  bool agenda_pending(uint32_t view) const {
    return sync_worker_ && storage_ready_ && voice_paired() && private_sync_allowed() && agenda_.pending(view);
  }
  uint32_t reminder_revision() const { return reminder_revision_; }
  uint32_t calendar_revision() const { return calendar_revision_; }
  void enable_rlcd_display() { rlcd_display_ = true; }
  void set_desk_time_handler(void (*handler)(int64_t, uint32_t)) { desk_time_handler_ = handler; }
  bool has_desk_time_source() const { return !server_url_.empty() && (!display_token_.empty() || !control_token_.empty()); }
  void request_sync(uint8_t jobs = DeskRequest::All) {
    requested_jobs_.fetch_or(jobs);
    if (sync_worker_) xTaskNotifyGive(sync_worker_);
  }
  void set_desk_interval(uint32_t seconds) {
    if (link_.set_interval(seconds)) request_sync(DeskRequest::Display);
  }
  const DeskLink &link() const { return link_; }
  void enable_phone_alarm_sync() { phone_alarm_sync_ = true; }
  std::string_view voice_server_url() const { return server_url_; }
  bool private_sync_allowed() const { return desk_access_.load() == DeskAccess::Active && !retention_notice_.load(); }
  bool daily_sync_allowed() const { return control_token_.empty() ? private_sync_allowed() : !control_paused_.load(); }
  bool retention_paused() const { return desk_access_.load() == DeskAccess::Paused; }
  bool uses_standalone_daily() const {
    return desk_journal_.alarm.binding &&
        (desk_journal_.alarm.binding != binding_ || !daily_sync_allowed() || daily_waiting_);
  }
  bool daily_alarm_allowed(const DeskAlarm &alarm, int minute) const {
    return !alarm.binding || (alarm.binding == binding_ && daily_sync_allowed() && !daily_waiting_ &&
        past_resume(minute, daily_resume_minute_, !rlcd_display_ || retention_paused()));
  }
  bool voice_paired() const { return !display_token_.empty() && server_url_.starts_with("https://"); }
  void request_voice_info() {
    if (!sync_worker_ || !voice_paired() || !private_sync_allowed()) return;
    ++voice_info_requested_;
    request_sync(0);
  }
  bool voice_info_pending() const { return voice_info_requested_.load() != voice_info_finished_.load(); }
  using VoiceInfo = std::array<std::string, 7>;
  VoiceInfo voice_info() const {
    return voice_info_pending() || !private_sync_allowed() || !voice_paired() ? VoiceInfo{} : voice_info_;
  }
  uint32_t server_ring_start() const {
#ifdef USE_WEBCLOCK_MUSE
    if (local_ringing_() && !ringing_) return local_alarms.rings.started;
#endif
    return ring_started_;
  }
  std::string training_ticket(int &status, const std::string &current, bool recording) const;
  int upload_training(const char *ticket, std::string_view body, const std::atomic<bool> &allowed,
                      const char *part, std::string &next) const;
  VoiceReply upload_voice(std::string_view wav, const char *sounds, const char *language,
                          const std::atomic<bool> &allowed) const;
  enum class PhraseOffer { None, Wake, Stop };
  PhraseOffer take_phrase_offer() { return phrase_offer_.exchange(PhraseOffer::None); }
  VoiceReply poll_voice();
  size_t fetch_phrase(bool stop, std::string_view training, void *destination, size_t capacity,
                      std::string &receipt, PhraseLabel &label, std::string *next = nullptr) const;
  void phrase_saved(bool stop, const std::string &receipt) {
    std::lock_guard guard(phrase_lock_);
    phrase_receipts_[stop] = receipt;
  }
  VoiceFeedback fetch_voice_feedback(std::string_view id) const;
  void report_voice_result(const VoiceCommand &command, const VoiceResult &result) const;
  bool has_phone_alarms() const {
    return phone_alarm_sync_ && !display_token_.empty() && server_url_.starts_with("https://");
  }
  bool phone_alarms_ready() const { return has_phone_alarms() && remote_alarms_ready_; }
  AlarmOccurrence next_remote_alarm(int64_t now, bool audible_only = true) const {
    if (alarms_muted_ || !remote_alarms_ready_ || !snapshot_) return {};
    auto next = rlcd_display_ ? next_alarm_occurrence(*snapshot_, now, audible_only,
        std::numeric_limits<int32_t>::max(), &remote_history_, alarm_pref_scope_)
        : next_alarm_occurrence(*snapshot_, std::max(now, last_fired_ + 1), audible_only);
    return retention_paused() && !retained_window_.covers(next.stamp) ? AlarmOccurrence{} : next;
  }
  bool alarms_muted() const { return alarms_muted_; }
  bool set_alarms_muted(bool muted);
  const std::vector<Schedule> &remote_alarms() const;
  std::string_view ringing_alarm_name() const {
#ifdef USE_WEBCLOCK_MUSE
    if (local_ringing_()) return local_alarms.book().slots[local_alarms.rings.first].value.name;
#endif
    return remote_alarms_ready_ ? active_rings_.name(remote_alarms()) : std::string_view{};
  }
  bool remote_alarms_ready() const { return remote_alarms_ready_; }
  bool toggle_remote_alarm(const std::string &id);
  bool server_ring_late() const { return ringing_ && server_ring_late_; }
#endif
 protected:
  bool local_ringing_() const {
#ifdef USE_WEBCLOCK_MUSE
    return local_alarms.rings.first >= 0;
#else
    return false;
#endif
  }
  void stop_remote_();
#ifdef USE_WEBCLOCK_MUSE
  bool finish_slot_change_(bool saved);
  void sync_local_alarms_();
#endif
#ifdef USE_WEBCLOCK_DESK
  AlarmCoordinator alarm_;
  RemoteHistory remote_history_;
  int64_t checked_remote_minute_{-1};
  DailyHistory daily_history_;
  void send_observation_();
  void record_observation_(const char *event, uint8_t minutes = 0, AlarmSession *deferred = nullptr);
  std::mutex observation_lock_;
  AlarmObservation observation_;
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
    bool retained{false};
    DeskTicker *fallback{nullptr};
  };
  void sync_desk_daily_();
  bool sync_desk_(uint32_t agenda);
  void refresh_retention_(bool &reported, bool &named, std::string &pending);
  void apply_retention_(const DeskRetention &policy, bool notify_clock, uint32_t received_at);
  void queue_ticker_(std::unique_ptr<DeskTicker> content, uint32_t deadline, int64_t server_time,
                     uint32_t received_at, bool retained = false, std::unique_ptr<DeskTicker> fallback = {});
  void receive_ticker_(ESPTime &now);
  void report_retention_();
  void observe_voice_error_(int status, const JsonDocument &doc) const;
  bool check_access_error_(int status, const JsonDocument &doc);
  bool forget_display_credential_();
  std::atomic<DeskAccess> desk_access_{DeskAccess::Active};
  mutable std::atomic<bool> retention_notice_{false};
  std::atomic<bool> control_paused_{false};
  DeskRetention retention_policy_;
  std::string retention_scope_, acknowledged_retention_;
  JsonDocument retained_cache_, last_alarm_data_;
  DeskTicker last_private_display_;
  std::unique_ptr<DeskTicker> broadcast_fallback_;
  std::string retained_daily_id_;
  DeskAck retained_daily_;
  bool have_private_display_{false}, have_private_display_prefs_{false}, retention_supported_{false}, ticker_dirty_{false}, ticker_retained_{false};
  bool retained_applied_{false}, storage_retry_{false};
  bool daily_waiting_{false}, alarm_waiting_snapshot_{false};
  int daily_resume_minute_{0};
  int64_t alarm_resume_minute_{0}, retained_wall_high_{0};
  RetainedAlarmWindow retained_window_;
  std::atomic<uint32_t> retained_server_time_{0};
  uint32_t retained_tick_{0};
  int64_t ticker_checked_ms_{0}, ticker_expiry_ms_{0};
  bool clear_bound_daily_();
  bool save_standalone_daily_(DailySetting setting);
  DailySetting standalone_daily_{420, 0};
  DeskLink link_;
  bool access_refused_{false};
  bool sync_phone_alarms_(bool &reported);
  AlarmFetch fetch_phone_alarms_(bool &reported);
  bool report_phone_status_(std::string &pending_sync, bool synced, bool &named);
  bool persist_desk_(const DeskJournal &journal, const char *key = "desk_alarm_v1");
  void restore_desk_(DeskAlarm &state, int legacy_value);
  std::atomic<bool> daily_sync_{false};
  AgendaSync agenda_;
  std::atomic<uint8_t> requested_jobs_{0};
  mutable std::mutex phrase_lock_;
  std::string phrase_receipts_[2];
  std::atomic<PhraseOffer> phrase_offer_{PhraseOffer::None};
  std::atomic<uint32_t> voice_info_requested_{0}, voice_info_finished_{0};
  VoiceInfo voice_info_;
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
  uint32_t reminder_revision_{0}, calendar_revision_{0};
  void (*desk_time_handler_)(int64_t, uint32_t) = nullptr;
  QueueHandle_t desk_out_{nullptr}, desk_in_{nullptr}, ticker_in_{nullptr};
#endif
  // Network/JSON work stays on a worker; only the ESPHome loop touches output/display.
  struct Update {
    Snapshot *snapshot;
    bool authorized;
    AlarmLease lease;
#ifdef USE_WEBCLOCK_DESK
    RetainedAlarmWindow retained{};
    bool reset_current_minute{false}, wipe_daily{false};
#endif
  };
  static void task_entry_(void *arg);
  TaskHandle_t sync_worker_{nullptr};
  void sync_task_();
  bool publish_(const Snapshot *snapshot, bool authorized, AlarmLease lease = {}
#ifdef USE_WEBCLOCK_DESK
                , RetainedAlarmWindow retained = {}, bool reset_current_minute = false, bool wipe_daily = false
#endif
  );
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
