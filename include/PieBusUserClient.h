/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
/*
 * <PieBusUserClient.h>: piebus's interface between piebus.kext and its
 * clients (libpiebus, <piebus.h>), by IOKit's conventions:
 *
 * - Each I2C bus is a PieI2CController service, each SPI controller a
 *   PieSPIController, registered with what does not change as properties:
 *   kPieI2CBusNameKey ("i2c-N", N the device tree's i2cN alias, as Linux
 *   numbers its buses), kPieI2CDescriptionKey, kPieI2CFunctionalityKey
 *   (Linux's I2C_FUNC_* bits), kPieI2CFrequencyKey; kPieSPIBusNumberKey
 *   (the spiN alias's N), kPieSPIModesKey (the PIE_SPI_* mode bits it
 *   takes) and kPieSPIDevicesKey: the chip selects with a "spidev" child in
 *   the device tree, the only ones a process may use, as on Linux (each a
 *   dictionary: kPieSPIDeviceNameKey "spidevB.C", kPieSPIChipSelectKey,
 *   kPieSPIMaxSpeedKey).
 *
 * - A process opens one (IOServiceOpen, type 0) if it is root or in the
 *   group the controller's personality names (I2CGroupID: i2c; SPIGroupID:
 *   spi); anyone else gets kIOReturnNotPrivileged. Nothing is held between
 *   calls: each transfer has the bus to itself while it runs.
 *
 * - Methods (IOConnectCallMethod; selectors below) take scalars and the
 *   structures here, each input starting with its version and size; data
 *   follows the descriptors in the same input, and what is read comes back
 *   as the output structure, in order. Up to kPieBusMaxData bytes each way.
 *
 * Errors: kIOReturnNoDevice, no acknowledgement of the address;
 * kIOReturnIOError, of a data byte (or a NACK the controller cannot place:
 * the Pi 4's); kIOReturnBusy, arbitration lost; kIOReturnTimeout;
 * kIOReturnUnsupported, what the controller cannot do (a zero-length
 * message on RP1's, a 10-bit address, a mode it does not have);
 * kIOReturnBadArgument, a malformed request.
 */

#ifndef _PIEBUS_H_
#define _PIEBUS_H_

#include <stdint.h>

#define kPieI2CControllerClass          "PieI2CController"
#define kPieI2CBusNameKey               "IOI2CBusName"
#define kPieI2CDescriptionKey           "IOI2CDescription"
#define kPieI2CFunctionalityKey         "IOI2CFunctionality"
#define kPieI2CFrequencyKey             "IOI2CFrequency"

#define kPieSPIControllerClass          "PieSPIController"
#define kPieSPIBusNumberKey             "IOSPIBusNumber"
#define kPieSPIModesKey                 "IOSPIModes"
#define kPieSPIDevicesKey               "IOSPIDevices"
#define kPieSPIDeviceNameKey            "Name"
#define kPieSPIChipSelectKey            "ChipSelect"
#define kPieSPIMaxSpeedKey              "MaxSpeed"

#define kPieBusABIVersion               1
#define kPieI2CMaxMessages              42      /* as Linux's I2C_RDWR_IOCTL_MAX_MSGS */
#define kPieSPIMaxTransfers             64
#define kPieBusMaxData                  65536   /* bytes each way in one call */

enum {
	kPieBusClient                   = 0,    /* IOServiceOpen's type, on either */
};

/* An I2C connection's methods. */
enum {
	kPieI2CTransfer                 = 0,    /* PieI2CTransferIn + write bytes -> read bytes */
	kPieI2CSetOptions               = 1,    /* scalars: timeout (ms, 0: the default), retries */
	kPieI2CMethodCount
};

/* An SPI connection's methods. */
enum {
	kPieSPISelect                   = 0,    /* scalar: chip select (a kPieSPIDevicesKey one); first */
	kPieSPITransfer                 = 1,    /* PieSPITransferIn + transmitted bytes -> received bytes */
	kPieSPIMethodCount
};

/* Message flags: Linux's I2C_M_* values. */
#define kPieI2CRead                     0x0001
#define kPieI2CTenBit                   0x0010
#define kPieI2CIgnoreNak                0x1000
#define kPieI2CNoStart                  0x4000

typedef struct {
	uint16_t addr;
	uint16_t flags;
	uint16_t len;
	uint16_t reserved;
} PieI2CMessage;

/*
 * The messages, one transaction: a repeated start between them where the
 * controller can (the address the same; the Pi 4's only before a read), a
 * stop after the last. Then the bytes of the writes, in order; the output
 * is the bytes of the reads, in order.
 */
typedef struct {
	uint32_t version;
	uint32_t size;                  /* the whole input, data included */
	uint32_t count;
	uint32_t reserved;
	PieI2CMessage messages[];
} PieI2CTransferIn;

/* Mode bits: Linux's SPI_* values. */
#define kPieSPICPHA                     0x0001
#define kPieSPICPOL                     0x0002
#define kPieSPICSHigh                   0x0004
#define kPieSPILSBFirst                 0x0008
#define kPieSPI3Wire                    0x0010
#define kPieSPILoop                     0x0020
#define kPieSPINoCS                     0x0040

/* Transfer flags. */
#define kPieSPITransmit                 0x01    /* bytes follow (else zeros go out) */
#define kPieSPIReceive                  0x02    /* bytes come back (else dropped) */

typedef struct {
	uint32_t len;
	uint32_t speedHz;               /* 0: the message's */
	uint16_t delayUsecs;            /* after it */
	uint8_t bitsPerWord;            /* 0: the message's */
	uint8_t csChange;               /* the chip select off and on again after it (not after the last) */
	uint8_t wordDelayUsecs;
	uint8_t flags;
	uint16_t reserved;
} PieSPITransfer;

/*
 * The transfers, one message: the chip select on for all of it. Then the
 * transmitted bytes of those that have them, in order; the output is the
 * received bytes of those that want them, in order.
 */
typedef struct {
	uint32_t version;
	uint32_t size;                  /* the whole input, data included */
	uint32_t mode;                  /* kPieSPI* mode bits */
	uint32_t speedHz;
	uint8_t bitsPerWord;
	uint8_t reserved[3];
	uint32_t count;
	PieSPITransfer transfers[];
} PieSPITransferIn;

#endif /* _PIEBUS_H_ */
