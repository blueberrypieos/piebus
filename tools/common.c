/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

bool
parse_number(const char *s, long min, long max, long *value)
{
	char *end;
	errno = 0;
	long v = strtol(s, &end, 0);
	if (*s == '\0' || *end != '\0' || errno != 0 || v < min || v > max) {
		return false;
	}
	*value = v;
	return true;
}

bool
parse_address(const char *prog, const char *s, bool all, uint16_t *addr)
{
	long v;
	long lo = all ? 0x00 : 0x08, hi = all ? 0x7f : 0x77;
	if (!parse_number(s, lo, hi, &v)) {
		fprintf(stderr, "%s: chip address %s is not a number in 0x%02lx-0x%02lx\n", prog, s, lo, hi);
		return false;
	}
	*addr = (uint16_t)v;
	return true;
}

bool
confirm(const char *what)
{
	char line[16];
	fprintf(stderr, "WARNING! This program can confuse your I2C bus, cause data loss and worse!\n%s\n"
	    "Continue? [Y/n] ", what);
	fflush(stderr);
	if (fgets(line, sizeof(line), stdin) == NULL) {
		return false;
	}
	return line[0] != 'n' && line[0] != 'N';
}

/* A data value and how it carries on: '\0' (it is one byte), '=', '+', '-' or 'p'. */
static bool
parse_value(const char *s, uint8_t *v, char *how)
{
	char buf[16];
	size_t len = strlen(s);
	long n;
	if (len == 0 || len >= sizeof(buf)) {
		return false;
	}
	strlcpy(buf, s, sizeof(buf));
	*how = '\0';
	if (strchr("=+-p", buf[len - 1]) != NULL) {
		*how = buf[len - 1];
		buf[len - 1] = '\0';
	}
	if (!parse_number(buf, 0, 0xff, &n)) {
		return false;
	}
	*v = (uint8_t)n;
	return true;
}

int
parse_transfer(int argc, char *const argv[], bool all, struct pie_i2c_msg *msgs, unsigned max, uint8_t *data,
    size_t size, char *err, size_t errlen)
{
	unsigned n = 0;
	long addr = -1;
	size_t used = 0;
	int i = 0;
	while (i < argc) {
		const char *d = argv[i++];
		char *end;
		if ((d[0] != 'r' && d[0] != 'w') || d[1] < '0' || d[1] > '9') {
			snprintf(err, errlen, "%s is not a message description ({r|w}LENGTH[@ADDRESS])", d);
			return -1;
		}
		errno = 0;
		unsigned long len = strtoul(d + 1, &end, 10);
		if (errno != 0 || len > 0xffff || (*end != '\0' && *end != '@')) {
			snprintf(err, errlen, "%s: bad length", d);
			return -1;
		}
		if (*end == '@') {
			long a;
			if (!parse_number(end + 1, all ? 0x00 : 0x08, all ? 0x7f : 0x77, &a)) {
				snprintf(err, errlen, "%s: bad chip address", d);
				return -1;
			}
			addr = a;
		}
		if (addr < 0) {
			snprintf(err, errlen, "%s: no chip address yet", d);
			return -1;
		}
		if (n == max) {
			snprintf(err, errlen, "more than %u messages", max);
			return -1;
		}
		if (used + len > size) {
			snprintf(err, errlen, "more than %zu bytes", size);
			return -1;
		}
		struct pie_i2c_msg *m = &msgs[n++];
		m->addr = (uint16_t)addr;
		m->flags = d[0] == 'r' ? PIE_I2C_M_RD : 0;
		m->len = (uint16_t)len;
		m->buf = data + used;
		used += len;
		if (d[0] == 'r') {
			continue;
		}
		char how = '\0';
		uint8_t v = 0;
		for (unsigned long b = 0; b < len; b++) {
			if (how == '\0' || b == 0) {
				if (i >= argc || !parse_value(argv[i], &v, &how)) {
					snprintf(err, errlen, "%s: needs %lu data bytes (%s)", d, len,
					    i < argc ? argv[i] : "too few");
					return -1;
				}
				i++;
			} else if (how == '+') {
				v++;
			} else if (how == '-') {
				v--;
			} else if (how == 'p') {
				v = (uint8_t)((v >> 1) ^ (-(v & 1) & 0xb8));
			}
			m->buf[b] = v;
		}
	}
	if (n == 0) {
		snprintf(err, errlen, "no messages");
		return -1;
	}
	return (int)n;
}
