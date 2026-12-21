#include "firmware_release.h"
#include <cassert>

int main() {
  using namespace rlcd_update;
  RestartGate gate{0};
  assert(gate.next(State::Checking, 500, true, true, true) == State::Checking);
  assert(gate.next(State::Transfer, 500, true, true, true) == State::Transfer);
  assert(gate.next(State::Verified, 500, true, false, false) == State::WaitAlarm);
  assert(gate.next(State::WaitAlarm, 600, false, true, false) == State::WaitSnooze);
  assert(gate.next(State::WaitSnooze, 5000, false, false, true) == State::WaitSetup);
  assert(gate.next(State::WaitSetup, UINT32_MAX - 99, false, false, false) == State::Verified);
  assert(gate.next(State::Verified, 249, false, false, false) == State::Verified);
  assert(gate.next(State::Verified, 250, false, false, false) == State::Restart);
  assert(gate.next(State::Cancelled, 500, false, false, false) == State::Cancelled);
  const std::string hash(64, 'a');
  const auto line = std::string(format) + "1.10.0 6291456 " + hash + "\n";
  const auto body = line + "3006020101020101\n";
  Release release;
  auto signed_line = [&](std::string_view data, const uint8_t *sig, size_t size) {
    return data == line && size == 8 && sig[0] == 0x30 && sig[7] == 1;
  };
  assert(parse(body, "1.9.4", release, signed_line) == State::Available);
  assert(release.version == "1.10.0" && release.size == slot_bytes && release.digest.back() == 0xaa);
  assert(release.url() == "https://github.com/kcayut/webclock/releases/download/v1.10.0/webclock-rlcd.bin");
  assert(parse(body, "1.10.0", release, signed_line) == State::Current);
  assert(parse(body, "2.0.0", release, signed_line) == State::Current);
  assert(parse(body, "1.9.4", release, [](auto...) { return false; }) == State::Invalid);

  const auto any = [](auto...) { return true; };
  for (size_t i = 0; i < body.size(); ++i)
    assert(parse(body.substr(0, i), "1.9.4", release, signed_line) == State::Invalid);
  for (const auto *bad : {"", "1.10", "01.10.0", "1.10.0-rc", "1.10.0.3", "1..2", "+2.0.0", "2/1", "0.1000.0"}) {
    uint32_t code;
    assert(!version_code(bad, code));
  }
  for (const auto *bad : {"0", "02", "65535", "6291457", "999999999999", "-1", " 2000000"})
    assert(parse(std::string(format) + "2.0.0 " + bad + " " + hash + "\n3006020101020101\n",
                 "1.9.4", release, any) == State::Invalid);
  for (auto bad : {body + "\n", body.substr(1), "OtherBoard" + body, line + std::string(150, '1') + "\n",
                   line + "300602010102010x\n", std::string(400, 'a')})
    assert(parse(bad, "1.9.4", release, any) == State::Invalid);

  assert(allowed_url(manifest_url) && allowed_url(release.url()));
  assert(allowed_url("https://release-assets.githubusercontent.com/download/abc?token=abc"));
  for (const auto *bad : {"http://github.com/kcayut/webclock/releases/latest",
                          "https://github.com/other/webclock/releases/latest",
                          "https://release-assets.githubusercontent.com.example.com/file",
                          "https://objects.githubusercontent.com@local/file",
                          "https://objects.githubusercontent.com/a\r\nx:", "file:///tmp/image", "/relative"})
    assert(!allowed_url(bad));
}
