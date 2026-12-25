#include "radio_dir.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "radio_dir";

#define SERVER_LIST_URL     "https://all.api.radio-browser.info/json/servers"
#define USER_AGENT          "CrowPanelPlayer/0.1"
#define MAX_SERVERS         8
#define REQUEST_LIMIT       150         /* asked for; some are filtered out (HLS, other codecs) */
#define MAX_BODY            (512 * 1024)
#define HTTP_TIMEOUT_MS     10000
#define TASK_STACK          8192
#define TASK_PRIORITY       3

typedef enum { REQ_SEARCH, REQ_CLICK } req_type_t;

typedef struct {
    req_type_t type;
    radio_dir_query_t query;
    char value[64];                     /* search text or station uuid */
} request_t;

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_lock;        /* guards the published result */

static char s_servers[MAX_SERVERS][64];
static size_t s_server_count, s_server_next;

static radio_dir_station_t *s_buf[2];   /* published + work buffer, swapped on success */
static int s_published;
static size_t s_count;
static radio_dir_state_t s_state = RADIO_DIR_IDLE;
static uint32_t s_seq;

/* ---------- helpers ---------- */

static void *psram_malloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

static void set_state(radio_dir_state_t state)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state = state;
    xSemaphoreGive(s_lock);
}

static void url_encode(const char *in, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in && o + 4 < size; in++) {
        const unsigned char c = (unsigned char)*in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = '\0';
}

/* GET a URL into a PSRAM buffer (NUL-terminated). Returns NULL on error; free() the result. */
static char *http_get(const char *url, size_t *len_out)
{
    const esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .user_agent = USER_AGENT,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return NULL;
    }
    char *body = NULL;
    size_t len = 0, cap = 0;
    if (esp_http_client_open(client, 0) != ESP_OK) {
        ESP_LOGW(TAG, "cannot connect to %s", url);
        goto done;
    }
    esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGW(TAG, "%s: HTTP %d", url, status);
        goto done;
    }
    for (;;) {
        if (len + 4096 + 1 > cap) {
            if (cap >= MAX_BODY) {
                ESP_LOGW(TAG, "response too large");
                break;
            }
            const size_t new_cap = cap ? cap * 2 : 64 * 1024;
            char *p = heap_caps_realloc(body, new_cap, MALLOC_CAP_SPIRAM);
            if (!p) {
                break;
            }
            body = p;
            cap = new_cap;
        }
        const int n = esp_http_client_read(client, body + len, (int)(cap - len - 1));
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
    }
done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (body && len > 0) {
        body[len] = '\0';
        if (len_out) {
            *len_out = len;
        }
        return body;
    }
    free(body);
    return NULL;
}

/* The API runs on a few mirrors; their names come from a list, start with a random one */
static bool load_servers(void)
{
    if (s_server_count > 0) {
        return true;
    }
    size_t len = 0;
    char *body = http_get(SERVER_LIST_URL, &len);
    if (!body) {
        return false;
    }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *item;
    cJSON_ArrayForEach(item, root) {
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(item, "name"));
        bool dup = false;
        for (size_t i = 0; name && i < s_server_count; i++) {
            dup |= strcmp(s_servers[i], name) == 0;
        }
        if (name && !dup && s_server_count < MAX_SERVERS) {
            strlcpy(s_servers[s_server_count++], name, sizeof(s_servers[0]));
        }
    }
    cJSON_Delete(root);
    if (s_server_count > 0) {
        s_server_next = esp_random() % s_server_count;
        ESP_LOGI(TAG, "%u server(s), using %s first", (unsigned)s_server_count, s_servers[s_server_next]);
    }
    return s_server_count > 0;
}

/* GET a path from the API, trying the next mirror on failure */
static char *api_get(const char *path, size_t *len)
{
    if (!load_servers()) {
        return NULL;
    }
    for (size_t attempt = 0; attempt < s_server_count; attempt++) {
        char url[512];
        snprintf(url, sizeof(url), "https://%s%s", s_servers[s_server_next], path);
        char *body = http_get(url, len);
        if (body) {
            return body;
        }
        s_server_next = (s_server_next + 1) % s_server_count;
    }
    return NULL;
}

static bool playable(const cJSON *st, const char **url_out)
{
    if (cJSON_IsTrue(cJSON_GetObjectItem(st, "hls")) ||
        cJSON_GetNumberValue(cJSON_GetObjectItem(st, "hls")) == 1) {
        return false;
    }
    const char *codec = cJSON_GetStringValue(cJSON_GetObjectItem(st, "codec"));
    if (!codec || (strcasecmp(codec, "MP3") != 0 && strcasecmp(codec, "AAC") != 0 &&
                   strcasecmp(codec, "AAC+") != 0)) {
        return false;
    }
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(st, "url_resolved"));
    if (!url || !url[0]) {
        url = cJSON_GetStringValue(cJSON_GetObjectItem(st, "url"));
    }
    if (!url || (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0)) {
        return false;
    }
    const size_t n = strlen(url);
    if (n >= sizeof(((radio_dir_station_t *)0)->url) || (n > 5 && strcasecmp(url + n - 5, ".m3u8") == 0)) {
        return false;
    }
    *url_out = url;
    return true;
}

static void copy_str(char *dst, size_t size, const cJSON *obj, const char *key)
{
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItem(obj, key));
    strlcpy(dst, v ? v : "", size);
}

/* ---------- requests ---------- */

static void do_search(const request_t *req)
{
    char enc[3 * sizeof(req->value)];
    url_encode(req->value, enc, sizeof(enc));
    char path[384];
    const char *filter = req->query == RADIO_DIR_QUERY_COUNTRY ? "countrycode" :
                         req->query == RADIO_DIR_QUERY_TAG ? "tag" : "name";
    snprintf(path, sizeof(path),
             "/json/stations/search?%s=%s%s&order=clickcount&reverse=true&hidebroken=true&limit=%d",
             filter, enc, req->query == RADIO_DIR_QUERY_TAG ? "&tagExact=true" : "", REQUEST_LIMIT);

    size_t len = 0;
    char *body = api_get(path, &len);
    if (!body) {
        set_state(RADIO_DIR_ERROR);
        return;
    }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    if (!cJSON_IsArray(root)) {
        ESP_LOGW(TAG, "unexpected response");
        cJSON_Delete(root);
        set_state(RADIO_DIR_ERROR);
        return;
    }

    radio_dir_station_t *out = s_buf[1 - s_published];
    size_t count = 0;
    const cJSON *st;
    cJSON_ArrayForEach(st, root) {
        const char *url;
        if (count >= RADIO_DIR_MAX_RESULTS || !playable(st, &url)) {
            continue;
        }
        radio_dir_station_t *s = &out[count];
        copy_str(s->name, sizeof(s->name), st, "name");
        if (s->name[0] == '\0') {
            continue;
        }
        strlcpy(s->url, url, sizeof(s->url));
        copy_str(s->uuid, sizeof(s->uuid), st, "stationuuid");
        copy_str(s->codec, sizeof(s->codec), st, "codec");
        copy_str(s->country, sizeof(s->country), st, "countrycode");
        const double br = cJSON_GetNumberValue(cJSON_GetObjectItem(st, "bitrate"));
        s->bitrate = (br > 0 && br < 65535) ? (uint16_t)br : 0;
        count++;
    }
    const int total = cJSON_GetArraySize(root);
    cJSON_Delete(root);
    ESP_LOGI(TAG, "%s \"%s\": %u playable of %d", filter, req->value, (unsigned)count, total);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_published = 1 - s_published;
    s_count = count;
    s_state = RADIO_DIR_DONE;
    s_seq++;
    xSemaphoreGive(s_lock);
}

static void do_click(const request_t *req)
{
    char path[96];
    snprintf(path, sizeof(path), "/json/url/%s", req->value);
    free(api_get(path, NULL));
}

static void dir_task(void *arg)
{
    request_t req;
    for (;;) {
        xQueueReceive(s_queue, &req, portMAX_DELAY);
        if (req.type == REQ_SEARCH) {
            do_search(&req);
        } else {
            do_click(&req);
        }
    }
}

/* ---------- public ---------- */

esp_err_t radio_dir_init(void)
{
    ESP_RETURN_ON_FALSE(!s_queue, ESP_ERR_INVALID_STATE, TAG, "already initialized");
    /* cJSON makes one small allocation per value: keep them out of the internal RAM.
     * Note: the hooks are global for all cJSON users. */
    cJSON_Hooks hooks = { .malloc_fn = psram_malloc, .free_fn = free };
    cJSON_InitHooks(&hooks);

    s_lock = xSemaphoreCreateMutex();
    s_queue = xQueueCreate(4, sizeof(request_t));
    s_buf[0] = heap_caps_calloc(RADIO_DIR_MAX_RESULTS, sizeof(radio_dir_station_t), MALLOC_CAP_SPIRAM);
    s_buf[1] = heap_caps_calloc(RADIO_DIR_MAX_RESULTS, sizeof(radio_dir_station_t), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_lock && s_queue && s_buf[0] && s_buf[1], ESP_ERR_NO_MEM, TAG, "no memory");
    ESP_RETURN_ON_FALSE(xTaskCreate(dir_task, "radio_dir", TASK_STACK, NULL, TASK_PRIORITY, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    return ESP_OK;
}

esp_err_t radio_dir_search(radio_dir_query_t type, const char *value)
{
    ESP_RETURN_ON_FALSE(s_queue && value, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    request_t req = { .type = REQ_SEARCH, .query = type };
    strlcpy(req.value, value, sizeof(req.value));
    set_state(RADIO_DIR_BUSY);
    return xQueueSend(s_queue, &req, 0) == pdPASS ? ESP_OK : ESP_ERR_TIMEOUT;
}

radio_dir_state_t radio_dir_get_result(const radio_dir_station_t **list, size_t *count, uint32_t *seq)
{
    if (!s_lock) {
        return RADIO_DIR_IDLE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const radio_dir_state_t state = s_state;
    if (list) {
        *list = s_buf[s_published];
    }
    if (count) {
        *count = s_count;
    }
    if (seq) {
        *seq = s_seq;
    }
    xSemaphoreGive(s_lock);
    return state;
}

void radio_dir_count_click(const char *uuid)
{
    if (!s_queue || !uuid || !uuid[0]) {
        return;
    }
    request_t req = { .type = REQ_CLICK };
    strlcpy(req.value, uuid, sizeof(req.value));
    xQueueSend(s_queue, &req, 0);
}
