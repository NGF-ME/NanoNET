/* nanonet_client.c — see nanonet_client.h. */
#include <string.h>
#include <stdlib.h>
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_reloc.h"
#include "hb_shared.h"
#include "nanonet_client.h"

static nanonet_api_t *probe(uint32_t addr, uint32_t nonce)
{
    if (addr < 0x08000000u || addr >= 0x0c000000u - sizeof(nanonet_api_t) || (addr & 3u))
        return NULL;
    nanonet_api_t *a = (nanonet_api_t *)(uintptr_t)addr;
    if (a->magic != NANONET_MAGIC || a->self != a || a->nonce != nonce)
        return NULL;
    /* RAM survives a reboot: a stale image still has a valid header. It is
       live only if its heartbeat is recent in THIS boot's clock. Allow a
       moment for the heartbeat thread to run after a wake from sleep. */
    for (int i = 0; i < 20; i++) {
        uint32_t now = nano_ms(), alive = a->alive_ms;
        if (alive <= now && now - alive < 1500) return a;
        if (alive > now + 50) return NULL;          /* from a previous boot */
        nano_sleep_ms(25);
    }
    return NULL;
}

static nanonet_api_t *find_running(void)
{
    char buf[48];
    uint32_t n = hb_fs_exists(NANONET_LOC_PATH) ? hb_fs_read(NANONET_LOC_PATH, buf, sizeof buf - 1) : 0;
    if (!n) return NULL;
    buf[n] = 0;
    char *end;
    uint32_t addr = (uint32_t)strtoul(buf, &end, 16);
    uint32_t nonce = (uint32_t)strtoul(end, NULL, 16);
    return probe(addr, nonce);
}

static bool compatible(const nanonet_api_t *a, const char **err)
{
    /* the table only grows: any service at least as new as this client works */
    if (a->version < NANONET_VERSION || a->size < sizeof(nanonet_api_t)) {
        if (err) *err = "NanoNET service is older than this app; update it and restart the iPod";
        return false;
    }
    return true;
}

nanonet_api_t *nanonet_find(void)
{
    nanonet_api_t *a = find_running();
    return a && compatible(a, NULL) ? a : NULL;
}

nanonet_api_t *nanonet_connect(const char **err)
{
    nanonet_api_t *a = find_running();
    if (a) return compatible(a, err) ? a : NULL;
    void *arena = NULL;
    uint32_t len = 0;
    void *entry = hb_reloc_load_file(NANONET_PATH, &arena, &len, NULL, NULL);
    if (!entry) {
        if (err) *err = len ? "NanoNET image invalid or out of memory" : "NanoNET missing: " NANONET_PATH;
        return NULL;
    }
    a = ((nanonet_entry_t)entry)(0, NULL);
    if (!a) { if (err) *err = "NanoNET init failed"; return NULL; }
    return compatible(a, err) ? a : NULL;
}

/* Called by the resident before it unloads or replaces this app image: hand
   every malloc pool (LVGL objects included) back to the OS. Idempotent. */
static int prepare_unload(void)
{
    nano_malloc_release_all();
    return 1;
}

void nanonet_app_heap_init(void)
{
    /* earlier nano7 builds kept the heap in the resident-freed aux block */
    void *old = HB_APP_AUX_BLOCK;
    if (old) { hb_os_free(old); HB_APP_AUX_BLOCK = NULL; }
    hb_shared->prepare_unload = prepare_unload;
}
