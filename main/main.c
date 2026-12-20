#include "board.h"
#include "board_audio.h"
#include "board_sd.h"
#include "net.h"
#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#endif
#include "player.h"
#include "ui.h"
#include "usb_audio.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "main";

#define AUDIO_SAMPLE_RATE   44100   /* initial rate; the player switches per file */
#define START_VOLUME        20      /* quiet start (-26 dB), adjustable in the UI */
#define MAX_TRACKS          500
#define SCAN_MAX_DEPTH      4
#define NVS_NAMESPACE       "app"
#define NVS_KEY_BRIGHTNESS  "brightness"
#define DEFAULT_BRIGHTNESS  100
#define STATIONS_FILE       BOARD_SD_MOUNT_POINT "/radio.m3u"
#define MAX_STATIONS        200
#define M3U_LINE_MAX        512

/* Default stations: used without SD card and written as template to STATIONS_FILE */
static const ui_station_t s_default_stations[] = {
    { "sunshine live (MP3 192k)", "http://stream.sunshine-live.de/live/mp3-192" },
    { "sunshine live (AAC 64k)", "http://stream.sunshine-live.de/live/aac-64" },
    { "Radio BOB! Hessen (AAC 64k)", "http://streams.radiobob.de/bob-live/aac-64/mediaplayer" },
    { "Deutschlandfunk (AAC 256k)", "http://st01.sslstream.dlf.de/dlf/01/high/aac/stream.aac" },
};

static char *s_tracks[MAX_TRACKS];
static bool s_sd_mounted;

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
    s_sd_mounted = true;
    const size_t count = scan_dir(BOARD_SD_MOUNT_POINT, s_tracks, 0, 0);
    qsort(s_tracks, count, sizeof(s_tracks[0]), cmp_str);
    ESP_LOGI(TAG, "%u audio file(s) on SD card", (unsigned)count);
    return count;
}

/* ---------- radio stations (radio.m3u on the SD card) ---------- */

static void stations_write_template(void)
{
    FILE *f = fopen(STATIONS_FILE, "w");
    if (!f) {
        ESP_LOGW(TAG, "cannot create %s", STATIONS_FILE);
        return;
    }
    fputs("#EXTM3U\n"
          "# Radio stations: one #EXTINF line with the name, then the stream URL.\n"
          "# UTF-8 text. Edit on a computer, the list is read at start-up.\n", f);
    for (size_t i = 0; i < sizeof(s_default_stations) / sizeof(s_default_stations[0]); i++) {
        fprintf(f, "#EXTINF:-1,%s\n%s\n", s_default_stations[i].name, s_default_stations[i].url);
    }
    fclose(f);
    ESP_LOGI(TAG, "created %s with the default stations", STATIONS_FILE);
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    char *end = s + strlen(s);
    while (end > s && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) {
        *--end = '\0';
    }
    return s;
}

/*
 * Parse an extended M3U playlist: "#EXTINF:<duration>,<name>" followed by the URL.
 * Plain URL lines without #EXTINF are accepted too (the URL is the name).
 * Returns the number of stations; the arrays are allocated and never freed.
 */
static size_t stations_load(ui_station_t **out)
{
    FILE *f = fopen(STATIONS_FILE, "r");
    if (!f) {
        return 0;
    }
    ui_station_t *list = calloc(MAX_STATIONS, sizeof(ui_station_t));
    char *line = malloc(M3U_LINE_MAX);
    char *pending_name = NULL;
    size_t count = 0;
    bool first = true;

    while (list && line && count < MAX_STATIONS && fgets(line, M3U_LINE_MAX, f)) {
        char *l = line;
        if (first && (uint8_t)l[0] == 0xEF && (uint8_t)l[1] == 0xBB && (uint8_t)l[2] == 0xBF) {
            l += 3;     /* UTF-8 byte order mark */
        }
        first = false;
        l = trim(l);
        if (strncasecmp(l, "#EXTINF:", 8) == 0) {
            const char *comma = strchr(l, ',');
            free(pending_name);
            pending_name = comma && *trim((char *)comma + 1) ? strdup(trim((char *)comma + 1)) : NULL;
        } else if (strncasecmp(l, "http://", 7) == 0 || strncasecmp(l, "https://", 8) == 0) {
            list[count].url = strdup(l);
            list[count].name = pending_name ? pending_name : strdup(l);
            pending_name = NULL;
            count++;
        } else if (l[0] != '\0' && l[0] != '#') {
            ESP_LOGW(TAG, "radio.m3u: ignored line \"%.40s\"", l);
        }
    }
    free(pending_name);
    free(line);
    fclose(f);
    if (count == 0) {
        free(list);
        return 0;
    }
    *out = list;
    return count;
}

/* Stations from the SD card if available, else the defaults */
static size_t stations_get(const ui_station_t **out)
{
    if (s_sd_mounted) {
        ui_station_t *list = NULL;
        const size_t n = stations_load(&list);
        if (n > 0) {
            ESP_LOGI(TAG, "%u station(s) from %s", (unsigned)n, STATIONS_FILE);
            *out = list;
            return n;
        }
        struct stat st;
        if (stat(STATIONS_FILE, &st) != 0) {
            stations_write_template();
        } else {
            ESP_LOGW(TAG, "%s has no valid stations, using the defaults", STATIONS_FILE);
        }
    }
    *out = s_default_stations;
    return sizeof(s_default_stations) / sizeof(s_default_stations[0]);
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

/* ---------- diagnostics ---------- */

#define UI_STALL_US     (3 * 1000 * 1000)
#define DIAG_PERIOD_S   10

/* Logs all task states when the UI stops refreshing (debug aid for UI hangs) */
static void ui_watch_task(void *arg)
{
    bool reported = false;
    uint32_t last_reads = 0, last_presses = 0;
    for (int n = 1;; n++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const int64_t age = esp_timer_get_time() - ui_last_refresh_us();
        if (n % DIAG_PERIOD_S == 0) {
            uint32_t reads, presses;
            board_touch_stats(&reads, &presses);
            ESP_LOGI(TAG, "diag: ui refresh %lld ms ago, touch reads +%lu, touched +%lu", age / 1000,
                     (unsigned long)(reads - last_reads), (unsigned long)(presses - last_presses));
            last_reads = reads;
            last_presses = presses;
        }
        if (age > UI_STALL_US && !reported) {
            reported = true;
            char *list = malloc(4096);
            if (list) {
                vTaskList(list);
                ESP_LOGE(TAG, "UI stalled for %lld ms. Tasks (name, state X/R/B/S, prio, stack, nr, core):\n%s",
                         age / 1000, list);
                free(list);
            }
            esp_intr_dump(stdout);  /* which interrupts sit on which core */
        } else if (age <= UI_STALL_US && reported) {
            reported = false;
            ESP_LOGW(TAG, "UI running again");
        }
    }
}

/* ---------- startup ---------- */

void app_main(void)
{
    lv_display_t *disp = NULL;
    ESP_ERROR_CHECK(board_init(&disp));

    ESP_ERROR_CHECK(board_audio_init(AUDIO_SAMPLE_RATE));
    if (usb_audio_init() != ESP_OK) {
        ESP_LOGW(TAG, "USB audio not available, using the on-board speaker only");
    }
    ESP_ERROR_CHECK(player_init(ui_player_event, NULL));
    player_set_volume(START_VOLUME);

    const size_t track_count = library_scan();
    const ui_station_t *stations = NULL;
    const size_t station_count = stations_get(&stations);
    const esp_err_t net_err = net_init();
    const ui_hooks_t hooks = { .brightness = brightness_load(), .set_brightness = set_brightness };

    if (lvgl_port_lock(0)) {
        ui_init(disp, stations, station_count, s_tracks, track_count, &hooks);
        lvgl_port_unlock();
    }
    /* Light up after the first frame has been rendered */
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_ERROR_CHECK(board_set_backlight(hooks.brightness));
    ESP_LOGI(TAG, "started");
    xTaskCreate(ui_watch_task, "ui_watch", 3072, NULL, 10, NULL);

    if (net_err == ESP_OK) {
#ifdef WIFI_SSID
        /* Development default from the git-ignored wifi_secrets.h; networks are managed in the UI */
        if (!net_is_known(WIFI_SSID)) {
            net_add_known(WIFI_SSID, WIFI_PASSWORD);
        }
#endif
    }
}
