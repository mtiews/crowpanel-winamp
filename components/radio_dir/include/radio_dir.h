/*
 * Station directory: searches radio-browser.info (free community database, no account).
 * Requests run in an own task; poll radio_dir_get_result() from the UI.
 * Only stations the player can play are returned: MP3 or AAC, no HLS.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RADIO_DIR_MAX_RESULTS   100

typedef enum {
    RADIO_DIR_QUERY_COUNTRY,    /* most played stations of a country (ISO code, e.g. "DE") */
    RADIO_DIR_QUERY_TAG,        /* most played stations with a genre tag (e.g. "techno") */
    RADIO_DIR_QUERY_NAME,       /* name contains the text */
} radio_dir_query_t;

typedef struct {
    char name[96];
    char url[256];
    char uuid[40];              /* radio-browser station id */
    char codec[8];              /* "MP3", "AAC", "AAC+" */
    char country[4];            /* ISO code, may be empty */
    uint16_t bitrate;           /* kbit/s, 0 if unknown */
} radio_dir_station_t;

typedef enum {
    RADIO_DIR_IDLE,
    RADIO_DIR_BUSY,
    RADIO_DIR_DONE,
    RADIO_DIR_ERROR,
} radio_dir_state_t;

esp_err_t radio_dir_init(void);

/**
 * @brief Start a search; a running one is replaced. Needs Wi-Fi.
 */
esp_err_t radio_dir_search(radio_dir_query_t type, const char *value);

/**
 * @brief State of the last search. On DONE, @p list / @p count point to the results; they stay
 *        valid until the next radio_dir_search(). @p seq changes with every finished search.
 */
radio_dir_state_t radio_dir_get_result(const radio_dir_station_t **list, size_t *count, uint32_t *seq);

/**
 * @brief Tell radio-browser that a station was played (its popularity ranking). Fire and forget.
 */
void radio_dir_count_click(const char *uuid);

#ifdef __cplusplus
}
#endif
