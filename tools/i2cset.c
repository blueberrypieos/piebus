/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * i2cset: write to a chip's register, i2c-tools' options: MODE c (the
 * data address alone, as a byte), b (a byte, the default), w (a word), s
 * (an SMBus block: the values), i (an I2C block: the values); p after it
 * adds a PEC. -m MASK keeps the register's other bits (it is read first),
 * -r reads it back and says whether it matches.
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
	    "Usage: i2cset [-f] [-y] [-m MASK] [-r] [-a] I2CBUS CHIP-ADDRESS DATA-ADDRESS [VALUE] ... [MODE]\n"
	    "  I2CBUS is an integer or an I2C bus name (i2c-1)\n"
	    "  ADDRESS is an integer (0x08 - 0x77, or 0x00 - 0x7f if -a is given)\n"
	    "  MODE is one of:\n"
	    "    c (byte, no value)\n"
	    "    b (byte data, default)\n"
	    "    w (word data)\n"
	    "    i (I2C block data)\n"
	    "    s (SMBus block data)\n"
	    "    Append p for SMBus PEC\n");
	exit(1);
}

static bool
is_mode(const char *s)
{
	return s[0] != '\0' && strchr("cbwis", s[0]) != NULL && (s[1] == '\0' || (s[1] == 'p' && s[2] == '\0'));
}

int
main(int argc, char *argv[])
{
	bool yes = false, all = false, readback = false;
	long mask = -1;
	int c;
	while ((c = getopt(argc, argv, "fym:rah")) != -1) {
		switch (c) {
		case 'f': break;
		case 'y': yes = true; break;
		case 'm':
			if (!parse_number(optarg, 0, 0xffff, &mask)) {
				fprintf(stderr, "Error: Data value mask invalid!\n");
				return 1;
			}
			break;
		case 'r': readback = true; break;
		case 'a': all = true; break;
		default: usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc < 3) {
		usage();
	}
	uint16_t addr;
	long reg;
	if (!parse_address("i2cset", argv[1], all, &addr)) {
		return 1;
	}
	if (!parse_number(argv[2], 0, 0xff, &reg)) {
		fprintf(stderr, "Error: Data address invalid!\n");
		return 1;
	}
	int nvalues = argc - 3;
	char mode = 'b';
	bool pec = false;
	if (nvalues > 0 && is_mode(argv[argc - 1])) {
		mode = argv[argc - 1][0];
		pec = argv[argc - 1][1] == 'p';
		nvalues--;
	} else if (nvalues == 0) {
		mode = 'c';
	}
	if ((mode == 'c' && nvalues != 0) || ((mode == 'b' || mode == 'w') && nvalues != 1) ||
	    ((mode == 's' || mode == 'i') && (nvalues < 1 || nvalues > PIE_SMBUS_BLOCK_MAX))) {
		fprintf(stderr, "Error: Wrong number of values for mode %c\n", mode);
		usage();
	}
	if (mode == 'i' && pec) {
		fprintf(stderr, "Error: PEC not supported for I2C block writes!\n");
		return 1;
	}
	if (mask >= 0 && mode != 'b' && mode != 'w') {
		fprintf(stderr, "Error: A mask needs mode b or w\n");
		return 1;
	}
	long value = 0;
	uint8_t block[PIE_SMBUS_BLOCK_MAX];
	for (int i = 0; i < nvalues; i++) {
		long v;
		if (!parse_number(argv[3 + i], 0, mode == 'w' ? 0xffff : 0xff, &v)) {
			fprintf(stderr, "Error: Data value invalid!\n");
			return 1;
		}
		block[i] = (uint8_t)v;
		value = v;
	}
	struct pie_i2c_bus *bus = pie_i2c_open(argv[0]);
	if (bus == NULL) {
		fprintf(stderr, "Error: Could not open %s: %s\n", argv[0], strerror(errno));
		return 1;
	}
	if (!yes) {
		char what[160];
		snprintf(what, sizeof(what), "I will write to %s, chip address 0x%02x, data address 0x%02lx.",
		    pie_i2c_name(bus), addr, reg);
		if (!confirm(what)) {
			fprintf(stderr, "Aborting on user request.\n");
			return 0;
		}
	}
	pie_i2c_set_pec(bus, pec);
	if (mask >= 0) {
		int old = mode == 'w' ? pie_smbus_read_word_data(bus, addr, (uint8_t)reg) :
		    pie_smbus_read_byte_data(bus, addr, (uint8_t)reg);
		if (old < 0) {
			fprintf(stderr, "Error: Failed to read old value: %s\n", strerror(errno));
			pie_i2c_close(bus);
			return 1;
		}
		value = (value & mask) | (old & ~mask);
	}
	int r;
	switch (mode) {
	case 'c':
		r = pie_smbus_write_byte(bus, addr, (uint8_t)reg);
		break;
	case 'w':
		r = pie_smbus_write_word_data(bus, addr, (uint8_t)reg, (uint16_t)value);
		break;
	case 's':
		r = pie_smbus_write_block_data(bus, addr, (uint8_t)reg, (uint8_t)nvalues, block);
		break;
	case 'i':
		r = pie_smbus_write_i2c_block_data(bus, addr, (uint8_t)reg, (uint8_t)nvalues, block);
		break;
	default:
		r = pie_smbus_write_byte_data(bus, addr, (uint8_t)reg, (uint8_t)value);
		break;
	}
	if (r < 0) {
		fprintf(stderr, "Error: Write failed: %s\n", strerror(errno));
		pie_i2c_close(bus);
		return 1;
	}
	if (readback && (mode == 'b' || mode == 'w')) {
		int now = mode == 'w' ? pie_smbus_read_word_data(bus, addr, (uint8_t)reg) :
		    pie_smbus_read_byte_data(bus, addr, (uint8_t)reg);
		if (now < 0) {
			fprintf(stderr, "Warning - readback failed: %s\n", strerror(errno));
		} else if (now != value) {
			fprintf(stderr, "Warning - data mismatch - wrote 0x%0*lx, read back 0x%0*x\n", mode == 'w' ? 4 : 2,
			    value, mode == 'w' ? 4 : 2, now);
		} else {
			fprintf(stderr, "Value 0x%0*lx written, readback matched\n", mode == 'w' ? 4 : 2, value);
		}
	}
	pie_i2c_close(bus);
	return 0;
}
