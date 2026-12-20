idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES board player net ui esp_lvgl_port nvs_flash
                       INCLUDE_DIRS ".")
