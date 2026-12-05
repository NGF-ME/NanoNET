#ifndef HCI_NANO_H
#define HCI_NANO_H
#include <stdbool.h>
#include <stdint.h>
#include "hci_transport.h"
bool hci_nano_os_bt_on(void);
int  hci_nano_attach(void);   /* passthrough hooks: watch OS traffic */
int  hci_nano_claim(void);
void hci_nano_release(void);
void hci_nano_counters(uint32_t *rx, uint32_t *tx);
const hci_transport_t *hci_transport_nano_instance(void);
#endif
