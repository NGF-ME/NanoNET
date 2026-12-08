/*
 * bt.c — Bluetooth PAN client on btstack: inquiry, SSP pairing, SDP lookup of
 * the NAP service, BNEP + lwIP DHCP. All btstack/lwIP work happens on the net
 * thread; API entry points (UI task) only post commands and read snapshots.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "btstack_config.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_debug.h"
#include "btstack_util.h"
#include "btstack_memory.h"
#include "btstack_run_loop.h"
#include "bluetooth_sdp.h"
#include "bluetooth_psm.h"
#include "hci.h"
#include "hci_dump.h"
#include "gap.h"
#include "l2cap.h"
#include "classic/sdp_client.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"
#include "classic/bnep.h"
#include "classic/btstack_link_key_db_tlv.h"
#include "bnep_lwip.h"
#include "nsock.h"
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/dns.h"
#include "lwip/dhcp.h"
#include "nanonet.h"
#include "svc_fs.h"
#include "hci_nano.h"
#include "bt.h"

#define TLV_PATH       NANONET_DATA_DIR "/bt.tlv"
#define TAG_LAST_PEER  0x4c415354u   /* 'LAST' */
#define MAX_DEVICES    16

const btstack_run_loop_t *btstack_run_loop_nano_get_instance(void);
const hci_dump_t *hci_dump_nano_instance(void);
const btstack_tlv_t *tlv_file_init(const char *path, void **ctx);

typedef struct {
    nn_bt_device_t d;
    uint8_t  psrm;
    uint16_t clock_offset;
    uint8_t  name_pending;
} dev_t;

static nano_mutex_t s_lock;                 /* guards s_status / s_devs */
static nn_bt_status_t s_status;
static dev_t s_devs[MAX_DEVICES];
static int s_ndevs;
static volatile uint32_t s_thread_running, s_powered;
static btstack_packet_callback_registration_t s_hci_reg;
static const btstack_tlv_t *s_tlv;
static void *s_tlv_ctx;
static bd_addr_t s_target;
static uint16_t s_bnep_psm;
static int s_want_connect, s_auto, s_want_scan;
static btstack_timer_source_t s_tick;
static bool s_dns_test_done;
static bool s_link_up;          /* counted in s_status.link_gen */
static bool s_user_off;
static int s_restarts;
static btstack_timer_source_t s_restart_timer;

/* Set_Event_Filter(clear all): the OS may have left inquiry/connection filters. */
static const hci_cmd_t hci_set_event_filter_clear = { HCI_OPCODE(OGF_CONTROLLER_BASEBAND, 0x05), "1" };

static void restart_power(btstack_timer_source_t *ts) { (void)ts; hci_power_control(HCI_POWER_ON); }

/* ---- status helpers ---- */

static void set_state(nn_bt_state_t st, const char *fmt, ...)
{
    char msg[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    nano_mutex_lock(&s_lock);
    s_status.state = st;
    strlcpy(s_status.message, msg, sizeof s_status.message);
    nano_mutex_unlock(&s_lock);
    nano_log("bt: [%d] %s", (int)st, msg);
}

static dev_t *dev_find(const bd_addr_t a)
{
    for (int i = 0; i < s_ndevs; i++) if (!memcmp(s_devs[i].d.addr, a, 6)) return &s_devs[i];
    return NULL;
}

static bool has_link_key(const bd_addr_t a)
{
    link_key_t key;
    link_key_type_t type;
    return gap_get_link_key_for_bd_addr((uint8_t *)a, key, &type);
}

/* ---- connect flow: SDP (NAP psm) -> BNEP ---- */

static uint8_t s_attr[512];
static void sdp_handler(uint8_t type, uint16_t ch, uint8_t *packet, uint16_t size);

static void start_connect(void)
{
    s_want_connect = 0;
    s_bnep_psm = 0;
    nano_mutex_lock(&s_lock);
    memcpy(s_status.peer_addr, s_target, 6);
    dev_t *d = dev_find(s_target);
    strlcpy(s_status.peer_name, d ? d->d.name : bd_addr_to_str(s_target), sizeof s_status.peer_name);
    nano_mutex_unlock(&s_lock);
    set_state(NN_BT_CONNECTING, "Looking up PAN service on %s", bd_addr_to_str(s_target));
    uint8_t st = sdp_client_query_uuid16(sdp_handler, s_target, BLUETOOTH_SERVICE_CLASS_NAP);
    if (st) set_state(NN_BT_READY, "SDP query failed (0x%02x)", st);
}

static void sdp_handler(uint8_t type, uint16_t ch, uint8_t *packet, uint16_t size)
{
    (void)type; (void)ch; (void)size;
    switch (hci_event_packet_get_type(packet)) {
    case SDP_EVENT_QUERY_ATTRIBUTE_VALUE: {
        uint16_t len = sdp_event_query_attribute_byte_get_attribute_length(packet);
        uint16_t off = sdp_event_query_attribute_byte_get_data_offset(packet);
        if (len > sizeof s_attr) break;
        s_attr[off] = sdp_event_query_attribute_byte_get_data(packet);
        if (off + 1 != len) break;
        if (sdp_event_query_attribute_byte_get_attribute_id(packet) != BLUETOOTH_ATTRIBUTE_PROTOCOL_DESCRIPTOR_LIST) break;
        des_iterator_t it, prot;
        for (des_iterator_init(&it, s_attr); des_iterator_has_more(&it); des_iterator_next(&it)) {
            if (des_iterator_get_type(&it) != DE_DES) continue;
            des_iterator_init(&prot, des_iterator_get_element(&it));
            uint8_t *el = des_iterator_get_element(&prot);
            if (!el || de_get_element_type(el) != DE_UUID) continue;
            uint32_t uuid = de_get_uuid32(el);
            des_iterator_next(&prot);
            if (uuid == BLUETOOTH_PROTOCOL_L2CAP && des_iterator_has_more(&prot) && !s_bnep_psm)
                de_element_get_uint16(des_iterator_get_element(&prot), &s_bnep_psm);
        }
        break;
    }
    case SDP_EVENT_QUERY_COMPLETE: {
        uint8_t st = sdp_event_query_complete_get_status(packet);
        if (!s_bnep_psm) {
            nano_log("bt: SDP status 0x%02x, no NAP psm; trying the BNEP default", st);
            s_bnep_psm = BLUETOOTH_PSM_BNEP;
        }
        set_state(NN_BT_CONNECTING, "Connecting PAN (psm 0x%04x)", s_bnep_psm);
        uint8_t r = bnep_lwip_connect(s_target, s_bnep_psm, BLUETOOTH_SERVICE_CLASS_PANU, BLUETOOTH_SERVICE_CLASS_NAP);
        if (r) set_state(NN_BT_READY, "BNEP connect failed (0x%02x)", r);
        break;
    }
    default:
        break;
    }
}

/* ---- inquiry + names ---- */

static void request_next_name(void)
{
    for (int i = 0; i < s_ndevs; i++) {
        if (s_devs[i].name_pending) {
            gap_remote_name_request(s_devs[i].d.addr, s_devs[i].psrm, s_devs[i].clock_offset | 0x8000);
            return;
        }
    }
    /* a connect may have started meanwhile: do not overwrite its state */
    if (s_status.state == NN_BT_INQUIRY) set_state(NN_BT_READY, "Scan finished, %d device(s)", s_ndevs);
}

static void on_inquiry_result(uint8_t *packet)
{
    bd_addr_t a;
    gap_event_inquiry_result_get_bd_addr(packet, a);
    nano_mutex_lock(&s_lock);
    dev_t *d = dev_find(a);
    if (!d && s_ndevs < MAX_DEVICES) {
        d = &s_devs[s_ndevs++];
        memset(d, 0, sizeof *d);
        memcpy(d->d.addr, a, 6);
        d->name_pending = 1;
    }
    if (d) {
        d->d.cod = gap_event_inquiry_result_get_class_of_device(packet);
        d->psrm = gap_event_inquiry_result_get_page_scan_repetition_mode(packet);
        d->clock_offset = gap_event_inquiry_result_get_clock_offset(packet);
        if (gap_event_inquiry_result_get_rssi_available(packet))
            d->d.rssi = (int8_t)gap_event_inquiry_result_get_rssi(packet);
        if (gap_event_inquiry_result_get_name_available(packet)) {
            int n = gap_event_inquiry_result_get_name_len(packet);
            if (n > 63) n = 63;
            memcpy(d->d.name, gap_event_inquiry_result_get_name(packet), (size_t)n);
            d->d.name[n] = 0;
            d->name_pending = 0;
        }
        uint32_t major = (d->d.cod >> 8) & 0x1f;
        d->d.pan = (major == 1 || major == 2 || major == 3);   /* computer, phone, LAN AP */
        d->d.paired = has_link_key(a);
    }
    nano_mutex_unlock(&s_lock);
}

/* ---- periodic status / network self-test ---- */

#ifndef DNS_SELFTEST_HOST
#define DNS_SELFTEST_HOST "www.apple.com"
#endif

/* net thread: the PAN link gained or lost its address */
static void link_changed(bool up)
{
    if (up == s_link_up) return;
    s_link_up = up;
    nano_mutex_lock(&s_lock);
    s_status.link_gen++;
    nano_mutex_unlock(&s_lock);
}

static void dns_found(const char *name, const ip_addr_t *ip, void *arg)
{
    (void)arg;
    if (ip) nano_log("net: dns %s -> %s", name, ipaddr_ntoa(ip));
    else nano_log("net: dns %s failed", name);
}

static void tick(btstack_timer_source_t *ts)
{
    struct netif *nif = bnep_lwip_get_interface();
    uint32_t ip = nif ? ip4_addr_get_u32(netif_ip4_addr(nif)) : 0;
    nano_mutex_lock(&s_lock);
    s_status.ip = ip;
    s_status.netmask = nif ? ip4_addr_get_u32(netif_ip4_netmask(nif)) : 0;
    s_status.gw = nif ? ip4_addr_get_u32(netif_ip4_gw(nif)) : 0;
    s_status.dns = ip4_addr_get_u32(ip_2_ip4(dns_getserver(0)));
    hci_nano_counters(&s_status.rx_bytes, &s_status.tx_bytes);
    nn_bt_state_t st = s_status.state;
    nano_mutex_unlock(&s_lock);
    if (st == NN_BT_CONNECTED && ip) {
        char ips[16], gws[16];
        strlcpy(ips, ip4addr_ntoa(netif_ip4_addr(nif)), sizeof ips);
        strlcpy(gws, ip4addr_ntoa(netif_ip4_gw(nif)), sizeof gws);
        set_state(NN_BT_ONLINE, "Online %s via %s", ips, gws);
        if (!s_dns_test_done) {   /* log that name resolution works */
            s_dns_test_done = true;
            ip_addr_t addr;
            err_t e = dns_gethostbyname(DNS_SELFTEST_HOST, &addr, dns_found, NULL);
            if (e == ERR_OK) dns_found(DNS_SELFTEST_HOST, &addr, NULL);
        }
        link_changed(true);
    } else if (st == NN_BT_ONLINE && !ip) {
        set_state(NN_BT_CONNECTED, "Network address lost, renewing");
    }
    btstack_run_loop_set_timer(ts, 500);
    btstack_run_loop_add_timer(ts);
}

/* ---- events ---- */

static volatile uint32_t s_scan_secs;

static void start_scan(void)
{
    nano_mutex_lock(&s_lock);
    s_ndevs = 0;
    nano_mutex_unlock(&s_lock);
    uint32_t t = s_scan_secs * 100u / 128u;
    if (t < 1) t = 1;
    if (t > 48) t = 48;
    set_state(NN_BT_INQUIRY, "Scanning...");
    gap_inquiry_start((uint8_t)t);
}

static void packet_handler(uint8_t type, uint16_t ch, uint8_t *packet, uint16_t size)
{
    (void)ch; (void)size;
    if (type != HCI_EVENT_PACKET) return;
    bd_addr_t a;
    switch (hci_event_packet_get_type(packet)) {
    case BTSTACK_EVENT_STATE: {
        uint8_t st = btstack_event_state_get_state(packet);
        if (st == HCI_STATE_WORKING) {
            gap_local_bd_addr(a);
            nano_mutex_lock(&s_lock);
            memcpy(s_status.local_addr, a, 6);
            nano_mutex_unlock(&s_lock);
            s_powered = 1;
            hci_send_cmd(&hci_set_event_filter_clear, 0);
            set_state(NN_BT_READY, "Ready (%s)", bd_addr_to_str(a));
            bool connecting = false;
            if (s_tlv) {
                int n = s_tlv->get_tag(s_tlv_ctx, TAG_LAST_PEER, s_target, 6);
                if (s_auto && n == 6) { s_auto = 0; start_connect(); connecting = true; }
            }
            if (s_want_connect) { start_connect(); connecting = true; }
            if (s_want_scan) { s_want_scan = 0; if (!connecting) start_scan(); }   /* a connect wins */
        } else if (st == HCI_STATE_OFF) {
            s_powered = 0;
            if (!s_user_off && s_restarts < 3) {
                s_restarts++;
                set_state(NN_BT_STARTING, "Controller error, restarting (%d)", s_restarts);
                btstack_run_loop_set_timer_handler(&s_restart_timer, restart_power);
                btstack_run_loop_set_timer(&s_restart_timer, 1000);
                btstack_run_loop_add_timer(&s_restart_timer);
            } else {
                set_state(NN_BT_OFF, s_user_off ? "Bluetooth released" : "Controller failed to start");
            }
        }
        break;
    }
    case GAP_EVENT_INQUIRY_RESULT:
        on_inquiry_result(packet);
        break;
    case GAP_EVENT_INQUIRY_COMPLETE:
        request_next_name();
        break;
    case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE: {
        hci_event_remote_name_request_complete_get_bd_addr(packet, a);
        nano_mutex_lock(&s_lock);
        dev_t *d = dev_find(a);
        if (d) {
            d->name_pending = 0;
            if (hci_event_remote_name_request_complete_get_status(packet) == 0)
                strlcpy(d->d.name, (const char *)hci_event_remote_name_request_complete_get_remote_name(packet),
                        sizeof d->d.name);
        }
        nano_mutex_unlock(&s_lock);
        if (s_status.state == NN_BT_INQUIRY) request_next_name();
        break;
    }
    case HCI_EVENT_PIN_CODE_REQUEST:
        hci_event_pin_code_request_get_bd_addr(packet, a);
        nano_log("bt: legacy PIN request from %s, answering 0000", bd_addr_to_str(a));
        gap_pin_code_response(a, "0000");
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST: {
        hci_event_user_confirmation_request_get_bd_addr(packet, a);
        uint32_t v = hci_event_user_confirmation_request_get_numeric_value(packet);
        nano_mutex_lock(&s_lock);
        s_status.pin_request = 1;
        s_status.pin_value = v;
        nano_mutex_unlock(&s_lock);
        set_state(s_status.state, "Pairing: confirm %06lu on the phone", (unsigned long)v);
        gap_ssp_confirmation_response(a);
        break;
    }
    case HCI_EVENT_SIMPLE_PAIRING_COMPLETE:
        nano_mutex_lock(&s_lock);
        s_status.pin_request = 0;
        nano_mutex_unlock(&s_lock);
        nano_log("bt: pairing complete, status 0x%02x", hci_event_simple_pairing_complete_get_status(packet));
        break;
    case BNEP_EVENT_CHANNEL_OPENED: {
        uint8_t st = bnep_event_channel_opened_get_status(packet);
        if (st) {
            set_state(NN_BT_READY, "PAN connection failed (0x%02x)", st);
            break;
        }
        bnep_event_channel_opened_get_remote_address(packet, a);
        if (s_tlv) s_tlv->store_tag(s_tlv_ctx, TAG_LAST_PEER, a, 6);
        s_dns_test_done = false;
        set_state(NN_BT_CONNECTED, "PAN connected, requesting address (mtu %u)",
                  bnep_event_channel_opened_get_mtu(packet));
        break;
    }
    case BNEP_EVENT_CHANNEL_CLOSED:
        set_state(NN_BT_READY, "PAN disconnected");
        link_changed(false);
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        nano_log("bt: disconnection, reason 0x%02x", hci_event_disconnection_complete_get_reason(packet));
        if (s_status.state >= NN_BT_CONNECTING) {
            set_state(NN_BT_READY, "Disconnected (reason 0x%02x)", hci_event_disconnection_complete_get_reason(packet));
            link_changed(false);
        }
        break;
    default:
        break;
    }
}

/* ---- net thread ---- */

static void *net_thread(void *arg)
{
    (void)arg;
    nano_log("bt: net thread up (prio %d)", nano_task_priority());
    /* btstack_memory_init() and btstack_run_loop_init() already ran in api_start() */
    hci_dump_init(hci_dump_nano_instance());
    hci_init(hci_transport_nano_instance(), NULL);

    svc_fs_mkdir(NANONET_DATA_DIR);
    s_tlv = tlv_file_init(TLV_PATH, &s_tlv_ctx);
    btstack_tlv_set_instance(s_tlv, s_tlv_ctx);
    hci_set_link_key_db(btstack_link_key_db_tlv_get_instance(s_tlv, s_tlv_ctx));

    gap_set_local_name("iPod nano");
    gap_set_class_of_device(0x02010c);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_DISPLAY_YES_NO);
    gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_NOT_REQUIRED_GENERAL_BONDING);
    gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_ROLE_SWITCH | LM_LINK_POLICY_ENABLE_SNIFF_MODE);
    gap_discoverable_control(0);
    gap_connectable_control(0);

    l2cap_init();
    sdp_init();
    bnep_init();
    lwip_init();
    bnep_lwip_init();
    nsock_init();
    bnep_lwip_register_packet_handler(packet_handler);

    s_hci_reg.callback = packet_handler;
    hci_add_event_handler(&s_hci_reg);

    btstack_run_loop_set_timer_handler(&s_tick, tick);
    btstack_run_loop_set_timer(&s_tick, 500);
    btstack_run_loop_add_timer(&s_tick);

    hci_power_control(HCI_POWER_ON);
    btstack_run_loop_execute();
    return NULL;
}

/* ---- commands posted from the UI task ---- */

enum { CMD_ON, CMD_OFF, CMD_SCAN, CMD_CONNECT, CMD_DISCONNECT, CMD_FORGET, CMD_COUNT };
static btstack_context_callback_registration_t s_cmd[CMD_COUNT];
static bd_addr_t s_cmd_addr;

static void do_cmd(void *ctx)
{
    int c = (int)(intptr_t)ctx;
    switch (c) {
    case CMD_ON:
        s_user_off = false;
        s_restarts = 0;
        if (!s_powered) { set_state(NN_BT_STARTING, "Starting"); hci_power_control(HCI_POWER_ON); }
        break;
    case CMD_OFF:
        s_user_off = true;
        hci_disconnect_all();
        hci_power_control(HCI_POWER_OFF);
        break;
    case CMD_SCAN:
        if (s_powered) start_scan();
        else s_want_scan = 1;            /* run it once the controller is up */
        break;
    case CMD_CONNECT:
        gap_inquiry_stop();
        memcpy(s_target, s_cmd_addr, 6);
        if (s_powered) start_connect(); else s_want_connect = 1;
        break;
    case CMD_DISCONNECT:
        hci_disconnect_all();
        break;
    case CMD_FORGET:
        gap_drop_link_key_for_bd_addr(s_cmd_addr);
        break;
    }
}

static void post(int c)
{
    s_cmd[c].callback = do_cmd;
    s_cmd[c].context = (void *)(intptr_t)c;
    btstack_run_loop_execute_on_main_thread(&s_cmd[c]);
}

static int api_start(void)
{
    if (s_thread_running) { post(CMD_ON); return 0; }
    if (!hci_nano_os_bt_on()) {
        set_state(NN_BT_ERROR, "Turn Bluetooth on in Settings first");
        return -1;
    }
    hci_nano_attach();
    set_state(NN_BT_STARTING, "Waiting for the iPod Bluetooth stack to settle");
    /* Set up the run loop here, not in the net thread: that thread runs below the
       UI task's priority, so a bt_scan()/bt_connect() right after bt_start() would
       otherwise post to a run loop that does not exist yet. */
    static bool rl_ready;
    if (!rl_ready) {
        btstack_memory_init();
        btstack_run_loop_init(btstack_run_loop_nano_get_instance());
        rl_ready = true;
    }
    s_thread_running = 1;
    if (nano_thread_create_prio(net_thread, NULL, 48 * 1024, NANO_PRIO_STREAM) != 0) {
        s_thread_running = 0;
        set_state(NN_BT_ERROR, "Cannot create the network thread");
        return -1;
    }
    return 0;
}

static void api_stop(void) { if (s_thread_running) post(CMD_OFF); }

static void api_status(nn_bt_status_t *out)
{
    nano_mutex_lock(&s_lock);
    *out = s_status;
    nano_mutex_unlock(&s_lock);
}

static int api_scan(uint32_t secs)
{
    if (!s_thread_running) return -1;
    s_scan_secs = secs ? secs : 10;
    post(CMD_SCAN);
    return 0;
}

static int api_devices(nn_bt_device_t *out, int max)
{
    nano_mutex_lock(&s_lock);
    int n = s_ndevs < max ? s_ndevs : max;
    for (int i = 0; i < n; i++) out[i] = s_devs[i].d;
    nano_mutex_unlock(&s_lock);
    return n;
}

static int api_connect(const uint8_t addr[6])
{
    memcpy(s_cmd_addr, addr, 6);
    if (!s_thread_running) {
        memcpy(s_target, addr, 6);
        s_want_connect = 1;
        int r = api_start();
        if (r) s_want_connect = 0;        /* do not connect later, out of the blue */
        return r;
    }
    post(CMD_CONNECT);
    return 0;
}

static void api_disconnect(void) { if (s_thread_running) post(CMD_DISCONNECT); }
static int api_forget(const uint8_t addr[6]) { memcpy(s_cmd_addr, addr, 6); if (s_thread_running) post(CMD_FORGET); return 0; }
static void api_confirm(bool ok) { (void)ok; }

static int api_auto(void)
{
    s_auto = 1;
    int r = api_start();
    if (r) s_auto = 0;
    return r;
}

void bt_fill_api(nanonet_api_t *a)
{
    nano_mutex_init(&s_lock);
    s_status.state = NN_BT_OFF;
    strlcpy(s_status.message, "Idle", sizeof s_status.message);
    a->bt_start = api_start;
    a->bt_stop = api_stop;
    a->bt_get_status = api_status;
    a->bt_scan = api_scan;
    a->bt_get_devices = api_devices;
    a->bt_connect = api_connect;
    a->bt_disconnect = api_disconnect;
    a->bt_forget = api_forget;
    a->bt_confirm_pin = api_confirm;
    a->bt_auto_connect = api_auto;
}
