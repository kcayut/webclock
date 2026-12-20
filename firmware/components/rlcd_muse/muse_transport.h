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
} muse_lookup_t;
muse_lookup_t muse_text_lookup(void);
void muse_text_network(bool available);
void muse_text_heartbeat(bool user_retry);
const char *muse_text_failure(void);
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
