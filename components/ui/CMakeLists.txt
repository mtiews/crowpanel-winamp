idf_component_register(SRCS "ui.c" "lv_mem_psram.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lvgl player
                       PRIV_REQUIRES esp_lvgl_port
                       WHOLE_ARCHIVE)  # lv_mem_psram.c provides LVGL's allocator, only referenced by lvgl
