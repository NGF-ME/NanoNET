/*
 * BT PAN — connect the iPod to a phone/computer's Bluetooth PAN (NAP) and
 * share its network with every app through the NanoNET service.
 *
 * Status card (state, peer, IP), Scan / Reconnect / Disconnect, a list of
 * found devices (tap to connect, long-press to forget), and the service log.
 */
#include <string.h>
#include <stdio.h>
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_lv_surface.h"
#include "lvgl/lvgl.h"
#include "nanonet_client.h"

#define MAX_DEV 16

static nanonet_api_t *s_api;
static lv_obj_t *s_state, *s_detail, *s_list, *s_log, *s_log_box, *s_btn_scan, *s_btn_conn;
static uint32_t s_last_ms, s_log_head, s_dev_sig;
static char s_log_text[3072];
static nn_bt_device_t s_devs[MAX_DEV];
static int s_ndev;
static bool s_show_log;

static const char *state_name(nn_bt_state_t s)
{
    static const char *n[] = { "Off", "Starting", "Ready", "Scanning", "Connecting",
                               "Connected", "Online", "Error" };
    return (unsigned)s < 8 ? n[s] : "?";
}

static uint32_t state_color(nn_bt_state_t s)
{
    switch (s) {
    case NN_BT_ONLINE: return 0x22c55e;
    case NN_BT_CONNECTED: case NN_BT_CONNECTING: case NN_BT_STARTING: return 0xf59e0b;
    case NN_BT_ERROR: return 0xef4444;
    case NN_BT_READY: case NN_BT_INQUIRY: return 0x3b82f6;
    default: return 0x9ca3af;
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
    if (s_api && i < s_ndev) s_api->bt_connect(s_devs[i].addr);
}

static void on_dev_long(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_api && i < s_ndev) s_api->bt_forget(s_devs[i].addr);
}

static void rebuild_list(void)
{
    lv_obj_clean(s_list);
    if (!s_ndev) {
        lv_obj_t *l = lv_label_create(s_list);
        lv_label_set_text(l, "No devices yet. On your phone, turn on\nBluetooth tethering and keep the\nBluetooth screen open, then Scan.");
        lv_obj_set_style_text_color(l, lv_color_hex(0x9ca3af), 0);
        return;
    }
    for (int i = 0; i < s_ndev; i++) {
        nn_bt_device_t *d = &s_devs[i];
        char line[112];
        snprintf(line, sizeof line, "%s%s\n%02X:%02X:%02X:%02X:%02X:%02X  %d dBm",
                 d->name[0] ? d->name : "(unnamed)", d->paired ? "  [paired]" : "",
                 d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5], d->rssi);
        lv_obj_t *b = lv_list_add_button(s_list, d->pan ? LV_SYMBOL_WIFI : LV_SYMBOL_BLUETOOTH, line);
        lv_obj_add_event_cb(b, on_dev_click, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, on_dev_long, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);
    }
}

static void refresh(void)
{
    if (!s_api) return;
    nn_bt_status_t st;
    s_api->bt_get_status(&st);
    lv_label_set_text_fmt(s_state, LV_SYMBOL_BLUETOOTH " %s", state_name(st.state));
    lv_obj_set_style_text_color(s_state, lv_color_hex(state_color(st.state)), 0);
    char ip[16], gw[16], dns[16];
    ip_str(st.ip, ip, sizeof ip);
    ip_str(st.gw, gw, sizeof gw);
    ip_str(st.dns, dns, sizeof dns);
    if (st.ip)
        lv_label_set_text_fmt(s_detail, "%s\n%s\nIP %s  GW %s\nDNS %s   RX %lu KB  TX %lu KB", st.message,
                              st.peer_name, ip, gw, dns, (unsigned long)(st.rx_bytes / 1024),
                              (unsigned long)(st.tx_bytes / 1024));
    else
        lv_label_set_text_fmt(s_detail, "%s%s%s", st.message, st.peer_name[0] ? "\n" : "", st.peer_name);
    lv_label_set_text(lv_obj_get_child(s_btn_conn, 0),
                      st.state >= NN_BT_CONNECTING && st.state <= NN_BT_ONLINE ? "Disconnect" : "Reconnect");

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
    if (s_show_log) { lv_obj_remove_flag(s_log_box, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN); s_log_head = 0; }
    else { lv_obj_add_flag(s_log_box, LV_OBJ_FLAG_HIDDEN); lv_obj_remove_flag(s_list, LV_OBJ_FLAG_HIDDEN); }
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, uint32_t color)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_height(b, 40);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

static lv_obj_t *panel(lv_obj_t *parent)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_width(p, LV_PCT(100));
    lv_obj_set_style_bg_color(p, lv_color_hex(0x1f2937), 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_radius(p, 10, 0);
    lv_obj_set_style_pad_all(p, 8, 0);
    return p;
}

void lv_app_main(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0b0f14), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(0xe5e7eb), 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 6, 0);
    lv_obj_set_style_pad_top(scr, 8, 0);
    lv_obj_set_style_pad_row(scr, 6, 0);

    lv_obj_t *card = panel(scr);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 2, 0);
    s_state = lv_label_create(card);
    lv_obj_set_style_text_font(s_state, &lv_font_montserrat_20, 0);
    s_detail = lv_label_create(card);
    lv_obj_set_width(s_detail, LV_PCT(100));
    lv_label_set_long_mode(s_detail, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_detail, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_detail, lv_color_hex(0xcbd5e1), 0);

    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    s_btn_scan = button(row, LV_SYMBOL_REFRESH " Scan", on_scan, 0x2563eb);
    s_btn_conn = button(row, "Reconnect", on_conn, 0x374151);
    lv_obj_t *lb = button(row, LV_SYMBOL_LIST, on_log, 0x374151);
    lv_obj_set_flex_grow(lb, 0);
    lv_obj_set_width(lb, 44);

    s_list = lv_list_create(scr);
    lv_obj_set_width(s_list, LV_PCT(100));
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_set_style_bg_color(s_list, lv_color_hex(0x111827), 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_text_font(s_list, &lv_font_montserrat_14, 0);

    s_log_box = panel(scr);
    lv_obj_set_flex_grow(s_log_box, 1);
    lv_obj_set_style_bg_color(s_log_box, lv_color_hex(0x000000), 0);
    s_log = lv_label_create(s_log_box);
    lv_obj_set_width(s_log, LV_PCT(100));
    lv_obj_set_style_text_color(s_log, lv_color_hex(0x9ae6b4), 0);
    lv_obj_set_style_text_font(s_log, &lv_font_montserrat_14, 0);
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
