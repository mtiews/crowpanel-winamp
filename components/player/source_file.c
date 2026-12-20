#include "source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"

static const char *TAG = "src_file";

typedef struct {
    source_t base;
    FILE *f;
} file_source_t;

esp_audio_simple_dec_type_t source_type_from_ext(const char *path)
{
    static const struct { const char *ext; esp_audio_simple_dec_type_t type; } map[] = {
        { "mp3", ESP_AUDIO_SIMPLE_DEC_TYPE_MP3 },
        { "wav", ESP_AUDIO_SIMPLE_DEC_TYPE_WAV },
        { "aac", ESP_AUDIO_SIMPLE_DEC_TYPE_AAC },
        { "m4a", ESP_AUDIO_SIMPLE_DEC_TYPE_M4A },
        { "flac", ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC },
        { "ogg", ESP_AUDIO_SIMPLE_DEC_TYPE_OGG },
    };
    const char *end = strchr(path, '?');
    const size_t len = end ? (size_t)(end - path) : strlen(path);
    const char *dot = NULL;
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '.') {
            dot = &path[i];
        } else if (path[i] == '/') {
            dot = NULL;
        }
    }
    if (!dot) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    }
    const size_t ext_len = len - (size_t)(dot + 1 - path);
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strlen(map[i].ext) == ext_len && strncasecmp(dot + 1, map[i].ext, ext_len) == 0) {
            return map[i].type;
        }
    }
    return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
}

static int file_read(source_t *src, uint8_t *buf, size_t len)
{
    file_source_t *fs = (file_source_t *)src;
    const size_t n = fread(buf, 1, len, fs->f);
    if (n > 0) {
        return (int)n;
    }
    return ferror(fs->f) ? SOURCE_ERROR : SOURCE_EOF;
}

static void file_close(source_t *src)
{
    file_source_t *fs = (file_source_t *)src;
    fclose(fs->f);
    free(fs);
}

source_t *source_file_open(const char *path)
{
    const esp_audio_simple_dec_type_t type = source_type_from_ext(path);
    if (type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        ESP_LOGE(TAG, "unsupported file type: %s", path);
        return NULL;
    }
    file_source_t *fs = calloc(1, sizeof(*fs));
    if (!fs) {
        return NULL;
    }
    fs->f = fopen(path, "rb");
    if (!fs->f) {
        ESP_LOGE(TAG, "cannot open %s", path);
        free(fs);
        return NULL;
    }
    fs->base = (source_t){ .read = file_read, .close = file_close, .type = type };
    return &fs->base;
}
