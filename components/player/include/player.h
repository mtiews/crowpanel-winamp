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
 * @brief Volume 0..100 on a logarithmic scale (0.4 dB per step, 1 = -34 dB, 100 = +6 dB, 0 = mute).
 *        The on-board amp is quiet, so 100 applies extra gain (with clipping protection).
 */
void player_set_volume(uint8_t percent);

uint8_t player_get_volume(void);

/**
 * @brief Where the sound goes, for display: the USB speaker's name or "On-board speaker".
 */
void player_get_output(char *out, size_t size);

typedef enum {
    PLAYER_STATE_IDLE,
    PLAYER_STATE_CONNECTING,    /* opening the source / buffering before the first sample */
    PLAYER_STATE_PLAYING,
    PLAYER_STATE_PAUSED,
} player_state_t;

typedef struct {
    player_state_t state;
    uint32_t sample_rate;       /* 0 until known */
    uint8_t channels;           /* of the source */
    const char *codec;          /* "MP3", "AAC", ... or "" */
    uint32_t position_ms;       /* played time of the current track/stream */
    char uri[256];              /* current file path or URL */
} player_status_t;

void player_get_status(player_status_t *status);

/**
 * @brief Pause/resume the current track (no effect when idle).
 */
void player_toggle_pause(void);

/**
 * @brief Spectrum of the most recent output: band levels 0.0..1.0, logarithmic frequency bands
 *        from ~60 Hz to ~16 kHz. Safe to call from the UI task (computes an FFT, ~1 ms).
 */
void player_get_spectrum(float *bands, int band_count);

/**
 * @brief Current stream metadata (UTF-8, empty when unknown). Buffers may be NULL.
 */
void player_get_meta(char *station, size_t station_size, char *title, size_t title_size);

#ifdef __cplusplus
}
#endif
