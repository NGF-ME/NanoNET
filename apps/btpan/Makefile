# BT PAN — NanoNET's settings app (scan, pair, connect, status, log)
NAME := btpan
KIND := app
OUT  := $(CURDIR)/build
NANONET := $(abspath $(CURDIR)/../..)
SRCS := $(CURDIR)/btpan.c $(NANONET)/client/nanonet_client.c
DEFS := -I$(NANONET)/include -I$(NANONET)/client
include $(NANONET)/platform/mk/nano.mk
