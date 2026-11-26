/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * PieSPIBCM2835: the Raspberry Pi 4's SPI controllers (spi0, spi3-6,
 * brcm,bcm2835-spi), as the BCM2711 peripherals datasheet describes them:
 * CS (the clock's phase CPHA and polarity CPOL, CLEAR_TX and CLEAR_RX,
 * TA transfer active, REN reading in bidirectional (3-wire) mode, DONE,
 * RXD data in the RX FIFO, TXD room in the TX FIFO), FIFO (64 bytes each
 * way), CLK the core clock's divider (even; 0: 65536). Each byte sent
 * brings one back. The BCM2712 has one too, spi10, wired to the Pi 5's
 * bootloader EEPROM: it is left alone.
 *
 * With DMA (spi0's dmas: DREQ 6 TX, 7 RX, through PIEDMA.kext), a
 * transfer of 96 bytes or more goes by DMA but for its first (length mod
 * 4) bytes, sent first by programmed I/O: with DMAEN the FIFO takes and
 * gives 32-bit words, DLEN (at most 65532) the transfer's bytes. Not in
 * 3-wire mode.
 */

#include <IOKit/IOLib.h>

#include <pie/PIEDMAKernel.h>

#include "PieBusFamily.h"

class PieSPIBCM2835 : public PieSPIController
{
	OSDeclareDefaultStructors(PieSPIBCM2835);

	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;
	uint32_t fCore;

	uint32_t rd(unsigned off) { return fRegs[off / 4]; }
	void wr(unsigned off, uint32_t v) { fRegs[off / 4] = v; }

protected:
	virtual bool hwStart(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn hwTransfer(uint32_t mode, uint32_t hz, const uint8_t *tx, uint8_t *rx, uint32_t len,
	    uint64_t deadline) APPLE_KEXT_OVERRIDE;

private:
	uint32_t setUp(uint32_t mode, uint32_t hz, bool receiveOnly);
	IOReturn pio(uint32_t cs, const uint8_t *tx, uint8_t *rx, uint32_t len, uint64_t deadline);

public:
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(PieSPIBCM2835, PieSPIController);

enum {
	CS = 0x00, FIFO = 0x04, CLK = 0x08, DLEN = 0x0c,
	CS_CPHA = 1U << 2, CS_CPOL = 1U << 3, CS_CLEAR = 3U << 4, CS_TA = 1U << 7, CS_DMAEN = 1U << 8,
	CS_REN = 1U << 12, CS_DONE = 1U << 16, CS_RXD = 1U << 17, CS_TXD = 1U << 18,
	FIFO_DEPTH = 64,
	DMA_MIN = 96, DMA_MAX = 65532,
};

bool
PieSPIBCM2835::hwStart(IOService *provider)
{
	if (PieBusBoardIs("brcm,bcm2712")) {
		IOLog("PieSPIBCM2835: the Pi 5's bootloader EEPROM SPI: not published\n");
		return false;
	}
	fMap = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fMap == NULL || fMap->getLength() < 0x10) {
		return false;
	}
	fRegs = (volatile uint32_t *)fMap->getVirtualAddress();
	fCore = PieBusCoreClock();
	wr(CS, CS_CLEAR);
	fMinHz = (fCore + 65535) / 65536;
	fModes = kPieSPICPHA | kPieSPICPOL | kPieSPI3Wire;
	setUpDMA(provider, FIFO, 4, 1);
	return true;
}

void
PieSPIBCM2835::free(void)
{
	OSSafeReleaseNULL(fMap);
	PieSPIController::free();
}

/* The clock and the mode; the CS bits that say them. */
uint32_t
PieSPIBCM2835::setUp(uint32_t mode, uint32_t hz, bool receiveOnly)
{
	uint32_t div = (fCore + hz - 1) / hz;
	div = (div + 1) & ~1U;
	div = div < 2 ? 2 : div > 65534 ? 0 : div;
	wr(CLK, div);
	return ((mode & kPieSPICPHA) ? CS_CPHA : 0) | ((mode & kPieSPICPOL) ? CS_CPOL : 0) |
	       ((mode & kPieSPI3Wire) && receiveOnly ? CS_REN : 0);
}

IOReturn
PieSPIBCM2835::pio(uint32_t cs, const uint8_t *tx, uint8_t *rx, uint32_t len, uint64_t deadline)
{
	wr(CS, cs | CS_CLEAR);
	wr(CS, cs | CS_TA);
	uint32_t sent = 0, got = 0;
	bool ok = PieBusWait([&]() {
		while (got < len && (rd(CS) & CS_RXD)) {
			uint8_t b = (uint8_t)rd(FIFO);
			if (rx != NULL) {
				rx[got] = b;
			}
			got++;
		}
		while (sent < len && sent - got < FIFO_DEPTH - 4 && (rd(CS) & CS_TXD)) {
			wr(FIFO, tx != NULL ? tx[sent] : 0);
			sent++;
		}
		return got == len && (rd(CS) & CS_DONE);
	}, deadline);
	wr(CS, cs | CS_CLEAR);
	return ok ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn
PieSPIBCM2835::hwTransfer(uint32_t mode, uint32_t hz, const uint8_t *tx, uint8_t *rx, uint32_t len, uint64_t deadline)
{
	if (fDMABroken || PIEDMAIsQuarantined(getProvider(), kPIEDMAPeripheralQuarantineKey)) { return kIOReturnNotResponding; }
	uint32_t cs = setUp(mode, hz, tx == NULL);
	uint32_t head = len & 3, body = len - head;
	if (fDMAMax == 0 || (mode & kPieSPI3Wire) || body < DMA_MIN || body > DMA_MAX || body > fDMAMax) {
		return pio(cs, tx, rx, len, deadline);
	}
	IOReturn ret = head != 0 ? pio(cs, tx, rx, head, deadline) : kIOReturnSuccess;
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	wr(CS, cs | CS_CLEAR);
	wr(DLEN, body);
	ret = dmaTransfer(tx != NULL ? tx + head : NULL, rx != NULL ? rx + head : NULL, body, deadline, ^{
		wr(CS, cs | CS_TA | CS_DMAEN);
	});
	wr(CS, cs | CS_CLEAR);
	wr(DLEN, 0);
	return ret == kIOReturnUnsupported ? pio(cs, tx != NULL ? tx + head : NULL, rx != NULL ? rx + head : NULL, body,
	    deadline) : ret;
}
