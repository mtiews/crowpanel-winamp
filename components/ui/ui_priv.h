/* Shared look and helpers of the UI (internal) */
#pragma once

#include "lvgl.h"
#include "radio_dir.h"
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
    UI_SECTION_SPEAKER,
    UI_SECTION_ABOUT,
    UI_SECTION_COUNT,
} ui_section_t;

void ui_settings_create(const ui_fonts_t *fonts, const ui_hooks_t *hooks, const char *sd_root);
void ui_settings_open(ui_section_t section);    /* UI_SECTION_COUNT: the section used last */
void ui_settings_tick(void);                    /* called from the UI timer */

/* List rows shared by the tabs (ui.c) */
lv_obj_t *ui_list_create(lv_obj_t *parent);
lv_obj_t *ui_list_add(lv_obj_t *list, const char *text, lv_event_cb_t cb, intptr_t tag);  /* cb NULL: info row */
void ui_list_highlight(lv_obj_t *list, int index);
void ui_set_fullscreen_delay(uint8_t seconds);              /* 0: off */

/* Full screen text input with keyboard (ui_find.c); @p cb gets the text after the dialog closed */
typedef void (*ui_text_cb_t)(const char *text);
void ui_text_input(const char *title, const char *placeholder, ui_text_cb_t cb);

/* PODCAST tab (ui_podcast.c) */
void ui_podcast_create(lv_obj_t *tab, const ui_fonts_t *fonts, const char *sd_root);
void ui_podcast_tick(void);
void ui_podcast_step(int delta);                            /* prev/next episode, 0: replay */
void ui_podcast_playing(bool active);                       /* highlight the playing episode */
void ui_play_podcast(const char *url, const char *title, const char *podcast);   /* ui.c */
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t color, int x, int y, int w, int h,
                    lv_event_cb_t cb);

/* Playback (ui.c) */
void ui_play_station(int index);
int ui_playing_station(void);                               /* -1: none or not in the list */
void ui_set_playing_station(int index);                     /* the list was edited */
void ui_play_found(int index);                              /* entry of the search results */
void ui_found_list_changed(void);                           /* new search results replaced the old */

/* RADIO tab (ui_radio.c): station list with toolbar (FIND, EDIT) */
void ui_radio_create(lv_obj_t *tab, const ui_fonts_t *fonts, const ui_station_t *stations, size_t count,
                     const ui_hooks_t *hooks);
size_t ui_radio_count(void);
const ui_station_t *ui_radio_get(size_t index);
void ui_radio_playing(int index);                           /* highlight, -1: none */
bool ui_has_station(const char *url);
bool ui_add_station(const char *name, const char *url);    /* false: not saved on the SD card */

/* Station search (ui_find.c), shown by FIND in the RADIO tab; results from radio-browser.info */
void ui_find_create(lv_obj_t *tab, const ui_fonts_t *fonts);
void ui_find_tick(void);
size_t ui_find_count(void);
const radio_dir_station_t *ui_find_get(size_t index);
void ui_find_playing(int index, const radio_dir_station_t *current);   /* -1/NULL: none */

/* Wi-Fi page (ui_wifi.c) */
void ui_wifi_create(lv_obj_t *page, const lv_font_t *font_list, const lv_font_t *font_small);
void ui_wifi_shown(void);   /* page became visible: refresh the scan */
void ui_wifi_tick(void);
