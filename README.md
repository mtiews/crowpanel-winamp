# CrowPanel Player

**Turn a Teufel MYND into a standalone internet radio and music player - no smartphone needed.**

<p align="center">
  <img src="docs/img/mynd-side.jpg" alt="CrowPanel Player on top of a Teufel MYND, connected by one USB-C cable" width="720">
</p>

A Bluetooth speaker is great - until you have to unlock your phone, open an app and pair it
every time you just want some music. CrowPanel Player puts a 5" touch screen on top of the
speaker: tap a station or an album and it plays. No app, no account, no cloud.

## One cable, that's it

The panel and the MYND are connected with a **single USB-C cable**:

- the **MYND powers the panel** through the cable - no extra power supply,
- and at the same time the **panel uses the MYND as its USB sound card** - digital audio,
  no Bluetooth pairing, no analog cable.

Thanks to the MYND's battery the whole setup stays portable.

## Features

- 📻 **Internet radio** - find stations by country, genre or name in the free
  [radio-browser.info](https://www.radio-browser.info) directory, keep your favorites in your
  own list (reorder and delete on the device), MP3 and AAC/HE-AAC streams, live song titles
- 🎙️ **Podcasts** - top charts and search (Apple's podcast directory, no account), subscriptions
  stored as OPML on the SD card (import/export with podcast apps), newest 100 episodes per podcast
- 💾 **Music from the SD card** - browse folders, tap a track and the album plays in order
- 📊 **Retro look** - LED-style display, 24-band spectrum analyzer, scrolling titles; an own
  design inspired by classic desktop MP3 players; full screen display and spectrum after a
  while without touch during playback
- 🔊 **Plug and play audio** - sound goes to the USB speaker as soon as it is connected, and back
  to the board's own speaker output when it is removed; the speaker's volume and play/pause
  buttons control the player
- 🔋 **MYND extras over Bluetooth LE** - battery level on screen, USB audio status, the MYND's own
  volume set from the panel (see [Made for the Teufel MYND](#made-for-the-teufel-mynd))
- 📶 **Wi-Fi set up on the device** - network scan, on-screen keyboard, several known networks
- ⚙️ **Settings** - display brightness, full screen delay, MYND volume, device info (firmware,
  network, audio output, SD card)

<p align="center">
  <img src="docs/img/panel.jpg" alt="Player screen: LED display, spectrum analyzer and station list" width="49%">
  <img src="docs/img/mynd-front.jpg" alt="The panel on top of the MYND" width="41%">
</p>

## Made for the Teufel MYND

Besides playing through it, the panel talks to the MYND over **Bluetooth LE**, using the protocol
of Teufel's [open-source MYND app](https://github.com/teufelaudio/mynd-app). It finds the speaker
by itself - no pairing, no app:

- 🔋 **Battery level** in the display, also in the full screen view; turns amber below 15 %
- 🔌 **USB audio status**: the USB symbol is green while the MYND offers USB audio and amber when
  it does not (then replug the cable, see below)
- 🔊 **MYND volume from the panel**: the MYND has its own volume stage (the one in the app), and
  it pulls it down whenever USB audio starts - sound got quiet and you had to open the app. The
  panel now sets it to a fixed value (Settings > SPEAKER, default 50 %) on every connect and
  puts it back when the MYND changes it by itself. The panel's volume slider and the MYND's
  buttons then work below that level
- ⏯️ **MYND buttons** (volume, play/pause) control the player - this part runs over USB

<p align="center">
  <img src="docs/img/fullscreen.jpg" alt="Full screen view with MYND battery and USB status" width="49%">
  <img src="docs/img/settings-speaker.jpg" alt="Settings: MYND volume, battery and USB audio status" width="49%">
</p>

Known limits:

- **Switch the MYND on first, or replug the cable.** The MYND only enables USB audio when the
  cable is plugged in, not when it is switched on with the cable already attached. The panel cannot
  change that: its USB-C port has no way to signal a new connection (fixed CC resistors, no
  switchable VBUS), and switching the MYND's source to USB over Bluetooth is refused while USB is
  not up.
- The MYND reports "power adapter connected" (and the app shows it charging) while it powers the
  panel, even without a charger. The panel therefore shows no charging state.

The panel is a hobby project and not affiliated with Teufel.

## What you need

| Part | Notes |
|------|-------|
| [Elecrow CrowPanel Advanced 5" ESP32-P4](https://github.com/Elecrow-RD/-CrowPanel-Advanced-5inch-ESP32-P4-HMI-AI-Display-800x480-IPS-Touch-Screen) | Board version V1.0, 800x480 touch display |
| Teufel MYND | Tested speaker. Other USB speakers (USB Audio Class 1.0) should work too, but must power the USB connection themselves |
| USB-C to USB-C cable | MYND to the panel's native USB-C port (not the CH340 port) |
| microSD card | FAT32 (cards up to 32 GB come that way), for the station list and your music |

## Getting started

1. Build and flash the firmware (see [Build](#build)).
2. Copy your music to the SD card and insert it. On first start the player creates
   `radio.m3u` with a few default stations - edit it on a computer (see [Radio stations](#radio-stations)).
3. Connect the MYND, switch it on, tap the gear button and join your Wi-Fi.
4. Pick a station or an album. Enjoy. 🎶

---

# Technical details

Built with ESP-IDF 6.1 and LVGL 9; the UI is written in code. Roadmap and status: [PLAN.md](PLAN.md)

## Architecture

| Part | Role |
|------|------|
| ESP32-P4 | UI (LVGL), audio decoding (MP3, AAC), SD card, audio output (I2S or USB) |
| ESP32-C6 | Wi-Fi and Bluetooth LE co-processor via `esp_hosted` (radio streams; NimBLE runs on the P4, the C6 is the BLE controller) |
| Speakers | USB speaker (USB Audio Class 1.0, e.g. Teufel MYND), else the speakers wired to the board's output |

## Usage

### Radio stations

The RADIO tab shows your station list. Its toolbar:

- **FIND** searches [radio-browser.info](https://www.radio-browser.info) (free, no account): the
  most played stations in Germany, a genre, or a name (one word works best - the name must
  contain the text as typed). Tap a result to play it, **ADD** puts the playing one on your
  list. Only stations the player can play are shown (MP3/AAC, no HLS).
- **EDIT** adds up/down/delete buttons to each row (delete needs a second tap); **DONE** saves.

The list is stored as `radio.m3u` in the root of the SD card (extended M3U, UTF-8), so it can
also be edited on a computer; it is read at start-up. If it is missing, the player creates it
with a few default stations. Saving from the device rewrites the file (comments are dropped).

```
#EXTM3U
#EXTINF:-1,sunshine live
http://stream.sunshine-live.de/live/mp3-192
#EXTINF:-1,Deutschlandfunk
http://st01.sslstream.dlf.de/dlf/01/high/aac/stream.aac
```

- One `#EXTINF:-1,<name>` line, then the stream URL (`http://` or `https://`)
- A URL line without `#EXTINF` is accepted too; the URL is then shown as name
- Lines starting with `#` are comments; up to 200 stations
- Streams: MP3 and AAC/HE-AAC. Playlist links (`.m3u`/`.pls` URLs) are not resolved:
  use the direct stream URL (open the playlist link in a text editor or VLC to find it)
- No valid station in the file: the built-in defaults are used, the file is left unchanged

### Podcasts

The PODCAST tab shows your subscriptions, with the same toolbar as the RADIO tab:

- **FIND**: **TOP DE** (Apple's German podcast charts) or **SEARCH** by name or author, via
  Apple's free iTunes Search API (no account, about 20 requests per minute)
- Tapping a podcast loads its newest 100 episodes (date and title); tapping an episode plays it.
  **ADD** subscribes. Prev/next move to the newer/older episode; playback stops at the end of one
- **EDIT**: reorder and delete subscriptions, **DONE** saves

Subscriptions are stored in `podcasts.opml` in the root of the SD card - the format podcast apps
import and export, so a list from a phone app can be copied over. Limits: MP3 and AAC episodes only
(no M4A), no seeking and no resume yet.

### Music from the SD card

The SD tab is a folder browser: sub-folders first (amber), then the audio files (MP3, AAC, M4A,
WAV, FLAC, OGG), sorted by name with numbers compared by value (`2 - x` before `10 - x`).
Tapping a file plays the rest of its folder in that order and stops at the end; prev/next stay
in the folder. The top row goes back to the parent folder. The last opened folder is kept across
restarts. Up to 500 entries per folder are shown.

### USB speaker

Connect a USB speaker or sound card to the board's native USB-C port (not the CH340 port).
The board supplies no 5 V on that port: the device must power the connection itself (the MYND
does) or use an OTG adapter with power input. Hubs only work for High-Speed devices.
Sound switches to the USB speaker when it is plugged in and back to the board's speakers when
it is removed. Settings > About shows the current output.

Media keys on the speaker (USB HID consumer control, e.g. the MYND's buttons) are handled too:
volume up/down (repeats while held), mute, play/pause, next, previous, stop. They change the
panel's volume, not the speaker's own volume stage (the one in the MYND app - that one is set
over Bluetooth LE, see below).

### Teufel MYND over Bluetooth LE

`components/mynd_ble` scans for the MYND (Teufel's Bluetooth company ID `0x0ad2` in the
advertising data), connects without pairing and keeps reconnecting. The protocol comes from
Teufel's open-source app ([teufelaudio/mynd-app](https://github.com/teufelaudio/mynd-app),
`specs/mynd.txt`); what the panel uses, verified with MYND Bluetooth firmware 1.3.9:

| Item | Value |
|------|-------|
| Service | `00001100-d102-11e1-9b23-00025b00a5a5` |
| Commands (write) | characteristic `...1101...` |
| Answers and events (notify) | characteristic `...1102...` (enable its CCCD) |
| Packet | vendor `2c c2`, command (u16 big endian), payload |
| Answer | command with bit 15 set, status byte (0 = ok), data (big endian) |

| Command | Bytes | Answer |
|---------|-------|--------|
| Battery level | `03 02` | u16, percent |
| Volume get / set | `08 66` / `08 67 <0..100>` | u8, percent (the MYND rounds to its own steps) |
| Connected sources | `08 82` | bit mask: 1 = Bluetooth, 2 = USB, 4 = AUX |
| Register an event | `40 01 <id>` | then events arrive as `c0 03 <id> <data>` |

Events used: `8a` battery, `85` volume, `97` sources. Each event must be echoed back to the
speaker (same bytes, written without response). Send one command at a time; the panel waits for
the write to complete and pauses 150 ms. The battery is also polled every 60 s.

Observed: setting the source to USB (`08 81 00 02`) fails with status 6 while USB is not
connected, and `08 57` (power adapter) reads 1 while the MYND powers the panel.

BLE needs C6 co-processor firmware with Bluetooth over hosted HCI. The board ships with esp_hosted
2.3.0: BLE works with it too (the controller set-up call fails, the panel binds the stack anyway),
but the panel ran into watchdog resets and UI freezes with it. Update the C6 as below.

## C6 co-processor firmware

The Wi-Fi/Bluetooth chip runs its own firmware. `tools/c6_firmware` builds one that matches the
host's esp_hosted version (3.1.0, Wi-Fi + BLE over SDIO), with the partition layout of Elecrow's
official C6 update:

```sh
cd tools/c6_firmware
idf.py set-target esp32c6
idf.py build            # -> build/network_adapter.bin
```

To install it, copy `network_adapter.bin` to the SD card as `c6/network_adapter.bin` and restart
the panel. It writes the image to the C6 over the hosted link (OTA, about 10 s, the screen stays
dark), renames the file to `.done` (or `.failed`) and restarts. The log then shows
`esp-hosted fw versions: host=3.1.0 coprocessor=3.1.0 (match)`.

Emergency access, should the C6 ever not boot: test pads on the bottom of the V1.0 board, next to
the C6 module - P25 TXD0, P21 RXD0, P37 3V3, P31 GND, P36 IO9 (boot). Tie IO9 to GND, restart the
panel (it resets the C6 via GPIO 20) and flash with esptool through a 3.3 V USB-UART adapter.

## Build

Requires ESP-IDF 6.1 (target `esp32p4`). Easiest setup: VS Code with the Espressif ESP-IDF
extension (Express install).

```sh
idf.py set-target esp32p4
idf.py build
idf.py -p <PORT> flash monitor
```

The board connects via its UART USB-C port (CH340K serial chip).

## Layout

| Path | Content |
|------|---------|
| `components/board` | Board support: RGB display, GT911 touch, backlight via STC8 co-processor, I2S audio, SD card |
| `components/net` | Wi-Fi via the C6, known networks in NVS |
| `components/player` | Sources (file, HTTP/ICY), decoding, output routing, spectrum |
| `components/usb_audio` | USB host audio output (UAC 1.0), speaker media keys (HID) |
| `components/mynd_ble` | Teufel MYND over Bluetooth LE: battery, USB status, speaker volume (NimBLE via the C6) |
| `components/library` | SD card folder listing, natural sort order |
| `components/podcast` | Podcast directory (iTunes Search API, charts), streaming RSS parser, OPML subscriptions |
| `components/radio_dir` | Station search in the radio-browser.info directory (HTTPS, cJSON) |
| `components/ui` | LVGL player screen (radio and podcast tabs with search and edit mode, SD browser) and settings screen |
| `main` | Application entry, SD card mount, station list (`radio.m3u`), settings in NVS |
| `tools/idf-env.ps1` | Sets up an ESP-IDF shell outside VS Code (local install paths) |
| `tools/c6_firmware` | Firmware for the ESP32-C6 co-processor (esp_hosted 3.1.0, Wi-Fi + BLE), installed from the SD card |

## Links

- [Elecrow GitHub: CrowPanel Advanced 5" ESP32-P4](https://github.com/Elecrow-RD/-CrowPanel-Advanced-5inch-ESP32-P4-HMI-AI-Display-800x480-IPS-Touch-Screen)
  (ESP-IDF examples under `example/V1.0/idf-code`, schematics under `Eagle_SCH&PCB`)

## Third-party assets

- Font **VT323** by The VT323 Project Authors, SIL Open Font License 1.1
  (`components/ui/fonts/VT323-OFL.txt`). Embedded as TTF and rendered at runtime by LVGL's TinyTTF.
