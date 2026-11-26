/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 *
 * What piebus's tools share: numbers, chip addresses, the confirmation
 * i2c-tools asks for, and i2ctransfer's message descriptions.
 */

#ifndef _PIEBUS_TOOLS_COMMON_H_
#define _PIEBUS_TOOLS_COMMON_H_

#include <stdbool.h>
#include <stdint.h>

#include "piebus.h"

/* A whole number (decimal, 0x hex, 0 octal) in [min, max]; false if s is not one. */
bool parse_number(const char *s, long min, long max, long *value);
/* A 7-bit chip address: 0x08-0x77, or 0x00-0x7f with all (-a). Prints why not. */
bool parse_address(const char *prog, const char *s, bool all, uint16_t *addr);
/* i2c-tools' "Continue? [Y/n]" on stderr; true unless the answer starts with n. */
bool confirm(const char *what);

/*
 * i2ctransfer's arguments, after the bus: DESC [DATA]... where DESC is
 * {r|w}LENGTH[@ADDRESS] (the address the previous message's if left out)
 * and a write's DATA its LENGTH bytes, each a number that may end in = (it
 * fills the rest), + or - (the rest count up or down from it) or p (the
 * rest a pseudo-random sequence seeded by it). The messages' buffers point
 * into data, which has room for size bytes. Returns the number of
 * messages, or -1 with the reason in err.
 */
int parse_transfer(int argc, char *const argv[], bool all, struct pie_i2c_msg *msgs, unsigned max,
    uint8_t *data, size_t size, char *err, size_t errlen);

#endif /* _PIEBUS_TOOLS_COMMON_H_ */
