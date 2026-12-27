/*
 * Player UI: retro LCD display with spectrum analyzer, transport controls, volume and
 * a radio station list and a folder browser for the SD card. Talks to the player only via its public API.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "player.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;
    const char *url;
} ui_station_t;

/* Device functions the settings screen uses; provided by the app */
typedef struct {
    uint8_t brightness;                                 /* current backlight, percent */
    void (*set_brightness)(uint8_t percent, bool persist);  /* persist: user let go */
    const char *sd_folder;                              /* folder to open first, NULL: root */
    void (*save_sd_folder)(const char *path);           /* browser changed folder; may be NULL */
    bool (*add_station)(const char *name, const char *url); /* save a found station; may be NULL */
    bool (*save_stations)(const ui_station_t *list, size_t count);  /* list edited; may be NULL */
    uint8_t fullscreen_delay;                           /* seconds without touch until full screen, 0: off */
    void (*save_fullscreen_delay)(uint8_t seconds);     /* changed in the settings; may be NULL */
    uint8_t speaker_volume;                             /* MYND's own volume 0..100, set over BLE */
    void (*set_speaker_volume)(uint8_t percent, bool persist);  /* persist: user let go; may be NULL */
} ui_hooks_t;

/**
 * @brief Build the UI. Call with the LVGL lock held. The station list is copied.
 *
 * @param sd_root  mount point of the SD card, NULL when there is no card
 * @param hooks    device functions (copied)
 */
void ui_init(lv_display_t *disp, const ui_station_t *stations, size_t station_count,
             const char *sd_root, const ui_hooks_t *hooks);

/**
 * @brief Time of the last UI refresh (esp_timer microseconds), to detect a stalled UI.
 */
int64_t ui_last_refresh_us(void);

/* Hardware keys, e.g. the media keys of a USB speaker */
typedef enum {
    UI_KEY_VOLUME_UP,
    UI_KEY_VOLUME_DOWN,
    UI_KEY_MUTE,
    UI_KEY_PLAY_PAUSE,
    UI_KEY_NEXT,
    UI_KEY_PREV,
    UI_KEY_STOP,
} ui_key_t;

/**
 * @brief Key pressed or released. Safe to call from any task (queued, handled by the UI timer).
 *        Volume keys repeat while held.
 */
void ui_key_event(ui_key_t key, bool pressed);

/**
 * @brief Player event callback; pass it to player_init(). Safe to call from the player task.
 */
void ui_player_event(player_event_t event, void *user_ctx);

#ifdef __cplusplus
}
#endif
