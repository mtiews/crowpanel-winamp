#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_check.h"
#include "esp_event.h"
#include "esp_app_format.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "net";

#define NVS_NAMESPACE       "net"
#define NVS_KEY_KNOWN       "known"
#define SCAN_MAX_RECORDS    30
#define SCAN_MAX_RESULTS    24
#define RETRY_MIN_MS        2000
#define RETRY_MAX_MS        30000
#define RSSI_REFRESH_MS     5000
#define PENDING_MAX_TRIES   3   /* the C6 often drops the first attempt on a new network */

typedef struct {
    char ssid[NET_SSID_MAX + 1];
    char password[NET_PASSWORD_MAX + 1];
} known_net_t;

typedef enum { CMD_SCAN, CMD_CONNECT_BEST, CMD_CONNECT } cmd_type_t;

typedef struct {
    cmd_type_t type;
    char ssid[NET_SSID_MAX + 1];
    char password[NET_PASSWORD_MAX + 1];
    bool has_password;
} cmd_t;

static QueueHandle_t s_cmd_q;
static SemaphoreHandle_t s_lock;        /* guards everything below */
static esp_timer_handle_t s_retry_timer;

static net_status_t s_status;
static known_net_t s_known[NET_MAX_KNOWN];
static size_t s_known_count;
static net_ap_t s_scan[SCAN_MAX_RESULTS];
static size_t s_scan_count;
static volatile uint32_t s_scan_gen;

static known_net_t s_pending;           /* credentials of a user-initiated connect */
static bool s_pending_valid;
static int s_pending_tries;             /* attempts made for s_pending */
static volatile bool s_expect_leave;    /* we disconnected on purpose: ignore that event */
static uint32_t s_retry_ms = RETRY_MIN_MS;

#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

/* ---------- known networks (NVS) ---------- */

static void known_load(void)
{
    nvs_handle_t h;
    s_known_count = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t size = sizeof(s_known);
    if (nvs_get_blob(h, NVS_KEY_KNOWN, s_known, &size) == ESP_OK) {
        s_known_count = size / sizeof(known_net_t);
    }
    nvs_close(h);
    ESP_LOGI(TAG, "%u known network(s)", (unsigned)s_known_count);
}

static esp_err_t known_save(void)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h), TAG, "NVS open failed");
    esp_err_t err = nvs_set_blob(h, NVS_KEY_KNOWN, s_known, s_known_count * sizeof(known_net_t));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* Caller holds the lock */
static int known_find(const char *ssid)
{
    for (size_t i = 0; i < s_known_count; i++) {
        if (strcmp(s_known[i].ssid, ssid) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Caller holds the lock. Most recently used first; the oldest entry drops out when full. */
static void known_put(const char *ssid, const char *password)
{
    int i = known_find(ssid);
    if (i < 0) {
        i = s_known_count < NET_MAX_KNOWN ? (int)s_known_count++ : NET_MAX_KNOWN - 1;
    }
    memmove(&s_known[1], &s_known[0], i * sizeof(known_net_t));
    strlcpy(s_known[0].ssid, ssid, sizeof(s_known[0].ssid));
    strlcpy(s_known[0].password, password, sizeof(s_known[0].password));
    known_save();
}

/* ---------- Wi-Fi actions (network task only) ---------- */

static void schedule_retry(uint32_t ms)
{
    esp_timer_stop(s_retry_timer);
    esp_timer_start_once(s_retry_timer, ms * 1000ULL);
}

static void retry_cb(void *arg)
{
    const cmd_t cmd = { .type = CMD_CONNECT_BEST };
    xQueueSend(s_cmd_q, &cmd, 0);
}

static bool do_scan(void)
{
    if (esp_wifi_scan_start(NULL, true) != ESP_OK) {
        ESP_LOGW(TAG, "scan failed");
        return false;
    }
    uint16_t n = SCAN_MAX_RECORDS;
    wifi_ap_record_t *recs = calloc(n, sizeof(wifi_ap_record_t));
    if (!recs) {
        esp_wifi_clear_ap_list();
        return false;
    }
    esp_wifi_scan_get_ap_records(&n, recs);

    LOCK();
    s_scan_count = 0;
    for (uint16_t i = 0; i < n; i++) {
        const char *ssid = (const char *)recs[i].ssid;
        if (ssid[0] == '\0') {
            continue;   /* hidden network */
        }
        size_t j = 0;
        while (j < s_scan_count && strcmp(s_scan[j].ssid, ssid) != 0) {
            j++;
        }
        if (j < s_scan_count) {
            if (recs[i].rssi > s_scan[j].rssi) {
                s_scan[j].rssi = recs[i].rssi;  /* same SSID, several access points */
            }
            continue;
        }
        if (s_scan_count == SCAN_MAX_RESULTS) {
            continue;
        }
        net_ap_t *ap = &s_scan[s_scan_count++];
        strlcpy(ap->ssid, ssid, sizeof(ap->ssid));
        ap->rssi = recs[i].rssi;
        ap->secure = recs[i].authmode != WIFI_AUTH_OPEN;
        ap->known = known_find(ssid) >= 0;
    }
    /* strongest first */
    for (size_t a = 1; a < s_scan_count; a++) {
        net_ap_t t = s_scan[a];
        size_t b = a;
        for (; b > 0 && s_scan[b - 1].rssi < t.rssi; b--) {
            s_scan[b] = s_scan[b - 1];
        }
        s_scan[b] = t;
    }
    s_scan_gen++;
    UNLOCK();
    free(recs);
    ESP_LOGI(TAG, "scan: %u network(s)", (unsigned)s_scan_count);
    return true;
}

static void do_connect(const char *ssid, const char *password)
{
    LOCK();
    const bool busy = s_status.state != NET_STATE_DISCONNECTED;
    s_status.state = NET_STATE_CONNECTING;
    s_status.auth_failed = false;
    strlcpy(s_status.ssid, ssid, sizeof(s_status.ssid));
    s_status.ip[0] = '\0';
    UNLOCK();

    if (busy) {
        /* Leave the current network first and wait for the driver to confirm, otherwise
         * esp_wifi_connect() fails while the old connection is still being torn down */
        s_expect_leave = true;
        esp_wifi_disconnect();
        for (int i = 0; i < 40 && s_expect_leave; i++) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        s_expect_leave = false;
    }
    wifi_config_t cfg = {
        .sta = {
            .threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN,
            .pmf_cfg = { .capable = true, .required = false },
        },
    };
    strlcpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, password, sizeof(cfg.sta.password));
    /* The C6 with esp_hosted 2.3.0 firmware applies the SSID length of the previous config
     * on the first set_config after a change (seen as a truncated SSID in the disconnect
     * event, e.g. "Net" instead of "Net-Guest"). Setting the config twice works around it. */
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    const esp_err_t cfg_err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (cfg_err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_config failed: %s", esp_err_to_name(cfg_err));
    }
    ESP_LOGI(TAG, "connecting to \"%s\"%s", ssid, password[0] ? "" : " (open)");
    const esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_connect failed: %s", esp_err_to_name(err));
        LOCK();
        s_status.state = NET_STATE_DISCONNECTED;
        UNLOCK();
        schedule_retry(s_retry_ms);
    }
}

/* Join the strongest known network in range */
static void connect_best(void)
{
    LOCK();
    const bool idle = s_status.state == NET_STATE_DISCONNECTED;
    const size_t known = s_known_count;
    UNLOCK();
    if (!idle || known == 0) {
        return;
    }
    if (!do_scan()) {
        schedule_retry(RETRY_MIN_MS);
        return;
    }

    known_net_t best;
    bool found = false;
    LOCK();
    /* A network the user picked keeps priority for a few attempts, even before it is saved */
    if (s_pending_valid && s_pending_tries < PENDING_MAX_TRIES) {
        for (size_t i = 0; i < s_scan_count && !found; i++) {
            if (strcmp(s_scan[i].ssid, s_pending.ssid) == 0) {
                best = s_pending;
                found = true;
            }
        }
        if (found) {
            s_pending_tries++;
            ESP_LOGI(TAG, "retrying \"%s\" (attempt %d)", best.ssid, s_pending_tries);
        }
    }
    if (!found && s_pending_valid) {
        ESP_LOGW(TAG, "giving up on \"%s\"", s_pending.ssid);
        s_pending_valid = false;
    }
    for (size_t i = 0; i < s_scan_count && !found; i++) {   /* sorted: strongest first */
        const int k = known_find(s_scan[i].ssid);
        if (k >= 0) {
            best = s_known[k];
            found = true;
        }
    }
    UNLOCK();

    if (found) {
        do_connect(best.ssid, best.password);
    } else {
        ESP_LOGI(TAG, "no known network in range, retry in %lu s", (unsigned long)(s_retry_ms / 1000));
        schedule_retry(s_retry_ms);
        s_retry_ms = s_retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : s_retry_ms * 2;
    }
}

static void net_task(void *arg)
{
    cmd_t cmd;
    for (;;) {
        if (xQueueReceive(s_cmd_q, &cmd, pdMS_TO_TICKS(RSSI_REFRESH_MS)) != pdTRUE) {
            wifi_ap_record_t ap;
            if (s_status.state == NET_STATE_CONNECTED && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                LOCK();
                s_status.rssi = ap.rssi;
                UNLOCK();
            }
            continue;
        }
        switch (cmd.type) {
        case CMD_SCAN:
            do_scan();
            break;
        case CMD_CONNECT_BEST:
            connect_best();
            break;
        case CMD_CONNECT: {
            LOCK();
            const int k = known_find(cmd.ssid);
            if (!cmd.has_password && k >= 0) {
                strlcpy(cmd.password, s_known[k].password, sizeof(cmd.password));
            }
            strlcpy(s_pending.ssid, cmd.ssid, sizeof(s_pending.ssid));
            strlcpy(s_pending.password, cmd.password, sizeof(s_pending.password));
            s_pending_valid = true;
            s_pending_tries = 1;
            UNLOCK();
            esp_timer_stop(s_retry_timer);
            do_connect(cmd.ssid, cmd.password);
            break;
        }
        }
    }
}

/* ---------- events ---------- */

static bool is_auth_failure(uint8_t reason)
{
    return reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
           reason == WIFI_REASON_HANDSHAKE_TIMEOUT || reason == WIFI_REASON_MIC_FAILURE;
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = data;
        if (s_expect_leave && ev->reason == WIFI_REASON_ASSOC_LEAVE) {
            s_expect_leave = false;     /* our own disconnect before switching networks */
            return;
        }
        LOCK();
        const bool was_connecting = s_status.state == NET_STATE_CONNECTING;
        s_status.state = NET_STATE_DISCONNECTED;
        s_status.ip[0] = '\0';
        if (was_connecting && s_pending_valid && is_auth_failure(ev->reason)) {
            s_status.auth_failed = true;    /* wrong password: do not save, do not retry it */
            s_pending_valid = false;
        }
        UNLOCK();
        ESP_LOGW(TAG, "disconnected from \"%s\" (reason %d)%s", s_status.ssid, ev->reason,
                 s_status.auth_failed ? ", wrong password" : "");
        schedule_retry(s_retry_ms);
        s_retry_ms = s_retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : s_retry_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        wifi_ap_record_t ap = { 0 };
        esp_wifi_sta_get_ap_info(&ap);
        LOCK();
        s_status.state = NET_STATE_CONNECTED;
        s_status.rssi = ap.rssi;
        if (ap.ssid[0]) {
            strlcpy(s_status.ssid, (const char *)ap.ssid, sizeof(s_status.ssid));
        }
        snprintf(s_status.ip, sizeof(s_status.ip), IPSTR, IP2STR(&ev->ip_info.ip));
        if (s_pending_valid && strcmp(s_pending.ssid, s_status.ssid) == 0) {
            known_put(s_pending.ssid, s_pending.password);
        }
        s_pending_valid = false;
        UNLOCK();
        s_retry_ms = RETRY_MIN_MS;
        esp_timer_stop(s_retry_timer);
        ESP_LOGI(TAG, "connected to \"%s\", IP %s", s_status.ssid, s_status.ip);
    }
}

/* ---------- init ---------- */

static esp_err_t nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "NVS erase failed");
        err = nvs_flash_init();
    }
    return err;
}

static char s_coproc_version[16];

static void log_coprocessor_version(void)
{
    esp_hosted_coprocessor_fwver_t ver = { 0 };
    if (esp_hosted_get_coprocessor_fwversion(&ver) == 0) {
        snprintf(s_coproc_version, sizeof(s_coproc_version), "%lu.%lu.%lu", (unsigned long)ver.major1,
                 (unsigned long)ver.minor1, (unsigned long)ver.patch1);
        ESP_LOGI(TAG, "C6 co-processor firmware: %s", s_coproc_version);
    }
}

esp_err_t net_init(void)
{
    ESP_RETURN_ON_ERROR(nvs_init(), TAG, "NVS init failed");
    s_lock = xSemaphoreCreateMutex();
    s_cmd_q = xQueueCreate(4, sizeof(cmd_t));
    ESP_RETURN_ON_FALSE(s_lock && s_cmd_q, ESP_ERR_NO_MEM, TAG, "no memory");
    known_load();

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init failed");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop create failed");
    esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_wifi_event, NULL),
                        TAG, "event register failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL),
                        TAG, "event register failed");
    const esp_timer_create_args_t timer_args = { .callback = retry_cb, .name = "net_retry" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &s_retry_timer), TAG, "timer create failed");

    const wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "Wi-Fi init failed");
    log_coprocessor_version();
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "set storage failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode failed");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Wi-Fi start failed");
    /* The C6 auto-joins the network it last stored in its own flash. Cancel that so only the
     * known-networks list decides; the resulting disconnect event is ours. */
    s_expect_leave = true;
    esp_wifi_disconnect();

    ESP_RETURN_ON_FALSE(xTaskCreate(net_task, "net", 4096, NULL, 5, NULL) == pdPASS, ESP_ERR_NO_MEM, TAG,
                        "task create failed");
    const cmd_t cmd = { .type = CMD_CONNECT_BEST };
    xQueueSend(s_cmd_q, &cmd, 0);
    return ESP_OK;
}

/* ---------- public API ---------- */

void net_get_status(net_status_t *status)
{
    if (!s_lock) {
        memset(status, 0, sizeof(*status));
        return;
    }
    LOCK();
    *status = s_status;
    UNLOCK();
}

esp_err_t net_request_scan(void)
{
    ESP_RETURN_ON_FALSE(s_cmd_q, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    const cmd_t cmd = { .type = CMD_SCAN };
    return xQueueSend(s_cmd_q, &cmd, 0) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

uint32_t net_scan_generation(void)
{
    return s_scan_gen;
}

size_t net_get_scan_results(net_ap_t *aps, size_t max)
{
    if (!s_lock) {
        return 0;
    }
    LOCK();
    const size_t n = s_scan_count < max ? s_scan_count : max;
    for (size_t i = 0; i < n; i++) {
        aps[i] = s_scan[i];
        aps[i].known = known_find(aps[i].ssid) >= 0;
    }
    UNLOCK();
    return n;
}

esp_err_t net_connect(const char *ssid, const char *password)
{
    ESP_RETURN_ON_FALSE(s_cmd_q && ssid && ssid[0], ESP_ERR_INVALID_ARG, TAG, "invalid SSID");
    ESP_RETURN_ON_FALSE(strlen(ssid) <= NET_SSID_MAX && (!password || strlen(password) <= NET_PASSWORD_MAX),
                        ESP_ERR_INVALID_ARG, TAG, "SSID or password too long");
    cmd_t cmd = { .type = CMD_CONNECT, .has_password = password != NULL };
    strlcpy(cmd.ssid, ssid, sizeof(cmd.ssid));
    if (password) {
        strlcpy(cmd.password, password, sizeof(cmd.password));
    }
    return xQueueSend(s_cmd_q, &cmd, pdMS_TO_TICKS(500)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t net_forget(const char *ssid)
{
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    LOCK();
    const int i = known_find(ssid);
    if (i >= 0) {
        memmove(&s_known[i], &s_known[i + 1], (s_known_count - i - 1) * sizeof(known_net_t));
        s_known_count--;
        known_save();
    }
    const bool current = s_status.state != NET_STATE_DISCONNECTED && strcmp(s_status.ssid, ssid) == 0;
    UNLOCK();
    if (current) {
        esp_wifi_disconnect();  /* the disconnect event then looks for another known network */
    }
    return i >= 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* ---------- co-processor firmware update ---------- */

#define CP_OTA_CHUNK    1400
#define CP_CHIP_ID      ESP_CHIP_ID_ESP32C6

static void cp_image_done(const char *path, const char *suffix)
{
    char done[160];
    snprintf(done, sizeof(done), "%s%s", path, suffix);
    remove(done);
    if (rename(path, done) != 0) {
        remove(path);   /* never run the same update twice */
    }
}

esp_err_t net_coprocessor_update(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_image_header_t hdr;
    const bool header_ok = fread(&hdr, sizeof(hdr), 1, f) == 1 && hdr.magic == ESP_IMAGE_HEADER_MAGIC &&
                           hdr.chip_id == CP_CHIP_ID;
    struct stat st;
    const long size = stat(path, &st) == 0 ? (long)st.st_size : -1;
    rewind(f);
    if (!header_ok || size <= 0) {
        ESP_LOGE(TAG, "%s is no ESP32-C6 app image, ignored", path);
        fclose(f);
        cp_image_done(path, ".failed");
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGW(TAG, "updating the C6 co-processor from %s (%ld bytes), firmware now %s", path, size,
             s_coproc_version[0] ? s_coproc_version : "unknown");
    esp_wifi_stop();

    uint8_t *chunk = malloc(CP_OTA_CHUNK);
    esp_err_t err = chunk ? esp_hosted_slave_ota_begin() : ESP_ERR_NO_MEM;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "C6 update: begin failed: %s", esp_err_to_name(err));
    }
    long sent = 0;
    int last_pct = -1;
    while (err == ESP_OK) {
        const size_t n = fread(chunk, 1, CP_OTA_CHUNK, f);
        if (n == 0) {
            break;
        }
        err = esp_hosted_slave_ota_write(chunk, n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "C6 update: write at %ld failed: %s", sent, esp_err_to_name(err));
        }
        sent += n;
        const int pct = (int)(sent * 100 / size);
        if (pct / 10 != last_pct / 10) {
            last_pct = pct;
            ESP_LOGI(TAG, "C6 update: %d%%", pct);
        }
    }
    fclose(f);
    free(chunk);
    if (err == ESP_OK && sent != size) {
        ESP_LOGE(TAG, "C6 update: read %ld of %ld bytes", sent, size);
        err = ESP_ERR_INVALID_SIZE;     /* skip end: the C6 keeps its old firmware */
    } else if (err == ESP_OK) {
        err = esp_hosted_slave_ota_end();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "C6 update: end failed: %s", esp_err_to_name(err));
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "C6 update failed after %ld bytes, the C6 keeps its firmware", sent);
        cp_image_done(path, ".failed");
        esp_wifi_start();
        return err;
    }
    /* Firmware 2.6+ needs an explicit activate; older ones switch the boot slot on end */
    const esp_err_t act = esp_hosted_slave_ota_activate();
    ESP_LOGW(TAG, "C6 update written%s; restart to boot it",
             act == ESP_OK ? " and activated" : " (no activate call on this firmware)");
    cp_image_done(path, ".done");
    return ESP_OK;
}

const char *net_coprocessor_version(void)
{
    return s_coproc_version;
}

bool net_is_known(const char *ssid)
{
    if (!s_lock) {
        return false;
    }
    LOCK();
    const bool known = known_find(ssid) >= 0;
    UNLOCK();
    return known;
}

esp_err_t net_add_known(const char *ssid, const char *password)
{
    ESP_RETURN_ON_FALSE(s_lock && ssid && password, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    LOCK();
    known_put(ssid, password);
    UNLOCK();
    const cmd_t cmd = { .type = CMD_CONNECT_BEST };
    xQueueSend(s_cmd_q, &cmd, 0);
    return ESP_OK;
}
