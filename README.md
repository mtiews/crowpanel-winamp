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
| ESP32-P4 | UI (LVGL), audio decoding (MP3, AAC), SD card, I2S output |
| ESP32-C6 | Wi-Fi co-processor via `esp_hosted` (radio streams, Spotify) |
| Speakers | Connected to the board's speaker output (I2S, no codec, simple amp) |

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
| `components/board` | Board support: RGB display, GT911 touch, backlight via STC8 co-processor, LVGL port |
| `main` | Application entry |
| `tools/idf-env.ps1` | Sets up an ESP-IDF shell outside VS Code (local install paths) |

## Links

- [Elecrow GitHub: CrowPanel Advanced 5" ESP32-P4](https://github.com/Elecrow-RD/-CrowPanel-Advanced-5inch-ESP32-P4-HMI-AI-Display-800x480-IPS-Touch-Screen)
  (ESP-IDF examples under `example/V1.0/idf-code`, schematics under `Eagle_SCH&PCB`)

## Third-party assets

- Font **VT323** by The VT323 Project Authors, SIL Open Font License 1.1
  (`components/ui/fonts/VT323-OFL.txt`). Embedded as TTF and rendered at runtime by LVGL's TinyTTF.
