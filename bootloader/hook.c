// SPDX-License-Identifier: MIT
// Runs in the second stage bootloader, long before the application could do the same.
#include "host_phy.h"

void bootloader_hooks_include(void) {}

void bootloader_before_init(void) {
#if CONFIG_IDF_TARGET_ESP32S3
  usb_speaker_claim_phy();
#endif
}
