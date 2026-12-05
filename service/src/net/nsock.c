/* nsock.c — see nsock.h. */
#include <string.h>
#include <stdlib.h>
#include "lwip/tcp.h"
#include "lwip/dns.h"
#include "lwip/netif.h"
#include "btstack_run_loop.h"
#include "nano_os.h"
#include "nsock.h"

#define RX_RING  (64u * 1024u)   /* power of two, >= TCP_WND */
#define TX_RING  (16u * 1024u)
#define MAX_SOCKS 6

enum { S_FREE, S_DNS, S_CONNECTING, S_OPEN, S_EOF, S_ERROR, S_CLOSING };

struct nn_sock {
    volatile int state;
    volatile int err;
    volatile int want_close, want_abort;
    char host[128];
    uint16_t port;
    ip_addr_t ip;
    struct tcp_pcb *pcb;
    uint8_t *rx, *tx;
    volatile uint32_t rx_wr, rx_rd, tx_wr, tx_rd;   /* free-running */
    uint32_t rx_acked;                               /* bytes reported via tcp_recved */
    nano_sem_t ev;                                   /* posted on any progress */
    volatile int in_use;
    int started;
};

static nsock_t s_socks[MAX_SOCKS];
static nano_mutex_t s_lock;
static btstack_data_source_t s_ds;
static volatile int s_inited;

/* resolve-only requests reuse a socket slot with port 0 */

static void wake(nsock_t *s) { nano_sem_post(&s->ev); }

static void fail(nsock_t *s, int err)
{
    if (s->state != S_ERROR) { s->err = err; s->state = S_ERROR; }
    wake(s);
}

/* ---- lwIP callbacks (net thread) ---- */

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t e)
{
    nsock_t *s = arg;
    (void)pcb;
    if (!p) { if (s->state == S_OPEN) s->state = S_EOF; wake(s); return ERR_OK; }
    if (e != ERR_OK) { pbuf_free(p); return e; }
    uint32_t room = RX_RING - (s->rx_wr - s->rx_rd);
    if (p->tot_len > room) return ERR_MEM;   /* cannot happen with window <= ring; lwIP retries */
    uint32_t wr = s->rx_wr;
    for (struct pbuf *q = p; q; q = q->next) {
        const uint8_t *d = q->payload;
        for (uint16_t i = 0; i < q->len; i++) s->rx[(wr + i) & (RX_RING - 1)] = d[i];
        wr += q->len;
    }
    nano_dmb();
    s->rx_wr = wr;
    pbuf_free(p);
    wake(s);
    return ERR_OK;
}

static err_t on_sent(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)pcb; (void)len;
    wake(arg);
    return ERR_OK;
}

static void on_err(void *arg, err_t e)
{
    nsock_t *s = arg;
    s->pcb = NULL;   /* already freed by lwIP */
    fail(s, e == ERR_RST ? NSOCK_ERR_RESET : e == ERR_ABRT ? NSOCK_ERR_ABORTED : NSOCK_ERR_CONNECT);
}

static err_t on_connected(void *arg, struct tcp_pcb *pcb, err_t e)
{
    nsock_t *s = arg;
    (void)pcb;
    if (e != ERR_OK) { fail(s, NSOCK_ERR_CONNECT); return ERR_OK; }
    s->state = S_OPEN;
    wake(s);
    return ERR_OK;
}

static void start_connect(nsock_t *s)
{
    s->pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!s->pcb) { fail(s, NSOCK_ERR_NOMEM); return; }
    tcp_arg(s->pcb, s);
    tcp_recv(s->pcb, on_recv);
    tcp_sent(s->pcb, on_sent);
    tcp_err(s->pcb, on_err);
    tcp_nagle_disable(s->pcb);
    s->state = S_CONNECTING;
    if (tcp_connect(s->pcb, &s->ip, s->port, on_connected) != ERR_OK) {
        tcp_abort(s->pcb);   /* calls on_err */
        s->pcb = NULL;
        fail(s, NSOCK_ERR_CONNECT);
    }
}

static void on_dns(const char *name, const ip_addr_t *ip, void *arg)
{
    nsock_t *s = arg;
    (void)name;
    if (s->state != S_DNS) return;
    if (!ip) { nano_log("nsock: dns %s failed", s->host); fail(s, NSOCK_ERR_DNS); return; }
    s->ip = *ip;
    nano_log("nsock: %s -> %s:%u", s->host, ipaddr_ntoa(ip), s->port);
    if (s->port == 0) { s->state = S_OPEN; wake(s); return; }   /* resolve only */
    start_connect(s);
}

static void pump(nsock_t *s)
{
    if (!s->pcb) return;
    /* open the receive window for what the reader consumed */
    uint32_t consumed = s->rx_rd - s->rx_acked;
    while (consumed) {
        uint16_t n = consumed > 0xffff ? 0xffff : (uint16_t)consumed;
        tcp_recved(s->pcb, n);
        s->rx_acked += n;
        consumed -= n;
    }
    /* move queued TX bytes into lwIP */
    bool wrote = false;
    while (s->tx_rd != s->tx_wr) {
        uint32_t avail = s->tx_wr - s->tx_rd;
        uint32_t off = s->tx_rd & (TX_RING - 1);
        uint32_t chunk = TX_RING - off < avail ? TX_RING - off : avail;
        uint32_t room = tcp_sndbuf(s->pcb);
        if (chunk > room) chunk = room;
        if (chunk > 0xffff) chunk = 0xffff;
        if (!chunk || tcp_sndqueuelen(s->pcb) >= TCP_SND_QUEUELEN - 2) break;
        if (tcp_write(s->pcb, s->tx + off, (u16_t)chunk, TCP_WRITE_FLAG_COPY) != ERR_OK) break;
        s->tx_rd += chunk;
        wrote = true;
    }
    if (wrote) { tcp_output(s->pcb); wake(s); }
}

static void close_pcb(nsock_t *s)
{
    if (s->pcb) {
        tcp_arg(s->pcb, NULL);
        tcp_recv(s->pcb, NULL);
        tcp_sent(s->pcb, NULL);
        tcp_err(s->pcb, NULL);
        if (tcp_close(s->pcb) != ERR_OK) tcp_abort(s->pcb);
        s->pcb = NULL;
    }
}

static void poll_socks(btstack_data_source_t *ds, btstack_data_source_callback_type_t t)
{
    (void)ds; (void)t;
    for (int i = 0; i < MAX_SOCKS; i++) {
        nsock_t *s = &s_socks[i];
        if (!s->in_use) continue;
        if (s->want_close) {
            close_pcb(s);
            free(s->rx); free(s->tx);
            s->rx = s->tx = NULL;
            nano_sem_destroy(&s->ev);
            s->state = S_FREE;
            nano_dmb();
            s->in_use = 0;
            continue;
        }
        if (s->want_abort && s->state != S_ERROR) {
            if (s->pcb) { tcp_abort(s->pcb); s->pcb = NULL; }   /* on_err sets ABORTED */
            fail(s, NSOCK_ERR_ABORTED);
            continue;
        }
        if (s->state == S_DNS && !s->started) {
            s->started = 1;
            if (s->ip.addr) {
                if (s->port) start_connect(s); else { s->state = S_OPEN; wake(s); }
            } else {
                ip_addr_t a;
                err_t e = dns_gethostbyname(s->host, &a, on_dns, s);
                if (e == ERR_OK) on_dns(NULL, &a, s);
                else if (e != ERR_INPROGRESS) fail(s, NSOCK_ERR_DNS);
            }
        }
        if (s->state == S_OPEN || s->state == S_EOF) pump(s);
    }
}

void nsock_init(void)
{
    if (s_inited) return;
    nano_mutex_init(&s_lock);
    btstack_run_loop_set_data_source_handler(&s_ds, poll_socks);
    btstack_run_loop_enable_data_source_callbacks(&s_ds, DATA_SOURCE_CALLBACK_POLL);
    btstack_run_loop_add_data_source(&s_ds);
    s_inited = 1;
}

bool nsock_net_ready(void)
{
    struct netif *n = netif_default;
    return s_inited && n && netif_is_up(n) && netif_is_link_up(n) && ip4_addr_get_u32(netif_ip4_addr(n)) != 0;
}

static nsock_t *alloc_sock(void)
{
    nano_mutex_lock(&s_lock);
    nsock_t *s = NULL;
    for (int i = 0; i < MAX_SOCKS; i++) if (!s_socks[i].in_use) { s = &s_socks[i]; break; }
    if (s) {
        memset(s, 0, sizeof *s);
        nano_sem_init(&s->ev);
        s->in_use = 1;
    }
    nano_mutex_unlock(&s_lock);
    return s;
}

/* Wait until cond(s) or timeout. */
static bool wait_for(nsock_t *s, bool (*cond)(nsock_t *), uint32_t timeout_ms)
{
    uint32_t start = nano_ms();
    while (!cond(s)) {
        uint32_t el = nano_ms() - start;
        if (el >= timeout_ms) return cond(s);
        nano_sem_timedwait(&s->ev, timeout_ms - el > 20 ? 20 : timeout_ms - el);
    }
    return true;
}

static bool c_settled(nsock_t *s) { return s->state == S_OPEN || s->state == S_ERROR || s->state == S_EOF; }

static nsock_t *start(const char *host, uint16_t port, int *err)
{
    if (!nsock_net_ready()) { *err = NSOCK_ERR_NONET; return NULL; }
    nsock_t *s = alloc_sock();
    if (!s) { *err = NSOCK_ERR_NOMEM; return NULL; }
    if (port) {
        s->rx = malloc(RX_RING);
        s->tx = malloc(TX_RING);
        if (!s->rx || !s->tx) { s->want_close = 1; *err = NSOCK_ERR_NOMEM; return NULL; }
    }
    s->port = port;
    ip_addr_t lit;
    if (ipaddr_aton(host, &lit)) s->ip = lit;
    strlcpy(s->host, host, sizeof s->host);
    nano_dmb();
    s->state = S_DNS;   /* the net thread takes it from here */
    return s;
}

int nsock_resolve(const char *host, uint32_t *ip, uint32_t timeout_ms)
{
    int err = 0;
    nsock_t *s = start(host, 0, &err);
    if (!s) return err;
    wait_for(s, c_settled, timeout_ms);
    int r = s->state == S_OPEN ? 0 : s->state == S_ERROR ? s->err : NSOCK_ERR_TIMEOUT;
    if (!r) *ip = ip4_addr_get_u32(ip_2_ip4(&s->ip));
    s->want_close = 1;
    return r;
}

nsock_t *nsock_connect(const char *host, uint16_t port, uint32_t timeout_ms, int *err)
{
    int e = 0;
    nsock_t *s = start(host, port, &e);
    if (!s) { if (err) *err = e; return NULL; }
    if (!wait_for(s, c_settled, timeout_ms) || s->state != S_OPEN) {
        e = s->state == S_ERROR ? s->err : NSOCK_ERR_TIMEOUT;
        s->want_close = 1;
        if (err) *err = e;
        return NULL;
    }
    return s;
}

static bool c_tx_room(nsock_t *s) { return s->state != S_OPEN || (s->tx_wr - s->tx_rd) < TX_RING; }
static bool c_tx_drained(nsock_t *s) { return s->state != S_OPEN || s->tx_rd == s->tx_wr; }

int nsock_send(nsock_t *s, const void *buf, uint32_t len, uint32_t timeout_ms)
{
    const uint8_t *p = buf;
    uint32_t start_ms = nano_ms();
    while (len) {
        if (s->state != S_OPEN) return s->state == S_ERROR ? s->err : NSOCK_ERR_CLOSED;
        uint32_t used = s->tx_wr - s->tx_rd, room = TX_RING - used;
        if (!room) {
            uint32_t el = nano_ms() - start_ms;
            if (el >= timeout_ms || !wait_for(s, c_tx_room, timeout_ms - el)) return NSOCK_ERR_TIMEOUT;
            continue;
        }
        uint32_t n = len < room ? len : room, wr = s->tx_wr;
        for (uint32_t i = 0; i < n; i++) s->tx[(wr + i) & (TX_RING - 1)] = p[i];
        nano_dmb();
        s->tx_wr = wr + n;
        p += n; len -= n;
    }
    (void)c_tx_drained;
    return 0;
}

static bool c_rx(nsock_t *s) { return s->rx_wr != s->rx_rd || s->state != S_OPEN; }

int nsock_recv(nsock_t *s, void *buf, uint32_t len, uint32_t timeout_ms)
{
    if (!len) return 0;
    if (s->rx_wr == s->rx_rd) {
        if (s->state == S_OPEN && !wait_for(s, c_rx, timeout_ms)) return NSOCK_ERR_TIMEOUT;
        if (s->rx_wr == s->rx_rd)
            return s->state == S_EOF ? NSOCK_ERR_CLOSED : s->state == S_ERROR ? s->err : NSOCK_ERR_TIMEOUT;
    }
    uint32_t avail = s->rx_wr - s->rx_rd, n = len < avail ? len : avail, rd = s->rx_rd;
    uint8_t *d = buf;
    for (uint32_t i = 0; i < n; i++) d[i] = s->rx[(rd + i) & (RX_RING - 1)];
    nano_dmb();
    s->rx_rd = rd + n;
    return (int)n;
}

uint32_t nsock_available(nsock_t *s) { return s->rx_wr - s->rx_rd; }

void nsock_abort(nsock_t *s) { if (s) { s->want_abort = 1; wake(s); } }

void nsock_close(nsock_t *s)
{
    if (!s) return;
    /* let queued TX drain briefly so a final request isn't cut off */
    wait_for(s, c_tx_drained, 200);
    s->want_close = 1;
}

const char *nsock_strerror(int e)
{
    switch (e) {
    case NSOCK_ERR_TIMEOUT: return "timeout";
    case NSOCK_ERR_CLOSED: return "connection closed";
    case NSOCK_ERR_RESET: return "connection reset";
    case NSOCK_ERR_DNS: return "DNS lookup failed";
    case NSOCK_ERR_CONNECT: return "connect failed";
    case NSOCK_ERR_NOMEM: return "out of memory";
    case NSOCK_ERR_NONET: return "no network (connect BT PAN first)";
    case NSOCK_ERR_ABORTED: return "aborted";
    case NN_ERR_URL: return "bad URL";
    case NN_ERR_BUSY: return "too many requests";
    case NN_ERR_TOOBIG: return "response too large";
    default: return "error";
    }
}
