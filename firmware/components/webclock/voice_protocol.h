#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

namespace esphome::webclock {

enum class VoiceTool { Timer, Pomodoro, Stopwatch, Sound, Display, Clock };
enum class VoiceVerb { Start, Pause, Resume, Reset, Status, Stop, Next, Confirm, ShowPage, SpeakTime, Snooze };
enum class VoiceSound { All, Alarm, Timer, Pomodoro, Preview, Prompt };
enum class VoicePage { Clock, World, Alarm, Calendar, Timer, Pomodoro, Stopwatch, Voice, Settings };
enum class VoiceIntent { None, Clarify, Unsupported, NoSound, ModelUnavailable, Expired, Saved, Queued, TtsUnavailable, Answered };
enum class VoiceStatus { Applied, InvalidState, Expired, Playing };

struct VoiceSoundState {
  VoiceSound local{VoiceSound::All};
  uint32_t local_start{0}, server_start{0};
  uint64_t preview_start{0};
  bool server{false}, preview{false};

  bool active() const { return local != VoiceSound::All || server || preview; }
  bool operator==(const VoiceSoundState &) const = default;

  bool pause_after_wake(const VoiceSoundState &sound_at_wake, uint64_t now, uint64_t wake_until) const {
    return active() && now < wake_until && *this == sound_at_wake;
  }

  static bool match(VoiceSound request, VoiceSound playing) {
    return playing != VoiceSound::All && (request == VoiceSound::All || request == playing ||
        (request == VoiceSound::Prompt && playing != VoiceSound::Alarm));
  }

  std::string sources() const {
    std::string result;
    if (server || local == VoiceSound::Alarm) result = "alarm";
    if (local == VoiceSound::Timer || local == VoiceSound::Pomodoro) {
      if (!result.empty()) result += ',';
      result += local == VoiceSound::Timer ? "timer" : "pomodoro";
    }
    if (preview) {
      if (!result.empty()) result += ',';
      result += "preview";
    }
    return result;
  }
};

struct VoiceCommand {
  std::array<char, 33> id{};
  VoiceTool tool{};
  VoiceVerb verb{};
  VoiceSound sound{};
  uint16_t seconds{0};
  VoicePage page{};
  uint8_t slot{0}, label{0};  // 1-based. Zero leaves the target unspecified.
  bool additional{false};
};

struct FreeVoicePcm { void operator()(uint8_t *data) const { std::free(data); } };

struct VoicePcm {
  std::unique_ptr<uint8_t, FreeVoicePcm> data;
  size_t size{0};
};

using VoiceText = std::array<char, 193>;
struct PhraseLabel {
  VoiceText version{}, text{};
  unsigned position{}, total{};
  bool confirmed{};
};

struct VoiceReply {
  int status{0};
  VoiceCommand command;
  VoiceIntent intent{};
  VoicePcm pcm;
  int64_t expires_at_ms{0};
  std::array<char, 33> feedback_id{};
  VoiceText answer{};
};

struct VoiceFeedback {
  int status{0};
  VoiceText text{};
  VoicePcm pcm;
};

struct VoiceResult {
  VoiceStatus status{VoiceStatus::InvalidState};
  uint32_t seconds{0};
  const char *phase{nullptr};
  const char *stage{nullptr};
  uint8_t round{0};
};

inline constexpr std::array<std::string_view, 6> voice_tools{"timer", "pomodoro", "stopwatch", "sound", "display", "clock"};
inline constexpr std::array<std::string_view, 11> voice_verbs{
    "start", "pause", "resume", "reset", "status", "stop", "next", "confirm", "show_page", "speak_time", "snooze"};
inline constexpr std::array<std::string_view, 6> voice_sounds{"all", "alarm", "timer", "pomodoro", "preview", "prompt"};
inline constexpr std::array<std::string_view, 9> voice_pages{
    "clock", "world", "alarm", "calendar", "timer", "pomodoro", "stopwatch", "voice", "settings"};
inline constexpr uint16_t voice_timer_max_seconds = 5999;
inline constexpr uint8_t timer_slots = 3;
inline constexpr std::array<std::string_view, 6> timer_labels{"", "noodles", "tea", "laundry", "oven", "nap"};
inline constexpr size_t voice_pcm_max_bytes = 128'000;
inline constexpr char remote_voice_manifest[] = "1 timer.start@1";

inline constexpr size_t voice_min_active_bytes = 3840;  // 120 ms of active post-wake samples at 16 kHz.

inline size_t voice_activity_bytes(const uint8_t *pcm, size_t size, int *wake_floor = nullptr, bool continuing = false) {
  // Once the word starts, keep softer syllables above the room's noise floor.
  const int threshold = wake_floor ? std::clamp(2 * *wake_floor, continuing ? 110 : 200, 480) : 250;
  size_t active = 0, crossings = 0;
  int64_t sum = 0, level = 0;
  int sign = 0;
  for (size_t i = 1; i < size; i += 2) {
    const int16_t sample = uint16_t(pcm[i - 1]) | (uint16_t(pcm[i]) << 8);
    const auto magnitude = std::abs(int(sample));
    sum += sample;
    level += magnitude;
    if (magnitude >= threshold) active += 2;
    if (sample) {
      const int next = sample < 0 ? -1 : 1;
      if (sign && sign != next) ++crossings;
      sign = next;
    }
  }
  const size_t samples = size / 2;
  // Follow quieter rooms immediately. A voiced syllable must not raise the floor in one frame.
  if (wake_floor && samples) *wake_floor = std::min(int(level / samples), *wake_floor + 1);
  // Reject quiet, DC-heavy and fast-alternating frames before accumulating duration.
  return level < int64_t(threshold * samples) || std::abs(sum) * 4 > level * 3 || crossings * 5 > samples * 2 ? 0 : active;
}

inline bool voice_feedback_current(uint32_t reply_turn, uint32_t wake_turn, uint64_t now, uint64_t expires) {
  return reply_turn == wake_turn && now < expires;
}

inline bool remote_voice_fresh(uint64_t now, uint64_t received, int64_t wall_ms, int64_t expires_ms) {
  return (now < received || now - received < 1500) && expires_ms > wall_ms && expires_ms <= wall_ms + 15'000;
}

inline bool voice_supported(VoiceTool tool, VoiceVerb verb) {
  switch (tool) {
    case VoiceTool::Sound: return verb == VoiceVerb::Stop || verb == VoiceVerb::Snooze;
    case VoiceTool::Display: return verb == VoiceVerb::Next || verb == VoiceVerb::Confirm || verb == VoiceVerb::ShowPage;
    case VoiceTool::Clock: return verb == VoiceVerb::SpeakTime;
    default: return verb <= VoiceVerb::Status;
  }
}

inline std::string voice_manifest() {
  std::string value = "1 ";
  for (size_t tool = 0; tool < voice_tools.size(); ++tool) {
    for (size_t verb = 0; verb < voice_verbs.size(); ++verb) {
      if (!voice_supported(static_cast<VoiceTool>(tool), static_cast<VoiceVerb>(verb))) continue;
      if (value.size() > 2) value += ',';
      value += voice_tools[tool];
      value += '.';
      value += voice_verbs[verb];
      value += "@1";
    }
  }
  value += ",timer.multi@1,alarm.create@1,calendar.create@1,reminder.create@1,feedback.show@1";
  return value;
}

}  // namespace esphome::webclock
