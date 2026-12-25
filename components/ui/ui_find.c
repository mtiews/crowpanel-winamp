/*
 * FIND tab: search the radio-browser.info station directory (top stations of a country, by genre
 * or by name), play results directly and add them to the station list. The network work happens
 * in the radio_dir component's task; this file only polls its result.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "net.h"
#include "ui_priv.h"

#define COUNTRY         "DE"        /* "TOP" shows the most played stations of this country */
#define ROW_H           44
#define BTN_H           44

typedef struct {
    const char *label;
    const char *tag;                /* radio-browser tag */
} genre_t;

/* Well-filled tags (Dec 2026); "1980s" has far more stations than "80s" */
static const genre_t s_genres[] = {
    { "POP", "pop" },           { "ROCK", "rock" },         { "DANCE", "dance" },
    { "ELECTRONIC", "electronic" }, { "HOUSE", "house" },   { "TECHNO", "techno" },
    { "TRANCE", "trance" },     { "HIP HOP", "hip hop" },   { "80S", "1980s" },
    { "90S", "1990s" },         { "OLDIES", "oldies" },     { "DISCO", "disco" },
    { "SOUL", "soul" },         { "FUNK", "funk" },         { "JAZZ", "jazz" },
    { "BLUES", "blues" },       { "CLASSICAL", "classical" }, { "CHILLOUT", "chillout" },
    { "LOUNGE", "lounge" },     { "AMBIENT", "ambient" },   { "METAL", "metal" },
    { "SCHLAGER", "schlager" }, { "COUNTRY", "country" },   { "REGGAE", "reggae" },
    { "NEWS", "news" },         { "KIDS", "kids" },
};

static ui_fonts_t s_fonts;
static lv_obj_t *s_list, *s_status, *s_add_btn, *s_dialog, *s_search_ta;

static radio_dir_station_t *s_results;  /* copy of the last result */
static size_t s_count;
static uint32_t s_seq_seen;
static radio_dir_state_t s_state_shown = RADIO_DIR_IDLE;
static char s_query_label[48];

static radio_dir_station_t s_current;   /* playing found station, name empty if none */

/* ---------- searching ---------- */

static void set_status(const char *text)
{
    lv_label_set_text(s_status, text);
}

static void search(radio_dir_query_t type, const char *value, const char *label)
{
    net_status_t ns;
    net_get_status(&ns);
    if (ns.state != NET_STATE_CONNECTED) {
        set_status("NO WI-FI");
        return;
    }
    strlcpy(s_query_label, label, sizeof(s_query_label));
    if (radio_dir_search(type, value) == ESP_OK) {
        set_status("SEARCHING...");
        s_state_shown = RADIO_DIR_BUSY;
    }
}

static void on_row_click(lv_event_t *e)
{
    ui_play_found((int)(intptr_t)lv_event_get_user_data(e));
}

static void show_results(void)
{
    const radio_dir_station_t *list;
    size_t count;
    radio_dir_get_result(&list, &count, &s_seq_seen);
    s_count = count;
    memcpy(s_results, list, count * sizeof(*list));
    ui_found_list_changed();

    lv_obj_clean(s_list);
    for (size_t i = 0; i < s_count; i++) {
        ui_list_add(s_list, s_results[i].name, on_row_click, (intptr_t)i);
    }
    if (s_count == 0) {
        ui_list_add(s_list, "(nothing found)", NULL, 0);
    }
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_status, "%s: %u", s_query_label, (unsigned)s_count);
}

/* ---------- dialogs (full screen on the top layer) ---------- */

static void dialog_close(void)
{
    if (s_dialog) {
        lv_obj_delete(s_dialog);
        s_dialog = NULL;
        s_search_ta = NULL;
    }
}

static void dialog_close_async(void *arg)
{
    dialog_close();
}

static void on_dialog_cancel(lv_event_t *e)
{
    lv_async_call(dialog_close_async, NULL);    /* the dialog holds the clicked object */
}

static lv_obj_t *dialog_create(const char *title)
{
    dialog_close();
    s_dialog = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_dialog, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_dialog, COL_BG, 0);
    lv_obj_set_style_bg_opa(s_dialog, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_dialog, 0, 0);
    lv_obj_set_style_radius(s_dialog, 0, 0);
    lv_obj_set_style_pad_all(s_dialog, 0, 0);
    lv_obj_set_scrollable(s_dialog, false);

    lv_obj_t *lbl = lv_label_create(s_dialog);
    lv_obj_set_style_text_font(lbl, s_fonts.list, 0);
    lv_obj_set_style_text_color(lbl, COL_LCD_ON, 0);
    lv_label_set_text(lbl, title);
    lv_obj_set_pos(lbl, 12, 14);
    ui_button(s_dialog, LV_SYMBOL_CLOSE " CANCEL", COL_TEXT, UI_SCREEN_W - 162, 6, 150, BTN_H, on_dialog_cancel);
    return s_dialog;
}

typedef struct {
    radio_dir_query_t type;
    char value[64];
    char label[48];
} search_req_t;

/* Run after the click event: the search closes the dialog that holds the clicked button */
static void search_async(void *arg)
{
    search_req_t *req = arg;
    dialog_close();
    search(req->type, req->value, req->label);
    free(req);
}

static void search_later(radio_dir_query_t type, const char *value, const char *label)
{
    search_req_t *req = calloc(1, sizeof(*req));
    if (!req) {
        return;
    }
    req->type = type;
    strlcpy(req->value, value, sizeof(req->value));
    strlcpy(req->label, label, sizeof(req->label));
    if (lv_async_call(search_async, req) != LV_RESULT_OK) {
        free(req);
    }
}

static void on_genre(lv_event_t *e)
{
    const genre_t *g = &s_genres[(intptr_t)lv_event_get_user_data(e)];
    search_later(RADIO_DIR_QUERY_TAG, g->tag, g->label);
}

static void on_genre_dialog(lv_event_t *e)
{
    lv_obj_t *d = dialog_create(LV_SYMBOL_AUDIO "  GENRE");
    const int cols = 4, w = 188, h = 52, gap = 6;
    for (size_t i = 0; i < sizeof(s_genres) / sizeof(s_genres[0]); i++) {
        const int x = 12 + (int)(i % cols) * (w + gap);
        const int y = 62 + (int)(i / cols) * (h + gap);
        lv_obj_t *btn = ui_button(d, s_genres[i].label, COL_LCD_ON, x, y, w, h, NULL);
        lv_obj_add_event_cb(btn, on_genre, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

/* Text input dialog with keyboard, shared with the podcast search */
static ui_text_cb_t s_input_cb;

static void input_async(void *arg)
{
    char *text = arg;
    dialog_close();
    if (s_input_cb) {
        s_input_cb(text);
    }
    free(text);
}

static void on_input_go(lv_event_t *e)
{
    if (!s_search_ta) {
        return;
    }
    const char *text = lv_textarea_get_text(s_search_ta);
    char *copy = text[0] ? strdup(text) : NULL;
    if (copy && lv_async_call(input_async, copy) != LV_RESULT_OK) {   /* closes the dialog */
        free(copy);
    }
}

void ui_text_input(const char *title, const char *placeholder, ui_text_cb_t cb)
{
    lv_obj_t *d = dialog_create(title);
    s_input_cb = cb;
    s_search_ta = lv_textarea_create(d);
    lv_obj_set_pos(s_search_ta, 12, 62);
    lv_obj_set_size(s_search_ta, 610, 52);
    lv_textarea_set_one_line(s_search_ta, true);
    lv_textarea_set_max_length(s_search_ta, 40);
    lv_textarea_set_placeholder_text(s_search_ta, placeholder);
    lv_obj_set_style_text_font(s_search_ta, &lv_font_montserrat_20, 0);
    lv_obj_set_style_bg_color(s_search_ta, COL_LCD, 0);
    lv_obj_set_style_text_color(s_search_ta, COL_LCD_ON, 0);
    lv_obj_set_style_border_color(s_search_ta, COL_EDGE, 0);
    lv_obj_add_state(s_search_ta, LV_STATE_FOCUSED);     /* show the cursor */
    ui_button(d, LV_SYMBOL_OK " SEARCH", COL_LCD_ON, 636, 62, 150, 52, on_input_go);

    lv_obj_t *kb = lv_keyboard_create(d);
    lv_obj_set_size(kb, lv_pct(100), 300);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, s_search_ta);
    lv_obj_add_event_cb(kb, on_input_go, LV_EVENT_READY, NULL);        /* keyboard OK key */
    lv_obj_add_event_cb(kb, on_dialog_cancel, LV_EVENT_CANCEL, NULL);  /* keyboard close key */
}

static void on_station_search(const char *text)
{
    char label[48];
    snprintf(label, sizeof(label), "\"%.30s\"", text);
    search(RADIO_DIR_QUERY_NAME, text, label);
}

static void on_search_dialog(lv_event_t *e)
{
    ui_text_input(LV_SYMBOL_KEYBOARD "  SEARCH STATION", "Station name", on_station_search);
}

static void on_top(lv_event_t *e)
{
    search(RADIO_DIR_QUERY_COUNTRY, COUNTRY, "TOP " COUNTRY);
}

static void on_add(lv_event_t *e)
{
    if (s_current.name[0] == '\0' || ui_has_station(s_current.url)) {
        return;
    }
    const bool saved = ui_add_station(s_current.name, s_current.url);
    set_status(saved ? "ADDED TO RADIO" : "ADDED, NOT SAVED (NO SD)");
    lv_obj_set_hidden(s_add_btn, true);
}

/* ---------- public ---------- */

void ui_find_create(lv_obj_t *tab, const ui_fonts_t *fonts)
{
    s_fonts = *fonts;
    s_results = heap_caps_calloc(RADIO_DIR_MAX_RESULTS, sizeof(*s_results), MALLOC_CAP_SPIRAM);
    if (radio_dir_init() != ESP_OK || !s_results) {
        lv_obj_t *lbl = lv_label_create(tab);
        lv_label_set_text(lbl, "not available");
        return;
    }

    lv_obj_set_style_pad_all(tab, 0, 0);
    lv_obj_set_scrollable(tab, false);
    lv_obj_update_layout(tab);
    const int w = lv_obj_get_content_width(tab);
    const int h = lv_obj_get_content_height(tab);
    const int bw = (w - 4 * 4) / 3;

    ui_button(tab, "TOP " COUNTRY, COL_LCD_ON, 4, 4, bw, BTN_H, on_top);
    ui_button(tab, "GENRE", COL_LCD_ON, 8 + bw, 4, bw, BTN_H, on_genre_dialog);
    ui_button(tab, "SEARCH", COL_LCD_ON, 12 + 2 * bw, 4, bw, BTN_H, on_search_dialog);

    s_status = lv_label_create(tab);
    lv_obj_set_style_text_font(s_status, s_fonts.small, 0);
    lv_obj_set_style_text_color(s_status, COL_LCD_DIM, 0);
    lv_obj_set_pos(s_status, 8, 4 + BTN_H + 10);
    lv_obj_set_width(s_status, w - 120);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_status, "radio-browser.info");

    s_add_btn = ui_button(tab, LV_SYMBOL_PLUS " ADD", COL_ACCENT, w - 104, 4 + BTN_H + 6, 100, 38, on_add);
    lv_obj_set_hidden(s_add_btn, true);

    lv_obj_t *box = lv_obj_create(tab);
    lv_obj_remove_style_all(box);
    const int list_y = 4 + BTN_H + 6 + 38 + 6;
    lv_obj_set_pos(box, 0, list_y);
    lv_obj_set_size(box, w, h - list_y);
    s_list = ui_list_create(box);
    ui_list_add(s_list, "Pick TOP, a genre or search", NULL, 0);
}

void ui_find_tick(void)
{
    if (!s_results) {
        return;
    }
    uint32_t seq;
    const radio_dir_state_t state = radio_dir_get_result(NULL, NULL, &seq);
    if (state == RADIO_DIR_DONE && seq != s_seq_seen) {
        show_results();
        s_state_shown = state;
    } else if (state == RADIO_DIR_ERROR && s_state_shown != RADIO_DIR_ERROR) {
        set_status("DIRECTORY NOT REACHABLE");
        s_state_shown = state;
    }
}

size_t ui_find_count(void)
{
    return s_count;
}

const radio_dir_station_t *ui_find_get(size_t index)
{
    return index < s_count ? &s_results[index] : NULL;
}

void ui_find_playing(int index, const radio_dir_station_t *current)
{
    if (!s_list) {
        return;
    }
    ui_list_highlight(s_list, index);
    if (current) {
        s_current = *current;
    } else {
        s_current.name[0] = '\0';
    }
    lv_obj_set_hidden(s_add_btn, s_current.name[0] == '\0' || ui_has_station(s_current.url));
}
