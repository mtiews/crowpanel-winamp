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
#include "mynd_ble.h"
#include <errno.h>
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
#define NVS_NAMESPACE       "app"
#define C6_IMAGE_FILE       "c6/network_adapter.bin"  /* on the SD card: C6 firmware update */
#define NVS_KEY_BRIGHTNESS  "brightness"
#define NVS_KEY_FULLSCREEN  "fs_delay"
#define NVS_KEY_MYND_VOLUME "mynd_vol"
#define DEFAULT_FULLSCREEN  30          /* seconds without touch until the full screen view */
#define DEFAULT_MYND_VOLUME 50          /* MYND speaker volume set over BLE, percent */
#define NVS_KEY_SD_FOLDER   "sd_folder"
#define DEFAULT_BRIGHTNESS  100
#define STATIONS_FILE       BOARD_SD_MOUNT_POINT "/radio.m3u"
#define STATIONS_TMP        BOARD_SD_MOUNT_POINT "/radio.tmp"
#define STATIONS_HEADER \
    "#EXTM3U\n" \
    "# Radio stations: one #EXTINF line with the name, then the stream URL.\n" \
    "# UTF-8 text. Edit on a computer, the list is read at start-up.\n"
#define MAX_STATIONS        200
#define M3U_LINE_MAX        512

/* Default stations: used without SD card and written as template to STATIONS_FILE */
static const ui_station_t s_default_stations[] = {
    { "sunshine live (MP3 192k)", "http://stream.sunshine-live.de/live/mp3-192" },
    { "sunshine live (AAC 64k)", "http://stream.sunshine-live.de/live/aac-64" },
    { "Radio BOB! Hessen (AAC 64k)", "http://streams.radiobob.de/bob-live/aac-64/mediaplayer" },
    { "Deutschlandfunk (AAC 256k)", "http://st01.sslstream.dlf.de/dlf/01/high/aac/stream.aac" },
};

static bool s_sd_mounted;
static char s_sd_folder[300];   /* last folder opened in the SD browser */

/* ---------- SD card ---------- */

/* Needs NVS, which net_init() sets up */
static void sd_folder_load(void)
{
    nvs_handle_t h;
    size_t len = sizeof(s_sd_folder);
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_str(h, NVS_KEY_SD_FOLDER, s_sd_folder, &len) != ESP_OK) {
            s_sd_folder[0] = '\0';
        }
        nvs_close(h);
    }
}

/* Called by the UI on every folder change: write only when it differs */
static void save_sd_folder(const char *path)
{
    if (strcmp(path, s_sd_folder) == 0) {
        return;
    }
    strlcpy(s_sd_folder, path, sizeof(s_sd_folder));
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, NVS_KEY_SD_FOLDER, s_sd_folder);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* ---------- radio stations (radio.m3u on the SD card) ---------- */

static void stations_write_template(void)
{
    FILE *f = fopen(STATIONS_FILE, "w");
    if (!f) {
        ESP_LOGW(TAG, "cannot create %s", STATIONS_FILE);
        return;
    }
    fputs(STATIONS_HEADER, f);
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

/* Names on one line: names from the directory must not break the format */
static void station_name_clean(const char *name, char *out, size_t size)
{
    size_t n = 0;
    for (; *name && n < size - 1; name++) {
        out[n++] = (*name == '\r' || *name == '\n') ? ' ' : *name;
    }
    out[n] = '\0';
}

/* Rewrite STATIONS_FILE after editing in the UI: write a temporary file, then replace */
static bool stations_save(const ui_station_t *list, size_t count)
{
    if (!s_sd_mounted) {
        return false;
    }
    FILE *f = fopen(STATIONS_TMP, "w");
    if (!f) {
        ESP_LOGW(TAG, "cannot write %s", STATIONS_TMP);
        return false;
    }
    bool ok = fputs(STATIONS_HEADER, f) >= 0;
    char clean[128];
    for (size_t i = 0; ok && i < count; i++) {
        station_name_clean(list[i].name, clean, sizeof(clean));
        ok = fprintf(f, "#EXTINF:-1,%s\n%s\n", clean, list[i].url) > 0;
    }
    ok = (fclose(f) == 0) && ok;
    /* FAT cannot rename onto an existing file */
    if (!ok || (remove(STATIONS_FILE) != 0 && errno != ENOENT) || rename(STATIONS_TMP, STATIONS_FILE) != 0) {
        ESP_LOGE(TAG, "saving %s failed", STATIONS_FILE);
        remove(STATIONS_TMP);
        return false;
    }
    ESP_LOGI(TAG, "%u station(s) saved to %s", (unsigned)count, STATIONS_FILE);
    return true;
}

/* Append a station found in the directory to STATIONS_FILE */
static bool station_save(const char *name, const char *url)
{
    if (!s_sd_mounted) {
        return false;
    }
    FILE *f = fopen(STATIONS_FILE, "a+");
    if (!f) {
        ESP_LOGW(TAG, "cannot write %s", STATIONS_FILE);
        return false;
    }
    /* Start on a new line if the file (edited on a computer) does not end with one */
    if (fseek(f, -1, SEEK_END) == 0 && fgetc(f) != '\n') {
        fseek(f, 0, SEEK_END);
        fputc('\n', f);
    }
    fseek(f, 0, SEEK_END);
    char clean[128];
    station_name_clean(name, clean, sizeof(clean));
    const bool ok = fprintf(f, "#EXTINF:-1,%s\n%s\n", clean, url) > 0;
    fclose(f);
    ESP_LOGI(TAG, "station \"%s\" added to %s", clean, STATIONS_FILE);
    return ok;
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

static uint8_t fullscreen_delay_load(void)
{
    uint8_t value = DEFAULT_FULLSCREEN;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_FULLSCREEN, &value);
        nvs_close(h);
    }
    return value <= 120 ? value : DEFAULT_FULLSCREEN;
}

static void save_fullscreen_delay(uint8_t seconds)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY_FULLSCREEN, seconds);
        nvs_commit(h);
        nvs_close(h);
    }
}

static uint8_t mynd_volume_load(void)
{
    uint8_t value = DEFAULT_MYND_VOLUME;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_MYND_VOLUME, &value);
        nvs_close(h);
    }
    return value <= 100 ? value : DEFAULT_MYND_VOLUME;
}

static void set_mynd_volume(uint8_t percent, bool persist)
{
    mynd_ble_set_volume(percent);
    nvs_handle_t h;
    if (persist && nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY_MYND_VOLUME, percent);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* Media keys of the USB speaker drive the player UI */
static void on_usb_key(usb_audio_key_t key, bool pressed, void *ctx)
{
    static const ui_key_t map[] = {
        [USB_AUDIO_KEY_VOLUME_UP] = UI_KEY_VOLUME_UP,
        [USB_AUDIO_KEY_VOLUME_DOWN] = UI_KEY_VOLUME_DOWN,
        [USB_AUDIO_KEY_MUTE] = UI_KEY_MUTE,
        [USB_AUDIO_KEY_PLAY_PAUSE] = UI_KEY_PLAY_PAUSE,
        [USB_AUDIO_KEY_NEXT] = UI_KEY_NEXT,
        [USB_AUDIO_KEY_PREV] = UI_KEY_PREV,
        [USB_AUDIO_KEY_STOP] = UI_KEY_STOP,
    };
    if ((size_t)key < sizeof(map) / sizeof(map[0])) {
        ui_key_event(map[key], pressed);
    }
}

/* ---------- diagnostics ---------- */

#define UI_STALL_US     (3 * 1000 * 1000)
#define DIAG_PERIOD_S   10

#define CLOCK_JUMP_US   (200 * 1000)

static void kick_cb(void *arg)
{
    ESP_LOGW(TAG, "esp_timer kick fired");
}

/* Logs all task states when the UI stops refreshing (debug aid for UI hangs).
 * Also compares esp_timer with the FreeRTOS tick: once esp_timer returned a time ~2 min ahead,
 * every esp_timer alarm (LVGL tick included) then waited for the real time to catch up. */
static void ui_watch_task(void *arg)
{
    bool reported = false, kicked = false;
    uint32_t last_reads = 0, last_presses = 0;
    int64_t last_offset = INT64_MIN;
    esp_timer_handle_t kick = NULL;
    const esp_timer_create_args_t kick_args = { .callback = kick_cb, .name = "kick" };
    esp_timer_create(&kick_args, &kick);
    for (int n = 1;; n++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const int64_t now = esp_timer_get_time();
        const int64_t ticks_us = (int64_t)xTaskGetTickCount() * portTICK_PERIOD_MS * 1000;
        const int64_t offset = now - ticks_us;
        if (last_offset != INT64_MIN && llabs(offset - last_offset) > CLOCK_JUMP_US) {
            ESP_LOGE(TAG, "clock jump: esp_timer %lld us, tick time %lld us, offset changed by %lld ms", now,
                     ticks_us, (offset - last_offset) / 1000);
        }
        last_offset = offset;
        const int64_t age = now - ui_last_refresh_us();
        if (age < -UI_STALL_US && !kicked && kick) {
            /* Last refresh lies in the future: re-arm the esp_timer alarm from the real time */
            kicked = true;
            ESP_LOGE(TAG, "UI refresh time %lld ms in the future, kicking esp_timer", -age / 1000);
            esp_timer_start_once(kick, 1000);
        } else if (age >= 0) {
            kicked = false;
        }
        if (n % DIAG_PERIOD_S == 0) {
            uint32_t reads, presses;
            board_touch_stats(&reads, &presses);
            ESP_LOGI(TAG, "diag: ui refresh %lld ms ago, touch reads +%lu, touched +%lu", age / 1000,
                     (unsigned long)(reads - last_reads), (unsigned long)(presses - last_presses));
            last_reads = reads;
            last_presses = presses;
        }
        if ((age > UI_STALL_US || age < -UI_STALL_US) && !reported) {
            reported = true;
            char *list = malloc(4096);
            if (list) {
                vTaskList(list);
                ESP_LOGE(TAG, "UI stalled for %lld ms. Tasks (name, state X/R/B/S, prio, stack, nr, core):\n%s",
                         age / 1000, list);
                free(list);
            }
            esp_intr_dump(stdout);  /* which interrupts sit on which core */
        } else if (age <= UI_STALL_US && age >= -UI_STALL_US && reported) {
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

    s_sd_mounted = board_sd_mount() == ESP_OK;
    const ui_station_t *stations = NULL;
    const size_t station_count = stations_get(&stations);
    const esp_err_t net_err = net_init();
    if (net_err == ESP_OK && s_sd_mounted &&
        net_coprocessor_update(BOARD_SD_MOUNT_POINT "/" C6_IMAGE_FILE) == ESP_OK) {
        esp_restart();      /* the C6 is reset on start-up and boots the new image */
    }
    const uint8_t mynd_volume = mynd_volume_load();
    if (net_err == ESP_OK && mynd_ble_init(mynd_volume) != ESP_OK) {
        ESP_LOGW(TAG, "MYND BLE not available");
    }
    sd_folder_load();
    const ui_hooks_t hooks = {
        .brightness = brightness_load(),
        .set_brightness = set_brightness,
        .sd_folder = s_sd_folder[0] ? s_sd_folder : NULL,
        .save_sd_folder = save_sd_folder,
        .add_station = station_save,
        .save_stations = stations_save,
        .fullscreen_delay = fullscreen_delay_load(),
        .save_fullscreen_delay = save_fullscreen_delay,
        .speaker_volume = mynd_volume,
        .set_speaker_volume = set_mynd_volume,
    };

    if (lvgl_port_lock(0)) {
        ui_init(disp, stations, station_count, s_sd_mounted ? BOARD_SD_MOUNT_POINT : NULL, &hooks);
        lvgl_port_unlock();
    }
    usb_audio_set_key_callback(on_usb_key, NULL);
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
