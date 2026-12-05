# NanoNET — `make` builds everything, `make dist` stages packages/.
# Third-party sources: ./third_party (python3 tools/fetch_deps.py) or ../third_party.
PYTHON ?= $(firstword $(wildcard $(CURDIR)/third_party/NanoApps/.venv/bin/python $(CURDIR)/../third_party/NanoApps/.venv/bin/python) python3)

.PHONY: all service apps dist clean
all: service apps

service:
	$(MAKE) -C service

apps:
	$(MAKE) -C apps/btpan
	$(MAKE) -C examples/netdemo

dist: all
	$(PYTHON) tools/dist.py

clean:
	$(MAKE) -C service clean
	$(MAKE) -C apps/btpan clean
	$(MAKE) -C examples/netdemo clean
	rm -rf build
