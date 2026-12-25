/*
 * RADIO tab: the station list with a small toolbar.
 *  - FIND: replaces the list with the station search (ui_find.c), BACK returns
 *  - EDIT: rows get up/down/delete buttons; DONE saves the list (radio.m3u via the app hook)
 */
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "ui_priv.h"

static const char *TAG = "ui_radio";

#define BAR_H           44
#define ROW_BTN_W       44
#define ROW_BTN_H       36
#define ROW_BTN_GAP     4
#define ROW_BTNS_W      (3 * (ROW_BTN_W + ROW_BTN_GAP) + 6)    /* right padding of an edit row */

typedef enum { VIEW_LIST, VIEW_FIND, VIEW_EDIT } view_t;
typedef enum { OP_UP, OP_DOWN, OP_DELETE } edit_op_t;

static ui_hooks_t s_hooks;
static ui_station_t *s_stations;
static size_t s_count, s_cap;

static view_t s_view = VIEW_LIST;
static int s_playing = -1;          /* highlighted row */
static int s_delete_pending = -1;   /* row waiting for the second tap on delete */
static bool s_changed;              /* edited since EDIT was opened */

static lv_obj_t *s_list, *s_find_box, *s_btn_find, *s_btn_edit, *s_btn_back;

/* ---------- data ---------- */

static bool station_append(const char *name, const char *url)
{
    if (s_count == s_cap) {
        const size_t cap = s_cap ? s_cap * 2 : 16;
        ui_station_t *p = realloc(s_stations, cap * sizeof(*p));
        if (!p) {
            return false;
        }
        s_stations = p;
        s_cap = cap;
    }
    char *n = strdup(name), *u = strdup(url);
    if (!n || !u) {
        free(n);
        free(u);
        return false;
    }
    s_stations[s_count++] = (ui_station_t){ .name = n, .url = u };
    return true;
}

static void station_swap(size_t a, size_t b)
{
    const ui_station_t t = s_stations[a];
    s_stations[a] = s_stations[b];
    s_stations[b] = t;
    int p = ui_playing_station();
    if (p == (int)a) {
        p = (int)b;
    } else if (p == (int)b) {
        p = (int)a;
    }
    ui_set_playing_station(p);
}

static void station_delete(size_t i)
{
    free((void *)s_stations[i].name);
    free((void *)s_stations[i].url);
    memmove(&s_stations[i], &s_stations[i + 1], (s_count - i - 1) * sizeof(*s_stations));
    s_count--;
    int p = ui_playing_station();
    if (p == (int)i) {
        p = -1;     /* keeps playing, but is no longer in the list */
    } else if (p > (int)i) {
        p--;
    }
    ui_set_playing_station(p);
}

/* ---------- list views ---------- */

static void on_station_click(lv_event_t *e)
{
    ui_play_station((int)(intptr_t)lv_event_get_user_data(e));
}

static void on_edit_button(lv_event_t *e);

static void list_rebuild(void)
{
    const int32_t scroll = lv_obj_get_scroll_y(s_list);
    lv_obj_clean(s_list);
    for (size_t i = 0; i < s_count; i++) {
        if (s_view != VIEW_EDIT) {
            ui_list_add(s_list, s_stations[i].name, on_station_click, (intptr_t)i);
            continue;
        }
        /* Edit row: the label row with three buttons on its right side */
        lv_obj_t *row = ui_list_add(s_list, s_stations[i].name, NULL, 0);
        lv_obj_set_style_pad_right(row, ROW_BTNS_W, 0);
        lv_obj_set_style_min_height(row, ROW_BTN_H + 8, 0);
        const bool pending = (int)i == s_delete_pending;
        if (pending) {
            lv_obj_set_style_bg_color(row, lv_color_hex(0x4a0c0c), 0);
        }
        static const char *symbols[] = { LV_SYMBOL_UP, LV_SYMBOL_DOWN, LV_SYMBOL_TRASH };
        for (int op = OP_UP; op <= OP_DELETE; op++) {
            const char *text = (op == OP_DELETE && pending) ? LV_SYMBOL_OK : symbols[op];
            const lv_color_t color = op == OP_DELETE ? COL_ACCENT : COL_TEXT;
            lv_obj_t *btn = ui_button(row, text, color, 0, 0, ROW_BTN_W, ROW_BTN_H, NULL);
            /* Aligned to the content area, so shift right into the padding reserved above */
            lv_obj_align(btn, LV_ALIGN_RIGHT_MID, ROW_BTNS_W - ROW_BTN_GAP - (OP_DELETE - op) * (ROW_BTN_W + ROW_BTN_GAP), 0);
            lv_obj_add_event_cb(btn, on_edit_button, LV_EVENT_CLICKED, (void *)(intptr_t)(i * 4 + op));
        }
    }
    if (s_count == 0) {
        ui_list_add(s_list, "(no stations - use FIND)", NULL, 0);
    }
    lv_obj_update_layout(s_list);
    lv_obj_scroll_to_y(s_list, scroll, LV_ANIM_OFF);
    if (s_view == VIEW_LIST) {
        ui_list_highlight(s_list, s_playing);
    }
}

/* Rebuilding deletes the clicked button: do it after the event */
static void rebuild_async(void *arg)
{
    list_rebuild();
}

static void on_edit_button(lv_event_t *e)
{
    const int v = (int)(intptr_t)lv_event_get_user_data(e);
    const size_t i = (size_t)(v / 4);
    const edit_op_t op = (edit_op_t)(v % 4);
    if (i >= s_count) {
        return;
    }
    if (op == OP_DELETE) {
        if (s_delete_pending == (int)i) {
            station_delete(i);
            s_delete_pending = -1;
            s_changed = true;
        } else {
            s_delete_pending = (int)i;     /* second tap confirms */
        }
    } else {
        s_delete_pending = -1;
        if (op == OP_UP && i > 0) {
            station_swap(i, i - 1);
            s_changed = true;
        } else if (op == OP_DOWN && i + 1 < s_count) {
            station_swap(i, i + 1);
            s_changed = true;
        }
    }
    lv_async_call(rebuild_async, NULL);
}

/* ---------- toolbar ---------- */

static void view_set(view_t view)
{
    s_view = view;
    lv_obj_set_hidden(s_btn_find, view != VIEW_LIST);
    lv_obj_set_hidden(s_btn_edit, view != VIEW_LIST);
    lv_obj_set_hidden(s_btn_back, view == VIEW_LIST);
    lv_label_set_text(lv_obj_get_child(s_btn_back, 0),
                      view == VIEW_EDIT ? LV_SYMBOL_OK " DONE" : LV_SYMBOL_LEFT " BACK");
    lv_obj_set_hidden(lv_obj_get_parent(s_list), view == VIEW_FIND);
    lv_obj_set_hidden(s_find_box, view != VIEW_FIND);
}

static void view_async(void *arg)
{
    const view_t view = (view_t)(intptr_t)arg;
    if (s_view == VIEW_EDIT && view == VIEW_LIST && s_changed) {
        const bool saved = s_hooks.save_stations && s_hooks.save_stations(s_stations, s_count);
        ESP_LOGI(TAG, "station list edited, %s", saved ? "saved" : "not saved (no SD card)");
    }
    if (view == VIEW_EDIT) {
        s_changed = false;
        s_delete_pending = -1;
    }
    const bool rebuild = view == VIEW_EDIT || s_view == VIEW_EDIT;
    view_set(view);
    if (rebuild) {
        list_rebuild();
    }
}

static void on_toolbar(lv_event_t *e)
{
    lv_async_call(view_async, lv_event_get_user_data(e));
}

/* ---------- public ---------- */

void ui_radio_create(lv_obj_t *tab, const ui_fonts_t *fonts, const ui_station_t *stations, size_t count,
                     const ui_hooks_t *hooks)
{
    if (hooks) {
        s_hooks = *hooks;
    }
    for (size_t i = 0; i < count; i++) {
        station_append(stations[i].name, stations[i].url);
    }

    lv_obj_set_style_pad_all(tab, 0, 0);
    lv_obj_set_scrollable(tab, false);
    lv_obj_update_layout(tab);
    const int w = lv_obj_get_content_width(tab);
    const int h = lv_obj_get_content_height(tab);
    const int half = (w - 12) / 2;

    s_btn_find = ui_button(tab, LV_SYMBOL_PLUS " FIND", COL_LCD_ON, 4, 4, half, BAR_H, NULL);
    lv_obj_add_event_cb(s_btn_find, on_toolbar, LV_EVENT_CLICKED, (void *)(intptr_t)VIEW_FIND);
    s_btn_edit = ui_button(tab, LV_SYMBOL_EDIT " EDIT", COL_TEXT, 8 + half, 4, half, BAR_H, NULL);
    lv_obj_add_event_cb(s_btn_edit, on_toolbar, LV_EVENT_CLICKED, (void *)(intptr_t)VIEW_EDIT);
    s_btn_back = ui_button(tab, "", COL_ACCENT, 4, 4, w - 8, BAR_H, NULL);
    lv_obj_add_event_cb(s_btn_back, on_toolbar, LV_EVENT_CLICKED, (void *)(intptr_t)VIEW_LIST);

    const int body_y = 4 + BAR_H + 4;
    lv_obj_t *list_box = lv_obj_create(tab);
    lv_obj_remove_style_all(list_box);
    lv_obj_set_pos(list_box, 0, body_y);
    lv_obj_set_size(list_box, w, h - body_y);
    s_list = ui_list_create(list_box);

    s_find_box = lv_obj_create(tab);
    lv_obj_remove_style_all(s_find_box);
    lv_obj_set_pos(s_find_box, 0, body_y);
    lv_obj_set_size(s_find_box, w, h - body_y);
    ui_find_create(s_find_box, fonts);

    view_set(VIEW_LIST);
    list_rebuild();
}

size_t ui_radio_count(void)
{
    return s_count;
}

const ui_station_t *ui_radio_get(size_t index)
{
    return index < s_count ? &s_stations[index] : NULL;
}

void ui_radio_playing(int index)
{
    s_playing = index;
    if (s_list && s_view == VIEW_LIST) {
        ui_list_highlight(s_list, index);
    }
}

bool ui_has_station(const char *url)
{
    for (size_t i = 0; i < s_count; i++) {
        if (strcmp(s_stations[i].url, url) == 0) {
            return true;
        }
    }
    return false;
}

bool ui_add_station(const char *name, const char *url)
{
    if (ui_has_station(url) || !station_append(name, url)) {
        return false;
    }
    if (s_view != VIEW_EDIT) {
        ui_list_add(s_list, name, on_station_click, (intptr_t)(s_count - 1));
        if (s_count == 1) {
            list_rebuild();     /* drop the "no stations" row */
        }
    }
    return s_hooks.add_station && s_hooks.add_station(name, url);
}
