/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_code.h - what translated code was made from, and what it may reach.
 *
 * A 68000 has no instruction cache and so no instruction to say that code
 * has changed: a program writes over its own and goes on, and on the
 * machines this frontend is for they do -- an address in a loop's
 * instruction, a routine unpacked over the last one. So the words a block
 * was made from are marked, and a store to a marked word discards what was
 * made of its page. A store that translated code makes by itself reaches
 * no page that has a marked word in it.
 *
 * **A word at a time on a host**, because an assembler program keeps its
 * variables between its routines: sixty-four bytes at a time, each store
 * to one of those would be a store into code.
 *
 * And a word written over again and again -- a loop's address, a routine's
 * operand -- is not made part of any block, and nothing marks it: a block
 * reads an operand's as it is when it comes to it, and hands an instruction
 * whose first word it is to the interpreter (m68k_code_restless).
 *
 * The later parts have an instruction cache, a CACR to empty it with, and
 * programs that do not; so the same is done for them, and none of theirs is
 * a flush. What they have more is a memory management unit: **a word is
 * marked where it is on the bus**, since a store comes to it by whatever
 * address it has, and beside each page is the one address that blocks were
 * made of it at, which is what they are kept by.
 */
#ifndef M68K_CODE_H
#define M68K_CODE_H

#include "emu/emu_bus.h"
#include "emu/emu_dtlb.h"
#include "emu/emu_ir.h"
#include "emu/emu_jit.h"

#include "m68k/m68k_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Whether blocks may reach memory through a table of pages. A board has
 * its RAM in one window and no room for the table: once there is code in
 * that RAM, every store there is the helper's. -DM68K_BOARD_CODE=1 is
 * that on a host, for the tests (build-matrix.sh, host-m68k-board).
 */
#ifndef M68K_BOARD_CODE
#define M68K_BOARD_CODE 0
#endif
#if defined(EMU_HOST_JIT_X86_64) && !M68K_BOARD_CODE
#define M68K_DTLB 1
#else
#define M68K_DTLB 0
#endif

#define M68K_DTLB_ENTRIES 256u
#define M68K_DTLB_PAGE_MASK ((1u << EMU_DTLB_PAGE_SHIFT) - 1u)
/* The user's and the supervisor's, which a memory management unit tells
 * apart; a 68000 has the first. */
#define M68K_DTLB_TABLES (M68K_020 ? 2u : 1u)

/* In the core's state, where translated code finds it. */
typedef struct m68k_code {
    uint32_t epoch; /* the bus's, when the pages were looked up         */
    bool on; /* some word is marked: a store has to ask          */
    bool hit; /* a store found one, since this was last cleared   */
    bool in_ram; /* code in RAM has been translated                  */
    uint8_t guard; /* the same, as the byte an inlined store looks at  */
#if M68K_DTLB
    emu_dtlb_entry_t dtlb[M68K_DTLB_TABLES][M68K_DTLB_ENTRIES];
#endif
} m68k_code_t;

struct m68k_cpu;

/* Nothing marked, nothing known of any page, and every block discarded:
 * after a reset, a new image, or a change of what is mapped where. */
void m68k_code_forget(struct m68k_cpu *c);
#if M68K_020
/* Every block and every page, but not which words are written over all the
 * time: what an address stands for has changed. */
void m68k_code_remapped(struct m68k_cpu *c);
/*
 * The same said of a 68040's tables, whose every change is followed by one of
 * these, two at each switch from one process to another: any page's entry, one
 * page's, or the user's root. The blocks stay unless a page that some were made
 * of is not where it was.
 */
typedef enum { M68K_TABLES_ANY, M68K_TABLES_PAGE, M68K_TABLES_USER } m68k_tables_t;
void m68k_code_tables(struct m68k_cpu *c, m68k_tables_t what, uint32_t page);
/* Whose addresses the program's are: a block is for one of them. The
 * supervisor's are 1, and a 68040's user's the root of their tables. */
uint32_t m68k_code_space(const struct m68k_cpu *c);
/* A block is being made of the page `pc` is in, which is there on the bus. */
void m68k_code_from(struct m68k_cpu *c, uint32_t pc, uint32_t phys);
/* There was nothing at an address to make one of. */
void m68k_code_none(void);
#endif

/* Plain memory at `a` on the bus -- and all `size` bytes of it -- or NULL.
 * The supervisor's own is only while it is one that asks, and `*region`,
 * which has to be NULL before, is left so. */
uint8_t *m68k_code_plain(struct m68k_cpu *c, uint32_t a, uint32_t size,
                         bool store, const emu_region_t **region);

/* How a block about to be made reaches memory. */
void m68k_code_window(struct m68k_cpu *c, emu_ir_block_t *b);

/* Where the bytes at an address of the program's are, if a block would find
 * them there without asking; or NULL, which says nothing. */
uint8_t *m68k_code_reached(const struct m68k_cpu *c, uint32_t addr, uint32_t bytes,
                           bool store);

/* An access to `addr`, all 32 bits of it, was plain memory at `phys` in
 * `r`, a store or not: the next one to its page may be made without asking.
 * Not if `r` is NULL. */
void m68k_code_reach(struct m68k_cpu *c, uint32_t addr, uint32_t phys, bool store,
                     const emu_region_t *r);

/* A block is being made of code in RAM. */
void m68k_code_in_ram(struct m68k_cpu *c);
/* And holds what [lo, hi) said, which is `pc` to the program. */
void m68k_code_mark(struct m68k_cpu *c, uint32_t lo, uint32_t hi, uint32_t pc);

/* Whether any of the bytes, on the bus as all of these are, is marked. */
bool m68k_code_at(const struct m68k_cpu *c, uint32_t a, uint32_t size);
/* The bytes were written, by anything but a block. */
void m68k_code_wrote(struct m68k_cpu *c, uint32_t a, uint32_t size);
/* Which of the words there have been written over too often to be worth
 * translating: a bit each, the first the lowest. */
uint32_t m68k_code_restless(uint32_t at, uint32_t words);

#ifdef __cplusplus
}
#endif

#endif /* M68K_CODE_H */
