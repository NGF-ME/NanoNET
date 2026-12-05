/* main.c — NanoNET service entry: API table, heartbeat, stall monitor. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "hb_sdk.h"
#include "nanonet.h"
#include "svc_fs.h"
#include "bt/bt.h"
#include "nsock.h"
#include "tls.h"
#include "http.h"
#include "req.h"

static struct {
    nano_log_ring_t hdr;
    char buf[NANO_LOG_SIZE];
} s_log __attribute__((aligned(8)));

static nanonet_api_t s_api;
static volatile uint32_t s_inited;

static void heap_stats(uint32_t *used, uint32_t *peak, uint32_t *os_free, uint32_t *os_largest)
{
    unsigned long u = 0, p = 0;
    nano_malloc_stats(&u, &p, NULL);
    if (used) *used = u;
    if (peak) *peak = p;
    if (os_free) *os_free = nano_os_heap_free();
    if (os_largest) *os_largest = nano_os_heap_largest();
}

/* ---- stream API: internal types are the public ones with private tails ---- */
static bool api_net_online(void) { return nsock_net_ready(); }
static int api_resolve(const char *host, uint32_t *ip, uint32_t timeout_ms) { return nsock_resolve(host, ip, timeout_ms); }
static nn_http_t *api_http_open(const char *method, const char *url, const char *headers,
                                const void *body, uint32_t body_len, const nn_http_opts_t *opts, int *err)
{
    http_t *h = http_open(method, url, headers, body, body_len, opts, err);
    return h ? &h->pub : NULL;
}
static int api_http_read(nn_http_t *h, void *buf, uint32_t len) { return http_read((http_t *)h, buf, len); }
static char *api_http_read_all(nn_http_t *h, uint32_t max, uint32_t *out_len, int *err)
{
    return http_read_all((http_t *)h, max, out_len, err);
}
static void api_http_abort(nn_http_t *h) { http_abort((http_t *)h); }
static void api_http_close(nn_http_t *h) { http_close((http_t *)h); }
static void api_mem_free(void *p) { free(p); }

static void stream_fill_api(nanonet_api_t *a)
{
    a->net_online = api_net_online;
    a->net_resolve = api_resolve;
    a->sock_connect = nsock_connect;
    a->sock_send = nsock_send;
    a->sock_recv = nsock_recv;
    a->sock_available = nsock_available;
    a->sock_abort = nsock_abort;
    a->sock_close = nsock_close;
    a->tls_connect = tls_connect;
    a->tls_write = tls_write;
    a->tls_read = tls_read;
    a->tls_abort = tls_abort;
    a->tls_close = tls_close;
    a->http_open = api_http_open;
    a->http_read = api_http_read;
    a->http_read_all = api_http_read_all;
    a->http_abort = api_http_abort;
    a->http_close = api_http_close;
    a->mem_free = api_mem_free;
    a->random = tls_random;
    a->strerror = nsock_strerror;
}

static void *heartbeat(void *arg)
{
    (void)arg;
    for (uint32_t n = 0;; n++) {
        s_api.alive_ms = nano_ms();
        if (n % 300 == 0) {
            uint32_t u, p, f, l;
            heap_stats(&u, &p, &f, &l);
            nano_log("hb: nanonet used=%lu peak=%lu os free=%lu largest=%lu", u, p, f, l);
        }
        nano_sleep_ms(100);
    }
    return NULL;
}

/* Stall monitor: runs above every OS task (kernel prio 2; the OS's own go down
   to 3) and wakes every 250 ms. If the heartbeat (prio 51, just above the UI
   task) has not run for 3 s, something is hogging the CPU: dump the task table (state, saved SP and
   the top of each saved stack). The first dump lists every task, later ones
   only tasks whose saved context changed, i.e. the ones that ran meanwhile.
   The log ring survives the watchdog reboot (read it with nanolog --scan
   before the service is loaded again). */
#define MON_TASKS 96
static uint32_t s_mon_prev[MON_TASKS][3];

static void dump_tasks(uint32_t stalled_ms, bool all)
{
    const uint32_t *t = (const uint32_t *)0x08aad6a0u;
    const uint32_t *cur = *(const uint32_t **)0x0890b950u;
    nano_log("mon: heartbeat stalled %lu ms%s", (unsigned long)stalled_ms, all ? " (all tasks)" : " (changed)");
    for (int i = 0; i < MON_TASKS; i++, t += 15) {
        if (!t[0] && !t[1] && !t[9]) continue;
        const uint32_t *sp = (const uint32_t *)t[4];
        bool sp_ok = (uint32_t)sp >= 0x08000000u && (uint32_t)sp < 0x0c000000u - 64u;
        uint32_t w0 = sp_ok ? sp[0] : 0, w1 = sp_ok ? sp[1] : 0;
        bool changed = s_mon_prev[i][0] != t[4] || s_mon_prev[i][1] != w0 || s_mon_prev[i][2] != w1;
        s_mon_prev[i][0] = t[4]; s_mon_prev[i][1] = w0; s_mon_prev[i][2] = w1;
        if (!all && !changed) continue;
        if (all && t[7] != 0 && (t[9] < 45 || t[9] > 70)) continue;   /* baseline: ready tasks + ours */
        if (!sp_ok || t == cur) {
            nano_log("mon: t%d p%lu st%03lx e%08lx sp%08lx%s", i, (unsigned long)t[9], (unsigned long)t[7],
                     (unsigned long)t[3], (unsigned long)t[4], t == cur ? " (monitor)" : "");
            continue;
        }
        nano_log("mon: t%d p%lu st%03lx sp%08lx | %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx",
                 i, (unsigned long)t[9], (unsigned long)t[7], (unsigned long)t[4],
                 (unsigned long)sp[0], (unsigned long)sp[1], (unsigned long)sp[2], (unsigned long)sp[3],
                 (unsigned long)sp[4], (unsigned long)sp[5], (unsigned long)sp[6], (unsigned long)sp[7],
                 (unsigned long)sp[8], (unsigned long)sp[9], (unsigned long)sp[10], (unsigned long)sp[11],
                 (unsigned long)sp[12], (unsigned long)sp[13], (unsigned long)sp[14], (unsigned long)sp[15],
                 (unsigned long)sp[16], (unsigned long)sp[17]);
    }
}

/* background-work probe (prio 54, with TLS / prefetch / downloads): reports
   long starvation of that level, which is expected under load but worth seeing */
static volatile uint32_t s_work_ms;
static void *work_probe(void *arg)
{
    (void)arg;
    for (;;) { s_work_ms = nano_ms(); nano_sleep_ms(100); }
    return NULL;
}

static void *monitor(void *arg)
{
    (void)arg;
    uint32_t dumps = 0, next_dump = 4500, ticks = 0;
    bool stalled = false;
    for (;;) {
        nano_sleep_ms(250);
        static uint32_t s_work_worst;
        uint32_t wage = s_work_ms ? nano_ms() - s_work_ms : 0;
        if (wage >= 3000 && wage > s_work_worst) s_work_worst = wage;
        else if (wage < 3000 && s_work_worst) {
            nano_log("mon: background work (prio %d) waited %lu ms", NANO_PRIO_WORK, (unsigned long)s_work_worst);
            s_work_worst = 0;
        }
        uint32_t age = nano_ms() - s_api.alive_ms;
        if (age < 3000) {
            if (stalled) nano_log("mon: heartbeat back after stall");
            stalled = false; next_dump = 4500;
            continue;
        }
        if (!stalled) dump_tasks(age, true), dumps++;   /* baseline */
        stalled = true;
        if (++ticks % 8 == 0) nano_log("mon: still stalled %lu ms", (unsigned long)age);
        if (age >= next_dump && dumps < 16) {
            dumps++;
            dump_tasks(age, false);
            next_dump = age + (age < 10000 ? 1500 : 10000);
        }
    }
    return NULL;
}

static void write_loc(void)
{
    char line[48];
    hb_fs_mkdir(NANONET_DATA_DIR);
    int n = snprintf(line, sizeof line, "%08lx %08lx\n",
                     (unsigned long)(uintptr_t)&s_api, (unsigned long)s_api.nonce);
    if (!hb_fs_write(NANONET_LOC_PATH, line, (uint32_t)n))
        nano_log("svc: cannot write %s", NANONET_LOC_PATH);
}

__attribute__((section(".text.entry"), used, noinline))
nanonet_api_t *payload_entry(int op, void *arg)
{
    (void)arg;
    if (op != 0) return NULL;
    if (!nano_atomic_cas(&s_inited, 0, 1)) return &s_api;

    s_log.hdr.magic = NANO_LOG_MAGIC;
    s_log.hdr.size = NANO_LOG_SIZE;
    s_log.hdr.head = 0;
    s_log.hdr.self = (uint32_t)(uintptr_t)&s_log;
    nano_log_attach(&s_log.hdr);
    nano_log("NanoNET v%u loaded at %p, os heap free=%lu largest=%lu", NANONET_VERSION,
             (void *)&s_api, (unsigned long)nano_os_heap_free(), (unsigned long)nano_os_heap_largest());

    s_api.version = NANONET_VERSION;
    s_api.self = &s_api;
    s_api.nonce = (uint32_t)nano_us64() ^ 0x9e3779b9u;
    s_api.size = sizeof s_api;
    s_api.log = &s_log.hdr;
    s_api.alive_ms = nano_ms();
    s_api.heap_stats = heap_stats;
    s_api.fs_lock = svc_fs_lock;
    svc_fs_init();
    /* above the UI task: alive_ms says "the service is running", which apps
       check before reusing it (client/nanonet_client.c); at the work priority a
       long TLS handshake starved it and looked like a dead service */
    if (nano_thread_create_prio(heartbeat, NULL, 8192, NANO_PRIO_UI - 1) != 0)
        nano_log("svc: heartbeat thread failed");
    if (nano_thread_create_prio(work_probe, NULL, 2048, NANO_PRIO_WORK) != 0)
        nano_log("svc: work probe thread failed");
    if (nano_thread_create_prio(monitor, NULL, 4096, 2) != 0)
        nano_log("svc: monitor thread failed");
    bt_fill_api(&s_api);
    req_fill_api(&s_api);
    stream_fill_api(&s_api);
    nano_dmb();
    s_api.magic = NANONET_MAGIC;

    write_loc();
    nano_log("nanonet: ready");
    return &s_api;
}
