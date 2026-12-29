# CLAUDE.md

Retro-style touch music player (inspired by classic desktop MP3 players) for the
Elecrow CrowPanel Advanced 5" ESP32-P4. Built with ESP-IDF 6.1 and LVGL 9, UI written in code.
Project overview: [README.md](README.md). Roadmap and status table: [PLAN.md](PLAN.md) -
update the table there when a step changes state.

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
| Audio out | I2S std mode, no codec: LRCLK 21, BCLK 22, DATA 23. Simple amp; Elecrow example plays WAV only. Speakers are wired directly to the board |
| SD card | SDMMC slot 0, 1-bit only (D1..D3 pins are used by display/touch): CLK 43, CMD 44, D0 39 |
| Wi-Fi/BLE | ESP32-C6 co-processor, esp_hosted over SDIO slot 1, 4-bit, 40 MHz: CMD 54, CLK 53, D0..D3 52/51/50/49, C6 reset GPIO 20. C6 shipped with esp_hosted 2.3.0; updated to our own 3.1.0 build (`tools/c6_firmware`, Wi-Fi + BLE) via SD card OTA, versions match. Emergency UART pads on the board's bottom: P25 TXD0, P21 RXD0, P31 GND, P36 IO9 |
| USB 2.0 | Native port J16 (V1.0 schematic): CC1/CC2 fixed 5.1k Rd (sink only, no PD/CC controller), VBUS input-only via Schottky diodes (board cannot supply 5 V), D+/D- via 22R straight to the P4. Nothing on the port is software controllable |
| Serial | CH340K; the COM port changes on reconnect (was COM9, now COM12) - check before flashing |

Colors: RGB565 without byte swap is correct, data pin order verified with a per-bit test pattern.
The panel's response is steep and uneven: low values look far too bright and low red is weak, so
mid grays (0x383838 and up) appear light cyan. Use neutral grays <= ~0x18 with a little extra red.

## Build, flash, monitor

- In VS Code: ESP-IDF extension, target esp32p4, port COM12 (may change).
- From a shell (Claude): the stock `export.ps1` fails with the EIM tool layout. Use
  `. .\tools\idf-env.ps1` in PowerShell, then `idf.py build` / `idf.py -p COM12 flash`.
  Git Bash/MSYS is rejected by idf.py - use PowerShell.
- COM port busy ("Zugriff verweigert"): usually leftover VS Code `idf_monitor` processes.
  Ask Marcel before killing processes Claude did not start.
- `esp_audio_codec` is pinned to ~2.5.0: 2.6+ requires P4 chip rev >= 3.0 and fails the build.
- Wi-Fi: known networks live in NVS (managed in the UI). The C6 also stores and auto-joins the last
  network in its own flash; `net_init()` cancels that so only our list decides.
- Wi-Fi credentials seed: `main/wifi_secrets.h` (git-ignored, template `wifi_secrets.h.example`). Never read,
  print or commit it. `main.c` includes it via `__has_include`, which ninja does not track: after
  creating or deleting the file, touch `main/main.c`.
- After changing `sdkconfig.defaults`, delete `sdkconfig` so it gets regenerated.

## Code layout and conventions

- `components/board` - hardware only (display, touch, backlight, audio out, SD card).
- `components/net` - Wi-Fi via the C6; `components/player` - decoding, playback, spectrum.
  No UI code in here.
- `components/ui` - LVGL player screen; uses only the public player API. Also provides LVGL's
  allocator (`lv_mem_psram.c`, `CONFIG_LV_USE_CUSTOM_MALLOC`), hence `WHOLE_ARCHIVE`.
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
