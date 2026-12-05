/*
 * os.c — RetailOS 1.1.2 primitives. Addresses verified against this firmware:
 *   pthread_create   0x080226f8  attr {'PTHA',0,2(detached),0,stack,0,1,1(inherit),1,0}
 *   task delay (ms)  0x0842b1dc  (usleep 0x084063ae rounds to ms and tail-calls it)
 *   (firmware semaphores are NOT used: single-waiter only, see below)
 *   heap alloc/free  0x0842b440(size,2) / 0x0842d86c  (nothrow; NULL on failure)
 *   heap free/largest 0x08417824 / 0x0800cbb8
 *   free-running us  0x3c700484
 */
#include "nano_os.h"
#include <string.h>
#include <stdio.h>

#define FN(a) ((uintptr_t)((a) | 1u))
#define HWTIMER_US (*(volatile uint32_t *)0x3c700484u)

typedef int  (*pthread_create_t)(uint32_t *thread, void *attr, void *(*start)(void *), void *arg);
typedef void (*delay_t)(uint32_t ms, uint32_t zero);
typedef void *(*alloc_t)(uint32_t size, int type);
typedef void (*free_t)(void *p);
typedef uint32_t (*u32_void_t)(void);

/* ---- time ---------------------------------------------------------------- */

/* 64-bit extension of the 32-bit hardware microsecond counter. {last, high} is
   updated atomically with LDREXD/STREXD so any task may call this. */
static volatile uint64_t s_clock __attribute__((aligned(8)));

uint64_t nano_us64(void)
{
    uint32_t lo, hi, now, tmp, fail;
    do {
        __asm__ volatile("ldrexd %0, %1, [%2]" : "=&r"(lo), "=&r"(hi) : "r"(&s_clock) : "memory");
        now = HWTIMER_US;
        tmp = hi + (now < lo ? 1u : 0u);
        __asm__ volatile("strexd %0, %2, %3, [%1]"
                         : "=&r"(fail) : "r"(&s_clock), "r"(now), "r"(tmp) : "memory");
    } while (fail);
    return ((uint64_t)tmp << 32) | now;
}

uint32_t nano_ms(void) { return (uint32_t)(nano_us64() / 1000u); }

void nano_sleep_ms(uint32_t ms)
{
    if (ms == 0) ms = 1;
    ((delay_t)FN(0x0842b1dcu))(ms, 0);
}

void nano_yield(void) { nano_sleep_ms(1); }

int usleep(unsigned us) { nano_sleep_ms((us + 999u) / 1000u); return 0; }
unsigned sleep(unsigned s) { nano_sleep_ms(s * 1000u); return 0; }

/* ---- threads -------------------------------------------------------------- */

/* Explicit scheduling: attr+0x18 {policy, inherit, -, prio} is copied into the
   thread when inherit != 1; policy 2 accepts POSIX priority -62..63, and the
   kernel priority is 0x40 - that (kernel: lower number = more urgent; the UI
   task runs at 52). */
int nano_thread_create_prio(nano_thread_fn fn, void *arg, uint32_t stack_bytes, int kprio)
{
    uint32_t attr[16] = { 0x50544841u, 0, 2, 0, stack_bytes, 0, 2, 2, 1, (uint32_t)(0x40 - kprio) };
    uint32_t tid = 0;
    return ((pthread_create_t)FN(0x080226f8u))(&tid, attr, fn, arg);
}

int nano_task_priority(void) { return (int)(*(volatile uint32_t **)0x0890b950u)[0x24 / 4]; }

int nano_thread_create(nano_thread_fn fn, void *arg, uint32_t stack_bytes)
{
    uint32_t attr[16] = { 0x50544841u, 0, 2, 0, stack_bytes, 0, 1, 1, 1, 0 };
    uint32_t tid = 0;
    return ((pthread_create_t)FN(0x080226f8u))(&tid, attr, fn, arg);
}

/* ---- semaphores ----------------------------------------------------------- */
/* The firmware's semaphore (0x0842b194/1a0, 0x08427a60) is a benaphore over a
   single-waiter kernel event: post only signals when the count goes -1 -> 0, and
   a second concurrent waiter's event wait returns at once, so it spins forever
   (seen on device: count driven to -1.2e8, starving the OS). Ours is a plain
   atomic counter with an adaptive sleep: correct for any number of waiters,
   1 ms wake-up latency while busy, up to 8 ms when idle for a while. */

static void backoff(uint32_t *spins)
{
    uint32_t n = (*spins)++;
    /* quick wake-ups right after a wait starts, then back off to 20 ms so idle
       waiters (workers, player, prefetch) cost the UI task little */
    nano_sleep_ms(n < 20 ? 1u : n < 60 ? 2u : n < 160 ? 5u : 20u);
}

bool nano_sem_init(nano_sem_t *s) { s->count = 0; nano_dmb(); return true; }
void nano_sem_destroy(nano_sem_t *s) { (void)s; }
void nano_sem_post(nano_sem_t *s) { __atomic_add_fetch(&s->count, 1, __ATOMIC_SEQ_CST); }

bool nano_sem_trywait(nano_sem_t *s)
{
    for (;;) {
        int32_t c = s->count;
        if (c <= 0) return false;
        if (__atomic_compare_exchange_n(&s->count, &c, c - 1, false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            return true;
    }
}

void nano_sem_wait(nano_sem_t *s)
{
    uint32_t spins = 0;
    while (!nano_sem_trywait(s)) backoff(&spins);
}

bool nano_sem_timedwait(nano_sem_t *s, uint32_t ms)
{
    uint32_t start = nano_ms(), spins = 0;
    for (;;) {
        if (nano_sem_trywait(s)) return true;
        if (nano_ms() - start >= ms) return false;
        backoff(&spins);
    }
}

bool nano_mutex_init(nano_mutex_t *m)
{
    m->s.count = 1;
    nano_dmb();
    m->inited = 1;
    return true;
}
void nano_mutex_lock(nano_mutex_t *m)
{
    uint32_t spins = 0;
    while (!nano_sem_trywait(&m->s)) { nano_sleep_ms(1); if (++spins == 5000) nano_log("os: mutex %p held >5 s", (void *)m); }
}
void nano_mutex_unlock(nano_mutex_t *m) { nano_sem_post(&m->s); }
void nano_mutex_destroy(nano_mutex_t *m) { m->inited = 0; }

/* ---- heap ----------------------------------------------------------------- */

void *nano_os_alloc(uint32_t size) { return ((alloc_t)FN(0x0842b440u))(size, 2); }
void  nano_os_free(void *p) { if (p) ((free_t)FN(0x0842d86cu))(p); }
uint32_t nano_os_heap_free(void) { return ((u32_void_t)FN(0x08417824u))(); }
uint32_t nano_os_heap_largest(void) { return ((u32_void_t)FN(0x0800cbb8u))(); }

void nano_icache_invalidate(uint32_t addr, uint32_t size)
{
    register uint32_t r12 __asm__("r12") = 7;
    register uint32_t r0 __asm__("r0") = addr;
    register uint32_t r1 __asm__("r1") = size;
    __asm__ volatile("svc #70" : "+r"(r12), "+r"(r0), "+r"(r1) :: "memory");
}

/* ---- log ring ------------------------------------------------------------- */

static nano_log_ring_t *s_log;

void nano_log_attach(nano_log_ring_t *ring) { s_log = ring; }
nano_log_ring_t *nano_log_ring(void) { return s_log; }

void nano_log_write(const char *s, uint32_t n)
{
    nano_log_ring_t *r = s_log;
    if (!r) return;
    /* Reserve space atomically so concurrent writers never interleave bytes. */
    uint32_t pos = __atomic_fetch_add(&r->head, n, __ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < n; i++)
        r->buf[(pos + i) % r->size] = s[i];
}

void nano_vlog(const char *fmt, va_list ap)
{
    char line[256];
    uint32_t t = nano_ms();
    int n = snprintf(line, sizeof line, "%lu.%03lu ", (unsigned long)(t / 1000u),
                     (unsigned long)(t % 1000u));
    int m = vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    if (m < 0) m = 0;
    n += m;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    if (n == 0 || line[n - 1] != '\n') line[n++] = '\n';
    nano_log_write(line, (uint32_t)n);
}

void nano_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    nano_vlog(fmt, ap);
    va_end(ap);
}
