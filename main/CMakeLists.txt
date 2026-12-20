idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES board player net ui usb_audio esp_lvgl_port nvs_flash esp_timer
                       INCLUDE_DIRS ".")
