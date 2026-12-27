// Runs on the computer:
// c++ -std=c++17 -O2 -Wall -Wextra -Werror -Isrc tests/test_host.cpp src/uac.cpp -o build_test && ./build_test
#include <cstdio>
#include <vector>
#include "resampler.h"
#include "uac.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

// Fits a sine of the known frequency; everything else is noise.
static void sine(uint32_t in, uint32_t out, double hz, int channels) {
  Resampler r;
  if (!r.begin(in, out, channels)) { printf("FAIL %u -> %u\n", in, out); failures++; return; }
  size_t used = 0;
  std::vector<double> y;
  for (uint32_t i = 0; i < out; i++) {
    float v[2] = {};
    r.next(v, [&](float *p) {
      p[0] = 10000 * sin(2 * M_PI * hz * used / in);
      p[1] = -p[0] / 2;
      used++;
    });
    y.push_back(v[0]);
    if (channels == 2 && fabs(v[1] + v[0] / 2) > 1) { printf("FAIL channels %u -> %u\n", in, out); failures++; return; }
  }
  double sc = 0, ss = 0, cc = 0, ys = 0, yc = 0, signal = 0, noise = 0;
  for (size_t i = 200; i < y.size(); i++) {
    double s = sin(2 * M_PI * hz * i / out), c = cos(2 * M_PI * hz * i / out);
    ss += s * s; cc += c * c; sc += s * c; ys += y[i] * s; yc += y[i] * c;
  }
  double det = ss * cc - sc * sc, a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
  for (size_t i = 200; i < y.size(); i++) {
    double fit = a * sin(2 * M_PI * hz * i / out) + b * cos(2 * M_PI * hz * i / out);
    signal += fit * fit; noise += (y[i] - fit) * (y[i] - fit);
  }
  double snr = 10 * log10(signal / (noise + 1e-9)), gain = 20 * log10(hypot(a, b) / 10000);
  bool ok = llabs((long long)used - in) <= 1 && snr > 70 && fabs(gain) < .1;
  if (!ok) failures++;
  printf("%s %5u -> %5u, %d ch, %5.0f Hz: SNR %5.1f dB, gain %+.3f dB, %zu used\n", ok ? "ok  " : "FAIL", in, out, channels, hz, snr, gain, used);
}

using Bytes = std::vector<uint8_t>;
static void add(Bytes &d, Bytes x) { x.insert(x.begin(), uint8_t(x.size() + 1)); d.insert(d.end(), x.begin(), x.end()); }

// One streaming interface setting: 0 rates means the range low to high.
static void stream(Bytes &d, uint8_t alt, uint8_t channels, uint8_t bytes, std::vector<uint32_t> rates, bool range, uint16_t mps) {
  add(d, {4, 1, alt, 1, 1, 2, 0, 0});
  add(d, {0x24, 1, 1, 1, 1, 0});
  Bytes f = {0x24, 2, 1, channels, bytes, uint8_t(bytes * 8), uint8_t(range ? 0 : rates.size())};
  for (uint32_t r : rates) { f.push_back(r); f.push_back(r >> 8); f.push_back(r >> 16); }
  add(d, f);
  add(d, {5, 0x01, 0x09, uint8_t(mps), uint8_t(mps >> 8), 1, 0, 0});
  add(d, {0x25, 1, 1, 0, 0, 0});
}

static Bytes header(uint8_t protocol = 0) {
  Bytes d;
  add(d, {2, 0, 0, 2, 1, 0, 0x80, 50});
  add(d, {4, 0, 0, 0, 1, 1, protocol, 0});
  add(d, {0x24, 1, 0, 1, 0xFF, 0xFF, 1, 1});         // a wrong total length, as on real speakers
  add(d, {0x24, 2, 1, 1, 1, 0, 2, 3, 0, 0, 0});      // USB stream -> 1
  add(d, {0x24, 6, 2, 1, 1, 1, 2, 2, 0});            // feature 2: master mute, volume of channels 1 and 2
  add(d, {0x24, 3, 3, 1, 3, 0, 2, 0});               // speaker <- 2
  add(d, {4, 1, 0, 0, 1, 2, 0, 0});
  return d;
}

static bool parse(const Bytes &d, uint32_t source, uac::Format &f, uac::Controls &c) {
  bool v2;
  f = {}; c = {};
  return uac::parse(d.data(), d.size(), source, f, c, v2);
}

int main() {
  for (uint32_t out : {48000u, 44100u, 32000u, 96000u}) for (double hz : {100., 1000., 9000.}) sine(24000, out, hz, 1);
  for (uint32_t in : {8000u, 11025u, 16000u, 22050u, 32000u, 44100u, 96000u}) sine(in, 48000, 1000, 2);
  sine(48000, 44100, 1000, 2);
  sine(8000, 44100, 1000, 1);
  sine(48000, 48000, 20000, 2);
  Resampler r;
  CHECK(!r.begin(24001, 48000, 1));
  CHECK(!r.begin(24000, 48000, 3));

  uac::Format f;
  uac::Controls c;
  Bytes d = header();
  stream(d, 1, 2, 3, {48000}, false, 294);
  stream(d, 2, 2, 2, {44100, 48000}, false, 196);
  stream(d, 3, 1, 2, {48000}, false, 98);
  CHECK(parse(d, 24000, f, c));
  CHECK(f.alt == 2 && f.rate == 48000 && f.channels == 2 && f.bytes == 2 && f.ep == 1 && f.set_rate && f.interval == 1 && f.mps == 196);
  CHECK(c.unit == 2 && c.iface == 0 && c.mute == 1 && c.volume == 6);
  CHECK(parse(d, 44100, f, c) && f.rate == 44100);

  d = header();
  stream(d, 1, 2, 2, {8000, 48000}, true, 192);
  CHECK(parse(d, 24000, f, c) && f.rate == 48000);
  CHECK(parse(d, 44100, f, c) && f.rate == 44100);
  d = header();
  stream(d, 1, 2, 2, {48000}, false, 100);           // the packet cannot hold the rate
  CHECK(!parse(d, 24000, f, c));

  bool v2;
  d = header(0x20);
  CHECK(!uac::parse(d.data(), d.size(), 24000, f, c, v2) && v2);
  d = header();
  CHECK(!parse(d, 24000, f, c));                     // no stream at all

  // Damaged descriptors must not be read out of bounds; build with -fsanitize=address,undefined.
  Bytes good = header();
  stream(good, 1, 2, 2, {44100, 48000}, false, 196);
  uint32_t seed = 1;
  auto rnd = [&] { return seed = seed * 1664525 + 1013904223, seed >> 8; };
  for (int i = 0; i < 200000; i++) {
    Bytes x(good.begin(), good.begin() + rnd() % (good.size() + 1));
    x.shrink_to_fit();
    for (int k = rnd() % 6; k && !x.empty(); k--) x[rnd() % x.size()] = rnd();
    parse(x, 24000, f, c);
  }
  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures != 0;
}
