#include "ui.h"
#include "ui_priv.h"
#include "library.h"
#include "mynd_ble.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define SPEC_BANDS      24
#define SPEC_SEGMENTS   18
#define UI_PERIOD_MS    33          /* ~30 fps */
#define SPEC_FALL       0.035f      /* bar fall per frame */
#define PEAK_HOLD       20          /* frames */
#define PEAK_FALL       0.015f
#define COL_W           391         /* left column; the tabs get the other half */
#define BTN_W           58          /* transport buttons + settings */
#define BTN_STEP        62
#define TAB_RADIO       0
#define TAB_PODCAST     1
#define TAB_SD          2
#define FS_EXIT_MS      2000        /* full screen: not playing this long -> normal view */

typedef enum { MODE_RADIO, MODE_SD, MODE_FIND, MODE_PODCAST } ui_mode_t;

#define ROW_UP          (-1)        /* list tag of the ".." row */
#define PATH_MAX_LEN    300

static const char *s_sd_root;       /* NULL: no SD card */
static ui_hooks_t s_hooks;

/* The browser shows one folder; tapping a file plays that folder (the queue) from there on */
static library_dir_t s_browse;
static library_dir_t s_queue;
static int s_track = -1;            /* playing entry in s_queue */

static ui_mode_t s_mode = MODE_RADIO;
static int s_index = -1;            /* playing radio station, -1 if it was deleted */
static char s_radio_name[96];       /* its name (the list can be edited meanwhile) */
static int s_found = -1;            /* playing entry of the search results, -1 after a new search */
static radio_dir_station_t s_found_st;  /* the playing found station (results may be replaced) */
static char s_episode[128];         /* playing podcast episode */
static char s_podcast[96];          /* and its podcast */
static volatile bool s_track_finished;
static volatile bool s_track_error;

static lv_obj_t *s_time, *s_state_icon, *s_info, *s_title, *s_subtitle, *s_spectrum;
static lv_obj_t *s_vol_label, *s_vol_slider, *s_wifi_icon;
/* MYND status: [0] normal view, [1] full screen */
static lv_obj_t *s_mynd_box[2], *s_mynd_usb[2], *s_mynd_bat[2], *s_mynd_pct[2];
static lv_obj_t *s_fs_wifi;
static lv_obj_t *s_sd_list;
static lv_obj_t *s_main_screen;

/* Full screen view: big display and spectrum, shown after a while without touch during playback */
static lv_obj_t *s_fs, *s_fs_icon, *s_fs_time, *s_fs_info, *s_fs_title, *s_fs_sub, *s_fs_spectrum;
static uint8_t s_fs_delay;          /* seconds, 0: off */
static uint32_t s_fs_stopped_since; /* lv tick when playback stopped while shown, 0: playing */

/* VT323 (SIL OFL 1.1, see fonts/VT323-OFL.txt), embedded and rendered by TinyTTF */
extern const uint8_t vt323_ttf_start[] asm("_binary_VT323_Regular_ttf_start");
extern const uint8_t vt323_ttf_end[] asm("_binary_VT323_Regular_ttf_end");

static const lv_font_t *s_font_small;   /* info, subtitle */
static const lv_font_t *s_font_list;    /* playlist rows */
static const lv_font_t *s_font_title;   /* scrolling title */
static const lv_font_t *s_font_clock;   /* full screen: time */
static const lv_font_t *s_font_big;     /* full screen: title */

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
    s_font_clock = ttf_font(110, &lv_font_montserrat_48);
    s_font_big = ttf_font(56, &lv_font_montserrat_48);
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

void ui_list_highlight(lv_obj_t *list, int index)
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

static bool browse_at_root(void)
{
    return !s_browse.path || strcmp(s_browse.path, s_sd_root) == 0;
}

/* Row of the playing track in the browser list, -1 when its folder is not shown */
static int playing_row(void)
{
    if (s_mode != MODE_SD || s_track < 0 || !s_browse.path || !s_queue.path ||
        strcmp(s_browse.path, s_queue.path) != 0) {
        return -1;
    }
    return s_track + (browse_at_root() ? 0 : 1);
}

static void update_highlight(void)
{
    ui_radio_playing(s_mode == MODE_RADIO ? s_index : -1);
    ui_list_highlight(s_sd_list, playing_row());
    ui_find_playing(s_mode == MODE_FIND ? s_found : -1, s_mode == MODE_FIND ? &s_found_st : NULL);
    ui_podcast_playing(s_mode == MODE_PODCAST);
}

void ui_play_podcast(const char *url, const char *title, const char *podcast)
{
    s_mode = MODE_PODCAST;
    strlcpy(s_episode, title, sizeof(s_episode));
    strlcpy(s_podcast, podcast, sizeof(s_podcast));
    s_track_finished = false;
    s_track_error = false;
    player_play(url);
    update_highlight();
}

void ui_play_found(int index)
{
    const int count = (int)ui_find_count();
    if (count == 0) {
        return;
    }
    if (index < 0) {
        index = count - 1;
    } else if (index >= count) {
        index = 0;
    }
    const radio_dir_station_t *st = ui_find_get(index);
    s_mode = MODE_FIND;
    s_found = index;
    s_found_st = *st;
    s_track_finished = false;
    s_track_error = false;
    player_play(st->url);
    radio_dir_count_click(st->uuid);    /* radio-browser asks clients to report plays */
    update_highlight();
}

void ui_play_station(int index)
{
    const int count = (int)ui_radio_count();
    if (count == 0) {
        return;
    }
    if (index < 0) {
        index = count - 1;
    } else if (index >= count) {
        index = 0;
    }
    const ui_station_t *st = ui_radio_get(index);
    s_mode = MODE_RADIO;
    s_index = index;
    strlcpy(s_radio_name, st->name, sizeof(s_radio_name));
    s_track_finished = false;
    s_track_error = false;
    player_play(st->url);
    update_highlight();
}

int ui_playing_station(void)
{
    return s_mode == MODE_RADIO ? s_index : -1;
}

void ui_set_playing_station(int index)
{
    if (s_mode == MODE_RADIO) {
        s_index = index;
    }
}

/* Play file entry @p index of the queue folder; outside the files wrap or stop */
static void play_track(int index, bool wrap)
{
    const int first = (int)s_queue.dir_count, last = (int)s_queue.count - 1;
    if (last < first) {
        return;     /* no files */
    }
    if (index < first || index > last) {
        if (!wrap) {
            return;     /* end of the folder */
        }
        index = index < first ? last : first;
    }
    char path[PATH_MAX_LEN];
    library_dir_entry_path(&s_queue, index, path, sizeof(path));
    s_mode = MODE_SD;
    s_track = index;
    s_track_finished = false;
    s_track_error = false;
    player_play(path);
    update_highlight();
}

void ui_found_list_changed(void)
{
    s_found = -1;   /* the playing station keeps playing; prev/next start in the new list */
    update_highlight();
}

static void play_current(void)
{
    if (s_mode == MODE_RADIO) {
        ui_play_station(s_index < 0 ? 0 : s_index);
    } else if (s_mode == MODE_FIND) {
        ui_play_found(s_found < 0 ? 0 : s_found);
    } else if (s_mode == MODE_PODCAST) {
        ui_podcast_step(0);
    } else if (s_queue.path) {
        play_track(s_track < 0 ? (int)s_queue.dir_count : s_track, true);
    }
}

static void on_play(lv_event_t *e)
{
    player_status_t st;
    player_get_status(&st);
    if (st.state == PLAYER_STATE_PAUSED) {
        player_toggle_pause();
    } else if (st.state == PLAYER_STATE_IDLE) {
        play_current();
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
    if (s_mode == MODE_RADIO) {
        ui_play_station(s_index - 1);
    } else if (s_mode == MODE_FIND) {
        ui_play_found(s_found - 1);
    } else if (s_mode == MODE_PODCAST) {
        ui_podcast_step(-1);   /* newer */
    } else {
        play_track(s_track - 1, true);
    }
}

static void on_next(lv_event_t *e)
{
    if (s_mode == MODE_RADIO) {
        ui_play_station(s_index + 1);
    } else if (s_mode == MODE_FIND) {
        ui_play_found(s_found + 1);
    } else if (s_mode == MODE_PODCAST) {
        ui_podcast_step(1);    /* older */
    } else {
        play_track(s_track + 1, true);
    }
}

/* ---------- hardware keys ---------- */

#define KEY_VOLUME_STEP     4       /* slider steps per press (0.4 dB each) */
#define KEY_REPEAT_DELAY_MS 400
#define KEY_REPEAT_MS       120

typedef struct {
    ui_key_t key;
    bool pressed;
} key_msg_t;

static QueueHandle_t s_keys;
static int s_vol_held;              /* +1/-1 while a volume key is held */
static uint32_t s_vol_next_tick;
static uint8_t s_unmute_volume;     /* volume before MUTE, 0 if not muted */

void ui_key_event(ui_key_t key, bool pressed)
{
    if (s_keys) {
        const key_msg_t msg = { key, pressed };
        xQueueSend(s_keys, &msg, 0);
    }
}

static void volume_set(int v)
{
    v = v < 0 ? 0 : (v > 100 ? 100 : v);
    lv_slider_set_value(s_vol_slider, v, LV_ANIM_OFF);
    player_set_volume((uint8_t)v);
    lv_label_set_text_fmt(s_vol_label, "%d%%", v);
}

static void key_handle(const key_msg_t *m)
{
    if (m->key == UI_KEY_VOLUME_UP || m->key == UI_KEY_VOLUME_DOWN) {
        const int dir = m->key == UI_KEY_VOLUME_UP ? 1 : -1;
        if (m->pressed) {
            s_unmute_volume = 0;
            volume_set(player_get_volume() + dir * KEY_VOLUME_STEP);
            s_vol_held = dir;
            s_vol_next_tick = lv_tick_get() + KEY_REPEAT_DELAY_MS;
        } else if (s_vol_held == dir) {
            s_vol_held = 0;
        }
        return;
    }
    if (!m->pressed) {
        return;
    }
    switch (m->key) {
    case UI_KEY_MUTE:
        if (s_unmute_volume) {
            volume_set(s_unmute_volume);
            s_unmute_volume = 0;
        } else if (player_get_volume() > 0) {
            s_unmute_volume = player_get_volume();
            volume_set(0);
        }
        break;
    case UI_KEY_PLAY_PAUSE: {
        player_status_t st;
        player_get_status(&st);
        if (st.state == PLAYER_STATE_IDLE) {
            play_current();
        } else {
            player_toggle_pause();
        }
        break;
    }
    case UI_KEY_NEXT:
        on_next(NULL);
        break;
    case UI_KEY_PREV:
        on_prev(NULL);
        break;
    case UI_KEY_STOP:
        player_stop();
        break;
    default:
        break;
    }
}

static void keys_tick(void)
{
    key_msg_t m;
    while (s_keys && xQueueReceive(s_keys, &m, 0) == pdPASS) {
        key_handle(&m);
    }
    if (s_vol_held && (int32_t)(lv_tick_get() - s_vol_next_tick) >= 0) {
        volume_set(player_get_volume() + s_vol_held * KEY_VOLUME_STEP);
        s_vol_next_tick = lv_tick_get() + KEY_REPEAT_MS;
    }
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
    lv_obj_invalidate(s_fs && !lv_obj_is_hidden(s_fs) ? s_fs_spectrum : s_spectrum);
}

/* ---------- full screen view ---------- */

static void label_set(lv_obj_t *lbl, const char *text)
{
    if (strcmp(lv_label_get_text(lbl), text) != 0) {
        lv_label_set_text(lbl, text);
    }
}

void ui_set_fullscreen_delay(uint8_t seconds)
{
    s_fs_delay = seconds;
}

static bool fullscreen_shown(void)
{
    return !lv_obj_is_hidden(s_fs);
}

static void fullscreen_show(bool show)
{
    s_fs_stopped_since = 0;
    lv_obj_set_hidden(s_fs, !show);
}

/* The first touch only brings the normal view back, it does not reach the objects below */
static void on_fullscreen_press(lv_event_t *e)
{
    fullscreen_show(false);
}

static void fullscreen_tick(player_state_t state)
{
    if (fullscreen_shown()) {
        if (state == PLAYER_STATE_PLAYING || state == PLAYER_STATE_CONNECTING) {
            s_fs_stopped_since = 0;
        } else if (s_fs_stopped_since == 0) {
            s_fs_stopped_since = lv_tick_get() | 1;
        } else if (lv_tick_elaps(s_fs_stopped_since) > FS_EXIT_MS) {
            fullscreen_show(false);     /* paused or stopped */
        }
        return;
    }
    /* Only on the player screen with no dialog open (dialogs live on the top layer too) */
    if (s_fs_delay && state == PLAYER_STATE_PLAYING && lv_screen_active() == s_main_screen &&
        lv_obj_get_child_count(lv_layer_top()) == 1 &&
        lv_display_get_inactive_time(NULL) >= s_fs_delay * 1000u) {
        fullscreen_show(true);
    }
}

static lv_obj_t *mynd_box_create(lv_obj_t *parent, int i, const lv_font_t *icons, const lv_font_t *text, int gap);

static void fullscreen_create(void)
{
    s_fs = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_fs);
    lv_obj_set_size(s_fs, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_fs, COL_BG, 0);
    lv_obj_set_style_bg_opa(s_fs, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_fs, true);
    lv_obj_add_event_cb(s_fs, on_fullscreen_press, LV_EVENT_PRESSED, NULL);
    lv_obj_set_hidden(s_fs, true);

    lv_obj_t *lcd = lcd_create(s_fs, 10, 10, 780, 214);
    lv_obj_set_clickable(lcd, false);
    s_fs_icon = lcd_label(lcd, &lv_font_montserrat_48, COL_LCD_ON, 22, 30);
    s_fs_time = lcd_label(lcd, s_font_clock, COL_LCD_ON, 92, 0);
    s_fs_info = lcd_label(lcd, s_font_small, COL_LCD_DIM, 0, 0);
    lv_obj_align(s_fs_info, LV_ALIGN_TOP_RIGHT, -22, 34);
    lv_obj_t *status = lv_obj_create(lcd);
    lv_obj_remove_style_all(status);
    lv_obj_set_size(status, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(status, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(status, 18, 0);
    lv_obj_align(status, LV_ALIGN_TOP_RIGHT, -22, 66);
    mynd_box_create(status, 1, &lv_font_montserrat_28, s_font_title, 12);
    s_fs_wifi = lcd_label(status, &lv_font_montserrat_28, COL_LCD_OFF, 0, 0);
    lv_label_set_text(s_fs_wifi, LV_SYMBOL_WIFI);
    s_fs_title = lcd_label(lcd, s_font_big, COL_LCD_ON, 20, 108);
    lv_obj_set_width(s_fs_title, 736);
    lv_label_set_long_mode(s_fs_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    s_fs_sub = lcd_label(lcd, s_font_title, COL_LCD_DIM, 22, 166);
    lv_obj_set_width(s_fs_sub, 736);
    lv_label_set_long_mode(s_fs_sub, LV_LABEL_LONG_MODE_DOTS);

    lv_obj_t *spec_frame = lcd_create(s_fs, 10, 232, 780, 238);
    lv_obj_set_clickable(spec_frame, false);
    s_fs_spectrum = lv_obj_create(spec_frame);
    lv_obj_remove_style_all(s_fs_spectrum);
    lv_obj_set_clickable(s_fs_spectrum, false);
    lv_obj_set_size(s_fs_spectrum, lv_pct(100), lv_pct(100));
    lv_obj_set_style_pad_all(s_fs_spectrum, 8, 0);
    lv_obj_add_event_cb(s_fs_spectrum, spectrum_draw, LV_EVENT_DRAW_MAIN, NULL);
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
    lv_obj_set_style_text_color(s_fs_wifi, c, 0);
}

static void on_mynd_icon(lv_event_t *e)
{
    ui_settings_open(UI_SECTION_SPEAKER);
}

/* MYND battery over BLE; the USB symbol turns amber when the speaker does not offer USB audio */
static void mynd_update(void)
{
    mynd_status_t m;
    mynd_ble_get_status(&m);
    const int key = m.connected ? (uint8_t)m.battery | (m.sources & MYND_SOURCE_USB) << 8 : -1;
    static int last = -2;
    if (key == last) {
        return;
    }
    last = key;
    const char *sym = m.battery >= 90 ? LV_SYMBOL_BATTERY_FULL
                    : m.battery >= 65 ? LV_SYMBOL_BATTERY_3
                    : m.battery >= 40 ? LV_SYMBOL_BATTERY_2
                    : m.battery >= 15 ? LV_SYMBOL_BATTERY_1
                                      : LV_SYMBOL_BATTERY_EMPTY;
    const lv_color_t c = m.battery >= 0 && m.battery < 15 ? COL_ACCENT : COL_LCD_ON;
    for (int i = 0; i < 2; i++) {
        lv_obj_set_hidden(s_mynd_box[i], !m.connected);
        if (!m.connected) {
            continue;
        }
        lv_obj_set_style_text_color(s_mynd_usb[i], m.sources & MYND_SOURCE_USB ? COL_LCD_ON : COL_ACCENT, 0);
        lv_label_set_text(s_mynd_bat[i], sym);
        lv_obj_set_style_text_color(s_mynd_bat[i], c, 0);
        lv_obj_set_style_text_color(s_mynd_pct[i], c, 0);
        if (m.battery >= 0) {
            lv_label_set_text_fmt(s_mynd_pct[i], "%d%%", m.battery);
        } else {
            lv_label_set_text(s_mynd_pct[i], "--");
        }
    }
}

/* Row of USB symbol, battery symbol and percent; hidden until the speaker is connected */
static lv_obj_t *mynd_box_create(lv_obj_t *parent, int i, const lv_font_t *icons, const lv_font_t *text, int gap)
{
    lv_obj_t *box = s_mynd_box[i] = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(box, gap, 0);
    lv_obj_set_hidden(box, true);
    s_mynd_usb[i] = lcd_label(box, icons, COL_ACCENT, 0, 0);
    lv_label_set_text(s_mynd_usb[i], LV_SYMBOL_USB);
    s_mynd_bat[i] = lcd_label(box, icons, COL_LCD_ON, 0, 0);
    s_mynd_pct[i] = lcd_label(box, text, COL_LCD_ON, 0, 0);
    return box;
}

/* ---------- periodic refresh ---------- */

static volatile int64_t s_last_refresh_us;

int64_t ui_last_refresh_us(void)
{
    return s_last_refresh_us;
}

static void ui_tick(lv_timer_t *t)
{
    const int64_t now = esp_timer_get_time();
    if (s_last_refresh_us && (now < s_last_refresh_us || now - s_last_refresh_us > 5 * 1000 * 1000)) {
        ESP_LOGW("ui", "esp_timer jump between refreshes: %lld -> %lld us", s_last_refresh_us, now);
    }
    s_last_refresh_us = now;
    if (s_track_finished) {
        s_track_finished = false;
        if (s_mode == MODE_SD) {
            play_track(s_track + 1, false);     /* next file of the folder, stop at its end */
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
    fullscreen_tick(st.state);
    label_set(s_state_icon, icons[st.state]);
    label_set(s_fs_icon, icons[st.state]);

    char time[16];
    const uint32_t sec = st.position_ms / 1000;
    if (st.state == PLAYER_STATE_IDLE) {
        strlcpy(time, "--:--", sizeof(time));
    } else if (sec >= 3600) {
        snprintf(time, sizeof(time), "%lu:%02lu", (unsigned long)(sec / 3600), (unsigned long)(sec / 60 % 60));
    } else {
        snprintf(time, sizeof(time), "%02lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
    }
    label_set(s_time, time);
    label_set(s_fs_time, time);

    char info[64] = "";
    if (st.state == PLAYER_STATE_PLAYING || st.state == PLAYER_STATE_PAUSED) {
        snprintf(info, sizeof(info), "%s  %lu kHz  %s", st.codec, (unsigned long)(st.sample_rate / 1000),
                 st.channels > 1 ? "STEREO" : "MONO");
    } else if (st.state == PLAYER_STATE_CONNECTING) {
        strlcpy(info, "BUFFERING...", sizeof(info));
    } else if (s_track_error) {
        strlcpy(info, "ERROR - SOURCE UNAVAILABLE", sizeof(info));
    }
    label_set(s_info, info);
    label_set(s_fs_info, info);

    /* Title and subtitle */
    char title[128] = "", sub[128] = "";
    const bool have_item = s_mode == MODE_RADIO ? s_radio_name[0] != '\0' :
                           s_mode == MODE_FIND ? s_found_st.name[0] != '\0' :
                           s_mode == MODE_PODCAST ? s_episode[0] != '\0' : s_track >= 0;
    if (have_item && st.state != PLAYER_STATE_IDLE) {
        if (s_mode == MODE_PODCAST) {
            strlcpy(title, s_episode, sizeof(title));
            strlcpy(sub, s_podcast, sizeof(sub));
        } else if (s_mode != MODE_SD) {
            const char *name = s_mode == MODE_RADIO ? s_radio_name : s_found_st.name;
            char station[96];
            player_get_meta(station, sizeof(station), title, sizeof(title));
            strlcpy(sub, name, sizeof(sub));
            if (title[0] == '\0' || strcmp(title, station) == 0) {
                strlcpy(title, station[0] ? station : name, sizeof(title));
            }
        } else {
            char path[PATH_MAX_LEN];
            library_dir_entry_path(&s_queue, s_track, path, sizeof(path));
            track_name(path, title, sizeof(title));
            track_folder(path, sub, sizeof(sub));
        }
    } else {
        strlcpy(title, "CROWPANEL PLAYER", sizeof(title));
    }
    label_set(s_title, title);
    label_set(s_subtitle, sub);
    label_set(s_fs_title, title);
    label_set(s_fs_sub, sub);

    spectrum_update(st.state == PLAYER_STATE_PLAYING);
    wifi_icon_update();
    mynd_update();
    keys_tick();
    ui_find_tick();
    ui_podcast_tick();
    ui_settings_tick();
}

/* ---------- build ---------- */

/* Microphone icon for the PODCAST tab (the symbol font has none), drawn as an alpha mask */
#define MIC_W   14
#define MIC_H   20
static const char *const s_mic_rows[MIC_H] = {
    "....######....",
    "...########...",
    "...########...",
    "...########...",
    "...########...",
    "...########...",
    "...########...",
    "...########...",
    "...########...",
    "##.########.##",
    "##.########.##",
    "##..######..##",
    ".##........##.",
    "..##########..",
    "....######....",
    "......##......",
    "......##......",
    "......##......",
    "...########...",
    "...########...",
};
static uint8_t s_mic_alpha[MIC_W * MIC_H];
static lv_image_dsc_t s_mic_img;
static lv_obj_t *s_mic;

static void on_tab_changed(lv_event_t *e)
{
    lv_obj_t *tv = lv_event_get_current_target(e);
    lv_obj_set_style_image_recolor(s_mic, lv_tabview_get_tab_active(tv) == TAB_PODCAST ? COL_ACCENT : COL_TEXT, 0);
}

static void tab_icon_init(lv_obj_t *tv)
{
    for (int y = 0; y < MIC_H; y++) {
        for (int x = 0; x < MIC_W; x++) {
            s_mic_alpha[y * MIC_W + x] = s_mic_rows[y][x] == '#' ? 0xff : 0;
        }
    }
    s_mic_img.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_mic_img.header.cf = LV_COLOR_FORMAT_A8;
    s_mic_img.header.w = MIC_W;
    s_mic_img.header.h = MIC_H;
    s_mic_img.header.stride = MIC_W;
    s_mic_img.data = s_mic_alpha;
    s_mic_img.data_size = sizeof(s_mic_alpha);

    lv_obj_t *btn = lv_obj_get_child(lv_tabview_get_tab_bar(tv), TAB_PODCAST);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn, 6, 0);
    s_mic = lv_image_create(btn);
    lv_image_set_src(s_mic, &s_mic_img);
    lv_obj_move_to_index(s_mic, 0);
    lv_obj_add_event_cb(tv, on_tab_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_set_style_image_recolor(s_mic, lv_tabview_get_tab_active(tv) == TAB_PODCAST ? COL_ACCENT : COL_TEXT, 0);
}

static lv_obj_t *transport_button(lv_obj_t *parent, const char *symbol, int x, int y, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, BTN_W, 62);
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

/* Text button in the panel style */
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t color, int x, int y, int w, int h,
                    lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, COL_PANEL_HI, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn, COL_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(btn, color, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_radius(btn, 3, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, color, 0);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    if (cb) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    }
    return btn;
}

/* Shared row styles: one copy for all list rows instead of local styles per row */
static lv_style_t s_row_style, s_row_checked, s_row_pressed, s_row_folder;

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

    lv_style_init(&s_row_folder);
    lv_style_set_text_color(&s_row_folder, COL_ACCENT);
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

lv_obj_t *ui_list_create(lv_obj_t *parent)
{
    return playlist_create(parent);
}

/* A row is a single clickable label: half the objects of button + label. cb NULL: info row */
lv_obj_t *ui_list_add(lv_obj_t *list, const char *text, lv_event_cb_t cb, intptr_t tag)
{
    lv_obj_t *row = lv_label_create(list);
    lv_obj_add_style(row, &s_row_style, 0);
    lv_obj_add_style(row, &s_row_checked, LV_STATE_CHECKED);
    lv_obj_add_style(row, &s_row_pressed, LV_STATE_PRESSED);
    lv_label_set_long_mode(row, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(row, text);
    if (cb) {
        lv_obj_set_clickable(row, true);
        lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, (void *)tag);
    }
    return row;
}

/* ---------- SD card browser ---------- */

static void on_sd_click(lv_event_t *e);

/* Show folder @p path; scroll to entry @p select (may be NULL). Returns false if unreadable. */
static bool browse_open(const char *path, const char *select)
{
    library_dir_t dir;
    if (library_dir_read(path, &dir) != ESP_OK) {
        return false;
    }
    library_dir_free(&s_browse);
    s_browse = dir;

    lv_obj_clean(s_sd_list);
    if (!browse_at_root()) {
        const char *name = strrchr(s_browse.path, '/') + 1;
        char text[160];
        snprintf(text, sizeof(text), LV_SYMBOL_LEFT "  %s", name);
        lv_obj_add_style(ui_list_add(s_sd_list, text, on_sd_click, ROW_UP), &s_row_folder, 0);
    }
    lv_obj_t *selected = NULL;
    char text[160];
    for (size_t i = 0; i < s_browse.count; i++) {
        lv_obj_t *row;
        if (i < s_browse.dir_count) {
            snprintf(text, sizeof(text), LV_SYMBOL_DIRECTORY "  %s", s_browse.names[i]);
            row = ui_list_add(s_sd_list, text, on_sd_click, (intptr_t)i);
            lv_obj_add_style(row, &s_row_folder, 0);
        } else {
            track_name(s_browse.names[i], text, sizeof(text));
            row = ui_list_add(s_sd_list, text, on_sd_click, (intptr_t)i);
        }
        if (select && strcmp(s_browse.names[i], select) == 0) {
            selected = row;
        }
    }
    if (s_browse.count == 0) {
        ui_list_add(s_sd_list, "(no music here)", NULL, 0);
    }
    lv_obj_update_layout(s_sd_list);
    lv_obj_scroll_to_y(s_sd_list, 0, LV_ANIM_OFF);
    if (selected) {
        lv_obj_scroll_to_view(selected, LV_ANIM_OFF);
    }
    update_highlight();
    if (s_hooks.save_sd_folder) {
        s_hooks.save_sd_folder(s_browse.path);
    }
    return true;
}

/* Folder change, run after the click event: it deletes the row that was clicked */
typedef struct {
    char path[PATH_MAX_LEN];
    char select[PATH_MAX_LEN];
} browse_request_t;

static void browse_async(void *arg)
{
    browse_request_t *req = arg;
    browse_open(req->path, req->select[0] ? req->select : NULL);
    free(req);
}

static void on_sd_click(lv_event_t *e)
{
    const int tag = (int)(intptr_t)lv_event_get_user_data(e);
    if (tag == ROW_UP || (tag >= 0 && (size_t)tag < s_browse.dir_count)) {
        browse_request_t *req = calloc(1, sizeof(*req));
        if (!req) {
            return;
        }
        if (tag == ROW_UP) {
            /* Back to the parent folder, with the folder we came from in view */
            strlcpy(req->path, s_browse.path, sizeof(req->path));
            char *slash = strrchr(req->path, '/');
            strlcpy(req->select, slash + 1, sizeof(req->select));
            *slash = '\0';
        } else {
            library_dir_entry_path(&s_browse, tag, req->path, sizeof(req->path));
        }
        if (lv_async_call(browse_async, req) != LV_RESULT_OK) {
            free(req);
        }
        return;
    }
    if (tag < 0 || tag >= (int)s_browse.count) {
        return;
    }
    /* A file: its folder becomes the queue (read again, so both lists own their copy) */
    if (!s_queue.path || strcmp(s_queue.path, s_browse.path) != 0) {
        library_dir_t queue;
        if (library_dir_read(s_browse.path, &queue) != ESP_OK) {
            return;
        }
        library_dir_free(&s_queue);
        s_queue = queue;
    }
    /* Same sort order, but look the name up in case the folder changed in between */
    for (size_t i = s_queue.dir_count; i < s_queue.count; i++) {
        if (strcmp(s_queue.names[i], s_browse.names[tag]) == 0) {
            play_track((int)i, false);
            return;
        }
    }
}

static void browse_init(void)
{
    if (!s_sd_root) {
        ui_list_add(s_sd_list, "NO SD CARD", NULL, 0);
        return;
    }
    const char *start = s_hooks.sd_folder;
    const size_t root_len = strlen(s_sd_root);
    const bool valid = start && strncmp(start, s_sd_root, root_len) == 0 &&
                       (start[root_len] == '\0' || start[root_len] == '/');
    if (!valid || !browse_open(start, NULL)) {
        if (!browse_open(s_sd_root, NULL)) {
            ui_list_add(s_sd_list, "SD CARD UNREADABLE", NULL, 0);
        }
    }
}

void ui_init(lv_display_t *disp, const ui_station_t *stations, size_t station_count,
             const char *sd_root, const ui_hooks_t *hooks)
{
    s_sd_root = sd_root;
    if (hooks) {
        s_hooks = *hooks;
    }
    s_fs_delay = s_hooks.fullscreen_delay;
    if (station_count == 0 && sd_root) {
        s_mode = MODE_SD;
    }

    s_keys = xQueueCreate(8, sizeof(key_msg_t));
    fonts_init();
    list_styles_init();
    lv_display_set_theme(disp, lv_theme_default_init(disp, COL_ACCENT, COL_LCD_ON, true, &lv_font_montserrat_20));

    lv_obj_t *scr = s_main_screen = lv_display_get_screen_active(disp);
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_set_scrollable(scr, false);

    /* Layout: left column = display, spectrum, controls; right column = playlists */

    /* --- display + spectrum --- */
    lv_obj_t *main_win = panel_create(scr, 6, 6, COL_W, 326);

    lv_obj_t *lcd = lcd_create(main_win, 7, 7, COL_W - 16, 150);
    s_state_icon = lcd_label(lcd, &lv_font_montserrat_28, COL_LCD_ON, 12, 14);
    s_time = lcd_label(lcd, &lv_font_montserrat_48, COL_LCD_ON, 52, 0);
    s_wifi_icon = lcd_label(lcd, &lv_font_montserrat_28, COL_LCD_OFF, COL_W - 62, 14);
    lv_label_set_text(s_wifi_icon, LV_SYMBOL_WIFI);
    lv_obj_set_clickable(s_wifi_icon, true);    /* shortcut to the Wi-Fi settings */
    lv_obj_set_ext_click_area(s_wifi_icon, 16);
    lv_obj_add_event_cb(s_wifi_icon, on_wifi_icon, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mynd = mynd_box_create(lcd, 0, &lv_font_montserrat_20, s_font_small, 8);
    lv_obj_align(mynd, LV_ALIGN_TOP_RIGHT, -54, 16);
    lv_obj_set_clickable(mynd, true);
    lv_obj_set_ext_click_area(mynd, 12);
    lv_obj_add_event_cb(mynd, on_mynd_icon, LV_EVENT_CLICKED, NULL);
    s_info = lcd_label(lcd, s_font_small, COL_LCD_DIM, 14, 58);
    s_title = lcd_label(lcd, s_font_title, COL_LCD_ON, 12, 82);
    lv_obj_set_width(s_title, COL_W - 44);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    s_subtitle = lcd_label(lcd, s_font_small, COL_LCD_DIM, 14, 116);
    lv_obj_set_width(s_subtitle, COL_W - 44);
    lv_label_set_long_mode(s_subtitle, LV_LABEL_LONG_MODE_DOTS);

    lv_obj_t *spec_frame = lcd_create(main_win, 7, 164, COL_W - 16, 154);
    s_spectrum = lv_obj_create(spec_frame);
    lv_obj_remove_style_all(s_spectrum);
    lv_obj_set_size(s_spectrum, lv_pct(100), lv_pct(100));
    lv_obj_set_style_pad_all(s_spectrum, 6, 0);
    lv_obj_add_event_cb(s_spectrum, spectrum_draw, LV_EVENT_DRAW_MAIN, NULL);

    /* --- transport + volume --- */
    lv_obj_t *ctrl = panel_create(scr, 6, 338, COL_W, 136);
    transport_button(ctrl, LV_SYMBOL_PREV, 8, 8, on_prev);
    transport_button(ctrl, LV_SYMBOL_PLAY, 8 + BTN_STEP, 8, on_play);
    transport_button(ctrl, LV_SYMBOL_PAUSE, 8 + 2 * BTN_STEP, 8, on_pause);
    transport_button(ctrl, LV_SYMBOL_STOP, 8 + 3 * BTN_STEP, 8, on_stop);
    transport_button(ctrl, LV_SYMBOL_NEXT, 8 + 4 * BTN_STEP, 8, on_next);
    transport_button(ctrl, LV_SYMBOL_SETTINGS, 8 + 5 * BTN_STEP, 8, on_settings);

    lv_obj_t *vol_icon = lv_label_create(ctrl);
    lv_obj_set_style_text_font(vol_icon, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(vol_icon, COL_TEXT, 0);
    lv_label_set_text(vol_icon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_pos(vol_icon, 12, 88);

    lv_obj_t *vol = s_vol_slider = lv_slider_create(ctrl);
    lv_obj_set_pos(vol, 62, 98);
    lv_obj_set_size(vol, 240, 14);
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
    lv_obj_set_pos(s_vol_label, 318, 93);
    lv_label_set_text_fmt(s_vol_label, "%d%%", player_get_volume());


    /* --- playlists: full height on the right --- */
    lv_obj_t *tv = lv_tabview_create(scr);
    lv_obj_set_pos(tv, 12 + COL_W, 6);
    lv_obj_set_size(tv, UI_SCREEN_W - 18 - COL_W, 468);
    lv_tabview_set_tab_bar_size(tv, 44);
    lv_obj_set_style_bg_color(tv, COL_PANEL, 0);
    lv_obj_set_style_border_color(tv, COL_EDGE, 0);
    lv_obj_set_style_border_width(tv, 2, 0);
    lv_obj_set_style_radius(tv, 4, 0);

    lv_obj_t *bar = lv_tabview_get_tab_bar(tv);
    lv_obj_set_style_bg_color(bar, COL_PANEL, 0);
    lv_obj_set_style_text_font(bar, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(bar, COL_TEXT, 0);

    lv_obj_t *radio_tab = lv_tabview_add_tab(tv, LV_SYMBOL_AUDIO " RADIO");
    lv_obj_t *podcast_tab = lv_tabview_add_tab(tv, "PODCAST");
    s_sd_list = playlist_create(lv_tabview_add_tab(tv, LV_SYMBOL_SD_CARD " SD"));
    lv_obj_set_scrollable(lv_tabview_get_content(tv), false);    /* tabs only via the bar */
    for (uint32_t i = 0; i < lv_obj_get_child_count(bar); i++) {
        lv_obj_t *tab_btn = lv_obj_get_child(bar, i);
        lv_obj_set_style_bg_opa(tab_btn, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(tab_btn, COL_TEXT, 0);
        lv_obj_set_style_text_color(tab_btn, COL_ACCENT, LV_STATE_CHECKED);
        lv_obj_set_style_border_color(tab_btn, COL_ACCENT, LV_STATE_CHECKED);
    }

    const ui_fonts_t fonts = { .small = s_font_small, .list = s_font_list, .title = s_font_title };
    ui_radio_create(radio_tab, &fonts, stations, station_count, &s_hooks);
    ui_podcast_create(podcast_tab, &fonts, sd_root);
    browse_init();
    lv_tabview_set_active(tv, s_mode == MODE_SD ? TAB_SD : TAB_RADIO, LV_ANIM_OFF);
    tab_icon_init(tv);

    ui_settings_create(&fonts, hooks, sd_root);
    fullscreen_create();

    lv_timer_create(ui_tick, UI_PERIOD_MS, NULL);
    ui_tick(NULL);
}
