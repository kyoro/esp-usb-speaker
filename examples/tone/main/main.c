// Plays a soft three-note chime every three seconds, and shows the state of the speaker.
#include <math.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "usb_speaker.h"

#define RATE 24000

static bool note(float hz, float seconds) {
  int16_t pcm[256];
  const int total = RATE * seconds;
  for (int i = 0; i < total;) {
    int n = 0;
    for (; n < 256 && i < total; n++, i++) pcm[n] = 8000 * expf(-6.f * i / total) * fminf(1, i / 100.f) * sinf(2 * (float)M_PI * hz * i / RATE);
    if (usb_speaker_write(pcm, n, 1000) != n) return false;   // unplugged
  }
  return true;
}

void app_main(void) {
  const usb_speaker_config_t config = USB_SPEAKER_CONFIG_DEFAULT(RATE, 1);
  ESP_ERROR_CHECK(usb_speaker_start(&config));
  for (;;) {
    if (usb_speaker_wait_ready(3000)) {
      bool ok = note(523.25f, .25f) && note(659.25f, .25f) && note(783.99f, .8f) && usb_speaker_wait_idle(3000);
      printf("%s\n", ok ? "played" : "interrupted");
    }
    usb_speaker_info_t s;
    usb_speaker_get_info(&s);
    printf("attached=%d ready=%d %04x:%04x %lu Hz %u ch %u bit | sessions=%lu errors=%lu bad=%lu reconnects=%lu\n",
           s.attached, s.ready, s.vid, s.pid, (unsigned long)s.sample_rate, s.channels, s.bits, (unsigned long)s.sessions,
           (unsigned long)s.errors, (unsigned long)s.bad_packets, (unsigned long)s.reconnects);
    vTaskDelay(pdMS_TO_TICKS(3000));
  }
}
