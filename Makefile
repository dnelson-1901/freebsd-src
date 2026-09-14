# SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
#
# Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
#
# Build mode: host or cross (default: cross)
BUILD ?= cross
 
SHELL := /bin/bash
PWD := $(shell pwd)
DRIVER_NAME := espwl
 
# ============================================================================
# Build mode configuration
# ============================================================================
ifeq ($(BUILD),host)
# Host build configuration
KVER ?= $(shell uname -r)
KSRC := /lib/modules/$(KVER)/build
MODPATH := $(PWD)
MODDESTDIR := /lib/modules/$(KVER)/kernel/drivers/net/wireless/espressif
FIRMWAREDIR := /lib/firmware/
KEY_FILE ?= MOK.der
 
# Handle the compression option for modules in 3.18+
ifneq ("","$(wildcard $(MODDESTDIR)/*.ko.gz)")
COMPRESS_GZIP := y
endif
ifneq ("","$(wildcard $(MODDESTDIR)/*.ko.xz)")
COMPRESS_XZ := y
endif
ifeq ("","$(wildcard MOK.der)")
NO_SKIP_SIGN := y
endif
 
else
# Cross compilation configuration
# Skip KSRC check for clean target
ifeq ($(filter clean,$(MAKECMDGOALS)),)
ifndef KSRC
$(error Please specify the Linux kernel source directory with KSRC=xxx in the make command)
endif
 
# Check if vmlinux or Module.symvers exists in the kernel directory
ifeq ("$(wildcard $(KSRC)/vmlinux)$(wildcard $(KSRC)/Module.symvers)","")
$(error vmlinux or Module.symvers not found in $(KSRC), please build the kernel first)
endif
endif
 
ARCH ?= arm64
CROSS_COMPILE ?= aarch64-linux-gnu-
MODPATH := $(PWD)
endif
 
# ============================================================================
# Compiler flags
# ============================================================================
# ESPWL_DEBUG=y (default): compile in verbose log paths (espwl_dbg, hex dump, debugfs debug_level,
#   module param debug=). ESPWL_DEBUG=n: strip that code; no runtime level without rebuilding.
# Log bitmask is never chosen at compile time: use debug=0x<hex> at modprobe, or debugfs debug_level.
ESPWL_DEBUG ?= y

# NOTE: EXTRA_CFLAGS was dropped from upstream kbuild (scripts/Makefile.lib
# only consults ccflags-y starting around v6.16+). Use ccflags-y here so
# CONFIG_ESPWL_* defines actually reach the compilation units.
ccflags-y += -O2
ifeq ($(ESPWL_DEBUG),y)
ccflags-y += -DCONFIG_ESPWL_DEBUGMSG
ccflags-y += -DCONFIG_ESPWL_DEBUG
endif
ccflags-y += -DCONFIG_ESPWL_DEBUGFS
ccflags-y += -Wno-date-time
ccflags-y += -DVERSION_GIT=\"$(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)\"
ccflags-y += -DCONFIG_PM

# Hardware scan support (default: disabled)
HW_SCAN ?= n
ifeq ($(HW_SCAN),y)
ccflags-y += -DCONFIG_ESPWL_HW_SCAN
endif

# Generic netlink testmode support (default: enabled)
TESTMODE ?= y
ifeq ($(TESTMODE),y)
ccflags-y += -DCONFIG_ESPWL_GENETLINK_TESTMODE
endif

# E22 ECO1 is the default. Set E22_ECO0=y to build the legacy ECO0 driver.
E22_ECO0 ?= n
ifeq ($(E22_ECO0),y)
ccflags-y += -DCONFIG_ESPWL_E22_ECO0=1
else
ccflags-y += -DCONFIG_ESPWL_E22_ECO0=0
endif

ccflags-y += -D__CHECK_ENDIAN__

# sip.c: many file-local symbols; suppress missing-prototype/declaration noise without changing behavior
CFLAGS_sip.o += -Wno-missing-prototypes -Wno-missing-declarations
 
# ============================================================================
# Core module definition
# ============================================================================
obj-m += espwl_core.o
 
espwl_core-y += core.o \
		fw.o \
		hw.o \
		trans.o \
		mac.o \
		wow.o \
		sip.o \
		phy.o \
		compat.o

# Debug (always included for cross build)
espwl_core-y += debug.o
espwl_core-y += debugfs.o
 
# espwl_core-y += testmode.o
# espwl_core-$(CONFIG_NL80211_TESTMODE) += testmode.o
 
# Tracing (common for both builds)
espwl_core-$(CONFIG_ESPWL_TRACING) += trace.o
 
# ============================================================================
# Interface modules
# ============================================================================
PCI ?= y
SDIO ?= n
USB ?= n
 
ifeq ($(PCI),y)
obj-m += espwl_pci.o
espwl_pci-y += pci.o pci_stub.o
espwl_pci-$(TESTMODE) += genl_testmode.o
endif
 
ifeq ($(SDIO),y)
obj-m += espwl_sdio.o
espwl_sdio-y += sdio.o sdio_stub.o
espwl_sdio-$(TESTMODE) += genl_testmode.o
endif
 
ifeq ($(USB),y)
obj-m += espwl_usb.o
espwl_usb-y += usb.o usb_stub.o
espwl_usb-$(TESTMODE) += genl_testmode.o
endif
 
# ============================================================================
# Build targets
# ============================================================================
.PHONY: all clean install uninstall sign sign-install
 
ifeq ($(BUILD),host)
all:
	$(MAKE) -C $(KSRC) M=$(PWD) modules
 
install: all
	@rm -f $(MODDESTDIR)/espwl_*.ko
	@mkdir -p $(MODDESTDIR)
	@install -p -D -m 644 *.ko $(MODDESTDIR)
ifeq ($(COMPRESS_GZIP), y)
	@gzip -f $(MODDESTDIR)/*.ko
endif
ifeq ($(COMPRESS_XZ), y)
	@xz -f $(MODDESTDIR)/*.ko
endif
	@depmod -a $(KVER)
	@echo "Install Espressif WiFi6 Driver Success."
 
uninstall:
	@rm -f $(MODDESTDIR)/espwl_*.ko
	@depmod -a
	@echo "Uninstall Espressif WiFi6 Driver Success."
 
sign:
ifeq ($(NO_SKIP_SIGN), y)
	@openssl req -new -x509 -newkey rsa:2048 -keyout MOK.priv -outform DER -out MOK.der -nodes -days 36500 -subj "/CN=Custom MOK/"
	@mokutil --import MOK.der
else
	@echo "Skipping key creation"
endif
	@$(KSRC)/scripts/sign-file sha256 MOK.priv MOK.der espwl_core.ko
	@if [ -f espwl_pci.ko ]; then $(KSRC)/scripts/sign-file sha256 MOK.priv MOK.der espwl_pci.ko; fi
	@if [ -f espwl_usb.ko ]; then $(KSRC)/scripts/sign-file sha256 MOK.priv MOK.der espwl_usb.ko; fi
	@if [ -f espwl_sdio.ko ]; then $(KSRC)/scripts/sign-file sha256 MOK.priv MOK.der espwl_sdio.ko; fi
 
sign-install: all sign install
 
else
# Cross build
$(DRIVER_NAME):
	/usr/bin/make ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) KBUILD_MODPOST_WARN=1 -C $(KSRC) M=$(MODPATH) modules
 
all: $(DRIVER_NAME)
endif
 
clean:
	@echo "Cleaning build files..."
	@rm -fr *.mod.c *.mod *.o .*.cmd .*.o.cmd *.ko *~ .*.o.d .cache.mk
	@rm -fr .tmp_versions
	@rm -fr Modules.symvers
	@rm -fr Module.symvers
	@rm -fr Module.markers
	@rm -fr modules.order
