/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_ir.h - the MC68000 frontend's IR lowering.
 *
 * What a host backend needs from this frontend: how to turn guest
 * instructions into IR, and where the guest keeps its registers, its
 * flags and its pc. Nothing here names a host.
 */
#ifndef M68K_IR_H
#define M68K_IR_H

#include "emu/emu_ir.h"

#include "m68k/m68k_decode.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Lower a run of guest instructions starting at `pc` into `b`, and return
 * how many were folded in -- 0 if there is no plain memory to read them
 * from, which is ordinary rather than an error.
 */
uint32_t m68k_ir_translate(emu_cpu_t *cpu, uint32_t pc, emu_ir_block_t *b);

/* Where this guest's state lives, for emu_ir_lower and emu_ir_interp. */
extern const emu_ir_target_t m68k_ir_target;

/* Everything a host's jit.c needs from this frontend. */
extern const emu_ir_frontend_t m68k_ir_frontend;

/*
 * How each instruction put in a block was handled: lowered, or handed to
 * the interpreter by a call from inside it. The framework counts the two
 * alike.
 */
typedef struct m68k_ir_stats {
    uint64_t native;
    uint64_t helper;
    uint64_t restless; /* of `helper`: written over too often */
    uint32_t helper_by_op[M68K_OP_COUNT];
    /* Accesses to devices, from blocks that went on. */
    uint64_t asked;
    /* Accesses to plain memory that no block made by itself: few, or what a
     * block may reach is not what the program uses. */
    uint64_t called;
    /* And what blocks then had the interpreter run: an instruction an
     * access of which was a reason to stop, and what came after it if it is
     * a loop that waits, one of `helper`'s, and the instructions left before
     * a deadline a block did not fit in front of. */
    uint64_t whole;
    uint64_t whole_insns;
    uint64_t steps;
    uint64_t short_blocks;
    uint64_t short_insns;
    /* Instructions of loops that wait, whose turns were made at once. */
    uint64_t waited;
    /* What a 68040 is told of its tables, and how often it moved code. */
    uint64_t tables;
    uint64_t tables_moved;
} m68k_ir_stats_t;

const m68k_ir_stats_t *m68k_ir_get_stats(void);
/* One of `tables`, or of `tables_moved`. */
void m68k_ir_count_tables(bool moved);

/* The most instructions a block may have, from here on: 1 for a test that
 * asks what each does by itself. 0 is the usual. */
void m68k_ir_set_block_most(uint32_t insns);

/* Retire the blocks made of [lo, hi], inclusive (emu_ir_jit.c). */
void m68k_jit_invalidate_range(uint32_t lo, uint32_t hi);

#ifdef __cplusplus
}
#endif

#endif /* M68K_IR_H */
