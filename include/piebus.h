/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
/*
 * <piebus.h>: I2C and SPI from user space on Blueberry Pie OS
 * (libpiebus), on piebus.kext's user clients (<PieBusUserClient.h>).
 * Buses have Linux's names: "i2c-1" (also "/dev/i2c-1" or "1"), "spidev0.0" (also
 * "/dev/spidev0.0"); there are no device nodes. Opening one needs root or
 * the group i2c (spi). Message flags and SPI mode bits are Linux's values,
 * so code written for i2c-dev's I2C_RDWR and spidev's SPI_IOC_MESSAGE
 * ports by renaming.
 *
 * Every function that can fail returns -1 (NULL for the opens) with errno
 * set: ENXIO, the address went unacknowledged; EIO, a data byte did (or a
 * NACK the controller cannot place); EAGAIN, arbitration lost; ETIMEDOUT;
 * EOPNOTSUPP, what the controller cannot do; EBADMSG, a PEC that did not
 * match; EACCES, not root or in the group; ENODEV, no such bus; EINVAL.
 * SMBus reads return the value read (0-255, 0-65535) or the length read.
 */

#ifndef _PIEBUS_LIB_H_
#define _PIEBUS_LIB_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* I2C */

#define PIE_I2C_M_RD            0x0001  /* read (else write) */
#define PIE_I2C_M_TEN           0x0010  /* 10-bit address (no Pi controller does them) */
#define PIE_I2C_M_IGNORE_NAK    0x1000  /* go on past a data byte's NACK (unsupported) */
#define PIE_I2C_M_NOSTART       0x4000  /* no (repeated) start before it (unsupported) */

/* Linux's I2C_FUNC_* bits, as pie_i2c_functionality gives them. */
#define PIE_I2C_FUNC_I2C                        0x00000001
#define PIE_I2C_FUNC_10BIT_ADDR                 0x00000002
#define PIE_I2C_FUNC_SMBUS_PEC                  0x00000008
#define PIE_I2C_FUNC_SMBUS_QUICK                0x00010000
#define PIE_I2C_FUNC_SMBUS_READ_BYTE            0x00020000
#define PIE_I2C_FUNC_SMBUS_WRITE_BYTE           0x00040000
#define PIE_I2C_FUNC_SMBUS_READ_BYTE_DATA       0x00080000
#define PIE_I2C_FUNC_SMBUS_WRITE_BYTE_DATA      0x00100000
#define PIE_I2C_FUNC_SMBUS_READ_WORD_DATA       0x00200000
#define PIE_I2C_FUNC_SMBUS_WRITE_WORD_DATA      0x00400000
#define PIE_I2C_FUNC_SMBUS_PROC_CALL            0x00800000
#define PIE_I2C_FUNC_SMBUS_READ_BLOCK_DATA      0x01000000
#define PIE_I2C_FUNC_SMBUS_WRITE_BLOCK_DATA     0x02000000
#define PIE_I2C_FUNC_SMBUS_READ_I2C_BLOCK       0x04000000
#define PIE_I2C_FUNC_SMBUS_WRITE_I2C_BLOCK      0x08000000

#define PIE_SMBUS_BLOCK_MAX     32
#define PIE_I2C_MAX_MESSAGES    42

struct pie_i2c_msg {
	uint16_t addr;
	uint16_t flags;
	uint16_t len;
	uint8_t *buf;
};

struct pie_i2c_bus;

struct pie_i2c_bus *pie_i2c_open(const char *name);
void pie_i2c_close(struct pie_i2c_bus *bus);
/* "i2c-N" */
const char *pie_i2c_name(struct pie_i2c_bus *bus);
/* Calls fn with each bus's name and its controller's description, in bus order; fn's nonzero stops. */
int pie_i2c_foreach(int (*fn)(const char *name, const char *description, void *ctx), void *ctx);
int pie_i2c_functionality(struct pie_i2c_bus *bus, unsigned long *funcs);
/* How long a transfer may take (0: the kext's default, 1 s), and how often it is retried after losing arbitration. */
int pie_i2c_set_timeout(struct pie_i2c_bus *bus, unsigned int ms);
int pie_i2c_set_retries(struct pie_i2c_bus *bus, unsigned int retries);
/* SMBus transfers with a packet error code (CRC-8) appended, and checked on reads (not the I2C block ones). */
int pie_i2c_set_pec(struct pie_i2c_bus *bus, int on);
/* One transaction: up to PIE_I2C_MAX_MESSAGES messages, a repeated start between them. */
int pie_i2c_transfer(struct pie_i2c_bus *bus, struct pie_i2c_msg *msgs, unsigned int count);

int pie_smbus_quick(struct pie_i2c_bus *bus, uint16_t addr, int read);
int pie_smbus_read_byte(struct pie_i2c_bus *bus, uint16_t addr);
int pie_smbus_write_byte(struct pie_i2c_bus *bus, uint16_t addr, uint8_t value);
int pie_smbus_read_byte_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command);
int pie_smbus_write_byte_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t value);
int pie_smbus_read_word_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command);
int pie_smbus_write_word_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint16_t value);
int pie_smbus_process_call(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint16_t value);
/* The device says how many: no Pi controller reads that way (EOPNOTSUPP). */
int pie_smbus_read_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t *values);
int pie_smbus_write_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t length,
    const uint8_t *values);
int pie_smbus_read_i2c_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t length,
    uint8_t *values);
int pie_smbus_write_i2c_block_data(struct pie_i2c_bus *bus, uint16_t addr, uint8_t command, uint8_t length,
    const uint8_t *values);

/* SMBus's CRC-8 (x^8 + x^2 + x + 1) of len bytes, continuing crc. */
uint8_t pie_smbus_pec(uint8_t crc, const uint8_t *p, size_t len);

/* SPI */

#define PIE_SPI_CPHA            0x0001
#define PIE_SPI_CPOL            0x0002
#define PIE_SPI_MODE_0          0
#define PIE_SPI_MODE_1          PIE_SPI_CPHA
#define PIE_SPI_MODE_2          PIE_SPI_CPOL
#define PIE_SPI_MODE_3          (PIE_SPI_CPOL | PIE_SPI_CPHA)
#define PIE_SPI_CS_HIGH         0x0004
#define PIE_SPI_LSB_FIRST       0x0008
#define PIE_SPI_3WIRE           0x0010  /* the Pi 4's: a transfer with no tx_buf reads on MOSI */
#define PIE_SPI_LOOP            0x0020  /* the Pi 5's: MOSI looped back to MISO inside the controller */
#define PIE_SPI_NO_CS           0x0040

#define PIE_SPI_MAX_TRANSFERS   64

/* As Linux's struct spi_ioc_transfer; a NULL tx_buf sends zeros, a NULL rx_buf drops what comes. */
struct pie_spi_transfer {
	const void *tx_buf;
	void *rx_buf;
	uint32_t len;
	uint32_t speed_hz;              /* 0: the device's */
	uint16_t delay_usecs;
	uint8_t bits_per_word;          /* 0: the device's (8: the only one for now) */
	uint8_t cs_change;
	uint8_t word_delay_usecs;
};

struct pie_spi_dev;

struct pie_spi_dev *pie_spi_open(const char *name);
void pie_spi_close(struct pie_spi_dev *dev);
/* "spidevB.C" */
const char *pie_spi_name(struct pie_spi_dev *dev);
/* Calls fn with each device's name and top speed, in bus order; fn's nonzero stops. */
int pie_spi_foreach(int (*fn)(const char *name, uint32_t max_speed_hz, void *ctx), void *ctx);
int pie_spi_set_mode(struct pie_spi_dev *dev, uint32_t mode);
int pie_spi_get_mode(struct pie_spi_dev *dev, uint32_t *mode);
int pie_spi_set_bits_per_word(struct pie_spi_dev *dev, uint8_t bits);
int pie_spi_get_bits_per_word(struct pie_spi_dev *dev, uint8_t *bits);
int pie_spi_set_max_speed_hz(struct pie_spi_dev *dev, uint32_t hz);
int pie_spi_get_max_speed_hz(struct pie_spi_dev *dev, uint32_t *hz);
/* One message: the chip select on for its transfers (up to PIE_SPI_MAX_TRANSFERS). */
int pie_spi_transfer(struct pie_spi_dev *dev, const struct pie_spi_transfer *xfers, unsigned int count);
int pie_spi_write(struct pie_spi_dev *dev, const void *buf, size_t len);
int pie_spi_read(struct pie_spi_dev *dev, void *buf, size_t len);
int pie_spi_write_then_read(struct pie_spi_dev *dev, const void *tx, size_t tx_len, void *rx, size_t rx_len);

#ifdef __cplusplus
}
#endif

#endif /* _PIEBUS_LIB_H_ */
