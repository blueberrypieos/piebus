/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * I2C buses: a PieI2CController service, found by its name
 * (IOI2CBusName), and a connection to it; a transaction is one call, its
 * messages and write bytes in, its read bytes out.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CoreFoundation/CoreFoundation.h>

#include "internal.h"

/* "i2c-N" from "i2c-N", "/dev/i2c-N" or "N". */
static bool
bus_name(const char *path, char *name, size_t size)
{
	const char *base = strrchr(path, '/');
	base = base != NULL ? base + 1 : path;
	const char *digits = strncmp(base, "i2c-", 4) == 0 ? base + 4 : base;
	if (*digits == '\0' || strlen(digits) > 4) {
		return false;
	}
	for (const char *p = digits; *p != '\0'; p++) {
		if (*p < '0' || *p > '9') {
			return false;
		}
	}
	snprintf(name, size, "i2c-%s", digits);
	return true;
}

EXPORT struct pie_i2c_bus *
pie_i2c_open(const char *path)
{
	char name[16];
	if (path == NULL || !bus_name(path, name, sizeof(name))) {
		errno = path == NULL ? EINVAL : ENODEV;
		return NULL;
	}
	io_service_t service = find_service(kPieI2CControllerClass, kPieI2CBusNameKey, name, 0);
	if (service == IO_OBJECT_NULL) {
		return NULL;
	}
	struct pie_i2c_bus *bus = calloc(1, sizeof(*bus));
	long long funcs = 0;
	if (bus == NULL) {
		IOObjectRelease(service);
		errno = ENOMEM;
		return NULL;
	}
	number_property(service, kPieI2CFunctionalityKey, &funcs);
	bus->funcs = (unsigned long)funcs;
	strlcpy(bus->name, name, sizeof(bus->name));
	bus->conn = open_service(service);
	IOObjectRelease(service);
	if (bus->conn == IO_OBJECT_NULL) {
		free(bus);
		return NULL;
	}
	return bus;
}

EXPORT void
pie_i2c_close(struct pie_i2c_bus *bus)
{
	if (bus != NULL) {
		IOServiceClose(bus->conn);
		free(bus);
	}
}

EXPORT const char *
pie_i2c_name(struct pie_i2c_bus *bus)
{
	return bus != NULL ? bus->name : NULL;
}

struct listed {
	long number;
	char name[16];
	char description[64];
};

static int
by_number(const void *a, const void *b)
{
	long x = ((const struct listed *)a)->number, y = ((const struct listed *)b)->number;
	return x < y ? -1 : x > y;
}

EXPORT int
pie_i2c_foreach(int (*fn)(const char *name, const char *description, void *ctx), void *ctx)
{
	io_iterator_t it;
	io_service_t service;
	struct listed *list = NULL;
	size_t n = 0, cap = 0;
	if (fn == NULL) {
		errno = EINVAL;
		return -1;
	}
	kern_return_t kr = IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(kPieI2CControllerClass), &it);
	if (kr != kIOReturnSuccess) {
		errno = errno_for(kr);
		return -1;
	}
	while ((service = IOIteratorNext(it)) != IO_OBJECT_NULL) {
		struct listed l = { 0 };
		if (string_property(service, kPieI2CBusNameKey, l.name, sizeof(l.name)) && strncmp(l.name, "i2c-", 4) == 0) {
			if (!string_property(service, kPieI2CDescriptionKey, l.description, sizeof(l.description))) {
				strlcpy(l.description, "I2C adapter", sizeof(l.description));
			}
			l.number = strtol(l.name + 4, NULL, 10);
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
			list[n++] = l;
		}
		IOObjectRelease(service);
	}
	IOObjectRelease(it);
	qsort(list, n, sizeof(*list), by_number);
	for (size_t i = 0; i < n; i++) {
		if (fn(list[i].name, list[i].description, ctx) != 0) {
			break;
		}
	}
	free(list);
	return 0;
}

EXPORT int
pie_i2c_functionality(struct pie_i2c_bus *bus, unsigned long *funcs)
{
	if (bus == NULL || funcs == NULL) {
		errno = EINVAL;
		return -1;
	}
	*funcs = bus->funcs | PIE_I2C_FUNC_SMBUS_PEC;     /* the library computes PECs */
	return 0;
}

/* The kext keeps both per connection; the handle remembers them, to set one and keep the other. */
static int
set_options(struct pie_i2c_bus *bus, unsigned int timeout, unsigned int retries)
{
	uint64_t in[2] = { timeout, retries };
	kern_return_t kr = IOConnectCallScalarMethod(bus->conn, kPieI2CSetOptions, in, 2, NULL, NULL);
	if (kr != kIOReturnSuccess) {
		errno = errno_for(kr);
		return -1;
	}
	bus->timeout = timeout;
	bus->retries = retries;
	return 0;
}

EXPORT int
pie_i2c_set_timeout(struct pie_i2c_bus *bus, unsigned int ms)
{
	if (bus == NULL) {
		errno = EINVAL;
		return -1;
	}
	return set_options(bus, ms, bus->retries);
}

EXPORT int
pie_i2c_set_retries(struct pie_i2c_bus *bus, unsigned int retries)
{
	if (bus == NULL) {
		errno = EINVAL;
		return -1;
	}
	return set_options(bus, bus->timeout, retries);
}

EXPORT int
pie_i2c_set_pec(struct pie_i2c_bus *bus, int on)
{
	if (bus == NULL) {
		errno = EINVAL;
		return -1;
	}
	bus->pec = on != 0;
	return 0;
}

EXPORT int
pie_i2c_transfer(struct pie_i2c_bus *bus, struct pie_i2c_msg *msgs, unsigned int count)
{
	size_t writes = 0, reads = 0;
	if (bus == NULL || msgs == NULL || count == 0 || count > PIE_I2C_MAX_MESSAGES) {
		errno = EINVAL;
		return -1;
	}
	for (unsigned i = 0; i < count; i++) {
		if (msgs[i].len > 0 && msgs[i].buf == NULL) {
			errno = EINVAL;
			return -1;
		}
		if (msgs[i].flags & PIE_I2C_M_RD) {
			reads += msgs[i].len;
		} else {
			writes += msgs[i].len;
		}
	}
	if (writes > kPieBusMaxData || reads > kPieBusMaxData) {
		errno = EINVAL;
		return -1;
	}
	size_t header = sizeof(PieI2CTransferIn) + count * sizeof(PieI2CMessage);
	PieI2CTransferIn *in = calloc(1, header + writes);
	uint8_t *out = reads > 0 ? malloc(reads) : NULL;
	if (in == NULL || (reads > 0 && out == NULL)) {
		free(in);
		free(out);
		errno = ENOMEM;
		return -1;
	}
	in->version = kPieBusABIVersion;
	in->size = (uint32_t)(header + writes);
	in->count = count;
	uint8_t *w = (uint8_t *)in + header;
	for (unsigned i = 0; i < count; i++) {
		in->messages[i].addr = msgs[i].addr;
		in->messages[i].flags = msgs[i].flags;
		in->messages[i].len = msgs[i].len;
		if (!(msgs[i].flags & PIE_I2C_M_RD) && msgs[i].len > 0) {
			memcpy(w, msgs[i].buf, msgs[i].len);
			w += msgs[i].len;
		}
	}
	size_t outSize = reads;
	kern_return_t kr = IOConnectCallStructMethod(bus->conn, kPieI2CTransfer, in, header + writes, out, &outSize);
	if (kr == kIOReturnSuccess && outSize == reads) {
		const uint8_t *r = out;
		for (unsigned i = 0; i < count; i++) {
			if ((msgs[i].flags & PIE_I2C_M_RD) && msgs[i].len > 0) {
				memcpy(msgs[i].buf, r, msgs[i].len);
				r += msgs[i].len;
			}
		}
	}
	free(in);
	free(out);
	if (kr == kIOReturnSuccess && outSize != reads) {
		errno = EIO;
		return -1;
	}
	if (kr != kIOReturnSuccess) {
		errno = errno_for(kr);
		return -1;
	}
	return (int)count;
}
