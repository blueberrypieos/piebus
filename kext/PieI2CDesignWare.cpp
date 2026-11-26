/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * PieI2CDesignWare: the Raspberry Pi 5's I2C controllers, RP1's i2c0-6
 * (snps,designware-i2c), Synopsys DW_apb_i2c blocks as the RP1 and RP2040
 * datasheets describe them, clocked by RP1's clk_sys (200 MHz). As a
 * master: IC_CON (master, slave disabled, restarts allowed, standard or
 * fast speed), IC_TAR the address, IC_SS/FS_SCL_HCNT/LCNT the clock's high
 * and low counts, IC_DATA_CMD a byte to send or (CMD) one to read, with
 * RESTART before and STOP after it; IC_RAW_INTR_STAT's TX_ABRT (why in
 * IC_TX_ABRT_SOURCE: the address or a data byte unacknowledged, the
 * arbitration lost) and STOP_DET; IC_TXFLR and IC_RXFLR the FIFOs' levels
 * (their depths in IC_COMP_PARAM_1); IC_ENABLE, which IC_ENABLE_STATUS
 * follows. The target can change only while the block is disabled, so the
 * messages of a transaction to one address go with a repeated start
 * between them, and a change of address costs a stop. The block sends no
 * zero-length message: no SMBus quick command.
 */

#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

#include "PieBusFamily.h"

class PieI2CDesignWare : public PieI2CController
{
	OSDeclareDefaultStructors(PieI2CDesignWare);

	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;
	uint32_t fTxDepth, fRxDepth;

	uint32_t rd(unsigned off) { return fRegs[off / 4]; }
	void wr(unsigned off, uint32_t v) { fRegs[off / 4] = v; }
	bool enable(bool on, uint64_t deadline);
	IOReturn group(const PieI2CMessage *messages, unsigned count, const uint8_t *writes, uint8_t *reads,
	    uint64_t deadline);

protected:
	virtual bool hwStart(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn hwTransfer(const PieI2CMessage *messages, unsigned count, const uint8_t *writes,
	    uint8_t *reads, uint64_t deadline) APPLE_KEXT_OVERRIDE;
	virtual const char *hwDescription(void) APPLE_KEXT_OVERRIDE { return "Synopsys DesignWare I2C adapter"; }

public:
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(PieI2CDesignWare, PieI2CController);

enum {
	IC_CON = 0x00, IC_TAR = 0x04, IC_DATA_CMD = 0x10, IC_SS_SCL_HCNT = 0x14, IC_SS_SCL_LCNT = 0x18,
	IC_FS_SCL_HCNT = 0x1c, IC_FS_SCL_LCNT = 0x20, IC_INTR_MASK = 0x30, IC_RAW_INTR_STAT = 0x34,
	IC_CLR_INTR = 0x40, IC_CLR_TX_ABRT = 0x54, IC_CLR_STOP_DET = 0x60, IC_ENABLE = 0x6c, IC_STATUS = 0x70,
	IC_TXFLR = 0x74, IC_RXFLR = 0x78, IC_TX_ABRT_SOURCE = 0x80, IC_ENABLE_STATUS = 0x9c,
	IC_COMP_PARAM_1 = 0xf4, IC_COMP_TYPE = 0xfc,

	CON_MASTER = 1U << 0, CON_SPEED_SS = 1U << 1, CON_SPEED_FS = 2U << 1, CON_RESTART_EN = 1U << 5,
	CON_SLAVE_DISABLE = 1U << 6,
	CMD_READ = 1U << 8, CMD_STOP = 1U << 9, CMD_RESTART = 1U << 10,
	INTR_TX_ABRT = 1U << 6, INTR_STOP_DET = 1U << 9,
	ABRT_7B_ADDR_NOACK = 1U << 0, ABRT_TXDATA_NOACK = 1U << 3, ABRT_ARB_LOST = 1U << 12,
	COMP_TYPE = 0x44570140,
	CLK_HZ = 200000000,
	/* Linux's I2C_FUNC_I2C and I2C_FUNC_SMBUS_EMUL without the quick command. */
	FUNCTIONALITY = 0x00000001 | 0x0efe0008,
};

static uint32_t
ns_to_ticks(uint32_t ns)
{
	return (uint32_t)(((uint64_t)CLK_HZ * ns + 999999999) / 1000000000);
}

/*
 * The counts for the bus rate: SCL high for at least the I2C
 * specification's minimum (4.0 us at standard mode, 0.6 us fast, 0.26 us
 * fast-plus), the rest of the period low, less the node's rise and fall
 * times, which the block's counts do not see, but never below the low
 * minimum (4.7, 1.3, 0.5 us): a slower bus rather than one out of spec.
 */
bool
PieI2CDesignWare::hwStart(IOService *provider)
{
	fMap = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fMap == NULL || fMap->getLength() < 0x100) {
		return false;
	}
	fRegs = (volatile uint32_t *)fMap->getVirtualAddress();
	if (rd(IC_COMP_TYPE) != COMP_TYPE) {
		IOLog("PieI2CDesignWare: not a DW_apb_i2c (0x%08x)\n", rd(IC_COMP_TYPE));
		return false;
	}
	uint32_t param = rd(IC_COMP_PARAM_1);
	fTxDepth = ((param >> 16) & 0xff) + 1;
	fRxDepth = ((param >> 8) & 0xff) + 1;
	uint32_t rise = 120, fall = 120;
	OSData *d = OSDynamicCast(OSData, provider->getProperty("i2c-scl-rising-time-ns"));
	if (d != NULL && d->getLength() >= 4) {
		rise = OSReadBigInt32(d->getBytesNoCopy(), 0);
	}
	d = OSDynamicCast(OSData, provider->getProperty("i2c-scl-falling-time-ns"));
	if (d != NULL && d->getLength() >= 4) {
		fall = OSReadBigInt32(d->getBytesNoCopy(), 0);
	}
	bool fast = fFrequency > 100000;
	uint32_t highNs = fFrequency > 400000 ? 260 : fast ? 600 : 4000;
	uint32_t period = CLK_HZ / fFrequency;
	uint32_t lowNs = fFrequency > 400000 ? 500 : fast ? 1300 : 4700;
	uint32_t hcnt = ns_to_ticks(highNs) + 1;
	uint32_t used = hcnt + ns_to_ticks(rise) + ns_to_ticks(fall);
	uint32_t lcnt = period > used ? period - used : 0;
	lcnt = lcnt < ns_to_ticks(lowNs) ? ns_to_ticks(lowNs) : lcnt;
	wr(IC_ENABLE, 0);
	wr(IC_CON, CON_MASTER | CON_SLAVE_DISABLE | CON_RESTART_EN | (fast ? CON_SPEED_FS : CON_SPEED_SS));
	wr(fast ? IC_FS_SCL_HCNT : IC_SS_SCL_HCNT, hcnt);
	wr(fast ? IC_FS_SCL_LCNT : IC_SS_SCL_LCNT, lcnt);
	wr(IC_INTR_MASK, 0);
	(void)rd(IC_CLR_INTR);
	fFunctionality = FUNCTIONALITY;
	return true;
}

void
PieI2CDesignWare::free(void)
{
	OSSafeReleaseNULL(fMap);
	PieI2CController::free();
}

bool
PieI2CDesignWare::enable(bool on, uint64_t deadline)
{
	wr(IC_ENABLE, on ? 1 : 0);
	return PieBusWait([&]() { return (rd(IC_ENABLE_STATUS) & 1) == (on ? 1U : 0U); }, deadline);
}

/* Messages to one address: a repeated start between them, a stop after the last. */
IOReturn
PieI2CDesignWare::group(const PieI2CMessage *messages, unsigned count, const uint8_t *writes, uint8_t *reads,
    uint64_t deadline)
{
	if (!enable(false, deadline)) {
		return kIOReturnTimeout;
	}
	wr(IC_TAR, messages[0].addr);
	(void)rd(IC_CLR_INTR);
	if (!enable(true, deadline)) {
		return kIOReturnTimeout;
	}
	unsigned cmdMsg = 0;
	uint32_t cmdByte = 0, readMsgByte = 0, outstanding = 0;
	unsigned readMsg = 0;
	/* The next message that reads, from readMsg on, and where its bytes go. */
	auto nextRead = [&]() {
		while (readMsg < count && (!(messages[readMsg].flags & kPieI2CRead) || readMsgByte == messages[readMsg].len)) {
			if (messages[readMsg].flags & kPieI2CRead) {
				reads += messages[readMsg].len;
			}
			readMsg++;
			readMsgByte = 0;
		}
	};
	nextRead();
	uint32_t abort = 0;
	bool done = PieBusWait([&]() {
		uint32_t raw = rd(IC_RAW_INTR_STAT);
		if (raw & INTR_TX_ABRT) {
			abort = rd(IC_TX_ABRT_SOURCE) | 0x80000000U;
			return true;
		}
		/* Bytes in: as many as the commands asked for. */
		for (uint32_t n = rd(IC_RXFLR); n > 0 && readMsg < count; n--) {
			reads[readMsgByte++] = (uint8_t)rd(IC_DATA_CMD);
			outstanding--;
			nextRead();
		}
		/* Commands out: room in the TX FIFO, and reads no more than the RX FIFO holds. */
		while (cmdMsg < count) {
			const PieI2CMessage *msg = &messages[cmdMsg];
			bool read = msg->flags & kPieI2CRead;
			if (rd(IC_TXFLR) >= fTxDepth || (read && outstanding >= fRxDepth)) {
				break;
			}
			uint32_t cmd = read ? CMD_READ : writes[0];
			if (cmdByte == 0 && cmdMsg > 0) {
				cmd |= CMD_RESTART;
			}
			if (cmdByte + 1 == msg->len && cmdMsg + 1 == count) {
				cmd |= CMD_STOP;
			}
			wr(IC_DATA_CMD, cmd);
			if (read) {
				outstanding++;
			} else {
				writes++;
			}
			if (++cmdByte == msg->len) {
				cmdByte = 0;
				cmdMsg++;
			}
		}
		return cmdMsg == count && readMsg == count && (raw & INTR_STOP_DET) != 0;
	}, deadline);
	(void)rd(IC_CLR_STOP_DET);
	(void)rd(IC_CLR_TX_ABRT);
	IOReturn ret = kIOReturnSuccess;
	if (abort != 0) {
		ret = (abort & ABRT_7B_ADDR_NOACK) ? kIOReturnNoDevice : (abort & ABRT_TXDATA_NOACK) ? kIOReturnIOError :
		    (abort & ABRT_ARB_LOST) ? kIOReturnBusy : kIOReturnIOError;
		bool reads = false, ignore = true;
		for (unsigned i = 0; i < count; i++) {
			reads |= (messages[i].flags & kPieI2CRead) != 0;
			ignore &= (messages[i].flags & kPieI2CIgnoreNak) != 0;
		}
		if (ret == kIOReturnIOError && ignore && !reads) {
			ret = kIOReturnSuccess;
		}
	} else if (!done) {
		ret = kIOReturnTimeout;
	}
	enable(false, PieBusDeadline(10));
	return ret;
}

IOReturn
PieI2CDesignWare::hwTransfer(const PieI2CMessage *messages, unsigned count, const uint8_t *writes, uint8_t *reads,
    uint64_t deadline)
{
	for (unsigned i = 0; i < count; i++) {
		if (messages[i].flags & (kPieI2CTenBit | kPieI2CNoStart)) {
			return kIOReturnUnsupported;
		}
		if (messages[i].len == 0) {
			return kIOReturnUnsupported;
		}
	}
	IOReturn ret = kIOReturnSuccess;
	for (unsigned first = 0; first < count && ret == kIOReturnSuccess; ) {
		unsigned n = 1;
		while (first + n < count && messages[first + n].addr == messages[first].addr) {
			n++;
		}
		ret = group(&messages[first], n, writes, reads, deadline);
		for (unsigned i = first; i < first + n; i++) {
			if (messages[i].flags & kPieI2CRead) {
				reads += messages[i].len;
			} else {
				writes += messages[i].len;
			}
		}
		first += n;
	}
	return ret;
}
