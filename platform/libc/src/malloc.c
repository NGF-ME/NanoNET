/* nano7 mini libc — malloc over TLSF pools carved from the OS heap.
 *
 * The first pool is NANO_MALLOC_POOL bytes (set per image); when it runs out a
 * new pool is added (at least NANO_MALLOC_GROW bytes). All pools are recorded
 * so the image can return them with nano_malloc_release_all() on unload. */
#include <stdlib.h>
#include <string.h>
#include "nano_os.h"
#include "tlsf.h"

#ifndef NANO_MALLOC_POOL
#define NANO_MALLOC_POOL (1024u * 1024u)
#endif
#ifndef NANO_MALLOC_GROW
#define NANO_MALLOC_GROW (512u * 1024u)
#endif
#define MAX_POOLS 16
/* Leave this much OS heap untouched when growing: the OS panics on its own
   allocation failures, so never squeeze it dry. */
#ifndef NANO_MALLOC_OS_RESERVE
#define NANO_MALLOC_OS_RESERVE (1536u * 1024u)
#endif
#define OS_RESERVE NANO_MALLOC_OS_RESERVE

static tlsf_t s_tlsf;
static void *s_pools[MAX_POOLS];
static uint32_t s_pool_bytes[MAX_POOLS];
static int s_npools;
static nano_mutex_t s_lock;
static volatile uint32_t s_lock_state;   /* 0 none, 1 initialising, 2 ready */
static uint32_t s_used, s_peak;

static void lock_init_once(void)
{
    if (s_lock_state == 2) return;
    if (nano_atomic_cas(&s_lock_state, 0, 1)) {
        nano_mutex_init(&s_lock);
        nano_dmb();
        s_lock_state = 2;
    } else {
        while (s_lock_state != 2) nano_sleep_ms(1);
    }
}

static int s_fixed;   /* 1: a caller-owned pool, never grow or free */

/* Use one caller-owned block as the whole heap (apps: the resident-freed
   aux block). Must be called before the first malloc. */
int nano_malloc_init_pool(void *mem, unsigned long bytes)
{
    lock_init_once();
    s_tlsf = tlsf_create_with_pool(mem, bytes);
    s_fixed = 1;
    s_npools = 0;
    s_used = s_peak = 0;
    return s_tlsf != NULL;
}

static int add_pool(uint32_t bytes)
{
    if (s_fixed || s_npools >= MAX_POOLS) return 0;
    /* the block itself must fit (with slack), and the OS must keep OS_RESERVE free overall */
    if (s_npools > 0) {
        uint32_t largest = nano_os_heap_largest(), avail = nano_os_heap_free();
        if (largest < bytes + 64u * 1024u || avail < bytes + OS_RESERVE) return 0;
    }
    void *mem = nano_os_alloc(bytes);
    if (!mem) return 0;
    if (!s_tlsf) {
        s_tlsf = tlsf_create_with_pool(mem, bytes);
        if (!s_tlsf) { nano_os_free(mem); return 0; }
    } else if (!tlsf_add_pool(s_tlsf, mem, bytes)) {
        nano_os_free(mem);
        return 0;
    }
    s_pool_bytes[s_npools] = bytes;
    s_pools[s_npools++] = mem;
    return 1;
}

static void *alloc_locked(size_t n)
{
    void *p = s_tlsf ? tlsf_malloc(s_tlsf, n) : NULL;
    if (!p) {
        uint32_t grow = (uint32_t)n + 4096u;
        if (!s_tlsf && grow < NANO_MALLOC_POOL) grow = NANO_MALLOC_POOL;
        else if (grow < NANO_MALLOC_GROW) grow = NANO_MALLOC_GROW;
        if (add_pool(grow)) p = tlsf_malloc(s_tlsf, n);
        else if (s_tlsf && grow > (uint32_t)n + 4096u && add_pool(((uint32_t)n + 4096u + 0xffffu) & ~0xffffu))
            p = tlsf_malloc(s_tlsf, n);     /* a smaller pool may still fit */
    }
    if (p) {
        s_used += (uint32_t)tlsf_block_size(p);
        if (s_used > s_peak) s_peak = s_used;
    }
    return p;
}

void *malloc(size_t n)
{
    if (n == 0) n = 1;
    lock_init_once();
    nano_mutex_lock(&s_lock);
    void *p = alloc_locked(n);
    nano_mutex_unlock(&s_lock);
    if (!p) nano_log("malloc(%u) failed, used=%lu", (unsigned)n, (unsigned long)s_used);
    return p;
}

void free(void *p)
{
    if (!p) return;
    lock_init_once();
    nano_mutex_lock(&s_lock);
    s_used -= (uint32_t)tlsf_block_size(p);
    tlsf_free(s_tlsf, p);
    nano_mutex_unlock(&s_lock);
}

void *calloc(size_t n, size_t sz)
{
    size_t total = n * sz;
    if (sz && total / sz != n) return NULL;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    if (n == 0) { free(p); return NULL; }
    lock_init_once();
    nano_mutex_lock(&s_lock);
    size_t old = tlsf_block_size(p);
    void *q = tlsf_realloc(s_tlsf, p, n);
    if (q) {
        s_used += (uint32_t)tlsf_block_size(q);
        s_used -= (uint32_t)old;
        if (s_used > s_peak) s_peak = s_used;
    }
    nano_mutex_unlock(&s_lock);
    if (!q) {   /* pool full: allocate (possibly in a new pool) and copy */
        q = malloc(n);
        if (!q) return NULL;
        memcpy(q, p, old < n ? old : n);
        free(p);
    }
    return q;
}

void nano_malloc_stats(unsigned long *used, unsigned long *peak, int *pools)
{
    if (used) *used = s_used;
    if (peak) *peak = s_peak;
    if (pools) *pools = s_npools;
}

static void count_used(void *ptr, size_t size, int used, void *user)
{
    (void)ptr; (void)size;
    if (used) ++*(int *)user;
}

/* Give the pools that hold no allocation back to the OS (not the first one,
   which holds the allocator itself); returns the bytes given back. For an
   app that needs a lot of memory for a while and then leaves the OS room. */
unsigned long nano_malloc_trim(void)
{
    unsigned long freed = 0;
    if (s_lock_state != 2 || s_fixed) return 0;
    nano_mutex_lock(&s_lock);
    for (int i = s_npools - 1; i >= 1; i--) {
        int used = 0;
        tlsf_walk_pool(s_pools[i], count_used, &used);
        if (used) continue;
        tlsf_remove_pool(s_tlsf, s_pools[i]);
        nano_os_free(s_pools[i]);
        freed += s_pool_bytes[i];
        for (int k = i; k < s_npools - 1; k++) {
            s_pools[k] = s_pools[k + 1];
            s_pool_bytes[k] = s_pool_bytes[k + 1];
        }
        s_npools--;
    }
    nano_mutex_unlock(&s_lock);
    return freed;
}

/* Return every pool to the OS. Only valid when nothing allocated is in use. */
void nano_malloc_release_all(void)
{
    for (int i = 0; i < s_npools; i++) nano_os_free(s_pools[i]);
    s_npools = 0;
    s_tlsf = NULL;
    s_used = s_peak = 0;
}
