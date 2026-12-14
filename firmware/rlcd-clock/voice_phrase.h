#pragma once

#if __has_include("esphome/components/webclock/voice_protocol.h")
#include "esphome/components/webclock/voice_protocol.h"
#else
#include "voice_protocol.h"
#endif
#include "menu.h"
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <mutex>
#include <span>

namespace rlcd_voice {

// One spectrum per 32 ms echo-cancelled microphone frame. No PCM in a saved phrase.
struct Spectrum {
  static constexpr size_t bytes = 512 * sizeof(int16_t);
  std::array<int8_t, 16> bands{};
  bool silent() const { return bands == Spectrum{}.bands; }

  static Spectrum extract(const uint8_t *pcm) {
    if (!esphome::webclock::voice_activity_bytes(pcm, bytes)) return {};
    // Goertzel coefficients 2 cos(2 pi f / 16000), from 250 Hz to 4750 Hz.
    constexpr float coefficients[] = {1.9903695f, 1.9783530f, 1.9615706f, 1.9400625f, 1.9138807f, 1.8830881f,
      1.8477591f, 1.8079786f, 1.7638425f, 1.6629392f, 1.5460209f, 1.3431179f, 1.1111405f, 0.7653669f,
      0.1960343f, -0.5805694f};
    Spectrum frame;
    float energy[16]{}, peak = 1, mean = 0;
    float previous = 0;
    for (size_t offset = 0; offset < bytes; offset += 128) {
      float filtered[64];
      for (size_t i = 0; i < std::size(filtered); ++i) {
        const auto *sample = pcm + offset + 2 * i;
        const int16_t value = uint16_t(sample[0]) | (uint16_t(sample[1]) << 8);
        filtered[i] = value - 0.94f * previous;
        previous = value;
      }
      for (size_t k = 0; k < frame.bands.size(); ++k) {
        const float c = coefficients[k];
        float a = 0, b = 0;
        for (float sample : filtered) {
          const float next = sample + c * a - b;
          b = a;
          a = next;
        }
        energy[k] += a * a + b * b - c * a * b;
        peak = std::max(peak, energy[k]);
      }
    }
    for (auto &value : energy) {
      value = std::log2(std::max(value, peak / 4096));
      mean += value / 16;
    }
    for (size_t i = 0; i < frame.bands.size(); ++i) frame.bands[i] = std::round(4 * (energy[i] - mean));
    return frame;
  }

  int cost(const Spectrum &other) const {
    int total = 0;
    for (size_t k = 0; k < bands.size(); ++k) {
      const int delta = int(bands[k]) - other.bands[k];
      total += delta * delta;
    }
    return total / int(bands.size());
  }
};

using Frames = std::span<const Spectrum>;

// Keep the size of each stored sample independent of the two-word input buffer.
struct Phrase {
  static constexpr int minimum = 10;
  static constexpr int capacity = 62;  // Just under two seconds.
  std::array<Spectrum, capacity> frames{};
  uint8_t length = 0;

  Frames view() const { return length <= capacity ? Frames(frames.data(), length) : Frames{}; }

  static bool valid(Frames frames) {
    const int length = frames.size();
    if (length < minimum || length > capacity) return false;
    // A sustained tone or steady fan is not a useful phrase.
    int change = 0;
    for (int i = 4; i < length; ++i) change += frames[i].cost(frames[i - 4]);
    return change >= 24 * (length - 4);
  }

  // One DTW pass scores every possible prefix (or suffix when reversed).
  // This avoids running a new alignment for each possible word boundary.
  auto distances(Frames input, bool reverse = false) const {
    std::array<int, capacity + 1> scores, row;
    scores.fill(10000);
    const int n = std::min({int(input.size()), capacity, 3 * length / 2});
    if (length < minimum || length > capacity || 3 * n < 2 * length) return scores;
    std::fill_n(row.begin(), length + 1, 1'000'000);
    row[0] = 0;
    for (int i = 1; i <= n; ++i) {
      const auto &frame = reverse ? input[input.size() - i] : input[i - 1];
      int diagonal = row[0];
      row[0] = 1'000'000;
      for (int j = 1; j <= length; ++j) {
        const int above = row[j];
        row[j] = frame.cost(frames[reverse ? length - j : j - 1]) +
                 std::min(diagonal, std::min(above, row[j - 1]) + 12);
        diagonal = above;
      }
      if (i >= minimum && 3 * i >= 2 * length) scores[i] = 2 * row[length] / (i + length);
    }
    return scores;
  }
};

struct PhraseInput {
  static constexpr int gap = 6;
  static constexpr int capacity = 2 * Phrase::capacity + gap - 1;
  std::array<Spectrum, capacity> frames{};
  std::bitset<capacity> pauses;
  int length = 0, quiet = 0, active = 0;
  bool overflow = false;

  Frames view() const { return Frames(frames).first(length); }
  void reset() { quiet = active = length = 0; overflow = false; }

  // Keep short gaps between syllables. A continuous sound must end before another attempt.
  bool append(const Spectrum &frame, bool pair = false) {
    if (frame.silent()) {
      if (!active || ++quiet < gap) return false;
      if (!overflow && active >= 9) {
        // Smooth across frame boundaries so shifting the onset does not change the word.
        auto previous = frames[0];
        for (int i = 0; i < length; ++i) {
          const auto current = frames[i];
          const auto &next = frames[std::min(i + 1, length - 1)];
          if (pair) pauses[i] = current.silent();
          for (size_t k = 0; k < current.bands.size(); ++k)
            frames[i].bands[k] = (previous.bands[k] + 5 * current.bands[k] + next.bands[k]) / 7;
          previous = current;
        }
      }
      const bool complete = !overflow && active >= 9 && (length > Phrase::capacity || Phrase::valid(view()));
      if (!complete) reset();
      return complete;
    }
    if (overflow) { quiet = 0; return false; }
    if (length + quiet >= (pair ? capacity : Phrase::capacity)) {
      overflow = true;
      quiet = 0;
      return false;
    }
    while (quiet > 0) {
      frames[length++] = {};
      --quiet;
    }
    frames[length++] = frame;
    ++active;
    return false;
  }
};

struct PhraseProfile {
  std::array<Phrase, 3> samples{};

  bool consistent(Frames phrase, size_t count) const {
    if (!Phrase::valid(phrase)) return false;
    for (size_t i = 0; i < count; ++i)
      if (samples[i].distances(phrase)[phrase.size()] > 16) return false;
    return true;
  }

  bool valid() const {
    for (size_t i = 0; i < samples.size(); ++i)
      if (!consistent(samples[i].view(), i)) return false;
    return true;
  }

  bool present() const { return samples.back().length != 0; }

  bool matches(Frames phrase, int limit = 11) const {
    if (!present() || !Phrase::valid(phrase)) return false;
    int votes = 0;
    for (const auto &sample : samples)
      if (sample.distances(phrase)[phrase.size()] <= limit && ++votes == 2) return true;
    return false;
  }

  // Locate each word independently. Forcing a split can absorb an extra syllable
  // (such as a negation) into either word. The median requires two of three takes.
  int best_length(Frames input, bool suffix) const {
    const auto a = samples[0].distances(input, suffix);
    const auto b = samples[1].distances(input, suffix);
    const auto c = samples[2].distances(input, suffix);
    int best = 0, lowest = 10000;
    for (int i = Phrase::minimum; i <= Phrase::capacity; ++i) {
      const int score = std::clamp(c[i], std::min(a[i], b[i]), std::max(a[i], b[i]));
      if (score < lowest) {
        best = i;
        lowest = score;
      }
    }
    // Linked speech shortens the wake word's ending. Allow more variation
    // only for that shortened prefix, never for the final stop phrase.
    const int mean = (samples[0].length + samples[1].length + samples[2].length) / 3;
    const int limit = suffix ? 15 : (best * 8 <= mean * 7 ? 20 : 14);
    return lowest <= limit ? best : 0;
  }
};

class PhraseDetector {
 public:
  using Sound = esphome::webclock::VoiceSoundState;
  enum Mode { Idle, Wake, Stop, Learn, TestStop, Command, Drain };

  void mic(const uint8_t *pcm, size_t size) {
    if (size != Spectrum::bytes) return;
    std::lock_guard guard(lock_);
    auto &input = buffers_[writing_];
    if (mode_ == Drain) {
      input.quiet = esphome::webclock::voice_activity_bytes(pcm, size) ? 0 : std::min(input.quiet + 1, PhraseInput::gap);
    } else if (mode_ != Idle && !pending_) {
      pending_ = input.append(Spectrum::extract(pcm), mode_ == Stop || mode_ == TestStop);
    }
  }

  bool awaiting_quiet() {
    std::lock_guard guard(lock_);
    return mode_ == Drain && buffers_[writing_].quiet < PhraseInput::gap;
  }

  bool checking_stop() {
    std::lock_guard guard(lock_);
    const auto &input = buffers_[writing_];
    return mode_ == Command && input.active && !input.overflow;
  }

  // Discard partial or completed samples across mode changes and distinct rings.
  const PhraseInput *read(Mode mode, const Sound &sound) {
    std::lock_guard guard(lock_);
    // The next syllable can arrive between recognizing the wake and starting capture.
    if (mode_ == Wake && mode == Command) mode_ = Command;
    if (mode_ != mode || (mode == Stop && sound_ != sound)) {
      mode_ = mode;
      sound_ = sound;
      pending_ = false;
      buffers_[writing_].reset();
    }
    if (!pending_) return nullptr;
    // The main loop owns the completed buffer until the next read.
    const auto *ready = &buffers_[writing_];
    writing_ = !writing_;
    buffers_[writing_].reset();
    pending_ = false;
    return ready;
  }

 private:
  std::mutex lock_;
  Mode mode_ = Idle;
  Sound sound_{};
  PhraseInput buffers_[2];
  bool writing_ = false, pending_ = false;
};

class PersonalWords {
 public:
  using Key = deskclock::Menu::Key;
  using Sound = PhraseDetector::Sound;
  enum Step { Options, Listening, Next, Save, Erase };
  enum Action { Record, Test, Remove };
  enum Notice { None, Retry, TooSimilar, Matched, Saved, Removed, StorageError, Disabled, MicUnavailable, SayStop, Interrupted };
  enum Event { Nothing, Redraw, WakeClock, ListenForStop, StopRing, DiscardStop };
  static constexpr size_t repeats = 3;
  PhraseDetector detector;
  PhraseProfile profiles[2]{};
  Step step = Options;
  Action action = Record;
  Notice notice = None;
  bool stop = false;
  size_t count = 0;

  void open(bool stop_word) {
    stop = stop_word;
    reset_();
  }

  bool has_word() const { return profiles[stop].present(); }
  bool has_pair() const { return profiles[0].present() && profiles[1].present(); }
  bool testing() const { return action == Test || count == repeats; }
  bool trial_active(uint64_t now) {
    return now < trial_until_ || (notice == Interrupted && detector.awaiting_quiet());
  }
  void builtin_wake() {
    if (step == Listening || step == Next || step == Save) reset_(TooSimilar);
  }

  // Only the physical button handler calls this. Leave the saved profile untouched until confirmation.
  bool key(Key key, uint64_t now, bool enabled, auto store) {
    using Menu = deskclock::Menu;
    if (key == Menu::Back) {
      const bool exit = step == Options;
      reset_();
      return exit;
    }
    if (key == Menu::Select && step == Options && has_word()) {
      action = Action((action + 1) % 3);
      notice = None;
    }
    if (key != Menu::Confirm || step == Listening) return false;
    if (step == Erase || step == Save) {
      const bool erase = step == Erase;
      if (store(stop, erase ? nullptr : &draft_)) {
        if (erase) profiles[stop] = {};
        else profiles[stop] = draft_;
        reset_(erase ? Removed : Saved);
      } else notice = StorageError;
    } else if (action == Remove) {
      step = Erase;
    } else if (!enabled) {
      notice = Disabled;
    } else {
      step = Listening;
      notice = None;
      start_ = now + 350;  // Leave the button click out of the sample.
      trial_until_ = start_ + 5000;
    }
    return false;
  }

  Event tick(uint64_t now, bool editor, bool enabled, bool can_wake, const Sound &sound, bool listening = false) {
    using D = PhraseDetector;
    D::Mode mode = D::Idle;
    Event event = Nothing;
    if (step != Options && (!editor || sound.active() || (!enabled && step != Erase))) {
      // Never reinterpret a trial's remaining syllables as a real stop command.
      reset_(editor && sound.active() && step == Listening ? Interrupted : editor && !enabled ? MicUnavailable : None);
      event = Redraw;
    }
    if (enabled && !sound.preview) {
      if (sound.active()) {
        if (trial_active(now)) mode = D::Drain;
        else if (profiles[1].present()) mode = D::Stop;
      } else if (editor) {
        if (step == Listening && !trial_active(now)) {
          step = Next;
          notice = Retry;
          event = Redraw;
        } else if (step == Listening && now >= start_)
          mode = stop && action == Test && has_pair() ? D::TestStop : D::Learn;
      } else if (listening) {
        if (profiles[1].present()) mode = D::Command;
      } else if (can_wake && now >= cooldown_ && profiles[0].present()) mode = D::Wake;
    }
    const auto *input = detector.read(mode, sound);
    if (!input) return event;
    if (mode == D::Command) return profiles[1].matches(input->view()) ? DiscardStop : Nothing;
    if (mode == D::Stop || mode == D::TestStop) {
      const auto match = stop_match_(*input);
      if (mode == D::Stop) return match;
      if (match == ListenForStop && notice != SayStop) {
        notice = SayStop;
        trial_until_ = now + 4000;
      } else reset_(match == StopRing ? Matched : Retry);
      return Redraw;
    }
    const Frames phrase = input->view();
    if (mode == D::Learn) {
      step = Next;
      trial_until_ = 0;
      if (profiles[!stop].matches(phrase, 18)) reset_(TooSimilar);
      else if (action == Test) reset_(profiles[stop].matches(phrase) ? Matched : Retry);
      else if (count == repeats) {
        if (draft_.matches(phrase)) step = Save;
        else notice = Retry;
      } else if (draft_.consistent(phrase, count)) {
        auto &sample = draft_.samples[count++];
        sample.length = phrase.size();
        std::copy(phrase.begin(), phrase.end(), sample.frames.begin());
      } else notice = Retry;
      return Redraw;
    }
    if (!profiles[0].matches(phrase) || profiles[1].matches(phrase, 14)) return event;
    cooldown_ = now + 2500;
    return WakeClock;
  }

 private:
  PhraseProfile draft_;
  uint64_t start_ = 0, trial_until_ = 0, cooldown_ = 0;

  Event stop_match_(const PhraseInput &input) const {
    const Frames phrase = input.view();
    const auto &wake = profiles[0], &stop_word = profiles[1];
    if (stop_word.matches(phrase)) return wake.matches(phrase, 14) ? Nothing : StopRing;
    if (!wake.present()) return Nothing;
    if (wake.matches(phrase)) return stop_word.matches(phrase, 14) ? Nothing : ListenForStop;

    const int n = phrase.size();
    if (n < 2 * Phrase::minimum) return Nothing;
    const int left = wake.best_length(phrase, false);
    if (!left) return Nothing;
    const int right = stop_word.best_length(phrase, true);
    const int gap = n - left - right;
    if (!right || gap < -1) return Nothing;
    const auto first = phrase.first(left), second = phrase.last(right);

    // Allow a 32 ms boundary frame, a short transition or a held vowel.
    // Reject distinct speech between the two independently matched words.
    int voiced = 0, change = 0;
    for (int i = left; i < n - right; ++i) {
      if (input.pauses[i]) continue;
      if (++voiced >= PhraseInput::gap) return Nothing;
      change = std::max(change, std::min(phrase[i].cost(first.back()), phrase[i].cost(second.front())));
    }
    if (voiced > 1 && change > (gap > 2 ? 4 : 24)) return Nothing;
    if (!Phrase::valid(first) || !Phrase::valid(second) ||
        stop_word.matches(first, 14) || wake.matches(second, 14)) return Nothing;
    return StopRing;
  }

  void reset_(Notice message = None) {
    if (message != Interrupted) trial_until_ = 0;
    step = Options;
    action = Record;
    notice = message;
    count = 0;
    draft_ = {};
  }
};

}  // namespace rlcd_voice
