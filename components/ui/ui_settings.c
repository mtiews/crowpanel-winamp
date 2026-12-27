/*
 * Settings screen: a menu of sections on the left, the page of the selected section on the
 * right. Kept apart from the player screen so normal use stays uncluttered. To add a section,
 * add an entry to ui_section_t and to s_sections.
 */
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "library.h"
#include "mynd_ble.h"
#include "net.h"
#include "ui_priv.h"

#define MARGIN          6
#define NAV_W           200
#define NAV_BTN_H       62
#define PAGE_X          (MARGIN + NAV_W + MARGIN)
#define PAGE_W          (UI_SCREEN_W - PAGE_X - MARGIN)
#define PAGE_H          (UI_SCREEN_H - 2 * MARGIN)
#define BRIGHTNESS_MIN  5           /* never fully dark: the screen must stay usable */
#define FULLSCREEN_STEP 10          /* seconds per slider step; step 0 = off */
#define FULLSCREEN_MAX  120
#define ABOUT_REFRESH_MS 1000

typedef struct {
    const char *name;
    void (*create)(lv_obj_t *page);
    void (*shown)(void);
    void (*tick)(void);
} section_t;

static ui_fonts_t s_fonts;
static ui_hooks_t s_hooks;
static const char *s_sd_root;

static lv_obj_t *s_screen, *s_back_to;
static lv_obj_t *s_nav[UI_SECTION_COUNT], *s_pages[UI_SECTION_COUNT];
static int s_active = -1;

/* ---------- helpers ---------- */

static lv_obj_t *text_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, int x, int y)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, color, 0);
    lv_obj_set_pos(lbl, x, y);
    lv_label_set_text(lbl, "");
    return lbl;
}

static lv_obj_t *nav_button(lv_obj_t *parent, const char *text, int y, lv_event_cb_t cb, void *user)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, 0, y);
    lv_obj_set_size(btn, NAV_W, NAV_BTN_H);
    lv_obj_set_style_bg_color(btn, COL_PANEL_HI, 0);
    lv_obj_set_style_bg_color(btn, COL_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(btn, COL_LCD, LV_STATE_CHECKED);
    lv_obj_set_style_border_color(btn, COL_EDGE, 0);
    lv_obj_set_style_border_color(btn, COL_ACCENT, LV_STATE_CHECKED);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_radius(btn, 4, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_left(btn, 14, 0);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_obj_set_style_text_color(lbl, COL_ACCENT, LV_STATE_CHECKED);
    lv_label_set_text(lbl, text);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user);
    return btn;
}

/* ---------- display page ---------- */

static lv_obj_t *s_brightness_value;

static void on_brightness(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    const uint8_t v = (uint8_t)lv_slider_get_value(slider);
    const bool persist = lv_event_get_code(e) == LV_EVENT_RELEASED;
    lv_label_set_text_fmt(s_brightness_value, "%u%%", v);
    s_hooks.brightness = v;
    if (s_hooks.set_brightness) {
        s_hooks.set_brightness(v, persist);
    }
}

static lv_obj_t *s_fullscreen_value;

static void fullscreen_label(uint8_t seconds)
{
    if (seconds) {
        lv_label_set_text_fmt(s_fullscreen_value, "%u s", seconds);
    } else {
        lv_label_set_text(s_fullscreen_value, "OFF");
    }
}

static void on_fullscreen(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    const uint8_t seconds = (uint8_t)(lv_slider_get_value(slider) * FULLSCREEN_STEP);
    fullscreen_label(seconds);
    if (seconds != s_hooks.fullscreen_delay) {
        s_hooks.fullscreen_delay = seconds;
        ui_set_fullscreen_delay(seconds);
    }
    if (lv_event_get_code(e) == LV_EVENT_RELEASED && s_hooks.save_fullscreen_delay) {
        s_hooks.save_fullscreen_delay(seconds);
    }
}

static void display_create(lv_obj_t *page)
{
    lv_obj_t *title = text_label(page, s_fonts.list, COL_LCD_DIM, 16, 14);
    lv_label_set_text(title, "BRIGHTNESS");

    lv_obj_t *slider = lv_slider_create(page);
    lv_obj_set_pos(slider, 30, 74);
    lv_obj_set_size(slider, PAGE_W - 170, 18);
    lv_slider_set_range(slider, BRIGHTNESS_MIN, 100);
    lv_slider_set_value(slider, s_hooks.brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, COL_PANEL_HI, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, COL_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 10, LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 24);
    lv_obj_add_event_cb(slider, on_brightness, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, on_brightness, LV_EVENT_RELEASED, NULL);

    s_brightness_value = text_label(page, s_fonts.list, COL_LCD_ON, PAGE_W - 110, 64);
    lv_label_set_text_fmt(s_brightness_value, "%u%%", s_hooks.brightness);

    lv_obj_t *fs_title = text_label(page, s_fonts.list, COL_LCD_DIM, 16, 134);
    lv_label_set_text(fs_title, "FULL SCREEN AFTER");

    lv_obj_t *fs = lv_slider_create(page);
    lv_obj_set_pos(fs, 30, 194);
    lv_obj_set_size(fs, PAGE_W - 170, 18);
    lv_slider_set_range(fs, 0, FULLSCREEN_MAX / FULLSCREEN_STEP);
    lv_slider_set_value(fs, s_hooks.fullscreen_delay / FULLSCREEN_STEP, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(fs, COL_PANEL_HI, LV_PART_MAIN);
    lv_obj_set_style_bg_color(fs, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(fs, COL_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(fs, 10, LV_PART_KNOB);
    lv_obj_set_ext_click_area(fs, 24);
    lv_obj_add_event_cb(fs, on_fullscreen, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(fs, on_fullscreen, LV_EVENT_RELEASED, NULL);

    s_fullscreen_value = text_label(page, s_fonts.list, COL_LCD_ON, PAGE_W - 110, 184);
    fullscreen_label(s_hooks.fullscreen_delay);
}

/* ---------- speaker page (Teufel MYND over BLE) ---------- */

static lv_obj_t *s_speaker_value, *s_speaker_state;

static void on_speaker_volume(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    const uint8_t v = (uint8_t)lv_slider_get_value(slider);
    const bool persist = lv_event_get_code(e) == LV_EVENT_RELEASED;
    lv_label_set_text_fmt(s_speaker_value, "%u%%", v);
    if (v == s_hooks.speaker_volume && !persist) {
        return;
    }
    s_hooks.speaker_volume = v;
    if (s_hooks.set_speaker_volume) {
        s_hooks.set_speaker_volume(v, persist);
    }
}

static void speaker_tick(void)
{
    mynd_status_t m;
    mynd_ble_get_status(&m);
    char text[160];
    if (!m.connected) {
        strlcpy(text, "NOT CONNECTED\nSwitch the MYND on, it is found over Bluetooth.", sizeof(text));
    } else {
        char battery[8] = "--";
        if (m.battery >= 0) {
            snprintf(battery, sizeof(battery), "%d%%", m.battery);
        }
        snprintf(text, sizeof(text), "BATTERY   %s\nVOLUME    %u%%\nUSB AUDIO %s", battery, m.volume,
                 m.sources & MYND_SOURCE_USB ? "OK" : "NOT CONNECTED - replug the cable");
    }
    if (strcmp(lv_label_get_text(s_speaker_state), text) != 0) {
        lv_label_set_text(s_speaker_state, text);
    }
}

static void speaker_create(lv_obj_t *page)
{
    lv_obj_t *title = text_label(page, s_fonts.list, COL_LCD_DIM, 16, 14);
    lv_label_set_text(title, "MYND VOLUME");

    lv_obj_t *slider = lv_slider_create(page);
    lv_obj_set_pos(slider, 30, 74);
    lv_obj_set_size(slider, PAGE_W - 170, 18);
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, s_hooks.speaker_volume, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, COL_PANEL_HI, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, COL_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 10, LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 24);
    lv_obj_add_event_cb(slider, on_speaker_volume, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, on_speaker_volume, LV_EVENT_RELEASED, NULL);

    s_speaker_value = text_label(page, s_fonts.list, COL_LCD_ON, PAGE_W - 110, 64);
    lv_label_set_text_fmt(s_speaker_value, "%u%%", s_hooks.speaker_volume);

    lv_obj_t *hint = text_label(page, s_fonts.small, COL_LCD_DIM, 16, 116);
    lv_obj_set_width(hint, PAGE_W - 40);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(hint, "Set on every connect, and restored when the speaker changes it by itself (it does when USB audio starts).");

    s_speaker_state = text_label(page, s_fonts.list, COL_LCD_ON, 16, 190);
    lv_obj_set_width(s_speaker_state, PAGE_W - 40);
    lv_label_set_long_mode(s_speaker_state, LV_LABEL_LONG_MODE_WRAP);
    speaker_tick();
}

/* ---------- about page ---------- */

enum { ABOUT_AUDIO, ABOUT_NETWORK, ABOUT_MEMORY, ABOUT_UPTIME, ABOUT_DYNAMIC_COUNT };
static lv_obj_t *s_about_dyn[ABOUT_DYNAMIC_COUNT];
static uint32_t s_about_last;

static lv_obj_t *about_row(lv_obj_t *page, int row, const char *key, const char *value)
{
    const int y = 12 + row * 42;
    lv_obj_t *k = text_label(page, s_fonts.list, COL_LCD_DIM, 16, y);
    lv_label_set_text(k, key);
    lv_obj_t *v = text_label(page, s_fonts.list, COL_LCD_ON, 170, y);
    lv_obj_set_width(v, PAGE_W - 190);
    lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(v, value);
    return v;
}

static void about_create(lv_obj_t *page)
{
    const esp_app_desc_t *app = esp_app_get_description();
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    char text[64];
    int row = 0;

    about_row(page, row++, "FIRMWARE", app->version);
    snprintf(text, sizeof(text), "%s %s", app->date, app->time);
    about_row(page, row++, "BUILT", text);
    about_row(page, row++, "ESP-IDF", app->idf_ver);
    snprintf(text, sizeof(text), "ESP32-P4 rev v%d.%d, %d cores", chip.revision / 100, chip.revision % 100,
             chip.cores);
    about_row(page, row++, "CHIP", text);
    snprintf(text, sizeof(text), "ESP32-C6, firmware %s",
             net_coprocessor_version()[0] ? net_coprocessor_version() : "unknown");
    about_row(page, row++, "WI-FI", text);
    s_about_dyn[ABOUT_AUDIO] = about_row(page, row++, "AUDIO OUT", "");
    s_about_dyn[ABOUT_NETWORK] = about_row(page, row++, "NETWORK", "");
    uint64_t total = 0, free_bytes = 0;
    if (!s_sd_root) {
        strlcpy(text, "not found", sizeof(text));
    } else if (library_space(s_sd_root, &total, &free_bytes) == ESP_OK) {
        snprintf(text, sizeof(text), "%.1f GB free of %.1f GB", free_bytes / 1e9, total / 1e9);
    } else {
        strlcpy(text, "mounted", sizeof(text));
    }
    about_row(page, row++, "SD CARD", text);
    s_about_dyn[ABOUT_MEMORY] = about_row(page, row++, "FREE RAM", "");
    s_about_dyn[ABOUT_UPTIME] = about_row(page, row++, "UPTIME", "");
}

static void about_refresh(void)
{
    char out[64];
    player_get_output(out, sizeof(out));
    lv_label_set_text(s_about_dyn[ABOUT_AUDIO], out);

    net_status_t ns;
    net_get_status(&ns);
    if (ns.state == NET_STATE_CONNECTED) {
        lv_label_set_text_fmt(s_about_dyn[ABOUT_NETWORK], "%s  %s", ns.ip, ns.ssid);
    } else {
        lv_label_set_text(s_about_dyn[ABOUT_NETWORK], ns.state == NET_STATE_CONNECTING ? "connecting..." :
                                                      "not connected");
    }
    lv_label_set_text_fmt(s_about_dyn[ABOUT_MEMORY], "%u KB internal, %u KB PSRAM",
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    const uint64_t s = esp_timer_get_time() / 1000000;
    lv_label_set_text_fmt(s_about_dyn[ABOUT_UPTIME], "%lud %02lu:%02lu:%02lu", (unsigned long)(s / 86400),
                          (unsigned long)(s / 3600 % 24), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
    s_about_last = lv_tick_get();
}

static void about_tick(void)
{
    if (lv_tick_elaps(s_about_last) >= ABOUT_REFRESH_MS) {
        about_refresh();
    }
}

/* ---------- sections ---------- */

static void wifi_create(lv_obj_t *page)
{
    ui_wifi_create(page, s_fonts.list, s_fonts.small);
}

static const section_t s_sections[UI_SECTION_COUNT] = {
    [UI_SECTION_WIFI] = { LV_SYMBOL_WIFI "  WI-FI", wifi_create, ui_wifi_shown, ui_wifi_tick },
    [UI_SECTION_DISPLAY] = { LV_SYMBOL_IMAGE "  DISPLAY", display_create, NULL, NULL },
    [UI_SECTION_SPEAKER] = { LV_SYMBOL_AUDIO "  SPEAKER", speaker_create, speaker_tick, speaker_tick },
    [UI_SECTION_ABOUT] = { LV_SYMBOL_LIST "  ABOUT", about_create, about_refresh, about_tick },
};

static void section_select(int index)
{
    for (int i = 0; i < UI_SECTION_COUNT; i++) {
        lv_obj_set_state(s_nav[i], LV_STATE_CHECKED, i == index);
        lv_obj_set_hidden(s_pages[i], i != index);
    }
    s_active = index;
    if (s_sections[index].shown) {
        s_sections[index].shown();
    }
}

static void on_nav(lv_event_t *e)
{
    section_select((int)(intptr_t)lv_event_get_user_data(e));
}

static void on_back(lv_event_t *e)
{
    if (s_back_to) {
        lv_screen_load(s_back_to);
    }
}

/* ---------- public ---------- */

void ui_settings_create(const ui_fonts_t *fonts, const ui_hooks_t *hooks, const char *sd_root)
{
    s_fonts = *fonts;
    if (hooks) {
        s_hooks = *hooks;
    }
    s_sd_root = sd_root;

    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, COL_BG, 0);
    lv_obj_set_scrollable(s_screen, false);

    lv_obj_t *nav = lv_obj_create(s_screen);
    lv_obj_remove_style_all(nav);
    lv_obj_set_pos(nav, MARGIN, MARGIN);
    lv_obj_set_size(nav, NAV_W, PAGE_H);
    lv_obj_set_scrollable(nav, false);

    nav_button(nav, LV_SYMBOL_LEFT "  BACK", 0, on_back, NULL);
    for (int i = 0; i < UI_SECTION_COUNT; i++) {
        s_nav[i] = nav_button(nav, s_sections[i].name, NAV_BTN_H + 18 + i * (NAV_BTN_H + 8), on_nav,
                              (void *)(intptr_t)i);

        lv_obj_t *page = lv_obj_create(s_screen);
        lv_obj_set_pos(page, PAGE_X, MARGIN);
        lv_obj_set_size(page, PAGE_W, PAGE_H);
        lv_obj_set_style_bg_color(page, COL_LCD, 0);
        lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(page, COL_EDGE, 0);
        lv_obj_set_style_border_width(page, 2, 0);
        lv_obj_set_style_radius(page, 4, 0);
        lv_obj_set_style_pad_all(page, 0, 0);
        lv_obj_set_scrollable(page, false);
        s_pages[i] = page;
        s_sections[i].create(page);
    }
}

void ui_settings_open(ui_section_t section)
{
    if (lv_screen_active() != s_screen) {
        s_back_to = lv_screen_active();
    }
    if (section >= UI_SECTION_COUNT) {
        section = s_active >= 0 ? (ui_section_t)s_active : UI_SECTION_WIFI;
    }
    lv_screen_load(s_screen);
    section_select(section);
}

void ui_settings_tick(void)
{
    if (lv_screen_active() == s_screen && s_active >= 0 && s_sections[s_active].tick) {
        s_sections[s_active].tick();
    }
}
