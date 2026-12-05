/*
 * http.h — minimal HTTP/1.1 client (http + https), for worker threads.
 *
 *   http_t *h = http_open("POST", url, extra_headers, body, body_len, &opts);
 *   status = h->status; headers in h->set_cookie etc.
 *   http_read(h, buf, n)  -> >0 bytes of decoded body (chunked handled), 0 at end, <0 error
 *   http_close(h)
 *
 * Redirects (301/302/303/307/308) are followed for GET (and POST->GET on 303).
 */
#ifndef NANO_HTTP_H
#define NANO_HTTP_H
#include <stdint.h>
#include <stdbool.h>

#include "nanonet.h"

typedef nn_http_opts_t http_opts_t;

/* nn_http_t (public fields) first, so an http_t* is an nn_http_t*. */
typedef struct http {
    nn_http_t pub;
    void    *conn;              /* nsock_t* or tls_t* */
    bool     tls;
    bool     chunked;
    bool     eof;
    int64_t  remaining;         /* content-length mode */
    uint32_t chunk_left;
    uint8_t  buf[2048];
    uint32_t buf_pos, buf_len;
    uint32_t timeout;
    volatile int *cancel;       /* nonzero -> reads give up within ~250 ms */
} http_t;

http_t *http_open(const char *method, const char *url, const char *headers,
                  const void *body, uint32_t body_len, const http_opts_t *opts, int *err);
/* Same, but *cancel becoming nonzero ends any wait for data within ~250 ms
   (connect and DNS still run to their timeout). */
http_t *http_open_cancellable(const char *method, const char *url, const char *headers,
                              const void *body, uint32_t body_len, const http_opts_t *opts,
                              volatile int *cancel, int *err);
int     http_read(http_t *h, void *buf, uint32_t len);
/* Read the whole body (up to max bytes) into a malloc'd NUL-terminated buffer. */
char   *http_read_all(http_t *h, uint32_t max, uint32_t *out_len, int *err);
void    http_abort(http_t *h);
void    http_close(http_t *h);
#endif
