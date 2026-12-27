// SPDX-License-Identifier: MIT
// Plays 16-bit PCM on a USB Audio Class 1.0 speaker connected to the USB host port of an
// ESP32-S3 or ESP32-P4. The speaker may be plugged in and out at any time.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t sample_rate;   // of the PCM given to usb_speaker_write(), 8000 to 96000 Hz
  uint8_t channels;       // of that PCM: 1, or 2 (interleaved)
  uint8_t volume;         // 0 to 100
  uint16_t buffer_ms;     // sound that can wait for the speaker, 20 to 5000 ms
  uint8_t core;           // runs the USB interrupt and tasks
  uint8_t priority;       // of the USB tasks; the host library task runs one above
} usb_speaker_config_t;

#define USB_SPEAKER_CONFIG_DEFAULT(rate, ch) \
  { .sample_rate = (rate), .channels = (ch), .volume = 70, .buffer_ms = 300, .core = 0, .priority = 19 }

typedef struct {
  bool attached;          // something is plugged in
  bool ready;             // the stream of a speaker is running
  bool stuck;             // the USB host does not return its transfers; restart the chip if this stays
  uint16_t vid, pid;      // of the last device
  uint32_t sample_rate;   // of the stream
  uint8_t channels, bits;
  uint32_t sessions;      // times a speaker became ready
  uint32_t errors;        // failed transfers, after which the stream was resumed
  uint32_t bad_packets;
  uint32_t reconnects;    // times the port was power cycled to recover
} usb_speaker_info_t;

/// Installs the USB host library and starts looking for a speaker. Call it once.
esp_err_t usb_speaker_start(const usb_speaker_config_t *config);

bool usb_speaker_ready(void);
/// False if no speaker became ready in time.
bool usb_speaker_wait_ready(uint32_t timeout_ms);

/// Queues PCM and returns how many frames were taken (a frame is one sample per channel).
/// Waits while the buffer is full. Returns less than `frames` if there was no room for
/// timeout_ms, or at once if no speaker is ready or it was unplugged meanwhile.
/// Call it from one task at a time.
size_t usb_speaker_write(const int16_t *pcm, size_t frames, uint32_t timeout_ms);

/// Drops the queued sound. About 50 ms are already on their way and still play.
void usb_speaker_discard(void);
/// Waits until everything queued has been played. False if it took longer.
bool usb_speaker_wait_idle(uint32_t timeout_ms);

/// 0 to 100. Scales the samples, so it works on speakers without a volume control too;
/// the volume of the speaker itself is set to its maximum.
void usb_speaker_set_volume(int percent);
int usb_speaker_get_volume(void);

/// Disconnects and connects the speaker by software.
void usb_speaker_reconnect(void);

void usb_speaker_get_info(usb_speaker_info_t *info);

#ifdef __cplusplus
}
#endif
