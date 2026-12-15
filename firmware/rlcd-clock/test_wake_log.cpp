#include "wake_log.h"
#include <cassert>

static uint8_t *allocate_pcm(size_t bytes) {
  return static_cast<uint8_t *>(std::malloc(bytes));
}

static void test_command_window() {
  using rlcd_voice::CommandWindow;
  constexpr size_t ms = CommandWindow::second / 1000;
  CommandWindow soft;
  soft.prompt_shown();
  std::array<int16_t, 512> frame;
  constexpr int wave[] = {0, 392, 694, 854, 896, 854, 694, 392, 0, -392, -694, -854, -896, -854, -694, -392};
  auto feed = [&](int amplitude, bool chime = false) {
    for (size_t i = 0; i < frame.size(); ++i)
      frame[i] = (i % 64 < 32 ? amplitude : -amplitude) + (chime ? 2 * wave[i % 16] : 0);
    rlcd_voice::suppress_chime(reinterpret_cast<uint8_t *>(frame.data()), sizeof(frame));
    const auto *pcm = reinterpret_cast<const uint8_t *>(frame.data());
    soft.append(sizeof(frame), soft.activity(pcm, sizeof(frame), false), false);
  };
  feed(0, true);
  feed(90);
  assert(soft.active == 0);
  feed(220, true);
  for (int i = 0; i < 4; ++i) feed(160);
  assert(soft.active >= esphome::webclock::voice_min_active_bytes);
  assert(!soft.activity(reinterpret_cast<const uint8_t *>(frame.data()), sizeof(frame), true));
  assert(soft.append(2000 * ms, 0, false));

  CommandWindow delayed;
  // Even a late refresh and residual wake-word audio must not eat the wait for speech.
  assert(!delayed.append(200 * ms, 150 * ms, false));
  assert(!delayed.append(1900 * ms, 0, false));
  delayed.prompt_shown();
  assert(!delayed.append(2000 * ms, 0, false));
  delayed.prompt_shown();
  assert(!delayed.append(749 * ms, 0, false));
  assert(delayed.append(ms, 0, false));

  CommandWindow late;
  late.prompt_shown();
  assert(!late.append(2700 * ms, 0, false));
  assert(!late.append(300 * ms, 180 * ms, false));
  assert(!late.append(1199 * ms, 0, false));
  assert(late.append(ms, 0, false));

  CommandWindow quick;
  quick.prompt_shown();
  assert(!quick.append(600 * ms, 200 * ms, false));
  assert(!quick.append(1399 * ms, 0, false));
  assert(quick.append(ms, 0, false));

  CommandWindow stop;
  assert(!stop.append(400 * ms, 200 * ms, true));
  assert(!stop.append(299 * ms, 0, true));
  assert(stop.append(ms, 0, true));
  stop = {};
  assert(!stop.append(2999 * ms, 200 * ms, true));
  assert(stop.append(ms, ms, true));
}

int main() {
  test_command_window();
  using rlcd_voice::WakeLog;
  WakeLog log;
  assert(!log.recent(0).id);
  log.begin(0, nullptr);
  assert(log.recent(0).id && !log.recent(0).timestamp && !log.recent(0).collecting);
  assert(!log.replay(log.recent(0).id, allocate_pcm).data);

  log.begin(1000, allocate_pcm, true);
  const auto wake = log.recent(0).id;
  const uint8_t pcm[] = {1, 2, 3, 4};
  log.append(pcm, sizeof(pcm));
  assert(log.find(wake).collecting && !log.replay(wake, allocate_pcm).data);
  log.finish();
  auto replay = log.replay(wake, allocate_pcm);
  assert(replay.size == sizeof(pcm) && std::memcmp(replay.data.get(), pcm, sizeof(pcm)) == 0);
  assert(log.find(wake).timestamp == 1000);

  log.begin(1001, allocate_pcm);
  assert(log.find(wake).personal && !log.recent(0).personal);
  std::array<uint8_t, WakeLog::clip_limit + 2> long_audio{};
  log.append(long_audio.data(), long_audio.size());
  assert(log.recent(0).bytes == WakeLog::clip_limit && !log.recent(0).collecting);
  assert(!log.replay(log.recent(0).id, [](size_t) -> uint8_t * { return nullptr; }).data);

  for (size_t index = 1; index < WakeLog::limit; ++index) log.begin(1001 + index, nullptr);
  assert(!log.find(wake).id && log.recent(WakeLog::limit - 1).timestamp == 1001);
  assert(!log.recent(WakeLog::limit).id && !log.replay(wake, allocate_pcm).data);
  assert(std::memcmp(replay.data.get(), pcm, sizeof(pcm)) == 0);
}
