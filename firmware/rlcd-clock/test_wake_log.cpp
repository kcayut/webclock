#include "wake_log.h"
#include <cassert>

static uint8_t *allocate_pcm(size_t bytes) {
  return static_cast<uint8_t *>(std::malloc(bytes));
}

int main() {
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
