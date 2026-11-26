/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * i2ctransfer: one transaction of several messages (a repeated start
 * between them), i2c-tools' options and descriptions (parse_transfer in
 * common.c); each read message's bytes printed on a line.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "common.h"

static void
usage(void)
{
	fprintf(stderr,
	    "Usage: i2ctransfer [-f] [-y] [-v] [-a] I2CBUS DESC [DATA] [DESC [DATA]]...\n"
	    "  I2CBUS is an integer or an I2C bus name (i2c-1)\n"
	    "  DESC describes the transfer in the form: {r|w}LENGTH[@address]\n"
	    "    1) read/write-flag 2) LENGTH (range 0-65535) 3) I2C address (use last one if omitted)\n"
	    "  DATA are LENGTH bytes for a write message. They can be shortened by a suffix:\n"
	    "    = (keep value constant until LENGTH)\n"
	    "    + (increase value by 1 until LENGTH)\n"
	    "    - (decrease value by 1 until LENGTH)\n"
	    "    p (use pseudo random generator until LENGTH with value as seed)\n");
	exit(1);
}

int
main(int argc, char *argv[])
{
	bool yes = false, all = false, verbose = false;
	int c;
	while ((c = getopt(argc, argv, "fyvah")) != -1) {
		switch (c) {
		case 'f': break;
		case 'y': yes = true; break;
		case 'v': verbose = true; break;
		case 'a': all = true; break;
		default: usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc < 2) {
		usage();
	}
	static uint8_t data[65536];
	struct pie_i2c_msg msgs[PIE_I2C_MAX_MESSAGES];
	char err[160];
	int n = parse_transfer(argc - 1, argv + 1, all, msgs, PIE_I2C_MAX_MESSAGES, data, sizeof(data), err,
	    sizeof(err));
	if (n < 0) {
		fprintf(stderr, "Error: %s\n", err);
		usage();
	}
	struct pie_i2c_bus *bus = pie_i2c_open(argv[0]);
	if (bus == NULL) {
		fprintf(stderr, "Error: Could not open %s: %s\n", argv[0], strerror(errno));
		return 1;
	}
	if (!yes) {
		char what[160];
		snprintf(what, sizeof(what), "I will send %d message%s on %s.", n, n == 1 ? "" : "s", pie_i2c_name(bus));
		if (!confirm(what)) {
			fprintf(stderr, "Aborting on user request.\n");
			return 0;
		}
	}
	if (verbose) {
		for (int i = 0; i < n; i++) {
			printf("msg %d: addr 0x%02x, %s, len %u", i, msgs[i].addr, (msgs[i].flags & PIE_I2C_M_RD) ? "read" : "write",
			    msgs[i].len);
			if (!(msgs[i].flags & PIE_I2C_M_RD)) {
				printf(", buf");
				for (unsigned b = 0; b < msgs[i].len; b++) {
					printf(" 0x%02x", msgs[i].buf[b]);
				}
			}
			printf("\n");
		}
	}
	if (pie_i2c_transfer(bus, msgs, (unsigned)n) < 0) {
		fprintf(stderr, "Error: Sending messages failed: %s\n", strerror(errno));
		pie_i2c_close(bus);
		return 1;
	}
	for (int i = 0; i < n; i++) {
		if (!(msgs[i].flags & PIE_I2C_M_RD) || msgs[i].len == 0) {
			continue;
		}
		if (verbose) {
			printf("msg %d: ", i);
		}
		for (unsigned b = 0; b < msgs[i].len; b++) {
			printf("0x%02x%c", msgs[i].buf[b], b + 1 < msgs[i].len ? ' ' : '\n');
		}
	}
	pie_i2c_close(bus);
	return 0;
}
