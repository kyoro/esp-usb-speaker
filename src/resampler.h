// SPDX-License-Identifier: MIT
// Polyphase resampler with an exact rational ratio, for one or two channels.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <numeric>

class Resampler {
  static constexpr int TAPS = 32;                    // for each phase
  static constexpr uint32_t MAX_PHASES = 640;        // 11025 -> 48000 Hz, 80 KB
  uint32_t up = 1, down = 1, phase = 0;
  int channels = 1, at = 0;
  float *table = nullptr;                            // up x TAPS
  float hist[2][TAPS * 2] = {};                      // written twice: a window is always contiguous

  static double bessel(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 40; k++) { term *= x / (2 * k) * (x / (2 * k)); sum += term; }
    return sum;
  }

public:
  Resampler() = default;
  Resampler(const Resampler &) = delete;
  Resampler &operator=(const Resampler &) = delete;
  ~Resampler() { free(table); }

  // False if the ratio needs too many phases or there is no memory.
  bool begin(uint32_t from, uint32_t to, int ch) {
    if (!from || !to || ch < 1 || ch > 2) return false;
    uint32_t g = std::gcd(from, to);
    free(table);
    table = nullptr;
    up = to / g; down = from / g; channels = ch;
    phase = up;                                      // the first output needs an input
    at = 0;
    memset(hist, 0, sizeof hist);
    if (up == down) return true;                     // passed through as it is
    if (up > MAX_PHASES || !(table = static_cast<float *>(malloc(up * TAPS * sizeof(float))))) return false;
    // Kaiser-windowed sinc, cut off a little below the lower of the two Nyquist frequencies.
    const double cut = .92 * (to < from ? double(to) / from : 1), beta = 7, half = TAPS / 2;
    for (uint32_t p = 0; p < up; p++) {
      double sum = 0;
      float *row = table + p * TAPS;
      for (int k = 0; k < TAPS; k++) {
        double t = k - (half - 1) - double(p) / up, w = t / half, x = M_PI * cut * t;
        double v = fabs(w) < 1 ? bessel(beta * sqrt(1 - w * w)) * (fabs(x) < 1e-9 ? 1 : sin(x) / x) : 0;
        row[k] = v;
        sum += v;
      }
      for (int k = 0; k < TAPS; k++) row[k] /= sum;  // the same gain in every phase
    }
    return true;
  }

  // Makes one output frame. pull(in) writes the next input frame.
  template <class Pull> void next(float *out, Pull &&pull) {
    if (up == down) { pull(out); return; }
    while (phase >= up) {
      phase -= up;
      float in[2] = {};
      pull(in);
      for (int c = 0; c < channels; c++) hist[c][at] = hist[c][at + TAPS] = in[c];
      if (++at == TAPS) at = 0;
    }
    const float *row = table + phase * TAPS;
    phase += down;
    for (int c = 0; c < channels; c++) {
      const float *x = hist[c] + at;
      float sum = 0;
      for (int k = 0; k < TAPS; k++) sum += row[k] * x[k];
      out[c] = sum;
    }
  }
};
