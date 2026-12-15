#include "voice_phrase.h"
#include "alarm_wav.h"
#include <cassert>

using namespace rlcd_voice;
using Words = PersonalWords;
using deskclock::Menu;

// Four changing tone pairs exercise the real 16 kHz microphone path without a speech fixture.
static auto frame(int syllable, int divisor = 1) {
  std::array<uint8_t, Spectrum::bytes> pcm{};
  for (size_t i = 0; i < pcm.size() / 2; ++i) {
    const double t = i * 6.283185307 / 128;
    const int16_t v = (4000 * std::sin((3 + syllable * 2) * t) + 2500 * std::sin((10 + syllable * 4) * t)) / divisor;
    pcm[2 * i] = uint8_t(v);
    pcm[2 * i + 1] = uint8_t(uint16_t(v) >> 8);
  }
  return pcm;
}

int main() {
  Words words;
  const auto sounds = std::array{frame(0), frame(1), frame(2), frame(3), decltype(frame(0)){}};
  {
    PhraseSample sample;
    std::array<uint8_t, 30 * Spectrum::bytes> pcm{};
    assert(!training_take(sample, pcm.data(), pcm.size()));
    for (int i = 0; i < 24; ++i)
      std::memcpy(pcm.data() + i * Spectrum::bytes, sounds[i / 6].data(), Spectrum::bytes);
    assert(training_take(sample, pcm.data(), pcm.size()));
    assert(sample.profile.samples.front().length == 24 && sample.audio_size() == 24 * 256);
  }
  {
    // No trailing silence or automatic cutoff is needed when a second press ends a slow word.
    PhraseSample sample;
    std::array<uint8_t, 128 * Spectrum::bytes> pcm{};
    PhraseInput live;
    for (int i = 0; i < 128; ++i) {
      const auto &sound = sounds[i / 32];
      std::memcpy(pcm.data() + i * Spectrum::bytes, sound.data(), Spectrum::bytes);
      assert(!live.append(Spectrum::extract(sound.data()), false, false, true));
    }
    assert(training_take(sample, pcm.data(), pcm.size()));
    const auto &take = sample.profile.samples.front();
    assert(take.length == Phrase::capacity);
    sample.profile.samples.fill(take);
    for (int i = 0; i < PhraseInput::gap; ++i) live.append({}, false, false, true);
    assert(sample.profile.wakes(live.view()));
    Recognizer neural;
    neural.samples = sample.profile.samples;
    neural.net = std::make_unique<KeywordNet>();
    assert(neural.net->train(neural.samples) && neural.valid());
    assert(live.length == 128 && neural.wakes(live.view()));
    std::fill_n(pcm.begin() + 32 * Spectrum::bytes, 10 * Spectrum::bytes, 0);
    assert(!training_take(sample, pcm.data(), pcm.size()));
  }
  {
    // Natural short words: a quiet second syllable can follow a brief pause.
    for (int pause : {0, 7}) {
      ManualAudio audio;
      PhraseInput live;
      int floor = 55;
      for (int i = 0; i < 8 + pause; ++i) {
        const auto pcm = i < 4 ? frame(0, 12) : i < 4 + pause ? sounds[4] : frame(2, 16);
        assert(audio.append(pcm.data(), pcm.size(), true));
        assert(!live.append(Spectrum::extract(pcm.data(), &floor, live.active != 0), true));
      }
      PhraseSample sample;
      assert(training_take(sample, audio.data.get(), audio.length));
      for (int i = 1; i < PhraseInput::boundary(8); ++i) assert(!live.append({}, true));
      assert(live.append({}, true));
      const auto &take = sample.profile.samples.front();
      assert(live.length == 8 + pause && take.length == live.length);
      for (int i = 0; i < live.length; ++i) assert(take.frames[i].bands == live.frames[i].bands);
      Recognizer word;
      word.samples.fill(take);
      word.net = std::make_unique<KeywordNet>();
      assert(word.net->train(word.samples) && word.valid() && word.matches(live.view()));
      for (int i = 0; i < 10; ++i) audio.append(sounds[4].data(), Spectrum::bytes, true);
      for (int i = 0; i < 4; ++i) audio.append(sounds[2].data(), Spectrum::bytes, true);
      assert(audio.multiple);
    }
  }
  {
    ManualAudio long_word;
    for (int i = 0; i < 8192; ++i)
      assert(long_word.append(sounds[i / 2048].data(), Spectrum::bytes, true));
    assert(long_word.capacity <= 128 * Spectrum::bytes && long_word.stride > 1);
    PhraseSample sample;
    assert(training_take(sample, long_word.data.get(), long_word.length));
    for (int i = 0; i < 2000; ++i) long_word.append(sounds[4].data(), Spectrum::bytes, true);
    assert(long_word.complete && !long_word.multiple);
    for (int i = 0; i < 10; ++i) long_word.append(sounds[0].data(), Spectrum::bytes, true);
    assert(long_word.multiple);
  }
  Words::Sound ring;
  ring.server = true;
  ring.server_start = 12;
  uint64_t now = 0;
  bool writing = true;
  int commits = 0;
  auto key = [&](Menu::Key action, bool enabled = true) {
    return words.key(action, now, enabled, [&](bool stop, const PhraseProfile *profile, const PhraseSample *sample) {
      assert(stop == words.stop);
      if (profile) assert(profile->valid());
      assert(bool(sample) == bool(profile));
      if (sample) assert(sample->valid(sample->size(), stop));
      if (writing) ++commits;
      return writing;
    });
  };
  auto speak = [&](bool reverse, int speed, int gap) {
    for (int i = 0; i < 4 * speed + gap; ++i) {
      const auto &pcm = sounds[i >= 4 * speed ? 4 : reverse ? 3 - i / speed : i / speed];
      words.detector.mic(pcm.data(), pcm.size(), now);
      now += 32;
    }
  };
  auto hear = [&](bool editor, bool reverse, Words::Sound sound = {}, int speed = 6) {
    now += 400;
    words.tick(now, editor, true, true, sound);
    speak(reverse, speed, 6);
    return words.tick(now, editor, true, true, sound);
  };
  auto together = [&](bool editor, Words::Sound sound, int gap, int speed = 6) {
    now += 400;
    words.tick(now, editor, true, true, sound);
    speak(false, speed, gap);
    speak(true, speed + 1, 6);
    return words.tick(now, editor, true, true, sound);
  };
  auto enroll = [&](bool stop) {
    words.open(stop);
    for (int i = 0; i < 4; ++i) {
      key(Menu::Confirm);
      assert(words.step == Words::Listening);
      assert(words.training_page() && words.recording());
      assert(hear(true, stop) == Words::Nothing);
      now += 60000;
      assert(words.tick(now, true, true, false, {}) == Words::Nothing && words.recording());
      key(Menu::Confirm);
      assert(words.training_page() && !words.recording());
      assert(words.step == (i < 3 ? Words::Next : Words::Save));
      assert(!words.has_word());
    }
    assert(key(Menu::Confirm));
    assert(words.has_word() && words.notice == Words::Saved);
    assert(words.profiles[stop].net && words.saved[stop]->neural());
    auto copy = *words.saved[stop];
    Recognizer loaded;
    assert(loaded.load(copy) && loaded.net);
    copy.clip[copy.audio_size()] ^= 1;
    assert(!copy.valid(copy.size(), stop));
    copy.magic = PhraseSample::tag(stop);
    assert(copy.valid(copy.size(), stop) && loaded.load(copy) && !loaded.net);
    const auto replay = words.replay();
    assert(replay.data && replay.size == 24 * Spectrum::bytes);
    assert(std::any_of(replay.data.get(), replay.data.get() + replay.size, [](auto byte) { return byte; }));
  };

  assert(hear(false, false) == Words::Nothing);
  words.open(false);
  key(Menu::Confirm, false);
  assert(words.step == Words::Options && words.notice == Words::Disabled);
  key(Menu::Confirm);
  assert(words.tick(now, true, false, false, {}) == Words::Redraw && words.notice == Words::MicUnavailable);
  key(Menu::Confirm);
  now += 5500;
  assert(words.tick(now, true, true, false, {}) == Words::Nothing && words.recording());
  key(Menu::Confirm);
  assert(words.notice == Words::NoAudio && words.step == Words::Next);
  key(Menu::Confirm);
  words.detector.mic(sounds[1].data(), Spectrum::bytes, now);
  now += 160;
  speak(false, 24, 18);
  assert(words.recording());
  key(Menu::Confirm);
  assert(words.step == Words::Next && words.count == 1);
  key(Menu::Back);
  assert(commits == 0 && !words.has_word());
  // Both kinds offer the same training paths even when nothing is saved yet.
  for (bool stop : {false, true}) {
    words.open(stop, true);
    assert(words.available(Words::Record) && words.available(Words::ServerRecord));
    assert(!words.available(Words::Test) && !words.available(Words::Replay) && !words.available(Words::Remove));
    key(Menu::Select);
    assert(words.action == Words::ServerRecord);
    words.server_training = false;
    key(Menu::Confirm);
    assert(words.step == Words::Options && words.notice == Words::NeedServer);
    words.server_training = true;
    key(Menu::Select);
    assert(words.action == Words::Record);
  }
  enroll(false);
  words.open(false);
  assert(!words.editing() && hear(true, false) == Words::WakeClock);
  now += 3000;
  assert(key(Menu::Back));
  // A quieter repeat after a quiet room should wake without lowering the stop gate.
  words.tick(now, false, true, true, {});
  for (int i = 0; i < 6; ++i) words.detector.mic(sounds[4].data(), Spectrum::bytes, now);
  for (int i = 0; i < 24; ++i) {
    const auto quiet = frame(i / 6, i ? 16 : 12);
    assert(Spectrum::extract(quiet.data()).silent());
    words.detector.mic(quiet.data(), quiet.size(), now);
  }
  for (int i = 0; i < 6; ++i) words.detector.mic(sounds[4].data(), Spectrum::bytes, now);
  now += 36 * 32;
  assert(words.tick(now, false, true, true, {}) == Words::WakeClock);
  now += 3000;
  auto shifted = words.profiles[0].samples[0];
  for (auto &spectrum : std::span(shifted.frames).first(shifted.length))
    for (int k = 0; k < 16; ++k) spectrum.bands[k] += std::round((2 * k - 15) * 0.45f);
  const PhraseProfile &legacy = words.profiles[0];
  assert(!legacy.matches(shifted.view()) && legacy.wakes(shifted.view()));
  assert(words.profiles[0].net && words.profiles[0].wakes(shifted.view()));
  assert(hear(false, false, ring) == Words::Nothing);  // No stop phrase yet.
  words.open(true);
  key(Menu::Confirm);
  now += 400;
  words.builtin_wake(now);
  speak(true, 6, 0);
  assert(words.recording());
  key(Menu::Confirm);
  assert(words.step == Words::Options && words.notice == Words::TooSimilar && commits == 1);
  key(Menu::Confirm);
  assert(hear(true, false) == Words::Nothing && words.recording());
  key(Menu::Confirm);
  assert(words.notice == Words::TooSimilar);
  assert(!words.count && words.step == Words::Options && commits == 1);
  key(Menu::Back);
  enroll(true);
  assert(hear(false, true) == Words::Nothing);
  assert(hear(false, false, {}, 7) == Words::WakeClock);
  assert(hear(false, false, ring) == Words::ListenForStop);
  assert(hear(false, true, ring, 5) == Words::StopRing);
  for (int gap = 0; gap < PhraseInput::gap; ++gap)
    assert(together(false, ring, gap) == Words::StopRing);
  assert(together(false, ring, 1, 8) == Words::StopRing);  // Longer than a single stored phrase.
  assert(together(false, {}, 0) == Words::Nothing);
  // A pause between words outside a ring must not turn the stop phrase into a server command.
  assert(hear(false, false) == Words::WakeClock);
  speak(true, 6, 0);
  assert(words.tick(now, false, true, true, {}, true) == Words::Nothing && words.detector.checking_stop());
  for (int i = 0; i < PhraseInput::gap; ++i) words.detector.mic(sounds[4].data(), Spectrum::bytes, now);
  assert(words.detector.checking_stop());
  assert(words.tick(now, false, true, true, {}, true) == Words::DiscardStop && !words.detector.checking_stop());
  speak(true, 6, 6);
  assert(words.tick(now, false, true, true, {}, true) == Words::DiscardStop);
  speak(false, 6, 6);
  assert(words.tick(now, false, true, true, {}, true) == Words::Nothing);
  for (bool reverse : {true, false}) {
    words.tick(now, false, true, true, ring);
    speak(reverse, 6, 0);
    speak(false, 6, 6);
    assert(words.tick(now, false, true, true, ring) == Words::Nothing);
  }
  words.tick(now, false, true, true, ring);
  speak(false, 6, 0);
  const auto extra = frame(4);
  for (int i = 0; i < 5; ++i) words.detector.mic(extra.data(), extra.size(), now);
  speak(true, 6, 6);
  assert(words.tick(now, false, true, true, ring) == Words::Nothing);
  Words::Sound preview;
  preview.preview = true;
  assert(hear(false, true, preview) == Words::Nothing);
  assert(together(false, preview, 0) == Words::Nothing);
  for (auto local : {esphome::webclock::VoiceSound::Alarm, esphome::webclock::VoiceSound::Timer,
                     esphome::webclock::VoiceSound::Pomodoro}) {
    Words::Sound alert;
    alert.local = local;
    alert.local_start = 500;
    assert(hear(false, true, alert) == Words::StopRing);
    assert(together(false, alert, 3) == Words::StopRing);
  }

  // Mix the actual built-in chime into mic frames, including the gaps between words.
  // A timer must ignore its own chime and a wake alone must never stop the timer.
  for (int phase : {0, 1703, 8125}) {
    Words::Sound timer;
    timer.local = esphome::webclock::VoiceSound::Timer;
    timer.local_start = ++now;
    const bool wake_first = phase != 0;
    bool playing = true;
    words.tick(now, false, true, true, timer, false, playing);
    auto feed = [&](int syllable, int frames) {
      auto result = Words::Nothing;
      for (int i = 0; i < frames; ++i) {
        int16_t mixed[512];
        std::memcpy(mixed, sounds[syllable].data(), sizeof(mixed));
        bool audible = false;
        for (auto &sample : mixed) {
          audible |= playing && rlcd_audio::FALLBACK[phase] != 0;
          if (playing) sample += rlcd_audio::FALLBACK[phase] / 6;
          phase = (phase + 1) % rlcd_audio::SAMPLE_RATE;
        }
        now += 32;
        words.detector.mic(reinterpret_cast<const uint8_t *>(mixed), sizeof(mixed), now, audible);
        auto event = words.tick(now, false, true, true, timer, false, playing);
        if (event != Words::Nothing) {
          assert(result == Words::Nothing);
          result = event;
        }
      }
      return result;
    };
    assert(feed(4, 65) == Words::Nothing);
    if (wake_first) {
      for (int i = 0; i < 4; ++i) assert(feed(i, 6) == Words::Nothing);
      assert(feed(4, 12) == Words::ListenForStop);
      playing = false;  // The main loop pauses the speaker for the next word.
      words.tick(now, false, true, true, timer, false, playing);
    }
    for (int i = 3; i >= 0; --i) assert(feed(i, 6) == Words::Nothing);
    assert(feed(4, 12) == Words::StopRing);
  }

  // A quiet word in the 300 ms gap can have the same dominant frequencies as the chime.
  // With no corresponding speaker output, all eight voiced frames must survive.
  // Across four chime cycles the last audible frame ends with 0 to 384 silent samples.
  for (int silence : {0, 128, 256, 384}) {
    PhraseDetector detector;
    detector.read(PhraseDetector::Stop, ring, true);
    int16_t end[512];
    for (int i = 0; i < 512; ++i) end[i] = rlcd_audio::FALLBACK[3200 - 512 + silence + i] / 6;
    detector.mic(reinterpret_cast<const uint8_t *>(end), sizeof(end), now, true);
    for (int i = 0; i < 8; ++i) {
      int16_t word[512];
      for (int k = 0; k < 512; ++k) {
        const double t = 6.283185307 * k / (i < 4 ? 80 : 64);
        word[k] = 700 * std::sin(4 * t) + 140 * std::sin(t);
      }
      detector.mic(reinterpret_cast<const uint8_t *>(word), sizeof(word), now, false);
    }
    for (int i = 0; i < 10; ++i) detector.mic(sounds[4].data(), Spectrum::bytes, now, false);
    const auto *input = detector.read(PhraseDetector::Stop, ring, true);
    assert(input && input->active == 8);
  }

  // A pending match cannot follow a ring into another occurrence, or survive disabling voice.
  for (bool enabled : {true, false}) {
    words.tick(now, false, true, true, ring);
    speak(false, 6, 0);
    speak(true, 6, 6);
    if (enabled) ++ring.server_start;
    assert(words.tick(now, false, enabled, true, ring) == Words::Nothing);
  }

  auto choose = [&](Words::Action action) {
    for (int i = 0; i < Words::ActionCount && words.action != action; ++i) key(Menu::Select);
    assert(words.action == action);
    key(Menu::Confirm);
  };
  // Testing saved words stays in the tester until Back, even after a completed non-match.
  for (bool stop : {true, false}) {
    words.open(stop);
    choose(Words::Test);
    assert(hear(true, stop, {}, 3) == Words::Redraw && words.notice == Words::Retry);
    assert(words.step == Words::Next && words.action == Words::Test && !words.trial_active(now));
    assert(!key(Menu::Confirm) && words.step == Words::Listening && words.notice == Words::None);
    assert(hear(true, stop) == Words::Redraw && words.notice == Words::Matched);
    assert(words.step == Words::Next && words.action == Words::Test && !words.trial_active(now));
    words.builtin_wake(now);
    assert(words.notice == Words::Matched && hear(true, false) == Words::Nothing);
    key(Menu::Confirm);
    now += 5500;
    assert(words.tick(now, true, true, true, {}) == Words::Redraw && words.notice == Words::Retry);
    assert(words.step == Words::Next && words.action == Words::Test);
    key(Menu::Confirm);
    words.builtin_wake(now + 400);
    assert(words.notice == Words::TooSimilar && words.step == Words::Next && words.action == Words::Test);
    if (!stop) {
      key(Menu::Confirm);
      assert(hear(true, true) == Words::Redraw && words.notice == Words::TooSimilar);
      assert(words.step == Words::Next && words.action == Words::Test);
    }
    assert(!key(Menu::Back) && words.step == Words::Options && commits == 2);
  }
  words.open(true);
  assert(!words.available(Words::ServerRecord));
  choose(Words::Test);
  assert(together(true, {}, 2) == Words::Redraw && words.notice == Words::Matched);
  choose(Words::Test);
  assert(hear(true, false) == Words::Redraw && words.notice == Words::SayStop);
  assert(hear(true, true) == Words::Redraw && words.notice == Words::Matched && commits == 2);
  // A real alarm between the two parts of a dry run cannot claim the second word.
  choose(Words::Test);
  assert(hear(true, false) == Words::Redraw && words.notice == Words::SayStop);
  assert(words.tick(now, true, true, true, ring) == Words::Redraw && words.notice == Words::Interrupted);
  const auto trial_end = now + 4000;
  assert(hear(true, true, ring) == Words::Nothing);
  now = trial_end - 64;
  for (int i = 0; i < 24 + PhraseInput::gap; ++i) {
    const auto &pcm = sounds[i < 24 ? 3 - i / 6 : 4];
    words.detector.mic(pcm.data(), pcm.size(), now);
    now += 32;
    assert(words.tick(now, true, true, true, ring) == Words::Nothing);
    assert(words.trial_active(now) == (i < 24 + PhraseInput::gap - 1));
  }
  assert(hear(true, true, ring) == Words::StopRing);
  choose(Words::Test);
  assert(hear(true, false) == Words::Redraw && words.notice == Words::SayStop);
  now += 4000;
  assert(words.tick(now, true, true, true, {}) == Words::Redraw && words.notice == Words::Retry);
  key(Menu::Back);
  choose(Words::Test);
  assert(hear(true, true) == Words::Redraw && words.notice == Words::Matched);
  assert(!key(Menu::Back));
  auto stop_sample = std::make_unique<PhraseSample>(*words.saved[1]);
  choose(Words::Remove);
  assert(words.step == Words::Erase && commits == 2);
  writing = false;
  key(Menu::Confirm);
  assert(words.notice == Words::StorageError && words.has_word());
  writing = true;
  key(Menu::Confirm);
  assert(!words.has_word() && words.profiles[0].present() && commits == 3);
  assert(!words.available(Words::Replay) && !words.replay().data);
  assert(hear(false, true, ring) == Words::Nothing);
  assert(together(false, ring, 0) == Words::Nothing);

  // Neither a short "停止" nor a locally conflicting take is a failed recognition
  // during server recording. Quality is decided by the server after explicit submission.
  for (bool stop : {false, true}) {
    words.open(stop, true);
    choose(Words::ServerRecord);
    now += 5300;
    assert(words.tick(now, true, true, false, {}) == Words::Nothing && words.recording());
    key(Menu::Confirm);
    assert(words.notice == Words::NoAudio && !words.count);
    key(Menu::Confirm);
    assert(hear(true, false, {}, 24) == Words::Nothing && words.recording());
    key(Menu::Confirm);
    assert(words.count == 1 && words.training_page());
    key(Menu::Back);
    assert(!words.training_page() && !words.take_training());
    key(Menu::Select);
    if (words.action != Words::ServerRecord) key(Menu::Select);
    assert(words.action == Words::ServerRecord);
    for (int i = 0; i < 4; ++i) {
      key(Menu::Confirm);
      assert(!words.testing());
      now += 160;
      words.tick(now, true, true, false, {});
      speak(false, i == 0 ? 2 : 6, i % 2 ? 6 : 0);
      now += 60000;
      assert(words.tick(now, true, true, false, {}) == Words::Nothing && words.recording());
      key(Menu::Confirm);
      assert(words.training_page() && !words.recording());
      assert(words.step == (i == 3 ? Words::Submit : Words::Next) && words.notice == Words::None);
    }
    key(Menu::Confirm);
    auto short_takes = words.take_training();
    assert(short_takes && short_takes->takes.front().length == 8 && short_takes->audio_size() == 80 * 256);
    assert(std::any_of(short_takes->clips.begin(), short_takes->clips.begin() + 8 * 256, [](int v) { return v; }));
    assert(short_takes->body().substr(0, 4) == (stop ? "WKST" : "WKWT"));
    words.received(nullptr, 0, now);
    assert(words.notice == Words::TrainingRejected && !words.count && commits == 3);
    assert(words.action == Words::ServerRecord);
    for (auto [bytes, reason] : {std::pair<size_t, Words::Notice>{0, Words::TrainingRejected},
                                 {SIZE_MAX, Words::TrainingError}}) {
      words.step = Words::Download;
      words.received(nullptr, bytes, now);
      assert(words.notice == reason && words.action == Words::ServerRecord);
    }
    assert(words.profiles[0].present() && !words.profiles[1].present());
  }

  // A confirmed upload is distinct from confirming the returned template.
  words.open(true, true);
  choose(Words::ServerRecord);
  now += 200;
  words.builtin_wake(now);
  assert(hear(true, false, {}, 16) == Words::Nothing);
  speak(true, 6, 6);
  key(Menu::Confirm);
  assert(words.notice == Words::Retry && !words.count);
  for (int i = 0; i < 4; ++i) {
    key(Menu::Confirm);
    words.builtin_wake(now);  // Ignore the button guard and the previous discarded take.
    now += 400;
    words.tick(now, true, true, false, {});
    speak(true, 6, 0);
    key(Menu::Confirm);
    assert(words.tick(now, true, true, false, {}) == Words::Nothing);
    assert(words.step == (i == 3 ? Words::Submit : Words::Next));
  }
  assert(!words.has_word() && commits == 3);
  key(Menu::Confirm);
  words.cancel_download(true);
  assert(words.step == Words::Submit && words.notice == Words::NeedServer);
  key(Menu::Confirm);
  auto batch = words.take_training();
  assert(words.step == Words::Download && batch && batch->body().substr(0, 4) == "WKST");
  assert(batch->body().size() == 3976 + 4 * 24 * 256);
  assert(std::equal(batch->clips.begin(), batch->clips.begin() + 24 * 256, stop_sample->clip.begin()));
  words.received(std::make_unique<PhraseSample>(*stop_sample), stop_sample->size(), now);
  assert(words.review() && words.trained && words.action == Words::Replay && words.replay().data);
  assert(words.tick(now, true, false, false, {}) == Words::Nothing && words.review());
  assert(!key(Menu::Back) && !words.has_word() && commits == 3);

  auto receive = [&](const PhraseSample &sample, size_t size) {
    words.offer(true, std::make_unique<PhraseSample>(sample), size, now);
  };
  receive(*words.saved[0], words.saved[0]->size());
  assert(words.notice == Words::DownloadError && words.step == Words::Rejected);
  key(Menu::Confirm);
  auto conflict = std::make_unique<PhraseSample>(*words.saved[0]);
  conflict->magic = PhraseSample::tag(true, conflict->neural());
  receive(*conflict, conflict->size());
  assert(words.notice == Words::TooSimilar && !words.review());
  key(Menu::Back);
  receive(*stop_sample, stop_sample->size() - 1);
  assert(words.notice == Words::DownloadError && words.step == Words::Rejected);
  key(Menu::Confirm);
  receive(*stop_sample, stop_sample->size());
  assert(words.review() && !words.trained && !words.has_word() && words.action == Words::Replay);
  key(Menu::Confirm);
  assert(words.review() && commits == 3);
  now += 120000;
  assert(words.tick(now, true, true, false, {}) == Words::Redraw);
  assert(!words.review() && !words.has_word() && commits == 3);
  receive(*stop_sample, stop_sample->size());
  key(Menu::Select);
  writing = false;
  key(Menu::Confirm);
  assert(words.review() && words.notice == Words::StorageError && !words.has_word());
  writing = true;
  assert(key(Menu::Confirm) && words.has_pair() && commits == 4);
  assert(together(false, ring, 1) == Words::StopRing);
  // An incoming wake clip cannot override the existing word or act while another edit is open.
  words.open(false, true);
  auto original = words.saved[0].get();
  auto wake = std::make_unique<PhraseSample>(*original);
  wake->clip[0] ^= 7;
  words.offer(false, std::move(wake), original->size(), now);
  assert(words.review() && words.saved[0].get() == original);
  key(Menu::Back);
  assert(!words.review() && words.saved[0].get() == original && commits == 4);
  // A manual fetch opens the same preview without recording or overwriting.
  words.request_results(false, true);
  assert(words.pulling && words.notice == Words::Disabled && !words.selectable());
  words.request_results(true, false);
  assert(words.notice == Words::NeedServer);
  words.request_results(true, true);
  words.received(nullptr, 0, now);
  assert(words.notice == Words::NoResults && !words.training_page());
  assert(key(Menu::Confirm) && !words.pulling);
  for (bool stop : {false, true}) {
    words.request_results(true, true);
    assert(words.step == Words::Download && !words.recording() && !words.training_page());
    auto copy = std::make_unique<PhraseSample>(*words.saved[stop]);
    esphome::webclock::PhraseLabel label{.position = stop ? 2u : 1u, .total = 2};
    // The same bytes under a new activation must still require physical approval.
    words.received(std::move(copy), words.saved[stop]->size(), now, label);
    assert(words.review() && key(Menu::Back));
    words.request_results(true, true);
    label.confirmed = true;
    words.received(std::make_unique<PhraseSample>(*words.saved[stop]), words.saved[stop]->size(), now, label);
    assert(words.stop == stop && words.notice == Words::AlreadySaved && !words.review() && commits == 4);
    assert(words.label.position == label.position && key(Menu::Back) && !words.label.total);
    words.offer(stop, std::make_unique<PhraseSample>(*words.saved[stop]), words.saved[stop]->size(), now, label);
    assert(!words.incoming() && words.notice == Words::AlreadySaved);
    words.request_results(true, true);
    copy = std::make_unique<PhraseSample>(*words.saved[stop]);
    copy->clip[0] ^= 1;
    words.received(std::move(copy), words.saved[stop]->size(), now, label);
    assert(words.review() && words.label.position == label.position && key(Menu::Back));
    words.request_results(true, true);
    copy = std::make_unique<PhraseSample>(*words.saved[stop]);
    words.received(std::move(copy), words.saved[stop]->size(), now);
    assert(words.stop == stop && words.review() && words.pulling && !words.trained);
    assert(key(Menu::Back) && !words.pulling && commits == 4);
  }
  words.request_results(true, true);
  esphome::webclock::PhraseLabel first{.text = {'H', 'i'}, .position = 1, .total = 2, .confirmed = true};
  words.received(std::make_unique<PhraseSample>(*original), original->size(), now, first);
  words.request_results(true, true, true);
  assert(words.received_wake == "Hi" && !words.label.total);
  words.request_results(true, true);
  assert(words.received_wake.empty());
  key(Menu::Back);
  words.open(false);
  choose(Words::Record);
  words.offer(true, std::make_unique<PhraseSample>(*stop_sample), stop_sample->size(), now);
  assert(words.step == Words::Listening && !words.stop);
  key(Menu::Back);
  words.open(true);
  words.saved[1].reset();  // A legacy profile has features but no recording.
  words.open(true);
  assert(words.has_word() && !words.available(Words::Replay) && words.action == Words::Record);
  key(Menu::Confirm);
  key(Menu::Confirm);
  assert(words.notice == Words::NoAudio && !words.count && words.has_word());

  words.open(false);
  choose(Words::Remove);
  key(Menu::Confirm);
  assert(!words.has_word() && !words.saved[0] && words.profiles[1].present() && commits == 5);
  assert(hear(false, false) == Words::Nothing);
  assert(hear(false, true, ring) == Words::StopRing);
  PhraseInput input;
  const auto tone = Spectrum::extract(sounds[0].data());
  for (int i = 0; i < 40; ++i) assert(!input.append(tone));
  for (int i = 0; i < 10; ++i) assert(!input.append({}));
  for (int i = 0; i < 80; ++i) assert(!input.append(Spectrum::extract(sounds[i % 4].data())));
  for (int i = 0; i < 10; ++i) assert(!input.append({}));
  for (int i = 0; i <= PhraseInput::capacity; ++i)
    assert(!input.append(Spectrum::extract(sounds[i % 4].data()), true));
  for (int i = 0; i < PhraseInput::gap; ++i) assert(!input.append({}, true));
  words.profiles[0].samples.back().length = 255;
  assert(!words.profiles[0].valid());
}
