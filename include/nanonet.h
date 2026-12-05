/*
 * nanonet.h — public API of NanoNET, a Bluetooth PAN network service for the
 * iPod nano 7th generation (firmware 1.1.2) running NanoApps.
 *
 * NanoNET is a relocatable blob (/Library/NanoNet/nanonet.hbapp). The first
 * app that needs it loads it into an OS-heap block; it is never freed, so its
 * threads (Bluetooth, TCP/IP, request workers) keep running after that app
 * exits and every later app, or another resident service, shares the same
 * instance. A running instance publishes "<hex addr> <hex nonce>" in
 * /Data/NanoNet/service.loc; clients validate it with {magic, self, nonce} and
 * a recent heartbeat (see client/nanonet_client.c, which does all of this).
 *
 * Calling rules
 *   - Bluetooth control, status and the async request API (req_*) never block:
 *     call them from anywhere, including the LVGL UI task.
 *   - The stream API (sock_*, tls_*, http_*) blocks with timeouts. Call it only
 *     from your own worker threads, and only from code that stays loaded for
 *     as long as those threads run (a resident service). An app's code is
 *     unloaded when it exits, so apps should use req_* instead.
 *   - Memory returned by NanoNET (http_read_all) belongs to NanoNET's heap:
 *     release it with api->mem_free, never with your own free().
 *
 * Compatibility
 *   The table only grows: new entries are appended and `version` goes up.
 *   A client built against version N works with any service whose version is
 *   >= N (nanonet_connect checks this). Before calling an entry added after
 *   your build's version, check api->version.
 *   Versions 1-2 were an internal, monolithic predecessor; the public API
 *   starts at 3.
 */
#ifndef NANONET_H
#define NANONET_H

#include <stdint.h>
#include <stdbool.h>
#include "nano_os.h"

#define NANONET_MAGIC     0x54454e4eu   /* 'NNET' */
#define NANONET_VERSION   3u
#define NANONET_PATH      "/Library/NanoNet/nanonet.hbapp"
#define NANONET_LOC_PATH  "/Data/NanoNet/service.loc"
#define NANONET_DATA_DIR  "/Data/NanoNet"

/* ---- errors (negative return values / *err outputs) ---- */
#define NN_ERR_GENERIC   -1
#define NN_ERR_TIMEOUT   -2
#define NN_ERR_CLOSED    -3     /* peer closed (EOF) */
#define NN_ERR_RESET     -4     /* connection reset / protocol error */
#define NN_ERR_DNS       -5
#define NN_ERR_CONNECT   -6     /* TCP connect or TLS handshake failed */
#define NN_ERR_NOMEM     -7
#define NN_ERR_NONET     -8     /* no PAN link with an IP address */
#define NN_ERR_ABORTED   -9     /* *_abort(), req_free() or link loss */
#define NN_ERR_URL       -10    /* malformed URL / unsupported scheme */
#define NN_ERR_BUSY      -11    /* no free request slot */
#define NN_ERR_TOOBIG    -12    /* response larger than the requested maximum */

/* ---- Bluetooth / PAN ---- */
typedef enum {
    NN_BT_OFF = 0,        /* not claimed: the OS stack owns the controller        */
    NN_BT_STARTING,       /* controller being taken over / reset                 */
    NN_BT_READY,          /* idle, NanoNET owns the controller                   */
    NN_BT_INQUIRY,        /* scanning                                            */
    NN_BT_CONNECTING,     /* ACL / SDP / BNEP setup in progress                  */
    NN_BT_CONNECTED,      /* BNEP up, waiting for DHCP                           */
    NN_BT_ONLINE,         /* IP address acquired: the network is usable          */
    NN_BT_ERROR,
} nn_bt_state_t;

typedef struct {
    uint8_t  addr[6];      /* little-endian as btstack stores it; print reversed */
    uint32_t cod;          /* class of device */
    int8_t   rssi;
    uint8_t  paired;       /* has a stored link key */
    uint8_t  pan;          /* computer / phone / LAN access point by COD */
    char     name[64];
} nn_bt_device_t;

typedef struct {
    nn_bt_state_t state;
    uint8_t  local_addr[6];
    uint8_t  peer_addr[6];
    char     peer_name[64];
    uint32_t ip, netmask, gw, dns;   /* network byte order, 0 when unknown */
    uint32_t rx_bytes, tx_bytes;     /* HCI traffic since the takeover */
    int32_t  last_error;
    char     message[96];            /* human-readable status line (English) */
    uint32_t pin_request;            /* nonzero while an SSP confirmation is shown */
    uint32_t pin_value;              /* numeric comparison value */
    uint32_t link_gen;               /* +1 every time the link goes ONLINE or drops */
} nn_bt_status_t;

/* ---- stream API handles (opaque) ---- */
typedef struct nn_sock nn_sock_t;
typedef struct nn_tls  nn_tls_t;

typedef struct {
    uint32_t timeout_ms;        /* connect / per-read timeout; 0 = 15000 */
    uint32_t _reserved0;
    uint64_t range_start;       /* sends "Range: bytes=N-" when nonzero */
    bool     no_redirect;       /* do not follow 3xx (GET/HEAD, and POST on 303) */
    uint8_t  _reserved1[3];
    uint32_t max_body;          /* req_http only: response cap, 0 = 256 KiB */
    uint32_t _reserved[4];      /* zero; room for later fields */
} nn_http_opts_t;

/* An open HTTP response. Read the public fields; the struct continues with
   private state, so never allocate, copy or embed it. */
typedef struct nn_http {
    int      status;            /* HTTP status code of the final response */
    int      _pad;
    int64_t  content_length;    /* -1 if unknown (body length, after Range) */
    int64_t  total_length;      /* from Content-Range, else content_length */
    char     content_type[64];
    char    *set_cookie;        /* all Set-Cookie values joined by '\n', or NULL */
    char     location[512];     /* Location header of the last response */
} nn_http_t;

/* ---- async requests ---- */
typedef enum { NN_REQ_FREE = 0, NN_REQ_PENDING, NN_REQ_DONE, NN_REQ_FAILED } nn_req_state_t;

typedef struct nanonet_api {
    uint32_t magic;
    uint32_t version;
    struct nanonet_api *self;
    uint32_t nonce;
    volatile uint32_t alive_ms;       /* heartbeat: nano_ms() every 100 ms */
    uint32_t size;                    /* sizeof(nanonet_api_t) in the service */
    nano_log_ring_t *log;             /* shared log ring: nano_log_attach(api->log) */

    /* ---- service ---- */
    void     (*heap_stats)(uint32_t *svc_used, uint32_t *svc_peak, uint32_t *os_free, uint32_t *os_largest);
    /* The OS file API is not reentrant. Resident code that touches files from
       its own threads should hold this mutex around each call, as NanoNET does. */
    nano_mutex_t *(*fs_lock)(void);

    /* ---- Bluetooth / PAN control (non-blocking) ---- */
    int      (*bt_start)(void);                       /* claim the controller from the OS stack */
    void     (*bt_stop)(void);                        /* release it (toggle BT in Settings after) */
    void     (*bt_get_status)(nn_bt_status_t *out);
    int      (*bt_scan)(uint32_t seconds);            /* inquiry; results in bt_get_devices */
    int      (*bt_get_devices)(nn_bt_device_t *out, int max);
    int      (*bt_connect)(const uint8_t addr[6]);    /* pair if needed, PAN, DHCP */
    void     (*bt_disconnect)(void);
    int      (*bt_forget)(const uint8_t addr[6]);     /* drop the stored link key */
    void     (*bt_confirm_pin)(bool accept);          /* reserved: SSP is auto-accepted */
    int      (*bt_auto_connect)(void);                /* start + reconnect to the last peer */

    /* ---- async HTTP(S) requests (non-blocking; for apps) ----
       req_http returns an id (>0) or NN_ERR_*. The body (NUL-terminated) is
       owned by NanoNET until req_free; req_free on a pending request cancels
       it. Results nobody frees are dropped after 2 minutes. */
    int      (*req_http)(const char *method, const char *url, const char *headers,
                         const void *body, uint32_t body_len, const nn_http_opts_t *opts);
    /* *http_status: the status code when DONE, an NN_ERR_* when FAILED */
    nn_req_state_t (*req_poll)(int id, const char **body, uint32_t *len, int *http_status);
    void     (*req_free)(int id);

    /* ---- stream API (blocking; resident worker threads only) ---- */
    bool     (*net_online)(void);
    int      (*net_resolve)(const char *host, uint32_t *ip, uint32_t timeout_ms);
    nn_sock_t *(*sock_connect)(const char *host, uint16_t port, uint32_t timeout_ms, int *err);
    int      (*sock_send)(nn_sock_t *s, const void *buf, uint32_t len, uint32_t timeout_ms); /* 0 or <0 */
    int      (*sock_recv)(nn_sock_t *s, void *buf, uint32_t len, uint32_t timeout_ms);       /* >0 or <0 */
    uint32_t (*sock_available)(nn_sock_t *s);
    void     (*sock_abort)(nn_sock_t *s);             /* wakes waiters with NN_ERR_ABORTED; any thread */
    void     (*sock_close)(nn_sock_t *s);

    /* TLS 1.2 client (SNI, session resumption). Certificates are NOT
       verified (no CA store on the device): the channel is encrypted but not
       authenticated. */
    nn_tls_t *(*tls_connect)(const char *host, uint16_t port, uint32_t timeout_ms, int *err);
    int      (*tls_write)(nn_tls_t *t, const void *buf, uint32_t len);                   /* 0 or <0 */
    int      (*tls_read)(nn_tls_t *t, void *buf, uint32_t len, uint32_t timeout_ms);     /* >0, 0 EOF, <0 */
    void     (*tls_abort)(nn_tls_t *t);
    void     (*tls_close)(nn_tls_t *t);

    /* HTTP/1.1 over sock or TLS: chunked bodies, redirects, Range. */
    nn_http_t *(*http_open)(const char *method, const char *url, const char *headers,
                            const void *body, uint32_t body_len, const nn_http_opts_t *opts, int *err);
    int      (*http_read)(nn_http_t *h, void *buf, uint32_t len);   /* >0, 0 at end, <0 */
    char    *(*http_read_all)(nn_http_t *h, uint32_t max, uint32_t *out_len, int *err); /* mem_free it */
    void     (*http_abort)(nn_http_t *h);                           /* any thread */
    void     (*http_close)(nn_http_t *h);

    void     (*mem_free)(void *p);                    /* for memory NanoNET handed out */
    void     (*random)(void *out, uint32_t len);      /* CTR-DRBG bytes */
    const char *(*strerror)(int err);                 /* NN_ERR_* -> text */
} nanonet_api_t;

/* Blob entry: op 0 = init (idempotent), returns the API. */
typedef nanonet_api_t *(*nanonet_entry_t)(int op, void *arg);

#endif
