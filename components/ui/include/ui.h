/*
 * Player UI: retro LCD display with spectrum analyzer, transport controls, volume and
 * playlists for radio stations and SD card tracks. Talks to the player only via its public API.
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
} ui_hooks_t;

/**
 * @brief Build the UI. Call with the LVGL lock held. The lists must stay valid.
 *
 * @param tracks  full paths of the audio files on the SD card (may be empty)
 * @param hooks   device functions for the settings screen (copied)
 */
void ui_init(lv_display_t *disp, const ui_station_t *stations, size_t station_count,
             char *const *tracks, size_t track_count, const ui_hooks_t *hooks);

/**
 * @brief Time of the last UI refresh (esp_timer microseconds), to detect a stalled UI.
 */
int64_t ui_last_refresh_us(void);

/**
 * @brief Player event callback; pass it to player_init(). Safe to call from the player task.
 */
void ui_player_event(player_event_t event, void *user_ctx);

#ifdef __cplusplus
}
#endif
