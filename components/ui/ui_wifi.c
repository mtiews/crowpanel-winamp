/*
 * Wi-Fi settings tab: status, scan list and a dialog to connect (password via on-screen
 * keyboard) or forget a network. All Wi-Fi work happens in the net component's task;
 * this file only renders its state.
 */
#include <stdio.h>
#include <string.h>
#include "net.h"
#include "ui_priv.h"

#define MAX_APS 24

static const lv_font_t *s_font_list, *s_font_small;
static lv_obj_t *s_status, *s_list;
static uint32_t s_scan_gen;
static net_ap_t s_aps[MAX_APS];
static size_t s_ap_count;
static char s_last_status[96];

/* dialog */
static lv_obj_t *s_dialog, *s_password;
static char s_dialog_ssid[NET_SSID_MAX + 1];

/* ---------- dialog ---------- */

static void dialog_close(void)
{
    if (s_dialog) {
        lv_obj_delete(s_dialog);
        s_dialog = NULL;
        s_password = NULL;
    }
}

static void on_connect(lv_event_t *e)
{
    const char *pw = s_password ? lv_textarea_get_text(s_password) : NULL;
    net_connect(s_dialog_ssid, pw);
    dialog_close();
}

static void on_forget(lv_event_t *e)
{
    net_forget(s_dialog_ssid);
    dialog_close();
    net_request_scan();
}

static void on_cancel(lv_event_t *e)
{
    dialog_close();
}

static void on_show_password(lv_event_t *e)
{
    lv_textarea_set_password_mode(s_password, !lv_textarea_get_password_mode(s_password));
}

static lv_obj_t *dialog_button(lv_obj_t *parent, const char *text, lv_color_t color, int x, int y,
                               lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, 150, 52);
    lv_obj_set_style_bg_color(btn, COL_PANEL_HI, 0);
    lv_obj_set_style_bg_color(btn, COL_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(btn, color, 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_radius(btn, 3, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, color, 0);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    return btn;
}

static void dialog_open(const net_ap_t *ap)
{
    dialog_close();
    strlcpy(s_dialog_ssid, ap->ssid, sizeof(s_dialog_ssid));
    const bool ask_password = ap->secure && !ap->known;

    /* Full-screen overlay on the top layer */
    s_dialog = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_dialog, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_dialog, COL_BG, 0);
    lv_obj_set_style_bg_opa(s_dialog, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_dialog, 0, 0);
    lv_obj_set_style_radius(s_dialog, 0, 0);
    lv_obj_set_style_pad_all(s_dialog, 0, 0);
    lv_obj_set_scrollable(s_dialog, false);

    lv_obj_t *title = lv_label_create(s_dialog);
    lv_obj_set_style_text_font(title, s_font_list, 0);
    lv_obj_set_style_text_color(title, COL_LCD_ON, 0);
    lv_obj_set_width(title, 780);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text_fmt(title, LV_SYMBOL_WIFI "  %s%s", ap->ssid, ap->known ? "  (saved)" : "");
    lv_obj_set_pos(title, 12, 10);

    const int btn_y = ask_password ? 120 : 70;
    if (ask_password) {
        s_password = lv_textarea_create(s_dialog);
        lv_obj_set_pos(s_password, 12, 56);
        lv_obj_set_size(s_password, 610, 52);
        lv_textarea_set_one_line(s_password, true);
        lv_textarea_set_password_mode(s_password, true);
        lv_textarea_set_max_length(s_password, NET_PASSWORD_MAX);
        lv_textarea_set_placeholder_text(s_password, "Password");
        lv_obj_set_style_text_font(s_password, &lv_font_montserrat_20, 0);
        lv_obj_set_style_bg_color(s_password, COL_LCD, 0);
        lv_obj_set_style_text_color(s_password, COL_LCD_ON, 0);
        lv_obj_set_style_border_color(s_password, COL_EDGE, 0);
        lv_obj_add_state(s_password, LV_STATE_FOCUSED);     /* show the cursor */
        dialog_button(s_dialog, LV_SYMBOL_EYE_OPEN " SHOW", COL_TEXT, 636, 56, on_show_password);

        lv_obj_t *kb = lv_keyboard_create(s_dialog);
        lv_obj_set_size(kb, lv_pct(100), 300);
        lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_keyboard_set_textarea(kb, s_password);
        lv_obj_add_event_cb(kb, on_connect, LV_EVENT_READY, NULL);     /* keyboard OK key */
        lv_obj_add_event_cb(kb, on_cancel, LV_EVENT_CANCEL, NULL);     /* keyboard close key */
    }

    dialog_button(s_dialog, LV_SYMBOL_OK " CONNECT", COL_LCD_ON, 12, btn_y, on_connect);
    if (ap->known) {
        dialog_button(s_dialog, LV_SYMBOL_TRASH " FORGET", COL_ACCENT, 174, btn_y, on_forget);
    }
    dialog_button(s_dialog, LV_SYMBOL_CLOSE " CANCEL", COL_TEXT, ap->known ? 336 : 174, btn_y, on_cancel);
}

/* ---------- list ---------- */

static void on_ap_click(lv_event_t *e)
{
    const size_t i = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (i < s_ap_count) {
        dialog_open(&s_aps[i]);
    }
}

static void on_scan(lv_event_t *e)
{
    net_request_scan();
    lv_obj_clean(s_list);
    lv_obj_t *lbl = lv_label_create(s_list);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_set_style_text_color(lbl, COL_LCD_DIM, 0);
    lv_label_set_text(lbl, "Scanning...");
}

static void list_rebuild(void)
{
    net_status_t st;
    net_get_status(&st);
    s_ap_count = net_get_scan_results(s_aps, MAX_APS);
    lv_obj_clean(s_list);

    for (size_t i = 0; i < s_ap_count; i++) {
        const net_ap_t *ap = &s_aps[i];
        const bool current = st.state != NET_STATE_DISCONNECTED && strcmp(st.ssid, ap->ssid) == 0;

        lv_obj_t *row = lv_obj_create(s_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_hor(row, 10, 0);
        lv_obj_set_style_pad_ver(row, 5, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row, current ? lv_color_hex(0x123a20) : COL_LCD, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x1b4d2b), LV_STATE_PRESSED);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, COL_LCD_OFF, 0);
        lv_obj_set_clickable(row, true);
        lv_obj_add_event_cb(row, on_ap_click, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *name = lv_label_create(row);
        lv_obj_set_style_text_font(name, s_font_list, 0);
        lv_obj_set_style_text_color(name, ap->known || current ? COL_LCD_ON : COL_LCD_DIM, 0);
        lv_obj_set_width(name, 230);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(name, ap->ssid);

        lv_obj_t *info = lv_label_create(row);
        lv_obj_set_style_text_font(info, s_font_small, 0);
        lv_obj_set_style_text_color(info, COL_LCD_DIM, 0);
        lv_label_set_text_fmt(info, "%s%d", current ? LV_SYMBOL_OK " " : (ap->known ? "* " : ""), ap->rssi);
        lv_obj_align(info, LV_ALIGN_RIGHT_MID, 0, 0);
    }
    if (s_ap_count == 0) {
        lv_obj_t *lbl = lv_label_create(s_list);
        lv_obj_set_style_text_font(lbl, s_font_small, 0);
        lv_obj_set_style_text_color(lbl, COL_LCD_DIM, 0);
        lv_label_set_text(lbl, "No networks found");
    }
}

/* ---------- public ---------- */

void ui_wifi_create(lv_obj_t *tab, const lv_font_t *font_list, const lv_font_t *font_small)
{
    s_font_list = font_list;
    s_font_small = font_small;
    lv_obj_set_style_pad_all(tab, 0, 0);
    lv_obj_set_style_bg_color(tab, COL_LCD, 0);
    lv_obj_set_style_bg_opa(tab, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(tab, false);

    s_status = lv_label_create(tab);
    lv_obj_set_style_text_font(s_status, font_small, 0);
    lv_obj_set_style_text_color(s_status, COL_LCD_ON, 0);
    lv_obj_set_pos(s_status, 8, 6);
    lv_obj_set_width(s_status, 236);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(s_status, "");

    lv_obj_t *scan = lv_button_create(tab);
    lv_obj_set_pos(scan, 252, 6);
    lv_obj_set_size(scan, 84, 48);
    lv_obj_set_style_bg_color(scan, COL_PANEL_HI, 0);
    lv_obj_set_style_bg_color(scan, COL_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(scan, COL_EDGE, 0);
    lv_obj_set_style_border_width(scan, 2, 0);
    lv_obj_set_style_shadow_width(scan, 0, 0);
    lv_obj_t *lbl = lv_label_create(scan);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_label_set_text(lbl, LV_SYMBOL_REFRESH);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(scan, on_scan, LV_EVENT_CLICKED, NULL);

    s_list = lv_obj_create(tab);
    lv_obj_set_pos(s_list, 0, 64);
    lv_obj_set_size(s_list, lv_pct(100), 352);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_color(s_list, COL_LCD, 0);
    lv_obj_set_style_border_side(s_list, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(s_list, 1, 0);
    lv_obj_set_style_border_color(s_list, COL_EDGE, 0);
    lv_obj_set_style_radius(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_style_pad_row(s_list, 0, 0);
    s_scan_gen = net_scan_generation();
}

void ui_wifi_shown(void)
{
    on_scan(NULL);
}

void ui_wifi_tick(void)
{
    net_status_t st;
    net_get_status(&st);

    char text[96];
    switch (st.state) {
    case NET_STATE_CONNECTED:
        snprintf(text, sizeof(text), "%s\n%d dBm  %s", st.ssid, st.rssi, st.ip);
        break;
    case NET_STATE_CONNECTING:
        snprintf(text, sizeof(text), "Connecting...\n%s", st.ssid);
        break;
    default:
        if (st.auth_failed) {
            snprintf(text, sizeof(text), "Wrong password\n%s", st.ssid);
        } else {
            strlcpy(text, "Not connected", sizeof(text));
        }
        break;
    }
    if (strcmp(text, s_last_status) != 0) {
        strlcpy(s_last_status, text, sizeof(s_last_status));
        lv_label_set_text(s_status, text);
        if (s_ap_count > 0) {
            list_rebuild();     /* move the connected marker */
        }
    }

    const uint32_t gen = net_scan_generation();
    if (gen != s_scan_gen) {
        s_scan_gen = gen;
        list_rebuild();
    }
}
