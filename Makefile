# Build and test JumpBox in containers.
PODMAN ?= podman
OUT ?= build/out
COSMOCC_VERSION = 4.0.2
COSMOCC_ZIP = cosmocc-$(COSMOCC_VERSION).zip
COSMOCC_URL ?= https://github.com/jart/cosmopolitan/releases/download/$(COSMOCC_VERSION)/$(COSMOCC_ZIP)
ZIG_VERSION = 0.17.1
ZIG_TAR = zig-x86_64-linux-$(ZIG_VERSION).tar.xz
ZIG_URL ?= https://ziglang.org/download/$(ZIG_VERSION)/$(ZIG_TAR)
# Which Cosmopolitan to build with: submodule (the cosmopolitan/ submodule,
# built by `make cosmocc` over the released compilers) or release (the
# released cosmocc as it is).
COSMOCC_SOURCE ?= submodule
# Where `make cosmocc` copies and builds the submodule.
COSMO_WORK ?= build/cosmo/work
# Another cosmocc to use in place of either.
COSMOCC_DIR ?=
ifeq ($(COSMOCC_DIR),)
ifeq ($(COSMOCC_SOURCE),submodule)
COSMOCC_DIR = $(COSMO_WORK)/cosmocc
COSMOCC_BUILD = cosmocc
else ifneq ($(COSMOCC_SOURCE),release)
$(error COSMOCC_SOURCE must be submodule or release)
endif
endif
# 1 links Dropbear into the build for the agent and scp commands; 0 leaves it
# out, and those commands refuse to run.
DROPBEAR ?= 1
ifeq ($(filter 0 1,$(DROPBEAR)),)
$(error DROPBEAR must be 0 or 1)
endif
# 1 builds in the agent's USB bulk channel; 0 leaves it out, and -u is refused.
CHANNEL_USB ?= 1
ifeq ($(filter 0 1,$(CHANNEL_USB)),)
$(error CHANNEL_USB must be 0 or 1)
endif
# 1 also builds it in for Apple Silicon Macs, where it has never met a device.
CHANNEL_USB_MACOS ?= 0
ifeq ($(filter 0 1,$(CHANNEL_USB_MACOS)),)
$(error CHANNEL_USB_MACOS must be 0 or 1)
endif
ifeq ($(CHANNEL_USB)$(CHANNEL_USB_MACOS),01)
$(error CHANNEL_USB_MACOS=1 needs CHANNEL_USB=1)
endif
# 1 builds in the agent's HID channel; 0 leaves it out, and -H is refused.
CHANNEL_HID ?= 1
ifeq ($(filter 0 1,$(CHANNEL_HID)),)
$(error CHANNEL_HID must be 0 or 1)
endif
# 1 also builds it in for Apple Silicon Macs, where it has never met a device.
CHANNEL_HID_MACOS ?= 0
ifeq ($(filter 0 1,$(CHANNEL_HID_MACOS)),)
$(error CHANNEL_HID_MACOS must be 0 or 1)
endif
ifeq ($(CHANNEL_HID)$(CHANNEL_HID_MACOS),01)
$(error CHANNEL_HID_MACOS=1 needs CHANNEL_HID=1)
endif
# How often, in ms, an agent waiting on several channels looks for new ones and
# retries those that failed; commands/agent.c has the default.
AGENT_SEARCH_INTERVAL ?=
ifneq ($(shell printf %s '$(AGENT_SEARCH_INTERVAL)' | grep -vxE '[1-9][0-9]{0,8}'),)
$(error AGENT_SEARCH_INTERVAL must be a whole number of ms, 1 to 999999999)
endif
# Checkouts of toybox, and of Dropbear, KCP and cobs-c, built in with
# DROPBEAR=1. Each defaults to its submodule.
TOYBOX_DIR ?= toybox
DROPBEAR_DIR ?= dropbear
KCP_DIR ?= kcp
COBS_DIR ?= cobs-c
ifneq ($(words $(wildcard $(TOYBOX_DIR)/main.c $(TOYBOX_DIR)/scripts/make.sh)),2)
$(error TOYBOX_DIR=$(TOYBOX_DIR) has no main.c and scripts/make.sh: run git submodule update --init toybox)
endif
ifeq ($(DROPBEAR),1)
ifneq ($(words $(wildcard $(DROPBEAR_DIR)/configure $(DROPBEAR_DIR)/src/svr-main.c)),2)
$(error DROPBEAR_DIR=$(DROPBEAR_DIR) has no configure and src/svr-main.c: run git submodule update --init dropbear)
endif
ifneq ($(words $(wildcard $(KCP_DIR)/ikcp.c $(KCP_DIR)/ikcp.h)),2)
$(error KCP_DIR=$(KCP_DIR) has no ikcp.c and ikcp.h: run git submodule update --init kcp)
endif
ifneq ($(words $(wildcard $(COBS_DIR)/cobs.c $(COBS_DIR)/cobs.h)),2)
$(error COBS_DIR=$(COBS_DIR) has no cobs.c and cobs.h: run git submodule update --init cobs-c)
endif
endif
RUN = $(PODMAN) run --rm --network=none -e DROPBEAR=$(DROPBEAR) -e CHANNEL_USB=$(CHANNEL_USB) -e CHANNEL_USB_MACOS=$(CHANNEL_USB_MACOS) -e CHANNEL_HID=$(CHANNEL_HID) -e CHANNEL_HID_MACOS=$(CHANNEL_HID_MACOS) $(if $(AGENT_SEARCH_INTERVAL),-e AGENT_SEARCH_INTERVAL=$(AGENT_SEARCH_INTERVAL)) -v $(CURDIR):/src:ro -v $(abspath $(OUT)):/out $(if $(COSMOCC_DIR),-v $(abspath $(COSMOCC_DIR)):/opt/cosmocc:ro) \
  -v $(abspath $(TOYBOX_DIR)):/toybox:ro \
  $(if $(filter 1,$(DROPBEAR)),-v $(abspath $(DROPBEAR_DIR)):/dropbear:ro -v $(abspath $(KCP_DIR)):/kcp:ro -v $(abspath $(COBS_DIR)):/cobs:ro)

DROPBEAR_TAR = dropbear-2026.94.tar.bz2
DROPBEAR_URL ?= https://matt.ucc.asn.au/dropbear/releases/$(DROPBEAR_TAR)

.PHONY: all cosmocc image test-image portable test suites test-aarch64 feasibility
all: portable

downloads/$(COSMOCC_ZIP):
	mkdir -p downloads
	curl -fL -o $@.part $(COSMOCC_URL)
	mv $@.part $@

downloads/$(ZIG_TAR):
	mkdir -p downloads
	curl -fL -o $@.part $(ZIG_URL)
	mv $@.part $@

image: downloads/$(COSMOCC_ZIP) downloads/$(ZIG_TAR)
	cd downloads && sha256sum -c ../checksums/$(COSMOCC_ZIP).sha256 ../checksums/$(ZIG_TAR).sha256
	$(PODMAN) build -t localhost/jumpbox-build -f container/Containerfile downloads

test-image: image
	$(PODMAN) build -t localhost/jumpbox-test -f container/Containerfile.test container

portable: image $(COSMOCC_BUILD)
	mkdir -p $(OUT)
	$(RUN) localhost/jumpbox-build /src/scripts/build-portable.sh

test: test-image portable
	$(RUN) localhost/jumpbox-test bash /src/tests/smoke.sh
	CONTAINER_ENGINE=$(PODMAN) bash tests/start.sh $(OUT)/jumpbox.com localhost/jumpbox-test
	$(if $(filter 1,$(DROPBEAR)),$(RUN) localhost/jumpbox-test bash /src/tests/ssh.sh)
	$(RUN) --cap-add=NET_ADMIN --cap-add=SYS_ADMIN localhost/jumpbox-test bash /src/tests/netlink.sh
	$(if $(filter 1,$(CHANNEL_USB)),$(RUN) localhost/jumpbox-test bash /src/tests/usb-macos.sh)
	$(if $(filter 1,$(CHANNEL_HID)),$(RUN) localhost/jumpbox-test bash /src/tests/hid-macos.sh)

suites: test-image portable
	$(RUN) localhost/jumpbox-test bash /src/tests/suite.sh

test-aarch64: test-image portable
	$(RUN) localhost/jumpbox-test bash /src/tests/aarch64.sh
	$(if $(filter 1,$(DROPBEAR)),$(RUN) localhost/jumpbox-test bash /src/tests/ssh.sh /out/jumpbox.com qemu-aarch64 /opt/cosmocc/bin/ape-aarch64.elf)

downloads/$(DROPBEAR_TAR):
	mkdir -p downloads
	curl -fL -o $@.part $(DROPBEAR_URL)
	mv $@.part $@

feasibility: image $(COSMOCC_BUILD) downloads/$(DROPBEAR_TAR)
	cd downloads && sha256sum -c ../checksums/$(DROPBEAR_TAR).sha256
	mkdir -p $(OUT)
	$(RUN) -v $(CURDIR)/downloads:/downloads:ro localhost/jumpbox-build bash /src/tests/feasibility/build.sh

# Build Cosmopolitan from the submodule into COSMO_WORK/cosmocc. Each run copies
# the files that changed and rebuilds only what depends on them; a file deleted
# from the submodule stays in COSMO_WORK until that directory is removed.
BOOT_ZIP = cosmocc-3.9.2.zip
BOOT_URL ?= https://github.com/jart/cosmopolitan/releases/download/3.9.2/$(BOOT_ZIP)

downloads/$(BOOT_ZIP):
	mkdir -p downloads
	curl -fL -o $@.part $(BOOT_URL)
	mv $@.part $@

cosmocc: image downloads/$(BOOT_ZIP)
	cd downloads && sha256sum -c ../checksums/$(BOOT_ZIP).sha256
	mkdir -p $(COSMO_WORK)
	$(PODMAN) run --rm --network=none -v $(CURDIR):/src:ro -v $(CURDIR)/downloads:/downloads:ro -v $(abspath $(COSMO_WORK)):/work localhost/jumpbox-build /src/scripts/build-cosmocc.sh
