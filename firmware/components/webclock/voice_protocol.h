#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace esphome::webclock {

enum class VoiceTool { Timer, Pomodoro, Stopwatch, Sound };
enum class VoiceVerb { Start, Pause, Resume, Reset, Status, Stop };
enum class VoiceSound { All, Alarm, Timer, Pomodoro, Preview, Prompt };
enum class VoiceIntent { None, Clarify, Unsupported, NoSound, ModelUnavailable, Expired };
enum class VoiceStatus { Applied, InvalidState, Expired };

struct VoiceSoundState {
  VoiceSound local{VoiceSound::All};
  uint32_t local_start{0}, server_start{0};
  uint64_t preview_start{0};
  bool server{false}, preview{false};

  bool active() const { return local != VoiceSound::All || server || preview; }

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
};

struct VoiceReply {
  int status{0};
  VoiceCommand command;
  VoiceIntent intent{};
};

struct VoiceResult {
  VoiceStatus status{VoiceStatus::InvalidState};
  uint32_t seconds{0};
  const char *phase{nullptr};
  const char *stage{nullptr};
  uint8_t round{0};
};

inline constexpr std::array<std::string_view, 4> voice_tools{"timer", "pomodoro", "stopwatch", "sound"};
inline constexpr std::array<std::string_view, 6> voice_verbs{"start", "pause", "resume", "reset", "status", "stop"};
inline constexpr std::array<std::string_view, 6> voice_sounds{"all", "alarm", "timer", "pomodoro", "preview", "prompt"};
inline constexpr uint16_t voice_timer_max_seconds = 5999;

inline bool voice_supported(VoiceTool tool, VoiceVerb verb) {
  return (tool == VoiceTool::Sound) == (verb == VoiceVerb::Stop);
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
  return value;
}

}  // namespace esphome::webclock
