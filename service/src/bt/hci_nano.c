/*
 * hci_nano.c — btstack HCI transport over the RetailOS Bluetooth UART.
 *
 * The OS keeps owning the UART driver (the BCM2076 is already powered, patched
 * and switched to its working baud rate when Bluetooth is on in Settings). We
 * take over the byte streams with two pointer swaps in OS data:
 *
 *   RX: "BT Uart RxLoop" (0x081920ac) hands raw H4 bytes to 0x080f8640, which
 *       dispatches through the active transport ops table "H4BC" (0x0896dd3c)
 *       entry +0x20 (word 0x0896dd5c, originally 0x080fa389). We replace that
 *       entry: while claimed the bytes go into our ring, else to the OS parser.
 *   TX: every OS packet goes through [[0x0895c130]+0x18] (word 0x0896d914,
 *       HciUartTransmit 0x08133ed5(buf, len), synchronous UartWrite with a 3 s
 *       timeout, returns 0x271 on success). While claimed, OS packets are
 *       dropped (reported as success); we call the original directly.
 *
 * Bluetooth must be ON in Settings: the RX dispatch drops everything while the
 * OS transport is inactive ([0x0896d918+0xc] == 0).
 */
#include <string.h>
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
#include "hci_transport.h"
#include "nano_os.h"
#include "hci_nano.h"
#include <stdio.h>

#define RX_SLOT_ADDR     0x0896dd5cu
#define RX_ORIG          0x080fa389u
#define TX_SLOT_ADDR     0x0896d914u
#define TX_ORIG          0x08133ed5u
#define TRANSPORT_ACTIVE (*(volatile uint32_t *)0x0896d924u)
#define TX_OK            0x271
/* Broadcom low-power mode: the OS deasserts BT_WAKE 200 ms after the last H4
   activity (timer cb 0x080df2ed compares now with the stamp at 0x0896dd2c) and
   "H4 wake" (0x080df34c) reasserts it before a send. We bypass the OS paths
   that stamp activity, so do both ourselves. */
#define OS_TIME_NOW      0x084293f4u   /* (struct { u32 s; u16 ms; } *) */
#define H4_ACTIVITY      0x0896dd2cu
#define H4_WAKE          0x080df34cu
#define H4_ASLEEP        (*(volatile uint32_t *)0x0896dd1cu)

typedef int (*rx_fn_t)(const uint8_t *buf, uint32_t len);
typedef int (*tx_fn_t)(const uint8_t *buf, uint32_t len);

#define RING_SIZE (64u * 1024u)
static uint8_t s_ring[RING_SIZE];
static volatile uint32_t s_wr, s_rd;          /* free-running byte counters */
static volatile uint32_t s_claimed, s_installed;
static volatile uint32_t s_overflow, s_os_tx_dropped, s_rx_bytes, s_tx_bytes;

/* OS H4 traffic seen in passthrough mode: we claim only after the OS stack
   has been quiet for a while (claiming during its controller init makes our
   reset collide with patch download and the OS reboot on its timeout). */
static volatile uint32_t s_os_last_ms, s_os_pkts;

/* OS commands dropped while claimed get a fake Command Complete / Status so
   the OS stack never hits its command timeout (it reboots the device). */
#define FAKE_Q 8
static uint8_t s_fake[FAKE_Q][8];
static volatile uint32_t s_fake_wr, s_fake_rd;
#define OS_RX_LOCK   0x08404e74u
#define OS_RX_UNLOCK 0x08404e94u

static bool opcode_gets_status(uint16_t op)
{
    uint8_t ogf = op >> 10;
    uint16_t ocf = op & 0x3ff;
    if (ogf == 1) {   /* link control: Command Status except the replies/cancels */
        switch (ocf) {
        case 0x02: case 0x04: case 0x08: case 0x0b: case 0x0c: case 0x0d: case 0x0e:
        case 0x1a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: case 0x2f: case 0x33: case 0x34:
            return false;
        default:
            return true;
        }
    }
    if (ogf == 2) return ocf == 0x03 || ocf == 0x04 || ocf == 0x0b || ocf == 0x07;  /* sniff/exit/role/qos */
    return false;
}

static void queue_fake(const uint8_t *cmd, uint32_t len)
{
    if (len < 4 || cmd[0] != 0x01) return;
    uint16_t op = (uint16_t)(cmd[1] | (cmd[2] << 8));
    uint32_t w = s_fake_wr;
    if (w - s_fake_rd >= FAKE_Q) return;
    uint8_t *e = s_fake[w % FAKE_Q];
    e[0] = 0x04;
    if (opcode_gets_status(op)) {   /* 04 0f 04 status ncmd opl oph */
        e[1] = 0x0f; e[2] = 4; e[3] = 0x00; e[4] = 1; e[5] = cmd[1]; e[6] = cmd[2]; e[7] = 7;
    } else {                        /* 04 0e 04 ncmd opl oph status */
        e[1] = 0x0e; e[2] = 4; e[3] = 1; e[4] = cmd[1]; e[5] = cmd[2]; e[6] = 0x00; e[7] = 7;
    }
    nano_dmb();
    s_fake_wr = w + 1;
}

/* Net thread: hand queued fake events to the OS parser like its RxLoop does. */
static void deliver_fakes(void)
{
    while (s_fake_rd != s_fake_wr) {
        uint8_t *e = s_fake[s_fake_rd % FAKE_Q];
        ((void (*)(void))(OS_RX_LOCK | 1u))();
        ((rx_fn_t)RX_ORIG)(e, e[7]);
        ((void (*)(void))(OS_RX_UNLOCK | 1u))();
        s_fake_rd++;
    }
}

static int hook_rx(const uint8_t *buf, uint32_t len)
{
    len &= 0xffffu;
    if (!s_claimed) {
        s_os_last_ms = nano_ms();
        return ((rx_fn_t)RX_ORIG)(buf, len);
    }
    uint32_t wr = s_wr, room = RING_SIZE - (wr - s_rd);
    if (len > room) { s_overflow += len - room; len = room; }
    for (uint32_t i = 0; i < len; i++)
        s_ring[(wr + i) & (RING_SIZE - 1)] = buf[i];
    nano_dmb();
    s_wr = wr + len;
    s_rx_bytes += len;
    return 5;
}

static int hook_tx(const uint8_t *buf, uint32_t len)
{
    if (!s_claimed) {
        s_os_last_ms = nano_ms();
        s_os_pkts++;
        if (s_os_pkts <= 40)
            nano_log("hci: os tx len=%lu %02x %02x %02x %02x", (unsigned long)len, buf[0],
                     len > 1 ? buf[1] : 0, len > 2 ? buf[2] : 0, len > 3 ? buf[3] : 0);
        return ((tx_fn_t)TX_ORIG)(buf, len);
    }
    s_os_tx_dropped++;
    queue_fake(buf, len);
    if (s_os_tx_dropped <= 64)
        nano_log("hci: drop OS tx #%lu len=%lu %02x %02x %02x %02x", (unsigned long)s_os_tx_dropped,
                 (unsigned long)len, buf[0], len > 1 ? buf[1] : 0, len > 2 ? buf[2] : 0, len > 3 ? buf[3] : 0);
    return TX_OK;
}

static void stamp_activity(void) { ((void (*)(void *))(OS_TIME_NOW | 1u))((void *)H4_ACTIVITY); }

#define H4_SLEEPING (*(volatile uint32_t *)0x0896dd20u)   /* sleep transition in progress */
#define BT_PREVENT_LPM 0x0856afa8u                          /* assert BT_WAKE */

static void keep_awake(void)
{
    stamp_activity();
    if (!H4_ASLEEP) return;
    uint32_t t0 = nano_ms();
    while (H4_SLEEPING && nano_ms() - t0 < 100) nano_sleep_ms(1);
    if (H4_SLEEPING) nano_log("hci: sleep transition stuck");
    /* what the OS "H4 wake" does, minus re-arming its timer (it is armed) */
    ((void (*)(void))(BT_PREVENT_LPM | 1u))();
    H4_ASLEEP = 0;
    nano_sleep_ms(10);   /* give the UART a moment after BT_WAKE */
    nano_log("hci: woke controller (%lu ms)", (unsigned long)(nano_ms() - t0));
}

/* Send one raw H4 command and log whatever comes back within `ms`. */
static void probe(const uint8_t *cmd, uint32_t len, uint32_t ms)
{
    keep_awake();
    uint32_t base = s_wr;
    nano_dcache_clean((uint32_t)(uintptr_t)cmd, len);
    int r = ((tx_fn_t)TX_ORIG)(cmd, len);
    uint32_t t0 = nano_ms();
    while (nano_ms() - t0 < ms) nano_sleep_ms(5);
    uint32_t n = s_wr - base;
    char hex[3 * 20 + 4];
    int k = 0;
    for (uint32_t i = 0; i < n && i < 20; i++)
        k += snprintf(hex + k, sizeof hex - (size_t)k, "%02x ", s_ring[(base + i) & (RING_SIZE - 1)]);
    hex[k] = 0;
    nano_log("hci: probe %02x%02x tx=%x rx %lu bytes: %s", cmd[2], cmd[1], r, (unsigned long)n, hex);
}

bool hci_nano_os_bt_on(void) { return TRANSPORT_ACTIVE != 0; }

int hci_nano_attach(void)
{
    volatile uint32_t *rx = (volatile uint32_t *)RX_SLOT_ADDR;
    volatile uint32_t *tx = (volatile uint32_t *)TX_SLOT_ADDR;
    if (s_installed) return 0;
    if (*rx != RX_ORIG || *tx != TX_ORIG) {
        nano_log("hci: unexpected OS slots rx=%08lx tx=%08lx", (unsigned long)*rx, (unsigned long)*tx);
        return -1;
    }
    s_os_last_ms = nano_ms();
    *rx = (uint32_t)(uintptr_t)hook_rx;
    *tx = (uint32_t)(uintptr_t)hook_tx;
    nano_dmb();
    s_installed = 1;
    nano_log("hci: watching OS traffic");
    return 0;
}

int hci_nano_claim(void)
{
    if (hci_nano_attach() != 0) return -1;
    /* Wait for the OS stack to finish what it is doing (boot-time controller
       init takes a while after the Home screen appears). */
    uint32_t start = nano_ms();
    for (;;) {
        uint32_t now = nano_ms();
        if (now >= 45000 && now - s_os_last_ms >= 2500) break;
        if (now - start > 60000) { nano_log("hci: OS never went quiet, claiming anyway"); break; }
        nano_sleep_ms(50);
    }
    if (!TRANSPORT_ACTIVE) { nano_log("hci: OS Bluetooth transport went down"); return -1; }
    s_rd = s_wr;
    s_claimed = 1;
    keep_awake();
    nano_dmb();
    nano_log("hci: claimed controller (os transport active=%lu)", (unsigned long)TRANSPORT_ACTIVE);
    return 0;
}

void hci_nano_release(void)
{
    s_claimed = 0;
    nano_dmb();
    deliver_fakes();
    nano_log("hci: released controller (rx=%lu tx=%lu dropped os tx=%lu overflow=%lu)",
             (unsigned long)s_rx_bytes, (unsigned long)s_tx_bytes,
             (unsigned long)s_os_tx_dropped, (unsigned long)s_overflow);
}

void hci_nano_counters(uint32_t *rx, uint32_t *tx) { if (rx) *rx = s_rx_bytes; if (tx) *tx = s_tx_bytes; }

/* ---- btstack transport -------------------------------------------------- */

static void (*s_handler)(uint8_t type, uint8_t *packet, uint16_t size);
static btstack_data_source_t s_ds;
static volatile int s_sent_pending;
static uint8_t s_tx_buf[1 + 4 + 1100];

enum { H4_TYPE, H4_HDR, H4_PAYLOAD };
static int s_state;
static uint8_t s_type;
static uint32_t s_need, s_have, s_hdr_len;
static uint8_t s_rx_buf[HCI_INCOMING_PRE_BUFFER_SIZE + 4 + HCI_ACL_PAYLOAD_SIZE + 8];
#define RXP (s_rx_buf + HCI_INCOMING_PRE_BUFFER_SIZE)

static void h4_reset(void) { s_state = H4_TYPE; s_have = 0; }

static void h4_byte_block(void)
{
    /* Drain the ring; deliver complete packets. */
    uint32_t wr = s_wr;
    nano_dmb();
    while (s_rd != wr) {
        uint8_t b = s_ring[s_rd & (RING_SIZE - 1)];
        s_rd++;
        switch (s_state) {
        case H4_TYPE:
            if (b == HCI_EVENT_PACKET) { s_hdr_len = 2; }
            else if (b == HCI_ACL_DATA_PACKET) { s_hdr_len = 4; }
            else if (b == HCI_SCO_DATA_PACKET) { s_hdr_len = 3; }
            else { nano_log("hci: rx junk %02x", b); break; }
            s_type = b; s_have = 0; s_state = H4_HDR;
            break;
        case H4_HDR:
            RXP[s_have++] = b;
            if (s_have == s_hdr_len) {
                if (s_type == HCI_EVENT_PACKET) s_need = RXP[1];
                else if (s_type == HCI_ACL_DATA_PACKET) s_need = little_endian_read_16(RXP, 2);
                else s_need = RXP[2];
                if (s_hdr_len + s_need > sizeof s_rx_buf - HCI_INCOMING_PRE_BUFFER_SIZE) {
                    nano_log("hci: rx packet too long type=%u len=%lu", s_type, (unsigned long)s_need);
                    h4_reset();
                    break;
                }
                s_need += s_hdr_len;
                s_state = H4_PAYLOAD;
                if (s_have == s_need) goto deliver;
            }
            break;
        case H4_PAYLOAD:
            RXP[s_have++] = b;
            if (s_have == s_need) {
deliver:
                h4_reset();
                if (s_handler) s_handler(s_type, RXP, (uint16_t)s_need);
                wr = s_wr;   /* handler may have taken time */
            }
            break;
        }
    }
}

static void transport_process(btstack_data_source_t *ds, btstack_data_source_callback_type_t type)
{
    (void)ds; (void)type;
    if (s_sent_pending) {
        static const uint8_t sent[] = { HCI_EVENT_TRANSPORT_PACKET_SENT, 0 };
        s_sent_pending = 0;
        if (s_handler) s_handler(HCI_EVENT_PACKET, (uint8_t *)sent, sizeof sent);
    }
    static uint32_t last_stamp;
    uint32_t now = nano_ms();
    if (now - last_stamp >= 100) { last_stamp = now; stamp_activity(); }
    if (s_fake_rd != s_fake_wr) deliver_fakes();
    if (s_rd != s_wr) h4_byte_block();
}

static void t_init(const void *cfg) { (void)cfg; }

static int t_open(void)
{
    h4_reset();
    if (hci_nano_claim() != 0) return -1;
    static const uint8_t read_version[] = { 0x01, 0x01, 0x10, 0x00 };
    probe(read_version, sizeof read_version, 200);
    s_rd = s_wr;
    btstack_run_loop_set_data_source_handler(&s_ds, transport_process);
    btstack_run_loop_enable_data_source_callbacks(&s_ds, DATA_SOURCE_CALLBACK_POLL);
    btstack_run_loop_add_data_source(&s_ds);
    return 0;
}

static int t_close(void)
{
    btstack_run_loop_remove_data_source(&s_ds);
    hci_nano_release();
    return 0;
}

static void t_register(void (*h)(uint8_t, uint8_t *, uint16_t)) { s_handler = h; }
static int t_can_send(uint8_t type) { (void)type; return !s_sent_pending; }

static int t_send(uint8_t type, uint8_t *packet, int size)
{
    if (size + 1 > (int)sizeof s_tx_buf) { nano_log("hci: tx too long %d", size); return -1; }
    keep_awake();
    s_tx_buf[0] = type;
    uint32_t t0 = nano_ms();
    memcpy(s_tx_buf + 1, packet, (size_t)size);
    /* UartWrite DMAs straight from our buffer: push it out of the D-cache. */
    nano_dcache_clean((uint32_t)(uintptr_t)s_tx_buf, (uint32_t)size + 1);
    int r = ((tx_fn_t)TX_ORIG)(s_tx_buf, (uint32_t)size + 1);
    if (r != TX_OK) nano_log("hci: uart tx error %x", r);
    if (nano_ms() - t0 > 50) nano_log("hci: slow uart tx %lu ms", (unsigned long)(nano_ms() - t0));
    s_tx_bytes += (uint32_t)size + 1;
    s_sent_pending = 1;
    return 0;
}

static const hci_transport_t s_transport = {
    "nano7-h4", t_init, t_open, t_close, t_register, t_can_send, t_send, NULL, NULL, NULL,
};

const hci_transport_t *hci_transport_nano_instance(void) { return &s_transport; }
