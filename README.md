# esp-usb-speaker

ESP32-S3 / ESP32-P4 の USB 端子に USB スピーカーをつなぎ、PCM を再生する ESP-IDF 用ライブラリです。認識されない、途中で止まる、音が出ない、といった実際のスピーカーで起きた問題への対策を含みます。

[English](README.en.md)

```c
#include "usb_speaker.h"

const usb_speaker_config_t config = USB_SPEAKER_CONFIG_DEFAULT(24000, 1);   // 24 kHz モノラルを渡す
usb_speaker_start(&config);
usb_speaker_wait_ready(10000);
usb_speaker_write(pcm, frames, 1000);   // 空きができるまで待つ
usb_speaker_wait_idle(5000);            // 鳴り終わるまで待つ
```

## できること

- **形式を自動で選んで変換します。** 渡す PCM は 16 bit、8〜96 kHz、モノラルかステレオ。スピーカー側の 16/24/32 bit、各種レートに合わせます
- **いつ抜き差ししても構いません。** 外れると `usb_speaker_write()` が途中で戻り、挿し直すと自動で再開します
- **止まったら自分で直します。** 転送エラー、列挙の失敗、応答なしを見つけると、ストリームの再開か USB のつなぎ直しをします
- **音量はソフトウェアで変えます。** 音量調整のないスピーカーでも効きます

## 対策した問題

| 症状 | 原因 | 対策 |
|---|---|---|
| S3 をリセットするとスピーカーが見つからず、挿し直すまで戻らない | リセット直後は PHY が USB-Serial-JTAG につながり、D+ が引き上げられる。これを見て黙り込むスピーカーがある | ブートローダーで PHY を USB ホスト側に切り替える（eFuse は書き換えない） |
| 無音の間にスピーカーが外れる | データが途切れると切断する製品がある | 鳴らす音がないときも無音を送り続ける |
| 音量を最大にしたのに無音 | 音量の目盛りが製品ごとに違う。`1908:2220` は 0 dB でも 0x7FFF でも無音 | スピーカーが申告する最大値を使う |
| 設定を送ると応答しなくなる | `4C4A:4155` はレートと音量、ほかにチャンネルごとのミュートで固まる製品がある | 該当する要求を送らない |
| 記述子を正しく読めない | 記述子の中の合計長が誤っている製品がある | 合計長を使わず、実際の記述子をたどる |

## 使い方

ESP-IDF 5.5 が必要です。`main/idf_component.yml` に加えます。

```yaml
dependencies:
  esp-usb-speaker:
    git: https://github.com/kyoro/esp-usb-speaker.git
```

`sdkconfig.defaults` に加えます。

```ini
# シリアルのログがスピーカーの USB 端子を使わないようにする
CONFIG_ESP_CONSOLE_UART_DEFAULT=y
CONFIG_ESP_CONSOLE_SECONDARY_NONE=y
# スピーカーの記述子は既定の 256 バイトを超えることが多い
CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE=2048
# S3 で 192 バイトを超えるパケットを送れるようにする
CONFIG_USB_HOST_HW_BUFFER_BIAS_PERIODIC_OUT=y
```

### ESP32-S3

`bootloader_components/usb_speaker/CMakeLists.txt` を作り、次の 1 行を書きます。リセット後の認識に必要です。ないときは、ビルド時に警告が出ます。

```cmake
include("${CMAKE_CURRENT_LIST_DIR}/../../managed_components/esp-usb-speaker/bootloader/hook.cmake")
```

すでにビルドしたプロジェクトに加えたときは、`idf.py fullclean` をしてください。ブートローダーごと書き込みます（`idf.py flash` で書き込まれます）。

書き込み中は対策が働かないので、**書き込んだ直後だけはスピーカーの挿し直しが必要なことがあります。**

### サンプル

```sh
cd examples/tone
idf.py set-target esp32s3     # P4 は esp32p4
idf.py -p PORT flash monitor
```

3 秒ごとに小さなチャイムが鳴ります。関数の説明は [usb_speaker.h](include/usb_speaker.h) にあります。

## 配線

- **S3**: ネイティブ USB（D- は GPIO19、D+ は GPIO20）につなぎます。ログと書き込みには、もう一方の UART 側の端子を使います
- **P4**: High-Speed の USB ホスト端子（ESP32-P4-NANO では Type-A）につなぎます
- スピーカーには 5 V が必要です。S3 の開発ボードには、USB 端子に 5 V が出ていないものがあります。見つからないときは、まず電圧を確かめてください

## 制限

- USB Audio Class 1.0 専用です。UAC 2.0 だけの機器は使えません
- USB ハブ、録音、複数のスピーカー、ほかの USB 機器との同時使用には対応していません
- 非同期型スピーカーからの速度の調整要求（フィードバック）は使いません。長く鳴らし続けると、わずかなずれが途切れになる可能性があります
- Arduino と PlatformIO では確認していません

## 確認した環境

ESP-IDF 5.5.7 で、2026 年 12 月に実機で確かめました。

| ボード | スピーカー | リセット後の認識 | 抜き差し |
|---|---|---|---|
| ESP32-S3（rev 0.2、8 MB） | `0020:0b21`（48 kHz、2 ch、16 bit、同期型） | 40 回中 40 回、起動から約 1.15 秒 | 自動で再開 |
| ESP32-P4（rev 3.2） | `1908:2220`（48 kHz、2 ch、16 bit、アダプティブ型） | 24 回中 24 回、起動から約 0.7 秒 | 自動で再開 |

- S3 でリセット後に見つからなくなる問題は `1908:2220` で起きました。この対策は、ライブラリにする前のファームウェアで効果を確かめたものです。ライブラリ版の S3 とこのスピーカーの組み合わせは、まだ試していません
- `4C4A:4155` への対策は以前のプロジェクトから引き継いだもので、このライブラリでは試していません
- 24/32 bit のスピーカー、44.1 kHz のスピーカー、長時間の連続再生は実機で試していません

[MIT License](LICENSE)
