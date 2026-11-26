/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * What the I2C and SPI halves share: services by their registry
 * properties, the properties themselves, connections, errno.
 */

#include <errno.h>
#include <string.h>
#include <CoreFoundation/CoreFoundation.h>

#include "internal.h"

int
errno_for(kern_return_t kr)
{
	switch (kr) {
	case kIOReturnSuccess:
		return 0;
	case kIOReturnNoDevice:
		return ENXIO;
	case kIOReturnIOError:
		return EIO;
	case kIOReturnBusy:
		return EAGAIN;
	case kIOReturnTimeout:
		return ETIMEDOUT;
	case kIOReturnUnsupported:
		return EOPNOTSUPP;
	case kIOReturnBadArgument:
		return EINVAL;
	case kIOReturnNotPrivileged:
		return EACCES;
	case kIOReturnNoMemory:
	case kIOReturnNoResources:
		return ENOMEM;
	case kIOReturnNotFound:
		return ENODEV;
	default:
		return EIO;
	}
}

io_service_t
find_service(const char *class, const char *key, const char *string, long long number)
{
	CFMutableDictionaryRef match = IOServiceMatching(class);
	CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFTypeRef value = string != NULL ? (CFTypeRef)CFStringCreateWithCString(NULL, string, kCFStringEncodingUTF8) :
	    (CFTypeRef)CFNumberCreate(NULL, kCFNumberLongLongType, &number);
	io_service_t service = IO_OBJECT_NULL;
	if (match != NULL && props != NULL && k != NULL && value != NULL) {
		CFDictionarySetValue(props, k, value);
		CFDictionarySetValue(match, CFSTR(kIOPropertyMatchKey), props);
		service = IOServiceGetMatchingService(kIOMainPortDefault, match);      /* takes match */
		match = NULL;
		if (service == IO_OBJECT_NULL) {
			errno = ENODEV;
		}
	} else {
		errno = ENOMEM;
	}
	if (match != NULL) {
		CFRelease(match);
	}
	if (props != NULL) {
		CFRelease(props);
	}
	if (k != NULL) {
		CFRelease(k);
	}
	if (value != NULL) {
		CFRelease(value);
	}
	return service;
}

CFTypeRef
copy_property(io_service_t service, const char *key)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFTypeRef v = k != NULL ? IORegistryEntryCreateCFProperty(service, k, NULL, 0) : NULL;
	if (k != NULL) {
		CFRelease(k);
	}
	return v;
}

bool
string_property(io_service_t service, const char *key, char *buf, size_t size)
{
	CFTypeRef v = copy_property(service, key);
	bool ok = v != NULL && CFGetTypeID(v) == CFStringGetTypeID() &&
	    CFStringGetCString((CFStringRef)v, buf, (CFIndex)size, kCFStringEncodingUTF8);
	if (v != NULL) {
		CFRelease(v);
	}
	return ok;
}

bool
number_property(io_service_t service, const char *key, long long *value)
{
	CFTypeRef v = copy_property(service, key);
	bool ok = v != NULL && CFGetTypeID(v) == CFNumberGetTypeID() &&
	    CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, value);
	if (v != NULL) {
		CFRelease(v);
	}
	return ok;
}

io_connect_t
open_service(io_service_t service)
{
	io_connect_t conn = IO_OBJECT_NULL;
	kern_return_t kr = IOServiceOpen(service, mach_task_self(), kPieBusClient, &conn);
	if (kr != kIOReturnSuccess) {
		errno = errno_for(kr);
		return IO_OBJECT_NULL;
	}
	return conn;
}
