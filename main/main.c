#include "board.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";

/* Placeholder screen until the player UI exists */
static void splash_create(lv_display_t *disp)
{
    lv_theme_t *theme = lv_theme_default_init(disp, lv_color_hex(0x3ea6ff), lv_color_hex(0xff8a3d),
                                              true, LV_FONT_DEFAULT);
    lv_display_set_theme(disp, theme);

    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x10141c), 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_48, 0);
    lv_label_set_text(title, LV_SYMBOL_AUDIO "  CrowPanel Player");
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -20);

    lv_obj_t *sub = lv_label_create(scr);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x8a94a6), 0);
    lv_label_set_text(sub, "Board ready - player coming soon");
    lv_obj_align_to(sub, title, LV_ALIGN_OUT_BOTTOM_MID, 0, 16);
}

void app_main(void)
{
    lv_display_t *disp = NULL;
    ESP_ERROR_CHECK(board_init(&disp));

    if (lvgl_port_lock(0)) {
        splash_create(disp);
        lvgl_port_unlock();
    }

    /* Light up after the first frame has been rendered */
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_ERROR_CHECK(board_set_backlight(100));
    ESP_LOGI(TAG, "started");
}
