#pragma once

#include "ble_settings.h"
#include "qr_packet.h"

namespace esphome::webclock::ble {

constexpr size_t ALARM_CHALLENGE = 16;
constexpr size_t ALARM_MAX_REQUEST = 512;
constexpr size_t ALARM_MAX_RESPONSE = 6144;
using AlarmChallenge = std::array<uint8_t, ALARM_CHALLENGE>;
using AlarmNonce = std::array<uint8_t, NONCE>;

inline bool alarm_name(const QrKey &alarm_key, std::array<char, 8> &result) {
  std::array<uint8_t, 32> digest;
  if (mbedtls_sha256(alarm_key.data(), alarm_key.size(), digest.data(), 0) != 0) return false;
  constexpr char hex[] = "0123456789ABCDEF";
  result[0] = 'W';
  result[1] = 'A';
  for (size_t i = 0; i < 3; ++i) {
    result[2 + i * 2] = hex[digest[i] >> 4];
    result[3 + i * 2] = hex[digest[i] & 15];
  }
  return true;
}

inline bool open_alarm_request(const QrKey &alarm_key, const AlarmChallenge &challenge,
                               const uint8_t *envelope, size_t size, uint8_t *json) {
  if (size <= NONCE + TAG || size > NONCE + ALARM_MAX_REQUEST + TAG) return false;
  std::array<uint8_t, 7 + ALARM_CHALLENGE> aad;
  memcpy(aad.data(), "WC-A1-Q", 7);
  memcpy(aad.data() + 7, challenge.data(), challenge.size());
  const auto count = size - NONCE - TAG;
  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, alarm_key.data(), 256) == 0 &&
      mbedtls_gcm_auth_decrypt(&gcm, count, envelope, NONCE, aad.data(), aad.size(),
                               envelope + NONCE + count, TAG, envelope + NONCE, json) == 0;
  mbedtls_gcm_free(&gcm);
  return ok;
}

inline bool seal_alarm_response(const QrKey &alarm_key, const AlarmChallenge &challenge,
                                const AlarmNonce &request, const AlarmNonce &response,
                                std::string_view json, uint8_t *stream) {
  if (json.empty() || json.size() > ALARM_MAX_RESPONSE) return false;
  std::array<uint8_t, 7 + ALARM_CHALLENGE + NONCE> aad;
  memcpy(aad.data(), "WC-A1-R", 7);
  memcpy(aad.data() + 7, challenge.data(), challenge.size());
  memcpy(aad.data() + 7 + challenge.size(), request.data(), request.size());
  const auto count = NONCE + json.size() + TAG;
  stream[0] = count >> 8;
  stream[1] = count & 255;
  memcpy(stream + 2, response.data(), response.size());
  auto *ciphertext = stream + 2 + NONCE;
  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, alarm_key.data(), 256) == 0 &&
      mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, json.size(), response.data(), response.size(),
                               aad.data(), aad.size(), reinterpret_cast<const uint8_t *>(json.data()),
                               ciphertext, TAG, ciphertext + json.size()) == 0;
  mbedtls_gcm_free(&gcm);
  return ok;
}

}  // namespace esphome::webclock::ble
