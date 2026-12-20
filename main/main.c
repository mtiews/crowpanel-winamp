#include "board.h"
#include "board_audio.h"
#include "board_sd.h"
#include "net.h"
#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#endif
#include "player.h"
#include "ui.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "main";

#define AUDIO_SAMPLE_RATE   44100   /* initial rate; the player switches per file */
#define START_VOLUME        20      /* quiet start, adjustable in the UI */
#define MAX_TRACKS          500
#define SCAN_MAX_DEPTH      4
#define NVS_NAMESPACE       "app"
#define NVS_KEY_BRIGHTNESS  "brightness"
#define DEFAULT_BRIGHTNESS  100

/* Built-in station list (later: editable, stored on the SD card) */
static const ui_station_t s_stations[] = {
    { "sunshine live (MP3 192k)", "http://stream.sunshine-live.de/live/mp3-192" },
    { "sunshine live (AAC 64k)", "http://stream.sunshine-live.de/live/aac-64" },
    { "Radio BOB! Hessen (AAC 64k)", "http://streams.radiobob.de/bob-live/aac-64/mediaplayer" },
    { "Deutschlandfunk (AAC 256k)", "http://st01.sslstream.dlf.de/dlf/01/high/aac/stream.aac" },
};

static char *s_tracks[MAX_TRACKS];

/* ---------- SD card library ---------- */

static bool is_audio_file(const char *name)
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

static int cmp_str(const void *a, const void *b)
{
    return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

static size_t scan_dir(const char *path, char **tracks, size_t count, int depth)
{
    DIR *dir = opendir(path);
    if (!dir) {
        ESP_LOGW(TAG, "cannot open %s", path);
        return count;
    }
    struct dirent *e;
    while ((e = readdir(dir)) && count < MAX_TRACKS) {
        if (e->d_name[0] == '.') {
            continue;   /* hidden files, also macOS "._" metadata files */
        }
        char *full = NULL;
        if (asprintf(&full, "%s/%s", path, e->d_name) < 0) {
            break;
        }
        if (e->d_type == DT_DIR) {
            if (depth < SCAN_MAX_DEPTH && strcasecmp(e->d_name, "System Volume Information") != 0) {
                count = scan_dir(full, tracks, count, depth + 1);
            }
            free(full);
        } else if (e->d_type == DT_REG && is_audio_file(e->d_name)) {
            tracks[count++] = full;
        } else {
            free(full);
        }
    }
    closedir(dir);
    return count;
}

static size_t library_scan(void)
{
    if (board_sd_mount() != ESP_OK) {
        return 0;
    }
    const size_t count = scan_dir(BOARD_SD_MOUNT_POINT, s_tracks, 0, 0);
    qsort(s_tracks, count, sizeof(s_tracks[0]), cmp_str);
    ESP_LOGI(TAG, "%u audio file(s) on SD card", (unsigned)count);
    return count;
}

/* ---------- settings ---------- */

/* NVS is initialized by net_init() */
static uint8_t brightness_load(void)
{
    uint8_t value = DEFAULT_BRIGHTNESS;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_BRIGHTNESS, &value);
        nvs_close(h);
    }
    return value >= 5 && value <= 100 ? value : DEFAULT_BRIGHTNESS;
}

static void set_brightness(uint8_t percent, bool persist)
{
    board_set_backlight(percent);
    nvs_handle_t h;
    if (persist && nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY_BRIGHTNESS, percent);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* ---------- startup ---------- */

void app_main(void)
{
    lv_display_t *disp = NULL;
    ESP_ERROR_CHECK(board_init(&disp));

    ESP_ERROR_CHECK(board_audio_init(AUDIO_SAMPLE_RATE));
    ESP_ERROR_CHECK(player_init(ui_player_event, NULL));
    player_set_volume(START_VOLUME);

    const size_t track_count = library_scan();
    const esp_err_t net_err = net_init();
    const ui_hooks_t hooks = { .brightness = brightness_load(), .set_brightness = set_brightness };

    if (lvgl_port_lock(0)) {
        ui_init(disp, s_stations, sizeof(s_stations) / sizeof(s_stations[0]), s_tracks, track_count, &hooks);
        lvgl_port_unlock();
    }
    /* Light up after the first frame has been rendered */
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_ERROR_CHECK(board_set_backlight(hooks.brightness));
    ESP_LOGI(TAG, "started");

    if (net_err == ESP_OK) {
#ifdef WIFI_SSID
        /* Development default from the git-ignored wifi_secrets.h; networks are managed in the UI */
        if (!net_is_known(WIFI_SSID)) {
            net_add_known(WIFI_SSID, WIFI_PASSWORD);
        }
#endif
    }
}
