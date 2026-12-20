#include "ui.h"
#include "ui_priv.h"
#include "net.h"

#include <stdio.h>
#include <string.h>
#include "esp_lvgl_port.h"
#include "esp_timer.h"

#define SPEC_BANDS      24
#define SPEC_SEGMENTS   18
#define UI_PERIOD_MS    33          /* ~30 fps */
#define SPEC_FALL       0.035f      /* bar fall per frame */
#define PEAK_HOLD       20          /* frames */
#define PEAK_FALL       0.015f

typedef enum { MODE_RADIO, MODE_SD } ui_mode_t;

static const ui_station_t *s_stations;
static size_t s_station_count;
static char *const *s_tracks;
static size_t s_track_count;

static ui_mode_t s_mode = MODE_RADIO;
static int s_index = -1;            /* current entry in the active list */
static volatile bool s_track_finished;
static volatile bool s_track_error;

static lv_obj_t *s_time, *s_state_icon, *s_info, *s_title, *s_subtitle, *s_spectrum;
static lv_obj_t *s_vol_label, *s_wifi_icon;
static lv_obj_t *s_radio_list, *s_sd_list;

/* VT323 (SIL OFL 1.1, see fonts/VT323-OFL.txt), embedded and rendered by TinyTTF */
extern const uint8_t vt323_ttf_start[] asm("_binary_VT323_Regular_ttf_start");
extern const uint8_t vt323_ttf_end[] asm("_binary_VT323_Regular_ttf_end");

static const lv_font_t *s_font_small;   /* info, subtitle */
static const lv_font_t *s_font_list;    /* playlist rows */
static const lv_font_t *s_font_title;   /* scrolling title */

static const lv_font_t *ttf_font(int32_t size, const lv_font_t *fallback)
{
    lv_font_t *f = lv_tiny_ttf_create_data(vt323_ttf_start, vt323_ttf_end - vt323_ttf_start, size);
    if (!f) {
        return fallback;
    }
    f->fallback = fallback;     /* glyphs VT323 lacks */
    return f;
}

static void fonts_init(void)
{
    s_font_small = ttf_font(26, &lv_font_montserrat_20);
    s_font_list = ttf_font(28, &lv_font_montserrat_20);
    s_font_title = ttf_font(34, &lv_font_montserrat_28);
}

static float s_bars[SPEC_BANDS];
static float s_peaks[SPEC_BANDS];
static int s_peak_hold[SPEC_BANDS];

/* ---------- helpers ---------- */

static lv_obj_t *panel_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_bg_color(p, COL_PANEL, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(p, COL_EDGE, 0);
    lv_obj_set_style_border_width(p, 2, 0);
    lv_obj_set_style_radius(p, 4, 0);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_set_scrollable(p, false);
    return p;
}

static lv_obj_t *lcd_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *l = lv_obj_create(parent);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_obj_set_style_bg_color(l, COL_LCD, 0);
    lv_obj_set_style_border_color(l, lv_color_hex(0x000000), 0);
    lv_obj_set_style_border_width(l, 2, 0);
    lv_obj_set_style_radius(l, 2, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_obj_set_scrollable(l, false);
    return l;
}

static lv_obj_t *lcd_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, int x, int y)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, color, 0);
    lv_obj_set_pos(lbl, x, y);
    lv_label_set_text(lbl, "");
    return lbl;
}

/* Track display name: file name without folder and extension */
static void track_name(const char *path, char *out, size_t out_size)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    strlcpy(out, base, out_size);
    char *dot = strrchr(out, '.');
    if (dot) {
        *dot = '\0';
    }
}

/* Album display name: name of the folder containing the track */
static void track_folder(const char *path, char *out, size_t out_size)
{
    out[0] = '\0';
    const char *end = strrchr(path, '/');
    if (!end || end == path) {
        return;
    }
    const char *start = end - 1;
    while (start > path && *start != '/') {
        start--;
    }
    if (*start == '/') {
        start++;
    }
    size_t len = (size_t)(end - start);
    if (len >= out_size) {
        len = out_size - 1;
    }
    memcpy(out, start, len);
    out[len] = '\0';
}

/* ---------- playback control ---------- */

static void highlight(lv_obj_t *list, int index)
{
    const uint32_t n = lv_obj_get_child_count(list);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *btn = lv_obj_get_child(list, i);
        if ((int)i == index) {
            lv_obj_add_state(btn, LV_STATE_CHECKED);
            lv_obj_scroll_to_view(btn, LV_ANIM_ON);
        } else {
            lv_obj_remove_state(btn, LV_STATE_CHECKED);
        }
    }
}

static void play_index(ui_mode_t mode, int index)
{
    const size_t count = (mode == MODE_RADIO) ? s_station_count : s_track_count;
    if (count == 0) {
        return;
    }
    if (index < 0) {
        index = (int)count - 1;
    } else if (index >= (int)count) {
        index = 0;
    }
    s_mode = mode;
    s_index = index;
    s_track_finished = false;
    s_track_error = false;
    player_play(mode == MODE_RADIO ? s_stations[index].url : s_tracks[index]);
    highlight(s_radio_list, mode == MODE_RADIO ? index : -1);
    highlight(s_sd_list, mode == MODE_SD ? index : -1);
}

static void on_list_click(lv_event_t *e)
{
    const intptr_t v = (intptr_t)lv_event_get_user_data(e);
    play_index(v >= 0x10000 ? MODE_SD : MODE_RADIO, (int)(v & 0xFFFF));
}

static void on_play(lv_event_t *e)
{
    player_status_t st;
    player_get_status(&st);
    if (st.state == PLAYER_STATE_PAUSED) {
        player_toggle_pause();
    } else if (st.state == PLAYER_STATE_IDLE) {
        play_index(s_mode, s_index < 0 ? 0 : s_index);
    }
}

static void on_pause(lv_event_t *e)
{
    player_toggle_pause();
}

static void on_stop(lv_event_t *e)
{
    player_stop();
}

static void on_prev(lv_event_t *e)
{
    play_index(s_mode, s_index - 1);
}

static void on_next(lv_event_t *e)
{
    play_index(s_mode, s_index + 1);
}

static void on_volume(lv_event_t *e)
{
    const int v = lv_slider_get_value(lv_event_get_target(e));
    player_set_volume((uint8_t)v);
    lv_label_set_text_fmt(s_vol_label, "%d%%", v);
}

void ui_player_event(player_event_t event, void *user_ctx)
{
    /* Runs in the player task: only set flags, the UI timer does the rest */
    if (event == PLAYER_EVENT_FINISHED) {
        s_track_finished = true;
    } else if (event == PLAYER_EVENT_ERROR) {
        s_track_error = true;
    }
}

/* ---------- spectrum analyzer ---------- */

static void spectrum_draw(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t area;
    lv_obj_get_content_coords(obj, &area);

    const int w = lv_area_get_width(&area);
    const int h = lv_area_get_height(&area);
    const int bar_w = w / SPEC_BANDS;
    const int seg_h = h / SPEC_SEGMENTS;

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = 0;

    for (int b = 0; b < SPEC_BANDS; b++) {
        const int lit = (int)(s_bars[b] * SPEC_SEGMENTS + 0.5f);
        const int peak = (int)(s_peaks[b] * SPEC_SEGMENTS + 0.5f);
        for (int s = 0; s < SPEC_SEGMENTS; s++) {
            const float pos = (float)s / SPEC_SEGMENTS;
            lv_color_t on = pos > 0.8f ? lv_color_hex(0xff3b2f) :
                            pos > 0.6f ? lv_color_hex(0xffd23c) : COL_LCD_ON;
            if (s < lit || (s == peak - 1 && peak > 0)) {
                dsc.bg_color = on;
            } else {
                dsc.bg_color = COL_LCD_OFF;
            }
            lv_area_t seg = {
                .x1 = area.x1 + b * bar_w + 1,
                .x2 = area.x1 + (b + 1) * bar_w - 2,
                .y2 = area.y2 - s * seg_h - 1,
                .y1 = area.y2 - (s + 1) * seg_h + 1,
            };
            lv_draw_rect(layer, &dsc, &seg);
        }
    }
}

static void spectrum_update(bool active)
{
    float now[SPEC_BANDS] = { 0 };
    if (active) {
        player_get_spectrum(now, SPEC_BANDS);
    }
    for (int b = 0; b < SPEC_BANDS; b++) {
        s_bars[b] = now[b] > s_bars[b] ? now[b] : (s_bars[b] - SPEC_FALL > 0 ? s_bars[b] - SPEC_FALL : 0);
        if (s_bars[b] >= s_peaks[b]) {
            s_peaks[b] = s_bars[b];
            s_peak_hold[b] = PEAK_HOLD;
        } else if (s_peak_hold[b] > 0) {
            s_peak_hold[b]--;
        } else {
            s_peaks[b] = s_peaks[b] - PEAK_FALL > 0 ? s_peaks[b] - PEAK_FALL : 0;
        }
    }
    lv_obj_invalidate(s_spectrum);
}

static void on_settings(lv_event_t *e)
{
    ui_settings_open(UI_SECTION_COUNT);     /* the section used last */
}

static void on_wifi_icon(lv_event_t *e)
{
    ui_settings_open(UI_SECTION_WIFI);
}

static void wifi_icon_update(void)
{
    net_status_t ns;
    net_get_status(&ns);
    static int last = -1;
    if ((int)ns.state == last && ns.state != NET_STATE_CONNECTING) {
        return;
    }
    last = ns.state;
    lv_color_t c = COL_LCD_OFF;
    if (ns.state == NET_STATE_CONNECTED) {
        c = COL_LCD_ON;
    } else if (ns.state == NET_STATE_CONNECTING) {
        c = (lv_tick_get() / 500) % 2 ? COL_LCD_DIM : COL_LCD_OFF;     /* blink */
    }
    lv_obj_set_style_text_color(s_wifi_icon, c, 0);
}

/* ---------- periodic refresh ---------- */

static volatile int64_t s_last_refresh_us;

int64_t ui_last_refresh_us(void)
{
    return s_last_refresh_us;
}

static void ui_tick(lv_timer_t *t)
{
    s_last_refresh_us = esp_timer_get_time();
    if (s_track_finished) {
        s_track_finished = false;
        if (s_mode == MODE_SD) {
            play_index(MODE_SD, s_index + 1);   /* continue with the next track */
        }
    }

    player_status_t st;
    player_get_status(&st);

    static const char *icons[] = {
        [PLAYER_STATE_IDLE] = LV_SYMBOL_STOP,
        [PLAYER_STATE_CONNECTING] = LV_SYMBOL_REFRESH,
        [PLAYER_STATE_PLAYING] = LV_SYMBOL_PLAY,
        [PLAYER_STATE_PAUSED] = LV_SYMBOL_PAUSE,
    };
    lv_label_set_text(s_state_icon, icons[st.state]);

    const uint32_t sec = st.position_ms / 1000;
    if (st.state == PLAYER_STATE_IDLE) {
        lv_label_set_text(s_time, "--:--");
    } else if (sec >= 3600) {
        lv_label_set_text_fmt(s_time, "%lu:%02lu", (unsigned long)(sec / 3600), (unsigned long)(sec / 60 % 60));
    } else {
        lv_label_set_text_fmt(s_time, "%02lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
    }

    if (st.state == PLAYER_STATE_PLAYING || st.state == PLAYER_STATE_PAUSED) {
        lv_label_set_text_fmt(s_info, "%s  %lu kHz  %s", st.codec, (unsigned long)(st.sample_rate / 1000),
                              st.channels > 1 ? "STEREO" : "MONO");
    } else if (st.state == PLAYER_STATE_CONNECTING) {
        lv_label_set_text(s_info, "BUFFERING...");
    } else {
        lv_label_set_text(s_info, s_track_error ? "ERROR - SOURCE UNAVAILABLE" : "");
    }

    /* Title and subtitle */
    char title[128] = "", sub[128] = "";
    if (s_index >= 0 && st.state != PLAYER_STATE_IDLE) {
        if (s_mode == MODE_RADIO) {
            char station[96];
            player_get_meta(station, sizeof(station), title, sizeof(title));
            strlcpy(sub, s_stations[s_index].name, sizeof(sub));
            if (title[0] == '\0' || strcmp(title, station) == 0) {
                strlcpy(title, station[0] ? station : s_stations[s_index].name, sizeof(title));
            }
        } else {
            track_name(s_tracks[s_index], title, sizeof(title));
            track_folder(s_tracks[s_index], sub, sizeof(sub));
        }
    } else {
        strlcpy(title, "CROWPANEL PLAYER", sizeof(title));
    }
    if (strcmp(lv_label_get_text(s_title), title) != 0) {
        lv_label_set_text(s_title, title);
    }
    if (strcmp(lv_label_get_text(s_subtitle), sub) != 0) {
        lv_label_set_text(s_subtitle, sub);
    }

    spectrum_update(st.state == PLAYER_STATE_PLAYING);
    wifi_icon_update();
    ui_settings_tick();
}

/* ---------- build ---------- */

static lv_obj_t *transport_button(lv_obj_t *parent, const char *symbol, int x, int y, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, 78, 62);
    lv_obj_set_style_bg_color(btn, COL_PANEL_HI, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn, COL_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(btn, COL_EDGE, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_radius(btn, 3, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_label_set_text(lbl, symbol);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    return btn;
}

/* Shared row styles: one copy for all list rows instead of local styles per row */
static lv_style_t s_row_style, s_row_checked, s_row_pressed;

static void list_styles_init(void)
{
    lv_style_init(&s_row_style);
    lv_style_set_bg_opa(&s_row_style, LV_OPA_COVER);
    lv_style_set_bg_color(&s_row_style, COL_LCD);
    lv_style_set_text_color(&s_row_style, COL_LCD_DIM);
    lv_style_set_text_font(&s_row_style, s_font_list);
    lv_style_set_pad_hor(&s_row_style, 10);
    lv_style_set_pad_ver(&s_row_style, 5);
    lv_style_set_border_width(&s_row_style, 1);
    lv_style_set_border_side(&s_row_style, LV_BORDER_SIDE_BOTTOM);
    lv_style_set_border_color(&s_row_style, COL_LCD_OFF);
    lv_style_set_radius(&s_row_style, 0);
    lv_style_set_width(&s_row_style, lv_pct(100));
    lv_style_set_height(&s_row_style, LV_SIZE_CONTENT);

    lv_style_init(&s_row_checked);
    lv_style_set_bg_color(&s_row_checked, lv_color_hex(0x123a20));
    lv_style_set_text_color(&s_row_checked, COL_LCD_ON);

    lv_style_init(&s_row_pressed);
    lv_style_set_bg_color(&s_row_pressed, lv_color_hex(0x1b4d2b));
}

static lv_obj_t *playlist_create(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 0, 0);
    lv_obj_t *list = lv_obj_create(tab);
    lv_obj_set_size(list, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_color(list, COL_LCD, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 0, 0);
    return list;
}

static void playlist_add(lv_obj_t *list, const char *text, intptr_t tag)
{
    /* A row is a single clickable label: half the objects of button + label */
    lv_obj_t *row = lv_label_create(list);
    lv_obj_add_style(row, &s_row_style, 0);
    lv_obj_add_style(row, &s_row_checked, LV_STATE_CHECKED);
    lv_obj_add_style(row, &s_row_pressed, LV_STATE_PRESSED);
    lv_label_set_long_mode(row, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(row, text);
    lv_obj_set_clickable(row, true);
    lv_obj_add_event_cb(row, on_list_click, LV_EVENT_CLICKED, (void *)tag);
}

void ui_init(lv_display_t *disp, const ui_station_t *stations, size_t station_count,
             char *const *tracks, size_t track_count, const ui_hooks_t *hooks)
{
    s_stations = stations;
    s_station_count = station_count;
    s_tracks = tracks;
    s_track_count = track_count;
    if (station_count == 0 && track_count > 0) {
        s_mode = MODE_SD;
    }

    fonts_init();
    list_styles_init();
    lv_display_set_theme(disp, lv_theme_default_init(disp, COL_ACCENT, COL_LCD_ON, true, &lv_font_montserrat_20));

    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_set_scrollable(scr, false);

    /* Layout: left column = display, spectrum, controls; right column = playlists */

    /* --- display + spectrum --- */
    lv_obj_t *main_win = panel_create(scr, 6, 6, 430, 326);

    lv_obj_t *lcd = lcd_create(main_win, 7, 7, 414, 150);
    s_state_icon = lcd_label(lcd, &lv_font_montserrat_28, COL_LCD_ON, 12, 14);
    s_time = lcd_label(lcd, &lv_font_montserrat_48, COL_LCD_ON, 52, 0);
    s_wifi_icon = lcd_label(lcd, &lv_font_montserrat_28, COL_LCD_OFF, 368, 14);
    lv_label_set_text(s_wifi_icon, LV_SYMBOL_WIFI);
    lv_obj_set_clickable(s_wifi_icon, true);    /* shortcut to the Wi-Fi settings */
    lv_obj_set_ext_click_area(s_wifi_icon, 16);
    lv_obj_add_event_cb(s_wifi_icon, on_wifi_icon, LV_EVENT_CLICKED, NULL);
    s_info = lcd_label(lcd, s_font_small, COL_LCD_DIM, 14, 58);
    s_title = lcd_label(lcd, s_font_title, COL_LCD_ON, 12, 82);
    lv_obj_set_width(s_title, 386);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    s_subtitle = lcd_label(lcd, s_font_small, COL_LCD_DIM, 14, 116);
    lv_obj_set_width(s_subtitle, 386);
    lv_label_set_long_mode(s_subtitle, LV_LABEL_LONG_MODE_DOTS);

    lv_obj_t *spec_frame = lcd_create(main_win, 7, 164, 414, 154);
    s_spectrum = lv_obj_create(spec_frame);
    lv_obj_remove_style_all(s_spectrum);
    lv_obj_set_size(s_spectrum, lv_pct(100), lv_pct(100));
    lv_obj_set_style_pad_all(s_spectrum, 6, 0);
    lv_obj_add_event_cb(s_spectrum, spectrum_draw, LV_EVENT_DRAW_MAIN, NULL);

    /* --- transport + volume --- */
    lv_obj_t *ctrl = panel_create(scr, 6, 338, 430, 136);
    transport_button(ctrl, LV_SYMBOL_PREV, 8, 8, on_prev);
    transport_button(ctrl, LV_SYMBOL_PLAY, 92, 8, on_play);
    transport_button(ctrl, LV_SYMBOL_PAUSE, 176, 8, on_pause);
    transport_button(ctrl, LV_SYMBOL_STOP, 260, 8, on_stop);
    transport_button(ctrl, LV_SYMBOL_NEXT, 344, 8, on_next);

    lv_obj_t *vol_icon = lv_label_create(ctrl);
    lv_obj_set_style_text_font(vol_icon, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(vol_icon, COL_TEXT, 0);
    lv_label_set_text(vol_icon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_pos(vol_icon, 12, 88);

    lv_obj_t *vol = lv_slider_create(ctrl);
    lv_obj_set_pos(vol, 62, 98);
    lv_obj_set_size(vol, 200, 14);
    lv_slider_set_range(vol, 0, 100);
    lv_slider_set_value(vol, player_get_volume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vol, COL_LCD, LV_PART_MAIN);
    lv_obj_set_style_bg_color(vol, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(vol, COL_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(vol, 8, LV_PART_KNOB);
    lv_obj_set_ext_click_area(vol, 20);
    lv_obj_add_event_cb(vol, on_volume, LV_EVENT_VALUE_CHANGED, NULL);

    s_vol_label = lv_label_create(ctrl);
    lv_obj_set_style_text_font(s_vol_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_vol_label, COL_TEXT, 0);
    lv_obj_set_pos(s_vol_label, 276, 93);
    lv_label_set_text_fmt(s_vol_label, "%d%%", player_get_volume());

    lv_obj_t *settings = transport_button(ctrl, LV_SYMBOL_SETTINGS, 344, 80, on_settings);
    lv_obj_set_height(settings, 46);

    /* --- playlists: full height on the right --- */
    lv_obj_t *tv = lv_tabview_create(scr);
    lv_obj_set_pos(tv, 442, 6);
    lv_obj_set_size(tv, 352, 468);
    lv_tabview_set_tab_bar_size(tv, 44);
    lv_obj_set_style_bg_color(tv, COL_PANEL, 0);
    lv_obj_set_style_border_color(tv, COL_EDGE, 0);
    lv_obj_set_style_border_width(tv, 2, 0);
    lv_obj_set_style_radius(tv, 4, 0);

    lv_obj_t *bar = lv_tabview_get_tab_bar(tv);
    lv_obj_set_style_bg_color(bar, COL_PANEL, 0);
    lv_obj_set_style_text_font(bar, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(bar, COL_TEXT, 0);

    char tab_name[32];
    s_radio_list = playlist_create(lv_tabview_add_tab(tv, "RADIO"));
    snprintf(tab_name, sizeof(tab_name), LV_SYMBOL_SD_CARD " %u", (unsigned)track_count);
    s_sd_list = playlist_create(lv_tabview_add_tab(tv, tab_name));
    lv_obj_set_scrollable(lv_tabview_get_content(tv), false);    /* tabs only via the bar */
    for (uint32_t i = 0; i < lv_obj_get_child_count(bar); i++) {
        lv_obj_t *tab_btn = lv_obj_get_child(bar, i);
        lv_obj_set_style_bg_opa(tab_btn, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(tab_btn, COL_TEXT, 0);
        lv_obj_set_style_text_color(tab_btn, COL_ACCENT, LV_STATE_CHECKED);
        lv_obj_set_style_border_color(tab_btn, COL_ACCENT, LV_STATE_CHECKED);
    }

    for (size_t i = 0; i < station_count; i++) {
        playlist_add(s_radio_list, stations[i].name, (intptr_t)i);
    }
    char name[160];
    for (size_t i = 0; i < track_count; i++) {
        track_name(tracks[i], name, sizeof(name));
        playlist_add(s_sd_list, name, (intptr_t)(0x10000 | i));
    }
    if (s_mode == MODE_SD) {
        lv_tabview_set_active(tv, 1, LV_ANIM_OFF);
    }

    const ui_fonts_t fonts = { .small = s_font_small, .list = s_font_list, .title = s_font_title };
    ui_settings_create(&fonts, hooks, track_count);

    lv_timer_create(ui_tick, UI_PERIOD_MS, NULL);
    ui_tick(NULL);
}
