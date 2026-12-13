#pragma once

#include <ArduinoJson.h>
#include <driver/usb_serial_jtag.h>
#include <nvs.h>
#include <lwip/inet.h>
#include "esphome/core/helpers.h"
#include "esphome/components/webclock/phone_pairing.h"

namespace deskusb {
constexpr size_t max_frame = 2480;
inline std::string frame;
inline bool discard = false;
inline bool reviewing = false;
inline uint32_t deadline = 0;
inline uint32_t confirm_until = 0;
inline bool active() { return deadline != 0; }
inline void clear() { frame.clear(); discard = false; reviewing = false; deadline = confirm_until = 0; }

inline bool text_field(JsonVariantConst field, size_t limit) {
  if (!field.is<const char *>()) return false;
  auto raw = field.as<JsonString>();
  if (raw.size() > limit) return false;
  for (size_t i = 0; i < raw.size(); ++i)
    if ((unsigned char) raw.c_str()[i] < 32 || raw.c_str()[i] == 127) return false;
  return true;
}
inline bool valid_url(const std::string &url, bool local_http) {
  const auto start = url.find("://");
  if (start == std::string::npos || url.size() <= start+3 || url[start+3] == '/' ||
      url.find_first_of("@?# \\") != std::string::npos) return false;
  if (url.starts_with("https://")) return true;
  if (!local_http || !url.starts_with("http://")) return false;
  const auto host = url.substr(7, url.find_first_of(":/",7)-7);
  in_addr ip{};
  if (inet_pton(AF_INET, host.c_str(), &ip) != 1) return false;
  const uint32_t n = ntohl(ip.s_addr);
  return (n >> 24) == 10 || (n >> 20) == 0xac1 || (n >> 16) == 0xc0a8;
}
inline bool valid(JsonDocument &doc) {
  if (!text_field(doc["url"], 320) || !text_field(doc["control"], 512) ||
      !text_field(doc["display"], 512)) return false;
  const bool control = doc["control"].as<JsonString>().size() != 0;
  const bool display = doc["display"].as<JsonString>().size() != 0;
  const bool local_http = control && !display && doc["local_http"].is<bool>() && doc["local_http"].as<bool>();
  if ((!control && !display) || !valid_url(doc["url"].as<std::string>(), local_http)) return false;
  if (doc.containsKey("ca") && (!text_field(doc["ca"], esphome::webclock::max_pairing_ca) ||
      !esphome::webclock::local_pairing_url(doc["url"].as<std::string>()) ||
      !esphome::webclock::valid_pairing_ca(doc["ca"].as<std::string>()))) return false;
  return doc["control_url"].isNull() ||
         (control && display && text_field(doc["control_url"], 320) && valid_url(doc["control_url"].as<std::string>(), true));
}
template<class Service> void restore(Service *service) {
  nvs_handle_t h;
  if (nvs_open("desk_usb", NVS_READONLY, &h) != ESP_OK) return;
  size_t size = 0;
  std::string saved;
  if (nvs_get_str(h, "profile", nullptr, &size) == ESP_OK && size && size <= max_frame+1) {
    saved.resize(size);
    if (nvs_get_str(h, "profile", saved.data(), &size) != ESP_OK) saved.clear();
    else saved.resize(size - 1);
  }
  nvs_close(h);
  JsonDocument doc;
  // An explicit unlink must also mask old credentials compiled into a factory image.
  if (saved == "unpaired") {
    service->set_usb_desk_profile("", "", "", "", "");
  } else if (!saved.empty() && !deserializeJson(doc,saved.c_str()) && valid(doc)) {
    service->set_usb_desk_profile(doc["url"].as<std::string>(), doc["control"].as<std::string>(),
                                  doc["display"].as<std::string>(), doc["control_url"] | "", doc["ca"] | "");
  }
}
inline void reply(const std::string &message) {
  const std::string line = "\nWCD1 " + message + "\n";
  usb_serial_jtag_write_bytes(line.data(), line.size(), pdMS_TO_TICKS(75));
}
inline void request_confirmation(uint32_t now) {
  if (confirm_until) return;
  confirm_until = now + 5000;
  reply("PAIR_CONFIRM?");
}
template<class Review, class Cancel, class Confirm> bool poll(uint32_t now, Review review, Cancel cancel, Confirm confirm) {
  uint8_t bytes[192];
  int n = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), 0);
  for (int i=0; i<n; ++i) {
    const char ch = bytes[i];
    if (ch != '\n') {
      if (frame.size() >= max_frame) discard = true;
      if (!discard) frame += ch;
      continue;
    }
    std::string message;
    message.swap(frame);
    if (discard) { discard=false; reply("INVALID"); continue; }
    if (message == "WCD1 HELLO") { reply("READY " + esphome::get_mac_address()); continue; }
    if (message == "WCD1 DESK_PAIR?") { reply("DESK_PAIR_READY"); continue; }
    if (reviewing) {
      if (message == "WCD1 PAIR_CANCEL") cancel();
      else if (message == "WCD1 PAIR_CONFIRM" && confirm_until && int32_t(now - confirm_until) < 0) {
        confirm_until = 0;
        confirm();
      }
      else reply("PAIR_BUSY");
      continue;
    }
    if (message.starts_with("WCD1 PAIR ")) {
      reviewing = review(std::string_view(message).substr(10));
      reply(reviewing ? "PAIR_REVIEW" : "INVALID");
      continue;
    }
    if (!message.starts_with("WCD1 SET ")) continue;
    JsonDocument doc;
    if (deserializeJson(doc,message.c_str()+9) || !valid(doc) || !doc["control_url"].isNull() || doc.containsKey("ca") ||
        doc["control"].as<JsonString>().size() == 0) {
      reply("INVALID");
      continue;
    }
    nvs_handle_t h;
    bool ok = false;
    if (nvs_open("desk_usb",NVS_READWRITE,&h) == ESP_OK) {
      ok = nvs_set_str(h,"profile",message.c_str()+9) == ESP_OK && nvs_commit(h) == ESP_OK;
      nvs_close(h);
    }
    reply(ok ? "SAVED" : "STORAGE_ERROR");
    if (ok) return true;
  }
  return false;
}
}  // namespace deskusb
