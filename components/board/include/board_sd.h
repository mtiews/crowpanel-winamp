/*
 * microSD card (FAT) of the CrowPanel Advanced 5", mounted into the VFS.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_SD_MOUNT_POINT "/sdcard"

/**
 * @brief Mount the SD card at BOARD_SD_MOUNT_POINT. The card is never formatted.
 */
esp_err_t board_sd_mount(void);

void board_sd_unmount(void);

#ifdef __cplusplus
}
#endif
