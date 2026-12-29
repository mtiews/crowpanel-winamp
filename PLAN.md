# Plan

Project overview: [README.md](README.md)

## Status

| # | Step | State |
|---|------|-------|
| 1 | ESP-IDF set up, hello_world flashed | done |
| 2 | Display, touch, backlight working (`components/board`) | done |
| 3 | Audio output on the directly connected speakers | done |
| 4 | Audio pipeline from SD card: WAV -> MP3 | done |
| 5 | Wi-Fi via ESP32-C6 (`esp_hosted` + `esp_wifi_remote`) | done |
| 6 | Internet radio (MP3/AAC streams) | done (station list in `radio.m3u` on the SD card) |
| 7 | Player UI in retro style | in progress: first version on device |
| 8 | External speaker: USB audio (UAC host), else Bluetooth via extra ESP32 | done: USB audio with the MYND, media keys; Bluetooth not needed so far |
| 9 | Streaming services (Spotify, SoundCloud) | deferred (Dec 2026) |
| 10 | Podcasts (directory, RSS, subscriptions) | first version on device: browse, subscribe, play |
| 11 | MYND over Bluetooth LE (battery, USB status, speaker volume) | done |

Update this table when a step changes state.

## Steps

### 3. Audio output on the built-in speaker output

Speakers are wired directly to the board, so audio can be tested without any external device.

- I2S std mode, no codec: LRCLK 21, BCLK 22, DATA 23
- Enable the amp via STC8 GPIO out 2 before playing
- Sine tone test works (`board_audio` in `components/board`, test in `main`). The amp is quiet:
  25 % full scale was barely audible, so the player needs enough software gain
- Reference: Elecrow WAV example in `example/V1.0/idf-code`

### 4. Audio pipeline from SD card

- SD card: SDMMC slot 0, 1-bit, mounted at `/sdcard` (`board_sd`)
- `components/player`: `esp_audio_codec` simple decoder (MP3, WAV, AAC, M4A, FLAC, OGG), own task,
  volume with extra gain. Verified with 48 kHz stereo MP3s from subfolders
- Test app in `main` plays all audio files on the card in order

### 5. Wi-Fi via ESP32-C6

- `components/net`: esp_hosted 3.1 + esp_wifi_remote 1.6, SDIO slot 1, 4-bit, 40 MHz
- Scan works. The C6 shipped with esp_hosted firmware 2.3.0; the 3.x host ran it in compatibility
  mode ("major version mismatch - OTA coprocessor from host"). Updated to 3.1.0 on 2026-12-29
- Station connect works (credentials in git-ignored `main/wifi_secrets.h`, auto-reconnect)
- C6 firmware 2.3.0 quirks (workarounds still in place, not re-checked with 3.1.0): the first connect after switching networks usually drops with
  reason 8 (ASSOC_LEAVE), the second attempt works, so a user-picked network is tried up to
  3 times. The STA config is set twice per connect (first one after a change was not applied
  reliably)
- Done: C6 firmware update via host OTA (`net_coprocessor_update`, image `c6/network_adapter.bin`
  on the SD card, built from `tools/c6_firmware` = esp_hosted 3.1.0 Wi-Fi + BLE). Worked on the
  first complete image; the C6 bootloader from the factory firmware boots the IDF 6.1 app.
  Emergency UART access: test pads on the board's bottom (README, "C6 co-processor firmware")
- Credentials are managed on the touchscreen (step 7)

### 6. Internet radio

- `player_play()` accepts http(s) URLs: fetch task -> 256 KB PSRAM stream buffer -> decoder,
  64 KB prebuffer, redirects followed, format from Content-Type
- Verified: sunshine live MP3 192 kbit/s, no dropouts over 60 s
- Live streams reconnect automatically (backoff 1..10 s); verified with a forced Wi-Fi drop of
  ~7 s, the buffer bridged it without a gap. Underrun -> full rebuffer instead of stuttering
- ICY metadata: station name (`icy-name`) and `StreamTitle`, Latin-1 converted to UTF-8,
  `player_get_meta()` + `PLAYER_EVENT_META`. Note: sunshine live sends no song titles
- HE-AAC (AAC+) enabled; verified with sunshine live `live/aac-64` (44.1 kHz stereo).
  More tested AAC streams: Radio BOB `streams.radiobob.de/bob-live/aac-64/mediaplayer`,
  Deutschlandfunk `st01.sslstream.dlf.de/dlf/01/high/aac/stream.aac` (headers checked only)
- Station list: `radio.m3u` in the SD card root (see README), created from the built-in
  defaults when missing

### 7. Player UI

- LVGL, UI in code, own retro design (LED display, spectrum analyzer, playlist)
- First version (`components/ui`): LCD panel (state, time, codec/rate, scrolling title),
  24-band LED spectrum analyzer (own 2048-point FFT in `player/spectrum.c`, so the bass bands get their own bins), transport buttons
  (prev/play/pause/stop/next), volume slider, tabs for radio stations and SD tracks.
  SD tracks continue with the next one at the end. LVGL memory comes from PSRAM
- Layout v2: display/spectrum/controls left, full-height playlist right (after first feedback)
- SD tab as folder browser (`components/library`): one folder at a time, natural sort, a tapped
  file plays the rest of its folder, last folder in NVS. Replaces the full-card scan at start-up
- RADIO tab toolbar: FIND searches radio-browser.info (`components/radio_dir`: top DE, genre, name;
  MP3/AAC only, no HLS; plays are reported back as clicks), ADD appends to `radio.m3u`; EDIT
  reorders/deletes, DONE rewrites `radio.m3u` (temp file, then replace). Name search is a plain
  substring match. Note: `url_resolved` can carry session tokens (streamabc) that may expire
- Text font VT323 (OFL) via TinyTTF, covers Latin-1 (umlauts, ß) plus typographic quotes
- Settings screen (gear button, or tap the Wi-Fi icon), kept off the player screen: menu left,
  page right. Sections: Wi-Fi, Display (brightness, full screen delay 10-120 s or off, stored in NVS `app`), About (firmware,
  chip, C6 firmware, network, SD card, free RAM, uptime). New sections: `ui_settings.c`
- Wi-Fi page: status, scan list, connect dialog with on-screen keyboard, forget. Up to 8 known
  networks in NVS (`net` namespace); at start and after a drop the strongest known one is joined.
  `wifi_secrets.h` only seeds the list. Note: passwords are stored unencrypted in NVS
- Open: polish after feedback
- No original Winamp skins, logos, name or other third-party artwork

### 8. External speaker

One of the main goals: play through the Bluetooth speaker. The directly connected speakers are
only the test output until then.

**Option A: USB audio - works**

- `components/usb_audio` with `espressif/usb_host_uac` 1.5 (UAC 1.0 only). Teufel MYND:
  UAC 1.0, 48 kHz, 16 bit stereo; 44.1 kHz sources are resampled (linear)
- The board's native USB-C port has no VBUS output (diodes into the board, schematic V1.0).
  The MYND powers the link itself, so a plain USB-C cable works. Hubs: no split transactions
  in the host driver, so Full-Speed speakers behind a High-Speed hub fail
- Output routing in the player: USB speaker when connected, else I2S; hot-plug both ways.
  Device volume is set to 100 %, loudness via the player gain; the MYND's own volume
  (buttons/app) is a separate stage
- Closed (not seen since the USB host moved to core 1): the UI froze (taskLVGL waiting for the LCD VSYNC forever) shortly after USB
  reconnects. USB host and its interrupt now run on core 1, away from the display on core 0;
  under test. A UI stall watchdog in `main.c` logs task states, plus a diagnostics line every 10 s
- Closed (not seen since the stream stays open): the MYND link dropped every few minutes (root port reset)
- Fixed: the MYND's own volume (the one in its app) fell to 0 now and then. Trigger: stopping and
  restarting the USB stream (alt setting 0 -> 1), which happened per track and on 44.1/48 kHz
  changes. Now the stream is started once per connection and never stopped (no data = no
  packets), rate changes only retune the resampler, volume/mute are sent once. The app volume is
  a separate stage: the USB volume stays at 0 dB whatever the app does, so it cannot be read or
  restored over USB. Since step 11 it is set over Bluetooth LE: the MYND still drops it when USB
  audio starts (to 0, then back to about its old value), and the panel restores it
- Done: the MYND's buttons work while the panel plays. In USB mode they only send HID consumer
  control reports (volume up/down, play/pause), handled via `usb_host_hid` in
  `components/usb_audio/usb_keys.c`. They change the panel volume; the app volume stays as is
- Known limit: switching the MYND on while the cable is already plugged in does not bring up its
  USB audio; the cable has to be replugged. On a PC power off/on works, because the PC supplies
  VBUS. With the panel the MYND is the power source and only enables USB data on cable attach.
  Power cycling the root port does not help, and the board's USB-C port (fixed 5.1k Rd, VBUS
  input-only, no switch) offers nothing to simulate a replug

**Option B: Bluetooth via extra ESP32** (not needed: USB audio works)

Classic Bluetooth (A2DP) needs an original ESP32. The board's radio module slot does not help
(Elecrow only offers ESP32-H2, nRF24, LoRa, Wi-Fi HaLow).

- [ ] ESP32 DevKitC or board with **ESP32-WROOM-32** (no S3, C3 or C6)
- [ ] Dupont wires (female-female) for I2S to the GPIO header

### 9. Streaming services (deferred)

Checked in Dec 2026, not worth it for now:

- Spotify: cspot (unofficial Spotify Connect) is against Spotify's terms, and Spotify refuses audio
  keys to such clients (cspot issue #181, Dec 2026): tracks show up but stay silent. The Web API
  (dev mode: owner needs Premium, max. 5 users) can list playlists but not play audio.
  Workaround: phone via Bluetooth straight to the speaker.
- SoundCloud: API apps only with an Artist Pro subscription (since May 2026), streams are AAC HLS
  only. Would need an HLS client, an OAuth login without a browser on the device and a new tab.
- Simpler alternative if network music is wanted: a Subsonic-compatible server (e.g. Navidrome),
  plain REST API with playlists/favorites and direct MP3 streams.

### 10. Podcasts

- Directory: Apple's iTunes Search API and podcast charts (no key; Podcast Index needs a key and a
  secret, which a public firmware cannot hide). Charts carry only ids, one lookup call adds the feeds
- Feeds are parsed while they download (window buffer, complete `<item>` elements), and the download
  stops after 100 episodes: long-running feeds reach several MB
- Subscriptions in `podcasts.opml` on the SD card
- Episode URLs carry tracking redirects and can be long: player path limit raised to 512
- Open: resume position and seeking (needs HTTP Range in the HTTP source), played markers,
  M4A episodes (MP4 container), faster start (episodes often begin with a large ID3 tag/cover)

### 11. MYND over Bluetooth LE

The MYND app's protocol is open source (github.com/teufelaudio/mynd-app, `specs/mynd.txt`).
Details of what the panel uses: README, "Teufel MYND over Bluetooth LE".

- `components/mynd_ble`: NimBLE host on the P4, BLE controller on the C6 via esp_hosted HCI
  (`CONFIG_ESP_HOSTED_HOST_FEAT_BT`). C6 firmware 2.3.0 had no controller set-up RPC (500 ms
  wait, then the stack is bound without it); 3.1.0 has it
- Seen with C6 firmware 2.3.0 and BLE running: once a UI freeze of ~2 min (esp_timer seemed to
  jump ahead, all esp_timer alarms waited), once an interrupt watchdog reset in the esp_hosted
  SDIO write task. Led to the C6 update. Diagnostics stay in place: `main` compares esp_timer
  with the FreeRTOS tick and logs clock jumps; a UI refresh time in the future kicks esp_timer
- No pairing needed. Scan at a low duty cycle (20 ms every 160 ms) to leave air time to Wi-Fi
- Done: battery in the display and the full screen view, USB audio status (green/amber), MYND
  volume in Settings > SPEAKER (default 50 %, NVS), restored when the MYND changes it by itself.
  The MYND rounds the volume to its own steps: the value it reports right after a set counts
  as the target, otherwise the restore would loop
- Tried: switching the source to USB over BLE to work around the replug limit - refused
  (status 6) while USB is not up
- Dropped: power adapter state (`08 57`) - reads 1 while the MYND powers the panel
- Open: does BLE scanning/connection cost radio stream stability? Not seen so far
