#include "podcast.h"
#include "podcast_priv.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "podcast";

/* Apple's public endpoints, no key needed. The Search API allows ~20 calls per minute. */
#define SEARCH_URL          "https://itunes.apple.com/search?media=podcast&entity=podcast&limit=%d&term=%s"
#define CHART_URL           "https://rss.marketingtools.apple.com/api/v2/%s/podcasts/top/%d/podcasts.json"
#define LOOKUP_URL          "https://itunes.apple.com/lookup?id="
#define MAX_JSON            (768 * 1024)
#define HTTP_TIMEOUT_MS     15000
#define HTTP_MAX_REDIRECTS  6
#define TASK_STACK          8192
#define TASK_PRIORITY       3

typedef enum { REQ_SEARCH, REQ_TOP, REQ_FEED } req_type_t;

typedef struct {
    req_type_t type;
    char value[256];
} request_t;

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_lock;            /* guards the published results */

static podcast_info_t *s_results[2];        /* published + work buffer */
static int s_results_pub;
static size_t s_result_count;
static podcast_state_t s_results_state = PODCAST_IDLE;
static uint32_t s_results_seq;

static podcast_feed_t s_feeds[2];
static int s_feed_pub;
static podcast_state_t s_feed_state = PODCAST_IDLE;
static uint32_t s_feed_seq;

/* ---------- HTTP ---------- */

bool podcast_http_stream(const char *url, podcast_chunk_cb_t cb, void *ctx)
{
    const esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .user_agent = PODCAST_USER_AGENT,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 4096,
        .buffer_size_tx = 2048,         /* the chart lookup URL carries 50 ids */
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return false;
    }
    bool ok = false;
    int status = -1;
    for (int i = 0; i <= HTTP_MAX_REDIRECTS; i++) {
        if (esp_http_client_open(client, 0) != ESP_OK || esp_http_client_fetch_headers(client) < 0) {
            ESP_LOGW(TAG, "cannot connect to %s", url);
            status = -1;
            break;
        }
        status = esp_http_client_get_status_code(client);
        if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) {
            break;
        }
        const esp_err_t err = esp_http_client_set_redirection(client);
        esp_http_client_close(client);
        if (err != ESP_OK) {
            status = -1;
            break;
        }
    }
    if (status == 200) {
        char *buf = malloc(4096);
        ok = buf != NULL;
        for (int n; buf && (n = esp_http_client_read(client, buf, 4096)) > 0;) {
            if (!cb(ctx, buf, (size_t)n)) {
                break;
            }
        }
        free(buf);
    } else if (status > 0) {
        ESP_LOGW(TAG, "%s: HTTP %d", url, status);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ok;
}

typedef struct {
    char *buf;
    size_t len, cap, max;
} collect_t;

static bool collect(void *ctx, const char *data, size_t len)
{
    collect_t *c = ctx;
    if (c->len + len + 1 > c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 64 * 1024;
        while (cap < c->len + len + 1) {
            cap *= 2;
        }
        if (cap > c->max + 1) {
            cap = c->max + 1;
        }
        if (c->len + len + 1 > cap) {
            ESP_LOGW(TAG, "response too large");
            return false;
        }
        char *p = heap_caps_realloc(c->buf, cap, MALLOC_CAP_SPIRAM);
        if (!p) {
            return false;
        }
        c->buf = p;
        c->cap = cap;
    }
    memcpy(c->buf + c->len, data, len);
    c->len += len;
    return true;
}

char *podcast_http_get(const char *url, size_t max, size_t *len)
{
    collect_t c = { .max = max };
    if (!podcast_http_stream(url, collect, &c) || c.len == 0) {
        free(c.buf);
        return NULL;
    }
    c.buf[c.len] = '\0';
    if (len) {
        *len = c.len;
    }
    return c.buf;
}

static void *psram_malloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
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

/* ---------- directory ---------- */

static void copy_json_str(char *dst, size_t size, const cJSON *obj, const char *key)
{
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItem(obj, key));
    strlcpy(dst, v ? v : "", size);
}

/* iTunes search/lookup response: {"results":[{collectionName, artistName, feedUrl}, ...]} */
static size_t parse_itunes(const char *body, size_t len, podcast_info_t *out, size_t max)
{
    cJSON *root = cJSON_ParseWithLength(body, len);
    size_t count = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(root, "results")) {
        if (count >= max) {
            break;
        }
        podcast_info_t *p = &out[count];
        copy_json_str(p->feed, sizeof(p->feed), item, "feedUrl");
        copy_json_str(p->title, sizeof(p->title), item, "collectionName");
        copy_json_str(p->author, sizeof(p->author), item, "artistName");
        if (p->feed[0] && p->title[0] && strlen(p->feed) < sizeof(p->feed) - 1) {
            count++;
        }
    }
    cJSON_Delete(root);
    return count;
}

static void publish_results(size_t count, bool ok)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (ok) {
        s_results_pub = 1 - s_results_pub;
        s_result_count = count;
        s_results_state = PODCAST_DONE;
        s_results_seq++;
    } else {
        s_results_state = PODCAST_ERROR;
    }
    xSemaphoreGive(s_lock);
}

static void do_search(const char *term)
{
    char enc[3 * 64 + 1];
    url_encode(term, enc, sizeof(enc));
    char url[384];
    snprintf(url, sizeof(url), SEARCH_URL, PODCAST_MAX_RESULTS, enc);
    size_t len = 0;
    char *body = podcast_http_get(url, MAX_JSON, &len);
    if (!body) {
        publish_results(0, false);
        return;
    }
    const size_t count = parse_itunes(body, len, s_results[1 - s_results_pub], PODCAST_MAX_RESULTS);
    free(body);
    ESP_LOGI(TAG, "search \"%s\": %u podcast(s)", term, (unsigned)count);
    publish_results(count, true);
}

/* The charts only carry Apple ids; one lookup call turns them into feed URLs */
static void do_top(const char *country)
{
    char url[384];
    snprintf(url, sizeof(url), CHART_URL, country, PODCAST_MAX_RESULTS);
    size_t len = 0;
    char *body = podcast_http_get(url, MAX_JSON, &len);
    if (!body) {
        publish_results(0, false);
        return;
    }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    char ids[PODCAST_MAX_RESULTS][16];
    size_t id_count = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "feed"), "results")) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
        if (id && strlen(id) < sizeof(ids[0]) && id_count < PODCAST_MAX_RESULTS) {
            strlcpy(ids[id_count++], id, sizeof(ids[0]));
        }
    }
    cJSON_Delete(root);
    if (id_count == 0) {
        publish_results(0, false);
        return;
    }

    char lookup[sizeof(LOOKUP_URL) + PODCAST_MAX_RESULTS * 16 + 32] = LOOKUP_URL;
    for (size_t i = 0; i < id_count; i++) {
        if (i) {
            strlcat(lookup, ",", sizeof(lookup));
        }
        strlcat(lookup, ids[i], sizeof(lookup));
    }
    strlcat(lookup, "&entity=podcast&country=", sizeof(lookup));
    strlcat(lookup, country, sizeof(lookup));
    body = podcast_http_get(lookup, MAX_JSON, &len);
    if (!body) {
        publish_results(0, false);
        return;
    }

    /* Lookup results come in any order: sort them back into chart order */
    podcast_info_t *out = s_results[1 - s_results_pub];
    size_t count = 0;
    root = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *results = cJSON_GetObjectItem(root, "results");
    for (size_t i = 0; i < id_count && count < PODCAST_MAX_RESULTS; i++) {
        const double want = strtod(ids[i], NULL);
        cJSON_ArrayForEach(item, results) {
            if (cJSON_GetNumberValue(cJSON_GetObjectItem(item, "collectionId")) != want) {
                continue;
            }
            podcast_info_t *p = &out[count];
            copy_json_str(p->feed, sizeof(p->feed), item, "feedUrl");
            copy_json_str(p->title, sizeof(p->title), item, "collectionName");
            copy_json_str(p->author, sizeof(p->author), item, "artistName");
            if (p->feed[0] && p->title[0] && strlen(p->feed) < sizeof(p->feed) - 1) {
                count++;
            }
            break;
        }
    }
    cJSON_Delete(root);
    ESP_LOGI(TAG, "top %s: %u podcast(s)", country, (unsigned)count);
    publish_results(count, true);
}

static void do_feed(const char *url)
{
    podcast_feed_t *out = &s_feeds[1 - s_feed_pub];
    const bool ok = podcast_feed_parse(url, out);
    if (ok) {
        ESP_LOGI(TAG, "feed \"%s\": %u episode(s), %u skipped", out->title, (unsigned)out->count,
                 (unsigned)out->skipped);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (ok) {
        s_feed_pub = 1 - s_feed_pub;
        s_feed_state = PODCAST_DONE;
        s_feed_seq++;
    } else {
        s_feed_state = PODCAST_ERROR;
    }
    xSemaphoreGive(s_lock);
}

static void podcast_task(void *arg)
{
    request_t req;
    for (;;) {
        xQueueReceive(s_queue, &req, portMAX_DELAY);
        switch (req.type) {
        case REQ_SEARCH:
            do_search(req.value);
            break;
        case REQ_TOP:
            do_top(req.value);
            break;
        case REQ_FEED:
            do_feed(req.value);
            break;
        }
    }
}

static esp_err_t enqueue(req_type_t type, const char *value)
{
    ESP_RETURN_ON_FALSE(s_queue && value, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    request_t req = { .type = type };
    strlcpy(req.value, value, sizeof(req.value));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (type == REQ_FEED) {
        s_feed_state = PODCAST_BUSY;
    } else {
        s_results_state = PODCAST_BUSY;
    }
    xSemaphoreGive(s_lock);
    return xQueueSend(s_queue, &req, 0) == pdPASS ? ESP_OK : ESP_ERR_TIMEOUT;
}

/* ---------- public ---------- */

esp_err_t podcast_init(const char *opml_path)
{
    ESP_RETURN_ON_FALSE(!s_queue, ESP_ERR_INVALID_STATE, TAG, "already initialized");
    /* Same hooks as radio_dir (they are global): keep cJSON's many small allocations in PSRAM */
    cJSON_Hooks hooks = { .malloc_fn = psram_malloc, .free_fn = free };
    cJSON_InitHooks(&hooks);

    s_lock = xSemaphoreCreateMutex();
    s_queue = xQueueCreate(4, sizeof(request_t));
    for (int i = 0; i < 2; i++) {
        s_results[i] = heap_caps_calloc(PODCAST_MAX_RESULTS, sizeof(podcast_info_t), MALLOC_CAP_SPIRAM);
        s_feeds[i].items = heap_caps_calloc(PODCAST_MAX_EPISODES, sizeof(podcast_episode_t), MALLOC_CAP_SPIRAM);
        ESP_RETURN_ON_FALSE(s_results[i] && s_feeds[i].items, ESP_ERR_NO_MEM, TAG, "no memory");
    }
    ESP_RETURN_ON_FALSE(s_lock && s_queue, ESP_ERR_NO_MEM, TAG, "no memory");
    podcast_subs_load(opml_path);
    ESP_RETURN_ON_FALSE(xTaskCreate(podcast_task, "podcast", TASK_STACK, NULL, TASK_PRIORITY, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    return ESP_OK;
}

esp_err_t podcast_search(const char *term)
{
    return enqueue(REQ_SEARCH, term);
}

esp_err_t podcast_top(const char *country)
{
    return enqueue(REQ_TOP, country);
}

esp_err_t podcast_load_feed(const char *feed_url)
{
    return enqueue(REQ_FEED, feed_url);
}

podcast_state_t podcast_get_results(const podcast_info_t **list, size_t *count, uint32_t *seq)
{
    if (!s_lock) {
        return PODCAST_IDLE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const podcast_state_t state = s_results_state;
    if (list) {
        *list = s_results[s_results_pub];
    }
    if (count) {
        *count = s_result_count;
    }
    if (seq) {
        *seq = s_results_seq;
    }
    xSemaphoreGive(s_lock);
    return state;
}

podcast_state_t podcast_get_feed(const podcast_feed_t **feed, uint32_t *seq)
{
    if (!s_lock) {
        return PODCAST_IDLE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const podcast_state_t state = s_feed_state;
    if (feed) {
        *feed = &s_feeds[s_feed_pub];
    }
    if (seq) {
        *seq = s_feed_seq;
    }
    xSemaphoreGive(s_lock);
    return state;
}
