/*
 * PODCAST tab:
 *  - subscriptions list with FIND and EDIT (like the RADIO tab)
 *  - FIND: top podcasts of the country or a name search (Apple's podcast directory)
 *  - tapping a podcast shows its newest episodes; ADD subscribes, tapping an episode plays it
 * The network work happens in the podcast component's task; this file polls its results.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "net.h"
#include "podcast.h"
#include "ui_priv.h"

static const char *TAG = "ui_podcast";

#define COUNTRY         "de"        /* charts of this country */
#define OPML_FILE       "podcasts.opml"
#define BAR_H           44
#define ROW_BTN_W       44
#define ROW_BTN_H       36
#define ROW_BTN_GAP     4
#define ROW_BTNS_W      (3 * (ROW_BTN_W + ROW_BTN_GAP) + 6)
#define VIEW_BACK       (-1)        /* toolbar target: the view before */

typedef enum { VIEW_SUBS, VIEW_EDIT, VIEW_FIND, VIEW_EPISODES } view_t;
typedef enum { OP_UP, OP_DOWN, OP_DELETE } edit_op_t;

static ui_fonts_t s_fonts;
static view_t s_view = VIEW_SUBS;
static view_t s_ep_back = VIEW_SUBS;    /* where BACK leads from the episodes */
static int s_w;

static lv_obj_t *s_btn_find, *s_btn_edit, *s_btn_back, *s_btn_add;
static lv_obj_t *s_subs_box, *s_subs_list;
static lv_obj_t *s_find_box, *s_find_status, *s_find_list;
static lv_obj_t *s_ep_box, *s_ep_status, *s_ep_list;

/* Directory results (copy) */
static podcast_info_t *s_results;
static size_t s_result_count;
static uint32_t s_results_seq;
static podcast_state_t s_results_shown = PODCAST_IDLE;
static char s_query_label[48];

/* The podcast in the episodes view and its episodes (copy) */
static podcast_info_t s_open;
static podcast_feed_t s_shown;
static uint32_t s_feed_seq;
static bool s_feed_waiting;

/* The playing podcast: its episodes stay for prev/next while other podcasts are browsed */
static podcast_feed_t s_play;
static char s_play_name[96];
static int s_play_index = -1;
static bool s_active;               /* the player plays a podcast */

static int s_delete_pending = -1;
static bool s_changed;

static bool wifi_ok(void)
{
    net_status_t ns;
    net_get_status(&ns);
    return ns.state == NET_STATE_CONNECTED;
}

/* ---------- episodes ---------- */

static bool shown_is_playing(void)
{
    return s_active && s_shown.feed[0] && strcmp(s_shown.feed, s_play.feed) == 0;
}

static void play_index(int index)
{
    if (s_play.count == 0 || index < 0 || (size_t)index >= s_play.count) {
        return;     /* no wrap: the list ends at the newest / oldest loaded episode */
    }
    s_play_index = index;
    const podcast_episode_t *ep = &s_play.items[index];
    ui_play_podcast(ep->url, ep->title, s_play_name);
}

static void on_episode_click(lv_event_t *e)
{
    const int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (index < 0 || (size_t)index >= s_shown.count) {
        return;
    }
    /* Keep a copy: prev/next stay in this podcast while others are opened */
    strlcpy(s_play.feed, s_shown.feed, sizeof(s_play.feed));
    strlcpy(s_play.title, s_shown.title, sizeof(s_play.title));
    memcpy(s_play.items, s_shown.items, s_shown.count * sizeof(*s_shown.items));
    s_play.count = s_shown.count;
    strlcpy(s_play_name, s_shown.title[0] ? s_shown.title : s_open.title, sizeof(s_play_name));
    play_index(index);
}

static void episodes_rebuild(void)
{
    lv_obj_clean(s_ep_list);
    char row[160];
    for (size_t i = 0; i < s_shown.count; i++) {
        const podcast_episode_t *ep = &s_shown.items[i];
        snprintf(row, sizeof(row), "%s%s%s", ep->date, ep->date[0] ? "  " : "", ep->title);
        ui_list_add(s_ep_list, row, on_episode_click, (intptr_t)i);
    }
    if (s_shown.count == 0) {
        ui_list_add(s_ep_list, s_shown.skipped ? "(only formats the player cannot play)" : "(no episodes)",
                    NULL, 0);
    }
    lv_obj_scroll_to_y(s_ep_list, 0, LV_ANIM_OFF);
    ui_list_highlight(s_ep_list, shown_is_playing() ? s_play_index : -1);
}

static void view_set(view_t view);

static void open_podcast(const podcast_info_t *info, view_t back)
{
    s_open = *info;
    s_ep_back = back;
    s_shown.feed[0] = '\0';
    s_shown.count = 0;
    lv_obj_clean(s_ep_list);
    if (!wifi_ok()) {
        lv_label_set_text(s_ep_status, "NO WI-FI");
        s_feed_waiting = false;
    } else if (podcast_load_feed(info->feed) == ESP_OK) {
        lv_label_set_text(s_ep_status, "LOADING...");
        s_feed_waiting = true;
    }
    view_set(VIEW_EPISODES);
}

static void feed_tick(void)
{
    const podcast_feed_t *f;
    uint32_t seq;
    const podcast_state_t state = podcast_get_feed(&f, &seq);
    if (state == PODCAST_DONE && seq != s_feed_seq) {
        s_feed_seq = seq;
        if (strcmp(f->feed, s_open.feed) != 0) {
            return;     /* an earlier request */
        }
        s_feed_waiting = false;
        strlcpy(s_shown.feed, f->feed, sizeof(s_shown.feed));
        strlcpy(s_shown.title, f->title, sizeof(s_shown.title));
        memcpy(s_shown.items, f->items, f->count * sizeof(*f->items));
        s_shown.count = f->count;
        s_shown.skipped = f->skipped;
        lv_label_set_text_fmt(s_ep_status, "%u EPISODES", (unsigned)s_shown.count);
        episodes_rebuild();
    } else if (state == PODCAST_ERROR && s_feed_waiting) {
        s_feed_waiting = false;
        lv_label_set_text(s_ep_status, "FEED NOT REACHABLE");
    }
}

static void on_add(lv_event_t *e)
{
    podcast_info_t info = s_open;
    if (s_shown.title[0] && strcmp(s_shown.feed, info.feed) == 0) {
        strlcpy(info.title, s_shown.title, sizeof(info.title));
    }
    const bool saved = podcast_sub_add(&info);
    lv_label_set_text(s_ep_status, saved ? "SUBSCRIBED" : "SUBSCRIBED, NOT SAVED (NO SD)");
    if (podcast_sub_find(info.feed) < 0) {
        lv_label_set_text(s_ep_status, "CANNOT SUBSCRIBE");
    }
    view_set(VIEW_EPISODES);    /* hides ADD */
}

/* ---------- subscriptions ---------- */

static void on_sub_click(lv_event_t *e)
{
    const podcast_info_t *info = podcast_sub_get((size_t)(intptr_t)lv_event_get_user_data(e));
    if (info) {
        open_podcast(info, VIEW_SUBS);
    }
}

static void on_edit_button(lv_event_t *e);

static void subs_rebuild(void)
{
    const int32_t scroll = lv_obj_get_scroll_y(s_subs_list);
    lv_obj_clean(s_subs_list);
    const size_t count = podcast_sub_count();
    for (size_t i = 0; i < count; i++) {
        const char *title = podcast_sub_get(i)->title;
        if (s_view != VIEW_EDIT) {
            ui_list_add(s_subs_list, title, on_sub_click, (intptr_t)i);
            continue;
        }
        lv_obj_t *row = ui_list_add(s_subs_list, title, NULL, 0);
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
            lv_obj_align(btn, LV_ALIGN_RIGHT_MID,
                         ROW_BTNS_W - ROW_BTN_GAP - (OP_DELETE - op) * (ROW_BTN_W + ROW_BTN_GAP), 0);
            lv_obj_add_event_cb(btn, on_edit_button, LV_EVENT_CLICKED, (void *)(intptr_t)(i * 4 + op));
        }
    }
    if (count == 0) {
        ui_list_add(s_subs_list, "(no podcasts - use FIND)", NULL, 0);
    }
    lv_obj_update_layout(s_subs_list);
    lv_obj_scroll_to_y(s_subs_list, scroll, LV_ANIM_OFF);
}

static void subs_rebuild_async(void *arg)
{
    subs_rebuild();
}

static void on_edit_button(lv_event_t *e)
{
    const int v = (int)(intptr_t)lv_event_get_user_data(e);
    const size_t i = (size_t)(v / 4);
    const edit_op_t op = (edit_op_t)(v % 4);
    const size_t count = podcast_sub_count();
    if (i >= count) {
        return;
    }
    if (op == OP_DELETE) {
        if (s_delete_pending == (int)i) {
            podcast_sub_delete(i);
            s_delete_pending = -1;
            s_changed = true;
        } else {
            s_delete_pending = (int)i;     /* second tap confirms */
        }
    } else {
        s_delete_pending = -1;
        if (op == OP_UP && i > 0) {
            podcast_sub_swap(i, i - 1);
            s_changed = true;
        } else if (op == OP_DOWN && i + 1 < count) {
            podcast_sub_swap(i, i + 1);
            s_changed = true;
        }
    }
    lv_async_call(subs_rebuild_async, NULL);
}

/* ---------- directory ---------- */

static void on_result_click(lv_event_t *e)
{
    const size_t i = (size_t)(intptr_t)lv_event_get_user_data(e);
    if (i < s_result_count) {
        open_podcast(&s_results[i], VIEW_FIND);
    }
}

static void results_tick(void)
{
    const podcast_info_t *list;
    size_t count;
    uint32_t seq;
    const podcast_state_t state = podcast_get_results(&list, &count, &seq);
    if (state == PODCAST_DONE && seq != s_results_seq) {
        s_results_seq = seq;
        s_results_shown = state;
        s_result_count = count;
        memcpy(s_results, list, count * sizeof(*list));
        lv_obj_clean(s_find_list);
        char row[170];
        for (size_t i = 0; i < count; i++) {
            if (s_results[i].author[0]) {
                snprintf(row, sizeof(row), "%s - %s", s_results[i].title, s_results[i].author);
            } else {
                strlcpy(row, s_results[i].title, sizeof(row));
            }
            ui_list_add(s_find_list, row, on_result_click, (intptr_t)i);
        }
        if (count == 0) {
            ui_list_add(s_find_list, "(nothing found)", NULL, 0);
        }
        lv_obj_scroll_to_y(s_find_list, 0, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_find_status, "%s: %u", s_query_label, (unsigned)count);
    } else if (state == PODCAST_ERROR && s_results_shown != PODCAST_ERROR) {
        s_results_shown = state;
        lv_label_set_text(s_find_status, "DIRECTORY NOT REACHABLE");
    }
}

static void directory_request(bool top, const char *term)
{
    if (!wifi_ok()) {
        lv_label_set_text(s_find_status, "NO WI-FI");
        return;
    }
    if (top) {
        snprintf(s_query_label, sizeof(s_query_label), "TOP DE");
    } else {
        snprintf(s_query_label, sizeof(s_query_label), "\"%.30s\"", term);
    }
    if ((top ? podcast_top(COUNTRY) : podcast_search(term)) == ESP_OK) {
        lv_label_set_text(s_find_status, "SEARCHING...");
        s_results_shown = PODCAST_BUSY;
    }
}

static void on_top(lv_event_t *e)
{
    directory_request(true, NULL);
}

static void on_search_text(const char *text)
{
    directory_request(false, text);
}

static void on_search(lv_event_t *e)
{
    ui_text_input(LV_SYMBOL_KEYBOARD "  SEARCH PODCAST", "Podcast name or author", on_search_text);
}

/* ---------- toolbar ---------- */

static void view_set(view_t view)
{
    s_view = view;
    const bool can_add = view == VIEW_EPISODES && s_open.feed[0] && podcast_sub_find(s_open.feed) < 0;
    lv_obj_set_hidden(s_btn_find, view != VIEW_SUBS);
    lv_obj_set_hidden(s_btn_edit, view != VIEW_SUBS);
    lv_obj_set_hidden(s_btn_back, view == VIEW_SUBS);
    lv_obj_set_hidden(s_btn_add, !can_add);
    lv_obj_set_width(s_btn_back, can_add ? (s_w - 12) / 2 : s_w - 8);
    lv_label_set_text(lv_obj_get_child(s_btn_back, 0),
                      view == VIEW_EDIT ? LV_SYMBOL_OK " DONE" : LV_SYMBOL_LEFT " BACK");
    lv_obj_set_hidden(s_subs_box, view != VIEW_SUBS && view != VIEW_EDIT);
    lv_obj_set_hidden(s_find_box, view != VIEW_FIND);
    lv_obj_set_hidden(s_ep_box, view != VIEW_EPISODES);
}

static void view_async(void *arg)
{
    int target = (int)(intptr_t)arg;
    if (target == VIEW_BACK) {
        target = s_view == VIEW_EPISODES ? s_ep_back : VIEW_SUBS;
    }
    if (s_view == VIEW_EDIT && s_changed) {
        const bool saved = podcast_sub_save();
        ESP_LOGI(TAG, "subscriptions edited, %s", saved ? "saved" : "not saved (no SD card)");
    }
    if (target == VIEW_EDIT) {
        s_changed = false;
        s_delete_pending = -1;
    }
    /* Back to the list: ADD in the episodes view may have changed it */
    const bool rebuild = target == VIEW_EDIT || target == VIEW_SUBS;
    view_set((view_t)target);
    if (rebuild) {
        subs_rebuild();
    }
}

static void on_toolbar(lv_event_t *e)
{
    lv_async_call(view_async, lv_event_get_user_data(e));
}

/* ---------- public ---------- */

void ui_podcast_create(lv_obj_t *tab, const ui_fonts_t *fonts, const char *sd_root)
{
    s_fonts = *fonts;
    char path[96];
    if (sd_root) {
        snprintf(path, sizeof(path), "%s/%s", sd_root, OPML_FILE);
    }
    s_results = heap_caps_calloc(PODCAST_MAX_RESULTS, sizeof(*s_results), MALLOC_CAP_SPIRAM);
    s_shown.items = heap_caps_calloc(PODCAST_MAX_EPISODES, sizeof(podcast_episode_t), MALLOC_CAP_SPIRAM);
    s_play.items = heap_caps_calloc(PODCAST_MAX_EPISODES, sizeof(podcast_episode_t), MALLOC_CAP_SPIRAM);
    if (!s_results || !s_shown.items || !s_play.items || podcast_init(sd_root ? path : NULL) != ESP_OK) {
        lv_obj_t *lbl = lv_label_create(tab);
        lv_label_set_text(lbl, "not available");
        s_results = NULL;
        return;
    }

    lv_obj_set_style_pad_all(tab, 0, 0);
    lv_obj_set_scrollable(tab, false);
    lv_obj_update_layout(tab);
    const int w = s_w = lv_obj_get_content_width(tab);
    const int h = lv_obj_get_content_height(tab);
    const int half = (w - 12) / 2;

    s_btn_find = ui_button(tab, LV_SYMBOL_PLUS " FIND", COL_LCD_ON, 4, 4, half, BAR_H, NULL);
    lv_obj_add_event_cb(s_btn_find, on_toolbar, LV_EVENT_CLICKED, (void *)(intptr_t)VIEW_FIND);
    s_btn_edit = ui_button(tab, LV_SYMBOL_EDIT " EDIT", COL_TEXT, 8 + half, 4, half, BAR_H, NULL);
    lv_obj_add_event_cb(s_btn_edit, on_toolbar, LV_EVENT_CLICKED, (void *)(intptr_t)VIEW_EDIT);
    s_btn_back = ui_button(tab, "", COL_ACCENT, 4, 4, w - 8, BAR_H, NULL);
    lv_obj_add_event_cb(s_btn_back, on_toolbar, LV_EVENT_CLICKED, (void *)(intptr_t)VIEW_BACK);
    s_btn_add = ui_button(tab, LV_SYMBOL_PLUS " ADD", COL_ACCENT, 8 + half, 4, half, BAR_H, on_add);

    const int body_y = 4 + BAR_H + 4;
    const int body_h = h - body_y;

    s_subs_box = lv_obj_create(tab);
    lv_obj_remove_style_all(s_subs_box);
    lv_obj_set_pos(s_subs_box, 0, body_y);
    lv_obj_set_size(s_subs_box, w, body_h);
    s_subs_list = ui_list_create(s_subs_box);

    /* FIND: TOP / SEARCH, status, results */
    s_find_box = lv_obj_create(tab);
    lv_obj_remove_style_all(s_find_box);
    lv_obj_set_pos(s_find_box, 0, body_y);
    lv_obj_set_size(s_find_box, w, body_h);
    ui_button(s_find_box, "TOP DE", COL_LCD_ON, 4, 0, half, BAR_H, on_top);
    ui_button(s_find_box, "SEARCH", COL_LCD_ON, 8 + half, 0, half, BAR_H, on_search);
    s_find_status = lv_label_create(s_find_box);
    lv_obj_set_style_text_font(s_find_status, s_fonts.small, 0);
    lv_obj_set_style_text_color(s_find_status, COL_LCD_DIM, 0);
    lv_obj_set_pos(s_find_status, 8, BAR_H + 6);
    lv_obj_set_width(s_find_status, w - 16);
    lv_label_set_long_mode(s_find_status, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_find_status, "Apple podcast directory");
    lv_obj_t *box = lv_obj_create(s_find_box);
    lv_obj_remove_style_all(box);
    const int list_y = BAR_H + 6 + 32;
    lv_obj_set_pos(box, 0, list_y);
    lv_obj_set_size(box, w, body_h - list_y);
    s_find_list = ui_list_create(box);
    ui_list_add(s_find_list, "Pick TOP DE or search", NULL, 0);

    /* EPISODES: status, list */
    s_ep_box = lv_obj_create(tab);
    lv_obj_remove_style_all(s_ep_box);
    lv_obj_set_pos(s_ep_box, 0, body_y);
    lv_obj_set_size(s_ep_box, w, body_h);
    s_ep_status = lv_label_create(s_ep_box);
    lv_obj_set_style_text_font(s_ep_status, s_fonts.small, 0);
    lv_obj_set_style_text_color(s_ep_status, COL_LCD_DIM, 0);
    lv_obj_set_pos(s_ep_status, 8, 2);
    lv_obj_set_width(s_ep_status, w - 16);
    lv_label_set_long_mode(s_ep_status, LV_LABEL_LONG_MODE_DOTS);
    box = lv_obj_create(s_ep_box);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, 0, 32);
    lv_obj_set_size(box, w, body_h - 32);
    s_ep_list = ui_list_create(box);

    view_set(VIEW_SUBS);
    subs_rebuild();
}

void ui_podcast_tick(void)
{
    if (!s_results) {
        return;
    }
    results_tick();
    feed_tick();
}

void ui_podcast_step(int delta)
{
    play_index(s_play_index + delta);
}

void ui_podcast_playing(bool active)
{
    s_active = active;
    if (s_ep_list) {
        ui_list_highlight(s_ep_list, shown_is_playing() ? s_play_index : -1);
    }
}
