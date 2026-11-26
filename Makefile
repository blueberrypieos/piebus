# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 The Blueberry Pie OS Authors
#
# make [KERNEL_DEV=DIR] [PIE_SDK=DIR] [O=DIR] [CFLAGS=FLAGS] [LDFLAGS=FLAGS]
# make install DESTDIR=DIR [O=DIR]
#
# Builds in O:
#   O/kext/piebus.kext       the I2C and SPI families and the BCM2835 and
#                            DesignWare drivers
#   O/lib/libpiebus.1.dylib  the library, <piebus.h>
#   O/tools/                 i2cdetect, i2cget, i2cset, i2ctransfer and
#                            spitransfer
# KERNEL_DEV is the root blueberry-pie-os-kernel-dev is unpacked in, from
# a kernel that has <pie/rpi.h>, <pie/PieGPIOKernel.h> and
# <pie/PIEDMAKernel.h>; PIE_SDK is pietoolchain's SDK and O the build
# directory. CFLAGS and LDFLAGS are the target flags for the library and
# the tools.

PIETOOLCHAIN ?= /usr/lib/pietoolchain
PIE_SDK ?= $(PIETOOLCHAIN)/toolchain/sdk/MacOSX.platform/Developer/SDKs/MacOSX.sdk
KERNEL_DEV ?= /var/lib/pietoolchain/cross-root
O ?= build
override O := $(abspath $(O))
override KERNEL_DEV := $(abspath $(KERNEL_DEV))
override PIE_SDK := $(abspath $(PIE_SDK))

PIE_CC ?= $(PIETOOLCHAIN)/toolchain/bin/cc
TARGET := -arch arm64 -mcpu=generic -mmacosx-version-min=26.5
CFLAGS ?= $(TARGET) -Os -g
LDFLAGS ?= $(TARGET)
SDKDIR := $(O)/sdk
BUS_CFLAGS = $(CFLAGS) -isysroot $(SDKDIR) -std=gnu11 -Wall -Wextra -Werror -I$(CURDIR)/include
BUS_LDFLAGS = $(LDFLAGS) -isysroot $(SDKDIR)
HEADERS := include/piebus.h include/PieBusUserClient.h
KEXT_WARNINGS := -Wall -Wextra -Werror -Wno-inconsistent-missing-override -Wno-unused-parameter
KEXT_SOURCES := PieBusCommon.cpp PieI2C.cpp PieI2CBCM2835.cpp PieI2CDesignWare.cpp PieSPI.cpp \
	PieSPIBCM2835.cpp PieSPIDesignWare.cpp
LIB_SOURCES := common.c i2c.c smbus.c pec.c spi.c
TOOLS := i2cdetect i2cget i2cset i2ctransfer spitransfer
DYLIB := $(O)/lib/libpiebus.1.dylib

all: $(DYLIB) $(addprefix $(O)/tools/,$(TOOLS)) kext

$(SDKDIR)/.stamp:
	rm -rf $(SDKDIR)
	mkdir -p $(SDKDIR)
	cp -a $(PIE_SDK)/. $(SDKDIR)/
	set -e; for d in System usr/include usr/lib; do \
		[ -d $(KERNEL_DEV)/$$d ] || continue; \
		mkdir -p $(SDKDIR)/$$d; \
		cp -a --remove-destination $(KERNEL_DEV)/$$d/. $(SDKDIR)/$$d/; \
	done
	touch $@

$(O)/lib/%.o: lib/%.c lib/internal.h $(HEADERS) | $(SDKDIR)/.stamp
	@mkdir -p $(@D)
	PIE_SDKROOT=$(SDKDIR) $(PIE_CC) $(BUS_CFLAGS) -fvisibility=hidden -c $< -o $@

$(DYLIB): $(patsubst %.c,$(O)/lib/%.o,$(LIB_SOURCES))
	PIE_SDKROOT=$(SDKDIR) $(PIE_CC) $(BUS_LDFLAGS) -dynamiclib -install_name /usr/lib/libpiebus.1.dylib \
		-compatibility_version 1 -current_version 1.0 $^ -framework IOKit -framework CoreFoundation -o $@

$(O)/tools/%.o: tools/%.c tools/common.h $(HEADERS) | $(SDKDIR)/.stamp
	@mkdir -p $(@D)
	PIE_SDKROOT=$(SDKDIR) $(PIE_CC) $(BUS_CFLAGS) -c $< -o $@

$(addprefix $(O)/tools/,$(TOOLS)): $(O)/tools/%: $(O)/tools/%.o $(O)/tools/common.o $(DYLIB)
	PIE_SDKROOT=$(SDKDIR) $(PIE_CC) $(BUS_LDFLAGS) $^ -o $@

kext: | $(SDKDIR)/.stamp
	$(MAKE) -C kext -f $(PIETOOLCHAIN)/toolchain/kernel/kext.mk KEXT=piebus \
		KEXT_SOURCES='$(KEXT_SOURCES)' \
		KEXT_OBJ=$(O)/kext KEXT_SDK=$(SDKDIR) \
		KEXT_SYSTEM_DIR=$(KERNEL_DEV)/usr/lib/blueberry-pie-os/kernel \
		KEXT_LDFLAGS='-Wl,-oso_prefix,$(CURDIR)/' \
		KEXT_CXXFLAGS='$(KEXT_WARNINGS) -I$(CURDIR)/include' all

install: all
	install -d $(DESTDIR)/usr/lib/pkgconfig $(DESTDIR)/usr/include $(DESTDIR)/usr/bin \
		$(DESTDIR)/Library/Extensions
	install -m 755 $(DYLIB) $(DESTDIR)/usr/lib/
	ln -sf libpiebus.1.dylib $(DESTDIR)/usr/lib/libpiebus.dylib
	install -m 644 $(HEADERS) $(DESTDIR)/usr/include/
	install -m 644 piebus.pc $(DESTDIR)/usr/lib/pkgconfig/
	install -m 755 $(addprefix $(O)/tools/,$(TOOLS)) $(DESTDIR)/usr/bin/
	rm -rf $(DESTDIR)/Library/Extensions/piebus.kext
	cp -R $(O)/kext/piebus.kext $(DESTDIR)/Library/Extensions/

clean:
	rm -rf $(O)

.PHONY: all kext install clean
