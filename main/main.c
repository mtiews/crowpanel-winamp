#include "board.h"
#include "board_audio.h"
#include <math.h>
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";

/* Placeholder screen until the player UI exists */
static void splash_create(lv_display_t *disp)
{
    lv_theme_t *theme = lv_theme_default_init(disp, lv_color_hex(0x3ea6ff), lv_color_hex(0xff8a3d),
                                              true, LV_FONT_DEFAULT);
    lv_display_set_theme(disp, theme);

    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x10141c), 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_48, 0);
    lv_label_set_text(title, LV_SYMBOL_AUDIO "  CrowPanel Player");
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -20);

    lv_obj_t *sub = lv_label_create(scr);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x8a94a6), 0);
    lv_label_set_text(sub, "Board ready - player coming soon");
    lv_obj_align_to(sub, title, LV_ALIGN_OUT_BOTTOM_MID, 0, 16);
}

/* ---------- Audio bring-up test: sine tones on the speaker output ---------- */
#define TONE_SAMPLE_RATE    44100
#define TONE_AMPLITUDE      0.6f    /* of full scale; the amp is quiet, 0.25 was barely audible */
#define TONE_FADE_FRAMES    441     /* 10 ms fade in/out against clicks */
#define TONE_CHUNK_FRAMES   256

typedef enum { CH_BOTH, CH_LEFT, CH_RIGHT } tone_channel_t;

static void tone_play(float freq_hz, uint32_t duration_ms, tone_channel_t ch)
{
    static int16_t buf[TONE_CHUNK_FRAMES * 2];
    const uint32_t total = TONE_SAMPLE_RATE * duration_ms / 1000;
    const float step = 2.0f * (float)M_PI * freq_hz / TONE_SAMPLE_RATE;
    float phase = 0.0f;

    for (uint32_t done = 0; done < total;) {
        const uint32_t n = (total - done) < TONE_CHUNK_FRAMES ? (total - done) : TONE_CHUNK_FRAMES;
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t pos = done + i;
            float env = 1.0f;
            if (pos < TONE_FADE_FRAMES) {
                env = (float)pos / TONE_FADE_FRAMES;
            } else if (total - pos < TONE_FADE_FRAMES) {
                env = (float)(total - pos) / TONE_FADE_FRAMES;
            }
            const int16_t s = (int16_t)(sinf(phase) * env * TONE_AMPLITUDE * 32767.0f);
            phase += step;
            if (phase > 2.0f * (float)M_PI) {
                phase -= 2.0f * (float)M_PI;
            }
            buf[2 * i] = (ch == CH_RIGHT) ? 0 : s;
            buf[2 * i + 1] = (ch == CH_LEFT) ? 0 : s;
        }
        board_audio_write(buf, n, NULL, 1000);
        done += n;
    }
}

static void tone_test_task(void *arg)
{
    static const float scale[] = { 261.63f, 293.66f, 329.63f, 349.23f, 392.00f, 440.00f, 493.88f, 523.25f };

    board_audio_set_amp(true);
    vTaskDelay(pdMS_TO_TICKS(50));

    ESP_LOGI(TAG, "tone test: C major scale, both channels");
    for (size_t i = 0; i < sizeof(scale) / sizeof(scale[0]); i++) {
        tone_play(scale[i], 300, CH_BOTH);
    }
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "tone test: 440 Hz left only");
    tone_play(440.0f, 1000, CH_LEFT);
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "tone test: 440 Hz right only");
    tone_play(440.0f, 1000, CH_RIGHT);

    /* Let the DMA drain before muting */
    vTaskDelay(pdMS_TO_TICKS(100));
    board_audio_set_amp(false);
    ESP_LOGI(TAG, "tone test done");
    vTaskDelete(NULL);
}

void app_main(void)
{
    lv_display_t *disp = NULL;
    ESP_ERROR_CHECK(board_init(&disp));

    if (lvgl_port_lock(0)) {
        splash_create(disp);
        lvgl_port_unlock();
    }

    /* Light up after the first frame has been rendered */
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_ERROR_CHECK(board_set_backlight(100));
    ESP_LOGI(TAG, "started");

    ESP_ERROR_CHECK(board_audio_init(TONE_SAMPLE_RATE));
    xTaskCreate(tone_test_task, "tone_test", 4096, NULL, 5, NULL);
}
