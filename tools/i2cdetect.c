/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * i2cdetect: the chips that answer on an I2C bus, i2c-tools' table; its
 * options and output. On a bus without the SMBus quick command (the Pi
 * 5's), the automatic probe reads a byte at every address instead.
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
	    "Usage: i2cdetect [-y] [-a] [-q|-r] I2CBUS [FIRST LAST]\n"
	    "       i2cdetect -F I2CBUS\n"
	    "       i2cdetect -l\n"
	    "  I2CBUS is an integer or an I2C bus name (i2c-1)\n"
	    "  If provided, FIRST and LAST limit the probing range.\n");
	exit(1);
}

static int
list_one(const char *name, const char *description, void *ctx)
{
	(void)ctx;
	printf("%s\ti2c       \t%-32s\tI2C adapter\n", name, description);
	return 0;
}

static void
functionality(unsigned long f, const char *name)
{
	static const struct {
		unsigned long bit;
		const char *what;
	} list[] = {
		{ PIE_I2C_FUNC_I2C, "I2C" },
		{ PIE_I2C_FUNC_SMBUS_QUICK, "SMBus Quick Command" },
		{ PIE_I2C_FUNC_SMBUS_WRITE_BYTE, "SMBus Send Byte" },
		{ PIE_I2C_FUNC_SMBUS_READ_BYTE, "SMBus Receive Byte" },
		{ PIE_I2C_FUNC_SMBUS_WRITE_BYTE_DATA, "SMBus Write Byte" },
		{ PIE_I2C_FUNC_SMBUS_READ_BYTE_DATA, "SMBus Read Byte" },
		{ PIE_I2C_FUNC_SMBUS_WRITE_WORD_DATA, "SMBus Write Word" },
		{ PIE_I2C_FUNC_SMBUS_READ_WORD_DATA, "SMBus Read Word" },
		{ PIE_I2C_FUNC_SMBUS_PROC_CALL, "SMBus Process Call" },
		{ PIE_I2C_FUNC_SMBUS_WRITE_BLOCK_DATA, "SMBus Block Write" },
		{ PIE_I2C_FUNC_SMBUS_READ_BLOCK_DATA, "SMBus Block Read" },
		{ 0x00008000, "SMBus Block Process Call" },
		{ PIE_I2C_FUNC_SMBUS_PEC, "SMBus PEC" },
		{ PIE_I2C_FUNC_SMBUS_WRITE_I2C_BLOCK, "I2C Block Write" },
		{ PIE_I2C_FUNC_SMBUS_READ_I2C_BLOCK, "I2C Block Read" },
	};
	printf("Functionalities implemented by %s:\n", name);
	for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++) {
		printf("%-32s %s\n", list[i].what, (f & list[i].bit) ? "yes" : "no");
	}
}

int
main(int argc, char *argv[])
{
	enum { AUTO, QUICK, READ } mode = AUTO;
	bool yes = false, all = false, funcs = false, list = false;
	int c;
	while ((c = getopt(argc, argv, "yaqrFlh")) != -1) {
		switch (c) {
		case 'y': yes = true; break;
		case 'a': all = true; break;
		case 'q': mode = QUICK; break;
		case 'r': mode = READ; break;
		case 'F': funcs = true; break;
		case 'l': list = true; break;
		default: usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (list) {
		return pie_i2c_foreach(list_one, NULL) < 0 ? 1 : 0;
	}
	if (argc != 1 && argc != 3) {
		usage();
	}
	long first = all ? 0x00 : 0x08, last = all ? 0x7f : 0x77;
	if (argc == 3 && (!parse_number(argv[1], 0, 0x7f, &first) || !parse_number(argv[2], first, 0x7f, &last))) {
		fprintf(stderr, "Error: FIRST and LAST must be within 0x00-0x7f, FIRST not above LAST\n");
		return 1;
	}
	struct pie_i2c_bus *bus = pie_i2c_open(argv[0]);
	if (bus == NULL) {
		fprintf(stderr, "Error: Could not open %s: %s\n", argv[0], strerror(errno));
		return 1;
	}
	unsigned long f = 0;
	pie_i2c_functionality(bus, &f);
	if (funcs) {
		functionality(f, pie_i2c_name(bus));
		pie_i2c_close(bus);
		return 0;
	}
	if (mode == QUICK && !(f & PIE_I2C_FUNC_SMBUS_QUICK)) {
		fprintf(stderr, "Error: Can't use SMBus Quick Write command on this bus\n");
		return 1;
	}
	if (!yes) {
		char what[160];
		snprintf(what, sizeof(what), "I will probe %s.\nI will probe address range 0x%02lx-0x%02lx.",
		    pie_i2c_name(bus), first, last);
		if (!confirm(what)) {
			fprintf(stderr, "Aborting on user request.\n");
			return 0;
		}
	}
	printf("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f\n");
	for (long row = 0; row < 128; row += 16) {
		printf("%02lx: ", row);
		for (long a = row; a < row + 16; a++) {
			if (a < first || a > last) {
				printf("   ");
				continue;
			}
			bool read = mode == READ || (mode == AUTO && (!(f & PIE_I2C_FUNC_SMBUS_QUICK) ||
			    (a >= 0x30 && a <= 0x37) || (a >= 0x50 && a <= 0x5f)));
			int r = read ? pie_smbus_read_byte(bus, (uint16_t)a) : pie_smbus_quick(bus, (uint16_t)a, 0);
			if (r < 0 && errno != ENXIO && errno != EIO && errno != EAGAIN && errno != ETIMEDOUT) {
				fprintf(stderr, "\nError: %s at 0x%02lx: %s\n", pie_i2c_name(bus), a, strerror(errno));
				pie_i2c_close(bus);
				return 1;
			}
			if (r < 0) {
				printf("-- ");
			} else {
				printf("%02lx ", a);
			}
		}
		printf("\n");
		fflush(stdout);
	}
	pie_i2c_close(bus);
	return 0;
}
