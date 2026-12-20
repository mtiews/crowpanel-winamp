/*
 * HTTP(S) stream source for internet radio.
 *
 * A fetch task copies the response body into a PSRAM stream buffer; the decoder reads from that
 * buffer, so network stalls of a few seconds do not interrupt playback. Live streams (no
 * Content-Length) are reconnected automatically when the connection drops.
 *
 * ICY (Shoutcast/Icecast) metadata is requested; the metadata blocks are removed from the audio
 * data and the current title is reported via the metadata callback.
 */
#include "source.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

static const char *TAG = "src_http";

#define HTTP_BUF_SIZE       (256 * 1024)    /* ~10 s at 192 kbit/s */
#define HTTP_PREBUFFER      (64 * 1024)     /* fill level before playback (re)starts */
#define HTTP_CHUNK          4096
#define HTTP_TIMEOUT_MS     10000
#define HTTP_MAX_REDIRECTS  5
#define READ_WAIT_MS        200
#define STALL_TIMEOUT_MS    60000           /* no data for this long = give up */
#define RECONNECT_MIN_MS    1000
#define RECONNECT_MAX_MS    10000
#define META_MAX            (255 * 16)      /* ICY metadata block: length byte * 16 */
#define TEXT_MAX            128

typedef struct {
    source_t base;
    char *url;
    esp_http_client_handle_t client;
    StreamBufferHandle_t buf;
    TaskHandle_t task;
    volatile bool stop;
    volatile bool done;         /* fetch task finished (EOF or error) */
    volatile bool failed;
    bool live;                  /* no Content-Length: reconnect when it ends */
    bool prebuffered;
    TickType_t last_data;

    /* response headers of the current connection */
    char content_type[48];
    char icy_name[TEXT_MAX];
    int icy_metaint;

    /* ICY demux state */
    int audio_left;             /* audio bytes until the next metadata block */
    int meta_len;               /* -1: expecting the length byte */
    int meta_got;
    char *meta;
    char title[TEXT_MAX];

    source_meta_cb_t meta_cb;
    void *meta_ctx;
} http_source_t;

/* ---------- text helpers ---------- */

static bool is_valid_utf8(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int n = (*p < 0x80) ? 0 : ((*p & 0xE0) == 0xC0) ? 1 : ((*p & 0xF0) == 0xE0) ? 2 :
                ((*p & 0xF8) == 0xF0) ? 3 : -1;
        if (n < 0) {
            return false;
        }
        p++;
        while (n--) {
            if ((*p & 0xC0) != 0x80) {
                return false;
            }
            p++;
        }
    }
    return true;
}

/* Copy src to dst as UTF-8; src is treated as Latin-1 when it is not valid UTF-8 */
static void copy_as_utf8(char *dst, size_t dst_size, const char *src)
{
    if (is_valid_utf8(src)) {
        strlcpy(dst, src, dst_size);
        return;
    }
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p && o + 3 < dst_size; p++) {
        if (*p < 0x80) {
            dst[o++] = (char)*p;
        } else {
            dst[o++] = (char)(0xC0 | (*p >> 6));
            dst[o++] = (char)(0x80 | (*p & 0x3F));
        }
    }
    dst[o] = '\0';
}

/* ---------- HTTP connection ---------- */

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    http_source_t *hs = evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_HEADER) {
        return ESP_OK;
    }
    if (strcasecmp(evt->header_key, "Content-Type") == 0) {
        strlcpy(hs->content_type, evt->header_value, sizeof(hs->content_type));
    } else if (strcasecmp(evt->header_key, "icy-metaint") == 0) {
        hs->icy_metaint = atoi(evt->header_value);
    } else if (strcasecmp(evt->header_key, "icy-name") == 0) {
        copy_as_utf8(hs->icy_name, sizeof(hs->icy_name), evt->header_value);
    }
    return ESP_OK;
}

static esp_audio_simple_dec_type_t type_from_content_type(const char *ct)
{
    if (strncasecmp(ct, "audio/mpeg", 10) == 0 || strncasecmp(ct, "audio/mp3", 9) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    }
    if (strncasecmp(ct, "audio/aac", 9) == 0) {     /* also audio/aacp */
        return ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    }
    if (strncasecmp(ct, "audio/ogg", 9) == 0 || strncasecmp(ct, "application/ogg", 15) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
    }
    return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
}

/* Open the original URL and follow redirects; returns the HTTP status or -1 */
static int http_connect(http_source_t *hs)
{
    hs->content_type[0] = '\0';
    hs->icy_metaint = 0;
    esp_http_client_set_url(hs->client, hs->url);

    for (int i = 0; i <= HTTP_MAX_REDIRECTS; i++) {
        if (esp_http_client_open(hs->client, 0) != ESP_OK) {
            return -1;
        }
        if (esp_http_client_fetch_headers(hs->client) < 0) {
            esp_http_client_close(hs->client);
            return -1;
        }
        const int status = esp_http_client_get_status_code(hs->client);
        if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) {
            if (status == 200) {
                /* (re)start the ICY demux for this connection */
                hs->audio_left = hs->icy_metaint;
                hs->meta_len = -1;
            } else {
                esp_http_client_close(hs->client);
            }
            return status;
        }
        if (esp_http_client_set_redirection(hs->client) != ESP_OK) {
            esp_http_client_close(hs->client);
            return -1;
        }
        esp_http_client_close(hs->client);
        ESP_LOGI(TAG, "redirect %d", status);
    }
    ESP_LOGE(TAG, "too many redirects");
    return -1;
}

/* ---------- ICY metadata ---------- */

static void handle_metadata(http_source_t *hs)
{
    hs->meta[hs->meta_got] = '\0';
    const char *start = strstr(hs->meta, "StreamTitle='");
    if (!start) {
        return;
    }
    start += strlen("StreamTitle='");
    const char *end = strstr(start, "';");
    if (!end) {
        end = start + strlen(start);
    }
    char raw[TEXT_MAX];
    const size_t len = (size_t)(end - start) < sizeof(raw) - 1 ? (size_t)(end - start) : sizeof(raw) - 1;
    memcpy(raw, start, len);
    raw[len] = '\0';

    char title[TEXT_MAX];
    copy_as_utf8(title, sizeof(title), raw);
    if (strcmp(title, hs->title) != 0) {
        strlcpy(hs->title, title, sizeof(hs->title));
        ESP_LOGI(TAG, "title: %s", hs->title);
        if (hs->meta_cb) {
            hs->meta_cb(hs->meta_ctx, hs->icy_name, hs->title);
        }
    }
}

static void push_audio(http_source_t *hs, const uint8_t *data, size_t len)
{
    size_t sent = 0;
    while (sent < len && !hs->stop) {
        sent += xStreamBufferSend(hs->buf, data + sent, len - sent, pdMS_TO_TICKS(READ_WAIT_MS));
    }
}

/* Split a received chunk into audio and ICY metadata */
static void process_chunk(http_source_t *hs, const uint8_t *data, size_t len)
{
    if (hs->icy_metaint <= 0) {
        push_audio(hs, data, len);
        return;
    }
    while (len > 0) {
        if (hs->audio_left > 0) {
            const size_t n = len < (size_t)hs->audio_left ? len : (size_t)hs->audio_left;
            push_audio(hs, data, n);
            hs->audio_left -= n;
            data += n;
            len -= n;
        } else if (hs->meta_len < 0) {
            hs->meta_len = *data * 16;
            hs->meta_got = 0;
            data++;
            len--;
            if (hs->meta_len == 0) {
                hs->audio_left = hs->icy_metaint;
                hs->meta_len = -1;
            }
        } else {
            const size_t want = hs->meta_len - hs->meta_got;
            const size_t n = len < want ? len : want;
            memcpy(hs->meta + hs->meta_got, data, n);
            hs->meta_got += n;
            data += n;
            len -= n;
            if (hs->meta_got == hs->meta_len) {
                handle_metadata(hs);
                hs->audio_left = hs->icy_metaint;
                hs->meta_len = -1;
            }
        }
    }
}

/* ---------- fetch task ---------- */

/* Wait, checking the stop flag; returns false when stopped */
static bool wait_unless_stopped(http_source_t *hs, uint32_t ms)
{
    for (uint32_t t = 0; t < ms && !hs->stop; t += 100) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return !hs->stop;
}

static void fetch_task(void *arg)
{
    http_source_t *hs = arg;
    uint8_t *chunk = malloc(HTTP_CHUNK);
    int empty_reads = 0;
    uint32_t backoff = RECONNECT_MIN_MS;
    bool connected = true;  /* source_http_open() already connected */

    while (chunk && !hs->stop) {
        if (!connected) {
            if (!wait_unless_stopped(hs, backoff)) {
                break;
            }
            ESP_LOGI(TAG, "reconnecting");
            if (http_connect(hs) == 200) {
                ESP_LOGI(TAG, "reconnected");
                connected = true;
                backoff = RECONNECT_MIN_MS;
                empty_reads = 0;
            } else {
                backoff = backoff * 2 > RECONNECT_MAX_MS ? RECONNECT_MAX_MS : backoff * 2;
            }
            continue;
        }

        const int n = esp_http_client_read(hs->client, (char *)chunk, HTTP_CHUNK);
        bool lost = false;
        if (n < 0) {
            ESP_LOGW(TAG, "read error %d", n);
            lost = true;
        } else if (n == 0) {
            /* 0 = connection closed or read timeout; treat a few in a row as closed */
            if (!hs->live && esp_http_client_is_complete_data_received(hs->client)) {
                ESP_LOGI(TAG, "download complete");
                break;
            }
            if (++empty_reads >= 3) {
                ESP_LOGW(TAG, "connection closed");
                lost = true;
            } else {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
        }
        if (lost) {
            esp_http_client_close(hs->client);
            if (!hs->live) {
                hs->failed = true;
                break;
            }
            connected = false;
            continue;
        }
        empty_reads = 0;
        process_chunk(hs, chunk, n);
    }
    free(chunk);
    hs->done = true;
    vTaskSuspend(NULL);     /* deleted by http_close() */
}

/* ---------- source interface ---------- */

static int http_read(source_t *src, uint8_t *buf, size_t len)
{
    http_source_t *hs = (http_source_t *)src;

    if (!hs->prebuffered) {
        if (xStreamBufferBytesAvailable(hs->buf) < HTTP_PREBUFFER && !hs->done) {
            if (xTaskGetTickCount() - hs->last_data > pdMS_TO_TICKS(STALL_TIMEOUT_MS)) {
                ESP_LOGE(TAG, "no data for %d s, giving up", STALL_TIMEOUT_MS / 1000);
                return SOURCE_ERROR;
            }
            vTaskDelay(pdMS_TO_TICKS(READ_WAIT_MS));
            return SOURCE_AGAIN;
        }
        hs->prebuffered = true;
        ESP_LOGI(TAG, "buffered %u bytes, playing", (unsigned)xStreamBufferBytesAvailable(hs->buf));
    }

    const size_t n = xStreamBufferReceive(hs->buf, buf, len, pdMS_TO_TICKS(READ_WAIT_MS));
    if (n > 0) {
        hs->last_data = xTaskGetTickCount();
        return (int)n;
    }
    if (hs->done) {
        return hs->failed ? SOURCE_ERROR : SOURCE_EOF;
    }
    /* Buffer ran empty: refill completely instead of stuttering */
    ESP_LOGW(TAG, "buffer underrun, rebuffering");
    hs->prebuffered = false;
    return SOURCE_AGAIN;
}

static void http_close(source_t *src)
{
    http_source_t *hs = (http_source_t *)src;
    hs->stop = true;
    if (hs->task) {
        while (!hs->done) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        vTaskDelete(hs->task);
    }
    if (hs->client) {
        esp_http_client_close(hs->client);
        esp_http_client_cleanup(hs->client);
    }
    if (hs->buf) {
        vStreamBufferDeleteWithCaps(hs->buf);
    }
    free(hs->meta);
    free(hs->url);
    free(hs);
}

source_t *source_http_open(const char *url, source_meta_cb_t meta_cb, void *meta_ctx)
{
    http_source_t *hs = calloc(1, sizeof(*hs));
    if (!hs) {
        return NULL;
    }
    hs->base = (source_t){ .read = http_read, .close = http_close };
    hs->meta_cb = meta_cb;
    hs->meta_ctx = meta_ctx;
    hs->url = strdup(url);
    hs->meta = malloc(META_MAX + 1);
    if (!hs->url || !hs->meta) {
        goto fail;
    }

    const esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .buffer_size = HTTP_CHUNK,
        .user_agent = "CrowPanelPlayer/0.1",
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,  /* redirects are handled in http_connect() */
        .event_handler = on_http_event,
        .user_data = hs,
    };
    hs->client = esp_http_client_init(&cfg);
    if (!hs->client) {
        goto fail;
    }
    esp_http_client_set_header(hs->client, "Icy-MetaData", "1");

    const int status = http_connect(hs);
    if (status != 200) {
        ESP_LOGE(TAG, "cannot open %s (status %d)", url, status);
        goto fail;
    }
    hs->live = esp_http_client_get_content_length(hs->client) <= 0;

    const char *ct = hs->content_type;
    hs->base.type = type_from_content_type(ct);
    if (hs->base.type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        hs->base.type = source_type_from_ext(url);
    }
    if (hs->base.type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        ESP_LOGW(TAG, "unknown content type '%s', assuming MP3", ct);
        hs->base.type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    }
    ESP_LOGI(TAG, "connected: '%s', %s, %s, metaint %d", hs->icy_name, ct,
             hs->live ? "live" : "file", hs->icy_metaint);
    if (meta_cb && hs->icy_name[0]) {
        meta_cb(meta_ctx, hs->icy_name, "");
    }

    hs->buf = xStreamBufferCreateWithCaps(HTTP_BUF_SIZE, 1, MALLOC_CAP_SPIRAM);
    if (!hs->buf) {
        ESP_LOGE(TAG, "no memory for stream buffer");
        goto fail;
    }
    hs->last_data = xTaskGetTickCount();
    if (xTaskCreate(fetch_task, "http_fetch", 4096, hs, 7, &hs->task) != pdPASS) {
        hs->task = NULL;
        goto fail;
    }
    return &hs->base;

fail:
    http_close(&hs->base);
    return NULL;
}
