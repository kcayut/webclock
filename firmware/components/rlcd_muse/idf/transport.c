#include "muse_transport.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <host/ble_gap.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <nvs.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>
#include "mg_ble.h"
#include "mg_link_setup.h"
#include "mg_voice.h"
#include "muse_chat.h"
#include "muse_link.h"
#include "muse_restart.h"
#include "muse_review.h"
#include "muse_state.h"
#include "muse_subs_core.h"
#include "muse_text.h"
#include "network_proxy_tls.h"
#include "secure_random.h"
#include "vm_api.h"
#include "vm_connect.h"

enum { PAIR_MS = 120000, LINK_MTU = 247 };

typedef struct {
  uint64_t expires;
  uint8_t key[MG_TOKEN_PROOF_KEY_LEN];
  uint8_t flags;
  char access[MG_SESSION_TOKEN_MAX];
  char refresh[MG_SESSION_TOKEN_MAX];
} muse_credentials_t;

static mgls_t link_setup;
static mgls_config_t link_config;
static uint8_t public_mac[6];
static char device_name[32];
static char sdk_token[MGLS_SDK_TOKEN_MAX + 1];
static muse_speaker_t write_speaker;
static SemaphoreHandle_t store_mutex;
static uint8_t proof[MG_TOKEN_PROOF_KEY_LEN];
static atomic_bool page_on, paired, storage_fault, confirm_armed, reset_requested;
static _Atomic(const char *) ble_error;
static atomic_int ble_error_code;
static atomic_bool registering, confirm_requested, forget_requested, local_forget_requested, host_ready;
static atomic_uint pair_until, assistant_state;
static atomic_uchar volume_percent = 50;
static atomic_bool text_network, phone_updated;
static atomic_uint lookup_result;
static atomic_uint text_generation, chat_generation;
static bool text_started;
static char *text_snapshot;
static atomic_uint call_state, call_deadline;
static SemaphoreHandle_t caption_mutex;
static muse_subs_t *captions;
static bool started;
static struct ble_npl_callout poll_event;
static uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
static uint16_t link_tx;
static bool link_subscribed, advertising_pairing, provisioned;
static uint32_t disconnect_after_forget;
static atomic_uint radio_state;
muse_radio_t muse_radio(void) { return atomic_load(&radio_state); }

// The shared NimBLE event wakes the host on a page transition or a WebClock transaction.
extern bool webclock_ble_register(void);
extern bool webclock_ble_poll(bool available);
extern uint32_t webclock_ble_poll_delay(void);
extern void webclock_ble_synced(void (*poll)(struct ble_npl_event *));
extern void webclock_ble_wake(void);

static void log_heap(const char *stage) {
  ESP_LOGI("rlcd_muse", "%s: internal heap %u, largest DMA block %u", stage,
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
}

static void ble_failed(const char *stage, int code) {
  atomic_store(&ble_error_code, code);
  atomic_store(&ble_error, stage);
  ESP_LOGE("rlcd_muse", "%s (code %d, internal free %u, largest DMA %u)", stage, code,
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
}

bool muse_storage_failed(void) { return !atomic_load(&ble_error) && atomic_load(&storage_fault); }
int muse_ble_error_code(void) { return atomic_load(&ble_error_code); }

const char *muse_ble_failure(void) {
  const char *reason = atomic_load(&ble_error);
  return reason ? reason : "Pairing storage error";
}

static uint32_t now_ms(void) { return esp_timer_get_time() / 1000; }

unsigned muse_pair_seconds(void) {
  const uint32_t until = atomic_load(&pair_until);
  const int32_t remaining = (int32_t)(until - now_ms());
  return until && remaining > 0 ? ((unsigned) remaining + 999) / 1000 : 0;
}

static bool pairing_open(void) {
  const uint32_t until = atomic_load(&pair_until);
  return until && atomic_load(&page_on) && (int32_t)(until - now_ms()) > 0;
}

static void wipe(void *data, size_t size) {
  volatile uint8_t *byte = data;
  while (size--) *byte++ = 0;
}

static esp_err_t store_open(nvs_handle_t *handle, nvs_open_mode_t mode) {
  return nvs_open_from_partition("webclock", "muse", mode, handle);
}

static muse_credentials_t *allocate_credentials(void) {
  return heap_caps_calloc(1, sizeof(muse_credentials_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static esp_err_t read_credentials(muse_credentials_t *record) {
  nvs_handle_t handle;
  esp_err_t rc = store_open(&handle, NVS_READONLY);
  if (rc != ESP_OK) return rc;
  size_t len = sizeof(*record);
  rc = nvs_get_blob(handle, "owner", record, &len);
  nvs_close(handle);
  if (rc == ESP_OK && (len != sizeof(*record) ||
      record->flags != (MGLS_CRED_SETUP_COMPLETE | MGLS_CRED_WIFI_SKIPPED | MGLS_CRED_GADGET_NODE) ||
      !record->access[0] || record->access[sizeof(record->access) - 1] ||
      !record->refresh[0] || record->refresh[sizeof(record->refresh) - 1]))
    return ESP_ERR_INVALID_STATE;
  return rc;
}

// Compare the stored records with what boot loaded, independently of BLE and
// network status. An unused Muse has no namespace. Never copy secrets to OTA.
static bool settings_match(void) {
  nvs_handle_t handle;
  const esp_err_t opened = store_open(&handle, NVS_READONLY);
  const bool linked = atomic_load(&paired);
  if (opened == ESP_ERR_NVS_NOT_FOUND) return !linked && !sdk_token[0];
  if (opened != ESP_OK) return false;
  size_t token_size = 0, owner_size = 0;
  const esp_err_t token_rc = nvs_get_str(handle, "sdk_token", NULL, &token_size);
  const esp_err_t owner_rc = nvs_get_blob(handle, "owner", NULL, &owner_size);
  nvs_close(handle);
  if (sdk_token[0]) {
    if (token_rc != ESP_OK || token_size != strlen(sdk_token) + 1) return false;
  } else if (token_rc != ESP_ERR_NVS_NOT_FOUND || linked) return false;
  if (owner_rc == ESP_ERR_NVS_NOT_FOUND) return !linked;
  if (owner_rc != ESP_OK || owner_size != sizeof(muse_credentials_t) || !sdk_token[0]) return false;
  if (linked) return true;

  // BLE identity or controller setup can fail before start() restores the
  // saved owner. Validate it with the normal decoder without changing pairing.
  muse_credentials_t *record = allocate_credentials();
  if (!record) return false;
  const bool valid = read_credentials(record) == ESP_OK;
  wipe(record, sizeof(*record));
  free(record);
  return valid;
}

bool muse_settings_ready(void) {
  // Pair and forget commit NVS and then change 'paired' under this same lock.
  if (!store_mutex) return settings_match();
  xSemaphoreTake(store_mutex, portMAX_DELAY);
  const bool ok = settings_match();
  xSemaphoreGive(store_mutex);
  return ok;
}

static esp_err_t save_credentials(const muse_credentials_t *record) {
  nvs_handle_t handle;
  esp_err_t rc = store_open(&handle, NVS_READWRITE);
  if (rc != ESP_OK) return rc;
  rc = nvs_set_blob(handle, "owner", record, sizeof(*record));
  if (rc == ESP_OK) rc = nvs_commit(handle);
  nvs_close(handle);
  return rc;
}

static bool proof_key(uint8_t key[MG_TOKEN_PROOF_KEY_LEN]) {
  xSemaphoreTake(store_mutex, portMAX_DELAY);
  const bool ok = atomic_load(&paired) && !atomic_load(&storage_fault);
  if (ok) memcpy(key, proof, sizeof(proof));
  xSemaphoreGive(store_mutex);
  return ok;
}

static bool sdk_set_up(void) { return atomic_load(&paired) || atomic_load(&storage_fault); }
static bool setup_set_up(void *ctx) { return sdk_set_up(); }

static int commit(void *ctx, const mgls_credentials_t *credentials) {
  if (!pairing_open() || credentials->access_len >= MG_SESSION_TOKEN_MAX ||
      credentials->refresh_len >= MG_SESSION_TOKEN_MAX) return -1;
  muse_credentials_t *record = allocate_credentials();
  if (!record) return -1;
  memcpy(record->key, credentials->k, sizeof(record->key));
  memcpy(record->access, credentials->access_token, credentials->access_len);
  memcpy(record->refresh, credentials->refresh_token, credentials->refresh_len);
  record->flags = credentials->flags;
  xSemaphoreTake(store_mutex, portMAX_DELAY);
  const bool ok = pairing_open() && !sdk_set_up() && save_credentials(record) == ESP_OK;
  if (ok) {
    memcpy(proof, record->key, sizeof(proof));
    atomic_store(&paired, true);
    atomic_store(&lookup_result, MUSE_LOOKUP_OK);
    atomic_store(&storage_fault, false);
  }
  xSemaphoreGive(store_mutex);
  wipe(record, sizeof(*record));
  free(record);
  if (ok) mg_ble_setup_changed();
  return ok ? 0 : -1;
}

static int erase(void *ctx) {
  xSemaphoreTake(store_mutex, portMAX_DELAY);
  nvs_handle_t handle;
  esp_err_t rc = store_open(&handle, NVS_READWRITE);
  if (rc == ESP_OK) {
    rc = nvs_erase_key(handle, "owner");
    if (rc == ESP_OK) rc = nvs_commit(handle);
    nvs_close(handle);
  }
  const bool ok = rc == ESP_OK || rc == ESP_ERR_NVS_NOT_FOUND;
  if (ok) {
    wipe(proof, sizeof(proof));
    atomic_store(&paired, false);
  }
  atomic_store(&storage_fault, !ok);
  xSemaphoreGive(store_mutex);
  return ok ? 0 : -1;
}

static void proof_clear(void) {
  if (atomic_load(&paired) && !pairing_open()) {
    atomic_store(&forget_requested, true);
    webclock_ble_wake();
  }
}

static bool get_credentials(mg_session_creds_t *out) {
  muse_credentials_t *record = allocate_credentials();
  if (!record) return false;
  xSemaphoreTake(store_mutex, portMAX_DELAY);
  _Static_assert(sizeof(out->node_id) >= MGLS_ID_MAX + 1, "Node ID must fit the session");
  const bool ok = atomic_load(&paired) && !atomic_load(&storage_fault) && !pairing_open() &&
                  read_credentials(record) == ESP_OK &&
                  mgls_stored_node_id(&link_config, record->flags, out->node_id) > 0;
  xSemaphoreGive(store_mutex);
  if (ok) {
    memcpy(out->access_token, record->access, sizeof(record->access));
    memcpy(out->refresh_token, record->refresh, sizeof(record->refresh));
    memcpy(out->proof_k, record->key, sizeof(record->key));
    out->proof_k_set = true;
    out->access_expires_at = record->expires;
  }
  wipe(record, sizeof(*record));
  free(record);
  return ok;
}

static bool refresh_credentials(const char *access, const char *refresh, uint64_t expiry) {
  const size_t a = strlen(access), r = strlen(refresh);
  if (!a || a >= MG_SESSION_TOKEN_MAX || !r || r >= MG_SESSION_TOKEN_MAX) return false;
  muse_credentials_t *record = allocate_credentials();
  if (!record) return false;
  xSemaphoreTake(store_mutex, portMAX_DELAY);
  bool ok = atomic_load(&paired) && !atomic_load(&storage_fault) && !pairing_open() &&
            read_credentials(record) == ESP_OK;
  if (ok) {
    memset(record->access, 0, sizeof(record->access));
    memset(record->refresh, 0, sizeof(record->refresh));
    memcpy(record->access, access, a);
    memcpy(record->refresh, refresh, r);
    record->expires = expiry;
    ok = save_credentials(record) == ESP_OK;
    if (ok) atomic_store(&phone_updated, true);
  }
  xSemaphoreGive(store_mutex);
  wipe(record, sizeof(*record));
  free(record);
  return ok;
}

static void *borrow(void *ctx, size_t size) {
  return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void release(void *ctx, void *data) { free(data); }
static int random_bytes(void *ctx, uint8_t *out, size_t size) { return secure_random(out, size) ? 0 : -1; }
static const char *token(void *ctx, size_t *len) { *len = strlen(sdk_token); return sdk_token; }
static bool may_prompt(void *ctx, uint32_t since_ms) {
  return pairing_open() && since_ms >= MGLS_RESETUP_PROMPT_MS;
}

static void setup_disconnect(void *ctx) {
  if (connection != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
}

static int notify(void *ctx, const uint8_t *data, size_t size) {
  if (!link_subscribed || connection == BLE_HS_CONN_HANDLE_NONE) return -1;
  struct os_mbuf *packet = ble_hs_mbuf_from_flat(data, size);
  if (!packet) return MGLS_AGAIN;
  const int rc = ble_gatts_notify_custom(connection, link_tx, packet);
  return rc == 0 ? MGLS_OK : rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY ? MGLS_AGAIN : -1;
}

static void setup_event(void *ctx, enum mgls_event event) {
  atomic_store(&confirm_armed, event == MGLS_EV_CONFIRM_ARMED);
  if (event == MGLS_EV_CONFIRMED) atomic_store(&registering, true);
  if (event == MGLS_EV_PROVISIONED) provisioned = true;
  if (event == MGLS_EV_UNPAIRED) mg_ble_setup_changed();
  if (event == MGLS_EV_PROVISIONED || event == MGLS_EV_UNPAIRED ||
      event == MGLS_EV_SESSION_ENDED || event == MGLS_EV_STORAGE_FAILED ||
      event == MGLS_EV_CONFIRM_TIMEOUT)
    atomic_store(&registering, false);
  if (event == MGLS_EV_STORAGE_FAILED) atomic_store(&storage_fault, true);
}

static int setup_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg) {
  if (conn != connection || !atomic_load(&page_on)) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
  if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
    char status[32];
    const size_t length = mgls_read_status(&link_setup, status, sizeof(status));
    return os_mbuf_append(ctx->om, status, length) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
  }
  if (!pairing_open() || provisioned) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
  uint8_t packet[LINK_MTU - 3];
  uint16_t length = 0;
  if (ble_hs_mbuf_to_flat(ctx->om, packet, sizeof(packet), &length) != 0)
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  mgls_rx(&link_setup, packet, length);
  return 0;
}

static const ble_uuid128_t setup_uuid = BLE_UUID128_INIT(MGLS_SERVICE_UUID_LE);
static const ble_uuid128_t rx_uuid = BLE_UUID128_INIT(MGLS_RX_UUID_LE);
static const ble_uuid128_t tx_uuid = BLE_UUID128_INIT(MGLS_TX_UUID_LE);
static const struct ble_gatt_svc_def link_services[] = {
  {
    .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &setup_uuid.u,
    .characteristics = (const struct ble_gatt_chr_def[]) {
      {.uuid = &rx_uuid.u, .access_cb = setup_access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP},
      {.uuid = &tx_uuid.u, .access_cb = setup_access, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
       .val_handle = &link_tx},
      {0},
    },
  },
  {0},
};
static struct ble_gatt_svc_def gadget_services[4];

static int gap_event(struct ble_gap_event *event, void *arg) {
  const int rc = mg_ble_gap_event(event);
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      if (event->connect.status == 0) {
        connection = event->connect.conn_handle;
        atomic_store(&radio_state, MUSE_RADIO_LINK);
        mgls_connected(&link_setup, now_ms());
      }
      webclock_ble_wake();
      break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
      atomic_store(&radio_state, MUSE_RADIO_IDLE);
      webclock_ble_wake();
      break;
    case BLE_GAP_EVENT_DISCONNECT:
      connection = BLE_HS_CONN_HANDLE_NONE;
      atomic_store(&radio_state, MUSE_RADIO_IDLE);
      link_subscribed = false;
      atomic_store(&assistant_state, 0);
      mgls_disconnected(&link_setup);
      webclock_ble_wake();
      break;
    case BLE_GAP_EVENT_SUBSCRIBE:
      if (event->subscribe.attr_handle == link_tx) link_subscribed = event->subscribe.cur_notify;
      break;
    case BLE_GAP_EVENT_MTU:
      if (event->mtu.conn_handle == connection) mgls_mtu_changed(&link_setup, event->mtu.value);
      break;
    default: break;
  }
  return rc;
}

// Return whether an advertising operation needs a retry.
static bool advertise(void) {
  const bool pairing = pairing_open();
  const bool visible = atomic_load(&page_on) && (pairing || atomic_load(&paired));
  if (connection != BLE_HS_CONN_HANDLE_NONE) {
    if (!visible) setup_disconnect(NULL);
    return false;
  }
  if (!visible) atomic_store(&radio_state, MUSE_RADIO_IDLE);
  if (webclock_ble_poll(!visible)) return false;
  if (ble_gap_adv_active()) {
    if (visible && advertising_pairing == pairing) return false;
    const int rc = ble_gap_adv_stop();
    if (rc != 0 && rc != BLE_HS_EALREADY) return true;
    webclock_ble_wake();
    return false;
  }
  if (!visible) return false;
  uint8_t adv[31];
  size_t size = mgls_adv_build(adv, sizeof(adv), sdk_set_up());
  if (!pairing) memcpy(adv + 5, mg_ble_adv_uuid128(), 16);
  if (ble_gap_adv_set_data(adv, size) != 0) return true;
  const struct ble_hs_adv_fields response = {
    .name = (const uint8_t *)device_name, .name_len = strlen(device_name), .name_is_complete = 1,
  };
  if (ble_gap_adv_rsp_set_fields(&response) != 0) return true;
  const struct ble_gap_adv_params parameters = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN};
  if (ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL) != 0) return true;
  atomic_store(&radio_state, MUSE_RADIO_ADVERTISING);
  advertising_pairing = pairing;
  return false;
}

static void host_poll(struct ble_npl_event *event) {
  const bool app_forget = atomic_exchange(&forget_requested, false);
  const bool local_forget = atomic_exchange(&local_forget_requested, false);
  if (app_forget || local_forget) {
    // A local re-pair may have already opened a fresh pairing window.
    if (!local_forget) atomic_store(&pair_until, 0);
    const bool ok = local_forget || erase(NULL) == 0;
    if (app_forget) mg_ble_proof_clear_done(ok);
    if (ok) disconnect_after_forget = now_ms() + 300;
  }
  if (disconnect_after_forget) {
    if (!mg_ble_proof_clear_owed() || (int32_t)(now_ms() - disconnect_after_forget) >= 0) {
      disconnect_after_forget = 0;
      mg_ble_setup_changed();
      setup_disconnect(NULL);
    }
    ble_npl_callout_reset(&poll_event, ble_npl_time_ms_to_ticks32(25));
    return;
  }
  if (atomic_exchange(&reset_requested, false)) {
    provisioned = false;
    mgls_abort(&link_setup);
    setup_disconnect(NULL);
    atomic_store(&confirm_armed, false);
    atomic_store(&registering, false);
  }
  if (pairing_open()) {
    if (atomic_exchange(&confirm_requested, false)) mgls_press(&link_setup);
    mgls_poll(&link_setup, now_ms());
    if (provisioned && mgls_idle(&link_setup)) {
      provisioned = false;
      atomic_store(&pair_until, 0);
      mgls_abort(&link_setup);
    }
  } else if (mgls_session_active(&link_setup)) {
    mgls_abort(&link_setup);
    setup_disconnect(NULL);
    atomic_store(&confirm_armed, false);
    atomic_store(&registering, false);
  }
  const bool retry = advertise();
  if (retry) atomic_store(&radio_state, MUSE_RADIO_RETRY);
  // Keep Muse's active cadence. In standby, sleep until an action or WebClock's next deadline.
  uint32_t delay = webclock_ble_poll_delay();
  if (pairing_open() || connection != BLE_HS_CONN_HANDLE_NONE) delay = 25;
  else if (retry && (!delay || delay > 250)) delay = 250;
  if (delay) {
    const ble_npl_time_t ticks = ble_npl_time_ms_to_ticks32(delay);
    ble_npl_callout_reset(&poll_event, ticks ? ticks : 1);
  } else {
    ble_npl_callout_stop(&poll_event);
  }
}

static void synced(void) {
  const int rc = ble_hs_util_ensure_addr(0);
  if (rc) return ble_failed("BLE address failed", rc);
  // A later successful host sync supersedes an address failure.
  atomic_store(&ble_error_code, 0);
  atomic_store(&ble_error, NULL);
  if (!atomic_load(&host_ready)) {
    ble_npl_callout_init(&poll_event, nimble_port_get_dflt_eventq(), host_poll, NULL);
    atomic_store(&host_ready, true);
  }
  log_heap("BLE ready");
  webclock_ble_synced(host_poll);
}

static void host(void *arg) {
  nimble_port_run();
  nimble_port_freertos_deinit();
}

static void assistant(uint8_t state) { atomic_store(&assistant_state, state); }
static int speaker_volume(void) { return muse_volume(); }
static void set_speaker_volume(uint8_t level) { atomic_store(&volume_percent, level <= 100 ? level : 100); }

static bool call_open(unsigned state) {
  return state == MUSE_CALL_STARTING || state == MUSE_CALL_CONNECTING || state == MUSE_CALL_LIVE;
}

static void client_call(uint8_t state) {
  unsigned previous = atomic_load(&call_state);
  if (!call_open(previous)) return;
  muse_call_t next;
  switch (state) {
    case mg_live_call_state_connecting:
      if (previous == MUSE_CALL_LIVE) return;
      next = MUSE_CALL_CONNECTING;
      break;
    case mg_live_call_state_live:
      if (mg_ble_live_call_unproven()) return;
      next = MUSE_CALL_LIVE;
      break;
    case mg_live_call_state_failed:
      next = mg_ble_live_call_failure_reason() == mg_live_call_failure_setup_required
          ? MUSE_CALL_SETUP : MUSE_CALL_FAILED;
      break;
    case mg_live_call_state_idle:
    case mg_live_call_state_ended: next = MUSE_CALL_ENDED; break;
    default: return;
  }
  if (atomic_compare_exchange_strong(&call_state, &previous, next) && next == MUSE_CALL_CONNECTING)
    atomic_store(&call_deadline, now_ms() + 60000);
}

static const mg_subs_caps_t *caption_caps(void) {
  static const mg_subs_caps_t caps = {
    .flags = mg_subtitle_capability_wants_audio_too | mg_subtitle_capability_ms_timing |
             mg_subtitle_capability_word_reveal,
    .lines = MUSE_CAPTION_LINES, .chars_per_line = MUSE_CAPTION_WIDTH / MUSE_CAPTION_FONT,
    .max_words_bytes = LINK_MTU - 5,
  };
  return captions ? &caps : NULL;
}

static void subtitle(const mg_subs_event_t *event) {
  if (!captions || !event->proven || !call_open(atomic_load(&call_state))) return;
  const int64_t now = esp_timer_get_time() / 1000;
  xSemaphoreTake(caption_mutex, portMAX_DELAY);
  switch (event->sub) {
    case mg_subtitle_state:
      muse_subs_state(captions, event->active && event->timing == mg_subtitle_timing_ms, MUSE_SUBS_MS);
      break;
    case mg_subtitle_words: {
      muse_subs_in_word_t words[MG_SUBS_MAX_WORDS];
      for (unsigned i = 0; i < event->count; ++i) {
        const mg_subs_word_t *word = &event->words[i];
        words[i] = (muse_subs_in_word_t){word->show_at, word->utf8, word->len};
      }
      muse_subs_words(captions, event->reply_id, event->flags, event->char_offset, words, event->count, now);
      break;
    }
    case mg_subtitle_reply_end: muse_subs_reply_end(captions, event->reply_id, event->show_at, now); break;
    case mg_subtitle_clear: muse_subs_clear(captions, event->reply_id); break;
    case mg_subtitle_clock: muse_subs_clock(captions, event->reply_id, event->playout_ms, now); break;
  }
  xSemaphoreGive(caption_mutex);
}

static bool speaker_write(const int16_t *pcm, size_t frames) {
  return atomic_load(&page_on) && mg_ble_output_ok() && write_speaker(pcm, frames);
}

static const char *model(void) { return "WebClock RLCD"; }

bool muse_save_token(const char *value) {
  if (!muse_valid_token(value)) return false;
  nvs_handle_t handle;
  if (store_open(&handle, NVS_READWRITE) != ESP_OK) return false;
  esp_err_t rc = nvs_set_str(handle, "sdk_token", value);
  if (rc == ESP_OK) rc = nvs_commit(handle);
  nvs_close(handle);
  return rc == ESP_OK;
}

static void start(void);

void muse_init(muse_speaker_t speaker) {
  nvs_handle_t handle;
  if (store_open(&handle, NVS_READONLY) == ESP_OK) {
    size_t size = sizeof(sdk_token);
    if (nvs_get_str(handle, "sdk_token", sdk_token, &size) != ESP_OK || !muse_valid_token(sdk_token))
      wipe(sdk_token, sizeof(sdk_token));
    nvs_close(handle);
  }
  write_speaker = speaker;
  const esp_err_t rc = esp_read_mac(public_mac, ESP_MAC_BT);
  if (rc != ESP_OK || mgls_format_name(device_name, sizeof(device_name), "RLCD", public_mac) == 0) {
    ble_failed("BLE identity failed", rc);
    return;
  }
  // Reserve the shared controller before Wi-Fi and TLS fragment the internal DMA heap.
  // Muse advertising still requires the Muse page and pairing or a saved owner.
  if (sdk_token[0] && !started) start();
}

static void start(void) {
  started = true;
  log_heap("Starting BLE");
  store_mutex = xSemaphoreCreateMutex();
  caption_mutex = xSemaphoreCreateMutex();
  if (caption_mutex) {
    captions = heap_caps_malloc(sizeof(*captions), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (captions) muse_subs_init(captions);
  }
  muse_credentials_t *record = allocate_credentials();
  if (!store_mutex || !record) {
    free(record);
    ble_failed("BLE memory low", ESP_ERR_NO_MEM);
    return;
  }
  esp_err_t rc = read_credentials(record);
  if (rc == ESP_OK) {
    memcpy(proof, record->key, sizeof(proof));
    atomic_store(&paired, true);
  } else if (rc != ESP_ERR_NVS_NOT_FOUND) {
    atomic_store(&storage_fault, true);
  }
  wipe(record, sizeof(*record));
  free(record);
  vm_api_set_sdk_token(sdk_token);

  // Wi-Fi needs the paired node identity even if the BLE controller cannot start.
  link_config = (mgls_config_t){
    .bd_addr = public_mac, .firmware_version = esp_app_get_description()->version, .mgcommands = 1,
    .borrow = borrow, .release = release, .notify = notify, .disconnect = setup_disconnect,
    .random = random_bytes, .commit = commit, .erase = erase, .sdk_token = token,
    .event = setup_event, .set_up = setup_set_up, .may_prompt = may_prompt,
  };
  rc = nimble_port_init();
  if (rc != ESP_OK) return ble_failed("BLE init failed", rc);
  const mg_ble_platform_t platform = {
    .model = model, .proof_key = proof_key, .set_up = sdk_set_up, .proof_clear = proof_clear,
    .speaker_write = speaker_write, .assistant_state = assistant,
    .speaker_volume = speaker_volume, .set_speaker_volume = set_speaker_volume,
    .live_call = client_call, .subtitle_caps = caption_caps, .subtitle = subtitle,
    .session_credentials = get_credentials, .session_store_tokens = refresh_credentials,
  };
  ble_svc_gap_init();
  ble_svc_gatt_init();
  ble_svc_gap_device_name_set(device_name);
  ble_att_set_preferred_mtu(LINK_MTU);
  mg_ble_init(&platform);
  const struct ble_gatt_svc_def *services = mg_ble_services();
  // Expose the gadget, battery and device information services. Omit the SDK's diagnostic UART.
  size_t count = 0;
  for (; services && services->type; ++services) {
    const ble_uuid_t *uuid = services->uuid;
    if (uuid->type == BLE_UUID_TYPE_128) {
      if (memcmp(BLE_UUID128(uuid)->value, mg_ble_adv_uuid128(), 16) != 0) continue;
    } else if (uuid->type != BLE_UUID_TYPE_16 ||
        (BLE_UUID16(uuid)->value != MG_BAS_SERVICE_UUID16 && BLE_UUID16(uuid)->value != MG_DIS_SERVICE_UUID16)) {
      continue;
    }
    if (count == 3) break;
    gadget_services[count++] = *services;
  }
  if (count != 3) return ble_failed("BLE service missing", (int) count);
  int result = mgls_init(&link_setup, &link_config);
  if (result != MGLS_OK) return ble_failed("BLE pairing init failed", result);
  result = ble_gatts_count_cfg(gadget_services);
  if (!result) result = ble_gatts_add_svcs(gadget_services);
  if (result) return ble_failed("BLE gadget GATT failed", result);
  result = ble_gatts_count_cfg(link_services);
  if (!result) result = ble_gatts_add_svcs(link_services);
  if (result) return ble_failed("BLE pairing GATT failed", result);
  if (!webclock_ble_register()) ESP_LOGW("muse", "WebClock BLE setup unavailable");
  mg_ble_configure_host();
  ble_hs_cfg.sync_cb = synced;
  nimble_port_freertos_init(host);
}

bool webclock_ble_use_muse(void) {
  // Without a token, leave Muse dormant until its normal post-setup reboot.
  if (!sdk_token[0]) return false;
  if (!started && !atomic_load(&ble_error)) start();
  return true;
}

void muse_page(bool active) {
  if (atomic_exchange(&page_on, active) == active) return;
  if (active && !started && !atomic_load(&ble_error) && sdk_token[0]) start();
  if (!active) {
    muse_call_end();
    atomic_store(&pair_until, 0);
    atomic_store(&confirm_requested, false);
    atomic_store(&reset_requested, true);
  }
  webclock_ble_wake();
}

void muse_pair(void) {
  if (started && !sdk_set_up() && atomic_load(&page_on) && !atomic_load(&ble_error)) {
    atomic_store(&confirm_requested, false);
    atomic_store(&pair_until, now_ms() + PAIR_MS);
    atomic_store(&reset_requested, true);
    webclock_ble_wake();
  }
}

void muse_confirm(void) {
  if (pairing_open() && atomic_load(&confirm_armed)) {
    atomic_store(&confirm_requested, true);
    webclock_ble_wake();
  }
}
bool muse_forget(void) {
  // A confirmed local removal must also work with a missing phone or a failed BLE host.
  // Commit first, then let the NimBLE task tear down its own session.
  if (!atomic_load(&page_on) || !store_mutex || !muse_paired() || erase(NULL) != 0) return false;
  atomic_store(&pair_until, 0);
  atomic_store(&lookup_result, MUSE_LOOKUP_OK);
  if (atomic_load(&host_ready)) {
    atomic_store(&local_forget_requested, true);
    webclock_ble_wake();
  }
  return true;
}

bool muse_ble_ready(void) { return atomic_load(&host_ready); }
bool muse_paired(void) { return atomic_load(&paired); }
const char *muse_name(void) { return device_name; }
muse_assistant_t muse_assistant(void) { return atomic_load(&assistant_state); }
bool muse_voice_connected(void) { return atomic_load(&host_ready) && mg_ble_output_ok(); }
bool muse_reply_stream_open(void) { return mg_voice_playing(); }
int muse_reply_stats(char *out, size_t size) {
  mg_ble_call_stats_t call;
  mg_ble_call_stats(&call);
  int n = snprintf(out, size, "stream=%lu underruns=%lu ", (unsigned long) call.stream,
                   (unsigned long) call.underruns);
  if (n >= 0 && (size_t) n < size) mg_ble_reply_stats(false, out + n, size - n);
  return n;
}
uint8_t muse_volume(void) { return atomic_load(&volume_percent); }

muse_call_t muse_call_state(void) { return atomic_load(&call_state); }

void muse_call_start(void) {
  if (call_open(muse_call_state())) return;
  if (!muse_paired() || !muse_voice_connected()) {
    atomic_store(&call_state, MUSE_CALL_NO_PHONE);
    return;
  }
  if (!mg_ble_live_call_client()) {
    atomic_store(&call_state, MUSE_CALL_NO_CLIENT);
    return;
  }
  if (captions) {
    xSemaphoreTake(caption_mutex, portMAX_DELAY);
    muse_subs_init(captions);
    xSemaphoreGive(caption_mutex);
  }
  atomic_store(&assistant_state, MUSE_ASSISTANT_IDLE);
  atomic_store(&call_deadline, now_ms() + 60000);
  atomic_store(&call_state, MUSE_CALL_STARTING);
  mg_ble_live_call(true);
}

void muse_call_end(void) {
  if (call_open(atomic_exchange(&call_state, MUSE_CALL_IDLE))) mg_ble_live_call(false);
}

bool muse_call_poll(void) {
  unsigned state = atomic_load(&call_state);
  if ((state == MUSE_CALL_STARTING || state == MUSE_CALL_CONNECTING) &&
      (int32_t)(now_ms() - atomic_load(&call_deadline)) >= 0 &&
      atomic_compare_exchange_strong(&call_state, &state, MUSE_CALL_TIMEOUT)) {
    mg_ble_live_call(false);
    return false;
  }
  return call_open(muse_call_state());
}

bool muse_captions(muse_caption_width_t width, uint32_t *version,
                   char lines[MUSE_CAPTION_LINES][MUSE_CAPTION_BYTES]) {
  _Static_assert(MUSE_CAPTION_BYTES == MUSE_SUBS_LINE_MAX, "subtitle line buffer");
  if (!captions || muse_call_state() != MUSE_CALL_LIVE) {
    *version = UINT32_MAX;
    if (!lines[0][0] && !lines[1][0]) return false;
    lines[0][0] = lines[1][0] = '\0';
    return true;
  }
  if (xSemaphoreTake(caption_mutex, 0) != pdTRUE) return false;
  muse_subs_update(captions, esp_timer_get_time() / 1000);
  const bool changed = captions->gen != *version;
  if (changed) {
    *version = captions->gen;
    int first = 0;
    const int count = muse_subs_layout_from(captions, width, NULL, MUSE_CAPTION_WIDTH,
                                            lines, MUSE_CAPTION_LINES, &first);
    muse_subs_keep_from(captions, first);
    for (int i = count; i < MUSE_CAPTION_LINES; ++i) lines[i][0] = '\0';
  }
  xSemaphoreGive(caption_mutex);
  return changed;
}

muse_status_t muse_status(void) {
  if (!sdk_token[0]) return MUSE_NO_TOKEN;
  if (atomic_load(&ble_error)) return MUSE_ERROR;
  if (!atomic_load(&page_on)) return MUSE_OFF;
  if (!atomic_load(&host_ready)) return MUSE_CONNECTING;
  if (atomic_load(&confirm_armed) && pairing_open()) return MUSE_CONFIRM;
  if (atomic_load(&registering) && pairing_open()) return MUSE_REGISTERING;
  if (pairing_open()) return MUSE_PAIRING;
  if (atomic_load(&storage_fault)) return MUSE_ERROR;
  if (!muse_paired()) return MUSE_UNPAIRED;
  if (!mg_ble_connected()) return MUSE_DISCONNECTED;
  return !mg_ble_stalled() && mg_ble_ptt_ready() && muse_voice_connected() ? MUSE_READY : MUSE_CONNECTING;
}

bool muse_talk_begin(void) {
  if (muse_status() != MUSE_READY) return false;
  mg_ble_press(MG_PRESS_SRC_KEY);
  atomic_store(&assistant_state, MUSE_ASSISTANT_IDLE);
  mg_voice_claim_turn(true);
  if (!mg_voice_gesture(true) || !mg_voice_begin(MG_ROUTE_BLE, false)) {
    mg_voice_gesture(false);
    mg_voice_claim_turn(false);
    return false;
  }
  mg_ble_link_turn();
  return true;
}

bool muse_talk_pcm(const int16_t *pcm, size_t frames) {
  return muse_status() == MUSE_READY && mg_voice_audio(pcm, frames);
}

void muse_talk_end(bool send) {
  mg_voice_gesture(false);
  mg_voice_end(send);
  mg_voice_claim_turn(false);
}

// Muse's Wi-Fi chat reuses the account registered by Link Setup. TLS and
// Noise are handled by the pinned SDK, with the SDK's release server names.
bool muse_link_hatch_linked(void) { return muse_paired() && !atomic_load(&storage_fault); }
bool muse_wifi_connected(void) { return atomic_load(&text_network) && muse_link_hatch_linked(); }
size_t muse_settings_hatch_token_len(void) { return 0; }
void muse_settings_hatch_token(char out[MUSE_TOKEN_MAX + 1]) { out[0] = '\0'; }
void muse_settings_hatch_host(char out[MUSE_HOST_MAX + 1]) { out[0] = '\0'; }
void muse_settings_hatch_vm(char out[MUSE_VM_MAX + 1]) { out[0] = '\0'; }
bool muse_settings_speaker_on(void) { return false; }
void muse_state_page(const char *text, int *columns, int *lines) { *columns = 21; *lines = 2; }
void muse_state_set_presence(muse_presence_t state, const char *text) {}
void muse_state_set_caption(const char *format, ...) {}
void muse_state_poke(void) {}

void network_proxy_get_active(network_proxy_config_t *out) { *out = (network_proxy_config_t){0}; }
void network_proxy_wipe(void *data, unsigned size) { wipe(data, size); }
esp_transport_handle_t network_proxy_http_transport(bool use_tls) { return NULL; }
static bool chat_link_active(void) {
  return muse_wifi_connected() && atomic_load(&chat_generation) == atomic_load(&text_generation);
}

int network_proxy_tls_connect(const char *host, int length, int port,
                              const esp_tls_cfg_t *config, esp_tls_t *tls) {
  if (!chat_link_active()) return -1;
  return esp_tls_conn_new_sync(host, length, port, config, tls);
}

ssize_t muse_chat_tls_write(esp_tls_t *tls, const void *data, size_t size) {
  return chat_link_active() ? esp_tls_conn_write(tls, data, size) : -1;
}

void muse_chat_json_hooks(cJSON_Hooks *hooks) {}

static char chat_node[MGLS_ID_MAX + 1];
const char *muse_chat_node_id(void) { return chat_node; }

typedef struct {
  SemaphoreHandle_t done;
  const char *wanted;
  char *id, *name;
  size_t id_cap, name_cap;
  char *token;
  unsigned generation;
  muse_lookup_t result;
} text_lookup_t;

muse_lookup_t muse_text_lookup(void) { return atomic_load(&lookup_result); }

static bool text_request_active(const text_lookup_t *request) {
  return muse_wifi_connected() && request->generation == atomic_load(&text_generation);
}

// The SDK's chat task runs on a PSRAM stack. NVS access uses an internal stack.
static void text_lookup(void *arg) {
  text_lookup_t *request = arg;
  mg_session_creds_t *snapshot = heap_caps_calloc(1, sizeof(*snapshot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  request->result = snapshot ? MUSE_LOOKUP_CREDENTIALS : MUSE_LOOKUP_MEMORY;
  if (snapshot && text_request_active(request) && get_credentials(snapshot) && text_request_active(request)) {
    vm_info_t vms[VM_API_MAX_VMS];
    int count = vm_api_fetch_vms(snapshot->access_token, vms, VM_API_MAX_VMS);
    if (count == VM_API_ERR_AUTH && text_request_active(request)) {
      vm_device_tokens_t tokens = {0};
      const int rc = vm_api_refresh_device_token(NULL, snapshot->refresh_token, snapshot->node_id, &tokens, NULL);
      // Only a 401 from the refresh endpoint means revocation. Never erase pairing on HTTP errors.
      request->result = rc == VM_API_ERR_REVOKED ? MUSE_LOOKUP_REVOKED :
                        rc == VM_API_ERR_AUTH ? MUSE_LOOKUP_DENIED : MUSE_LOOKUP_REFRESH;
      if (rc == 0) {
        muse_credentials_t *record = allocate_credentials();
        bool saved = false;
        if (record && strlen(tokens.access_token) < sizeof(record->access) &&
            strlen(tokens.refresh_token) < sizeof(record->refresh)) {
          xSemaphoreTake(store_mutex, portMAX_DELAY);
          if (muse_link_hatch_linked() && read_credentials(record) == ESP_OK &&
              !memcmp(record->key, snapshot->proof_k, sizeof(record->key)) &&
              strcmp(record->refresh, snapshot->refresh_token) == 0) {
            strlcpy(record->access, tokens.access_token, sizeof(record->access));
            strlcpy(record->refresh, tokens.refresh_token, sizeof(record->refresh));
            record->expires = tokens.server_date_s > 0 && tokens.expires_in_s > 0
                ? (uint64_t)tokens.server_date_s + (uint64_t)tokens.expires_in_s : 0;
            saved = save_credentials(record) == ESP_OK;
          }
          xSemaphoreGive(store_mutex);
        }
        if (record) wipe(record, sizeof(*record));
        free(record);
        request->result = MUSE_LOOKUP_SAVE;
        if (saved && text_request_active(request)) {
          count = vm_api_fetch_vms(tokens.access_token, vms, VM_API_MAX_VMS);
          request->result = MUSE_LOOKUP_AUTH;
        }
      }
      if (tokens.access_token) wipe(tokens.access_token, strlen(tokens.access_token));
      if (tokens.refresh_token) wipe(tokens.refresh_token, strlen(tokens.refresh_token));
      vm_device_tokens_free(&tokens);
    }
    if (count == VM_API_ERR_FAILED) request->result = MUSE_LOOKUP_API;
    if (count == 0) request->result = MUSE_LOOKUP_EMPTY;
    if (count > 0) {
      request->result = MUSE_LOOKUP_TARGET;
      const vm_info_t *target = vm_find_default(vms, count);
      if (request->wanted[0]) {
        target = NULL;
        for (int i = 0; i < count; ++i) {
          if (vm_entry_has_id(&vms[i], request->wanted)) {
            target = &vms[i];
            break;
          }
        }
      }
      const char *token = NULL;
      if (text_request_active(request) && vm_connect_params(target, request->id, request->id_cap, &token)) {
        strlcpy(request->name, target->vm_name ? target->vm_name : "", request->name_cap);
        strlcpy(chat_node, snapshot->node_id, sizeof(chat_node));
        request->token = strdup(token);
        request->result = request->token ? MUSE_LOOKUP_OK : MUSE_LOOKUP_MEMORY;
      }
      vm_list_free(vms, count);
    }
  }
  if (snapshot) wipe(snapshot, sizeof(*snapshot));
  free(snapshot);
  xSemaphoreGive(request->done);
  vTaskDelete(NULL);
}

bool muse_link_hatch_vm(const char *wanted, char *id, size_t id_cap, char *name, size_t name_cap,
                       char **token, char *host, size_t host_cap, muse_device_auth_t *auth) {
  static const char muse_host[] = "hatch.metaaivm.com";
  *token = NULL;
  if (!muse_wifi_connected() || host_cap < sizeof(muse_host)) return false;
  // The SDK retries in the background. Don't keep presenting a revoked refresh token.
  const bool updated = atomic_exchange(&phone_updated, false);
  if (muse_text_lookup() == MUSE_LOOKUP_REVOKED && !updated) return false;
  text_lookup_t request = {
    .result = MUSE_LOOKUP_MEMORY, .done = xSemaphoreCreateBinary(), .wanted = wanted, .id = id, .name = name,
    .id_cap = id_cap, .name_cap = name_cap, .generation = atomic_load(&text_generation),
  };
  if (request.done) {
    if (xTaskCreate(text_lookup, "muse_vm", 8192, &request, 4, NULL) == pdPASS)
      xSemaphoreTake(request.done, portMAX_DELAY);
    vSemaphoreDelete(request.done);
  }
  if (text_request_active(&request)) atomic_store(&lookup_result, request.result);
  if (!request.token) return false;
  if (!text_request_active(&request)) {
    wipe(request.token, strlen(request.token));
    free(request.token);
    return false;
  }
  atomic_store(&chat_generation, request.generation);
  strlcpy(host, muse_host, host_cap);
  *auth = (muse_device_auth_t){.mode = MUSE_DEVICE_AUTH_KEYLESS};
  *token = request.token;
  return true;
}

void muse_text_network(bool available) {
  if (atomic_load(&text_network) == available) return;
  if (!available) {
    atomic_store(&text_network, false);
    atomic_fetch_add(&text_generation, 1);
    muse_review_forget();
    if (text_snapshot) wipe(text_snapshot, MUSE_REVIEW_CAP);
  } else {
    atomic_store(&lookup_result, MUSE_LOOKUP_OK);
    atomic_store(&phone_updated, false);
    atomic_store(&text_network, true);
  }
  if (available && !text_started) {
    muse_review_init();
    muse_hatch_start();
    text_started = true;
  }
  if (available) muse_hatch_test();
  else if (text_started)
    muse_hatch_config_changed();
}

void muse_text_heartbeat(bool user_retry) {
  if (!muse_wifi_connected()) return;
  muse_hatch_status_t status;
  muse_hatch_status(&status);
  // The SDK pings active sockets and backs off failures, but parks a deliberately idle-closed session.
  if (status.state == MUSE_HATCH_UNTESTED ||
      (status.state == MUSE_HATCH_UNREACHABLE && (atomic_load(&phone_updated) || user_retry))) {
    atomic_store(&phone_updated, false);
    atomic_store(&lookup_result, MUSE_LOOKUP_OK);
    muse_hatch_test();
  }
}

muse_lookup_t muse_text_failure(void) {
  muse_hatch_status_t status;
  muse_hatch_status(&status);
  return muse_classify_failure(muse_text_lookup(), status.detail);
}

muse_text_status_t muse_text_status(void) {
  if (!muse_wifi_connected()) return MUSE_TEXT_OFF;
  muse_hatch_status_t status;
  muse_hatch_status(&status);
  switch (status.state) {
    case MUSE_HATCH_REACHABLE: return MUSE_TEXT_READY;
    case MUSE_HATCH_UNREACHABLE: return MUSE_TEXT_UNAVAILABLE;
    default: return MUSE_TEXT_CONNECTING;
  }
}

bool muse_text_begin(void) {
  if (muse_text_status() != MUSE_TEXT_READY || !muse_hatch_ready()) return false;
  muse_review_forget();
  muse_hatch_turn_begin();
  return true;
}

bool muse_text_pcm(const int16_t *pcm, size_t frames) {
  return muse_wifi_connected() && muse_hatch_turn_audio_wait(pcm, frames, 0) == frames;
}

void muse_text_end(bool send) {
  if (send && muse_wifi_connected()) muse_hatch_turn_end();
  else muse_hatch_turn_cancel();
}

muse_text_event_t muse_text_next(char *text, size_t size) {
  if (!text_started) return MUSE_TEXT_NONE;
  muse_hatch_ev_t event;
  do {
    event = muse_hatch_turn_event(text, size);
    switch (event) {
      case MUSE_HATCH_EV_REPLY: return MUSE_TEXT_REPLY;
      case MUSE_HATCH_EV_DONE: return text[0] ? MUSE_TEXT_ERROR : MUSE_TEXT_DONE;
      case MUSE_HATCH_EV_ERROR: return MUSE_TEXT_ERROR;
      default: break;
    }
  } while (event != MUSE_HATCH_EV_NONE);
  return MUSE_TEXT_NONE;
}

void muse_text_drain(void) {
  // The SDK uses silent audio as a clock for its own captions.
  int16_t silent[256];
  for (unsigned i = 0; i < 64; ++i) {
    if (muse_hatch_turn_read(silent, 256, 0) < 256) break;
  }
}

const char *muse_text_reply(uint32_t *revision, bool *shortened) {
  muse_review_snapshot_t snapshot;
  muse_review_snapshot(NULL, 0, &snapshot);
  if (!snapshot.available || snapshot.revision == *revision) return NULL;
  if (!text_snapshot)
    text_snapshot = heap_caps_malloc(MUSE_REVIEW_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!text_snapshot) return NULL;
  muse_review_snapshot(text_snapshot, MUSE_REVIEW_CAP, &snapshot);
  if (!snapshot.available) return NULL;
  *revision = snapshot.revision;
  *shortened = snapshot.shortened;
  muse_text_strip_markdown(text_snapshot, 0);
  return text_snapshot;
}

// WebClock owns device restarts. Recover a stalled Muse link without restarting the clock.
void muse_restart_set_pre(void (*fn)(void)) {}
bool muse_restart_boot_intentional(muse_restart_why_t *why, uint32_t *core) { return false; }
void muse_restart_soon(muse_restart_why_t why) {
  if (why == MUSE_RESTART_LINK_STALL) {
    atomic_store(&reset_requested, true);
    webclock_ble_wake();
  }
}
void muse_boot_mark(const char *stage) {}
