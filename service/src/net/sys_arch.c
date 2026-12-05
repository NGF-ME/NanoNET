#include "lwip/opt.h"
#include "lwip/sys.h"
#include "nano_os.h"
#include <stdlib.h>
u32_t sys_now(void) { return nano_ms(); }
uint32_t lwip_rand(void)
{
    static uint32_t x;
    if (!x) x = (uint32_t)nano_us64() | 1u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return x ^ (uint32_t)nano_us64();
}
