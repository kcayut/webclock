#include "mgls_crypto.h"

// ESP-IDF 5.5 exposes the ROM's STATUS typedef through the PSA headers.
#define STATUS MGLS_STATUS_TEXT
#include "xplat/mg_link_setup/src/mg_link_setup.c"
#undef STATUS
