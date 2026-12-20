# CLAUDE.md

Retro-style touch music player (inspired by classic desktop MP3 players) for the
Elecrow CrowPanel Advanced 5" ESP32-P4. Built with ESP-IDF 6.1 and LVGL 9, UI written in code.
Background, goals and the original plan: [PROJECT_DESCRIPTION.md](PROJECT_DESCRIPTION.md) (German).

## Status

| # | Step | State |
|---|------|-------|
| 1 | ESP-IDF set up, hello_world flashed | done |
| 2 | Display, touch, backlight working (`components/board`) | done |
| 3 | Wi-Fi via ESP32-C6 (`esp_hosted` + `esp_wifi_remote`) | next, highest risk |
| 4 | Audio pipeline: WAV from SD -> MP3 from SD -> internet radio | open |
| 5 | Player UI in retro style | open |
| 6 | Speaker output: USB audio (UAC host) test, else Bluetooth via extra ESP32 | open |
| 7 | Spotify via cspot | open, verify it still works first |

Update this table when a step changes state.

## Hardware (V1.0 board, verified on device)

Source of truth: Elecrow's ESP-IDF examples
(github.com/Elecrow-RD/-CrowPanel-Advanced-5inch-ESP32-P4-HMI-AI-Display-800x480-IPS-Touch-Screen,
`example/V1.0/idf-code`). The Elecrow wiki is incomplete and partly contradicts the code.

| Part | Details |
|------|---------|
| SoC | ESP32-P4 rev v1.x (`CONFIG_ESP32P4_SELECTS_REV_LESS_V3`), 360 MHz |
| Memory | 16 MB flash, 32 MB hex PSRAM @ 200 MHz |
| Display | 800x480, 16-bit RGB parallel (not MIPI-DSI), 18 MHz PCLK, 2 frame buffers in PSRAM |
| Display pins | HSYNC 40, VSYNC 41, DE 2, PCLK 3, B 8/7/6/5/4, G 14/13/12/11/10/9, R 19/18/17/16/15 |
| I2C bus | port 0, SDA 45, SCL 46, 400 kHz, shared by touch and STC8 |
| Touch | GT911, INT 42, RST 36, address 0x5D (fallback 0x14) |
| STC8H1K co-processor | I2C 0x2F. Reg 0x20 = backlight PWM 0..100. Also battery info (0x00), GPIO in (0x10) / out (0x18): out 0 = touch RST, 1 = camera RST, 2 = audio amp enable, 3 = LCD backlight power |
| Audio out | I2S std mode, no codec: LRCLK 21, BCLK 22, DATA 23. Simple amp; Elecrow example plays WAV only |
| SD card | see Elecrow Lesson08/Lesson12 `bsp_sd` |
| Wi-Fi/BLE | ESP32-C6 co-processor via `esp_hosted`. Elecrow uses esp_hosted ~2.7 on IDF 5.5; IDF 6.1 likely needs a newer esp_hosted and a matching C6 firmware update (Elecrow ships a P4-hosted OTA tool for the C6) |
| USB 2.0 | Elecrow only shows device mode (HID). Whether the port supplies 5 V VBUS in host mode is unverified - check the schematic in the Elecrow repo (`Eagle_SCH&PCB`) |
| Serial | CH340K on COM9 |

Colors: RGB565 without byte swap is correct (verified).

## Build, flash, monitor

- In VS Code: ESP-IDF extension, target esp32p4, port COM9.
- From a shell (Claude): the stock `export.ps1` fails with the EIM tool layout. Use
  `. .\tools\idf-env.ps1` in PowerShell, then `idf.py build` / `idf.py -p COM9 flash`.
  Git Bash/MSYS is rejected by idf.py - use PowerShell.
- COM9 busy ("Zugriff verweigert"): usually leftover VS Code `idf_monitor` processes.
  Ask Marcel before killing processes Claude did not start.
- After changing `sdkconfig.defaults`, delete `sdkconfig` so it gets regenerated.

## Code layout and conventions

- `components/board` - hardware only (display, touch, backlight, later audio/SD/Wi-Fi bring-up).
  No UI code in here.
- `main` - app startup. Player logic and UI get their own components as they grow
  (e.g. `components/player`, `components/ui`); keep audio logic independent of the UI so the
  look can be replaced.
- LVGL runs in the esp_lvgl_port task. Calls from other tasks must be wrapped in
  `lvgl_port_lock()` / `lvgl_port_unlock()`.
- Components come from the ESP component registry via `idf_component.yml`; `dependencies.lock`
  is committed, `managed_components/` is not.
- Code, comments, commits and docs in English. No AI attribution in commits or PRs.

## Design constraint

Own retro design only (LED-style display, spectrum analyzer, playlist). Do not use original
Winamp skins, logos, name or other third-party artwork.
