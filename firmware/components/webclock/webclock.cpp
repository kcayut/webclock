#include "webclock.h"
#include "alarm_history_store.h"
#ifdef USE_WEBCLOCK_DESK
#include "ble_settings.h"
#endif
#include "sync_codec.h"
#include "esphome/components/json/json_util.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_random.h>
#include <esp_wifi.h>
#include <esp_timer.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <algorithm>
#include <cinttypes>
#include <cstring>
#include <optional>
#include <set>

namespace esphome::webclock {
static const char *const TAG = "webclock";
static constexpr size_t MAX_RESPONSE = 192 * 1024;
static constexpr size_t MAX_CACHE = 224 * 1024;

namespace {
struct FreeBuffer { void operator()(uint8_t *p) const { free(p); } };
using Buffer = std::unique_ptr<uint8_t, FreeBuffer>;
Buffer buffer(size_t size) {
  return Buffer(static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
}
struct Response {
  explicit Response(size_t capacity) : body(buffer(capacity)), capacity(capacity) {}
  Buffer body;
  size_t capacity;
  size_t length{0};
  int status{0};
  bool overflow{false};
  std::string etag, content_type, next_ticket, phrase;
};
struct VoiceHeaders {
  const char *actions;
  const char *id{nullptr};
  const char *sounds{nullptr};
  const char *language{nullptr};
  const char *training{nullptr};
  bool neural{false};
};
esp_err_t receive(esp_http_client_event_t *event) {
  auto &r = *static_cast<Response *>(event->user_data);
  if (event->event_id == HTTP_EVENT_ON_HEADER) {
    if (strcasecmp(event->header_key, "X-WebClock-Next-Ticket") == 0) r.next_ticket = event->header_value;
    if (strcasecmp(event->header_key, "X-WebClock-Phrase") == 0 && std::strlen(event->header_value) <= 1200)
      r.phrase = event->header_value;
    if (strcasecmp(event->header_key, "ETag") == 0) r.etag = event->header_value;
    if (strcasecmp(event->header_key, "Content-Type") == 0) r.content_type = event->header_value;
  }
  if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
    const size_t length = static_cast<size_t>(event->data_len);
    if (length > r.capacity - r.length) { r.overflow = true; return ESP_FAIL; }
    std::memcpy(r.body.get() + r.length, event->data, length);
    r.length += length;
  }
  return ESP_OK;
}
esp_err_t send_recording(esp_http_client_handle_t client, std::string_view wav,
                         const std::atomic<bool> &allowed, const Response &response) {
  if (!allowed || esp_http_client_open(client, wav.size()) != ESP_OK) return ESP_FAIL;
  // Recheck after the TLS handshake and between writes so switching to local cannot resume this recording.
  while (!wav.empty()) {
    const int count = std::min<size_t>(wav.size(), 4096);
    if (!allowed || esp_http_client_write(client, wav.data(), count) != count) return ESP_FAIL;
    wav.remove_prefix(count);
  }
  const auto length = esp_http_client_fetch_headers(client);
  if (length < 0 || size_t(length) > response.capacity) return ESP_FAIL;
  if (esp_http_client_get_status_code(client) == 204) return ESP_OK;
  // receive() collects both headers and body, including data delivered while fetching headers.
  char chunk[512];
  while (!response.overflow && !esp_http_client_is_complete_data_received(client))
    if (esp_http_client_read(client, chunk, sizeof(chunk)) <= 0) break;
  return ESP_OK;
}
Response request(const std::string &url, const std::string &token, std::string_view ca,
                 std::string_view body = "", const std::string &etag = "",
                 esp_http_client_method_t method = HTTP_METHOD_POST, bool event_kinds = false,
                 bool native_pairing = false, const char *content_type = "application/json", int timeout_ms = 5000,
                 const VoiceHeaders *voice = nullptr, size_t capacity = MAX_RESPONSE,
                 const std::atomic<bool> *upload_allowed = nullptr, const char *alarm_origins = nullptr) {
  Response response(capacity);
  if (!response.body) return response;
  esp_http_client_config_t config{};
  config.url = url.c_str();
  config.timeout_ms = timeout_ms;
  config.event_handler = receive;
  config.user_data = &response;
  config.disable_auto_redirect = true;  // Never forward the token to a redirect target.
  if (ca.empty()) {
    config.crt_bundle_attach = esp_crt_bundle_attach;
  } else {
    if (!url.starts_with("https://")) return response;
    config.cert_der = ca.data();
    config.cert_len = ca.size();
  }
  auto client = esp_http_client_init(&config);
  if (!client) return response;
  const std::string authorization = "Bearer " + token;
  if (!token.empty()) esp_http_client_set_header(client, "Authorization", authorization.c_str());
  esp_http_client_set_header(client, "Accept", std::string_view(content_type) == "application/octet-stream" ?
      content_type : "application/json");
  if (event_kinds) {
    esp_http_client_set_header(client, "X-WebClock-Event-Kinds", "1");
    if (!token.empty()) esp_http_client_set_header(client, "X-WebClock-Retention", "1");
  }
  if (alarm_origins) esp_http_client_set_header(client, "X-WebClock-Alarm-Origins", alarm_origins);
  if (native_pairing) esp_http_client_set_header(client, "X-WebClock-Client", "native-v1");
  if (!etag.empty()) esp_http_client_set_header(client, "If-None-Match", etag.c_str());
  if (voice) {
    if (voice->training) esp_http_client_set_header(client, "X-WebClock-Training", voice->training);
    if (voice->neural) esp_http_client_set_header(client, "X-WebClock-Phrase-Format", "2");
    if (voice->actions) esp_http_client_set_header(client, "X-WebClock-Actions", voice->actions);
    if (voice->id) esp_http_client_set_header(client, "X-WebClock-Voice-Id", voice->id);
    if (voice->sounds && *voice->sounds) esp_http_client_set_header(client, "X-WebClock-Sound", voice->sounds);
    if (voice->language) esp_http_client_set_header(client, "X-WebClock-Voice-Language", voice->language);
  }
  if (!body.empty()) {
    esp_http_client_set_method(client, method);
    esp_http_client_set_header(client, "Content-Type", content_type);
    if (!upload_allowed) esp_http_client_set_post_field(client, body.data(), body.size());
  }
  const auto error = upload_allowed ? send_recording(client, body, *upload_allowed, response) :
                                      esp_http_client_perform(client);
  const int status = esp_http_client_get_status_code(client);
  if (error == ESP_OK && !response.overflow &&
      (status == 204 || status == 304 || esp_http_client_is_complete_data_received(client))) response.status = status;
  esp_http_client_cleanup(client);
  return response;
}
JsonDocument parse(const Response &r) {
  if (r.content_type.find("application/json") == std::string::npos) return JsonDocument();
  return json::parse_json(r.body.get(), r.length);
}
JsonDocument empty_json() {
  return json::parse_json(reinterpret_cast<const uint8_t *>("{}"), 2);
}
bool open_store(nvs_handle_t &handle) { return nvs_open_from_partition("webclock", "clock", NVS_READWRITE, &handle) == ESP_OK; }
bool revoked(bool &value, bool write = false) {
  nvs_handle_t handle;
  if (!open_store(handle)) return false;
  uint8_t flag = value;
  auto error = write ? nvs_set_u8(handle, "revoked", flag) : nvs_get_u8(handle, "revoked", &flag);
  if (!write && error == ESP_ERR_NVS_NOT_FOUND) { flag = 0; error = ESP_OK; }
  if (write && error == ESP_OK) error = nvs_commit(handle);
  nvs_close(handle);
  value = flag;
  return error == ESP_OK;
}
JsonDocument load_bundle(const char *key = "snapshot") {
  nvs_handle_t handle;
  if (!open_store(handle)) return empty_json();
  size_t size = 0;
  auto error = nvs_get_blob(handle, key, nullptr, &size);
  Buffer data;
  if (error == ESP_OK && size > 0 && size <= MAX_CACHE) {
    data = buffer(size);
    if (data) error = nvs_get_blob(handle, key, data.get(), &size);
  }
  nvs_close(handle);
  return error == ESP_OK && data ? json::parse_json(data.get(), size) : empty_json();
}
bool save_bundle(const JsonDocument &bundle, const char *key = "snapshot") {
  const size_t size = measureJson(bundle);
  if (size == 0 || size > MAX_CACHE || bundle.overflowed()) return false;
  auto data = buffer(size + 1);
  if (!data || serializeJson(bundle, data.get(), size + 1) != size) return false;
  nvs_handle_t handle;
  if (!open_store(handle)) return false;
  auto error = nvs_set_blob(handle, key, data.get(), size);
  if (error == ESP_OK) error = nvs_commit(handle);
  nvs_close(handle);
  return error == ESP_OK;
}
std::string fingerprint(const std::string &url, const std::string &token) {
  const std::string value = url + "\n" + token;
  unsigned char digest[32];
  mbedtls_sha256(reinterpret_cast<const unsigned char *>(value.data()), value.size(), digest, 0);
  static constexpr char HEX[] = "0123456789abcdef";
  std::string result;
  for (uint8_t byte : digest) { result += HEX[byte >> 4]; result += HEX[byte & 15]; }
  return result;
}
#ifdef USE_WEBCLOCK_DESK
constexpr char RETENTION_KEY[] = "desk_retention";

bool erase_retention() {
  nvs_handle_t handle;
  if (!open_store(handle)) return false;
  const auto error = nvs_erase_key(handle, RETENTION_KEY);
  const bool ok = error == ESP_ERR_NVS_NOT_FOUND || (error == ESP_OK && nvs_commit(handle) == ESP_OK);
  nvs_close(handle);
  return ok;
}

esp_err_t open_alarm_mutes(nvs_handle_t &handle, nvs_open_mode_t mode) {
  return nvs_open_from_partition("webclock", "rlcd_mutes", mode, &handle);
}
bool read_alarm_mute(nvs_handle_t handle, const char *key) {
  uint8_t muted{0};
  const auto error = nvs_get_u8(handle, key, &muted);
  return error != ESP_ERR_NVS_NOT_FOUND && (error != ESP_OK || muted);
}
#endif
}  // namespace

void WebClock::setup() {
#ifdef USE_WEBCLOCK_DESK
  desk_storage_ready_ = nvs_flash_init_partition("webclock") == ESP_OK;
  if (rlcd_display_) {
    nvs_handle_t handle;
    const auto error = open_alarm_mutes(handle, NVS_READONLY);
    if (error == ESP_OK) {
      alarms_muted_ = read_alarm_mute(handle, "all");
      nvs_close(handle);
    } else {
      alarms_muted_ = error != ESP_ERR_NVS_NOT_FOUND;
    }
    // Standalone clocks also need their daily history after a reboot.
    if (desk_storage_ready_ && open_store(handle)) {
      if (!load_history(handle, "daily_fires", daily_history_))
        ESP_LOGE(TAG, "Daily alarm history unavailable");
      nvs_close(handle);
    }
    alarm_pref_scope_ = fingerprint(server_url_, display_token_.empty() ? api_token_ : display_token_);
#ifdef USE_WEBCLOCK_MUSE
    local_alarms.setup(desk_storage_ready_, voice_paired() ? alarm_pref_scope_ : "");
#endif
  }
#endif
  if (server_url_.empty()) return;
  device_id_ = "wc-" + get_mac_address();
  scope_ = fingerprint(server_url_, api_token_);
#ifdef USE_WEBCLOCK_DESK
  storage_ready_ = desk_storage_ready_;
#else
  storage_ready_ = nvs_flash_init_partition("webclock") == ESP_OK;
#endif
  if (!storage_ready_) ESP_LOGE(TAG, "Cache partition unavailable; alarms disabled until storage is repaired");
  nvs_handle_t handle;
  if (storage_ready_ && open_store(handle)) {
    const auto error = nvs_get_i64(handle, "last_fired", &last_fired_);
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) {
      storage_ready_ = false;
      ESP_LOGE(TAG, "Cannot read alarm deduplication marker; alarms disabled");
    }
#ifdef USE_WEBCLOCK_DESK
    if (rlcd_display_) {
      if (!load_history(handle, "fires_v2", remote_history_, last_fired_))
        ESP_LOGE(TAG, "Assigned alarm history unavailable, using last minute only");
    }
#endif
    nvs_close(handle);
  }
#ifdef USE_WEBCLOCK_DESK
  if (!display_token_.empty()) {
    retention_scope_ = fingerprint(server_url_, display_token_);
    desk_access_ = DeskAccess::Checking;
  }
  daily_sync_ = !control_token_.empty();
  control_paused_ = daily_waiting_ = !control_token_.empty();
  const auto daily_key = daily_sync_ ? fingerprint(control_server_(), control_token_) : fingerprint("daily", display_token_);
  binding_ = (daily_sync_ || has_phone_alarms()) ? strtoull(daily_key.substr(0, 16).c_str(), nullptr, 16) : 0;
  desk_out_ = xQueueCreate(1, sizeof(DeskJournal));
  desk_in_ = xQueueCreate(1, sizeof(DeskSyncAck));
  ticker_in_ = xQueueCreate(1, sizeof(TickerUpdate));
#endif
  updates_ = xQueueCreate(1, sizeof(Update));
  applied_ = xQueueCreate(1, sizeof(bool));
  if (!updates_ || !applied_ || xTaskCreate(task_entry_, "webclock_sync", 16384, this, 1, &sync_worker_) != pdPASS) {
    ESP_LOGE(TAG, "Cannot start sync worker");
    return;
  }
}
void WebClock::dump_config() {
  ESP_LOGCONFIG(TAG, "WebClock 0.1.0 / schema 2 / maximum 64 records");
  ESP_LOGCONFIG(TAG, "Device ID: %s", device_id_.c_str());
}
void WebClock::task_entry_(void *arg) { static_cast<WebClock *>(arg)->sync_task_(); vTaskDelete(nullptr); }
bool WebClock::publish_(const Snapshot *snapshot, bool authorized, AlarmLease lease
#ifdef USE_WEBCLOCK_DESK
                        , RetainedAlarmWindow retained, bool reset_current_minute, bool wipe_daily
#endif
) {
  Update update{snapshot ? new Snapshot(*snapshot) : nullptr, authorized, lease};
#ifdef USE_WEBCLOCK_DESK
  update.retained = retained;
  update.reset_current_minute = reset_current_minute;
  update.wipe_daily = wipe_daily;
  if (update.snapshot && !lease.duration && !retained.valid() && !mirror_id_.empty()) {
    auto &rows = update.snapshot->schedules;
    rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Schedule &row) {
      return row.id == mirror_id_;
    }), rows.end());
  }
#endif
  xQueueSend(updates_, &update, portMAX_DELAY);
  bool applied;
  xQueueReceive(applied_, &applied, portMAX_DELAY);  // ACK only after the main loop activates it.
  return applied;
}
#ifdef USE_WEBCLOCK_DESK
bool WebClock::claim_daily(int minute) {
  if (!rlcd_display_) return true;
  // Daily is one physical slot. The existing restored last_minute remains
  // a first-line guard, including for clocks upgraded from older builds.
  const auto stamp = int64_t(minute) * 60;
  if (daily_history_.seen(stamp, stamp)) return false;
  daily_history_.add(stamp, stamp);
  nvs_handle_t handle;
  bool saved = false;
  if (desk_storage_ready_ && open_store(handle)) {
    saved = save_history(handle, "daily_fires", daily_history_);
    nvs_close(handle);
  }
  if (!saved) {
    alarm_.outcome(FireResult::Volatile);
    ESP_LOGE(TAG, "Cannot persist daily alarm occurrence");
  }
  return true;
}
#endif

bool WebClock::record_fire_(int64_t stamp) {
  nvs_handle_t handle;
  if (!storage_ready_ || !open_store(handle)) return false;
#ifdef USE_WEBCLOCK_DESK
  if (rlcd_display_) {
    const bool saved = save_history(handle, "fires_v2", remote_history_, "last_fired");
    nvs_close(handle);
    return saved;
  }
#endif
  auto error = nvs_set_i64(handle, "last_fired", stamp);
  if (error == ESP_OK) error = nvs_commit(handle);
  nvs_close(handle);
  return error == ESP_OK;
}
void WebClock::stop() {
#ifdef USE_WEBCLOCK_MUSE
  local_alarms.rings.stop();
#endif
  stop_remote_();
}
void WebClock::stop_remote_() { active_rings_.clear(); ringing_ = false; if (buzzer_) buzzer_->set_level(0); output_level_ = 0; }
void WebClock::loop() {
  Update update;
  const bool updated = updates_ && xQueueReceive(updates_, &update, 0) == pdTRUE;
  const uint32_t tick = millis();
  auto now = clock_->utcnow();
  bool applied = true;
#ifdef USE_WEBCLOCK_DESK
  const auto previous_ring_count = active_rings_.size();
  // Apply any server clock correction before checking all alarm sources.
  receive_ticker_(now);
#ifdef USE_WEBCLOCK_MUSE
  if (rlcd_display_) {
    bool sync = false;
    const auto first = local_alarms.rings.first;
    if (local_alarms.poll(tick, private_sync_allowed(), desk_access_.load() == DeskAccess::Revoked, sync))
      alarm_page_dirty_ = true;
    if (sync && voice_paired() && private_sync_allowed()) request_sync(DeskRequest::Local);
    const auto change = local_alarms.rings.tick(local_alarms.book(), now.is_valid() ? now.timestamp : -1, tick,
        local_alarms.duration, alarms_muted_, [this](int64_t) { return local_alarms.record(); });
    alarm_.cancelled |= change.cancelled;
    alarm_.outcome(change.result);
    if (change.resumed) alarm_.resume_local(change.resumed);
    if (first != local_alarms.rings.first) alarm_page_dirty_ = true;
  }
#endif
#endif
  if (updated) {
#ifdef USE_WEBCLOCK_DESK
    if ((rlcd_display_ || has_phone_alarms()) && (!snapshot_ || !update.snapshot ||
        snapshot_->schedule_revision != update.snapshot->schedule_revision ||
        snapshot_->holiday_revision != update.snapshot->holiday_revision)) alarm_page_dirty_ = true;
    if (rlcd_display_ && snapshot_ && (!update.snapshot || snapshot_->event_scope != update.snapshot->event_scope)) {
      alarm_.clear_scope();
      std::lock_guard guard(observation_lock_);
      observation_ = {};
    }
#endif
    snapshot_.reset(update.snapshot);
    authorized_ = update.authorized;
    alarm_lease_ = update.lease;
#ifdef USE_WEBCLOCK_DESK
    retained_window_ = update.retained;
    if (alarm_waiting_snapshot_ && update.snapshot && update.authorized && !update.retained.valid()) {
      alarm_waiting_snapshot_ = false;
      alarm_resume_minute_ = -1;
    }
    if (update.reset_current_minute || update.wipe_daily) {
      alarm_resume_minute_ = -1;
      alarm_waiting_snapshot_ = desk_access_.load() == DeskAccess::Active;
      if (control_token_.empty()) {
        daily_waiting_ = alarm_waiting_snapshot_;
        if (desk_in_) xQueueReset(desk_in_);
      }
      if (!update.retained.valid()) stop_remote_();
      alarm_page_dirty_ = true;
    }
    if (update.wipe_daily) applied = clear_bound_daily_();
    if (rlcd_display_ && snapshot_) restore_remote_alarm_mutes_();
#endif
  }
  const bool leased = alarm_lease_.duration != 0;
  if (leased && !alarm_lease_.active(tick)) {
    authorized_ = false;
#ifdef USE_WEBCLOCK_DESK
    // The last assigned rows remain editable while the RLCD waits for a new lease.
    if (!rlcd_display_) snapshot_.reset();
#else
    snapshot_.reset();
#endif
    alarm_lease_ = {};
  }
  bool ready = authorized_ && now.is_valid() && (!leased || alarm_lease_.clock_ready(tick, now.timestamp));
  bool paused_alarm = false;
#ifdef USE_WEBCLOCK_DESK
  if (now.is_valid() && alarm_resume_minute_ == -1) alarm_resume_minute_ = now.timestamp / 60;
  const auto access = desk_access_.load();
  paused_alarm = access == DeskAccess::Paused;
  if (paused_alarm) {
    const auto server_floor = retained_server_time_.load();
    if (now.is_valid()) {
      if (retained_wall_high_ && now.timestamp > retained_wall_high_ + uint32_t(tick - retained_tick_) / 1000 + 2)
        alarm_resume_minute_ = now.timestamp / 60;
      if (now.timestamp > retained_wall_high_) {
        retained_wall_high_ = now.timestamp;
        retained_tick_ = tick;
      }
    }
    ready = ready && now.timestamp >= retained_wall_high_ && now.timestamp >= server_floor &&
            retained_window_.active(now.timestamp) && int64_t(server_floor) * 1000 < retained_window_.end_ms;
  } else if (!private_sync_allowed() || retained_window_.valid()) ready = false;
#endif
#ifdef USE_WEBCLOCK_DESK
  if (ready != remote_alarms_ready_) {
    remote_alarms_ready_ = ready;
    alarm_page_dirty_ = true;
  }
#endif
  if (ringing_ && (updated || !ready)) {
    active_rings_.reconcile(ready ? snapshot_.get() : nullptr, leased || paused_alarm);
  }
#ifdef USE_WEBCLOCK_DESK
  if (rlcd_display_) {
    if (ringing_ && !active_rings_.ringing()) alarm_.cancelled = true;
    if (!ready) alarm_.snooze.unavailable(tick, private_sync_allowed() && snapshot_ && !retained_window_.valid());
    if (updated && snapshot_) alarm_.snooze.reconcile(snapshot_.get(), leased || paused_alarm);
    if (ready && !alarms_muted_ && alarm_.snooze.resume(active_rings_, alarm_.session, tick)) {
      ring_started_ = tick;
      server_ring_late_ = false;
    }
  }
#endif
  if (updated) {
#ifdef USE_WEBCLOCK_DESK
    if (!update.wipe_daily && !update.retained.valid() && !update.reset_current_minute) applied = ready;
#else
    applied = ready;
#endif
    xQueueSend(applied_, &applied, 0);
  }
  bool can_ring = ready;
#ifdef USE_WEBCLOCK_DESK
  can_ring = can_ring && !alarms_muted_ &&
             (!(leased || paused_alarm) ||
              past_resume(now.timestamp / 60, alarm_resume_minute_, !rlcd_display_ || paused_alarm));
  if (updated || !can_ring) checked_remote_minute_ = -1;
#endif
  if (can_ring && snapshot_) {
    const int64_t stamp_now = leased ? (alarm_lease_.server_ms + uint32_t(tick - alarm_lease_.received)) / 1000
                                     : now.timestamp;
    int alarm_window = DEFAULT_ALARM_WINDOW;
#ifdef USE_WEBCLOCK_DESK
    if (rlcd_display_ && !paused_alarm) alarm_window = 60;
#endif
    const int64_t stamp = stamp_now / 60 * 60;
    FireResult result = FireResult::None;
#ifdef USE_WEBCLOCK_DESK
    if (rlcd_display_) {
      // Do not rescan history at every 16 ms tick. A snapshot or local
      // mute edit can introduce a different due ID within the same minute.
      if (stamp != checked_remote_minute_) {
        checked_remote_minute_ = stamp;
        result = active_rings_.start_due(*snapshot_, stamp_now, alarm_window, tick, leased || paused_alarm,
            remote_history_, alarm_pref_scope_, [this](int64_t minute) { return record_fire_(minute); });
        alarm_.outcome(result);
      }
    } else
#endif
    {
      const auto ring = due(*snapshot_, stamp_now, last_fired_, alarm_window);
      if (ring.due && (!(leased || paused_alarm) || ring.volume)) {
        result = record_fire_(stamp) ? FireResult::Saved : FireResult::Skipped;
        last_fired_ = stamp;
        if (result == FireResult::Saved) active_rings_.start(*snapshot_, stamp, tick, leased || paused_alarm);
      }
    }
    if (result == FireResult::Saved) {
      ring_started_ = tick;
#ifdef USE_WEBCLOCK_DESK
      server_ring_late_ = stamp_now - stamp >= 55;
#endif
      ESP_LOGI(TAG, "Alarm started");
    } else if (result == FireResult::Skipped) {
      ESP_LOGE(TAG, "Cannot persist alarm deduplication marker; occurrence not played");
    }
  }
  ring_level_ = volume_limit_ * active_rings_.expire(tick) / 100.0f;
#ifdef USE_WEBCLOCK_DESK
  // Overlapping alarms can change the displayed name without stopping the sound.
  if (rlcd_display_ && previous_ring_count != active_rings_.size()) alarm_page_dirty_ = true;
#endif
  ringing_ = active_rings_.ringing();
  const float level = ringing_ && (tick - ring_started_) % 1000 < 350 ? ring_level_ : 0;
  if (level != output_level_) { buzzer_->set_level(level); output_level_ = level; }
}

#ifdef USE_WEBCLOCK_DESK
namespace {
std::string_view voice_string(JsonVariantConst value) {
  const auto text = value.as<JsonString>();
  return text.isNull() ? std::string_view{} : std::string_view{text.c_str(), text.size()};
}

bool valid_voice_id(std::string_view id) {
  return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

VoiceText decode_voice_text(JsonVariantConst value) {
  const auto text = voice_string(value);
  VoiceText decoded{};
  if (text.size() < decoded.size() &&
      std::none_of(text.begin(), text.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }))
    std::copy(text.begin(), text.end(), decoded.begin());
  return decoded;
}

VoicePcm decode_voice_pcm(JsonString encoded) {
  constexpr size_t max_encoded = (voice_pcm_max_bytes + 2) / 3 * 4;
  if (encoded.isNull() || encoded.size() == 0 || encoded.size() > max_encoded || encoded.size() % 4) return {};
  const auto *source = reinterpret_cast<const uint8_t *>(encoded.c_str());
  size_t size = 0;
  if (mbedtls_base64_decode(nullptr, 0, &size, source, encoded.size()) != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL ||
      !size || size > voice_pcm_max_bytes || size % 2) return {};
  VoicePcm pcm;
  pcm.data.reset(static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  if (!pcm.data || mbedtls_base64_decode(pcm.data.get(), size, &pcm.size, source, encoded.size()) != 0) return {};
  return pcm;
}

VoiceReply decode_voice_reply(const Response &response, std::string_view voice_id, bool sounding) {
  VoiceReply reply{.status = response.status};
  if (reply.status != 200) return reply;
  const bool remote = voice_id.empty();
  const auto doc = parse(response);
  const auto intent = voice_string(doc["intent"]);
  if (intent == "clarify") reply.intent = VoiceIntent::Clarify;
  else if (intent == "unsupported") reply.intent = VoiceIntent::Unsupported;
  else if (intent == "no_sound") reply.intent = VoiceIntent::NoSound;
  else if (intent == "model_unavailable") reply.intent = VoiceIntent::ModelUnavailable;
  else if (intent == "expired") reply.intent = VoiceIntent::Expired;
  else if (intent == "saved") reply.intent = VoiceIntent::Saved;
  else if (intent == "queued") reply.intent = VoiceIntent::Queued;
  else if (intent == "tts_unavailable") reply.intent = VoiceIntent::TtsUnavailable;
  else if (intent == "answered") reply.intent = VoiceIntent::Answered;
  const auto feedback_id = voice_string(doc["feedback_id"]);
  if (!remote && valid_voice_id(feedback_id)) {
    std::copy(feedback_id.begin(), feedback_id.end(), reply.feedback_id.begin());
    if (reply.intent == VoiceIntent::Answered) reply.answer = decode_voice_text(doc["answer"]);
  }
  const auto wire = doc["command"].as<JsonObjectConst>();
  const auto id = voice_string(wire["id"]);
  const auto received_voice_id = voice_string(wire["voice_id"]);
  if (wire.isNull() || !valid_voice_id(received_voice_id) || (!remote && received_voice_id != voice_id) ||
      !wire["version"].is<int>() || wire["version"] != 1 || !valid_voice_id(id)) return reply;
  const auto name = voice_string(wire["action"]);
  if (remote) {
    if (name != "timer.start" || !doc["expires_at_ms"].is<int64_t>()) return reply;
    reply.expires_at_ms = doc["expires_at_ms"].as<int64_t>();
  }
  const size_t dot = name.find('.');
  if (dot == std::string_view::npos) return reply;
  const auto tool = std::find(voice_tools.begin(), voice_tools.end(), name.substr(0, dot));
  const auto verb = std::find(voice_verbs.begin(), voice_verbs.end(), name.substr(dot + 1));
  if (tool == voice_tools.end() || verb == voice_verbs.end()) return reply;
  VoiceCommand command;
  command.tool = static_cast<VoiceTool>(tool - voice_tools.begin());
  command.verb = static_cast<VoiceVerb>(verb - voice_verbs.begin());
  const auto arguments = wire["arguments"].as<JsonObjectConst>();
  if (arguments.isNull() || !voice_supported(command.tool, command.verb)) return reply;
  if (command.tool == VoiceTool::Sound) {
    const auto source = voice_string(arguments["source"]);
    const auto sound = std::find(voice_sounds.begin(), voice_sounds.end(), source);
    if (sound == voice_sounds.end() || !sounding) return reply;
    if (command.verb == VoiceVerb::Snooze) {
      if (source != "alarm" || arguments.size() != 2 || !arguments["minutes"].is<int>() ||
          !DeskSnooze::valid(arguments["minutes"].as<int>())) return reply;
      command.seconds = arguments["minutes"].as<int>() * 60;
    } else if (arguments.size() != 1) return reply;
    command.sound = static_cast<VoiceSound>(sound - voice_sounds.begin());
  } else if (command.tool == VoiceTool::Clock) {
    if (arguments.size() != 1 || !arguments["pcm_b64"].is<const char *>() || sounding) return reply;
    reply.pcm = decode_voice_pcm(arguments["pcm_b64"].as<JsonString>());
  } else if (command.verb == VoiceVerb::ShowPage) {
    const auto page = voice_string(arguments["page"]);
    const auto target = std::find(voice_pages.begin(), voice_pages.end(), page);
    if (arguments.size() != 1 || target == voice_pages.end()) return reply;
    command.page = static_cast<VoicePage>(target - voice_pages.begin());
  } else if (command.tool == VoiceTool::Timer) {
    const bool start = command.verb == VoiceVerb::Start;
    const auto seconds = arguments["duration_seconds"];
    if (!seconds.isNull()) {
      if (!start || !seconds.is<int>() || seconds.as<int>() < 1 || seconds.as<int>() > voice_timer_max_seconds)
        return reply;
      command.seconds = seconds.as<uint16_t>();
    }
    if (remote && (!command.seconds || arguments.size() != 1)) return reply;
    if (!arguments["slot"].isNull()) {
      const auto slot = arguments["slot"];
      if (!slot.is<uint8_t>() || !slot.as<uint8_t>() || slot.as<uint8_t>() > timer_slots) return reply;
      command.slot = slot.as<uint8_t>();
    } else if (!arguments["label"].isNull()) {
      const auto label = voice_string(arguments["label"]);
      const auto it = std::find(timer_labels.begin() + 1, timer_labels.end(), label);
      if (it == timer_labels.end()) return reply;
      command.label = it - timer_labels.begin();
    } else if (!arguments["additional"].isNull()) {
      if (!command.seconds || !arguments["additional"].is<bool>() || !arguments["additional"].as<bool>()) return reply;
      command.additional = true;
    }
    if (arguments.size() != size_t(command.seconds != 0) + (command.slot || command.label || command.additional))
      return reply;
  } else if (arguments.size()) {
    return reply;
  }
  std::copy(id.begin(), id.end(), command.id.begin());
  reply.command = command;
  return reply;
}
}  // namespace

static bool valid_ticket(const std::string &ticket) {
  return ticket.size() == 33 && ticket.find_first_not_of("0123456789abcdef", 1) == std::string::npos &&
         (ticket[0] == 'w' || ticket[0] == 's' || ticket[0] == 'c');
}

std::string WebClock::training_ticket(int &status, const std::string &current, bool recording) const {
  if (!voice_paired() || !private_sync_allowed()) return {};
  const auto manifest = voice_manifest();
  const VoiceHeaders headers{manifest.c_str(), current.empty() ? nullptr : current.c_str(), nullptr, nullptr,
                             recording ? "recording" : "ready"};
  const auto response = request(server_url_ + "/api/v2/device/voice/training", display_token_, server_ca_,
                                "", "", HTTP_METHOD_GET, false, false, "application/json", 4000, &headers, 512);
  status = response.status;
  if (response.status != 200) return {};
  const auto json = parse(response);
  std::string ticket = json["ticket"] | "";
  if (json["manual"] != true || (!current.empty() && current != ticket)) return {};
  return valid_ticket(ticket) ? ticket : std::string{};
}

int WebClock::upload_training(const char *ticket, std::string_view body, const std::atomic<bool> &allowed,
                              const char *part, std::string &next) const {
  if (!allowed || !voice_paired() || !private_sync_allowed() || body.empty()) return 0;
  const VoiceHeaders headers{nullptr, ticket, nullptr, nullptr, part};
  const auto response = request(server_url_ + "/api/v2/device/voice/training", display_token_, server_ca_,
                                body, "", HTTP_METHOD_POST, false, false, "application/octet-stream", 55000, &headers, 512, &allowed);
  if (response.status == 204 && valid_ticket(response.next_ticket)) next = response.next_ticket;
  return response.status;
}

VoiceReply WebClock::upload_voice(std::string_view wav, const char *sounds, const char *language,
                                  const std::atomic<bool> &allowed) const {
  if (!allowed || !voice_paired() || !private_sync_allowed()) return {.status = 401};
  const auto url = server_url_ + "/api/v2/device/voice";
  char voice_id[33];
  uint32_t random[4];
  esp_fill_random(random, sizeof(random));
  snprintf(voice_id, sizeof(voice_id), "%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32,
           random[0], random[1], random[2], random[3]);
  static const auto actions = voice_manifest();
  const VoiceHeaders headers{actions.c_str(), voice_id, sounds, language};
  const auto ready = request(url, display_token_, server_ca_, "", "", HTTP_METHOD_GET, false, false, "application/json", 2500, &headers, 2048);
  if (ready.status != 200) {
    observe_voice_error_(ready.status, parse(ready));
    return {.status = ready.status};
  }
  // A physical mode change during the readiness check cancels this recording.
  if (!allowed || !private_sync_allowed()) return {.status = 403};
  const bool supports_actions = parse(ready)["action_protocol"] == 1;
  const VoiceHeaders language_header{.language = language};
  const auto response = request(url, display_token_, server_ca_, wav, "", HTTP_METHOD_POST,
                                false, false, "audio/wav", *sounds ? 8000 : 50'000,
                                supports_actions ? &headers : &language_header, MAX_RESPONSE, &allowed);
  observe_voice_error_(response.status, parse(response));
  return supports_actions ? decode_voice_reply(response, voice_id, *sounds) : VoiceReply{.status = response.status};
}

VoiceReply WebClock::poll_voice() {
  if (!voice_paired() || !private_sync_allowed()) return {.status = 401};
  std::string receipts;
  {
    std::lock_guard guard(phrase_lock_);
    for (const auto &id : phrase_receipts_)
      if (!id.empty()) receipts += (receipts.empty() ? "" : ",") + id;
  }
  VoiceHeaders headers{remote_voice_manifest, receipts.empty() ? nullptr : receipts.c_str()};
  headers.neural = true;
  const auto response = request(server_url_ + "/api/v2/device/voice/pending?phrases=1", display_token_, server_ca_, "", "",
                                HTTP_METHOD_GET, false, false, "application/json", 15'000, &headers, 2048);
  if (!receipts.empty() && (response.status == 200 || response.status == 204)) {
    // Keep receipts through a failed poll and leave newer confirmations queued.
    std::lock_guard guard(phrase_lock_);
    for (auto &id : phrase_receipts_)
      if (!id.empty() && receipts.find(id) != std::string::npos) id.clear();
  }
  const auto doc = parse(response);
  observe_voice_error_(response.status, doc);
  if (response.status == 200 && private_sync_allowed()) {
    const auto kind = voice_string(doc["phrase"]);
    if (kind == "wake" || kind == "stop") {
      phrase_offer_ = kind == "stop" ? PhraseOffer::Stop : PhraseOffer::Wake;
      return {.status = 204};
    }
  }
  return decode_voice_reply(response, {}, false);
}

size_t WebClock::fetch_phrase(bool stop, std::string_view training, void *destination, size_t capacity,
                             std::string &receipt, PhraseLabel &label, std::string *next) const {
  receipt.clear();
  label = {};
  if (!voice_paired() || !private_sync_allowed()) return SIZE_MAX;
  const VoiceHeaders headers{nullptr, next && !next->empty() ? next->c_str() : nullptr, nullptr, nullptr,
                             training.empty() ? "review" : nullptr, true};
  const auto response = request(server_url_ + "/api/v2/device/voice/phrases/" + (next ? "active" : stop ? "stop" : "wake"),
                                display_token_, server_ca_, training, "",
                                training.empty() ? HTTP_METHOD_GET : HTTP_METHOD_POST, false, false,
                                "application/octet-stream", 10000, &headers, capacity);
  if (response.status == 204 || response.status == 422) return 0;
  if (response.status != 200 || response.content_type != "application/octet-stream" || !response.length ||
      !private_sync_allowed()) {
    observe_voice_error_(response.status, parse(response));
    return SIZE_MAX;
  }
  if (training.empty() && response.etag.size() == 34 && response.etag.front() == '"' &&
      response.etag.back() == '"' && valid_voice_id(response.etag.substr(1, 32))) receipt = response.etag.substr(1, 32);
  if (!receipt.empty() && !response.phrase.empty()) {
    JsonDocument info;
    if (deserializeJson(info, response.phrase.c_str())) return SIZE_MAX;
    label = {decode_voice_text(info[0]), decode_voice_text(info[1]), info[2] | 0u, info[3] | 0u, info[4] | false};
    if (!label.version.front() || !label.text.front() || !label.position ||
        label.position > label.total || label.total > 2) return SIZE_MAX;
    // A user can return before the next poll reports the physical save.
    std::lock_guard guard(phrase_lock_);
    if (receipt == phrase_receipts_[0] || receipt == phrase_receipts_[1]) label.confirmed = true;
  }
  if (next) {
    if (receipt.empty() || (!response.next_ticket.empty() && (!next->empty() || response.next_ticket != receipt)))
      return SIZE_MAX;
    *next = response.next_ticket;
  }
  std::memcpy(destination, response.body.get(), response.length);
  return response.length;
}

VoiceFeedback WebClock::fetch_voice_feedback(std::string_view id) const {
  if (!voice_paired() || !private_sync_allowed() || !valid_voice_id(id)) return {.status = 401};
  const auto response = request(server_url_ + "/api/v2/device/voice/feedback/" + std::string(id), display_token_, server_ca_, "", "",
                                HTTP_METHOD_GET, false, false, "application/json", 11'000);
  VoiceFeedback feedback{.status = response.status};
  if (feedback.status != 200) {
    observe_voice_error_(response.status, parse(response));
    return feedback;
  }
  const auto doc = parse(response);
  feedback.text = decode_voice_text(doc["text"]);
  if (feedback.text.front()) feedback.pcm = decode_voice_pcm(doc["pcm_b64"].as<JsonString>());
  return feedback;
}

void WebClock::report_voice_result(const VoiceCommand &command, const VoiceResult &result) const {
  if (!voice_paired() || !private_sync_allowed()) return;
  const auto body = json::build_json([&](JsonObject root) {
    root["id"] = command.id.data();
    root["status"] = result.status == VoiceStatus::Applied ? "applied" :
                     result.status == VoiceStatus::Expired ? "expired" : "invalid_state";
    if (result.phase) {
      root["phase"] = result.phase;
      root["seconds"] = result.seconds;
    }
    if (result.stage) {
      root["stage"] = result.stage;
      root["round"] = result.round;
    }
  });
  const auto response = request(server_url_ + "/api/v2/device/voice/result", display_token_, server_ca_, std::string_view(body.data(), body.size()), "", HTTP_METHOD_POST,
          false, false, "application/json", 2000);
  observe_voice_error_(response.status, parse(response));
}

static bool decode_local_ca(const std::string &encoded, std::string &der) {
  if (!valid_pairing_ca(encoded)) return false;
  if (encoded.empty()) { der.clear(); return true; }
  der.resize(encoded.size() / 4 * 3);
  size_t size = 0;
  if (mbedtls_base64_decode(reinterpret_cast<unsigned char *>(der.data()), der.size(), &size,
      reinterpret_cast<const unsigned char *>(encoded.data()), encoded.size()) != 0 || !size) return false;
  der.resize(size);
  return true;
}

void WebClock::set_usb_desk_profile(const std::string &url, const std::string &control, const std::string &display,
                                   const std::string &control_url, const std::string &ca) {
  std::string root;
  if (!decode_local_ca(ca, root)) return;
  server_url_ = url;
  control_url_ = control_url;
  server_ca_ = std::move(root);
  api_token_.clear();
  set_desk_tokens(control, display);
  usb_desk_only_ = true;
  if (!display.empty() && (control.empty() || !control_url.empty())) phone_alarm_sync_ = true;
}

std::string WebClock::wifi_origin(const std::string &ssid, const std::string &psk) {
  return fingerprint(ssid, psk);
}

static esp_err_t read_attempt(nvs_handle_t store, JsonDocument &doc) {
  size_t size = 0;
  auto error = nvs_get_str(store, "phone_attempt", nullptr, &size);
  if (error != ESP_OK) return error;
  if (!size || size > 2400) return ESP_FAIL;
  std::string data(size, '\0');
  error = nvs_get_str(store, "phone_attempt", data.data(), &size);
  if (error != ESP_OK) return error;
  return deserializeJson(doc, data.c_str()) ? ESP_FAIL : ESP_OK;
}

static bool store_pairing(nvs_handle_t store, const char *key, const JsonDocument &doc) {
  std::string value;
  return !doc.overflowed() && serializeJson(doc, value) && nvs_set_str(store, key, value.c_str()) == ESP_OK &&
         nvs_commit(store) == ESP_OK;
}

bool WebClock::pending_phone_wifi(PhonePairing &pairing, bool &accepted) const {
  nvs_handle_t store;
  if (nvs_open("desk_usb", NVS_READONLY, &store) != ESP_OK) return false;
  JsonDocument doc;
  const bool pending = read_attempt(store, doc) == ESP_OK && ble::pending_wifi(doc, pairing);
  nvs_close(store);
  accepted = pending && !display_token_.empty() && pairing.url == server_url_ && display_token_ == (doc["token"] | "");
  return pending;
}

bool WebClock::finish_phone_wifi(bool accepted) {
  nvs_handle_t store;
  if (nvs_open("desk_usb", NVS_READWRITE, &store) != ESP_OK) return false;
  JsonDocument doc;
  const auto status = read_attempt(store, doc);
  bool ok = status == ESP_ERR_NVS_NOT_FOUND || status == ESP_OK;
  if (status == ESP_OK && doc["wifi"].is<JsonObject>()) {
    if (accepted) ok = nvs_erase_key(store, "phone_attempt") == ESP_OK && nvs_commit(store) == ESP_OK;
    else {
      doc.remove("wifi");
      ok = store_pairing(store, "phone_attempt", doc);
    }
  }
  nvs_close(store);
  return ok;
}

void WebClock::start_phone_pairing(PhonePairing pairing) {
  auto state = phone_pair_state();
  if (state == PhonePairState::Connecting || state == PhonePairState::Saved ||
      state == PhonePairState::Unpaired || state == PhonePairState::UnpairedByServer || state == PhonePairState::UnpairedLocally ||
      !phone_pair_state_.compare_exchange_strong(state, PhonePairState::Connecting)) return;
  phone_pairing_ = std::move(pairing);
  if (xTaskCreate(phone_pair_entry_, "webclock_pair", 12288, this, 1, nullptr) != pdPASS) {
    phone_pairing_ = {};
    state = PhonePairState::Connecting;
    phone_pair_state_.compare_exchange_strong(state, PhonePairState::Storage);
  }
}

void WebClock::start_server_unpair(bool local_only) {
  auto state = phone_pair_state();
  if (state == PhonePairState::Unpaired || state == PhonePairState::UnpairedByServer || state == PhonePairState::UnpairedLocally ||
      state == PhonePairState::Connecting ||
      !phone_pair_state_.compare_exchange_strong(state, PhonePairState::Connecting)) return;
  wifi_ap_record_t ap;
  if (!sync_worker_ || !storage_ready_) {
    phone_pair_state_ = PhonePairState::Storage;
    return;
  }
  if (!local_only && (!voice_paired() || esp_wifi_sta_get_ap_info(&ap) != ESP_OK)) {
    phone_pair_state_ = PhonePairState::Network;
    return;
  }
  unpair_requested_ = local_only ? UnpairRequest::LocalOnly : UnpairRequest::Server;
  xTaskNotifyGive(sync_worker_);
}

PhonePairState WebClock::unpair_server_(bool remote, bool local_only) {
  const auto notify = [&]() {
    return request(server_url_ + "/api/v2/device/token/unpair", display_token_, server_ca_, "{}",
                   "", HTTP_METHOD_POST, false, true);
  };
  if (!local_only && !remote) {
    const auto response = notify();
    if (response.status != 200 || parse(response)["status"] != "unpaired")
      return response.status == 404 ? PhonePairState::Server : PhonePairState::Network;
  }
  desk_access_ = DeskAccess::Revoked;
  queue_ticker_(std::make_unique<DeskTicker>(), millis(), 0, millis());
  if (!publish_(nullptr, false, {}, {}, true, true) || !erase_retention() || !forget_display_credential_()) {
    desk_access_ = DeskAccess::Checking;
    return PhonePairState::Storage;
  }
  if (remote) notify();
  if (local_only) return PhonePairState::UnpairedLocally;
  return remote ? PhonePairState::UnpairedByServer : PhonePairState::Unpaired;
}

void WebClock::handle_unpair_notice_(std::string_view code) {
  if (code != "device_unpaired") return;
  auto previous = phone_pair_state();
  if (previous == PhonePairState::Connecting ||
      !phone_pair_state_.compare_exchange_strong(previous, PhonePairState::Connecting)) return;
  const auto result = unpair_server_(true);
  if (result == PhonePairState::UnpairedByServer) phone_pair_state_ = result;
  else if (result == PhonePairState::Storage) phone_pair_state_ = PhonePairState::UnpairStorage;
  else phone_pair_state_ = previous;
}

void WebClock::phone_pair_entry_(void *arg) {
  auto &clock = *static_cast<WebClock *>(arg);
  const auto result = clock.pair_phone_(clock.phone_pairing_);
  clock.phone_pairing_ = {};
  auto expected = PhonePairState::Connecting;
  clock.phone_pair_state_.compare_exchange_strong(expected, result);
  vTaskDelete(nullptr);
}

PhonePairState WebClock::pair_phone_(const PhonePairing &pairing) {
  const bool recovering = !pairing.resume_id.empty();
  if (recovering ? !pairing_id(pairing.resume_id) || !valid_phone_target(pairing) : !valid_phone_pairing(pairing))
    return PhonePairState::Invitation;
  if (!clock_->utcnow().is_valid()) return PhonePairState::Clock;
  std::string ca;
  if (!decode_local_ca(pairing.ca, ca)) return PhonePairState::Invitation;
  const auto base = pairing.url + "/api/v2/device";
  const auto post = [&](const char *path, const std::string &token, const std::string &body) {
    return request(base + path, token, ca, body, "", HTTP_METHOD_POST, false, true);
  };
  if (!display_token_.empty()) {
    if (pairing.url != server_url_ || ca != server_ca_) return PhonePairState::Existing;
    const auto response = request(base + "/identity", display_token_, server_ca_);
    if (response.status == 200)
      return has_phone_alarms() && !pairing.group.empty() && pairing.group == (parse(response)["identity"]["group_id"] | "")
          ? PhonePairState::Saved : PhonePairState::Existing;
    if (response.status == 403) return PhonePairState::Existing;
    if (response.status != 401) return PhonePairState::Network;
  }
  if (!api_token_.empty() || (!control_token_.empty() &&
      (!usb_desk_only_ || (control_server_() == pairing.url && ca != server_ca_)))) return PhonePairState::Existing;
  nvs_handle_t store;
  if (nvs_open("desk_usb", NVS_READWRITE, &store) != ESP_OK) return PhonePairState::Storage;
  const auto forget_attempt = [&]() {
    const auto error = nvs_erase_key(store, "phone_attempt");
    return error == ESP_ERR_NVS_NOT_FOUND || (error == ESP_OK && nvs_commit(store) == ESP_OK);
  };
  const auto enroll = [&]() -> PhonePairState {
    PhonePairAttempt attempt;
    const auto valid_attempt = [&]() {
      return pairing_id(attempt.id) && attempt.token.size() >= 32 && attempt.token.size() <= 512 &&
             attempt.token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") ==
                 std::string::npos;
    };
    const auto persist_attempt = [&]() {
      JsonDocument pending;
      pending["url"] = pairing.url;
      pending["attempt"] = attempt.id;
      pending["token"] = attempt.token;
      if (pairing.group.empty()) pending["code_fingerprint"] = fingerprint(attempt.token, pairing.code);
      if (!pairing.ca.empty()) pending["ca"] = pairing.ca;
      ble::stage_wifi(pending, pairing);
      return store_pairing(store, "phone_attempt", pending);
    };
    const auto prepare_attempt = [&](const std::string &token) -> std::optional<PhonePairState> {
      const auto response = post("/token/prepare", token, token.empty() ? "{}" : R"({"restart":true})");
      if (response.status == 200) return PhonePairState::Pending;
      if (response.status == 403 || response.status == 409) return PhonePairState::Existing;
      if (response.status == 400 && !token.empty()) return PhonePairState::Server;
      if (response.status != 201) return PhonePairState::Network;
      const auto prepared = parse(response);
      attempt = {prepared["attempt_id"].as<std::string>(), prepared["token"].as<std::string>()};
      if (!valid_attempt()) return PhonePairState::Network;
      if (!persist_attempt()) return PhonePairState::Storage;
      return std::nullopt;
    };
    const auto save_identity = [&](JsonVariantConst identity) {
      if (!pairing_id(identity["device_id"] | "")) return PhonePairState::Network;
      if (!pairing.group.empty() && pairing.group != (identity["group_id"] | "")) return PhonePairState::Existing;
      JsonDocument profile;
      profile["url"] = pairing.url;
      profile["control"] = control_token_;
      if (!control_token_.empty()) profile["control_url"] = control_server_();
      profile["display"] = attempt.token;
      profile["local_http"] = false;
      if (!pairing.ca.empty()) profile["ca"] = pairing.ca;
      if (!store_pairing(store, "profile", profile)) return PhonePairState::Storage;
      if (pairing.wifi_ssid.empty()) forget_attempt();
      return PhonePairState::Saved;
    };
    JsonDocument doc;
    const auto stored = read_attempt(store, doc);
    if (stored == ESP_OK) {
      if (pairing.url != (doc["url"] | "") || pairing.ca != (doc["ca"] | "")) return PhonePairState::Pending;
      attempt = {doc["attempt"].as<std::string>(), doc["token"].as<std::string>()};
      if (!valid_attempt()) return PhonePairState::Storage;
      if (recovering && attempt.id != pairing.resume_id) return PhonePairState::Pending;
      const auto response = request(base + "/identity", attempt.token, ca);
      const auto identity = parse(response);
      if (response.status == 403) return PhonePairState::Existing;
      // Boot recovery may look up a previously authorized join, never issue a new one.
      if (recovering) {
        if (response.status == 200 && identity["status"] == "active") return save_identity(identity["identity"]);
        return response.status == 401 ? PhonePairState::Invitation : PhonePairState::Network;
      }
      const auto stored_code = doc["code_fingerprint"] | "";
      const bool same_code = *stored_code ? pairing.group.empty() && fingerprint(attempt.token, pairing.code) == stored_code
                                          : !pairing.group.empty();
      if (same_code && (!pairing.wifi_ssid.empty() || !doc["wifi"].isNull()) && !persist_attempt())
        return PhonePairState::Storage;
      if (response.status == 200 && identity["status"] == "active")
        return same_code ? save_identity(identity["identity"]) : PhonePairState::Existing;
      // Replace an unfinished attempt when the code changes. The server enforces this atomically with join.
      if (response.status != 401 || identity["code"] != "device_authentication_required")
        return PhonePairState::Network;
      if (!same_code) {
        if (const auto status = prepare_attempt(attempt.token)) return *status;
      }
    } else if (stored != ESP_ERR_NVS_NOT_FOUND || recovering) {
      return PhonePairState::Storage;
    }
    for (int retry = 0; retry < 2; ++retry) {
      if (attempt.id.empty()) {
        if (const auto status = prepare_attempt("")) return *status;
      }
      auto body = json::build_json([&](JsonObject root) {
        root["attempt_id"] = attempt.id;
        root["code"] = pairing.code;
        if (pairing.group.empty()) root["group_id"] = nullptr;
        else root["group_id"] = pairing.group;
      });
      auto response = post("/token/join", attempt.token, body);
      const auto doc = parse(response);
      const auto error = doc["code"].as<std::string>();
      if (response.status == 409 && error == "join_attempt_conflict") {
        if (!forget_attempt()) return PhonePairState::Storage;
        attempt = {};
        continue;
      }
      if (response.status == 400 && error == "invalid_invitation")
        return forget_attempt() ? PhonePairState::Invitation : PhonePairState::Storage;
      if (response.status == 400 && error == "invalid_request") return PhonePairState::Server;
      if ((response.status == 409 && error == "pairing_group_changed") || response.status == 403)
        return PhonePairState::Existing;
      if (response.status == 400 || response.status == 401 || response.status == 429)
        return PhonePairState::Invitation;
      if (response.status != 200 && response.status != 201) return PhonePairState::Network;
      return save_identity(doc["identity"]);
    }
    return PhonePairState::Invitation;
  };
  const auto result = enroll();
  nvs_close(store);
  return result;
}

const std::vector<Schedule> &WebClock::remote_alarms() const {
  static const std::vector<Schedule> empty;
  return snapshot_ && (retained_window_.valid() ? retention_paused() : private_sync_allowed())
      ? snapshot_->schedules : empty;
}

void WebClock::restore_remote_alarm_mutes_() {
  nvs_handle_t handle;
  const auto error = open_alarm_mutes(handle, NVS_READONLY);
  for (auto &row : snapshot_->schedules) {
    const auto key = fingerprint(alarm_pref_scope_, row.id).substr(0, 15);
    row.muted_on_device = error == ESP_OK ? read_alarm_mute(handle, key.c_str()) : error != ESP_ERR_NVS_NOT_FOUND;
  }
  if (error == ESP_OK) nvs_close(handle);
}

bool WebClock::save_alarm_mute_(const char *key, bool muted) {
  nvs_handle_t handle;
  auto error = open_alarm_mutes(handle, NVS_READWRITE);
  if (error == ESP_OK) {
    error = muted ? nvs_set_u8(handle, key, 1) : nvs_erase_key(handle, key);
    if (!muted && error == ESP_ERR_NVS_NOT_FOUND) error = ESP_OK;
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
  }
  desk_save_error_ = error != ESP_OK;
  return !desk_save_error_;
}

void WebClock::cancel_snoozes() {
  auto deferred = alarm_.cancel_snoozes();
  if (!deferred.id.empty()) record_observation_("alarm_cancelled", 0, &deferred);
#ifdef USE_WEBCLOCK_MUSE
  for (auto &v : local_alarms.rings.voices) v.delay = 0;
#endif
  alarm_page_dirty_ = true;
}

#ifdef USE_WEBCLOCK_MUSE
bool WebClock::adjust_slot(unsigned slot, uint32_t rev, int minute, bool enabled, bool create) {
  return finish_slot_change_(local_alarms.adjust(slot, rev, minute, enabled, create));
}

bool WebClock::remove_slot(unsigned slot, uint32_t rev) {
  return finish_slot_change_(local_alarms.remove(slot, rev));
}

bool WebClock::finish_slot_change_(bool saved) {
  desk_save_error_ = !saved;
  if (desk_save_error_) return false;
  alarm_page_dirty_ = true;
  if (private_sync_allowed() && voice_paired()) request_sync(DeskRequest::Local);
  return true;
}

// Keep device sound overrides outside the shared two-tone phone protocol.
// Schedule keys are scoped to the paired server, never to list position.
static const local::Slot *tone_slot(const local::Book &book, const std::string &key) {
  if (key.size() != 2 || key[0] != 's' || size_t(key[1] - '0') >= local::COUNT) return nullptr;
  return &book.slots[key[1] - '0'];
}

uint8_t WebClock::tone(const std::string &key) const {
  const auto *slot = tone_slot(local_alarms.book(), key);
  std::optional<uint64_t> setting;
  nvs_handle_t handle;
  if (nvs_open_from_partition("webclock", "rlcd_tones", NVS_READONLY, &handle) == ESP_OK) {
    if (slot && slot->created_rev) {
      uint64_t packed;
      if (nvs_get_u64(handle, (key + "v").c_str(), &packed) == ESP_OK) setting = packed;
    } else {
      const auto name = key.starts_with("r:") ? fingerprint(alarm_pref_scope_, key).substr(0, 15) : key;
      uint8_t value;
      if (nvs_get_u8(handle, name.c_str(), &value) == ESP_OK && value <= 7) setting = value;
    }
    nvs_close(handle);
  }
  if (slot) return slot->playback_tone(setting);
  const uint8_t value = setting.value_or(0);
  return !value && key == "default" ? 7 : value;
}

bool WebClock::set_tone(const std::string &key, uint8_t value) {
  if (key.empty() || value > 7 || (key.starts_with("r:") && !private_sync_allowed())) return false;
  const auto *slot = tone_slot(local_alarms.book(), key);
  if (slot && slot->value.empty()) return false;
  nvs_handle_t handle;
  auto err = nvs_open_from_partition("webclock", "rlcd_tones", NVS_READWRITE, &handle);
  if (err == ESP_OK) {
    if (slot && slot->created_rev) {
      // One bounded key per slot. Commit the binding and tone together.
      err = nvs_set_u64(handle, (key + "v").c_str(), slot->tone_setting(value));
    } else {
      const auto name = key.starts_with("r:") ? fingerprint(alarm_pref_scope_, key).substr(0, 15) : key;
      err = nvs_set_u8(handle, name.c_str(), value);
    }
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
  }
  desk_save_error_ = err != ESP_OK;
  return !desk_save_error_;
}

uint8_t WebClock::playback_tone(bool daily, bool timer) const {
  if (timer && !is_ringing()) return 1;
  std::string key = "daily";
  if (!daily && local_ringing_()) key = "s" + std::to_string(local_alarms.rings.first);
  else if (!daily && !audible_schedule().empty()) key = "r:" + std::string(audible_schedule());
  const auto selected = tone(key);
  return selected ? selected : tone("default");
}
#endif

bool WebClock::set_alarms_muted(bool muted) {
  if (!save_alarm_mute_("all", muted)) return false;
  alarms_muted_ = muted;
  if (muted) {
    alarm_.cancelled = true;
    cancel_snoozes();
#ifdef USE_WEBCLOCK_MUSE
    local_alarms.rings.voices = {};
#endif
    stop();
  }
  alarm_page_dirty_ = true;
  return true;
}

bool WebClock::toggle_remote_alarm(const std::string &id) {
  if (!private_sync_allowed() || !snapshot_ || retained_window_.valid()) return false;
  auto &rows = snapshot_->schedules;
  const auto row = std::find_if(rows.begin(), rows.end(), [&](const Schedule &item) { return item.id == id; });
  if (row == rows.end() || !row->enabled || row->silent || !row->volume) return false;
  const auto key = fingerprint(alarm_pref_scope_, id).substr(0, 15);
  if (!save_alarm_mute_(key.c_str(), !row->muted_on_device)) return false;
  checked_remote_minute_ = -1;
  row->muted_on_device = !row->muted_on_device;
  alarm_.snooze.reconcile(snapshot_.get(), true);
  active_rings_.reconcile(remote_alarms_ready_ ? snapshot_.get() : nullptr, alarm_lease_.duration != 0);
  alarm_page_dirty_ = true;
  return true;
}

bool WebClock::persist_desk_(const DeskJournal &journal, const char *key) {
  nvs_handle_t handle;
  if (!desk_storage_ready_ || !open_store(handle)) return false;
  auto error = nvs_set_blob(handle, key, &journal, sizeof(journal));
  if (error == ESP_OK) error = nvs_commit(handle);
  nvs_close(handle);
  if (error != ESP_OK) return false;
  return true;
}

void WebClock::restore_desk_(DeskAlarm &state, int legacy_value) {
  if (state.value < 0 || state.value >= 2880)
    state.value = legacy_value >= 0 && legacy_value < 2880 ? legacy_value : 420;
  desk_journal_.alarm = state;
  desk_loaded_ = true;
  nvs_handle_t handle;
  if (!desk_storage_ready_ || !open_store(handle)) {
    desk_storage_ready_ = false;
    return;
  }
  DeskJournal stored;
  size_t length = sizeof(stored);
  const auto error = nvs_get_blob(handle, "desk_alarm_v1", &stored, &length);
  DailySetting local;
  size_t local_size = sizeof(local);
  if (nvs_get_blob(handle, "standalone", &local, &local_size) == ESP_OK && local_size == sizeof(local) &&
      local.value >= 0 && local.value < 2880 && local.skip >= 0) standalone_daily_ = local;
  nvs_close(handle);
  if (error == ESP_OK && length == sizeof(stored) && stored.count <= stored.pending.size()
      && stored.alarm.value >= 0 && stored.alarm.value < 2880) {
    desk_journal_ = stored;
    state = desk_journal_.alarm;
    // A matching persisted binding keeps offline edits queued across a cold boot.
    if (binding_ && state.binding == binding_) daily_sync_ = true;
    return;
  }
  if (error != ESP_ERR_NVS_NOT_FOUND) {
    desk_storage_ready_ = false;
    ESP_LOGE(TAG, "Desk alarm journal unavailable");
    return;
  }
  if (!control_token_.empty() && binding_ && state.binding == binding_ && state.base != -2 &&
      (state.value != state.base || state.skip != state.base_skip)) {
    DeskJournal migrated = desk_journal_;
    migrated.save(state.value, state.skip, true);
    if (persist_desk_(migrated)) desk_journal_ = migrated;
    else desk_storage_ready_ = false;
  }
}

bool WebClock::save_standalone_daily_(DailySetting setting) {
  if (setting == standalone_daily_) return true;
  nvs_handle_t handle;
  if (!desk_storage_ready_ || !open_store(handle)) return false;
  auto error = nvs_set_blob(handle, "standalone", &setting, sizeof(setting));
  if (error == ESP_OK) error = nvs_commit(handle);
  nvs_close(handle);
  if (error != ESP_OK) return false;
  standalone_daily_ = setting;
  return true;
}

bool WebClock::save_desk_alarm(DeskAlarm &state, int value, int skip, DeskEdit kind) {
  if (uses_standalone_daily()) {
    if (state.binding) return false;
    if (!(desk_save_error_ = !save_standalone_daily_({value, skip}))) state.save(value, skip);
    return !desk_save_error_;
  }
  DeskJournal next = desk_journal_;
  const bool paired = daily_sync_allowed() && daily_sync_ && binding_;
  desk_save_error_ = !desk_loaded_ || (paired && next.alarm.binding != binding_) ||
                     !next.save(value, skip, paired, kind) || !persist_desk_(next);
  if (desk_save_error_) {
    ESP_LOGE(TAG, "Cannot save desk alarm and pending operation");
    return false;
  }
  desk_journal_ = next;
  state = next.alarm;
  return true;
}

bool WebClock::desk_tick(DeskAlarm &state, int legacy_value, DeskConsumedSkip &server_skip, DeskRingOverride &ring_override) {
  const int before = state.value, previous_base = state.base, previous_skip = state.skip;
  const uint8_t before_minutes = ring_override.minutes;
  const int previous_server_skip = server_skip.for_alarm(state);
  const bool was_standalone = state.binding == 0;
  if (!desk_loaded_) restore_desk_(state, legacy_value);
  if (control_paused_) daily_waiting_ = true;
  // A detached daily slot has no server row to poll. The next explicit edit starts a new generation.
  else if (daily_sync_allowed() && desk_journal_.alarm.detached()) daily_waiting_ = false;
  if (daily_sync_allowed() && desk_storage_ready_ && daily_sync_ && binding_ && desk_journal_.alarm.binding != binding_) {
    DeskJournal next = desk_journal_;
    const bool unbound = next.alarm.binding == 0;
    if (!unbound) {
      next.alarm.value = standalone_daily_.value;
      next.alarm.skip = standalone_daily_.skip;
    }
    next.alarm.binding = binding_;
    next.alarm.base = -1;
    next.alarm.generation = 0;
    next.alarm.base_skip = 0;
    // Preserve unsent operations from the old credential locally before changing owner.
    char prior[11];
    snprintf(prior, sizeof(prior), "dj%08lx", static_cast<unsigned long>(next.sequence));
    if ((!unbound || save_standalone_daily_({next.alarm.value, next.alarm.skip})) &&
        (!next.count || persist_desk_(desk_journal_, prior))) {
      next.count = 0;
      if (next.save(next.alarm.value, next.alarm.skip, true) && persist_desk_(next)) desk_journal_ = next;
    }
  }
  DeskSyncAck ack;
  if (desk_in_ && xQueueReceive(desk_in_, &ack, 0) && daily_sync_allowed()) {
    DeskJournal next = desk_journal_;
    int consumed = 0;
    bool changed = false;
    if (ack.through) {
      changed = next.acknowledge(ack.binding, ack.generation, ack.through, ack.detached);
    } else if (ack.sequence == next.sequence) {
      auto &updated = next.alarm;
      apply_ack(updated, ack.poll, consumed);
      const auto &old = desk_journal_.alarm;
      changed = updated.value != old.value || updated.base != old.base || updated.skip != old.skip ||
                updated.base_skip != old.base_skip || updated.generation != old.generation;
    }
    if (!changed || persist_desk_(next)) {
      if (rlcd_display_ && next.alarm.base == -2 && desk_journal_.alarm.base != -2) desk_rule_changed_ = true;
      desk_journal_ = next;
      if (consumed && next.alarm.binding == ack.poll.sent.binding && next.alarm.generation == ack.poll.sent.generation)
        server_skip = {next.alarm.binding, next.alarm.generation, consumed};
      if (!ack.through && ack.sequence == next.sequence && next.alarm.binding == ack.poll.sent.binding &&
          next.alarm.generation == ack.poll.sent.generation && next.alarm.base == ack.poll.remote.value) {
        ring_override = {next.alarm.binding, next.alarm.generation, ack.poll.ring_minutes};
        if (daily_waiting_) {
          const auto now = clock_->utcnow();
          daily_resume_minute_ = now.is_valid() ? now.timestamp / 60 : 0;
          daily_waiting_ = false;
        }
      }
    }
  }
  state = desk_journal_.alarm;
  if (uses_standalone_daily()) {
    state = {};
    state.value = standalone_daily_.value;
    state.skip = standalone_daily_.skip;
    server_skip = {};
    ring_override = {};
  }
  if (ring_override.minutes && (!daily_sync_ || !ring_override.applies(state))) ring_override = {};
  if (desk_out_ && daily_sync_allowed() && desk_storage_ready_ && binding_ && desk_journal_.alarm.binding == binding_)
    xQueueOverwrite(desk_out_, &desk_journal_);
  const bool ticker_changed = ticker_dirty_;
  ticker_dirty_ = false;
  const bool alarm_changed = alarm_page_dirty_;
  alarm_page_dirty_ = false;
  return ticker_changed || alarm_changed || was_standalone != (state.binding == 0) || before != state.value || previous_base != state.base || previous_skip != state.skip ||
         before_minutes != ring_override.minutes || previous_server_skip != server_skip.for_alarm(state);
}

void WebClock::queue_ticker_(std::unique_ptr<DeskTicker> content, uint32_t deadline, int64_t server_time,
                            uint32_t received_at, bool retained, std::unique_ptr<DeskTicker> fallback) {
  TickerUpdate update{content.get(), deadline, received_at, server_time, retained, fallback.get()};
  if (ticker_in_ && xQueueSend(ticker_in_, &update, portMAX_DELAY) == pdTRUE) {
    content.release();
    fallback.release();
  }
}

void WebClock::receive_ticker_(ESPTime &now) {
  int64_t now_ms = now.is_valid() ? int64_t(now.timestamp) * 1000 : 0;
  auto replace = [this, &now_ms](DeskTicker &&next) {
    ticker_expiry_ms_ = ticker_retained_ ? 0 : next.next_expiry();
    if (ticker_expiry_ms_ && ticker_expiry_ms_ <= now_ms) {
      next.expire_live(now_ms);
      ticker_expiry_ms_ = next.next_expiry();
    }
    if (ticker_ == next) return;
    // Week and agenda updates must not restart the home carousel.
    if (!ticker_.same_messages(next)) ++reminder_revision_;
    ++calendar_revision_;
    ticker_ = std::move(next);
    ticker_dirty_ = true;
  };
  // The worker publishes completion after queuing the display, including an empty legacy response.
  if (agenda_.receive()) ticker_dirty_ = true;
  TickerUpdate incoming;
  const auto access = desk_access_.load();
  if (ticker_in_ && xQueueReceive(ticker_in_, &incoming, 0)) {
    std::unique_ptr<DeskTicker> content(incoming.content);
    ticker_deadline_ = incoming.deadline;
    ticker_retained_ = incoming.retained;
    ticker_checked_ms_ = -1;
    broadcast_fallback_.reset(incoming.fallback);
    if (desk_time_handler_ && incoming.server_time && millis() - incoming.received_at < 5000) {
      desk_time_handler_(incoming.server_time, incoming.received_at);
      // A successful correction can move an ahead-of-time RTC backwards.
      now = clock_->utcnow();
      now_ms = now.is_valid() ? int64_t(now.timestamp) * 1000 : 0;
    }
    if ((ticker_retained_ && access != DeskAccess::Paused) ||
        (!ticker_retained_ && (!private_sync_allowed() || int32_t(millis() - ticker_deadline_) >= 0)))
      *content = {};
    replace(std::move(*content));
  }
  if (ticker_.has_content() && (ticker_retained_ ? access != DeskAccess::Paused :
                                !private_sync_allowed() || int32_t(millis() - ticker_deadline_) >= 0)) {
    replace({});
    broadcast_fallback_.reset();
  }
  if (broadcast_fallback_ && int32_t(millis() - ticker_deadline_) >= 0) {
    replace(std::move(*broadcast_fallback_));
    broadcast_fallback_.reset();
    ticker_checked_ms_ = -1;
  }
  if (ticker_expiry_ms_ && ticker_expiry_ms_ <= now_ms) {
    ticker_.expire_live(now_ms);
    ticker_expiry_ms_ = ticker_.next_expiry();
    ++reminder_revision_;
    ++calendar_revision_;
    ticker_dirty_ = true;
  }
  if (ticker_retained_ && now_ms != ticker_checked_ms_) {
    ticker_checked_ms_ = now_ms;
    if (expire_retained_messages(ticker_, now_ms)) {
      ++reminder_revision_;
      ++calendar_revision_;
      ticker_dirty_ = true;
    }
  }
}

void WebClock::observe_voice_error_(int status, const JsonDocument &doc) const {
  if (!retention_notice(status, doc["code"])) return;
  retention_notice_ = true;
  if (sync_worker_) xTaskNotifyGive(sync_worker_);
}

bool WebClock::check_access_error_(int status, const JsonDocument &doc) {
  if (retention_notice(status, doc["code"])) {
    desk_access_ = DeskAccess::Checking;
    retention_notice_ = true;
    return true;
  }
  if (status != 401 && status != 403) return false;
  if (retention_supported_) {
    desk_access_ = DeskAccess::Checking;
    xTaskNotifyGive(sync_worker_);
  }
  access_refused_ = true;
  last_private_display_ = {};
  have_private_display_ = false;
  last_alarm_data_.clear();
  retained_daily_id_.clear();
  if (status == 403) handle_unpair_notice_(doc["code"] | "");
  return false;
}

bool WebClock::clear_bound_daily_() {
  if (!control_token_.empty()) return true;
  if (!desk_loaded_) return false;
  if (!binding_ || desk_journal_.alarm.binding != binding_) return true;
  const bool revoked = desk_access_.load() == DeskAccess::Revoked;
  const auto detached = without_received_daily(desk_journal_, standalone_daily_, revoked);
  if (!persist_desk_(detached)) return false;
  desk_journal_ = detached;
  if (desk_in_) xQueueReset(desk_in_);
  if (desk_out_) xQueueReset(desk_out_);
  if (revoked) daily_sync_ = false;
  return true;
}

bool WebClock::forget_display_credential_() {
  nvs_handle_t store;
  if (nvs_open("desk_usb", NVS_READWRITE, &store) != ESP_OK) return false;
  auto error = nvs_erase_key(store, "phone_attempt");
  bool saved = error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND;
  if (saved && usb_desk_only_ && !display_token_.empty() && !control_token_.empty()) {
    // A display revocation cannot retire the independent USB grant or adopt the display's CA.
    saved = store_pairing(store, "profile", remaining_control_profile(control_server_(), control_token_));
  } else if (saved) {
    saved = nvs_set_str(store, "profile", "unpaired") == ESP_OK && nvs_commit(store) == ESP_OK;
  }
  nvs_close(store);
  return saved;
}

void WebClock::apply_retention_(const DeskRetention &policy, bool notify_clock, uint32_t received_at) {
  const auto previous = desk_access_.exchange(policy.state);
  if (policy.state == DeskAccess::Active) requested_jobs_.fetch_or(DeskRequest::All);
  const auto apply_clock = notify_clock && !server_url_.empty() ? policy.server_ms : 0;
  if (policy.state == DeskAccess::Paused) {
    retained_server_time_ = policy.server_ms / 1000;
    auto content = std::make_unique<DeskTicker>();
    JsonDocument display;
    display.set(retained_cache_["display"]);
    if (!display["events"].is<JsonArray>()) display["events"].to<JsonArray>();
    ticker_lines(display, false, *content, true);
    queue_ticker_(std::move(content), 0, apply_clock, received_at, true);
    Snapshot alarms;
    RetainedAlarmWindow window;
    const bool have_alarms = decode_retained_alarms(retained_cache_["alarms"], alarms, window);
    retained_applied_ = publish_(have_alarms ? &alarms : nullptr, have_alarms, {}, window, true,
                                 !(policy.keep & DeskRetention::Alarms));
  } else {
    queue_ticker_(std::make_unique<DeskTicker>(), millis(), apply_clock, received_at);
    const bool revoked = policy.state == DeskAccess::Revoked;
    retained_applied_ = publish_(nullptr, false, {}, {}, previous != DeskAccess::Active || revoked, revoked);
  }
}

void WebClock::refresh_retention_(bool &reported, bool &named, std::string &pending) {
  const auto path = server_url_ + "/api/v2/device/retention";
  const auto response = request(path, display_token_, server_ca_, "", "", HTTP_METHOD_GET,
                                false, false, "application/json", 5000, nullptr, 4096);
  const uint32_t received = millis();
  const auto state = desk_access_.load();
  DeskRetention policy;
  const auto doc = parse(response);
  const bool legacy_allowed = !retention_supported_ && !retention_notice_.load() && !storage_retry_;
  const auto reply = retention_reply(response.status, doc, legacy_allowed, policy);
  if (reply == RetentionReply::Legacy) {
    desk_access_ = DeskAccess::Active;
    return;
  }
  if (reply == RetentionReply::Retry) return;
  if (reply == RetentionReply::Reject) {
    if (state == DeskAccess::Revoked) {
      if (response.status == 401 && retained_applied_ && forget_display_credential_())
        phone_pair_state_ = PhonePairState::UnpairedByServer;
      return;
    }
    desk_access_ = DeskAccess::Checking;
    queue_ticker_(std::make_unique<DeskTicker>(), millis(), 0, millis());
    publish_(nullptr, false);
    last_private_display_ = {};
    have_private_display_ = false;
    last_alarm_data_.clear();
    retained_daily_id_.clear();
    retained_cache_.clear();
    storage_retry_ = !erase_retention();
    acknowledged_retention_.clear();
    reported = named = false;
    pending.clear();
    if (response.status == 403) handle_unpair_notice_(doc["code"] | "");
    return;
  }
  retention_supported_ = true;
  const bool same_identity = retention_policy_.owner.empty() || same_retention_identity(retention_policy_, policy);
  const bool confirmed = !storage_retry_ && same_retention_decision(retention_policy_, policy);
  if (state != policy.state || !confirmed) {
    if (policy.state == DeskAccess::Active) {
      if (retention_policy_.state == DeskAccess::Paused || state != DeskAccess::Active || !same_identity || storage_retry_) {
        storage_retry_ = !erase_retention();
        if (storage_retry_) {
          desk_access_ = DeskAccess::Checking;
          return;
        }
        apply_retention_(policy, true, received);
      }
      retained_cache_.clear();
    } else if (confirmed && retained_cache_.is<JsonObject>()) {
      apply_retention_(policy, true, received);
    } else {
      JsonDocument cache;
      auto stored = cache["policy"].to<JsonObject>();
      stored["state"] = retention_state(policy.state);
      stored["revision"] = policy.revision;
      stored["owner_id"] = policy.owner;
      stored["device_id"] = policy.device;
      stored["keep"].set(doc["keep"]);
      stored["public_memos"] = policy.public_memos;
      stored["server_timestamp"] = policy.server_ms;
      cache["scope"] = retention_scope_;
      if (policy.state == DeskAccess::Paused && same_identity) {
        uint8_t keep = rlcd_display_ ? policy.keep : policy.keep & ~DeskRetention::Display;
        if (retention_policy_.state == DeskAccess::Paused) {
          JsonDocument previous;
          previous.set(retained_cache_["display"]);
          DeskTicker ticker;
          if (!previous["settings"].is<JsonObject>()) keep &= ~DeskRetention::Display;
          if (ticker_lines(previous, false, ticker, true)) cache["display"].set(retained_display(ticker, keep));
          if ((keep & DeskRetention::Alarms) && retained_cache_["alarms"].is<JsonObject>())
            cache["alarms"].set(retained_cache_["alarms"]);
        } else {
          if (!have_private_display_prefs_) keep &= ~DeskRetention::Display;
          if (have_private_display_) cache["display"].set(retained_display(last_private_display_, keep));
          if ((keep & DeskRetention::Alarms) && !last_alarm_data_.isNull()) {
            cache["alarms"].set(last_alarm_data_);
            add_retained_daily(cache["alarms"]["schedules"].as<JsonArray>(), retained_daily_id_, retained_daily_, control_token_.empty());
          }
        }
      }
      storage_retry_ = !erase_retention() || !save_bundle(cache, RETENTION_KEY);
      if (storage_retry_) {
        ESP_LOGW(TAG, "Cannot persist desk retention decision");
        desk_access_ = DeskAccess::Checking;
        publish_(nullptr, false);
        return;
      }
      retained_cache_ = std::move(cache);
      apply_retention_(policy, true, received);
    }
    if (policy.state != DeskAccess::Active || !same_identity || state != DeskAccess::Active) {
      reported = named = false;
      pending.clear();
      last_alarm_data_.clear();
      retained_daily_id_.clear();
      last_private_display_ = {};
      have_private_display_ = false;
    }
    acknowledged_retention_.clear();
  }
  retention_policy_ = policy;
  retention_notice_ = false;

  if (policy.state == DeskAccess::Paused) {
    retained_server_time_ = std::max<uint32_t>(retained_server_time_.load(), policy.server_ms / 1000);
    auto content = std::make_unique<DeskTicker>();
    JsonDocument display;
    display.set(retained_cache_["display"]);
    auto rows = display["events"].as<JsonArray>();
    if (rows.isNull()) rows = display["events"].to<JsonArray>();
    int64_t server_time = policy.server_ms;
    uint32_t time_received = received;
    std::unique_ptr<DeskTicker> fallback;
    if (policy.public_memos) {
      const auto broadcast = request(server_url_ + "/api/time?memos=1", {}, server_ca_, "", "",
                                     HTTP_METHOD_GET, true);
      const auto public_doc = parse(broadcast);
      if (broadcast.status == 200) {
        if (const auto stamp = desk_server_time(public_doc)) {
          server_time = stamp;
          time_received = millis();
        }
        const auto memos = public_doc["public_memos"].as<JsonArrayConst>();
        if (!memos.isNull() && memos.size()) {
          fallback = std::make_unique<DeskTicker>();
          ticker_lines(display, false, *fallback, true);
        }
        for (auto item : memos) {
          if (!item["text"].is<const char *>()) continue;
          auto row = rows.add<JsonObject>();
          row["kind"] = "reminder";
          row["text"] = item["text"].as<std::string>();
          row["time"] = item["time"].as<std::string>();
        }
      }
    }
    ticker_lines(display, false, *content, true);
    queue_ticker_(std::move(content), millis() + 60000, server_time, time_received, true, std::move(fallback));
  }
  if (policy.state != DeskAccess::Active && !retained_applied_) {
    retained_applied_ = publish_(nullptr, false, {}, {}, true, true);
    if (!retained_applied_) return;
  }
  if (policy.state != DeskAccess::Active) report_retention_();
}

void WebClock::report_retention_() {
  const auto &policy = retention_policy_;
  const auto path = server_url_ + "/api/v2/device/retention";
  JsonDocument acknowledgement;
  acknowledgement["state"] = retention_state(policy.state);
  acknowledgement["revision"] = policy.revision;
  auto counts = acknowledgement["counts"].to<JsonObject>();
  if (policy.state == DeskAccess::Active) {
    const auto keep = DeskRetention::Memos | DeskRetention::Calendar |
                      (rlcd_display_ && have_private_display_prefs_ ? DeskRetention::Display : 0);
    const auto display = retained_display(last_private_display_, keep);
    auto rows = last_alarm_data_["schedules"].as<JsonArrayConst>();
    const size_t alarms = rows.size() + can_add_daily(rows, retained_daily_id_, retained_daily_, control_token_.empty());
    retention_counts(counts, display.as<JsonVariantConst>(), alarms, rlcd_display_, policy.server_ms);
    if (rows.isNull() && !alarms) counts.remove("alarms");
  } else {
    retention_counts(counts, retained_cache_["display"], retained_cache_["alarms"]["schedules"].as<JsonArrayConst>().size(),
                     rlcd_display_, policy.server_ms);
  }
  std::string body;
  serializeJson(acknowledgement, body);
  if (acknowledged_retention_ != body) {
    const auto ack = request(path, display_token_, server_ca_, body, "", HTTP_METHOD_POST,
                             false, false, "application/json", 5000, nullptr, 4096);
    const auto result = retention_ack(ack.status, parse(ack));
    if (result == RetentionAck::Refresh) {
      if (policy.state != DeskAccess::Revoked) desk_access_ = DeskAccess::Checking;
      xTaskNotifyGive(sync_worker_);
      return;
    }
    if (result != RetentionAck::Complete) return;
    acknowledged_retention_ = std::move(body);
  }
  if (policy.state == DeskAccess::Revoked) {
    if (forget_display_credential_()) phone_pair_state_ = PhonePairState::UnpairedByServer;
    else ESP_LOGW(TAG, "Cannot forget revoked desk credential");
  }
}

void WebClock::record_observation_(const char *event, uint8_t minutes, AlarmSession *deferred) {
  auto &session = deferred ? *deferred : alarm_.session;
  const uint32_t tick = millis();
  if (!rlcd_display_ || !has_phone_alarms() || !private_sync_allowed() || !snapshot_ ||
      snapshot_->event_scope.empty() || !alarm_lease_.active(tick) || session.id.empty()) return;
  const auto stamp = alarm_lease_.server_ms + uint32_t(tick - alarm_lease_.received);
  if (!session.changed) session.changed = stamp;
  {
    std::lock_guard guard(observation_lock_);
    observation_ = {snapshot_->event_scope, session.id, session.sequence, tick, stamp,
                    session.changed, event, minutes};
  }
  if (sync_worker_) xTaskNotifyGive(sync_worker_);
}

void WebClock::send_observation_() {
  AlarmObservation item;
  {
    std::lock_guard guard(observation_lock_);
    if (!observation_.event) return;
    item = std::move(observation_);
    observation_ = {};
  }
  if (!private_sync_allowed() || millis() - item.tick >= 10000) return;
  const auto body = json::build_json([&](JsonObject root) {
    root["scope"] = item.scope;
    root["session_id"] = item.session;
    root["sequence"] = item.sequence;
    root["event"] = item.event;
    root["observed_at"] = item.stamp;
    root["changed_at"] = item.changed;
    root["snooze_minutes"] = item.minutes;
  });
  const auto response = request(server_url_ + "/api/v2/device/alarm-events", display_token_, server_ca_,
      std::string_view(body.data(), body.size()), "", HTTP_METHOD_POST, false, false, "application/json", 2500, nullptr, 1024);
  if (response.status == 401 || response.status == 403) observe_voice_error_(response.status, parse(response));
  if ((!response.status || response.status >= 500) && millis() - item.tick < 7000 && private_sync_allowed()) {
    std::lock_guard guard(observation_lock_);
    if (!observation_.event) {
      observation_ = std::move(item);
      if (sync_worker_) xTaskNotifyGive(sync_worker_);
    }
  }
}

void WebClock::observe_alarm(bool daily) {
  const auto sources = alarm_sources(daily);
  if (sources.active() && !alarm_.session.active && alarm_.session.id.empty() && has_phone_alarms() &&
      private_sync_allowed() && snapshot_ && !snapshot_->event_scope.empty() && alarm_lease_.active(millis())) {
    char id[33];
    snprintf(id, sizeof(id), "%08x%08x%08x%08x", unsigned(esp_random()), unsigned(esp_random()),
             unsigned(esp_random()), unsigned(esp_random()));
    alarm_.session.id = id;
  }
  if (const char *event = alarm_.observe(sources, millis())) {
    record_observation_(event);
    if (!sources.active()) alarm_.session = {};
  }
}

void WebClock::dismiss_alarm() {
  if (alarm_.session.finish()) {
    record_observation_("alarm_dismissed");
    alarm_.session = {};
  }
}

void WebClock::snooze_alarm(uint8_t minutes, const DeskAlarm *daily, uint32_t duration) {
  if (!DeskSnooze::valid(minutes) || (!daily && !is_ringing())) return;
  const auto tick = millis();
  uint8_t mask = 0;
#ifdef USE_WEBCLOCK_MUSE
  mask = local_alarms.rings.snooze(tick, minutes);
#endif
  if (alarm_.session.finish()) record_observation_("alarm_snoozed", minutes);
  alarm_.defer(active_rings_, daily, duration, tick, minutes, mask);
  stop();
  ring_level_ = 0;
}

bool WebClock::resume_daily(const DeskAlarm &daily, int minute, uint32_t &duration) {
  if (!alarm_.snooze.daily_delay || !alarm_.snooze.take(daily, !alarms_muted_ && daily_alarm_allowed(daily, minute), millis()))
    return false;
  if (!alarm_.session.active && alarm_.session.id.empty() && !ringing_) alarm_.session = alarm_.snooze.daily_session;
  duration = alarm_.snooze.duration;
  return true;
}

bool WebClock::sync_phone_alarms_(bool &reported) {
  // A concurrent edit between GET and ACK invalidates the offer. Re-fetch
  // once so unrelated edits do not cancel an active ring or a future snooze.
  return refresh_alarm_offer([&] {
    return private_sync_allowed() ? fetch_phone_alarms_(reported) : AlarmFetch::Failed;
  }, [&] {
    last_alarm_data_.clear();
    publish_(nullptr, false);
  });
}

AlarmFetch WebClock::fetch_phone_alarms_(bool &reported) {
  const auto url = server_url_ + "/api/v2/device/alarm-sync";
  AlarmLease lease;
  lease.started = millis();
  auto response = request(url, display_token_, server_ca_);
  lease.received = millis();
  auto doc = parse(response);
  if (check_access_error_(response.status, doc)) return AlarmFetch::Failed;
  if (response.status == 401 || response.status == 403 || response.status == 404 || response.status == 409) {
    publish_(nullptr, false);
    reported = false;
    return AlarmFetch::Failed;
  }
  if (response.status != 200) return AlarmFetch::Failed;
  Snapshot snapshot;
  if (doc.overflowed() || !decode_managed_alarms(doc.as<JsonObjectConst>(), snapshot, lease) ||
      !lease.active(lease.received)) {
    publish_(nullptr, false);
    reported = false;
    return AlarmFetch::Failed;
  }
  if (!private_sync_allowed()) return AlarmFetch::Failed;
  last_alarm_data_.clear();
  retained_daily_id_.clear();
  last_alarm_data_["revision"] = snapshot.schedule_revision;
  last_alarm_data_["issued_at"] = lease.server_ms;
  last_alarm_data_["expires_at"] = lease.server_ms + lease.duration - uint32_t(lease.received - lease.started);
  last_alarm_data_["schedules"].set(doc["schedules"]);
  if (doc["daily_alarm"] == 1) daily_sync_ = true;
  const bool ready = publish_(&snapshot, true, lease);
  const auto report = doc["report"].as<JsonObjectConst>();
  if (reported && report["revision"] == snapshot.schedule_revision &&
      report["clock_ready"].is<bool>() && report["clock_ready"].as<bool>() == ready) return ready ? AlarmFetch::Ready : AlarmFetch::Applied;

  nvs_handle_t handle;
  if (!open_store(handle)) return AlarmFetch::Applied;
  uint64_t sequence = 0;
  auto error = nvs_get_u64(handle, "alarm_ack_seq", &sequence);
  sequence = std::max(sequence, report["sequence"] | uint64_t{0}) + 1;
  if ((error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND) && sequence && sequence <= 9007199254740991ULL) {
    error = nvs_set_u64(handle, "alarm_ack_seq", sequence);
    if (error == ESP_OK) error = nvs_commit(handle);
  } else error = ESP_FAIL;
  nvs_close(handle);
  if (error != ESP_OK || !lease.active(millis())) return AlarmFetch::Applied;
  const auto body = json::build_json([&](JsonObject root) {
    root["revision"] = snapshot.schedule_revision;
    root["lease_token"] = doc["lease_token"];
    root["sequence"] = sequence;
    root["clock_ready"] = ready;
  });
  if (!private_sync_allowed()) return AlarmFetch::Failed;
  response = request(url, display_token_, server_ca_, std::string_view(body.data(), body.size()));
  auto ack = parse(response);
  if (check_access_error_(response.status, ack)) return AlarmFetch::Failed;
  reported = response.status == 200;
  if (response.status == 409) last_alarm_data_.clear();
  if (response.status == 409 && ack["code"] == "alarm_snapshot_changed") {
    return AlarmFetch::Changed;
  }
  if (response.status == 401 || response.status == 403 || response.status == 409) {
    publish_(nullptr, false);
    return AlarmFetch::Failed;
  }
  return reported && ready ? AlarmFetch::Ready : AlarmFetch::Applied;
}

bool WebClock::report_phone_status_(std::string &pending_sync, bool synced, bool &named) {
  const auto body = json::build_json([&](JsonObject root) {
    if (!named) root["name"] = device_name_;
    root["device_type"] = rlcd_display_ ? "rlcd" : "ee04";
    if (synced && !pending_sync.empty()) root["acknowledged_commands"].to<JsonArray>().add(pending_sync);
  });
  if (!private_sync_allowed()) return false;
  auto response = request(server_url_ + "/api/v2/device/status", display_token_, server_ca_,
                          std::string_view(body.data(), body.size()));
  auto doc = parse(response);
  if (check_access_error_(response.status, doc)) return false;
  if (response.status == 401 || response.status == 403 || response.status == 409) {
    publish_(nullptr, false);
    access_refused_ |= response.status == 401 || response.status == 403;
    pending_sync.clear();
    named = false;
  }
  if (response.status != 200) return false;
  named = true;
  pending_sync.clear();
  for (auto command : doc["commands"].as<JsonArrayConst>()) {
    if (command["action"] == "sync" && identifier(command["id"], 64)) {
      pending_sync = command["id"].as<std::string>();
      break;
    }
  }
  return true;
}

#ifdef USE_WEBCLOCK_MUSE
void WebClock::sync_local_alarms_() {
  if (!rlcd_display_ || !voice_paired() || !private_sync_allowed()) return;
  auto sent = local_alarms.snapshot();
  if (!sent) return;
  JsonDocument data;
  if (sent->scope.empty()) data["changes"].to<JsonArray>(); // Discover before the first upload.
  else sent->changes(data);
  std::string payload;
  if (data.overflowed() || serializeJson(data, payload) != measureJson(data)) return;
  const auto origins = sent->origin_codes();
  const auto response = request(server_url_ + "/api/v2/device/local-alarms", display_token_, server_ca_, payload,
                                "", HTTP_METHOD_POST, false, false, "application/json", 5000, nullptr, 8192, nullptr, origins.c_str());
  auto doc = parse(response);
  if (check_access_error_(response.status, doc) || !private_sync_allowed()) return;
  if (response.status == 200) local_alarms.deliver(std::move(sent), std::move(doc));
}
#endif

void WebClock::sync_desk_daily_() {
  DeskJournal journal;
  // Legacy USB program tokens and display enrollments can have independent decisions.
  if (control_paused_) {
    const auto probe = request(control_server_() + "/api/v1/control/identity", control_token_,
        control_server_() == server_url_ ? std::string_view(server_ca_) : std::string_view());
    if (probe.status == 200 && parse(probe)["client"]["id"].is<const char *>()) control_paused_ = false;
  }
  if (daily_sync_allowed() && daily_sync_ && desk_out_ && desk_in_ && xQueuePeek(desk_out_, &journal, 0)) {
    const bool native = control_token_.empty();
    const std::string device = native ? "" : device_id_;
    auto end = journal.pending.begin() + journal.count;
    auto queued = std::find_if(journal.pending.begin(), end, [&](const DeskOperation &op) {
      return op.binding == journal.alarm.binding;
    });
    const uint32_t generation = queued == end ? journal.alarm.generation : queued->generation;
    if (generation != mirror_generation_) {
      mirror_generation_ = generation;
      mirror_id_.clear();
    }
    auto call = [&](const char *method, const std::string &path, const JsonDocument &data, JsonDocument &doc) {
      if (!daily_sync_allowed()) return 403;
      std::string body;
      if (strcmp(method, "GET") != 0) serializeJson(data, body);
      const auto url = native ? server_url_ + "/api/v2/device" : control_server_() + "/api/v1/control";
      auto response = request(url + path, native ? display_token_ : control_token_,
                              native || control_server_() == server_url_ ? std::string_view(server_ca_) : std::string_view(), body, "",
                              strcmp(method, "PATCH") == 0 ? HTTP_METHOD_PATCH : HTTP_METHOD_POST);
      doc = parse(response);
      if (native) check_access_error_(response.status, doc);
      else if (response.status == 401 || response.status == 403) control_paused_ = true;
      return response.status;
    };
    DeskSyncAck ack;
    ack.poll.sent = journal.alarm;
    ack.sequence = journal.sequence;
    const auto now = clock_->utcnow();
    const bool synced = queued != end
        ? send_desk_operations(journal, generation, device, mirror_id_, ack, call)
        : sync_daily(ack.poll, device, mirror_id_, now.is_valid() ? now.timestamp / 60 : 0, call, false);
    if (synced && daily_sync_allowed()) {
      if (native && !ack.through && ack.poll.remote.value >= 0) {
        retained_daily_id_ = mirror_id_;
        retained_daily_ = ack.poll;
      } else {
        retained_daily_id_.clear();
      }
      xQueueOverwrite(desk_in_, &ack);
    }
  }
}

bool WebClock::sync_desk_(uint32_t agenda) {
  if (!ticker_in_ || !private_sync_allowed()) return false;
  const bool managed = !display_token_.empty();
  const uint32_t started = millis();
  auto url = server_url_ + (managed ? "/api/v2/device/display" : "/api/status");
  size_t capacity = MAX_RESPONSE;
  if (rlcd_display_) {
    url += "?week=1&month=1";
    if (agenda && voice_paired()) {
      url += "&agenda=" + std::to_string(agenda);
      // Preserve the ticker budget even for JSON-escaped surrogate pairs in every agenda row.
      capacity += 128 + DeskAgenda::batch * (96 * 12 + 128);
    }
  }
  auto fetch = [&] {
    return request(url, display_token_, server_ca_, "", "", HTTP_METHOD_GET, /*event_kinds=*/true,
                   false, "application/json", 5000, nullptr, capacity);
  };
  auto response = fetch();
  auto doc = parse(response);
  // Content changed during snapshot assembly. Do not display the raced
  // result or treat it as a deletion. A second scope conflict fails closed.
  if (response.status == 409 && doc["code"] == "display_scope_changed" && private_sync_allowed()) {
    response = fetch();
    doc = parse(response);
  }
  const uint32_t received_at = millis();
  if (check_access_error_(response.status, doc) || !private_sync_allowed()) return false;
  // A failed connection must neither erase a live lease nor extend it.
  if (!access_refused_ && retry_display(response.status, doc)) return false;
  auto content = std::make_unique<DeskTicker>();
  uint32_t lifetime = 0;
  if (!access_refused_ && response.status == 200)
    lifetime = ticker_lines(doc, managed, *content, rlcd_display_, link_.freshness_seconds() * 1000);
  const auto server_time = lifetime && has_desk_time_source() ? desk_server_time(doc) : 0;
  if (managed && lifetime && (retention_policy_.owner.empty() ||
      (doc["identity"]["owner_id"] == retention_policy_.owner && doc["identity"]["device_id"] == retention_policy_.device))) {
    auto private_display = private_retention_display(doc);
    have_private_display_ = ticker_lines(private_display, false, last_private_display_, true);
    const int duration = doc["settings"]["message_duration"] | 0;
    const auto transition = doc["settings"]["message_transition"];
    have_private_display_prefs_ = (duration >= 1 && duration <= 300) ||
                                  transition == "left" || transition == "up" || transition == "fade";
  } else if (response.status == 200 || access_refused_) {
    last_private_display_ = {};
    have_private_display_ = false;
  }
  queue_ticker_(std::move(content), started + lifetime, server_time, received_at);
  return lifetime > 0;
}
#endif

void WebClock::sync_task_() {
  auto bundle = load_bundle();
  Snapshot saved;
  bool blocked = true;
  const bool known_revocation = storage_ready_ && revoked(blocked);
  bool have = known_revocation && !blocked && bundle["scope"].as<std::string>() == scope_ && decode(bundle.as<JsonObjectConst>(), saved);
  // Boot must contact this server before enabling cached alarms. This also
  // prevents failed revocation-marker writes from reviving old data on reboot.
  if (!have) bundle = empty_json();
  bool registered = false, force = true, active = false;
  std::string config_etag;
  std::vector<std::string> pending;
  uint32_t retry_ms = 5000;
  auto call = [&](const char *path, const std::string &body = "", const std::string &etag = "") {
    return request(server_url_ + "/api/v1/device/" + path, api_token_, {}, body, etag);
  };
  auto revoke = [&]() {
    bool flag = true;
    if (!revoked(flag, true)) ESP_LOGE(TAG, "Cannot persist authentication failure");
    publish_(nullptr, false);
    have = false;
    active = false;
    bundle = empty_json();
    config_etag.clear();
    pending.clear();
    registered = false;
    ESP_LOGW(TAG, "Authentication refused; cached alarms disabled");
  };
#ifdef USE_WEBCLOCK_DESK
  bool phone_reported = false, phone_named = false;
  DeskPollPlan plan;
  uint32_t last_status = millis() - 60000;
  std::string pending_sync;
  if (!retention_scope_.empty() && storage_ready_) {
    auto saved_retention = load_bundle(RETENTION_KEY);
    if (restore_desk_retention(saved_retention, retention_scope_, retention_policy_)) {
      retention_supported_ = true;
      retained_cache_ = std::move(saved_retention);
      // A failed narrowing write may have left a stale copy. Only a revocation is safe before revalidation.
      if (retention_policy_.state == DeskAccess::Revoked) apply_retention_(retention_policy_, false, 0);
    }
  }
#endif
  while (true) {
#ifdef USE_WEBCLOCK_DESK
    if (phone_pair_state() == PhonePairState::Unpaired || phone_pair_state() == PhonePairState::UnpairedByServer ||
        phone_pair_state() == PhonePairState::UnpairedLocally) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      continue;
    }
    const auto unpair = unpair_requested_.exchange(UnpairRequest::None);
    if (unpair != UnpairRequest::None) {
      phone_pair_state_ = unpair_server_(false, unpair == UnpairRequest::LocalOnly);
      continue;
    }
#endif
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || !storage_ready_) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)); continue; }
#ifdef USE_WEBCLOCK_DESK
    access_refused_ = false;
    const auto cycle_started = millis();
    if (!retention_scope_.empty()) {
      if (retention_notice_) desk_access_ = DeskAccess::Checking;
      refresh_retention_(phone_reported, phone_named, pending_sync);
      if (!private_sync_allowed() || phone_pair_state() == PhonePairState::UnpairedByServer) {
        requested_jobs_.fetch_or(DeskRequest::All);
        if (!control_token_.empty() && phone_pair_state() != PhonePairState::UnpairedByServer) sync_desk_daily_();
        const bool acknowledged = !acknowledged_retention_.empty() && desk_access_.load() == DeskAccess::Paused;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(acknowledged ? 30000 : 5000));
        continue;
      }
    }
    const bool legacy = subscribe_legacy_schedules(usb_desk_only_, !display_token_.empty());
    const bool scheduled = rlcd_display_ && (has_phone_alarms() || daily_sync_ || legacy);
    const bool paired = voice_paired();
    const auto jobs = requested_jobs_.exchange(0);
    // Other boards retain the existing whole-cycle polling behaviour.
    auto work = plan.due(cycle_started, scheduled && !link_.restricted() ? jobs : DeskRequest::All, paired);
    if (!scheduled && millis() - last_status < DeskPollPlan::STATUS_MS) work.status = DeskJob::Skip;
    if (rlcd_display_ && has_phone_alarms()) send_observation_();
    if (!private_sync_allowed()) continue;
    bool alarms_synced = !has_phone_alarms();
    if (paired) {
      const bool synced = work.alarms && has_phone_alarms() && sync_phone_alarms_(phone_reported);
      alarms_synced |= synced;
      if (!private_sync_allowed() || phone_pair_state() == PhonePairState::UnpairedByServer) continue;
      if (work.status || (synced && !pending_sync.empty())) {
        if (!work.status) work.status = DeskJob::Requested;
        const auto prior_command = pending_sync;
        const bool reported = report_phone_status_(pending_sync, synced, phone_named);
        last_status = millis();
        plan.status.finish(work.status, cycle_started, last_status, DeskPollPlan::STATUS_MS, reported, DeskPollPlan::STATUS_MS);
        if (prior_command != pending_sync && !pending_sync.empty()) {
          // A command requires a fresh alarm fetch before its acknowledgement.
          work.display = DeskJob::Requested;
          if (scheduled) request_sync(DeskRequest::Alarms);
        }
      }
      if (!private_sync_allowed() || phone_pair_state() == PhonePairState::UnpairedByServer) continue;
    }
    if (work.alarms) sync_desk_daily_();
    if (access_refused_) work.display = DeskJob::Requested;
    if (work.display) {
      const auto ticket = agenda_.requested.load();
      const bool display_synced = sync_desk_(AgendaSync::view(ticket));
      plan.display.finish(work.display, cycle_started, millis(), link_.interval() * 1000, display_synced, 300000);
      agenda_.finished = ticket;
      if (display_synced && have_private_display_ && private_sync_allowed() && retention_supported_)
        report_retention_();
    }
    if (!private_sync_allowed() || phone_pair_state() == PhonePairState::UnpairedByServer) continue;
#ifdef USE_WEBCLOCK_MUSE
    if (work.local) sync_local_alarms_();
    if (!private_sync_allowed() || phone_pair_state() == PhonePairState::UnpairedByServer) continue;
#endif
    const auto info_ticket = voice_info_requested_.load();
    if (info_ticket != voice_info_finished_ && voice_paired()) {
      const auto response = request(server_url_ + "/api/v2/device/voice?info=1", display_token_, server_ca_,
                                    "", "", HTTP_METHOD_GET, false, false, "application/json", 3500, nullptr, 1536);
      const auto doc = parse(response);
      observe_voice_error_(response.status, doc);
      voice_info_ = {};
      if (response.status == 200 && private_sync_allowed()) {
        size_t i = 0;
        for (const char *key : {"stt", "llm", "tts", "language", "stt_url", "llm_url", "tts_url"}) {
          const auto value = voice_string(doc[key]);
          if (value.size() <= (i < 4 ? 64u : 272u) && std::all_of(value.begin(), value.end(), [](char c) { return c >= 32 && c < 127; }))
            voice_info_[i] = value;
          ++i;
        }
      }
      voice_info_finished_ = info_ticket;
      if (!private_sync_allowed()) continue;
    }
    if (!legacy || !scheduled)
      plan.alarms.finish(work.alarms, cycle_started, millis(), DeskPollPlan::ALARM_MS, alarms_synced, DeskPollPlan::ALARM_MS);
    auto desk_wait = [&]() {
      const bool healthy = !plan.alarms.retry.failures && !plan.display.retry.failures;
      // Status, BLE and voice notifications alone do not prove a
      // successful display or alarm fetch. Preserve the last contact.
      const auto retry = link_.finish(healthy, access_refused_, esp_timer_get_time() / 1000000,
                                      work.display || work.alarms);
      ESP_LOGD(TAG, "Sync jobs=%u display=%u/%u alarm=%u/%u status=%u/%u local=%d",
               unsigned(jobs), unsigned(plan.display.runs), unsigned(plan.display.last),
               unsigned(plan.alarms.runs), unsigned(plan.alarms.last),
               unsigned(plan.status.runs), unsigned(plan.status.last), int(work.local));
      return scheduled && !link_.restricted() ? plan.wait_ms(millis(), paired) : retry;
    };
    if (!legacy || !work.alarms) {
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(desk_wait() + esp_random() % 1000));
      continue;
    }
#endif
    bool ok = false, denied = false, synced = false;
    if (!registered) {
      std::string payload = json::build_json([&](JsonObject root) { root["id"] = device_id_; root["name"] = device_name_; });
      auto response = call("register", payload);
      registered = response.status == 201;
      denied = response.status == 401 || response.status == 403;
    }
    if (registered && !denied) {
      auto response = call("config", "", have && !force ? config_etag : "");
      denied = response.status == 401 || response.status == 403;
      if (response.status == 304 && have && active) { ok = synced = true; }
      else if (response.status == 200) {
        auto config = parse(response);
        if (valid_config(config.as<JsonObjectConst>())) {
          auto candidate = empty_json();
          candidate["scope"] = scope_;
          candidate["config"].set(config.as<JsonObjectConst>());
          bool downloaded = true;
          for (const char *resource : {"schedules", "holidays"}) {
            const char *field = strcmp(resource, "schedules") == 0 ? "schedule_revision" : "holiday_revision";
            if (have && bundle[resource]["revision"].as<std::string>() == config[field].as<std::string>()) {
              candidate[resource].set(bundle[resource]);
              continue;
            }
            auto data = call(resource);
            denied = data.status == 401 || data.status == 403;
            if (data.status != 200) { downloaded = false; break; }
            auto document = parse(data);
            if (document.isNull() || document.overflowed() || document["revision"].as<std::string>() != config[field].as<std::string>()) { downloaded = false; break; }
            candidate[resource].set(document.as<JsonObjectConst>());
          }
          Snapshot next;
          if (downloaded && !candidate.overflowed() && decode(candidate.as<JsonObjectConst>(), next)) {
            auto final_response = call("config");
            denied = final_response.status == 401 || final_response.status == 403;
            auto final_config = parse(final_response);
            if (final_response.status == 200 && same_config(config.as<JsonObjectConst>(), final_config.as<JsonObjectConst>())) {
              const bool changed = !have || !same_config(bundle["config"].as<JsonObjectConst>(), config.as<JsonObjectConst>());
              if (!changed || save_bundle(candidate)) {
                bool flag = false;
                if (revoked(flag, true)) {
                  saved = std::move(next);
                  bundle = std::move(candidate);
                  if (changed || !active) publish_(&saved, true);
                  active = true;
                  have = ok = synced = true;
                  config_etag = final_response.etag;
                  ESP_LOGD(TAG, "Synchronized %u records", static_cast<unsigned>(saved.schedules.size()));
                }
              }
            }
          }
        }
      }
      if (!denied) {
        std::string payload = json::build_json([&](JsonObject root) {
          root["id"] = device_id_;
#ifdef CONFIG_IDF_TARGET_ESP32S3
          root["firmware"] = "0.1.0-s3";
#else
          root["firmware"] = "0.1.0-" CONFIG_IDF_TARGET;
#endif
          if (have && active) {
            root["config_revision"] = saved.config_revision;
            root["schedule_revision"] = saved.schedule_revision;
            root["holiday_revision"] = saved.holiday_revision;
          }
          if (synced) { auto acks = root["acknowledged_commands"].to<JsonArray>(); for (const auto &id : pending) acks.add(id); }
        });
        auto status = call("status", payload);
        denied = status.status == 401 || status.status == 403;
        if (status.status == 404) registered = false;
        auto report = parse(status);
        if (status.status == 200 && report["commands"].is<JsonArray>()) {
          std::vector<std::string> commands;
          for (JsonObjectConst command : report["commands"].as<JsonArrayConst>()) {
            if (command["action"].as<std::string>() == "sync" && identifier(command["id"], 64)) commands.push_back(command["id"].as<std::string>());
          }
          if (commands.size() <= 100) pending = std::move(commands);
        } else ok = false;
      }
    }
    if (denied) revoke();
    force = !pending.empty() || !have;
    if (ok && !denied) retry_ms = 5000;
    else { ESP_LOGW(TAG, "Sync incomplete; retaining the previous valid snapshot where authorized"); retry_ms = std::min(retry_ms * 2, uint32_t(300000)); }
    uint32_t delay_ms = ok && !denied ? (force ? 1000 : 30000) : retry_ms;
#ifdef USE_WEBCLOCK_DESK
    if (scheduled) {
      plan.alarms.finish(work.alarms, cycle_started, millis(), force ? 1000u : DeskPollPlan::ALARM_MS,
                         ok && !denied, DeskPollPlan::ALARM_MS);
      delay_ms = desk_wait();
    } else {
      if (ok && !denied && !force) delay_ms = link_.interval() * 1000;
      delay_ms = std::min(delay_ms, desk_wait());
    }
#endif
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(delay_ms + (esp_random() % 1000)));
  }
}

namespace {
// Original seven-segment drawing: no remote font downloads or font redistribution.
void digit(display::Display &d, int value, int x, int y, int w, int h, int t) {
  static constexpr uint8_t SEG[] = {0x3f,0x06,0x5b,0x4f,0x66,0x6d,0x7d,0x07,0x7f,0x6f};
  const uint8_t mask = value >= 0 && value <= 9 ? SEG[value] : 0x40;
  const int half = h / 2;
  if (mask & 1) d.filled_rectangle(x+t,y,w-2*t,t);
  if (mask & 2) d.filled_rectangle(x+w-t,y+t,t,half-t);
  if (mask & 4) d.filled_rectangle(x+w-t,y+half,t,half-t);
  if (mask & 8) d.filled_rectangle(x+t,y+h-t,w-2*t,t);
  if (mask & 16) d.filled_rectangle(x,y+half,t,half-t);
  if (mask & 32) d.filled_rectangle(x,y+t,t,half-t);
  if (mask & 64) d.filled_rectangle(x+t,y+half-t/2,w-2*t,t);
}
}
void WebClock::draw(display::Display &screen) {
  const auto now = clock_->now();
  const bool valid = now.is_valid();
  const int values[] = {valid ? now.hour/10 : -1,valid ? now.hour%10 : -1,valid ? now.minute/10 : -1,valid ? now.minute%10 : -1};
  const int positions[] = {8,33,72,97};
  for (int i=0;i<4;i++) digit(screen,values[i],positions[i],5,22,38,3);
  screen.filled_rectangle(61,16,4,4);
  screen.filled_rectangle(61,30,4,4);
  if (valid) {
    int date[] = {now.year/1000,(now.year/100)%10,(now.year/10)%10,now.year%10,now.month/10,now.month%10,now.day_of_month/10,now.day_of_month%10};
    for (int i=0;i<8;i++) digit(screen,date[i],8+i*9+(i>=4?3:0)+(i>=6?3:0),51,6,10,1);
    screen.line(44,56,46,56);
    screen.line(65,56,67,56);
    digit(screen,now.day_of_week==1 ? 7 : now.day_of_week-1,99,51,6,10,1);
    digit(screen,now.second/10,111,51,6,10,1);
    digit(screen,now.second%10,119,51,6,10,1);
  }
  if (ringing_) screen.rectangle(0,0,128,64);
}
}  // namespace esphome::webclock
