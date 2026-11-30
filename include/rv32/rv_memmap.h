/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_memmap.h - Where the RISC-V platform devices sit in the guest map.
 *
 * The RAM, ROM, console and passthrough windows are the same for every
 * frontend and live in emu/emu_memmap.h, which this header includes. What
 * is here is the part only a RISC-V guest has:
 *
 *   0x0200_0000  CLINT          virtual   timer + software interrupt
 *   0x0C00_0000  APLIC          virtual   external interrupts from real IRQs
 *   0x0D00_0000  trace encoder  virtual   E-Trace, TCI chapter 6
 *   0x0D01_0000  trace RAM sink virtual   TCI chapter 7, into guest memory
 */
#ifndef RV32_RV_MEMMAP_H
#define RV32_RV_MEMMAP_H

#include "emu/emu_memmap.h"

#define RV_GUEST_CLINT_BASE 0x02000000u
#define RV_GUEST_ACLINT_MSWI_BASE RV_GUEST_CLINT_BASE
#define RV_GUEST_ACLINT_MTIMER_BASE (RV_GUEST_CLINT_BASE + 0x4000u)

#define RV_GUEST_APLIC_BASE 0x0C000000u

/*
 * E-Trace through the Trace Control Interface (docs/trace.md): the
 * hart's trace encoder, and the RAM sink its packets go to.
 */
#define RV_GUEST_TRACE_ENCODER_BASE 0x0D000000u
#define RV_GUEST_TRACE_RAM_BASE 0x0D010000u

/*
 * The test finisher (include/emu/emu_finisher.h): what a supervisor
 * payload powers the machine off through, named as a syscon in
 * boot/rv32-emu.dts. QEMU virt's address for one, as the rest of this
 * map already is.
 */
#define RV_GUEST_FINISHER_BASE 0x00100000u

#endif /* RV32_RV_MEMMAP_H */
