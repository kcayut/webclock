#pragma once

#include <esp_tls.h>
#include <sdkconfig.h>

// The BLE module remains standalone. This translation unit runs Wi-Fi chat.
#undef CONFIG_MUSE_GADGET_BLE_STANDALONE

#ifdef __cplusplus
extern "C" {
#endif
ssize_t muse_chat_tls_write(esp_tls_t *tls, const void *data, size_t size);
#ifdef __cplusplus
}
#endif

// Apply the page and owner check to the SDK's WebSocket writes, including
// the upgrade, so leaving Muse also stops an in-flight connection's writes.
#define esp_tls_conn_write muse_chat_tls_write
