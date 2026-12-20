#include "esphome/core/defines.h"
#ifdef USE_WEBCLOCK_DESK
#include "ble_settings.h"
#include "qr_packet.h"
#include <atomic>
#include <mutex>
#include <esp_random.h>
#include <esp_timer.h>
#include <mbedtls/platform_util.h>
#include <host/ble_gap.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>
#ifdef USE_WEBCLOCK_MUSE
#include "alarm_ble_protocol.h"
#include <esp_heap_caps.h>
#include <memory>
extern "C" bool webclock_ble_use_muse();
#endif

namespace esphome::webclock::ble {
namespace {
const ble_uuid128_t SERVICE = BLE_UUID128_INIT(0x01,0xee,0xaa,0x62,0x75,0xc4,0x95,0x96,0xf8,0x4c,0x52,0x29,0x29,0xe3,0x21,0xe6);
const ble_uuid128_t PACKET = BLE_UUID128_INIT(0x02,0xee,0xaa,0x62,0x75,0xc4,0x95,0x96,0xf8,0x4c,0x52,0x29,0x29,0xe3,0x21,0xe6);

constexpr int64_t IDLE_US = 15000000;
constexpr int64_t RETRY_US = 250000;
enum class Mode { Off, Qr, Alarm };

// GAP procedures run on the host task. The clock calls the public interface from its own loop.
Mode advertising = Mode::Off;
Mode peer_mode = Mode::Off;
uint16_t peer = BLE_HS_CONN_HANDLE_NONE;
unsigned advertised_generation = 0, peer_generation = 0;
int64_t disconnect_at = 0, poll_at = 0;
std::atomic<bool> registered{false}, ready{false}, wake_queued{false};
ble_npl_event wake_event;
void (*poll_callback)(ble_npl_event *) = nullptr;
std::mutex guard;
std::string name;
QrKey key{};
Frame frame;
uint8_t ack[32]{};
std::array<uint8_t, MAX_PLAIN> plain{};
size_t pending = 0;
bool sealed = false, read = false;
int64_t expires = 0;
unsigned generation = 0;

#ifdef USE_WEBCLOCK_MUSE
const ble_uuid128_t ALARM_PACKET = BLE_UUID128_INIT(0x03,0xee,0xaa,0x62,0x75,0xc4,0x95,0x96,0xf8,0x4c,0x52,0x29,0x29,0xe3,0x21,0xe6);
QrKey alarm_key{};
std::array<char, 8> alarm_adv_name{};
bool alarm_enrolled = false;
unsigned alarm_generation = 0;
int64_t alarm_boost_until = 0;
uint32_t ticket_counter = 0;

struct AlarmSession {
  enum Phase { Challenge, Request, Queued, Handling, Reply, Done, Failed };
  Phase phase{Challenge};
  EnvelopeFrame<ALARM_MAX_REQUEST, 1> frame;
  AlarmChallenge challenge{};
  AlarmNonce nonce{};
  std::array<uint8_t, ALARM_MAX_REQUEST> json{};
  size_t json_size{0};
  uint32_t ticket{0};
  std::unique_ptr<uint8_t, decltype(&heap_caps_free)> stream{nullptr, heap_caps_free};
  size_t stream_size{0}, offset{0};

  void reset() {
    mbedtls_platform_zeroize(json.data(), json_size);
    json_size = 0;
    frame.size = 0;
    phase = Challenge;
    stream.reset();
    stream_size = offset = 0;
    ticket = 0;
  }
};
AlarmSession alarm;
#endif
}  // namespace

extern "C" void webclock_ble_wake() {
  if (ready && !wake_queued.exchange(true)) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &wake_event);
}

namespace {
bool qr_live(int64_t now) { return now < expires && generation == peer_generation; }

int access(uint16_t conn, uint16_t, ble_gatt_access_ctxt *ctx, void *) {
  std::lock_guard lock(guard);
  const auto now = esp_timer_get_time();
  if (conn != peer || peer_mode != Mode::Qr || !qr_live(now) || now >= disconnect_at)
    return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
  if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
    if (!sealed) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
    // The 128-bit receipt fits the default ATT MTU and acknowledges receipt only.
    if (os_mbuf_append(ctx->om, ack, 16)) return BLE_ATT_ERR_INSUFFICIENT_RES;
    read = true;
    return 0;
  }
  if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR || sealed) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
  uint8_t packet[20];
  uint16_t length = 0;
  if (ble_hs_mbuf_to_flat(ctx->om, packet, sizeof(packet), &length) || !frame.append(packet, length)) {
    frame.size = 0;
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  }
  disconnect_at = now + IDLE_US;
  if (!frame.complete()) return 0;
  const auto count = frame.size - NONCE - TAG;
  const bool valid = open_qr_packet(key, frame.data.data(), frame.size, plain.data(), ack) &&
      Settings{}.decode({reinterpret_cast<const char *>(plain.data()), count});
  frame.size = 0;
  if (!valid) {
    mbedtls_platform_zeroize(plain.data(), plain.size());
    return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
  }
  pending = count;
  sealed = true;
  mbedtls_platform_zeroize(key.data(), key.size());
  disconnect_at = now + 5000000;
  webclock_ble_wake();
  return 0;
}

#ifdef USE_WEBCLOCK_MUSE
bool alarm_live(int64_t now) {
  return peer_mode == Mode::Alarm && alarm_enrolled && alarm_generation == peer_generation && now < disconnect_at;
}

int alarm_read(ble_gatt_access_ctxt *ctx, int64_t now) {
  if (alarm.phase == AlarmSession::Challenge || alarm.phase == AlarmSession::Request) {
    if (os_mbuf_append(ctx->om, alarm.challenge.data(), alarm.challenge.size())) return BLE_ATT_ERR_INSUFFICIENT_RES;
    alarm.phase = AlarmSession::Request;
    return 0;
  }
  if (alarm.phase == AlarmSession::Queued || alarm.phase == AlarmSession::Handling) {
    const uint8_t wait = 0;
    return os_mbuf_append(ctx->om, &wait, 1) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
  }
  if ((alarm.phase != AlarmSession::Reply && alarm.phase != AlarmSession::Done) || alarm.offset >= alarm.stream_size)
    return BLE_ATT_ERR_INVALID_OFFSET;
  const auto size = std::min<size_t>(20, alarm.stream_size - alarm.offset);
  if (os_mbuf_append(ctx->om, alarm.stream.get() + alarm.offset, size)) return BLE_ATT_ERR_INSUFFICIENT_RES;
  if (alarm.phase == AlarmSession::Reply) {
    alarm_boost_until = now + IDLE_US;
    if (alarm.offset + size == alarm.stream_size) {
      alarm.phase = AlarmSession::Done;
      disconnect_at = now + 500000;
      webclock_ble_wake();
    } else {
      disconnect_at = now + IDLE_US;
    }
  }
  return 0;
}

int alarm_access(uint16_t conn, uint16_t, ble_gatt_access_ctxt *ctx, void *) {
  std::lock_guard lock(guard);
  const auto now = esp_timer_get_time();
  if (conn != peer || !alarm_live(now)) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
  if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) return alarm_read(ctx, now);
  if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
  uint8_t packet[20];
  uint16_t length = 0;
  const int rc = ble_hs_mbuf_to_flat(ctx->om, packet, sizeof(packet), &length);
  if (alarm.phase >= AlarmSession::Queued && alarm.phase <= AlarmSession::Done) {
    if (rc || length != 3 || packet[0] != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    const size_t offset = size_t(packet[1]) << 8 | packet[2];
    if (alarm.stream ? offset >= alarm.stream_size : offset != 0) return BLE_ATT_ERR_INVALID_OFFSET;
    alarm.offset = offset;
    return 0;
  }
  if (alarm.phase != AlarmSession::Request) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
  if (!rc && alarm.frame.append(packet, length)) {
    if (!alarm.frame.complete()) return 0;
    const auto count = alarm.frame.size - NONCE - TAG;
    if (open_alarm_request(alarm_key, alarm.challenge, alarm.frame.data.data(), alarm.frame.size, alarm.json.data())) {
      memcpy(alarm.nonce.data(), alarm.frame.data.data(), alarm.nonce.size());
      alarm.json_size = count;
      alarm.ticket = ++ticket_counter;
      alarm.phase = AlarmSession::Queued;
      disconnect_at = alarm_boost_until = now + IDLE_US;
      return 0;
    }
    mbedtls_platform_zeroize(alarm.json.data(), count);
  }
  // A malformed frame or a failed proof consumes this challenge.
  alarm.phase = AlarmSession::Failed;
  disconnect_at = now;
  webclock_ble_wake();
  return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
}
#endif

const ble_gatt_chr_def characteristics[] = {
    {.uuid = &PACKET.u, .access_cb = access, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE},
#ifdef USE_WEBCLOCK_MUSE
    {.uuid = &ALARM_PACKET.u, .access_cb = alarm_access, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE},
#endif
    {}};
const ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &SERVICE.u, .characteristics = characteristics}, {}};

void drop_peer() {
  peer = BLE_HS_CONN_HANDLE_NONE;
  peer_mode = Mode::Off;
  frame.size = 0;
#ifdef USE_WEBCLOCK_MUSE
  alarm.reset();
#endif
}

int gap(ble_gap_event *event, void *) {
  {
    std::lock_guard lock(guard);
    switch (event->type) {
      case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
          peer = event->connect.conn_handle;
          peer_mode = advertising;
          peer_generation = advertised_generation;
          disconnect_at = esp_timer_get_time() + IDLE_US;
#ifdef USE_WEBCLOCK_MUSE
          if (peer_mode == Mode::Alarm) esp_fill_random(alarm.challenge.data(), alarm.challenge.size());
#endif
        }
        advertising = Mode::Off;
        break;
      case BLE_GAP_EVENT_DISCONNECT:
        drop_peer();
        break;
      case BLE_GAP_EVENT_ADV_COMPLETE:
        advertising = Mode::Off;
        break;
      default:
        return 0;
    }
  }
  webclock_ble_wake();
  return 0;
}
}  // namespace

extern "C" bool webclock_ble_register() {
  registered = ble_gatts_count_cfg(services) == 0 && ble_gatts_add_svcs(services) == 0;
  return registered;
}

extern "C" void webclock_ble_synced(void (*poll)(ble_npl_event *)) {
  {
    std::lock_guard lock(guard);
    advertising = Mode::Off;
    drop_peer();
  }
  if (!ready) {
    poll_callback = poll;
    ble_npl_event_init(&wake_event, [](ble_npl_event *event) {
      wake_queued = false;
      poll_callback(event);
    }, nullptr);
    ready = true;
  }
  webclock_ble_wake();
}

extern "C" uint32_t webclock_ble_poll_delay() {
  if (!poll_at) return 0;
  return static_cast<uint32_t>(std::max<int64_t>(1, (poll_at - esp_timer_get_time() + 999) / 1000));
}

extern "C" bool webclock_ble_poll(bool available) {
  std::unique_lock lock(guard);
  const auto now = esp_timer_get_time();
  poll_at = 0;
  const bool qr_wanted = available && now < expires;
  if (expires && now >= expires) {
    expires = 0;
    mbedtls_platform_zeroize(key.data(), key.size());
    if (!read) {
      pending = 0;
      mbedtls_platform_zeroize(plain.data(), plain.size());
    }
    mbedtls_platform_zeroize(ack, sizeof(ack));
  }
  if (peer != BLE_HS_CONN_HANDLE_NONE) {
    bool keep = peer_mode == Mode::Qr && available && qr_live(now) && now < disconnect_at;
#ifdef USE_WEBCLOCK_MUSE
    if (peer_mode == Mode::Alarm) keep = alarm_live(now);
#endif
    poll_at = keep ? disconnect_at : now + RETRY_US;
    if (keep && peer_mode == Mode::Qr) poll_at = std::min(poll_at, expires);
    const auto handle = peer;
    lock.unlock();
    if (!keep) ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
    return true;
  }
  Mode wanted = Mode::Off;
  unsigned current_generation = generation;
  if (qr_wanted) {
    if (!sealed) wanted = Mode::Qr;
    poll_at = expires;
  }
#ifdef USE_WEBCLOCK_MUSE
  else if (available && alarm_enrolled) {
    wanted = Mode::Alarm;
    current_generation = alarm_generation;
  }
#endif
  if (wanted == advertising && wanted != Mode::Off && current_generation == advertised_generation && ble_gap_adv_active())
    return true;
  const auto previous = advertising;
  advertising = Mode::Off;
  uint8_t adv[31] = {2, BLE_HS_ADV_TYPE_FLAGS, 6, 17, BLE_HS_ADV_TYPE_COMP_UUIDS128};
  memcpy(adv + 5, SERVICE.value, 16);
  adv[21] = 9;
  adv[22] = BLE_HS_ADV_TYPE_COMP_NAME;
  if (wanted == Mode::Qr) memcpy(adv + 23, name.data(), 8);
#ifdef USE_WEBCLOCK_MUSE
  if (wanted == Mode::Alarm) memcpy(adv + 23, alarm_adv_name.data(), alarm_adv_name.size());
#endif
  lock.unlock();
  if (wanted == Mode::Off && previous == Mode::Off) return false;
  if (ble_gap_adv_active()) {
    const int rc = ble_gap_adv_stop();
    if (rc && rc != BLE_HS_EALREADY) {
      advertising = previous;
      poll_at = now + RETRY_US;
      return true;
    }
    // NimBLE requires stop and the next start to run in separate host events.
    webclock_ble_wake();
    return true;
  }
  if (wanted == Mode::Off) return false;
  const uint16_t interval = wanted == Mode::Alarm ? BLE_GAP_ADV_ITVL_MS(2000) : 0;
  const ble_gap_adv_params params{.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
                                 .itvl_min = interval, .itvl_max = interval};
  if (ble_gap_adv_set_data(adv, sizeof(adv)) || ble_gap_adv_rsp_set_data(nullptr, 0) ||
      ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, nullptr, BLE_HS_FOREVER, &params, gap, nullptr)) {
    poll_at = now + RETRY_US;
  } else {
    advertising = wanted;
    advertised_generation = current_generation;
  }
  return true;
}

namespace {
ble_npl_callout timer;
bool started = false;

void poll(ble_npl_event *) {
  webclock_ble_poll(true);
  const auto delay = webclock_ble_poll_delay();
  if (delay) ble_npl_callout_reset(&timer, std::max<ble_npl_time_t>(1, ble_npl_time_ms_to_ticks32(delay)));
  else ble_npl_callout_stop(&timer);
}

void synced() {
  if (ble_hs_util_ensure_addr(0)) return;
  if (!ready) ble_npl_callout_init(&timer, nimble_port_get_dflt_eventq(), poll, nullptr);
  webclock_ble_synced(poll);
}

bool start_host() {
  if (started) return true;
#ifdef USE_WEBCLOCK_MUSE
  if (webclock_ble_use_muse()) return started = registered;
#endif
  if (nimble_port_init() != ESP_OK) return false;
  ble_svc_gap_init();
  ble_svc_gatt_init();
  if (!webclock_ble_register()) {
    nimble_port_deinit();
    return false;
  }
  ble_hs_cfg.sync_cb = synced;
  nimble_port_freertos_init([](void *) { nimble_port_run(); nimble_port_freertos_deinit(); });
  started = true;
  return true;
}
}  // namespace

bool open(std::string &qr) {
  if (!start_host()) return false;
  std::lock_guard lock(guard);
  constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  std::array<uint8_t, 38> random;
  esp_fill_random(random.data(), random.size());
  name = "WC";
  for (int i = 0; i < 6; ++i) name += alphabet[random[i] & 31];
  qr = "WEBCLOCK-BLE:1:" + name + ":";
  for (size_t i = 6; i < random.size(); ++i) qr += alphabet[random[i] & 31];
  mbedtls_platform_zeroize(random.data(), random.size());
  if (!qr_key(qr, key)) return false;
  ++generation;
  mbedtls_platform_zeroize(plain.data(), pending);
  mbedtls_platform_zeroize(ack, sizeof(ack));
  frame.size = pending = 0;
  sealed = read = false;
  expires = esp_timer_get_time() + 300000000;
  webclock_ble_wake();
  return true;
}

void close() {
  std::lock_guard lock(guard);
  expires = pending = 0;
  mbedtls_platform_zeroize(key.data(), key.size());
  mbedtls_platform_zeroize(plain.data(), plain.size());
  mbedtls_platform_zeroize(ack, sizeof(ack));
  webclock_ble_wake();
}

bool take(std::string &body) {
  std::lock_guard lock(guard);
  // A receipt read before expiry still entitles the user to review on the next display tick.
  if (!pending || (!read && (esp_timer_get_time() >= expires || peer_mode == Mode::Qr))) return false;
  body.assign(reinterpret_cast<const char *>(plain.data()), pending);
  mbedtls_platform_zeroize(plain.data(), pending);
  pending = 0;
  return true;
}

#ifdef USE_WEBCLOCK_MUSE
bool set_alarm_key(const uint8_t *bytes) {
  if (bytes && !start_host()) return false;
  std::lock_guard lock(guard);
  if (bytes) {
    QrKey candidate;
    memcpy(candidate.data(), bytes, candidate.size());
    const bool ok = alarm_name(candidate, alarm_adv_name);
    if (ok) alarm_key = candidate;
    mbedtls_platform_zeroize(candidate.data(), candidate.size());
    if (!ok) return false;
  } else {
    mbedtls_platform_zeroize(alarm_key.data(), alarm_key.size());
    alarm_adv_name.fill(0);
  }
  alarm_enrolled = bytes != nullptr;
  ++alarm_generation;
  alarm.reset();
  alarm_boost_until = 0;
  webclock_ble_wake();
  return true;
}

bool alarm_active() {
  std::lock_guard lock(guard);
  // A connection without proof does not request higher CPU frequency.
  return esp_timer_get_time() < alarm_boost_until;
}

bool take_alarm_request(std::string &json, uint32_t &ticket) {
  std::lock_guard lock(guard);
  if (alarm.phase != AlarmSession::Queued || !alarm_live(esp_timer_get_time())) return false;
  json.assign(reinterpret_cast<const char *>(alarm.json.data()), alarm.json_size);
  mbedtls_platform_zeroize(alarm.json.data(), alarm.json_size);
  alarm.json_size = 0;
  ticket = alarm.ticket;
  alarm.phase = AlarmSession::Handling;
  return true;
}

void reply_alarm(uint32_t ticket, const std::string &json) {
  std::lock_guard lock(guard);
  const auto now = esp_timer_get_time();
  if (alarm.phase != AlarmSession::Handling || ticket != alarm.ticket || !alarm_live(now)) return;
  constexpr auto storage = R"({"status":"storage"})";
  std::string_view body = json;
  if (body.empty() || body.size() > ALARM_MAX_RESPONSE) body = storage;
  auto size = 2 + NONCE + body.size() + TAG;
  alarm.stream.reset(static_cast<uint8_t *>(heap_caps_malloc_prefer(size, 2,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT)));
  if (!alarm.stream && body != storage) {
    body = storage;
    size = 2 + NONCE + body.size() + TAG;
    alarm.stream.reset(static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_8BIT)));
  }
  AlarmNonce nonce;
  esp_fill_random(nonce.data(), nonce.size());
  if (alarm.stream && seal_alarm_response(alarm_key, alarm.challenge, alarm.nonce, nonce, body, alarm.stream.get())) {
    alarm.stream_size = size;
    alarm.phase = AlarmSession::Reply;
    disconnect_at = alarm_boost_until = now + IDLE_US;
  } else {
    alarm.stream.reset();
    alarm.phase = AlarmSession::Failed;
    disconnect_at = now;
    webclock_ble_wake();
  }
}
#endif

}  // namespace esphome::webclock::ble
#endif
