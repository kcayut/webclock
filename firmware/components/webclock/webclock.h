#pragma once

#include "esphome/core/defines.h"
#include "alarm_core.h"
#ifdef USE_WEBCLOCK_DESK
#include "desk_sync.h"
#endif
#include "esphome/core/component.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/output/float_output.h"
#include "esphome/components/display/display.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <memory>
#include <string>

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
  void set_usb_desk_profile(const std::string &url, const std::string &control, const std::string &display) {
    server_url_ = url;
    api_token_.clear();
    set_desk_tokens(control, display);
    usb_desk_only_ = true;
  }
  bool desk_tick(DeskAlarm &state, int legacy_value, int &last_minute, DeskRingOverride &ring_override);
  bool save_desk_alarm(DeskAlarm &state, int value, int skip, DeskEdit kind);
  bool desk_save_error() const { return desk_save_error_; }
  void clear_desk_save_error() { desk_save_error_ = false; }
  const std::string &ticker() const { return ticker_.all; }
  const std::string &ticker(bool reminders, bool calendar) const { return ticker_.line(reminders, calendar); }
  const DeskTicker &desk_content() const { return ticker_; }
  void enable_calendar_week() { calendar_week_ = true; }
  void enable_phone_alarm_sync() { phone_alarm_sync_ = true; }
  bool has_phone_alarms() const {
    return phone_alarm_sync_ && !display_token_.empty() && server_url_.starts_with("https://");
  }
  bool phone_alarms_ready() const { return phone_alarms_ready_; }
  int64_t next_phone_alarm(int64_t now) const {
    return phone_alarms_ready_ && snapshot_ ? next_alarm(*snapshot_, now) : 0;
  }
#endif
 protected:
#ifdef USE_WEBCLOCK_DESK
  bool usb_desk_only_{false};
  struct TickerUpdate { DeskTicker *content; uint32_t deadline; };
  void sync_desk_();
  bool sync_phone_alarms_(bool &reported);
  void report_phone_status_(std::string &pending_sync, bool synced, bool &named);
  bool persist_desk_(const DeskJournal &journal, const char *key = "desk_alarm_v1");
  void restore_desk_(DeskAlarm &state, int legacy_value);
  DeskJournal desk_journal_;
  bool desk_loaded_{false}, desk_storage_ready_{false}, desk_save_error_{false};
  std::string control_token_, display_token_, mirror_id_;
  DeskTicker ticker_;
  uint64_t binding_{0};
  uint32_t mirror_generation_{0}, ticker_deadline_{0};
  bool phone_alarm_sync_{false}, phone_alarms_ready_{false}, alarm_page_dirty_{false}, calendar_week_{false};
  QueueHandle_t desk_out_{nullptr}, desk_in_{nullptr}, ticker_in_{nullptr};
#endif
  // Network/JSON work stays on a worker; only the ESPHome loop touches output/display.
  struct Update { Snapshot *snapshot; bool authorized; AlarmLease lease; };
  static void task_entry_(void *arg);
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
