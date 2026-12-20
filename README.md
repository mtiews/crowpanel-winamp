# CrowPanel Player

A retro-style touch music player (inspired by classic desktop MP3 players) for the
Elecrow CrowPanel Advanced 5" (ESP32-P4 + ESP32-C6), built with ESP-IDF 6.1 and LVGL 9.

Roadmap and status: [PLAN.md](PLAN.md)

## Goals

- Touch UI in an own retro design: LED-style display, spectrum analyzer, playlist
- **Sources:** internet radio, SD card, later Spotify Connect via cspot (needs Premium)
- **Output:** the Bluetooth speaker, connected via USB audio or Bluetooth (main goal);
  speakers wired directly to the board serve as test output until then

## Architecture

| Part | Role |
|------|------|
| ESP32-P4 | UI (LVGL), audio decoding (MP3, AAC), SD card, audio output (I2S or USB) |
| ESP32-C6 | Wi-Fi co-processor via `esp_hosted` (radio streams, Spotify) |
| Speakers | USB speaker (USB Audio Class 1.0, e.g. Teufel MYND), else the speakers wired to the board's output |

## Usage

### Radio stations

The station list is the file `radio.m3u` in the root of the SD card (extended M3U, UTF-8).
If it is missing, the player creates it with the built-in default stations at start-up.
Edit it on a computer; it is read at start-up.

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
| `components/usb_audio` | USB host audio output (UAC 1.0) |
| `components/library` | SD card folder listing, natural sort order |
| `components/ui` | LVGL player screen and settings screen |
| `main` | Application entry, SD library scan, station list (`radio.m3u`) |
| `tools/idf-env.ps1` | Sets up an ESP-IDF shell outside VS Code (local install paths) |

## Links

- [Elecrow GitHub: CrowPanel Advanced 5" ESP32-P4](https://github.com/Elecrow-RD/-CrowPanel-Advanced-5inch-ESP32-P4-HMI-AI-Display-800x480-IPS-Touch-Screen)
  (ESP-IDF examples under `example/V1.0/idf-code`, schematics under `Eagle_SCH&PCB`)

## Third-party assets

- Font **VT323** by The VT323 Project Authors, SIL Open Font License 1.1
  (`components/ui/fonts/VT323-OFL.txt`). Embedded as TTF and rendered at runtime by LVGL's TinyTTF.
