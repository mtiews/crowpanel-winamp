/* Input sources for the player (internal). A source delivers the raw, still encoded byte stream. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_audio_simple_dec.h"

#define SOURCE_EOF      0
#define SOURCE_ERROR    (-1)
#define SOURCE_AGAIN    (-2)    /* no data right now (network buffering), try again */

typedef struct source source_t;

struct source {
    /* Read up to len bytes. Returns >0 bytes, SOURCE_EOF, SOURCE_ERROR or SOURCE_AGAIN. */
    int (*read)(source_t *src, uint8_t *buf, size_t len);
    void (*close)(source_t *src);
    esp_audio_simple_dec_type_t type;   /* detected container/codec */
};

/* Guess the decoder type from a path or URL extension (query string ignored) */
esp_audio_simple_dec_type_t source_type_from_ext(const char *path);

source_t *source_file_open(const char *path);
/* Stream metadata changed (called from the fetch task). Strings are UTF-8, may be empty. */
typedef void (*source_meta_cb_t)(void *ctx, const char *station, const char *title);

source_t *source_http_open(const char *url, source_meta_cb_t meta_cb, void *meta_ctx);
