#ifndef NANO_TLS_H
#define NANO_TLS_H
#include <stdint.h>
#include "nanonet.h"
typedef struct nn_tls tls_t;     /* public name: nn_tls_t */
void   tls_global_init(void);
tls_t *tls_connect(const char *host, uint16_t port, uint32_t timeout_ms, int *err);
int    tls_write(tls_t *t, const void *buf, uint32_t len);                     /* 0 or <0 */
int    tls_read(tls_t *t, void *buf, uint32_t len, uint32_t timeout_ms);       /* >0, 0 EOF, <0 */
void   tls_abort(tls_t *t);
void   tls_close(tls_t *t);
/* random bytes from the shared DRBG (thread-safe) */
void   tls_random(void *out, uint32_t len);
#endif
