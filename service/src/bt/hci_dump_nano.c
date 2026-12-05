/* hci_dump_nano.c — btstack log/packet dump into the NanoNET log ring. */
#include <stdio.h>
#include "btstack_config.h"
#include "hci_dump.h"
#include "hci.h"
#include "nano_os.h"

static volatile int s_packets = 1;   /* log HCI commands/events (not ACL) */
void hci_dump_nano_packets(int on) { s_packets = on; }

static void d_reset(void) {}

static void d_packet(uint8_t type, uint8_t in, uint8_t *p, uint16_t len)
{
    if (!s_packets || type == HCI_ACL_DATA_PACKET || type == HCI_SCO_DATA_PACKET) return;
    /* Number Of Completed Packets arrives for every ACL packet sent: skip it */
    if (type == HCI_EVENT_PACKET && len && p[0] == 0x13) return;
    char hex[3 * 24 + 4];
    int n = 0, max = len < 24 ? len : 24;
    for (int i = 0; i < max; i++) n += snprintf(hex + n, sizeof hex - (size_t)n, "%02x ", p[i]);
    if (len > max) snprintf(hex + n, sizeof hex - (size_t)n, "..");
    nano_log("%s %s %s", in ? "<" : ">", type == HCI_EVENT_PACKET ? "EVT" : "CMD", hex);
}

static void d_message(int level, const char *fmt, va_list ap)
{
    (void)level;
    nano_vlog(fmt, ap);
}

static const hci_dump_t s_dump = { d_reset, d_packet, d_message };
const hci_dump_t *hci_dump_nano_instance(void) { return &s_dump; }
