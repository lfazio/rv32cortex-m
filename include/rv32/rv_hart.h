/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_hart.h - Architectural state of one RV32 hart.
 *
 * The struct is laid out so the fields the interpreter touches every
 * instruction (x[], pc) sit at offset 0: on Thumb-2 that keeps them within
 * the 5-bit immediate range of LDR/STR, so register access is a single
 * instruction off the hart pointer.
 */
#ifndef RV32_RV_HART_H
#define RV32_RV_HART_H

#include "rv_types.h"
#include "rv_config.h"
#include "emu/emu_bus.h"
#include "emu/emu_cache.h"
#include "emu/emu_cpu.h"
#include "emu/emu_dtlb.h"
#include "rv_csr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* rv_hart_t::etrace (rv_trace.c) */
#define RV_ETRACE_ON 0x01u
#define RV_ETRACE_HOLD 0x02u
#define RV_ETRACE_DATA_ON 0x04u    /* data trace: each access is reported */
#define RV_ETRACE_DATA_ARMED 0x08u /* a trigger may start it: kept a while */
#define RV_ETRACE_DATA_WATCH (RV_ETRACE_DATA_ON | RV_ETRACE_DATA_ARMED)

/*
 * The RISC-V frontend's core state -- what emu_cpu_t is a pointer to when
 * rv32_frontend is the active frontend. It is reached through the ops
 * table by the platforms and cast back to this by the backends.
 */
typedef struct rv_hart {
    /* --- hot state: keep first --- */
    uint32_t x[32]; /* x0 is hardwired zero, written then ignored */
    uint32_t pc;

    struct emu_bus *bus;

    /* --- machine trap setup --- */
    uint32_t mstatus;
    uint32_t mie;
    uint32_t mip;
    uint32_t mtvec;
    uint32_t mscratch;
    uint32_t mepc;
    uint32_t mcause;
    uint32_t mtval;
    uint32_t mcountinhibit;

    /* --- counters (Zicntr) --- */
    uint64_t mcycle;
    uint64_t minstret;

    /*
     * `time` is architecturally a memory-mapped counter owned by the CLINT,
     * not a hart register. This points at the CLINT's mtime so the time/
     * timeh CSRs can read it without the hart knowing about the device.
     */
    const volatile uint64_t *mtime;

#if RV_EXT_F
    /*
     * The floating-point register file, 64 bits wide whether or not D is
     * built in.
     *
     * With D, FLEN is 64 and a single-precision value is **NaN-boxed**:
     * its upper 32 bits are all ones, and a register holding anything
     * else reads as the canonical NaN when used as a float. That is not
     * an addition beside the F operations -- it is a change to every one
     * of them, which is why the accessors in rv_fpu.c exist and why
     * nothing outside that file touches this array.
     *
     * Without D the upper half is unused. Keeping the array one width
     * costs 128 bytes on the target and saves a second set of code
     * paths, which is the trade this project makes elsewhere too.
     */
    uint64_t f[32];
    uint32_t fcsr; /* frm in [7:5], fflags in [4:0] */
#endif

#if RV_EXT_ZVE32X
    /*
     * The vector unit (rv_vec.c): 32 registers of VLEN bits, adjacent, so
     * a register group is one run of bytes and element i of a group at
     * v is at v * RV_VLENB + i * SEW / 8, little-endian. vtype's top bit
     * is vill. The five are rv_vec.c's alone; the CSRs reach them
     * through rv_csr.c.
     */
    uint8_t v[32][RV_VLENB] __attribute__((aligned(8)));
    uint32_t vl;
    uint32_t vtype;
    uint32_t vstart;
    uint32_t vxrm;
    uint32_t vxsat;
#endif

    uint32_t mcounteren;
    uint32_t menvcfg;
#if RV_EXT_S
    uint32_t senvcfg;
#endif

#if RV_EXT_S
    /*
     * The supervisor bank. sstatus, sie and sip are deliberately absent:
     * they are restricted *views* of mstatus, mie and mip rather than
     * registers, so giving them storage would be two places for one piece
     * of state and one of them would go stale.
     */
    uint32_t stvec;
    uint32_t sscratch;
    uint32_t sepc;
    uint32_t scause;
    uint32_t stval;
    uint32_t scounteren;
    uint32_t medeleg;
    uint32_t mideleg;
#endif

#if RV_EXT_SV32
    uint32_t satp;
    /*
     * True when translation is in force for *some* access: satp selects
     * Sv32 and either the fetch privilege or the data privilege is below
     * M. One flag rather than two because it only gates entry to the slow
     * path, which then asks which privilege this particular access uses --
     * MPRV can put those two in different modes.
     */
    bool vm_active;

    /*
     * Bumped by every rv_mmu_flush. The JIT keys its blocks on *virtual*
     * addresses, so a change of mapping invalidates translated code even
     * though satp may not have moved -- SFENCE.VMA after editing a PTE is
     * exactly that case. Comparing a counter is what lets the JIT notice.
     */
    uint32_t vm_gen;

    /*
     * What invalidates every IR JIT block when it moves: the mappings
     * and the PMP configuration. Maintained on the interpreter fallback
     * -- see rv_ir.c -- because both move only through instructions the
     * translator declines, and read by the framework on every block
     * entry, which is why it is a cached value rather than something
     * re-derived.
     */
    uint32_t jit_gen;
    /*
     * What a JIT block was translated *for*: satp, the privilege, and
     * the FP unit's state. Part of a block's identity rather than
     * something that invalidates it -- see emu_jit_hot_t::context and
     * rv_jit_ctx_key.
     */
    uint64_t jit_ctx;
    /*
     * Bumped whenever the PMP *configuration* changes, so a translated
     * block that baked in "this page is executable" is thrown away when
     * that stops being true.
     *
     * Not `pmp_active`, and not rv_pmp_refresh: the flag stays true
     * while the entries under it change, and the refresh is also called
     * on every privilege change, which would flush the code cache
     * thousands of times a second under an operating system. Only the
     * CSR writes that alter an entry touch this.
     */
    uint32_t pmp_gen;

    /*
     * Direct-mapped TLB. Tagged with the full VPN, so no flush is needed
     * on an ASID change that does not alter the mapping -- but satp writes
     * and SFENCE.VMA flush it wholesale, which is the conservative reading
     * of both and costs nothing measurable next to a walk.
     *
     * Permissions are stored rather than resolved, because whether an
     * entry may serve an access depends on the privilege, SUM and MXR at
     * the time of the access, not at the time of the fill.
     */
    struct {
        uint32_t vpn; /* virtual page number; entry invalid if !valid */
        uint32_t ppn; /* physical base of the page                    */
        uint8_t pte; /* the PTE's V/R/W/X/U/G/A/D bits, verbatim     */
        bool valid;
    } tlb[RV_TLB_ENTRIES];
#endif

#if RV_EXT_SDTRIG
    uint32_t tselect;
    uint32_t tdata1[RV_TRIG_COUNT];
    uint32_t tdata2[RV_TRIG_COUNT];
    /* True once some trigger is armed, or trig_fire holds something;
     * gates the checks out of the hot path. */
    bool trig_active;
    /*
     * The trace actions (rv_trig.c, docs/trace.md): RV_TRIG_ON, _OFF and
     * _NOTIFY -- the hart-to-encoder trigger[2:0] -- the instruction now
     * running has fired, given to the encoder once it retires; and
     * RV_TRIG_HELD while tracing goes on past a trace-off, to see whether
     * the next instruction turns it back on. In trig_active's padding:
     * the hart does not grow.
     */
    uint8_t trig_fire;
#endif

#if RV_EXT_PMP
    uint32_t pmpcfg[RV_PMP_ENTRIES / 4u];
    uint32_t pmpaddr[RV_PMP_ENTRIES];
    /*
     * True when some entry is both locked and enabled, or the hart runs
     * below M. Then PMP can deny any access, so this gates the check out
     * of the hot path for every guest that does not use it.
     */
    bool pmp_active;
    /*
     * True when some entry is enabled at all. An unlocked entry can still
     * refuse M an access: the one that matches must hold every byte,
     * "irrespective of the L, R, W and X bits" -- so an access half in
     * it fails. With four-byte granules only an access crossing one can
     * be half in an entry: see rv_pmp_needed.
     */
    bool pmp_any;
#endif

#if RV_EXT_A
    /* This hart's LR/SC reservation: a word, by its physical address. */
    uint32_t resv_addr;
    bool resv_valid;
#if RV_HART_COUNT > 1u
    /*
     * Some hart holds a reservation, this one or another: what a store
     * asks before it may leave out the question of whose it breaks, the
     * translated one included. Written in every hart by the one that takes
     * or gives up a reservation (rv_hart.c).
     */
    uint8_t resv_guard;
    /* Parked by WRS.NTO, which the reservation's end wakes as well. */
    bool wrs_wait;
    uint32_t resv_val; /* what LR read, which SC finds there or fails */
#endif
#endif

#if RV_EXT_ZICBOM
    /*
     * Platform cache maintenance, or NULL on a system without caches (in
     * which case the CBO instructions retire without doing anything, which
     * the spec permits).
     */
    const emu_cache_ops_t *cache;
#endif

#if RV_LAZY_IRQ_CHECK
    /*
     * Set whenever something may have made an interrupt deliverable: a
     * device raising a line, a write to mstatus or mie, or an MRET
     * restoring MIE. The run loop calls rv_hart_pending_irq only when this
     * is set, and clears it when the check comes back empty.
     *
     * volatile because a platform may raise a line from an ARM interrupt
     * handler while the run loop is executing. The loop must clear this
     * *before* evaluating, not after: clearing afterwards would overwrite
     * a set that an interrupt handler performed during the evaluation, and
     * that interrupt would then go unnoticed until something else happened
     * to dirty the flag again.
     */
    volatile bool irq_dirty;
#endif

    /*
     * trig_active || pmp_active, so the fetch path tests one flag rather
     * than one per feature.
     *
     * Anything on the fetch path is paid by every instruction whether the
     * feature is used or not, and both of these are almost always false.
     * Testing them independently measured 9.3% on CoreMark, which arms
     * neither. Maintained by rv_trig_refresh and rv_pmp_refresh, the only
     * writers of the flags it combines; it lives outside both #ifdefs so
     * the fetch path does not need to know which are configured in.
     */
    bool fetch_guard;
    /*
     * The data path's one flag: vm_active, pmp_active or pmp_any. One
     * load where testing two had been, and maintained with fetch_guard.
     */
    bool data_guard;
    /*
     * E-Trace (rv_trace.c, docs/trace.md): RV_ETRACE_ON while the
     * encoder traces, which puts every fetch through fetch_guard's slow
     * path, where the hart reports each instruction, and is part of a
     * block's context, so a block built to report its control transfers
     * is entered only while they are wanted; RV_ETRACE_HOLD from
     * tracing's start to the first instruction interpreted after it,
     * which tells the encoder where the hart is before translated code
     * may run (rv_trace_resume). jit_blocked is the hold and Sdtrig,
     * which keep translated code off. In the padding before hartid: at
     * the struct's end, with a pointer, the hart grew and RV32 CoreMark
     * under the JIT was 0.48% slower on the F746 at two layouts.
     */
    uint8_t etrace;
    bool jit_blocked;

    uint32_t hartid;
    uint8_t priv; /* always RV_PRIV_M on this implementation */
    uint8_t state; /* emu_state_t */

#if EMU_ENABLE_STATS
    uint32_t trap_count;
    uint32_t insn_retired_lo; /* cheap 32-bit mirror for the monitor */
#endif

#if EMU_ENABLE_TRACE
    emu_trace_fn trace;
    void *trace_user;
#endif

#if RV_ENABLE_ECALL_HOOK
    /*
     * Optional ECALL interception, for host-side test harnesses and for
     * platforms that want to offer SBI-style services alongside the
     * memory-mapped devices. Return true to consume the ECALL (execution
     * resumes after it); return false to take the normal trap. When
     * NULL, ECALL always traps, which is the architectural behaviour.
     *
     * **Consulted only for an ECALL taken in M-mode.** Semihosting is
     * for a guest with no operating system, and those run in M-mode;
     * a guest that brought its own kernel must keep its syscalls. An
     * S-mode ECALL is an SBI call and belongs to the firmware, and a
     * U-mode one belongs to whatever kernel is above it. Answering
     * those imitates success almost perfectly -- the usual handler
     * returns the length it was given and ignores the descriptor, and
     * reads the buffer physically, which under Sv32 is not where a user
     * pointer points -- so userspace goes mute while every call
     * succeeds. See tests/unit/test_ecall.c.
     *
     * The handler sees an emu_syscall_t rather than the hart, so the same
     * newlib write/exit implementation serves any frontend: unpacking the
     * RISC-V convention -- number in a7, arguments in a0-a3, result to a0
     * -- happens here, at the one place that knows it.
     */
    emu_syscall_fn ecall;
    void *ecall_user;
#endif

    void *user; /* opaque platform pointer */

#if RV_EXT_ZIHPM
    /*
     * Zihpm. Counter n is element n - 3 of each array.
     *
     * `hpm_armed` has a bit per element that is counting something: an
     * event selected, and not inhibited. It is what rv_hart_trap tests,
     * so a guest that programs no counter pays one load and one
     * not-taken branch per *trap* and nothing per instruction. It is
     * derived state -- rv_hpm_rearm is its only writer, and reset calls
     * it rather than clearing the word by hand, for the reason
     * fetch_guard's note gives.
     *
     * **Last in the struct, and that is the point of where it is.** It
     * is 352 bytes that almost no guest touches. Beside the other
     * counters, where it reads best, it moved every field after it --
     * the FP registers, the state word, the fetch guard, the PMP and
     * reservation state -- by that much, and where the emulator's hot
     * data and code land has been measured at 10% on the F746 with no
     * change to what is executed. Cold state goes where it displaces
     * nothing.
     */
    uint64_t mhpmcounter[RV_HPM_COUNT];
    uint32_t mhpmevent[RV_HPM_COUNT];
    uint32_t hpm_armed;
#if RV_EXT_SSCOFPMF
    uint32_t mhpmeventh[RV_HPM_COUNT]; /* OF and the inhibits; see rv_csr.h */
#endif
#endif

    /*
     * Where an access that crossed a page boundary was really refused.
     *
     * Written by the one function that splits an access, read and
     * cleared by rv_hart_trap. `split_req` is the address the access was
     * *asked* for, which is what its caller will hand the trap as tval;
     * the trap substitutes `split_at` only if the two match. So a record
     * left behind by a caller that dropped its exception cannot rewrite
     * some later, unrelated trap -- it is checked against what it was
     * for, not merely against being set. Cold, and at the end for the
     * reason given above.
     */
    uint32_t split_req;
    uint32_t split_at;
    bool split_valid;

    /*
     * Whether translated blocks inline the peripheral window, which they
     * do once the guest has driven peripherals through the bus
     * EMU_JIT_PT_ARM_AT times -- see emu_ir_ptwin_t. Set by the JIT's
     * bind, cleared by reset. Cold, and at the end.
     */
    bool pt_armed;

    /*
     * The image window, the same way: see EMU_JIT_ROM_ARM_AT. Its count
     * is of reads of the image a block left to the JIT's load helper,
     * kept here rather than on the bus because only this frontend's JIT
     * asks -- on the bus it was paid by every interpreter.
     */
    bool rom_armed;
    uint32_t rom_reads;

    /*
     * Traps entered from inside a translated block, by its helpers
     * (rv_ir.c): the dispatcher charges each as the interpreter does, one
     * unit of the budget (emu_jit_hot_t::charged). Cold, and past pc, which
     * is as far as the differential checker compares.
     */
    uint32_t ir_traps;

#if RV_EXT_SV32
    /*
     * A bit per 4 MiB region -- per VPN[1] -- that has had a translation
     * through a megapage since the last global flush, so that an
     * SFENCE.VMA naming one address in it can reach the other pieces;
     * see rv_mmu_flush_page. Set by the walk, cleared by rv_mmu_flush
     * and nothing else: not by a satp write, because a fence with an
     * address applies to every address space, and translated blocks of
     * the old one survive the switch. Read only by a page fence.
     */
    uint32_t mega_regions[32];
#endif

#if RV_HAVE_DTLB
    /*
     * The data TLB in host addresses, one table per privilege a load or
     * store is made at below M: [0] U-mode, [1] S-mode -- see rv_dtlb.c
     * for what may be filled and what clears it. Probed by both JIT
     * backends inline and by the interpreter's guarded path; never by
     * an M-mode access, which is why it can sit at the end.
     */
    emu_dtlb_entry_t dtlb[RV_DTLB_TABLES][RV_DTLB_ENTRIES];
    /*
     * The same for instruction fetch, by the privilege the hart runs at,
     * and holding less: `read` is the page number if an instruction may
     * be fetched there, `addend` takes it to the *physical* page -- the
     * walk's and PMP's answer, not a host pointer, so the fetch itself
     * still goes to the bus -- and `write` is the page number if the fill
     * refused it. Probed by the interpreter's guarded fetch and by the
     * translator's, cleared with the data tables.
     */
    emu_dtlb_entry_t itlb[RV_DTLB_TABLES][RV_DTLB_ENTRIES];
    /* What it did, for the stats line: an unread table is not a cache. */
    uint32_t dtlb_fills;
    uint32_t dtlb_flushes;
    uint32_t itlb_fills;
#endif
#if RV_EXT_ZKR
    /* Zkr: who below M may poll `seed` (MSECCFG_USEED, _SSEED). Read on
     * a seed access only, so with the cold state at the end. */
    uint32_t mseccfg;
#endif
#if RV_EXT_SSTC
    /* menvcfg's upper half, which is STCE, and the compare it is about:
     * looked at when time moves and when a CSR of theirs is written. */
    uint32_t menvcfgh;
    uint64_t stimecmp;
#endif
} rv_hart_t;

#if RV_HAVE_DTLB
/* The table a data access at `priv` (below M) probes. */
static inline uint32_t rv_dtlb_table(uint32_t priv)
{
    return (RV_DTLB_TABLES == 1u || priv == RV_PRIV_U) ? 0u : 1u;
}

/*
 * The fetch table's entry for `va` at the privilege the hart runs at, or
 * NULL in M-mode, which has no table.
 */
static inline const emu_dtlb_entry_t *rv_itlb_entry(const rv_hart_t *h,
                                                    uint32_t va)
{
    if (h->priv == RV_PRIV_M) {
        return NULL;
    }
    return &h->itlb[rv_dtlb_table(h->priv)]
                   [(va >> EMU_DTLB_PAGE_SHIFT) & (RV_DTLB_ENTRIES - 1u)];
}

/*
 * The physical address a fetch at `va` goes to, if the table vouches for
 * its page -- translated, and executable by PMP for all of it -- else
 * false, and the caller asks the walk and PMP.
 */
static inline bool rv_itlb_lookup(const rv_hart_t *h, uint32_t va,
                                  uint32_t *pa)
{
    const emu_dtlb_entry_t *const e = rv_itlb_entry(h, va);

    if (e == NULL || e->read != va >> EMU_DTLB_PAGE_SHIFT) {
        return false;
    }
    *pa = va + (uint32_t)e->addend;
    return true;
}
#endif

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

/* Zero the hart, attach the bus, and apply reset values. */
void rv_hart_init(rv_hart_t *h, emu_bus_t *bus, uint32_t hartid);

/* Reset architectural state and jump to `reset_pc`. */
void rv_hart_reset(rv_hart_t *h, uint32_t reset_pc);

/*
 * Boot protocol. After reset, hand the guest the things only the platform
 * knows: a stack pointer at the top of guest RAM, its hart id, and how
 * much RAM it actually has. Guests that ignore this and use their own link
 * script still work, which is why it is a separate call rather than part
 * of rv_hart_reset.
 *
 *   sp (x2) = the top of what the guest may use, 16-byte aligned --
 *             below the device tree when there is one, or the top of
 *             RAM when there is not
 *   a0 (x10) = hartid
 *   a1 (x11) = the device tree, or the RAM size when there is none
 *
 * **a1 follows the image.** The supervisor convention -- OpenSBI,
 * U-Boot, Linux -- puts a flattened device tree there. The bare-metal
 * guests in this tree have none and were given the RAM size, which is
 * this project's own convention and what `hello` and `coremark` read.
 */
void rv_hart_boot(rv_hart_t *h, const emu_boot_info_t *info);

/* misa value for the configured extension set. */
uint32_t rv_hart_misa(void);

/* ------------------------------------------------------------------ */
/* Traps and interrupts                                                */
/* ------------------------------------------------------------------ */

/*
 * Enter a trap: save pc/cause/tval into mepc/mcause/mtval, push MIE to
 * MPIE, and set pc from mtvec. `cause` is a bare exception code, or an
 * interrupt code ORed with RV_CAUSE_INTERRUPT.
 */
void rv_hart_trap(rv_hart_t *h, uint32_t cause, uint32_t tval);

/*
 * rv_hart_trap for a caller that has already counted the instruction
 * as retired -- the interpreter's loop, which sends a trap through the
 * same increment as any other instruction. An instruction that traps
 * has not retired, ECALL and EBREAK included, so this takes minstret
 * and mcycle back by one under the same inhibit bits; the loop's
 * increment then leaves them where they were. Sail and Spike agree on
 * minstret (tests/arch-test/probes/instret.S); mcycle is the
 * implementation's to define, and here it follows minstret, as the
 * JIT's count of what a block retired always has.
 *
 * A function of its own rather than a change to the loop, which the
 * compiler is sensitive to: a label past the increments, suppressing
 * them through ctr_written and a helper returning the new pc each read
 * 0.5-1.1% more host instructions on CoreMark (callgrind), for paths no
 * benchmark takes. This changes only which function the loop calls, and
 * is EMU_NOIPA because without it GCC cloned it per constant cause and
 * split the interpreter, for 1.2%. With LTO in one partition it is
 * 0.00% on every interpreter; in the default partitioning, which an
 * unrelated change can move, ARMv7-M's read +1.0% -- so the variants'
 * figures above are an upper bound, not their cost (docs/TODO.md).
 */
void rv_hart_trap_unretire(rv_hart_t *h, uint32_t cause, uint32_t tval);

/*
 * Return the pending-and-enabled interrupt cause, or RV_EXC_NONE. Honours
 * mstatus.MIE, so it returns nothing while interrupts are globally masked.
 */
rv_exc_t rv_hart_pending_irq(const rv_hart_t *h);

/*
 * True if WFI should resume.
 *
 * Deliberately *not* rv_hart_pending_irq. The enable bits mstatus.MIE and
 * mstatus.SIE decide whether a trap is taken; they do not decide whether a
 * parked hart wakes. The spec is explicit that the global enable is not
 * consulted for resumption, and the reason is visible the moment there is
 * a second privilege level: a supervisor executing WFI with SIE clear --
 * which is the normal state inside its own trap handler -- would otherwise
 * park forever on an interrupt that is pending and enabled for it.
 *
 * Waking without a deliverable interrupt is harmless and intended:
 * execution simply resumes at the instruction after the WFI.
 */
static EMU_ALWAYS_INLINE bool rv_hart_wfi_wake(const rv_hart_t *h)
{
#if RV_EXT_A && RV_HART_COUNT > 1u
    if (h->wrs_wait && !h->resv_valid) {
        return true; /* WRS.NTO: another hart wrote the reserved word */
    }
#endif
    return (h->mip & h->mie) != 0u;
}

/* Whether harts are threads, and what they share has to be atomic. */
#if EMU_SMP && RV_HART_COUNT > 1u
#define RV_HARTS_PARALLEL 1
#else
#define RV_HARTS_PARALLEL 0
#endif

/*
 * The interrupt lines of a hart, which another hart's store to its msip
 * raises while it runs: set first and cleared after, so no moment has a bit
 * low that stays set.
 */
static EMU_ALWAYS_INLINE void rv_hart_mip_write(rv_hart_t *h, uint32_t mask,
                                                uint32_t val)
{
#if RV_HARTS_PARALLEL
    (void)__atomic_fetch_or(&h->mip, val & mask, __ATOMIC_SEQ_CST);
    (void)__atomic_fetch_and(&h->mip, val | ~mask, __ATOMIC_SEQ_CST);
#else
    h->mip = (h->mip & ~mask) | (val & mask);
#endif
}

#if RV_EXT_SSTC
/* STIP as the supervisor's compare and time have it now, while M lets it
 * have one; otherwise STIP is M's to write, and is left. */
void rv_hart_stimer(rv_hart_t *h);
#endif

/*
 * What every translated block baked in has changed: a mapping, or the PMP's
 * entries. Each hart counts its own (vm_gen, pmp_gen); a code cache compares
 * one count, and this is it: a cache is a thread's, so the count is too. The
 * harts that take turns share both, those that run at once have one each,
 * and `--serial` in a build for the second is the first.
 */
#if RV_HART_COUNT > 1u
extern EMU_PER_CORE uint32_t rv_code_gen;
#define RV_CODE_MOVED() ((void)rv_code_gen++)
#else
#define RV_CODE_MOVED() ((void)0)
#endif

/* From one hart's stack pointer at reset to the next one's, below it. */
#define RV_BOOT_STACK_BYTES 4096u

#if RV_LAZY_IRQ_CHECK
/*
 * Take the flag down before looking at the lines. In parallel as one
 * exchange: a plain store may still be on its way when the lines are read,
 * and would then land on top of the flag another hart had put up with its
 * line, and the interrupt would wait for the next round to be told the time.
 */
static EMU_ALWAYS_INLINE void rv_hart_irq_look(rv_hart_t *h)
{
#if RV_HARTS_PARALLEL
    (void)__atomic_exchange_n(&h->irq_dirty, false, __ATOMIC_SEQ_CST);
#else
    h->irq_dirty = false;
#endif
}
#endif

/*
 * FENCE, where another hart is running: x86's loads and stores are in the
 * order RVWMO's fences ask for but for a store and a load behind it, and an
 * M-profile's are asked for a DMB. With one thread there is no order to keep.
 */
static EMU_ALWAYS_INLINE void rv_hart_fence_all(void)
{
#if RV_HARTS_PARALLEL
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

/* Whether this FENCE has to be made at all, by its fields. */
static EMU_ALWAYS_INLINE bool rv_fence_orders(uint32_t insn)
{
#if RV_HARTS_PARALLEL && defined(__x86_64__)
    /* pred W (bit 24) and succ R (bit 21); fm = TSO leaves out the pair. */
    return (insn & (1u << 24)) != 0u && (insn & (1u << 21)) != 0u &&
           (insn >> 28) != 8u;
#else
    (void)insn;
    return RV_HARTS_PARALLEL != 0;
#endif
}

#if RV_EXT_A
#if RV_HART_COUNT > 1u
/*
 * The harts that share memory, told by the frontend as it brings each up:
 * number 0 begins a new set. A hart nobody told of -- a test's own -- has
 * its own reservation and nothing else to break.
 */
void rv_hart_join(rv_hart_t *h);

/* Reservations on any word of [addr, addr + size): this hart's, if `own`,
 * and every other's. For rv_resv_store and an atomic's store. */
void rv_resv_break(rv_hart_t *h, uint32_t addr, uint32_t size, bool own);
void rv_resv_drop(rv_hart_t *h); /* this hart's, whatever it is on */
#define RV_RESV_GUARD resv_guard
#else
#define RV_RESV_GUARD resv_valid
static EMU_ALWAYS_INLINE void rv_resv_drop(rv_hart_t *h)
{
    h->resv_valid = false;
}
#endif

/*
 * A store to physical `addr`, about to be made: any store to the reserved
 * word breaks the reservation, a hart's own and a trap handler's too.
 */
static EMU_ALWAYS_INLINE void rv_resv_store(rv_hart_t *h, uint32_t addr,
                                            uint32_t size)
{
#if RV_HART_COUNT > 1u
    if (EMU_UNLIKELY(h->resv_guard != 0u)) {
        rv_resv_break(h, addr, size, true);
    }
#else
    (void)size;
    if (EMU_UNLIKELY(h->resv_valid && (addr & ~3u) == h->resv_addr)) {
        h->resv_valid = false;
    }
#endif
}
#endif /* RV_EXT_A */

/* Raise or clear a device interrupt line (RV_INT_M_*). */
void rv_hart_set_irq(rv_hart_t *h, unsigned cause, bool level);

/* ------------------------------------------------------------------ */
/* Memory helpers (permission-checked, used by the interpreter)        */
/* ------------------------------------------------------------------ */

/*
 * A caller that gets an exception back traps with the address it asked
 * for, and that is right for every access but one kind: an access that
 * crosses a page boundary and is refused in the *second* page has to
 * name the second page, or a kernel's fault handler maps a page that is
 * already mapped, returns, and takes the same fault for ever.
 *
 * That case reports itself, through `split_*` in the hart, and
 * rv_hart_trap applies it. It is done that way rather than by handing
 * every caller the address because these two are on the path every
 * guest instruction that touches memory takes: an out-parameter for the
 * fault address measured +1.3% of the interpreter's host instructions on
 * CoreMark, to serve a case most guests cannot reach.
 */
rv_exc_t rv_hart_load(rv_hart_t *h, uint32_t addr, uint32_t size,
                      bool sign_extend, uint32_t *out);
rv_exc_t rv_hart_store(rv_hart_t *h, uint32_t addr, uint32_t size,
                       uint32_t val);

#if RV_EXT_D || RV_EXT_ZVE64X
/*
 * A doubleword, for FLD and FSD, and for a vector's element of 64 bits.
 *
 * One access of eight bytes, which is not what two word accesses are:
 * it is aligned to eight, PMP has to hold all eight in one entry, and
 * nothing is stored unless all of it can be. The bus is 32 bits wide, so
 * it is *carried out* as two transactions -- after everything that can
 * refuse it has been asked about the whole.
 */
rv_exc_t rv_hart_load64(rv_hart_t *h, uint32_t addr, uint64_t *out,
                        uint32_t *tval);
rv_exc_t rv_hart_store64(rv_hart_t *h, uint32_t addr, uint64_t val,
                         uint32_t *tval);
#endif

/* rv_hart_t::trig_fire: trigger[2:0] of RHTI 2.2.4, and the held stop.
 * The first three are the trace encoder's input too (rv_trace.c). */
#define RV_TRIG_ON 0x01u
#define RV_TRIG_OFF 0x02u
#define RV_TRIG_NOTIFY 0x04u
#define RV_TRIG_SIGNALS 0x07u
#define RV_TRIG_HELD 0x08u

#if RV_EXT_SDTRIG
void rv_trig_refresh(rv_hart_t *h);
void rv_trig_write_tdata1(rv_hart_t *h, uint32_t val);

/*
 * True if an armed trigger whose action is a breakpoint matches. One
 * whose action is a trace action adds it to trig_fire instead. Only
 * consulted when trig_active.
 */
bool rv_trig_check(rv_hart_t *h, uint32_t addr, emu_access_t acc);

/*
 * The interpreter's fetch at `pc`, while trig_active: the instruction
 * before has retired, so its trace actions go to the encoder; then this
 * one's execute triggers. True for a breakpoint.
 */
bool rv_trig_fetch(rv_hart_t *h, uint32_t pc);

/* A trap is being taken while trig_fire holds something (rv_hart_trap). */
void rv_trig_trap(rv_hart_t *h, uint32_t cause);
#endif

/*
 * The privilege level a load or store is checked at, which is not always
 * the one the hart is running at.
 *
 * MPRV makes data accesses use MPP's privilege instead, so that M-mode
 * software can touch memory exactly as the mode it is about to return to
 * would see it -- the way a kernel validates a pointer a user process
 * handed it. Instruction fetch is explicitly *not* affected and always
 * uses h->priv, which is what makes this a separate accessor rather than a
 * correction applied to h->priv itself.
 *
 * MPRV can only be set by M-mode, and MRET clears it when returning below
 * M, so it cannot outlive the mode that armed it.
 */
/* Recompute h->fetch_guard. Called by rv_trig_refresh and rv_pmp_refresh. */
static EMU_ALWAYS_INLINE void rv_hart_refresh_fetch_guard(rv_hart_t *h)
{
    bool g = false;
#if RV_EXT_SDTRIG
    g = g || h->trig_active;
#endif
#if RV_EXT_PMP
    g = g || h->pmp_active;
#endif
#if RV_EXT_SV32
    g = g || h->vm_active;
#endif
    g = g || (h->etrace & (uint8_t)~RV_ETRACE_DATA_ARMED) != 0u;
    h->fetch_guard = g;

    bool b = (h->etrace & (RV_ETRACE_HOLD | RV_ETRACE_DATA_ON)) != 0u;
#if RV_EXT_SDTRIG
    b = b || h->trig_active;
#endif
    h->jit_blocked = b;

    bool d = false;
#if RV_EXT_PMP
    d = d || h->pmp_active || h->pmp_any;
#endif
#if RV_EXT_SV32
    d = d || h->vm_active;
#endif
#if RV_ETRACE_DATA_CODE
    /* Data trace: every access by its slow path, which reports it, and
     * translated code off (docs/trace.md, stage 3). */
    d = d || (h->etrace & RV_ETRACE_DATA_ON) != 0u;
#if RV_EXT_SDTRIG
    d = d || ((h->etrace & RV_ETRACE_DATA_ARMED) != 0u && h->trig_active);
#endif
#endif
    h->data_guard = d;
}

#if RV_EXT_PMP
/*
 * Whether a data access must ask PMP. Below M, or with an entry locked,
 * always (pmp_active). Otherwise only one that crosses a four-byte
 * granule, since only that can be half inside an entry -- which fails
 * even an unlocked one, in M (probes/pmpstraddle.S): a misaligned access,
 * a doubleword, a cache block. An aligned word cannot; nor can a fetch,
 * which is checked a halfword at a time.
 */
static EMU_ALWAYS_INLINE bool rv_pmp_needed(const rv_hart_t *h, uint32_t addr,
                                           uint32_t size)
{
    return h->pmp_active || (h->pmp_any && (addr & 3u) + size > 4u);
}
#endif

static EMU_ALWAYS_INLINE uint32_t rv_hart_data_priv(const rv_hart_t *h)
{
#if RV_EXT_U
    if ((h->mstatus & MSTATUS_MPRV) != 0u) {
        return (h->mstatus & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT;
    }
#endif
    return h->priv;
}

#if RV_EXT_SV32
/*
 * Recompute vm_active. Call after any write to satp or mstatus, and after
 * any change to h->priv -- all three can start or stop translation.
 */
void rv_mmu_refresh(rv_hart_t *h);

/*
 * M-extension division, shared by the interpreter and the JIT's helper.
 *
 * **Here rather than in rv_interp.c, where it was, because there are now
 * two callers.** The JIT used to decline divide entirely -- the comment
 * said open-coding it means reproducing RISC-V's divide-by-zero and
 * overflow rules per host -- which is a good argument against
 * open-coding and none at all against a helper call. A second copy of
 * these four functions is exactly the drift this tree keeps `rv_hart_amo`
 * and `rv_hart_cbo` beside the state to avoid.
 */
/*
 * RISC-V defines division by zero and signed overflow as producing specific
 * values rather than trapping, so these cases are handled explicitly. C
 * would treat INT32_MIN / -1 as undefined behaviour.
 */
static EMU_ALWAYS_INLINE uint32_t rv_div_s(int32_t a, int32_t b)
{
    if (EMU_UNLIKELY(b == 0)) {
        return 0xFFFFFFFFu; /* -1 */
    }
    if (EMU_UNLIKELY(a == INT32_MIN && b == -1)) {
        return (uint32_t)INT32_MIN; /* overflow wraps to the dividend */
    }
    return (uint32_t)(a / b);
}

static EMU_ALWAYS_INLINE uint32_t rv_rem_s(int32_t a, int32_t b)
{
    if (EMU_UNLIKELY(b == 0)) {
        return (uint32_t)a;
    }
    if (EMU_UNLIKELY(a == INT32_MIN && b == -1)) {
        return 0u;
    }
    return (uint32_t)(a % b);
}

static EMU_ALWAYS_INLINE uint32_t rv_div_u(uint32_t a, uint32_t b)
{
    return EMU_UNLIKELY(b == 0u) ? 0xFFFFFFFFu : (a / b);
}

static EMU_ALWAYS_INLINE uint32_t rv_rem_u(uint32_t a, uint32_t b)
{
    return EMU_UNLIKELY(b == 0u) ? a : (a % b);
}

/* Discard every cached translation. A global SFENCE.VMA and satp writes
 * land here. */
void rv_mmu_flush(rv_hart_t *h);

/*
 * SFENCE.VMA naming an address: invalidate that page and nothing else --
 * unless the address lies in a 4 MiB region something was translated
 * through a megapage in, where the fence has to reach every piece of the
 * megapage that is cached and is a global flush instead.
 *
 * **This is the overwhelmingly common case and was treated as the rare
 * one.** A Linux boot issues 8 global SFENCE.VMAs against 131,890
 * carrying an address, and every one of the 131,890 used to discard all
 * 1,750 resident blocks -- which is what made the run translate
 * 1,026,399 times.
 *
 * Narrowing is legal in one direction only: flushing more than asked is
 * always correct, flushing less never is. So the TLB entry for the page
 * goes, and the JIT is told the page rather than told everything.
 */
void rv_mmu_flush_page(rv_hart_t *h, uint32_t vaddr);

/*
 * Invalidate the TLB without telling the JIT its blocks are stale.
 *
 * **Only for a change of address space, never for a change of
 * mapping.** Switching satp does not alter what any page contains -- it
 * chooses a different set of pages -- and translated blocks carry the
 * satp they were built under in their identity, so blocks from both
 * spaces stay valid and are told apart at lookup. Bumping the
 * generation here instead flushed the whole code cache on every context
 * switch: 129,293 flushes and 952,308 translations across one Linux
 * boot, which made the JIT slower than no JIT.
 *
 * Editing a PTE *is* a change of mapping, and the architecture requires
 * an SFENCE.VMA to make it visible -- that still goes through
 * rv_mmu_flush and still invalidates every block.
 */
void rv_mmu_flush_tlb(rv_hart_t *h);

/*
 * Translate a virtual address for one access. Returns RV_EXC_NONE and
 * writes *pa, or the page-fault cause for `acc`.
 *
 * Only called when vm_active; a hart with satp in Bare mode, or running in
 * M-mode, never reaches it.
 */
rv_exc_t rv_mmu_translate(rv_hart_t *h, uint32_t va, emu_access_t acc,
                          uint32_t *pa);
#endif

#if RV_EXT_PMP
/*
 * Recompute pmp_active. Call after any write to a pmpcfg CSR, after any
 * change to h->priv, and after any write to mstatus (MPRV and MPP move the
 * privilege data accesses are checked at). Below M-mode PMP must always be
 * consulted, because matching no entry denies rather than permits.
 */
void rv_pmp_refresh(rv_hart_t *h);

/*
 * True if the access is permitted. Only consulted when pmp_active, which
 * is what keeps PMP off the hot path for guests that never lock an entry.
 */
bool rv_pmp_check(const rv_hart_t *h, uint32_t addr, uint32_t size,
                  emu_access_t acc);

/*
 * When exactly one PMP entry is enabled, report its bounds and return true.
 * The range is where the full check is *required*, not what is permitted:
 * anything outside matches no entry and is allowed in M-mode. The JIT uses
 * it to keep its inlined memory path when a guest arms PMP.
 */
bool rv_pmp_simple(const rv_hart_t *h, uint32_t *lo, uint32_t *hi);

/*
 * What PMP grants every byte of the 4 KiB page at `page`, for a data
 * access at `priv` below M -- or nothing, if the bytes do not all have
 * the same answer. For the data TLB, which caches a page at a time.
 */
void rv_pmp_page_rights(const rv_hart_t *h, uint32_t page, uint32_t priv,
                        bool *read, bool *write, bool *exec);
#endif

#if RV_HAVE_DTLB
/*
 * Empty both tables. Everything a data TLB entry depends on lands here
 * or in rv_dtlb_flush_page when it changes: satp, SFENCE.VMA, the PMP
 * configuration, reset.
 */
void rv_dtlb_flush(rv_hart_t *h);

/* An SFENCE.VMA naming `va`: that page's entries, in every table. */
void rv_dtlb_flush_page(rv_hart_t *h, uint32_t va);

/*
 * Offer the page an access just completed in: `va` translated to `pa`,
 * at the data privilege the hart is at now. Fills an entry only if the
 * answer is the same for every aligned access in the page and nothing
 * that could change it goes unseen -- see rv_dtlb.c.
 */
void rv_dtlb_fill(rv_hart_t *h, uint32_t va, uint32_t pa);

/*
 * The same for a fetch that just succeeded at `va`, translated to `pa`,
 * at the privilege the hart runs at: fills the instruction table if the
 * whole page may be executed and is memory.
 */
void rv_itlb_fill(rv_hart_t *h, uint32_t va, uint32_t pa);
#endif

#if RV_EXT_SV32 && RV_HAVE_DTLB
/*
 * What the leaf for `va` lets a data TLB cache at `priv`: false if
 * nothing, else whether stores too. Asked just after `va` translated, so
 * the leaf is the TLB's.
 */
bool rv_mmu_dtlb_rights(const rv_hart_t *h, uint32_t va, uint32_t priv,
                        bool *writable);

/* Whether the leaf for `va` lets the fetch table cache it at `priv`. */
bool rv_mmu_itlb_rights(const rv_hart_t *h, uint32_t va, uint32_t priv);
#endif

#if RV_EXT_F
/*
 * Execute one F-extension instruction. `insn` is the full 32-bit encoding;
 * OP-FP, the fused multiply-adds, FLW and FSW all route here. Returns
 * RV_EXC_NONE, or the cause to report; *tval receives the value for mtval,
 * which for a load or store fault is the address.
 *
 * Kept out of the interpreter's switch so the same implementation can back
 * a JIT helper without duplicating the rounding and flag rules.
 */
rv_exc_t rv_hart_fp(rv_hart_t *h, uint32_t insn, uint32_t *tval);
#endif

#if RV_EXT_A
/* funct5 field of an AMO encoding (inst[31:27]). */
#define RV_AMO_ADD 0x00u
#define RV_AMO_SWAP 0x01u
#define RV_AMO_LR 0x02u
#define RV_AMO_SC 0x03u
#define RV_AMO_XOR 0x04u
#define RV_AMO_OR 0x08u
#define RV_AMO_AND 0x0Cu
#define RV_AMO_MIN 0x10u
#define RV_AMO_MAX 0x14u
#define RV_AMO_MINU 0x18u
#define RV_AMO_MAXU 0x1Cu
#define RV_AMO_CAS 0x05u /* Zacas: amocas.w */
#define RV_AMO_LOAD_ACQ 0x06u /* Zalasr: lb/lh/lw.aq[rl] */
#define RV_AMO_STORE_REL 0x07u /* Zalasr: sb/sh/sw.[aq]rl */

/*
 * Execute one instruction of the AMO opcode -- LR/SC, an AMO, amocas or
 * a Zalasr load-acquire or store-release -- including the test that the
 * encoding exists. Returns RV_EXC_NONE, or the cause, with `tval` the
 * value the trap records for it.
 *
 * The one entry point for both backends: see rv_hart.c.
 */
rv_exc_t rv_hart_atomic(rv_hart_t *h, uint32_t insn, uint32_t *tval);

/* True if `funct5` names an operation this core implements. */
bool rv_amo_valid(uint32_t funct5);

/*
 * Execute one A-extension operation, including the alignment check, the
 * reservation bookkeeping and the write of rd. `src` is the rs2 value,
 * unused by LR. Returns RV_EXC_NONE, or the cause to report with the
 * address as mtval.
 *
 * Shared by the interpreter and the JIT deliberately: two copies of the
 * LR/SC reservation rules would be a place for them to drift apart, and a
 * divergence there is exactly the kind of bug that only shows up under a
 * specific interleaving. `funct5` must already have passed rv_amo_valid.
 */
rv_exc_t rv_hart_amo(rv_hart_t *h, uint32_t funct5, uint32_t rd, uint32_t addr,
                     uint32_t src);

#if RV_EXT_ZACAS
/*
 * amocas.d on RV32: a 64-bit compare-and-swap whose operands are even-odd
 * register pairs, (rd, rd+1) and (rs2, rs2+1), low half first. This needs
 * its own entry point because rv_hart_amo's single-register interface
 * cannot express a pair. rd and rs2 must be even; the caller checks that.
 * x0 names a pair that reads as zero and discards the result.
 */
rv_exc_t rv_hart_amocas_d(rv_hart_t *h, uint32_t rd, uint32_t rs2,
                          uint32_t addr);
#endif
#endif

#if RV_EXT_ZICBOM || RV_EXT_ZICBOZ
/* The 12-bit immediate of a CBO encoding selects the operation. */
#define RV_CBO_OP_INVAL 0u
#define RV_CBO_OP_CLEAN 1u
#define RV_CBO_OP_FLUSH 2u
#define RV_CBO_OP_ZERO 4u

bool rv_cbo_valid(uint32_t op);

/*
 * Execute one cache-block operation on the block containing `addr`.
 * Returns RV_EXC_NONE, or the cause to report; on failure *fault_addr
 * receives the address to place in mtval, which for cbo.zero is the
 * specific word that faulted rather than the block base.
 *
 * Shared by the interpreter and the JIT.
 */
rv_exc_t rv_hart_cbo(rv_hart_t *h, uint32_t op, uint32_t addr,
                     uint32_t *fault_addr);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RV32_RV_HART_H */
