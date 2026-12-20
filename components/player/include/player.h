/*
 * Audio player: decodes a file or HTTP(S) stream (MP3, WAV, AAC, M4A, FLAC, OGG) and sends it to the
 * board audio output.
 * Runs in its own task; all functions are safe to call from any task.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PLAYER_EVENT_STARTED,   /* decoding started, format known */
    PLAYER_EVENT_FINISHED,  /* track played to the end */
    PLAYER_EVENT_STOPPED,   /* stopped by player_stop() or a new player_play() */
    PLAYER_EVENT_ERROR,     /* file could not be opened or decoded */
    PLAYER_EVENT_META,      /* station name or title changed, see player_get_meta() */
} player_event_t;

/** Called from the player task - keep it short, do not call LVGL without lvgl_port_lock(). */
typedef void (*player_event_cb_t)(player_event_t event, void *user_ctx);

/**
 * @brief Register the decoders and start the player task. board_audio_init() must be done.
 */
esp_err_t player_init(player_event_cb_t cb, void *user_ctx);

/**
 * @brief Play a file path or an http(s):// URL; stops the current track first.
 *        Files: format from the extension. Streams: format from the Content-Type header.
 */
esp_err_t player_play(const char *path);

esp_err_t player_stop(void);

/**
 * @brief Volume 0..100. The on-board amp is quiet, so 100 applies extra gain (with clipping protection).
 */
void player_set_volume(uint8_t percent);

uint8_t player_get_volume(void);

/**
 * @brief Current stream metadata (UTF-8, empty when unknown). Buffers may be NULL.
 */
void player_get_meta(char *station, size_t station_size, char *title, size_t title_size);

#ifdef __cplusplus
}
#endif
