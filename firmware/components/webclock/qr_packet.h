#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>

namespace esphome::webclock {

using QrKey = std::array<uint8_t, 32>;

inline bool qr_key(const std::string &secret, QrKey &key) {
  const auto material = std::string("WebClock QR pairing v1\n") + secret;
  return mbedtls_sha256(reinterpret_cast<const uint8_t *>(material.data()), material.size(), key.data(), 0) == 0;
}

inline bool open_qr_packet(const QrKey &key, const uint8_t *bytes, size_t length, uint8_t *plain, uint8_t (&ack)[32]) {
  constexpr size_t nonce = 12, tag = 16;
  if (length <= nonce + tag) return false;
  const size_t size = length - nonce - tag;
  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key.data(), 256) == 0 &&
      mbedtls_gcm_auth_decrypt(&gcm, size, bytes, nonce, nullptr, 0, bytes + nonce + size,
                               tag, bytes + nonce, plain) == 0;
  mbedtls_gcm_free(&gcm);
  if (!ok) return false;
  std::string receipt("WebClock QR pairing ACK v1\n");
  receipt.append(reinterpret_cast<const char *>(bytes), nonce);
  return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key.data(), key.size(),
                         reinterpret_cast<const uint8_t *>(receipt.data()), receipt.size(), ack) == 0;
}

}  // namespace esphome::webclock
