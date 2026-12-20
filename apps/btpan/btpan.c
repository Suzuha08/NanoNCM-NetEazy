/*
 * Modified from NGF-ME/NanoNET (apps/btpan/btpan.c), Apache License 2.0.
 * Modifications: MD3E dark rose UI alignment, 2-line device cards, explicit Forget
 * button for paired devices, and layout spacing fixes for 240x432 displays.
 */
/*
 * BT PAN — connect the iPod to a phone/computer's Bluetooth PAN (NAP) and
 * share its network with every app through the NanoNET service.
 *
 * MD3E dark rose-tonal redesign: crisp non-clipping cards, structured 2-line
 * device rows (no marquee overlap), explicit Forget button on paired peers,
 * and a clean wrapped log viewer.
 */
#include <string.h>
#include <stdio.h>
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_lv_surface.h"
#include "lvgl/lvgl.h"
#include "nanonet_client.h"

#define MAX_DEV 16

/* Material 3 Expressive (MD3E) dark rose-tonal palette (matches NetEazy) */
#define C_BG          0x161113
#define C_SURF_LOW    0x1F181B
#define C_SURF_CONT   0x282023
#define C_SURF_HIGH   0x36292D
#define C_SURF_PRESS  0x4A383E
#define C_PRIMARY     0xFFB3B5
#define C_TONAL       0x54242F
#define C_TONAL_PR    0x6A2E3D
#define C_TONAL_BD    0x703444
#define C_ON_TONAL    0xFFDAD9
#define C_TEXT        0xF4DDDE
#define C_DIM         0xB8A3A6
#define C_OK          0x86EFAC
#define C_AMBER       0xFCD34D
#define C_ERR         0xFFB4AB
#define C_ERR_BG      0x4D1F25

static nanonet_api_t *s_api;
static lv_obj_t *s_state, *s_detail, *s_list, *s_log, *s_log_box;
static lv_obj_t *s_btn_scan, *s_btn_conn, *s_btn_log;
static uint32_t s_last_ms, s_log_head, s_dev_sig;
static char s_log_text[3072];
static nn_bt_device_t s_devs[MAX_DEV];
static int s_ndev;
static bool s_show_log;

static void set_text(lv_obj_t *l, const char *t)
{
    if (!l) return;
    const char *cur = lv_label_get_text(l);
    if (cur && !strcmp(cur, t)) return;
    lv_label_set_text(l, t);
}

static const char *state_name(nn_bt_state_t s)
{
    static const char *n[] = { "Off", "Starting", "Ready", "Scanning...", "Connecting",
                               "Connected", "Online", "Error" };
    return (unsigned)s < 8 ? n[s] : "?";
}

static uint32_t state_color(nn_bt_state_t s)
{
    switch (s) {
    case NN_BT_ONLINE: return C_OK;
    case NN_BT_CONNECTED: case NN_BT_CONNECTING: case NN_BT_STARTING: return C_AMBER;
    case NN_BT_ERROR: return C_ERR;
    case NN_BT_READY: case NN_BT_INQUIRY: return C_PRIMARY;
    default: return C_DIM;
    }
}

static void ip_str(uint32_t ip, char *out, size_t n)
{
    snprintf(out, n, "%lu.%lu.%lu.%lu", (unsigned long)(ip & 0xff), (unsigned long)((ip >> 8) & 0xff),
             (unsigned long)((ip >> 16) & 0xff), (unsigned long)(ip >> 24));
}

static void refresh_log(void)
{
    nano_log_ring_t *r = s_api ? s_api->log : NULL;
    if (!s_show_log || !r || r->head == s_log_head) return;
    uint32_t head = r->head, avail = head < r->size ? head : r->size;
    uint32_t want = sizeof s_log_text - 1;
    if (want > avail) want = avail;
    for (uint32_t i = 0; i < want; i++)
        s_log_text[i] = r->buf[(head - want + i) % r->size];
    s_log_text[want] = 0;
    char *p = s_log_text;
    if (want == sizeof s_log_text - 1) { char *nl = strchr(p, '\n'); if (nl) p = nl + 1; }
    lv_label_set_text(s_log, p);
    s_log_head = head;
    lv_obj_scroll_to_y(s_log_box, LV_COORD_MAX, LV_ANIM_OFF);
}

static void on_dev_click(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_api && i >= 0 && i < s_ndev) s_api->bt_connect(s_devs[i].addr);
}

static void on_dev_forget(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_api && i >= 0 && i < s_ndev) s_api->bt_forget(s_devs[i].addr);
}

static void rebuild_list(void)
{
    lv_obj_clean(s_list);
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);

    if (!s_ndev) {
        lv_obj_t *l = lv_label_create(s_list);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
        lv_obj_set_style_text_line_space(l, 4, 0);
        lv_obj_set_style_pad_all(l, 6, 0);
        lv_label_set_text(l, "No devices yet.\n\nOn your phone, turn on Bluetooth tethering and keep its Bluetooth screen open, then tap Scan.");
        return;
    }

    for (int i = 0; i < s_ndev; i++) {
        nn_bt_device_t *d = &s_devs[i];

        lv_obj_t *card = lv_obj_create(s_list);
        lv_obj_set_width(card, LV_PCT(100));
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(card, lv_color_hex(C_SURF_CONT), 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(C_SURF_PRESS), LV_STATE_PRESSED);
        lv_obj_set_style_radius(card, 14, 0);
        lv_obj_set_style_border_width(card, d->paired ? 1 : 0, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(C_TONAL_BD), 0);
        lv_obj_set_style_pad_hor(card, 10, 0);
        lv_obj_set_style_pad_ver(card, 8, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(card, 6, 0);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, on_dev_click, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(card, on_dev_forget, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);

        /* Left column: Name + [Paired] badge on top, MAC + RSSI below */
        lv_obj_t *col = lv_obj_create(card);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(col, 0, 0);
        lv_obj_set_style_pad_all(col, 0, 0);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col, 3, 0);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE);

        char top_line[64];
        snprintf(top_line, sizeof top_line, "%s %s%s",
                 d->pan ? LV_SYMBOL_WIFI : LV_SYMBOL_BLUETOOTH,
                 d->name[0] ? d->name : "(unnamed)",
                 d->paired ? " *" : "");
        lv_obj_t *nl = lv_label_create(col);
        lv_obj_set_width(nl, LV_PCT(100));
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(nl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(nl, lv_color_hex(d->paired ? C_ON_TONAL : C_TEXT), 0);
        lv_label_set_text(nl, top_line);

        char sub_line[48];
        snprintf(sub_line, sizeof sub_line, "%02X:%02X:%02X:%02X:%02X:%02X  %d dBm",
                 d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5], d->rssi);
        lv_obj_t *sl = lv_label_create(col);
        lv_obj_set_width(sl, LV_PCT(100));
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(sl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(sl, lv_color_hex(C_DIM), 0);
        lv_label_set_text(sl, sub_line);

        /* Explicit Forget button on paired devices so users can unpair with one tap */
        if (d->paired) {
            lv_obj_t *fb = lv_button_create(card);
            lv_obj_set_size(fb, 28, 28);
            lv_obj_set_style_radius(fb, 14, 0);
            lv_obj_set_style_bg_color(fb, lv_color_hex(C_ERR_BG), 0);
            lv_obj_set_style_bg_color(fb, lv_color_hex(C_TONAL_PR), LV_STATE_PRESSED);
            lv_obj_set_style_border_width(fb, 0, 0);
            lv_obj_set_style_shadow_width(fb, 0, 0);
            lv_obj_set_style_pad_all(fb, 0, 0);
            lv_obj_set_ext_click_area(fb, 4);
            lv_obj_add_event_cb(fb, on_dev_forget, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            lv_obj_t *fl = lv_label_create(fb);
            lv_label_set_text(fl, LV_SYMBOL_CLOSE);
            lv_obj_set_style_text_font(fl, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(fl, lv_color_hex(C_ERR), 0);
            lv_obj_center(fl);
        }
    }
}

static void refresh(void)
{
    if (!s_api) return;
    nn_bt_status_t st;
    s_api->bt_get_status(&st);

    char st_buf[40];
    snprintf(st_buf, sizeof st_buf, LV_SYMBOL_BLUETOOTH "  %s", state_name(st.state));
    set_text(s_state, st_buf);
    lv_obj_set_style_text_color(s_state, lv_color_hex(state_color(st.state)), 0);

    char ip[16], gw[16], dns[16], det[192];
    ip_str(st.ip, ip, sizeof ip);
    ip_str(st.gw, gw, sizeof gw);
    ip_str(st.dns, dns, sizeof dns);
    if (st.ip)
        snprintf(det, sizeof det, "%s\nIP %s  GW %s\nDNS %s\nRX %lu KB  TX %lu KB",
                 st.peer_name[0] ? st.peer_name : st.message,
                 ip, gw, dns, (unsigned long)(st.rx_bytes / 1024),
                 (unsigned long)(st.tx_bytes / 1024));
    else
        snprintf(det, sizeof det, "%s%s%s", st.message, st.peer_name[0] ? "\n" : "", st.peer_name);
    set_text(s_detail, det);

    bool active = (st.state >= NN_BT_CONNECTING && st.state <= NN_BT_ONLINE);
    set_text(lv_obj_get_child(s_btn_conn, 0), active ? "Disconnect" : "Reconnect");
    lv_obj_set_style_bg_color(s_btn_conn, lv_color_hex(active ? C_ERR_BG : C_SURF_HIGH), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(s_btn_conn, 0), lv_color_hex(active ? C_ERR : C_TEXT), 0);

    nn_bt_device_t d[MAX_DEV];
    int n = s_api->bt_get_devices(d, MAX_DEV);
    uint32_t sig = (uint32_t)n * 2654435761u;
    for (int i = 0; i < n; i++) {
        sig = sig * 31u + d[i].addr[5] + (uint32_t)d[i].name[0] * 7u + (uint32_t)strlen(d[i].name) + d[i].paired;
    }
    if (sig != s_dev_sig) {
        s_dev_sig = sig;
        memcpy(s_devs, d, sizeof d);
        s_ndev = n;
        rebuild_list();
    }
    refresh_log();
}

static void on_frame(void)
{
    uint32_t now = hb_time_uptime_ms();
    if (now - s_last_ms >= 250) { s_last_ms = now; refresh(); }
}

static void on_scan(lv_event_t *e)
{
    (void)e;
    if (!s_api) return;
    if (s_show_log) {
        s_show_log = false;
        lv_obj_add_flag(s_log_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_list, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_btn_log, lv_color_hex(C_SURF_CONT), 0);
    }
    nn_bt_status_t st;
    s_api->bt_get_status(&st);
    if (st.state == NN_BT_OFF || st.state == NN_BT_ERROR) s_api->bt_start();
    s_api->bt_scan(10);
}

static void on_conn(lv_event_t *e)
{
    (void)e;
    if (!s_api) return;
    nn_bt_status_t st;
    s_api->bt_get_status(&st);
    if (st.state >= NN_BT_CONNECTING && st.state <= NN_BT_ONLINE) s_api->bt_disconnect();
    else s_api->bt_auto_connect();
}

static void on_log(lv_event_t *e)
{
    (void)e;
    s_show_log = !s_show_log;
    lv_obj_set_style_bg_color(s_btn_log, lv_color_hex(s_show_log ? C_TONAL : C_SURF_CONT), 0);
    if (s_show_log) {
        lv_obj_remove_flag(s_log_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN);
        s_log_head = 0;
        refresh_log();
    } else {
        lv_obj_add_flag(s_log_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_list, LV_OBJ_FLAG_HIDDEN);
    }
}

static lv_obj_t *md3_btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb, uint32_t bg, uint32_t bg_pr, uint32_t fg, uint32_t bd)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_height(b, 40);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg_pr), LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 16, 0);
    lv_obj_set_style_radius(b, 12, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, bd ? 1 : 0, 0);
    if (bd) lv_obj_set_style_border_color(b, lv_color_hex(bd), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 4, 0);
    lv_obj_set_style_pad_ver(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_obj_center(l);
    return b;
}

static lv_obj_t *panel(lv_obj_t *parent, uint32_t bg)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_width(p, LV_PCT(100));
    lv_obj_set_style_bg_color(p, lv_color_hex(bg), 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_radius(p, 16, 0);
    lv_obj_set_style_pad_all(p, 10, 0);
    return p;
}

void lv_app_main(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(C_TEXT), 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 8, 0);
    lv_obj_set_style_pad_top(scr, 10, 0);
    lv_obj_set_style_pad_row(scr, 8, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 1. Status Hero Card */
    lv_obj_t *card = panel(scr, C_SURF_CONT);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    s_state = lv_label_create(card);
    lv_obj_set_width(s_state, LV_PCT(100));
    lv_obj_set_style_text_font(s_state, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_state, lv_color_hex(C_PRIMARY), 0);
    lv_label_set_text(s_state, LV_SYMBOL_BLUETOOTH "  Starting");

    s_detail = lv_label_create(card);
    lv_obj_set_width(s_detail, LV_PCT(100));
    lv_label_set_long_mode(s_detail, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_detail, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_detail, lv_color_hex(C_DIM), 0);
    lv_obj_set_style_text_line_space(s_detail, 3, 0);
    lv_label_set_text(s_detail, "");

    /* 2. MD3E Action Row: Scan | Reconnect/Disconnect | Log */
    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    s_btn_scan = md3_btn(row, LV_SYMBOL_REFRESH " Scan", on_scan, C_TONAL, C_TONAL_PR, C_ON_TONAL, C_TONAL_BD);
    s_btn_conn = md3_btn(row, "Reconnect", on_conn, C_SURF_HIGH, C_SURF_PRESS, C_TEXT, 0);
    s_btn_log  = md3_btn(row, LV_SYMBOL_LIST, on_log, C_SURF_CONT, C_SURF_HIGH, C_TEXT, 0);
    lv_obj_set_flex_grow(s_btn_log, 0);
    lv_obj_set_width(s_btn_log, 42);

    /* 3. Scrollable Device List Card (clean flex column, zero clipping / zero marquee garble!) */
    s_list = panel(scr, C_SURF_LOW);
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(s_list, 8, 0);
    lv_obj_set_style_pad_row(s_list, 8, 0);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

    /* 4. Service Log Console */
    s_log_box = panel(scr, 0x110D0F);
    lv_obj_set_flex_grow(s_log_box, 1);
    lv_obj_set_style_pad_all(s_log_box, 8, 0);
    s_log = lv_label_create(s_log_box);
    lv_obj_set_width(s_log, LV_PCT(100));
    lv_label_set_long_mode(s_log, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_log, lv_color_hex(C_OK), 0);
    lv_obj_set_style_text_font(s_log, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_line_space(s_log, 2, 0);
    lv_label_set_text(s_log, "");
    lv_obj_add_flag(s_log_box, LV_OBJ_FLAG_HIDDEN);

    const char *err = NULL;
    nanonet_app_heap_init();
    s_api = nanonet_connect(&err);
    if (s_api) {
        nano_log_attach(s_api->log);
        nano_log("btpan: NanoNET v%lu, framebuffer %p", (unsigned long)s_api->version, hb_lv_framebuffer());
    }
    if (!s_api) {
        lv_label_set_text(s_state, "Service unavailable");
        lv_label_set_text(s_detail, err ? err : "?");
    }
    s_dev_sig = 1;
    rebuild_list();
    hb_lv_set_frame_cb(on_frame);
    s_last_ms = 0;
}
