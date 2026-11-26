/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * SMBus transfers as I2C messages, the way the SMBus specification lays
 * them out (and Linux emulates them on plain I2C controllers): a command
 * byte written, then the data written or, after a repeated start, read;
 * words least significant byte first. With PEC on, a CRC-8 of every byte
 * on the wire, the address bytes (address << 1 | read) included, follows
 * the last write or is read after the last read and checked; not on I2C
 * block transfers, which are plain I2C (as Linux has it).
 */

#include <errno.h>
#include <string.h>

#include "internal.h"

/* wlen bytes written, then rlen read (either may be 0), with the PEC if it is on and pec allows it. */
static int
xfer_pec(struct pie_i2c_bus *bus, uint16_t addr, const uint8_t *wbuf, uint8_t wlen, uint8_t *rbuf, uint8_t rlen,
    bool allow_pec)
{
	uint8_t w[2 + PIE_SMBUS_BLOCK_MAX + 1], r[PIE_SMBUS_BLOCK_MAX + 2];
	struct pie_i2c_msg msgs[2];
	unsigned n = 0;
	if (bus == NULL || addr > 0x7f || wlen > sizeof(w) - 1 || rlen > sizeof(r) - 1) {
		errno = EINVAL;
		return -1;
	}
	bool pec = bus->pec && allow_pec;
	if (wlen > 0) {
		memcpy(w, wbuf, wlen);
	}
	if (pec && rlen == 0) {
		uint8_t a = (uint8_t)(addr << 1);
		w[wlen] = pie_smbus_pec(pie_smbus_pec(0, &a, 1), w, wlen);
	}
	if (wlen > 0) {
		msgs[n++] = (struct pie_i2c_msg){ addr, 0, (uint16_t)(wlen + (pec && rlen == 0)), w };
	}
	if (rlen > 0) {
		msgs[n++] = (struct pie_i2c_msg){ addr, PIE_I2C_M_RD, (uint16_t)(rlen + pec), r };
	}
	if (pie_i2c_transfer(bus, msgs, n) < 0) {
		return -1;
	}
	if (pec && rlen > 0) {
		uint8_t crc = 0, a = (uint8_t)(addr << 1);
		if (wlen > 0) {
			crc = pie_smbus_pec(pie_smbus_pec(crc, &a, 1), w, wlen);
		}
		a |= 1;
		crc = pie_smbus_pec(pie_smbus_pec(crc, &a, 1), r, rlen);
		if (crc != r[rlen]) {
			errno = EBADMSG;
			return -1;
		}
	}
	if (rlen > 0) {
		memcpy(rbuf, r, rlen);
	}
	return 0;
}

static int
xfer(struct pie_i2c_bus *bus, uint16_t addr, const uint8_t *wbuf, uint8_t wlen, uint8_t *rbuf, uint8_t rlen)
{
	return xfer_pec(bus, addr, wbuf, wlen, rbuf, rlen, true);
}

EXPORT int
pie_smbus_quick(struct pie_i2c_bus *bus, uint16_t addr, int read)
{
	struct pie_i2c_msg msg = { addr, read ? PIE_I2C_M_RD : 0, 0, NULL };
	return pie_i2c_transfer(bus, &msg, 1) < 0 ? -1 : 0;
}

EXPORT int
pie_smbus_read_byte(struct pie_i2c_bus *bus, uint16_t addr)
{
	uint8_t v;
	return xfer(bus, addr, NULL, 0, &v, 1) < 0 ? -1 : v;
}

EXPORT int
pie_smbus_write_byte(struct pie_i2c_bus *bus, uint16_t addr, uint8_t value)
{
	return xfer(bus, addr, &value, 1, NULL, 0);
}

EXPORT int
pie_smbus_read_byte_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command)
{
	uint8_t v;
	return xfer(bus, addr, &command, 1, &v, 1) < 0 ? -1 : v;
}

EXPORT int
pie_smbus_write_byte_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t value)
{
	uint8_t w[2] = { command, value };
	return xfer(bus, addr, w, 2, NULL, 0);
}

EXPORT int
pie_smbus_read_word_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command)
{
	uint8_t v[2];
	return xfer(bus, addr, &command, 1, v, 2) < 0 ? -1 : v[0] | v[1] << 8;
}

EXPORT int
pie_smbus_write_word_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint16_t value)
{
	uint8_t w[3] = { command, (uint8_t)value, (uint8_t)(value >> 8) };
	return xfer(bus, addr, w, 3, NULL, 0);
}

EXPORT int
pie_smbus_process_call(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint16_t value)
{
	uint8_t w[3] = { command, (uint8_t)value, (uint8_t)(value >> 8) }, v[2];
	return xfer(bus, addr, w, 3, v, 2) < 0 ? -1 : v[0] | v[1] << 8;
}

EXPORT int
pie_smbus_read_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t *values)
{
	(void)addr;
	(void)command;
	(void)values;
	errno = bus == NULL ? EINVAL : EOPNOTSUPP;
	return -1;
}

EXPORT int
pie_smbus_write_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t length,
    const uint8_t *values)
{
	uint8_t w[2 + PIE_SMBUS_BLOCK_MAX];
	if (length == 0 || length > PIE_SMBUS_BLOCK_MAX || values == NULL) {
		errno = EINVAL;
		return -1;
	}
	w[0] = command;
	w[1] = length;
	memcpy(w + 2, values, length);
	return xfer(bus, addr, w, (uint8_t)(length + 2), NULL, 0);
}

EXPORT int
pie_smbus_read_i2c_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t length,
    uint8_t *values)
{
	if (length == 0 || length > PIE_SMBUS_BLOCK_MAX || values == NULL) {
		errno = EINVAL;
		return -1;
	}
	return xfer_pec(bus, addr, &command, 1, values, length, false) < 0 ? -1 : length;
}

EXPORT int
pie_smbus_write_i2c_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t length,
    const uint8_t *values)
{
	uint8_t w[1 + PIE_SMBUS_BLOCK_MAX];
	if (length == 0 || length > PIE_SMBUS_BLOCK_MAX || values == NULL) {
		errno = EINVAL;
		return -1;
	}
	w[0] = command;
	memcpy(w + 1, values, length);
	return xfer_pec(bus, addr, w, (uint8_t)(length + 1), NULL, 0, false);
}
