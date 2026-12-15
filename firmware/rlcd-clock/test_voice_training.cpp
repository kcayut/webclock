#include "voice_phrase.h"
#include <atomic>
#include <cassert>
#include <functional>
#include <utility>

// Deterministic worker, network and microphone for the same Training class as the clock.
static int64_t now;
static std::function<void()> step, worker;
static int64_t esp_timer_get_time() { return now; }
static void vTaskDelay(int) { now += 40000; step(); }
static void vTaskDelete(void *) {}
static void *heap_caps_realloc(void *p, size_t n, int) { return std::realloc(p, n); }
constexpr int pdPASS = 1, MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
static int pdMS_TO_TICKS(int n) { return n; }
static int xTaskCreate(void (*fn)(void *), const char *, int, void *ctx, int, void *) {
  worker = [=] { fn(ctx); };
  return pdPASS;
}

namespace esphome::webclock {
struct WebClock {
  int status = 200, requests = 0, sent = 0;
  bool voice_paired() { return true; }
  bool private_sync_allowed() { return true; }
  std::string training_ticket(int &code, const std::string &current, bool recording) {
    ++requests;
    code = status;
    if (recording) assert(!current.empty());
    if (code != 200) return {};
    return current.empty() ? "c0" : current;
  }
  int upload_training(const char *ticket, std::string_view bytes, const std::atomic<bool> &allowed,
                      std::string_view stage, std::string &next) {
    assert(allowed && !bytes.empty() && bytes.size() <= 256000);
    ++sent;
    if (sent == 1) {
      assert(std::string_view(ticket) == "c0" && stage == "more-0");
      return 202;
    }
    if (sent == 2) {
      assert(std::string_view(ticket) == "c0" && stage == "end-1");
      next = "c1";
    } else {
      assert(sent == 3 && std::string_view(ticket) == "c1" && stage == "end-0");
    }
    return 204;
  }
};
}  // namespace esphome::webclock

#include "voice_training.h"

int main() {
  using T = rlcd_voice::Training;
  T training;
  esphome::webclock::WebClock clock;
  std::array<uint8_t, 1024> silence{}, tone{};
  for (int i = 0; i < 512; ++i) tone[2 * i + 1] = (i / 16) % 2 ? 10 : 246;
  auto feed = [&](int n, const auto &pcm) {
    for (int i = 0; i < n; ++i) training.feed(pcm.data(), pcm.size());
  };
  training.tick(clock, true, true, true, true, false);
  training.press();
  assert(!training.recording());
  int turn = 0;
  step = [&] {
    switch (++turn) {
      case 1:
        assert(training.state() == T::Ready);
        training.press();
        feed(3000, silence);
        feed(280, tone);
        feed(3000, silence);
        assert(training.recording() && !clock.sent);
        clock.status = 0;
        now += 20000000;
        break;
      case 2:
        assert(training.recording() && !clock.sent);
        clock.status = 200;
        now += 20000000;
        break;
      case 3:
        assert(training.recording() && clock.requests == 3);
        training.press();
        assert(training.state() == T::Sending);
        break;
      case 4:
        assert(training.state() == T::Done && clock.sent == 2);
        training.press();
        assert(training.recording());
        feed(20, tone);
        training.press();
        break;
      case 5:
        assert(training.state() == T::Done && clock.sent == 3 && clock.requests == 3);
        training.cancel();
        break;
      default: assert(false);
    }
  };
  worker();
  assert(training.state() == T::Ready);
  training.tick(clock, true, true, true, true, false);
  step = [&] {
    training.press();
    feed(15, tone);
    assert(training.recording());
    training.cancel();
  };
  worker();
  assert(clock.sent == 3 && training.state() == T::Ready);
}
