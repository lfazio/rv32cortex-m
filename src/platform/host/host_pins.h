/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_pins.h - where the guest part's outputs are reported (host_pins.c).
 */
#ifndef HOST_PINS_H
#define HOST_PINS_H

#include <stdbool.h>

/* "HOST:PORT". False if that names nowhere to send. */
bool host_pins_open(const char *where);

#endif /* HOST_PINS_H */
