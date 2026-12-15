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
#include <cstring>
#include <mutex>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif
#include <new>
#include <span>

namespace rlcd_voice {

// One spectrum per 32 ms echo-cancelled microphone frame.
struct Spectrum {
  static constexpr size_t bytes = 512 * sizeof(int16_t);
  std::array<int8_t, 16> bands{};
  bool silent() const { return bands == Spectrum{}.bands; }

  static Spectrum extract(const uint8_t *pcm, int *wake_floor = nullptr, bool continuing = false) {
    if (!esphome::webclock::voice_activity_bytes(pcm, bytes, wake_floor, continuing)) return {};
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
  static constexpr int short_word = 6;
  static constexpr int capacity = 62;  // Fixed-size template in existing NVS and server profiles.
  static size_t position(size_t index, size_t frames) {
    return frames <= capacity ? index : index * (frames - 1) / (capacity - 1);
  }
  std::array<Spectrum, capacity> frames{};
  uint8_t length = 0;

  Frames view() const { return length <= capacity ? Frames(frames.data(), length) : Frames{}; }

  static int variation(Frames frames) {
    int change = 0;
    for (size_t i = 4; i < frames.size(); ++i) change += frames[i].cost(frames[i - 4]);
    return change / (int(frames.size()) - 4);
  }

  static bool valid(Frames frames, int required = minimum) {
    // A sustained tone or steady fan is not a useful phrase.
    return frames.size() >= size_t(required) && frames.size() <= capacity && variation(frames) >= 24;
  }

  static float tilt(Frames frames) {
    int sum = 0;
    for (const auto &frame : frames)
      for (int k = 0; k < 16; ++k) sum += (2 * k - 15) * frame.bands[k];
    return sum / (1360.0f * frames.size());  // Sum of squared, centered band indices.
  }

  // One DTW pass scores every possible prefix (or suffix when reversed).
  // This avoids running a new alignment for each possible word boundary.
  auto distances(Frames input, bool reverse = false, bool compensate = false) const {
    std::array<int, capacity + 1> scores, row;
    scores.fill(10000);
    const int n = std::min({int(input.size()), capacity, 3 * length / 2});
    if (length < minimum || length > capacity || 3 * n < 2 * length) return scores;
    // Correct only a persistent bass/treble difference between microphones.
    Spectrum offset;
    if (compensate) {
      const float slope = tilt(view()) - tilt(input);
      for (int k = 0; k < 16; ++k) offset.bands[k] = std::clamp<int>(std::round((2 * k - 15) * slope), -8, 8);
    }
    std::fill_n(row.begin(), length + 1, 1'000'000);
    row[0] = 0;
    for (int i = 1; i <= n; ++i) {
      auto frame = reverse ? input[input.size() - i] : input[i - 1];
      if (compensate)
        for (int k = 0; k < 16; ++k) frame.bands[k] += offset.bands[k];
      int diagonal = row[0];
      row[0] = 1'000'000;
      for (int j = 1; j <= length; ++j) {
        const int above = row[j];
        int cost = frame.cost(frames[reverse ? length - j : j - 1]);
        // Do not let a changed syllable disappear in a low average after microphone correction.
        if (compensate && cost > 24) cost += cost - 24;
        row[j] = cost + std::min(diagonal, std::min(above, row[j - 1]) + 12);
        diagonal = above;
      }
      if (i >= minimum && 3 * i >= 2 * length) scores[i] = 2 * row[length] / (i + length);
    }
    return scores;
  }
};

struct PhraseInput {
  static constexpr int gap = 6;
  // Give a short first syllable more time before treating it as a complete word.
  static constexpr int boundary(size_t voiced) { return voiced < Phrase::minimum ? 10 : gap; }
  static constexpr int capacity = 2 * Phrase::capacity + gap - 1;
  std::array<Spectrum, capacity> frames{};
  std::bitset<capacity> pauses;
  int length = 0, quiet = 0, active = 0;
  bool overflow = false;
  unsigned stride = 1, skip = 0;

  Frames view() const { return Frames(frames).first(length); }
  void reset() { quiet = active = length = skip = 0; stride = 1; overflow = false; }

  // Keep short gaps between syllables. A continuous sound must end before another attempt.
  bool append(const Spectrum &frame, bool pair = false, bool recording = false, bool stretch = false) {
    if (frame.silent()) {
      if (!active || ++quiet < boundary(active)) return false;
      // Server training accepts the recording first. Only the server judges the four takes.
      if (!overflow && (recording || active >= Phrase::short_word)) {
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
        if (recording || length > Phrase::capacity || Phrase::valid(view(), Phrase::short_word)) return true;
      }
      reset();
      return false;
    }
    if (overflow) { quiet = 0; return false; }
    if (stretch && skip) { --skip; quiet = 0; return false; }
    if (stretch && length + quiet >= capacity) {
      for (int i = 0; i < length / 2; ++i) frames[i] = frames[2 * i];
      length /= 2;
      stride *= 2;
    }
    skip = stride - 1;
    if (length + quiet >= (pair || stretch ? capacity : Phrase::capacity)) {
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
    for (size_t i = 0; i < samples.size(); ++i) {
      for (const auto &frame : samples[i].view())
        for (int v : frame.bands) if (std::abs(v) > 48) return false;
      if (!consistent(samples[i].view(), i)) return false;
    }
    return true;
  }

  bool present() const { return samples.back().length != 0; }

  bool matches(Frames phrase, int limit = 11) const {
    if (!present()) return false;
    if (phrase.size() > Phrase::capacity) {
      if (samples[0].length != Phrase::capacity) return false;
      std::array<Spectrum, Phrase::capacity> reduced;
      for (size_t i = 0; i < reduced.size(); ++i) reduced[i] = phrase[Phrase::position(i, phrase.size())];
      return matches(reduced, limit);
    }
    if (!Phrase::valid(phrase)) return false;
    int votes = 0;
    for (const auto &sample : samples)
      if (sample.distances(phrase)[phrase.size()] <= limit && ++votes == 2) return true;
    return false;
  }

  bool wakes(Frames phrase, int direct_limit = 11) const {
    if (matches(phrase, direct_limit)) return true;
    if (!present() || !Phrase::valid(phrase)) return false;
    int votes = 0;
    for (const auto &sample : samples) {
      if (!Phrase::valid(sample.view())) return false;
      // Keep a tight threshold for words with little spectral change.
      const int limit = std::clamp(Phrase::variation(sample.view()) / 6, 10, 13);
      if (sample.distances(phrase, false, true)[phrase.size()] <= limit && ++votes == 2) return true;
    }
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

}  // namespace rlcd_voice

#include "voice_neural.h"

namespace rlcd_voice {

// One bounded blob for both NVS and OTA. The first take is 8 kHz square-root
// companded mono, independent of the 16 kHz features used for recognition.
struct PhraseSample {
  static constexpr size_t per_frame = 256;
  static constexpr std::array<char, 4> tag(bool stop, bool neural = false) {
    return {'W', 'K', stop ? 'S' : 'W', neural ? '2' : '1'};
  }
  bool is_word(bool stop) const { return magic == tag(stop) || magic == tag(stop, true); }
  bool neural() const { return magic[3] == '2'; }
  std::array<char, 4> magic{};
  PhraseProfile profile;
  // V2 appends signed model parameters to the variable-length V1 replay.
  static constexpr size_t max_audio = Phrase::capacity * per_frame;
  std::array<int8_t, max_audio + sizeof(KeywordNet)> clip{};

  size_t audio_size() const { return per_frame * profile.samples.front().length; }
  size_t size() const {
    return sizeof(magic) + sizeof(profile) + audio_size() + (neural() ? sizeof(KeywordNet) : 0);
  }
  bool valid(size_t bytes, bool stop) const {
    if (!is_word(stop) || bytes != size() || audio_size() > max_audio ||
        !std::any_of(clip.begin(), clip.begin() + audio_size(), [](int v) { return v != 0; })) return false;
    if (!neural()) return profile.valid();
    const auto *model = reinterpret_cast<const uint8_t *>(clip.data() + audio_size());
    const auto sum = KeywordNet::checksum(model);
    for (int i = 0; i < 4; ++i)
      if (model[sizeof(KeywordNet)-4+i] != uint8_t(sum >> (8*i))) return false;
    for (const auto &take : profile.samples) {
      if (!Phrase::valid(take.view(), Phrase::short_word)) return false;
      for (const auto &frame : take.view())
        for (int v : frame.bands) if (std::abs(v) > 48) return false;
    }
    return true;
  }

  void record(int index, int gap, const uint8_t *pcm) {
    auto *out = clip.data() + index * per_frame;
    std::fill(out - gap * per_frame, out, 0);
    for (size_t i = 0; i < per_frame; ++i, pcm += 4) {
      int16_t pair[2];
      std::memcpy(pair, pcm, sizeof(pair));
      const int value = (int(pair[0]) + pair[1]) / 2;
      const int magnitude = std::round(std::sqrt(std::abs(value) / 32768.0f) * 127);
      out[i] = value < 0 ? -magnitude : magnitude;
    }
  }

  esphome::webclock::VoicePcm replay() const {
    esphome::webclock::VoicePcm pcm;
    if (!audio_size() || audio_size() > max_audio) return pcm;
    pcm.data.reset(static_cast<uint8_t *>(std::malloc(4 * audio_size())));
    if (!pcm.data) return pcm;
    pcm.size = 4 * audio_size();
    for (size_t i = 0; i < audio_size(); ++i) {
      const int16_t v = 2 * int(clip[i]) * std::abs(int(clip[i]));
      const int16_t pair[]{v, v};
      std::memcpy(pcm.data.get() + 4 * i, pair, 4);
    }
    return pcm;
  }
};
static_assert(sizeof(PhraseProfile) == 2979 && sizeof(PhraseSample) == 18855 + sizeof(KeywordNet));

struct Recognizer : PhraseProfile {
  std::unique_ptr<KeywordNet> net;

  bool load(const PhraseSample &sample) {
    samples = sample.profile.samples;
    net.reset();
    if (!sample.neural()) return true;
    net.reset(new (std::nothrow) KeywordNet);
    if (!net) return false;
    std::memcpy(net.get(), sample.clip.data() + sample.audio_size(), sizeof(KeywordNet));
    return valid();
  }
  bool valid() const {
    if (!net) return PhraseProfile::valid();
    if (net->score({}) >= 0) return false;
    for (const auto &take : samples)
      if (!matches(take.view())) return false;
    return true;
  }
  int mean_length() const {
    return (samples[0].length + samples[1].length + samples[2].length) / 3;
  }
  bool matches(Frames phrase, int limit = 11) const {
    if (!net) return PhraseProfile::matches(phrase, limit);
    const int n = phrase.size(), mean = mean_length();
    if (n > Phrase::capacity) {
      std::array<Spectrum, Phrase::capacity> reduced;
      for (int i = 0; i < Phrase::capacity; ++i) reduced[i] = phrase[Phrase::position(i, n)];
      return matches(reduced, limit);
    }
    if (2*n <= mean || n > 2*mean) return false;
    return Phrase::valid(phrase, Phrase::short_word) && net->score(phrase) >= (limit == 11 ? KeywordNet::cutoff : 0.f);
  }
  bool wakes(Frames phrase, int limit = 11) const {
    return net ? matches(phrase, limit) : PhraseProfile::wakes(phrase, limit);
  }
  int best_length(Frames input, bool suffix) const {
    if (!net) return PhraseProfile::best_length(input, suffix);
    const int mean = mean_length();
    const int end = std::min({int(input.size()) - Phrase::short_word + 1, 2*mean, Phrase::capacity});
    float best = KeywordNet::cutoff;
    int length = 0;
    for (int n = std::max(Phrase::short_word, mean/2+1); n <= end; ++n) {
      auto word = suffix ? input.last(n) : input.first(n);
      if (!Phrase::valid(word, Phrase::short_word)) continue;
      const auto score = net->score(word);
      if (score >= best) { best = score; length = n; }
    }
    return length;
  }
};

// The button, not the silence detector, ends a training take. Keep enough
// silence to distinguish separate words without buffering the wait between taps.
struct ManualAudio {
  std::unique_ptr<uint8_t, decltype(&std::free)> data{nullptr, std::free};
  size_t length{}, capacity{}, spoken{}, quiet{};
  size_t stride{1}, skip{}, voiced{};
  int floor = 55;
  bool failed{}, complete{}, multiple{};

  bool append(const uint8_t *pcm, size_t size, bool word = false) {
    if (failed || (word && size != Spectrum::bytes)) return false;
    const auto active = esphome::webclock::voice_activity_bytes(pcm, size, word ? &floor : nullptr, voiced != 0);
    if (!active && (!spoken || quiet >= 10 * Spectrum::bytes)) return true;
    quiet = active ? 0 : quiet + size;
    spoken += active;
    if (word) {
      // Detect separate phrases before decimation. As in the live detector,
      // halve temporal resolution for long words instead of cutting off the end.
      if (quiet >= PhraseInput::boundary(voiced) * Spectrum::bytes) {
        complete |= voiced >= Phrase::short_word;
        voiced = 0;
      }
      if (active && ++voiced >= 3 && complete) multiple = true;
      if (complete) return true;
      if (skip) { --skip; return true; }
      if (length == 128 * Spectrum::bytes) {
        length /= 2;
        for (size_t i = Spectrum::bytes; i < length; i += Spectrum::bytes)
          std::memcpy(data.get() + i, data.get() + 2 * i, Spectrum::bytes);
        stride *= 2;
      }
      skip = stride - 1;
    }
    if (length + size > capacity) {
      const size_t next = std::max(length + size, capacity + 65536);
#ifdef ESP_PLATFORM
      auto *p = heap_caps_realloc(data.get(), next, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
      auto *p = std::realloc(data.get(), next);
#endif
      if (!p) { failed = true; return false; }
      data.release();
      data.reset(static_cast<uint8_t *>(p));
      capacity = next;
    }
    std::memcpy(data.get() + length, pcm, size);
    length += size;
    return true;
  }
};

inline bool training_take(PhraseSample &sample, const uint8_t *pcm, size_t length, bool server_check = false) {
  PhraseInput input;
  // Ignore taps and room noise outside the word. Separate words wouldn't match the live detector.
  size_t first = 0, count = 0, start = 0, end = 0, voiced = 0;
  const size_t blocks = length / Spectrum::bytes;
  int floor = 55;
  for (size_t i = 0; i <= blocks; ++i) {
    if (i < blocks && esphome::webclock::voice_activity_bytes(pcm + i * Spectrum::bytes, Spectrum::bytes, &floor, voiced != 0)) {
      if (!voiced++) start = i;
      end = i + 1;
    } else if (voiced && (i == blocks || i + 1 - end >= size_t(PhraseInput::boundary(voiced)))) {
      if (voiced >= (server_check || count ? 3u : Phrase::short_word)) {
        if (count) return false;
        first = start;
        count = end - start;
      }
      voiced = 0;
    }
  }
  if (!count) return false;
  pcm += first * Spectrum::bytes;
  floor = 55;
  // The two presses delimit the word. Fit its entire span into the device's existing template.
  for (size_t i = 0; i < std::min<size_t>(count, Phrase::capacity); ++i) {
    const auto *block = pcm + Phrase::position(i, count) * Spectrum::bytes;
    const auto frame = Spectrum::extract(block, &floor, input.active != 0);
    if (frame.silent() && input.quiet == PhraseInput::boundary(input.active) - 1) return false;
    const int gap = input.quiet;
    input.append(frame, false, true);
    if (!frame.silent()) sample.record(input.length - 1, gap, block);
  }
  if (input.active < (server_check ? 3 : Phrase::short_word)) return false;
  for (int i = input.quiet; i < PhraseInput::boundary(input.active); ++i) input.append({}, false, true);
  if (!server_check && !Phrase::valid(input.view(), Phrase::short_word)) return false;
  auto &take = sample.profile.samples.front();
  take.length = input.length;
  std::copy_n(input.frames.begin(), input.length, take.frames.begin());
  return true;
}

// Keep all four takes in RAM only for an explicitly requested server training.
// The server uses the 16 kHz features for alignment and the 8 kHz audio for weighting.
struct PhraseTraining {
  std::array<char, 4> magic{};
  std::array<Phrase, 4> takes{};
  std::array<int8_t, 4 * Phrase::capacity * PhraseSample::per_frame> clips{};

  size_t audio_size() const {
    size_t frames = 0;
    for (const auto &take : takes) frames += take.length;
    return frames * PhraseSample::per_frame;
  }
  void append(bool stop, size_t i, Frames frames, const PhraseSample &recording) {
    magic = PhraseSample::tag(stop);
    magic[3] = 'T';
    std::copy_n(recording.clip.begin(), frames.size() * PhraseSample::per_frame, clips.begin() + audio_size());
    takes[i].length = frames.size();
    std::copy(frames.begin(), frames.end(), takes[i].frames.begin());
  }
  std::string_view body() const {
    return {reinterpret_cast<const char *>(this), sizeof(magic) + sizeof(takes) + audio_size()};
  }
};
static_assert(sizeof(PhraseTraining) == 67464);

class PhraseDetector {
 public:
  using Sound = esphome::webclock::VoiceSoundState;
  enum Mode { Idle, Wake, Stop, TestWake, TestStop, Command, Drain };

  bool begin_take(uint64_t start) {
    std::lock_guard guard(lock_);
    take_start_ = start;
    pending_ = false;
    mode_ = Idle;
    buffers_[writing_].reset();
    take_.reset(new (std::nothrow) ManualAudio);
    return bool(take_);
  }

  std::unique_ptr<ManualAudio> end_take() {
    std::lock_guard guard(lock_);
    return std::move(take_);
  }

  void mic(const uint8_t *pcm, size_t size, uint64_t now, bool speaker_audible = false) {
    if (size != Spectrum::bytes) return;
    std::lock_guard guard(lock_);
    if (take_) {
      if (now >= take_start_) take_->append(pcm, size, true);
      return;
    }
    auto &input = buffers_[writing_];
    if (mode_ == Drain) {
      input.quiet = esphome::webclock::voice_activity_bytes(pcm, size) ? 0 : std::min(input.quiet + 1, PhraseInput::gap);
    } else if (mode_ != Idle && !pending_) {
      if (mode_ == Stop && builtin_ring_ && (speaker_audible || tail_)) {
        // Allow at most 96 ms of a continuing echo after the last audible DAC frame.
        tail_ = speaker_audible ? 3 : tail_ - 1;
        pcm = suppress_ring_(pcm, speaker_audible);
      }
      const auto frame = Spectrum::extract(pcm, &wake_floor_, input.active != 0);
      pending_ = input.append(frame, mode_ == Stop || mode_ == TestStop, false, true);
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
  const PhraseInput *read(Mode mode, const Sound &sound, bool builtin_ring) {
    std::lock_guard guard(lock_);
    builtin_ring_ = mode == Stop && builtin_ring;
    if (!builtin_ring_) tail_ = 0;
    // The next syllable can arrive between recognizing the wake and starting capture.
    if (mode_ == Wake && mode == Command) mode_ = Command;
    if (mode_ != mode || (mode == Stop && sound_ != sound)) {
      mode_ = mode;
      sound_ = sound;
      tail_ = 0;
      pending_ = false;
      buffers_[writing_].reset();
    }
    if (!pending_) return nullptr;
    tail_ = 0;
    // The main loop owns the completed buffer until the next read.
    const auto *ready = &buffers_[writing_];
    writing_ = !writing_;
    buffers_[writing_].reset();
    pending_ = false;
    return ready;
  }

 private:
  // The built-in 800/1000 Hz triangles invert every 10/8 samples at 16 kHz.
  // Estimate the repeating component after AEC, without assuming a speaker delay.
  const uint8_t *suppress_ring_(const uint8_t *pcm, bool speaker_audible) {
    constexpr int block = 80;  // 5 ms holds four or five complete cycles.
    constexpr int count = Spectrum::bytes / sizeof(int16_t);
    bool tone_at_end = false;
    int64_t initial_energy = 0, final_energy = 0;
    for (int start = 0; start < count; start += block) {
      // Re-read the overlapping tail from the untouched mic frame.
      const int offset = std::min(start, count - block);
      auto *samples = filtered_.data() + offset;
      std::memcpy(samples, pcm + offset * sizeof(int16_t), block * sizeof(int16_t));
      int64_t energy = 0;
      for (int i = 0; i < block; ++i) energy += samples[i] * samples[i];
      if (offset == 0) initial_energy = energy;
      final_energy = energy;
      if (energy < block * 90 * 90) continue;
      for (int half : {10, 8}) {
        int mean[10]{};
        for (int i = 0; i < block; i += 2 * half)
          for (int k = 0; k < half; ++k) mean[k] += samples[i + k] - samples[i + k + half];
        int64_t power = 0, slope = 0;
        for (int k = 0; k < half; ++k) {
          mean[k] /= block / half;
          power += int64_t(mean[k]) * mean[k];
        }
        // Require a strong, smooth tone. Higher harmonics alone can also invert.
        if (power * (block / half) * 4 < energy) continue;
        int previous = -mean[half - 1];
        for (int k = 0; k < half; ++k) {
          const int delta = mean[k] - previous;
          slope += int64_t(delta) * delta;
          previous = mean[k];
        }
        if (2 * slope > power) continue;
        tone_at_end = offset + block == count;
        // Track the fade in two halves when the chime dominates the block.
        const int step = power * (block / half) * 10 >= energy * 9 ? block / 2 : block;
        for (int i = 0; i < block; i += step) {
          for (int k = 0; k < half; ++k) {
            int gain = mean[k];
            if (step != block) {
              int sum = 0;
              for (int j = 0; j < step; j += half) sum += (j / half % 2 ? -1 : 1) * samples[i + k + j];
              gain = sum / (step / half);
            }
            for (int j = 0; j < step; j += half) {
              const int tone = j / half % 2 ? -gain : gain;
              samples[i + k + j] = std::clamp(samples[i + k + j] - tone, -32768, 32767);
            }
          }
        }
        break;
      }
    }
    // With the speaker silent, preserve a new steady or rising voice. Only
    // keep filtering such a frame if the tone alone explains over 98% of its end.
    if (!speaker_audible && final_energy * 10 >= initial_energy * 9) {
      int64_t residual = 0;
      for (int i = count - block; i < count; ++i) residual += filtered_[i] * filtered_[i];
      if (residual * 50 >= final_energy) {
        tail_ = 0;
        return pcm;
      }
    }
    if (!tone_at_end) tail_ = 0;
    return reinterpret_cast<const uint8_t *>(filtered_.data());
  }

  std::array<int16_t, Spectrum::bytes / sizeof(int16_t)> filtered_{};
  std::mutex lock_;
  Mode mode_ = Idle;
  bool builtin_ring_ = false;
  int tail_ = 0;
  int wake_floor_ = 55;
  Sound sound_{};
  PhraseInput buffers_[2];
  std::unique_ptr<ManualAudio> take_;
  uint64_t take_start_ = 0;
  bool writing_ = false, pending_ = false;
};

class PersonalWords {
 public:
  using Key = deskclock::Menu::Key;
  using Sound = PhraseDetector::Sound;
  enum Step { Options, Listening, Next, Save, Erase, Submit, Download, Rejected };
  enum Action { Replay, Record, ServerRecord, Test, Remove, ActionCount };
  enum Notice { None, Retry, TooSimilar, Matched, Saved, Removed, StorageError, Disabled, MicUnavailable, SayStop,
                Interrupted, NeedServer, NoDownload, DownloadError, PlaybackError, NoAudio,
                TrainingShort, TrainingRejected, TrainingError, NoResults, AlreadySaved };
  enum Event { Nothing, Redraw, WakeClock, ListenForStop, StopRing, DiscardStop };
  static constexpr size_t repeats = 3;
  PhraseDetector detector;
  Recognizer profiles[2]{};
  std::unique_ptr<PhraseSample> saved[2];
  esphome::webclock::PhraseLabel label;
  std::string received_wake;
  Step step = Options;
  Action action = Record;
  Notice notice = None;
  bool stop = false;
  bool server_training = false;
  bool pulling = false;
  bool trained = false;
  size_t count = 0;

  void open(bool stop_word, bool online = false) {
    stop = stop_word;
    server_training = online;
    pulling = false;
    reset_();
  }

  bool result_saved() const { return notice == Saved || notice == AlreadySaved; }
  void request_results(bool paired, bool online, bool more = false) {
    received_wake = more && !stop && result_saved() ? label.text.data() : "";
    open(false);
    pulling = true;
    if (!paired) notice = Disabled;
    else if (!online) notice = NeedServer;
    else step = Download;
  }

  bool has_word() const { return profiles[stop].present(); }
  bool has_pair() const { return profiles[0].present() && profiles[1].present(); }
  bool editing() const { return step != Options; }
  bool testing() const { return action == Test || (action == Record && count == repeats); }
  bool training_page() const {
    return !pulling && (action == Record || action == ServerRecord) &&
           (step == Listening || step == Next || step == Submit || (step == Save && !review()));
  }
  bool recording() const { return step == Listening && action != Test; }
  bool review() const { return step == Save && expires_ != 0; }
  bool incoming() const { return review() || step == Rejected; }
  bool available(Action choice) const {
    if (review()) return choice == Replay || choice == Record;
    if (choice == Replay) return bool(saved[stop]);
    if (choice == ServerRecord) return server_training;
    return choice == Record || has_word();
  }
  bool selectable() const { return review() || (step == Options && !pulling); }
  esphome::webclock::VoicePcm replay() const {
    const auto &sample = review() ? clip_ : saved[stop];
    return sample && action == Replay ? sample->replay() : esphome::webclock::VoicePcm{};
  }

  void received(std::unique_ptr<PhraseSample> sample, size_t bytes, uint64_t now,
                const esphome::webclock::PhraseLabel &source = {}) {
    if (step != Download) return;
    if (pulling) {
      if (!bytes) return reset_(NoResults);
      stop = sample && sample->is_word(true);
    }
    if (!sample || !sample->valid(bytes, stop)) {
      if (action == ServerRecord) {
        reset_(bytes ? TrainingError : short_take_ ? TrainingShort : TrainingRejected);
        if (server_training) action = ServerRecord;
        return;
      }
      return reset_(bytes == 0 ? NoDownload : DownloadError);
    }
    label = source;
    if (label.confirmed && saved[stop] && bytes == saved[stop]->size() &&
        std::memcmp(saved[stop].get(), sample.get(), bytes) == 0) return reset_(AlreadySaved);
    if (builtin_conflict_) return reset_(TooSimilar);
    for (const auto &take : sample->profile.samples)
      if (similar_(take.view())) return reset_(TooSimilar);
    if (!draft_.load(*sample)) return reset_(DownloadError);
    if (profiles[!stop].present())
      for (const auto &take : profiles[!stop].samples)
        if (draft_.wakes(take.view(), 18)) return reset_(TooSimilar);
    clip_ = std::move(sample);
    step = Save;
    trained = action == ServerRecord;
    action = Replay;
    expires_ = now + 120000;
  }
  // An unsolicited delivery can only open a preview. Never displace a local edit.
  void offer(bool stop_word, std::unique_ptr<PhraseSample> sample, size_t bytes, uint64_t now,
             const esphome::webclock::PhraseLabel &source = {}) {
    if (step != Options || !bytes || bytes == SIZE_MAX) return;
    open(stop_word, true);
    step = Download;
    received(std::move(sample), bytes, now, source);
    if (!review() && notice != AlreadySaved) {
      step = Rejected;
      expires_ = now + 5000;
    }
  }
  void cancel_download(bool offline = false) {
    if (offline && step == Download && training_) {
      step = Submit;
      notice = NeedServer;
    } else reset_(NeedServer);
  }
  std::unique_ptr<PhraseTraining> take_training() { return std::move(training_); }
  bool trial_active(uint64_t now) {
    return recording() || now < trial_until_ || (notice == Interrupted && detector.awaiting_quiet());
  }
  void builtin_wake(uint64_t now) {
    if (action == Test) {
      if (step == Listening) finish_test_(TooSimilar);
      return;
    }
    if (recording() || action == ServerRecord) {
      if (recording() && now >= start_) take_conflict_ = true;
      return;
    }
    if (step == Listening || step == Next || step == Submit || (step == Save && !review())) reset_(TooSimilar);
  }

  // Only the physical button handler calls this. Leave the saved profile untouched until confirmation.
  bool key(Key key, uint64_t now, bool enabled, auto store) {
    using Menu = deskclock::Menu;
    if (key == Menu::Back || step == Rejected || (pulling && step == Options)) {
      const bool exit = step == Options || pulling;
      pulling = false;
      reset_();
      return exit;
    }
    if (key == Menu::Select && selectable()) {
      do action = Action((action + 1) % ActionCount); while (!available(action));
      notice = None;
    }
    if (key != Menu::Confirm || step == Download || action == Replay) return false;
    if (step == Listening) {
      if (recording()) finish_take_();
      return false;
    }
    if (step == Erase || step == Save) {
      const bool erase = step == Erase;
      if (review() && now >= expires_) { reset_(NoDownload); return false; }
      if (store(stop, erase ? nullptr : &draft_, erase ? nullptr : clip_.get())) {
        if (erase) profiles[stop] = {};
        else profiles[stop] = std::move(draft_);
        saved[stop] = std::move(clip_);
        reset_(erase ? Removed : Saved);
        return !erase;  // Leave the suspended editor and resume recognition.
      } else notice = StorageError;
    } else if (action == Remove) {
      step = Erase;
    } else if (!enabled) {
      notice = Disabled;
    } else if (step == Options && action == ServerRecord && !server_training) {
      notice = NeedServer;
    } else if (step == Submit) {
      notice = None;
      step = Download;
    } else {
      if (action == ServerRecord && !training_) {
        training_.reset(new (std::nothrow) PhraseTraining);
        if (!training_) { notice = StorageError; return false; }
      }
      start_ = now + (action == Test ? 350 : 120);
      if (action != Test && !detector.begin_take(start_)) { notice = StorageError; return false; }
      step = Listening;
      take_conflict_ = false;
      notice = None;
      trial_until_ = action == Test ? start_ + 5000 : 0;
    }
    return false;
  }

  Event tick(uint64_t now, bool editor, bool enabled, bool can_wake, const Sound &sound, bool listening = false,
             bool builtin_ring = false) {
    using D = PhraseDetector;
    D::Mode mode = D::Idle;
    Event event = Nothing;
    if (incoming() && now >= expires_) {
      reset_(NoDownload);
      event = Redraw;
    }
    if (step != Options && (!editor || sound.active() || (!enabled && step != Erase && !review() && step != Download))) {
      // Never reinterpret a trial's remaining syllables as a real stop command.
      if (sound.active() && recording()) trial_until_ = now + 200;
      reset_(editor && sound.active() && step == Listening ? Interrupted : editor && !enabled ? MicUnavailable : None);
      event = Redraw;
    }
    if (enabled && !sound.preview) {
      if (sound.active()) {
        if (trial_active(now)) mode = D::Drain;
        else if (profiles[1].present()) mode = D::Stop;
      } else if (editor && editing()) {
        if (step == Listening && action == Test) {
          if (!trial_active(now)) {
            finish_test_(Retry);
            event = Redraw;
          } else if (now >= start_) mode = stop ? D::TestStop : D::TestWake;
        }
      } else if (listening) {
        if (profiles[1].present()) mode = D::Command;
      } else if (can_wake && now >= cooldown_ && profiles[0].present()) mode = D::Wake;
    }
    const auto *input = detector.read(mode, sound, builtin_ring);
    if (!input) return event;
    if (mode == D::Command) return profiles[1].wakes(input->view()) ? DiscardStop : Nothing;
    if (mode == D::Stop || mode == D::TestStop) {
      const auto match = stop_match_(*input);
      if (mode == D::Stop) return match;
      if (match == ListenForStop && notice != SayStop) {
        notice = SayStop;
        trial_until_ = now + 4000;
      } else finish_test_(match == StopRing ? Matched : Retry);
      return Redraw;
    }
    const Frames phrase = input->view();
    if (mode == D::TestWake) {
      finish_test_(similar_(phrase) ? TooSimilar : profiles[0].wakes(phrase) ? Matched : Retry);
      return Redraw;
    }
    if (!profiles[0].wakes(phrase) || profiles[1].wakes(phrase, 14)) return event;
    cooldown_ = now + 2500;
    return WakeClock;
  }

 private:
  Recognizer draft_;
  std::unique_ptr<PhraseSample> clip_;
  std::unique_ptr<PhraseTraining> training_;
  bool builtin_conflict_ = false, take_conflict_ = false, short_take_ = false;
  uint64_t start_ = 0, trial_until_ = 0, cooldown_ = 0, expires_ = 0;

  void finish_test_(Notice result) {
    trial_until_ = 0;
    step = Next;
    notice = result;
  }

  void finish_take_() {
    step = Next;
    auto audio = detector.end_take();
    std::unique_ptr<PhraseSample> sample(new (std::nothrow) PhraseSample);
    if (!audio || audio->failed || !sample) { notice = StorageError; return; }
    if (!audio->spoken) { notice = NoAudio; return; }
    if (audio->multiple || !training_take(*sample, audio->data.get(), audio->length, action == ServerRecord)) {
      notice = Retry;
      return;
    }
    const Frames phrase = sample->profile.samples.front().view();
    if (action == ServerRecord) {
      builtin_conflict_ |= take_conflict_;
      short_take_ |= phrase.size() < Phrase::short_word;
      training_->append(stop, count, phrase, *sample);
      if (count == repeats) step = Submit;
      else ++count;
    } else if (take_conflict_ || similar_(phrase)) reset_(TooSimilar);
    else if (count == repeats) {
      if (!draft_.net) {
        draft_.net.reset(new (std::nothrow) KeywordNet);
        if (!draft_.net || !draft_.net->train(draft_.samples)) return reset_(StorageError);
        if (!draft_.valid()) return reset_(Retry);
        if (profiles[!stop].present())
          for (const auto &take : profiles[!stop].samples)
            if (draft_.wakes(take.view(), 18)) return reset_(TooSimilar);
      }
      if (draft_.matches(phrase)) {
        clip_->magic = PhraseSample::tag(stop, true);
        clip_->profile = draft_;
        std::memcpy(clip_->clip.data() + clip_->audio_size(), draft_.net.get(), sizeof(KeywordNet));
        step = Save;
      } else notice = Retry;
    } else {
      draft_.samples[count] = sample->profile.samples.front();
      if (!count) clip_ = std::move(sample);
      ++count;
    }
  }

  bool similar_(Frames phrase) const {
    return profiles[!stop].wakes(phrase, 18);
  }

  Event stop_match_(const PhraseInput &input) const {
    const Frames phrase = input.view();
    const auto &wake = profiles[0], &stop_word = profiles[1];
    if (stop_word.matches(phrase)) return wake.matches(phrase, 14) ? Nothing : StopRing;
    if (!wake.present() || input.stride != 1) return Nothing;
    if (wake.matches(phrase)) return stop_word.matches(phrase, 14) ? Nothing : ListenForStop;

    const int n = phrase.size();
    if (n < 2 * Phrase::short_word) return Nothing;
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
    if (!Phrase::valid(first, Phrase::short_word) || !Phrase::valid(second, Phrase::short_word) ||
        stop_word.matches(first, 14) || wake.matches(second, 14)) return Nothing;
    return StopRing;
  }

  void reset_(Notice message = None) {
    if (recording()) detector.end_take();
    if (message != Interrupted) trial_until_ = 0;
    step = Options;
    action = saved[stop] ? Replay : Record;
    notice = message;
    if (!result_saved() && message != TooSimilar) label = {};
    count = 0;
    expires_ = 0;
    clip_.reset();
    training_.reset();
    trained = builtin_conflict_ = take_conflict_ = short_take_ = false;
    draft_ = {};
  }
};

}  // namespace rlcd_voice
