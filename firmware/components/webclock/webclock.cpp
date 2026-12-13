#include "webclock.h"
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
  std::string etag, content_type;
};
struct VoiceHeaders {
  const char *actions;
  const char *id{nullptr};
  const char *sounds{nullptr};
  const char *language{nullptr};
};
esp_err_t receive(esp_http_client_event_t *event) {
  auto &r = *static_cast<Response *>(event->user_data);
  if (event->event_id == HTTP_EVENT_ON_HEADER) {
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
Response request(const std::string &url, const std::string &token, std::string_view ca,
                 std::string_view body = "", const std::string &etag = "",
                 esp_http_client_method_t method = HTTP_METHOD_POST, bool event_kinds = false,
                 bool native_pairing = false, const char *content_type = "application/json", int timeout_ms = 5000,
                 const VoiceHeaders *voice = nullptr, size_t capacity = MAX_RESPONSE) {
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
  esp_http_client_set_header(client, "Accept", "application/json");
  if (event_kinds) esp_http_client_set_header(client, "X-WebClock-Event-Kinds", "1");
  if (native_pairing) esp_http_client_set_header(client, "X-WebClock-Client", "native-v1");
  if (!etag.empty()) esp_http_client_set_header(client, "If-None-Match", etag.c_str());
  if (voice) {
    if (voice->actions) esp_http_client_set_header(client, "X-WebClock-Actions", voice->actions);
    if (voice->id) esp_http_client_set_header(client, "X-WebClock-Voice-Id", voice->id);
    if (voice->sounds && *voice->sounds) esp_http_client_set_header(client, "X-WebClock-Sound", voice->sounds);
    if (voice->language) esp_http_client_set_header(client, "X-WebClock-Voice-Language", voice->language);
  }
  if (!body.empty()) {
    esp_http_client_set_method(client, method);
    esp_http_client_set_header(client, "Content-Type", content_type);
    esp_http_client_set_post_field(client, body.data(), body.size());
  }
  const auto error = esp_http_client_perform(client);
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
JsonDocument load_bundle() {
  nvs_handle_t handle;
  if (!open_store(handle)) return empty_json();
  size_t size = 0;
  auto error = nvs_get_blob(handle, "snapshot", nullptr, &size);
  Buffer data;
  if (error == ESP_OK && size > 0 && size <= MAX_CACHE) {
    data = buffer(size);
    if (data) error = nvs_get_blob(handle, "snapshot", data.get(), &size);
  }
  nvs_close(handle);
  return error == ESP_OK && data ? json::parse_json(data.get(), size) : empty_json();
}
bool save_bundle(const JsonDocument &bundle) {
  const size_t size = measureJson(bundle);
  if (size == 0 || size > MAX_CACHE || bundle.overflowed()) return false;
  auto data = buffer(size + 1);
  if (!data || serializeJson(bundle, data.get(), size + 1) != size) return false;
  nvs_handle_t handle;
  if (!open_store(handle)) return false;
  auto error = nvs_set_blob(handle, "snapshot", data.get(), size);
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
    alarm_pref_scope_ = fingerprint(server_url_, display_token_.empty() ? api_token_ : display_token_);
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
    nvs_close(handle);
  }
#ifdef USE_WEBCLOCK_DESK
  daily_sync_ = !control_token_.empty();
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
bool WebClock::publish_(const Snapshot *snapshot, bool authorized, AlarmLease lease) {
  Update update{snapshot ? new Snapshot(*snapshot) : nullptr, authorized, lease};
#ifdef USE_WEBCLOCK_DESK
  if (update.snapshot && !lease.duration && !mirror_id_.empty()) {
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
bool WebClock::record_fire_(int64_t stamp) {
  nvs_handle_t handle;
  if (!storage_ready_ || !open_store(handle)) return false;
  auto error = nvs_set_i64(handle, "last_fired", stamp);
  if (error == ESP_OK) error = nvs_commit(handle);
  nvs_close(handle);
  return error == ESP_OK;
}
void WebClock::stop() { active_rings_.clear(); ringing_ = false; if (buzzer_) buzzer_->set_level(0); output_level_ = 0; }
void WebClock::loop() {
  Update update;
  const bool updated = updates_ && xQueueReceive(updates_, &update, 0) == pdTRUE;
  const uint32_t tick = millis();
  const auto now = clock_->utcnow();
  if (updated) {
#ifdef USE_WEBCLOCK_DESK
    if ((rlcd_display_ || has_phone_alarms()) && (!snapshot_ || !update.snapshot ||
        snapshot_->schedule_revision != update.snapshot->schedule_revision ||
        snapshot_->holiday_revision != update.snapshot->holiday_revision)) alarm_page_dirty_ = true;
#endif
    snapshot_.reset(update.snapshot);
    authorized_ = update.authorized;
    alarm_lease_ = update.lease;
#ifdef USE_WEBCLOCK_DESK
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
  const bool ready = authorized_ && now.is_valid() && (!leased || alarm_lease_.clock_ready(tick, now.timestamp));
#ifdef USE_WEBCLOCK_DESK
  if (ready != remote_alarms_ready_) {
    remote_alarms_ready_ = ready;
    alarm_page_dirty_ = true;
  }
#endif
  if (ringing_ && (updated || (leased && !ready))) {
    active_rings_.reconcile(ready ? snapshot_.get() : nullptr, leased);
  }
  if (updated) xQueueSend(applied_, &ready, 0);
  bool can_ring = ready;
#ifdef USE_WEBCLOCK_DESK
  can_ring = can_ring && !alarms_muted_;
#endif
  if (can_ring && snapshot_) {
    const int64_t stamp_now = leased ? (alarm_lease_.server_ms + uint32_t(tick - alarm_lease_.received)) / 1000
                                     : now.timestamp;
    int alarm_window = DEFAULT_ALARM_WINDOW;
#ifdef USE_WEBCLOCK_DESK
    if (rlcd_display_) alarm_window = 60;
#endif
    const auto ring = due(*snapshot_, stamp_now, last_fired_, alarm_window);
    if (ring.due && (!leased || ring.volume)) {
      const int64_t stamp = stamp_now / 60 * 60;
      if (record_fire_(stamp)) {
        last_fired_ = stamp;
        active_rings_.start(*snapshot_, stamp, tick, leased);
        ring_started_ = tick;
#ifdef USE_WEBCLOCK_DESK
        server_ring_late_ = stamp_now - stamp >= 55;
#endif
        ESP_LOGI(TAG, "Alarm started");
      } else {
        last_fired_ = stamp;  // Avoid retrying a failed flash write on every loop iteration.
        ESP_LOGE(TAG, "Cannot persist alarm deduplication marker; occurrence not played");
      }
    }
  }
  ring_level_ = volume_limit_ * active_rings_.expire(tick) / 100.0f;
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
    if (arguments.size() != 1 || sound == voice_sounds.end() || !sounding) return reply;
    command.sound = static_cast<VoiceSound>(sound - voice_sounds.begin());
  } else if (command.tool == VoiceTool::Clock) {
    if (arguments.size() != 1 || !arguments["pcm_b64"].is<const char *>() || sounding) return reply;
    reply.pcm = decode_voice_pcm(arguments["pcm_b64"].as<JsonString>());
  } else if (command.verb == VoiceVerb::ShowPage) {
    const auto page = voice_string(arguments["page"]);
    const auto target = std::find(voice_pages.begin(), voice_pages.end(), page);
    if (arguments.size() != 1 || target == voice_pages.end()) return reply;
    command.page = static_cast<VoicePage>(target - voice_pages.begin());
  } else if (remote || arguments.size()) {
    const auto seconds = arguments["duration_seconds"];
    if (command.tool != VoiceTool::Timer || command.verb != VoiceVerb::Start || arguments.size() != 1 ||
        !seconds.is<int>() || seconds.as<int>() < 1 || seconds.as<int>() > voice_timer_max_seconds) return reply;
    command.seconds = seconds.as<uint16_t>();
  }
  std::copy(id.begin(), id.end(), command.id.begin());
  reply.command = command;
  return reply;
}
}  // namespace

VoiceReply WebClock::upload_voice(std::string_view wav, const char *sounds, const char *language) const {
  if (!voice_paired()) return {.status = 401};
  const auto url = server_url_ + "/api/v2/device/voice";
  char voice_id[33];
  uint32_t random[4];
  esp_fill_random(random, sizeof(random));
  snprintf(voice_id, sizeof(voice_id), "%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32,
           random[0], random[1], random[2], random[3]);
  static const auto actions = voice_manifest();
  const VoiceHeaders headers{actions.c_str(), voice_id, sounds, language};
  const auto ready = request(url, display_token_, server_ca_, "", "", HTTP_METHOD_GET, false, false, "application/json", 2500, &headers, 2048);
  if (ready.status != 200) return {.status = ready.status};
  const bool supports_actions = parse(ready)["action_protocol"] == 1;
  const VoiceHeaders language_header{.language = language};
  const auto response = request(url, display_token_, server_ca_, wav, "", HTTP_METHOD_POST,
                                false, false, "audio/wav", *sounds ? 8000 : 50'000,
                                supports_actions ? &headers : &language_header);
  return supports_actions ? decode_voice_reply(response, voice_id, *sounds) : VoiceReply{.status = response.status};
}

VoiceReply WebClock::poll_voice() const {
  if (!voice_paired()) return {.status = 401};
  const VoiceHeaders headers{remote_voice_manifest};
  const auto response = request(server_url_ + "/api/v2/device/voice/pending", display_token_, server_ca_, "", "",
                                HTTP_METHOD_GET, false, false, "application/json", 15'000, &headers, 2048);
  return decode_voice_reply(response, {}, false);
}

VoiceFeedback WebClock::fetch_voice_feedback(std::string_view id) const {
  if (!voice_paired() || !valid_voice_id(id)) return {.status = 401};
  const auto response = request(server_url_ + "/api/v2/device/voice/feedback/" + std::string(id), display_token_, server_ca_, "", "",
                                HTTP_METHOD_GET, false, false, "application/json", 11'000);
  VoiceFeedback feedback{.status = response.status};
  if (feedback.status != 200) return feedback;
  const auto doc = parse(response);
  feedback.text = decode_voice_text(doc["text"]);
  if (feedback.text.front()) feedback.pcm = decode_voice_pcm(doc["pcm_b64"].as<JsonString>());
  return feedback;
}

void WebClock::report_voice_result(const VoiceCommand &command, const VoiceResult &result) const {
  if (!voice_paired()) return;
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
  request(server_url_ + "/api/v2/device/voice/result", display_token_, server_ca_, std::string_view(body.data(), body.size()), "", HTTP_METHOD_POST,
          false, false, "application/json", 2000);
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
  nvs_handle_t store;
  if (nvs_open("desk_usb", NVS_READWRITE, &store) != ESP_OK) return PhonePairState::Storage;
  const auto notify = [&]() {
    return request(server_url_ + "/api/v2/device/token/unpair", display_token_, server_ca_, "{}",
                   "", HTTP_METHOD_POST, false, true);
  };
  if (!local_only && !remote) {
    const auto response = notify();
    if (response.status != 200 || parse(response)["status"] != "unpaired") {
      nvs_close(store);
      return response.status == 404 ? PhonePairState::Server : PhonePairState::Network;
    }
  }
  auto error = nvs_erase_key(store, "phone_attempt");
  // Legacy control credentials may be shared. Forget the local copy, never revoke other clients.
  if (error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND) error = nvs_set_str(store, "profile", "unpaired");
  const bool saved = error == ESP_OK && nvs_commit(store) == ESP_OK;
  nvs_close(store);
  if (!saved) return PhonePairState::Storage;
  publish_(nullptr, false);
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
  return snapshot_ ? snapshot_->schedules : empty;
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

bool WebClock::set_alarms_muted(bool muted) {
  if (!save_alarm_mute_("all", muted)) return false;
  alarms_muted_ = muted;
  if (muted) stop();
  alarm_page_dirty_ = true;
  return true;
}

bool WebClock::toggle_remote_alarm(const std::string &id) {
  if (!snapshot_) return false;
  auto &rows = snapshot_->schedules;
  const auto row = std::find_if(rows.begin(), rows.end(), [&](const Schedule &item) { return item.id == id; });
  if (row == rows.end() || !row->enabled || row->silent || !row->volume) return false;
  const auto key = fingerprint(alarm_pref_scope_, id).substr(0, 15);
  if (!save_alarm_mute_(key.c_str(), !row->muted_on_device)) return false;
  row->muted_on_device = !row->muted_on_device;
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

bool WebClock::save_desk_alarm(DeskAlarm &state, int value, int skip, DeskEdit kind) {
  DeskJournal next = desk_journal_;
  const bool paired = daily_sync_ && binding_;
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
  if (!desk_loaded_) restore_desk_(state, legacy_value);
  if (desk_storage_ready_ && daily_sync_ && binding_ && desk_journal_.alarm.binding != binding_) {
    DeskJournal next = desk_journal_;
    next.alarm.binding = binding_;
    next.alarm.base = -1;
    next.alarm.generation = 0;
    next.alarm.base_skip = 0;
    // Preserve unsent operations from the old credential locally before changing owner.
    char prior[11];
    snprintf(prior, sizeof(prior), "dj%08lx", static_cast<unsigned long>(next.sequence));
    if (!next.count || persist_desk_(desk_journal_, prior)) {
      next.count = 0;
      if (next.save(next.alarm.value, next.alarm.skip, true) && persist_desk_(next)) desk_journal_ = next;
    }
  }
  DeskSyncAck ack;
  if (desk_in_ && xQueueReceive(desk_in_, &ack, 0)) {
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
      }
    }
  }
  state = desk_journal_.alarm;
  if (ring_override.minutes && (!daily_sync_ || !ring_override.applies(state))) ring_override = {};
  if (desk_out_ && desk_storage_ready_ && binding_ && state.binding == binding_)
    xQueueOverwrite(desk_out_, &desk_journal_);
  TickerUpdate incoming;
  if (ticker_in_ && xQueueReceive(ticker_in_, &incoming, 0)) {
    std::unique_ptr<DeskTicker> content(incoming.content);
    ticker_deadline_ = incoming.deadline;
    if (desk_time_handler_ && incoming.server_time && millis() - incoming.received_at < 5000)
      desk_time_handler_(incoming.server_time, incoming.received_at);
    if (int32_t(millis() - ticker_deadline_) >= 0) *content = {};
    if (!(ticker_ == *content)) {
      if (!ticker_.same_messages(*content)) ++reminder_revision_;
      ticker_ = std::move(*content);
      return true;
    }
  }
  if (ticker_.has_content() && int32_t(millis() - ticker_deadline_) >= 0) {
    if (!ticker_.messages.empty()) ++reminder_revision_;
    ticker_ = {};
    return true;
  }
  const bool alarm_changed = alarm_page_dirty_;
  alarm_page_dirty_ = false;
  return alarm_changed || before != state.value || previous_base != state.base || previous_skip != state.skip ||
         before_minutes != ring_override.minutes || previous_server_skip != server_skip.for_alarm(state);
}

bool WebClock::sync_phone_alarms_(bool &reported) {
  const auto url = server_url_ + "/api/v2/device/alarm-sync";
  AlarmLease lease;
  lease.started = millis();
  auto response = request(url, display_token_, server_ca_);
  lease.received = millis();
  access_refused_ = response.status == 401 || response.status == 403;
  if (response.status == 401 || response.status == 403 || response.status == 404 || response.status == 409) {
    publish_(nullptr, false);
    if (response.status == 403) handle_unpair_notice_(parse(response)["code"] | "");
    reported = false;
    return false;
  }
  if (response.status != 200) return false;
  auto doc = parse(response);
  Snapshot snapshot;
  if (doc.overflowed() || !decode_managed_alarms(doc.as<JsonObjectConst>(), snapshot, lease) ||
      !lease.active(lease.received)) {
    publish_(nullptr, false);
    reported = false;
    return false;
  }
  if (doc["daily_alarm"] == 1) daily_sync_ = true;
  const bool ready = publish_(&snapshot, true, lease);
  const auto report = doc["report"].as<JsonObjectConst>();
  if (reported && report["revision"] == snapshot.schedule_revision &&
      report["clock_ready"].is<bool>() && report["clock_ready"].as<bool>() == ready) return ready;

  nvs_handle_t handle;
  if (!open_store(handle)) return false;
  uint64_t sequence = 0;
  auto error = nvs_get_u64(handle, "alarm_ack_seq", &sequence);
  sequence = std::max(sequence, report["sequence"] | uint64_t{0}) + 1;
  if ((error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND) && sequence && sequence <= 9007199254740991ULL) {
    error = nvs_set_u64(handle, "alarm_ack_seq", sequence);
    if (error == ESP_OK) error = nvs_commit(handle);
  } else error = ESP_FAIL;
  nvs_close(handle);
  if (error != ESP_OK || !lease.active(millis())) return false;
  const auto body = json::build_json([&](JsonObject root) {
    root["revision"] = snapshot.schedule_revision;
    root["lease_token"] = doc["lease_token"];
    root["sequence"] = sequence;
    root["clock_ready"] = ready;
  });
  response = request(url, display_token_, server_ca_, std::string_view(body.data(), body.size()));
  reported = response.status == 200;
  access_refused_ = response.status == 401 || response.status == 403;
  if (response.status == 401 || response.status == 403 || response.status == 409) publish_(nullptr, false);
  return reported && ready;
}

void WebClock::report_phone_status_(std::string &pending_sync, bool synced, bool &named) {
  const auto body = json::build_json([&](JsonObject root) {
    if (!named) root["name"] = device_name_;
    root["device_type"] = rlcd_display_ ? "rlcd" : "ee04";
    if (synced && !pending_sync.empty()) root["acknowledged_commands"].to<JsonArray>().add(pending_sync);
  });
  auto response = request(server_url_ + "/api/v2/device/status", display_token_, server_ca_,
                          std::string_view(body.data(), body.size()));
  if (response.status == 401 || response.status == 403 || response.status == 409) {
    publish_(nullptr, false);
    access_refused_ |= response.status == 401 || response.status == 403;
    pending_sync.clear();
    named = false;
    if (response.status == 403) handle_unpair_notice_(parse(response)["code"] | "");
  }
  if (response.status != 200) return;
  named = true;
  pending_sync.clear();
  auto doc = parse(response);
  for (auto command : doc["commands"].as<JsonArrayConst>()) {
    if (command["action"] == "sync" && identifier(command["id"], 64)) {
      pending_sync = command["id"].as<std::string>();
      break;
    }
  }
}

bool WebClock::sync_desk_() {
  DeskJournal journal;
  if (daily_sync_ && desk_out_ && desk_in_ && xQueuePeek(desk_out_, &journal, 0)) {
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
      std::string body;
      if (strcmp(method, "GET") != 0) serializeJson(data, body);
      const auto url = native ? server_url_ + "/api/v2/device" : control_server_() + "/api/v1/control";
      auto response = request(url + path, native ? display_token_ : control_token_,
                              native || control_server_() == server_url_ ? std::string_view(server_ca_) : std::string_view(), body, "",
                              strcmp(method, "PATCH") == 0 ? HTTP_METHOD_PATCH : HTTP_METHOD_POST);
      doc = parse(response);
      return response.status;
    };
    DeskSyncAck ack;
    ack.poll.sent = journal.alarm;
    ack.sequence = journal.sequence;
    const auto now = clock_->utcnow();
    const bool synced = queued != end
        ? send_desk_operations(journal, generation, device, mirror_id_, ack, call)
        : sync_daily(ack.poll, device, mirror_id_, now.is_valid() ? now.timestamp / 60 : 0, call, false);
    if (synced) xQueueOverwrite(desk_in_, &ack);
  }
  if (!ticker_in_) return false;
  const bool managed = !display_token_.empty();
  const uint32_t started = millis();
  const auto url = server_url_ + (managed ? "/api/v2/device/display" : "/api/status");
  auto response = request(url + (rlcd_display_ ? "?week=1&month=1" : ""),
                          display_token_, server_ca_, "", "", HTTP_METHOD_GET, /*event_kinds=*/true);
  const uint32_t received_at = millis();
  access_refused_ |= response.status == 401 || response.status == 403;
  // A failed connection must neither erase a live lease nor extend it.
  if (!access_refused_ && (!response.status || response.status >= 500)) return false;
  auto doc = parse(response);
  auto content = std::make_unique<DeskTicker>();
  uint32_t lifetime = 0;
  if (!access_refused_ && response.status == 200) lifetime = ticker_lines(doc, managed, *content, rlcd_display_);
  const auto server_time = lifetime && has_desk_time_source() ? desk_server_time(doc) : 0;
  TickerUpdate update{content.get(), started + lifetime, received_at, server_time};
  if (xQueueSend(ticker_in_, &update, pdMS_TO_TICKS(100))) content.release();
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
  uint32_t last_status = millis() - 60000;
  std::string pending_sync;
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
    bool alarms_synced = !has_phone_alarms();
    if (voice_paired()) {
      const bool synced = has_phone_alarms() && sync_phone_alarms_(phone_reported);
      alarms_synced |= synced;
      if (phone_pair_state() == PhonePairState::UnpairedByServer) continue;
      if (millis() - last_status >= 60000 || (synced && !pending_sync.empty())) {
        report_phone_status_(pending_sync, synced, phone_named);
        last_status = millis();
      }
      if (phone_pair_state() == PhonePairState::UnpairedByServer) continue;
    }
    const bool display_synced = sync_desk_();
    const auto interval = link_.finish(display_synced && alarms_synced, access_refused_, esp_timer_get_time() / 1000000);
    if (!subscribe_legacy_schedules(usb_desk_only_, !display_token_.empty())) {
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(interval + esp_random() % 1000));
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
    delay_ms = std::min(delay_ms, interval);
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
