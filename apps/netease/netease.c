/*
 * Modified from NGF-ME/NanoNCM (apps/netease/netease.c), Apache License 2.0.
 * Modifications: MD3E dark rose UI, RGB888 album cover art with NOS baseline JPEG
 * transcoding and caching, YRC per-word gradient lyrics with line-scroll transition,
 * online favorite sync, paginated 20-track playlist row pool, user avatar display,
 * and optimistic seek lock.
 */
/*
 * NetEase — 网易云音乐 client for the iPod nano 7 over Bluetooth PAN.
 *
 * Talks to the NanoNCM service: ncm_call() runs NetEase API requests in the
 * service (eapi/weapi encryption, cookie jar), the player lives in the service
 * so playback continues after this app exits. Screens: home, QR login,
 * playlists, playlist tracks, search (pinyin IME, 26-key and 9-key), now playing.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "hb_sdk.h"
#include "hb_lv_surface.h"
#include "hb_shared.h"
#include "lvgl/lvgl.h"
#include "nano_os.h"
#include "nanonet_client.h"
#include "ncm_client.h"
#include "nn_font.h"
#include "jscan.h"
#include "libs/qrcode/qrcodegen.h"
#include "libs/tjpgd/tjpgd.h"
#include "hb_touch_mb.h"

#define C_BG      0x161113
#define C_CARD    0x241D1F
#define C_RED     0xC92A3B
#define C_TEXT    0xF4DDDE
#define C_DIM     0xC4AEAF
#define C_OK      0x86EFAC
#define C_FAIL    0xFFB4AB
#define C_BLUE    0x93C5FD
#define C_AMBER   0xFCD34D

/* Material 3 Expressive (MD3E) dark rose-tonal palette */
#define MD3_SURFACE        0x161113
#define MD3_SURFACE_BOT    0x1E1519
#define MD3_SURF_CONT      0x2A2124
#define MD3_SURF_HIGH      0x36292D
#define MD3_SURF_PRESSED   0x4A383E
#define MD3_PRIMARY        0xFFB3B5
#define MD3_PRIMARY_PAUSED 0xFFDAD9
#define MD3_ON_PRIMARY     0x5F0A1B
#define MD3_TONAL_ACTIVE   0x54242F
#define MD3_ON_TONAL       0xFFDAD9
#define MD3_TRACK          0x3A2E31
#define MD3_THUMB          0xFFEAEA
#define MD3_ART_TOP        0x6E2233
#define MD3_ART_BOT        0x2B161C
#define MD3_ART_BORDER     0x88384A
#define MD3_ART_RING       0x8A4252
#define MD3_ART_CORE       0x3D1822
#define MD3_OK_BG          0x1E3A2B
#define MAX_ITEMS 500      /* list rows built from one response */
#define MAX_IDS   2000     /* playlist track ids (play-all queue) */
#define TR_PAGE   20       /* song details shown per page (keeps LVGL tree tiny & 60fps smooth) */

static nanoncm_api_t *s_api;
static const lv_font_t *s_font = &lv_font_montserrat_16;   /* CJK when the asset loads */
static lv_obj_t *s_bar, *s_title, *s_back, *s_body, *s_mini, *s_mini_title, *s_mini_play;
static lv_obj_t *s_np_dl, *s_np_rep, *s_dl_status, *s_dl_btns;   /* reset on every screen change */
static lv_obj_t *s_np_idx, *s_np_time_l, *s_np_time_r, *s_np_rep_lbl, *s_np_dl_lbl, *s_np_play_lbl, *s_np_pause_box;
static lv_obj_t *s_np_like, *s_np_like_img;
static lv_obj_t *s_art_stage, *s_cov_box, *s_cov_img, *s_np_art_ring, *s_np_art_core, *s_np_art_note, *s_lrc_panel, *s_lrc_lbl[5];
static lv_obj_t *s_home_ava_box, *s_home_ava, *s_home_ava_ph;
static void cov_cancel_http(void);
static void ava_cancel_http(void);
static void ava_reset(void);
static void ava_load_cache(void);
static void ava_fetch_url(const char *pic);
static void ava_apply_ui(void);
static void ava_poll_http(void);
static void pic_cache_put(uint64_t id, const char *url);
static void lrc_stop_anim(void);
static void like_reset_account(void);
static void like_ensure_loaded(void);
static void like_refresh_btn(void);
static uint32_t s_gen;              /* bumps on every screen change */
static uint32_t s_last_ms, s_last_status_ms, s_ps_stamp_ms, s_last_lrc_ms;
static ncm_player_status_t s_ps;

/* list data for the current screen */
static uint64_t s_ids[MAX_IDS];
static int s_nids;
static uint64_t s_uid;
static char s_nick[64];
static char s_level[16] = "exhigh";

/* ---- async requests ------------------------------------------------------ */

typedef void (*req_cb_t)(const char *body, int status, void *ud);
typedef struct { int id; uint32_t gen; req_cb_t cb; void *ud; } pending_t;
static pending_t s_pend[8];

static bool request_ex(const char *path, const char *json, int crypto, req_cb_t cb, void *ud, uint32_t gen)
{
    if (!s_api) return false;
    for (int i = 0; i < 8; i++) {
        if (s_pend[i].id) continue;
        int id = s_api->ncm_call(path, json, crypto);
        if (id <= 0) return false;
        s_pend[i] = (pending_t){ id, gen, cb, ud };
        return true;
    }
    return false;
}

static bool request(const char *path, const char *json, int crypto, req_cb_t cb, void *ud)
{
    return request_ex(path, json, crypto, cb, ud, s_gen);
}

/* Global request (gen=0) whose callback still fires after screen transitions. */
static bool request_bg(const char *path, const char *json, int crypto, req_cb_t cb, void *ud)
{
    return request_ex(path, json, crypto, cb, ud, 0);
}

static void poll_requests(void)
{
    for (int i = 0; i < 8; i++) {
        pending_t p = s_pend[i];
        if (!p.id) continue;
        const char *body = NULL;
        uint32_t len = 0;
        int st = 0;
        ncm_req_state_t rs = s_api->req_poll(p.id, &body, &len, &st);
        if (rs == NCM_REQ_PENDING) continue;
        s_pend[i].id = 0;
        if ((p.gen == 0 || p.gen == s_gen) && p.cb) p.cb(rs == NCM_REQ_DONE ? body : NULL, st, p.ud);
        s_api->req_free(p.id);
    }
}

/* ---- widgets --------------------------------------------------------------- */

/* Setting a label's text invalidates (redraws) it even when nothing changed. */
static void set_text(lv_obj_t *l, const char *t)
{
    if (!l) return;
    const char *cur = lv_label_get_text(l);
    if (cur && !strcmp(cur, t)) return;
    lv_label_set_text(l, t);
}

/* A short message floating above the mini bar; hidden again by on_frame. */
static lv_obj_t *s_toast;
static uint32_t s_toast_until;

static void toast(const char *t)
{
    if (!s_toast) {
        s_toast = lv_label_create(lv_layer_top());
        lv_obj_set_width(s_toast, 216);
        lv_label_set_long_mode(s_toast, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(s_toast, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x334155), 0);
        lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(s_toast, lv_color_hex(0xf1f5f9), 0);
        lv_obj_set_style_radius(s_toast, 10, 0);
        lv_obj_set_style_pad_all(s_toast, 10, 0);
        lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -64);
    }
    lv_label_set_text(s_toast, t);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_toast);
    s_toast_until = hb_time_uptime_ms() + 2500;
}

static void toast_tick(uint32_t now)
{
    if (s_toast && !lv_obj_has_flag(s_toast, LV_OBJ_FLAG_HIDDEN) && (int32_t)(now - s_toast_until) >= 0)
        lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
}

/* Feedback right after songs were handed to the download queue. */
static void toast_dl_added(int n, int total)
{
    char buf[128];
    if (n < 0) { toast("下载启动失败"); return; }
    if (n == 0) { toast(total > 1 ? "这些歌曲都已下载或已在下载队列中" : "已在下载队列中"); return; }
    if (total == 1 && s_ps.song_id && s_ps.state != NCM_PLAY_STOPPED && s_ps.buffered_pct < 100) {
        toast("已加入下载\n正在在线播放的这首会随播放一起保存，不用重新下载");
        return;
    }
    ncm_dl_status_t st;
    s_api->dl_status(&st);
    int k = total > 1 ? snprintf(buf, sizeof buf, "已加入下载队列 %d 首", n)
                      : snprintf(buf, sizeof buf, "已加入下载队列");
    if (total == 1 && s_ps.song_id && st.current_id == s_ps.song_id)
        snprintf(buf + k, sizeof buf - (size_t)k, "\n正在下载，可在首页“下载管理”查看进度");
    else if (st.pending > n)
        snprintf(buf + k, sizeof buf - (size_t)k, "\n前面还有 %d 首，可在首页“下载管理”查看", (int)st.pending - n);
    else
        snprintf(buf + k, sizeof buf - (size_t)k, "\n可在首页“下载管理”查看进度");
    toast(buf);
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *ud, uint32_t color)
{
    uint32_t bg = color, bg_pr = MD3_SURF_PRESSED, fg = C_TEXT, bd = 0;
    if (color == C_RED) {
        bg = MD3_TONAL_ACTIVE;
        bg_pr = 0x6A2E3D;
        fg = MD3_ON_TONAL;
        bd = 0x703444;
    } else if (color == 0x374151) {
        bg = MD3_SURF_HIGH;
        bg_pr = MD3_SURF_PRESSED;
        fg = C_TEXT;
    } else if (color == 0x262626) {
        bg = MD3_SURF_CONT;
        bg_pr = MD3_SURF_HIGH;
        fg = C_DIM;
    } else if (color == C_OK) {
        bg = MD3_OK_BG;
        bg_pr = 0x274C38;
        fg = C_OK;
    }
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_width(b, LV_PCT(100));
    lv_obj_set_height(b, 44);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg_pr), LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 16, 0);
    lv_obj_set_style_radius(b, 12, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, bd ? 1 : 0, 0);
    if (bd) lv_obj_set_style_border_color(b, lv_color_hex(bd), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_obj_center(l);
    return b;
}

/* ---- tap vs. scroll ----------------------------------------------------------
   A quick flick can reach LVGL as just "pressed here, released here" (the frame
   is slow while a long list redraws), and a touch that stops a momentum scroll is
   a press/release too; LVGL reports both as CLICKED. Rows only act on a tap that
   neither started during a scroll nor saw one, and did not move. */
static uint32_t s_last_scroll_ms, s_press_ms;
static lv_point_t s_press_pt;
static bool s_press_during_scroll;

static void on_list_scroll(lv_event_t *e) { (void)e; s_last_scroll_ms = hb_time_uptime_ms(); }

static void on_row_pressed(lv_event_t *e)
{
    (void)e;
    uint32_t now = hb_time_uptime_ms();
    s_press_ms = now;
    s_press_during_scroll = now - s_last_scroll_ms < 250;
    lv_indev_t *in = lv_indev_active();
    if (in) lv_indev_get_point(in, &s_press_pt);
}

static bool tap_ok(lv_event_t *e)
{
    (void)e;
    if (s_press_during_scroll) return false;
    if (s_last_scroll_ms >= s_press_ms) return false;           /* scrolled while held */
    lv_point_t p = s_press_pt;
    hb_touch_state_t t;
    if (hb_touch_mb_read(&t)) { p.x = t.x; p.y = t.y; }     /* true lift-off point */
    else {
        lv_indev_t *in = lv_indev_active();
        if (in) lv_indev_get_point(in, &p);
    }
    if (LV_ABS(p.x - s_press_pt.x) > 12 || LV_ABS(p.y - s_press_pt.y) > 12) return false;
    return true;
}

static lv_obj_t *list(void)
{
    lv_obj_t *l = lv_list_create(s_body);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_set_flex_grow(l, 1);
    lv_obj_set_style_bg_color(l, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_border_width(l, 0, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_obj_add_event_cb(l, on_list_scroll, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(l, on_list_scroll, LV_EVENT_SCROLL_BEGIN, NULL);
    return l;
}

/* Lightweight flat scrollable container (no lv_list theme overhead, smooth 60fps on Cortex-A8) */
static lv_obj_t *fast_list(void)
{
    lv_obj_t *l = lv_obj_create(s_body);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_set_flex_grow(l, 1);
    lv_obj_set_flex_flow(l, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_color(l, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(l, 14, 0);
    lv_obj_set_style_border_width(l, 0, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_obj_set_style_pad_row(l, 0, 0);
    lv_obj_set_scroll_dir(l, LV_DIR_VER);
    lv_obj_add_event_cb(l, on_list_scroll, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(l, on_list_scroll, LV_EVENT_SCROLL_BEGIN, NULL);
    return l;
}

/* Fixed-height non-flex row (zero nested flex layout -> drastically faster scrolling) */
static lv_obj_t *list_item(lv_obj_t *l, const char *main_text, const char *sub, lv_event_cb_t cb, intptr_t idx)
{
    bool has_sub = sub && *sub;
    lv_obj_t *b = lv_obj_create(l);
    lv_obj_set_size(b, LV_PCT(100), has_sub ? 50 : 38);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(MD3_SURF_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0x32272B), 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *t = lv_label_create(b);
    lv_label_set_text(t, main_text);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_size(t, 200, 22);
    lv_obj_set_style_text_color(t, lv_color_hex(C_TEXT), 0);
    lv_obj_align(t, has_sub ? LV_ALIGN_TOP_LEFT : LV_ALIGN_LEFT_MID, 10, has_sub ? 3 : 0);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);

    if (has_sub) {
        lv_obj_t *s = lv_label_create(b);
        lv_label_set_text(s, sub);
        lv_label_set_long_mode(s, LV_LABEL_LONG_DOT);
        lv_obj_set_size(s, 200, 22);
        lv_obj_set_style_text_color(s, lv_color_hex(C_DIM), 0);
        lv_obj_align(s, LV_ALIGN_TOP_LEFT, 10, 26);
        lv_obj_remove_flag(s, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_event_cb(b, on_row_pressed, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)idx);
    return b;
}

/* ---- navigation --------------------------------------------------------------- */

typedef enum { SC_HOME, SC_LOGIN, SC_PLAYLISTS, SC_TRACKS, SC_SEARCH, SC_NOW, SC_CACHE, SC_DOWNLOADS } screen_t;
static screen_t s_screen, s_stack[8];
static int s_depth;
static void show(screen_t sc);
static void build(screen_t sc);
static void dl_leave(void);
static void tr_leave(void);
static uint64_t s_tr_cached_pl;

static void go(screen_t sc)
{
    if (s_depth < 8) s_stack[s_depth++] = s_screen;
    show(sc);
}
static void on_back(lv_event_t *e) { (void)e; show(s_depth ? s_stack[--s_depth] : SC_HOME); }

static void show(screen_t sc)
{
    s_gen++;
    if (s_screen == SC_DOWNLOADS || sc == SC_DOWNLOADS) dl_leave();
    if (s_screen == SC_TRACKS || sc == SC_TRACKS) tr_leave();
    s_screen = sc;
    lrc_stop_anim();
    lv_obj_clean(s_body);
    s_np_dl = s_np_rep = NULL;
    s_np_idx = s_np_time_l = s_np_time_r = s_np_rep_lbl = s_np_dl_lbl = s_np_play_lbl = s_np_pause_box = NULL;
    s_np_like = s_np_like_img = NULL;
    s_art_stage = s_cov_box = s_cov_img = s_np_art_ring = s_np_art_core = s_np_art_note = s_lrc_panel = NULL;
    s_home_ava_box = s_home_ava = s_home_ava_ph = NULL;
    for (int i = 0; i < 5; i++) s_lrc_lbl[i] = NULL;
    if (sc != SC_NOW) cov_cancel_http();
    s_dl_status = NULL;
    s_dl_btns = NULL;
    if (sc == SC_HOME) s_depth = 0;
    if (s_depth) lv_obj_remove_flag(s_back, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_back, LV_OBJ_FLAG_HIDDEN);
    /* SC_NOW uses a full-bleed MD3E surface with its own seamless top bar */
    if (sc == SC_NOW) {
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_mini, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(s_body, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(s_body, lv_color_hex(MD3_SURFACE), 0);
        lv_obj_set_style_bg_grad_dir(s_body, LV_GRAD_DIR_NONE, 0);
        lv_obj_set_style_pad_all(s_body, 0, 0);
        lv_obj_set_style_pad_row(s_body, 0, 0);
    } else {
        lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_mini, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(s_body, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_grad_dir(s_body, LV_GRAD_DIR_NONE, 0);
        lv_obj_set_style_pad_all(s_body, 8, 0);
        lv_obj_set_style_pad_row(s_body, 8, 0);
    }
    lv_obj_set_scrollbar_mode(s_body, sc == SC_NOW ? LV_SCROLLBAR_MODE_OFF : LV_SCROLLBAR_MODE_AUTO);
    lv_obj_scroll_to_y(s_body, 0, LV_ANIM_OFF);
    build(sc);
}

/* ---- now playing helpers --------------------------------------------------- */

static void play_ids(int start)
{
    if (!s_api || s_nids <= 0) return;
    s_api->player_set_level(s_level);
    s_api->player_set_queue(s_ids, s_nids, start);
    go(SC_NOW);
}

static void artists(const char *song, char *out, size_t n)
{
    out[0] = 0;
    js_iter_t it;
    const char *a;
    js_arr_begin(&it, js_get(song, "ar"));
    while ((a = js_arr_next(&it))) {
        size_t k = strlen(out);
        if (k && k + 3 < n) { strcat(out, " / "); k += 3; }
        if (k + 1 < n) js_str(js_get(a, "name"), out + k, n - k);
    }
}

/* Sub-line for a song row; downloaded songs get a marker. */
static void song_sub(uint64_t id, const char *ar, const char *al, char *out, size_t n)
{
    bool kept = s_api && s_api->dl_is_kept && s_api->dl_is_kept(id);
    snprintf(out, n, "%s%s%s%s", kept ? LV_SYMBOL_DOWNLOAD " " : "", ar, al[0] ? " - " : "", al);
}

/* Fill a list with songs from a JSON array (search results / playlist tracks). */
static lv_obj_t *s_song_list;
static void on_song(lv_event_t *e) { if (tap_ok(e)) play_ids((int)(intptr_t)lv_event_get_user_data(e)); }

static int fill_songs(const char *arr)
{
    js_iter_t it;
    const char *s;
    s_tr_cached_pl = 0;
    s_nids = 0;
    js_arr_begin(&it, arr);
    while ((s = js_arr_next(&it)) && s_nids < MAX_ITEMS) {
        char name[128], ar[96], al[96], sub[200], pic[160] = "";
        js_str(js_get(s, "name"), name, sizeof name);
        artists(s, ar, sizeof ar);
        js_str(js_path(s, "al.name"), al, sizeof al);
        js_str(js_path(s, "al.picUrl"), pic, sizeof pic);
        s_ids[s_nids] = (uint64_t)js_int(js_get(s, "id"), 0);
        if (s_ids[s_nids] && pic[0]) pic_cache_put(s_ids[s_nids], pic);
        song_sub(s_ids[s_nids], ar, al, sub, sizeof sub);
        list_item(s_song_list, name, sub, on_song, s_nids);
        s_nids++;
    }
    return s_nids;
}

/* ---- HOME -------------------------------------------------------------------- */

static lv_obj_t *s_home_status;
static int s_home_bt = -1;        /* NN_BT_* the home screen was built for */

static const char *bt_offline_text(const nn_bt_status_t *bt)
{
    switch (bt->state) {
    case NN_BT_STARTING: case NN_BT_CONNECTING: case NN_BT_CONNECTED: return "正在连接手机的蓝牙网络…";
    case NN_BT_ERROR: return "蓝牙不可用：请先在 iPod 设置中打开蓝牙";
    default: return "未联网：请先在 BT PAN 中连接手机热点";
    }
}

static void on_account(const char *body, int st, void *ud)
{
    (void)ud;
    if (!body) { lv_label_set_text_fmt(s_home_status, "账号信息获取失败 (%d)", st); return; }
    s_uid = (uint64_t)js_int(js_path(body, "profile.userId"), 0);
    if (!s_uid) s_uid = (uint64_t)js_int(js_path(body, "account.id"), 0);
    js_str(js_path(body, "profile.nickname"), s_nick, sizeof s_nick);
    char ava_url[256] = "";
    js_str(js_path(body, "profile.avatarUrl"), ava_url, sizeof ava_url);
    if (s_uid) {
        lv_label_set_text(s_home_status, s_nick[0] ? s_nick : "(无昵称)");
        if (s_home_ava_box) lv_obj_remove_flag(s_home_ava_box, LV_OBJ_FLAG_HIDDEN);
        if (ava_url[0]) ava_fetch_url(ava_url);
        ava_apply_ui();
        like_ensure_loaded();
    } else {
        if (s_home_ava_box) lv_obj_add_flag(s_home_ava_box, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_home_status, "登录已失效，请重新扫码");
    }
}

static void on_go_login(lv_event_t *e) { (void)e; go(SC_LOGIN); }
static void on_go_playlists(lv_event_t *e) { (void)e; go(SC_PLAYLISTS); }
static void on_go_search(lv_event_t *e) { (void)e; go(SC_SEARCH); }
static void on_go_now(lv_event_t *e) { (void)e; go(SC_NOW); }
static void on_go_cache(lv_event_t *e) { (void)e; go(SC_CACHE); }
static void on_go_downloads(lv_event_t *e) { (void)e; go(SC_DOWNLOADS); }
static int s_pl_n;   /* playlist cache size (defined with the cache below) */
static void on_logout(lv_event_t *e)
{
    (void)e;
    if (s_api) s_api->ncm_logout();
    ava_reset();
    like_reset_account();
    s_uid = 0;
    s_nick[0] = 0;
    s_pl_n = -1;
    s_tr_cached_pl = 0;
    show(SC_HOME);
}

static const char *const LEVELS[] = { "standard", "higher", "exhigh", "lossless", "hires" };
static const char *const LEVEL_NAMES = "标准 128k\n较高 192k\n极高 320k\n无损 FLAC\nHi-Res";
static void on_level(lv_event_t *e)
{
    uint32_t i = lv_dropdown_get_selected(lv_event_get_target(e));
    if (i < 5) {
        strlcpy(s_level, LEVELS[i], sizeof s_level);
        if (s_api) s_api->player_set_level(s_level);
    }
}

static void build_home(void)
{
    lv_label_set_text(s_title, "NetEazy");
    lv_obj_t *card = lv_obj_create(s_body);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(MD3_SURF_CONT), 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_hor(card, 12, 0);
    lv_obj_set_style_pad_ver(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(card, 10, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    /* Circular 36x36 NetEase user avatar (replaces "已登录:" text) */
    s_home_ava_box = lv_obj_create(card);
    lv_obj_set_size(s_home_ava_box, 36, 36);
    lv_obj_set_style_radius(s_home_ava_box, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_home_ava_box, lv_color_hex(MD3_TONAL_ACTIVE), 0);
    lv_obj_set_style_border_width(s_home_ava_box, 0, 0);
    lv_obj_set_style_pad_all(s_home_ava_box, 0, 0);
    lv_obj_remove_flag(s_home_ava_box, LV_OBJ_FLAG_SCROLLABLE);

    s_home_ava_ph = lv_label_create(s_home_ava_box);
    lv_label_set_text(s_home_ava_ph, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(s_home_ava_ph, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_home_ava_ph, lv_color_hex(MD3_ON_TONAL), 0);
    lv_obj_center(s_home_ava_ph);

    s_home_ava = lv_image_create(s_home_ava_box);
    lv_obj_set_size(s_home_ava, 36, 36);
    lv_obj_set_style_radius(s_home_ava, LV_RADIUS_CIRCLE, 0);
    lv_obj_center(s_home_ava);
    lv_obj_add_flag(s_home_ava, LV_OBJ_FLAG_HIDDEN);

    s_home_status = lv_label_create(card);
    lv_obj_set_flex_grow(s_home_status, 1);
    lv_obj_set_style_text_color(s_home_status, lv_color_hex(C_TEXT), 0);
    lv_label_set_long_mode(s_home_status, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_home_status, "");

    if (!s_api) {
        lv_obj_add_flag(s_home_ava_box, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_home_status, "NanoNCM 服务不可用");
        return;
    }
    nn_bt_status_t bt;
    s_api->net->bt_get_status(&bt);
    bool online = bt.state == NN_BT_ONLINE;
    bool logged = s_api->ncm_logged_in();
    s_home_bt = bt.state;
    if (!online) {
        lv_obj_add_flag(s_home_ava_box, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_home_status, bt_offline_text(&bt));
    } else if (!logged) {
        lv_obj_add_flag(s_home_ava_box, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_home_status, "未登录");
    } else if (s_uid) {
        ava_load_cache();
        lv_label_set_text(s_home_status, s_nick[0] ? s_nick : "(无昵称)");
        ava_apply_ui();
    } else {
        ava_load_cache();
        ava_apply_ui();
        lv_label_set_text(s_home_status, "正在获取账号信息...");
        request("/api/nuser/account/get", "{}", 1, on_account, NULL);
    }

    if (!logged) button(s_body, LV_SYMBOL_IMAGE "  扫码登录", on_go_login, NULL, C_RED);
    else button(s_body, LV_SYMBOL_LIST "  我的歌单", on_go_playlists, NULL, C_RED);
    button(s_body, LV_SYMBOL_EYE_OPEN "  搜索", on_go_search, NULL, 0x374151);
    button(s_body, LV_SYMBOL_DOWNLOAD "  下载管理", on_go_downloads, NULL, 0x374151);
    button(s_body, LV_SYMBOL_DRIVE "  缓存设置", on_go_cache, NULL, 0x374151);

    lv_obj_t *row = lv_obj_create(s_body);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_hor(row, 4, 0);
    lv_obj_set_style_pad_ver(row, 2, 0);
    lv_obj_t *ql = lv_label_create(row);
    lv_label_set_text(ql, "音质");
    lv_obj_set_style_text_color(ql, lv_color_hex(C_DIM), 0);
    lv_obj_t *dd = lv_dropdown_create(row);
    lv_dropdown_set_options_static(dd, LEVEL_NAMES);
    for (int i = 0; i < 5; i++) if (!strcmp(s_level, LEVELS[i])) lv_dropdown_set_selected(dd, (uint32_t)i);
    lv_obj_set_width(dd, 152);
    lv_obj_set_style_bg_color(dd, lv_color_hex(MD3_SURF_CONT), 0);
    lv_obj_set_style_border_color(dd, lv_color_hex(MD3_SURF_HIGH), 0);
    lv_obj_set_style_border_width(dd, 1, 0);
    lv_obj_set_style_radius(dd, 12, 0);
    lv_obj_set_style_text_color(dd, lv_color_hex(C_TEXT), 0);
    lv_obj_set_style_shadow_width(dd, 0, 0);
    lv_obj_add_event_cb(dd, on_level, LV_EVENT_VALUE_CHANGED, NULL);

    if (logged) button(s_body, "退出登录", on_logout, NULL, 0x262626);
}

/* ---- LOGIN (QR) -------------------------------------------------------------- */

#define QR_PX 200
static lv_obj_t *s_qr, *s_qr_status;
static uint32_t *s_qr_buf;

/* Render with qrcodegen into a plain XRGB8888 canvas: lv_qrcode's I1 canvas
   does not show through the NanoApps compositor. */
static bool qr_draw(const char *text)
{
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 10, qrcodegen_Mask_AUTO, true))
        return false;
    int n = qrcodegen_getSize(qr), quiet = 2, scale = QR_PX / (n + 2 * quiet);
    int off = (QR_PX - n * scale) / 2;
    for (int y = 0; y < QR_PX; y++)
        for (int x = 0; x < QR_PX; x++) {
            int mx = (x - off) / scale, my = (y - off) / scale;
            bool dark = x >= off && y >= off && mx < n && my < n && qrcodegen_getModule(qr, mx, my);
            s_qr_buf[y * QR_PX + x] = dark ? 0xff000000u : 0xffffffffu;
        }
    lv_obj_invalidate(s_qr);
    return true;
}
static char s_qr_key[64];
static uint32_t s_qr_next;

static void on_qr_check(const char *body, int st, void *ud);

static void on_qr_key(const char *body, int st, void *ud)
{
    (void)ud;
    if (!body || js_str(js_get(body, "unikey"), s_qr_key, sizeof s_qr_key) <= 0) {
        lv_label_set_text_fmt(s_qr_status, "获取二维码失败 (%d)", st);
        return;
    }
    char url[128];
    snprintf(url, sizeof url, "https://music.163.com/login?codekey=%s", s_qr_key);
    if (!qr_draw(url)) { lv_label_set_text(s_qr_status, "二维码生成失败"); return; }
    lv_label_set_text(s_qr_status, "请使用网易云音乐 App 扫码");
    s_qr_next = hb_time_uptime_ms() + 2000;
}

static void on_qr_check(const char *body, int st, void *ud)
{
    (void)ud;
    if (!body) { lv_label_set_text_fmt(s_qr_status, "网络错误 (%d)，重试中", st); s_qr_next = hb_time_uptime_ms() + 3000; return; }
    int code = (int)js_int(js_get(body, "code"), 0);
    char nick[64] = "";
    switch (code) {
    case 800: lv_label_set_text(s_qr_status, "二维码已过期，点刷新"); s_qr_key[0] = 0; return;
    case 801: lv_label_set_text(s_qr_status, "等待扫码..."); break;
    case 802:
        js_str(js_get(body, "nickname"), nick, sizeof nick);
        lv_label_set_text_fmt(s_qr_status, "%s 已扫码，请在手机上确认", nick);
        break;
    case 803:
        lv_label_set_text(s_qr_status, "登录成功");
        like_reset_account();
        s_uid = 0;
        show(SC_HOME);
        return;
    default:
        lv_label_set_text_fmt(s_qr_status, "状态 %d", code);
        break;
    }
    s_qr_next = hb_time_uptime_ms() + 2000;
}

static void qr_refresh(void)
{
    s_qr_key[0] = 0;
    s_qr_next = 0;
    lv_label_set_text(s_qr_status, "正在获取二维码...");
    request("/api/login/qrcode/unikey", "{\"type\":3}", 0, on_qr_key, NULL);
}
static void on_qr_refresh(lv_event_t *e) { (void)e; qr_refresh(); }

static void qr_tick(void)
{
    if (s_screen != SC_LOGIN || !s_qr_key[0] || !s_qr_next || hb_time_uptime_ms() < s_qr_next) return;
    s_qr_next = 0;
    char json[128];
    snprintf(json, sizeof json, "{\"key\":\"%s\",\"type\":3}", s_qr_key);
    request("/api/login/qrcode/client/login", json, 0, on_qr_check, NULL);
}

static void build_login(void)
{
    lv_label_set_text(s_title, "扫码登录");
    lv_obj_set_flex_align(s_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (!s_qr_buf) s_qr_buf = malloc(QR_PX * QR_PX * 4);
    if (!s_qr_buf) { label(s_body, "内存不足", C_TEXT); return; }
    for (int i = 0; i < QR_PX * QR_PX; i++) s_qr_buf[i] = 0xffffffffu;
    s_qr = lv_canvas_create(s_body);
    lv_canvas_set_buffer(s_qr, s_qr_buf, QR_PX, QR_PX, LV_COLOR_FORMAT_XRGB8888);
    s_qr_status = label(s_body, "", C_TEXT);
    lv_obj_set_style_text_align(s_qr_status, LV_TEXT_ALIGN_CENTER, 0);
    button(s_body, LV_SYMBOL_REFRESH "  刷新", on_qr_refresh, NULL, 0x374151);
    qr_refresh();
}

/* ---- PLAYLISTS -------------------------------------------------------------- */

static lv_obj_t *s_pl_list, *s_pl_status;
static uint64_t s_pl_ids[200];
static char s_pl_name[96];
static uint64_t s_open_pl;

static void on_playlist(lv_event_t *e)
{
    if (!tap_ok(e)) return;
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    s_open_pl = s_pl_ids[i];
    lv_obj_t *b = lv_event_get_target(e);
    lv_obj_t *t = lv_obj_get_child(b, 0);
    strlcpy(s_pl_name, t ? lv_label_get_text(t) : "", sizeof s_pl_name);
    go(SC_TRACKS);
}

/* cached so going back from a playlist does not refetch (and re-allocate) the list */
static char s_pl_names[200][64];
static int s_pl_counts[200], s_pl_n = -1;
static uint64_t s_pl_uid;

static void pl_fill(void)
{
    for (int i = 0; i < s_pl_n; i++) {
        char sub[32];
        snprintf(sub, sizeof sub, "%d 首", s_pl_counts[i]);
        list_item(s_pl_list, s_pl_names[i], sub, on_playlist, i);
    }
    lv_label_set_text_fmt(s_pl_status, "%d 个歌单", s_pl_n);
}

static void on_playlists(const char *body, int st, void *ud)
{
    (void)ud;
    if (!body) { lv_label_set_text_fmt(s_pl_status, "加载失败 (%d)", st); return; }
    js_iter_t it;
    const char *p;
    int n = 0;
    js_arr_begin(&it, js_get(body, "playlist"));
    while ((p = js_arr_next(&it)) && n < 200) {
        js_str(js_get(p, "name"), s_pl_names[n], sizeof s_pl_names[n]);
        s_pl_counts[n] = (int)js_int(js_get(p, "trackCount"), 0);
        s_pl_ids[n] = (uint64_t)js_int(js_get(p, "id"), 0);
        n++;
    }
    s_pl_n = n;
    s_pl_uid = s_uid;
    pl_fill();
}

static void load_user_playlists(void)
{
    char json[128];
    snprintf(json, sizeof json, "{\"uid\":%llu,\"limit\":200,\"offset\":0,\"includeVideo\":true}",
             (unsigned long long)s_uid);
    request("/api/user/playlist", json, 1, on_playlists, NULL);
}

static void on_pl_account(const char *body, int st, void *ud)
{
    on_account(body, st, ud);
    if (s_uid) {
        lv_label_set_text(s_pl_status, "加载中...");
        load_user_playlists();
    }
}

static void build_playlists(void)
{
    lv_label_set_text(s_title, "我的歌单");
    s_pl_status = label(s_body, "加载中...", C_DIM);
    s_pl_list = fast_list();
    s_home_status = s_pl_status;
    if (s_uid && s_pl_n >= 0 && s_pl_uid == s_uid) pl_fill();
    else if (s_uid) load_user_playlists();
    else request("/api/nuser/account/get", "{}", 1, on_pl_account, NULL);
}

/* ---- TRACKS (Fast 20-song paginated pool + O(N) JSON + in-memory cache) -------- */

#define TR_CACHE_MAX 160

typedef struct { lv_obj_t *row, *title, *sub; int song_idx; } tr_row_t;
typedef struct { uint64_t id; char name[64]; char sub[96]; } tr_cache_t;

static lv_obj_t  *s_tr_status, *s_tr_pager, *s_tr_prev, *s_tr_next, *s_tr_page_lbl, *s_tr_foot_next;
static tr_row_t   s_tr_rows[TR_PAGE];
static int        s_tr_row_cnt;
static tr_cache_t s_tr_cache[TR_CACHE_MAX];
static int        s_tr_cache_wr;
static int        s_tr_total;      /* trackCount reported by the server */
static int        s_tr_page;       /* 0-based current page */
static uint32_t   s_tr_req_seq;    /* guards against stale responses on fast page taps */

static void tr_show_page(int page);

static void tr_leave(void)
{
    s_tr_status = s_tr_pager = s_tr_prev = s_tr_next = s_tr_page_lbl = s_tr_foot_next = NULL;
    s_tr_row_cnt = 0;
    s_tr_req_seq++;
}

static const tr_cache_t *tr_cache_get(uint64_t id)
{
    for (int i = 0; i < TR_CACHE_MAX; i++)
        if (s_tr_cache[i].id == id) return &s_tr_cache[i];
    return NULL;
}

static void tr_cache_put(uint64_t id, const char *name, const char *sub)
{
    if (!id) return;
    for (int i = 0; i < TR_CACHE_MAX; i++) {
        if (s_tr_cache[i].id == id) {
            strlcpy(s_tr_cache[i].name, name, sizeof s_tr_cache[i].name);
            strlcpy(s_tr_cache[i].sub, sub, sizeof s_tr_cache[i].sub);
            return;
        }
    }
    int slot = s_tr_cache_wr++ % TR_CACHE_MAX;
    s_tr_cache[slot].id = id;
    strlcpy(s_tr_cache[slot].name, name, sizeof s_tr_cache[slot].name);
    strlcpy(s_tr_cache[slot].sub, sub, sizeof s_tr_cache[slot].sub);
}

static int tr_total_pages(void)
{
    return s_nids > 0 ? (s_nids + TR_PAGE - 1) / TR_PAGE : 1;
}

static void tr_update_chrome(bool loading)
{
    int pages = tr_total_pages();
    if (s_tr_status) {
        if (loading) {
            lv_label_set_text_fmt(s_tr_status, "正在加载第 %d / %d 页...", s_tr_page + 1, pages);
        } else if (s_tr_total > s_nids) {
            lv_label_set_text_fmt(s_tr_status, "共 %d 首（显示前 %d 首）", s_tr_total, s_nids);
        } else {
            lv_label_set_text_fmt(s_tr_status, "共 %d 首", s_nids);
        }
    }
    if (s_tr_pager) {
        if (pages > 1) lv_obj_remove_flag(s_tr_pager, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_tr_pager, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_tr_page_lbl) {
        lv_label_set_text_fmt(s_tr_page_lbl, "%d / %d 页", s_tr_page + 1, pages);
    }
    if (s_tr_prev) {
        bool en = s_tr_page > 0;
        lv_obj_set_style_bg_color(s_tr_prev, lv_color_hex(en ? MD3_SURF_HIGH : MD3_SURF_CONT), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_tr_prev, 0), lv_color_hex(en ? C_TEXT : 0x6E5D61), 0);
    }
    if (s_tr_next) {
        bool en = (s_tr_page + 1) < pages;
        lv_obj_set_style_bg_color(s_tr_next, lv_color_hex(en ? MD3_TONAL_ACTIVE : MD3_SURF_CONT), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_tr_next, 0), lv_color_hex(en ? MD3_ON_TONAL : 0x6E5D61), 0);
    }
    if (s_tr_foot_next) {
        if (!loading && (s_tr_page + 1) < pages) lv_obj_remove_flag(s_tr_foot_next, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_tr_foot_next, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_tr_row(lv_event_t *e)
{
    if (!tap_ok(e)) return;
    int slot = (int)(intptr_t)lv_event_get_user_data(e);
    if (slot >= 0 && slot < s_tr_row_cnt && s_tr_rows[slot].song_idx >= 0 && s_tr_rows[slot].song_idx < s_nids)
        play_ids(s_tr_rows[slot].song_idx);
}

static void on_tr_prev(lv_event_t *e)
{
    (void)e;
    if (s_tr_page > 0) tr_show_page(s_tr_page - 1);
}

static void on_tr_next(lv_event_t *e)
{
    (void)e;
    if (s_tr_page + 1 < tr_total_pages()) tr_show_page(s_tr_page + 1);
}

static void on_tr_foot_next(lv_event_t *e)
{
    if (tap_ok(e) && s_tr_page + 1 < tr_total_pages()) tr_show_page(s_tr_page + 1);
}

/* Allocate the 20 reusable flat rows ONCE per SC_TRACKS entry (zero widget churn on page flip!) */
static void tr_ensure_pool(int need)
{
    if (!s_song_list) return;
    if (need > TR_PAGE) need = TR_PAGE;
    while (s_tr_row_cnt < need) {
        int i = s_tr_row_cnt++;
        lv_obj_t *b = list_item(s_song_list, "", " ", on_tr_row, i);
        s_tr_rows[i].row = b;
        s_tr_rows[i].title = lv_obj_get_child(b, 0);
        s_tr_rows[i].sub = lv_obj_get_child(b, 1);
        s_tr_rows[i].song_idx = -1;
    }
    if (!s_tr_foot_next) {
        s_tr_foot_next = list_item(s_song_list, "下一页  " LV_SYMBOL_RIGHT, NULL, on_tr_foot_next, 0);
        lv_obj_t *lbl = lv_obj_get_child(s_tr_foot_next, 0);
        if (lbl) {
            lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(lbl, lv_color_hex(MD3_PRIMARY), 0);
            lv_obj_center(lbl);
        }
        lv_obj_add_flag(s_tr_foot_next, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_move_to_index(s_tr_foot_next, -1);
    }
}

static void tr_render_from_cache(void)
{
    int start = s_tr_page * TR_PAGE;
    int want = s_nids - start;
    if (want > TR_PAGE) want = TR_PAGE;
    if (want < 0) want = 0;
    tr_ensure_pool(want);
    for (int i = 0; i < s_tr_row_cnt; i++) {
        if (i < want) {
            int gidx = start + i;
            s_tr_rows[i].song_idx = gidx;
            const tr_cache_t *c = tr_cache_get(s_ids[gidx]);
            char num_title[80];
            snprintf(num_title, sizeof num_title, "%d. %s", gidx + 1, c ? c->name : "...");
            set_text(s_tr_rows[i].title, num_title);
            set_text(s_tr_rows[i].sub, c ? c->sub : "加载中...");
            lv_obj_remove_flag(s_tr_rows[i].row, LV_OBJ_FLAG_HIDDEN);
        } else {
            s_tr_rows[i].song_idx = -1;
            lv_obj_add_flag(s_tr_rows[i].row, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_song_list) lv_obj_scroll_to_y(s_song_list, 0, LV_ANIM_OFF);
}

/* Single-pass O(N) JSON parse into cache -> zero UI stutter! */
static void on_tr_page(const char *body, int st, void *ud)
{
    uint32_t seq = (uint32_t)(uintptr_t)ud;
    if (seq != s_tr_req_seq || s_screen != SC_TRACKS) return;
    if (!body) {
        if (s_tr_status) lv_label_set_text_fmt(s_tr_status, "加载失败 (%d)，点翻页重试", st);
        return;
    }
    int start = s_tr_page * TR_PAGE;
    int want = s_nids - start;
    if (want > TR_PAGE) want = TR_PAGE;
    bool got[TR_PAGE];
    memset(got, 0, sizeof got);

    const char *songs = js_get(body, "songs");
    js_iter_t it;
    const char *sg;
    js_arr_begin(&it, songs);
    while ((sg = js_arr_next(&it))) {
        uint64_t sid = (uint64_t)js_int(js_get(sg, "id"), 0);
        if (!sid) continue;
        for (int k = 0; k < want; k++) {
            if (s_ids[start + k] == sid && !got[k]) {
                char name[64], ar[64], al[64], sub[96], pic[160] = "";
                js_str(js_get(sg, "name"), name, sizeof name);
                artists(sg, ar, sizeof ar);
                js_str(js_path(sg, "al.name"), al, sizeof al);
                js_str(js_path(sg, "al.picUrl"), pic, sizeof pic);
                if (pic[0]) pic_cache_put(sid, pic);
                song_sub(sid, ar, al, sub, sizeof sub);
                tr_cache_put(sid, name, sub);
                got[k] = true;
                break;
            }
        }
    }
    tr_render_from_cache();
    tr_update_chrome(false);
}

static void tr_show_page(int page)
{
    int pages = tr_total_pages();
    if (page < 0) page = 0;
    if (page >= pages) page = pages - 1;
    s_tr_page = page;
    s_tr_req_seq++;

    int start = s_tr_page * TR_PAGE;
    int want = s_nids - start;
    if (want > TR_PAGE) want = TR_PAGE;
    if (want <= 0) return;

    /* Check if all songs on this page are already cached -> 0ms instant flip! */
    uint64_t miss[TR_PAGE];
    int nmiss = 0;
    for (int i = 0; i < want; i++) {
        if (!tr_cache_get(s_ids[start + i])) miss[nmiss++] = s_ids[start + i];
    }
    if (nmiss == 0) {
        tr_render_from_cache();
        tr_update_chrome(false);
        return;
    }

    tr_update_chrome(true);
    char *json = malloc((size_t)nmiss * 32 + 16);
    if (!json) return;
    size_t k = (size_t)sprintf(json, "{\"c\":\"[");
    for (int i = 0; i < nmiss; i++)
        k += (size_t)sprintf(json + k, "%s{\\\"id\\\":%llu}", i ? "," : "",
                             (unsigned long long)miss[i]);
    strcpy(json + k, "]\"}");
    if (!request("/api/v3/song/detail", json, 0, on_tr_page, (void *)(uintptr_t)s_tr_req_seq))
        lv_label_set_text(s_tr_status, "请求队列已满，稍后再试");
    free(json);
}

static void on_tracks(const char *body, int st, void *ud)
{
    (void)ud;
    if (!body) { lv_label_set_text_fmt(s_tr_status, "加载失败 (%d)", st); return; }
    js_iter_t it;
    const char *t;
    s_nids = 0;
    js_arr_begin(&it, js_path(body, "playlist.trackIds"));
    while ((t = js_arr_next(&it)) && s_nids < MAX_IDS)
        s_ids[s_nids++] = (uint64_t)js_int(js_get(t, "id"), 0);
    s_tr_total = (int)js_int(js_path(body, "playlist.trackCount"), s_nids);
    s_tr_cached_pl = s_open_pl;
    s_tr_page = 0;
    if (!s_nids) { lv_label_set_text(s_tr_status, "歌单是空的"); return; }
    tr_show_page(0);
}

static void on_play_all(lv_event_t *e) { (void)e; play_ids(0); }

static lv_obj_t *btn_row(void)
{
    lv_obj_t *row = lv_obj_create(s_body);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}
static lv_obj_t *row_button(lv_obj_t *row, const char *text, lv_event_cb_t cb, uint32_t color)
{
    lv_obj_t *b = button(row, text, cb, NULL, color);
    lv_obj_set_width(b, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(b, 1);
    return b;
}

static void on_dl_all(lv_event_t *e)
{
    (void)e;
    if (!s_api || !s_api->dl_add || s_nids <= 0) return;
    int n = s_api->dl_add(s_ids, s_nids);
    if (n > 0) lv_label_set_text_fmt(s_tr_status, "已加入下载队列 %d 首（首页“下载管理”查看进度）", n);
    else lv_label_set_text(s_tr_status, n == 0 ? "全部已下载或已在队列中" : "下载启动失败");
    toast_dl_added(n, s_nids);
}

static lv_obj_t *pager_btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 68, 28);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_radius(b, 10, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, lv_color_hex(MD3_SURF_HIGH), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(MD3_SURF_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_ext_click_area(b, 4);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
    lv_obj_center(l);
    return b;
}

static void build_tracks(void)
{
    lv_label_set_text(s_title, s_pl_name);
    s_tr_status = label(s_body, "加载中...", C_DIM);
    lv_obj_t *row = btn_row();
    lv_obj_t *bp = row_button(row, LV_SYMBOL_PLAY " 播放全部", on_play_all, C_RED);
    lv_obj_t *bd = row_button(row, LV_SYMBOL_DOWNLOAD " 下载全部", on_dl_all, 0x374151);
    lv_obj_set_height(bp, 38);
    lv_obj_set_height(bd, 38);

    /* Sleek MD3E pager bar (auto-hidden for small playlists <= 20 tracks) */
    s_tr_pager = lv_obj_create(s_body);
    lv_obj_set_size(s_tr_pager, LV_PCT(100), 30);
    lv_obj_set_flex_flow(s_tr_pager, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_tr_pager, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(s_tr_pager, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_tr_pager, 0, 0);
    lv_obj_set_style_pad_all(s_tr_pager, 0, 0);
    lv_obj_remove_flag(s_tr_pager, LV_OBJ_FLAG_SCROLLABLE);
    s_tr_prev = pager_btn(s_tr_pager, LV_SYMBOL_LEFT " 上页", on_tr_prev);
    s_tr_page_lbl = lv_label_create(s_tr_pager);
    lv_label_set_text(s_tr_page_lbl, "1 / 1 页");
    lv_obj_set_style_text_color(s_tr_page_lbl, lv_color_hex(C_DIM), 0);
    s_tr_next = pager_btn(s_tr_pager, "下页 " LV_SYMBOL_RIGHT, on_tr_next);
    lv_obj_add_flag(s_tr_pager, LV_OBJ_FLAG_HIDDEN);

    s_song_list = fast_list();
    s_tr_row_cnt = 0;
    s_tr_foot_next = NULL;

    /* Returning from Now Playing to the same playlist: restore exact page in 0ms! */
    if (s_tr_cached_pl && s_tr_cached_pl == s_open_pl && s_nids > 0) {
        tr_show_page(s_tr_page);
        return;
    }

    s_nids = s_tr_total = s_tr_page = 0;
    s_tr_cached_pl = 0;
    char json[96];
    /* n=0: only trackIds (small); details come 20 at a time */
    snprintf(json, sizeof json, "{\"id\":%llu,\"n\":0,\"s\":8}", (unsigned long long)s_open_pl);
    request("/api/v6/playlist/detail", json, 0, on_tracks, NULL);
}

/* ---- SEARCH ------------------------------------------------------------------- */

static lv_obj_t *s_ta, *s_kb, *s_ime, *s_sr_status;
static bool s_k9;

static void on_search_result(const char *body, int st, void *ud)
{
    (void)ud;
    if (!body) { lv_label_set_text_fmt(s_sr_status, "搜索失败 (%d)", st); return; }
    lv_obj_clean(s_song_list);
    int n = fill_songs(js_path(body, "result.songs"));
    lv_label_set_text_fmt(s_sr_status, "%d 条结果（共 %d）", n, (int)js_int(js_path(body, "result.songCount"), 0));
}

static void do_search(void)
{
    const char *q = lv_textarea_get_text(s_ta);
    if (!q || !*q) return;
    char json[512];
    char esc[300];
    size_t k = 0;
    for (const char *p = q; *p && k < sizeof esc - 3; p++) {
        if (*p == '"' || *p == '\\') esc[k++] = '\\';
        esc[k++] = *p;
    }
    esc[k] = 0;
    snprintf(json, sizeof json, "{\"s\":\"%s\",\"type\":1,\"limit\":30,\"offset\":0,\"total\":true}", esc);
    lv_label_set_text(s_sr_status, "搜索中...");
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(lv_ime_pinyin_get_cand_panel(s_ime), LV_OBJ_FLAG_HIDDEN);
    request("/api/cloudsearch/pc", json, 0, on_search_result, NULL);
}

static void on_kb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_READY) do_search();
    else if (c == LV_EVENT_CANCEL) lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}
static void on_ta_focus(lv_event_t *e) { (void)e; lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_HIDDEN); }
static void on_go(lv_event_t *e) { (void)e; do_search(); }
static void on_k9(lv_event_t *e)
{
    s_k9 = !s_k9;
    lv_ime_pinyin_set_mode(s_ime, s_k9 ? LV_IME_PINYIN_MODE_K9 : LV_IME_PINYIN_MODE_K26);
    lv_label_set_text(lv_obj_get_child(lv_event_get_target(e), 0), s_k9 ? "26键" : "九键");
    lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

static void build_search(void)
{
    lv_label_set_text(s_title, "搜索");
    lv_obj_t *row = lv_obj_create(s_body);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 4, 0);
    s_ta = lv_textarea_create(row);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_placeholder_text(s_ta, "歌名 / 歌手");
    lv_obj_set_flex_grow(s_ta, 1);
    lv_obj_add_event_cb(s_ta, on_ta_focus, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(s_ta, on_ta_focus, LV_EVENT_CLICKED, NULL);
    lv_obj_t *k9 = lv_button_create(row);
    lv_obj_set_size(k9, 52, 40);
    lv_obj_add_event_cb(k9, on_k9, LV_EVENT_CLICKED, NULL);
    lv_obj_t *kl = lv_label_create(k9);
    lv_label_set_text(kl, s_k9 ? "26键" : "九键");
    lv_obj_center(kl);
    lv_obj_t *go_b = lv_button_create(row);
    lv_obj_set_size(go_b, 40, 40);
    lv_obj_set_style_bg_color(go_b, lv_color_hex(C_RED), 0);
    lv_obj_add_event_cb(go_b, on_go, LV_EVENT_CLICKED, NULL);
    lv_obj_t *gl = lv_label_create(go_b);
    lv_label_set_text(gl, LV_SYMBOL_RIGHT);
    lv_obj_center(gl);

    s_sr_status = label(s_body, "", C_DIM);
    s_song_list = fast_list();
    s_nids = 0;

    /* keyboard + pinyin IME live on the top layer so they float over the list */
    s_kb = lv_keyboard_create(lv_layer_top());
    lv_obj_set_size(s_kb, LV_PCT(100), 200);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb, s_ta);
    lv_obj_add_event_cb(s_kb, on_kb, LV_EVENT_ALL, NULL);
    s_ime = lv_ime_pinyin_create(lv_layer_top());
    lv_ime_pinyin_set_keyboard(s_ime, s_kb);
    lv_ime_pinyin_set_mode(s_ime, s_k9 ? LV_IME_PINYIN_MODE_K9 : LV_IME_PINYIN_MODE_K26);
    lv_obj_t *cand = lv_ime_pinyin_get_cand_panel(s_ime);
    lv_obj_set_size(cand, LV_PCT(100), 36);
    lv_obj_align_to(cand, s_kb, LV_ALIGN_OUT_TOP_MID, 0, 0);
    lv_obj_set_style_text_font(cand, s_font, 0);
}

/* The search screen's floating widgets are not children of s_body. */
static void drop_floating(void)
{
    if (s_ime) { lv_obj_delete(s_ime); s_ime = NULL; }
    if (s_kb) { lv_obj_delete(s_kb); s_kb = NULL; }
}

/* ---- CACHE ------------------------------------------------------------------ */

static const uint32_t CACHE_MB[] = { 0, 256, 512, 1024, 2048, 4096 };
static const char *const CACHE_NAMES = "关闭\n256 MB\n512 MB\n1 GB\n2 GB\n4 GB";
static lv_obj_t *s_cache_info;

static void cache_refresh(void)
{
    uint32_t limit = 0, used = 0;
    int songs = 0;
    s_api->cache_info(&limit, &used, &songs);
    if (!limit) lv_label_set_text(s_cache_info, "缓存已关闭：每次播放都从网络加载");
    else lv_label_set_text_fmt(s_cache_info, "已缓存 %d 首，占用 %lu MB / %lu MB\n"
                               "完整播完的歌曲会存到本机，再次播放无需联网；"
                               "超出上限时自动删除最久未播放的歌曲。",
                               songs, (unsigned long)used, (unsigned long)limit);
}

static void on_cache_limit(lv_event_t *e)
{
    uint32_t i = lv_dropdown_get_selected(lv_event_get_target(e));
    if (i < sizeof CACHE_MB / sizeof CACHE_MB[0]) s_api->cache_set_limit(CACHE_MB[i]);
    cache_refresh();
}

static void on_cache_clear(lv_event_t *e)
{
    (void)e;
    s_api->cache_clear();
    cache_refresh();
}

static void build_cache(void)
{
    lv_label_set_text(s_title, "缓存设置");
    if (!s_api || !s_api->cache_info) { label(s_body, "服务版本过旧", C_TEXT); return; }
    lv_obj_t *row = lv_obj_create(s_body);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_t *l = lv_label_create(row);
    lv_label_set_text(l, "缓存上限");
    lv_obj_t *dd = lv_dropdown_create(row);
    lv_dropdown_set_options_static(dd, CACHE_NAMES);
    uint32_t limit = 0;
    s_api->cache_info(&limit, NULL, NULL);
    for (uint32_t i = 0; i < sizeof CACHE_MB / sizeof CACHE_MB[0]; i++)
        if (CACHE_MB[i] == limit) lv_dropdown_set_selected(dd, i);
    lv_obj_set_width(dd, 120);
    lv_obj_add_event_cb(dd, on_cache_limit, LV_EVENT_VALUE_CHANGED, NULL);
    s_cache_info = label(s_body, "", C_DIM);
    button(s_body, LV_SYMBOL_TRASH "  清空缓存", on_cache_clear, NULL, 0x262626);
    cache_refresh();
}

/* ---- ALBUM COVER ART (TJpgDec 156x156 true-color RGB888 + /Data/NetEase/covers cache) ---- */

#define COVER_SZ  156
#define COVER_DIR NANONCM_DATA_DIR "/covers"

/* LVGL's tjpgd.c outputs B,G,R bytes, matching LV_COLOR_FORMAT_RGB888 natively (full 24-bit color) */
static uint8_t s_cov_px[COVER_SZ * COVER_SZ * 3];
static uint8_t s_cov_work[6144];
static lv_image_dsc_t s_cov_dsc = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_RGB888,
        .w = COVER_SZ,
        .h = COVER_SZ,
        .stride = COVER_SZ * 3,
    },
    .data_size = sizeof(s_cov_px),
    .data = s_cov_px,
};

#define PIC_CACHE_MAX 160
typedef struct { uint64_t id; char url[160]; } pic_cache_t;
static pic_cache_t s_pic_cache[PIC_CACHE_MAX];
static int         s_pic_cache_wr;

static void pic_cache_put(uint64_t id, const char *url)
{
    if (!id || !url || !*url) return;
    for (int i = 0; i < PIC_CACHE_MAX; i++) {
        if (s_pic_cache[i].id == id) {
            strlcpy(s_pic_cache[i].url, url, sizeof s_pic_cache[i].url);
            return;
        }
    }
    int slot = s_pic_cache_wr++ % PIC_CACHE_MAX;
    s_pic_cache[slot].id = id;
    strlcpy(s_pic_cache[slot].url, url, sizeof s_pic_cache[slot].url);
}

static const char *pic_cache_get(uint64_t id)
{
    if (!id) return NULL;
    for (int i = 0; i < PIC_CACHE_MAX; i++) {
        if (s_pic_cache[i].id == id && s_pic_cache[i].url[0]) return s_pic_cache[i].url;
    }
    return NULL;
}

static uint64_t s_cov_loaded_id;
static uint64_t s_cov_want_id;
static int      s_cov_http_req;
static bool     s_cov_detail_busy;
static uint8_t  s_cov_retries;
static uint32_t s_cov_retry_ms;
static char     s_cov_pic_url[256];

/* ---- LIVE SYNCED LYRICS (YRC per-word vocal sync + LRC fallback + zero-jitter pre-wrap) ---- */

#define LRC_DIR       NANONCM_DATA_DIR "/lyrics"
#define LRC_MAX_LINES 180
#define LRC_MAX_WORDS 2400
#define LRC_BUF_SIZE  16384
#define LRC_RAW_MAX   32768

typedef struct { uint32_t ms; uint16_t off; uint16_t w_start; uint16_t w_count; } lrc_line_t;
typedef struct { uint32_t ms; uint16_t dur; uint16_t byte_end; } yrc_word_t;
typedef enum { LRC_IDLE, LRC_LOADING, LRC_READY, LRC_NONE } lrc_state_t;

static lrc_line_t  s_lrc_lines[LRC_MAX_LINES];
static yrc_word_t  s_yrc_words[LRC_MAX_WORDS];
static char        s_lrc_buf[LRC_BUF_SIZE];
static int         s_lrc_n;
static int         s_yrc_wn;
static bool        s_lrc_has_yrc;
static lrc_state_t s_lrc_state;
static uint64_t    s_lrc_loaded_id;
static uint64_t    s_lrc_want_id;
static int         s_lrc_cur_idx  = -2;
static uint32_t    s_lrc_cur_sig;
static int         s_lrc_wrap_byte;  /* locked Line 1 -> Line 2 byte split (0 = single line) */
static int         s_lrc_l2_end;     /* locked Line 2 end byte (prevents horizontal clipping on 3-line lyrics) */
static bool        s_lrc_dirty = true;
static bool        s_lrc_mode;       /* false = album cover, true = live lyrics */
static int32_t     s_lrc_fade;       /* 0 = full cover, 255 = full lyrics */
static int32_t     s_lrc_scroll;     /* 255 -> 0 during smooth lyric line-switch glide */
static int8_t      s_lrc_scroll_dir; /* +1 = forward glide up, -1 = backward glide down, 0 = jump settle */

static const uint8_t LRC_LINE_OPA[5] = { 62, 138, 255, 138, 62 };

#define LRC_GRAD_MAX 12
static const char *const LRC_GRAD_HEX[LRC_GRAD_MAX + 1] = {
    "B09FA3", "B79EA2", "BD9DA2", "C49BA1", "CA9AA1", "D199A0",
    "D897A0", "DE969F", "E5959E", "EB939E", "F2929D", "F8909D", "FF8F9C"
};

/* Unified visual updater for the 5 lyric lines: combines stage fade + line-switch glide & opa choreography */
static void lrc_apply_lines_visual(void)
{
    if (s_screen != SC_NOW || !s_lrc_panel) return;
    int32_t lrc_opa = (s_lrc_fade > 127) ? ((s_lrc_fade - 128) * 255 / 127) : 0;
    if (lrc_opa <= 6) {
        lv_obj_add_flag(s_lrc_panel, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_lrc_panel, LV_OBJ_FLAG_HIDDEN);

    int32_t p = s_lrc_scroll;
    if (p < 0) p = 0;
    if (p > 255) p = 255;

    int32_t dy = 0;
    if (p > 0) {
        if (s_lrc_scroll_dir > 0) dy = (p * 26 + 127) / 255;
        else if (s_lrc_scroll_dir < 0) dy = -((p * 26 + 127) / 255);
        else dy = (p * 12 + 127) / 255;
    }

    for (int i = 0; i < 5; i++) {
        if (!s_lrc_lbl[i]) continue;
        int32_t target_opa = LRC_LINE_OPA[i];
        int32_t eff_opa = target_opa;
        if (p > 0) {
            int32_t from_opa = 0;
            if (s_lrc_scroll_dir > 0) from_opa = (i < 4) ? LRC_LINE_OPA[i + 1] : 0;
            else if (s_lrc_scroll_dir < 0) from_opa = (i > 0) ? LRC_LINE_OPA[i - 1] : 0;
            else from_opa = 0;
            eff_opa = target_opa + ((from_opa - target_opa) * p) / 255;
        }
        int32_t final_opa = (lrc_opa * eff_opa) >> 8;
        if (final_opa < 0) final_opa = 0;
        if (final_opa > 255) final_opa = 255;
        lv_obj_set_style_translate_y(s_lrc_lbl[i], dy, 0);
        lv_obj_set_style_text_opa(s_lrc_lbl[i], (lv_opa_t)final_opa, 0);
    }
}

static void lrc_scroll_exec_cb(void *var, int32_t v)
{
    (void)var;
    s_lrc_scroll = v;
    lrc_apply_lines_visual();
}

static void lrc_start_line_anim(int prev_idx, int new_idx)
{
    lv_anim_delete(&s_lrc_scroll, lrc_scroll_exec_cb);
    if (s_screen != SC_NOW || !s_lrc_mode || s_lrc_fade <= 127 || prev_idx < -1) {
        s_lrc_scroll = 0;
        lrc_apply_lines_visual();
        return;
    }
    if (new_idx == prev_idx + 1) s_lrc_scroll_dir = 1;
    else if (new_idx == prev_idx - 1) s_lrc_scroll_dir = -1;
    else s_lrc_scroll_dir = 0;

    s_lrc_scroll = 255;
    lrc_apply_lines_visual();

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_lrc_scroll);
    lv_anim_set_exec_cb(&a, lrc_scroll_exec_cb);
    lv_anim_set_values(&a, 255, 0);
    lv_anim_set_duration(&a, s_lrc_scroll_dir ? 260 : 180);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

/* Two-phase non-overlapping fade (0..127: cover alone, 128..255: lyrics alone)
   for blazing-fast high-FPS transitions on Cortex-A8 without software overlap! */
static void apply_stage_fade(int32_t v)
{
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    s_lrc_fade = v;
    if (s_screen != SC_NOW) return;

    int32_t cov_opa = (v < 128) ? ((127 - v) * 255 / 127) : 0;
    bool has_cover = (s_cov_loaded_id && s_cov_loaded_id == s_cov_want_id);

    if (s_cov_box) {
        if (cov_opa <= 6) {
            lv_obj_add_flag(s_cov_box, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_cov_box, LV_OBJ_FLAG_HIDDEN);
            if (has_cover) {
                lv_obj_set_style_bg_opa(s_cov_box, LV_OPA_TRANSP, 0);
                lv_obj_set_style_border_opa(s_cov_box, LV_OPA_TRANSP, 0);
                if (s_cov_img) {
                    lv_obj_set_style_image_opa(s_cov_img, (lv_opa_t)cov_opa, 0);
                    lv_obj_remove_flag(s_cov_img, LV_OBJ_FLAG_HIDDEN);
                }
                if (s_np_art_ring) lv_obj_add_flag(s_np_art_ring, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_set_style_bg_opa(s_cov_box, (lv_opa_t)cov_opa, 0);
                lv_obj_set_style_border_opa(s_cov_box, (lv_opa_t)cov_opa, 0);
                if (s_cov_img) lv_obj_add_flag(s_cov_img, LV_OBJ_FLAG_HIDDEN);
                if (s_np_art_ring) {
                    lv_obj_remove_flag(s_np_art_ring, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_set_style_bg_opa(s_np_art_ring, (lv_opa_t)((cov_opa * LV_OPA_50) >> 8), 0);
                    if (s_np_art_core) lv_obj_set_style_bg_opa(s_np_art_core, (lv_opa_t)cov_opa, 0);
                    if (s_np_art_note) lv_obj_set_style_text_opa(s_np_art_note, (lv_opa_t)cov_opa, 0);
                }
            }
        }
    }

    lrc_apply_lines_visual();
}

static void lrc_fade_exec_cb(void *var, int32_t v)
{
    (void)var;
    apply_stage_fade(v);
}

static void lrc_stop_anim(void)
{
    lv_anim_delete(&s_lrc_fade, lrc_fade_exec_cb);
    lv_anim_delete(&s_lrc_scroll, lrc_scroll_exec_cb);
    s_lrc_scroll = 0;
}

static uint32_t utf8_next_cp(const char *s, int *adv)
{
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80u) { *adv = 1; return c; }
    if ((c & 0xE0u) == 0xC0u && s[1]) {
        *adv = 2;
        return ((uint32_t)(c & 0x1Fu) << 6) | ((uint32_t)(unsigned char)s[1] & 0x3Fu);
    }
    if ((c & 0xF0u) == 0xE0u && s[1] && s[2]) {
        *adv = 3;
        return ((uint32_t)(c & 0x0Fu) << 12) | (((uint32_t)(unsigned char)s[1] & 0x3Fu) << 6) |
               ((uint32_t)(unsigned char)s[2] & 0x3Fu);
    }
    if ((c & 0xF8u) == 0xF0u && s[1] && s[2] && s[3]) {
        *adv = 4;
        return ((uint32_t)(c & 0x07u) << 18) | (((uint32_t)(unsigned char)s[1] & 0x3Fu) << 12) |
               (((uint32_t)(unsigned char)s[2] & 0x3Fu) << 6) | ((uint32_t)(unsigned char)s[3] & 0x3Fu);
    }
    *adv = 1;
    return c;
}

/* Pre-compute a single locked wrap byte offset ONCE per lyric line so recolor tags NEVER shift line breaks */
static int lrc_compute_wrap(const char *line, int max_w)
{
    if (!line || !*line || !s_font) return 0;
    int32_t w = 0;
    int pos = 0, last_break = 0;
    while (line[pos]) {
        int adv = 1, adv2 = 0;
        uint32_t cp = utf8_next_cp(line + pos, &adv);
        uint32_t next_cp = line[pos + adv] ? utf8_next_cp(line + pos + adv, &adv2) : 0;
        int32_t gw = (int32_t)lv_font_get_glyph_width(s_font, cp, next_cp);
        if (w + gw > max_w && pos > 0) {
            return last_break > 0 ? last_break : pos;
        }
        w += gw;
        pos += adv;
        if (cp == ' ' || cp >= 0x80u) last_break = pos;
    }
    return 0;
}

static void append_sanitized(char **o, char *end, const char *s, int len)
{
    for (int i = 0; i < len && *o < end; i++) {
        char c = s[i];
        *(*o)++ = (c == '#' || c == '\r' || c == '\n') ? ' ' : c;
    }
}

static void append_grad_run(char **o, char *end, const char *txt, int len, uint8_t lv)
{
    if (len <= 0 || *o >= end) return;
    if (lv == 0) {
        append_sanitized(o, end, txt, len);
        return;
    }
    if (lv > LRC_GRAD_MAX) lv = LRC_GRAD_MAX;
    if (*o + 10 >= end) {
        append_sanitized(o, end, txt, len);
        return;
    }
    *(*o)++ = '#';
    memcpy(*o, LRC_GRAD_HEX[lv], 6);
    *o += 6;
    *(*o)++ = ' ';
    append_sanitized(o, end - 1, txt, len);
    if (*o < end) *(*o)++ = '#';
}

/* Render byte slice [seg_s, seg_e) of active lyric with coalesced multi-stop color gradient tags */
static void append_grad_seg(char **o, char *end, const char *line, int seg_s, int seg_e,
                            int ws, int w_count, const uint8_t *wlvl, uint8_t fallback_lv)
{
    if (seg_e <= seg_s) return;
    if (w_count <= 0 || !wlvl) {
        append_grad_run(o, end, line + seg_s, seg_e - seg_s, fallback_lv);
        return;
    }
    int pos = seg_s;
    int run_s = seg_s, run_e = seg_s;
    uint8_t run_lv = 255;
    int prev_end = 0;
    for (int w = 0; w < w_count; w++) {
        int we = (int)s_yrc_words[ws + w].byte_end;
        int a = prev_end > seg_s ? prev_end : seg_s;
        int b = we < seg_e ? we : seg_e;
        prev_end = we;
        if (b <= a) continue;
        uint8_t lv = (w < 128) ? wlvl[w] : fallback_lv;
        if (a > pos) {
            if (run_e > run_s) append_grad_run(o, end, line + run_s, run_e - run_s, run_lv);
            append_grad_run(o, end, line + pos, a - pos, 0);
            run_s = run_e = a;
            run_lv = 255;
        }
        if (run_e > run_s && lv == run_lv) {
            run_e = b;
        } else {
            if (run_e > run_s) append_grad_run(o, end, line + run_s, run_e - run_s, run_lv);
            run_s = a;
            run_e = b;
            run_lv = lv;
        }
        pos = b;
    }
    if (run_e > run_s) append_grad_run(o, end, line + run_s, run_e - run_s, run_lv);
    if (pos < seg_e) append_grad_run(o, end, line + pos, seg_e - pos, fallback_lv);
}

/* Format locked 1- or 2-line active lyric with smooth per-word gradient transitions (0.0 px jitter!) */
static void lrc_format_grad_locked(const char *line, int wrap_byte, int l2_end,
                                   int ws, int w_count, const uint8_t *wlvl, uint8_t fallback_lv,
                                   char *out, size_t cap)
{
    if (!line || !*line || cap < 24) { if (cap) out[0] = 0; return; }
    int total = (int)strlen(line);
    char *o = out, *end = out + cap - 1;
    if (wrap_byte <= 0 || wrap_byte >= total) {
        append_grad_seg(&o, end, line, 0, total, ws, w_count, wlvl, fallback_lv);
    } else {
        int l1_len = wrap_byte;
        while (l1_len > 0 && line[l1_len - 1] == ' ') l1_len--;
        append_grad_seg(&o, end - 2, line, 0, l1_len, ws, w_count, wlvl, fallback_lv);
        if (o < end) *o++ = '\n';
        int l2_start = wrap_byte;
        while (l2_start < total && line[l2_start] == ' ') l2_start++;
        int l2_lim = (l2_end > l2_start && l2_end < total) ? l2_end : total;
        append_grad_seg(&o, end - 4, line, l2_start, l2_lim, ws, w_count, wlvl, fallback_lv);
        if (l2_lim < total && o + 3 <= end) {
            /* Clean ellipsis instead of mid-glyph clip if lyric exceeds 2 full lines */
            *o++ = '.'; *o++ = '.'; *o++ = '.';
        }
    }
    *o = 0;
}

static void lrc_sync_ui(uint32_t pos_ms)
{
    if (s_screen != SC_NOW || !s_lrc_lbl[2]) return;

    if (s_lrc_state == LRC_LOADING) {
        if (!s_lrc_dirty) return;
        s_lrc_dirty = false;
        s_lrc_cur_idx = -2;
        s_lrc_cur_sig = 0;
        lv_obj_set_style_pad_top(s_lrc_lbl[2], 13, 0);
        set_text(s_lrc_lbl[0], "");
        set_text(s_lrc_lbl[1], "");
        set_text(s_lrc_lbl[2], "正在获取歌词...");
        set_text(s_lrc_lbl[3], "");
        set_text(s_lrc_lbl[4], "");
        return;
    }
    if (s_lrc_state != LRC_READY || s_lrc_n <= 0) {
        if (!s_lrc_dirty) return;
        s_lrc_dirty = false;
        s_lrc_cur_idx = -2;
        s_lrc_cur_sig = 0;
        lv_obj_set_style_pad_top(s_lrc_lbl[2], 13, 0);
        set_text(s_lrc_lbl[0], "");
        set_text(s_lrc_lbl[1], "");
        set_text(s_lrc_lbl[2], s_lrc_state == LRC_NONE ? "暂无歌词" : "轻点封面切换歌词");
        set_text(s_lrc_lbl[3], "");
        set_text(s_lrc_lbl[4], "");
        return;
    }

    uint32_t t = pos_ms + 80u;
    int idx = -1;
    for (int i = 0; i < s_lrc_n; i++) {
        if (s_lrc_lines[i].ms <= t) idx = i;
        else break;
    }

    const char *cur_txt = (idx >= 0 && idx < s_lrc_n) ? (s_lrc_buf + s_lrc_lines[idx].off) : NULL;
    uint8_t wlvl[128];
    int ws = 0, wc = 0;
    uint8_t fallback_lv = 0;
    uint32_t sig = 2166136261u ^ (uint32_t)(idx + 3);
    if (cur_txt) {
        if (s_lrc_has_yrc && s_lrc_lines[idx].w_count > 0) {
            /* Smooth multi-character liquid gradient wave across NetEase YRC word durations */
            ws = s_lrc_lines[idx].w_start;
            wc = s_lrc_lines[idx].w_count;
            int lim = wc < 128 ? wc : 128;
            for (int k = 0; k < lim; k++) {
                uint32_t wms = s_yrc_words[ws + k].ms;
                uint32_t wdur = s_yrc_words[ws + k].dur;
                uint32_t ramp = wdur < 180u ? 180u : (wdur > 560u ? 560u : wdur);
                /* 90ms soft lead-in feathers the color edge into the upcoming character */
                uint32_t lead = (k > 0) ? 90u : 0u;
                uint32_t start = (wms > lead) ? (wms - lead) : 0u;
                uint32_t span = ramp + lead;
                uint8_t lv = 0;
                if (t >= wms + ramp) {
                    lv = LRC_GRAD_MAX;
                } else if (t > start) {
                    lv = (uint8_t)(((t - start) * (uint32_t)LRC_GRAD_MAX) / span);
                    if (lv > LRC_GRAD_MAX) lv = LRC_GRAD_MAX;
                }
                wlvl[k] = lv;
                sig = (sig ^ lv) * 16777619u;
            }
            fallback_lv = (lim > 0) ? wlvl[lim - 1] : 0;
        } else {
            /* Standard line-level LRC: smooth 280ms entrance fade on each new line */
            uint32_t dt = (t > s_lrc_lines[idx].ms) ? (t - s_lrc_lines[idx].ms) : 0u;
            fallback_lv = (dt >= 280u) ? (uint8_t)LRC_GRAD_MAX : (uint8_t)((dt * (uint32_t)LRC_GRAD_MAX) / 280u);
            sig = (sig ^ fallback_lv) * 16777619u;
        }
    } else {
        sig = 0xFFFFFFFFu;
    }

    int prev_idx = s_lrc_cur_idx;
    bool line_changed = s_lrc_dirty || (idx != prev_idx);
    if (!line_changed && sig == s_lrc_cur_sig) return;
    s_lrc_dirty = false;
    s_lrc_cur_idx = idx;
    s_lrc_cur_sig = sig;

    if (line_changed) {
        s_lrc_wrap_byte = cur_txt ? lrc_compute_wrap(cur_txt, 200) : 0;
        s_lrc_l2_end = 0;
        if (cur_txt && s_lrc_wrap_byte > 0) {
            int l2_start = s_lrc_wrap_byte;
            while (cur_txt[l2_start] == ' ') l2_start++;
            int cut2 = lrc_compute_wrap(cur_txt + l2_start, 186);
            if (cut2 > 0) s_lrc_l2_end = l2_start + cut2;
        }
        /* line_height=22: 2 lines = 22+2+22 = 46px inside 48px box; 1 line = 22px centered at pad_top=13 */
        lv_obj_set_style_pad_top(s_lrc_lbl[2], s_lrc_wrap_byte > 0 ? 1 : 13, 0);
        for (int k = 0; k < 5; k++) {
            if (k == 2) continue;
            int li = idx + (k - 2);
            set_text(s_lrc_lbl[k], (li >= 0 && li < s_lrc_n) ? (s_lrc_buf + s_lrc_lines[li].off) : "");
        }
        if (idx != prev_idx) lrc_start_line_anim(prev_idx, idx);
        else {
            lv_anim_delete(&s_lrc_scroll, lrc_scroll_exec_cb);
            s_lrc_scroll = 0;
            lrc_apply_lines_visual();
        }
    }

    if (cur_txt) {
        char colored[512];
        lrc_format_grad_locked(cur_txt, s_lrc_wrap_byte, s_lrc_l2_end,
                               ws, wc, wc > 0 ? wlvl : NULL, fallback_lv,
                               colored, sizeof colored);
        set_text(s_lrc_lbl[2], colored);
    } else {
        lv_obj_set_style_pad_top(s_lrc_lbl[2], 13, 0);
        set_text(s_lrc_lbl[2], "· · ·");
    }
}

static uint32_t parse_u32(const char **pp, const char *lim)
{
    uint32_t v = 0;
    const char *p = *pp;
    while (p < lim && *p >= '0' && *p <= '9') { v = v * 10u + (uint32_t)(*p - '0'); p++; }
    *pp = p;
    return v;
}

/* Parse NetEase YRC per-word synced lyrics: [line_ms,line_dur](word_ms,word_dur,flag)text... */
static void parse_yrc(const char *raw)
{
    s_lrc_n = 0;
    s_yrc_wn = 0;
    s_lrc_has_yrc = false;
    s_lrc_cur_idx = -2;
    s_lrc_cur_sig = 0;
    s_lrc_dirty = true;
    size_t used = 0;
    if (!raw || !*raw) { s_lrc_state = LRC_NONE; return; }

    const char *p = raw;
    while (*p && s_lrc_n < LRC_MAX_LINES) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;

        if (*p == '[') {
            const char *q = p + 1;
            const char *q0 = q;
            uint32_t line_ms = parse_u32(&q, eol);
            if (q > q0 && q < eol && *q == ',') {
                q++;
                (void)parse_u32(&q, eol); /* line duration */
                if (q < eol && *q == ']') {
                    q++;
                    uint16_t off = (uint16_t)used;
                    uint16_t w_start = (uint16_t)s_yrc_wn;
                    size_t line_len = 0;

                    while (q < eol) {
                        if (*q != '(') { q++; continue; }
                        const char *wq = q + 1;
                        const char *wq0 = wq;
                        uint32_t w_ms = parse_u32(&wq, eol);
                        if (wq == wq0 || wq >= eol || *wq != ',') { q++; continue; }
                        wq++;
                        uint32_t w_dur = parse_u32(&wq, eol); /* word dur */
                        if (wq < eol && *wq == ',') { wq++; (void)parse_u32(&wq, eol); }
                        if (wq >= eol || *wq != ')') { q++; continue; }
                        wq++;

                        /* Word text runs until the next '(' timestamp tag or eol */
                        const char *wt = wq;
                        while (wq < eol) {
                            if (*wq == '(' && wq + 2 < eol && wq[1] >= '0' && wq[1] <= '9') {
                                /* Verify it looks like (digits,digits */
                                const char *chk = wq + 1;
                                while (chk < eol && *chk >= '0' && *chk <= '9') chk++;
                                if (chk < eol && *chk == ',') break;
                            }
                            wq++;
                        }
                        size_t wlen = (size_t)(wq - wt);
                        if (wlen > 0 && used + line_len + wlen + 1 <= LRC_BUF_SIZE) {
                            for (size_t i = 0; i < wlen; i++) {
                                char c = wt[i];
                                s_lrc_buf[used + line_len++] = (c == '#') ? ' ' : c;
                            }
                            if (s_yrc_wn < LRC_MAX_WORDS) {
                                s_yrc_words[s_yrc_wn].ms = w_ms;
                                s_yrc_words[s_yrc_wn].dur = (uint16_t)(w_dur == 0 ? 220u : (w_dur > 60000u ? 60000u : w_dur));
                                s_yrc_words[s_yrc_wn].byte_end = (uint16_t)line_len;
                                s_yrc_wn++;
                            }
                        }
                        q = wq;
                    }

                    /* Trim trailing spaces */
                    while (line_len > 0 && (s_lrc_buf[used + line_len - 1] == ' ' || s_lrc_buf[used + line_len - 1] == '\t'))
                        line_len--;
                    if (line_len > 0 && used + line_len + 1 <= LRC_BUF_SIZE) {
                        s_lrc_buf[used + line_len] = 0;
                        uint16_t w_cnt = (uint16_t)(s_yrc_wn - w_start);
                        for (int wi = w_start; wi < s_yrc_wn; wi++)
                            if (s_yrc_words[wi].byte_end > line_len) s_yrc_words[wi].byte_end = (uint16_t)line_len;
                        s_lrc_lines[s_lrc_n].ms = line_ms;
                        s_lrc_lines[s_lrc_n].off = off;
                        s_lrc_lines[s_lrc_n].w_start = w_start;
                        s_lrc_lines[s_lrc_n].w_count = w_cnt;
                        s_lrc_n++;
                        used += line_len + 1;
                    } else {
                        s_yrc_wn = w_start;
                    }
                }
            }
        }
        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }

    if (s_lrc_n > 0) {
        s_lrc_has_yrc = true;
        s_lrc_state = LRC_READY;
    } else {
        s_lrc_state = LRC_NONE;
    }
}

static void parse_lrc(const char *raw)
{
    s_lrc_n = 0;
    s_yrc_wn = 0;
    s_lrc_has_yrc = false;
    s_lrc_cur_idx = -2;
    s_lrc_cur_sig = 0;
    s_lrc_dirty = true;
    size_t used = 0;
    if (!raw || !*raw) { s_lrc_state = LRC_NONE; return; }

    const char *p = raw;
    while (*p && s_lrc_n < LRC_MAX_LINES) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;

        /* Collect one or more [mm:ss.xx] tags at the start of this line */
        uint32_t ts[6];
        int nts = 0;
        const char *q = p;
        while (q < eol && *q == '[') {
            const char *rb = q + 1;
            while (rb < eol && *rb != ']') rb++;
            if (rb >= eol) break;
            if (rb - q >= 6 && q[1] >= '0' && q[1] <= '9') {
                const char *c = q + 1;
                uint32_t mm = 0, ss = 0, frac = 0;
                while (c < rb && *c >= '0' && *c <= '9') { mm = mm * 10u + (uint32_t)(*c - '0'); c++; }
                if (c < rb && *c == ':') {
                    c++;
                    while (c < rb && *c >= '0' && *c <= '9') { ss = ss * 10u + (uint32_t)(*c - '0'); c++; }
                    if (c < rb && (*c == '.' || *c == ':')) {
                        c++;
                        int digits = 0;
                        while (c < rb && *c >= '0' && *c <= '9' && digits < 3) {
                            frac = frac * 10u + (uint32_t)(*c - '0');
                            digits++;
                            c++;
                        }
                        if (digits == 1) frac *= 100u;
                        else if (digits == 2) frac *= 10u;
                    }
                    if (nts < 6) ts[nts++] = mm * 60000u + ss * 1000u + frac;
                }
            }
            q = rb + 1;
        }

        if (nts > 0) {
            while (q < eol && (*q == ' ' || *q == '\t')) q++;
            const char *te = eol;
            while (te > q && (te[-1] == ' ' || te[-1] == '\t')) te--;
            size_t tlen = (size_t)(te - q);
            if (tlen > 0 && used + tlen + 1 <= LRC_BUF_SIZE) {
                uint16_t off = (uint16_t)used;
                memcpy(s_lrc_buf + used, q, tlen);
                s_lrc_buf[used + tlen] = 0;
                used += tlen + 1;
                for (int i = 0; i < nts && s_lrc_n < LRC_MAX_LINES; i++) {
                    s_lrc_lines[s_lrc_n].ms = ts[i];
                    s_lrc_lines[s_lrc_n].off = off;
                    s_lrc_lines[s_lrc_n].w_start = 0;
                    s_lrc_lines[s_lrc_n].w_count = 0;
                    s_lrc_n++;
                }
            }
        }
        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }

    /* Insertion sort by timestamp (handles multi-tag chorus lines cleanly) */
    for (int i = 1; i < s_lrc_n; i++) {
        lrc_line_t key = s_lrc_lines[i];
        int j = i - 1;
        while (j >= 0 && s_lrc_lines[j].ms > key.ms) {
            s_lrc_lines[j + 1] = s_lrc_lines[j];
            j--;
        }
        s_lrc_lines[j + 1] = key;
    }

    s_lrc_state = (s_lrc_n > 0) ? LRC_READY : LRC_NONE;
}

static void on_lrc_resp(const char *body, int st, void *ud)
{
    (void)st; (void)ud;
    if (s_ps.song_id != s_lrc_want_id) return;
    if (!body) {
        s_lrc_state = LRC_NONE;
        s_lrc_dirty = true;
        lrc_sync_ui(s_ps.position_ms);
        return;
    }
    char *tmp = malloc(LRC_RAW_MAX);
    if (!tmp) {
        s_lrc_state = LRC_NONE;
        s_lrc_dirty = true;
        lrc_sync_ui(s_ps.position_ms);
        return;
    }

    /* 1. Prefer YRC (real millisecond-accurate per-word vocal timestamps) */
    const char *yv = js_path(body, "yrc.lyric");
    int ylen = js_str(yv, tmp, LRC_RAW_MAX);
    if (ylen > 0) {
        parse_yrc(tmp);
        if (s_lrc_n > 0) {
            s_lrc_loaded_id = s_lrc_want_id;
            if (!hb_fs_exists(LRC_DIR)) hb_fs_mkdir(LRC_DIR);
            char path[96];
            snprintf(path, sizeof path, LRC_DIR "/%llu.yrc", (unsigned long long)s_lrc_loaded_id);
            hb_fs_write(path, tmp, (uint32_t)ylen);
            free(tmp);
            lrc_sync_ui(s_ps.position_ms);
            return;
        }
    }

    /* 2. Fallback to standard line-level LRC */
    const char *lv = js_path(body, "lrc.lyric");
    int len = js_str(lv, tmp, LRC_RAW_MAX);
    if (len > 0) {
        parse_lrc(tmp);
        s_lrc_loaded_id = s_lrc_want_id;
        if (s_lrc_n > 0) {
            if (!hb_fs_exists(LRC_DIR)) hb_fs_mkdir(LRC_DIR);
            char path[96];
            snprintf(path, sizeof path, LRC_DIR "/%llu.lrc2", (unsigned long long)s_lrc_loaded_id);
            hb_fs_write(path, tmp, (uint32_t)len);
        }
    } else {
        s_lrc_n = 0;
        s_lrc_state = LRC_NONE;
        s_lrc_loaded_id = s_lrc_want_id;
        s_lrc_dirty = true;
    }
    free(tmp);
    lrc_sync_ui(s_ps.position_ms);
}

static void lrc_start_for_song(uint64_t song_id)
{
    s_lrc_want_id = song_id;
    s_lrc_cur_idx = -2;
    s_lrc_cur_sig = 0;
    s_lrc_dirty = true;
    if (!song_id) {
        s_lrc_n = 0;
        s_lrc_state = LRC_IDLE;
        lrc_sync_ui(0);
        return;
    }
    if (s_lrc_loaded_id == song_id) {
        lrc_sync_ui(s_ps.position_ms);
        return;
    }

    /* 1. Try local YRC cache first (instant per-word sync offline) */
    char path[96];
    snprintf(path, sizeof path, LRC_DIR "/%llu.yrc", (unsigned long long)song_id);
    if (hb_fs_exists(path)) {
        uint32_t sz = hb_fs_size(path);
        if (sz > 0 && sz < LRC_RAW_MAX) {
            char *tmp = malloc(sz + 1);
            if (tmp) {
                uint32_t rd = hb_fs_read(path, tmp, sz);
                tmp[rd] = 0;
                parse_yrc(tmp);
                free(tmp);
                if (s_lrc_n > 0) {
                    s_lrc_loaded_id = song_id;
                    lrc_sync_ui(s_ps.position_ms);
                    return;
                }
            }
        }
    }

    /* 2. Check LRC cache if offline; when online prefer fetching /api/song/lyric/v1 once to upgrade to YRC */
    bool online = false;
    if (s_api && s_api->net) {
        nn_bt_status_t bt;
        s_api->net->bt_get_status(&bt);
        online = (bt.state == NN_BT_ONLINE);
    }

    snprintf(path, sizeof path, LRC_DIR "/%llu.lrc2", (unsigned long long)song_id);
    if (hb_fs_exists(path)) {
        uint32_t sz = hb_fs_size(path);
        if (sz > 0 && sz < LRC_RAW_MAX) {
            char *tmp = malloc(sz + 1);
            if (tmp) {
                uint32_t rd = hb_fs_read(path, tmp, sz);
                tmp[rd] = 0;
                parse_lrc(tmp);
                free(tmp);
                if (s_lrc_n > 0) {
                    s_lrc_loaded_id = song_id;
                    lrc_sync_ui(s_ps.position_ms);
                    return;
                }
            }
        }
    }

    if (!online) { s_lrc_state = LRC_NONE; lrc_sync_ui(0); return; }

    s_lrc_n = 0;
    s_lrc_state = LRC_LOADING;
    lrc_sync_ui(s_ps.position_ms);

    char json[128];
    snprintf(json, sizeof json, "{\"id\":%llu,\"cp\":false,\"tv\":0,\"lv\":1,\"rv\":0,\"kv\":0,\"yv\":1,\"ytv\":0,\"yrv\":0}",
             (unsigned long long)song_id);
    request("/api/song/lyric/v1", json, 0, on_lrc_resp, NULL);
}

static void on_art_tap(lv_event_t *e)
{
    (void)e;
    if (s_screen != SC_NOW) return;
    s_lrc_mode = !s_lrc_mode;
    if (s_lrc_mode && s_ps.song_id && s_lrc_want_id != s_ps.song_id) {
        lrc_start_for_song(s_ps.song_id);
    }
    lrc_sync_ui(s_ps.position_ms);

    lrc_stop_anim();
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_lrc_fade);
    lv_anim_set_values(&a, s_lrc_fade, s_lrc_mode ? 255 : 0);
    lv_anim_set_duration(&a, 140);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_set_exec_cb(&a, lrc_fade_exec_cb);
    lv_anim_start(&a);
}

typedef struct {
    const uint8_t *buf;
    uint32_t len;
    uint32_t pos;
    uint16_t src_w, src_h;
    uint8_t *dst;
    uint16_t dst_sz;
} cov_dec_t;

static size_t cov_infunc(JDEC *jd, uint8_t *buff, size_t nbyte)
{
    cov_dec_t *ctx = (cov_dec_t *)jd->device;
    uint32_t rem = ctx->len - ctx->pos;
    uint32_t take = nbyte < rem ? (uint32_t)nbyte : rem;
    if (buff && take) memcpy(buff, ctx->buf + ctx->pos, take);
    ctx->pos += take;
    return take;
}

static int cov_outfunc(JDEC *jd, void *bitmap, JRECT *rect)
{
    cov_dec_t *ctx = (cov_dec_t *)jd->device;
    const uint8_t *bgr = (const uint8_t *)bitmap;
    uint16_t rw = (uint16_t)(rect->right - rect->left + 1);
    uint16_t sw = ctx->src_w, sh = ctx->src_h;
    uint16_t dsz = ctx->dst_sz;
    uint8_t *out = ctx->dst;

    if (sw == dsz && sh == dsz) {
        uint16_t x1 = rect->right < dsz ? rect->right : (uint16_t)(dsz - 1);
        uint16_t copy_px = (rect->left <= x1) ? (uint16_t)(x1 - rect->left + 1) : 0;
        if (copy_px) {
            for (uint16_t y = rect->top; y <= rect->bottom && y < dsz; y++) {
                uint8_t *dst = out + ((uint32_t)y * dsz + rect->left) * 3;
                const uint8_t *src = bgr + (uint32_t)(y - rect->top) * rw * 3;
                memcpy(dst, src, (size_t)copy_px * 3);
            }
        }
    } else if (sw > 0 && sh > 0) {
        /* Aspect-preserving center-crop ("cover" fill) onto dsz x dsz */
        uint32_t crop = sw < sh ? sw : sh;
        uint32_t ox = (sw - crop) / 2;
        uint32_t oy = (sh - crop) / 2;
        for (uint32_t dy = 0; dy < dsz; dy++) {
            uint32_t sy = oy + dy * crop / dsz;
            if (sy < rect->top || sy > rect->bottom) continue;
            uint8_t *dst = out + dy * dsz * 3;
            const uint8_t *row = bgr + (sy - rect->top) * rw * 3;
            for (uint32_t dx = 0; dx < dsz; dx++) {
                uint32_t sx = ox + dx * crop / dsz;
                if (sx < rect->left || sx > rect->right) continue;
                const uint8_t *p = row + (sx - rect->left) * 3;
                dst[dx * 3 + 0] = p[0];
                dst[dx * 3 + 1] = p[1];
                dst[dx * 3 + 2] = p[2];
            }
        }
    }
    return 1;
}

static bool decode_rgb888_jpeg(const uint8_t *jpg, uint32_t len, uint8_t *dst_buf, uint16_t dst_sz)
{
    if (!jpg || len < 64 || jpg[0] != 0xFF || jpg[1] != 0xD8) return false;
    cov_dec_t ctx = { jpg, len, 0, 0, 0, dst_buf, dst_sz };
    JDEC jd;
    if (jd_prepare(&jd, cov_infunc, s_cov_work, sizeof(s_cov_work), &ctx) != JDR_OK)
        return false;
    if (jd.width == 0 || jd.height == 0 || jd.width > 2048 || jd.height > 2048)
        return false;
    /* Use TJpgDec's built-in DCT downscale when CDN returns a large image */
    uint8_t scale = 0;
    while (scale < 3 && (jd.width >> (scale + 1)) >= dst_sz && (jd.height >> (scale + 1)) >= dst_sz)
        scale++;
    ctx.src_w = (uint16_t)(jd.width >> scale);
    ctx.src_h = (uint16_t)(jd.height >> scale);
    if (ctx.src_w == 0 || ctx.src_h == 0) { scale = 0; ctx.src_w = jd.width; ctx.src_h = jd.height; }
    return jd_decomp(&jd, cov_outfunc, scale) == JDR_OK;
}

static bool decode_cover_jpeg(const uint8_t *jpg, uint32_t len)
{
    return decode_rgb888_jpeg(jpg, len, s_cov_px, COVER_SZ);
}

/* ---- USER AVATAR (36x36 circular RGB888 + /Data/NetEase/avatar.jpg cache) ---- */

#define AVATAR_SZ   36
#define AVATAR_PATH NANONCM_DATA_DIR "/avatar.jpg"

static uint8_t s_ava_px[AVATAR_SZ * AVATAR_SZ * 3];
static lv_image_dsc_t s_ava_dsc = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_RGB888,
        .w = AVATAR_SZ,
        .h = AVATAR_SZ,
        .stride = AVATAR_SZ * 3,
    },
    .data_size = sizeof(s_ava_px),
    .data = s_ava_px,
};
static bool s_ava_loaded;
static int  s_ava_http_req;

static void ava_cancel_http(void)
{
    if (s_ava_http_req > 0 && s_api && s_api->net) {
        s_api->net->req_free(s_ava_http_req);
    }
    s_ava_http_req = 0;
}

static void ava_reset(void)
{
    ava_cancel_http();
    s_ava_loaded = false;
}

static void ava_apply_ui(void)
{
    if (s_screen != SC_HOME || !s_home_ava) return;
    if (s_ava_loaded) {
        lv_image_set_src(s_home_ava, &s_ava_dsc);
        lv_obj_invalidate(s_home_ava);
        lv_obj_remove_flag(s_home_ava, LV_OBJ_FLAG_HIDDEN);
        if (s_home_ava_ph) lv_obj_add_flag(s_home_ava_ph, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_home_ava, LV_OBJ_FLAG_HIDDEN);
        if (s_home_ava_ph) lv_obj_remove_flag(s_home_ava_ph, LV_OBJ_FLAG_HIDDEN);
    }
}

static void ava_load_cache(void)
{
    if (s_ava_loaded) return;
    if (!hb_fs_exists(AVATAR_PATH)) return;
    uint32_t sz = hb_fs_size(AVATAR_PATH);
    if (sz < 64 || sz > 32768) return;
    uint8_t *buf = malloc(sz);
    if (!buf) return;
    uint32_t rd = hb_fs_read(AVATAR_PATH, buf, sz);
    if (rd == sz && decode_rgb888_jpeg(buf, rd, s_ava_px, AVATAR_SZ)) {
        s_ava_loaded = true;
    }
    free(buf);
}

/* Build a NetEase NOS URL that forces Baseline non-progressive JPEG (SOF0) even for PNG/WebP/SOF2 originals! */
static void build_nos_jpg_url(const char *pic, int sz, bool fallback_param, char *out, size_t cap)
{
    char base[256];
    strlcpy(base, pic, sizeof base);
    char *q = strchr(base, '?');
    if (q) *q = 0;
    if (fallback_param) {
        snprintf(out, cap, "%s?param=%dy%d", base, sz, sz);
    } else {
        snprintf(out, cap, "%s?imageView=1&thumbnail=%dy%d&type=jpg&quality=85&interlace=0", base, sz, sz);
    }
}

static void ava_fetch_url(const char *pic)
{
    if (!pic || !*pic || !s_api || !s_api->net) return;
    char url[320];
    build_nos_jpg_url(pic, AVATAR_SZ, false, url, sizeof url);
    ava_cancel_http();
    nn_http_opts_t opts;
    memset(&opts, 0, sizeof opts);
    opts.max_body = 32768;
    s_ava_http_req = s_api->net->req_http("GET", url, NULL, NULL, 0, &opts);
}

static void ava_poll_http(void)
{
    if (s_ava_http_req <= 0 || !s_api || !s_api->net) return;
    const char *body = NULL;
    uint32_t len = 0;
    int st = 0;
    nn_req_state_t rs = s_api->net->req_poll(s_ava_http_req, &body, &len, &st);
    if (rs == NN_REQ_PENDING) return;
    int req = s_ava_http_req;
    s_ava_http_req = 0;
    if (rs == NN_REQ_DONE && st == 200 && body && len >= 64 && len <= 32768) {
        if (decode_rgb888_jpeg((const uint8_t *)body, len, s_ava_px, AVATAR_SZ)) {
            s_ava_loaded = true;
            ava_apply_ui();
            if (!hb_fs_exists(NANONCM_DATA_DIR)) hb_fs_mkdir(NANONCM_DATA_DIR);
            hb_fs_write(AVATAR_PATH, body, len);
        }
    }
    s_api->net->req_free(req);
}

static void cov_apply_ui(bool has_cover)
{
    if (s_screen != SC_NOW) return;
    if (s_cov_box) {
        if (has_cover) {
            /* Deep obsidian backing + zero border so no pink edge ever peeks around rounded corners */
            lv_obj_set_style_bg_color(s_cov_box, lv_color_hex(0x0E0B0D), 0);
            lv_obj_set_style_bg_grad_dir(s_cov_box, LV_GRAD_DIR_NONE, 0);
            lv_obj_set_style_border_width(s_cov_box, 0, 0);
        } else {
            /* Sleek neutral dark tonal placeholder card (no loud pink frame) */
            lv_obj_set_style_bg_color(s_cov_box, lv_color_hex(0x272125), 0);
            lv_obj_set_style_bg_grad_color(s_cov_box, lv_color_hex(0x191518), 0);
            lv_obj_set_style_bg_grad_dir(s_cov_box, LV_GRAD_DIR_VER, 0);
            lv_obj_set_style_border_width(s_cov_box, 1, 0);
            lv_obj_set_style_border_color(s_cov_box, lv_color_hex(0x3B3237), 0);
        }
    }
    if (s_cov_img && has_cover) {
        lv_image_set_src(s_cov_img, &s_cov_dsc);
        lv_obj_invalidate(s_cov_img);
    }
    apply_stage_fade(s_lrc_fade);
}

static void cov_cancel_http(void)
{
    if (s_cov_http_req > 0 && s_api && s_api->net) {
        s_api->net->req_free(s_cov_http_req);
    }
    s_cov_http_req = 0;
    s_cov_detail_busy = false;
}

static void cov_schedule_retry(uint32_t delay_ms)
{
    if (s_cov_retries < 4) {
        s_cov_retries++;
        s_cov_retry_ms = hb_time_uptime_ms() + delay_ms;
    }
}

static void cov_fetch_url(const char *pic, bool fallback_param)
{
    if (!pic || !*pic || !s_api || !s_api->net) return;
    char url[320];
    build_nos_jpg_url(pic, COVER_SZ, fallback_param, url, sizeof url);
    cov_cancel_http();
    nn_http_opts_t opts;
    memset(&opts, 0, sizeof opts);
    opts.max_body = 131072;
    s_cov_http_req = s_api->net->req_http("GET", url, NULL, NULL, 0, &opts);
    if (s_cov_http_req <= 0) cov_schedule_retry(1500u);
}

static void on_cov_detail(const char *body, int st, void *ud)
{
    (void)st; (void)ud;
    s_cov_detail_busy = false;
    if (s_screen != SC_NOW || !s_api || !s_api->net) return;
    if (s_ps.song_id != s_cov_want_id) return;
    if (!body) {
        cov_schedule_retry(1800u);
        return;
    }
    const char *songs = js_get(body, "songs");
    js_iter_t it;
    const char *sg = NULL;
    js_arr_begin(&it, songs);
    sg = js_arr_next(&it);
    if (!sg) {
        cov_schedule_retry(2500u);
        return;
    }
    char pic[256] = "";
    js_str(js_path(sg, "al.picUrl"), pic, sizeof pic);
    if (!pic[0]) return;

    pic_cache_put(s_cov_want_id, pic);
    strlcpy(s_cov_pic_url, pic, sizeof s_cov_pic_url);
    cov_fetch_url(pic, false);
}

static void cov_begin_network(uint64_t song_id)
{
    if (!song_id || !s_api || !s_api->net) return;
    nn_bt_status_t bt;
    s_api->net->bt_get_status(&bt);
    if (bt.state != NN_BT_ONLINE) {
        /* Retry automatically once BT PAN finishes connecting */
        s_cov_retry_ms = hb_time_uptime_ms() + 1800u;
        return;
    }
    const char *cached = s_cov_pic_url[0] ? s_cov_pic_url : pic_cache_get(song_id);
    if (cached && *cached) {
        if (cached != s_cov_pic_url) strlcpy(s_cov_pic_url, cached, sizeof s_cov_pic_url);
        cov_fetch_url(s_cov_pic_url, s_cov_retries >= 3);
        return;
    }
    char json[64];
    snprintf(json, sizeof json, "{\"c\":\"[{\\\"id\\\":%llu}]\"}", (unsigned long long)song_id);
    s_cov_detail_busy = true;
    if (!request("/api/v3/song/detail", json, 0, on_cov_detail, NULL)) {
        s_cov_detail_busy = false;
        cov_schedule_retry(1200u);
    }
}

static void cov_start_for_song(uint64_t song_id)
{
    cov_cancel_http();
    s_cov_want_id = song_id;
    s_cov_retries = 0;
    s_cov_retry_ms = 0;
    s_cov_pic_url[0] = 0;
    if (!song_id) { cov_apply_ui(false); return; }
    if (s_cov_loaded_id == song_id) { cov_apply_ui(true); return; }
    cov_apply_ui(false);

    /* 1. Try local disk cache first (instant, works offline!) */
    char path[96];
    snprintf(path, sizeof path, COVER_DIR "/%llu.jpg", (unsigned long long)song_id);
    if (hb_fs_exists(path)) {
        uint32_t sz = hb_fs_size(path);
        if (sz >= 64 && sz <= 131072) {
            uint8_t *buf = malloc(sz);
            if (buf) {
                uint32_t rd = hb_fs_read(path, buf, sz);
                bool ok = (rd == sz) && decode_cover_jpeg(buf, rd);
                free(buf);
                if (ok) {
                    s_cov_loaded_id = song_id;
                    cov_apply_ui(true);
                    return;
                }
            }
        }
    }

    /* 2. Fetch directly from cached picUrl (or /api/v3/song/detail fallback) */
    cov_begin_network(song_id);
}

static void cov_poll_http(void)
{
    if (s_screen == SC_NOW && s_cov_want_id && s_cov_loaded_id != s_cov_want_id &&
        s_cov_http_req <= 0 && !s_cov_detail_busy && s_cov_retry_ms) {
        uint32_t now = hb_time_uptime_ms();
        if ((int32_t)(now - s_cov_retry_ms) >= 0) {
            s_cov_retry_ms = 0;
            if (s_ps.song_id == s_cov_want_id) cov_begin_network(s_cov_want_id);
        }
    }
    if (s_cov_http_req <= 0 || !s_api || !s_api->net) return;
    const char *body = NULL;
    uint32_t len = 0;
    int st = 0;
    nn_req_state_t rs = s_api->net->req_poll(s_cov_http_req, &body, &len, &st);
    if (rs == NN_REQ_PENDING) return;
    int req = s_cov_http_req;
    s_cov_http_req = 0;
    bool ok = false;
    if (rs == NN_REQ_DONE && st == 200 && body && len >= 64 && len <= 131072 && s_ps.song_id == s_cov_want_id) {
        if (decode_cover_jpeg((const uint8_t *)body, len)) {
            s_cov_loaded_id = s_cov_want_id;
            s_cov_retry_ms = 0;
            cov_apply_ui(true);
            ok = true;
            /* Cache to disk for instant offline display next time */
            if (!hb_fs_exists(COVER_DIR)) hb_fs_mkdir(COVER_DIR);
            char path[96];
            snprintf(path, sizeof path, COVER_DIR "/%llu.jpg", (unsigned long long)s_cov_loaded_id);
            hb_fs_write(path, body, len);
        }
    }
    s_api->net->req_free(req);
    if (!ok && s_screen == SC_NOW && s_ps.song_id == s_cov_want_id) {
        cov_schedule_retry(1500u + (uint32_t)s_cov_retries * 800u);
    }
}

/* ---- ONLINE FAVORITE / LIKE SYNC (NetEase /api/song/like/get & /api/radio/like) ---- */

#define MAX_LIKES 4096
static uint64_t s_liked_ids[MAX_LIKES];
static int      s_liked_n;
static bool     s_liked_loaded;
static bool     s_liked_fetching;
static bool     s_like_busy;
static uint32_t s_like_next_try_ms;
static uint64_t s_like_pending_id;
static bool     s_like_pending_val;

static bool is_liked(uint64_t id)
{
    if (!id) return false;
    for (int i = 0; i < s_liked_n; i++) {
        if (s_liked_ids[i] == id) return true;
    }
    return false;
}

static void liked_set_local(uint64_t id, bool like)
{
    if (!id) return;
    for (int i = 0; i < s_liked_n; i++) {
        if (s_liked_ids[i] == id) {
            if (!like) s_liked_ids[i] = s_liked_ids[--s_liked_n];
            return;
        }
    }
    if (like && s_liked_n < MAX_LIKES) s_liked_ids[s_liked_n++] = id;
}

static void like_reset_account(void)
{
    s_liked_n = 0;
    s_liked_loaded = false;
    s_liked_fetching = false;
    s_like_busy = false;
    s_like_next_try_ms = 0;
}

/* ---- CRISP 28x28 ANTI-ALIASED SDF HEART BITMAPS (maskless RGB888 on MD3_SURFACE) ---- */

#define HEART_SZ 28
static uint8_t s_heart_fill_px[HEART_SZ * HEART_SZ * 3];
static uint8_t s_heart_out_px[HEART_SZ * HEART_SZ * 3];
static bool    s_heart_ready;
static lv_image_dsc_t s_heart_fill_dsc = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_RGB888,
        .w = HEART_SZ,
        .h = HEART_SZ,
        .stride = HEART_SZ * 3,
    },
    .data_size = sizeof(s_heart_fill_px),
    .data = s_heart_fill_px,
};
static lv_image_dsc_t s_heart_out_dsc = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_RGB888,
        .w = HEART_SZ,
        .h = HEART_SZ,
        .stride = HEART_SZ * 3,
    },
    .data_size = sizeof(s_heart_out_px),
    .data = s_heart_out_px,
};

static float heart_sqrtf(float v)
{
    if (v <= 0.0f) return 0.0f;
    float x = v > 1.0f ? v * 0.5f : 1.0f;
    for (int i = 0; i < 8; i++) x = 0.5f * (x + v / x);
    return x;
}

static float heart_sdf(float px, float py)
{
    float x = px < 0.0f ? -px : px;
    float y = py;
    float d;
    if (y + x > 1.0f) {
        float dx = x - 0.25f, dy = y - 0.75f;
        d = heart_sqrtf(dx * dx + dy * dy) - 0.35355339f; /* sqrt(2)/4 */
    } else {
        float dx1 = x, dy1 = y - 1.0f;
        float s = x + y;
        float m = s > 0.0f ? 0.5f * s : 0.0f;
        float dx2 = x - m, dy2 = y - m;
        float d1 = dx1 * dx1 + dy1 * dy1;
        float d2 = dx2 * dx2 + dy2 * dy2;
        d = heart_sqrtf(d1 < d2 ? d1 : d2) * (x - y >= 0.0f ? 1.0f : -1.0f);
    }
    return d - 0.035f;
}

static void heart_init_bitmaps(void)
{
    if (s_heart_ready) return;
    const float scale = 1.48f / (float)HEART_SZ;
    const int bg_r = (MD3_SURFACE >> 16) & 0xFF;
    const int bg_g = (MD3_SURFACE >> 8) & 0xFF;
    const int bg_b = MD3_SURFACE & 0xFF;
    const int fr = 0xFF, fg = 0x3B, fb = 0x5C; /* vivid NetEase crimson-red filled heart */
    const int or_ = 0xD4, og = 0xC0, ob = 0xC4; /* crisp rose-silver hollow outline heart */

    for (int j = 0; j < HEART_SZ; j++) {
        float py = (((float)HEART_SZ - 0.5f - (float)j) / (float)HEART_SZ) * 1.48f - 0.16f;
        for (int i = 0; i < HEART_SZ; i++) {
            float px = (((float)i + 0.5f) - (float)HEART_SZ * 0.5f) * scale;
            float d = heart_sdf(px, py) / scale;

            float cf = 0.5f - d;
            if (cf < 0.0f) cf = 0.0f;
            if (cf > 1.0f) cf = 1.0f;
            int af = (int)(cf * 255.0f + 0.5f);

            float hd = d + 1.05f;
            if (hd < 0.0f) hd = -hd;
            float co = 0.5f - (hd - 1.05f);
            if (co < 0.0f) co = 0.0f;
            if (co > 1.0f) co = 1.0f;
            int ao = (int)(co * 255.0f + 0.5f);

            int off = (j * HEART_SZ + i) * 3;
            /* LV_COLOR_FORMAT_RGB888 stores B, G, R bytes */
            s_heart_fill_px[off + 0] = (uint8_t)(bg_b + ((fb - bg_b) * af) / 255);
            s_heart_fill_px[off + 1] = (uint8_t)(bg_g + ((fg - bg_g) * af) / 255);
            s_heart_fill_px[off + 2] = (uint8_t)(bg_r + ((fr - bg_r) * af) / 255);

            s_heart_out_px[off + 0] = (uint8_t)(bg_b + ((ob - bg_b) * ao) / 255);
            s_heart_out_px[off + 1] = (uint8_t)(bg_g + ((og - bg_g) * ao) / 255);
            s_heart_out_px[off + 2] = (uint8_t)(bg_r + ((or_ - bg_r) * ao) / 255);
        }
    }
    s_heart_ready = true;
}

static void like_refresh_btn(void)
{
    if (!s_np_like_img) return;
    heart_init_bitmaps();
    bool liked = s_ps.song_id && is_liked(s_ps.song_id);
    const void *want = liked ? (const void *)&s_heart_fill_dsc : (const void *)&s_heart_out_dsc;
    if (lv_image_get_src(s_np_like_img) != want) {
        lv_image_set_src(s_np_like_img, want);
    }
}

static void on_like_list(const char *body, int st, void *ud);

static void like_fetch_list(void)
{
    if (!s_api || !s_uid || s_liked_fetching) return;
    char json[64];
    snprintf(json, sizeof json, "{\"uid\":%llu}", (unsigned long long)s_uid);
    s_liked_fetching = true;
    if (!request_bg("/api/song/like/get", json, 1, on_like_list, (void *)0)) {
        s_liked_fetching = false;
        s_like_next_try_ms = hb_time_uptime_ms() + 5000u;
    }
}

static void on_like_list(const char *body, int st, void *ud)
{
    (void)st;
    int code = body ? (int)js_int(js_get(body, "code"), -1) : -1;
    if (code == 200) {
        js_iter_t it;
        const char *p;
        int n = 0;
        js_arr_begin(&it, js_get(body, "ids"));
        while ((p = js_arr_next(&it)) && n < MAX_LIKES) {
            uint64_t id = (uint64_t)js_int(p, 0);
            if (id) s_liked_ids[n++] = id;
        }
        s_liked_n = n;
        s_liked_loaded = true;
        s_liked_fetching = false;
        like_refresh_btn();
        return;
    }
    if ((intptr_t)ud == 0 && s_uid) {
        char json[64];
        snprintf(json, sizeof json, "{\"uid\":%llu}", (unsigned long long)s_uid);
        if (request_bg("/api/song/like/get", json, 0, on_like_list, (void *)1)) return;
    }
    s_liked_fetching = false;
    s_like_next_try_ms = hb_time_uptime_ms() + 15000u;
}

static void on_like_account(const char *body, int st, void *ud)
{
    (void)st; (void)ud;
    s_liked_fetching = false;
    if (body) {
        uint64_t uid = (uint64_t)js_int(js_path(body, "profile.userId"), 0);
        if (!uid) uid = (uint64_t)js_int(js_path(body, "account.id"), 0);
        if (uid) {
            s_uid = uid;
            if (!s_nick[0]) js_str(js_path(body, "profile.nickname"), s_nick, sizeof s_nick);
            like_fetch_list();
            return;
        }
    }
    s_like_next_try_ms = hb_time_uptime_ms() + 15000u;
}

static void like_ensure_loaded(void)
{
    if (!s_api || !s_api->net || s_liked_loaded || s_liked_fetching) return;
    uint32_t now = hb_time_uptime_ms();
    if (s_like_next_try_ms && (int32_t)(now - s_like_next_try_ms) < 0) return;
    nn_bt_status_t bt;
    s_api->net->bt_get_status(&bt);
    if (bt.state != NN_BT_ONLINE || !s_api->ncm_logged_in()) return;
    if (s_uid) {
        like_fetch_list();
    } else {
        s_liked_fetching = true;
        if (!request_bg("/api/nuser/account/get", "{}", 1, on_like_account, NULL)) {
            s_liked_fetching = false;
            s_like_next_try_ms = now + 5000u;
        }
    }
}

static void on_like_toggle(const char *body, int st, void *ud)
{
    (void)st;
    int code = body ? (int)js_int(js_get(body, "code"), -1) : -1;
    if (code == 200) {
        s_like_busy = false;
        s_pl_n = -1;
        s_tr_cached_pl = 0;
        like_refresh_btn();
        toast(s_like_pending_val ? "已收藏到我喜欢的音乐" : "已取消喜欢");
        if (!s_liked_loaded) like_ensure_loaded();
        return;
    }
    intptr_t attempt = (intptr_t)ud;
    if (attempt < 2) {
        char json[128];
        snprintf(json, sizeof json, "{\"alg\":\"itembased\",\"trackId\":%llu,\"like\":%s,\"time\":\"3\"}",
                 (unsigned long long)s_like_pending_id, s_like_pending_val ? "true" : "false");
        const char *path = (attempt == 0) ? "/api/radio/like" : "/api/song/like";
        if (request_bg(path, json, 0, on_like_toggle, (void *)(attempt + 1))) return;
    }
    s_like_busy = false;
    liked_set_local(s_like_pending_id, !s_like_pending_val);
    like_refresh_btn();
    toast("收藏同步失败，请检查网络或重新登录");
}

static void on_like_tap(lv_event_t *e)
{
    (void)e;
    if (!s_api || !s_api->net || !s_ps.song_id) return;
    nn_bt_status_t bt;
    s_api->net->bt_get_status(&bt);
    if (bt.state != NN_BT_ONLINE) {
        toast("未联网，请先连接 BT PAN 网络");
        return;
    }
    if (!s_api->ncm_logged_in()) {
        toast("请先登录网易云账号");
        return;
    }
    if (s_like_busy) {
        toast("正在同步收藏状态...");
        return;
    }
    uint64_t id = s_ps.song_id;
    bool want = !is_liked(id);
    char json[128];
    snprintf(json, sizeof json, "{\"alg\":\"itembased\",\"trackId\":%llu,\"like\":%s,\"time\":\"3\"}",
             (unsigned long long)id, want ? "true" : "false");

    s_like_busy = true;
    s_like_pending_id = id;
    s_like_pending_val = want;
    liked_set_local(id, want);
    like_refresh_btn();

    if (!request_bg("/api/radio/like", json, 1, on_like_toggle, (void *)0)) {
        s_like_busy = false;
        liked_set_local(id, !want);
        like_refresh_btn();
        toast("请求队列已满，请稍后再试");
    }
}

/* ---- NOW PLAYING (Material 3 Expressive / MD3E) -------------------------------- */

static lv_obj_t *s_np_title, *s_np_artist, *s_np_info, *s_np_msg, *s_np_slider, *s_np_play;
static bool s_dragging;
static bool s_seek_pending;
static uint64_t s_seek_song_id;
static uint32_t s_seek_target_ms;
static uint32_t s_seek_until_ms;

static void on_prev(lv_event_t *e) { (void)e; s_seek_pending = false; if (s_api) s_api->player_prev(); }
static void on_next(lv_event_t *e) { (void)e; s_seek_pending = false; if (s_api) s_api->player_next(); }
static void on_playpause(lv_event_t *e)
{
    (void)e;
    if (!s_api) return;
    if (s_ps.state == NCM_PLAY_PAUSED) s_api->player_pause(false);
    else if (s_ps.state == NCM_PLAY_PLAYING || s_ps.state == NCM_PLAY_LOADING) s_api->player_pause(true);
    else if (s_ps.queue_len > 0) s_api->player_play_index(s_ps.queue_index < 0 ? 0 : s_ps.queue_index);
}
static void on_slider(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) {
        s_dragging = true;
        s_seek_pending = false;
    } else if (c == LV_EVENT_VALUE_CHANGED && s_dragging) {
        if (s_ps.duration_ms && s_np_time_l) {
            uint32_t preview_ms = (uint32_t)((uint64_t)lv_slider_get_value(s_np_slider) * s_ps.duration_ms / 1000u);
            uint32_t p = preview_ms / 1000u;
            char buf[16];
            snprintf(buf, sizeof buf, "%lu:%02lu", (unsigned long)(p / 60), (unsigned long)(p % 60));
            set_text(s_np_time_l, buf);
        }
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        if (!s_dragging) return;
        s_dragging = false;
        if (s_api && s_ps.duration_ms) {
            uint32_t target_ms = (uint32_t)((uint64_t)lv_slider_get_value(s_np_slider) * s_ps.duration_ms / 1000u);
            s_seek_pending = true;
            s_seek_song_id = s_ps.song_id;
            s_seek_target_ms = target_ms;
            s_seek_until_ms = hb_time_uptime_ms() + 8000u;
            s_api->player_seek(target_ms);
            if (s_np_time_l) {
                uint32_t p = target_ms / 1000u;
                char buf[16];
                snprintf(buf, sizeof buf, "%lu:%02lu", (unsigned long)(p / 60), (unsigned long)(p % 60));
                set_text(s_np_time_l, buf);
            }
            lrc_sync_ui(target_ms);
        }
    }
}

static lv_obj_t *md3_transport_btn(lv_obj_t *parent, const char *sym, lv_event_cb_t cb,
                                   int w, int h, int radius, uint32_t bg, uint32_t fg,
                                   const lv_font_t *fnt, lv_obj_t **out_lbl)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, radius, 0);
    lv_obj_set_style_radius(b, radius > 14 ? radius - 4 : radius, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg == MD3_PRIMARY ? 0xFF9EA1 : MD3_SURF_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, fnt, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_obj_center(l);
    if (out_lbl) *out_lbl = l;
    return b;
}

static lv_obj_t *md3_chip_btn(lv_obj_t *parent, lv_event_cb_t cb, lv_obj_t **out_lbl)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 98, 34);
    lv_obj_set_style_radius(b, 17, 0);
    lv_obj_set_style_radius(b, 12, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, lv_color_hex(MD3_SURF_CONT), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(MD3_SURF_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_ext_click_area(b, 4);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
    lv_obj_center(l);
    if (out_lbl) *out_lbl = l;
    return b;
}

static void repeat_icon(void)
{
    if (!s_np_rep || !s_np_rep_lbl) return;
    int r = s_ps.repeat;
    lv_obj_set_style_bg_color(s_np_rep, lv_color_hex(r ? MD3_TONAL_ACTIVE : MD3_SURF_CONT), 0);
    lv_obj_set_style_text_color(s_np_rep_lbl, lv_color_hex(r == NCM_REPEAT_ONE ? MD3_PRIMARY :
                                                           r == NCM_REPEAT_ALL ? MD3_ON_TONAL : C_DIM), 0);
    set_text(s_np_rep_lbl, r == NCM_REPEAT_ONE ? LV_SYMBOL_REFRESH : LV_SYMBOL_LOOP);
}

static void on_repeat(lv_event_t *e)
{
    (void)e;
    if (!s_api || !s_api->player_set_repeat) return;
    int r = s_ps.repeat == NCM_REPEAT_OFF ? NCM_REPEAT_ALL : s_ps.repeat == NCM_REPEAT_ALL ? NCM_REPEAT_ONE : NCM_REPEAT_OFF;
    s_api->player_set_repeat(r);
    s_ps.repeat = r;
    repeat_icon();
    toast(r == NCM_REPEAT_ALL ? "列表循环" : r == NCM_REPEAT_ONE ? "单曲循环" : "顺序播放（不循环）");
}

static void on_dl_cur(lv_event_t *e)
{
    (void)e;
    if (!s_api || !s_api->dl_add || !s_ps.song_id) return;
    uint64_t id = s_ps.song_id;
    if (s_api->dl_is_kept(id)) { toast("这首歌已下载到本地"); return; }
    int n = s_api->dl_add(&id, 1);
    toast_dl_added(n, 1);
}

/* Full-bleed 240x432 Material 3 Expressive Now Playing layout:
   preserves the previous MD3E chrome, with a redesigned borderless 156x156 album cover + tap-to-fade synced lyrics and no quality badge. */
static void build_now(void)
{
    lv_label_set_text(s_title, "正在播放");
    lv_obj_set_flex_flow(s_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* 1. Seamless MD3E Top App Bar (240 x 44 — exact previous design) */
    lv_obj_t *top = lv_obj_create(s_body);
    lv_obj_set_size(top, 240, 44);
    lv_obj_set_style_bg_opa(top, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_pad_all(top, 0, 0);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *bk = lv_button_create(top);
    lv_obj_set_size(bk, 38, 30);
    lv_obj_align(bk, LV_ALIGN_LEFT_MID, 10, 1);
    lv_obj_set_style_radius(bk, 15, 0);
    lv_obj_set_style_radius(bk, 11, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(bk, lv_color_hex(MD3_SURF_CONT), 0);
    lv_obj_set_style_bg_color(bk, lv_color_hex(MD3_SURF_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(bk, 0, 0);
    lv_obj_set_style_shadow_width(bk, 0, 0);
    lv_obj_set_ext_click_area(bk, 6);
    lv_obj_add_event_cb(bk, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bkl = lv_label_create(bk);
    lv_label_set_text(bkl, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(bkl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(bkl, lv_color_hex(C_TEXT), 0);
    lv_obj_center(bkl);

    lv_obj_t *hdr = lv_label_create(top);
    lv_label_set_text(hdr, "正在播放");
    lv_obj_set_style_text_color(hdr, lv_color_hex(0xE8D0D2), 0);
    lv_obj_align(hdr, LV_ALIGN_CENTER, -2, 1);

    lv_obj_t *idx_pill = lv_obj_create(top);
    lv_obj_set_size(idx_pill, LV_SIZE_CONTENT, 24);
    lv_obj_set_style_min_width(idx_pill, 44, 0);
    lv_obj_align(idx_pill, LV_ALIGN_RIGHT_MID, -10, 1);
    lv_obj_set_style_radius(idx_pill, 12, 0);
    lv_obj_set_style_bg_color(idx_pill, lv_color_hex(MD3_SURF_CONT), 0);
    lv_obj_set_style_border_width(idx_pill, 0, 0);
    lv_obj_set_style_pad_hor(idx_pill, 8, 0);
    lv_obj_set_style_pad_ver(idx_pill, 0, 0);
    lv_obj_remove_flag(idx_pill, LV_OBJ_FLAG_SCROLLABLE);
    s_np_idx = lv_label_create(idx_pill);
    lv_label_set_text(s_np_idx, "");
    lv_obj_set_style_text_font(s_np_idx, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_np_idx, lv_color_hex(MD3_PRIMARY), 0);
    lv_obj_center(s_np_idx);

    /* 2. Interactive Hero Stage (220 x 160): opaque dark surface prevents parent gradient redraws during fade! */
    s_art_stage = lv_obj_create(s_body);
    lv_obj_set_size(s_art_stage, 220, COVER_SZ + 4);
    lv_obj_set_style_margin_top(s_art_stage, 4, 0);
    lv_obj_set_style_bg_color(s_art_stage, lv_color_hex(MD3_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_art_stage, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_art_stage, 0, 0);
    lv_obj_set_style_border_width(s_art_stage, 0, 0);
    lv_obj_set_style_pad_all(s_art_stage, 0, 0);
    lv_obj_remove_flag(s_art_stage, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_art_stage, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_art_stage, on_art_tap, LV_EVENT_CLICKED, NULL);

    /* 2a. Clean Borderless 156x156 Album Cover Card (no heavy software blur shadow -> 60fps+ fade!) */
    s_cov_box = lv_obj_create(s_art_stage);
    lv_obj_set_size(s_cov_box, COVER_SZ, COVER_SZ);
    lv_obj_align(s_cov_box, LV_ALIGN_CENTER, 0, -1);
    lv_obj_set_style_radius(s_cov_box, 20, 0);
    lv_obj_set_style_bg_color(s_cov_box, lv_color_hex(0x272125), 0);
    lv_obj_set_style_bg_grad_color(s_cov_box, lv_color_hex(0x191518), 0);
    lv_obj_set_style_bg_grad_dir(s_cov_box, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_width(s_cov_box, 1, 0);
    lv_obj_set_style_border_color(s_cov_box, lv_color_hex(0x3B3237), 0);
    lv_obj_set_style_shadow_width(s_cov_box, 0, 0);
    lv_obj_set_style_pad_all(s_cov_box, 0, 0);
    lv_obj_remove_flag(s_cov_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_cov_box, LV_OBJ_FLAG_CLICKABLE);

    /* Minimalist dark vinyl placeholder emblem (shown while cover loads or offline without cache) */
    s_np_art_ring = lv_obj_create(s_cov_box);
    lv_obj_set_size(s_np_art_ring, 82, 82);
    lv_obj_center(s_np_art_ring);
    lv_obj_set_style_radius(s_np_art_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_np_art_ring, lv_color_hex(0x3E343A), 0);
    lv_obj_set_style_bg_opa(s_np_art_ring, LV_OPA_50, 0);
    lv_obj_set_style_border_width(s_np_art_ring, 0, 0);
    lv_obj_set_style_pad_all(s_np_art_ring, 0, 0);
    lv_obj_remove_flag(s_np_art_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_np_art_ring, LV_OBJ_FLAG_CLICKABLE);

    s_np_art_core = lv_obj_create(s_np_art_ring);
    lv_obj_set_size(s_np_art_core, 54, 54);
    lv_obj_center(s_np_art_core);
    lv_obj_set_style_radius(s_np_art_core, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_np_art_core, lv_color_hex(0x1F1A1E), 0);
    lv_obj_set_style_border_width(s_np_art_core, 0, 0);
    lv_obj_set_style_pad_all(s_np_art_core, 0, 0);
    lv_obj_remove_flag(s_np_art_core, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_np_art_core, LV_OBJ_FLAG_CLICKABLE);

    s_np_art_note = lv_label_create(s_np_art_core);
    lv_label_set_text(s_np_art_note, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(s_np_art_note, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_np_art_note, lv_color_hex(MD3_ON_TONAL), 0);
    lv_obj_center(s_np_art_note);

    /* Real 156x156 RGB888 album cover with native LVGL radius_only A8 rounded corners */
    s_cov_img = lv_image_create(s_cov_box);
    lv_obj_set_size(s_cov_img, COVER_SZ, COVER_SZ);
    lv_obj_set_style_radius(s_cov_img, 20, 0);
    lv_obj_center(s_cov_img);
    lv_obj_remove_flag(s_cov_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_cov_img, LV_OBJ_FLAG_HIDDEN);

    /* 2b. Live Synced 5-Line Lyrics Overlay (220 x 160, sized for cjk16 line_height=22: 22+22+48+22+22+4*5=156) */
    s_lrc_panel = lv_obj_create(s_art_stage);
    lv_obj_set_size(s_lrc_panel, 220, COVER_SZ + 4);
    lv_obj_align(s_lrc_panel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_opa(s_lrc_panel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_lrc_panel, 0, 0);
    lv_obj_set_style_pad_hor(s_lrc_panel, 0, 0);
    lv_obj_set_style_pad_ver(s_lrc_panel, 2, 0);
    lv_obj_set_flex_flow(s_lrc_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_lrc_panel, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_lrc_panel, 5, 0);
    lv_obj_remove_flag(s_lrc_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_lrc_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_lrc_panel, LV_OBJ_FLAG_HIDDEN);

    static const uint32_t LRC_COLORS[5] = { 0x9C8A8E, 0xC8B6BA, 0xB09FA3, 0xC8B6BA, 0x9C8A8E };
    for (int i = 0; i < 5; i++) {
        lv_obj_t *ll = lv_label_create(s_lrc_panel);
        lv_obj_set_width(ll, 216);
        lv_obj_set_height(ll, i == 2 ? 48 : 22);
        lv_label_set_text(ll, "");
        lv_label_set_long_mode(ll, i == 2 ? LV_LABEL_LONG_CLIP : LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(ll, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(ll, lv_color_hex(LRC_COLORS[i]), 0);
        lv_obj_set_style_text_opa(ll, LRC_LINE_OPA[i], 0);
        lv_obj_set_style_text_line_space(ll, 2, 0);
        if (i == 2) {
            lv_label_set_recolor(ll, true);
            lv_obj_set_style_pad_top(ll, 13, 0);
        }
        s_lrc_lbl[i] = ll;
    }

    s_np_info = NULL;

    /* 3. Editorial Title & Artist + Online Favorite Heart Button */
    lv_obj_t *meta = lv_obj_create(s_body);
    lv_obj_set_size(meta, 206, 48);
    lv_obj_set_style_margin_top(meta, 10, 0);
    lv_obj_set_style_bg_opa(meta, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(meta, 0, 0);
    lv_obj_set_style_pad_all(meta, 0, 0);
    lv_obj_set_flex_flow(meta, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(meta, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(meta, 8, 0);
    lv_obj_remove_flag(meta, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *meta_txt = lv_obj_create(meta);
    lv_obj_set_height(meta_txt, 48);
    lv_obj_set_flex_grow(meta_txt, 1);
    lv_obj_set_style_bg_opa(meta_txt, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(meta_txt, 0, 0);
    lv_obj_set_style_pad_all(meta_txt, 0, 0);
    lv_obj_set_flex_flow(meta_txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(meta_txt, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(meta_txt, 2, 0);
    lv_obj_remove_flag(meta_txt, LV_OBJ_FLAG_SCROLLABLE);

    s_np_title = lv_label_create(meta_txt);
    lv_obj_set_width(s_np_title, LV_PCT(100));
    lv_label_set_text(s_np_title, "");
    lv_obj_set_style_text_color(s_np_title, lv_color_hex(0xF7E6E7), 0);
    lv_label_set_long_mode(s_np_title, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_np_artist = lv_label_create(meta_txt);
    lv_obj_set_size(s_np_artist, LV_PCT(100), 22);
    lv_label_set_text(s_np_artist, "");
    lv_obj_set_style_text_color(s_np_artist, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(s_np_artist, LV_LABEL_LONG_DOT);

    s_np_msg = lv_label_create(meta_txt);
    lv_obj_set_size(s_np_msg, LV_PCT(100), 22);
    lv_label_set_text(s_np_msg, "");
    lv_obj_set_style_text_color(s_np_msg, lv_color_hex(C_FAIL), 0);
    lv_label_set_long_mode(s_np_msg, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(s_np_msg, LV_OBJ_FLAG_HIDDEN);

    heart_init_bitmaps();
    s_np_like = lv_button_create(meta);
    lv_obj_set_size(s_np_like, 44, 44);
    lv_obj_set_style_radius(s_np_like, 22, 0);
    lv_obj_set_style_bg_opa(s_np_like, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(s_np_like, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_translate_y(s_np_like, 1, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(s_np_like, 0, 0);
    lv_obj_set_style_shadow_width(s_np_like, 0, 0);
    lv_obj_set_style_outline_width(s_np_like, 0, 0);
    lv_obj_set_style_pad_all(s_np_like, 0, 0);
    lv_obj_set_ext_click_area(s_np_like, 8);
    lv_obj_add_event_cb(s_np_like, on_like_tap, LV_EVENT_CLICKED, NULL);
    s_np_like_img = lv_image_create(s_np_like);
    lv_obj_set_size(s_np_like_img, HEART_SZ, HEART_SZ);
    lv_image_set_src(s_np_like_img, &s_heart_out_dsc);
    lv_obj_center(s_np_like_img);
    lv_obj_remove_flag(s_np_like_img, LV_OBJ_FLAG_CLICKABLE);

    /* 4. MD3E Thick Pill Progress Bar (exact previous design) */
    s_np_slider = lv_slider_create(s_body);
    lv_obj_set_size(s_np_slider, 204, 8);
    lv_obj_set_style_margin_top(s_np_slider, 8, 0);
    lv_obj_set_style_margin_bottom(s_np_slider, 4, 0);
    lv_slider_set_range(s_np_slider, 0, 1000);
    lv_obj_set_style_bg_color(s_np_slider, lv_color_hex(MD3_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_np_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_np_slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_np_slider, lv_color_hex(MD3_PRIMARY), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_np_slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_np_slider, lv_color_hex(MD3_THUMB), LV_PART_KNOB);
    lv_obj_set_style_radius(s_np_slider, 3, LV_PART_KNOB);
    lv_obj_set_style_pad_ver(s_np_slider, 6, LV_PART_KNOB);
    lv_obj_set_style_pad_hor(s_np_slider, -1, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s_np_slider, 14);
    lv_obj_add_event_cb(s_np_slider, on_slider, LV_EVENT_ALL, NULL);

    lv_obj_t *trow = lv_obj_create(s_body);
    lv_obj_set_size(trow, 206, 18);
    lv_obj_set_style_bg_opa(trow, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(trow, 0, 0);
    lv_obj_set_style_pad_all(trow, 0, 0);
    lv_obj_remove_flag(trow, LV_OBJ_FLAG_SCROLLABLE);

    s_np_time_l = lv_label_create(trow);
    lv_label_set_text(s_np_time_l, "0:00");
    lv_obj_set_style_text_font(s_np_time_l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_np_time_l, lv_color_hex(C_DIM), 0);
    lv_obj_align(s_np_time_l, LV_ALIGN_LEFT_MID, 0, 0);

    s_np_time_r = lv_label_create(trow);
    lv_label_set_text(s_np_time_r, "0:00");
    lv_obj_set_style_text_font(s_np_time_r, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_np_time_r, lv_color_hex(C_DIM), 0);
    lv_obj_align(s_np_time_r, LV_ALIGN_RIGHT_MID, 0, 0);

    /* 5. Signature MD3E Shape-Morphing Transport Controls (exact previous design: 52x52 + 68x54 + 52x52) */
    lv_obj_t *row = lv_obj_create(s_body);
    lv_obj_set_size(row, 206, 60);
    lv_obj_set_style_margin_top(row, 10, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    md3_transport_btn(row, LV_SYMBOL_PREV, on_prev, 52, 52, 26, MD3_SURF_HIGH, C_TEXT, &lv_font_montserrat_20, NULL);

    /* Play/Pause hero button: 68x54, morphs between pill (r=27) when paused and expressive squircle (r=18) when playing */
    s_np_play = md3_transport_btn(row, LV_SYMBOL_PLAY, on_playpause, 68, 54, 27, MD3_PRIMARY, MD3_ON_PRIMARY, &lv_font_montserrat_24, &s_np_play_lbl);
    lv_obj_align(s_np_play_lbl, LV_ALIGN_CENTER, 2, 0);

    /* Custom sleek rounded-pill Pause bars (6x20, radius=3) */
    s_np_pause_box = lv_obj_create(s_np_play);
    lv_obj_set_size(s_np_pause_box, 20, 22);
    lv_obj_center(s_np_pause_box);
    lv_obj_set_style_bg_opa(s_np_pause_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_np_pause_box, 0, 0);
    lv_obj_set_style_pad_all(s_np_pause_box, 0, 0);
    lv_obj_remove_flag(s_np_pause_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_np_pause_box, LV_OBJ_FLAG_CLICKABLE);
    for (int bi = 0; bi < 2; bi++) {
        lv_obj_t *bar = lv_obj_create(s_np_pause_box);
        lv_obj_set_size(bar, 6, 20);
        lv_obj_set_style_radius(bar, 3, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(MD3_ON_PRIMARY), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_pad_all(bar, 0, 0);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(bar, bi == 0 ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, bi == 0 ? 1 : -1, 0);
    }
    lv_obj_add_flag(s_np_pause_box, LV_OBJ_FLAG_HIDDEN);

    md3_transport_btn(row, LV_SYMBOL_NEXT, on_next, 52, 52, 26, MD3_SURF_HIGH, C_TEXT, &lv_font_montserrat_20, NULL);

    /* Reset cover/lyrics want ids so update_player_ui restores current song immediately */
    s_cov_want_id = 0;
    s_lrc_want_id = 0;
    s_lrc_dirty = true;
    s_lrc_fade = s_lrc_mode ? 255 : 0;

    /* 6. Bottom Expressive Tonal Action Chips (exact previous design) */
    lv_obj_t *row2 = lv_obj_create(s_body);
    lv_obj_set_size(row2, 206, 36);
    lv_obj_set_style_margin_top(row2, 12, 0);
    lv_obj_set_flex_flow(row2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row2, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(row2, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row2, 0, 0);
    lv_obj_set_style_pad_all(row2, 0, 0);
    lv_obj_remove_flag(row2, LV_OBJ_FLAG_SCROLLABLE);

    s_np_rep = md3_chip_btn(row2, on_repeat, &s_np_rep_lbl);
    s_np_dl  = md3_chip_btn(row2, on_dl_cur, &s_np_dl_lbl);

    like_ensure_loaded();
    like_refresh_btn();
}

static const char *level_name(const char *l)
{
    for (int i = 0; i < 5; i++) if (!strcmp(l, LEVELS[i])) {
        static const char *const n[] = { "标准", "较高", "极高", "无损", "Hi-Res" };
        return n[i];
    }
    return l;
}

static void update_player_ui(void)
{
    if (!s_api) return;
    s_api->player_get_status(&s_ps);
    s_ps_stamp_ms = hb_time_uptime_ms();
    bool playing = s_ps.state == NCM_PLAY_PLAYING || s_ps.state == NCM_PLAY_LOADING;
    const char *title = s_ps.title[0] ? s_ps.title : (s_ps.queue_len ? "..." : "未在播放");
    if (s_screen != SC_NOW) {
        set_text(s_mini_title, title);
        set_text(lv_obj_get_child(s_mini_play, 0), playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        return;
    }
    set_text(s_np_title, title);
    set_text(s_np_artist, s_ps.artist[0] ? s_ps.artist : "网易云音乐");

    /* Signature MD3E Play/Pause shape morph: 18px squircle + rounded pause bars while playing, 27px pill + play triangle while paused */
    if (s_np_play && s_np_play_lbl && s_np_pause_box) {
        if (playing) {
            lv_obj_add_flag(s_np_play_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_np_pause_box, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_np_play_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_np_pause_box, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_radius(s_np_play, playing ? 18 : 27, 0);
        lv_obj_set_style_bg_color(s_np_play, lv_color_hex(playing ? MD3_PRIMARY : MD3_PRIMARY_PAUSED), 0);
    }
    if (s_seek_pending) {
        int32_t diff = (int32_t)(s_ps.position_ms - s_seek_target_ms);
        if (diff < 0) diff = -diff;
        if (s_ps.song_id != s_seek_song_id ||
            s_ps.state == NCM_PLAY_STOPPED || s_ps.state == NCM_PLAY_ERROR ||
            diff <= 2500 ||
            (int32_t)(s_ps_stamp_ms - s_seek_until_ms) >= 0) {
            s_seek_pending = false;
        }
    }
    uint32_t disp_ms = s_seek_pending ? s_seek_target_ms : s_ps.position_ms;

    if (s_ps.song_id != s_cov_want_id) {
        cov_start_for_song(s_ps.song_id);
    }
    if (s_ps.song_id != s_lrc_want_id) {
        lrc_start_for_song(s_ps.song_id);
    }
    if (!s_dragging) lrc_sync_ui(disp_ms);
    like_ensure_loaded();
    like_refresh_btn();
    repeat_icon();

    if (s_np_dl && s_np_dl_lbl && s_api->dl_is_kept) {
        const char *dl_sym = LV_SYMBOL_DOWNLOAD;
        uint32_t bg = MD3_SURF_CONT, fg = C_TEXT;
        ncm_dl_status_t st;
        if (s_ps.song_id && s_api->dl_is_kept(s_ps.song_id)) {
            dl_sym = LV_SYMBOL_OK;
            bg = MD3_OK_BG; fg = C_OK;
        } else if (s_ps.song_id && s_api->dl_status) {
            s_api->dl_status(&st);
            if (st.current_id == s_ps.song_id && st.current_size) {
                bg = MD3_TONAL_ACTIVE; fg = MD3_ON_TONAL;
            }
        }
        lv_obj_set_style_bg_color(s_np_dl, lv_color_hex(bg), 0);
        lv_obj_set_style_text_color(s_np_dl_lbl, lv_color_hex(fg), 0);
        set_text(s_np_dl_lbl, dl_sym);
    }

    if (!s_dragging && s_ps.duration_ms) {
        int32_t v = (int32_t)((uint64_t)disp_ms * 1000u / s_ps.duration_ms);
        if (v != lv_slider_get_value(s_np_slider)) lv_slider_set_value(s_np_slider, v, LV_ANIM_OFF);
    }

    char buf[96];
    uint32_t p = disp_ms / 1000u, d = s_ps.duration_ms / 1000u;
    if (!s_dragging) {
        snprintf(buf, sizeof buf, "%lu:%02lu", (unsigned long)(p / 60), (unsigned long)(p % 60));
        set_text(s_np_time_l, buf);
    }
    snprintf(buf, sizeof buf, "%lu:%02lu", (unsigned long)(d / 60), (unsigned long)(d % 60));
    set_text(s_np_time_r, buf);
    if (s_ps.queue_len > 0) snprintf(buf, sizeof buf, "%d/%d", (int)s_ps.queue_index + 1, (int)s_ps.queue_len);
    else snprintf(buf, sizeof buf, "—");
    set_text(s_np_idx, buf);

    if (s_ps.codec[0]) {
        if (s_ps.buffered_pct < 100)
            snprintf(buf, sizeof buf, "%s %luk · %lu%%", !strcmp(s_ps.codec, "flac") ? "FLAC" : "MP3",
                     (unsigned long)(s_ps.bitrate / 1000u), (unsigned long)s_ps.buffered_pct);
        else
            snprintf(buf, sizeof buf, "%s · %s %luk", level_name(s_ps.level),
                     !strcmp(s_ps.codec, "flac") ? "FLAC" : "MP3", (unsigned long)(s_ps.bitrate / 1000u));
        set_text(s_np_info, buf);
    } else if (s_ps.state == NCM_PLAY_LOADING) {
        set_text(s_np_info, "正在缓冲...");
    } else {
        set_text(s_np_info, level_name(s_level));
    }

    if (s_np_msg) {
        bool show_err = (s_ps.state == NCM_PLAY_ERROR) && s_ps.message[0];
        if (show_err) {
            set_text(s_np_msg, s_ps.message);
            lv_obj_remove_flag(s_np_msg, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_np_msg, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* ---- DOWNLOADS ------------------------------------------------------------------
   One list: the download queue first (status icon, progress bar, tap for
   pause / resume / cancel), then the downloaded songs (green check; tap plays,
   long press deletes). Every 400 ms the list is brought up to date in place:
   each song keeps its row (rows are matched by song id), so a finished
   download moves one row instead of rebuilding the list. LVGL objects are
   slow to make on the nano (a few ms each), so only the head of the queue and
   a page of downloads get rows. */

#define DQ_SHOW 10                 /* queue rows listed */
#define DL_PAGE 15                 /* downloaded songs added per "加载更多" */
#define DL_ROWS_MAX 150            /* downloaded songs listed at most */

typedef struct { lv_obj_t *icon, *title, *sub, *bar; } dq_row_t;
typedef struct { uint64_t id; lv_obj_t *btn; dq_row_t r; } dl_rowref_t;
static ncm_dl_item_t s_dq[DQ_SHOW];            /* queue head, in list order */
static ncm_dl_item_t s_dq_seen[DQ_SHOW];       /* what each queue row shows */
static dl_rowref_t s_dqr[DQ_SHOW], s_dlr[DL_ROWS_MAX];
static int s_dqn, s_dln;                         /* rows made */
static int s_dq_shown, s_dq_total;
static int s_kept_n = -1;                      /* songs in s_ids (-1: read again) */
static int s_dl_want;                          /* downloaded songs to list */
static lv_obj_t *s_dl_list, *s_dl_more, *s_dl_pause_all, *s_dl_cancel_all, *s_dl_sync;
static lv_obj_t *s_q_hdr, *s_q_rest, *s_k_hdr, *s_k_empty, *s_k_play;
static int s_dl_unsynced = -1;     /* downloads not in the iPod's music library yet */
static bool s_long_pressed;
static lv_obj_t *s_dl_mbox;
static uint64_t s_dl_del_id;
static uint64_t s_dl_act_id;

static const char *dl_reason(const ncm_dl_item_t *it, char *buf, size_t n)
{
    switch (it->reason) {
    case NCM_DLR_UNAVAILABLE: snprintf(buf, n, "失败：无版权或需要会员（%ld）", (long)it->code); break;
    case NCM_DLR_TRIAL: snprintf(buf, n, "失败：只能试听，无法下载完整版"); break;
    case NCM_DLR_STORAGE: snprintf(buf, n, "失败：无法写入 iPod 存储"); break;
    case NCM_DLR_FORMAT: snprintf(buf, n, "失败：音频格式不受支持（不是 MP3 / FLAC）"); break;
    default: snprintf(buf, n, "失败：网络错误"); break;
    }
    return buf;
}

/* icon, colour, sub-line and bar for one queue item */
static void dq_row_update(dq_row_t *r, const ncm_dl_item_t *it)
{
    const char *icon = LV_SYMBOL_DOWNLOAD;
    uint32_t color = C_BLUE;
    char sub[160];
    unsigned pct = it->total ? (unsigned)((uint64_t)it->got * 100u / it->total) : 0;
    bool bar = false;
    switch (it->state) {
    case NCM_DL_QUEUED:
        if (it->flags & NCM_DLF_VIA_PLAYER) {
            snprintf(sub, sizeof sub, "随在线播放保存 %u%%", pct);
            bar = true;
        } else {
            icon = LV_SYMBOL_BULLET; color = C_DIM;
            snprintf(sub, sizeof sub, "等待下载%s%s", it->artist[0] ? " · " : "", it->artist);
        }
        break;
    case NCM_DL_ACTIVE:
        if (it->flags & NCM_DLF_VIA_PLAYER) {
            snprintf(sub, sizeof sub, "随在线播放保存 %u%%", pct);
        } else if (it->flags & NCM_DLF_WAITING) {
            color = C_AMBER;
            snprintf(sub, sizeof sub, "在线播放占用网络，稍后继续 · %u%%", pct);
        } else if (it->total) {
            snprintf(sub, sizeof sub, "下载中 %u%% · %lu.%lu / %lu.%lu MB", pct,
                     (unsigned long)(it->got >> 20), (unsigned long)((it->got & 0xfffff) * 10u >> 20),
                     (unsigned long)(it->total >> 20), (unsigned long)((it->total & 0xfffff) * 10u >> 20));
        } else snprintf(sub, sizeof sub, "准备下载...");
        bar = true;
        break;
    case NCM_DL_PAUSED:
        icon = LV_SYMBOL_PAUSE; color = C_AMBER;
        snprintf(sub, sizeof sub, "已暂停（点按继续）");
        break;
    default:
        icon = LV_SYMBOL_CLOSE; color = C_FAIL;
        dl_reason(it, sub, sizeof sub);
        break;
    }
    set_text(r->icon, icon);
    lv_obj_set_style_text_color(r->icon, lv_color_hex(color), 0);
    char title[80];
    if (it->title[0]) set_text(r->title, it->title);
    else { snprintf(title, sizeof title, "歌曲 %llu", (unsigned long long)it->id); set_text(r->title, title); }
    set_text(r->sub, sub);
    lv_obj_set_style_text_color(r->sub, lv_color_hex(it->state == NCM_DL_FAILED ? 0xfca5a5 : C_DIM), 0);
    if (bar) {
        lv_obj_remove_flag(r->bar, LV_OBJ_FLAG_HIDDEN);
        if (lv_bar_get_value(r->bar) != (int32_t)pct) lv_bar_set_value(r->bar, (int32_t)pct, LV_ANIM_OFF);
    } else lv_obj_add_flag(r->bar, LV_OBJ_FLAG_HIDDEN);
}

/* a list row: [icon] title / sub-line / (bar). Fixed height, children placed
   by hand: nested flex rows with content-sized, wrapping labels made LVGL lay
   a long list out over and over (35 queued + 27 downloaded songs took 8 s). */
static lv_obj_t *dl_row(const char *icon, uint32_t icolor, dq_row_t *out, bool bar)
{
    lv_obj_t *b = lv_list_add_button(s_dl_list, NULL, NULL);
    lv_obj_set_layout(b, LV_LAYOUT_NONE);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    int32_t lh = lv_font_get_line_height(lv_obj_get_style_text_font(b, LV_PART_MAIN));
    lv_obj_set_style_pad_ver(b, 6, 0);
    lv_obj_set_style_pad_left(b, 32, 0);
    lv_obj_set_height(b, 6 + lh + 2 + lh + (bar ? 8 : 0) + 6 + lv_obj_get_style_border_width(b, LV_PART_MAIN));
    lv_obj_set_style_bg_color(b, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), 0);
    out->icon = lv_label_create(b);
    lv_label_set_text(out->icon, icon);
    lv_obj_set_style_text_font(out->icon, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(out->icon, lv_color_hex(icolor), 0);
    lv_obj_align(out->icon, LV_ALIGN_LEFT_MID, -24, 0);
    out->title = lv_label_create(b);
    lv_label_set_long_mode(out->title, LV_LABEL_LONG_DOT);
    lv_obj_set_size(out->title, LV_PCT(100), lh);
    lv_label_set_text(out->title, "");
    out->sub = lv_label_create(b);
    lv_label_set_long_mode(out->sub, LV_LABEL_LONG_DOT);
    lv_obj_set_size(out->sub, LV_PCT(100), lh);
    lv_obj_set_pos(out->sub, 0, lh + 2);
    lv_obj_set_style_text_color(out->sub, lv_color_hex(C_DIM), 0);
    lv_label_set_text(out->sub, "");
    out->bar = NULL;
    if (bar) {
        out->bar = lv_bar_create(b);
        lv_obj_set_size(out->bar, LV_PCT(100), 4);
        lv_obj_set_pos(out->bar, 0, 2 * lh + 6);
        lv_obj_remove_flag(out->bar, LV_OBJ_FLAG_CLICKABLE);
        lv_bar_set_range(out->bar, 0, 100);
        lv_obj_set_style_bg_color(out->bar, lv_color_hex(MD3_TRACK), 0);
        lv_obj_set_style_bg_color(out->bar, lv_color_hex(MD3_PRIMARY), LV_PART_INDICATOR);
        lv_obj_add_flag(out->bar, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_add_event_cb(b, on_row_pressed, LV_EVENT_PRESSED, NULL);
    return b;
}

static lv_obj_t *dl_header(const char *text)
{
    lv_obj_t *h = lv_list_add_text(s_dl_list, text);
    lv_label_set_long_mode(h, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_bg_opa(h, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(h, 0, 0);
    lv_obj_set_style_text_color(h, lv_color_hex(C_DIM), 0);
    lv_obj_set_style_pad_hor(h, 8, 0);
    lv_obj_set_style_pad_ver(h, 4, 0);
    return h;
}

/* ---- queue item actions ---- */

static void dl_mbox_close(void)
{
    if (s_dl_mbox) { lv_msgbox_close(s_dl_mbox); s_dl_mbox = NULL; }
    s_dl_del_id = 0;
    s_dl_act_id = 0;
}

static void on_dq_action(lv_event_t *e)
{
    int op = (int)(intptr_t)lv_event_get_user_data(e);
    if (op && s_dl_act_id && s_api->dl_ctl) s_api->dl_ctl(s_dl_act_id, op);
    dl_mbox_close();
}

static lv_obj_t *mbox_button(const char *text, lv_event_cb_t cb, intptr_t ud, uint32_t color)
{
    lv_obj_t *b = lv_msgbox_add_footer_button(s_dl_mbox, text);
    if (color) lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)ud);
    return b;
}

/* index of the row whose button got the event, -1 if none */
static int row_of(const dl_rowref_t *rows, int n, lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    for (int i = 0; i < n; i++) if (rows[i].btn == b) return i;
    return -1;
}

static void on_dq_row(lv_event_t *e)
{
    if (!tap_ok(e) || s_dl_mbox) return;
    int i = row_of(s_dqr, s_dqn, e);
    if (i < 0 || i >= s_dq_shown) return;
    const ncm_dl_item_t *it = &s_dq[i];
    s_dl_act_id = it->id;
    s_dl_mbox = lv_msgbox_create(NULL);
    lv_obj_set_width(s_dl_mbox, 228);
    char t[96];
    snprintf(t, sizeof t, "%s", it->title[0] ? it->title : "这首歌");
    lv_msgbox_add_text(s_dl_mbox, t);
    if (it->state == NCM_DL_PAUSED) mbox_button("继续", on_dq_action, NCM_DL_OP_RESUME, C_BLUE);
    else if (it->state == NCM_DL_FAILED) mbox_button("重试", on_dq_action, NCM_DL_OP_RESUME, C_BLUE);
    else mbox_button("暂停", on_dq_action, NCM_DL_OP_PAUSE, 0x4b5563);
    mbox_button(it->state == NCM_DL_FAILED ? "移除" : "取消下载", on_dq_action, NCM_DL_OP_CANCEL, C_RED);
    mbox_button("关闭", on_dq_action, 0, 0);
}

/* ---- downloaded songs ---- */

static void on_dl_song(lv_event_t *e)
{
    if (s_long_pressed) { s_long_pressed = false; return; }
    int i = row_of(s_dlr, s_dln, e);
    if (tap_ok(e) && i >= 0 && i < s_nids) play_ids(i);
}

static void on_dl_del(lv_event_t *e)
{
    bool del = (bool)(intptr_t)lv_event_get_user_data(e);
    if (del && s_dl_del_id) {
        s_api->dl_remove(s_dl_del_id);
        s_kept_n = -1;              /* the list is read again on the next tick */
    }
    dl_mbox_close();
}

static void on_dl_long(lv_event_t *e)
{
    s_long_pressed = true;
    int i = row_of(s_dlr, s_dln, e);
    if (s_dl_mbox || i < 0) return;
    s_dl_del_id = s_dlr[i].id;
    s_dl_mbox = lv_msgbox_create(NULL);
    lv_obj_set_width(s_dl_mbox, 220);
    lv_msgbox_add_text(s_dl_mbox, "删除这首已下载的歌曲？");
    mbox_button("删除", on_dl_del, 1, C_RED);
    mbox_button("取消", on_dl_del, 0, 0);
}

static void kept_fill(dq_row_t *r, uint64_t id)
{
    char title[128], artist[128], sub[160];
    uint32_t dur = 0;
    if (!s_api->dl_meta(id, title, sizeof title, artist, sizeof artist, &dur)) {
        snprintf(title, sizeof title, "%llu", (unsigned long long)id);
        artist[0] = 0;
    }
    snprintf(sub, sizeof sub, "%s · %lu:%02lu", artist, (unsigned long)(dur / 60000u), (unsigned long)(dur / 1000u % 60u));
    set_text(r->title, title);
    set_text(r->sub, sub);
}

static void dl_refresh(void);
static void on_dl_more(lv_event_t *e)
{
    if (!tap_ok(e)) return;
    s_dl_want += DL_PAGE;
    if (s_dl_want > DL_ROWS_MAX) s_dl_want = DL_ROWS_MAX;
    dl_refresh();
}
static void on_dl_play_all(lv_event_t *e) { if (tap_ok(e)) play_ids(0); }

/* ---- the iPod's own music library ----
   Downloads play only in this app. Music Sync (NanoSYNC) adds them to the
   iPod's "Music": the button asks the service to leave it a request and to
   have the resident open it on the next return to the Home screen. */

static void dl_sync_update(void)
{
    if (!s_dl_sync) return;
    s_dl_unsynced = s_api->dl_unsynced ? s_api->dl_unsynced() : -1;
    if (s_dl_unsynced > 0) {
        char t[64];
        snprintf(t, sizeof t, LV_SYMBOL_AUDIO "  加入 iPod“音乐”（%d 首）", s_dl_unsynced);
        set_text(lv_obj_get_child(s_dl_sync, 0), t);
        lv_obj_remove_flag(s_dl_sync, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_dl_sync, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_dl_sync_answer(lv_event_t *e)
{
    bool yes = (bool)(intptr_t)lv_event_get_user_data(e);
    dl_mbox_close();
    if (!yes) return;
    if (s_api->musicsync(NCM_MS_REQUEST)) toast("请按 Home 键：Music Sync 会自动打开并开始同步");
    else toast("无法写入同步请求");
}

static void on_dl_sync(lv_event_t *e)
{
    (void)e;
    if (s_dl_mbox || !s_api->musicsync) return;
    s_dl_mbox = lv_msgbox_create(NULL);
    lv_obj_set_width(s_dl_mbox, 220);
    if (!s_api->musicsync(NCM_MS_INSTALLED)) {
        lv_msgbox_add_text(s_dl_mbox, "需要先安装 Music Sync 应用。\n\n"
                                      "也可以把 iPod 连到 Mac，用 NanoNCM 的 tools/ipod_import.py --netease 导入。");
        mbox_button("好", on_dl_sync_answer, 0, 0);
        return;
    }
    char t[300];
    snprintf(t, sizeof t, "把 %d 首下载加入 iPod 的“音乐”？\n\n点“同步”后按 Home 键，Music Sync 会自动打开并开始同步，"
                          "完成后按提示重启 iPod。\n\nFLAC 格式的歌无法在 iPod 上转换，请在 Mac 上用 ipod_import.py 导入。",
             s_dl_unsynced);
    lv_msgbox_add_text(s_dl_mbox, t);
    mbox_button("同步", on_dl_sync_answer, 1, C_OK);
    mbox_button("取消", on_dl_sync_answer, 0, 0);
}

/* ---- whole list ---- */

static void dl_status_text(const ncm_dl_status_t *st)
{
    char buf[160];
    int k = snprintf(buf, sizeof buf, "已下载 %d 首 · %lu MB", (int)st->kept_songs, (unsigned long)st->kept_mb);
    if (st->kept_songs && s_dl_unsynced == 0)
        k += snprintf(buf + k, sizeof buf - (size_t)k, "，都已在 iPod“音乐”里");
    if (s_dq_total)
        snprintf(buf + k, sizeof buf - (size_t)k, "\n队列 %d 首：下载中/等待 %d，暂停 %d，失败 %d", s_dq_total,
                 (int)st->pending, (int)st->paused, (int)st->failed);
    set_text(s_dl_status, buf);
    if (s_dl_btns) {
        if (s_dq_total) lv_obj_remove_flag(s_dl_btns, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_dl_btns, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_dl_pause_all)
        set_text(lv_obj_get_child(s_dl_pause_all, 0),
                 st->pending ? LV_SYMBOL_PAUSE " 全部暂停" : LV_SYMBOL_PLAY " 全部继续");
}

static bool id_in(const uint64_t *ids, int from, int m, uint64_t id)
{
    for (int k = from; k < m; k++) if (ids[k] == id) return true;
    return false;
}

/* rows[0..*n) sit in the list from child index `base`, in order. Make them
   show ids[0..m) (m <= the arrays' size): a song keeps its row; a new song
   takes a row whose song left, else gets a new row; rows left over go. seen,
   for queue rows, is what each row shows (cleared for a row given a new song). */
static void reconcile(dl_rowref_t *rows, ncm_dl_item_t *seen, int *n, const uint64_t *ids, int m, int base)
{
    for (int i = 0; i < m; i++) {
        int j = i;
        while (j < *n && rows[j].id != ids[i]) j++;
        if (j == *n) {
            for (j = *n - 1; j >= i && id_in(ids, i + 1, m, rows[j].id); j--) {}
            if (j < i) {            /* every row is still needed: a new one (*n < m here) */
                j = (*n)++;
                if (seen) {
                    rows[j].btn = dl_row(LV_SYMBOL_BULLET, C_DIM, &rows[j].r, true);
                    lv_obj_add_event_cb(rows[j].btn, on_dq_row, LV_EVENT_CLICKED, NULL);
                } else {
                    rows[j].btn = dl_row(LV_SYMBOL_OK, C_OK, &rows[j].r, false);
                    lv_obj_add_event_cb(rows[j].btn, on_dl_song, LV_EVENT_CLICKED, NULL);
                    lv_obj_add_event_cb(rows[j].btn, on_dl_long, LV_EVENT_LONG_PRESSED, NULL);
                }
            }
            rows[j].id = ids[i];
            if (seen) memset(&seen[j], 0, sizeof seen[j]);
            else kept_fill(&rows[j].r, ids[i]);
        }
        if (j != i) {
            dl_rowref_t t = rows[i]; rows[i] = rows[j]; rows[j] = t;
            if (seen) { ncm_dl_item_t u = seen[i]; seen[i] = seen[j]; seen[j] = u; }
        }
        if (lv_obj_get_index(rows[i].btn) != base + i) lv_obj_move_to_index(rows[i].btn, base + i);
    }
    while (*n > m) lv_obj_delete(rows[--*n].btn);
}

static void show_if(lv_obj_t *o, bool on)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) != on) return;
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/* every 400 ms on this screen (and right after a change): bring the list up to date */
static void dl_refresh(void)
{
    if (!s_dl_list) return;
    ncm_dl_status_t st;
    s_api->dl_status(&st);
    char h[96];

    /* the queue */
    s_dq_total = s_api->dl_queue(s_dq, 0, DQ_SHOW);
    s_dq_shown = s_dq_total < DQ_SHOW ? s_dq_total : DQ_SHOW;
    uint64_t qids[DQ_SHOW];
    for (int i = 0; i < s_dq_shown; i++) qids[i] = s_dq[i].id;
    reconcile(s_dqr, s_dq_seen, &s_dqn, qids, s_dq_shown, lv_obj_get_index(s_q_hdr) + 1);
    for (int i = 0; i < s_dqn; i++)
        if (memcmp(&s_dq_seen[i], &s_dq[i], sizeof s_dq[i])) {
            s_dq_seen[i] = s_dq[i];
            dq_row_update(&s_dqr[i].r, &s_dq[i]);
        }
    show_if(s_q_hdr, s_dq_total > 0);
    if (s_dq_total) { snprintf(h, sizeof h, "下载队列 · %d 首", s_dq_total); set_text(s_q_hdr, h); }
    show_if(s_q_rest, s_dq_total > s_dq_shown);
    if (s_dq_total > s_dq_shown) {
        snprintf(h, sizeof h, "……还有 %d 首在队列中", s_dq_total - s_dq_shown);
        set_text(s_q_rest, h);
    }

    /* the downloaded songs: read again when their number changed */
    bool kept_changed = s_kept_n != (int)st.kept_songs;
    if (kept_changed) {
        s_nids = s_kept_n = s_api->dl_list(s_ids, MAX_IDS);
        dl_sync_update();
        snprintf(h, sizeof h, "已下载 · %d 首", s_kept_n);
        set_text(s_k_hdr, h);
        show_if(s_k_empty, s_kept_n == 0);
        show_if(s_k_play, s_kept_n > 0);
    }
    int want = s_dl_want < s_nids ? s_dl_want : s_nids;
    if (kept_changed || want != s_dln) reconcile(s_dlr, NULL, &s_dln, s_ids, want, lv_obj_get_index(s_k_play) + 1);
    show_if(s_dl_more, s_dln < s_nids && s_dln < DL_ROWS_MAX);    /* new rows go before it: it stays last */
    dl_status_text(&st);
}
static void on_dl_pause_all(lv_event_t *e)
{
    (void)e;
    if (!s_api->dl_ctl) return;
    ncm_dl_status_t st;
    s_api->dl_status(&st);
    s_api->dl_ctl(0, st.pending ? NCM_DL_OP_PAUSE : NCM_DL_OP_RESUME);
    toast(st.pending ? "已暂停全部下载" : "已继续全部下载");
}

static void on_dl_cancel_all_yes(lv_event_t *e)
{
    bool yes = (bool)(intptr_t)lv_event_get_user_data(e);
    if (yes && s_api->dl_ctl) { s_api->dl_ctl(0, NCM_DL_OP_CANCEL); toast("已取消全部下载"); }
    dl_mbox_close();
}
static void on_dl_cancel_all(lv_event_t *e)
{
    (void)e;
    if (s_dl_mbox) return;
    s_dl_mbox = lv_msgbox_create(NULL);
    lv_obj_set_width(s_dl_mbox, 220);
    lv_msgbox_add_text(s_dl_mbox, "取消队列中的全部下载？已下载的歌曲不受影响。");
    mbox_button("全部取消", on_dl_cancel_all_yes, 1, C_RED);
    mbox_button("返回", on_dl_cancel_all_yes, 0, 0);
}

/* leaving the screen: its objects are gone */
static void dl_leave(void)
{
    dl_mbox_close();
    s_dl_list = s_dl_more = s_dl_pause_all = s_dl_cancel_all = s_dl_sync = NULL;
    s_q_hdr = s_q_rest = s_k_hdr = s_k_empty = s_k_play = NULL;
    s_dqn = s_dln = s_dq_shown = s_dq_total = 0;
    s_kept_n = -1;
    s_tr_cached_pl = 0;
}

static void build_downloads(void)
{
    lv_label_set_text(s_title, "下载管理");
    s_dl_status = NULL; s_dl_btns = NULL;
    dl_leave();
    if (!s_api || !s_api->dl_list || !s_api->dl_queue) { label(s_body, "服务版本过旧，请重启 iPod", C_TEXT); return; }
    s_dl_status = label(s_body, "", C_DIM);
    s_dl_btns = btn_row();
    s_dl_pause_all = row_button(s_dl_btns, LV_SYMBOL_PAUSE " 全部暂停", on_dl_pause_all, 0x374151);
    s_dl_cancel_all = row_button(s_dl_btns, LV_SYMBOL_CLOSE " 全部取消", on_dl_cancel_all, 0x374151);
    lv_obj_set_height(s_dl_pause_all, 36);
    lv_obj_set_height(s_dl_cancel_all, 36);
    s_dl_sync = button(s_body, "", on_dl_sync, NULL, C_OK);
    lv_obj_set_height(s_dl_sync, 36);
    lv_obj_add_flag(s_dl_sync, LV_OBJ_FLAG_HIDDEN);
    s_dl_list = list();
    /* fixed parts; the rows go between them */
    s_q_hdr = dl_header("");
    s_q_rest = dl_header("");
    s_k_hdr = dl_header("");
    s_k_empty = dl_header("还没有下载完成的歌曲。在歌单页点“下载全部”，或在正在播放页点下载按钮。");
    s_k_play = lv_list_add_button(s_dl_list, LV_SYMBOL_PLAY, "播放全部已下载");
    lv_obj_set_style_bg_color(s_k_play, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_text_color(s_k_play, lv_color_hex(C_TEXT), 0);
    lv_obj_add_event_cb(s_k_play, on_row_pressed, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_k_play, on_dl_play_all, LV_EVENT_CLICKED, NULL);
    s_dl_more = lv_list_add_button(s_dl_list, LV_SYMBOL_DOWN, "加载更多");
    lv_obj_set_style_bg_color(s_dl_more, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_text_color(s_dl_more, lv_color_hex(C_DIM), 0);
    lv_obj_add_event_cb(s_dl_more, on_row_pressed, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_dl_more, on_dl_more, LV_EVENT_CLICKED, NULL);
    s_dl_want = DL_PAGE;
    dl_refresh();
}

/* ---- frame / build --------------------------------------------------------------- */

static void build(screen_t sc)
{
    if (sc != SC_SEARCH) drop_floating();
    lv_obj_set_flex_align(s_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    switch (sc) {
    case SC_HOME: build_home(); break;
    case SC_LOGIN: build_login(); break;
    case SC_PLAYLISTS: build_playlists(); break;
    case SC_TRACKS: build_tracks(); break;
    case SC_SEARCH: build_search(); break;
    case SC_NOW: build_now(); update_player_ui(); break;
    case SC_CACHE: build_cache(); break;
    case SC_DOWNLOADS: build_downloads(); break;
    }
}

/* The CJK font is a service asset in parts (no 1.4 MB block needed). If it
   cannot be loaded now (memory, a busy disk), the UI starts with the built-in
   font and on_frame tries again. */
static int s_font_tries;
static uint32_t s_font_retry_ms;
static bool load_cjk(void)
{
    uint32_t len = 0, part = 0;
    const void *const *parts = s_api->asset_parts ? s_api->asset_parts("cjk16.bin", &len, &part) : NULL;
    const lv_font_t *f = parts ? nn_font_from_parts(parts, part, len, &lv_font_montserrat_16) : NULL;
    if (!f) {
        nano_log("app: CJK font not available (try %d, os free %lu KB largest %lu KB)", s_font_tries + 1,
                 (unsigned long)(nano_os_heap_free() >> 10), (unsigned long)(nano_os_heap_largest() >> 10));
        return false;
    }
    s_font = f;
    return true;
}

static void font_retry(uint32_t now)
{
    if (s_font != &lv_font_montserrat_16 || s_font_tries >= 10 || now - s_font_retry_ms < 3000) return;
    s_font_retry_ms = now;
    s_font_tries++;
    if (!load_cjk()) return;
    nano_log("app: CJK font loaded on retry %d", s_font_tries);
    lv_obj_set_style_text_font(lv_screen_active(), s_font, 0);    /* children inherit it */
    lv_obj_set_style_text_font(lv_layer_top(), s_font, 0);
}

static void on_frame(void)
{
    uint32_t now = hb_time_uptime_ms();
    /* High-FPS (~30fps) liquid gradient lyric sweep runs independently of the 100ms UI tick */
    if (s_api && s_screen == SC_NOW && s_lrc_mode && s_lrc_fade > 127 &&
        !s_dragging && !s_seek_pending &&
        s_lrc_state == LRC_READY && s_ps.state == NCM_PLAY_PLAYING && (now - s_last_lrc_ms >= 33u)) {
        s_last_lrc_ms = now;
        uint32_t est = s_ps.position_ms + (now - s_ps_stamp_ms);
        if (s_ps.duration_ms && est > s_ps.duration_ms) est = s_ps.duration_ms;
        lrc_sync_ui(est);
    }
    if (now - s_last_ms < 100) return;
    s_last_ms = now;
    toast_tick(now);
    static uint32_t s_mem_log_ms;
    if (now - s_mem_log_ms >= 30000) {
        s_mem_log_ms = now;
        unsigned long used = 0, peak = 0;
        int pools = 0;
        nano_malloc_stats(&used, &peak, &pools);
        nano_log("app: heap used %lu KB peak %lu KB in %d pools, os free %lu KB largest %lu KB",
                 used >> 10, peak >> 10, pools, (unsigned long)(nano_os_heap_free() >> 10),
                 (unsigned long)(nano_os_heap_largest() >> 10));
    }
    if (!s_api) return;
    font_retry(now);
    poll_requests();
    cov_poll_http();
    ava_poll_http();
    qr_tick();
    uint32_t poll_ms = (s_screen == SC_NOW) ? 200u : 400u;
    if (now - s_last_status_ms >= poll_ms) {
        s_last_status_ms = now;
        update_player_ui();
        if (s_screen == SC_DOWNLOADS) dl_refresh();
        if (s_screen == SC_HOME && s_home_bt >= 0) {     /* follow the PAN link */
            nn_bt_status_t bt;
            s_api->net->bt_get_status(&bt);
            if ((bt.state == NN_BT_ONLINE) != (s_home_bt == NN_BT_ONLINE)) show(SC_HOME);
            else if (bt.state != NN_BT_ONLINE && bt.state != s_home_bt) {
                s_home_bt = bt.state;
                lv_label_set_text(s_home_status, bt_offline_text(&bt));
            }
        }
    }
}

static void on_mini(lv_event_t *e) { (void)e; if (s_screen != SC_NOW) go(SC_NOW); }

void lv_app_main(void)
{
    const char *err = NULL;
    nanonet_app_heap_init();
    s_api = ncm_connect(&err);
    if (s_api && s_api->log) nano_log_attach(s_api->log);
    if (s_api) nano_log("app: start, code %p, hb_shared %p, screen obj %p, service %p",
                        (void *)lv_app_main, (void *)hb_shared, (void *)lv_screen_active(), (void *)s_api);
    if (s_api) {
        load_cjk();
        /* a sync request this app left behind (Music Sync never opened) */
        if (s_api->musicsync) s_api->musicsync(NCM_MS_CANCEL);
    }

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(C_TEXT), 0);
    lv_obj_set_style_text_font(scr, s_font, 0);
    lv_obj_set_style_text_font(lv_layer_top(), s_font, 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_pad_row(scr, 0, 0);

    s_bar = lv_obj_create(scr);
    lv_obj_set_size(s_bar, LV_PCT(100), 42);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(MD3_SURF_CONT), 0);
    lv_obj_set_style_radius(s_bar, 0, 0);
    lv_obj_set_style_border_width(s_bar, 0, 0);
    lv_obj_set_style_pad_all(s_bar, 4, 0);
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_SCROLLABLE);
    s_back = lv_button_create(s_bar);
    lv_obj_set_size(s_back, 36, 30);
    lv_obj_align(s_back, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_set_style_radius(s_back, 15, 0);
    lv_obj_set_style_bg_color(s_back, lv_color_hex(MD3_SURF_HIGH), 0);
    lv_obj_set_style_shadow_width(s_back, 0, 0);
    lv_obj_add_event_cb(s_back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bl = lv_label_create(s_back);
    lv_label_set_text(bl, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_color(bl, lv_color_hex(C_TEXT), 0);
    lv_obj_center(bl);
    s_title = lv_label_create(s_bar);
    lv_obj_set_size(s_title, 140, 22);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(C_TEXT), 0);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, 1);

    s_body = lv_obj_create(scr);
    lv_obj_set_width(s_body, LV_PCT(100));
    lv_obj_set_flex_grow(s_body, 1);
    lv_obj_set_flex_flow(s_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_opa(s_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_body, 0, 0);
    lv_obj_set_style_radius(s_body, 0, 0);
    lv_obj_set_style_pad_all(s_body, 8, 0);
    lv_obj_set_style_pad_row(s_body, 8, 0);

    s_mini = lv_obj_create(scr);
    lv_obj_set_size(s_mini, LV_PCT(100), 50);
    lv_obj_set_style_bg_color(s_mini, lv_color_hex(MD3_SURF_CONT), 0);
    lv_obj_set_style_radius(s_mini, 0, 0);
    lv_obj_set_style_border_side(s_mini, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(s_mini, lv_color_hex(MD3_SURF_HIGH), 0);
    lv_obj_set_style_border_width(s_mini, 1, 0);
    lv_obj_set_style_pad_hor(s_mini, 10, 0);
    lv_obj_remove_flag(s_mini, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_mini, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_mini, on_mini, LV_EVENT_CLICKED, NULL);
    s_mini_title = lv_label_create(s_mini);
    lv_obj_set_size(s_mini_title, 166, 22);
    lv_label_set_long_mode(s_mini_title, LV_LABEL_LONG_DOT);
    lv_obj_align(s_mini_title, LV_ALIGN_LEFT_MID, 0, 0);
    s_mini_play = lv_button_create(s_mini);
    lv_obj_set_size(s_mini_play, 44, 34);
    lv_obj_set_style_radius(s_mini_play, 17, 0);
    lv_obj_align(s_mini_play, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(s_mini_play, lv_color_hex(MD3_PRIMARY), 0);
    lv_obj_set_style_shadow_width(s_mini_play, 0, 0);
    lv_obj_add_event_cb(s_mini_play, on_playpause, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pl = lv_label_create(s_mini_play);
    lv_label_set_text(pl, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(pl, lv_color_hex(MD3_ON_PRIMARY), 0);
    lv_obj_center(pl);
    lv_label_set_text(s_mini_title, "");

    if (s_api) {
        /* reconnect to the last paired phone (no-op while already connecting/online) */
        nn_bt_status_t bt;
        s_api->net->bt_get_status(&bt);
        if (bt.state == NN_BT_OFF || bt.state == NN_BT_READY || bt.state == NN_BT_ERROR)
            s_api->net->bt_auto_connect();
    }
    show(SC_HOME);
    if (!s_api) lv_label_set_text_fmt(s_home_status, "NanoNCM 服务不可用: %s", err ? err : "?");
    /* development: <data dir>/dev_screen.txt ("now" / "downloads") opens that screen */
    char ds[16] = "";
    const char *dsp = NANONCM_DATA_DIR "/dev_screen.txt";
    uint32_t dn = hb_fs_exists(dsp) ? hb_fs_read(dsp, ds, sizeof ds - 1) : 0;
    ds[dn] = 0;
    if (s_api && !strncmp(ds, "now", 3)) go(SC_NOW);
    else if (s_api && !strncmp(ds, "downloads", 9)) go(SC_DOWNLOADS);
    if (s_api) nano_log("app: framebuffer %p", hb_lv_framebuffer());
    hb_lv_set_frame_cb(on_frame);
    if (s_api) nano_log("app: ui ready");
}
