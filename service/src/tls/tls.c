/* tls.c — mbedTLS 3.6 client over nsock. One shared config + DRBG. */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "mbedtls/ssl.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "nano_os.h"
#include "nsock.h"
#include "tls.h"

struct nn_tls {
    mbedtls_ssl_context ssl;
    nsock_t *sock;
    uint32_t timeout;
};

static mbedtls_ssl_config s_conf;
static mbedtls_entropy_context s_entropy;
static mbedtls_ctr_drbg_context s_drbg;
static nano_mutex_t s_rng_lock;
static volatile uint32_t s_inited;

/* TLS session cache: a resumed handshake (session ticket / id) skips the
   ECDHE + RSA math of a full one, which costs ~0.6 s of CPU when the system
   is idle and several seconds while audio decodes, starving every other
   thread at its priority meanwhile. One entry per host. */
#define SESS_N 4
typedef struct { char host[64]; mbedtls_ssl_session s; bool valid; uint32_t used_ms; } sess_t;
static sess_t s_sess[SESS_N];
static nano_mutex_t s_sess_lock;

static bool sess_offer(mbedtls_ssl_context *ssl, const char *host)
{
    bool offered = false;
    nano_mutex_lock(&s_sess_lock);
    for (int i = 0; i < SESS_N; i++) {
        if (!s_sess[i].valid || strcmp(s_sess[i].host, host)) continue;
        offered = mbedtls_ssl_set_session(ssl, &s_sess[i].s) == 0;
        s_sess[i].used_ms = nano_ms();
        break;
    }
    nano_mutex_unlock(&s_sess_lock);
    return offered;
}

static void sess_store(mbedtls_ssl_context *ssl, const char *host)
{
    nano_mutex_lock(&s_sess_lock);
    int slot = -1;
    for (int i = 0; i < SESS_N && slot < 0; i++) if (s_sess[i].valid && !strcmp(s_sess[i].host, host)) slot = i;
    for (int i = 0; i < SESS_N && slot < 0; i++) if (!s_sess[i].valid) slot = i;
    if (slot < 0) {          /* least recently used */
        slot = 0;
        for (int i = 1; i < SESS_N; i++) if (s_sess[i].used_ms < s_sess[slot].used_ms) slot = i;
    }
    sess_t *e = &s_sess[slot];
    if (e->valid) mbedtls_ssl_session_free(&e->s);
    mbedtls_ssl_session_init(&e->s);
    e->valid = mbedtls_ssl_get_session(ssl, &e->s) == 0;
    if (!e->valid) mbedtls_ssl_session_free(&e->s);
    strlcpy(e->host, host, sizeof e->host);
    e->used_ms = nano_ms();
    nano_mutex_unlock(&s_sess_lock);
}

static void sess_forget(const char *host)
{
    nano_mutex_lock(&s_sess_lock);
    for (int i = 0; i < SESS_N; i++)
        if (s_sess[i].valid && !strcmp(s_sess[i].host, host)) { mbedtls_ssl_session_free(&s_sess[i].s); s_sess[i].valid = false; }
    nano_mutex_unlock(&s_sess_lock);
}

void mbedtls_nano_setbuf(void *f, char *b) { (void)f; (void)b; }

/* Timer-jitter entropy: the free-running µs counter sampled around sleeps
   and memory traffic. Weak, but this is a music player, not a bank. */
int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen)
{
    (void)data;
    uint32_t acc = 0x9e3779b9u;
    for (size_t i = 0; i < len; i++) {
        for (int k = 0; k < 8; k++) {
            uint64_t t = nano_us64();
            acc = (acc ^ (uint32_t)t) * 0x01000193u;
            acc ^= acc >> 13;
            volatile uint32_t spin = (uint32_t)t & 31u;
            while (spin--) {}
        }
        out[i] = (uint8_t)(acc ^ (acc >> 8) ^ (acc >> 16));
    }
    *olen = len;
    return 0;
}

static int rng(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    nano_mutex_lock(&s_rng_lock);
    int r = mbedtls_ctr_drbg_random(&s_drbg, out, len);
    nano_mutex_unlock(&s_rng_lock);
    return r;
}

void tls_random(void *out, uint32_t len) { tls_global_init(); rng(NULL, out, len); }

static void dbg(void *ctx, int level, const char *file, int line, const char *msg)
{
    (void)ctx; (void)file; (void)line;
    if (level <= 1) nano_log("tls: %s", msg);
}

void tls_global_init(void)
{
    if (!nano_atomic_cas(&s_inited, 0, 1)) { while (s_inited != 2) nano_sleep_ms(1); return; }
    nano_mutex_init(&s_rng_lock);
    nano_mutex_init(&s_sess_lock);
    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);
    static const char pers[] = "nano7-nanonet";
    int r = mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy, (const uint8_t *)pers, sizeof pers);
    if (r) nano_log("tls: drbg seed failed -0x%04x", -r);
    mbedtls_ssl_config_init(&s_conf);
    mbedtls_ssl_config_defaults(&s_conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    /* No CA bundle yet: encrypt, but do not authenticate the server. */
    mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&s_conf, rng, NULL);
    mbedtls_ssl_conf_dbg(&s_conf, dbg, NULL);
    nano_dmb();
    s_inited = 2;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    tls_t *t = ctx;
    int r = nsock_send(t->sock, buf, (uint32_t)len, t->timeout);
    if (r == NSOCK_ERR_TIMEOUT) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (r < 0) return (-0x004E);
    return (int)len;
}

static int bio_recv_timeout(void *ctx, unsigned char *buf, size_t len, uint32_t timeout)
{
    tls_t *t = ctx;
    int r = nsock_recv(t->sock, buf, (uint32_t)len, timeout ? timeout : t->timeout);
    if (r == NSOCK_ERR_TIMEOUT) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (r == NSOCK_ERR_CLOSED) return 0;
    if (r < 0) return (-0x004C);
    return r;
}

tls_t *tls_connect(const char *host, uint16_t port, uint32_t timeout_ms, int *err)
{
    tls_global_init();
    int e = 0;
    nsock_t *s = nsock_connect(host, port, timeout_ms, &e);
    if (!s) { if (err) *err = e; return NULL; }
    tls_t *t = calloc(1, sizeof *t);
    if (!t) { nsock_close(s); if (err) *err = NSOCK_ERR_NOMEM; return NULL; }
    t->sock = s;
    t->timeout = timeout_ms;
    mbedtls_ssl_init(&t->ssl);
    int r = mbedtls_ssl_setup(&t->ssl, &s_conf);
    if (!r) r = mbedtls_ssl_set_hostname(&t->ssl, host);
    if (!r) {
        mbedtls_ssl_set_bio(&t->ssl, t, bio_send, NULL, bio_recv_timeout);
        bool offered = sess_offer(&t->ssl, host);
        uint32_t t0 = nano_ms();
        while ((r = mbedtls_ssl_handshake(&t->ssl)) == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {}
        if (!r) {
            nano_log("tls: %s:%u %s %s in %lu ms%s", host, port, mbedtls_ssl_get_version(&t->ssl),
                     mbedtls_ssl_get_ciphersuite(&t->ssl), (unsigned long)(nano_ms() - t0),
                     offered ? " (session offered)" : "");
            sess_store(&t->ssl, host);
        } else if (offered) sess_forget(host);
    }
    if (r) {
        char msg[96];
        mbedtls_strerror(r, msg, sizeof msg);
        nano_log("tls: handshake with %s failed: -0x%04x %s", host, -r, msg);
        tls_close(t);
        if (err) *err = NSOCK_ERR_CONNECT;
        return NULL;
    }
    return t;
}

int tls_write(tls_t *t, const void *buf, uint32_t len)
{
    const uint8_t *p = buf;
    while (len) {
        int r = mbedtls_ssl_write(&t->ssl, p, len);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r < 0) return r == MBEDTLS_ERR_SSL_TIMEOUT ? NSOCK_ERR_TIMEOUT : NSOCK_ERR_RESET;
        p += r; len -= (uint32_t)r;
    }
    return 0;
}

int tls_read(tls_t *t, void *buf, uint32_t len, uint32_t timeout_ms)
{
    t->timeout = timeout_ms;
    for (;;) {
        int r = mbedtls_ssl_read(&t->ssl, buf, len);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == 0) return 0;
        if (r == MBEDTLS_ERR_SSL_TIMEOUT) return NSOCK_ERR_TIMEOUT;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
        if (r < 0) return NSOCK_ERR_RESET;
        return r;
    }
}

void tls_abort(tls_t *t) { if (t) nsock_abort(t->sock); }

void tls_close(tls_t *t)
{
    if (!t) return;
    mbedtls_ssl_close_notify(&t->ssl);
    mbedtls_ssl_free(&t->ssl);
    nsock_close(t->sock);
    free(t);
}
