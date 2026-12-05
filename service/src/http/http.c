/* http.c — see http.h. */
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include "nano_os.h"
#include "nsock.h"
#include "tls.h"
#include "http.h"

#define UA "Mozilla/5.0 (iPod; nano7) NanoNET/1"

typedef struct { bool tls; char host[128]; uint16_t port; char path[1024]; } url_t;

static int parse_url(const char *url, url_t *u)
{
    memset(u, 0, sizeof *u);
    const char *p;
    if (!strncmp(url, "https://", 8)) { u->tls = true; u->port = 443; p = url + 8; }
    else if (!strncmp(url, "http://", 7)) { u->port = 80; p = url + 7; }
    else return -1;
    size_t hl = strcspn(p, ":/?#");
    if (!hl || hl >= sizeof u->host) return -1;
    memcpy(u->host, p, hl);
    p += hl;
    if (*p == ':') { u->port = (uint16_t)strtoul(p + 1, (char **)&p, 10); }
    if (!*p) strlcpy(u->path, "/", sizeof u->path);
    else if (*p == '?') { u->path[0] = '/'; strlcpy(u->path + 1, p, sizeof u->path - 1); }
    else strlcpy(u->path, p, sizeof u->path);
    char *hash = strchr(u->path, '#');
    if (hash) *hash = 0;
    return 0;
}

static int raw_write(http_t *h, const void *b, uint32_t n)
{
    return h->tls ? tls_write(h->conn, b, n) : nsock_send(h->conn, b, n, h->timeout);
}

static int raw_read_for(http_t *h, void *b, uint32_t n, uint32_t ms)
{
    if (h->tls) return tls_read(h->conn, b, n, ms);
    int r = nsock_recv(h->conn, b, n, ms);
    return r == NSOCK_ERR_CLOSED ? 0 : r;
}

static int raw_read(http_t *h, void *b, uint32_t n)
{
    if (!h->cancel) return raw_read_for(h, b, n, h->timeout);
    /* cancellable: wait in slices so a cancel request is seen promptly */
    for (uint32_t waited = 0;;) {
        if (*h->cancel) return NSOCK_ERR_ABORTED;
        uint32_t slice = h->timeout - waited < 250 ? h->timeout - waited : 250;
        int r = raw_read_for(h, b, n, slice);
        if (r != NSOCK_ERR_TIMEOUT) return r;
        waited += slice;
        if (waited >= h->timeout) return r;
    }
}

static int fill(http_t *h)
{
    if (h->buf_pos < h->buf_len) return (int)(h->buf_len - h->buf_pos);
    int r = raw_read(h, h->buf, sizeof h->buf);
    if (r <= 0) return r;
    h->buf_pos = 0;
    h->buf_len = (uint32_t)r;
    return r;
}

/* read one CRLF-terminated line (without CRLF); returns length or <0 */
static int read_line(http_t *h, char *line, uint32_t max)
{
    uint32_t n = 0;
    for (;;) {
        int r = fill(h);
        if (r < 0) return r;
        if (r == 0) return n ? (int)n : NSOCK_ERR_CLOSED;
        char c = (char)h->buf[h->buf_pos++];
        if (c == '\n') { if (n && line[n - 1] == '\r') n--; line[n] = 0; return (int)n; }
        if (n + 1 < max) line[n++] = c;
    }
}

static void conn_close(http_t *h)
{
    if (!h->conn) return;
    if (h->tls) tls_close(h->conn); else nsock_close(h->conn);
    h->conn = NULL;
}

static void add_cookie(http_t *h, const char *v)
{
    size_t old = h->pub.set_cookie ? strlen(h->pub.set_cookie) : 0, add = strlen(v);
    char *n = realloc(h->pub.set_cookie, old + add + 2);
    if (!n) return;
    if (old) n[old++] = '\n';
    memcpy(n + old, v, add + 1);
    h->pub.set_cookie = n;
}

/* "Sat, 05 Dec 2026 04:05:00 GMT" -> wall clock (first good Date wins per boot). */
static void set_clock_from_date(const char *v)
{
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    static int done;
    if (done) return;
    const char *p = strchr(v, ',');
    if (!p) return;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    char m[4] = {0};
    if (sscanf(p + 1, " %d %3s %d %d:%d:%d", &tm.tm_mday, m, &tm.tm_year, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) return;
    const char *f = strstr(mon, m);
    if (!f || tm.tm_year < 2020) return;
    tm.tm_mon = (int)(f - mon) / 3;
    tm.tm_year -= 1900;
    nano_time_set(timegm(&tm));
    done = 1;
}

static int do_request(http_t *h, const char *method, const url_t *u, const char *headers,
                      const void *body, uint32_t body_len, const http_opts_t *o)
{
    int err = 0;
    h->tls = u->tls;
    h->conn = u->tls ? (void *)tls_connect(u->host, u->port, h->timeout, &err)
                     : (void *)nsock_connect(u->host, u->port, h->timeout, &err);
    if (!h->conn) return err ? err : NSOCK_ERR_CONNECT;

    size_t cap = 1024 + strlen(u->path) + (headers ? strlen(headers) : 0);
    char *req = malloc(cap);
    if (!req) return NSOCK_ERR_NOMEM;
    int n = snprintf(req, cap, "%s %s HTTP/1.1\r\nHost: %s", method, u->path, u->host);
    if ((u->tls && u->port != 443) || (!u->tls && u->port != 80)) n += snprintf(req + n, cap - (size_t)n, ":%u", u->port);
    n += snprintf(req + n, cap - (size_t)n, "\r\n");
    if (!headers || !strcasestr(headers, "User-Agent:"))
        n += snprintf(req + n, cap - (size_t)n, "User-Agent: " UA "\r\n");
    n += snprintf(req + n, cap - (size_t)n, "Accept: */*\r\nConnection: close\r\n");
    if (o && o->range_start) n += snprintf(req + n, cap - (size_t)n, "Range: bytes=%llu-\r\n", (unsigned long long)o->range_start);
    if (body) n += snprintf(req + n, cap - (size_t)n, "Content-Length: %lu\r\n", (unsigned long)body_len);
    if (headers) n += snprintf(req + n, cap - (size_t)n, "%s", headers);
    n += snprintf(req + n, cap - (size_t)n, "\r\n");
    int r = raw_write(h, req, (uint32_t)n);
    free(req);
    if (!r && body && body_len) r = raw_write(h, body, body_len);
    if (r) return r;

    char line[4096];
    r = read_line(h, line, sizeof line);
    if (r < 0) return r;
    if (strncmp(line, "HTTP/1.", 7) || strlen(line) < 12) return NSOCK_ERR_RESET;
    h->pub.status = atoi(line + 9);
    h->pub.content_length = -1;
    for (;;) {
        r = read_line(h, line, sizeof line);
        if (r < 0) return r;
        if (r == 0) break;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *v = colon + 1;
        while (*v == ' ' || *v == '\t') v++;
        if (!strcasecmp(line, "Content-Length")) h->pub.content_length = (int64_t)strtoull(v, NULL, 10);
        else if (!strcasecmp(line, "Transfer-Encoding") && strcasestr(v, "chunked")) h->chunked = true;
        else if (!strcasecmp(line, "Content-Type")) strlcpy(h->pub.content_type, v, sizeof h->pub.content_type);
        else if (!strcasecmp(line, "Date")) set_clock_from_date(v);
        else if (!strcasecmp(line, "Location")) strlcpy(h->pub.location, v, sizeof h->pub.location);
        else if (!strcasecmp(line, "Set-Cookie")) add_cookie(h, v);
        else if (!strcasecmp(line, "Content-Range")) {
            char *slash = strchr(v, '/');
            if (slash && slash[1] != '*') h->pub.total_length = (int64_t)strtoull(slash + 1, NULL, 10);
        }
    }
    if (!h->pub.total_length) h->pub.total_length = h->pub.content_length;
    h->remaining = h->pub.content_length;
    if (!strcmp(method, "HEAD") || h->pub.status == 204 || h->pub.status == 304) h->eof = true;
    return 0;
}

http_t *http_open(const char *method, const char *url, const char *headers,
                  const void *body, uint32_t body_len, const http_opts_t *opts, int *err)
{
    return http_open_cancellable(method, url, headers, body, body_len, opts, NULL, err);
}

http_t *http_open_cancellable(const char *method, const char *url, const char *headers,
                              const void *body, uint32_t body_len, const http_opts_t *opts,
                              volatile int *cancel, int *err)
{
    http_t *h = calloc(1, sizeof *h);
    if (!h) { if (err) *err = NSOCK_ERR_NOMEM; return NULL; }
    h->timeout = opts && opts->timeout_ms ? opts->timeout_ms : 15000;
    h->cancel = cancel;
    char *cur = strdup(url);
    char m[8];
    strlcpy(m, method, sizeof m);
    for (int hop = 0; cur && hop < 6; hop++) {
        url_t u;
        if (parse_url(cur, &u)) { free(cur); free(h->pub.set_cookie); free(h); if (err) *err = NN_ERR_URL; return NULL; }
        int r = do_request(h, m, &u, headers, body, body_len, opts);
        if (r) {
            conn_close(h);
            free(h->pub.set_cookie);
            free(h); free(cur);
            if (err) *err = r;
            return NULL;
        }
        bool redirect = (h->pub.status == 301 || h->pub.status == 302 || h->pub.status == 303 || h->pub.status == 307 ||
                         h->pub.status == 308) && h->pub.location[0] && !(opts && opts->no_redirect);
        if (!redirect) { free(cur); return h; }
        /* follow */
        char *next;
        if (h->pub.location[0] == '/') {
            size_t n = strlen(u.host) + strlen(h->pub.location) + 32;
            next = malloc(n);
            if (next) snprintf(next, n, "%s://%s:%u%s", u.tls ? "https" : "http", u.host, u.port, h->pub.location);
        } else next = strdup(h->pub.location);
        nano_log("http: %d -> %s", h->pub.status, h->pub.location);
        conn_close(h);
        int st = h->pub.status;
        char *keep = h->pub.set_cookie;
        uint32_t t = h->timeout;
        memset(h, 0, sizeof *h);
        h->pub.set_cookie = keep;
        h->timeout = t;
        h->cancel = cancel;
        if (st == 303 || ((st == 301 || st == 302) && strcmp(m, "GET"))) { strlcpy(m, "GET", sizeof m); body = NULL; body_len = 0; }
        free(cur);
        cur = next;
    }
    free(cur);
    free(h->pub.set_cookie);
    free(h);
    if (err) *err = NSOCK_ERR_CONNECT;
    return NULL;
}

int http_read(http_t *h, void *out, uint32_t len)
{
    if (h->eof || !len) return 0;
    uint8_t *d = out;
    if (h->chunked) {
        if (!h->chunk_left) {
            char line[64];
            int r = read_line(h, line, sizeof line);
            if (r == 0) r = read_line(h, line, sizeof line);   /* CRLF after previous chunk */
            if (r < 0) return r;
            h->chunk_left = (uint32_t)strtoul(line, NULL, 16);
            if (!h->chunk_left) { h->eof = true; return 0; }
        }
        if (len > h->chunk_left) len = h->chunk_left;
    } else if (h->remaining >= 0) {
        if (h->remaining == 0) { h->eof = true; return 0; }
        if ((int64_t)len > h->remaining) len = (uint32_t)h->remaining;
    }
    int r;
    if (h->buf_pos < h->buf_len) {
        uint32_t n = h->buf_len - h->buf_pos;
        if (n > len) n = len;
        memcpy(d, h->buf + h->buf_pos, n);
        h->buf_pos += n;
        r = (int)n;
    } else {
        r = raw_read(h, d, len);
        if (r == 0) { h->eof = true; return (h->chunked || h->remaining > 0) ? NSOCK_ERR_CLOSED : 0; }
        if (r < 0) return r;
    }
    if (h->chunked) h->chunk_left -= (uint32_t)r;
    else if (h->remaining > 0) h->remaining -= r;
    return r;
}

char *http_read_all(http_t *h, uint32_t max, uint32_t *out_len, int *err)
{
    uint32_t cap = h->pub.content_length > 0 && h->pub.content_length < max ? (uint32_t)h->pub.content_length + 1 : 8192, n = 0;
    char *buf = malloc(cap);
    if (!buf) { if (err) *err = NSOCK_ERR_NOMEM; return NULL; }
    for (;;) {
        if (n + 1 >= cap) {
            if (cap >= max) break;
            uint32_t nc = cap * 2 > max ? max : cap * 2;
            char *nb = realloc(buf, nc);
            if (!nb) { free(buf); if (err) *err = NSOCK_ERR_NOMEM; return NULL; }
            buf = nb; cap = nc;
        }
        int r = http_read(h, buf + n, cap - 1 - n);
        if (r == 0) break;
        if (r < 0) { free(buf); if (err) *err = r; return NULL; }
        n += (uint32_t)r;
    }
    buf[n] = 0;
    if (out_len) *out_len = n;
    return buf;
}

void http_abort(http_t *h)
{
    if (!h || !h->conn) return;
    if (h->tls) tls_abort(h->conn); else nsock_abort(h->conn);
}

void http_close(http_t *h)
{
    if (!h) return;
    conn_close(h);
    free(h->pub.set_cookie);
    free(h);
}
