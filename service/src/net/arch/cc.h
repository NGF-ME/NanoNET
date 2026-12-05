#ifndef LWIP_ARCH_CC_H
#define LWIP_ARCH_CC_H
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "nano_os.h"
#define LWIP_NO_UNISTD_H 1
#define LWIP_TIMEVAL_PRIVATE 0
#define BYTE_ORDER LITTLE_ENDIAN
#define LWIP_PLATFORM_DIAG(x) do { nano_log x; } while (0)
#define LWIP_PLATFORM_ASSERT(x) do { nano_log("lwip assert: %s (%s:%d)", x, __FILE__, __LINE__); } while (0)
#define LWIP_RAND() lwip_rand()
#endif
