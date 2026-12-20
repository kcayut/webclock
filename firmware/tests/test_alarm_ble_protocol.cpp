#define USE_WEBCLOCK_MUSE
#include "alarm_ble_protocol.h"
#include <cassert>

using namespace esphome::webclock;
using namespace esphome::webclock::ble;

static std::string bytes_from_hex(std::string_view hex) {
  std::string bytes;
  for (size_t i = 0; i < hex.size(); i += 2) bytes.push_back(static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
  return bytes;
}

static void test_settings(const QrKey &key) {
  Settings settings;
  std::string body("\x01\x00\x00\xff\xfe\x00\x00\x00\x00", HEADER);
  assert(!settings.decode(body));
  body.append(reinterpret_cast<const char *>(key.data()), key.size());
  assert(settings.decode(body));
  assert(settings.pairing.empty() && settings.ssid.empty() && settings.psk.empty());
  assert(settings.alarm_key == std::string_view(body).substr(HEADER));
  auto wrong_size = body + '\0';
  assert(!settings.decode(wrong_size));
  body[8] = 1;
  assert(!settings.decode(body));
  body[8] = 0;
  body[1] = 1;
  assert(!settings.decode(body));
  body[1] = 0;
  body.resize(HEADER);
  body[3] = 0;
  body[4] = 42;
  assert(settings.decode(body) && settings.alarm == 42 && settings.alarm_key.empty());
  body[3] = body[4] = static_cast<char>(0xff);
  body[1] = 3;
  body += "LAN";
  assert(settings.decode(body) && settings.alarm == KEEP_ALARM && settings.ssid == "LAN" && settings.alarm_key.empty());
}

static void test_request(const QrKey &key, AlarmChallenge challenge) {
  // Independent Node.js AES-256-GCM fixture using fixed sample data.
  const auto request = bytes_from_hex("0029101112131415161718191a1b06dcf7666bf318dfa3067c3f"
                                     "722593c55b03908c2f994fb6839d7fa3d4");
  const auto *packet = reinterpret_cast<const uint8_t *>(request.data());
  EnvelopeFrame<ALARM_MAX_REQUEST, 1> frame;
  assert(!frame.append(packet, 2));
  assert(!frame.append(packet, 21));
  assert(frame.append(packet, 20) && !frame.complete());
  assert(!frame.append(packet + 20, 24));
  assert(frame.append(packet + 20, 20) && !frame.complete());
  assert(frame.append(packet + 40, request.size() - 40) && frame.complete());
  assert(!frame.append(packet, 3));
  std::array<uint8_t, ALARM_MAX_REQUEST> plain;
  assert(open_alarm_request(key, challenge, frame.data.data(), frame.size, plain.data()));
  assert((std::string_view(reinterpret_cast<const char *>(plain.data()), frame.size - NONCE - TAG) == R"({"op":"list"})"));
  challenge[0] ^= 1;
  assert(!open_alarm_request(key, challenge, frame.data.data(), frame.size, plain.data()));
  challenge[0] ^= 1;
  frame.data[frame.size - 1] ^= 1;
  assert(!open_alarm_request(key, challenge, frame.data.data(), frame.size, plain.data()));
  const uint8_t too_long[] = {0x02, 0x1d, 0};
  const uint8_t empty[] = {0, NONCE + TAG, 0};
  frame.size = 0;
  assert(!frame.append(too_long, sizeof(too_long)));
  assert(!frame.append(empty, sizeof(empty)));
}

static void test_response(const QrKey &key, const AlarmChallenge &challenge) {
  AlarmNonce request, response;
  for (size_t i = 0; i < request.size(); ++i) {
    request[i] = 0x10 + i;
    response[i] = 0x20 + i;
  }
  const auto expected = bytes_from_hex("002b202122232425262728292a2ba918d5040dec6f7d384660a1aa3a898"
                                      "58f8f196de6bee93549ccf5e045db64");
  std::array<uint8_t, 2 + NONCE + ALARM_MAX_RESPONSE + TAG> stream;
  assert(seal_alarm_response(key, challenge, request, response, R"({"status":"ok"})", stream.data()));
  assert(memcmp(stream.data(), expected.data(), expected.size()) == 0);
  assert(!seal_alarm_response(key, challenge, request, response, "", stream.data()));
  assert(!seal_alarm_response(key, challenge, request, response, std::string(ALARM_MAX_RESPONSE + 1, 'x'), stream.data()));
  assert(seal_alarm_response(key, challenge, request, response, std::string(ALARM_MAX_RESPONSE, 'x'), stream.data()));
  assert((size_t(stream[0]) << 8 | stream[1]) == NONCE + ALARM_MAX_RESPONSE + TAG);
}

int main() {
  QrKey key;
  for (size_t i = 0; i < key.size(); ++i) key[i] = i;
  AlarmChallenge challenge;
  for (size_t i = 0; i < challenge.size(); ++i) challenge[i] = 0x80 + i;
  std::array<char, 8> name;
  assert(alarm_name(key, name));
  assert((std::string_view(name.data(), name.size()) == "WA630DCD"));
  test_settings(key);
  test_request(key, challenge);
  test_response(key, challenge);
}
