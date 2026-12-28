/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_trace.h - E-Trace instruction trace, through the RISC-V Trace
 * Control Interface: an encoder and a RAM sink (docs/trace.md).
 *
 * The hart reports what it does -- each instruction at its fetch, each
 * trap as it is taken -- only while the encoder is tracing, behind the
 * one branch every optional feature of the fetch shares (fetch_guard).
 * The encoder turns that into the hart-to-encoder interface's rows
 * (RHTI), runs E-Trace's reference algorithm over them and writes the
 * packets, framed by the encapsulation, into the sink's buffer in guest
 * memory.
 *
 * Translated code reports less: a block built while tracing reports
 * each control transfer it makes -- the branch's outcome, the jump's
 * target -- and the encoder walks the image from where the hart was to
 * it, making the rows the interpreter would have made (stage 2).
 */
#ifndef RV32_RV_TRACE_H
#define RV32_RV_TRACE_H

#include <stdbool.h>
#include <stdint.h>

#include "emu/emu_bus.h"

struct rv_hart;

/*
 * Data trace (stage 3): RV_ETRACE_DATA is the build's choice to have it,
 * RV_ETRACE_DATA_CODE whether it is compiled -- a host build's always is,
 * for the tests, and is asked by EMU_ETRACE_DATA.
 */
#ifndef RV_ETRACE_DATA
#define RV_ETRACE_DATA 0
#endif
#ifndef RV_ETRACE_DATA_CODE
#define RV_ETRACE_DATA_CODE RV_ETRACE_DATA
#endif

/* RHTI 1.0, table 13: what an access is (dtype). */
enum {
    RV_DT_LOAD = 0,
    RV_DT_STORE = 1,
    RV_DT_MMA_LOAD = 2, /* of an instruction that makes several */
    RV_DT_MMA_STORE = 3,
    RV_DT_CSR_RW = 4,
    RV_DT_CSR_RS = 5,
    RV_DT_CSR_RC = 6,
    RV_DT_CAS_FAIL = 7,
    RV_DT_SWAP = 8,
    RV_DT_ADD = 9,
    RV_DT_AND = 10,
    RV_DT_OR = 11,
    RV_DT_XOR = 12,
    RV_DT_MAX = 13,
    RV_DT_MIN = 14,
    RV_DT_SC_FAIL = 15,
};

/* One access of the hart's: the virtual address, the value loaded or
 * stored, and an atomic's or a CSR's operand. */
typedef struct rv_trace_access {
    uint64_t data;
    uint64_t operand;
    uint32_t addr;
    uint8_t dtype;
    uint8_t size; /* log2 of its bytes */
} rv_trace_access_t;

/* The most accesses one instruction makes: a group of eight vector
 * registers, a byte at a time. */
#define RV_TRACE_HELD_MAX 128u

/* One row of the hart-to-encoder interface, a single retirement. */
typedef struct rv_trace_row {
    uint32_t iaddr;
    uint32_t tval;
    uint8_t itype; /* RHTI itype, itype_width_p 3 */
    uint8_t priv;
    uint8_t cause;
    uint8_t iretire;   /* instructions retired: 0 or 1 */
    uint8_t ilastsize; /* 0 for 2 bytes, 1 for 4 */
    uint8_t trigger;   /* RHTI trigger[2:0]: on, off, notify (rv_trig.c) */
    bool qualified;
} rv_trace_row_t;

typedef struct rv_trace {
    struct rv_hart *hart;
    emu_bus_t *bus;

    /* the encoder's registers (TCI chapter 6) */
    uint32_t te_control;

    /* the RAM sink's (TCI chapter 7) */
    uint32_t ram_control;
    uint32_t ram_start;
    uint32_t ram_limit;
    uint32_t ram_wp; /* bit 0 is trRamWrap */
    uint32_t word;   /* bytes not yet written, LSB first */
    uint32_t nbytes;

    /* the hart side: the instruction fetched last, waiting for the next;
     * its row is pipe[rows & 3], and kind what its encoding says it is */
    bool open;
    uint8_t kind;
    uint16_t insn_lo, insn_hi;

    /* the reference algorithm (E-Trace chapter 9) */
    bool tracing;
    /* A ring, row k of the session at pipe[k & 3]: the three the
     * algorithm reads -- previous, current, next -- and the open one.
     * Each row is written where it stays; none is copied. */
    rv_trace_row_t pipe[4];
    uint32_t rows; /* rows pushed */
    uint32_t win;  /* the last three rows' classes, a byte each, next lowest */
    uint32_t branches;
    uint32_t branch_map; /* bit i the i-th oldest: 0 taken, 1 not */
    uint32_t resync_count;
    uint32_t resync_max;
    uint32_t last_addr;
    bool trap_reported;
    bool updiscon; /* as the last encode computed it */
    bool notify;   /* the same */
    uint8_t reported; /* whether that encode reported the row, and why */

    uint32_t packets; /* sent since tracing began */

    /*
     * Where translated code has taken the hart: the next instruction to
     * walk to the next report, the trap or the interpreted instruction.
     * Known after a report, a trap's entry and an interpreted stretch
     * (rv_trace_resume); unknown while the interpreter feeds the rows
     * itself, and from tracing's start until the hold ends.
     */
    bool walk;
    uint32_t walk_pc;
    /* For the tests (EMU_ETRACE_LOG): what stage 2 did, and whether the
     * walk ever missed where it was going. */
    uint32_t reports;
    uint32_t walked;
    uint32_t lost;
    uint32_t walk_exc;  /* exceptions, interrupts and a stop that ended */
    uint32_t walk_irq;  /* a walk: met where translated code ran */
    uint32_t walk_stop;

#if RV_ETRACE_DATA_CODE
    /* data trace (E-Trace chapter 15) */
    uint32_t te_data;  /* trTeDataControl */
    uint32_t dopts;    /* its options, as the last support packet said them */
    bool dtracing;
    bool dlost;        /* a packet the sink did not take: dloss */
    bool mma;          /* the instruction makes several accesses */
    uint8_t pend;      /* the stops held for this instruction, PEND_* */
    /* The last address and value sent of each size, what the next is
     * compressed against; bit n of a mask set once there is one. */
    uint8_t dvalid_addr, dvalid_value;
    uint32_t dlast_addr[4]; /* as the packet has it: shifted if aligned */
    uint64_t dlast_value[4];
    /* The accesses of the instruction under way, while whether they are
     * traced is still to be known: a trigger may start it at this
     * instruction, or have ended it at the one before. */
    uint32_t nheld;
    rv_trace_access_t held[RV_TRACE_HELD_MAX];
#endif
} rv_trace_t;

#define RV_TRACE_ENCODER_SIZE 0x1000u
#define RV_TRACE_RAM_SIZE 0x1000u

extern const emu_dev_ops_t rv_trace_encoder_ops;
extern const emu_dev_ops_t rv_trace_ram_ops;

void rv_trace_init(rv_trace_t *t, struct rv_hart *h, emu_bus_t *bus);

/* From the hart, while tracing: an instruction at its fetch (pc and the
 * address the bus reads it at), and a trap as it is taken. */
void rv_trace_fetch(struct rv_hart *h, uint32_t pc, uint32_t fpc);
void rv_trace_trap(struct rv_hart *h, uint32_t cause, uint32_t tval, uint32_t epc);

#if RV_ETRACE_DATA_CODE
/* From the hart, while RV_ETRACE_DATA_WATCH: an access that was made --
 * `size` the log2 of its bytes; a load or a store of an instruction that
 * makes several is told from the instruction. */
void rv_trace_data(struct rv_hart *h, uint32_t dtype, uint32_t size, uint32_t addr,
                   uint64_t data, uint64_t operand);
#endif

/* From a block built while tracing: the control transfer at `pc` -- for a
 * conditional branch `v` is 1 if taken, for a jump its target. */
void rv_trace_jit(struct rv_hart *h, uint32_t pc, uint32_t v);

/* The hart is at h->pc: after a trap's entry, and after the interpreter
 * ran (the JIT's after_interp). Ends the hold tracing starts with. */
void rv_trace_resume(struct rv_hart *h);

/*
 * Sdtrig's trace actions, as the hart gives them to the encoder (RHTI
 * 1.0, 2.2.4): `sig`, trigger[2:0] -- on, off, notify -- of the
 * instruction at `pc`, run at `priv`, which retired with `next` its
 * successor; `held` if tracing went on past a trace-off for it.
 * True if it holds a stop for the instruction after (rv_trig.c).
 */
bool rv_trace_trigger(struct rv_hart *h, uint32_t sig, uint32_t pc, uint32_t priv,
                      uint32_t next, bool held);

#endif /* RV32_RV_TRACE_H */
