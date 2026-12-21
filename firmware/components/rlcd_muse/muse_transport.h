#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  MUSE_NO_TOKEN, MUSE_OFF, MUSE_UNPAIRED, MUSE_PAIRING, MUSE_CONFIRM,
  MUSE_REGISTERING, MUSE_DISCONNECTED, MUSE_CONNECTING, MUSE_READY, MUSE_ERROR,
} muse_status_t;

typedef enum {
  MUSE_ASSISTANT_IDLE = 0, MUSE_ASSISTANT_THINKING = 2, MUSE_ASSISTANT_RESPONDING = 3,
  MUSE_ASSISTANT_DONE = 4, MUSE_ASSISTANT_ERROR = 5,
} muse_assistant_t;

typedef bool (*muse_speaker_t)(const int16_t *pcm, size_t frames);
typedef enum {
  MUSE_CALL_IDLE, MUSE_CALL_STARTING, MUSE_CALL_CONNECTING, MUSE_CALL_LIVE,
  MUSE_CALL_ENDED, MUSE_CALL_FAILED, MUSE_CALL_SETUP,
  MUSE_CALL_NO_PHONE, MUSE_CALL_NO_CLIENT, MUSE_CALL_TIMEOUT,
} muse_call_t;
enum { MUSE_CAPTION_LINES = 2, MUSE_CAPTION_BYTES = 160, MUSE_CAPTION_WIDTH = 287, MUSE_CAPTION_FONT = 22 };
typedef int (*muse_caption_width_t)(void *ctx, const char *text, int len);

static inline bool muse_valid_token(const char *value) {
  const size_t size = strlen(value);
  if (size != 48 || strncmp(value, "mgst_", 5) != 0) return false;
  for (size_t i = 5; i < size; ++i) {
    const char c = value[i];
    if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
        !(c >= '0' && c <= '9') && c != '-' && c != '_') return false;
  }
  return strchr("AEIMQUYcgkosw048", value[47]) != NULL;
}

void muse_init(muse_speaker_t speaker);
bool muse_save_token(const char *value);
void muse_page(bool active);
void muse_pair(void);
unsigned muse_pair_seconds(void);
typedef enum { MUSE_RADIO_IDLE, MUSE_RADIO_ADVERTISING, MUSE_RADIO_LINK, MUSE_RADIO_RETRY } muse_radio_t;
muse_radio_t muse_radio(void);
void muse_confirm(void);
bool muse_forget(void);
bool muse_ble_ready(void);
muse_status_t muse_status(void);
const char *muse_ble_failure(void);
bool muse_storage_failed(void);
bool muse_settings_ready(void);
int muse_ble_error_code(void);
bool muse_paired(void);
const char *muse_name(void);
muse_assistant_t muse_assistant(void);
bool muse_voice_connected(void);
bool muse_reply_stream_open(void);
int muse_reply_stats(char *out, size_t size);
uint8_t muse_volume(void);
muse_call_t muse_call_state(void);
void muse_call_start(void);
void muse_call_end(void);
bool muse_call_poll(void);
bool muse_captions(muse_caption_width_t width, uint32_t *version,
                   char lines[MUSE_CAPTION_LINES][MUSE_CAPTION_BYTES]);

typedef enum { MUSE_TEXT_NONE, MUSE_TEXT_REPLY, MUSE_TEXT_DONE, MUSE_TEXT_ERROR } muse_text_event_t;
typedef enum { MUSE_TEXT_OFF, MUSE_TEXT_CONNECTING, MUSE_TEXT_READY, MUSE_TEXT_UNAVAILABLE } muse_text_status_t;
typedef enum {
  MUSE_LOOKUP_OK, MUSE_LOOKUP_MEMORY, MUSE_LOOKUP_CREDENTIALS, MUSE_LOOKUP_API,
  MUSE_LOOKUP_AUTH, MUSE_LOOKUP_REVOKED, MUSE_LOOKUP_DENIED, MUSE_LOOKUP_REFRESH,
  MUSE_LOOKUP_SAVE, MUSE_LOOKUP_EMPTY, MUSE_LOOKUP_TARGET,
  MUSE_CHAT_PAIR, MUSE_CHAT_LOCKED, MUSE_CHAT_DEVICE, MUSE_CHAT_CLOCK,
  MUSE_CHAT_HTTP, MUSE_CHAT_SESSION, MUSE_CHAT_SOCKET, MUSE_CHAT_SUBSCRIBE,
  MUSE_CHAT_TIMEOUT, MUSE_CHAT_SERVICE, MUSE_TURN_FAILED, MUSE_TURN_TIMEOUT,
  MUSE_TURN_START, MUSE_TURN_AUDIO, MUSE_CHAT_TLS,
} muse_lookup_t;
muse_lookup_t muse_text_lookup(void);
void muse_text_network(bool available);
void muse_text_heartbeat(bool user_retry);
// Prefer structured errors. Only an unclassified SDK failure uses its detail
// string. Never pass that string (which can contain credentials) to the UI.
static inline muse_lookup_t muse_classify_failure(muse_lookup_t lookup, const char *detail) {
  if (lookup != MUSE_LOOKUP_OK) return lookup;
  if (!detail) return MUSE_CHAT_SERVICE;
  // The SDK uses a fixed message for VM lookup, but appends the host
  // when network_proxy_tls_connect fails. Do not classify words in a host.
  if (strcmp(detail, "Can't reach Muse's server") == 0) return MUSE_CHAT_SERVICE;
  if (strncmp(detail, "Can't reach ", sizeof("Can't reach ") - 1) == 0) return MUSE_CHAT_TLS;
  if (strstr(detail, "pairing again") || strstr(detail, "Not paired")) return MUSE_CHAT_PAIR;
  if (strstr(detail, "VM locked")) return MUSE_CHAT_LOCKED;
  if (strstr(detail, "refused this device") || strstr(detail, "attestation") ||
      strstr(detail, "device-key")) return MUSE_CHAT_DEVICE;
  if (strstr(detail, "memory")) return MUSE_LOOKUP_MEMORY;
  if (strstr(detail, "timeout") || strstr(detail, "timed out") || strstr(detail, "Timeout"))
    return MUSE_CHAT_TIMEOUT;
  if (strstr(detail, "auth unavailable") || strstr(detail, "token") || strstr(detail, "Token"))
    return MUSE_LOOKUP_AUTH;
  if (strstr(detail, "clock") || strstr(detail, "time check")) return MUSE_CHAT_CLOCK;
  if (strstr(detail, "HTTP")) return MUSE_CHAT_HTTP;
  if (strstr(detail, "handshake")) return MUSE_CHAT_SESSION;
  if (strstr(detail, "Socket")) return MUSE_CHAT_SOCKET;
  if (strstr(detail, "Subscribe")) return MUSE_CHAT_SUBSCRIBE;
  return MUSE_CHAT_SERVICE;
}
muse_lookup_t muse_text_failure(void);
muse_text_status_t muse_text_status(void);
bool muse_text_begin(void);
bool muse_text_pcm(const int16_t *pcm, size_t frames);
void muse_text_end(bool send);
muse_text_event_t muse_text_next(char *text, size_t size);
void muse_text_drain(void);
const char *muse_text_reply(uint32_t *revision, bool *shortened);

bool muse_talk_begin(void);
bool muse_talk_pcm(const int16_t *pcm, size_t frames);
void muse_talk_end(bool send);

#ifdef __cplusplus
}
#endif
