#pragma once

#include "esphome/components/webclock/webclock.h"
#include "esphome/components/captive_portal/dns_server_esp32_idf.h"
#include "esphome/components/wifi/wifi_component.h"
#include "ui_language.h"
#include <ArduinoJson.h>
#include <esp_http_server.h>
#include <esp_netif.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <esp_wifi_ap_get_sta_list.h>
#include <lwip/sockets.h>
#include <cctype>
#include "esphome/components/webclock/ble_settings.h"
#include "esphome/components/webclock/qr_packet.h"

#ifdef USE_WEBCLOCK_MUSE
#include "esphome/components/webclock/alarm_ble_protocol.h"
#include <mbedtls/platform_util.h>
#endif

namespace deskphone {
using esphome::webclock::PhonePairing;
using esphome::webclock::PhonePairState;
using esphome::webclock::WebClock;
namespace ble = esphome::webclock::ble;

inline const char *text(deskclock::Language lang, const char *en, const char *zh, const char *ja) {
  return lang == deskclock::Language::TraditionalChinese ? zh : lang == deskclock::Language::Japanese ? ja : en;
}

inline const char *title(deskclock::Language lang) {
  return deskclock::translate(lang, deskclock::Text::PhonePair);
}
inline const char *manual_title(deskclock::Language lang) {
  return text(lang, "Manual pairing", "手動配對", "手動ペアリング");
}

inline const char *unpair_title(deskclock::Language lang) {
  return deskclock::translate(lang, deskclock::Text::UnpairServer);
}

// HTTP renders a snapshot and stages one submission. Only the clock's confirm key applies it.
struct DeviceForm {
  std::string (*html)();
  bool (*read)(std::string_view);
  bool (*apply)();
  void (*clear)();
  bool (*upload)(httpd_req_t *, std::string_view) = nullptr;
  int (*writing)() = nullptr;
};

class Portal {
 public:
  enum Stage { Closed, Waiting, Closing, Review, UnpairConfirm, UnpairLocalConfirm, Connecting, Result,
               WifiApply, WifiConnecting, WifiResult, BleWaiting, BleResult, Writing };
  enum class PairingMode { Either, App, Manual };
  static constexpr char ssid[] = "WebClock-Pair";
  static constexpr char host[] = "192.168.4.1";
  Stage stage = Closed;
  PhonePairState result = PhonePairState::Idle;
  std::string password;

  bool active() const { return stage != Closed; }
  bool setting_wifi() const { return wifi_ && !bluetooth_; }
  bool setting_device() const { return form_.html != nullptr; }
  bool ble_review() const { return bluetooth_ && stage == Review && pairing_.url.empty(); }
#ifdef USE_WEBCLOCK_MUSE
  enum class AlarmAction { None, Enroll, Remove, Rebind };
  AlarmAction alarm_action() const { return alarm_action_; }
  std::string alarm_code() const { return {alarm_code_.data(), alarm_code_.size()}; }

  void review_alarm_action(AlarmAction action) {
    if (stage != BleWaiting) return;
    ble::close();
    password.clear();
    alarm_action_ = action;
    deadline_ = millis() + 120000;
    stage = Review;
  }
#endif
  bool manual_pairing() const { return pairing_mode_ == PairingMode::Manual; }
  const char *heading(deskclock::Language lang, const char *phone_title = nullptr) const {
    if (unpair_) return unpair_title(lang);
    if (bluetooth_) return deskclock::translate(lang, deskclock::Text::BleSetup);
    if (usb_) return deskclock::translate(lang, deskclock::Text::UsbPair);
    if (manual_pairing()) return manual_title(lang);
    return phone_title ? phone_title : title(lang);
  }
  bool offers_local_unpair() const {
    return stage == Result && unpair_ && (result == PhonePairState::Network || result == PhonePairState::Server);
  }
  const char *network_name() const {
    if (setting_device()) return "WebClock-RLCD";
    if (setting_wifi()) return "WebClock-Setup";
    return manual_pairing() ? "WebClock-Manual" : ssid;
  }
  void enable_captive() { captive_ = true; }
  static void enable_saved_wifi(esphome::wifi::WiFiComponent &wifi) {
    if (wifi.is_disabled()) ble::reload_wifi(wifi);
  }
  const char *address() const { return address_; }
  std::string review_wifi() const {
    return bluetooth_ && stage == Review ? next_wifi_.get_ssid().str() : "";
  }
  std::string review_url() const {
    if (!ble_review()) return pairing_.url.substr(review_offset_, 104);
    if (ble_alarm_ != ble::KEEP_ALARM) {
      char value[24];
      snprintf(value, sizeof(value), "%02u:%02u  %s", unsigned(ble_alarm_ % 1440 / 60),
               unsigned(ble_alarm_ % 60), ble_alarm_ >= 1440 ? "ON" : "OFF");
      return value;
    }
    if (!next_wifi_.get_ssid().empty()) return {};
    const time_t sample = ble_time_;
    struct tm local{};
    char time[32]{};
    if (localtime_r(&sample, &local)) strftime(time, sizeof(time), "%Y-%m-%d %H:%M", &local);
    return time;
  }
  bool review_has_more() const { return review_offset_ + 104 < pairing_.url.size(); }
  const char *review_hint(deskclock::Language lang) const {
    if (ble_review()) return text(lang, "● Save   × Back", "● 儲存   × 返回", "● 保存   × 戻る");
    return review_has_more() ? text(lang, "● Next   × Back", "● 下一頁   × 返回", "● 次へ   × 戻る")
                             : text(lang, "● Pair   × Back", "● 確認配對   × 返回", "● ペアリング   × 戻る");
  }

  void open_ble(uint32_t now) {
    if (active()) return;
    if (wifi_) clear_wifi_();
    usb_ = unpair_ = wifi_required_ = false;
    bluetooth_ = true;
    pairing_mode_ = PairingMode::App;
    pairing_ = {};
    result = PhonePairState::Network;
    deadline_ = now + 300000;
    stage = ble::open(password) ? BleWaiting : BleResult;
  }

  void open(bool wifi_connected, deskclock::Language language, uint32_t now, PairingMode mode = PairingMode::Either) {
    if (active()) return;
    if (wifi_) clear_wifi_();
    usb_ = unpair_ = false;
    pairing_mode_ = mode;
    result = PhonePairState::Network;
    stage = Result;
    wifi_required_ = !wifi_connected;
    if (!wifi_connected) return;
    start_network_(language, now);
  }

  void open_wifi(esphome::wifi::WiFiComponent &wifi, bool &enabled, deskclock::Language language, uint32_t now,
                 DeviceForm form = {}) {
    if (active()) return;
    if (wifi_) clear_wifi_();
    usb_ = unpair_ = false;
    form_ = form;
    wifi_ = &wifi;
    wifi_enabled_ = &enabled;
    wifi_required_ = false;
    result = PhonePairState::Network;
    stage = WifiResult;
    if (setting_device() && !enabled) {
      // On a cold boot initialize ESPHome's driver, then stop it before its connection loop runs.
      if (!esp_netif_get_handle_from_ifkey("WIFI_STA_DEF")) wifi.enable();
      wifi.disable();
      // ESPHome may leave a stopped radio reporting STA. Use AP only while Wi-Fi is paused.
      if (esp_wifi_set_mode(WIFI_MODE_NULL) != ESP_OK) return;
    } else {
      enable_saved_wifi(wifi);
    }
    start_network_(language, now);
  }

 private:
  bool serves_browser_() const { return setting_wifi() || pairing_mode_ != PairingMode::App; }
  bool uses_captive_portal_() const { return captive_ && serves_browser_(); }

  void start_network_(deskclock::Language language, uint32_t now) {
    const Stage error = setting_wifi() ? WifiResult : Result;
    const bool serve_app = !setting_wifi() && !manual_pairing();
    const bool redirect_browser = uses_captive_portal_();
    if (esp_wifi_get_mode(&original_mode_) != ESP_OK ||
        (original_mode_ != WIFI_MODE_STA && (!setting_wifi() || original_mode_ != WIFI_MODE_NULL))) return;
    auto *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    ap_ = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ap_ && captive_) ap_ = esp_netif_create_default_wifi_ap();
    esp_netif_ip_info_t station{}, access{};
    if (!sta || !ap_ || esp_netif_get_ip_info(sta, &station) != ESP_OK ||
        esp_netif_get_ip_info(ap_, &access) != ESP_OK || access.ip.addr != inet_addr(host)) return;
    if (!inbox_) inbox_ = xQueueCreate(1, sizeof(Message));
    if (!inbox_) { result = PhonePairState::Storage; return; }
    xQueueReset(inbox_);
    address_ = host;
    const auto overlaps = [&](uint32_t ip) {
      return station.ip.addr != 0 && ((station.ip.addr ^ ip) & station.netmask.addr & access.netmask.addr) == 0;
    };
    if (overlaps(access.ip.addr)) {
      const char *alternate = "172.31.255.1";
      if (overlaps(inet_addr(alternate))) return;
      original_ap_ = access;
      access.ip.addr = access.gw.addr = inet_addr(alternate);
      access.netmask.addr = inet_addr("255.255.255.0");
      if (!set_ap_ip_(access)) return;
      ap_address_changed_ = true;
      address_ = alternate;
    }
    language_ = language;
    wifi_config_t config{};
    const char *network = network_name();
    config.ap.ssid_len = strlen(network);
    memcpy(config.ap.ssid, network, config.ap.ssid_len);
    static constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    password.resize(12);
    for (auto &letter : password) letter = alphabet[esp_random() & 31];
    if (serve_app) {
      if (!esphome::webclock::qr_key(password, native_key_)) {
        stop_network_(error);
        return;
      }
    }
    memcpy(config.ap.password, password.data(), password.size());
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    config.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    config.ap.max_connection = 1;
    config.ap.beacon_interval = 100;
    ap_started_ = true;
    const auto mode = original_mode_ == WIFI_MODE_STA ? WIFI_MODE_APSTA : WIFI_MODE_AP;
    if (esp_wifi_set_mode(mode) != ESP_OK || esp_wifi_set_config(WIFI_IF_AP, &config) != ESP_OK ||
        (mode == WIFI_MODE_AP && esp_wifi_start() != ESP_OK)) { stop_network_(error); return; }
    if (captive_) {
      esp_netif_dhcps_stop(ap_);
      uint8_t offer_dns = redirect_browser;
      if (redirect_browser) {
        esp_netif_dns_info_t info{};
        info.ip.type = ESP_IPADDR_TYPE_V4;
        info.ip.u_addr.ip4.addr = access.ip.addr;
        esp_netif_set_dns_info(ap_, ESP_NETIF_DNS_MAIN, &info);
      }
      esp_netif_dhcps_option(ap_, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer_dns, sizeof(offer_dns));
    }
    const auto dhcp = esp_netif_dhcps_start(ap_);
    if (dhcp != ESP_OK && dhcp != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) { stop_network_(error); return; }
    httpd_config_t settings = HTTPD_DEFAULT_CONFIG();
    if (!setting_wifi() || setting_device()) settings.stack_size = 8192;
    settings.max_open_sockets = redirect_browser ? 3 : 2;
    settings.recv_wait_timeout = 1;
    settings.send_wait_timeout = 1;
    settings.lru_purge_enable = true;
    settings.global_user_ctx = this;
    settings.global_user_ctx_free_fn = [](void *) {};
    settings.open_fn = &Portal::check_peer_;
    if (redirect_browser) settings.uri_match_fn = httpd_uri_match_wildcard;
    if (httpd_start(&listener_, &settings) != ESP_OK) { stop_network_(error); return; }
    httpd_uri_t get{};
    get.uri = redirect_browser ? "/*" : "/webclock-pair";
    get.method = HTTP_GET;
    get.handler = &Portal::show_;
    get.user_ctx = this;
    httpd_uri_t post = get;
    post.uri = setting_device() ? "/device" : setting_wifi() ? "/wifi" : "/webclock-pair";
    post.method = HTTP_POST;
    post.handler = &Portal::receive_;
    httpd_uri_t native = post;
    native.uri = "/webclock-pair/native";
    native.handler = &Portal::receive_native_;
    httpd_uri_t root = get;
    root.uri = "/";
    if ((serves_browser_() && (httpd_register_uri_handler(listener_, &get) != ESP_OK ||
                              (!redirect_browser && httpd_register_uri_handler(listener_, &root) != ESP_OK) ||
                              httpd_register_uri_handler(listener_, &post) != ESP_OK)) ||
        (serve_app && httpd_register_uri_handler(listener_, &native) != ESP_OK)) { stop_network_(error); return; }
    deadline_ = now + 300000;
    stage = Waiting;
    cancel_waiting_ = false;
    submission_ = Submission::Open;
  }

 public:
  bool review_usb(std::string_view payload, uint32_t now) {
    if (active() || !decode_pairing_(payload, pairing_)) return false;
    usb_ = true;
    unpair_ = false;
    deadline_ = now + 300000;
    review_offset_ = 0;
    wifi_required_ = false;
    result = PhonePairState::Idle;
    stage = Review;
    return true;
  }

  void open_unpair() {
    if (active()) return;
    if (wifi_) clear_wifi_();
    usb_ = false;
    unpair_ = true;
    stage = UnpairConfirm;
  }

  const char *usb_result() const {
    switch (result) {
      case PhonePairState::Saved: return "PAIRED";
      case PhonePairState::Clock: return "PAIR_CLOCK";
      case PhonePairState::Invitation: return "PAIR_INVITATION";
      case PhonePairState::Storage: return "PAIR_STORAGE";
      case PhonePairState::Existing: return "PAIR_EXISTING";
      case PhonePairState::Pending: return "PAIR_PENDING";
      case PhonePairState::Server: return "PAIR_SERVER";
      default: return "PAIR_NETWORK";
    }
  }

  void resume(WebClock &clock, esphome::wifi::WiFiComponent &wifi, bool &enabled) {
    bool accepted = false;
    PhonePairing pending;
    if (!clock.pending_phone_wifi(pending, accepted)) return;
    enable_saved_wifi(wifi);
    const bool installed = ble::matches_wifi(wifi, pending);
    const auto current = wifi.get_sta();
    const auto action = ble::resume_action(pending, accepted, installed, wifi_origin_(current));
    if (action == ble::Resume::Superseded || action == ble::Resume::VerifyCurrent) {
      // Preserve later provisioning, but still look up a join whose reply may have been lost.
      if (accepted) WebClock::finish_phone_wifi(true);
      if (accepted || current.get_ssid().empty()) {
        if (!enabled) wifi.disable();
        return;
      }
      next_wifi_ = current;
    } else if (accepted) {
      if (action == ble::Resume::Complete || ble::commit_wifi(wifi, pending, wifi_origin_)) {
        enabled = true;
        WebClock::finish_phone_wifi(true);
      } else if (!enabled) wifi.disable();
      return;
    } else {
      next_wifi_.set_ssid(pending.wifi_ssid);
      next_wifi_.set_password(pending.wifi_psk);
    }
    bluetooth_ = true;
    wifi_ = &wifi;
    wifi_enabled_ = &enabled;
    pairing_ = std::move(pending);
    result = PhonePairState::Network;
    stage = WifiApply;
  }

  bool confirm_ble(WebClock &clock, esphome::wifi::WiFiComponent &wifi, bool &wifi_enabled,
                   esphome::webclock::DeskAlarm &alarm, bool &write_rtc) {
    if (stage != Review || !bluetooth_ || review_has_more()) return confirm(clock);
    ble::close();
    stage = BleResult;
    if (int32_t(millis() - deadline_) >= 0) {
#ifdef USE_WEBCLOCK_MUSE
      clear_alarm_key_();
#endif
      return true;
    }
#ifdef USE_WEBCLOCK_MUSE
    if (alarm_action_ != AlarmAction::None) {
      const bool rebind = alarm_action_ == AlarmAction::Rebind;
      const bool saved = rebind ? clock.local_alarms.rebind() :
          clock.local_alarms.authorize(alarm_action_ == AlarmAction::Enroll ? alarm_key_.data() : nullptr);
      if (saved && rebind) clock.request_sync();
      result = saved ? PhonePairState::Saved : PhonePairState::Storage;
      clear_alarm_key_();
      return true;
    }
#endif
    if (ble_alarm_ != ble::KEEP_ALARM) {
      // Repeating a received edit must preserve any pending skip.
      result = alarm.matches(ble_alarm_) || clock.save_desk_alarm(alarm, ble_alarm_, 0, esphome::webclock::DeskEdit::Set)
          ? PhonePairState::Saved : PhonePairState::Storage;
      return true;
    }
    const bool changing_wifi = !next_wifi_.get_ssid().empty();
    if (ble_time_ && ((!changing_wifi && pairing_.url.empty()) || ::time(nullptr) < 1704067200)) {
      timeval t{static_cast<time_t>(ble_time_ + (millis() - received_at_) / 1000), 0};
      if (settimeofday(&t, nullptr) != 0) { result = PhonePairState::Clock; return true; }
      write_rtc = true;
    }
    if (changing_wifi) {
      wifi_ = &wifi;
      wifi_enabled_ = &wifi_enabled;
      enable_saved_wifi(wifi);
      if (!pairing_.url.empty()) {
        if (wifi.has_sta() && wifi.get_sta().get_ssid().empty()) ble::reload_wifi(wifi);
        pairing_.wifi_origin = wifi_origin_(wifi.get_sta());
      }
      stage = WifiApply;
    } else if (pairing_.url.empty()) {
      result = PhonePairState::Saved;
    } else if (wifi.is_connected()) {
      stage = Review;
      return confirm(clock);
    } else {
      wifi_required_ = true;
      stage = Result;
    }
    return true;
  }

  bool confirm(WebClock &clock) {
    if (stage == Review && setting_device()) {
      result = int32_t(millis() - deadline_) < 0 && form_.apply() ? PhonePairState::Saved : PhonePairState::Storage;
      if (result == PhonePairState::Saved && form_.writing && form_.writing()) {
        stage = Writing;
        return true;
      }
      form_.clear();
      stage = WifiResult;
    } else if (stage == Review) {
      if (review_has_more()) { review_offset_ += 104; return true; }
      clock.start_phone_pairing(std::move(pairing_));
      pairing_ = {};
      stage = Connecting;
    } else if (stage == UnpairConfirm || stage == UnpairLocalConfirm) {
      clock.start_server_unpair(stage == UnpairLocalConfirm);
      stage = Connecting;
    } else if (offers_local_unpair()) {
      stage = UnpairLocalConfirm;
    } else if (stage == BleResult || stage == WifiResult || (stage == Result && !restart_pending())) close();
    else return false;
    return true;
  }

  void close() {
    if (stage == Closing) { after_close_ = Closed; pairing_ = {}; return; }
    if (stage == Writing || stage == Connecting || (stage == Result && restart_pending())) return;
    if (stage == Waiting) {
      auto open = Submission::Open;
      if (!submission_.compare_exchange_strong(open, Submission::Closed) && open == Submission::Sending) {
        cancel_waiting_ = true;
        return;
      }
    }
    if (stage == WifiConnecting) restore_wifi_();
    if (!pairing_.resume_id.empty()) WebClock::finish_phone_wifi(false);
    if (bluetooth_) {
      ble::close();
      bluetooth_ = false;
      next_wifi_ = {};
#ifdef USE_WEBCLOCK_MUSE
      clear_alarm_key_();
#endif
      ble_time_ = 0;
      ble_alarm_ = ble::KEEP_ALARM;
    }
    pairing_ = {};
    stop_network_(Closed);
  }

  bool tick(WebClock &clock, uint32_t now) {
    if (stage == Writing) {
      const int state = form_.writing();
      if (state == 1) return false;
      result = state == 2 ? PhonePairState::Saved : PhonePairState::Storage;
      form_.clear();
      stage = WifiResult;
      return true;
    }
    if (stage == Closed && wifi_) {
      clear_wifi_();
      return true;
    }
    const auto state = clock.phone_pair_state();
    if ((stage == Closed || (unpair_ && (stage != Result || result != state))) &&
        state == PhonePairState::UnpairedByServer) {
      if (stage == Closed) open_unpair();
      result = state;
      stage = Result;
      deadline_ = now + 3600;
      return true;
    }
    if (stage == Closed && state == PhonePairState::UnpairStorage && !remote_storage_alert_) {
      open_unpair();
      result = state;
      stage = Result;
      remote_storage_alert_ = true;
      return true;
    }
    if (stage == BleWaiting) {
      std::string body;
      if (!ble::take(body)) {
        if (int32_t(now - deadline_) < 0) return false;
        close();
        return true;
      }
      password.clear();
      ble::Settings settings;
      if (!settings.decode(body) ||
          (!settings.pairing.empty() && !decode_pairing_(settings.pairing, pairing_))) {
        stage = BleResult;
        return true;
      }
#ifdef USE_WEBCLOCK_MUSE
      if (!settings.alarm_key.empty()) {
        memcpy(alarm_key_.data(), settings.alarm_key.data(), alarm_key_.size());
        mbedtls_platform_zeroize(body.data(), body.size());
        if (!ble::alarm_name(alarm_key_, alarm_code_)) {
          clear_alarm_key_();
          stage = BleResult;
          return true;
        }
        review_alarm_action(AlarmAction::Enroll);
        return true;
      }
#endif
      ble_alarm_ = settings.alarm;
      ble_time_ = settings.timestamp;
      if (!settings.ssid.empty()) {
        next_wifi_.set_ssid(std::string(settings.ssid));
        next_wifi_.set_password(std::string(settings.psk));
      }
      received_at_ = now;
      review_offset_ = 0;
      deadline_ = now + 120000;
      stage = Review;
      return true;
    }
    if (stage == Review && int32_t(now - deadline_) >= 0) {
      close();
      return true;
    }
    if (stage == Waiting) {
      const auto submission = submission_.load();
      if ((cancel_waiting_ && submission != Submission::Sending) ||
          (submission == Submission::Open && int32_t(now - deadline_) >= 0)) {
        close();
        return true;
      }
      if (uses_captive_portal_()) {
        if (!dns_.listening() && esp_netif_is_netif_up(ap_)) dns_.listen(inet_addr(address_), ap_);
        dns_.process_next_request();
      }
      if (submission != Submission::Ready) return false;
      if (setting_device()) {
        deadline_ = now + 120000;
        stop_network_(Review);
        return true;
      }
      Message message{};
      if (xQueueReceive(inbox_, &message, 0) != pdTRUE) return false;
      if (setting_wifi()) {
        next_wifi_.set_ssid(message.ssid);
        next_wifi_.set_password(message.psk);
        stop_network_(WifiApply);
        return true;
      }
      pairing_ = {message.url, message.group, message.code, message.ca};
      review_offset_ = 0;
      deadline_ = now + 300000;
      stop_network_(Review);
      return true;
    }
    if (stage == Closing && stopped_ != StopState::Working) {
      if (stopped_ == StopState::Done) {
        xQueueReset(inbox_);
        stage = after_close_;
      } else {
        pairing_ = {};
        if (setting_device()) form_.clear();
        result = PhonePairState::Network;
        stage = setting_wifi() ? WifiResult : Result;
        retry_stop_at_ = now + 2000;
      }
      return true;
    }
    if ((stage == Result || stage == WifiResult) && stopped_ == StopState::Failed &&
        int32_t(now - retry_stop_at_) >= 0) {
      stop_network_(stage);
      return true;
    }
    if (stage == WifiApply) {
      wifi_->disable();
      wifi_->set_sta(next_wifi_);
      wifi_->start_connecting(next_wifi_);
      deadline_ = now + 30000;
      stage = WifiConnecting;
      return true;
    }
    if (stage == WifiConnecting) {
      wifi_ap_record_t ap{};
      if (wifi_->is_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
          next_wifi_.get_ssid() == reinterpret_cast<const char *>(ap.ssid)) {
        if (bluetooth_ && !pairing_.url.empty()) {
          pairing_.wifi_ssid = next_wifi_.get_ssid().str();
          pairing_.wifi_psk = next_wifi_.get_password().str();
          clock.start_phone_pairing(pairing_);
          pairing_.code.clear();
          stage = Connecting;
          return true;
        }
        save_wifi_();
        result = PhonePairState::Saved;
      } else if (int32_t(now - deadline_) >= 0) {
        restore_wifi_();
      } else return false;
      next_wifi_ = {};
      stage = WifiResult;
      if (!pairing_.resume_id.empty()) {
        pairing_ = {};
        close();
      }
      return true;
    }
    if (stage == Connecting && state != PhonePairState::Connecting) {
      const bool recovering = !pairing_.resume_id.empty();
      result = state;
      if (bluetooth_ && wifi_) {
        if (state == PhonePairState::Saved) {
          if (ble::commit_wifi(*wifi_, pairing_, wifi_origin_)) {
            *wifi_enabled_ = true;
            WebClock::finish_phone_wifi(true);
          } else result = PhonePairState::Storage;
        } else {
          restore_wifi_();
          if (state != PhonePairState::Network && state != PhonePairState::Storage && state != PhonePairState::Clock)
            WebClock::finish_phone_wifi(false);
        }
        pairing_ = {};
        clear_wifi_();
      }
      if (result == PhonePairState::UnpairedByServer) unpair_ = true;
      stage = Result;
      deadline_ = now + (unpair_ ? 3600 : 1800);
      if (recovering && !restart_pending()) close();
      return true;
    }
    return false;
  }

  bool restart_due(uint32_t now) const {
    return stage == Result && restart_pending() && int32_t(now - deadline_) >= 0;
  }

  const char *status(deskclock::Language lang) const {
    if (setting_device()) {
      if (stage == Closing) return text(lang, "Closing Wi-Fi", "正在關閉 Wi-Fi", "Wi-Fi を終了中");
      if (stage == Writing) return text(lang, "Saving WAV...", "正在儲存 WAV", "WAV 保存中");
      if (stage == Review) return text(lang, "Save on this clock?", "儲存到本機？", "端末に保存？");
      return result == PhonePairState::Saved ? text(lang, "Saved", "已儲存", "保存しました") :
          text(lang, "Could not save. Try again.", "無法儲存 請重試", "保存できません。再試行してください");
    }
    if (stage == BleWaiting) return text(lang, "Scan in WebClock App", "用 WebClock App 掃碼", "アプリで読み取る");
    if (stage == BleResult) {
      if (result == PhonePairState::Saved) return text(lang, "Saved", "已儲存", "保存しました");
      if (result == PhonePairState::Storage) return deskclock::translate(lang, deskclock::Text::AlarmNotSaved);
      return text(lang, "Retry BLE or use USB", "重試 BLE 或改用 USB", "BLE を再試行、または USB");
    }
    if (ble_review()) {
      if (ble_alarm_ != ble::KEEP_ALARM) return deskclock::translate(lang, deskclock::Text::DailyAlarm);
      if (!next_wifi_.get_ssid().empty()) return text(lang, "Set up Wi-Fi?", "設定 Wi-Fi？", "Wi-Fi を設定しますか？");
      return text(lang, "Use phone time?", "使用手機時間？", "スマホの時刻に設定？");
    }
    if (bluetooth_ && stage == Review && !next_wifi_.get_ssid().empty())
      return text(lang, "Check Wi-Fi and Server", "確認 Wi-Fi 和伺服器", "Wi-Fi とサーバーを確認");
    if (stage == WifiApply || stage == WifiConnecting)
      return text(lang, "Connecting to Wi-Fi…", "正在連接 Wi-Fi…", "Wi-Fi に接続中…");
    if (stage == WifiResult)
      return result == PhonePairState::Saved
          ? text(lang, "Wi-Fi connected", "Wi-Fi 已連線", "Wi-Fi 接続済み")
          : text(lang, "Could not connect. Try again.", "無法連線 請重試", "接続できません。再試行してください");
    if (unpair_) {
      if (stage == UnpairConfirm) return text(lang, "Unpair this Server?", "確定解除配對？", "ペアリングを解除しますか？");
      if (stage == UnpairLocalConfirm)
        return text(lang, "Clear this device only?", "刪除本機配對？", "端末だけ解除しますか？");
      if (stage == Connecting) return text(lang, "Contacting Server…", "正在連接伺服器…", "サーバーに接続中…");
      if (result == PhonePairState::UnpairedByServer)
        return text(lang, "Server unpaired this device", "伺服器已解除配對", "サーバーがペアリングを解除");
      if (result == PhonePairState::Unpaired)
        return text(lang, "Unpaired. Restarting…", "已解除配對 正在重啟", "解除完了、再起動中");
      if (result == PhonePairState::UnpairedLocally)
        return text(lang, "Device pairing cleared", "已刪除本機配對", "端末のペアリングを解除");
      if (result == PhonePairState::Storage || result == PhonePairState::UnpairStorage)
        return text(lang, "Could not save. Try again.", "無法儲存 請重試", "保存できません。再試行してください");
      if (result == PhonePairState::Server)
        return text(lang, "Update WebClock Server", "請更新 WebClock Server", "WebClock サーバーを更新");
      return text(lang, "Server did not confirm", "伺服器未確認解除", "サーバーの解除は未確認");
    }
    if (stage == Waiting) return text(lang, "Join this Wi-Fi on your phone", "手機加入此 Wi-Fi", "スマホをこの Wi-Fi に接続");
    if (stage == Review) return text(lang, "Check your WebClock Server", "確認 WebClock 伺服器", "WebClock サーバーを確認");
    if (stage == Closing) return text(lang, "Closing setup Wi-Fi", "正在關閉配對熱點", "設定用 Wi-Fi を終了中");
    if (stage == Connecting) return text(lang, "Pairing...", "配對中…", "ペアリング中…");
    if (result == PhonePairState::Saved) return text(lang, "Paired. Restarting...", "已配對，正在重啟", "ペアリング完了、再起動中");
    if (result == PhonePairState::Clock) return text(lang, "Set the clock and try again", "請先校時再重試", "時刻を合わせて再試行");
    if (result == PhonePairState::Invitation) return text(lang, "Check the pairing code and try again", "檢查配對碼後重試", "ペアリングコードを確認して再試行");
    if (result == PhonePairState::Storage) return text(lang, "Could not save pairing", "無法儲存配對", "ペアリングを保存できません");
    if (result == PhonePairState::Existing) return text(lang, "Use the existing pairing", "請使用原有配對", "既存のペアリングを使用");
    if (result == PhonePairState::Pending) return text(lang, "Retry with the original server", "請用原伺服器重試", "前のサーバーで再試行");
    if (result == PhonePairState::Server) return text(lang, "Update WebClock Server", "請更新 WebClock Server", "WebClock サーバーを更新");
    if (wifi_required_) return text(lang, "Set up Wi-Fi first", "請先設定 Wi-Fi", "先に Wi-Fi を設定");
    return text(lang, "Check Wi-Fi and Server", "請確認 Wi-Fi 和伺服器網址", "Wi-Fi とサーバーを確認");
  }

 private:
  bool usb_{false}, unpair_{false}, remote_storage_alert_{false}, bluetooth_{false};
#ifdef USE_WEBCLOCK_MUSE
  AlarmAction alarm_action_{AlarmAction::None};
  esphome::webclock::QrKey alarm_key_{};
  std::array<char, 8> alarm_code_{};
  void clear_alarm_key_() {
    alarm_action_ = AlarmAction::None;
    mbedtls_platform_zeroize(alarm_key_.data(), alarm_key_.size());
  }
#endif
  uint16_t ble_alarm_{ble::KEEP_ALARM};
  uint32_t ble_time_{0}, received_at_{0};
  bool restart_pending() const {
    return result == PhonePairState::Saved || result == PhonePairState::Unpaired ||
           result == PhonePairState::UnpairedByServer || result == PhonePairState::UnpairedLocally;
  }
  struct Message {
    char url[321], group[33], code[7], ssid[33], psk[65];
    char ca[esphome::webclock::max_pairing_ca + 1];
  };
  class CaptiveDns : public esphome::captive_portal::DNSServer {
   public:
    bool listening() const { return socket_ != nullptr; }
    void listen(uint32_t ip, esp_netif_t *netif) {
      using namespace esphome;
      const auto value = ntohl(ip);
      server_ip_ = network::IPAddress(value >> 24, value >> 16, value >> 8, value);
      socket_ = socket::socket_ip_loop_monitored(SOCK_DGRAM, IPPROTO_UDP).release();
      if (!socket_) return;
      sockaddr_in address{};
      address.sin_family = AF_INET;
      address.sin_port = htons(53);
      address.sin_addr.s_addr = ip;
      ifreq device{};
      if (esp_netif_get_netif_impl_index(netif) <= 0 ||
          esp_netif_get_netif_impl_name(netif, device.ifr_name) != ESP_OK || !device.ifr_name[0] ||
          socket_->setsockopt(SOL_SOCKET, SO_BINDTODEVICE, &device, sizeof(device)) != 0 ||
          socket_->bind(reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) stop();
    }
  } dns_;
  httpd_handle_t listener_ = nullptr;
  QueueHandle_t inbox_ = nullptr;
  esp_netif_t *ap_ = nullptr;
  esp_netif_ip_info_t original_ap_{};
  const char *address_ = host;
  bool ap_started_ = false;
  bool ap_address_changed_ = false;
  bool captive_ = false;
  DeviceForm form_{};
  PairingMode pairing_mode_ = PairingMode::Either;
  bool wifi_required_ = false;
  wifi_mode_t original_mode_ = WIFI_MODE_NULL;
  esphome::wifi::WiFiComponent *wifi_ = nullptr;
  bool *wifi_enabled_ = nullptr;
  esphome::wifi::WiFiAP next_wifi_;
  enum class Submission { Closed, Open, Sending, Ready };
  std::atomic<Submission> submission_{Submission::Closed};
  bool cancel_waiting_ = false;
  std::array<uint8_t, 32> native_key_{};
  uint32_t deadline_ = 0;
  uint32_t retry_stop_at_ = 0;
  size_t review_offset_ = 0;
  deskclock::Language language_ = deskclock::Language::English;
  PhonePairing pairing_;
  enum class StopState { Done, Working, Failed };
  std::atomic<StopState> stopped_{StopState::Done};
  Stage after_close_ = Closed;

  static std::string wifi_origin_(const esphome::wifi::WiFiAP &ap) {
    return WebClock::wifi_origin(ap.get_ssid().str(), ap.get_password().str());
  }

  void save_wifi_() {
    wifi_->save_wifi_sta(next_wifi_.get_ssid(), next_wifi_.get_password());
    *wifi_enabled_ = true;
  }

  void restore_wifi_() {
    wifi_->disable();
    if (*wifi_enabled_) enable_saved_wifi(*wifi_);
  }

  void clear_wifi_() {
    if (setting_device()) {
      form_.clear();
      form_ = {};
    }
    if (!*wifi_enabled_) wifi_->disable();
    wifi_ = nullptr;
    wifi_enabled_ = nullptr;
    next_wifi_ = {};
  }

  bool set_ap_ip_(const esp_netif_ip_info_t &ip) const {
    const auto stopped = esp_netif_dhcps_stop(ap_);
    return (stopped == ESP_OK || stopped == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) &&
           esp_netif_set_ip_info(ap_, &ip) == ESP_OK;
  }

  void stop_network_(Stage target) {
    submission_ = Submission::Closed;
    password.clear();
    dns_.stop();
    if (!ap_started_ && !listener_ && !ap_address_changed_) { stage = target; return; }
    after_close_ = target;
    stage = Closing;
    stopped_ = StopState::Working;
    if (xTaskCreate(stop_entry_, "webclock_ap_stop", 4096, this, 1, nullptr) != pdPASS) stopped_ = StopState::Failed;
  }

  static void stop_entry_(void *arg) {
    auto &portal = *static_cast<Portal *>(arg);
    if (portal.ap_started_ && esp_wifi_set_mode(portal.original_mode_) == ESP_OK) {
      wifi_mode_t restored;
      portal.ap_started_ = esp_wifi_get_mode(&restored) != ESP_OK || restored != portal.original_mode_;
      if (!portal.ap_started_ && restored == WIFI_MODE_NULL) esp_wifi_stop();
    }
    if (portal.listener_ && httpd_stop(portal.listener_) == ESP_OK) portal.listener_ = nullptr;
    if (!portal.listener_) portal.native_key_.fill(0);
    if (!portal.ap_started_ && portal.ap_address_changed_ && portal.set_ap_ip_(portal.original_ap_))
      portal.ap_address_changed_ = false;
    portal.stopped_ = portal.ap_started_ || portal.listener_ || portal.ap_address_changed_ ? StopState::Failed : StopState::Done;
    vTaskDelete(nullptr);
  }

  static uint32_t ipv4_(const sockaddr_storage &address) {
    if (address.ss_family == AF_INET)
      return reinterpret_cast<const sockaddr_in *>(&address)->sin_addr.s_addr;
#if LWIP_IPV6
    if (address.ss_family == AF_INET6) {
      const auto &ip = reinterpret_cast<const sockaddr_in6 *>(&address)->sin6_addr;
      uint32_t value = 0;
      if (IN6_IS_ADDR_V4MAPPED(&ip)) memcpy(&value, ip.s6_addr + 12, sizeof(value));
      return value;
    }
#endif
    return 0;
  }

  bool active_station_(int fd) const {
    if (submission_ == Submission::Closed) return false;
    sockaddr_storage address{};
    socklen_t size = sizeof(address);
    if (getpeername(fd, reinterpret_cast<sockaddr *>(&address), &size) != 0) return false;
    const auto peer = ipv4_(address);
    wifi_sta_list_t stations{};
    wifi_sta_mac_ip_list_t leases{};
    return peer != 0 && esp_wifi_ap_get_sta_list(&stations) == ESP_OK && stations.num == 1 &&
           esp_wifi_ap_get_sta_list_with_ip(&stations, &leases) == ESP_OK && leases.num == 1 &&
           leases.sta[0].ip.addr == peer;
  }

  static esp_err_t check_peer_(httpd_handle_t handle, int fd) {
    auto &portal = *static_cast<Portal *>(httpd_get_global_user_ctx(handle));
    sockaddr_storage address{};
    socklen_t size = sizeof(address);
    ifreq binding{};
    if (!portal.active_station_(fd) || getsockname(fd, reinterpret_cast<sockaddr *>(&address), &size) != 0 ||
        ipv4_(address) != inet_addr(portal.address_) ||
        esp_netif_get_netif_impl_name(portal.ap_, binding.ifr_name) != ESP_OK) return ESP_FAIL;
    return setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &binding, sizeof(binding)) == 0 ? ESP_OK : ESP_FAIL;
  }

  static bool header_(httpd_req_t *req, const char *name, const char *value) {
    char header[48];
    return httpd_req_get_hdr_value_str(req, name, header, sizeof(header)) == ESP_OK && strcmp(header, value) == 0;
  }

  static esp_err_t show_(httpd_req_t *req) {
    const auto &portal = *static_cast<Portal *>(req->user_ctx);
    if (!portal.active_station_(httpd_req_to_sockfd(req)))
      return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
    if (!header_(req, "Host", portal.address_)) {
      if (!portal.uses_captive_portal_()) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
      const auto location = std::string("http://") + portal.address_ + "/";
      httpd_resp_set_status(req, "302 Found");
      httpd_resp_set_hdr(req, "Location", location.c_str());
      httpd_resp_set_hdr(req, "Cache-Control", "no-store");
      return httpd_resp_send(req, nullptr, 0);
    }
    const auto lang = portal.language_;
    std::string html = "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width, initial-scale=1\">"
                       "<title>WebClock</title><style>body{font:1rem system-ui;margin:2rem auto;padding:0 1rem;max-width:26rem}"
                       "input,textarea{display:block;width:100%;box-sizing:border-box;margin:1rem 0;font:inherit}"
                       "button{font:inherit;padding:.7rem 1rem}</style><h1>";
    if (portal.setting_device()) {
      html = portal.form_.html();
    } else if (portal.setting_wifi()) {
      html += text(lang, "Set up Wi-Fi", "設定 Wi-Fi", "Wi-Fi を設定");
      html += "</h1><form method=post action=/wifi enctype=text/plain autocomplete=off><label>";
      html += text(lang, "Home Wi-Fi name (2.4 GHz)", "家用 Wi-Fi 名稱（2.4 GHz）", "自宅の Wi-Fi 名（2.4 GHz）");
      html += "<input name=ssid required maxlength=32 autocapitalize=off spellcheck=false></label><label>";
      html += text(lang, "Home Wi-Fi password", "家用 Wi-Fi 密碼", "自宅の Wi-Fi パスワード");
      html += "<input type=password name=psk maxlength=64></label><button>";
      html += text(lang, "Connect", "連線", "接続");
      html += "</button></form>";
    } else {
      html += portal.heading(lang);
      html += "</h1><p>";
      html += text(lang, "Still need to copy the details? First, connect your phone to a network that can reach your server.",
                   "還沒複製資料時，先讓手機連回能上 WebClock 的網路。",
                   "まだコピーしていない場合は、サーバーにつながるネットワークに戻ってください。");
      html += "</p><ol><li>";
      html += text(lang, "In WebClock, open Device management → Add device.", "在 WebClock 管理頁開啟「裝置管理 → 新增裝置」。",
                   "WebClockの管理画面で「端末管理 → 端末を追加」を開きます。");
      html += "</li><li>";
      html += text(lang, "Generate a pairing code and copy the manual pairing details.", "產生配對碼，按「複製手動配對資料」。",
                   "ペアリングコードを発行し、手動ペアリング情報をコピーします。");
      html += "</li><li>";
      html += text(lang, "Rejoin the clock's Wi-Fi. Paste the details and send.",
                   "加入桌鐘 Wi-Fi，回到這頁貼上並送出。",
                   "時計のWi-Fiに接続し、このページで貼り付けて送信します。");
      html += "</li><li>";
      html += text(lang, "Check the server address and confirm on the clock.", "在桌鐘核對伺服器網址並確認。",
                   "時計でサーバーのURLを確認して確定します。");
      html += "</li></ol><form method=post action=/webclock-pair enctype=text/plain><label>";
      html += text(lang, "Pairing details", "配對資料", "ペアリング情報");
      html += "<textarea required name=pair maxlength=600 rows=3 spellcheck=false autocapitalize=off autocomplete=off></textarea>"
              "</label><button>";
      html += text(lang, "Send to desk clock", "送到桌鐘", "時計に送信");
      html += "</button></form>";
    }
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'");
    return httpd_resp_send(req, html.c_str(), html.size());
  }

  static esp_err_t submit_wifi_(httpd_req_t *req, Portal &portal, std::string_view body) {
    const auto separator = body.rfind("\r\npsk=");
    if (!body.starts_with("ssid=") || !body.ends_with("\r\n") || separator == body.npos ||
        separator < 5 || body.size() < separator + 8)
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
    const auto ssid = body.substr(5, separator - 5);
    const auto psk = body.substr(separator + 6, body.size() - separator - 8);
    if (!esphome::webclock::ble::valid_wifi(ssid, psk))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi name or password");
    Message message{};
    memcpy(message.ssid, ssid.data(), ssid.size());
    memcpy(message.psk, psk.data(), psk.size());
    return acknowledge_(req, portal, message, text(portal.language_, "Check Wi-Fi status on the desk clock.",
                                                  "請在桌鐘查看 Wi-Fi 連線結果。", "時計で Wi-Fi の接続結果を確認してください。"));
  }

  static esp_err_t acknowledge_(httpd_req_t *req, Portal &portal, const Message &message, const char *status,
                                std::string_view fields = {}, bool upload = false) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_type(req, "text/plain; charset=UTF-8");
    auto open = Submission::Open;
    if (!portal.submission_.compare_exchange_strong(open, Submission::Sending)) {
      httpd_resp_set_status(req, "409 Conflict");
      return httpd_resp_sendstr(req, "Setup is closed or a request is already being applied.");
    }
    if (portal.setting_device()) {
      if (!(upload ? portal.form_.upload(req, fields) : portal.form_.read(fields))) {
        portal.submission_ = Submission::Open;
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, text(portal.language_, "Invalid settings. Reopen the page and try again.",
            "設定無效，請重新開啟網頁再試。", "設定が無効です。ページを開き直してください。"));
      }
    } else if (xQueueSend(portal.inbox_, &message, 0) != pdTRUE) {
      portal.submission_ = Submission::Open;
      httpd_resp_set_status(req, "503 Service Unavailable");
      return httpd_resp_sendstr(req, "Could not queue setup request.");
    }
    // Keep the hotspot up until the receipt is sent or the socket fails.
    const auto sent = httpd_resp_sendstr(req, status);
    if (sent == ESP_OK) portal.submission_ = Submission::Ready;
    else {
      if (portal.setting_device()) portal.form_.clear();
      xQueueReset(portal.inbox_);
      portal.submission_ = Submission::Open;
    }
    return sent;
  }

  static bool read_body_(httpd_req_t *req, char *data) {
    size_t read = 0;
    const int64_t deadline = esp_timer_get_time() + 2000000;
    while (read < req->content_len) {
      if (esp_timer_get_time() >= deadline) return false;
      const int count = httpd_req_recv(req, data + read, req->content_len - read);
      if (count <= 0) return false;
      read += count;
    }
    return true;
  }

  static bool decode_pairing_(std::string_view payload, PhonePairing &pairing) {
    if (payload.empty() || payload.size() > esphome::webclock::max_pairing_payload) return false;
    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) ||
        doc.size() != (doc["ca"].is<std::string>() ? 4 : 3) || !doc["url"].is<std::string>() ||
        !doc["group"].is<std::string>() || !doc["code"].is<std::string>()) return false;
    std::string normalized;
    serializeJson(doc, normalized);
    if (normalized != payload) return false;
    PhonePairing draft{doc["url"].as<std::string>(), doc["group"].as<std::string>(), doc["code"].as<std::string>(), doc["ca"] | ""};
    if (!esphome::webclock::valid_phone_pairing(draft)) return false;
    pairing = std::move(draft);
    return true;
  }

  static esp_err_t submit_pairing_(httpd_req_t *req, Portal &portal, std::string_view payload, const char *status,
                                   bool allow_local_ca = false) {
    PhonePairing pairing;
    if (!decode_pairing_(payload, pairing) || (!allow_local_ca && !pairing.ca.empty()))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    Message message{};
    memcpy(message.url, pairing.url.data(), pairing.url.size());
    memcpy(message.group, pairing.group.data(), pairing.group.size());
    memcpy(message.code, pairing.code.data(), pairing.code.size());
    memcpy(message.ca, pairing.ca.data(), pairing.ca.size());
    return acknowledge_(req, portal, message, status);
  }

  static esp_err_t receive_(httpd_req_t *req) {
    auto &portal = *static_cast<Portal *>(req->user_ctx);
    const auto origin = std::string("http://") + portal.address_;
    if (!portal.active_station_(httpd_req_to_sockfd(req)) ||
        !header_(req, "Host", portal.address_) || !header_(req, "Origin", origin.c_str()))
      return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
    if (portal.setting_device() && portal.form_.upload) {
      char type[128]{};
      constexpr std::string_view prefix = "multipart/form-data; boundary=";
      if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) == ESP_OK &&
          std::string_view(type).starts_with(prefix))
        return acknowledge_(req, portal, {}, text(portal.language_, "Confirm WAV on clock.",
            "請在桌鐘確認匯入鈴聲。", "時計で音声を確認してください。"), std::string_view(type).substr(prefix.size()), true);
    }
    if (!header_(req, "Content-Type", "text/plain")) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
    char data[640];
    if (!req->content_len || req->content_len >= sizeof(data))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    if (portal.setting_device()) {
      const auto result = !read_body_(req, data) ? ESP_FAIL :
          acknowledge_(req, portal, {}, text(portal.language_, "Confirm on the clock with the right button.",
              "請在桌鐘按右鍵確認。", "時計の右ボタンで確認してください。"), {data, req->content_len});
      volatile char *p = data;
      for (size_t i = 0; i < sizeof(data); ++i) p[i] = 0;
      return result;
    }
    if (!read_body_(req, data)) return ESP_FAIL;
    const std::string_view body(data, req->content_len);
    if (portal.setting_wifi()) return submit_wifi_(req, portal, body);
    if (!body.starts_with("pair=") || !body.ends_with("\r\n") || body.size() < 7)
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    return submit_pairing_(req, portal, body.substr(5, body.size() - 7),
                           text(portal.language_, "Check the Server and confirm on the desk clock.",
                                "請在桌鐘核對伺服器並確認。", "時計でサーバーアドレスを確認してください。"));
  }

  static esp_err_t receive_native_(httpd_req_t *req) {
    auto &portal = *static_cast<Portal *>(req->user_ctx);
    if (!portal.active_station_(httpd_req_to_sockfd(req)) || !header_(req, "Host", portal.address_) ||
        !header_(req, "Content-Type", "application/octet-stream")) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
    constexpr size_t nonce_size = 12, tag_size = 16, overhead = nonce_size + tag_size;
    char data[esphome::webclock::max_pairing_payload + overhead];
    if (req->content_len <= overhead || req->content_len > sizeof(data))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, nullptr);
    if (!read_body_(req, data)) return ESP_FAIL;
    const auto *bytes = reinterpret_cast<const uint8_t *>(data);
    const size_t size = req->content_len - overhead;
    uint8_t plain[esphome::webclock::max_pairing_payload];
    uint8_t digest[32];
    if (!esphome::webclock::open_qr_packet(portal.native_key_, bytes, req->content_len, plain, digest))
      return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
    constexpr char hex[] = "0123456789abcdef";
    char ack[65]{};
    for (size_t i = 0; i < sizeof(digest); ++i) {
      ack[2 * i] = hex[digest[i] >> 4];
      ack[2 * i + 1] = hex[digest[i] & 15];
    }
    return submit_pairing_(req, portal, {reinterpret_cast<const char *>(plain), size}, ack, true);
  }
};

inline Portal portal;
}  // namespace deskphone
