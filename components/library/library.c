#include "library.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"

static const char *TAG = "library";

bool library_is_audio_file(const char *name)
{
    static const char *exts[] = { ".mp3", ".wav", ".aac", ".m4a", ".flac", ".ogg" };
    const char *ext = strrchr(name, '.');
    for (size_t i = 0; ext && i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (strcasecmp(ext, exts[i]) == 0) {
            return true;
        }
    }
    return false;
}

/* Case-insensitive compare where digit runs compare by value: "2 x" < "10 x" */
static int natural_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0') {
                a++;
            }
            while (*b == '0') {
                b++;
            }
            size_t la = 0, lb = 0;
            while (isdigit((unsigned char)a[la])) {
                la++;
            }
            while (isdigit((unsigned char)b[lb])) {
                lb++;
            }
            if (la != lb) {
                return la < lb ? -1 : 1;
            }
            const int c = strncmp(a, b, la);
            if (c != 0) {
                return c;
            }
            a += la;
            b += lb;
            continue;
        }
        const int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb) {
            return ca - cb;
        }
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int cmp_names(const void *a, const void *b)
{
    return natural_cmp(*(const char *const *)a, *(const char *const *)b);
}

void library_dir_free(library_dir_t *dir)
{
    if (!dir) {
        return;
    }
    for (size_t i = 0; i < dir->count; i++) {
        free(dir->names[i]);
    }
    free(dir->names);
    free(dir->path);
    memset(dir, 0, sizeof(*dir));
}

esp_err_t library_dir_read(const char *path, library_dir_t *out)
{
    memset(out, 0, sizeof(*out));
    DIR *d = opendir(path);
    if (!d) {
        ESP_LOGW(TAG, "cannot open %s", path);
        return ESP_ERR_NOT_FOUND;
    }
    /* Collect folders and files separately, then put the folders first */
    char **dirs = calloc(LIBRARY_MAX_ENTRIES, sizeof(char *));
    char **files = calloc(LIBRARY_MAX_ENTRIES, sizeof(char *));
    out->path = strdup(path);
    if (!dirs || !files || !out->path) {
        free(dirs);
        free(files);
        free(out->path);
        out->path = NULL;
        closedir(d);
        return ESP_ERR_NO_MEM;
    }
    size_t nd = 0, nf = 0;
    bool truncated = false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') {
            continue;   /* hidden entries, also macOS "._" metadata files */
        }
        const bool is_dir = e->d_type == DT_DIR;
        if (is_dir && strcasecmp(e->d_name, "System Volume Information") == 0) {
            continue;
        }
        if (!is_dir && !(e->d_type == DT_REG && library_is_audio_file(e->d_name))) {
            continue;
        }
        if (nd + nf >= LIBRARY_MAX_ENTRIES) {
            truncated = true;
            break;
        }
        char *name = strdup(e->d_name);
        if (!name) {
            truncated = true;
            break;
        }
        if (is_dir) {
            dirs[nd++] = name;
        } else {
            files[nf++] = name;
        }
    }
    closedir(d);
    if (truncated) {
        ESP_LOGW(TAG, "%s: more than %d entries, list cut", path, LIBRARY_MAX_ENTRIES);
    }

    qsort(dirs, nd, sizeof(char *), cmp_names);
    qsort(files, nf, sizeof(char *), cmp_names);
    memcpy(dirs + nd, files, nf * sizeof(char *));
    free(files);
    out->names = dirs;
    out->dir_count = nd;
    out->count = nd + nf;
    ESP_LOGI(TAG, "%s: %u folder(s), %u file(s)", path, (unsigned)nd, (unsigned)nf);
    return ESP_OK;
}

void library_dir_entry_path(const library_dir_t *dir, size_t index, char *out, size_t out_size)
{
    snprintf(out, out_size, "%s/%s", dir->path, index < dir->count ? dir->names[index] : "");
}

esp_err_t library_space(const char *mount_point, uint64_t *total_bytes, uint64_t *free_bytes)
{
    return esp_vfs_fat_info(mount_point, total_bytes, free_bytes);
}
