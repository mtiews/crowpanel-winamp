/*
 * Player UI: retro LCD display with spectrum analyzer, transport controls, volume and
 * playlists for radio stations and SD card tracks. Talks to the player only via its public API.
 */
#pragma once

#include <stddef.h>
#include "lvgl.h"
#include "player.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;
    const char *url;
} ui_station_t;

/**
 * @brief Build the UI. Call with the LVGL lock held. The lists must stay valid.
 *
 * @param tracks  full paths of the audio files on the SD card (may be empty)
 */
void ui_init(lv_display_t *disp, const ui_station_t *stations, size_t station_count,
             char *const *tracks, size_t track_count);

/**
 * @brief Player event callback; pass it to player_init(). Safe to call from the player task.
 */
void ui_player_event(player_event_t event, void *user_ctx);

#ifdef __cplusplus
}
#endif
