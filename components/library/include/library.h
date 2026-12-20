/*
 * Music library on the SD card: lists one folder at a time (sub-folders first, then audio files),
 * sorted by name with numbers compared by value ("2 - x" before "10 - x").
 * No UI code here; the functions do blocking file I/O.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LIBRARY_MAX_ENTRIES 500     /* per folder; the rest is ignored */

typedef struct {
    char *path;         /* folder, without trailing slash */
    char **names;       /* entry names: [0, dir_count) folders, [dir_count, count) audio files */
    size_t dir_count;
    size_t count;
} library_dir_t;

/**
 * @brief Read a folder. On success free the result with library_dir_free().
 */
esp_err_t library_dir_read(const char *path, library_dir_t *out);

void library_dir_free(library_dir_t *dir);

/**
 * @brief Full path of entry @p index, written to @p out.
 */
void library_dir_entry_path(const library_dir_t *dir, size_t index, char *out, size_t out_size);

bool library_is_audio_file(const char *name);

/**
 * @brief Size and free space of the FAT file system mounted at @p mount_point.
 */
esp_err_t library_space(const char *mount_point, uint64_t *total_bytes, uint64_t *free_bytes);

#ifdef __cplusplus
}
#endif
