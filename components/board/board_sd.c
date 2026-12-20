/*
 * microSD card of the CrowPanel Advanced 5": SDMMC slot 0 in 1-bit mode.
 * D1..D3 of slot 0 share pins with the display and touch, so 4-bit mode is not possible.
 */
#include "board_sd.h"

#include "driver/sdmmc_host.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

static const char *TAG = "board_sd";

#define SD_PIN_CLK          43
#define SD_PIN_CMD          44
#define SD_PIN_D0           39
#define SD_MAX_FREQ_KHZ     SDMMC_FREQ_DEFAULT  /* 20 MHz, 1-bit = 2.5 MB/s, plenty for audio */

static sdmmc_card_t *s_card;

esp_err_t board_sd_mount(void)
{
    ESP_RETURN_ON_FALSE(!s_card, ESP_ERR_INVALID_STATE, TAG, "already mounted");

    const esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,    /* never wipe the user's card */
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SD_MAX_FREQ_KHZ;

    sdmmc_slot_config_t slot_cfg = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_cfg.clk = SD_PIN_CLK;
    slot_cfg.cmd = SD_PIN_CMD;
    slot_cfg.d0 = SD_PIN_D0;
    slot_cfg.width = 1;
    slot_cfg.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_err_t err = esp_vfs_fat_sdmmc_mount(BOARD_SD_MOUNT_POINT, &host, &slot_cfg, &mount_cfg, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(err));
        return err;
    }
    sdmmc_card_print_info(stdout, s_card);
    return ESP_OK;
}

void board_sd_unmount(void)
{
    if (s_card) {
        esp_vfs_fat_sdcard_unmount(BOARD_SD_MOUNT_POINT, s_card);
        s_card = NULL;
    }
}
