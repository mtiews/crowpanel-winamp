/*
 * Audio output of the CrowPanel Advanced 5": I2S (no codec) into a simple amplifier.
 * The amp's shutdown line is driven by the STC8 co-processor.
 */
#include "board_audio.h"
#include "board_priv.h"

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "board_audio";

#define AUDIO_PIN_LRCLK     21
#define AUDIO_PIN_BCLK      22
#define AUDIO_PIN_DOUT      23

static i2s_chan_handle_t s_tx;
static uint32_t s_sample_rate;

esp_err_t board_audio_init(uint32_t sample_rate_hz)
{
    ESP_RETURN_ON_FALSE(!s_tx, ESP_ERR_INVALID_STATE, TAG, "already initialized");

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 256;
    chan_cfg.auto_clear = true;     /* send silence on underrun instead of repeating the buffer */
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_tx, NULL), TAG, "I2S channel create failed");

    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate_hz),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = AUDIO_PIN_BCLK,
            .ws = AUDIO_PIN_LRCLK,
            .dout = AUDIO_PIN_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    esp_err_t err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err == ESP_OK) {
        err = i2s_channel_enable(s_tx);
    }
    if (err != ESP_OK) {
        i2s_del_channel(s_tx);
        s_tx = NULL;
        ESP_LOGE(TAG, "I2S init failed: %s", esp_err_to_name(err));
        return err;
    }
    s_sample_rate = sample_rate_hz;
    ESP_LOGI(TAG, "I2S ready: %lu Hz, 16 bit stereo", (unsigned long)sample_rate_hz);
    return ESP_OK;
}

esp_err_t board_audio_set_sample_rate(uint32_t sample_rate_hz)
{
    ESP_RETURN_ON_FALSE(s_tx, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    if (sample_rate_hz == s_sample_rate) {
        return ESP_OK;
    }
    const i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate_hz);
    ESP_RETURN_ON_ERROR(i2s_channel_disable(s_tx), TAG, "I2S disable failed");
    esp_err_t err = i2s_channel_reconfig_std_clock(s_tx, &clk_cfg);
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "I2S enable failed");
    if (err == ESP_OK) {
        s_sample_rate = sample_rate_hz;
    }
    return err;
}

esp_err_t board_audio_set_amp(bool on)
{
    return board_stc8_set_gpio(BOARD_STC8_OUT_AMP_SD, !on);
}

esp_err_t board_audio_write(const int16_t *frames, size_t frame_count, size_t *frames_written,
                            uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(s_tx, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    size_t bytes = 0;
    esp_err_t err = i2s_channel_write(s_tx, frames, frame_count * 2 * sizeof(int16_t), &bytes, timeout_ms);
    if (frames_written) {
        *frames_written = bytes / (2 * sizeof(int16_t));
    }
    return err;
}
