// SPDX-License-Identifier: MIT
#include "usb_speaker.h"
#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host_phy.h"
#include "resampler.h"
#include "soc/usb_dwc_struct.h"
#include "uac.h"
#include "usb/usb_host.h"

#if CONFIG_IDF_TARGET_ESP32P4
#define PORT USB_DWC_HS.hprt_reg
#else
#define PORT USB_DWC.hprt_reg
#endif

static const char *TAG = "usb_speaker";

namespace {
constexpr int XFERS = 6, PACKETS = 8;              // 48 ms of sound on its way to the speaker
constexpr int64_t MS = 1000;

usb_speaker_config_t cfg;

// ---- Sound waiting for the USB task --------------------------------------------------
int16_t *ring;
uint32_t ringFrames, head, count;                  // head: next frame to play
SemaphoreHandle_t ringLock;
struct RingGuard {
  RingGuard() { xSemaphoreTake(ringLock, portMAX_DELAY); }
  ~RingGuard() { xSemaphoreGive(ringLock); }
};

// ---- State of the USB task -----------------------------------------------------------
usb_host_client_handle_t client;
usb_device_handle_t dev;
uint8_t newAddr;
bool gone, claimed, streaming, broken;
uac::Format fmt;
usb_transfer_t *xfers[XFERS], *ctrl;
int inFlight;
bool ctrlBusy, ctrlDone;
uint32_t fraction;
Resampler resampler;
float gain;
int64_t lastSent, stuckSince;

std::atomic<bool> isReady{false}, reconnectWanted{false}, isStuck{false};
std::atomic<int> volume{70};
std::atomic<uint32_t> sessions{0}, errors{0}, badPackets{0}, cycles{0}, deviceId{0}, streamRate{0}, streamShape{0};
std::atomic<int64_t> lastSound{0};                 // when the last non-empty transfer was queued

int64_t now() { return esp_timer_get_time(); }

#if CONFIG_IDF_TARGET_ESP32S3
// For applications without the bootloader hook, and after what the startup code has reset.
__attribute__((constructor)) void claimPhy() { usb_speaker_claim_phy(); }
#endif

// ---- Streaming -----------------------------------------------------------------------
void fill(usb_transfer_t *x) {
  const int frameBytes = fmt.channels * fmt.bytes, maxFrames = fmt.mps / frameBytes;
  int frames = 0;
  for (int p = 0; p < PACKETS; p++) {
    fraction += fmt.rate;                          // 44.1 kHz: 44 or 45 frames per ms
    int n = std::min<int>(fraction / 1000, maxFrames);
    fraction %= 1000;
    x->isoc_packet_desc[p].num_bytes = n * frameBytes;
    frames += n;
  }
  x->num_bytes = frames * frameBytes;

  const float level = volume / 100.f, target = level * level, slope = 50.f / fmt.rate;   // 20 ms
  uint8_t *out = x->data_buffer;
  bool sound = false;
  RingGuard g;
  for (int i = 0; i < frames; i++) {
    float v[2] = {};
    resampler.next(v, [&](float *in) {
      if (!count) { in[0] = in[1] = 0; return; }   // the stream never stops: some speakers detach
      const int16_t *s = ring + head * cfg.channels;
      in[0] = s[0];
      in[1] = s[cfg.channels - 1];
      if (++head == ringFrames) head = 0;
      count--;
      sound = true;
    });
    if (cfg.channels == 1) v[1] = v[0];
    if (fmt.channels == 1) v[0] = (v[0] + v[1]) / 2;
    gain = gain < target ? std::min(target, gain + slope) : std::max(target, gain - slope);
    for (int c = 0; c < fmt.channels; c++) {
      int s = std::clamp<int>(lrintf(v[c & 1] * gain), -32768, 32767);
      for (int b = fmt.bytes; b > 2; b--) *out++ = 0;
      *out++ = uint8_t(s);
      *out++ = uint8_t(s >> 8);
    }
  }
  if (sound) lastSound = now();
}

void submit(usb_transfer_t *x) {
  fill(x);
  if (usb_host_transfer_submit(x) == ESP_OK) inFlight++; else broken = true;
}

void onAudioSent(usb_transfer_t *x) {
  inFlight--;
  if (x->status == USB_TRANSFER_STATUS_COMPLETED) {
    lastSent = now();
    for (int p = 0; p < PACKETS; p++) if (x->isoc_packet_desc[p].status != USB_TRANSFER_STATUS_COMPLETED) badPackets++;
  } else if (x->status != USB_TRANSFER_STATUS_NO_DEVICE) {
    if (streaming && !broken) errors++;
    broken = true;
  }
  if (streaming && !broken && !gone) submit(x);
}

// ---- Control requests, waited for in the USB task ------------------------------------
void onControl(usb_transfer_t *) { ctrlBusy = false; ctrlDone = true; }

// Returns the number of data bytes, or -1. After an unanswered request ctrlBusy stays set.
int control(uint8_t type, uint8_t request, uint16_t value, uint16_t index, void *data, uint16_t length) {
  if (gone || ctrlBusy) return -1;
  auto *setup = reinterpret_cast<usb_setup_packet_t *>(ctrl->data_buffer);
  setup->bmRequestType = type; setup->bRequest = request;
  setup->wValue = value; setup->wIndex = index; setup->wLength = length;
  bool in = type & 0x80;
  if (length && !in) memcpy(ctrl->data_buffer + sizeof *setup, data, length);
  ctrl->device_handle = dev;
  ctrl->bEndpointAddress = 0;
  ctrl->callback = onControl;
  ctrl->num_bytes = sizeof *setup + length;
  ctrlDone = false; ctrlBusy = true;
  if (usb_host_transfer_submit_control(client, ctrl) != ESP_OK) { ctrlBusy = false; return -1; }
  for (int64_t end = now() + 1000 * MS; !ctrlDone && now() < end;) usb_host_client_handle_events(client, 10);
  if (!ctrlDone) { ESP_LOGW(TAG, "control request %02x/%02x: no answer", type, request); return -1; }
  if (ctrl->status != USB_TRANSFER_STATUS_COMPLETED) return -1;
  int n = std::max<int>(0, ctrl->actual_num_bytes - int(sizeof *setup));
  if (in) memcpy(data, ctrl->data_buffer + sizeof *setup, std::min<int>(n, length));
  return n;
}

// Sets the maximum the speaker itself reports. Do not replace it with 0 dB or 0x7FFF: the
// speaker 1908:2220 counts from 0x8000 (silent) to 0x80F0 (loudest) and is silent at both.
// What it answers to GET_CUR is not its real volume, so this is not checked either.
void fullVolume(const uac::Controls &c, bool skipVolume) {
  if (!c.unit) { ESP_LOGI(TAG, "the speaker has no volume control"); return; }
  const uint16_t unit = c.unit << 8 | c.iface;
  // Only the master mute if there is one: some speakers hang on the others.
  if (c.mute) {
    uint8_t off = 0;
    if (control(0x21, 0x01, 0x0100 | __builtin_ctz(c.mute), unit, &off, 1) < 0) ESP_LOGW(TAG, "unmute refused");
  }
  if (skipVolume) return;
  for (int ch = 0; ch < 9 && !gone; ch++) if (c.volume >> ch & 1) {
    int16_t top = 0;
    if (control(0xA1, 0x83, 0x0200 | ch, unit, &top, 2) != 2 || control(0x21, 0x01, 0x0200 | ch, unit, &top, 2) < 0)
      ESP_LOGW(TAG, "volume of channel %d refused", ch);
  }
}

// ---- Opening and closing -------------------------------------------------------------
void open(uint8_t addr) {
  if (usb_host_device_open(client, addr, &dev) != ESP_OK) { dev = nullptr; return; }
  gone = broken = false;
  const usb_device_desc_t *dd = nullptr;
  const usb_config_desc_t *cd = nullptr;
  usb_device_info_t info = {};
  if (usb_host_device_info(dev, &info) != ESP_OK || usb_host_get_device_descriptor(dev, &dd) != ESP_OK ||
      usb_host_get_active_config_descriptor(dev, &cd) != ESP_OK || !cd) { broken = true; return; }
  deviceId = uint32_t(dd->idVendor) << 16 | dd->idProduct;
  ESP_LOGI(TAG, "USB device %04x:%04x", dd->idVendor, dd->idProduct);
  uac::Controls ctl;
  fmt = uac::Format();
  bool v2;
  bool usable = uac::parse(reinterpret_cast<const uint8_t *>(cd), cd->wTotalLength, cfg.sample_rate, fmt, ctl, v2);
  // The packets are made for one per millisecond.
  if (usable && fmt.interval != (info.speed == USB_SPEED_HIGH ? 4 : 1)) usable = false;
  if (!usable) {
    ESP_LOGW(TAG, "%s", v2 ? "USB Audio Class 2.0 is not supported" : "not a speaker this library can use");
    return;                                        // stays open until unplugged
  }
  static const char *const sync[] = {"no sync", "asynchronous", "adaptive", "synchronous"};
  ESP_LOGI(TAG, "%" PRIu32 " Hz, %u ch, %u bit, interface %u alt %u, endpoint %02x (%s), %u bytes",
           fmt.rate, fmt.channels, fmt.bits, fmt.iface, fmt.alt, fmt.ep, sync[fmt.sync], fmt.mps);
  if (!resampler.begin(cfg.sample_rate, fmt.rate, cfg.channels)) {
    ESP_LOGE(TAG, "cannot convert %" PRIu32 " to %" PRIu32 " Hz", cfg.sample_rate, fmt.rate);
    return;
  }
  // This one stops answering after rate and volume requests, and does not need them.
  const bool jieli = dd->idVendor == 0x4C4A && dd->idProduct == 0x4155;
  esp_err_t e = usb_host_interface_claim(client, dev, fmt.iface, fmt.alt);
  if (e != ESP_OK) {
    ESP_LOGE(TAG, "cannot claim the interface: %s%s", esp_err_to_name(e),
             e == ESP_ERR_NOT_SUPPORTED ? "; set CONFIG_USB_HOST_HW_BUFFER_BIAS_PERIODIC_OUT=y" : "");
    if (e != ESP_ERR_NOT_SUPPORTED) broken = true;
    return;
  }
  claimed = true;
  if (control(0x01, 0x0B, fmt.alt, fmt.iface, nullptr, 0) < 0) { ESP_LOGE(TAG, "cannot select the stream"); broken = true; return; }
  if (fmt.set_rate && !jieli) {
    uint8_t r[3] = {uint8_t(fmt.rate), uint8_t(fmt.rate >> 8), uint8_t(fmt.rate >> 16)};
    if (control(0x22, 0x01, 0x0100, fmt.ep, r, 3) < 0) ESP_LOGW(TAG, "sampling frequency request refused");
  }
  for (auto &x : xfers) {
    if (usb_host_transfer_alloc(fmt.mps * PACKETS, PACKETS, &x) != ESP_OK) { ESP_LOGE(TAG, "out of memory"); broken = true; return; }
    x->device_handle = dev;
    x->bEndpointAddress = fmt.ep;
    x->callback = onAudioSent;
  }
  { RingGuard g; count = 0; }
  fraction = 0;
  gain = 0;
  streaming = true;
  lastSent = now();
  for (auto x : xfers) if (!broken) submit(x);
  fullVolume(ctl, jieli);
  if (gone || ctrlBusy) { broken = true; return; }
  streamRate = fmt.rate;
  streamShape = fmt.channels << 8 | fmt.bits;
  sessions++;
  isReady = true;
  ESP_LOGI(TAG, "ready");
}

void close() {
  bool was = isReady.exchange(false);
  streaming = false;
  if (claimed && inFlight && !gone) { usb_host_endpoint_halt(dev, fmt.ep); usb_host_endpoint_flush(dev, fmt.ep); }
  for (int64_t end = now() + 2000 * MS; inFlight || ctrlBusy;) {     // they cannot be freed before
    usb_host_client_handle_events(client, 10);
    if (now() > end && !isStuck.exchange(true)) ESP_LOGE(TAG, "transfers do not return");
  }
  isStuck = false;
  for (auto &x : xfers) { if (x) usb_host_transfer_free(x); x = nullptr; }
  if (claimed) usb_host_interface_release(client, dev, fmt.iface);
  claimed = false;
  usb_host_device_close(client, dev);
  dev = nullptr;
  gone = broken = false;
  if (was) ESP_LOGW(TAG, "disconnected");
}

// Like pulling the plug and putting it back. Never while a device is being enumerated.
void powerCycle(const char *why) {
  ESP_LOGW(TAG, "reconnecting: %s", why);
  cycles++;
  usb_host_lib_set_root_port_power(false);
  if (dev) {
    for (int64_t end = now() + 1000 * MS; !gone && now() < end;) usb_host_client_handle_events(client, 10);
    close();
  }
  for (int64_t end = now() + 700 * MS; now() < end;) usb_host_client_handle_events(client, 10);
  usb_host_lib_set_root_port_power(true);
  lastSent = now(); stuckSince = 0;
}

// An endpoint halted by a transfer error is cleared and started again.
void resume() {
  for (int64_t end = now() + 500 * MS; inFlight && !gone && now() < end;) usb_host_client_handle_events(client, 5);
  if (gone) return;
  usb_host_endpoint_halt(dev, fmt.ep);
  usb_host_endpoint_flush(dev, fmt.ep);
  for (int64_t end = now() + 100 * MS; inFlight && now() < end;) usb_host_client_handle_events(client, 5);
  if (inFlight || usb_host_endpoint_clear(dev, fmt.ep) != ESP_OK) return;       // stays broken
  broken = false;
  for (auto x : xfers) if (!broken) submit(x);
}

void onClientEvent(const usb_host_client_event_msg_t *m, void *) {
  if (m->event == USB_HOST_CLIENT_EVENT_NEW_DEV) newAddr = m->new_dev.address;
  else if (m->event == USB_HOST_CLIENT_EVENT_DEV_GONE && m->dev_gone.dev_hdl == dev) { gone = true; isReady = false; }
}

void speakerTask(void *) {
  int failures = 0;
  int64_t firstFailure = 0;
  for (;;) {
    usb_host_client_handle_events(client, 20);
    if (dev && gone) { close(); continue; }
    if (newAddr && !dev) {
      uint8_t a = newAddr;
      newAddr = 0;
      open(a);
      if (dev && broken && !gone && !isReady) powerCycle("the speaker did not start");
      continue;
    }
    if (reconnectWanted.exchange(false)) { powerCycle("requested"); continue; }
    if (streaming && !gone) {
      if (broken) {
        if (now() - firstFailure > 5000 * MS) { failures = 0; firstFailure = now(); }
        if (++failures <= 20) resume();
        if (broken && !gone) { failures = 0; powerCycle("the stream failed"); }
      } else if (now() - lastSent > 500 * MS) powerCycle("the stream stopped");
      continue;
    }
    // Something is plugged in, but the enumeration failed. The host library does not try again.
    if (!dev && PORT.prtconnsts) {
      usb_host_lib_info_t li = {};
      usb_host_lib_info(&li);
      if (!stuckSince) stuckSince = now();
      else if (now() - stuckSince > (li.num_devices ? 10000 : 3000) * MS) powerCycle("the device was not recognized");
    } else stuckSince = 0;
  }
}

#if CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
bool acceptDevice(const usb_device_desc_t *, uint8_t *configuration) { *configuration = 1; return true; }
#endif

struct Start { TaskHandle_t caller; esp_err_t result; };

void hostTask(void *arg) {
  usb_host_config_t host = {};
  host.intr_flags = ESP_INTR_FLAG_LOWMED;
#if CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
  host.enum_filter_cb = acceptDevice;
#endif
  auto *start = static_cast<Start *>(arg);
  esp_err_t e = usb_host_install(&host);           // here, so that the interrupt is on this core
  start->result = e;
  xTaskNotifyGive(start->caller);                  // *start is gone after this
  if (e != ESP_OK) vTaskDelete(nullptr);
  for (;;) {
    uint32_t flags;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
  }
}
}

extern "C" {

esp_err_t usb_speaker_start(const usb_speaker_config_t *c) {
  ESP_RETURN_ON_FALSE(!ringLock, ESP_ERR_INVALID_STATE, TAG, "already started");
  ESP_RETURN_ON_FALSE(c && c->sample_rate >= 8000 && c->sample_rate <= 96000 && (c->channels == 1 || c->channels == 2) &&
                      c->buffer_ms >= 20 && c->buffer_ms <= 5000 && c->core < portNUM_PROCESSORS &&
                      c->priority >= 1 && c->priority < configMAX_PRIORITIES - 1, ESP_ERR_INVALID_ARG, TAG, "invalid configuration");
  if (CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE <= 256)
    ESP_LOGW(TAG, "speakers with descriptors above 256 bytes will not work; raise CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE");
  cfg = *c;
  usb_speaker_set_volume(c->volume);
  ringFrames = uint64_t(cfg.sample_rate) * cfg.buffer_ms / 1000;
  const size_t bytes = ringFrames * cfg.channels * sizeof(int16_t);
  ring = static_cast<int16_t *>(heap_caps_malloc_prefer(bytes, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT));
  ESP_RETURN_ON_FALSE(ring, ESP_ERR_NO_MEM, TAG, "no memory for the buffer");
  ringLock = xSemaphoreCreateMutex();
  ESP_RETURN_ON_FALSE(ringLock, ESP_ERR_NO_MEM, TAG, "no memory");

  Start start = {xTaskGetCurrentTaskHandle(), ESP_OK};
  ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(hostTask, "usb_host", 4096, &start, cfg.priority + 1, nullptr, cfg.core),
                      ESP_ERR_NO_MEM, TAG, "no memory");
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  ESP_RETURN_ON_ERROR(start.result, TAG, "the USB host did not start");
  usb_host_client_config_t cc = {};
  cc.max_num_event_msg = 8;
  cc.async.client_event_callback = onClientEvent;
  ESP_RETURN_ON_ERROR(usb_host_client_register(&cc, &client), TAG, "no USB client");
  ESP_RETURN_ON_ERROR(usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 64, 0, &ctrl), TAG, "no memory");
  ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(speakerTask, "usb_speaker", 6144, nullptr, cfg.priority, nullptr, cfg.core),
                      ESP_ERR_NO_MEM, TAG, "no memory");
  return ESP_OK;
}

bool usb_speaker_ready(void) { return isReady; }

bool usb_speaker_wait_ready(uint32_t timeout_ms) {
  for (int64_t end = now() + timeout_ms * MS; !isReady; vTaskDelay(pdMS_TO_TICKS(10) + 1)) if (now() > end) return false;
  return true;
}

size_t usb_speaker_write(const int16_t *pcm, size_t frames, uint32_t timeout_ms) {
  const uint32_t session = sessions;
  size_t done = 0;
  for (int64_t end = now() + timeout_ms * MS; done < frames;) {
    size_t n = 0;
    if (!isReady || session != sessions) break;
    {
      RingGuard g;
      n = std::min<size_t>(frames - done, ringFrames - count);
      for (size_t left = n; left;) {
        const uint32_t to = (head + count) % ringFrames, run = std::min<size_t>(left, ringFrames - to);
        memcpy(ring + to * cfg.channels, pcm + done * cfg.channels, run * cfg.channels * sizeof *pcm);
        count += run; done += run; left -= run;
      }
    }
    if (n) { end = now() + timeout_ms * MS; continue; }
    if (now() >= end) break;
    vTaskDelay(pdMS_TO_TICKS(5) + 1);
  }
  return done;
}

void usb_speaker_discard(void) {
  if (!ringLock) return;
  RingGuard g;
  count = 0;
}

bool usb_speaker_wait_idle(uint32_t timeout_ms) {
  if (!ringLock) return true;
  for (int64_t end = now() + timeout_ms * MS;; vTaskDelay(pdMS_TO_TICKS(5) + 1)) {
    bool empty;
    { RingGuard g; empty = !count; }
    if (!isReady || (empty && now() - lastSound > (XFERS * PACKETS + 20) * MS)) return true;
    if (now() > end) return false;
  }
}

void usb_speaker_set_volume(int percent) { volume = std::clamp(percent, 0, 100); }
int usb_speaker_get_volume(void) { return volume; }
void usb_speaker_reconnect(void) { reconnectWanted = true; }

void usb_speaker_get_info(usb_speaker_info_t *i) {
  *i = {};
  i->attached = ringLock && PORT.prtconnsts;
  i->ready = isReady;
  i->stuck = isStuck;
  i->vid = deviceId >> 16;
  i->pid = deviceId & 0xFFFF;
  i->sample_rate = streamRate;
  i->channels = streamShape >> 8;
  i->bits = streamShape & 0xFF;
  i->sessions = sessions;
  i->errors = errors;
  i->bad_packets = badPackets;
  i->reconnects = cycles;
}
}
