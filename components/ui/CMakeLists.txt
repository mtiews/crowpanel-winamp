idf_component_register(SRCS "ui.c" "ui_find.c" "ui_podcast.c" "ui_radio.c" "ui_settings.c" "ui_wifi.c" "lv_mem_psram.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lvgl player
                       PRIV_REQUIRES esp_lvgl_port net mynd_ble library podcast radio_dir esp_app_format esp_timer
                       EMBED_FILES "fonts/VT323-Regular.ttf"
                       WHOLE_ARCHIVE)  # lv_mem_psram.c provides LVGL's allocator, only referenced by lvgl
