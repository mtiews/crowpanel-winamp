/*
 * Media keys of USB speakers: many (e.g. the Teufel MYND) send their volume and play buttons as
 * HID consumer control reports to the host instead of acting on them themselves.
 * The report descriptor is parsed for consumer page fields, so the layout is not hard-coded.
 */
#include "usb_keys.h"

#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "usb/hid_host.h"

static const char *TAG = "usb_keys";

#define PAGE_CONSUMER       0x0C
#define MAX_FIELDS          16
#define MAX_USAGES          16
#define MAX_PRESSED         8
#define REPORT_MAX          64

typedef struct {
    uint8_t report_id;
    uint16_t bit_offset;
    uint8_t size, count;
    bool variable;                  /* one bit/value per usage; else an array of usage indexes */
    int32_t logical_min;
    uint16_t usage_min, usage_max;  /* used when no explicit usages */
    uint16_t usages[MAX_USAGES];
    uint8_t usage_count;
} field_t;

typedef struct {
    hid_host_device_handle_t handle;
    field_t fields[MAX_FIELDS];
    uint8_t field_count;
    bool has_report_ids;
    uint16_t pressed[MAX_PRESSED];  /* consumer usages held down */
    uint8_t pressed_count;
    TickType_t opened;              /* reports right after opening are stale */
} keys_dev_t;

static QueueHandle_t s_queue;       /* new HID interfaces, opened in our task */
static usb_audio_key_cb_t s_cb;
static void *s_cb_ctx;

/* ---------- report descriptor ---------- */

static int32_t item_value(const uint8_t *p, int size, bool is_signed)
{
    uint32_t v = 0;
    for (int i = 0; i < size; i++) {
        v |= (uint32_t)p[i] << (8 * i);
    }
    if (is_signed && size > 0 && size < 4 && (v & (1u << (8 * size - 1)))) {
        v |= ~0u << (8 * size);
    }
    return (int32_t)v;
}

/* Collect the consumer page input fields */
static void parse_descriptor(keys_dev_t *dev, const uint8_t *d, size_t len)
{
    uint16_t page = 0;
    uint8_t report_size = 0, report_count = 0, report_id = 0;
    int32_t logical_min = 0;
    uint16_t usages[MAX_USAGES];
    uint8_t usage_count = 0;
    uint16_t usage_min = 0, usage_max = 0;
    uint16_t offsets[256] = { 0 };  /* bit offset per report id */

    for (size_t i = 0; i < len;) {
        const uint8_t prefix = d[i];
        if (prefix == 0xFE) {       /* long item: skip */
            i += (i + 1 < len) ? 3 + d[i + 1] : len;
            continue;
        }
        const int size = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (i + 1 + size > len) {
            break;
        }
        const uint8_t tag = prefix & 0xFC;
        const uint8_t *data = &d[i + 1];
        const int32_t uv = item_value(data, size, false);
        switch (tag) {
        case 0x04: page = (uint16_t)uv; break;                          /* Usage Page */
        case 0x14: logical_min = item_value(data, size, true); break;   /* Logical Minimum */
        case 0x74: report_size = (uint8_t)uv; break;                    /* Report Size */
        case 0x84: report_id = (uint8_t)uv; dev->has_report_ids = true; break;
        case 0x94: report_count = (uint8_t)uv; break;                   /* Report Count */
        case 0x08:                                                      /* Usage */
            if (usage_count < MAX_USAGES) {
                usages[usage_count++] = (uint16_t)uv;   /* 4-byte usages carry their page; ignored */
            }
            break;
        case 0x18: usage_min = (uint16_t)uv; break;                     /* Usage Minimum */
        case 0x28: usage_max = (uint16_t)uv; break;                     /* Usage Maximum */
        case 0x80: {                                                    /* Input */
            const bool constant = uv & 1;
            if (!constant && page == PAGE_CONSUMER && dev->field_count < MAX_FIELDS) {
                field_t *f = &dev->fields[dev->field_count++];
                *f = (field_t){
                    .report_id = report_id, .bit_offset = offsets[report_id], .size = report_size,
                    .count = report_count, .variable = uv & 2, .logical_min = logical_min,
                    .usage_min = usage_min, .usage_max = usage_max, .usage_count = usage_count,
                };
                memcpy(f->usages, usages, usage_count * sizeof(usages[0]));
            }
            offsets[report_id] += report_size * report_count;
        }
            __attribute__((fallthrough));   /* main items clear the local items */
        case 0x90: case 0xB0: case 0xA0: case 0xC0:                     /* Output, Feature, (End) Collection */
            usage_count = 0;
            usage_min = usage_max = 0;
            break;
        default:
            break;
        }
        i += 1 + size;
    }
}

/* ---------- reports ---------- */

static uint32_t get_bits(const uint8_t *data, size_t len, uint32_t offset, uint8_t size)
{
    uint32_t v = 0;
    for (uint8_t b = 0; b < size && b < 32; b++) {
        const uint32_t bit = offset + b;
        if (bit / 8 < len && (data[bit / 8] >> (bit % 8)) & 1) {
            v |= 1u << b;
        }
    }
    return v;
}

static uint16_t field_usage(const field_t *f, uint32_t index)
{
    if (f->usage_count > 0) {
        return f->usages[index < f->usage_count ? index : f->usage_count - 1];
    }
    return (uint16_t)(f->usage_min + index);
}

static bool to_key(uint16_t usage, usb_audio_key_t *key)
{
    switch (usage) {
    case 0xE9: *key = USB_AUDIO_KEY_VOLUME_UP; return true;
    case 0xEA: *key = USB_AUDIO_KEY_VOLUME_DOWN; return true;
    case 0xE2: *key = USB_AUDIO_KEY_MUTE; return true;
    case 0xCD: case 0xB0: case 0xB1: *key = USB_AUDIO_KEY_PLAY_PAUSE; return true;
    case 0xB5: *key = USB_AUDIO_KEY_NEXT; return true;
    case 0xB6: *key = USB_AUDIO_KEY_PREV; return true;
    case 0xB7: *key = USB_AUDIO_KEY_STOP; return true;
    default: return false;
    }
}

static void notify(uint16_t usage, bool pressed)
{
    usb_audio_key_t key;
    if (to_key(usage, &key)) {
        ESP_LOGI(TAG, "key 0x%02x %s", usage, pressed ? "pressed" : "released");
        if (s_cb) {
            s_cb(key, pressed, s_cb_ctx);
        }
    } else if (pressed) {
        ESP_LOGI(TAG, "unhandled consumer usage 0x%02x", usage);
    }
}

/* Presses the speaker queued while it was not connected arrive in a burst right after opening */
#define STALE_MS 1000

static void handle_report(keys_dev_t *dev, const uint8_t *data, size_t len)
{
    const bool stale = xTaskGetTickCount() - dev->opened < pdMS_TO_TICKS(STALE_MS);
    uint8_t id = 0;
    if (dev->has_report_ids && len > 0) {
        id = data[0];
        data++;
        len--;
    }
    uint16_t now[MAX_PRESSED];
    uint8_t n = 0;
    bool matched = false;
    for (uint8_t i = 0; i < dev->field_count; i++) {
        const field_t *f = &dev->fields[i];
        if (f->report_id != id) {
            continue;
        }
        matched = true;
        for (uint32_t c = 0; c < f->count && n < MAX_PRESSED; c++) {
            const uint32_t v = get_bits(data, len, f->bit_offset + c * f->size, f->size);
            if (f->variable) {
                if (v) {
                    now[n++] = field_usage(f, c);
                }
            } else if (v && (int32_t)v >= f->logical_min) {
                now[n++] = field_usage(f, v - f->logical_min);
            }
        }
    }
    if (!matched) {
        return;     /* another report of the device */
    }
    /* Released: held before, not now. Pressed: now, not before. */
    for (uint8_t i = 0; i < dev->pressed_count; i++) {
        bool still = false;
        for (uint8_t j = 0; j < n; j++) {
            still |= now[j] == dev->pressed[i];
        }
        if (!still && !stale) {
            notify(dev->pressed[i], false);
        }
    }
    for (uint8_t j = 0; j < n; j++) {
        bool before = false;
        for (uint8_t i = 0; i < dev->pressed_count; i++) {
            before |= now[j] == dev->pressed[i];
        }
        if (!before && !stale) {
            notify(now[j], true);
        }
    }
    memcpy(dev->pressed, now, n * sizeof(now[0]));
    dev->pressed_count = n;
}

/* ---------- driver ---------- */

static void on_interface_event(hid_host_device_handle_t handle, const hid_host_interface_event_t event, void *arg)
{
    keys_dev_t *dev = arg;
    if (event == HID_HOST_INTERFACE_EVENT_INPUT_REPORT) {
        uint8_t data[REPORT_MAX];
        size_t len = 0;
        if (hid_host_device_get_raw_input_report_data(handle, data, sizeof(data), &len) == ESP_OK) {
            handle_report(dev, data, len);
        }
    } else if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
        ESP_LOGI(TAG, "keys disconnected");
        hid_host_device_close(handle);
        free(dev);
    }
}

static void on_driver_event(hid_host_device_handle_t handle, const hid_host_driver_event_t event, void *arg)
{
    if (event == HID_HOST_DRIVER_EVENT_CONNECTED) {
        xQueueSend(s_queue, &handle, 0);    /* opened in keys_task, not in the driver callback */
    }
}

static void open_device(hid_host_device_handle_t handle)
{
    keys_dev_t *dev = calloc(1, sizeof(*dev));
    if (!dev) {
        return;
    }
    dev->handle = handle;
    const hid_host_device_config_t cfg = { .callback = on_interface_event, .callback_arg = dev };
    if (hid_host_device_open(handle, &cfg) != ESP_OK) {
        free(dev);
        return;
    }
    size_t len = 0;
    const uint8_t *desc = hid_host_get_report_descriptor(handle, &len);
    if (desc) {
        parse_descriptor(dev, desc, len);
    }
    hid_host_dev_params_t params = { 0 };
    hid_host_device_get_params(handle, &params);
    ESP_LOGI(TAG, "HID interface %u: %u media key field(s)", params.iface_num, dev->field_count);
    if (dev->field_count == 0) {
        hid_host_device_close(handle);  /* keyboard, mouse or vendor interface: not ours */
        free(dev);
        return;
    }
    dev->opened = xTaskGetTickCount();
    if (hid_host_device_start(handle) != ESP_OK) {
        ESP_LOGW(TAG, "cannot start HID interface");
        hid_host_device_close(handle);
        free(dev);
    }
}

static void keys_task(void *arg)
{
    hid_host_device_handle_t handle;
    for (;;) {
        if (xQueueReceive(s_queue, &handle, portMAX_DELAY) == pdPASS) {
            open_device(handle);
        }
    }
}

esp_err_t usb_keys_init(int core, int priority)
{
    s_queue = xQueueCreate(4, sizeof(hid_host_device_handle_t));
    ESP_RETURN_ON_FALSE(s_queue, ESP_ERR_NO_MEM, TAG, "no memory");
    const hid_host_driver_config_t cfg = {
        .create_background_task = true,
        .task_priority = priority,
        .stack_size = 4096,
        .core_id = core,
        .callback = on_driver_event,
    };
    ESP_RETURN_ON_ERROR(hid_host_install(&cfg), TAG, "HID driver install failed");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(keys_task, "usb_keys", 4096, NULL, priority - 1, NULL, core) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    return ESP_OK;
}

void usb_audio_set_key_callback(usb_audio_key_cb_t cb, void *ctx)
{
    s_cb_ctx = ctx;
    s_cb = cb;
}
