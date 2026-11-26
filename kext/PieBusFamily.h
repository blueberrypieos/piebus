/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * piebus.kext's classes: the I2C and SPI families (PieI2CController, one
 * per bus; PieSPIController, one per SPI controller; their user clients,
 * <PieBusUserClient.h>) and their controller drivers.
 *
 * A controller does all of its work on its IOWorkLoop, through its
 * IOCommandGate: one transfer at a time, by programmed I/O, polled (the
 * Pi 4's I2C controllers share one interrupt, its SPI controllers
 * another). A driver subclass supplies the hardware: the hw* primitives,
 * called on that work loop; waits spin up to 50 us, then sleep a
 * millisecond at a time until the deadline.
 */

#ifndef _PIEBUS_FAMILY_H
#define _PIEBUS_FAMILY_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>

#include "PieBusUserClient.h"

#define kPieBusDefaultTimeoutMs 1000

/* The time base and waits the drivers share. */
uint64_t PieBusDeadline(uint32_t ms);
bool PieBusExpired(uint64_t deadline);
/* Until cond() or the deadline: true if cond() held. */
template <typename F>
static inline bool
PieBusWait(F cond, uint64_t deadline)
{
	for (unsigned spins = 0; ; spins++) {
		if (cond()) {
			return true;
		}
		if (PieBusExpired(deadline)) {
			return cond();
		}
		if (spins < 50) {
			IODelay(1);
		} else {
			IOSleep(1);
		}
	}
}
/* The device tree alias prefixN that names node (its last path component), or -1. */
int PieBusAliasNumber(IORegistryEntry *node, const char *prefix);
/* Whether the device tree's root is compatible with compat (the SoC). */
bool PieBusBoardIs(const char *compat);
/* Root, or a member of the group gid. */
bool PieBusMayUse(task_t task, uint32_t gid);
/* The VideoCore's core clock, which the Pi 4's I2C and SPI controllers divide (Hz). */
uint32_t PieBusCoreClock(void);
/* The structure input and output of a call, wherever IOKit put them. */
IOReturn PieBusCopyIn(IOExternalMethodArguments *args, void **data, uint32_t *size);
IOReturn PieBusCopyOut(IOExternalMethodArguments *args, const void *data, uint32_t size);

#pragma mark I2C

class PieI2CController : public IOService
{
	OSDeclareAbstractStructors(PieI2CController);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOWorkLoop *getWorkLoop(void) const APPLE_KEXT_OVERRIDE;
	virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	    IOUserClient **handler) APPLE_KEXT_OVERRIDE;

	/*
	 * One transaction, on the work loop: the messages, the bytes of
	 * their writes (in order) and room for those of their reads. For user
	 * clients and kernel drivers alike; retries when arbitration is lost.
	 */
	IOReturn transfer(const PieI2CMessage *messages, unsigned count, const uint8_t *writes, uint8_t *reads,
	    uint32_t timeoutMs, uint32_t retries);

protected:
	/* Map the registers, set fFunctionality; the bus rate is in fFrequency. */
	virtual bool hwStart(IOService *provider) = 0;
	virtual IOReturn hwTransfer(const PieI2CMessage *messages, unsigned count, const uint8_t *writes,
	    uint8_t *reads, uint64_t deadline) = 0;
	virtual const char *hwDescription(void) = 0;

	uint32_t fFrequency;
	uint32_t fFunctionality;
	char fConsumer[16];

private:
	IOWorkLoop *fWorkLoop;
	IOCommandGate *fGate;
	uint32_t fGroupID;
	bool fPinctrl;
	bool fGateAdded;
	bool fStopping;
};

class PieI2CUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(PieI2CUserClient);

public:
	bool initWith(PieI2CController *controller, task_t task, void *securityID, UInt32 type);
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;

private:
	PieI2CController *fController;
	uint32_t fTimeoutMs, fRetries;

	static const IOExternalMethodDispatch sMethods[kPieI2CMethodCount];
	static IOReturn sTransfer(OSObject *target, void *ref, IOExternalMethodArguments *args);
	static IOReturn sSetOptions(OSObject *target, void *ref, IOExternalMethodArguments *args);
};

#pragma mark SPI

#define kPieSPIMaxChipSelects 4

class PieSPIController : public IOService
{
	OSDeclareAbstractStructors(PieSPIController);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOWorkLoop *getWorkLoop(void) const APPLE_KEXT_OVERRIDE;
	virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	    IOUserClient **handler) APPLE_KEXT_OVERRIDE;

	/* Whether the chip select has a spidev child (a user client may use it). */
	bool hasDevice(uint32_t cs);
	/*
	 * One message, on the work loop: the chip select on (unless
	 * kPieSPINoCS) for its transfers, off after. tx has the bytes of the
	 * transfers that transmit (in order), rx room for those that receive.
	 */
	IOReturn transfer(uint32_t cs, const PieSPITransferIn *message, uint8_t *tx, uint8_t *rx);

protected:
	/* Map the registers, set fModes (the kPieSPI* bits it takes besides CS_HIGH, NO_CS and LSB_FIRST). */
	virtual bool hwStart(IOService *provider) = 0;
	/*
	 * One transfer of len bytes, the chip select already on: tx (NULL:
	 * zeros) out, rx (NULL: dropped) in, at no more than hz, in mode.
	 */
	virtual IOReturn hwTransfer(uint32_t mode, uint32_t hz, const uint8_t *tx, uint8_t *rx, uint32_t len,
	    uint64_t deadline) = 0;

	/*
	 * DMA, where the controller's node names channels (dmas, dma-names tx
	 * and rx) and PIEDMA.kext drives them, not under QEMU: setUpDMA from
	 * hwStart (the data register's offset and width, the burst the
	 * controller asks for), then dmaTransfer for len bytes (a multiple of
	 * the width, at most fDMAMax) through bounce buffers: RX started,
	 * then TX, then kick (which starts the controller), then both waited
	 * for until deadline. fDMAMax 0: no DMA. The DMATransfers property
	 * counts them. kIOReturnUnsupported: nothing was started (the DMA
	 * controller has gone): DMA is off from now on, and the caller does
	 * the transfer by programmed I/O.
	 */
	void setUpDMA(IOService *provider, uint32_t dataOffset, uint32_t width, uint32_t burst);
	IOReturn dmaTransfer(const uint8_t *tx, uint8_t *rx, uint32_t len, uint64_t deadline, void (^kick)(void));
	IOReturn releaseDMA(void);



	bool fDMABroken;
	uint32_t fDMAMax;
	uint32_t fModes;
	uint32_t fMinHz;
	char fConsumer[16];

private:
	struct DMA {
		IOService *controller;          /* retained */
		void *channel;
		IOBufferMemoryDescriptor *mem;
		IOMemoryMap *map;
		volatile uint8_t *buf;
		uint64_t pa;
	};
	DMA fDMA[2];                    /* TX, RX */
	uint64_t fDMATransfers;

	struct ChipSelect {
		IOService *controller;  /* its GPIO's (cs-gpios), retained; NULL: none */
		uint32_t line;
		uint32_t maxHz;         /* its spidev's spi-max-frequency; 0: no spidev */
	};

	IOWorkLoop *fWorkLoop;
	IOCommandGate *fGate;
	uint32_t fGroupID;
	bool fPinctrl;
	bool fGateAdded;
	bool fStopping;
	ChipSelect fCS[kPieSPIMaxChipSelects];
	unsigned fCSCount;

	IOReturn setChipSelect(uint32_t cs, uint32_t mode, bool on);
};

class PieSPIUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(PieSPIUserClient);

public:
	bool initWith(PieSPIController *controller, task_t task, void *securityID, UInt32 type);
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;

private:
	PieSPIController *fController;
	int32_t fChipSelect;            /* -1: none selected yet */

	static const IOExternalMethodDispatch sMethods[kPieSPIMethodCount];
	static IOReturn sSelect(OSObject *target, void *ref, IOExternalMethodArguments *args);
	static IOReturn sTransfer(OSObject *target, void *ref, IOExternalMethodArguments *args);
};

#endif /* _PIEBUS_FAMILY_H */
