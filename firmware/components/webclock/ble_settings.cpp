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
extern "C" bool webclock_ble_use_muse();
#endif

namespace esphome::webclock::ble {
namespace {
const ble_uuid128_t SERVICE = BLE_UUID128_INIT(0x01,0xee,0xaa,0x62,0x75,0xc4,0x95,0x96,0xf8,0x4c,0x52,0x29,0x29,0xe3,0x21,0xe6);
const ble_uuid128_t PACKET = BLE_UUID128_INIT(0x02,0xee,0xaa,0x62,0x75,0xc4,0x95,0x96,0xf8,0x4c,0x52,0x29,0x29,0xe3,0x21,0xe6);

// Only the host touches the GAP state. WebClock and Muse never share a connection handle.
bool advertising = false;
uint16_t peer = BLE_HS_CONN_HANDLE_NONE;
int64_t disconnect_at = 0;
std::atomic<bool> registered{false};
std::mutex guard;
std::string name;
QrKey key{};
Frame frame;
uint8_t ack[32]{};
std::array<uint8_t, MAX_PLAIN> plain{};
size_t pending = 0;
bool sealed = false, read = false;
int64_t expires = 0;
unsigned generation = 0, advertised_generation = 0;

bool live() { return expires > esp_timer_get_time() && generation == advertised_generation; }

int access(uint16_t conn, uint16_t, ble_gatt_access_ctxt *ctx, void *) {
  std::lock_guard lock(guard);
  if (peer == BLE_HS_CONN_HANDLE_NONE || conn != peer || !live()) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
  if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
    if (!sealed) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
    // A 128-bit receipt fits even the default ATT MTU. It means received, not applied.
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
  disconnect_at = esp_timer_get_time() + 15000000;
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
  disconnect_at = esp_timer_get_time() + 5000000;
  return 0;
}

const ble_gatt_chr_def characteristics[] = {
    {.uuid = &PACKET.u, .access_cb = access, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE}, {}};
const ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &SERVICE.u, .characteristics = characteristics}, {}};

int gap(ble_gap_event *event, void *) {
  std::lock_guard lock(guard);
  if (event->type == BLE_GAP_EVENT_CONNECT) {
    advertising = false;
    if (event->connect.status == 0) {
      peer = event->connect.conn_handle;
      disconnect_at = esp_timer_get_time() + 15000000;
    }
  } else if (event->type == BLE_GAP_EVENT_DISCONNECT) {
    peer = BLE_HS_CONN_HANDLE_NONE;
    frame.size = 0;
  } else if (event->type == BLE_GAP_EVENT_ADV_COMPLETE) {
    advertising = false;
  }
  return 0;
}
}  // namespace

extern "C" bool webclock_ble_register() {
  registered = ble_gatts_count_cfg(services) == 0 && ble_gatts_add_svcs(services) == 0;
  return registered;
}

extern "C" bool webclock_ble_poll(bool available) {
  std::unique_lock lock(guard);
  const auto now = esp_timer_get_time();
  const bool wanted = available && now < expires;
  if (peer != BLE_HS_CONN_HANDLE_NONE) {
    const bool stop = !wanted || !live() || now >= disconnect_at;
    lock.unlock();
    if (stop) ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);
    return true;
  }
  if (!wanted || sealed || (advertising && !live())) {
    const bool stop = advertising;
    lock.unlock();
    if (stop && (!ble_gap_adv_active() || ble_gap_adv_stop() == 0)) advertising = false;
    return advertising;
  }
  if (advertising && ble_gap_adv_active()) return true;
  advertised_generation = generation;
  uint8_t adv[31] = {2, BLE_HS_ADV_TYPE_FLAGS, 6, 17, BLE_HS_ADV_TYPE_COMP_UUIDS128};
  memcpy(adv + 5, SERVICE.value, 16);
  adv[21] = 9;
  adv[22] = BLE_HS_ADV_TYPE_COMP_NAME;
  memcpy(adv + 23, name.data(), 8);
  lock.unlock();
  if (ble_gap_adv_active() && ble_gap_adv_stop() != 0) return true;
  const ble_gap_adv_params params{.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN};
  if (ble_gap_adv_set_data(adv, sizeof(adv)) || ble_gap_adv_rsp_set_data(nullptr, 0)) return true;
  advertising = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, nullptr, BLE_HS_FOREVER, &params, gap, nullptr) == 0;
  return true;
}

namespace {
ble_npl_callout timer;
std::atomic<bool> ready{false};

void poll(ble_npl_event *) {
  if (webclock_ble_poll(true)) ble_npl_callout_reset(&timer, ble_npl_time_ms_to_ticks32(250));
}

void synced() {
  if (ble_hs_util_ensure_addr(0)) return;
  ble_npl_callout_init(&timer, nimble_port_get_dflt_eventq(), poll, nullptr);
  ready = true;
  ble_npl_callout_reset(&timer, 0);
}

bool start_host() {
#ifdef USE_WEBCLOCK_MUSE
  if (webclock_ble_use_muse()) return registered;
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
  return true;
}
}  // namespace

bool open(std::string &qr) {
  static bool started = false;
  if (!started) started = start_host();
  if (!started) return false;
  std::lock_guard lock(guard);
  constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  std::array<uint8_t, 38> random;
  esp_fill_random(random.data(), random.size());
  name = "WC";
  for (int i = 0; i < 6; ++i) name += alphabet[random[i] & 31];
  qr = "WEBCLOCK-BLE:1:" + name + ":";
  for (size_t i = 6; i < random.size(); ++i) qr += alphabet[random[i] & 31];
  if (!qr_key(qr, key)) return false;
  ++generation;
  frame.size = pending = 0;
  sealed = read = false;
  expires = esp_timer_get_time() + 300000000;
  if (ready) ble_npl_callout_reset(&timer, 0);
  return true;
}

void close() {
  std::lock_guard lock(guard);
  expires = pending = 0;
  mbedtls_platform_zeroize(key.data(), key.size());
  mbedtls_platform_zeroize(plain.data(), plain.size());
  mbedtls_platform_zeroize(ack, sizeof(ack));
}

bool take(std::string &body) {
  std::lock_guard lock(guard);
  // A receipt read before expiry still entitles the user to review on the next display tick.
  if (!pending || (!read && (!live() || peer != BLE_HS_CONN_HANDLE_NONE))) return false;
  body.assign(reinterpret_cast<const char *>(plain.data()), pending);
  mbedtls_platform_zeroize(plain.data(), pending);
  pending = 0;
  return true;
}

}  // namespace esphome::webclock::ble
#endif
