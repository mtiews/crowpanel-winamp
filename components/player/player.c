#include "player.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "board_audio.h"
#include "usb_audio.h"
#include "source.h"
#include "spectrum.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "player";

#define PLAYER_PATH_MAX     256
#define READ_CHUNK          4096
#define OUT_BUF_INITIAL     8192
#define MAX_GAIN_DB         6.0f    /* gain at volume 100 */
#define VOLUME_RANGE_DB     40.0f   /* volume 0..100 spans this range (log scale) */
#define DEFAULT_VOLUME      50
#define USB_WRITE_TIMEOUT_MS 500
/* Keep the USB stream open this long after a track: stopping and restarting it per track made
 * the Teufel MYND drop its own volume to 0 now and then */
#define USB_IDLE_STOP_MS    5000

typedef enum { CMD_PLAY, CMD_STOP } cmd_type_t;

typedef struct {
    cmd_type_t type;
    char path[PLAYER_PATH_MAX];
} cmd_t;

static QueueHandle_t s_cmd_q;
static player_event_cb_t s_cb;
static void *s_cb_ctx;
static volatile uint8_t s_volume;
static volatile int32_t s_gain_q16;     /* linear gain for s_volume, Q16 */

#define META_TEXT_MAX 128
static portMUX_TYPE s_meta_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_station[META_TEXT_MAX];
static char s_title[META_TEXT_MAX];

/* Status shared with the UI (guarded by s_meta_lock) */
static player_state_t s_state = PLAYER_STATE_IDLE;
static uint32_t s_sample_rate;
static uint8_t s_channels;
static const char *s_codec = "";
static uint64_t s_frames_played;
static char s_uri[PLAYER_PATH_MAX];
static volatile bool s_paused;

static void set_state(player_state_t st)
{
    taskENTER_CRITICAL(&s_meta_lock);
    s_state = st;
    taskEXIT_CRITICAL(&s_meta_lock);
}

static void emit(player_event_t ev)
{
    if (s_cb) {
        s_cb(ev, s_cb_ctx);
    }
}

/* ---------- output routing: USB speaker if connected, else the on-board speaker ---------- */

static bool s_usb_out;
static uint32_t s_out_rate;

static void out_use_board(void)
{
    s_usb_out = false;
    board_audio_set_sample_rate(s_out_rate);
    board_audio_set_amp(true);
}

static void out_begin(uint32_t sample_rate)
{
    s_out_rate = sample_rate;
    if (usb_audio_connected() && usb_audio_start(sample_rate) == ESP_OK) {
        s_usb_out = true;
        board_audio_set_amp(false);
    } else {
        out_use_board();
    }
    ESP_LOGI(TAG, "output: %s", s_usb_out ? "USB speaker" : "on-board speaker");
}

static esp_err_t out_write(const int16_t *frames, size_t count)
{
    if (!s_usb_out && usb_audio_connected() && usb_audio_start(s_out_rate) == ESP_OK) {
        ESP_LOGI(TAG, "output: USB speaker plugged in");
        s_usb_out = true;
        board_audio_set_amp(false);
    }
    if (s_usb_out) {
        if (usb_audio_write(frames, count, USB_WRITE_TIMEOUT_MS) == ESP_OK) {
            return ESP_OK;
        }
        ESP_LOGW(TAG, "output: USB speaker lost, using the on-board speaker");
        out_use_board();
    }
    return board_audio_write(frames, count, NULL, portMAX_DELAY);
}

/* Track over: mute the amp now; the USB stream is stopped later by the player task when idle */
static void out_end(void)
{
    board_audio_set_amp(false);
}

/* Output of the decoder converted to 16-bit stereo with volume applied */
static int16_t *s_stereo;
static size_t s_stereo_frames;

static esp_err_t output_pcm(const uint8_t *pcm, uint32_t bytes, uint8_t channels)
{
    const size_t frames = bytes / (channels * sizeof(int16_t));
    if (frames > s_stereo_frames) {
        int16_t *buf = realloc(s_stereo, frames * 2 * sizeof(int16_t));
        ESP_RETURN_ON_FALSE(buf, ESP_ERR_NO_MEM, TAG, "no memory for output buffer");
        s_stereo = buf;
        s_stereo_frames = frames;
    }

    const int16_t *in = (const int16_t *)pcm;
    const int64_t gain = s_gain_q16;
    for (size_t i = 0; i < frames; i++) {
        int32_t l = in[i * channels];
        int32_t r = channels > 1 ? in[i * channels + 1] : l;
        l = (int32_t)((l * gain) >> 16);
        r = (int32_t)((r * gain) >> 16);
        s_stereo[2 * i] = l > INT16_MAX ? INT16_MAX : (l < INT16_MIN ? INT16_MIN : l);
        s_stereo[2 * i + 1] = r > INT16_MAX ? INT16_MAX : (r < INT16_MIN ? INT16_MIN : r);
    }
    spectrum_feed(in, frames, channels);
    esp_err_t err = out_write(s_stereo, frames);
    taskENTER_CRITICAL(&s_meta_lock);
    s_frames_played += frames;
    taskEXIT_CRITICAL(&s_meta_lock);
    return err;
}

static void set_meta(const char *station, const char *title)
{
    taskENTER_CRITICAL(&s_meta_lock);
    strlcpy(s_station, station, sizeof(s_station));
    strlcpy(s_title, title, sizeof(s_title));
    taskEXIT_CRITICAL(&s_meta_lock);
}

static void on_source_meta(void *ctx, const char *station, const char *title)
{
    set_meta(station, title);
    emit(PLAYER_EVENT_META);
}

static bool is_url(const char *path)
{
    return strncasecmp(path, "http://", 7) == 0 || strncasecmp(path, "https://", 8) == 0;
}

/* Returns the event that ended playback; a pending command stays in the queue */
static player_event_t play_file(const char *path)
{
    set_meta("", "");
    taskENTER_CRITICAL(&s_meta_lock);
    s_state = PLAYER_STATE_CONNECTING;
    s_sample_rate = 0;
    s_channels = 0;
    s_codec = "";
    s_frames_played = 0;
    strlcpy(s_uri, path, sizeof(s_uri));
    taskEXIT_CRITICAL(&s_meta_lock);
    s_paused = false;
    spectrum_reset();
    source_t *src = is_url(path) ? source_http_open(path, on_source_meta, NULL) : source_file_open(path);
    if (!src) {
        return PLAYER_EVENT_ERROR;
    }
    const esp_audio_simple_dec_type_t type = src->type;

    player_event_t result = PLAYER_EVENT_ERROR;
    esp_audio_simple_dec_handle_t dec = NULL;
    uint8_t *in_buf = malloc(READ_CHUNK);
    uint32_t out_len = OUT_BUF_INITIAL;
    uint8_t *out_buf = malloc(out_len);
    if (!in_buf || !out_buf) {
        ESP_LOGE(TAG, "no memory for decode buffers");
        goto done;
    }

    esp_audio_simple_dec_cfg_t cfg = { .dec_type = type };
    /* Radio streams often use HE-AAC (AAC+ / SBR); without it they play at half bandwidth */
    esp_aac_dec_cfg_t aac_cfg = { .aac_plus_enable = true };
    if (type == ESP_AUDIO_SIMPLE_DEC_TYPE_AAC) {
        cfg.dec_cfg = &aac_cfg;
        cfg.cfg_size = sizeof(aac_cfg);
    }
    if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "cannot open %s decoder", esp_audio_simple_dec_get_name(type));
        goto done;
    }

    esp_audio_simple_dec_info_t info = { 0 };
    bool started = false;
    bool eof = false;

    while (!eof) {
        if (uxQueueMessagesWaiting(s_cmd_q) > 0) {
            result = PLAYER_EVENT_STOPPED;
            goto done;
        }
        if (s_paused) {
            vTaskDelay(pdMS_TO_TICKS(50));  /* I2S auto-clear outputs silence meanwhile */
            continue;
        }
        const int n = src->read(src, in_buf, READ_CHUNK);
        if (n == SOURCE_AGAIN) {
            continue;
        }
        if (n == SOURCE_ERROR) {
            goto done;
        }
        esp_audio_simple_dec_raw_t raw = { .buffer = in_buf, .len = n > 0 ? (uint32_t)n : 0 };
        eof = (n == SOURCE_EOF);
        raw.eos = eof;

        while (raw.len > 0 || raw.eos) {
            esp_audio_simple_dec_out_t out = { .buffer = out_buf, .len = out_len };
            esp_audio_err_t ret = esp_audio_simple_dec_process(dec, &raw, &out);
            if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                uint8_t *nb = realloc(out_buf, out.needed_size);
                if (!nb) {
                    ESP_LOGE(TAG, "no memory for %lu byte output", (unsigned long)out.needed_size);
                    goto done;
                }
                out_buf = nb;
                out_len = out.needed_size;
                continue;
            }
            if (ret != ESP_AUDIO_ERR_OK) {
                ESP_LOGE(TAG, "decode error %d in %s", ret, path);
                goto done;
            }
            if (out.decoded_size > 0) {
                if (!started) {
                    esp_audio_simple_dec_get_info(dec, &info);
                    ESP_LOGI(TAG, "%s: %lu Hz, %u bit, %u ch, %lu kbit/s", path,
                             (unsigned long)info.sample_rate, info.bits_per_sample, info.channel,
                             (unsigned long)(info.bitrate / 1000));
                    if (info.bits_per_sample != 16 || info.channel < 1 || info.channel > 2) {
                        ESP_LOGE(TAG, "only 16-bit mono/stereo is supported");
                        goto done;
                    }
                    out_begin(info.sample_rate);
                    taskENTER_CRITICAL(&s_meta_lock);
                    s_state = PLAYER_STATE_PLAYING;
                    s_sample_rate = info.sample_rate;
                    s_channels = info.channel;
                    s_codec = esp_audio_simple_dec_get_name(type);
                    taskEXIT_CRITICAL(&s_meta_lock);
                    started = true;
                    emit(PLAYER_EVENT_STARTED);
                }
                if (output_pcm(out_buf, out.decoded_size, info.channel) != ESP_OK) {
                    goto done;
                }
            }
            if (raw.consumed == 0 && out.decoded_size == 0) {
                break;  /* decoder needs more input (or has flushed everything at EOS) */
            }
            raw.len -= raw.consumed;
            raw.buffer += raw.consumed;
        }
    }
    result = started ? PLAYER_EVENT_FINISHED : PLAYER_EVENT_ERROR;

done:
    if (dec) {
        esp_audio_simple_dec_close(dec);
    }
    free(in_buf);
    free(out_buf);
    src->close(src);
    return result;
}

static void player_task(void *arg)
{
    cmd_t cmd;
    bool usb_open = false;     /* USB stream may still be running after the last track */
    for (;;) {
        if (xQueueReceive(s_cmd_q, &cmd, usb_open ? pdMS_TO_TICKS(USB_IDLE_STOP_MS) : portMAX_DELAY) != pdPASS) {
            usb_audio_stop();   /* idle long enough */
            usb_open = false;
            continue;
        }
        if (cmd.type != CMD_PLAY) {
            continue;
        }
        ESP_LOGI(TAG, "play %s", cmd.path);
        player_event_t ev = play_file(cmd.path);
        usb_open = true;
        set_state(PLAYER_STATE_IDLE);
        s_paused = false;
        if (uxQueueMessagesWaiting(s_cmd_q) == 0) {
            /* Let the DMA drain, then mute; skip when the next track follows immediately */
            vTaskDelay(pdMS_TO_TICKS(50));
            out_end();
        }
        emit(ev);
    }
}

esp_err_t player_init(player_event_cb_t cb, void *user_ctx)
{
    ESP_RETURN_ON_FALSE(!s_cmd_q, ESP_ERR_INVALID_STATE, TAG, "already initialized");
    ESP_RETURN_ON_FALSE(esp_audio_dec_register_default() == ESP_AUDIO_ERR_OK, ESP_FAIL, TAG,
                        "decoder registration failed");
    ESP_RETURN_ON_FALSE(esp_audio_simple_dec_register_default() == ESP_AUDIO_ERR_OK, ESP_FAIL, TAG,
                        "simple decoder registration failed");
    s_cb = cb;
    s_cb_ctx = user_ctx;
    player_set_volume(DEFAULT_VOLUME);
    s_cmd_q = xQueueCreate(2, sizeof(cmd_t));
    ESP_RETURN_ON_FALSE(s_cmd_q, ESP_ERR_NO_MEM, TAG, "queue create failed");
    ESP_RETURN_ON_FALSE(xTaskCreate(player_task, "player", 8192, NULL, 6, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task create failed");
    return ESP_OK;
}

esp_err_t player_play(const char *path)
{
    ESP_RETURN_ON_FALSE(s_cmd_q && path, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    cmd_t cmd = { .type = CMD_PLAY };
    strlcpy(cmd.path, path, sizeof(cmd.path));
    return xQueueSend(s_cmd_q, &cmd, pdMS_TO_TICKS(1000)) == pdPASS ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t player_stop(void)
{
    ESP_RETURN_ON_FALSE(s_cmd_q, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    const cmd_t cmd = { .type = CMD_STOP };
    return xQueueSend(s_cmd_q, &cmd, pdMS_TO_TICKS(1000)) == pdPASS ? ESP_OK : ESP_ERR_TIMEOUT;
}

void player_set_volume(uint8_t percent)
{
    s_volume = percent > 100 ? 100 : percent;
    /* Loudness is perceived logarithmically: equal steps in dB give an even control */
    const float db = MAX_GAIN_DB - VOLUME_RANGE_DB * (1.0f - s_volume / 100.0f);
    s_gain_q16 = s_volume == 0 ? 0 : (int32_t)(powf(10.0f, db / 20.0f) * 65536.0f);
}

void player_get_output(char *out, size_t size)
{
    char name[48];
    usb_audio_get_name(name, sizeof(name));
    if (name[0]) {
        snprintf(out, size, "%s (USB)", name);
    } else {
        strlcpy(out, "On-board speaker", size);
    }
}

uint8_t player_get_volume(void)
{
    return s_volume;
}

void player_get_meta(char *station, size_t station_size, char *title, size_t title_size)
{
    taskENTER_CRITICAL(&s_meta_lock);
    if (station && station_size) {
        strlcpy(station, s_station, station_size);
    }
    if (title && title_size) {
        strlcpy(title, s_title, title_size);
    }
    taskEXIT_CRITICAL(&s_meta_lock);
}

void player_get_status(player_status_t *st)
{
    taskENTER_CRITICAL(&s_meta_lock);
    st->state = (s_state == PLAYER_STATE_PLAYING && s_paused) ? PLAYER_STATE_PAUSED : s_state;
    st->sample_rate = s_sample_rate;
    st->channels = s_channels;
    st->codec = s_codec ? s_codec : "";
    st->position_ms = s_sample_rate ? (uint32_t)(s_frames_played * 1000 / s_sample_rate) : 0;
    strlcpy(st->uri, s_uri, sizeof(st->uri));
    taskEXIT_CRITICAL(&s_meta_lock);
}

void player_toggle_pause(void)
{
    if (s_state == PLAYER_STATE_PLAYING) {
        s_paused = !s_paused;
        ESP_LOGI(TAG, "%s", s_paused ? "paused" : "resumed");
    }
}

void player_get_spectrum(float *bands, int band_count)
{
    spectrum_compute(bands, band_count, s_sample_rate ? s_sample_rate : 44100);
}
