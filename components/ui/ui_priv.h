/* Shared look and helpers of the UI (internal) */
#pragma once

#include "lvgl.h"
#include "ui.h"

/* ---------- look ----------
 * The panel has a steep, uneven response: dark values look much brighter than their
 * numbers suggest and low red is weak, so mid grays (e.g. 0x383838) appear light cyan.
 * Keep neutral grays at or below ~0x18 and give them a little extra red.
 */
#define COL_BG          lv_color_hex(0x060505)
#define COL_PANEL       lv_color_hex(0x121010)
#define COL_PANEL_HI    lv_color_hex(0x1c1817)
#define COL_EDGE        lv_color_hex(0x6a3a18)   /* dim amber, red-heavy tones stay true */
#define COL_LCD         lv_color_hex(0x040805)
#define COL_LCD_ON      lv_color_hex(0x3cff6e)
#define COL_LCD_DIM     lv_color_hex(0x1f7a3a)
#define COL_LCD_OFF     lv_color_hex(0x0c1a10)
#define COL_ACCENT      lv_color_hex(0xff9a2e)
#define COL_TEXT        lv_color_hex(0xe0c8b8)   /* compensates the cyan tint */


#define UI_SCREEN_W     800
#define UI_SCREEN_H     480

typedef struct {
    const lv_font_t *small;     /* info lines */
    const lv_font_t *list;      /* list rows */
    const lv_font_t *title;     /* big title */
} ui_fonts_t;

/* Settings screen (ui_settings.c): one page per section, picked in a menu on the left */
typedef enum {
    UI_SECTION_WIFI,
    UI_SECTION_DISPLAY,
    UI_SECTION_ABOUT,
    UI_SECTION_COUNT,
} ui_section_t;

void ui_settings_create(const ui_fonts_t *fonts, const ui_hooks_t *hooks, const char *sd_root);
void ui_settings_open(ui_section_t section);    /* UI_SECTION_COUNT: the section used last */
void ui_settings_tick(void);                    /* called from the UI timer */

/* Wi-Fi page (ui_wifi.c) */
void ui_wifi_create(lv_obj_t *page, const lv_font_t *font_list, const lv_font_t *font_small);
void ui_wifi_shown(void);   /* page became visible: refresh the scan */
void ui_wifi_tick(void);
