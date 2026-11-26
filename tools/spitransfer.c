/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * spitransfer: one SPI message on a spidev device. The bytes given (hex,
 * "de ad" or "dead") go out and what comes back is printed in hex; -r N
 * reads N bytes, sending zeros. -R N sends N pseudo-random bytes and
 * checks that the same come back (with -l, the Pi 5's controller loops
 * MOSI back inside; else a wire from MOSI to MISO): exit 1 if they differ.
 * -p lists the devices.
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
	    "Usage: spitransfer [-D DEVICE] [-s HZ] [-m 0-3] [-H] [-L] [-l] [-3] [-N] [-v] HEX...\n"
	    "       spitransfer [options] -r N\n"
	    "       spitransfer [options] -R N\n"
	    "       spitransfer -p\n"
	    "  -D the device (default spidev0.0)  -s its clock (default its top speed)\n"
	    "  -m the SPI mode (CPOL, CPHA)  -H chip select high  -L least significant bit first\n"
	    "  -l loopback  -3 3-wire  -N no chip select  -v show what goes out\n");
	exit(2);
}

static int
list_one(const char *name, uint32_t hz, void *ctx)
{
	(void)ctx;
	printf("%s\t%u Hz\n", name, hz);
	return 0;
}

static int
hex_digit(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void
print_hex(const char *label, const uint8_t *p, size_t len)
{
	if (label != NULL) {
		printf("%s", label);
	}
	for (size_t i = 0; i < len; i++) {
		printf("%02x%c", p[i], i + 1 == len || i % 32 == 31 ? '\n' : ' ');
	}
}

int
main(int argc, char *argv[])
{
	const char *device = "spidev0.0";
	long hz = 0, mode = 0, readLen = -1, randomLen = -1;
	uint32_t flags = 0;
	bool verbose = false;
	int c;
	while ((c = getopt(argc, argv, "D:s:m:HLl3Nvr:R:ph")) != -1) {
		switch (c) {
		case 'D': device = optarg; break;
		case 's':
			if (!parse_number(optarg, 1, 200000000, &hz)) {
				usage();
			}
			break;
		case 'm':
			if (!parse_number(optarg, 0, 3, &mode)) {
				usage();
			}
			break;
		case 'H': flags |= PIE_SPI_CS_HIGH; break;
		case 'L': flags |= PIE_SPI_LSB_FIRST; break;
		case 'l': flags |= PIE_SPI_LOOP; break;
		case '3': flags |= PIE_SPI_3WIRE; break;
		case 'N': flags |= PIE_SPI_NO_CS; break;
		case 'v': verbose = true; break;
		case 'r':
			if (!parse_number(optarg, 1, 65536, &readLen)) {
				usage();
			}
			break;
		case 'R':
			if (!parse_number(optarg, 1, 65536, &randomLen)) {
				usage();
			}
			break;
		case 'p':
			return pie_spi_foreach(list_one, NULL) < 0 ? 1 : 0;
		default: usage();
		}
	}
	argc -= optind;
	argv += optind;
	static uint8_t tx[65536], rx[65536];
	size_t len = 0;
	if (readLen > 0 || randomLen > 0) {
		if (argc != 0 || (readLen > 0 && randomLen > 0)) {
			usage();
		}
		len = (size_t)(readLen > 0 ? readLen : randomLen);
		uint32_t x = 0x12345678u ^ (uint32_t)getpid();
		for (size_t i = 0; randomLen > 0 && i < len; i++) {
			x = x * 1103515245u + 12345u;
			tx[i] = (uint8_t)(x >> 16);
		}
	} else {
		for (int a = 0; a < argc; a++) {
			const char *p = argv[a];
			if (strncmp(p, "0x", 2) == 0) {
				p += 2;
			}
			size_t n = strlen(p);
			if (n == 0 || n % 2 != 0) {
				fprintf(stderr, "spitransfer: %s is not hex bytes\n", argv[a]);
				return 2;
			}
			for (size_t i = 0; i < n; i += 2) {
				int hi = hex_digit(p[i]), lo = hex_digit(p[i + 1]);
				if (hi < 0 || lo < 0 || len == sizeof(tx)) {
					fprintf(stderr, "spitransfer: %s is not hex bytes\n", argv[a]);
					return 2;
				}
				tx[len++] = (uint8_t)(hi << 4 | lo);
			}
		}
		if (len == 0) {
			usage();
		}
	}
	struct pie_spi_dev *dev = pie_spi_open(device);
	if (dev == NULL) {
		fprintf(stderr, "spitransfer: %s: %s\n", device, strerror(errno));
		return 1;
	}
	if (pie_spi_set_mode(dev, (uint32_t)mode | flags) < 0 || (hz > 0 && pie_spi_set_max_speed_hz(dev, (uint32_t)hz) < 0)) {
		fprintf(stderr, "spitransfer: %s: that mode or speed: %s\n", device, strerror(errno));
		pie_spi_close(dev);
		return 1;
	}
	struct pie_spi_transfer t = {
		.tx_buf = readLen > 0 ? NULL : tx,
		.rx_buf = rx,
		.len = (uint32_t)len,
	};
	if (verbose && readLen < 0) {
		print_hex("out: ", tx, len);
	}
	if (pie_spi_transfer(dev, &t, 1) < 0) {
		fprintf(stderr, "spitransfer: %s: %s\n", device, strerror(errno));
		pie_spi_close(dev);
		return 1;
	}
	pie_spi_close(dev);
	if (randomLen > 0) {
		for (size_t i = 0; i < len; i++) {
			if (rx[i] != tx[i]) {
				fprintf(stderr, "spitransfer: byte %zu of %zu: sent 0x%02x, got 0x%02x\n", i, len, tx[i], rx[i]);
				return 1;
			}
		}
		printf("%zu bytes echoed\n", len);
		return 0;
	}
	print_hex(verbose ? "in:  " : NULL, rx, len);
	return 0;
}
