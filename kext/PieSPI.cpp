/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * PieSPIController: the SPI family (see PieBusFamily.h and
 * <PieBusUserClient.h>). A controller is published only if the device
 * tree's aliases number it (spiN), and only its chip selects with a
 * "spidev" child node may be used from user space, as on Linux. Chip
 * selects are the node's cs-gpios, driven through piegpio (the Pi 4's and
 * Pi 5's device trees use no other): low while selected, or high with
 * kPieSPICSHigh. The pins get their functions (pinctrl-0) through piegpio
 * too; all are used by "spiN" until the driver stops. LSB-first words are
 * the bytes bit-reversed here; a transfer's word delay sends it a byte at a
 * time.
 */

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

#include <pie/PIEDMAKernel.h>
#include <pie/PieGPIOKernel.h>
#include <pie/rpi.h>

#include "PieBusFamily.h"

OSDefineMetaClassAndAbstractStructors(PieSPIController, IOService);
#define super IOService

static bool
is_spidev(IORegistryEntry *e)
{
	OSData *c = OSDynamicCast(OSData, e->getProperty("compatible"));
	if (c == NULL) {
		return false;
	}
	const char *p = (const char *)c->getBytesNoCopy(), *end = p + c->getLength();
	for (; p < end; p += strnlen(p, (size_t)(end - p)) + 1) {
		if (strncmp(p, "spidev", (size_t)(end - p)) == 0) {
			return true;
		}
	}
	return false;
}

bool
PieSPIController::start(IOService *provider)
{
	if (!super::start(provider)) {
		return false;
	}
	if (PIEDMAIsQuarantined(provider, kPIEDMAPeripheralQuarantineKey)) { return false; }
	int bus = PieBusAliasNumber(provider, "spi");
	if (bus < 0) {
		IOLog("%s: %s has no spiN alias: not published\n", getName(), provider->getName());
		return false;
	}
	snprintf(fConsumer, sizeof(fConsumer), "spi%d", bus);
	OSNumber *gid = OSDynamicCast(OSNumber, getProperty("SPIGroupID"));
	fGroupID = gid != NULL ? gid->unsigned32BitValue() : 0;
	fWorkLoop = IOWorkLoop::workLoop();
	fGate = fWorkLoop != NULL ? IOCommandGate::commandGate(this) : NULL;
	if (fGate == NULL || fWorkLoop->addEventSource(fGate) != kIOReturnSuccess) {
		return false;
	}
	fGateAdded = true;
	fPinctrl = true;
	OSData *pins = OSDynamicCast(OSData, provider->getProperty("pinctrl-0"));
	IOReturn ret = pins != NULL && pins->getLength() > 0 && pins->getLength() % 4 == 0 ?
	    PieGPIOApplyPinctrl(provider, fConsumer, kPieGPIOWaitNs) : kIOReturnBadArgument;
	if (ret != kIOReturnSuccess) {
		IOLog("%s: spi%d: cannot set its pins' functions (0x%x%s)\n", getName(), bus, ret,
		    ret == kIOReturnNoDevice ? ": is piegpio loaded?" : "");
	}
	if (ret != kIOReturnSuccess || !hwStart(provider)) {
		PieGPIOReleaseAll(fConsumer);
		fPinctrl = false;
		return false;
	}

	/* The chip selects, deselected (low-active until a message says otherwise). */
	OSData *gpios = OSDynamicCast(OSData, provider->getProperty("cs-gpios"));
	const uint8_t *cells = gpios != NULL ? (const uint8_t *)gpios->getBytesNoCopy() : NULL;
	for (unsigned i = 0; cells != NULL && i < gpios->getLength() / 12 && i < kPieSPIMaxChipSelects; i++) {
		ChipSelect &cs = fCS[i];
		cs.controller = PieGPIOCopyController(OSReadBigInt32(cells, 12 * i), kPieGPIOWaitNs);
		cs.line = OSReadBigInt32(cells, 12 * i + 4);
		fCSCount = i + 1;
		if (cs.controller == NULL) {
			IOLog("%s: spi%d: no GPIO controller for chip select %u\n", getName(), bus, i);
		}
	}

	OSArray *devices = OSArray::withCapacity(2);
	OSIterator *it = provider->getChildIterator(gIODTPlane);
	IORegistryEntry *child;
	while (devices != NULL && it != NULL && (child = OSDynamicCast(IORegistryEntry, it->getNextObject())) != NULL) {
		OSData *reg = OSDynamicCast(OSData, child->getProperty("fdt,reg"));
		OSData *status = OSDynamicCast(OSData, child->getProperty("status"));
		if (status != NULL) {
			const char *value = (const char *)status->getBytesNoCopy();
			size_t len = strnlen(value, status->getLength());
			if (!((len == 2 && memcmp(value, "ok", 2) == 0) ||
			    (len == 4 && memcmp(value, "okay", 4) == 0))) {
				continue;
			}
		}
		OSData *max = OSDynamicCast(OSData, child->getProperty("spi-max-frequency"));
		if (!is_spidev(child) || reg == NULL || reg->getLength() < 4) {
			continue;
		}
		uint32_t n = OSReadBigInt32(reg->getBytesNoCopy(), 0);
		if (n >= fCSCount || fCS[n].controller == NULL) {
			IOLog("%s: spi%d: spidev %u has no chip select it can drive\n", getName(), bus, n);
			continue;
		}
		if (setChipSelect(n, 0, false) != kIOReturnSuccess) {
			OSSafeReleaseNULL(it);
			OSSafeReleaseNULL(devices);
			PieGPIOReleaseAll(fConsumer);
			return false;
		}
		fCS[n].maxHz = max != NULL && max->getLength() >= 4 ? OSReadBigInt32(max->getBytesNoCopy(), 0) : 0;
		if (fCS[n].maxHz == 0) {
			fCS[n].maxHz = 1000000;
		}
		char name[24];
		snprintf(name, sizeof(name), "spidev%d.%u", bus, n);
		OSDictionary *d = OSDictionary::withCapacity(3);
		OSString *s = OSString::withCString(name);
		OSNumber *csn = OSNumber::withNumber(n, 32), *hz = OSNumber::withNumber(fCS[n].maxHz, 32);
		if (d != NULL && s != NULL && csn != NULL && hz != NULL) {
			d->setObject(kPieSPIDeviceNameKey, s);
			d->setObject(kPieSPIChipSelectKey, csn);
			d->setObject(kPieSPIMaxSpeedKey, hz);
			devices->setObject(d);
		}
		OSSafeReleaseNULL(d);
		OSSafeReleaseNULL(s);
		OSSafeReleaseNULL(csn);
		OSSafeReleaseNULL(hz);
	}
	OSSafeReleaseNULL(it);
	setProperty(kPieSPIBusNumberKey, (unsigned long long)bus, 32);
	setProperty(kPieSPIModesKey, fModes | kPieSPICSHigh | kPieSPINoCS | kPieSPILSBFirst, 32);
	if (devices != NULL) {
		setProperty(kPieSPIDevicesKey, devices);
	}
	unsigned count = devices != NULL ? devices->getCount() : 0;
	OSSafeReleaseNULL(devices);
	registerService();
	IOLog("%s: spi%d, %u spidev chip select%s\n", getName(), bus, count, count == 1 ? "" : "s");
	return true;
}

void
PieSPIController::stop(IOService *provider)
{
	if (fGateAdded) {
		fGate->runActionBlock(^IOReturn {
			fStopping = true;
			releaseDMA();
			return kIOReturnSuccess;
		});
		fWorkLoop->removeEventSource(fGate);
		fGateAdded = false;
	}
	releaseDMA();
	if (fPinctrl) {
		PieGPIOReleaseAll(fConsumer);
		fPinctrl = false;
	}
	super::stop(provider);
}

void
PieSPIController::free(void)
{
	for (unsigned i = 0; i < fCSCount; i++) {
		OSSafeReleaseNULL(fCS[i].controller);
	}
	releaseDMA();
	for (unsigned i = 0; i < 2; i++) {
		OSSafeReleaseNULL(fDMA[i].map);
		OSSafeReleaseNULL(fDMA[i].mem);
		OSSafeReleaseNULL(fDMA[i].controller);
	}
	if (fPinctrl) {
		PieGPIOReleaseAll(fConsumer);
		fPinctrl = false;
	}
	if (fGateAdded) {
		fWorkLoop->removeEventSource(fGate);
		fGateAdded = false;
	}
	OSSafeReleaseNULL(fGate);
	OSSafeReleaseNULL(fWorkLoop);
	super::free();
}

IOWorkLoop *
PieSPIController::getWorkLoop(void) const
{
	return fWorkLoop;
}

bool
PieSPIController::hasDevice(uint32_t cs)
{
	return cs < fCSCount && fCS[cs].controller != NULL && fCS[cs].maxHz != 0;
}

IOReturn
PieSPIController::setChipSelect(uint32_t cs, uint32_t mode, bool on)
{
	if (cs >= fCSCount || fCS[cs].controller == NULL || (mode & kPieSPINoCS)) {
		return kIOReturnSuccess;
	}
	bool high = on == ((mode & kPieSPICSHigh) != 0);
	return PieGPIOCall(fCS[cs].controller, kPieGPIOSetOutput, (void *)(uintptr_t)fCS[cs].line,
	           (void *)(uintptr_t)high, fConsumer);
}

static void
reverse_bits(uint8_t *p, uint32_t len)
{
	for (uint32_t i = 0; p != NULL && i < len; i++) {
		uint8_t b = p[i];
		b = (uint8_t)((b & 0xf0) >> 4 | (b & 0x0f) << 4);
		b = (uint8_t)((b & 0xcc) >> 2 | (b & 0x33) << 2);
		p[i] = (uint8_t)((b & 0xaa) >> 1 | (b & 0x55) << 1);
	}
}

IOReturn
PieSPIController::transfer(uint32_t cs, const PieSPITransferIn *message, uint8_t *tx, uint8_t *rx)
{
	if (!hasDevice(cs)) {
		return kIOReturnBadArgument;
	}
	uint32_t mode = message->mode;
	if (mode & ~(fModes | kPieSPICSHigh | kPieSPINoCS | kPieSPILSBFirst)) {
		return kIOReturnUnsupported;
	}
	for (unsigned i = 0; i < message->count; i++) {
		const PieSPITransfer &t = message->transfers[i];
		uint8_t bits = t.bitsPerWord != 0 ? t.bitsPerWord : message->bitsPerWord != 0 ? message->bitsPerWord : 8;
		uint32_t hz = t.speedHz != 0 ? t.speedHz : message->speedHz != 0 ? message->speedHz : fCS[cs].maxHz;
		if (hz < fMinHz || fCS[cs].maxHz < fMinHz) {
			return kIOReturnUnsupported;
		}
		if (bits != 8) {
			return kIOReturnUnsupported;
		}
		if ((mode & kPieSPI3Wire) && (t.flags & kPieSPITransmit) && (t.flags & kPieSPIReceive)) {
			return kIOReturnBadArgument;
		}
	}
	if (fGate == NULL) {
		return kIOReturnNotReady;
	}
	return fGate->runActionBlock(^IOReturn {
		IOReturn ret = kIOReturnSuccess;
		uint8_t *txp = tx, *rxp = rx;
		if (fStopping) {
			return kIOReturnNotReady;
		}
		if (fDMABroken || PIEDMAIsQuarantined(getProvider(), kPIEDMAPeripheralQuarantineKey)) {
			return kIOReturnNotResponding;
		}
		if (setChipSelect(cs, mode, true) != kIOReturnSuccess) {
			return kIOReturnNotReady;
		}
		for (unsigned i = 0; i < message->count && ret == kIOReturnSuccess; i++) {
			const PieSPITransfer &t = message->transfers[i];
			uint32_t hz = t.speedHz != 0 ? t.speedHz : message->speedHz != 0 ? message->speedHz : fCS[cs].maxHz;
			if (hz > fCS[cs].maxHz) {
				hz = fCS[cs].maxHz;
			}
			uint8_t *out = (t.flags & kPieSPITransmit) ? txp : NULL;
			uint8_t *in = (t.flags & kPieSPIReceive) ? rxp : NULL;
			if (mode & kPieSPILSBFirst) {
				reverse_bits(out, t.len);
			}
			uint64_t ms = 100 + (uint64_t)t.len * 8 * 1000 / hz;
			if (t.wordDelayUsecs != 0) {
				for (uint32_t b = 0; b < t.len && ret == kIOReturnSuccess; b++) {
					ret = hwTransfer(mode, hz, out != NULL ? out + b : NULL, in != NULL ? in + b : NULL, 1,
					    PieBusDeadline((uint32_t)ms));
					IODelay(t.wordDelayUsecs);
				}
			} else if (t.len > 0) {
				ret = hwTransfer(mode, hz, out, in, t.len, PieBusDeadline((uint32_t)ms));
			}
			if (mode & kPieSPILSBFirst) {
				reverse_bits(in, t.len);
			}
			if (t.delayUsecs != 0) {
				IODelay(t.delayUsecs);
			}
			if (ret == kIOReturnSuccess && t.csChange && i + 1 < message->count) {
				ret = setChipSelect(cs, mode, false);
				if (ret != kIOReturnSuccess) {
					break;
				}
				IODelay(10);
				if (setChipSelect(cs, mode, true) != kIOReturnSuccess) {
					ret = kIOReturnNotReady;
				}
			}
			txp += out != NULL ? t.len : 0;
			rxp += in != NULL ? t.len : 0;
		}
		IOReturn off = setChipSelect(cs, mode, false);
		return ret == kIOReturnSuccess ? off : ret;
	});
}

IOReturn
PieSPIController::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *,
    IOUserClient **handler)
{
	if (type != kPieBusClient) {
		return kIOReturnBadArgument;
	}
	if (!PieBusMayUse(owningTask, fGroupID)) {
		return kIOReturnNotPrivileged;
	}
	PieSPIUserClient *client = OSTypeAlloc(PieSPIUserClient);
	if (client != NULL && !client->initWith(this, owningTask, securityID, type)) {
		OSSafeReleaseNULL(client);
	}
	if (client == NULL) {
		return kIOReturnNoMemory;
	}
	if (!client->attach(this)) {
		client->release();
		return kIOReturnError;
	}
	if (!client->start(this)) {
		client->detach(this);
		client->release();
		return kIOReturnError;
	}
	*handler = client;
	return kIOReturnSuccess;
}

#pragma mark PieSPIUserClient

OSDefineMetaClassAndStructors(PieSPIUserClient, IOUserClient);

const IOExternalMethodDispatch PieSPIUserClient::sMethods[kPieSPIMethodCount] = {
	[kPieSPISelect]   = { &sSelect, 1, 0, 0, 0 },
	[kPieSPITransfer] = { &sTransfer, 0, kIOUCVariableStructureSize, 0, kIOUCVariableStructureSize },
};

bool
PieSPIUserClient::initWith(PieSPIController *controller, task_t task, void *securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(task, securityID, type)) {
		return false;
	}
	fController = controller;
	fController->retain();
	fChipSelect = -1;
	return true;
}

IOReturn
PieSPIUserClient::clientClose(void)
{
	terminate();
	return kIOReturnSuccess;
}

void
PieSPIUserClient::free(void)
{
	OSSafeReleaseNULL(fController);
	IOUserClient::free();
}

IOReturn
PieSPIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
    OSObject *, void *)
{
	if (selector >= kPieSPIMethodCount) {
		return kIOReturnUnsupported;
	}
	return IOUserClient::externalMethod(selector, args, (IOExternalMethodDispatch *)&sMethods[selector], this,
	           NULL);
}

IOReturn
PieSPIUserClient::sSelect(OSObject *target, void *, IOExternalMethodArguments *args)
{
	PieSPIUserClient *self = (PieSPIUserClient *)target;
	if (args->scalarInput[0] >= kPieSPIMaxChipSelects || !self->fController->hasDevice((uint32_t)args->scalarInput[0])) {
		return kIOReturnBadArgument;
	}
	self->fChipSelect = (int32_t)args->scalarInput[0];
	return kIOReturnSuccess;
}

/* The transfers and their transmitted bytes in; their received bytes out, exactly as many. */
IOReturn
PieSPIUserClient::sTransfer(OSObject *target, void *, IOExternalMethodArguments *args)
{
	PieSPIUserClient *self = (PieSPIUserClient *)target;
	if (self->fChipSelect < 0) {
		return kIOReturnNotOpen;
	}
	void *in;
	uint32_t inSize;
	IOReturn ret = PieBusCopyIn(args, &in, &inSize);
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	PieSPITransferIn *t = (PieSPITransferIn *)in;
	uint64_t outSize = args->structureOutputDescriptor != NULL ? args->structureOutputDescriptor->getLength() :
	    args->structureOutputSize;
	uint64_t header = 0, txBytes = 0, rxBytes = 0, allBytes = 0, delays = 0;
	if (inSize < sizeof(*t) || t->version != kPieBusABIVersion || t->size != inSize || t->count == 0 ||
	    t->count > kPieSPIMaxTransfers || (header = sizeof(*t) + (uint64_t)t->count * sizeof(PieSPITransfer)) > inSize) {
		ret = kIOReturnBadArgument;
	} else {
		/* Every byte counts, sent or not, and the delays: a message holds the controller a bounded time. */
		for (unsigned i = 0; i < t->count; i++) {
			const PieSPITransfer &x = t->transfers[i];
			txBytes += (x.flags & kPieSPITransmit) ? x.len : 0;
			rxBytes += (x.flags & kPieSPIReceive) ? x.len : 0;
			allBytes += x.len;
			delays += x.delayUsecs + (uint64_t)x.wordDelayUsecs * x.len;
		}
		if (header + txBytes != inSize || rxBytes != outSize || allBytes > kPieBusMaxData || delays > 1000000) {
			ret = kIOReturnBadArgument;
		}
	}
	uint8_t *rx = NULL;
	if (ret == kIOReturnSuccess && rxBytes > 0 && (rx = (uint8_t *)IOMallocZeroData((vm_size_t)rxBytes)) == NULL) {
		ret = kIOReturnNoMemory;
	}
	if (ret == kIOReturnSuccess) {
		ret = self->fController->transfer((uint32_t)self->fChipSelect, t, (uint8_t *)in + header, rx);
	}
	if (ret == kIOReturnSuccess) {
		ret = PieBusCopyOut(args, rx, (uint32_t)rxBytes);
	}
	if (rx != NULL) {
		IOFreeData(rx, (vm_size_t)rxBytes);
	}
	IOFreeData(in, inSize);
	return ret;
}

#pragma mark DMA

enum { FW_GET_FIRMWARE_REVISION = 0x00000001, FW_VIDEOCORE_SINCE = 1546300800 };
#define kDMAWaitNs (1000ULL * 1000 * 1000)

/*
 * A TX and an RX channel from the node's dmas, and a bounce buffer each
 * (contiguous, where the DMA controller reaches, mapped uncached after one
 * flush: the controllers are not coherent). Anything missing: no DMA.
 */
void
PieSPIController::setUpDMA(IOService *provider, uint32_t dataOffset, uint32_t width, uint32_t burst)
{
	uint32_t revision = 0;
	if (provider->getProperty("dmas") == NULL) {
		return;
	}
	if (RPiFirmwareProperty(FW_GET_FIRMWARE_REVISION, &revision, sizeof(revision)) != kIOReturnSuccess ||
	    revision < FW_VIDEOCORE_SINCE) {
		IOLog("%s: QEMU (its firmware's revision): no DMA\n", getName());
		return;
	}
	static const char *const names[2] = { "tx", "rx" };
	uint32_t max = kPieBusMaxData;
	for (unsigned i = 0; i < 2; i++) {
		PIEDMARequest r;
		bzero(&r, sizeof(r));
		r.client = provider;
		r.registerOffset = dataOffset;
		r.width = width;
		r.burst = burst;
		r.toDevice = i == 0;
		IOReturn ret = PIEDMAAllocateChannel(&r, names[i], &fDMA[i].controller, kDMAWaitNs);
		if (ret != kIOReturnSuccess) {
			if (ret == kIOReturnNotResponding && PIEDMAIsQuarantined(provider, kPIEDMAPeripheralQuarantineKey)) {
				fDMABroken = true;
			}
			IOLog("%s: no DMA channel for %s (0x%x%s): programmed I/O only\n", getName(), names[i], ret,
			    ret == kIOReturnNoDevice ? ": is PIEDMA loaded?" : "");
			releaseDMA();
			return;
		}
		fDMA[i].channel = r.channel;
		max = r.maxLength < max ? r.maxLength : max;
		uint64_t mask = r.maxAddress > 0xffffffffULL ? 0xffffffffULL : r.maxAddress;
		fDMA[i].mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, kPieBusMaxData, mask & ~0xfffULL);
		if (fDMA[i].mem == NULL) {
			IOLog("%s: no DMA buffer: programmed I/O only\n", getName());
			releaseDMA();
			return;
		}
		fDMA[i].mem->performOperation(kIOMemoryIncoherentIOFlush, 0, kPieBusMaxData);
		fDMA[i].map = fDMA[i].mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
		if (fDMA[i].map == NULL) {
			releaseDMA();
			return;
		}
		fDMA[i].buf = (volatile uint8_t *)fDMA[i].map->getVirtualAddress();
		fDMA[i].pa = fDMA[i].mem->getPhysicalSegment(0, NULL, kIOMemoryMapperNone);
	}
	fDMAMax = max - max % width;
	setProperty("DMATransfers", 0ULL, 64);
	IOLog("%s: DMA for transfers of up to %u bytes\n", getName(), fDMAMax);
}

/* The channels given back (their buffers stay until free): no DMA from now on. */
IOReturn
PieSPIController::releaseDMA(void)
{
	IOReturn status = kIOReturnSuccess;
	for (unsigned i = 0; i < 2; i++) {
		if (fDMA[i].channel != NULL) {
			IOReturn released = PIEDMAReleaseChannel(fDMA[i].controller, fDMA[i].channel);
			if (released != kIOReturnSuccess) { status = released; fDMABroken = true; }
			fDMA[i].channel = NULL;
		}
		OSSafeReleaseNULL(fDMA[i].controller);
	}
	fDMAMax = 0;
	return status;
}

/* On the work loop. */
IOReturn
PieSPIController::dmaTransfer(const uint8_t *tx, uint8_t *rx, uint32_t len, uint64_t deadline, void (^kick)(void))
{
	if (len == 0 || len > fDMAMax) {
		return kIOReturnBadArgument;
	}
	for (uint32_t i = 0; i < len; i++) {
		fDMA[0].buf[i] = tx != NULL ? tx[i] : 0;
	}
	IOReturn ret = PIEDMAStartChannel(fDMA[1].controller, fDMA[1].channel, fDMA[1].pa, len, fDMA[1].mem);
	if (ret == kIOReturnSuccess) {
		ret = PIEDMAStartChannel(fDMA[0].controller, fDMA[0].channel, fDMA[0].pa, len, fDMA[0].mem);
		if (ret != kIOReturnSuccess) {
			PIEDMAWaitChannel(fDMA[1].controller, fDMA[1].channel, 0);
		}
	}
	if (ret != kIOReturnSuccess) {
		if (ret == kIOReturnNotResponding && PIEDMAIsQuarantined(getProvider(), kPIEDMAPeripheralQuarantineKey)) {
			fDMABroken = true;
		}
		IOLog("%s: DMA cannot start (0x%x): programmed I/O from now on\n", getName(), ret);
		IOReturn released = releaseDMA();
		return released != kIOReturnSuccess || fDMABroken ? kIOReturnNotResponding : kIOReturnUnsupported;
	}
	kick();
	uint64_t now = mach_absolute_time(), left = deadline > now ? deadline - now : 0, ns;
	absolutetime_to_nanoseconds(left, &ns);
	ns = ns < 1000000 ? 1000000 : ns;
	/* RX ends last: every byte sent has come back. A TX still running then is aborted. */
	ret = PIEDMAWaitChannel(fDMA[1].controller, fDMA[1].channel, ns);
	IOReturn txRet = PIEDMAWaitChannel(fDMA[0].controller, fDMA[0].channel, ret == kIOReturnSuccess ? 1000000 : 0);
	if (ret == kIOReturnSuccess) {
		ret = txRet;
	}
	if (ret == kIOReturnNotResponding || txRet == kIOReturnNotResponding) {
		fDMABroken = true;
		releaseDMA();
		return kIOReturnNotResponding;
	}
	if (ret == kIOReturnSuccess && rx != NULL) {
		for (uint32_t i = 0; i < len; i++) {
			rx[i] = fDMA[1].buf[i];
		}
	}
	if (ret == kIOReturnSuccess) {
		setProperty("DMATransfers", ++fDMATransfers, 64);
	}
	return ret;
}
