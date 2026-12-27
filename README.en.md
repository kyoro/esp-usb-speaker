# esp-usb-speaker

An ESP-IDF component that plays PCM on a USB speaker connected to the USB port of an ESP32-S3 or ESP32-P4. It works around problems met with real speakers: not being found, stopping, or staying silent.

[日本語](README.md)

```c
#include "usb_speaker.h"

const usb_speaker_config_t config = USB_SPEAKER_CONFIG_DEFAULT(24000, 1);   // you give 24 kHz mono
usb_speaker_start(&config);
usb_speaker_wait_ready(10000);
usb_speaker_write(pcm, frames, 1000);   // waits for room
usb_speaker_wait_idle(5000);            // waits until it has been played
```

## Features

- **Picks a format and converts.** You give 16-bit PCM, 8 to 96 kHz, mono or stereo; the speaker may want 16, 24 or 32 bit at another rate
- **Plug and unplug at any time.** `usb_speaker_write()` returns early when the speaker goes away
- **Recovers by itself.** Failed transfers, failed enumeration and missing answers restart the stream or reconnect the port
- **Software volume**, which also works on speakers without a volume control

## Problems it handles

| Symptom | Cause | What it does |
|---|---|---|
| After a reset of the S3 the speaker is not found until it is replugged | The PHY starts out connected to USB-Serial-JTAG, which pulls D+ up. Some speakers then go quiet | Gives the PHY to the USB host in the bootloader, without touching eFuses |
| The speaker detaches during silence | Some do when the data stops | Sends silence all the time |
| Silent at full volume | Volume scales differ. `1908:2220` is silent at both 0 dB and 0x7FFF | Uses the maximum the speaker reports |
| The speaker hangs after a request | `4C4A:4155` on rate and volume requests, others on the mute of single channels | Does not send them |
| Descriptors cannot be read | Wrong total lengths inside them | Walks the descriptors instead |

## Usage

Requires ESP-IDF 5.5. In `main/idf_component.yml`:

```yaml
dependencies:
  esp-usb-speaker:
    git: https://github.com/kyoro/esp-usb-speaker.git
```

In `sdkconfig.defaults`:

```ini
CONFIG_ESP_CONSOLE_UART_DEFAULT=y
CONFIG_ESP_CONSOLE_SECONDARY_NONE=y
CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE=2048
CONFIG_USB_HOST_HW_BUFFER_BIAS_PERIODIC_OUT=y
```

### ESP32-S3

Create `bootloader_components/usb_speaker/CMakeLists.txt` with this line. It is needed to find some speakers after a reset, and the build warns if it is missing.

```cmake
include("${CMAKE_CURRENT_LIST_DIR}/../../managed_components/esp-usb-speaker/bootloader/hook.cmake")
```

Run `idf.py fullclean` if the project was built before, and flash the bootloader too, as `idf.py flash` does. The hook does not run while flashing, so **the speaker may need replugging right after you flash.**

### Example

`examples/tone` plays a soft chime every three seconds. The functions are described in [usb_speaker.h](include/usb_speaker.h).

## Wiring

- **S3**: the native USB port (D- GPIO19, D+ GPIO20). Use the UART port for logs and flashing
- **P4**: the High-Speed USB host port (Type-A on the ESP32-P4-NANO)
- The speaker needs 5 V, which some S3 boards do not supply on their USB port. Check this first if nothing is found

## Limits

- USB Audio Class 1.0 only
- No hubs, recording, several speakers, or other USB devices at the same time
- The feedback of asynchronous speakers is ignored, so playing for long may cause rare dropouts
- Not tried with Arduino or PlatformIO

## Tested with

Checked on hardware in December 2026 with ESP-IDF 5.5.7.

| Board | Speaker | Found after a reset | Unplug and replug |
|---|---|---|---|
| ESP32-S3 (rev 0.2, 8 MB) | `0020:0b21` (48 kHz, 2 ch, 16 bit, synchronous) | 40 of 40, about 1.15 s after boot | resumes by itself |
| ESP32-P4 (rev 3.2) | `1908:2220` (48 kHz, 2 ch, 16 bit, adaptive) | 24 of 24, about 0.7 s after boot | resumes by itself |

- The speaker lost after a reset of the S3 was `1908:2220`. The fix was proven in the firmware this library was taken from; the library itself has not been tried with that speaker on the S3
- The workaround for `4C4A:4155` comes from an earlier project and has not been tried with this library
- Not tried on hardware: 24/32 bit speakers, 44.1 kHz speakers, playing for hours

[MIT License](LICENSE)
