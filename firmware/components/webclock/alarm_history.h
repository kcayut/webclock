#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace esphome::webclock {

// Separate histories for each authority. Only occurrence keys are retained,
// never an alarm label, credential or the wall-clock high water mark.
enum class FireResult { None, Saved, Volatile, Skipped };

template<size_t Capacity> struct FireHistory {
  std::array<uint64_t, Capacity> keys{};
  int64_t latest{}, legacy{};
  uint64_t cursor{};

  bool seen(int64_t stamp, uint64_t key) const {
    return stamp == legacy || std::find(keys.begin(), keys.end(), key) != keys.end();
  }
  void add(int64_t stamp, uint64_t key) {
    latest = stamp;
    keys[cursor] = key;
    cursor = (cursor + 1) % Capacity;
  }
  void import_marker(int64_t marker) {
    // An older firmware knows only the minute. Suppress exactly that
    // minute on upgrade, including after a rollback to the previous build.
    if (marker > 0 && marker != latest) legacy = marker;
  }
};

// At maximum capacity this covers eight days of daily occurrences.
// The bound limits both RAM and the size of one NVS write.
using RemoteHistory = FireHistory<512>;
using LocalHistory = FireHistory<32>;
using DailyHistory = FireHistory<16>;

// Restoration suppresses the current minute only. A retained offline
// snapshot additionally requires the original wall-clock floor.
inline bool past_resume(int64_t minute, int64_t resume, bool retained) {
  return resume >= 0 && (retained ? minute > resume : minute != resume);
}

// Stable non-secret lookup key. Event reporting leases may rotate while
// the same schedule stays assigned to this clock.
inline uint64_t remote_key(std::string_view scope, std::string_view id, int64_t stamp) {
  uint64_t hash = 14695981039346656037ULL;
  auto mix = [&](uint8_t c) { hash = (hash ^ c) * 1099511628211ULL; };
  for (char c : scope) mix(c);
  mix(0);
  for (char c : id) mix(c);
  for (unsigned i = 0; i < 64; i += 8) mix(uint64_t(stamp) >> i);
  return hash ? hash : 1;
}

}  // namespace esphome::webclock
