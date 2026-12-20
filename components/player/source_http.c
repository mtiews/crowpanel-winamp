/*
 * HTTP(S) stream source. A fetch task copies the response body into a PSRAM stream buffer;
 * the decoder reads from that buffer, so short network stalls do not interrupt playback.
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
#define HTTP_PREBUFFER      (64 * 1024)     /* fill level before playback starts */
#define HTTP_CHUNK          4096
#define HTTP_TIMEOUT_MS     10000
#define HTTP_MAX_REDIRECTS  5
#define READ_WAIT_MS        200
#define STALL_TIMEOUT_MS    15000           /* no data for this long = stream lost */

typedef struct {
    source_t base;
    esp_http_client_handle_t client;
    StreamBufferHandle_t buf;
    TaskHandle_t task;
    volatile bool stop;
    volatile bool done;         /* fetch task finished (EOF or error) */
    volatile bool failed;
    bool prebuffered;
    TickType_t last_data;
    char content_type[48];      /* from the response header */
} http_source_t;

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    http_source_t *hs = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(evt->header_key, "Content-Type") == 0) {
        strlcpy(hs->content_type, evt->header_value, sizeof(hs->content_type));
    }
    return ESP_OK;
}

static esp_audio_simple_dec_type_t type_from_content_type(const char *ct)
{
    if (!ct) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    }
    if (strncasecmp(ct, "audio/mpeg", 10) == 0 || strncasecmp(ct, "audio/mp3", 9) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    }
    if (strncasecmp(ct, "audio/aac", 9) == 0 || strncasecmp(ct, "audio/aacp", 10) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    }
    if (strncasecmp(ct, "audio/ogg", 9) == 0 || strncasecmp(ct, "application/ogg", 15) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
    }
    return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
}

static void fetch_task(void *arg)
{
    http_source_t *hs = arg;
    uint8_t *chunk = malloc(HTTP_CHUNK);
    int empty_reads = 0;

    while (chunk && !hs->stop) {
        const int n = esp_http_client_read(hs->client, (char *)chunk, HTTP_CHUNK);
        if (n < 0) {
            ESP_LOGE(TAG, "read error %d", n);
            hs->failed = true;
            break;
        }
        if (n == 0) {
            /* 0 = connection closed or read timeout; give up after a few in a row */
            if (esp_http_client_is_complete_data_received(hs->client) || ++empty_reads >= 3) {
                ESP_LOGI(TAG, "stream ended");
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        empty_reads = 0;
        size_t sent = 0;
        while (sent < (size_t)n && !hs->stop) {
            sent += xStreamBufferSend(hs->buf, chunk + sent, n - sent, pdMS_TO_TICKS(READ_WAIT_MS));
        }
    }
    free(chunk);
    hs->done = true;
    vTaskSuspend(NULL);     /* deleted by http_close() */
}

static int http_read(source_t *src, uint8_t *buf, size_t len)
{
    http_source_t *hs = (http_source_t *)src;

    if (!hs->prebuffered) {
        if (xStreamBufferBytesAvailable(hs->buf) < HTTP_PREBUFFER && !hs->done) {
            vTaskDelay(pdMS_TO_TICKS(READ_WAIT_MS));
            return SOURCE_AGAIN;
        }
        hs->prebuffered = true;
        hs->last_data = xTaskGetTickCount();
        ESP_LOGI(TAG, "prebuffered %u bytes", (unsigned)xStreamBufferBytesAvailable(hs->buf));
    }

    const size_t n = xStreamBufferReceive(hs->buf, buf, len, pdMS_TO_TICKS(READ_WAIT_MS));
    if (n > 0) {
        hs->last_data = xTaskGetTickCount();
        return (int)n;
    }
    if (hs->done) {
        return hs->failed ? SOURCE_ERROR : SOURCE_EOF;
    }
    if (xTaskGetTickCount() - hs->last_data > pdMS_TO_TICKS(STALL_TIMEOUT_MS)) {
        ESP_LOGE(TAG, "no data for %d s, giving up", STALL_TIMEOUT_MS / 1000);
        return SOURCE_ERROR;
    }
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
    free(hs);
}

/* Open the connection and follow redirects; returns the HTTP status or -1 */
static int http_connect(http_source_t *hs)
{
    for (int i = 0; i <= HTTP_MAX_REDIRECTS; i++) {
        if (esp_http_client_open(hs->client, 0) != ESP_OK) {
            return -1;
        }
        if (esp_http_client_fetch_headers(hs->client) < 0) {
            return -1;
        }
        const int status = esp_http_client_get_status_code(hs->client);
        if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) {
            return status;
        }
        if (esp_http_client_set_redirection(hs->client) != ESP_OK) {
            return -1;
        }
        esp_http_client_close(hs->client);
        ESP_LOGI(TAG, "redirect %d", status);
    }
    ESP_LOGE(TAG, "too many redirects");
    return -1;
}

source_t *source_http_open(const char *url)
{
    http_source_t *hs = calloc(1, sizeof(*hs));
    if (!hs) {
        return NULL;
    }
    hs->base = (source_t){ .read = http_read, .close = http_close };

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

    const int status = http_connect(hs);
    if (status != 200) {
        ESP_LOGE(TAG, "cannot open %s (status %d)", url, status);
        goto fail;
    }

    const char *ct = hs->content_type;
    hs->base.type = type_from_content_type(ct);
    if (hs->base.type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        hs->base.type = source_type_from_ext(url);
    }
    if (hs->base.type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        ESP_LOGW(TAG, "unknown content type '%s', assuming MP3", ct);
        hs->base.type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    }
    ESP_LOGI(TAG, "connected, content type '%s'", ct);

    hs->buf = xStreamBufferCreateWithCaps(HTTP_BUF_SIZE, 1, MALLOC_CAP_SPIRAM);
    if (!hs->buf) {
        ESP_LOGE(TAG, "no memory for stream buffer");
        goto fail;
    }
    if (xTaskCreate(fetch_task, "http_fetch", 4096, hs, 7, &hs->task) != pdPASS) {
        hs->task = NULL;
        goto fail;
    }
    return &hs->base;

fail:
    http_close(&hs->base);
    return NULL;
}
