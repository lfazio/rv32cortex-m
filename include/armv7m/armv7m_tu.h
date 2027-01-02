/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_tu.h - the trace units of a Cortex-M7, an M33 and an M55: the DWT, the ITM
 * and the TPIU (armv7m_tu.c), and the ETM (armv7m_etm.c); docs/trace.md.
 *
 * **What they cost a guest that leaves them alone is a test where the run
 * loop begins, one at an exception's entry and one at its return.** The
 * registers are a device on the bus; everything else is arranged so that the
 * loop never asks:
 *
 *   - the time is instructions retired, which the loop counts in a register and
 *     a block when it ends. A register that needs it to the instruction refuses
 *     the access the first time (ARMV7M_X_AGAIN), and the loop writes the count
 *     down and ends, and the instruction is made again in a run of its own;
 *   - what has to see each access or a moment of the cycle counter is run by
 *     armv7m_tu_run, an instruction or a stretch at a time. The JIT stands aside
 *     while that is so (`jit_blocked`), and the bus's fast paths are emptied so that
 *     each access reaches the checked functions. An exception is said as it is
 *     taken, by either, which between two blocks is where the block ends;
 *   - but an ETM that wants to know of branches alone is told of them by
 *     translated code (`traced`), whose blocks are for that and no other time.
 */
#ifndef ARMV7M_TU_H
#define ARMV7M_TU_H

#include "armv7m/armv7m_decode.h"

#include "emu/emu_cpu.h"

#include <stdbool.h>
#include <stdint.h>

/* The Cortex-M0+ alone has none of them: it has an MTB (armv6m_mtb.h), for which the
 * core asks itself the same few things. */
#ifndef EMU_ARMV7M_TU
#define EMU_ARMV7M_TU 1
#endif
#define ARMV7M_TU ((EMU_GUEST_ARCH_ARMV7M || ARMV8M_ANY) && EMU_ARMV7M_TU)
#define ARMV6M_MTB (EMU_GUEST_ARCH_ARMV6M && EMU_ARMV7M_TU)
#define ARMV7M_UNITS (ARMV7M_TU || ARMV6M_MTB)

/* Who asks a register, and whether `retired` is right as they do. */
enum {
    ARMV7M_TU_OUT = 0, /* nothing runs: a debugger, or the platform */
    ARMV7M_TU_LOOSE,   /* the guest, in the middle of a count       */
    ARMV7M_TU_EXACT    /* the guest, with the count written down    */
};

/* The few things the core reads; the units' own state is armv7m_tu.c's. */
typedef struct {
    uint8_t mode;    /* ARMV7M_TU_*                                        */
    bool watch;      /* armv7m_tu_run runs, and not the loop by itself     */
    bool watching;   /* ...and is running it now                           */
    bool own;        /* ...for one of these units, and not a breakpoint    */
    bool aside;      /* and translated code cannot, in its place           */
    bool traced;     /* it can, and tells the ETM of each branch           */
    bool data;       /* each access is to be told (armv7m_tu_access)       */
    bool exceptions; /* each entry, exit and return is                     */
    bool again;      /* an access has been refused for want of the time    */
    bool once;       /* one instruction more by itself, the count written   */
    uint32_t pc;     /* of the instruction that accesses are now made by;
                      * of the one stepped, in a block that is traced      */
} armv7m_tu_hot_t;

struct armv7m_cpu;

/* Where the trace pin's bytes go, or the parallel port's; NULL for nowhere. */
void armv7m_tu_set_swo(struct armv7m_cpu *c, bool parallel, emu_swo_fn fn, void *ctx);

void armv7m_tu_reset(struct armv7m_cpu *c);

/* A reset that the guest asked for, at the pc where it did, which these units
 * sleep through; and the core about to run again, which is exception 1. */
void armv7m_tu_sleeps(const struct armv7m_cpu *c);
void armv7m_tu_started(struct armv7m_cpu *c);
/* The run is over: the time is told, and the bytes are handed on. */
void armv7m_tu_slice(struct armv7m_cpu *c);
/* Between two of translated code's blocks, when the core's count is the time:
 * for an exception that comes now, or that ended the block (`exceptions`). */
void armv7m_tu_between(const struct armv7m_cpu *c);
/* The core locks up over the instruction at `pc` (`traced`). */
void armv7m_tu_locks_up(const struct armv7m_cpu *c, uint32_t pc);
void armv7m_tu_stops_in(const struct armv7m_cpu *c);
/* What they watch is to be worked out again: for armv7m_debug.c, whose breakpoints
 * and steps are watched for with them; and the instruction at `pc` is about to come to
 * one of those. */
void armv7m_tu_look(struct armv7m_cpu *c);
void armv7m_tu_before(struct armv7m_cpu *c, uint32_t pc);
/* armv7m_run, with the units watching. */
emu_run_reason_t armv7m_tu_run(struct armv7m_cpu *c, uint32_t budget,
                               uint32_t *retired);

/* DEMCR.TRCENA, which the System Control Space has. */
bool armv7m_tu_enabled(void);
void armv7m_tu_enable(struct armv7m_cpu *c, bool on);

/* An access made, of 1, 2 or 4 bytes. */
void armv7m_tu_access(struct armv7m_cpu *c, uint32_t addr, uint32_t size,
                      uint32_t v, bool write);
/* One that the bus refused (ARMv8-M's alone); and where an M55's next are to be taken
 * together, `room` bytes from `addr` by elements of `size`, some of which may never
 * come. */
void armv7m_tu_refused(struct armv7m_cpu *c, uint32_t addr, uint32_t size,
                       uint32_t v, bool write);
void armv7m_tu_vector(struct armv7m_cpu *c, uint32_t addr, uint32_t room,
                      uint32_t size, bool write);

/* The first three are what the DWT's packets say; the last, that the FPU's
 * registers are being put in the frame that had been left waiting for them. */
enum {
    ARMV7M_TU_ENTER = 1,
    ARMV7M_TU_EXIT = 2,
    ARMV7M_TU_RETURN = 3,
    ARMV7M_TU_LAZY
};
void armv7m_tu_exception(struct armv7m_cpu *c, uint32_t what, uint32_t exc);
/* Where the exception that is about to be entered returns to. */
void armv7m_tu_from(struct armv7m_cpu *c, uint32_t pc);

/* 0xE000_0000, the ITM, the DWT and the FPB, which is armv7m_debug.c's; and 0xE004_0000,
 * the TPIU, and the ETM. */
#define ARMV7M_TU_BASE 0xE0000000u
#define ARMV7M_TU_SIZE 0x3000u
#define ARMV7M_TPIU_BASE 0xE0040000u
#define ARMV7M_TPIU_SIZE 0x2000u
extern const struct emu_dev_ops armv7m_tu_ops;
extern const struct emu_dev_ops armv7m_tpiu_ops;

#endif /* ARMV7M_TU_H */
