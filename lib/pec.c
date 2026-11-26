/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * SMBus's packet error code, CRC-8 with the polynomial x^8 + x^2 + x + 1
 * (0x07), from 0, most significant bit first.
 */

#include "piebus.h"

__attribute__((visibility("default"))) uint8_t
pie_smbus_pec(uint8_t crc, const uint8_t *p, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		crc ^= p[i];
		for (int b = 0; b < 8; b++) {
			crc = (uint8_t)(crc & 0x80 ? (crc << 1) ^ 0x07 : crc << 1);
		}
	}
	return crc;
}
