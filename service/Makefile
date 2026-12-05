# NanoNET service image: Bluetooth PAN (btstack) + TCP/IP (lwIP) + TLS (mbedTLS)
# + HTTP, as a relocatable NanoApps blob -> service/build/nanonet.hbapp
NAME := nanonet
KIND := service
OUT  := $(CURDIR)/build
NANONET := $(abspath $(CURDIR)/..)
include $(NANONET)/platform/mk/paths.mk
BTS  ?= $(TP)/btstack
LWIP ?= $(TP)/lwip
MBED ?= $(TP)/mbedtls

# btstack must carry patches/btstack-skip-hci-reset.patch (see README)
ifeq ($(shell grep -c NANO7_SKIP_HCI_RESET $(BTS)/src/hci.c 2>/dev/null),)
$(error btstack not found at $(BTS))
endif
ifeq ($(shell grep -c NANO7_SKIP_HCI_RESET $(BTS)/src/hci.c),0)
$(error btstack is not patched: cd $(BTS) && git apply $(NANONET)/patches/btstack-skip-hci-reset.patch)
endif

BTSTACK_SRCS := $(addprefix $(BTS)/src/, \
    btstack_memory.c btstack_ring_buffer.c btstack_linked_list.c btstack_memory_pool.c btstack_run_loop.c \
    btstack_run_loop_base.c btstack_util.c btstack_tlv.c hci.c hci_cmd.c hci_dump.c \
    hci_event.c l2cap.c l2cap_signaling.c btstack_crypto.c ad_parser.c \
    classic/sdp_util.c classic/sdp_client.c classic/sdp_server.c classic/bnep.c \
    classic/btstack_link_key_db_tlv.c classic/device_id_server.c)

LWIP_SRCS := $(addprefix $(LWIP)/src/core/, init.c def.c dns.c inet_chksum.c ip.c mem.c memp.c \
    netif.c pbuf.c stats.c sys.c tcp.c tcp_in.c tcp_out.c timeouts.c udp.c \
    ipv4/acd.c ipv4/autoip.c ipv4/dhcp.c ipv4/etharp.c ipv4/icmp.c ipv4/igmp.c \
    ipv4/ip4.c ipv4/ip4_addr.c ipv4/ip4_frag.c) \
    $(LWIP)/src/netif/ethernet.c

SRC  := $(CURDIR)/src
SRCS := $(wildcard $(SRC)/*.c) $(wildcard $(SRC)/bt/*.c) $(wildcard $(SRC)/net/*.c) \
        $(wildcard $(SRC)/tls/*.c) $(wildcard $(SRC)/http/*.c) \
        $(BTSTACK_SRCS) $(LWIP_SRCS) $(wildcard $(MBED)/library/*.c)
DEFS := -I$(NANONET)/include -DNANO7_SKIP_HCI_RESET -I$(SRC) -I$(SRC)/bt -I$(SRC)/net \
        -I$(BTS)/src -I$(BTS)/platform/embedded -I$(LWIP)/src/include \
        -I$(SRC)/tls -I$(SRC)/http -I$(MBED)/include '-DMBEDTLS_CONFIG_FILE="mbedtls_config_nano.h"' \
        -DNANO_MALLOC_POOL=262144u -DNANO_MALLOC_GROW=262144u \
        -Wno-unused-function -Wno-missing-field-initializers -Wno-implicit-fallthrough
include $(NANONET)/platform/mk/nano.mk
