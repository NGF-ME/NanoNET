/*
 * Net Demo — the smallest useful NanoNET client.
 *
 * Shows the PAN link state and fetches a URL with the async request API:
 *   id = net->req_http("GET", url, NULL, NULL, 0, NULL);   // UI task, returns at once
 *   net->req_poll(id, &body, &len, &status);               // every frame until DONE/FAILED
 *   net->req_free(id);
 * Pairing and connecting are done in the BT PAN app; "Connect" here only asks
 * NanoNET to reconnect to the last PAN peer.
 */
#include <string.h>
#include <stdio.h>
#include "hb_sdk.h"
#include "hb_lv_surface.h"
#include "lvgl/lvgl.h"
#include "nanonet_client.h"

static const char *const k_urls[] = {
    "http://captive.apple.com/hotspot-detect.html",
    "https://www.example.com/",
    "https://httpbin.org/get",
};
static const char *const k_names[] = { "HTTP  captive.apple.com", "HTTPS  example.com", "HTTPS  httpbin.org/get" };
#define NURLS (int)(sizeof k_urls / sizeof k_urls[0])

static nanonet_api_t *s_net;
static lv_obj_t *s_state, *s_result;
static int s_req, s_url;
static uint32_t s_req_ms, s_last_ms;

static void show_status(void)
{
    nn_bt_status_t st;
    s_net->bt_get_status(&st);
    if (st.state == NN_BT_ONLINE) {
        uint32_t ip = st.ip;   /* network byte order */
        lv_label_set_text_fmt(s_state, LV_SYMBOL_WIFI " Online  %lu.%lu.%lu.%lu\n%s",
                              (unsigned long)(ip & 0xff), (unsigned long)((ip >> 8) & 0xff),
                              (unsigned long)((ip >> 16) & 0xff), (unsigned long)(ip >> 24), st.peer_name);
        lv_obj_set_style_text_color(s_state, lv_color_hex(0x22c55e), 0);
    } else {
        lv_label_set_text_fmt(s_state, LV_SYMBOL_BLUETOOTH " %s", st.message);
        lv_obj_set_style_text_color(s_state, lv_color_hex(0xf59e0b), 0);
    }
}

static void poll_request(void)
{
    const char *body;
    uint32_t len;
    int status;
    nn_req_state_t st = s_net->req_poll(s_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        lv_label_set_text_fmt(s_result, "Fetching %s ... %lu s", k_urls[s_url],
                              (unsigned long)((nano_ms() - s_req_ms) / 1000));
        return;
    }
    if (st == NN_REQ_DONE) {
        char head[400];
        uint32_t n = len < sizeof head - 1 ? len : sizeof head - 1;
        memcpy(head, body, n);
        head[n] = 0;
        lv_label_set_text_fmt(s_result, "HTTP %d, %lu bytes in %lu ms\n\n%s", status, (unsigned long)len,
                              (unsigned long)(nano_ms() - s_req_ms), head);
    } else {
        lv_label_set_text_fmt(s_result, "Failed: %s (%d)", s_net->strerror(status), status);
    }
    s_net->req_free(s_req);
    s_req = 0;
}

static void on_frame(void)
{
    if (!s_net) return;
    uint32_t now = nano_ms();
    if (now - s_last_ms < 250) return;
    s_last_ms = now;
    show_status();
    if (s_req > 0) poll_request();
}

static void on_fetch(lv_event_t *e)
{
    if (!s_net) return;
    s_url = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_req > 0) s_net->req_free(s_req);          /* cancels it if still running */
    s_req = s_net->req_http("GET", k_urls[s_url], NULL, NULL, 0, NULL);
    s_req_ms = nano_ms();
    if (s_req < 0) {
        lv_label_set_text_fmt(s_result, "Cannot start: %s", s_net->strerror(s_req));
        s_req = 0;
    }
}

static void on_connect(lv_event_t *e)
{
    (void)e;
    if (s_net) s_net->bt_auto_connect();
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_width(b, LV_PCT(100));
    lv_obj_set_height(b, 36);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_center(l);
    return b;
}

void lv_app_main(void)
{
    nanonet_app_heap_init();

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0b0f14), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(0xe5e7eb), 0);
    lv_obj_set_style_text_font(scr, &lv_font_montserrat_14, 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 8, 0);
    lv_obj_set_style_pad_row(scr, 6, 0);

    s_state = lv_label_create(scr);
    lv_obj_set_width(s_state, LV_PCT(100));
    lv_label_set_long_mode(s_state, LV_LABEL_LONG_WRAP);
    button(scr, LV_SYMBOL_BLUETOOTH " Connect last PAN peer", on_connect, NULL);
    for (int i = 0; i < NURLS; i++)
        button(scr, k_names[i], on_fetch, (void *)(intptr_t)i);

    lv_obj_t *box = lv_obj_create(scr);
    lv_obj_set_width(box, LV_PCT(100));
    lv_obj_set_flex_grow(box, 1);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x111827), 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 6, 0);
    s_result = lv_label_create(box);
    lv_obj_set_width(s_result, LV_PCT(100));
    lv_label_set_long_mode(s_result, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_result, "Pick a URL to fetch it through NanoNET.");

    const char *err = NULL;
    s_net = nanonet_connect(&err);
    if (!s_net) {
        lv_label_set_text_fmt(s_state, "NanoNET unavailable:\n%s", err ? err : "?");
        lv_obj_set_style_text_color(s_state, lv_color_hex(0xef4444), 0);
    } else {
        nano_log_attach(s_net->log);
        nano_log("netdemo: connected to NanoNET v%lu, framebuffer %p", (unsigned long)s_net->version,
                 hb_lv_framebuffer());
    }
    hb_lv_set_frame_cb(on_frame);
}
