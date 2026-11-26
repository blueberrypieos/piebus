/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * PieI2CBCM2835: the Raspberry Pi 4's I2C controllers (the BSC,
 * brcm,bcm2711-i2c), as the BCM2711 peripherals datasheet describes them:
 * control C (I2CEN, ST to start, CLEAR the FIFO, READ), status S (TA
 * active, DONE, TXD room in the FIFO, RXD data in it, ERR no
 * acknowledgement, CLKT clock stretch timeout; DONE, ERR and CLKT written
 * 1 to clear), DLEN bytes, A the slave address, a 16-byte FIFO, DIV the
 * core clock's divider to SCL (even), DEL the falling and rising edge
 * delays (at most half of DIV), CLKT the stretch timeout (0: none).
 *
 * A message is DLEN bytes to or from address A between a start and a
 * stop. A write followed by a read gets a repeated start instead of the
 * stop, as the BSC allows: the read is started once the write is under
 * way (TA) and all its bytes are in the FIFO, before it is DONE; the
 * read's DONE then ends both. ERR does not say which byte went
 * unacknowledged: it is the address's (kIOReturnNoDevice) when DLEN, which
 * reads back what is left to send, says nothing of the message went, else
 * a data byte's (kIOReturnIOError). After ERR the BSC still sends the
 * stop, then sets DONE. A message that is not a repeated start begins
 * only once TA is clear. A message that runs past its deadline is still
 * fed or drained while DLEN keeps falling, giving up after 35 ms without
 * progress; one that completes that way succeeds. No 10-bit addresses.
 */

#include <IOKit/IOLib.h>

#include "PieBusFamily.h"

enum {
	C = 0x00, S = 0x04, DLEN = 0x08, A = 0x0c, FIFO = 0x10, DIV = 0x14, DEL = 0x18, CLKT = 0x1c,
	C_READ = 1U << 0, C_CLEAR = 3U << 4, C_ST = 1U << 7, C_I2CEN = 1U << 15,
	S_TA = 1U << 0, S_DONE = 1U << 1, S_TXD = 1U << 4, S_RXD = 1U << 5, S_ERR = 1U << 8, S_CLKT = 1U << 9,
	FIFO_DEPTH = 16,
	/* Linux's I2C_FUNC_I2C and I2C_FUNC_SMBUS_EMUL: every SMBus transfer but block reads. */
	FUNCTIONALITY = 0x00000001 | 0x0eff0008,
};

class PieI2CBCM2835 : public PieI2CController
{
	OSDeclareDefaultStructors(PieI2CBCM2835);

	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;

	uint32_t rd(unsigned off) { return fRegs[off / 4]; }
	void wr(unsigned off, uint32_t v) { fRegs[off / 4] = v; }
	bool fReading;

	/* Polls done until it is true; false after 35 ms in which DLEN did not change. */
	template <typename F>
	bool
	whileMoving(F done)
	{
		uint32_t last = rd(DLEN) & 0xffff;
		for (;;) {
			bool moved = false;
			bool ok = PieBusWait([&]() {
				if (done()) {
					return true;
				}
				uint32_t now = rd(DLEN) & 0xffff;
				if (now != last) {
					last = now;
					moved = true;
					return true;
				}
				return false;
			}, PieBusDeadline(35));
			if (!ok) {
				return false;
			}
			if (!moved) {
				return true;
			}
		}
	}
	bool settle(void);
	IOReturn message(const PieI2CMessage *m, const PieI2CMessage *next, const uint8_t *w, uint8_t *r,
	    uint64_t deadline, bool started);

protected:
	virtual bool hwStart(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn hwTransfer(const PieI2CMessage *messages, unsigned count, const uint8_t *writes,
	    uint8_t *reads, uint64_t deadline) APPLE_KEXT_OVERRIDE;
	virtual const char *hwDescription(void) APPLE_KEXT_OVERRIDE { return "bcm2835 BSC"; }

public:
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(PieI2CBCM2835, PieI2CController);

bool
PieI2CBCM2835::hwStart(IOService *provider)
{
	fMap = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fMap == NULL || fMap->getLength() < 0x20) {
		return false;
	}
	fRegs = (volatile uint32_t *)fMap->getVirtualAddress();
	uint32_t core = PieBusCoreClock();
	uint32_t div = (core + fFrequency - 1) / fFrequency;
	div = (div + 1) & ~1U;
	div = div < 2 ? 2 : div > 0xfffe ? 0xfffe : div;
	uint32_t fedl = div / 16 > 1 ? div / 16 : 1, redl = div / 4 > 1 ? div / 4 : 1;
	wr(C, 0);
	wr(DIV, div);
	wr(DEL, fedl << 16 | redl);
	wr(CLKT, 0);
	wr(S, S_DONE | S_ERR | S_CLKT);
	fFrequency = core / div;
	fFunctionality = FUNCTIONALITY;
	return true;
}

void
PieI2CBCM2835::free(void)
{
	OSSafeReleaseNULL(fMap);
	PieI2CController::free();
}

/*
 * Waits for TA to clear while DLEN keeps falling, draining the receive
 * FIFO when the message is a read. If TA is still set, clears the FIFO
 * with the engine enabled and waits again. The status is cleared either
 * way. False: TA is still set.
 */
bool
PieI2CBCM2835::settle(void)
{
	auto idle = [&]() {
		while (fReading && (rd(S) & S_RXD)) {
			(void)rd(FIFO);
		}
		return (rd(S) & S_TA) == 0;
	};
	bool ok = whileMoving(idle);
	if (!ok) {
		wr(C, C_I2CEN | C_CLEAR);
		ok = whileMoving(idle);
	}
	wr(S, S_DONE | S_ERR | S_CLKT);
	return ok;
}

/*
 * One message. started: the previous write already started it (a
 * repeated start). Starts the next, a read, the same way when it can.
 */
IOReturn
PieI2CBCM2835::message(const PieI2CMessage *m, const PieI2CMessage *next, const uint8_t *w, uint8_t *r,
    uint64_t deadline, bool started)
{
	bool read = m->flags & kPieI2CRead;
	uint32_t sent = 0, got = 0;
	if (!started) {
		if (!settle() || PieBusExpired(deadline)) {
			return kIOReturnTimeout;
		}
		fReading = read;
		wr(C, C_CLEAR);
		wr(S, S_DONE | S_ERR | S_CLKT);
		wr(A, m->addr);
		wr(DLEN, m->len);
		for (; !read && sent < m->len && sent < FIFO_DEPTH; sent++) {
			wr(FIFO, w[sent]);
		}
		wr(C, C_I2CEN | C_ST | (read ? C_READ : 0));
	}
	bool chained = false;
	uint32_t status = 0;
	bool ok = PieBusWait([&]() {
		status = rd(S);
		if (status & (S_ERR | S_CLKT)) {
			return true;
		}
		while (!read && sent < m->len && (rd(S) & S_TXD)) {
			wr(FIFO, w[sent++]);
		}
		while (read && got < m->len && (rd(S) & S_RXD)) {
			r[got++] = (uint8_t)rd(FIFO);
		}
		if (!read && !chained && next != NULL && sent == m->len && (status & S_TA) && !(status & S_DONE)) {
			/* The repeated start: the read queued while the write runs. */
			wr(S, S_DONE);
			wr(A, next->addr);
			wr(DLEN, next->len);
			wr(C, C_I2CEN | C_ST | C_READ);
			fReading = true;
			chained = true;
		}
		return chained || ((status & S_DONE) != 0 && (read ? got == m->len : sent == m->len));
	}, deadline);
	if (chained) {
		return kIOReturnStillOpen;
	}
	if (!ok && !(status & (S_ERR | S_CLKT)) && (rd(S) & S_TA)) {
		/* Past the deadline, the message is still fed or drained while it moves. */
		whileMoving([&]() {
			status = rd(S);
			if (status & (S_ERR | S_CLKT)) {
				return true;
			}
			while (!read && sent < m->len && (rd(S) & S_TXD)) {
				wr(FIFO, w[sent++]);
			}
			while (read && got < m->len && (rd(S) & S_RXD)) {
				r[got++] = (uint8_t)rd(FIFO);
			}
			return (status & S_TA) == 0;
		});
	}
	while (read && got < m->len && (rd(S) & S_RXD)) {
		r[got++] = (uint8_t)rd(FIFO);
	}
	status = rd(S);
	if (!ok && (status & (S_DONE | S_ERR | S_CLKT)) == S_DONE && (read ? got == m->len : sent == m->len)) {
		ok = true;
	}
	IOReturn ret = kIOReturnSuccess;
	if (status & S_CLKT) {
		ret = kIOReturnTimeout;
	} else if ((status & S_ERR) && (read || !(m->flags & kPieI2CIgnoreNak))) {
		ret = (rd(DLEN) & 0xffff) == m->len ? kIOReturnNoDevice : kIOReturnIOError;
	} else if (!ok) {
		ret = kIOReturnTimeout;
	}
	if (ret != kIOReturnSuccess) {
		settle();
		wr(C, C_CLEAR);
		wr(S, S_DONE | S_ERR | S_CLKT);
		return ret;
	}
	wr(S, S_DONE | S_ERR);
	return kIOReturnSuccess;
}

IOReturn
PieI2CBCM2835::hwTransfer(const PieI2CMessage *messages, unsigned count, const uint8_t *writes, uint8_t *reads,
    uint64_t deadline)
{
	for (unsigned i = 0; i < count; i++) {
		if (messages[i].flags & (kPieI2CTenBit | kPieI2CNoStart)) {
			return kIOReturnUnsupported;
		}
	}
	IOReturn ret = kIOReturnSuccess;
	bool started = false;
	for (unsigned i = 0; i < count && ret == kIOReturnSuccess; i++) {
		const PieI2CMessage *m = &messages[i];
		const PieI2CMessage *next = i + 1 < count && (messages[i + 1].flags & kPieI2CRead) ? &messages[i + 1] : NULL;
		ret = message(m, next, writes, reads, deadline, started);
		if (m->flags & kPieI2CRead) {
			reads += m->len;
		} else {
			writes += m->len;
		}
		started = ret == kIOReturnStillOpen;
		if (started) {
			ret = kIOReturnSuccess;
		}
	}
	wr(C, 0);
	return ret;
}
