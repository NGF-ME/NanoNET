/*
 * nano_os.h — thin OS layer over RetailOS 1.1.2 (iPod nano 7, 39A10023).
 *
 * Everything here calls fixed firmware addresses verified against a RAM dump of
 * this firmware (see docs/firmware-notes.md). Shared by the service and the
 * apps; every image links its own copy of os.c.
 */
#ifndef NANO_OS_H
#define NANO_OS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- time ---- */
uint64_t nano_us64(void);          /* monotonic microseconds since boot */
uint32_t nano_ms(void);            /* monotonic milliseconds (wraps after 49 days) */
void     nano_sleep_ms(uint32_t ms);   /* blocks the calling task; >= 1 ms */
void     nano_yield(void);

/* ---- threads ---- */
typedef void *(*nano_thread_fn)(void *arg);
/* Detached thread. Inherits the creating task's priority. Returns 0 on success. */
int nano_thread_create(nano_thread_fn fn, void *arg, uint32_t stack_bytes);
/* Same, at an explicit kernel priority (lower = more urgent; UI task = 52). */
int nano_thread_create_prio(nano_thread_fn fn, void *arg, uint32_t stack_bytes, int kprio);
int nano_task_priority(void);      /* kernel priority of the calling task */
#define NANO_PRIO_UI      52       /* the OS UI task (our app runs on it) */
#define NANO_PRIO_STREAM  53       /* BT/network loop, audio decode: below the UI */
#define NANO_PRIO_WORK    54       /* API requests (TLS, JSON), prefetch, misc */

/* ---- semaphores / mutexes: atomic counter + adaptive sleep (initial count 0) ---- */
typedef struct { volatile int32_t count; } nano_sem_t;
bool nano_sem_init(nano_sem_t *s);
void nano_sem_wait(nano_sem_t *s);
void nano_sem_post(nano_sem_t *s);
void nano_sem_destroy(nano_sem_t *s);
/* Returns true if the semaphore was taken. */
bool nano_sem_trywait(nano_sem_t *s);
bool nano_sem_timedwait(nano_sem_t *s, uint32_t ms);

typedef struct { nano_sem_t s; volatile int inited; } nano_mutex_t;
bool nano_mutex_init(nano_mutex_t *m);
void nano_mutex_lock(nano_mutex_t *m);
void nano_mutex_unlock(nano_mutex_t *m);
void nano_mutex_destroy(nano_mutex_t *m);

/* ---- atomics ---- */
static inline uint32_t nano_atomic_add(volatile uint32_t *p, uint32_t v)
{
    return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST);
}
static inline bool nano_atomic_cas(volatile uint32_t *p, uint32_t expect, uint32_t desired)
{
    return __atomic_compare_exchange_n(p, &expect, desired, false,
                                       __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
static inline void nano_dmb(void) { __asm__ volatile("dmb" ::: "memory"); }

/* ---- OS heap (shared with the OS; NULL on failure, never panics) ---- */
void    *nano_os_alloc(uint32_t size);
void     nano_os_free(void *p);
uint32_t nano_os_heap_free(void);
uint32_t nano_os_heap_largest(void);

/* ---- caches ---- */
void nano_icache_invalidate(uint32_t addr, uint32_t size);
/* svc #70 selector 7 cleans the D-cache range to RAM (and invalidates the
   I-cache); required before handing a buffer to an OS DMA path. */
static inline void nano_dcache_clean(uint32_t addr, uint32_t size) { nano_icache_invalidate(addr, size); }

/* ---- logging: a RAM ring shared by all images (BT PAN shows it; a host can read it over USB) ---- */
#define NANO_LOG_MAGIC 0x474f4c4eu      /* 'NLOG' */
#define NANO_LOG_SIZE  (64u * 1024u)
typedef struct {
    uint32_t magic;
    uint32_t size;          /* bytes in buf */
    volatile uint32_t head; /* total bytes ever written (mod 2^32) */
    uint32_t self;          /* address of this struct, for the host scanner */
    char buf[];             /* NANO_LOG_SIZE */
} nano_log_ring_t;
void nano_log_attach(nano_log_ring_t *ring);  /* share one ring across images */
nano_log_ring_t *nano_log_ring(void);
void nano_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void nano_vlog(const char *fmt, va_list ap);
void nano_log_write(const char *s, uint32_t n);

#ifdef __cplusplus
}
#endif
#endif
