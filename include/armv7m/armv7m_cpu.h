/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_cpu.h - ARMv7E-M as a *guest*.
 *
 * The fourth frontend, and the one with a motive the others did not
 * have: **it is how the Thumb-2 backend becomes testable without
 * hardware.** That backend can only be validated by flashing a board
 * and reading a UART -- three of the JIT bugs this project has found
 * were live for months because no host suite could reach them. With a
 * Cortex-M guest, an x86 host can run the firmware that contains the
 * Thumb-2 emitter, and the emitted code executes inside this
 * interpreter.
 *
 * **Named armv7m, not thumb2, and the prefix matters.** `src/backend/
 * thumb2/` owns every `t2_` symbol in the tree -- t2_add, t2_emit32,
 * t2_patch_branch -- and those are an *encoder*. This is a decoder.
 *
 * **The reference is a real Cortex-M7, not the manual alone.** Where the
 * architecture leaves a choice to the implementation, this frontend makes
 * the one the Nucleo-F746ZG's core makes -- four priority bits, eight MPU
 * regions, 128 interrupt lines, FPv5 single precision, CPUID 0x410FC271
 * -- because tests/armv7m-diff runs the same programs on that board and
 * compares. A choice made differently would be a mismatch the comparison
 * could not tell from a bug.
 *
 * **And the same sources are an ARMv8-M Mainline core**, the frontend
 * `armv8m`: a Cortex-M33 without its Security Extension, its reference
 * the RP2350's in the Non-secure state. The two share the instruction
 * set but for a few encodings, the register file, the NVIC and SysTick;
 * they differ in the MPU, in how an exception is entered and left
 * (armv8m_exc.c), in the stack limits, and in what each part's core
 * chose. armv7m_is_v8 says which one a core is, and costs nothing in a
 * build of one of them.
 *
 * **And an ARMv8.1-M one, `armv81m`**: a Cortex-M55, again without its
 * Security Extension, whose reference is the STM32N6's. Everything of
 * ARMv8-M is true of it -- armv7m_is_v8 says yes -- and it adds the
 * vector extension, half and double precision, and the low-overhead
 * loops (armv81m.c, armv81m_mve.c, armv81m_fp.c), behind armv7m_is_v81.
 *
 * **And `armv8m-tz`**: ARMv8-M's core with its Security Extension, the
 * whole Cortex-M33 of an RP2350 -- two states, each with a bank of the
 * special registers and most of the System Control Space, the memory
 * attribution that says which is which, and the gates between them
 * (armv8m_tz.c, armv8m_tz_scs.c), behind armv7m_is_tz. What
 * `armv8m` is, it is in either state; the frontends differ in that one
 * starts in the Secure state and the other has none.
 *
 * **And, the other way, `armv6m`**: a Cortex-M0+, which has less of
 * everything -- no thirty-two-bit instructions but six, no IT, no FPU, one
 * fault, thirty-two interrupts of four priorities, and no access that is
 * not aligned. What it is without is refused in front of the code that
 * would do it (armv6m_has16, armv6m_has32, armv6m.c), behind armv7m_is_v6.
 * It has no board to ask: the manual alone.
 */
#ifndef ARMV7M_CPU_H
#define ARMV7M_CPU_H

#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"

#include "armv7m/armv7m_decode.h"

#include <stdbool.h>
#include <stdint.h>

/* Cores a run may have (armv7m_mp.h): CMakeLists.txt's to say. */
#ifndef ARMV7M_CORE_COUNT
#define ARMV7M_CORE_COUNT 1
#endif

/* A tool or a test compiled apart from the library names one of them. */
#ifndef EMU_GUEST_ARCH_ARMV7M
#define EMU_GUEST_ARCH_ARMV7M 1
#endif

#include "armv7m/armv6m_mtb.h"
#include "armv7m/armv7m_debug.h"
#include "armv7m/armv7m_tu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARMV7M_NREGS 16u /* r0-r12, sp, lr, pc */
#define ARMV7M_SP 13u
#define ARMV7M_LR 14u
#define ARMV7M_PC 15u

/* APSR, in the bit positions the architecture puts them. */
#define ARMV7M_N (1u << 31)
#define ARMV7M_Z (1u << 30)
#define ARMV7M_C (1u << 29)
#define ARMV7M_V (1u << 28)
#define ARMV7M_Q (1u << 27)
#define ARMV7M_GE_SHIFT 16
#define ARMV7M_GE_MASK (0xFu << ARMV7M_GE_SHIFT)
#define ARMV7M_APSR_MASK 0xF80F0000u

/* EPSR.T -- Thumb state. Clearing it is a UsageFault, not a mode switch:
 * an ARMv7-M core has no ARM state to switch to. */
#define ARMV7M_T (1u << 24)

/* IPSR: the number of the exception being handled, 0 in Thread mode. */
#define ARMV7M_IPSR_MASK 0x1FFu

/*
 * ITSTATE, and it lives **in xpsr at the two places the architecture
 * puts it** rather than in a field of its own: IT[1:0] in bits 26:25 and
 * IT[7:2] in bits 15:10. An exception stacks xPSR whole, ITSTATE
 * included, so keeping one copy is what makes an interrupted IT block
 * resume intact without anything remembering to compose it.
 */
#define ARMV7M_IT_LO_MASK (3u << 25)
#define ARMV7M_IT_HI_MASK (0x3Fu << 10)

static inline uint32_t armv7m_it_get(uint32_t xpsr)
{
    return ((xpsr >> 25) & 3u) | (((xpsr >> 10) & 0x3Fu) << 2);
}

static inline uint32_t armv7m_it_put(uint32_t xpsr, uint32_t it)
{
    return (xpsr & ~(ARMV7M_IT_LO_MASK | ARMV7M_IT_HI_MASK)) |
           ((it & 3u) << 25) | (((it >> 2) & 0x3Fu) << 10);
}

/*
 * In an IT block exactly when the low four bits are non-zero -- the
 * architecture's own test, and not "the condition field is non-zero":
 * EQ is condition 0b0000, so a block led by `IT EQ` would read as no
 * block at all.
 */
/*
 * IT[3:0] non-zero, read where the bits sit -- IT[1:0] at xPSR[26:25],
 * IT[3:2] at [11:10] -- rather than the field assembled and masked,
 * which the interpreter paid on every instruction (2.7% on the F746).
 */
static inline bool armv7m_in_it(uint32_t xpsr)
{
    return (xpsr & ((3u << 25) | (3u << 10))) != 0u;
}

/* FPSCR's bits a write may change: N Z C V, AHP DN FZ RMode, and the
 * cumulative exception flags (B1.4.3). VMSR and a debugger alike. */
#define ARMV7M_FPSCR_WRITABLE 0xF7C0009Fu
/* ...and on ARMv8.1-M, with QC, FZ16 and LTPSIZE. */
#define ARMV81M_FPSCR_WRITABLE 0xFFCF009Fu

/* CONTROL */
#define ARMV7M_CONTROL_NPRIV 1u
#define ARMV7M_CONTROL_SPSEL 2u
#define ARMV7M_CONTROL_FPCA 4u
#define ARMV8M_CONTROL_SFPA 8u /* Secure FP context: the Secure state's alone */

/* ---- exception numbers ---- */
#define ARMV7M_EXC_RESET 1u
#define ARMV7M_EXC_NMI 2u
#define ARMV7M_EXC_HARDFAULT 3u
#define ARMV7M_EXC_MEMMANAGE 4u
#define ARMV7M_EXC_BUSFAULT 5u
#define ARMV7M_EXC_USAGEFAULT 6u
#define ARMV8M_EXC_SECUREFAULT 7u
#define ARMV7M_EXC_SVCALL 11u
#define ARMV7M_EXC_DEBUGMON 12u
#define ARMV7M_EXC_PENDSV 14u
#define ARMV7M_EXC_SYSTICK 15u
#define ARMV7M_EXC_EXTERNAL 16u

/*
 * 128 interrupt lines, which is what the F746's ICTR reports (INTLINESNUM
 * 3: four banks of 32). The part wires 98 of them; the rest pend and
 * enable like any other, which is also what the board does.
 */
#if ARMV81M_ANY
#define ARMV7M_NIRQ 224u /* the STM32N6's Cortex-M55: INTLINESNUM 6 */
#else
#define ARMV7M_NIRQ 128u
#endif

/*
 * ...of which the F746 wires 98, and the rest are RAZ/WI: writing all
 * ones to ISER3 reads back 0x00000003 on the board. ICTR still says four
 * banks, because that is the register's granularity.
 */
#define ARMV7M_NIRQ_IMPL 98u
/* ARMv6-M has one bank of them, and no more. */
#define ARMV6M_NIRQ_IMPL 32u
/* ...and the RP2350 52 of 64, which is what its ICTR says. */
#define ARMV8M_NIRQ_IMPL 52u
/* ...and the STM32N6's Cortex-M55 208, of which 195 are wired. */
#define ARMV81M_NIRQ_IMPL 208u
#define ARMV7M_NEXC (ARMV7M_EXC_EXTERNAL + ARMV7M_NIRQ)
#define ARMV7M_NEXC_WORDS ((ARMV7M_NEXC + 31u) / 32u)

/* Four priority bits, the top four of each byte; the rest read as zero. */
#define ARMV7M_PRIO_BITS 4u
#define ARMV7M_PRIO_MASK 0xF0u

/* Eight MPU regions, and sixteen on the N6's Cortex-M55: the arrays' size
 * in this build, and what the core in hand has. */
#if ARMV81M_ANY
#define ARMV7M_MPU_REGIONS 16u
#else
#define ARMV7M_MPU_REGIONS 8u
#endif
#define ARMV7M_MPU_REGIONS_OF(c) (armv7m_is_v81(c) ? 16u : 8u)

/*
 * What an instruction tells the run loop when it cannot complete.
 *
 * Zero is success. Everything else is an exception the instruction
 * raised, and the run loop turns it into one -- with the fault status
 * bits and addresses already recorded in the cpu by whoever detected it.
 */
typedef enum {
    ARMV7M_X_NONE = 0,
    ARMV7M_X_UNDEF,      /* UsageFault, UFSR.UNDEFINSTR            */
    ARMV7M_X_INVSTATE,   /* UsageFault, UFSR.INVSTATE              */
    ARMV7M_X_NOCP,       /* UsageFault, UFSR.NOCP                  */
    ARMV7M_X_UNALIGNED,  /* UsageFault, UFSR.UNALIGNED             */
    ARMV7M_X_DIVBYZERO,  /* UsageFault, UFSR.DIVBYZERO             */
    ARMV7M_X_MEMMANAGE,  /* MMFSR bits already set                 */
    ARMV7M_X_BUSFAULT,   /* BFSR bits already set                  */
    ARMV7M_X_SVC,        /* SVCall, raised by SVC                  */
    ARMV7M_X_BKPT,       /* BKPT: the emulator's "stop here"       */
    ARMV7M_X_HARDFAULT,  /* escalated already, HFSR.FORCED set     */
    ARMV7M_X_LOCKUP,     /* a fault nothing can take               */
    ARMV7M_X_STKOF,      /* UsageFault, UFSR.STKOF: ARMv8-M alone  */
    /* With the Security Extension: */
    ARMV7M_X_SECURE,     /* SecureFault, SFSR's bits already set   */
    ARMV7M_X_FORCED,     /* `tz_exc`, whichever state is in use    */
    ARMV7M_X_PENDED,     /* nothing to add: it has been pended     */
    ARMV7M_X_AGAIN,      /* no exception: once more, with the time told
                          * (armv7m_tu.h)                          */
    ARMV7M_X_DEBUG,      /* a breakpoint, for DebugMonitor          */
} armv7m_exc_t;

#if ARMV8M_TZ_ANY
/*
 * What each Security state has of its own. The state in use has its copy
 * in armv7m_cpu_t, in the fields of the same names, so that nothing the
 * two ARMv8-M cores share has to know there are two; the other state's is
 * here, and a change of state swaps them (tz_switch).
 *
 * A register banked bit by bit has here the bits that are, and those that
 * are not in armv7m_cpu_t's `tz_*`: BFSR and BusFault's enable, CCR's
 * BFHFNMIGN, SCR's SLEEPDEEP, half of FPCCR. CONTROL is the exception,
 * its FPCA and SFPA staying where every FP instruction reads them.
 */
typedef struct {
    uint32_t msp;
    uint32_t psp;
    uint32_t control; /* nPRIV and SPSEL */
    uint32_t primask;
    uint32_t faultmask;
    uint32_t basepri;
    uint32_t msplim;
    uint32_t psplim;

    uint32_t vtor;
    uint32_t prigroup;
    uint32_t scr;
    uint32_t ccr;
    uint32_t shcsr;
    uint32_t cfsr;
    uint32_t far;
    uint32_t cpacr;
    uint32_t fpccr;
    uint32_t fpcar;
    uint32_t fpdscr;
    uint32_t systick_ctrl;
    uint32_t systick_reload;
    uint32_t systick_value;
    bool systick_countflag;
    uint32_t mpu_ctrl;
    uint32_t mpu_rnr;
    uint32_t mpu_rbar[ARMV7M_MPU_REGIONS];
    uint32_t mpu_rasr[ARMV7M_MPU_REGIONS];
    uint32_t mpu_mair[2];
    uint32_t actlr;

    uint32_t win_lo;
    uint32_t win_span;
    uint32_t win_f_lo;
    uint32_t win_f_span;
} armv8m_tz_bank_t;

#define ARMV8M_TZ_SAU_REGIONS 8u
#endif

typedef struct armv7m_cpu {
    /*
     * Hot state first. **pc is r[15], not a separate field**: in this
     * architecture it is a general register that happens to be the
     * program counter, and every instruction that writes it is a branch.
     *
     * r[13] is the *active* stack pointer. The banked pair is msp/psp,
     * and whichever is active is mirrored here -- so an ordinary
     * instruction reads and writes sp like any register, and only a
     * change of mode or of CONTROL.SPSEL has to swap.
     */
    uint32_t r[ARMV7M_NREGS];
    uint32_t xpsr;

    emu_bus_t *bus;
    uint32_t coreid;
    emu_state_t state;

    uint32_t msp;
    uint32_t psp;
    uint32_t control;

    /*
     * BASEPRI keeps all eight bits it is written -- the board reads back
     * 0x13 after writing 0x13 -- but only the implemented four take part
     * in masking: 0x13 masks priority 0x10 exactly as 0x10 does, measured.
     *
     * The three masks, each changing the *execution priority* rather
     * than gating anything directly: PRIMASK raises it to 0, FAULTMASK to
     * -1, BASEPRI to its own value. That is what lets FAULTMASK turn a
     * configurable fault into a HardFault -- the fault can no longer
     * preempt, so it escalates -- instead of being a second switch beside
     * the first.
     */
    uint32_t primask;
    uint32_t faultmask;
    uint32_t basepri;

    /*
     * ---- the FPU (FPv5, single precision) ----
     *
     * In front of the arrays below: one VLDRW has a Q register of these as long as it
     * is no further than EMU_IR_NATIVE_V_REACH, and two instructions have it beyond.
     */
    uint32_t s[32];
    uint32_t fpscr; /* ARMV7M_FPSCR_WRITABLE is what VMSR may change */
    uint32_t fpccr;
    uint32_t fpcar;
    uint32_t fpdscr;

    /* ---- the exception model ---- */
    uint32_t pending[ARMV7M_NEXC_WORDS];
    /*
     * Whether a bit of `pending` may be of an exception that is enabled:
     * what the interpreter tests before each instruction, where scanning the
     * words cost it 6-8% on the F746. Set by pending_put in armv7m_exc.c, the
     * one writer of `pending`, and by each write of the SCS, where enabling
     * is done; cleared by none_enabled, once it was asked -- so it can be
     * wrong only by being true, which costs a scan.
     */
    bool pending_any;
    uint32_t active[ARMV7M_NEXC_WORDS];
    uint32_t enabled[ARMV7M_NIRQ / 32u]; /* external lines only */
    uint8_t prio[ARMV7M_NEXC];           /* configured, top 4 bits */
    /* Level-sensitive lines as the devices drive them. */
    uint32_t line[ARMV7M_NIRQ / 32u];

    /* ---- the System Control Block ---- */
    uint32_t vtor;
    uint32_t prigroup;
    uint32_t scr;
    uint32_t ccr;
    uint32_t shcsr; /* the enable bits; pending/active are derived */
    uint32_t cfsr;
    uint32_t hfsr;
    /* MMFAR and BFAR, which are one register on every core asked (sysret.h
     * `far-two`), and with the Security Extension SFAR: tz_fault_addr(). */
    uint32_t far;
    uint32_t cpacr;

    /* ---- SysTick ---- */
    uint32_t systick_ctrl;
    uint32_t systick_reload;
    /*
     * The 24-bit counter in the low bits, and CSR's ENABLE mirrored in
     * the top one (ARMV7M_SYSTICK_ON), so that the interpreter's tick
     * after every instruction is one load and one compare: enabled with
     * more than one left is exactly `> ARMV7M_SYSTICK_ON + 1`. Written
     * where CSR is; read through ARMV7M_SYSTICK_COUNT everywhere else.
     */
    uint32_t systick_value;
    bool systick_countflag;

    /* ---- MPU ---- */
    uint32_t mpu_ctrl;
    uint32_t mpu_rnr;
    uint32_t mpu_rbar[ARMV7M_MPU_REGIONS];
    uint32_t mpu_rasr[ARMV7M_MPU_REGIONS];

    /*
     * The local exclusive monitor: open after an LDREX, closed by a
     * STREX, a CLREX or an exception. Whether a STREX to a *different*
     * address than the LDREX succeeds is IMPLEMENTATION DEFINED, and the
     * board says it does: the Cortex-M7's local monitor keeps no address,
     * measured by the c_excl cases in tests/armv7m-diff (`ldrex [r8,
     * #196]; strex [r8, #204]` returns 0). `excl_addr` is kept for
     * reports only.
     */
    bool excl_open;
    uint32_t excl_addr;

    /*
     * Set by the memory helper for the duration of one bus access: the
     * System Control Space reads it to refuse unprivileged accesses,
     * which the architecture faults rather than ignores.
     */
    bool access_priv;

    uint64_t retired;

    /* The per-instruction trace hook; only called under EMU_ENABLE_TRACE. */
    emu_trace_fn trace;
    void *trace_user;

    /*
     * ---- what a translated block depends on ----
     *
     * `jit_ctx` is what a block is *for*: the Thumb bit, whether an IT
     * block is open, Handler mode and privilege. Blocks built under
     * different values coexist; see armv7m_jit_ctx.
     *
     * `jit_gen` is what makes every block wrong at once: it moves when
     * an MPU register is written, because a block records that its
     * instructions could be fetched. Read as ARMV7M_CODE_GEN: two cores
     * have one between them, and no field here.
     *
     * The `smc_*` fields say where translated code that the guest can
     * *write* came from. Nothing on this architecture tells the core
     * that instructions changed -- with no cache enabled a Cortex-M
     * executes what it just stored -- so a store into that range has to
     * be noticed here. `smc_span` is zero until a block is built from
     * RAM, which is what keeps the test on the store path to one
     * compare for every guest that runs from flash.
     */
    uint64_t jit_ctx;
#if ARMV7M_CORE_COUNT <= 1
    uint32_t jit_gen;
#endif

    /*
     * N, Z, C and V while translated code is running, where the APSR
     * has them (bits 31-28) and nothing else in the word: the IR's flag
     * word (EMU_IR_SETF), which a host with ARM's flags writes with MRS
     * after recomputing the operation -- `cmp` is SUBS, MRS and a
     * bit-field move, one store -- and a compare in the same block as
     * its branch is that compare (pass_cond_forward). It was four words
     * each read lazily, N and Z the result stored twice, C and V derived
     * arithmetically; packed into xPSR instead, a flag-setting
     * instruction had been seventeen operations.
     *
     * Apart from xPSR, because xPSR holds the exception number, the IT
     * state and Q, which the flags' writes must not touch. `jit_split`
     * says which copy is current. Set, jit_nzcv is and xPSR's top nibble
     * is stale; clear, xPSR is and jit_nzcv is stale. Every path from
     * translated code into C that reads the flags packs first, and every
     * path back unpacks -- see armv7m_flags_pack. The interpreter never
     * sees the split form. Bits 27:0 are undefined (flags_alone):
     * translated code stores the host's APSR there, Q and GE with it.
     */
    uint32_t jit_nzcv;
    bool jit_split;

    /*
     * Set whenever something happened that could make an exception
     * takeable, and cleared by the dispatcher when it looks and finds
     * none. While it is clear the dispatcher does not look.
     *
     * "Could" is deliberately wide: a pending bit set, any write to the
     * System Control Space, anything the interpreter did. What it must
     * never be is narrow -- a missed setter is an interrupt that waits
     * for an unrelated event -- and the test for that is CoreMark's
     * clock, which is a SysTick handler and stops counting if one is
     * lost.
     */
    volatile bool irq_maybe;
    uint32_t smc_lo;
    uint32_t smc_span;
    uint32_t smc_base;     /* what the bitmap is relative to          */
    uint32_t smc_bits[32]; /* one bit per 4 KiB page above smc_base   */
    bool smc_wide;         /* code outside the bitmap's 4 MiB: no map */
    /*
     * Non-zero while any translated code came from writable memory. An
     * inlined store tests this byte and takes the checked path instead,
     * because the inlined one would not notice it had written over an
     * instruction.
     */
    uint8_t smc_watch;

    /*
     * Why the core stopped, if it stopped -- a lockup, or the emulator's
     * own BKPT convention. Exceptions an instruction raises are *taken*,
     * through the vector table, exactly as on the board; only what no
     * handler can take ends up here.
     */
    uint32_t fault_pc;
    uint32_t fault_insn;
    bool faulted;
    bool lockup;
    /* What asked for a system reset, which stops the core, or NULL. */
    const char *reset_by;

    /*
     * Whether translated blocks inline the guest's image
     * (emu_ir_rom_window), and the count that decides it: reads of the
     * image a block left to the JIT's load helper, EMU_JIT_ROM_ARM_AT of
     * them. Dhrystone reads its string literals and CoreMark a constant
     * table that way. Set by bind, cleared by reset. Cold, and at the end.
     */
    bool rom_armed;
    uint32_t rom_reads;

    /*
     * Whether translated blocks inline the peripheral window
     * (emu_ir_pt_window), which they do once the guest has driven
     * peripherals through the bus EMU_JIT_PT_ARM_AT times, as RV32's do.
     * Set by bind, cleared by reset. Cold, and at the end.
     */
    bool pt_armed;

    /*
     * The pc was set by exception entry or by unstacking a frame, not by
     * an instruction -- so a value of the form 0xFxxxxxxx in it is an
     * address to fetch, which faults, and not EXC_RETURN. Only POP, LDM,
     * LDR and BX make an exception return (B1.5.8); ExceptionTaken and
     * PopStack *branch* to the address they load. Read and cleared by
     * the next look at the pc in Handler mode, which is the run loop's
     * very next step. Cold, and at the end.
     */
    bool pc_not_exc_return;

    /*
     * Set by a store whose bus error was made imprecise (see
     * armv7m_mem_write_checked), for the JIT's store helper, which has to
     * stop its block after that instruction. Cleared by the helper before
     * each store it makes. Cold, and at the end.
     */
    bool imprecise;
    /*
     * Set by a store that landed in a page translated code came from
     * (armv7m_smc_hit), for the JIT's store helpers: the block making it
     * may hold the instructions it rewrote, so it stops after the store,
     * as for an imprecise bus error, and the next instruction is fetched
     * again. And by a write of a register the context is made of (CPACR
     * and FPCCR on ARMv8.1-M). Cleared by the helper before each store.
     * Cold.
     */
    bool smc_stop;
    /*
     * Instructions a JIT helper retired after its block stopped before
     * them -- a store whose bus error was imprecise (armv7m_ir.c's
     * finish_imprecise, a7_ir_step) -- which the dispatcher charges to
     * the budget as the interpreter does (emu_jit_hot_t::charged).
     */
    uint32_t ir_charged;

#if ARMV7M_UNITS
    /* The trace units' part of the core's state, and whether translated
     * code has to stand aside for them, for now or for as long as they
     * watch. Cold, and at the end. */
    armv7m_tu_hot_t tu;
    bool jit_blocked;
#endif
#if ARMV7M_TU
    armv7m_dbg_t dbg;
#endif
#if ARMV6M_MTB
    armv6m_mtb_t mtb;
#endif

#if ARMV6M_ANY
    /* A Cortex-M0+, where a build has another (armv7m_is_v6); set by init
     * and kept by a reset. */
    bool v6;
#endif
#if ARMV8M_ANY
    /*
     * ---- ARMv8-M alone ----
     *
     * Which model this is, where a build has both (armv7m_is_v8); set by
     * init and kept by a reset. The stack limits, one a stack, zero for
     * none; and the attributes an MPU region names by index, which the
     * emulator holds and has no use for, having no caches. Its regions
     * are in mpu_rbar and mpu_rasr, the second being RLAR.
     */
    bool v8;
    uint32_t msplim;
    uint32_t psplim;
    uint32_t mpu_mair[2];
    /* The Cortex-M33's: held for EXTEXCLALL, which is asked where two cores
     * share their memory (armv7m_mp.c). The rest is of a pipeline. */
    uint32_t actlr;
#endif
#if ARMV81M_ANY
    /*
     * ---- ARMv8.1-M alone ----
     *
     * VPR: the predicate P0 in bits 15:0, a bit a byte lane, and the two
     * VPT masks, MASK01 in 19:16 and MASK23 in 23:20, which say how many
     * more instructions of a VPT block the predicate governs. FPSCR's
     * LTPSIZE, the other half of predication, is in `fpscr`.
     */
    bool v81;
    uint32_t vpr;
    /* What a translated vector instruction needs between two of its IR's
     * operations, laid out as four more vectors (ARMV81M_VTMP); no value
     * lives in them from one instruction to the next. */
    uint32_t vtmp[16];
#endif
#if ARMV8M_TZ_ANY
    /*
     * ---- the Security Extension ----
     *
     * `secure` is the state the core is in, and `o` what the other one
     * has. **Exceptions are kept the other way, by state and not by
     * which is current**: the six there are two of -- HardFault,
     * MemManage, UsageFault, SVCall, PendSV and SysTick -- have the
     * Secure one in `pending`, `active` and `prio`, beside those there is
     * one of, and the Non-secure one here.
     */
    bool tz;
    bool secure;
    armv8m_tz_bank_t o;
    uint32_t pending_ns; /* by exception number, bits 3 to 15 */
    uint32_t active_ns;
    uint8_t prio_ns[16];
    uint32_t itns[ARMV7M_NIRQ / 32u]; /* set: a Non-secure interrupt */

    uint32_t tz_aircr; /* PRIS, BFHFNMINS and SYSRESETREQS */
    uint32_t tz_scr;   /* SLEEPDEEP, SLEEPDEEPS          */
    uint32_t tz_ccr;   /* BFHFNMIGN                      */
    uint32_t tz_shcsr; /* BUSFAULTENA, SECUREFAULTENA    */
    uint32_t tz_bfsr;  /* in CFSR's place, bits 15:8     */
    uint32_t tz_fpccr; /* all but the banked bits        */
    uint32_t nsacr;
    uint32_t sfsr;
    uint32_t sau_ctrl;
    uint32_t sau_rnr;
    uint32_t sau_rbar[ARMV8M_TZ_SAU_REGIONS];
    uint32_t sau_rlar[ARMV8M_TZ_SAU_REGIONS];

    /*
     * Where the state in use may go without asking: `win_*` for data and
     * `win_f_*` for a fetch, each the last answer of the attribution unit
     * as wide as it holds, less three so that a word starting inside ends
     * inside. All of memory for Secure data. Banked, and emptied by a
     * write of the SAU. A core without the extension has both everywhere.
     */
    uint32_t win_lo;
    uint32_t win_span;
    uint32_t win_f_lo;
    uint32_t win_f_span;

    /* For ARMV7M_X_FORCED: an exception of a state that need not be the
     * one in use, the Non-secure one's with armv8m_tz.h's bit. */
    uint32_t tz_exc;
#endif

#if ARMV7M_CORE_COUNT > 1
    /*
     * ---- one of two (armv7m_mp.h) ----
     *
     * `mp` is what everything asks first: a core started alone, or one of a
     * unit test's own, is not one of two in a build that can have them.
     */
    bool mp;
    /* The other core, or a device, has something for this one. */
    bool mail;
    /* Asleep in a WFE, which any event may end, and not in a WFI. */
    bool wfe;
    /* A STREX on its way to the bus, and what became of it there. */
    uint8_t strex;
#define ARMV7M_STREX_NONE 0u
#define ARMV7M_STREX_ASKS 1u
#define ARMV7M_STREX_FAILED 2u
    /* Slices begun and ended, so that odd is inside of one; and code was
     * translated from pages the other core had not been told of when its
     * slice was the `fresh_at`th (armv7m_mp_synchronise). */
    uint32_t passes;
    uint32_t fresh_at;
    bool fresh;
#endif
} armv7m_cpu_t;

/*
 * ARMv8-M Mainline rather than ARMv7E-M? A constant in a build with one
 * of the two, which is every firmware -- **and one the preprocessor
 * sees**: through an inline function returning false, GCC laid the same
 * live code out differently, the F746's `step` 136 bytes larger with
 * nothing in it changed. Compiled without ARMv8-M, the frontend is the
 * code it was before there was one.
 */
#if ARMV8M_ANY && (EMU_GUEST_ARCH_ARMV7M || ARMV6M_ANY)
static inline bool armv7m_is_v8(const armv7m_cpu_t *c)
{
    return c->v8;
}
#else
#define armv7m_is_v8(c) ARMV8M_ANY
#endif

/* ARMv8.1-M, a Cortex-M55? The same way, and it implies the other. */
#if ARMV81M_ANY &&                                                             \
    (EMU_GUEST_ARCH_ARMV7M || EMU_GUEST_ARCH_ARMV8M ||                         \
     EMU_GUEST_ARCH_ARMV8M_TZ || ARMV6M_ANY)
static inline bool armv7m_is_v81(const armv7m_cpu_t *c)
{
    return c->v81;
}
#else
#define armv7m_is_v81(c) (ARMV81M_ANY != 0)
#endif

/* With the Security Extension? It implies ARMv8-M, of either version. */
#if ARMV8M_TZ_ANY &&                                                           \
    (EMU_GUEST_ARCH_ARMV7M || EMU_GUEST_ARCH_ARMV8M ||                         \
     EMU_GUEST_ARCH_ARMV81M || ARMV6M_ANY)
static inline bool armv7m_is_tz(const armv7m_cpu_t *c)
{
    return c->tz;
}
#else
#define armv7m_is_tz(c) (ARMV8M_TZ_ANY != 0)
#endif

/* ARMv6-M, a Cortex-M0+? The same way; it excludes the three above. */
#if ARMV6M_ANY && (EMU_GUEST_ARCH_ARMV7M || ARMV8M_ANY)
static inline bool armv7m_is_v6(const armv7m_cpu_t *c)
{
    return c->v6;
}
#else
#define armv7m_is_v6(c) (ARMV6M_ANY != 0)
#endif

/* The trace units (armv7m_tu.h), of which an M0+ has its own alone. */
#if ARMV7M_TU
#define armv7m_has_tu(c) (!armv7m_is_v6(c))

/* An access that is not aligned, made and then told of whole: the core makes
 * it a byte at a time. */
armv7m_exc_t armv7m_tu_unaligned(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                                 bool unpriv, uint32_t *v, bool write);
#endif

#if ARMV7M_UNITS
/* Was an access refused for want of the time, and not for good? */
static inline bool armv7m_tu_again(armv7m_cpu_t *c)
{
    const bool again = c->tu.again;

    c->tu.again = false;
    return again;
}

/* Is the time not to be had yet? The access is to be refused then, and the
 * core makes the instruction again. */
static inline bool armv7m_tu_waits(armv7m_cpu_t *c)
{
    if (c->tu.mode != ARMV7M_TU_LOOSE) {
        return false;
    }
    c->tu.again = true;
    c->jit_blocked = true;
    return true;
}

/* armv7m_run with something watching, and what it has to be told of, whichever it is. */
static inline emu_run_reason_t armv7m_watched_run(armv7m_cpu_t *c, uint32_t budget,
                                                  uint32_t *retired)
{
#if ARMV6M_MTB
    if (armv7m_is_v6(c)) {
        return armv6m_mtb_run(c, budget, retired);
    }
#endif
#if ARMV7M_TU
    return c->dbg.each ? armv7m_dbg_run(c, budget, retired)
                       : armv7m_tu_run(c, budget, retired);
#else
    return EMU_RUN_BUDGET;
#endif
}

static inline void armv7m_tell_exception(armv7m_cpu_t *c, uint32_t what, uint32_t exc)
{
#if ARMV6M_MTB
    if (armv7m_is_v6(c)) {
        armv6m_mtb_exception(c, what);
        return;
    }
#endif
#if ARMV7M_TU
    armv7m_tu_exception(c, what, exc);
#endif
    (void)exc;
}

static inline void armv7m_tell_from(armv7m_cpu_t *c, uint32_t pc)
{
#if ARMV6M_MTB
    if (armv7m_is_v6(c)) {
        armv6m_mtb_from(c, pc);
        return;
    }
#endif
#if ARMV7M_TU
    armv7m_tu_from(c, pc);
#endif
}
#endif

/* The bits an ARMv6-M xPSR has: NZCV, T, and six of exception number. */
#define ARMV6M_XPSR 0xF100003Fu

/* ------------------------------------------------------------------ */
/* Decoding                                                            */
/* ------------------------------------------------------------------ */

/*
 * The System Control Space, at the address every Cortex-M puts it. Fixed
 * by the architecture rather than by a part, which is why it is here and
 * not in a platform header.
 */
#define ARMV7M_SCS_BASE 0xE000E000u
#define ARMV7M_SCS_SIZE 0x1000u
/* Where the Secure state finds the Non-secure one's. */
#define ARMV8M_SCS_NS_BASE 0xE002E000u

#define ARMV7M_EXC_RETURN_MASK 0xF0000000u
#define ARMV8M_EXC_RETURN_MASK 0xFF000000u

/* Is `pc`, reached in Handler mode, an exception return? */
#define ARMV7M_EXC_MASK(c) \
    (armv7m_is_v8(c) ? ARMV8M_EXC_RETURN_MASK : ARMV7M_EXC_RETURN_MASK)
#define armv7m_is_exc_return(c, pc) \
    (((pc) & ARMV7M_EXC_MASK(c)) == ARMV7M_EXC_MASK(c))

/*
 * FNC_RETURN, which BLXNS leaves in lr: a branch to it is a return into
 * the Secure state, in either mode and from either state, with bit 0 or
 * without. The instruction that loads it does the returning: see bx_write_pc.
 */
#define ARMV8M_FNC_RETURN 0xFEFFFFFEu
#define armv8m_is_fnc_return(c, pc) \
    (((pc) & ~1u) == ARMV8M_FNC_RETURN && armv7m_is_tz(c))

/* armv7m_cpu_t::systick_value: the counter, and ENABLE's mirror. */
#define ARMV7M_SYSTICK_COUNT 0x00FFFFFFu
#define ARMV7M_SYSTICK_ON 0x80000000u

extern const struct emu_dev_ops armv7m_scs_ops;

/* ---- shared between the interpreter, the exception model and the SCS */

/* Thread mode is IPSR == 0. */
static inline bool armv7m_handler_mode(const armv7m_cpu_t *c)
{
    return (c->xpsr & ARMV7M_IPSR_MASK) != 0u;
}

/* Is `pc` one of the two values that a BX does not branch to, here and now? */
static inline bool armv7m_return_pc(const armv7m_cpu_t *c, uint32_t pc)
{
    return (armv7m_is_exc_return(c, pc) && armv7m_handler_mode(c)) ||
           armv8m_is_fnc_return(c, pc);
}

static inline bool armv7m_privileged(const armv7m_cpu_t *c)
{
    return armv7m_handler_mode(c) ||
           (c->control & ARMV7M_CONTROL_NPRIV) == 0u;
}

/* Memory, through the MPU and the bus. `unpriv` forces an unprivileged
 * check, which is what LDRT/STRT do. */
#define ARMV7M_ACC_READ 0u
#define ARMV7M_ACC_WRITE 1u
#define ARMV7M_ACC_FETCH 2u

armv7m_exc_t armv7m_mem_read_checked(armv7m_cpu_t *c, uint32_t addr,
                                     uint32_t size, bool unpriv, uint32_t *out);
armv7m_exc_t armv7m_mem_write_checked(armv7m_cpu_t *c, uint32_t addr,
                                      uint32_t size, bool unpriv, uint32_t v);
armv7m_exc_t armv7m_mem_fetch16_checked(armv7m_cpu_t *c, uint32_t addr,
                                        uint16_t *out);

#define ARMV7M_MPU_CTRL_ENABLE 1u
#define ARMV7M_MPU_CTRL_HFNMIENA 2u

/*
 * The default memory map's execute-never regions: the peripheral space,
 * the device spaces and the system space. Without an MPU these are the
 * only places a fetch can be refused, and with one they still apply to
 * any access PRIVDEFENA sends to the default map.
 */
static inline bool armv7m_default_xn(uint32_t addr)
{
    const uint32_t top = addr >> 28;

    return (top >= 0x4u && top <= 0x5u) || top >= 0xAu;
}

void armv7m_reset_state(armv7m_cpu_t *c);
int32_t armv7m_exec_priority(const armv7m_cpu_t *c);
void armv7m_set_pending(armv7m_cpu_t *c, uint32_t exc, bool on);
bool armv7m_is_pending(const armv7m_cpu_t *c, uint32_t exc);
bool armv7m_is_active(const armv7m_cpu_t *c, uint32_t exc);
uint32_t armv7m_pending_exc(const armv7m_cpu_t *c, bool *preempts);
uint32_t armv7m_rettobase(const armv7m_cpu_t *c);
/* MMFAR and BFAR, `off` in the SCS, as a read of one finds it. */
uint32_t armv7m_fault_addr(const armv7m_cpu_t *c, uint32_t off);
/* What an instruction at `pc` raises with EPSR.T clear. */
armv7m_exc_t armv7m_arm_state(armv7m_cpu_t *c, uint32_t pc);
bool armv7m_take(armv7m_cpu_t *c, uint32_t exc, uint32_t return_pc);
armv7m_exc_t armv7m_exc_return(armv7m_cpu_t *c, uint32_t exc_return);
void armv7m_raise(armv7m_cpu_t *c, armv7m_exc_t x, uint32_t pc);
void armv7m_set_sp(armv7m_cpu_t *c, uint32_t which, uint32_t v);
uint32_t armv7m_get_sp(const armv7m_cpu_t *c, uint32_t which);
void armv7m_write_control(armv7m_cpu_t *c, uint32_t v);
void armv7m_systick_tick(armv7m_cpu_t *c, uint32_t insns);
void armv7m_set_irq(armv7m_cpu_t *c, uint32_t source, bool level);

/* The coprocessor space -- the FPU. Returns the exception to raise. */
armv7m_exc_t armv7m_fpu_exec(armv7m_cpu_t *c, uint16_t w0, uint16_t w1,
                             uint32_t pc);
/* Of those, one that computes: 1110 1110 ... 0 and 1111 1110 ... 0. */
armv7m_exc_t armv7m_fp_dp(armv7m_cpu_t *c, uint16_t w0, uint16_t w1);
bool armv7m_fpu_enabled(const armv7m_cpu_t *c);
/* ...and would ExecuteFPCheck find nothing to do? */
bool armv7m_fpu_live(const armv7m_cpu_t *c);
/* The deferred half of an FP frame, saved by an FP instruction's check
 * while FPCCR.LSPACT is set; anything but OK ends that instruction. */
armv7m_exc_t armv7m_fp_lazy_save(armv7m_cpu_t *c);

emu_run_reason_t armv7m_run(armv7m_cpu_t *c, uint32_t budget,
                            uint32_t *retired);

#if ARMV8M_ANY
/* ---- ARMv8-M alone: armv8m_exc.c ---- */

/* The MPU as PMSAv8 has it, and what TT (`unpriv` for TTT) says of an
 * address. */
bool armv8m_mpu_permits(const armv7m_cpu_t *c, uint32_t addr, bool priv,
                        uint32_t acc);
uint32_t armv8m_tt(const armv7m_cpu_t *c, uint32_t addr, bool unpriv);
bool armv8m_shareable(const armv7m_cpu_t *c, uint32_t addr);

bool armv8m_take(armv7m_cpu_t *c, uint32_t exc, uint32_t return_pc);
armv7m_exc_t armv8m_exc_return(armv7m_cpu_t *c, uint32_t exc_return);
armv7m_exc_t armv8m_fp_lazy_save(armv7m_cpu_t *c);

/* Would `v` in sp break the limit of the stack in use? Asked behind
 * armv8m_sp_refused, which is false in one test where no limit is set. */
bool armv8m_below_limit(const armv7m_cpu_t *c, uint32_t v);
#endif

/*
 * An instruction about to write `v` to sp: is it refused by the stack
 * limit? UsageFault STKOF then, with nothing written and nothing stored.
 * Never on ARMv7-M, which has no limits.
 */
#if ARMV8M_ANY
static EMU_ALWAYS_INLINE bool armv8m_sp_refused(const armv7m_cpu_t *c, uint32_t v)
{
    return armv7m_is_v8(c) && EMU_UNLIKELY((c->msplim | c->psplim) != 0u) &&
           armv8m_below_limit(c, v);
}
#else
#define armv8m_sp_refused(c, v) false
#endif

/* ------------------------------------------------------------------ */
/* For a translating backend                                           */
/* ------------------------------------------------------------------ */

/*
 * A block's identity beyond its address. Each of these changes what the
 * same bytes at the same pc *do*, without making any existing block
 * wrong:
 *
 *   T        clear, the next fetch is an INVSTATE fault and no block may
 *            run at all
 *   IT       inside an IT block the instructions are conditional, and a
 *            16-bit ALU instruction stops setting flags
 *   handler  BX to 0xFxxxxxxx is an exception return there and a branch
 *            to nowhere in Thread mode
 *   priv     which MPU permissions a fetch is checked against
 *   limit    ARMv8-M: a stack limit is set, so an instruction writing sp
 *            may be refused, and the interpreter is asked about each
 *
 *   secure   ARMv8-M with the Security Extension: the state, which says
 *            whose registers these are and what memory may be touched
 *   nompu    the MPU is on and does not apply, MPU_CTRL.HFNMIENA being
 *            clear at a negative priority. A block made in a HardFault's
 *            handler, where the default map let it be fetched, is not one
 *            for SVCall's, which has the same mode and privilege and may
 *            be refused that address (guest execprio)
 *   traced   the Cortex-M7's ETM is on and wants the branches alone: a
 *            block made for it tells it of each (armv7m_tu_hot_t::traced)
 *
 * Deliberately *not* the flags, the exception number or the rest of
 * xPSR: a key that included them would give every block as many copies
 * as there are flag values.
 */
#define ARMV7M_CTX_T 1u
#define ARMV7M_CTX_IT 2u
#define ARMV7M_CTX_HANDLER 4u
#define ARMV7M_CTX_PRIV 8u
#define ARMV8M_CTX_LIMIT 16u
/* A floating-point instruction would find its unit on, its context made and
 * no save deferred: ExecuteFPCheck does nothing. Without it such an instruction
 * is the interpreter's. */
#define ARMV7M_CTX_FP 0x200u
/*
 * ARMv8.1-M's, which say what a vector instruction may write and whether
 * it runs at all:
 *
 *   LTP      LTPSIZE, 4 outside a tail-predicated loop: a LE under any
 *            other faults, and every vector instruction asks lr
 *   VPT      a VPT block is open, and each instruction advances it
 *
 * A resumed instruction (EPSR.ECI) counts as an IT block: no block of
 * translated code starts there.
 */
#define ARMV81M_CTX_LTP_SHIFT 5
#define ARMV81M_CTX_LTP (7u << ARMV81M_CTX_LTP_SHIFT)
#define ARMV81M_CTX_VPT 0x100u
#define ARMV8M_CTX_SECURE 0x400u
#define ARMV7M_CTX_NOMPU 0x800u
#define ARMV7M_CTX_TRACED 0x1000u
/* The second core's own blocks. In turns the two share one cache, and what
 * a fetch may reach, each has its own MPU and SAU to say. */
#define ARMV7M_CTX_CORE1 0x2000u

#if ARMV8M_ANY
#define ARMV8M_CTX_LIMIT_OF(c)                                                 \
    ((armv7m_is_v8(c) && ((c)->msplim | (c)->psplim) != 0u) ? ARMV8M_CTX_LIMIT \
                                                            : 0u)
#else
#define ARMV8M_CTX_LIMIT_OF(c) 0u
#endif

#if ARMV81M_ANY
uint32_t armv81m_jit_ctx(const armv7m_cpu_t *c); /* armv81m.c */
#define ARMV81M_CTX_OF(c) (armv7m_is_v81(c) ? armv81m_jit_ctx(c) : 0u)
#else
#define ARMV81M_CTX_OF(c) 0u
#endif

#if ARMV8M_TZ_ANY
#define ARMV8M_CTX_SECURE_OF(c) \
    ((armv7m_is_tz(c) && (c)->secure) ? ARMV8M_CTX_SECURE : 0u)
#else
#define ARMV8M_CTX_SECURE_OF(c) 0u
#endif

#if ARMV8M_TZ_ANY
bool armv8m_tz_neg_prio(const armv7m_cpu_t *c); /* armv8m_tz.c */
#endif

static inline bool armv7m_mpu_ignored(const armv7m_cpu_t *c)
{
    if ((c->mpu_ctrl &
         (ARMV7M_MPU_CTRL_ENABLE | ARMV7M_MPU_CTRL_HFNMIENA)) !=
        ARMV7M_MPU_CTRL_ENABLE) {
        return false;
    }
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return armv8m_tz_neg_prio(c);
    }
#endif
    return c->faultmask != 0u ||
           (c->active[0] &
            ((1u << ARMV7M_EXC_NMI) | (1u << ARMV7M_EXC_HARDFAULT))) != 0u;
}

#if ARMV7M_TU
#define ARMV7M_CTX_TRACED_OF(c) ((c)->tu.traced ? ARMV7M_CTX_TRACED : 0u)
#else
#define ARMV7M_CTX_TRACED_OF(c) 0u
#endif

/* ACTLR on an M33 (mp.c `actlr`), a copy for each security state. */
#define ARMV8M_ACTLR_EXTEXCLALL (1u << 29)
#define ARMV8M_ACTLR_WRITABLE 0x20001605u

#if ARMV7M_CORE_COUNT > 1
#define ARMV7M_CTX_CORE_OF(c) ((c)->mp && (c)->coreid != 0u ? ARMV7M_CTX_CORE1 : 0u)
/* And one count of what makes every block wrong, for what shares a cache:
 * the framework keeps one, and two that differ flush at each turn. */
extern EMU_PER_CORE uint32_t armv7m_code_gen;
#define ARMV7M_CODE_GEN(c) armv7m_code_gen
#else
#define ARMV7M_CTX_CORE_OF(c) 0u
#define ARMV7M_CODE_GEN(c) ((c)->jit_gen)
#endif
#define ARMV7M_CODE_MOVED(c) ((void)(c), (void)ARMV7M_CODE_GEN(c)++)

static inline uint64_t armv7m_jit_ctx(const armv7m_cpu_t *c)
{
    return ((c->xpsr & ARMV7M_T) ? ARMV7M_CTX_T : 0u) |
           (armv7m_in_it(c->xpsr) ? ARMV7M_CTX_IT : 0u) |
           (armv7m_handler_mode(c) ? ARMV7M_CTX_HANDLER : 0u) |
           (armv7m_privileged(c) ? ARMV7M_CTX_PRIV : 0u) |
           (armv7m_mpu_ignored(c) ? ARMV7M_CTX_NOMPU : 0u) |
           (armv7m_fpu_live(c) ? ARMV7M_CTX_FP : 0u) |
           ARMV7M_CTX_TRACED_OF(c) | ARMV7M_CTX_CORE_OF(c) |
           ARMV8M_CTX_LIMIT_OF(c) | ARMV8M_CTX_SECURE_OF(c) |
           ARMV81M_CTX_OF(c);
}

/*
 * After a write of the System Control Space, which can turn the MPU or the
 * floating-point unit on or off, or end a HardFault, under a running block: one
 * whose context it is no longer stops there, as after a store into its own code.
 */
static inline void armv7m_scs_wrote(armv7m_cpu_t *c)
{
    if ((c->jit_ctx & (ARMV7M_CTX_NOMPU | ARMV7M_CTX_FP)) !=
        ((armv7m_mpu_ignored(c) ? ARMV7M_CTX_NOMPU : 0u) |
         (armv7m_fpu_live(c) ? ARMV7M_CTX_FP : 0u))) {
        c->smc_stop = true;
    }
}

/*
 * The flags, from the split form translated code keeps into xPSR, and
 * back. Both are no-ops when the form they would produce is already the
 * current one, so a caller does not have to know which it is.
 */
static inline void armv7m_flags_pack(armv7m_cpu_t *c)
{
    if (c->jit_split) {
        /* the four only: translated code leaves the host's Q and GE below */
        c->xpsr = (c->xpsr & 0x0FFFFFFFu) | (c->jit_nzcv & 0xF0000000u);
        c->jit_split = false;
    }
}

static inline void armv7m_flags_unpack(armv7m_cpu_t *c)
{
    if (!c->jit_split) {
        c->jit_nzcv = c->xpsr & 0xF0000000u;
        c->jit_split = true;
    }
}

/*
 * Would a fetch at `addr` succeed? The translator's question, and it
 * must be asked without armv7m_mem_fetch16's side effect: that one
 * records IACCVIOL or IBUSERR in CFSR, which is right for an instruction
 * the core is about to execute and wrong for one a translator merely
 * looked at while deciding where a block ends.
 */
bool armv7m_fetch_probe(const armv7m_cpu_t *c, uint32_t addr, uint16_t *out);

/*
 * One instruction, exactly as the run loop executes it: the IT condition,
 * the instruction, ITAdvance, and the exception if it raised one. What
 * it leaves out is everything *around* an instruction -- the retired
 * count, SysTick, pending interrupts -- which a translated block
 * accounts for itself.
 *
 * Returns true if the instruction completed, in which case r15 is where
 * execution continues; false if it faulted or stopped the core.
 */
bool armv7m_step_insn(armv7m_cpu_t *c, uint16_t w0, uint16_t w1, uint32_t pc);

/* Does the APSR meet this condition? For what looks on, or is out of its loop. */
bool armv7m_cond_holds(const armv7m_cpu_t *c, uint32_t cond);

/* LDR and STR as the interpreter performs them: MemU, with CCR.UNALIGN_TRP. */
armv7m_exc_t armv7m_load_u(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                           uint32_t *out);
armv7m_exc_t armv7m_store_u(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                            uint32_t v);

/* A store landed where translated code came from. */
void armv7m_smc_hit(armv7m_cpu_t *c, uint32_t addr);

/* Of an aligned word or a part of one: anything else is stored in parts. With
 * two cores the range is where the other's reservation is as well. */
static inline void armv7m_wrote(armv7m_cpu_t *c, uint32_t addr)
{
    if (EMU_UNLIKELY((addr - c->smc_lo) < c->smc_span)) {
        armv7m_smc_hit(c, addr);
    }
}

/*
 * Memory, with the common case inline: the MPU off and a hit in the
 * bus's cache, which is then all the checked path would have decided --
 * with no MPU every data access is permitted, and a fetch is refused
 * only from the execute-never spaces. Anything else takes the checked
 * path, which raises the fault if there is one. `access_priv` is left
 * alone on a hit: only the SCS reads it, and a device is never in the
 * bus's cache.
 *
 * Out of line, the two calls per fetched halfword (this, then
 * mpu_permits) were a third of the interpreter's time on the F746, and
 * the data accesses another sixth (docs/frontend/armv7m.md). They read
 * mpu_ctrl, not a flag derived from it, so there is nothing to keep in
 * step: its writers, reset and the SCS, change what this sees by
 * changing the register.
 */
static inline bool armv7m_mpu_off(const armv7m_cpu_t *c)
{
    return (c->mpu_ctrl & ARMV7M_MPU_CTRL_ENABLE) == 0u;
}

/*
 * And, with the Security Extension, the address open to the state in use:
 * its two windows, for data and for a fetch (armv7m_cpu_t::win_lo).
 */
#if ARMV8M_TZ_ANY
#define ARMV8M_OPEN(c, addr) (((addr) - (c)->win_lo) <= (c)->win_span)
#define ARMV8M_OPEN_FETCH(c, addr) (((addr) - (c)->win_f_lo) <= (c)->win_f_span)
#else
#define ARMV8M_OPEN(c, addr) true
#define ARMV8M_OPEN_FETCH(c, addr) true
#endif

static inline armv7m_exc_t armv7m_mem_read(armv7m_cpu_t *c, uint32_t addr,
                                           uint32_t size, bool unpriv,
                                           uint32_t *out)
{
    if (EMU_LIKELY(armv7m_mpu_off(c) && ARMV8M_OPEN(c, addr) &&
                   emu_bus_read_le_hit(c->bus, addr, size, out))) {
        return ARMV7M_X_NONE;
    }
    return armv7m_mem_read_checked(c, addr, size, unpriv, out);
}

static inline armv7m_exc_t armv7m_mem_write(armv7m_cpu_t *c, uint32_t addr,
                                            uint32_t size, bool unpriv,
                                            uint32_t v)
{
    if (EMU_LIKELY(armv7m_mpu_off(c) && ARMV8M_OPEN(c, addr) &&
                   emu_bus_write_le_hit(c->bus, addr, size, v))) {
        armv7m_wrote(c, addr);
        return ARMV7M_X_NONE;
    }
    return armv7m_mem_write_checked(c, addr, size, unpriv, v);
}

/*
 * A whole instruction's fetch, both halfwords at once when both are in
 * the bus's fetch cache: one test of the MPU and the execute-never space
 * and one of the window, where a 32-bit instruction through
 * armv7m_mem_fetch16 made each twice. Returns the length, or 0 for
 * anything else, and the caller then fetches halfword by halfword
 * through armv7m_mem_fetch16, which raises the fault if there is one. A
 * second halfword across a 256 MB boundary, where the execute-never
 * answer can change, is "anything else".
 */
static inline uint32_t armv7m_fetch_insn_hit(armv7m_cpu_t *c, uint32_t pc,
                                             uint16_t *hw, uint16_t *w1)
{
    const emu_bus_t *const bus = c->bus;
    const uint32_t off = pc - bus->fetch_base;

    if (EMU_UNLIKELY(!armv7m_mpu_off(c) || armv7m_default_xn(pc) ||
                     !ARMV8M_OPEN_FETCH(c, pc) || off >= bus->fetch_span)) {
        return 0u;
    }
    *hw = *(const uint16_t *)(const void *)(bus->fetch_host + off);
    if (!armv7m_is_32bit(*hw)) {
        return 2u;
    }
    if (EMU_UNLIKELY(off + 2u >= bus->fetch_span ||
                     ((pc + 2u) & 0x0FFFFFFFu) == 0u)) {
        return 0u;
    }
    *w1 = *(const uint16_t *)(const void *)(bus->fetch_host + off + 2u);
    return 4u;
}

static inline armv7m_exc_t armv7m_mem_fetch16(armv7m_cpu_t *c, uint32_t addr,
                                              uint16_t *out)
{
    if (EMU_LIKELY(armv7m_mpu_off(c) && !armv7m_default_xn(addr) &&
                   ARMV8M_OPEN_FETCH(c, addr) &&
                   emu_bus_fetch16_le_hit(c->bus, addr, out))) {
        return ARMV7M_X_NONE;
    }
    return armv7m_mem_fetch16_checked(c, addr, out);
}

#ifdef __cplusplus
}
#endif

#endif /* ARMV7M_CPU_H */
