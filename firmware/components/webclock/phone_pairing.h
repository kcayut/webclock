#pragma once

#include <charconv>
#include <string>
#include <string_view>

namespace esphome::webclock {

struct PhonePairing {
  std::string url, group, code, ca{};
  std::string wifi_ssid{}, wifi_psk{}, wifi_origin{}, resume_id{};  // Local only, never sent to the server.
};

struct PhonePairAttempt {
  std::string id, token;
};

enum class PhonePairState { Idle, Connecting, Saved, Network, Invitation, Clock, Storage, Existing, Pending, Server,
                            Unpaired, UnpairedByServer, UnpairedLocally, UnpairStorage };

inline bool pairing_id(std::string_view id) {
  return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

inline constexpr size_t max_pairing_ca = 640;
inline constexpr size_t max_pairing_payload = 1280;

inline bool valid_pairing_ca(std::string_view ca) {
  return ca.empty() || (ca.size() >= 128 && ca.size() <= max_pairing_ca && ca.size() % 4 == 0 &&
      ca.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") ==
      std::string_view::npos);
}

inline bool local_pairing_url(std::string_view url) {
  if (!url.starts_with("https://")) return false;
  const auto address = url.substr(8);
  auto host = address.substr(0, address.find_first_of(":/"));
  if (host.size() > 6 && host.ends_with(".local")) return true;
  unsigned octets[4]{};
  for (size_t i = 0; i < 4; ++i) {
    const auto dot = host.find('.');
    const auto field = host.substr(0, dot);
    if (field.empty()) return false;
    const auto end = field.data() + field.size();
    const auto decoded = std::from_chars(field.data(), end, octets[i]);
    if (decoded.ec != std::errc{} || decoded.ptr != end || octets[i] > 255) return false;
    if ((dot == std::string_view::npos) != (i == 3)) return false;
    if (dot != std::string_view::npos) host.remove_prefix(dot + 1);
  }
  return octets[0] == 10 || (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31) ||
      (octets[0] == 192 && octets[1] == 168);
}

inline bool valid_phone_target(const PhonePairing &pairing) {
  const std::string_view url = pairing.url;
  if (!url.starts_with("https://") || url.size() > 320 || url.back() == '/' ||
      url.find_first_of("@?#\\") != std::string_view::npos) return false;
  for (const unsigned char c : url)
    if (c <= 32 || c >= 127) return false;
  const auto rest = url.substr(8);
  const auto authority = rest.substr(0, rest.find('/'));
  if (authority.empty() || authority.size() > 96 || authority.front() == ':' || authority == "[]") return false;
  if (authority.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]") !=
      std::string_view::npos) return false;
  return valid_pairing_ca(pairing.ca) && (pairing.ca.empty() || local_pairing_url(url)) &&
         (pairing.group.empty() || pairing_id(pairing.group));
}

inline bool valid_phone_pairing(const PhonePairing &pairing) {
  constexpr std::string_view alphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
  return valid_phone_target(pairing) && pairing.code.size() == 6 &&
         pairing.code.find_first_not_of(alphabet) == std::string::npos;
}

}  // namespace esphome::webclock
