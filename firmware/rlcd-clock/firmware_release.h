#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace rlcd_update {

constexpr uint32_t slot_bytes = 6 * 1024 * 1024;
constexpr size_t manifest_limit = 320;
constexpr std::string_view format = "WebClock-RLCD-S3-4.2-v1 ";
constexpr std::string_view releases = "https://github.com/kcayut/webclock/releases/";
constexpr char manifest_url[] = "https://github.com/kcayut/webclock/releases/latest/download/webclock-rlcd-v1.txt";

enum class State {
  Checking, Offline, NeedTime, Missing, Current, Available, Confirm, LowPower, NeedUSB,
  Transfer, NetworkError, Invalid, WriteError, Restart, Booting, Private, NoMemory, Cancelled,
  Verified, WaitAlarm, WaitSnooze, WaitSetup, WaitPower, SaveError
};

constexpr bool staged(State state) {
  return state == State::Verified || state == State::WaitAlarm ||
         state == State::WaitSnooze || state == State::WaitSetup || state == State::WaitPower;
}

// Keep the verified image inactive until it is safe to flush settings and reboot.
// A new alarm during the short "restarting" notice resets the quiet period.
struct RestartGate {
  uint32_t since{};
  State next(State previous, uint32_t now, bool ringing, bool snoozing, bool setup) {
    if (!staged(previous)) return previous;
    if (ringing) return State::WaitAlarm;
    if (snoozing) return State::WaitSnooze;
    if (setup) return State::WaitSetup;
    if (previous == State::WaitPower) return now - since >= 5000 ? State::Restart : State::WaitPower;
    if (previous != State::Verified) since = now;
    return now - since >= 350 ? State::Restart : State::Verified;
  }
};

// Use the existing ESPHome preference keys. The main loop calls this before
// selecting the boot slot, while it can still abort the update on a write error.
template<typename Preferences, typename... Globals>
bool flush_settings(Preferences *store, Globals *...settings) {
  if (!store) return false;
  (settings->update(), ...);
  return store->sync();
}

struct Release {
  std::string version;
  uint32_t size{};
  std::array<uint8_t, 32> digest{};

  std::string url() const {
    return std::string(releases) + "download/v" + version + "/webclock-rlcd.bin";
  }
};

// A package cannot choose its download host or redirect a clock to an arbitrary URL.
inline bool allowed_url(std::string_view url) {
  return url.size() <= 3072 && url.find_first_of(" \r\n\t\\#") == url.npos &&
      (url.starts_with(releases) || url.starts_with("https://release-assets.githubusercontent.com/") ||
       url.starts_with("https://objects.githubusercontent.com/"));
}

inline bool number(std::string_view text, uint32_t &value) {
  if (text.empty() || text.size() > 7 || (text.size() > 1 && text.front() == '0')) return false;
  value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + c - '0';
  }
  return true;
}

inline bool version_code(std::string_view text, uint32_t &code) {
  code = 0;
  for (int part = 0; part < 3; ++part) {
    const auto end = text.find('.');
    uint32_t value;
    if ((end == text.npos) != (part == 2) || !number(text.substr(0, end), value) || value > 999) return false;
    code = code * 1000 + value;
    if (part < 2) text.remove_prefix(end + 1);
  }
  return true;
}

inline bool decode(std::string_view text, uint8_t *bytes, size_t size) {
  if (text.size() != size * 2) return false;
  for (size_t i = 0; i < size; ++i) {
    unsigned value = 0;
    for (const char c : text.substr(i * 2, 2)) {
      if (c >= '0' && c <= '9') value = value * 16 + c - '0';
      else if (c >= 'a' && c <= 'f') value = value * 16 + c - 'a' + 10;
      else return false;
    }
    bytes[i] = value;
  }
  return true;
}

// The signature covers the entire first line, including the board, version, byte count and SHA-256.
template<class Verify>
State parse(std::string_view body, std::string_view installed, Release &release, Verify verify) {
  if (body.size() > manifest_limit || !body.starts_with(format) || !body.ends_with('\n')) return State::Invalid;
  const auto end = body.find('\n');
  if (end == body.size() - 1) return State::Invalid;
  const auto signature = body.substr(end + 1, body.size() - end - 2);
  std::array<uint8_t, 72> der{};
  const auto count = signature.size() / 2;
  if (count < 8 || count > der.size() || !decode(signature, der.data(), count) ||
      !verify(body.substr(0, end + 1), der.data(), count)) return State::Invalid;

  auto line = body.substr(format.size(), end - format.size());
  const auto split = line.find(' ');
  uint32_t current, incoming;
  if (split == line.npos || !version_code(installed, current) ||
      !version_code(line.substr(0, split), incoming)) return State::Invalid;
  Release candidate;
  candidate.version = line.substr(0, split);
  line.remove_prefix(split + 1);
  const auto space = line.find(' ');
  if (space == line.npos || !number(line.substr(0, space), candidate.size) ||
      candidate.size < 65536 || candidate.size > slot_bytes ||
      !decode(line.substr(space + 1), candidate.digest.data(), candidate.digest.size())) return State::Invalid;
  if (incoming <= current) return State::Current;
  release = std::move(candidate);
  return State::Available;
}

}  // namespace rlcd_update
