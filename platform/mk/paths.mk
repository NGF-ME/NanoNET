# paths.mk — where things are. Included by nano.mk and by project Makefiles
# that need the dependency paths before including nano.mk.
ifndef NANONET_ROOT
NANONET_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
PLATFORM     := $(NANONET_ROOT)/platform
# third-party sources: NanoNET/third_party (standalone checkout, see
# tools/fetch_deps.py) or ../third_party (inside a larger tree); override with TP=
TP ?= $(firstword $(wildcard $(NANONET_ROOT)/third_party/NanoApps) $(wildcard $(NANONET_ROOT)/../third_party/NanoApps))
TP := $(patsubst %/NanoApps,%,$(TP))
ifeq ($(TP),)
$(error third-party sources not found: run "python3 $(NANONET_ROOT)/tools/fetch_deps.py" or pass TP=/path/to/third_party)
endif
NANOAPPS ?= $(TP)/NanoApps
endif
