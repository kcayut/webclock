// Deterministic host test of the board's update controller. Only flash, HTTP,
// task scheduling and bootloader status are simulated. No device or server.
#include "clock_tools.h"
#include "firmware_release.h"
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace muse {
using esp_err_t = int;
using nvs_handle_t = unsigned;
constexpr int ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1, NVS_READONLY = 2, portMAX_DELAY = -1;
struct muse_credentials_t { char data[16]; };
std::atomic_bool paired{};
char sdk_token[8]{};
int opened = ESP_ERR_NVS_NOT_FOUND, token_rc = ESP_ERR_NVS_NOT_FOUND, owner_rc = ESP_ERR_NVS_NOT_FOUND;
bool store_mutex{}, locked{};
void xSemaphoreTake(bool, int) { assert(!locked); locked = true; }
void xSemaphoreGive(bool) { assert(locked); locked = false; }
int store_open(nvs_handle_t *h, int mode) {
  assert(mode == NVS_READONLY && locked == store_mutex);
  *h = 1;
  return opened;
}
void nvs_close(nvs_handle_t) {}
int nvs_get_str(nvs_handle_t, const char *key, char *data, size_t *len) {
  assert(!data && !strcmp(key, "sdk_token"));
  *len = 5;
  return token_rc;
}
int nvs_get_blob(nvs_handle_t, const char *key, void *data, size_t *len) {
  assert(!data && !strcmp(key, "owner"));
  *len = sizeof(muse_credentials_t);
  return owner_rc;
}
int decoded_owner = -1;
muse_credentials_t *allocate_credentials() {
  return static_cast<muse_credentials_t *>(calloc(1, sizeof(muse_credentials_t)));
}
int read_credentials(muse_credentials_t *) { return decoded_owner; }
void wipe(void *p, size_t n) { memset(p, 0, n); }
#include "muse_settings.inc"
void test_storage() {
  assert(muse_settings_ready());  // Never used Muse.
  opened = -1;
  assert(!muse_settings_ready());
  opened = ESP_OK;
  assert(muse_settings_ready());
  token_rc = ESP_OK;
  assert(!muse_settings_ready());  // Saved SDK token failed to load.
  strcpy(sdk_token, "test");
  store_mutex = true;
  assert(muse_settings_ready());  // Configured but unpaired.
  owner_rc = ESP_OK;
  assert(!muse_settings_ready());  // Invalid stored owner.
  decoded_owner = ESP_OK;
  assert(muse_settings_ready() && !paired);  // BLE failed before reading valid storage.
  paired = true;
  assert(muse_settings_ready());  // No BLE or Wi-Fi connection required.
  owner_rc = ESP_ERR_NVS_NOT_FOUND;
  assert(!muse_settings_ready() && !locked);
  owner_rc = ESP_OK;
}
}

namespace esphome::ota {
enum OTAState { OTA_STARTED };
struct OTAComponent {};
struct OTAGlobalStateListener {
  virtual void on_ota_global_state(OTAState, float, uint8_t, OTAComponent *) = 0;
  void add_global_state_listener(OTAGlobalStateListener *) {}
};
OTAGlobalStateListener *listener;
auto *get_global_ota_callback() { return listener; }
}

namespace rlcd_update {
constexpr int ESP_OK = 0, pdPASS = 1;
bool write_error{}, switch_error{}, low{}, out_of_memory{};
uint64_t now{};
unsigned activations{}, writes{};
int64_t esp_timer_get_time() { return now * 1000; }

// Model the restoring globals separately from the live Tools object. A recent
// edit may still be waiting for the next poll when the update finishes.
template<class T> struct Global {
  T value{}, pending{}, saved{};
  void update() { pending = value; }
  void load() { value = saved; }
};
Global<rlcd_tools::ToolSettings> time_tools;
Global<rlcd_tools::Prefs> manual;
Global<deskclock::DisplayPrefs> display;
Global<uint8_t> avatar;
struct Preferences {
  bool sync() {
    if (write_error) return false;
    ++writes;
    time_tools.saved = time_tools.pending;
    manual.saved = manual.pending;
    display.saved = display.pending;
    avatar.saved = avatar.pending;
    return true;
  }
} store;
void reboot() {
  auto &tools = rlcd_tools::tools;
  tools = {};
  time_tools.load();
  manual.load();
  display.load();
  avatar.load();
  time_tools.value.restore(manual.value, {});
  const auto &presets = time_tools.value.presets;
  tools.pomodoro.minutes = presets.profiles[presets.selected];
}
enum esp_ota_img_states_t { ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID, ESP_OTA_IMG_ABORTED, ESP_OTA_IMG_INVALID };
struct esp_partition_t { uint32_t address; esp_ota_img_states_t state; };
esp_partition_t original{0x10000, ESP_OTA_IMG_VALID}, update{0x690000, ESP_OTA_IMG_INVALID};
const esp_partition_t *running = &original;
const auto *esp_ota_get_running_partition() { return running; }
const auto *esp_ota_get_next_update_partition(void *) { return running == &original ? &update : &original; }
int esp_ota_get_state_partition(const esp_partition_t *part, esp_ota_img_states_t *state) {
  *state = part->state;
  return ESP_OK;
}
int esp_ota_set_boot_partition(const esp_partition_t *part) {
  assert(part == &update);
  if (switch_error) return 1;
  ++activations;
  return ESP_OK;
}
const auto *inactive_slot() { return esp_ota_get_next_update_partition(nullptr); }
bool rollback_loader() { return true; }
bool esp_ota_check_rollback_is_possible() { return true; }
int esp_ota_mark_app_invalid_rollback_and_reboot() { update.state = ESP_OTA_IMG_ABORTED; return 0; }
void esp_restart() { running = &original; }
void (*worker)(void *);
void *argument;
int xTaskCreate(void (*run)(void *), const char *, int, void *arg, int, void *) {
  if (out_of_memory) return 0;
  assert(!worker);
  worker = run;
  argument = arg;
  return pdPASS;
}
void vTaskDelete(void *) {}
void finish_work() {
  const auto run = worker;
  worker = nullptr;
  assert(run);
  run(argument);
}
struct Image { void abort() {} };
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#include "controller.inc"

void start(Updater &u) {
  esphome::ota::listener = &u;
  u.low_power = [] { return low; };
  u.save_settings = [] { return muse::muse_settings_ready() &&
                               flush_settings(&store, &time_tools, &manual, &display, &avatar); };
  u.boot();
}
void stage(Updater &u) {
  u.check("1.9.8", true, true);
  finish_work();
  assert(u.poll(true, true, true, false) && u.state == State::Available);
  u.state = State::Confirm;
  u.install(true);
  assert(u.state == State::Transfer);
  finish_work();
  assert(u.poll(true, false, false, false) && u.state == State::Verified);
}
}

int main() {
  muse::test_storage();
  using namespace rlcd_update;
  using rlcd_tools::tools;
  Updater clock;
  start(clock);
  assert(clock.healthy(true));
  clock.confirmed();
  reboot();
  auto &presets = time_tools.value.presets;
  presets.seconds = {301, 302, 303, 304, 305, 306};
  for (unsigned i = 0; i < presets.capacity; ++i) presets.profiles[i] = {uint8_t(25 + i), 7, 18};
  presets.selected = 5;
  manual.value.duration_seconds = 1234;
  display.value.calendar = false;
  display.value.reminders = true;
  avatar.value = 4;
  tools.pomodoro.countdown.toggle(0, 600);
  tools.stopwatch.toggle(0);
  tools.timers.slots[0].clock.toggle(0, 30);
  clock.check("1.9.8", false, true);
  assert(clock.state == State::Offline);
  out_of_memory = true;
  clock.check("1.9.8", true, true);
  assert(clock.state == State::NoMemory);
  out_of_memory = false;
  clock.check("1.9.8", true, true);
  clock.cancel();
  clock.check("1.9.8", true, true);
  finish_work();
  assert(clock.poll(true, false, false, false) && clock.state == State::Checking);
  finish_work();
  assert(clock.poll(true, false, false, false) && clock.state == State::Available);
  clock.state = State::Confirm;
  clock.install(true);
  clock.cancel();
  finish_work();
  assert(clock.poll(true, false, false, false) && clock.state == State::Cancelled);
  stage(clock);
  clock.cancel();
  now += 500;
  assert(!clock.poll(true, false, false, false) && activations == 0 && !writes);
  stage(clock);
  now += 500;
  muse::owner_rc = -1;
  assert(clock.poll(true, false, false, false) && clock.state == State::SaveError && !activations && !writes);
  muse::owner_rc = ESP_OK;
  stage(clock);
  now += 500;
  write_error = true;
  assert(clock.poll(true, false, false, false) && clock.state == State::SaveError && !activations);
  assert(!writes && tools.has_timer_progress() && presets.seconds[5] == 306);
  write_error = false;
  switch_error = true;
  stage(clock);
  now += 500;
  assert(clock.poll(true, false, false, false) && clock.state == State::WriteError && !activations && tools.has_timer_progress());
  switch_error = false;
  stage(clock);
  now += 500;
  assert(clock.poll(true, true, false, false) && clock.state == State::WaitAlarm);
  assert(clock.poll(true, false, true, false) && clock.state == State::WaitSnooze);
  now += 900;
  assert(clock.poll(true, false, false, false) && clock.state == State::Verified);
  low = true;
  now += 500;
  assert(clock.poll(true, false, false, false) && clock.state == State::WaitPower && !activations);
  low = false;
  now += 5000;
  tools.stopwatch.toggle(now);
  presets.seconds[5] = 5999;
  presets.profiles[5] = {33, 6, 21};
  const auto expected = presets;
  assert(clock.poll(true, false, false, false) && clock.state == State::Restart && activations == 1);
  const auto check_settings = [&] {
    reboot();
    assert(presets.seconds == expected.seconds && presets.profiles == expected.profiles);
    assert(presets.selected == 5 && tools.pomodoro.minutes == expected.profiles[5]);
    assert(!tools.has_timer_progress() && tools.stopwatch.elapsed(now) == 0);
    assert(!tools.timers.slots[0].clock.active() && tools.pomodoro.ready());
    assert(!display.value.calendar && display.value.reminders && avatar.value == 4);
    assert(manual.value.duration() == 1234);
  };
  running = &update;
  update.state = ESP_OTA_IMG_PENDING_VERIFY;
  Updater trial;
  check_settings();
  start(trial);
  assert(!trial.healthy(false));
  Updater reverted;
  start(reverted);
  assert(reverted.restored);
  check_settings();

  running = &update;
  update.state = ESP_OTA_IMG_PENDING_VERIFY;
  Updater success;
  start(success);
  assert(success.healthy(true));
  update.state = ESP_OTA_IMG_VALID;
  success.confirmed();
  check_settings();
}
