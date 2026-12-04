# StopWatch Token Monitor

A standalone, four-page Token Monitor display for the **M5Stack StopWatch C152**.
It uses the Hermes Gadget SDK's display, touch, Wi-Fi, power and simulator code
and can also be built with Hermes voice support. The two profiles share the
same dashboard and data format. This is a community project.

## Download v0.2.0

Save the standalone firmware ZIP and its `SHA256SUMS` file in the same
directory. The ZIP contains both flash images, a build receipt, license
notices, and a second manifest for the extracted files.
[Release notes](https://github.com/JerrySkywalker/m5stack-stopwatch-token-monitor/releases/tag/v0.2.0) ·
[Firmware ZIP](https://github.com/JerrySkywalker/m5stack-stopwatch-token-monitor/releases/download/v0.2.0/m5stack-stopwatch-token-monitor-v0.2.0.zip) ·
[SHA256SUMS](https://github.com/JerrySkywalker/m5stack-stopwatch-token-monitor/releases/download/v0.2.0/SHA256SUMS)

The dual-source firmware has a different partition layout from v0.2.0. Follow
the image selection and migration instructions in the prerelease notes.
[v0.3.0-rc.1](https://github.com/JerrySkywalker/m5stack-stopwatch-token-monitor/releases/tag/v0.3.0-rc.1)

Check the ZIP before extracting it. In Windows PowerShell, run these commands
from the download directory.

~~~powershell
$archive = '.\m5stack-stopwatch-token-monitor-v0.2.0.zip'
$expected, $filename = (Get-Content -LiteralPath .\SHA256SUMS -TotalCount 1) -split '\s+', 2
if ($filename -cne (Split-Path -Leaf $archive) -or
    $expected -notmatch '^[0-9a-fA-F]{64}$' -or
    (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $expected) {
    throw 'Firmware archive SHA-256 mismatch. Check that the ZIP and SHA256SUMS are from the same release.'
}
Expand-Archive -LiteralPath $archive -DestinationPath .\stopwatch-token-monitor-v0.2.0
~~~

On Linux, run `sha256sum -c SHA256SUMS`. On macOS, run
`shasum -a 256 -c SHA256SUMS`.

## Install over USB

Run the flash commands from the extracted firmware directory. Connect the C152
with a USB-C data cable, close any serial console and hold the red key until the
green LED blinks. Install `esptool==5.4.0`, then
use your actual serial port in place of `COM5`. Confirm `flash-id` reports an
ESP32-S3 with 16 MiB of flash and save a complete backup before writing.
[StopWatch hardware and USB instructions](https://github.com/Adolanium/hermes-gadget-sdk/blob/v0.6.0/docs/hardware.md#m5stack-stopwatch)

~~~text
python -m pip install esptool==5.4.0
python -m esptool --chip esp32s3 --port COM5 --before no-reset --after no-reset flash-id
python -m esptool --chip esp32s3 --port COM5 --before no-reset --after no-reset read-flash 0x0 0x1000000 stopwatch-before.bin
~~~

Check that the backup is 16,777,216 bytes. For an independent check, read it
again under a second filename and compare both SHA-256 values. Keep the backup
in a protected local directory because it contains the saved settings.

| Use case | Image | Flash offset |
| --- | --- | --- |
| First installation or clean reinstall | `stopwatch-token-monitor.bin` | `0x0` |
| Upgrade with the matching StopWatch partition layout | `stopwatch-token-monitor-app.bin` | The confirmed active application slot |

The complete image writes the bootloader, partition table and application.
It can overwrite saved Wi-Fi and Relay settings, so plan to provision them
after a clean install.

For a settings-preserving upgrade, compare the watch's partition table with the
v0.2.0 layout using the device or a verified backup. The v0.1.0 and v0.2.0
releases use the same layout. Its 2,304 KiB app slots are `ota_0` at `0x20000`
and `ota_1` at `0x260000`. Confirm the active slot using the loaded application
offset in the boot log or verified OTA selection. An app-only write to that
slot leaves the settings partition (`nvs` at `0x9000`) outside the write range.
A different layout requires a planned migration or a clean reinstall.
[Partition layout](firmware/partitions-stopwatch.csv)

For a first installation or clean reinstall, write and verify the complete image.

~~~text
python -m esptool --chip esp32s3 --port COM5 --before no-reset --after no-reset write-flash 0x0 stopwatch-token-monitor.bin
python -m esptool --chip esp32s3 --port COM5 --before no-reset --after no-reset verify-flash 0x0 stopwatch-token-monitor.bin
~~~

For an app-only upgrade, the example uses `0x20000` for a watch that boots
`ota_0`. If the watch boots `ota_1`, use `0x260000` in both commands.

~~~text
python -m esptool --chip esp32s3 --port COM5 --before no-reset --after no-reset write-flash 0x20000 stopwatch-token-monitor-app.bin
python -m esptool --chip esp32s3 --port COM5 --before no-reset --after no-reset verify-flash 0x20000 stopwatch-token-monitor-app.bin
~~~

After verification, release the red key and reconnect USB if the watch stays
in download mode. When the dashboard starts, join a 2.4 GHz Wi-Fi network
through the Gadget setup screen and configure the Relay below.

## Dashboard

Tap the menu icon at the top left of a dashboard page to open the main
menu. **Token Monitor** offers shortcuts to all four pages and **Resume**
reopens the current page at its previous position. **Settings** groups
language, Wi-Fi setup, brightness, volume and ambient display. **Hermes**
appears on the personal build with connection status and a link to its
settings. Hold the blue button to talk from the dashboard or the main menu
in the personal build. Waking or finishing a conversation returns to the
previous view.

点看板左上角的菜单图标进入「主菜单」。「Token Monitor」可直达四个看板页，
「继续看板」回到原来的位置。「设置」集中提供语言、Wi-Fi 配网、亮度、音量和
息屏显示。个人版还提供「Hermes」入口，可查看连接状态并进入 Hermes 设置。
个人版可从看板或主菜单长按蓝键说话。唤醒或结束对话后回到原来的界面。

| View | Contents |
| --- | --- |
| Overview | Today and month tokens and estimated USD cost, top tools or models |
| Quotas | Reported account windows, remaining percentages and reset countdowns |
| Trend | 7 or 30 days of tokens or estimated cost. Gaps indicate missing data |
| Devices | Per-device totals and freshness without exposing hostnames by default |

The outer ring starts off. In **Settings → Outer ring**, choose a provider
from the current quota snapshot or turn it off. The watch remembers the
provider and your **Short-term** or **Cycle** tab selection across restarts.
The ring appears on the dashboard as soon as a fresh snapshot has a quota
for that provider and tab. With no saved tab, it starts on **Short-term**,
or **Cycle** if the provider only has a fresh cycle quota. The ring shows
the lowest remaining percentage for that window. If the selected tab has
no fresh quota, the track stays gray and the header shows `--`.

Swipe horizontally to change views. Tap the body or swipe up to cycle the
current view's details. Tap the footer to refresh. Hold the title and
release to open the Hermes Gadget hardware settings. The standalone blue button refreshes and
the yellow button advances a page. In the personal profile the blue button
retains its Hermes push-to-talk behavior.

## Dashboard settings / 看板设置

Tap the title or gear to open the dashboard settings. **Language** switches
both the dashboard and the Hermes Gadget menus between English and Simplified
Chinese. The Language row in Hermes settings applies the same preference.
An upgrade carries over the watch's previous dashboard language. Both the
StopWatch firmware and the round simulator include the CJK font for Chinese
replies. Tap **Refresh interval**
to cycle through 30 seconds, 1 minute (default), 2 minutes, 5 minutes and
15 minutes. The watch remembers both settings after reboot. **Refresh now**
requests a fresh snapshot and returns to the current dashboard view.
The USB console's `factory-reset` also clears the saved dashboard settings
and relay provisioning on the next boot.

点按标题或齿轮进入设置。「语言」同时切换看板和 Hermes 的简体中文与英文，
也可以在 Hermes 设置里切换。升级会沿用原来的看板语言。点按「拉取间隔」
可在 30 秒、1 分钟（默认）、2 分钟、5 分钟和 15 分钟之间切换，重启后仍保留。
「立即刷新」会请求新的快照，并返回原来的页面。

在「设置 → 外圈」选择要绑定的服务商，也可以关闭外圈。看板收到新快照后，
外圈就会显示所选服务商在「短时／周期」标签下的最低剩余额度。服务商和手动
选定的标签会在重启后保留。尚未选过标签时，默认短时额度。如果服务商只有
有效的周期额度，外圈从周期开始显示。

### Ambient display / 息屏显示

Open **Settings → Ambient** to choose **Off**, **Always** or **USB only**.
Off keeps the existing screen timeout. Always enables the low-brightness
dashboard on USB and battery. USB only switches the screen off on battery
after the configured idle delay. Idle delay ranges from 10 seconds to
5 minutes, and display time ranges from 15 seconds to 15 minutes or
unlimited. The default is Off with a 30-second delay and unlimited display
time. Settings persist across restarts. Tap to wake and return to the same
page, quota tab, and position in the list.

在「设置 → 息屏显示」选择「关闭／常开／仅 USB 供电」。关闭沿用原来的屏幕
超时设置。常开在电池和 USB 供电时都可以低亮显示。仅 USB 供电时，拔线后
停止低亮显示。息屏延时可选 10 秒至 5 分钟，显示时长可选 15 秒至 15 分钟
或不限时。默认关闭，延时 30 秒，显示时长不限。设置会跨重启保存。点按屏幕
唤醒后回到原页面、额度标签和列表位置。

On firmware with the green LED control, **Monitor settings → Power LED**
toggles the indicator and saves the choice across restarts. The USB download
mode has a separate LED indication.

支持绿灯设置的固件可在「看板设置 → 电源绿灯」手动切换，重启后保留。
USB 下载模式有独立的灯光提示。

## Simulator and local verification

Run verification and firmware builds on your development machine. The local
checks below cover the native core tests and the round-screen integration test.

Install Python 3.12, CMake and a C++17 toolchain (Visual Studio C++ on Windows).
Tkinter is needed for the interactive window. Clone with
`git clone --recurse-submodules` or run `git submodule update --init --recursive`.

~~~sh
python tools/prepare.py
python -m pip install -e ./build/watch
hermes-gadget build-sim --test
python tools/check_local.py --output dist/screens
python tools/show_simulator.py
~~~

The headless test runs a synthetic authenticated Hub and the real adapter over
loopback, exercises all four pages and both languages with simulated touch,
checks settings persistence, failure and recovery, and verifies a local Gadget voice-state round trip from the
dashboard. It saves PNGs suitable for human or automated review. It uses
synthetic data and a local echo gateway.

## Build firmware

~~~sh
python -m pip install platformio==6.1.19
python tools/build_firmware.py
~~~

The build locks the Gadget SDK, ESP32 board environment and PlatformIO platform.
Use a short build path on Windows, for example
`python tools/build_firmware.py --build-dir C:/Dev/build/stopwatch/watch`.
The output contains a merged image (flash at `0x0`), an app-only image, license
notices and a SHA-256 receipt. The `--profile personal` switch builds the same
dashboard plus the upstream Hermes transport and audio behavior. On Windows,
WSL can run the firmware build in a Linux-native directory and write the
completed artifacts to a Windows path via `/mnt/c`.

The CJK builds use two 2304 KiB application slots. Use a fresh build directory
when moving from the old SDK configuration. An upgrade from the old partition
table needs a USB partition-table update in addition to the app. The address of
the NVS settings partition stays at `0x9000`.

Use your own built image when updating a customized device. Follow the same
backup and image selection steps. [Install over USB](#install-over-usb)

### Build and use the phone BLE data source

Use `--ble` with dedicated build and output directories to build a dual-source
image. Add `--profile personal` for the Hermes voice build. Each package includes
the combined image, app image, partition table and checksums in `receipt.json`.

~~~sh
python tools/build_firmware.py --ble --build-dir /tmp/stopwatch-ble-watch --out dist/ble-watch
~~~

Open **Token Monitor → Monitor settings → Data source** on the StopWatch. Choose
**Wi-Fi relay** to poll the configured HTTPS endpoint or **Phone BLE** to receive
snapshots. Choose **Pair phone**, then in Token Monitor Companion open
**设置 → StopWatch**, search and select this watch. Enter the six digits displayed
on the StopWatch in the Android pairing prompt. The source choice is saved, and
the dashboard marks the last valid data as cached after a disconnect. The phone
uses its configured Hub. Hermes voice continues to use the watch's Wi-Fi.

With **Phone BLE**, the list follows **设置 → Hub 采集设备** on the phone.
Enable **显示设备名称** in the phone's StopWatch settings to send real device
names to this paired watch. With **Wi-Fi relay**, open **Devices → Device
order** to save a separate order. This requires a Relay with stable device
IDs. The order is restored after reboot or when switching back from BLE.

The BLE build uses two 2,560 KiB OTA slots. The starts are `0x20000` for
`ota_0` and `0x2A0000` for `ota_1`. A watch with the older 2,304 KiB slots
needs a USB migration. Before migrating, independently read and compare two
complete 16 MiB backups and confirm the active OTA slot. On a watch confirmed to boot
`ota_0` under the old layout, write and verify the package's partition table at
`0x8000` and its app image at `0x20000`. Leave NVS and OTA selection untouched.
If the active slot is `ota_1` or unknown, plan the active-slot migration before
writing either image. The combined image includes the region containing device
settings. Keep the verified backup and old partition table for recovery.
[BLE partition layout](firmware/partitions-stopwatch-ble.csv)

[Companion snapshot protocol](https://github.com/JerrySkywalker/token-monitor-companion/blob/main/docs/embedded-snapshot-v1.md)

## Connect a Watch relay

`tools/watch_relay.py` reads the existing Javis603/token-monitor Node Hub.
The watch polls only `/watch/v1/snapshot`. The adapter projects a bounded,
read-only response. It aliases devices by default and excludes prompts,
email addresses and credentials.
It recognizes the Token Monitor v0.92.0 Hub contract. See
[the snapshot format](docs/snapshot.md).

Start with `python tools/watch_relay.py --fixture` for synthetic data. For real
data, set these variables in the adapter process environment.

| Variable | Value |
| --- | --- |
| `STOPWATCH_HUB_URL` | The Token Monitor Hub base URL reachable from the adapter |
| `TOKEN_MONITOR_SECRET` | The Hub secret, kept on the adapter host |
| `STOPWATCH_DEVICE_TOKEN` | A separate watch-only bearer token, also provisioned on the watch |
| `STOPWATCH_DEVICE_ID_KEY` | Optional. A persistent private value of at least 32 bytes for stable device IDs and the watch’s local device order |

Start the adapter on loopback.

~~~sh
python tools/watch_relay.py --host 127.0.0.1 --port 17322
~~~

Publish the snapshot route through your HTTPS reverse proxy with a certificate
the watch trusts. Forward the watch's `Authorization` header to the adapter.
This location can be added to the HTTPS server block for your Relay hostname.

~~~nginx
location = /watch/v1/snapshot {
    proxy_pass http://127.0.0.1:17322;
    proxy_set_header Authorization $http_authorization;
}
~~~

Pass `--show-device-names` to show the Hub hostnames in the authenticated
watch snapshot. A device with no hostname keeps its numbered label. Long names
may be shortened on the watch.

Set `STOPWATCH_DEVICE_ID_KEY` on the authenticated Relay to enable local device
ordering. Keep this key the same when the Relay restarts or the watch token
changes. The watch saves the order from **Devices → Device order** for the
configured Relay URL. In phone Bluetooth mode it displays the order received
from Companion.

Use the upstream Wi-Fi setup and a **USB console** at 115200 baud to provision
the watch. The `tm status` command reports configuration and HTTP state without
revealing the relay token.

~~~text
tm endpoint https://relay.example/watch/v1/snapshot
tm token YOUR_WATCH_ONLY_TOKEN
tm refresh
tm status
tm settings
tm language zh
tm interval 120
~~~

Use the full HTTPS snapshot URL and the same `STOPWATCH_DEVICE_TOKEN` as the
adapter. After `tm refresh`, check that `tm status` reports HTTP `200` and
`data: true`. An HTTP `401` calls for checking the watch token and the proxy's
`Authorization` forwarding.

For a local Wi-Fi demo with synthetic data, explicitly bind the fixture server
to your LAN address and use `tm lab http://192.168.1.23:17322/watch/v1/snapshot`.
Lab mode accepts private IPv4 addresses only and sends no device credential.
Use a trusted USB connection for provisioning. Keep tokens out of build flags,
source control and screenshots.

The firmware and simulator share the dashboard renderer. Physical touch,
Wi-Fi/TLS on the board, audio and power still need hardware acceptance.
Upstream code and graphics retain their respective license and attribution.
