// SPDX-License-Identifier: MIT
// Finds the best playback format in a USB Audio Class 1.0 configuration descriptor.
#pragma once
#include <cstddef>
#include <cstdint>

namespace uac {
struct Format {
  uint8_t iface = 0, alt = 0, ep = 0, channels = 0, bytes = 0, bits = 0, link = 0, sync = 0, interval = 0;
  uint16_t mps = 0;
  uint32_t rate = 0;
  bool set_rate = false;                             // the endpoint has a sampling frequency control
};
struct Controls {                                    // of the feature unit; bit 0 is the master channel
  uint8_t iface = 0, unit = 0;
  uint32_t mute = 0, volume = 0;
};

// False if there is no usable 16 to 32 bit PCM output. v2 tells that a UAC 2.0 or later
// interface was seen.
bool parse(const uint8_t *desc, size_t size, uint32_t source_rate, Format &best, Controls &controls, bool &v2);
}
