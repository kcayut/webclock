#pragma once

// Shared with webclock/services/voice_neural.py. All wire fields have byte alignment.
namespace rlcd_voice {

struct KeywordNet {
  static constexpr int steps = 12, bands = 16, inputs = steps * bands, hidden = 16;
  static constexpr float cutoff = 1.4f;
  using Input = std::array<float, inputs>;
  int8_t weights[hidden][inputs]{}, bias[hidden]{}, output[hidden]{}, offset{};
  uint8_t digest[4]{};

  static uint32_t checksum(const uint8_t *bytes) {
    uint32_t value = 2166136261u;
    for (size_t i = 0; i < sizeof(KeywordNet) - 4; ++i) value = (value ^ bytes[i]) * 16777619u;
    return value;
  }

  static void features(Frames frames, Input &x) {
    const int n = frames.size();
    x.fill(0);
    for (int t = 0; t < steps; ++t) {
      for (int i = t*n/steps; i < ((t+1)*n + steps-1)/steps; ++i) {
        const int width = std::min((i+1)*steps, (t+1)*n) - std::max(i*steps, t*n);
        for (int k = 0; k < bands; ++k) x[t*bands+k] += width * frames[i].bands[k];
      }
    }
    float norm = 0;
    for (int k = 0; k < bands; ++k) {
      float mean = 0;
      for (int j = k; j < inputs; j += bands) mean += x[j];
      for (int j = k; j < inputs; j += bands) {
        x[j] -= mean * (.75f / steps);
        norm += x[j] * x[j];
      }
    }
    if (norm > 0) {
      const float scale = 1.f / std::sqrt(norm);
      for (auto &v : x) v *= scale;
    }
  }

  float score(Frames frames) const {
    Input x;
    features(frames, x);
    float logit = offset;
    for (int j = 0; j < hidden; ++j) {
      float sum = bias[j];
      for (int i = 0; i < inputs; ++i) sum += weights[j][i] * x[i];
      logit += output[j] * std::tanh(sum / 64.f);
    }
    return logit / 32.f;
  }

  // Keep training scratch space off the main task's stack. The fourth take is never used here.
  bool train(const std::array<Phrase, 3> &takes) {
    struct Trainer {
      float rows[hidden][inputs], b[hidden]{}, out[hidden], base{};
      Input x;
      std::array<Spectrum, Phrase::capacity + 1> scratch;
      void update(Frames frames, float target) {
        features(frames, x);
        float h[hidden], value = base;
        for (int j = 0; j < hidden; ++j) {
          float sum = b[j];
          for (int i = 0; i < inputs; ++i) sum += rows[j][i] * x[i];
          h[j] = std::tanh(sum);
          value += out[j] * h[j];
        }
        // Fixed three training takes, same rate as the server.
        constexpr float rate = .49267223f;  // 0.32 * (4/3)^1.5
        const float step = rate * (target - 1.f / (1.f + std::exp(-value)));
        for (int j = 0; j < hidden; ++j) {
          const float change = step * out[j] * (1.f - h[j] * h[j]);
          for (int i = 0; i < inputs; ++i) rows[j][i] += change * x[i];
          b[j] += change;
          out[j] += step * h[j];
        }
        base += step;
      }
    };
    std::unique_ptr<Trainer> fit(new (std::nothrow) Trainer);
    if (!fit) return false;
    uint32_t seed = 17;
    for (int j = 0; j < hidden; ++j) {
      fit->out[j] = j % 2 ? .25f : -.25f;
      for (auto &w : fit->rows[j]) {
        seed = 1664525u * seed + 1013904223u;
        w = (int(seed >> 24) - 128) / 1024.f;
      }
    }
    for (int epoch = 0; epoch < 21; ++epoch) {
      for (const auto &take : takes) {
        auto frames = take.view();
        if (!Phrase::valid(frames, Phrase::short_word)) return false;
        const int n = frames.size(), edge = std::max(1, n / 10);
        fit->update(epoch % 3 == 0 ? frames : frames.subspan(epoch % 3 == 1 ? edge : 0, n - edge), 1);
        auto &alt = fit->scratch;
        int count = n;
        switch (epoch % 7) {
          case 0: std::reverse_copy(frames.begin(), frames.end(), alt.begin()); break;
          case 1: std::rotate_copy(frames.begin(), frames.begin() + n/2, frames.end(), alt.begin()); break;
          case 2: fit->update(frames.first(2*n/3), 0); continue;
          case 3: fit->update(frames.subspan(n/3), 0); continue;
          case 4:
            for (int i = 0; i < n; ++i)
              for (int k = 0; k < bands; ++k) alt[i].bands[k] = frames[i].bands[(k+3) % bands];
            break;
          case 5:
            count = n - n/3 + (n+2)/3;
            std::copy_n(frames.end()-(n+2)/3, (n+2)/3, alt.begin());
            std::copy(frames.begin()+n/3, frames.end(), alt.begin()+(n+2)/3);
            break;
          default:
            count = 2*n/3 + n/3;
            std::copy_n(frames.begin(), 2*n/3, alt.begin());
            std::copy_n(frames.begin(), n/3, alt.begin()+2*n/3);
        }
        fit->update(Frames(alt).first(count), 0);
      }
    }
    auto quantize = [](float v) { return int8_t(std::clamp(std::round(v), -127.f, 127.f)); };
    for (int j = 0; j < hidden; ++j) {
      for (int i = 0; i < inputs; ++i) weights[j][i] = quantize(fit->rows[j][i] * 64);
      bias[j] = quantize(fit->b[j] * 64);
      output[j] = quantize(fit->out[j] * 32);
    }
    offset = quantize(fit->base * 32);
    const auto sum = checksum(reinterpret_cast<const uint8_t *>(this));
    for (int i = 0; i < 4; ++i) digest[i] = sum >> (8*i);
    return true;
  }
};
static_assert(sizeof(KeywordNet) == 3109);

}  // namespace rlcd_voice
