#include "board.h"
#include "board_audio.h"
#include "board_sd.h"
#include "net.h"
#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#endif
#include "player.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "main";

/* Placeholder screen until the player UI exists */
static void splash_create(lv_display_t *disp)
{
    lv_theme_t *theme = lv_theme_default_init(disp, lv_color_hex(0x3ea6ff), lv_color_hex(0xff8a3d),
                                              true, LV_FONT_DEFAULT);
    lv_display_set_theme(disp, theme);

    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x10141c), 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_48, 0);
    lv_label_set_text(title, LV_SYMBOL_AUDIO "  CrowPanel Player");
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -20);

    lv_obj_t *sub = lv_label_create(scr);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x8a94a6), 0);
    lv_label_set_text(sub, "Board ready - player coming soon");
    lv_obj_align_to(sub, title, LV_ALIGN_OUT_BOTTOM_MID, 0, 16);
}

/* ---------- SD card test: play every audio file in the card's root folder ---------- */
#define MAX_TRACKS          64
#define RADIO_TEST_URL      "http://stream.sunshine-live.de/live/mp3-192"
#define RADIO_TEST_MS       60000   /* radio test stops after this time */
#define TEST_VOLUME         20      /* keep tests quiet */
#define SD_AUTOPLAY         0       /* 1 = play all tracks on boot (SD test) */
#define AUDIO_SAMPLE_RATE   44100   /* initial rate; the player switches per file */

static SemaphoreHandle_t s_track_done;

static void on_player_event(player_event_t ev, void *ctx)
{
    if (ev == PLAYER_EVENT_META) {
        char station[64], title[128];
        player_get_meta(station, sizeof(station), title, sizeof(title));
        ESP_LOGI(TAG, "now playing: [%s] %s", station, title);
        return;
    }
    if (ev != PLAYER_EVENT_STARTED) {
        xSemaphoreGive(s_track_done);
    }
}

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

#define SCAN_MAX_DEPTH      4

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
            ESP_LOGD(TAG, "skip %s", full);
            free(full);
        }
    }
    closedir(dir);
    return count;
}

static void sd_play_task(void *arg)
{
    static char *tracks[MAX_TRACKS];
    const size_t count = scan_dir(BOARD_SD_MOUNT_POINT, tracks, 0, 0);
    qsort(tracks, count, sizeof(tracks[0]), cmp_str);
    ESP_LOGI(TAG, "%u audio file(s) on SD card", (unsigned)count);
    for (size_t i = 0; i < count; i++) {
        ESP_LOGD(TAG, "  %s", tracks[i]);
    }
    if (count == 0) {
        DIR *dir = opendir(BOARD_SD_MOUNT_POINT);
        struct dirent *e;
        while (dir && (e = readdir(dir))) {
            ESP_LOGI(TAG, "  root entry: %s (type %d)", e->d_name, e->d_type);
        }
        if (dir) {
            closedir(dir);
        }
    }

    for (size_t i = 0; SD_AUTOPLAY && i < count; i++) {
        ESP_LOGI(TAG, "track %u/%u", (unsigned)(i + 1), (unsigned)count);
        player_play(tracks[i]);
        xSemaphoreTake(s_track_done, portMAX_DELAY);
    }
    ESP_LOGI(TAG, "all tracks played");
    for (size_t i = 0; i < count; i++) {
        free(tracks[i]);
    }
    vTaskDelete(NULL);
}

void app_main(void)
{
    lv_display_t *disp = NULL;
    ESP_ERROR_CHECK(board_init(&disp));

    if (lvgl_port_lock(0)) {
        splash_create(disp);
        lvgl_port_unlock();
    }

    /* Light up after the first frame has been rendered */
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_ERROR_CHECK(board_set_backlight(100));
    ESP_LOGI(TAG, "started");

    ESP_ERROR_CHECK(board_audio_init(AUDIO_SAMPLE_RATE));
    s_track_done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(player_init(on_player_event, NULL));
    player_set_volume(TEST_VOLUME);
    if (board_sd_mount() == ESP_OK) {
        xTaskCreate(sd_play_task, "sd_play", 4096, NULL, 5, NULL);
    }

    if (net_init() == ESP_OK) {
#ifdef WIFI_SSID
        net_connect(WIFI_SSID, WIFI_PASSWORD);
        if (net_wait_connected(15000) == ESP_OK) {
            player_play(RADIO_TEST_URL);
            vTaskDelay(pdMS_TO_TICKS(RADIO_TEST_MS));
            player_stop();
            ESP_LOGI(TAG, "radio test stopped");
        } else {
            ESP_LOGW(TAG, "no Wi-Fi connection yet, keeps retrying in the background");
        }
#else
        ESP_LOGW(TAG, "no main/wifi_secrets.h - copy wifi_secrets.h.example to set up Wi-Fi");
        net_scan_log();
#endif
    }
}
