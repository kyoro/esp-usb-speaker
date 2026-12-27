// SPDX-License-Identifier: MIT
// After reset the PHY of the ESP32-S3 belongs to USB-Serial-JTAG, which pulls D+ up like a
// device. Some speakers that see this stay silent until their power is cycled. This gives
// the PHY to USB-OTG, with the pull-downs of a host.
#pragma once
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "hal/usb_wrap_ll.h"

static inline void usb_speaker_claim_phy(void) {
  usb_wrap_pull_override_vals_t host;
  host.dp_pu = host.dm_pu = false;
  host.dp_pd = host.dm_pd = true;
  _usb_wrap_ll_enable_bus_clock(true);
  _usb_wrap_ll_reset_register();
  usb_wrap_ll_phy_enable_pull_override(&USB_WRAP, &host);
  usb_wrap_ll_phy_enable_pad(&USB_WRAP, true);
  usb_wrap_ll_phy_enable_external(&USB_WRAP, false);
}
#endif
