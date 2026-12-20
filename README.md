# CrowPanel Player

A retro-style touch music player for the Elecrow CrowPanel Advanced 5" (ESP32-P4 + ESP32-C6),
built with ESP-IDF 6.1 and LVGL 9.

Planned sources: internet radio, SD card, later Spotify Connect.

## Build

Requires ESP-IDF 6.1 (target `esp32p4`).

```sh
idf.py set-target esp32p4
idf.py build
idf.py -p <PORT> flash monitor
```

## Layout

| Path | Content |
|------|---------|
| `components/board` | Board support: RGB display, GT911 touch, backlight via STC8 co-processor, LVGL port |
| `main` | Application entry |
| `tools/idf-env.ps1` | Sets up an ESP-IDF shell outside VS Code (local install paths) |
