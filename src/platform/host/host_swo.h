/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_swo.h - the guest's trace pin, on a port or in a file (host_swo.c).
 */
#ifndef HOST_SWO_H
#define HOST_SWO_H

#include "emu/emu_cpu.h"

#include <stdbool.h>

/*
 * The pin, or the `parallel` port. `where` is a port of localhost's if it is a number, and a file's name if not.
 * With `wait`, returns once somebody has come to the port. False, having said
 * why, if there is nowhere, or no pin.
 */
bool host_swo_start(emu_system_t *sys, bool parallel, const char *where, bool wait);

#endif /* HOST_SWO_H */
