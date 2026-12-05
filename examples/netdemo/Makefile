# Net Demo — minimal NanoNET client (async HTTP requests)
NAME := netdemo
KIND := app
OUT  := $(CURDIR)/build
NANONET := $(abspath $(CURDIR)/../..)
SRCS := $(CURDIR)/netdemo.c $(NANONET)/client/nanonet_client.c
DEFS := -I$(NANONET)/include -I$(NANONET)/client
include $(NANONET)/platform/mk/nano.mk
