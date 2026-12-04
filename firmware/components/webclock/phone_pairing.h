#pragma once

#include <string>
#include <string_view>

namespace esphome::webclock {

struct PhonePairing {
  std::string url, group, code;
};

struct PhonePairAttempt {
  std::string id, token;
};

enum class PhonePairState { Idle, Connecting, Saved, Network, Invitation, Clock, Storage, Existing, Pending, Server };

inline bool pairing_id(std::string_view id) {
  return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

inline bool valid_phone_pairing(const PhonePairing &pairing) {
  constexpr std::string_view alphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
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
  return pairing_id(pairing.group) && pairing.code.size() == 6 &&
         pairing.code.find_first_not_of(alphabet) == std::string::npos;
}

}  // namespace esphome::webclock
