/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * PieI2CController: the I2C family (see PieBusFamily.h and
 * <PieBusUserClient.h>).
 * A bus is published only if the device tree's aliases number it (i2cN),
 * as Linux numbers its buses: the Pi 4's i2c_vc controller, which only its
 * pinctrl mux's alias names, and the HDMI ports' DDC buses (piedrm's) stay
 * out. Its pins get their function (pinctrl-0) through piegpio, used by
 * "i2cN" until the driver stops.
 */

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

#include <pie/PieGPIOKernel.h>

#include "PieBusFamily.h"

OSDefineMetaClassAndAbstractStructors(PieI2CController, IOService);
#define super IOService

bool
PieI2CController::start(IOService *provider)
{
	if (!super::start(provider)) {
		return false;
	}
	int bus = PieBusAliasNumber(provider, "i2c");
	if (bus < 0) {
		IOLog("%s: %s has no i2cN alias: not a bus of its own\n", getName(), provider->getName());
		return false;
	}
	OSData *freq = OSDynamicCast(OSData, provider->getProperty("clock-frequency"));
	fFrequency = freq != NULL && freq->getLength() >= 4 ? OSReadBigInt32(freq->getBytesNoCopy(), 0) : 100000;
	if (fFrequency == 0 || fFrequency > 1000000) {
		fFrequency = 100000;
	}
	snprintf(fConsumer, sizeof(fConsumer), "i2c%d", bus);
	OSNumber *gid = OSDynamicCast(OSNumber, getProperty("I2CGroupID"));
	fGroupID = gid != NULL ? gid->unsigned32BitValue() : 0;

	fWorkLoop = IOWorkLoop::workLoop();
	fGate = fWorkLoop != NULL ? IOCommandGate::commandGate(this) : NULL;
	if (fGate == NULL || fWorkLoop->addEventSource(fGate) != kIOReturnSuccess) {
		return false;
	}
	fGateAdded = true;
	OSData *pins = OSDynamicCast(OSData, provider->getProperty("pinctrl-0"));
	IOReturn ret = pins != NULL && pins->getLength() > 0 && pins->getLength() % 4 == 0 ?
	    PieGPIOApplyPinctrl(provider, fConsumer, kPieGPIOWaitNs) : kIOReturnBadArgument;
	if (ret == kIOReturnSuccess) {
		fPinctrl = true;
	} else {
		IOLog("%s: i2c-%d: cannot set its pins' functions (0x%x%s)\n", getName(), bus, ret,
		    ret == kIOReturnNoDevice ? ": is piegpio loaded?" : "");
	}
	if (ret != kIOReturnSuccess || !hwStart(provider)) {
		PieGPIOReleaseAll(fConsumer);
		fPinctrl = false;
		return false;
	}
	char name[16];
	snprintf(name, sizeof(name), "i2c-%d", bus);
	setProperty(kPieI2CBusNameKey, name);
	setProperty(kPieI2CDescriptionKey, hwDescription());
	setProperty(kPieI2CFunctionalityKey, fFunctionality, 32);
	setProperty(kPieI2CFrequencyKey, fFrequency, 32);
	registerService();
	IOLog("%s: %s [%s], %u Hz\n", getName(), name, hwDescription(), fFrequency);
	return true;
}

void
PieI2CController::stop(IOService *provider)
{
	if (fGateAdded) {
		fGate->runActionBlock(^IOReturn {
			fStopping = true;
			return kIOReturnSuccess;
		});
		fWorkLoop->removeEventSource(fGate);
		fGateAdded = false;
	}
	if (fPinctrl) {
		PieGPIOReleaseAll(fConsumer);
		fPinctrl = false;
	}
	super::stop(provider);
}

void
PieI2CController::free(void)
{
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
PieI2CController::getWorkLoop(void) const
{
	return fWorkLoop;
}

IOReturn
PieI2CController::transfer(const PieI2CMessage *messages, unsigned count, const uint8_t *writes, uint8_t *reads,
    uint32_t timeoutMs, uint32_t retries)
{
	if (count == 0 || count > kPieI2CMaxMessages) {
		return kIOReturnBadArgument;
	}
	for (unsigned i = 0; i < count; i++) {
		if (messages[i].flags & ~(kPieI2CRead | kPieI2CTenBit | kPieI2CIgnoreNak | kPieI2CNoStart)) {
			return kIOReturnBadArgument;
		}
		if (messages[i].flags & kPieI2CIgnoreNak) {
			return kIOReturnUnsupported;
		}
		if ((messages[i].flags & kPieI2CTenBit) ? messages[i].addr > 0x3ff : messages[i].addr > 0x7f) {
			return kIOReturnBadArgument;
		}
	}
	if (fGate == NULL) {
		return kIOReturnNotReady;
	}
	uint32_t ms = timeoutMs != 0 ? timeoutMs : kPieBusDefaultTimeoutMs;
	return fGate->runActionBlock(^IOReturn {
		if (fStopping) {
			return kIOReturnNotReady;
		}
		IOReturn ret = kIOReturnError;
		for (uint32_t attempt = 0; attempt <= retries; attempt++) {
			ret = hwTransfer(messages, count, writes, reads, PieBusDeadline(ms));
			if (ret != kIOReturnBusy) {
				break;
			}
		}
		return ret;
	});
}

IOReturn
PieI2CController::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *,
    IOUserClient **handler)
{
	if (type != kPieBusClient) {
		return kIOReturnBadArgument;
	}
	if (!PieBusMayUse(owningTask, fGroupID)) {
		return kIOReturnNotPrivileged;
	}
	PieI2CUserClient *client = OSTypeAlloc(PieI2CUserClient);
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

#pragma mark PieI2CUserClient

OSDefineMetaClassAndStructors(PieI2CUserClient, IOUserClient);

const IOExternalMethodDispatch PieI2CUserClient::sMethods[kPieI2CMethodCount] = {
	[kPieI2CTransfer]   = { &sTransfer, 0, kIOUCVariableStructureSize, 0, kIOUCVariableStructureSize },
	[kPieI2CSetOptions] = { &sSetOptions, 2, 0, 0, 0 },
};

bool
PieI2CUserClient::initWith(PieI2CController *controller, task_t task, void *securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(task, securityID, type)) {
		return false;
	}
	fController = controller;
	fController->retain();
	return true;
}

IOReturn
PieI2CUserClient::clientClose(void)
{
	terminate();
	return kIOReturnSuccess;
}

void
PieI2CUserClient::free(void)
{
	OSSafeReleaseNULL(fController);
	IOUserClient::free();
}

IOReturn
PieI2CUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
    OSObject *, void *)
{
	if (selector >= kPieI2CMethodCount) {
		return kIOReturnUnsupported;
	}
	return IOUserClient::externalMethod(selector, args, (IOExternalMethodDispatch *)&sMethods[selector], this,
	           NULL);
}

IOReturn
PieI2CUserClient::sSetOptions(OSObject *target, void *, IOExternalMethodArguments *args)
{
	PieI2CUserClient *self = (PieI2CUserClient *)target;
	if (args->scalarInput[0] > 60000 || args->scalarInput[1] > 16) {
		return kIOReturnBadArgument;
	}
	self->fTimeoutMs = (uint32_t)args->scalarInput[0];
	self->fRetries = (uint32_t)args->scalarInput[1];
	return kIOReturnSuccess;
}

/* The messages and their write bytes in; their read bytes out, exactly as many as they read. */
IOReturn
PieI2CUserClient::sTransfer(OSObject *target, void *, IOExternalMethodArguments *args)
{
	PieI2CUserClient *self = (PieI2CUserClient *)target;
	void *in;
	uint32_t inSize;
	IOReturn ret = PieBusCopyIn(args, &in, &inSize);
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	const PieI2CTransferIn *t = (const PieI2CTransferIn *)in;
	uint64_t outSize = args->structureOutputDescriptor != NULL ? args->structureOutputDescriptor->getLength() :
	    args->structureOutputSize;
	uint64_t header = sizeof(*t) + (uint64_t)t->count * sizeof(PieI2CMessage);
	uint64_t writeBytes = 0, readBytes = 0;
	if (t->version != kPieBusABIVersion || t->size != inSize || t->count == 0 || t->count > kPieI2CMaxMessages ||
	    header > inSize) {
		ret = kIOReturnBadArgument;
	} else {
		for (unsigned i = 0; i < t->count; i++) {
			if (t->messages[i].flags & kPieI2CRead) {
				readBytes += t->messages[i].len;
			} else {
				writeBytes += t->messages[i].len;
			}
		}
		if (header + writeBytes != inSize || readBytes != outSize || readBytes > kPieBusMaxData) {
			ret = kIOReturnBadArgument;
		}
	}
	uint8_t *reads = NULL;
	if (ret == kIOReturnSuccess && readBytes > 0 && (reads = (uint8_t *)IOMallocZeroData((vm_size_t)readBytes)) == NULL) {
		ret = kIOReturnNoMemory;
	}
	if (ret == kIOReturnSuccess) {
		ret = self->fController->transfer(t->messages, t->count, (const uint8_t *)in + header, reads,
		    self->fTimeoutMs, self->fRetries);
	}
	if (ret == kIOReturnSuccess) {
		ret = PieBusCopyOut(args, reads, (uint32_t)readBytes);
	}
	if (reads != NULL) {
		IOFreeData(reads, (vm_size_t)readBytes);
	}
	IOFreeData(in, inSize);
	return ret;
}
