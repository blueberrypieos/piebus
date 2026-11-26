/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * PieSPIDesignWare: the Raspberry Pi 5's SPI controllers, RP1's spi0-8
 * (snps,dw-apb-ssi), Synopsys DW_apb_ssi blocks as the RP1 and RP2040
 * datasheets describe them, clocked by RP1's clk_sys (200 MHz): CTRLR0
 * (the APB layout: frame size DFS in bits 3:0, or DFS_32 in 20:16 where
 * DFS reads back nothing; Motorola frames; SCPH, SCPOL; TMOD transmit and
 * receive; SRL, the shift register looped back), SSIENR (settings change
 * only while it is off), SER the slave select (a transfer starts once it
 * is set and the TX FIFO has data), BAUDR the clock's divider (even, at
 * least 2), TXFLR and RXFLR the FIFOs' levels, SR (BUSY), DR. The FIFOs'
 * depth is TXFTLR's: the first threshold it does not take.
 *
 * With DMA (RP1's spi0-5 have dmas: handshakes on RP1's DMAC, through
 * PIEDMA.kext), a transfer of 96 bytes or more goes by DMA: DMACR's TDMAE
 * and RDMAE, a request at DMATDLR (the burst) entries or fewer in the TX
 * FIFO and DMARDLR + 1 (the burst) in the RX FIFO, DR byte by byte.
 */

#include <IOKit/IOLib.h>

#include <pie/PIEDMAKernel.h>

#include "PieBusFamily.h"

class PieSPIDesignWare : public PieSPIController
{
	OSDeclareDefaultStructors(PieSPIDesignWare);

	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;
	uint32_t fDepth;
	bool fDFS32;

	uint32_t rd(unsigned off) { return fRegs[off / 4]; }
	void wr(unsigned off, uint32_t v) { fRegs[off / 4] = v; }

protected:
	virtual bool hwStart(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn hwTransfer(uint32_t mode, uint32_t hz, const uint8_t *tx, uint8_t *rx, uint32_t len,
	    uint64_t deadline) APPLE_KEXT_OVERRIDE;

public:
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(PieSPIDesignWare, PieSPIController);

enum {
	CTRLR0 = 0x00, SSIENR = 0x08, SER = 0x10, BAUDR = 0x14, TXFTLR = 0x18, TXFLR = 0x20, RXFLR = 0x24,
	SR = 0x28, IMR = 0x2c, DMACR = 0x4c, DMATDLR = 0x50, DMARDLR = 0x54, DR = 0x60,
	DMACR_RDMAE = 1U << 0, DMACR_TDMAE = 1U << 1,
	DMA_MIN = 96, DMA_BURST = 4,
	CTRLR0_SCPH = 1U << 6, CTRLR0_SCPOL = 1U << 7, CTRLR0_SRL = 1U << 11,
	SR_BUSY = 1U << 0,
	CLK_HZ = 200000000,
};

bool
PieSPIDesignWare::hwStart(IOService *provider)
{
	fMap = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fMap == NULL || fMap->getLength() < 0x64) {
		return false;
	}
	fRegs = (volatile uint32_t *)fMap->getVirtualAddress();
	wr(SSIENR, 0);
	wr(IMR, 0);
	wr(SER, 0);
	unsigned fifo;
	for (fifo = 1; fifo < 256; fifo++) {
		wr(TXFTLR, fifo);
		if (rd(TXFTLR) != fifo) {
			break;
		}
	}
	wr(TXFTLR, 0);
	fDepth = fifo > 1 ? fifo : 0;
	wr(CTRLR0, 0xf);
	fDFS32 = (rd(CTRLR0) & 0xf) == 0;
	wr(CTRLR0, 0);
	if (fDepth == 0) {
		IOLog("PieSPIDesignWare: no FIFO\n");
		return false;
	}
	fMinHz = (CLK_HZ + 65533) / 65534;
	fModes = kPieSPICPHA | kPieSPICPOL | kPieSPILoop;
	wr(DMACR, 0);
	if (fDepth >= 2 * DMA_BURST) { setUpDMA(provider, DR, 1, DMA_BURST); }
	return true;
}

void
PieSPIDesignWare::free(void)
{
	OSSafeReleaseNULL(fMap);
	PieSPIController::free();
}

IOReturn
PieSPIDesignWare::hwTransfer(uint32_t mode, uint32_t hz, const uint8_t *tx, uint8_t *rx, uint32_t len,
    uint64_t deadline)
{
	if (fDMABroken || PIEDMAIsQuarantined(getProvider(), kPIEDMAPeripheralQuarantineKey)) { return kIOReturnNotResponding; }
	uint32_t div = (CLK_HZ + hz - 1) / hz;
	div = (div + 1) & ~1U;
	div = div < 2 ? 2 : div > 65534 ? 65534 : div;
	wr(SSIENR, 0);
	wr(CTRLR0, (fDFS32 ? 7U << 16 : 7U) | ((mode & kPieSPICPHA) ? CTRLR0_SCPH : 0) |
	    ((mode & kPieSPICPOL) ? CTRLR0_SCPOL : 0) | ((mode & kPieSPILoop) ? CTRLR0_SRL : 0));
	wr(BAUDR, div);
	wr(SER, 0);
	if (fDMAMax != 0 && len >= DMA_MIN && len <= fDMAMax && len % DMA_BURST == 0) {
		wr(DMATDLR, DMA_BURST);
		wr(DMARDLR, DMA_BURST - 1);
		wr(DMACR, DMACR_RDMAE | DMACR_TDMAE);
		wr(SSIENR, 1);
		IOReturn ret = dmaTransfer(tx, rx, len, deadline, ^{
			wr(SER, 1);
		});
		if (ret == kIOReturnSuccess && !PieBusWait([&]() { return !(rd(SR) & SR_BUSY); }, deadline)) {
			ret = kIOReturnTimeout;
		}
		wr(DMACR, 0);
		wr(SER, 0);
		wr(SSIENR, 0);
		if (ret != kIOReturnUnsupported) {
			return ret;
		}
	}
	wr(SSIENR, 1);
	uint32_t sent = 0, got = 0;
	bool selected = false;
	bool ok = PieBusWait([&]() {
		for (uint32_t n = rd(RXFLR); n > 0 && got < len; n--) {
			uint8_t b = (uint8_t)rd(DR);
			if (rx != NULL) {
				rx[got] = b;
			}
			got++;
		}
		while (sent < len && sent - got < fDepth && rd(TXFLR) < fDepth) {
			wr(DR, tx != NULL ? tx[sent] : 0);
			sent++;
		}
		if (!selected) {
			wr(SER, 1);     /* the GPIO selects the device; SER only starts the block */
			selected = true;
		}
		return got == len && !(rd(SR) & SR_BUSY);
	}, deadline);
	wr(SER, 0);
	wr(SSIENR, 0);
	return ok ? kIOReturnSuccess : kIOReturnTimeout;
}
