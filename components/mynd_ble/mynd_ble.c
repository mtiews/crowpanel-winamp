/*
 * Teufel MYND over BLE, using the protocol of its open-source app (github.com/teufelaudio/mynd-app).
 *
 * Framing: vendor id 0x2cc2 (u16 BE), command id (u16 BE), payload. Commands go to characteristic
 * 0x1101, answers come as notifications on 0x1102: command id with bit 15 set, a status byte
 * (0 = ok), then the data (big endian). Events: command 0x4003/0xc003, event id, data - the host
 * echoes them back with the ack bit, like the app does. The speaker wants one command at a time.
 */
#include "mynd_ble.h"

#include <string.h>
#include "esp_check.h"
#include "esp_hosted_bt_host_stack.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

static const char *TAG = "mynd_ble";

#define VENDOR_HI           0x2c
#define VENDOR_LO           0xc2
#define COMPANY_ID          0x0ad2      /* Teufel, in the manufacturer data */
#define CMD_GAP_MS          150         /* pause between commands */
#define CMD_TIMEOUT_MS      2000
#define POLL_MS             60000       /* re-read battery etc. in case an event got lost */
#define RESCAN_MS           5000
#define VOLUME_SETTLE_MS    1000        /* speaker changed its volume: wait, then restore ours */
#define VOLUME_ECHO_MS      2000        /* report this soon after a set: the value the speaker took */
#define VOLUME_STEP_MAX     5           /* the speaker rounds to its own steps, at most this far */
#define CTRL_READY_MS       500         /* C6 firmware before 2.6 lacks the controller RPCs: don't wait long */
#define QUEUE_LEN           16

/* Commands */
#define CMD_BATTERY         0x0302
#define CMD_VOLUME_GET      0x0866
#define CMD_VOLUME_SET      0x0867
#define CMD_SOURCES         0x0882
#define CMD_REGISTER        0x4001
#define CMD_EVENT           0x4003
#define ACK_BIT             0x8000

/* Event ids */
#define EVT_VOLUME          0x85
#define EVT_BATTERY         0x8a
#define EVT_SOURCES         0x97

/* 00001100-d102-11e1-9b23-00025b00a5a5 and its characteristics 0x1101 (write), 0x1102 (notify) */
static const ble_uuid128_t s_svc_uuid = BLE_UUID128_INIT(
    0xa5, 0xa5, 0x00, 0x5b, 0x02, 0x00, 0x23, 0x9b, 0xe1, 0x11, 0x02, 0xd1, 0x00, 0x11, 0x00, 0x00);
static const ble_uuid128_t s_cmd_uuid = BLE_UUID128_INIT(
    0xa5, 0xa5, 0x00, 0x5b, 0x02, 0x00, 0x23, 0x9b, 0xe1, 0x11, 0x02, 0xd1, 0x01, 0x11, 0x00, 0x00);
static const ble_uuid128_t s_rsp_uuid = BLE_UUID128_INIT(
    0xa5, 0xa5, 0x00, 0x5b, 0x02, 0x00, 0x23, 0x9b, 0xe1, 0x11, 0x02, 0xd1, 0x02, 0x11, 0x00, 0x00);

typedef struct {
    uint8_t len;
    uint8_t data[3];    /* payload after the command id */
    uint16_t id;
} cmd_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static mynd_status_t s_status = { .battery = -1 };
static uint8_t s_volume_target;
static int s_volume_accepted = -1;      /* what the speaker made of the target (it rounds), -1: unknown */
static TickType_t s_volume_sent;        /* when the last set went out */

static uint8_t s_own_addr_type;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_ready;       /* subscribed, commands may go out */
static uint16_t s_svc_start, s_svc_end, s_cmd_handle, s_rsp_handle;
static QueueHandle_t s_queue;
static SemaphoreHandle_t s_written;
static TimerHandle_t s_poll_timer, s_rescan_timer, s_volume_timer;

static int gap_event(struct ble_gap_event *event, void *arg);

/* ---------- commands ---------- */

static void enqueue(uint16_t id, uint8_t len, uint8_t a, uint8_t b)
{
    const cmd_t c = { .id = id, .len = len, .data = { a, b } };
    if (s_queue && xQueueSend(s_queue, &c, 0) != pdTRUE) {
        ESP_LOGW(TAG, "command queue full, 0x%04x dropped", id);
    }
}

static void enqueue_reads(void)
{
    enqueue(CMD_BATTERY, 0, 0, 0);
    enqueue(CMD_SOURCES, 0, 0, 0);
}

static int on_write(uint16_t conn, const struct ble_gatt_error *error, struct ble_gatt_attr *attr, void *arg)
{
    if (error->status != 0) {
        ESP_LOGW(TAG, "write 0x%04x failed: %d", (unsigned)(uintptr_t)arg, error->status);
    }
    xSemaphoreGive(s_written);
    return 0;
}

/* Sends queued commands one at a time; the NimBLE host task must not block */
static void cmd_task(void *arg)
{
    cmd_t c;
    for (;;) {
        xQueueReceive(s_queue, &c, portMAX_DELAY);
        if (!s_ready) {
            continue;
        }
        if (c.id == CMD_VOLUME_SET) {
            taskENTER_CRITICAL(&s_lock);
            s_volume_accepted = -1;
            s_volume_sent = xTaskGetTickCount();
            taskEXIT_CRITICAL(&s_lock);
        }
        uint8_t pkt[4 + sizeof(c.data)] = { VENDOR_HI, VENDOR_LO, c.id >> 8, c.id & 0xff };
        memcpy(pkt + 4, c.data, c.len);
        xSemaphoreTake(s_written, 0);
        if (ble_gattc_write_flat(s_conn, s_cmd_handle, pkt, 4 + c.len, on_write, (void *)(uintptr_t)c.id) == 0) {
            xSemaphoreTake(s_written, pdMS_TO_TICKS(CMD_TIMEOUT_MS));
        }
        vTaskDelay(pdMS_TO_TICKS(CMD_GAP_MS));
    }
}

/* The MYND ties its own volume to the USB audio volume and drops it (to 0, then ~20) when a
 * USB stream starts. The panel owns the volume: put the speaker back to the configured value. */
static void volume_restore(TimerHandle_t t)
{
    taskENTER_CRITICAL(&s_lock);
    const uint8_t target = s_volume_target, now = s_status.volume;
    const int accepted = s_volume_accepted;
    taskEXIT_CRITICAL(&s_lock);
    if (s_ready && now != (accepted >= 0 ? accepted : target)) {
        ESP_LOGI(TAG, "speaker volume %u, restoring %u", now, target);
        enqueue(CMD_VOLUME_SET, 1, target, 0);
    }
}

static void poll(TimerHandle_t t)
{
    if (s_ready) {
        enqueue_reads();
    }
}

/* ---------- answers and events ---------- */

static void apply(uint16_t what, bool is_event, unsigned value)
{
    bool changed = true, restore = false;
    taskENTER_CRITICAL(&s_lock);
    if (is_event ? what == EVT_BATTERY : what == CMD_BATTERY) {
        changed = s_status.battery != (int8_t)value;
        s_status.battery = value <= 100 ? (int8_t)value : -1;
    } else if (is_event ? what == EVT_SOURCES : what == CMD_SOURCES) {
        changed = s_status.sources != (uint8_t)value || !s_status.connected;
        s_status.sources = (uint8_t)value;
        s_status.connected = true;  /* read last of the first batch: all values are known */
    } else if (is_event ? what == EVT_VOLUME : what == CMD_VOLUME_GET) {
        changed = s_status.volume != (uint8_t)value;
        s_status.volume = (uint8_t)value;
        const int diff = (int)value - s_volume_target;
        if (s_volume_accepted < 0 && xTaskGetTickCount() - s_volume_sent < pdMS_TO_TICKS(VOLUME_ECHO_MS) &&
            diff >= -VOLUME_STEP_MAX && diff <= VOLUME_STEP_MAX) {
            s_volume_accepted = value;      /* answer to our set, rounded to the speaker's steps */
        }
        restore = (int)value != (s_volume_accepted >= 0 ? s_volume_accepted : s_volume_target);
    } else {
        changed = false;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (changed) {
        ESP_LOGI(TAG, "%s 0x%04x = %u", is_event ? "event" : "value", what, value);
    }
    if (restore) {
        xTimerReset(s_volume_timer, 0);     /* (re)start: act once the speaker has settled */
    }
}

static unsigned be_value(const uint8_t *d, size_t n)
{
    unsigned v = 0;
    for (size_t i = 0; i < n && i < 4; i++) {
        v = (v << 8) | d[i];
    }
    return v;
}

static void handle_notify(const uint8_t *d, size_t n)
{
    if (n < 5 || d[0] != VENDOR_HI || d[1] != VENDOR_LO) {
        return;
    }
    const uint16_t cmd = (d[2] << 8) | d[3];
    if ((cmd & ~ACK_BIT) == CMD_EVENT) {
        if (n > 5) {
            apply(d[4], true, be_value(d + 5, n - 5));
        }
        uint8_t ack[24];
        const size_t len = n < sizeof(ack) ? n : sizeof(ack);
        memcpy(ack, d, len);
        ack[2] |= ACK_BIT >> 8;
        ble_gattc_write_no_rsp_flat(s_conn, s_cmd_handle, ack, len);
    } else if (cmd & ACK_BIT) {
        if (d[4] != 0) {
            ESP_LOGW(TAG, "command 0x%04x: status %u", cmd & ~ACK_BIT, d[4]);
        } else if (n > 5) {
            apply(cmd & ~ACK_BIT, false, be_value(d + 5, n - 5));
        }
    }
}

/* ---------- discovery ---------- */

static int on_subscribed(uint16_t conn, const struct ble_gatt_error *error, struct ble_gatt_attr *attr, void *arg)
{
    if (error->status != 0) {
        ESP_LOGW(TAG, "enabling notifications failed: %d", error->status);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    xQueueReset(s_queue);
    s_ready = true;
    taskENTER_CRITICAL(&s_lock);
    const uint8_t volume = s_volume_target;
    taskEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "ready, setting volume %u", volume);
    enqueue_reads();
    enqueue(CMD_VOLUME_SET, 1, volume, 0);
    enqueue(CMD_VOLUME_GET, 0, 0, 0);
    enqueue(CMD_REGISTER, 1, EVT_BATTERY, 0);
    enqueue(CMD_REGISTER, 1, EVT_SOURCES, 0);
    enqueue(CMD_REGISTER, 1, EVT_VOLUME, 0);
    xTimerStart(s_poll_timer, 0);
    return 0;
}

static int on_chr(uint16_t conn, const struct ble_gatt_error *error, const struct ble_gatt_chr *chr, void *arg)
{
    if (error->status == 0) {
        if (ble_uuid_cmp(&chr->uuid.u, &s_cmd_uuid.u) == 0) {
            s_cmd_handle = chr->val_handle;
        } else if (ble_uuid_cmp(&chr->uuid.u, &s_rsp_uuid.u) == 0) {
            s_rsp_handle = chr->val_handle;
        }
        return 0;
    }
    if (error->status != BLE_HS_EDONE || !s_cmd_handle || !s_rsp_handle) {
        ESP_LOGW(TAG, "characteristics not found (%d)", error->status);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    /* The CCCD follows the value handle */
    static const uint8_t on[2] = { 0x01, 0x00 };
    ble_gattc_write_flat(conn, s_rsp_handle + 1, on, sizeof(on), on_subscribed, NULL);
    return 0;
}

static int on_svc(uint16_t conn, const struct ble_gatt_error *error, const struct ble_gatt_svc *svc, void *arg)
{
    if (error->status == 0) {
        s_svc_start = svc->start_handle;
        s_svc_end = svc->end_handle;
        return 0;
    }
    if (error->status == BLE_HS_EDONE && s_svc_start) {
        ble_gattc_disc_all_chrs(conn, s_svc_start, s_svc_end, on_chr, NULL);
    } else {
        ESP_LOGW(TAG, "MYND service not found (%d)", error->status);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static int on_mtu(uint16_t conn, const struct ble_gatt_error *error, uint16_t mtu, void *arg)
{
    ble_gattc_disc_svc_by_uuid(conn, &s_svc_uuid.u, on_svc, NULL);
    return 0;
}

/* ---------- GAP ---------- */

static void scan_start(void)
{
    /* Low duty cycle: the radio is shared with Wi-Fi, which carries the streams */
    struct ble_gap_disc_params params = {
        .passive = 0,
        .filter_duplicates = 1,
        .itvl = 0x100,      /* 160 ms */
        .window = 0x20,     /* 20 ms */
    };
    const int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "scan failed: %d", rc);
        xTimerStart(s_rescan_timer, 0);
    }
}

static void rescan(TimerHandle_t t)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) {
        scan_start();
    }
}

static bool is_mynd(const struct ble_gap_disc_desc *d)
{
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data) != 0) {
        return false;
    }
    if (f.mfg_data && f.mfg_data_len >= 2 && (f.mfg_data[0] | (f.mfg_data[1] << 8)) == COMPANY_ID) {
        return true;
    }
    return f.name && f.name_len >= 4 && memmem(f.name, f.name_len, "MYND", 4) != NULL;
}

static void disconnected(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_ready = false;
    xTimerStop(s_poll_timer, 0);
    xTimerStop(s_volume_timer, 0);
    taskENTER_CRITICAL(&s_lock);
    s_status.connected = false;
    taskEXIT_CRITICAL(&s_lock);
    xTimerStart(s_rescan_timer, 0);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        if (s_conn == BLE_HS_CONN_HANDLE_NONE && is_mynd(&event->disc)) {
            ESP_LOGI(TAG, "found MYND, rssi %d", event->disc.rssi);
            ble_gap_disc_cancel();
            if (ble_gap_connect(s_own_addr_type, &event->disc.addr, 30000, NULL, gap_event, NULL) != 0) {
                xTimerStart(s_rescan_timer, 0);
            }
        }
        return 0;
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            ESP_LOGW(TAG, "connect failed: %d", event->connect.status);
            disconnected();
            return 0;
        }
        s_conn = event->connect.conn_handle;
        s_svc_start = s_svc_end = s_cmd_handle = s_rsp_handle = 0;
        ESP_LOGI(TAG, "connected");
        ble_gattc_exchange_mtu(s_conn, on_mtu, NULL);
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected (reason 0x%03x)", event->disconnect.reason);
        disconnected();
        return 0;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint8_t buf[32];
        const uint16_t n = OS_MBUF_PKTLEN(event->notify_rx.om);
        const uint16_t len = n < sizeof(buf) ? n : sizeof(buf);
        os_mbuf_copydata(event->notify_rx.om, 0, len, buf);
        handle_notify(buf, len);
        return 0;
    }
    default:
        return 0;
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    scan_start();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
    s_ready = false;
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---------- public ---------- */

void mynd_ble_get_status(mynd_status_t *out)
{
    taskENTER_CRITICAL(&s_lock);
    *out = s_status;
    taskEXIT_CRITICAL(&s_lock);
}

void mynd_ble_set_volume(uint8_t volume)
{
    if (volume > 100) {
        volume = 100;
    }
    taskENTER_CRITICAL(&s_lock);
    s_volume_target = volume;
    taskEXIT_CRITICAL(&s_lock);
    if (s_ready) {
        enqueue(CMD_VOLUME_SET, 1, volume, 0);
    }
}

esp_err_t mynd_ble_init(uint8_t volume)
{
    s_volume_target = volume <= 100 ? volume : 100;

    esp_hosted_bt_host_stack_cfg_t cfg = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
    cfg.controller_ready_timeout_ms = CTRL_READY_MS;
    if (esp_hosted_bt_host_stack_setup(&cfg) != ESP_OK) {
        /* Co-processor firmware without the controller RPCs: its controller runs anyway */
        ESP_LOGI(TAG, "no controller bring-up on the co-processor, binding the stack only");
        cfg.bring_up_controller = false;
        ESP_RETURN_ON_ERROR(esp_hosted_bt_host_stack_setup(&cfg), TAG, "hosted BT setup failed");
    }
    ESP_RETURN_ON_ERROR(nimble_port_init(), TAG, "nimble init failed");

    s_queue = xQueueCreate(QUEUE_LEN, sizeof(cmd_t));
    s_written = xSemaphoreCreateBinary();
    s_poll_timer = xTimerCreate("mynd_poll", pdMS_TO_TICKS(POLL_MS), pdTRUE, NULL, poll);
    s_rescan_timer = xTimerCreate("mynd_scan", pdMS_TO_TICKS(RESCAN_MS), pdFALSE, NULL, rescan);
    s_volume_timer = xTimerCreate("mynd_vol", pdMS_TO_TICKS(VOLUME_SETTLE_MS), pdFALSE, NULL, volume_restore);
    ESP_RETURN_ON_FALSE(s_queue && s_written && s_poll_timer && s_rescan_timer && s_volume_timer, ESP_ERR_NO_MEM, TAG, "no memory");
    ESP_RETURN_ON_FALSE(xTaskCreate(cmd_task, "mynd_cmd", 3072, NULL, 4, NULL) == pdPASS, ESP_ERR_NO_MEM, TAG,
                        "no memory");

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_att_set_preferred_mtu(128);
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}
