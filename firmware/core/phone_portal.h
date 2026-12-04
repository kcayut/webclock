#pragma once

#include "esphome/components/webclock/webclock.h"
#include "ui_language.h"
#include <ArduinoJson.h>
#include <esp_http_server.h>
#include <esp_netif.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <esp_wifi_ap_get_sta_list.h>
#include <lwip/sockets.h>

namespace deskphone {
using esphome::webclock::PhonePairing;
using esphome::webclock::PhonePairState;
using esphome::webclock::WebClock;

inline const char *text(deskclock::Language lang, const char *en, const char *zh, const char *ja) {
  return lang == deskclock::Language::TraditionalChinese ? zh : lang == deskclock::Language::Japanese ? ja : en;
}

inline const char *title(deskclock::Language lang) {
  return deskclock::translate(lang, deskclock::Text::PhonePair);
}

class Portal {
 public:
  enum Stage { Closed, Waiting, Closing, Review, Connecting, Result };
  static constexpr char ssid[] = "WebClock-Pair";
  static constexpr char host[] = "192.168.4.1";
  Stage stage = Closed;
  PhonePairState result = PhonePairState::Idle;
  std::string password;

  bool active() const { return stage != Closed; }
  const char *address() const { return address_; }
  std::string review_url() const { return pairing_.url.substr(review_offset_, 104); }
  bool review_has_more() const { return review_offset_ + 104 < pairing_.url.size(); }
  const char *review_hint(deskclock::Language lang) const {
    return review_has_more() ? text(lang, "● Next   × Back", "● 下一頁   × 返回", "● 次へ   × 戻る")
                             : text(lang, "● Pair   × Back", "● 確認配對   × 返回", "● ペアリング   × 戻る");
  }

  void open(bool wifi_connected, deskclock::Language language, uint32_t now) {
    result = PhonePairState::Network;
    stage = Result;
    if (!wifi_connected) return;
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode != WIFI_MODE_STA) return;
    auto *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    ap_ = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    esp_netif_ip_info_t station{}, access{};
    if (!sta || !ap_ || esp_netif_get_ip_info(sta, &station) != ESP_OK ||
        esp_netif_get_ip_info(ap_, &access) != ESP_OK || access.ip.addr != inet_addr(host)) return;
    if (!inbox_) inbox_ = xQueueCreate(1, sizeof(Message));
    if (!inbox_) { result = PhonePairState::Storage; return; }
    xQueueReset(inbox_);
    address_ = host;
    const auto overlaps = [&](uint32_t ip) {
      return (station.ip.addr & station.netmask.addr) == (ip & station.netmask.addr);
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
    memcpy(config.ap.ssid, ssid, sizeof(ssid));
    config.ap.ssid_len = sizeof(ssid) - 1;
    static constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    password.resize(12);
    for (auto &letter : password) letter = alphabet[esp_random() & 31];
    memcpy(config.ap.password, password.data(), password.size());
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    config.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    config.ap.max_connection = 1;
    config.ap.beacon_interval = 100;
    ap_started_ = true;
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) { stop_network_(Result); return; }
    if (esp_wifi_set_config(WIFI_IF_AP, &config) != ESP_OK) { stop_network_(Result); return; }
    const auto dhcp = esp_netif_dhcps_start(ap_);
    if (dhcp != ESP_OK && dhcp != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) { stop_network_(Result); return; }
    httpd_config_t settings = HTTPD_DEFAULT_CONFIG();
    settings.max_open_sockets = 2;
    settings.recv_wait_timeout = 1;
    settings.send_wait_timeout = 1;
    settings.lru_purge_enable = true;
    settings.global_user_ctx = this;
    settings.global_user_ctx_free_fn = [](void *) {};
    settings.open_fn = &Portal::check_peer_;
    if (httpd_start(&listener_, &settings) != ESP_OK) { stop_network_(Result); return; }
    httpd_uri_t get{};
    get.uri = "/webclock-pair";
    get.method = HTTP_GET;
    get.handler = &Portal::show_;
    get.user_ctx = this;
    httpd_uri_t post = get;
    post.method = HTTP_POST;
    post.handler = &Portal::receive_;
    httpd_uri_t root = get;
    root.uri = "/";
    if (httpd_register_uri_handler(listener_, &get) != ESP_OK ||
        httpd_register_uri_handler(listener_, &root) != ESP_OK ||
        httpd_register_uri_handler(listener_, &post) != ESP_OK) { stop_network_(Result); return; }
    deadline_ = now + 300000;
    stage = Waiting;
    accepting_ = true;
  }

  bool confirm(WebClock &clock) {
    if (stage == Review) {
      if (review_has_more()) { review_offset_ += 104; return true; }
      clock.start_phone_pairing(std::move(pairing_));
      pairing_ = {};
      stage = Connecting;
    } else if (stage == Result && result != PhonePairState::Saved) close();
    else return false;
    return true;
  }

  void close() {
    if (stage == Closing) { after_close_ = Closed; pairing_ = {}; return; }
    if (stage == Connecting || (stage == Result && result == PhonePairState::Saved)) return;
    pairing_ = {};
    stop_network_(Closed);
  }

  bool tick(WebClock &clock, uint32_t now) {
    if ((stage == Waiting || stage == Review) && int32_t(now - deadline_) >= 0) {
      close();
      return true;
    }
    if (stage == Waiting) {
      Message message{};
      if (xQueueReceive(inbox_, &message, 0) != pdTRUE) return false;
      pairing_ = {message.url, message.group, message.code};
      review_offset_ = 0;
      stop_network_(Review);
      return true;
    }
    if (stage == Closing && stopped_ != StopState::Working) {
      if (stopped_ == StopState::Done) {
        xQueueReset(inbox_);
        stage = after_close_;
      } else {
        pairing_ = {};
        result = PhonePairState::Network;
        stage = Result;
        retry_stop_at_ = now + 2000;
      }
      return true;
    }
    if (stage == Result && stopped_ == StopState::Failed && int32_t(now - retry_stop_at_) >= 0) {
      stop_network_(Result);
      return true;
    }
    if (stage == Connecting && clock.phone_pair_state() != PhonePairState::Connecting) {
      result = clock.phone_pair_state();
      stage = Result;
      deadline_ = now + 1800;
      return true;
    }
    return false;
  }

  bool restart_due(uint32_t now) const {
    return stage == Result && result == PhonePairState::Saved && int32_t(now - deadline_) >= 0;
  }

  const char *status(deskclock::Language lang) const {
    if (stage == Waiting) return text(lang, "Join this Wi-Fi on your phone", "手機加入此 Wi-Fi", "スマホをこの Wi-Fi に接続");
    if (stage == Review) return text(lang, "Check your WebClock Server", "確認 WebClock 伺服器", "WebClock サーバーを確認");
    if (stage == Closing) return text(lang, "Closing setup Wi-Fi", "正在關閉配對熱點", "設定用 Wi-Fi を終了中");
    if (stage == Connecting) return text(lang, "Pairing...", "配對中…", "ペアリング中…");
    if (result == PhonePairState::Saved) return text(lang, "Paired. Restarting...", "已配對，正在重啟", "ペアリング完了、再起動中");
    if (result == PhonePairState::Clock) return text(lang, "Set the clock and try again", "請先校時再重試", "時刻を合わせて再試行");
    if (result == PhonePairState::Invitation) return text(lang, "Check the invitation and retry", "檢查邀請碼後重試", "招待を確認して再試行");
    if (result == PhonePairState::Storage) return text(lang, "Could not save pairing", "無法儲存配對", "ペアリングを保存できません");
    if (result == PhonePairState::Existing) return text(lang, "Use the existing pairing", "請使用原有配對", "既存のペアリングを使用");
    if (result == PhonePairState::Pending) return text(lang, "Retry with the original server", "請用原伺服器重試", "前のサーバーで再試行");
    if (result == PhonePairState::Server) return text(lang, "Update WebClock Server", "請更新 WebClock Server", "WebClock サーバーを更新");
    return text(lang, "Check Wi-Fi and Server", "請確認 Wi-Fi 和伺服器網址", "Wi-Fi とサーバーを確認");
  }

 private:
  struct Message { char url[321], group[33], code[7]; };
  httpd_handle_t listener_ = nullptr;
  QueueHandle_t inbox_ = nullptr;
  esp_netif_t *ap_ = nullptr;
  esp_netif_ip_info_t original_ap_{};
  const char *address_ = host;
  bool ap_started_ = false;
  bool ap_address_changed_ = false;
  std::atomic<bool> accepting_{false};
  uint32_t deadline_ = 0;
  uint32_t retry_stop_at_ = 0;
  size_t review_offset_ = 0;
  deskclock::Language language_ = deskclock::Language::English;
  PhonePairing pairing_;
  enum class StopState { Done, Working, Failed };
  std::atomic<StopState> stopped_{StopState::Done};
  Stage after_close_ = Closed;

  bool set_ap_ip_(const esp_netif_ip_info_t &ip) const {
    const auto stopped = esp_netif_dhcps_stop(ap_);
    return (stopped == ESP_OK || stopped == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) &&
           esp_netif_set_ip_info(ap_, &ip) == ESP_OK;
  }

  void stop_network_(Stage target) {
    accepting_ = false;
    password.clear();
    if (!ap_started_ && !listener_ && !ap_address_changed_) { stage = target; return; }
    after_close_ = target;
    stage = Closing;
    stopped_ = StopState::Working;
    if (xTaskCreate(stop_entry_, "webclock_ap_stop", 4096, this, 1, nullptr) != pdPASS) stopped_ = StopState::Failed;
  }

  static void stop_entry_(void *arg) {
    auto &portal = *static_cast<Portal *>(arg);
    if (portal.ap_started_ && esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK) {
      wifi_mode_t restored;
      portal.ap_started_ = esp_wifi_get_mode(&restored) != ESP_OK || restored != WIFI_MODE_STA;
    }
    if (portal.listener_ && httpd_stop(portal.listener_) == ESP_OK) portal.listener_ = nullptr;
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
    if (!accepting_) return false;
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
    if (!portal.active_station_(httpd_req_to_sockfd(req)) || !header_(req, "Host", portal.address_))
      return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
    const auto lang = portal.language_;
    const auto label = text(lang, "Paste the pairing details copied from the WebClock app",
                            "貼上從 WebClock App 複製的配對資料", "WebClock アプリでコピーした情報を貼り付けてください");
    std::string html = "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width, initial-scale=1\">"
                       "<title>WebClock</title><style>body{font:1rem system-ui;margin:2rem auto;padding:0 1rem;max-width:26rem}"
                       "textarea{display:block;width:100%;box-sizing:border-box;margin:1rem 0;font:inherit}"
                       "button{font:inherit;padding:.7rem 1rem}</style><h1>";
    html += title(lang);
    html += "</h1><form method=post action=/webclock-pair enctype=text/plain><label>";
    html += label;
    html += "<textarea required name=pair maxlength=600 rows=3 spellcheck=false autocapitalize=off autocomplete=off></textarea>"
            "</label><button>";
    html += text(lang, "Send to desk clock", "送到桌鐘", "時計に送信");
    html += "</button></form><p>";
    html += text(lang, "Then check the server address and press the center button on the clock.",
                 "送出後，在桌鐘核對伺服器網址並按中鍵。", "送信後、時計のサーバーアドレスを確認して中央ボタンを押してください。");
    html += "</p>";
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'");
    return httpd_resp_send(req, html.c_str(), html.size());
  }

  static esp_err_t receive_(httpd_req_t *req) {
    auto &portal = *static_cast<Portal *>(req->user_ctx);
    const auto origin = std::string("http://") + portal.address_;
    if (!portal.active_station_(httpd_req_to_sockfd(req)) ||
        !header_(req, "Host", portal.address_) || !header_(req, "Origin", origin.c_str()) ||
        !header_(req, "Content-Type", "text/plain")) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, nullptr);
    char data[640];
    if (!req->content_len || req->content_len >= sizeof(data))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    size_t read = 0;
    const int64_t deadline = esp_timer_get_time() + 2000000;
    while (read < req->content_len) {
      if (esp_timer_get_time() >= deadline) return ESP_FAIL;
      const int count = httpd_req_recv(req, data + read, req->content_len - read);
      if (count <= 0) return ESP_FAIL;
      read += count;
    }
    const std::string_view body(data, read);
    if (!body.starts_with("pair=") || !body.ends_with("\r\n"))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    const auto payload = body.substr(5, body.size() - 7);
    JsonDocument doc;
    if (deserializeJson(doc, payload.data(), payload.size()) || doc.size() != 3 || !doc["url"].is<std::string>() ||
        !doc["group"].is<std::string>() || !doc["code"].is<std::string>())
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    std::string normalized;
    serializeJson(doc, normalized);
    if (normalized != payload)
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    const PhonePairing pairing{doc["url"].as<std::string>(), doc["group"].as<std::string>(), doc["code"].as<std::string>()};
    if (!esphome::webclock::valid_phone_pairing(pairing))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing details");
    Message message{};
    memcpy(message.url, pairing.url.data(), pairing.url.size());
    memcpy(message.group, pairing.group.data(), pairing.group.size());
    memcpy(message.code, pairing.code.data(), pairing.code.size());
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_type(req, "text/plain; charset=UTF-8");
    const auto sent = httpd_resp_sendstr(req, text(portal.language_, "Check the Server and press the center button on the desk clock.",
                                               "請在桌鐘核對伺服器並按中鍵確認。", "時計でサーバーを確認し、中央ボタンを押してください。"));
    if (sent == ESP_OK && portal.accepting_) xQueueSend(portal.inbox_, &message, 0);
    return sent;
  }
};

inline Portal portal;
}  // namespace deskphone
