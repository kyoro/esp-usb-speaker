// SPDX-License-Identifier: MIT
#include "uac.h"

namespace uac {
// Total lengths inside the audio descriptors are not used: known speakers get them wrong.
bool parse(const uint8_t *d, size_t size, uint32_t source_rate, Format &best, Controls &ctl, bool &v2) {
  int best_score = -1;
  uint8_t cls = 0, sub = 0, ac_iface = 0;
  Format f;
  bool pcm = false;
  uint32_t rates[16], low = 0, high = 0;
  int n_rates = 0;
  struct { uint8_t id, source; } units[24];                                  // audio function graph
  struct { uint8_t id; uint32_t mute, volume; } features[8];
  uint8_t outputs[8];
  int n_units = 0, n_features = 0, n_outputs = 0;
  v2 = false;

  auto rate_score = [&](uint32_t r) {
    if (r == source_rate && r >= 44100) return 60;                           // no conversion
    return r == 48000 ? 50 : r == 24000 ? 40 : r == 44100 ? 30 : r > 48000 ? 20 : r >= 16000 ? 10 : 1;
  };
  auto consider = [&] {
    if (!pcm || !f.ep || !f.channels || f.channels > 8 || f.bytes < 2 || f.bytes > 4) return;
    uint32_t rate = 0;
    int score = -1;
    if (!n_rates && high) {
      uint32_t want = source_rate >= 44100 && low <= source_rate && source_rate <= high ? source_rate : 48000;
      rate = want < low ? low : want > high ? high : want;
      score = rate_score(rate);
    }
    for (int i = 0; i < n_rates; i++) if (rate_score(rates[i]) > score) { rate = rates[i]; score = rate_score(rate); }
    if (rate < 8000 || rate > 192000 || (rate + 999) / 1000 * f.channels * f.bytes > f.mps) return;
    score += (f.bytes == 2 ? 200 : 0) + (f.channels == 2 ? 100 : f.channels == 1 ? 80 : 0);
    if (score > best_score) {
      best_score = score;
      best = f;
      best.rate = rate;
      best.set_rate = f.set_rate && n_rates != 1;
    }
  };

  for (size_t i = 0; i + 2 <= size && d[i] >= 2 && i + d[i] <= size; i += d[i]) {
    const uint8_t *p = d + i, n = p[0], type = p[1];
    if (type == 0x04 && n >= 9) {                                            // interface
      consider();
      f = Format();
      pcm = false;
      n_rates = 0;
      low = high = 0;
      cls = p[5]; sub = p[6];
      f.iface = p[2]; f.alt = p[3];
      if (cls == 1 && p[7] >= 0x20) { v2 = true; cls = 0; }
      if (cls == 1 && sub == 1) ac_iface = p[2];
    } else if (cls == 1 && sub == 1 && type == 0x24 && n >= 6) {             // audio control
      auto unit = [&](uint8_t id, uint8_t source) { if (n_units < 24) units[n_units++] = {id, source}; };
      switch (p[2]) {
      case 2: unit(p[3], 0); break;                                          // input terminal
      case 3: if (n >= 9 && n_outputs < 8 && (p[4] | p[5] << 8) != 0x0101) outputs[n_outputs++] = p[7]; break;
      case 4: case 5: unit(p[3], p[5]); break;                               // mixer, selector: first input
      case 6:                                                                // feature
        if (n >= 7 && p[5] && n_features < 8) {
          unit(p[3], p[4]);
          auto &u = features[n_features++];
          u = {p[3], 0, 0};
          for (int c = 0; 6 + (c + 1) * p[5] < n && c < 32; c++) {
            if (p[6 + c * p[5]] & 1) u.mute |= 1u << c;
            if (p[6 + c * p[5]] & 2) u.volume |= 1u << c;
          }
        }
        break;
      }
    } else if (cls == 1 && sub == 2 && type == 0x24 && n >= 3) {             // audio streaming
      if (p[2] == 1 && n >= 7) { f.link = p[3]; pcm = (p[5] | p[6] << 8) == 1; }
      if (p[2] == 2 && n >= 8 && p[3] == 1) {
        f.channels = p[4]; f.bytes = p[5]; f.bits = p[6];
        auto at = [&](int k) { return uint32_t(p[k] | p[k + 1] << 8 | p[k + 2] << 16); };
        if (!p[7]) { if (n >= 14) { low = at(8); high = at(11); } }
        else for (int k = 0; k < p[7] && k < 16 && 8 + k * 3 + 3 <= n; k++) rates[n_rates++] = at(8 + k * 3);
      }
    } else if (cls == 1 && sub == 2 && type == 0x05 && n >= 7) {             // endpoint
      if (!(p[2] & 0x80) && (p[3] & 3) == 1 && !f.ep) {
        f.ep = p[2]; f.sync = p[3] >> 2 & 3; f.mps = (p[4] | p[5] << 8) & 0x7FF; f.interval = p[6];
      }
    } else if (cls == 1 && sub == 2 && type == 0x25 && n >= 4 && p[2] == 1) {
      f.set_rate = p[3] & 1;
    }
  }
  consider();
  if (best_score < 0) return false;

  // The feature unit on the way from this stream to an output terminal.
  for (int o = 0; o < n_outputs && !ctl.unit; o++) {
    Controls found;
    uint8_t id = outputs[o];
    for (int hop = 0; hop < 12 && id; hop++) {
      if (id == best.link) { ctl = found; ctl.iface = ac_iface; break; }
      for (int k = 0; k < n_features; k++) if (features[k].id == id && !found.unit) {
        found.unit = id; found.mute = features[k].mute; found.volume = features[k].volume;
      }
      uint8_t source = 0;
      for (int k = 0; k < n_units; k++) if (units[k].id == id) source = units[k].source;
      id = source;
    }
  }
  return true;
}
}
