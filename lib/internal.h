/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * libpiebus's internals: the bus and device handles, and what the I2C and
 * SPI halves share (finding a controller, its properties, errno).
 */

#ifndef _PIEBUS_INTERNAL_H_
#define _PIEBUS_INTERNAL_H_

#include <stdbool.h>
#include <IOKit/IOKitLib.h>

#include "PieBusUserClient.h"
#include "piebus.h"

#define EXPORT __attribute__((visibility("default")))

struct pie_i2c_bus {
	io_connect_t conn;
	char name[16];
	unsigned long funcs;
	unsigned int timeout, retries;  /* as the kext has them (0, 0: its defaults) */
	bool pec;
};

struct pie_spi_dev {
	io_connect_t conn;
	char name[24];
	uint32_t modes;                 /* what the controller takes */
	uint32_t mode;
	uint8_t bits;
	uint32_t speed;
};

/* errno for an IOKit return. */
int errno_for(kern_return_t kr);
/* The first service of class whose property key is the string or number given (string NULL: the number). */
io_service_t find_service(const char *class, const char *key, const char *string, long long number);
/* A property, retained, or NULL. */
CFTypeRef copy_property(io_service_t service, const char *key);
bool string_property(io_service_t service, const char *key, char *buf, size_t size);
bool number_property(io_service_t service, const char *key, long long *value);
/* A connection to the service, errno set if none. */
io_connect_t open_service(io_service_t service);

#endif /* _PIEBUS_INTERNAL_H_ */
