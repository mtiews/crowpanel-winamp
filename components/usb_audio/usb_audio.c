#include "usb_audio.h"
#include "usb_keys.h"

#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/uac_host.h"
#include "usb/usb_host.h"

static const char *TAG = "usb_audio";

#define TASK_PRIORITY       5
/* USB runs on core 1: its interrupt must not share core 0 with the display (LCD VSYNC) */
#define USB_CORE            1
#define BUFFER_MS           200     /* driver ring buffer */
#define MAX_DEVICE_RATE     48000
#define DEVICE_VOLUME       100     /* device at full volume; loudness is set by the player gain */

typedef struct {
    bool driver_event;
    uint8_t addr;
    uint8_t iface_num;
    int event;
    uac_host_device_handle_t handle;
} event_t;

static QueueHandle_t s_events;
static SemaphoreHandle_t s_lock;            /* guards everything below */

static uac_host_device_handle_t s_dev;      /* open speaker, NULL if none */
static uac_host_dev_alt_param_t s_alt;      /* format used */
static char s_name[64];
static bool s_streaming;
static bool s_volume_set;                   /* volume/mute sent once per connection */
static uint32_t s_src_rate, s_dev_rate;

/* Linear resampler state */
static uint32_t s_step_q16;                 /* source frames per device frame, Q16 */
static uint32_t s_pos_q16;
static int16_t s_prev[2];

static uint8_t *s_conv;                     /* converted output */
static size_t s_conv_size;

#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

/* ---------- device selection ---------- */

static bool alt_supports(const uac_host_dev_alt_param_t *p, uint32_t rate)
{
    if (p->sample_freq_type == 0) {
        return rate >= p->sample_freq_lower && rate <= p->sample_freq_upper;
    }
    for (int i = 0; i < p->sample_freq_type && i < CONFIG_UAC_FREQ_NUM_MAX; i++) {
        if (p->sample_freq[i] == rate) {
            return true;
        }
    }
    return false;
}

/* Best PCM format of the device: stereo and 16 bit preferred */
static bool pick_alt(uac_host_device_handle_t dev, uac_host_dev_alt_param_t *best)
{
    uac_host_dev_info_t info;
    if (uac_host_get_device_info(dev, &info) != ESP_OK) {
        return false;
    }
    int best_score = -1;
    for (uint8_t alt = 1; alt <= info.iface_alt_num; alt++) {
        uac_host_dev_alt_param_t p;
        if (uac_host_get_device_alt_param(dev, alt, &p) != ESP_OK || p.format != 1 ||
            p.subframe_size < 2 || p.subframe_size > 4 || p.channels == 0) {
            continue;
        }
        const int score = (p.channels == 2 ? 2 : 0) + (p.subframe_size == 2 ? 1 : 0);
        if (score > best_score) {
            best_score = score;
            *best = p;
        }
    }
    return best_score >= 0;
}

static uint32_t pick_rate(uint32_t src_rate)
{
    if (alt_supports(&s_alt, src_rate)) {
        return src_rate;
    }
    static const uint32_t preferred[] = { 48000, 44100, 32000 };
    for (size_t i = 0; i < sizeof(preferred) / sizeof(preferred[0]); i++) {
        if (alt_supports(&s_alt, preferred[i])) {
            return preferred[i];
        }
    }
    return s_alt.sample_freq_type ? s_alt.sample_freq[0] : s_alt.sample_freq_upper;
}

/* ---------- events ---------- */

static void on_device_event(uac_host_device_handle_t handle, const uac_host_device_event_t event, void *arg)
{
    if (event == UAC_HOST_DRIVER_EVENT_DISCONNECTED) {
        const event_t ev = { .driver_event = false, .event = event, .handle = handle };
        xQueueSend(s_events, &ev, 0);
    } else if (event == UAC_HOST_DEVICE_EVENT_TRANSFER_ERROR) {
        ESP_LOGW(TAG, "transfer error");
    }
}

static void on_driver_event(uint8_t addr, uint8_t iface_num, const uac_host_driver_event_t event, void *arg)
{
    const event_t ev = { .driver_event = true, .addr = addr, .iface_num = iface_num, .event = event };
    xQueueSend(s_events, &ev, 0);
}

static void speaker_connected(uint8_t addr, uint8_t iface_num)
{
    LOCK();
    const bool busy = s_dev != NULL;
    UNLOCK();
    if (busy) {
        ESP_LOGW(TAG, "second speaker ignored");
        return;
    }

    /* Ring buffer sized for the largest format we may use */
    const uac_host_device_config_t cfg = {
        .addr = addr,
        .iface_num = iface_num,
        .buffer_size = MAX_DEVICE_RATE * 2 * 4 * BUFFER_MS / 1000,
        .buffer_threshold = MAX_DEVICE_RATE * 2 * 4 * BUFFER_MS / 4000,
        .callback = on_device_event,
        .buffer_heap_caps = MALLOC_CAP_SPIRAM,
    };
    uac_host_device_handle_t dev = NULL;
    if (uac_host_device_open(&cfg, &dev) != ESP_OK) {
        ESP_LOGE(TAG, "cannot open speaker (only USB Audio Class 1.0 is supported)");
        return;
    }
    uac_host_printf_device_param(dev);

    uac_host_dev_alt_param_t alt;
    if (!pick_alt(dev, &alt)) {
        ESP_LOGE(TAG, "speaker has no usable PCM format");
        uac_host_device_close(dev);
        return;
    }
    uac_host_dev_info_t info;
    char name[sizeof(s_name)] = "";
    if (uac_host_get_device_info(dev, &info) == ESP_OK) {
        size_t n = 0;
        for (; n < sizeof(name) - 1 && info.iProduct[n]; n++) {
            name[n] = (info.iProduct[n] >= 0x20 && info.iProduct[n] < 0x7f) ? (char)info.iProduct[n] : '?';
        }
        name[n] = '\0';
    }

    LOCK();
    s_dev = dev;
    s_alt = alt;
    s_streaming = false;
    s_volume_set = false;
    strlcpy(s_name, name[0] ? name : "USB speaker", sizeof(s_name));
    UNLOCK();
    ESP_LOGI(TAG, "speaker \"%s\": %u ch, %u bit", s_name, alt.channels, alt.bit_resolution);
}

static void speaker_gone(uac_host_device_handle_t handle)
{
    LOCK();
    if (handle == s_dev) {
        ESP_LOGI(TAG, "speaker \"%s\" disconnected", s_name);
        s_dev = NULL;
        s_streaming = false;
        s_name[0] = '\0';
    }
    UNLOCK();
    uac_host_device_close(handle);
}

static void event_task(void *arg)
{
    const uac_host_driver_config_t cfg = {
        .create_background_task = true,
        .task_priority = TASK_PRIORITY,
        .stack_size = 4096,
        .core_id = USB_CORE,
        .callback = on_driver_event,
    };
    if (uac_host_install(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "UAC driver install failed");
        vTaskDelete(NULL);
    }
    event_t ev;
    for (;;) {
        xQueueReceive(s_events, &ev, portMAX_DELAY);
        if (ev.driver_event) {
            if (ev.event == UAC_HOST_DRIVER_EVENT_TX_CONNECTED) {
                speaker_connected(ev.addr, ev.iface_num);
            }
        } else {
            speaker_gone(ev.handle);
        }
    }
}

static void usb_lib_task(void *arg)
{
    /* Installed here so the USB interrupt is allocated on this task's core */
    const usb_host_config_t host_cfg = {
        .intr_flags = ESP_INTR_FLAG_LOWMED,
    };
    const esp_err_t err = usb_host_install(&host_cfg);
    xTaskNotify((TaskHandle_t)arg, (uint32_t)err, eSetValueWithOverwrite);
    if (err != ESP_OK) {
        vTaskDelete(NULL);
    }
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            usb_host_device_free_all();
        }
    }
}

/* ---------- public ---------- */

esp_err_t usb_audio_init(void)
{
    ESP_RETURN_ON_FALSE(!s_lock, ESP_ERR_INVALID_STATE, TAG, "already initialized");
    s_lock = xSemaphoreCreateMutex();
    s_events = xQueueCreate(8, sizeof(event_t));
    ESP_RETURN_ON_FALSE(s_lock && s_events, ESP_ERR_NO_MEM, TAG, "no memory");

    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, xTaskGetCurrentTaskHandle(),
                                                TASK_PRIORITY, NULL, USB_CORE) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    uint32_t install_err = ESP_FAIL;
    xTaskNotifyWait(0, 0, &install_err, portMAX_DELAY);
    ESP_RETURN_ON_ERROR((esp_err_t)install_err, TAG, "USB host install failed");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(event_task, "usb_audio", 4096, NULL, TASK_PRIORITY - 1, NULL,
                                                USB_CORE) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    if (usb_keys_init(USB_CORE, TASK_PRIORITY) != ESP_OK) {
        ESP_LOGW(TAG, "speaker media keys not available");
    }
    ESP_LOGI(TAG, "USB host ready, waiting for a speaker");
    return ESP_OK;
}

bool usb_audio_connected(void)
{
    if (!s_lock) {
        return false;
    }
    LOCK();
    const bool c = s_dev != NULL;
    UNLOCK();
    return c;
}

void usb_audio_get_name(char *out, size_t size)
{
    out[0] = '\0';
    if (s_lock) {
        LOCK();
        strlcpy(out, s_name, size);
        UNLOCK();
    }
}

esp_err_t usb_audio_start(uint32_t sample_rate_hz)
{
    ESP_RETURN_ON_FALSE(s_lock && sample_rate_hz > 0, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    LOCK();
    esp_err_t err = ESP_OK;
    if (!s_dev) {
        err = ESP_ERR_INVALID_STATE;
    } else if (s_streaming && sample_rate_hz != s_src_rate && pick_rate(sample_rate_hz) == s_dev_rate) {
        /* Same device rate: only the resampler changes. Restarting the stream (suspend/resume)
         * made the Teufel MYND drop its own volume to 0 now and then. */
        s_src_rate = sample_rate_hz;
        s_step_q16 = (uint32_t)(((uint64_t)sample_rate_hz << 16) / s_dev_rate);
        s_pos_q16 = 0;
        s_prev[0] = s_prev[1] = 0;
        ESP_LOGI(TAG, "resampling %lu Hz -> %lu Hz", (unsigned long)sample_rate_hz, (unsigned long)s_dev_rate);
    } else if (!s_streaming || sample_rate_hz != s_src_rate) {
        if (s_streaming) {
            uac_host_device_stop(s_dev);
            s_streaming = false;
        }
        const uint32_t dev_rate = pick_rate(sample_rate_hz);
        const uac_host_stream_config_t stream = {
            .channels = s_alt.channels,
            .bit_resolution = s_alt.bit_resolution,
            .sample_freq = dev_rate,
        };
        err = uac_host_device_start(s_dev, &stream);
        if (err == ESP_OK) {
            if (!s_volume_set) {
                /* Only once: the MYND ties its own volume to this control, and repeating it on
                 * every stream start dropped that volume to 0 now and then */
                uac_host_device_set_mute(s_dev, false);
                uac_host_device_set_volume(s_dev, DEVICE_VOLUME);   /* not every device has one */
                int16_t vol_db = 0;
                if (uac_host_device_get_volume_db(s_dev, &vol_db) == ESP_OK) {
                    ESP_LOGI(TAG, "device volume %.1f dB", vol_db / 256.0f);
                }
                s_volume_set = true;
            }
            s_streaming = true;
            s_src_rate = sample_rate_hz;
            s_dev_rate = dev_rate;
            s_step_q16 = (uint32_t)(((uint64_t)sample_rate_hz << 16) / dev_rate);
            s_pos_q16 = 0;
            s_prev[0] = s_prev[1] = 0;
            ESP_LOGI(TAG, "streaming %lu Hz -> %lu Hz, %u ch, %u bit", (unsigned long)sample_rate_hz,
                     (unsigned long)dev_rate, s_alt.channels, s_alt.bit_resolution);
        } else {
            ESP_LOGE(TAG, "stream start failed: %s", esp_err_to_name(err));
        }
    }
    UNLOCK();
    return err;
}

/* Store one frame in the device format */
static inline uint8_t *put_frame(uint8_t *p, int32_t l, int32_t r)
{
    const uint8_t ch = s_alt.channels;
    const uint8_t sub = s_alt.subframe_size;
    for (uint8_t c = 0; c < ch; c++) {
        int32_t v = ch == 1 ? (l + r) / 2 : (c == 0 ? l : (c == 1 ? r : 0));
        v <<= (sub - 2) * 8;    /* 16 bit -> subframe size, little endian */
        for (uint8_t b = 0; b < sub; b++) {
            *p++ = (uint8_t)(v >> (8 * b));
        }
    }
    return p;
}

esp_err_t usb_audio_write(const int16_t *frames, size_t frame_count, uint32_t timeout_ms)
{
    if (!s_lock || frame_count == 0) {
        return s_lock ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    LOCK();
    if (!s_dev || !s_streaming) {
        UNLOCK();
        return ESP_ERR_INVALID_STATE;
    }

    const size_t frame_bytes = s_alt.channels * s_alt.subframe_size;
    const size_t max_out = (size_t)(((uint64_t)frame_count << 16) / s_step_q16) + 2;
    if (max_out * frame_bytes > s_conv_size) {
        free(s_conv);
        s_conv_size = max_out * frame_bytes;
        s_conv = heap_caps_malloc(s_conv_size, MALLOC_CAP_SPIRAM);
        if (!s_conv) {
            s_conv_size = 0;
            UNLOCK();
            return ESP_ERR_NO_MEM;
        }
    }

    uint8_t *p = s_conv;
    if (s_src_rate == s_dev_rate) {
        for (size_t i = 0; i < frame_count; i++) {
            p = put_frame(p, frames[2 * i], frames[2 * i + 1]);
        }
    } else {
        /* Linear interpolation between the previous and the current source frame */
        const uint32_t end = (uint32_t)frame_count << 16;
        while (s_pos_q16 < end) {
            const size_t i = s_pos_q16 >> 16;
            const int32_t frac = s_pos_q16 & 0xFFFF;
            const int32_t al = i ? frames[2 * (i - 1)] : s_prev[0];
            const int32_t ar = i ? frames[2 * (i - 1) + 1] : s_prev[1];
            const int32_t bl = frames[2 * i], br = frames[2 * i + 1];
            p = put_frame(p, al + (int32_t)(((int64_t)(bl - al) * frac) >> 16),
                          ar + (int32_t)(((int64_t)(br - ar) * frac) >> 16));
            s_pos_q16 += s_step_q16;
        }
        s_pos_q16 -= end;
        s_prev[0] = frames[2 * (frame_count - 1)];
        s_prev[1] = frames[2 * (frame_count - 1) + 1];
    }

    const esp_err_t err = uac_host_device_write(s_dev, s_conv, p - s_conv, pdMS_TO_TICKS(timeout_ms));
    UNLOCK();
    return err;
}

void usb_audio_stop(void)
{
    if (!s_lock) {
        return;
    }
    LOCK();
    if (s_dev && s_streaming) {
        uac_host_device_stop(s_dev);
    }
    s_streaming = false;
    UNLOCK();
}
