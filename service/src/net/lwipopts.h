/* lwipopts.h — lwIP for NanoNET: NO_SYS on the btstack net thread, heap from
   our TLSF malloc, sized for a few TLS streams over a ~1-2 Mbit/s BNEP link. */
#ifndef LWIPOPTS_H
#define LWIPOPTS_H

#define NO_SYS                      1
#define SYS_LIGHTWEIGHT_PROT        0
#define LWIP_NETCONN                0
#define LWIP_SOCKET                 0
#define LWIP_TIMERS                 1

#define MEM_LIBC_MALLOC             1
#define MEMP_MEM_MALLOC             1
#define MEM_ALIGNMENT               4
#define MEM_SIZE                    (64 * 1024)
#define PBUF_POOL_SIZE              24
#define PBUF_POOL_BUFSIZE           LWIP_MEM_ALIGN_SIZE(TCP_MSS + 40 + PBUF_LINK_ENCAPSULATION_HLEN + PBUF_LINK_HLEN)
#define MEMP_NUM_PBUF               32
#define MEMP_NUM_UDP_PCB            6
#define MEMP_NUM_TCP_PCB            8
#define MEMP_NUM_TCP_PCB_LISTEN     2
#define MEMP_NUM_TCP_SEG            48
#define MEMP_NUM_SYS_TIMEOUT        12

#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define LWIP_ICMP                   1
#define LWIP_RAW                    0
#define LWIP_UDP                    1
#define LWIP_TCP                    1
#define LWIP_DHCP                   1
#define LWIP_DHCP_DOES_ACD_CHECK    0
#define LWIP_DNS                    1
#define DNS_TABLE_SIZE              8
#define DNS_MAX_NAME_LENGTH         128
#define LWIP_DHCP_MAX_DNS_SERVERS   2
#define DNS_MAX_SERVERS             2
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_NETIF_HOSTNAME         1

#define TCP_MSS                     1460
#define TCP_WND                     (24 * TCP_MSS)
#define TCP_SND_BUF                 (8 * TCP_MSS)
#define TCP_SND_QUEUELEN            (4 * TCP_SND_BUF / TCP_MSS)
#define TCP_QUEUE_OOSEQ             1
#define TCP_OOSEQ_MAX_PBUFS         16
#define LWIP_TCP_KEEPALIVE          1
#define TCP_LISTEN_BACKLOG          0
#define LWIP_TCP_TIMESTAMPS         0

#define LWIP_STATS                  0
#define LWIP_PROVIDE_ERRNO          0
#define LWIP_ERRNO_STDINCLUDE       1
#define LWIP_CHECKSUM_ON_COPY       1
#define CHECKSUM_GEN_IP 1
#define CHECKSUM_GEN_UDP 1
#define CHECKSUM_GEN_TCP 1
#define CHECKSUM_CHECK_IP 1
#define CHECKSUM_CHECK_UDP 1
#define CHECKSUM_CHECK_TCP 1

#include <stdint.h>
uint32_t lwip_rand(void);
#define LWIP_RAND() lwip_rand()
#endif
