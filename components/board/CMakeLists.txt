idf_component_register(SRCS "board.c" "board_audio.c" "board_sd.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lvgl esp_lvgl_port
                       PRIV_REQUIRES esp_lcd esp_driver_i2c esp_driver_gpio esp_driver_i2s esp_driver_sdmmc sdmmc fatfs esp_lcd_touch_gt911)
