/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * What piebus's families share: deadlines, the device tree's aliases, the
 * permission check, the Pi 4's core clock, and moving a call's structures
 * in and out.
 */

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <sys/kauth.h>
#include <sys/proc.h>

#include <pie/rpi.h>

#include "PieBusFamily.h"

uint64_t
PieBusDeadline(uint32_t ms)
{
	uint64_t deadline;
	clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
	return deadline;
}

bool
PieBusExpired(uint64_t deadline)
{
	return mach_absolute_time() >= deadline;
}

/* pieboot resolves FDT aliases before relocating the controller nodes. */
int
PieBusAliasNumber(IORegistryEntry *node, const char *prefix)
{
	char key[32];
	snprintf(key, sizeof(key), "pieboot,%s-bus", prefix);
	OSData *data = OSDynamicCast(OSData, node->getProperty(key));
	if (data == NULL || data->getLength() != sizeof(uint32_t)) {
		return -1;
	}
	uint32_t number;
	bcopy(data->getBytesNoCopy(), &number, sizeof(number));
	return number < 1000 ? (int)number : -1;
}

bool
PieBusBoardIs(const char *compat)
{
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	OSData *c = root != NULL ? OSDynamicCast(OSData, root->getProperty("compatible")) : NULL;
	bool found = false;
	if (c != NULL) {
		const char *p = (const char *)c->getBytesNoCopy(), *end = p + c->getLength();
		for (; p < end && !found; p += strnlen(p, (size_t)(end - p)) + 1) {
			found = strncmp(p, compat, (size_t)(end - p)) == 0;
		}
	}
	OSSafeReleaseNULL(root);
	return found;
}

/* The caller's: IOServiceOpen runs on its thread. */
bool
PieBusMayUse(task_t task, uint32_t gid)
{
	if (IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeAdministrator) == kIOReturnSuccess) {
		return true;
	}
	if (gid == 0) {
		return false;
	}
	proc_t p = proc_self();
	if (p == NULL) {
		return false;
	}
	kauth_cred_t cred = kauth_cred_proc_ref(p);
	int member = 0;
	bool ok = kauth_cred_ismember_gid(cred, gid, &member) == 0 && member;
	kauth_cred_unref(&cred);
	proc_rele(p);
	return ok;
}

/*
 * The firmware's GET_MAX_CLOCK_RATE for the core clock (id 4), the rate
 * Linux's clock driver gives the Pi 4's I2C and SPI controllers; its
 * default, 500 MHz, where the firmware does not say.
 */
uint32_t
PieBusCoreClock(void)
{
	uint32_t data[2] = { 4, 0 };
	if (RPiFirmwareProperty(0x00030004, data, sizeof(data)) != kIOReturnSuccess || data[1] == 0) {
		IOLog("piebus: the firmware gives no core clock rate; 500 MHz assumed\n");
		return 500000000;
	}
	return data[1];
}

/* Small structures come inline, others (over 4 KB) as a memory descriptor. */
IOReturn
PieBusCopyIn(IOExternalMethodArguments *args, void **data, uint32_t *size)
{
	IOMemoryDescriptor *md = args->structureInputDescriptor;
	uint64_t len = md != NULL ? md->getLength() : args->structureInputSize;
	if (len < 16 || len > 4096 + kPieBusMaxData) {
		return kIOReturnBadArgument;
	}
	void *buf = IOMallocData((vm_size_t)len);
	if (buf == NULL) {
		return kIOReturnNoMemory;
	}
	if (md != NULL) {
		IOReturn ret = md->prepare();
		if (ret != kIOReturnSuccess || md->readBytes(0, buf, (IOByteCount)len) != len) {
			if (ret == kIOReturnSuccess) {
				md->complete();
			}
			IOFreeData(buf, (vm_size_t)len);
			return ret != kIOReturnSuccess ? ret : kIOReturnIOError;
		}
		md->complete();
	} else {
		bcopy(args->structureInput, buf, (size_t)len);
	}
	*data = buf;
	*size = (uint32_t)len;
	return kIOReturnSuccess;
}

IOReturn
PieBusCopyOut(IOExternalMethodArguments *args, const void *data, uint32_t size)
{
	IOMemoryDescriptor *md = args->structureOutputDescriptor;
	if (md != NULL) {
		if (md->getLength() != size) {
			return kIOReturnBadArgument;
		}
		IOReturn ret = md->prepare();
		if (ret != kIOReturnSuccess) {
			return ret;
		}
		IOByteCount n = md->writeBytes(0, data, size);
		md->complete();
		if (n != size) {
			return kIOReturnIOError;
		}
		args->structureOutputDescriptorSize = size;
		return kIOReturnSuccess;
	}
	if (args->structureOutputSize != size) {
		return kIOReturnBadArgument;
	}
	if (size > 0) {
		bcopy(data, args->structureOutput, size);
	}
	return kIOReturnSuccess;
}
