#include "player.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "board_audio.h"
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
#define MAX_GAIN            2.0f    /* gain at volume 100 */
#define DEFAULT_VOLUME      50

typedef enum { CMD_PLAY, CMD_STOP } cmd_type_t;

typedef struct {
    cmd_type_t type;
    char path[PLAYER_PATH_MAX];
} cmd_t;

static QueueHandle_t s_cmd_q;
static player_event_cb_t s_cb;
static void *s_cb_ctx;
static volatile uint8_t s_volume = DEFAULT_VOLUME;

static void emit(player_event_t ev)
{
    if (s_cb) {
        s_cb(ev, s_cb_ctx);
    }
}

static esp_audio_simple_dec_type_t type_from_path(const char *path)
{
    const char *ext = strrchr(path, '.');
    if (!ext) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    }
    static const struct { const char *ext; esp_audio_simple_dec_type_t type; } map[] = {
        { ".mp3", ESP_AUDIO_SIMPLE_DEC_TYPE_MP3 },
        { ".wav", ESP_AUDIO_SIMPLE_DEC_TYPE_WAV },
        { ".aac", ESP_AUDIO_SIMPLE_DEC_TYPE_AAC },
        { ".m4a", ESP_AUDIO_SIMPLE_DEC_TYPE_M4A },
        { ".flac", ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC },
        { ".ogg", ESP_AUDIO_SIMPLE_DEC_TYPE_OGG },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcasecmp(ext, map[i].ext) == 0) {
            return map[i].type;
        }
    }
    return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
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
    const int32_t gain_q8 = (int32_t)(s_volume * MAX_GAIN * 256.0f / 100.0f);
    for (size_t i = 0; i < frames; i++) {
        int32_t l = in[i * channels];
        int32_t r = channels > 1 ? in[i * channels + 1] : l;
        l = (l * gain_q8) >> 8;
        r = (r * gain_q8) >> 8;
        s_stereo[2 * i] = l > INT16_MAX ? INT16_MAX : (l < INT16_MIN ? INT16_MIN : l);
        s_stereo[2 * i + 1] = r > INT16_MAX ? INT16_MAX : (r < INT16_MIN ? INT16_MIN : r);
    }
    return board_audio_write(s_stereo, frames, NULL, portMAX_DELAY);
}

/* Returns the event that ended playback; a pending command stays in the queue */
static player_event_t play_file(const char *path)
{
    const esp_audio_simple_dec_type_t type = type_from_path(path);
    if (type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        ESP_LOGE(TAG, "unsupported file type: %s", path);
        return PLAYER_EVENT_ERROR;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "cannot open %s", path);
        return PLAYER_EVENT_ERROR;
    }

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
    if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "cannot open %s decoder", esp_audio_simple_dec_get_name(type));
        goto done;
    }

    esp_audio_simple_dec_info_t info = { 0 };
    bool started = false;
    bool eof = false;
    board_audio_set_amp(true);

    while (!eof) {
        if (uxQueueMessagesWaiting(s_cmd_q) > 0) {
            result = PLAYER_EVENT_STOPPED;
            goto done;
        }
        esp_audio_simple_dec_raw_t raw = { .buffer = in_buf };
        raw.len = fread(in_buf, 1, READ_CHUNK, f);
        eof = raw.len < READ_CHUNK;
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
                    board_audio_set_sample_rate(info.sample_rate);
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
    fclose(f);
    return result;
}

static void player_task(void *arg)
{
    cmd_t cmd;
    for (;;) {
        xQueueReceive(s_cmd_q, &cmd, portMAX_DELAY);
        if (cmd.type != CMD_PLAY) {
            continue;
        }
        ESP_LOGI(TAG, "play %s", cmd.path);
        player_event_t ev = play_file(cmd.path);
        if (uxQueueMessagesWaiting(s_cmd_q) == 0) {
            /* Let the DMA drain, then mute; skip when the next track follows immediately */
            vTaskDelay(pdMS_TO_TICKS(50));
            board_audio_set_amp(false);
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
}

uint8_t player_get_volume(void)
{
    return s_volume;
}
