# casambi-controller — thin wrapper over PlatformIO.
#
# The targets exist so the safe form of each command is the short one. There is no `monitor`
# target shelling out to `pio device monitor`: it needs a TTY on stdin and leaves an orphan
# holding the port when it does not have one (platformio-core#5113). `make log` runs
# tools/serial_log.py instead, which always exits.

.DEFAULT_GOAL := help
SHELL := /bin/bash

PORT ?=                                   # override: make upload PORT=/dev/ttyUSB1
SECONDS ?= 8
PORTS := $(wildcard /dev/ttyUSB* /dev/ttyACM* /dev/cu.usbserial* /dev/cu.wchusbserial* /dev/cu.SLAB_USBtoUART*)
# Resolved here because esptool 5 opens an upload_port glob literally instead of expanding it.
UPLOAD_PORT := $(or $(PORT),$(firstword $(PORTS)))
PIOFLAGS := $(if $(UPLOAD_PORT),--upload-port $(UPLOAD_PORT),)

.PHONY: help build test upload ota run log ports compiledb clean check stamp

help:  ## Show this help
	@echo "casambi-controller — make targets"
	@echo
	@# Greedy .* is deliberate: BSD sed has no non-greedy operator, and '## ' occurs once.
	@grep -E '^[a-z-]+:.*## ' $(MAKEFILE_LIST) \
		| sed -E 's/^([a-z-]+):.*## /  \1\t/' \
		| expand -t 14
	@echo
	@echo "Variables:  PORT=/dev/ttyUSBn   SECONDS=<n>   RESET=1   OTA_HOST=<host>"

# The build stamp is __DATE__ __TIME__ in one translation unit, and nothing recompiles it on an
# incremental build. Touching it is not enough: SCons decides by content hash, not mtime.
# Dropping the object is. See include/build_info.h.
stamp:
	@rm -f .pio/build/*/src/build_info.cpp.o

build: stamp ## Compile the firmware
	pio run -e esp32

test:   ## Run the desktop unit tests
	pio test -e native

upload: stamp ## Compile and flash over USB
	@test -n "$(UPLOAD_PORT)" || { echo "error: no board at /dev/ttyUSB*, /dev/ttyACM* (or a macOS usbserial port)"; exit 1; }
	@test -n "$(PORT)" -o -z "$(word 2,$(PORTS))" || { echo "error: several candidate ports, pass PORT=: $(PORTS)"; exit 1; }
	@lsof $(UPLOAD_PORT) >/dev/null 2>&1 \
		&& { echo "error: something is holding the serial port:"; lsof $(UPLOAD_PORT); \
		     echo "stop it first — PlatformIO will not, and the upload will fail"; \
		     exit 1; } || true
	pio run -e esp32 -t upload $(PIOFLAGS)

# PlatformIO splits upload_flags on ", " and " ;" and SCons expands $, so a password with anything
# else reaches espota mangled and fails as a wrong one. Checked here, never echoed; espota's debug
# line prints its options, password included, so its output is masked.
ota: stamp ## Flash over WiFi: make ota OTA_HOST=<hostname-or-ip>
	@test -n "$(OTA_HOST)" || { echo "error: set OTA_HOST=<hostname-or-ip>"; exit 1; }
	@test -f include/secrets.h || { echo "error: include/secrets.h missing"; exit 1; }
	@pw="$$(sed -n 's/^#define OTA_PASSWORD[[:space:]]*"\(.*\)".*/\1/p' include/secrets.h)"; \
	[[ "$$pw" =~ ^[A-Za-z0-9._-]+$$ ]] \
		|| { echo "error: OTA_PASSWORD in include/secrets.h may use only A-Z a-z 0-9 . _ -"; exit 1; }; \
	set -o pipefail; OTA_HOST="$(OTA_HOST)" OTA_PASSWORD="$$pw" pio run -e esp32-ota -t upload 2>&1 \
		| sed -u -E "s/auth=('[^']*'|[^ ,)]*)/auth=***/g"

run: upload  ## Flash, then reset and capture the boot banner — the usual edit/verify loop
	@$(MAKE) --no-print-directory log RESET=1 PORT=$(UPLOAD_PORT)

log:    ## Capture serial at 115200 for SECONDS seconds (safe from a script); RESET=1 resets first
	tools/serial_log.py $(if $(PORT),--port $(PORT),) $(if $(RESET),--reset,) --seconds $(SECONDS) --timestamp

ports:  ## List candidate serial ports
	pio device list

compiledb: ## Regenerate compile_commands.json for clangd
	pio run -e esp32 -t compiledb

clean:  ## Remove build artefacts
	pio run -t clean

check:  ## RULE 0 scan: look for site-specific values in files git would commit
	tools/check_secrets.sh
