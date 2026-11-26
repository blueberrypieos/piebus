/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * SPI devices: "spidevB.C" is chip select C of the PieSPIController
 * whose IOSPIBusNumber is B, if its IOSPIDevices lists it; a connection
 * to it, that chip select chosen first. The mode, word size and speed are
 * the handle's, sent with each message, as spidev keeps them per device.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CoreFoundation/CoreFoundation.h>

#include "internal.h"

/* Bus and chip select from "spidevB.C" or "/dev/spidevB.C". */
static bool
dev_name(const char *path, unsigned *bus, unsigned *cs)
{
	const char *base = strrchr(path, '/');
	base = base != NULL ? base + 1 : path;
	char tail;
	return strncmp(base, "spidev", 6) == 0 && sscanf(base + 6, "%u.%u%c", bus, cs, &tail) == 2;
}

/* The controller's listed device with that chip select: its top speed (0: none). */
static uint32_t
listed_device(io_service_t service, unsigned cs)
{
	CFTypeRef devices = copy_property(service, kPieSPIDevicesKey);
	uint32_t hz = 0;
	if (devices != NULL && CFGetTypeID(devices) == CFArrayGetTypeID()) {
		for (CFIndex i = 0; i < CFArrayGetCount((CFArrayRef)devices) && hz == 0; i++) {
			CFDictionaryRef d = CFArrayGetValueAtIndex((CFArrayRef)devices, i);
			CFNumberRef n = CFGetTypeID(d) == CFDictionaryGetTypeID() ?
			    CFDictionaryGetValue(d, CFSTR(kPieSPIChipSelectKey)) : NULL;
			CFNumberRef m = n != NULL ? CFDictionaryGetValue(d, CFSTR(kPieSPIMaxSpeedKey)) : NULL;
			long long c = -1, max = 0;
			if (n != NULL && m != NULL && CFNumberGetValue(n, kCFNumberLongLongType, &c) && c == (long long)cs &&
			    CFNumberGetValue(m, kCFNumberLongLongType, &max)) {
				hz = max > 0 ? (uint32_t)max : 1;
			}
		}
	}
	if (devices != NULL) {
		CFRelease(devices);
	}
	return hz;
}

EXPORT struct pie_spi_dev *
pie_spi_open(const char *path)
{
	unsigned busno, cs;
	if (path == NULL || !dev_name(path, &busno, &cs)) {
		errno = path == NULL ? EINVAL : ENODEV;
		return NULL;
	}
	io_service_t service = find_service(kPieSPIControllerClass, kPieSPIBusNumberKey, NULL, busno);
	if (service == IO_OBJECT_NULL) {
		return NULL;
	}
	uint32_t max = listed_device(service, cs);
	long long modes = 0;
	number_property(service, kPieSPIModesKey, &modes);
	struct pie_spi_dev *dev = max != 0 ? calloc(1, sizeof(*dev)) : NULL;
	if (dev == NULL) {
		IOObjectRelease(service);
		errno = max == 0 ? ENODEV : ENOMEM;
		return NULL;
	}
	snprintf(dev->name, sizeof(dev->name), "spidev%u.%u", busno, cs);
	dev->modes = (uint32_t)modes;
	dev->bits = 8;
	dev->speed = max;
	dev->conn = open_service(service);
	IOObjectRelease(service);
	if (dev->conn == IO_OBJECT_NULL) {
		free(dev);
		return NULL;
	}
	uint64_t sel = cs;
	kern_return_t kr = IOConnectCallScalarMethod(dev->conn, kPieSPISelect, &sel, 1, NULL, NULL);
	if (kr != kIOReturnSuccess) {
		IOServiceClose(dev->conn);
		free(dev);
		errno = errno_for(kr);
		return NULL;
	}
	return dev;
}

EXPORT void
pie_spi_close(struct pie_spi_dev *dev)
{
	if (dev != NULL) {
		IOServiceClose(dev->conn);
		free(dev);
	}
}

EXPORT const char *
pie_spi_name(struct pie_spi_dev *dev)
{
	return dev != NULL ? dev->name : NULL;
}

struct listed {
	unsigned bus, cs;
	uint32_t hz;
};

static int
by_name(const void *a, const void *b)
{
	const struct listed *x = a, *y = b;
	return x->bus != y->bus ? (x->bus < y->bus ? -1 : 1) : x->cs < y->cs ? -1 : x->cs > y->cs;
}

EXPORT int
pie_spi_foreach(int (*fn)(const char *name, uint32_t max_speed_hz, void *ctx), void *ctx)
{
	io_iterator_t it;
	io_service_t service;
	struct listed *list = NULL;
	size_t n = 0, cap = 0;
	if (fn == NULL) {
		errno = EINVAL;
		return -1;
	}
	kern_return_t kr = IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(kPieSPIControllerClass), &it);
	if (kr != kIOReturnSuccess) {
		errno = errno_for(kr);
		return -1;
	}
	while ((service = IOIteratorNext(it)) != IO_OBJECT_NULL) {
		long long bus;
		if (number_property(service, kPieSPIBusNumberKey, &bus)) {
			for (unsigned cs = 0; cs < 4; cs++) {
				uint32_t hz = listed_device(service, cs);
				if (hz == 0) {
					continue;
				}
				if (n == cap) {
					size_t grow = cap != 0 ? 2 * cap : 8;
					struct listed *grown = realloc(list, grow * sizeof(*list));
					if (grown == NULL) {
						IOObjectRelease(service);
						IOObjectRelease(it);
						free(list);
						errno = ENOMEM;
						return -1;
					}
					list = grown;
					cap = grow;
				}
				list[n++] = (struct listed){ (unsigned)bus, cs, hz };
			}
		}
		IOObjectRelease(service);
	}
	IOObjectRelease(it);
	qsort(list, n, sizeof(*list), by_name);
	for (size_t i = 0; i < n; i++) {
		char name[24];
		snprintf(name, sizeof(name), "spidev%u.%u", list[i].bus, list[i].cs);
		if (fn(name, list[i].hz, ctx) != 0) {
			break;
		}
	}
	free(list);
	return 0;
}

EXPORT int
pie_spi_set_mode(struct pie_spi_dev *dev, uint32_t mode)
{
	if (dev == NULL || (mode & ~(dev->modes | PIE_SPI_CPHA | PIE_SPI_CPOL)) != 0) {
		errno = EINVAL;
		return -1;
	}
	dev->mode = mode;
	return 0;
}

EXPORT int
pie_spi_get_mode(struct pie_spi_dev *dev, uint32_t *mode)
{
	if (dev == NULL || mode == NULL) {
		errno = EINVAL;
		return -1;
	}
	*mode = dev->mode;
	return 0;
}

EXPORT int
pie_spi_set_bits_per_word(struct pie_spi_dev *dev, uint8_t bits)
{
	if (dev == NULL || (bits != 0 && bits != 8)) {
		errno = EINVAL;
		return -1;
	}
	dev->bits = 8;
	return 0;
}

EXPORT int
pie_spi_get_bits_per_word(struct pie_spi_dev *dev, uint8_t *bits)
{
	if (dev == NULL || bits == NULL) {
		errno = EINVAL;
		return -1;
	}
	*bits = dev->bits;
	return 0;
}

EXPORT int
pie_spi_set_max_speed_hz(struct pie_spi_dev *dev, uint32_t hz)
{
	if (dev == NULL || hz == 0) {
		errno = EINVAL;
		return -1;
	}
	dev->speed = hz;
	return 0;
}

EXPORT int
pie_spi_get_max_speed_hz(struct pie_spi_dev *dev, uint32_t *hz)
{
	if (dev == NULL || hz == NULL) {
		errno = EINVAL;
		return -1;
	}
	*hz = dev->speed;
	return 0;
}

/* The number of bytes transferred, as SPI_IOC_MESSAGE returns. */
EXPORT int
pie_spi_transfer(struct pie_spi_dev *dev, const struct pie_spi_transfer *xfers, unsigned int count)
{
	size_t tx = 0, rx = 0, total = 0;
	if (dev == NULL || xfers == NULL || count == 0 || count > PIE_SPI_MAX_TRANSFERS) {
		errno = EINVAL;
		return -1;
	}
	for (unsigned i = 0; i < count; i++) {
		tx += xfers[i].tx_buf != NULL ? xfers[i].len : 0;
		rx += xfers[i].rx_buf != NULL ? xfers[i].len : 0;
		total += xfers[i].len;
	}
	if (tx > kPieBusMaxData || rx > kPieBusMaxData || total > kPieBusMaxData) {
		errno = EINVAL;
		return -1;
	}
	size_t header = sizeof(PieSPITransferIn) + count * sizeof(PieSPITransfer);
	PieSPITransferIn *in = calloc(1, header + tx);
	uint8_t *out = rx > 0 ? malloc(rx) : NULL;
	if (in == NULL || (rx > 0 && out == NULL)) {
		free(in);
		free(out);
		errno = ENOMEM;
		return -1;
	}
	in->version = kPieBusABIVersion;
	in->size = (uint32_t)(header + tx);
	in->mode = dev->mode;
	in->speedHz = dev->speed;
	in->bitsPerWord = dev->bits;
	in->count = count;
	uint8_t *t = (uint8_t *)in + header;
	for (unsigned i = 0; i < count; i++) {
		PieSPITransfer *d = &in->transfers[i];
		d->len = xfers[i].len;
		d->speedHz = xfers[i].speed_hz;
		d->delayUsecs = xfers[i].delay_usecs;
		d->bitsPerWord = xfers[i].bits_per_word;
		d->csChange = xfers[i].cs_change;
		d->wordDelayUsecs = xfers[i].word_delay_usecs;
		d->flags = (xfers[i].tx_buf != NULL ? kPieSPITransmit : 0) | (xfers[i].rx_buf != NULL ? kPieSPIReceive : 0);
		if (xfers[i].tx_buf != NULL && xfers[i].len > 0) {
			memcpy(t, xfers[i].tx_buf, xfers[i].len);
			t += xfers[i].len;
		}
	}
	size_t outSize = rx;
	kern_return_t kr = IOConnectCallStructMethod(dev->conn, kPieSPITransfer, in, header + tx, out, &outSize);
	if (kr == kIOReturnSuccess && outSize == rx) {
		const uint8_t *r = out;
		for (unsigned i = 0; i < count; i++) {
			if (xfers[i].rx_buf != NULL && xfers[i].len > 0) {
				memcpy(xfers[i].rx_buf, r, xfers[i].len);
				r += xfers[i].len;
			}
		}
	}
	free(in);
	free(out);
	if (kr == kIOReturnSuccess && outSize != rx) {
		errno = EIO;
		return -1;
	}
	if (kr != kIOReturnSuccess) {
		errno = errno_for(kr);
		return -1;
	}
	return (int)total;
}

EXPORT int
pie_spi_write(struct pie_spi_dev *dev, const void *buf, size_t len)
{
	struct pie_spi_transfer t = { .tx_buf = buf, .len = (uint32_t)len };
	return len > kPieBusMaxData ? (errno = EINVAL, -1) : pie_spi_transfer(dev, &t, 1);
}

EXPORT int
pie_spi_read(struct pie_spi_dev *dev, void *buf, size_t len)
{
	struct pie_spi_transfer t = { .rx_buf = buf, .len = (uint32_t)len };
	return len > kPieBusMaxData ? (errno = EINVAL, -1) : pie_spi_transfer(dev, &t, 1);
}

EXPORT int
pie_spi_write_then_read(struct pie_spi_dev *dev, const void *tx, size_t tx_len, void *rx, size_t rx_len)
{
	struct pie_spi_transfer t[2] = {
		{ .tx_buf = tx, .len = (uint32_t)tx_len },
		{ .rx_buf = rx, .len = (uint32_t)rx_len },
	};
	return tx_len > kPieBusMaxData || rx_len > kPieBusMaxData ? (errno = EINVAL, -1) : pie_spi_transfer(dev, t, 2);
}
