#pragma once

#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

namespace esphome::webclock {

enum class VoiceTool { Timer, Pomodoro, Stopwatch, Sound, Display, Clock };
enum class VoiceVerb { Start, Pause, Resume, Reset, Status, Stop, Next, Confirm, ShowPage, SpeakTime };
enum class VoiceSound { All, Alarm, Timer, Pomodoro, Preview, Prompt };
enum class VoicePage { Clock, World, Alarm, Calendar, Timer, Pomodoro, Stopwatch, Voice, Settings };
enum class VoiceIntent { None, Clarify, Unsupported, NoSound, ModelUnavailable, Expired, Saved, Queued, TtsUnavailable };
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
};

struct FreeVoicePcm { void operator()(uint8_t *data) const { std::free(data); } };

struct VoicePcm {
  std::unique_ptr<uint8_t, FreeVoicePcm> data;
  size_t size{0};
};

struct VoiceReply {
  int status{0};
  VoiceCommand command;
  VoiceIntent intent{};
  VoicePcm pcm;
  int64_t expires_at_ms{0};
};

struct VoiceResult {
  VoiceStatus status{VoiceStatus::InvalidState};
  uint32_t seconds{0};
  const char *phase{nullptr};
  const char *stage{nullptr};
  uint8_t round{0};
};

inline constexpr std::array<std::string_view, 6> voice_tools{"timer", "pomodoro", "stopwatch", "sound", "display", "clock"};
inline constexpr std::array<std::string_view, 10> voice_verbs{
    "start", "pause", "resume", "reset", "status", "stop", "next", "confirm", "show_page", "speak_time"};
inline constexpr std::array<std::string_view, 6> voice_sounds{"all", "alarm", "timer", "pomodoro", "preview", "prompt"};
inline constexpr std::array<std::string_view, 9> voice_pages{
    "clock", "world", "alarm", "calendar", "timer", "pomodoro", "stopwatch", "voice", "settings"};
inline constexpr uint16_t voice_timer_max_seconds = 5999;
inline constexpr size_t voice_pcm_max_bytes = 128'000;
inline constexpr char remote_voice_manifest[] = "1 timer.start@1";

inline bool remote_voice_fresh(uint64_t now, uint64_t received, int64_t wall_ms, int64_t expires_ms) {
  return (now < received || now - received < 1500) && expires_ms > wall_ms && expires_ms <= wall_ms + 15'000;
}

inline bool voice_supported(VoiceTool tool, VoiceVerb verb) {
  switch (tool) {
    case VoiceTool::Sound: return verb == VoiceVerb::Stop;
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
  value += ",alarm.create@1,calendar.create@1,reminder.create@1";
  return value;
}

}  // namespace esphome::webclock
