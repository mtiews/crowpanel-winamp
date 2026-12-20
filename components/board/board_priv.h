/* Internal helpers shared between the board source files. Not part of the public API. */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* Outputs of the STC8H1K co-processor */
typedef enum {
    BOARD_STC8_OUT_TOUCH_RST = 0,
    BOARD_STC8_OUT_CAM_RST = 1,
    BOARD_STC8_OUT_AMP_SD = 2,      /* audio amp shutdown, active high: 0 = amp on */
    BOARD_STC8_OUT_LCD_BL_PWR = 3,
} board_stc8_out_t;

esp_err_t board_stc8_set_gpio(board_stc8_out_t out, bool level);
