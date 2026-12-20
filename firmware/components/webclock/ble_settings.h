#pragma once

#include "phone_pairing.h"
#include <ArduinoJson.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>

namespace esphome::webclock::ble {

constexpr size_t HEADER = 9;
constexpr size_t MAX_PLAIN = HEADER + 32 + 64 + max_pairing_payload;
constexpr uint16_t KEEP_ALARM = 0xffff;
#ifdef USE_WEBCLOCK_MUSE
constexpr uint16_t ALARM_ENROLL = 0xfffe;
#endif
constexpr size_t NONCE = 12, TAG = 16;

inline bool valid_wifi(std::string_view ssid, std::string_view psk) {
  return !ssid.empty() && ssid.size() <= 32 && ssid.find_first_of("\r\n") == ssid.npos &&
      ssid.find('\0') == ssid.npos && (psk.empty() || (psk.size() >= 8 && psk.size() <= 64)) &&
      std::all_of(psk.begin(), psk.end(), [psk](unsigned char c) {
        return psk.size() == 64 ? std::isxdigit(c) : c >= 32 && c <= 126;
      });
}

// A join can consume the code before its reply reaches the desk. Keep the Wi-Fi change
// with the original attempt until both the issued identity and the network are durable.
inline void stage_wifi(JsonDocument &attempt, const PhonePairing &pairing) {
  if (pairing.wifi_ssid.empty()) return;
  attempt["wifi"]["ssid"] = pairing.wifi_ssid;
  attempt["wifi"]["psk"] = pairing.wifi_psk;
  attempt["wifi"]["origin"] = pairing.wifi_origin;
  attempt["wifi"]["group"] = pairing.group;
}

inline bool pending_wifi(const JsonDocument &attempt, PhonePairing &pairing) {
  const auto wifi = attempt["wifi"].as<JsonObjectConst>();
  if (!wifi["ssid"].is<std::string>() || !wifi["psk"].is<std::string>() ||
      !wifi["group"].is<std::string>() || !wifi["origin"].is<std::string>()) return false;
  PhonePairing pending{attempt["url"] | "", wifi["group"] | "", "", attempt["ca"] | ""};
  pending.resume_id = attempt["attempt"] | "";
  pending.wifi_ssid = wifi["ssid"].as<std::string>();
  pending.wifi_psk = wifi["psk"].as<std::string>();
  pending.wifi_origin = wifi["origin"].as<std::string>();
  if (!valid_phone_target(pending) || !pairing_id(pending.resume_id) || pending.wifi_origin.size() != 64 ||
      !valid_wifi(pending.wifi_ssid, pending.wifi_psk)) return false;
  pairing = std::move(pending);
  return true;
}

template<class Wifi> bool matches_wifi(const Wifi &wifi, const PhonePairing &pairing) {
  auto current = wifi.get_sta();
  return current.get_ssid() == pairing.wifi_ssid.c_str() && current.get_password() == pairing.wifi_psk.c_str();
}

enum class Resume { Superseded, VerifyCurrent, VerifyIdentity, SaveWifi, Complete };

inline Resume resume_action(const PhonePairing &pending, bool accepted, bool installed, std::string_view origin) {
  if (!installed && origin != pending.wifi_origin) return accepted ? Resume::Superseded : Resume::VerifyCurrent;
  if (!accepted) return Resume::VerifyIdentity;
  return installed ? Resume::Complete : Resume::SaveWifi;
}

template<class Wifi> void reload_wifi(Wifi &wifi) {
  // Starting with no in-memory STA selects ESPHome's persistent provisioning key.
  wifi.disable();
  wifi.clear_sta();
  wifi.enable();
}

template<class Wifi, class Fingerprint>
bool commit_wifi(Wifi &wifi, const PhonePairing &pairing, Fingerprint fingerprint) {
  // USB provisioning may have replaced the stored network while HTTPS was in flight.
  reload_wifi(wifi);
  if (matches_wifi(wifi, pairing)) return true;
  const auto saved = wifi.get_sta();
  if (fingerprint(saved) != pairing.wifi_origin) return !saved.get_ssid().empty();
  wifi.save_wifi_sta(pairing.wifi_ssid, pairing.wifi_psk);
  reload_wifi(wifi);
  return matches_wifi(wifi, pairing);
}

struct Settings {
  std::string_view ssid, psk, pairing;
#ifdef USE_WEBCLOCK_MUSE
  std::string_view alarm_key;
#endif
  uint16_t alarm{KEEP_ALARM};
  uint32_t timestamp{0};

  bool decode(std::string_view body) {
    *this = {};
    const auto *p = reinterpret_cast<const uint8_t *>(body.data());
    if (body.size() < HEADER || p[0] != 1 || body.size() < HEADER + p[1] + p[2]) return false;
    ssid = body.substr(HEADER, p[1]);
    psk = body.substr(HEADER + p[1], p[2]);
    pairing = body.substr(HEADER + p[1] + p[2]);
    alarm = uint16_t(p[3]) << 8 | p[4];
    timestamp = uint32_t(p[5]) << 24 | uint32_t(p[6]) << 16 | uint32_t(p[7]) << 8 | p[8];
#ifdef USE_WEBCLOCK_MUSE
    if (alarm == ALARM_ENROLL) {
      if (!ssid.empty() || !psk.empty() || timestamp || pairing.size() != 32) return false;
      alarm_key = pairing;
      pairing = {};
      return true;
    }
#endif
    // A pairing or Wi-Fi change must never edit the daily alarm as a side effect.
    if (alarm != KEEP_ALARM) return alarm < 2880 && body.size() == HEADER && !timestamp;
    if ((!ssid.empty() || !psk.empty()) && !valid_wifi(ssid, psk)) return false;
    if (timestamp && (timestamp < 1704067200u || timestamp >= 4102444800u)) return false;
    return pairing.size() <= max_pairing_payload && (timestamp || !ssid.empty() || !pairing.empty());
  }
};

// One length-prefixed GCM envelope per QR. ATT writes with response are ordered.
template <size_t MaxPlain, size_t MinPlain> struct EnvelopeFrame {
  std::array<uint8_t, NONCE + MaxPlain + TAG> data{};
  size_t size{0}, expected{0};

  bool append(const uint8_t *chunk, size_t length) {
    if (!length || length > 20 || complete()) return false;
    if (!size) {
      if (length < 3) return false;
      expected = size_t(chunk[0]) << 8 | chunk[1];
      if (expected < NONCE + MinPlain + TAG || expected > data.size()) return false;
      chunk += 2;
      length -= 2;
    }
    if (length > expected - size) return false;
    memcpy(data.data() + size, chunk, length);
    size += length;
    return true;
  }
  bool complete() const { return size && size == expected; }
};

using Frame = EnvelopeFrame<MAX_PLAIN, HEADER>;

bool open(std::string &qr);
void close();
bool take(std::string &body);

#ifdef USE_WEBCLOCK_MUSE
bool set_alarm_key(const uint8_t *key);
bool alarm_active();
bool take_alarm_request(std::string &json, uint32_t &ticket);
void reply_alarm(uint32_t ticket, const std::string &json);
#endif

}  // namespace esphome::webclock::ble
