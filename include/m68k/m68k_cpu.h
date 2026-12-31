/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_cpu.h - MC68000 core state.
 *
 * Shaped like ppc_cpu.h and rv_hart.h: the hot state first, and the cpu
 * pointer the frontend hands out *is* this structure. What it models and
 * what it does not is in docs/frontend/m68k.md.
 */
#ifndef M68K_CPU_H
#define M68K_CPU_H

#include "emu/emu_backend.h"
#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"
#include "emu/emu_jit.h"

#include "m68k_code.h"
#include "m68k_types.h"
#if M68K_020
#include "m68020.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if EMU_HAVE_JIT
/*
 * What a block has already asked of devices, for the instruction that
 * started at `at`: if the interpreter has to run that instruction after
 * all, it is given these, in order, and the devices are not asked twice.
 */
#define M68K_DONE_MAX 4u
typedef struct {
    uint64_t at;
    bool noting;
    uint8_t n; /* of `was`; and of those, the ones given back already */
    uint8_t given; /* the same number, but while they are being given */
    struct {
        uint32_t addr;
        uint32_t val;
        uint8_t size;
        bool write;
        bool ok;
    } was[M68K_DONE_MAX];
} m68k_done_t;
#endif

typedef struct m68k_cpu {
    /* --- hot state: keep first --- */

    /* D0 to D7, then A0 to A7: the numbering of an index register and of
     * MOVEM's list, so neither has to choose between two arrays. r[15] is
     * the stack pointer of the mode the core is in. */
    uint32_t r[M68K_NREGS];
    uint32_t pc;

    /*
     * The condition codes: N Z V C at the top of the word (M68K_F_*), and
     * what else is in it means nothing: translated code on an ARM host
     * stores the host's whole word. X apart, 0 or 1. X is written by the
     * arithmetic and by nothing else -- MOVE, TST and the logicals leave
     * it -- so kept with the rest it would make each of those a read, a
     * merge and a write where they are now one store.
     */
    uint32_t ccr;
    uint32_t x;

#if EMU_HAVE_JIT
    /*
     * The clock as translated code has it: periods left until `until`,
     * counted down, so that each instruction is one subtraction and a
     * block's question -- does it fit before the deadline -- a compare
     * with a constant. `cycles` is until - left, and is brought up to date
     * wherever something else may read it (m68k_ir.c).
     */
    uint32_t left;
#endif

    struct emu_bus *bus;

    /*
     * Why the run loop has something to do before the next instruction,
     * a byte a reason, tested as one word: nothing else is asked on the
     * path of an instruction. Bytes and not bits because `irq` is set
     * from a host's interrupt handler, and a byte store cannot lose
     * another reason's.
     */
    union {
        uint32_t any;
        struct {
            uint8_t state; /* not running: stopped or halted       */
            uint8_t irq;   /* a line or the mask moved: look again */
            uint8_t trace; /* SR's T bit                           */
            uint8_t held;  /* the next words are not memory's now  */
        } why;
    } volatile attn;

    uint32_t sr_sys;   /* SR's T, S and I, in their places        */
    uint32_t other_sp; /* the stack pointer of the other mode     */

    /* --- counters --- */
    uint64_t retired;
    /*
     * Clock periods, by the manual's tables (m68k_decode.h): the time a
     * machine built round this core runs on. It moves with every
     * instruction, so a device read in the middle of a slice can say what
     * the time is. `bus_round` is 0, or 3 on a machine that starts every
     * bus cycle on a multiple of four clocks -- the ST, whose memory is
     * the video's every other time -- where an instruction of 6 or 10
     * takes 8 or 12; and an instruction starts on one, whatever moved the
     * clock before it. It and `timed` are the machine's, set as it is put
     * together: a translated block has both of them in its code, and is
     * not looked at again if they change.
     */
    uint64_t cycles;
    /*
     * m68k_run_until stops before the first instruction that would start
     * at or after this time. A device moves it closer from inside a store
     * to one of its registers, and the loop reads it after every
     * instruction, so nothing has to be told.
     */
    uint64_t deadline;
    /*
     * And what it did not say because the interrupt it would bring is
     * masked: `deadline` comes back to `held_until` when the mask falls
     * below `held_level`. 0: nothing is held back.
     */
    uint64_t held_until;
    uint32_t held_level;
    /*
     * When the last instruction ended, while what happened meanwhile is seen
     * to between two; 0 in one, whose access brought a device up to then.
     * The machine round this core says so (m68k_dma_writes).
     */
    uint64_t rested;
    uint32_t bus_round;
    bool timed; /* there is somebody to stop for: m68k_run_until's machine */
    /*
     * Memory that is a device to the bus because it answers the supervisor
     * alone, and is only memory to them: the ST's first 2 KB. NULL where
     * there is none.
     */
    uint8_t *super_host;
    uint32_t super_base;
    uint32_t super_size;
    /*
     * While why.held: the first word of the instruction at `run_at`, which
     * something wrote over as it ran, and may write behind next.
     */
    uint32_t run_at;
    uint16_t run_w;

#if EMU_HAVE_JIT
    /* --- the translator's (m68k_ir.c) --- */
    uint8_t jit_state;   /* the dispatcher's reason to go on, or not    */
    bool jit_blocked;    /* the interpreter's alone: stopped, or traced */
    uint32_t jit_gen;    /* what every block was made under             */
    uint32_t ir_charged; /* what blocks had the interpreter run         */
    uint64_t jit_ctx;    /* the mode, on a later part; else nothing     */
    uint64_t until;
    m68k_done_t done;
    m68k_code_t code;
#endif

    /* --- run control --- */
    emu_state_t state;
    /* A bus or address error is being taken: another one halts the core
     * (UM 6.3.9.1). */
    bool in_group0;
    /* Of a long word the bus refused, how far in the word was: 0 or 2. */
    uint8_t refused_at;
    /* The group of the exception last taken, which is what says whether
     * a trace exception follows it (UM 6.3.8). */
    uint8_t exc_group;
    const char *halt_why;
    uint32_t halt_pc;

    /*
     * The interrupt request lines, one a level, 1 to 7; what the three
     * IPL pins carry is the highest of them. Level 7 is not maskable and
     * is an edge: `nmi` is that edge, latched until it is taken.
     */
    volatile uint8_t line[8];
    volatile uint8_t nmi;
    /*
     * The words of what comes next that the 68000 had fetched before this
     * instruction stored over them, which are what it runs (UM 1.3 calls it
     * the prefetch, and says no more). Only while `attn.why.held`; an
     * address that is odd is none's. A word is in the entry of its address's
     * bit 1: the two there can be are side by side. The word after a RESET is
     * one too, on every model: what that pin does may take the memory away
     * from under the program (m68k_keep_next).
     */
    struct {
        uint32_t at;
        uint16_t w;
    } held[2];
    /*
     * The interrupt acknowledge cycle: the vector number a device answers
     * with. NULL is a board that ties VPA, where every level takes its
     * autovector.
     */
    uint32_t (*iack)(void *ctx, uint32_t level);
    void *iack_ctx;
    /* The RESET instruction's pin, which resets the devices and not the
     * core. NULL where nothing listens. */
    void (*reset_out)(void *ctx);
    void *reset_ctx;

    emu_syscall_fn syscall;
    void *syscall_user;
#if EMU_ENABLE_TRACE
    emu_trace_fn trace;
    void *trace_user;
#endif
#if M68K_020
    /* What a 68020 has more. Last, so that nothing before it moves: the
     * 68000's code, and what is translated for it, know no place in it. */
    m68020_t ext;
#endif
} m68k_cpu_t;

/* A 68020 or one after it. */
static inline bool m68k_is_later(const m68k_cpu_t *c)
{
#if M68K_020
    return c->ext.model != (uint8_t)M68K_MODEL_68000;
#else
    (void)c;
    return false;
#endif
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

void m68k_cpu_init(m68k_cpu_t *c, struct emu_bus *bus);
/* Supervisor, tracing off, mask 7, and `pc`. */
void m68k_cpu_reset(m68k_cpu_t *c, uint32_t pc);
/* The reset exception's own fetch: SSP from 0, the pc from 4. */
bool m68k_cpu_reset_vectors(m68k_cpu_t *c);

/* ------------------------------------------------------------------ */
/* The status register                                                 */
/* ------------------------------------------------------------------ */

static inline uint32_t m68k_get_ccr(const m68k_cpu_t *c)
{
    return ((c->ccr >> 28) & (M68K_CCR_N | M68K_CCR_Z)) |
           ((c->ccr >> 27) & M68K_CCR_V) | ((c->ccr >> 29) & M68K_CCR_C) | (c->x << 4);
}

static inline void m68k_set_ccr(m68k_cpu_t *c, uint32_t v)
{
    c->ccr = ((v & (M68K_CCR_N | M68K_CCR_Z)) << 28) | ((v & M68K_CCR_V) << 27) |
             ((v & M68K_CCR_C) << 29);
    c->x = (v >> 4) & 1u;
}

static inline uint32_t m68k_get_sr(const m68k_cpu_t *c)
{
    return c->sr_sys | m68k_get_ccr(c);
}

/* All sixteen bits: the stack pointer follows S, and the run loop is told
 * to look at what the mask and T now let through. */
void m68k_set_sr(m68k_cpu_t *c, uint32_t v);
/* Its system byte alone. */
void m68k_set_sys(m68k_cpu_t *c, uint32_t v);

/* The user stack pointer, from either mode. */
uint32_t m68k_get_usp(const m68k_cpu_t *c);
void m68k_set_usp(m68k_cpu_t *c, uint32_t v);

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/*
 * Groups 1 and 2: SR and `ret_pc` on the supervisor stack, and the vector.
 * `ret_pc` is the instruction itself for an illegal or privileged one and
 * the next for the traps, the trace and an interrupt.
 */
void m68k_exception(m68k_cpu_t *c, uint32_t vector, uint32_t ret_pc);

/*
 * Group 0: a bus error or an address error at `addr`. `access` is the
 * frame's first word -- M68K_G0_READ, M68K_G0_NOT_INSN and the function
 * code; the bits above them are the instruction's, `raw`. Taken while one
 * is being taken, the core halts.
 */
void m68k_group0(m68k_cpu_t *c, uint32_t vector, uint32_t addr, uint32_t access,
                 uint32_t raw, uint32_t ret_pc);

/* The function code of an access in the current mode. */
static inline uint32_t m68k_fc(const m68k_cpu_t *c, uint32_t space)
{
    return space | ((c->sr_sys & M68K_SR_S) >> 11); /* S to FC2 */
}

/* An interrupt line, from a device or a host's handler. */
void m68k_set_line(m68k_cpu_t *c, uint32_t level, bool on);
/* A level 7 edge. */
void m68k_set_nmi(m68k_cpu_t *c);

/* `n` clock periods, to the machine's bus. */
static EMU_ALWAYS_INLINE void m68k_spend(m68k_cpu_t *c, uint32_t n)
{
    c->cycles = (c->cycles + n + c->bus_round) & ~(uint64_t)c->bus_round;
}

/* What the run loop does when `attn` is not zero. */
typedef enum {
    M68K_LOOK_RUN,   /* the next instruction                     */
    M68K_LOOK_TRACE, /* the next instruction, then a trace       */
    M68K_LOOK_TOOK,  /* an interrupt was taken                   */
    M68K_LOOK_STOP,  /* stopped or halted: leave the loop        */
} m68k_look_t;
m68k_look_t m68k_look(m68k_cpu_t *c);
/* `w`, the word at `at`, is what runs there next, whatever is there then. */
void m68k_hold(m68k_cpu_t *c, uint32_t at);
void m68k_dma_near(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint64_t when);

/*
 * Before anybody but the processor writes `size` bytes at `addr`, at `when`
 * by the processor's clock. A 68000 may have fetched them already, and runs
 * what was there, once (`held`). The bytes that can be are near.
 */
static inline void m68k_dma_writes(m68k_cpu_t *c, uint32_t addr, uint32_t size,
                                   uint64_t when)
{
    if (EMU_UNLIKELY(((addr + size - 1u - c->pc) & M68K_ADDR_MASK) < 13u + size)) {
        m68k_dma_near(c, addr, size, when);
    }
}

void m68k_keep_next(m68k_cpu_t *c, uint32_t at, uint16_t w);

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/*
 * One access, of 1, 2 or 4 bytes; false when the bus refused it. The
 * address is any 32 bits and the low 24 are used. Alignment is the
 * caller's. A long word is two word cycles, the high one first, wherever
 * it is not plain memory: that is how a device sees it. The _down forms
 * are a long word whose low half goes first, which is how the 68000
 * writes back what it has read and does what is under a stack pointer.
 */
bool m68k_bus_read(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t *out);
bool m68k_bus_write(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t val);
bool m68k_bus_read_down(m68k_cpu_t *c, uint32_t addr, uint32_t *out);
bool m68k_bus_write_down(m68k_cpu_t *c, uint32_t addr, uint32_t val);

/* ------------------------------------------------------------------ */
/* Execution                                                           */
/* ------------------------------------------------------------------ */

struct m68k_insn;

/*
 * Execute one instruction whose words are w[0..]. True if it completed,
 * with c->pc where execution continues; false if it raised, with c->pc at
 * the handler. The whole semantics, once.
 */
bool m68k_exec(m68k_cpu_t *c, const struct m68k_insn *d, const uint16_t *w, uint32_t pc);

/* Condition `cc` (PRM table 3-19) of the current flags. */
bool m68k_cond(const m68k_cpu_t *c, uint32_t cc);

#if M68K_ATARI_ST
/*
 * The interpreter for a machine whose time is the processor's: as many as
 * `budget` instructions, and none that starts at c->deadline or later. A
 * loop of its own, so that the board that has no deadline does not ask.
 */
emu_run_reason_t m68k_run_until(m68k_cpu_t *c, uint32_t budget, uint32_t *retired);
#endif

extern const emu_backend_t m68k_backend_interp;
#if EMU_HAVE_JIT
extern const emu_backend_t m68k_backend_jit;
#endif
extern const emu_backend_t *m68k_backend;

#ifdef __cplusplus
}
#endif

#endif /* M68K_CPU_H */
