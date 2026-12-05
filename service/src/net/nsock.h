/*
 * nsock.h — blocking TCP sockets for service worker threads.
 *
 * lwIP runs NO_SYS on the net thread; these calls never touch lwIP directly.
 * Each socket carries an RX ring (filled by the net thread, window opened only
 * as the reader consumes) and a TX ring (drained into tcp_write by the net
 * thread). Timeouts are in milliseconds; 0 = do not wait.
 */
#ifndef NSOCK_H
#define NSOCK_H
#include <stdint.h>
#include <stdbool.h>

#include "nanonet.h"

typedef struct nn_sock nsock_t;     /* public name: nn_sock_t */

#define NSOCK_ERR_TIMEOUT   NN_ERR_TIMEOUT
#define NSOCK_ERR_CLOSED    NN_ERR_CLOSED     /* peer closed (EOF) */
#define NSOCK_ERR_RESET     NN_ERR_RESET
#define NSOCK_ERR_DNS       NN_ERR_DNS
#define NSOCK_ERR_CONNECT   NN_ERR_CONNECT
#define NSOCK_ERR_NOMEM     NN_ERR_NOMEM
#define NSOCK_ERR_NONET     NN_ERR_NONET
#define NSOCK_ERR_ABORTED   NN_ERR_ABORTED     /* nsock_abort() / network down */

void     nsock_init(void);                   /* net thread, once */
bool     nsock_net_ready(void);
int      nsock_resolve(const char *host, uint32_t *ip, uint32_t timeout_ms);
nsock_t *nsock_connect(const char *host, uint16_t port, uint32_t timeout_ms, int *err);
int      nsock_send(nsock_t *s, const void *buf, uint32_t len, uint32_t timeout_ms);  /* all or error */
int      nsock_recv(nsock_t *s, void *buf, uint32_t len, uint32_t timeout_ms);        /* >0, or error */
uint32_t nsock_available(nsock_t *s);
void     nsock_abort(nsock_t *s);            /* wake any waiter with ABORTED (any thread) */
void     nsock_close(nsock_t *s);
const char *nsock_strerror(int err);
#endif
