/* req.c — async HTTP(S) requests for apps (nanonet_api_t.req_*).
 *
 * Apps must not run blocking network code in their own threads: their code is
 * unloaded when they exit. Instead they post a request here, poll it from the
 * UI task and free it. Two worker threads at NANO_PRIO_WORK run the requests
 * through http.c; results stay in NanoNET's heap until req_free (or until they
 * have sat unclaimed for REQ_TTL_MS, e.g. because the app exited). */
#include <string.h>
#include <stdlib.h>
#include "nano_os.h"
#include "nanonet.h"
#include "http.h"
#include "req.h"

#define MAX_REQS     16
#define NWORKERS     2
#define DEF_MAX_BODY (256u * 1024u)
#define HARD_MAX     (4u * 1024u * 1024u)
#define REQ_TTL_MS   120000u

typedef struct {
    int      id;                 /* 0 = slot free */
    volatile nn_req_state_t state;
    volatile int cancelled;
    int      running;            /* a worker owns it */
    char    *method, *url, *headers;
    void    *body;
    uint32_t body_len;
    nn_http_opts_t opts;
    http_t  *volatile h;         /* while running, for cancellation */
    char    *resp;
    uint32_t resp_len;
    int      status;             /* HTTP status, or NN_ERR_* when failed */
    uint32_t done_ms;
} req_t;

static req_t s_req[MAX_REQS];
static nano_mutex_t s_mx;
static nano_sem_t s_work;
static int s_next_id = 1;
static volatile uint32_t s_started;

static void slot_clear(req_t *r)
{
    free(r->method); free(r->url); free(r->headers); free(r->body); free(r->resp);
    memset(r, 0, sizeof *r);
}

static void run(req_t *r)
{
    int err = 0;
    http_t *h = http_open_cancellable(r->method, r->url, r->headers, r->body, r->body_len, &r->opts,
                                      &r->cancelled, &err);
    if (!h) { r->status = r->cancelled ? NN_ERR_ABORTED : (err ? err : NN_ERR_CONNECT); return; }
    nano_mutex_lock(&s_mx);
    r->h = h;
    if (r->cancelled) http_abort(h);
    nano_mutex_unlock(&s_mx);
    uint32_t max = r->opts.max_body ? r->opts.max_body : DEF_MAX_BODY;
    if (max > HARD_MAX) max = HARD_MAX;
    r->status = h->pub.status;
    uint32_t len = 0;
    char *body = http_read_all(h, max, &len, &err);
    /* http_read_all stops at max-1 bytes: anything left means it was cut */
    bool cut = body && len + 1 >= max && !h->eof && h->remaining != 0;
    nano_mutex_lock(&s_mx);
    r->h = NULL;
    nano_mutex_unlock(&s_mx);
    http_close(h);
    if (cut) { free(body); r->status = NN_ERR_TOOBIG; return; }
    if (!body) { r->status = r->cancelled ? NN_ERR_ABORTED : (err ? err : NN_ERR_RESET); return; }
    r->resp = body;
    r->resp_len = len;
}

static void *worker(void *arg)
{
    (void)arg;
    for (;;) {
        nano_sem_wait(&s_work);
        req_t *r = NULL;
        nano_mutex_lock(&s_mx);
        for (int i = 0; i < MAX_REQS; i++)
            if (s_req[i].id && s_req[i].state == NN_REQ_PENDING && !s_req[i].running) { r = &s_req[i]; break; }
        if (r) r->running = 1;
        nano_mutex_unlock(&s_mx);
        if (!r) continue;
        if (!r->cancelled) run(r);
        nano_mutex_lock(&s_mx);
        bool ok = r->resp && !r->cancelled;
        if (!ok && r->status > 0) r->status = r->cancelled ? NN_ERR_ABORTED : NN_ERR_RESET;
        nano_log("req: %d %s %s -> %d (%lu bytes)%s", r->id, r->method, r->url, r->status,
                 (unsigned long)r->resp_len, r->cancelled ? " cancelled" : "");
        if (r->cancelled) slot_clear(r);     /* nobody will poll it */
        else {
            r->running = 0;
            r->done_ms = nano_ms();
            r->state = ok ? NN_REQ_DONE : NN_REQ_FAILED;
        }
        nano_mutex_unlock(&s_mx);
    }
    return NULL;
}

static void start_workers(void)
{
    if (!nano_atomic_cas(&s_started, 0, 1)) return;
    for (int i = 0; i < NWORKERS; i++)
        if (nano_thread_create_prio(worker, NULL, 16 * 1024, NANO_PRIO_WORK) != 0)
            nano_log("req: worker %d failed to start", i);
}

static char *dup_or_null(const char *s) { return s ? strdup(s) : NULL; }

static int api_req_http(const char *method, const char *url, const char *headers,
                        const void *body, uint32_t body_len, const nn_http_opts_t *opts)
{
    if (!url || !*url) return NN_ERR_URL;
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return NN_ERR_URL;
    start_workers();
    int id = NN_ERR_BUSY;
    nano_mutex_lock(&s_mx);
    uint32_t now = nano_ms();
    req_t *r = NULL;
    for (int i = 0; i < MAX_REQS; i++) {
        req_t *q = &s_req[i];
        if (q->id && (q->state == NN_REQ_DONE || q->state == NN_REQ_FAILED) && now - q->done_ms > REQ_TTL_MS) {
            nano_log("req: %d expired unclaimed", q->id);
            slot_clear(q);
        }
        if (!q->id && !r) r = q;
    }
    if (r) {
        r->method = strdup(method && *method ? method : "GET");
        r->url = strdup(url);
        r->headers = dup_or_null(headers);
        if (body && body_len) { r->body = malloc(body_len); if (r->body) memcpy(r->body, body, body_len); }
        if (!r->method || !r->url || (headers && !r->headers) || (body && body_len && !r->body)) {
            slot_clear(r);
            id = NN_ERR_NOMEM;
        } else {
            r->body_len = body && body_len ? body_len : 0;
            if (opts) r->opts = *opts;
            r->id = id = s_next_id++;
            if (s_next_id <= 0) s_next_id = 1;
            r->state = NN_REQ_PENDING;
        }
    }
    nano_mutex_unlock(&s_mx);
    if (id > 0) nano_sem_post(&s_work);
    return id;
}

static nn_req_state_t api_req_poll(int id, const char **body, uint32_t *len, int *http_status)
{
    nn_req_state_t st = NN_REQ_FREE;
    nano_mutex_lock(&s_mx);
    for (int i = 0; i < MAX_REQS; i++) {
        req_t *r = &s_req[i];
        if (r->id != id || r->cancelled) continue;
        st = r->state;
        if (st == NN_REQ_DONE || st == NN_REQ_FAILED) {
            if (body) *body = r->resp;
            if (len) *len = r->resp_len;
            if (http_status) *http_status = r->status;
            r->done_ms = nano_ms();          /* still in use: restart the TTL */
        }
        break;
    }
    nano_mutex_unlock(&s_mx);
    return st;
}

static void api_req_free(int id)
{
    if (id <= 0) return;
    nano_mutex_lock(&s_mx);
    for (int i = 0; i < MAX_REQS; i++) {
        req_t *r = &s_req[i];
        if (r->id != id) continue;
        if (r->running) {                    /* the worker frees it when it returns */
            r->cancelled = 1;
            if (r->h) http_abort(r->h);
        } else {
            slot_clear(r);
        }
        break;
    }
    nano_mutex_unlock(&s_mx);
}

void req_fill_api(nanonet_api_t *a)
{
    nano_mutex_init(&s_mx);
    nano_sem_init(&s_work);
    a->req_http = api_req_http;
    a->req_poll = api_req_poll;
    a->req_free = api_req_free;
}
