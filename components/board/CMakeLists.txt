idf_component_register(SRCS "board.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lvgl esp_lvgl_port
                       PRIV_REQUIRES esp_lcd esp_driver_i2c esp_driver_gpio esp_lcd_touch_gt911)
