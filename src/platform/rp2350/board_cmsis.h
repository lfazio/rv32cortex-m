/* SPDX-License-Identifier: Apache-2.0 */
/*
 * board_cmsis.h - this part's CMSIS device header, under a fixed name.
 *
 * One line, and it exists because the shared sources cannot spell the
 * part: src/platform/mcu/cache.c is compiled for every Cortex-M and
 * needs __DCACHE_PRESENT, which lives behind a header whose name changes
 * with the family. Each platform directory is first on the include path,
 * so this resolves to the right one.
 *
 * This part: Cortex-M33, no cache in the core. The 16 KB in front of the
 * flash (XIP) is on the far side of the bus, holds nothing a guest can
 * write -- the image is served read-only -- and needs no maintenance.
 */
#ifndef BOARD_CMSIS_H_
#define BOARD_CMSIS_H_

#include "RP2350.h"

#endif /* BOARD_CMSIS_H_ */
