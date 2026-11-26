/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * i2cget: read from a chip's register, i2c-tools' options and output:
 * MODE b (a byte, the default), w (a word), c (write the data address,
 * then read a byte), i (an I2C block of LENGTH bytes, 32 by default); p
 * after it adds a PEC. Without a data address, a byte is received. SMBus
 * block reads (s) the Pi's controllers cannot do.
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
	    "Usage: i2cget [-f] [-y] [-a] I2CBUS CHIP-ADDRESS [DATA-ADDRESS [MODE [LENGTH]]]\n"
	    "  I2CBUS is an integer or an I2C bus name (i2c-1)\n"
	    "  ADDRESS is an integer (0x08 - 0x77, or 0x00 - 0x7f if -a is given)\n"
	    "  MODE is one of:\n"
	    "    b (read byte data, default)\n"
	    "    w (read word data)\n"
	    "    c (write byte/read byte)\n"
	    "    i (read I2C block data)\n"
	    "    Append p for SMBus PEC\n"
	    "  LENGTH is the I2C block length (1-32, default 32)\n");
	exit(1);
}

int
main(int argc, char *argv[])
{
	bool yes = false, all = false;
	int c;
	while ((c = getopt(argc, argv, "fyah")) != -1) {
		switch (c) {
		case 'f': break;        /* no kernel driver holds a chip: nothing to force */
		case 'y': yes = true; break;
		case 'a': all = true; break;
		default: usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc < 2 || argc > 5) {
		usage();
	}
	uint16_t addr;
	long reg = -1, length = 32;
	char mode = argc > 2 ? 'b' : 'r';
	bool pec = false;
	if (!parse_address("i2cget", argv[1], all, &addr)) {
		return 1;
	}
	if (argc > 2 && !parse_number(argv[2], 0, 0xff, &reg)) {
		fprintf(stderr, "Error: Data address invalid!\n");
		return 1;
	}
	if (argc > 3) {
		mode = argv[3][0];
		pec = mode != '\0' && argv[3][1] == 'p';
		if (mode == '\0' || strchr("bwci", mode) == NULL ||
		    (argv[3][1] != '\0' && (argv[3][1] != 'p' || argv[3][2] != '\0'))) {
			fprintf(stderr, "Error: Invalid mode!\n");
			usage();
		}
		if (mode == 'i' && pec) {
			fprintf(stderr, "Error: PEC not supported for I2C block reads!\n");
			return 1;
		}
	}
	if (argc > 4 && (mode != 'i' || !parse_number(argv[4], 1, 32, &length))) {
		fprintf(stderr, "Error: Length invalid!\n");
		return 1;
	}
	struct pie_i2c_bus *bus = pie_i2c_open(argv[0]);
	if (bus == NULL) {
		fprintf(stderr, "Error: Could not open %s: %s\n", argv[0], strerror(errno));
		return 1;
	}
	if (!yes) {
		char what[160];
		snprintf(what, sizeof(what), "I will read from %s, chip address 0x%02x%s.", pie_i2c_name(bus), addr,
		    reg >= 0 ? ", at a data address" : "");
		if (!confirm(what)) {
			fprintf(stderr, "Aborting on user request.\n");
			return 0;
		}
	}
	pie_i2c_set_pec(bus, pec);
	int r;
	uint8_t block[32];
	switch (mode) {
	case 'r':
		r = pie_smbus_read_byte(bus, addr);
		break;
	case 'c':
		r = pie_smbus_write_byte(bus, addr, (uint8_t)reg);
		if (r >= 0) {
			r = pie_smbus_read_byte(bus, addr);
		}
		break;
	case 'w':
		r = pie_smbus_read_word_data(bus, addr, (uint8_t)reg);
		break;
	case 'i':
		r = pie_smbus_read_i2c_block_data(bus, addr, (uint8_t)reg, (uint8_t)length, block);
		break;
	default:
		r = pie_smbus_read_byte_data(bus, addr, (uint8_t)reg);
		break;
	}
	if (r < 0) {
		fprintf(stderr, "Error: Read failed: %s\n", strerror(errno));
		pie_i2c_close(bus);
		return 2;
	}
	if (mode == 'i') {
		for (int i = 0; i < r; i++) {
			printf("0x%02x%c", block[i], i + 1 < r ? ' ' : '\n');
		}
	} else if (mode == 'w') {
		printf("0x%04x\n", r);
	} else {
		printf("0x%02x\n", r);
	}
	pie_i2c_close(bus);
	return 0;
}
