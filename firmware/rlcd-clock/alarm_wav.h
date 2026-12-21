#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <sys/stat.h>
#include <string>
#include <string_view>

namespace rlcd_audio {

inline constexpr uint32_t SAMPLE_RATE = 16000;
inline constexpr uint32_t MAX_PCM_BYTES = 60 * SAMPLE_RATE * sizeof(int16_t);

inline uint16_t read_le16(const uint8_t *p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }

inline uint32_t read_le32(const uint8_t *p) { return read_le16(p) | (uint32_t(read_le16(p + 2)) << 16); }

// The embedded asset uses a canonical header with no optional chunks.
inline bool valid_theme(const uint8_t *data, size_t size) {
  return data && size == 44 + 28 * SAMPLE_RATE * 2 && !std::memcmp(data, "RIFF", 4) &&
         !std::memcmp(data + 8, "WAVEfmt ", 8) && read_le32(data + 16) == 16 &&
         read_le16(data + 20) == 1 && read_le16(data + 22) == 1 && read_le32(data + 24) == SAMPLE_RATE &&
         read_le16(data + 34) == 16 && !std::memcmp(data + 36, "data", 4) && read_le32(data + 40) == size - 44;
}

// Validates the full declared data range, then returns the prefix to read.
template<class Read, class Skip>
inline uint32_t wav_payload(size_t length, Read read, Skip skip, bool require_full = false) {
  if (length < 44) return 0;
  uint8_t header[12];
  if (!read(header, sizeof(header)) ||
      std::memcmp(header, "RIFF", 4) || std::memcmp(header + 8, "WAVE", 4)) return 0;
  const uint32_t riff_size = read_le32(header + 4);
  if (riff_size < 36 || riff_size > length - 8) return 0;

  uint32_t remaining = riff_size - 4;
  bool pcm = false;
  // shortcut: scan at most 64 chunks, increase only if real exported clips exceed this.
  for (int i = 0; i < 64 && remaining >= 8; ++i) {
    uint8_t chunk[8];
    if (!read(chunk, sizeof(chunk))) return 0;
    const uint32_t size = read_le32(chunk + 4);
    remaining -= sizeof(chunk);
    if (size > remaining || (size == remaining && (size & 1))) return 0;
    const uint32_t padded = size + (size & 1);
    uint32_t unread = padded;
    if (std::memcmp(chunk, "fmt ", 4) == 0) {
      uint8_t fmt[16];
      if (pcm || size < sizeof(fmt) || !read(fmt, sizeof(fmt))) return 0;
      pcm = read_le16(fmt) == 1 && read_le16(fmt + 2) == 1 && read_le32(fmt + 4) == SAMPLE_RATE &&
            read_le32(fmt + 8) == SAMPLE_RATE * 2 && read_le16(fmt + 12) == 2 && read_le16(fmt + 14) == 16;
      if (!pcm) return 0;
      unread -= sizeof(fmt);
    } else if (std::memcmp(chunk, "data", 4) == 0) {
      if (require_full && size > MAX_PCM_BYTES) return 0;
      return pcm && size % sizeof(int16_t) == 0 ? std::min(size, MAX_PCM_BYTES) : 0;
    }
    if (!skip(unread)) return 0;
    remaining -= padded;
  }
  return 0;
}

inline uint32_t wav_payload(FILE *file) {
  struct stat info{};
  if (fstat(fileno(file), &info) != 0 || info.st_size < 44 || std::fseek(file, 0, SEEK_SET) != 0) return 0;
  return wav_payload(info.st_size,
      [file](void *p, size_t n) { return std::fread(p, 1, n, file) == n; },
      [file](size_t n) { return std::fseek(file, n, SEEK_CUR) == 0; });
}

struct Upload {
  static constexpr size_t limit = MAX_PCM_BYTES + 65536;
  unsigned slot{};
  std::string_view wav;

  // One browser form, one file. Neither the filename nor MIME type determines
  // a path or audio format. The payload stays in the request's PSRAM buffer.
  bool parse(std::string_view body, std::string_view boundary, uint64_t session) {
    if (!session || body.size() > limit || boundary.empty() || boundary.size() > 70 ||
        boundary.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_") != boundary.npos)
      return false;
    const auto sep = "--" + std::string(boundary);
    const auto prefix = sep + "\r\nContent-Disposition: form-data; name=\"slot" + std::to_string(session) + "\"\r\n\r\n";
    if (!body.starts_with(prefix) || body.size() <= prefix.size()) return false;
    body.remove_prefix(prefix.size());
    const unsigned value = body.front() - '0';
    body.remove_prefix(1);
    const auto file = "\r\n" + sep + "\r\nContent-Disposition: form-data; name=\"wav\"; filename=\"";
    if (value < 1 || value > 3 || !body.starts_with(file)) return false;
    const auto start = body.substr(0, 1024).find("\r\n\r\n");
    if (start == body.npos) return false;
    body.remove_prefix(start + 4);
    if (body.ends_with("\r\n")) body.remove_suffix(2);
    const auto suffix = "\r\n" + sep + "--";
    if (!body.ends_with(suffix)) return false;
    body.remove_suffix(suffix.size());
    if (body.size() < 44 || read_le32(reinterpret_cast<const uint8_t *>(body.data()) + 4) != body.size() - 8) return false;
    auto bytes = body;
    if (!wav_payload(body.size(), [&](void *p, size_t n) {
          if (n > bytes.size()) return false;
          memcpy(p, bytes.data(), n);
          bytes.remove_prefix(n);
          return true;
        }, [&](size_t n) {
          if (n > bytes.size()) return false;
          bytes.remove_prefix(n);
          return true;
        }, true)) return false;
    slot = value;
    wav = body;
    return true;
  }

  static std::string path(const std::string &dir, unsigned number) {
    return dir + "/TONE" + std::to_string(number) + ".WAV";
  }

  static std::string play_path(const std::string &dir, unsigned number) {
    const auto target = path(dir, number);
    struct stat st{};
    if (!stat(target.c_str(), &st) || errno != ENOENT) return target;
    return target.substr(0, target.size() - 3) + "BAK";
  }

  // Only touch the selected numbered slot. Keep its previous file until
  // the new file has been closed and verified on disk.
  bool store(const std::string &dir) const {
    if (!slot || slot > 3 || wav.empty()) return false;
    if (mkdir(dir.c_str(), 0777) && errno != EEXIST) return false;
    const auto target = path(dir, slot);
    const auto backup = target.substr(0, target.size() - 3) + "BAK";
    const auto temp = target.substr(0, target.size() - 3) + "TMP";
    struct stat st{};
    // WCTONES/TONE{1..3}.TMP and .BAK are reserved for interrupted writes.
    if (!stat(backup.c_str(), &st)) {
      if (!stat(target.c_str(), &st)) {
        if (std::remove(backup.c_str())) return false;
      } else if (errno != ENOENT || std::rename(backup.c_str(), target.c_str())) return false;
    } else if (errno != ENOENT) return false;
    if (std::remove(temp.c_str()) && errno != ENOENT) return false;
    FILE *file = std::fopen(temp.c_str(), "wb");
    if (!file) return false;
    bool ok = std::fwrite(wav.data(), 1, wav.size(), file) == wav.size();
    if (std::fclose(file)) ok = false;
    file = std::fopen(temp.c_str(), "rb");
    ok = ok && file && !fstat(fileno(file), &st) && size_t(st.st_size) == wav.size() && wav_payload(file);
    if (file) std::fclose(file);
    const bool exists = stat(target.c_str(), &st) == 0;
    if (!ok || (exists && std::rename(target.c_str(), backup.c_str()))) {
      std::remove(temp.c_str());
      return false;
    }
    if (std::rename(temp.c_str(), target.c_str())) {
      if (exists) std::rename(backup.c_str(), target.c_str());
      std::remove(temp.c_str());
      return false;
    }
    if (exists) std::remove(backup.c_str());
    return true;
  }
};

constexpr std::array<int16_t, SAMPLE_RATE> make_fallback() {
  std::array<int16_t, SAMPLE_RATE> samples{};
  for (size_t i = 0; i < samples.size(); ++i) {
    const int beat_sample = i % (SAMPLE_RATE / 2);
    if (beat_sample >= 3200) continue;
    const int period = i < SAMPLE_RATE / 2 ? 20 : 16;
    const int phase = beat_sample % period;
    const int triangle = phase < period / 2 ? phase : period - phase;
    const int fade = beat_sample < 160 ? beat_sample : (beat_sample > 3040 ? 3200 - beat_sample : 160);
    samples[i] = (triangle * 4 - period) * 1200 * fade / 160;
  }
  return samples;
}

inline constexpr auto FALLBACK = make_fallback();

}  // namespace rlcd_audio
