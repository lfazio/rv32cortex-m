/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_cpu.h - Architectural state of one RH850 G4MH core.
 *
 * Laid out on the same principle as rv_hart_t: the fields the interpreter
 * touches every instruction (r[], pc) sit at offset 0, so that on Thumb-2
 * they stay inside the 5-bit immediate range of LDR/STR and a guest
 * register access is a single instruction off the core pointer. That
 * matters here for the same reason it matters there, and it is why
 * emu_cpu_t is an opaque pointer rather than a struct with a common
 * header: a shared prefix would push these out of range.
 *
 * Scope
 * -----
 *
 * This frontend implements the G4MH integer core: the 16-bit, 32-bit,
 * 48-bit and 64-bit base formats, the exception model at both EI and FE
 * level, the system register file, the interrupt controller, the
 * inter-CPU peripherals and the memory protection unit. Floating point
 * is behind G4MH_EXT_FPU, single and double; the MPU is behind
 * G4MH_EXT_MPU and on by default, because unlike the FPU it is not an
 * option a real part omits.
 *
 * It does *not* implement the bit-string instruction group; those
 * encodings raise a reserved-instruction exception, which is the correct
 * report for something not implemented, and it is a self-contained
 * addition to g4mh_interp.c rather than a change to anything around it.
 */
#ifndef G4MH_G4MH_CPU_H
#define G4MH_G4MH_CPU_H

#include "emu/emu_backend.h"
#include "emu/emu_bus.h"
#include "emu/emu_cache.h"
#include "emu/emu_cpu.h"
/* For EMU_HOST_JIT_X86_64, which decides whether there is a JIT to declare.
 * Included here rather than left to the includer: a translation unit that
 * got this header first would silently see EMU_HAVE_JIT as 0 and declare
 * no backend, which is a link error at best and a wrong default at worst. */
#include "emu/emu_jit.h"
#include "emu/emu_lock.h"

#include "g4mh_mpu.h"
#include "g4mh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct g4mh_intc;

typedef struct g4mh_cpu {
    /* --- hot state: keep first --- */
    uint32_t r[32]; /* r0 is hardwired zero, written then ignored */
    uint32_t pc;

    struct emu_bus *bus;

    /* --- program status --- */
    uint32_t psw;

    /*
     * Z, S, OV and CY while translated code runs, in the APSR's places
     * (S 31, Z 30, CY 29, OV 28) and nothing else, so a Thumb-2 SETF is
     * SUBS, MRS, an EOR for the borrow, an AND and one store
     * (emu_ir_target_t::flags_alone) where it was a read-modify-write of
     * PSW, which holds the mode and the interrupt state the flags must
     * not touch. `jit_split` says which copy is current: set, this is and
     * PSW's four bits are stale; clear, PSW is. Every path from
     * translated code into C that reads or writes the flags packs first
     * and unpacks after -- g4mh_flags_pack -- and the interpreter never
     * sees the split form. ARMv7-M's jit_nzcv is the same design. Bits
     * outside the four are undefined (flags_alone): translated code
     * stores the host's APSR, Q and GE with it, and the pack reads the
     * four one at a time.
     *
     * Right after psw: emu_ir_frontend_t::diff_state_bytes covers both.
     */
    uint32_t jit_flags;
    bool jit_split;

    /*
     * The system register file, as banks of 32 indexed by selID. Held as a
     * plain array rather than as named fields because LDSR and STSR name
     * registers by number, so every access would otherwise be a switch;
     * the named ones (PSW especially) are shadowed into their own fields
     * where the hot path needs them.
     */
    uint32_t sr[G4MH_SR_BANKS][G4MH_SR_PER_BANK];

    /*
     * --- counters ---
     *
     * Instructions only. There was a `cycles` beside it, incremented on
     * every instruction and every exception entry and read by nothing:
     * the PMU's cycle event counts in PMCOUNTn, from `retired`.
     * fuzz-g4mh-jit found it because the two backends counted it
     * differently and no guest could tell.
     */
    uint64_t retired;

    /*
     * Exceptions entered from inside a translated block, by its helpers
     * (g4mh_ir.c): the dispatcher charges each as the interpreter does,
     * one unit of the budget (emu_jit_hot_t::charged). Past psw, so the
     * differential checker, which compares up to psw, does not see a
     * count only one backend keeps.
     */
    uint32_t ir_traps;

    /*
     * The LL/SC reservation, per core.
     *
     * LDL.W sets it, STC.W consumes it, CLL and any exception drop it, and
     * a store from *any* core to the reserved word clears it -- which is
     * the whole point of the primitive and the one piece of cross-core
     * state in the model. Word granularity, which the architecture leaves
     * to the implementation ("for the link operation, see the hardware
     * manual of the product used").
     */
    uint32_t ll_addr;
    /* The word LDL read, so an SMP host's STC can be a compare-and-swap
     * against it: see g4mh_interp.c. Unused otherwise. */
    uint32_t ll_word;
    bool ll_valid;

    /* --- interrupts --- */
    struct g4mh_intc *intc;

    /*
     * Set whenever something may have made an interrupt deliverable: a
     * channel being raised, a write to PSW.ID, or a RETI restoring it. The
     * run loop evaluates only when this is set and clears it when the
     * check comes back empty.
     *
     * volatile because a platform may raise a channel from an ARM
     * interrupt handler while the run loop is executing. The loop must
     * clear this *before* evaluating, not after, or a set performed during
     * the evaluation is lost.
     */
    volatile bool irq_dirty;

    uint32_t coreid;
    uint8_t state; /* emu_state_t */

    /*
     * Whose execution it is: G4MH_VM_OFF, _HOST or _GUEST, from HVCFG.HVE
     * and PSWH.GM. Written by g4mh_hv_enter alone, which exchanges the
     * registers there are two of (g4mh_hv.c): the ones in use are always
     * the ordinary ones, `psw` and `sr`, and the other mode's wait in
     * sr[9] -- where the host reads and writes a guest's by their numbers.
     */
    uint8_t vm;

    /*
     * True while any performance channel is enabled.
     *
     * Kept so the interpreter pays one flag test per instruction rather
     * than a loop over eight channels -- the same shape as the RISC-V
     * frontend's fetch_guard, and for the same reason: this is on the
     * retire path, which every guest pays whether it uses the feature or
     * not. Maintained by g4mh_sr_write, the only thing that can enable a
     * channel.
     */
    bool pm_active;

#if G4MH_EXT_MPU
    /*
     * True while MPM.MPE is set.
     *
     * This is the *only* thing the fetch and access paths test, and it
     * must stay that way: the RISC-V side measured 9.3% of CoreMark on
     * an unguarded second condition in the fetch sequence, and folded
     * two flags into one `fetch_guard` to get it back. If the MPU ever
     * grows a second gate, fold it in here rather than testing it
     * beside this. Maintained by g4mh_sr_write, the only writer of MPM.
     */
    bool mpu_active;

    /*
     * The SPID this core presents to the MPU's SPID group.
     *
     * A real part takes it from the bus master ID, which for a PE is its
     * own; a single-PE model would be entitled to hardwire 0, but the
     * multicore build gives each PE a distinct one so that MPIDn
     * actually discriminates. Set at init from the core id.
     */
    uint32_t spid;

    struct g4mh_mpu *mpu;
#endif

#if EMU_ENABLE_STATS
    uint32_t exc_count;
#endif

#if EMU_ENABLE_TRACE
    emu_trace_fn trace;
    void *trace_user;
#endif

    /*
     * Optional interception of TRAP and SYSCALL before they take the
     * architectural exception, so the host test harness can offer the same
     * write/exit services it offers a RISC-V guest. Return true to consume
     * the call. When NULL, TRAP always takes its exception.
     */
    emu_syscall_fn syscall;
    void *syscall_user;

    const emu_cache_ops_t *cache;

    void *user; /* opaque platform pointer */

    /*
     * The JIT's keys, which this frontend did not have: a translated
     * block bakes in the MPU's answer to "may this be fetched", and that
     * answer depends on the mode and on the MPU's configuration.
     *
     * `jit_ctx` is the mode, PSW.UM: part of what a block *is for*, so
     * user and supervisor blocks coexist rather than flushing at every
     * exception and return. Kept by g4mh_jit_ctx_refresh at the only
     * places PSW.UM moves while blocks can run -- exception entry, which
     * a block can reach through a helper, and the interpreter fallback,
     * where LDSR, EIRET and FERET run.
     *
     * **While the MPU is on, all that its answer depends on but its
     * entries**: MPM, SPID and whether it is a guest that asks. A
     * hypervisor changes the three at every trap and at every guest it
     * goes to, and a guest's OS changes SPID at a task switch; in the
     * generation each of those would discard every block there is.
     *
     * **And, with more than one PE, the PE.** A block inlines accesses to
     * the region the stack was in when it was built, by host address
     * (g4mh_fast_mem), and the stack of a U2B program is in local RAM
     * through the SELF window: one guest address, a different memory on
     * each PE. Where the PEs share a table of blocks -- one thread taking
     * turns, `--serial` or a board -- PE1 found the block PE0 built and
     * read PE0's stack (test_mc_self_window_blocks). So each PE runs its
     * own blocks; with a thread each, they never shared.
     *
     * What makes every block wrong -- a write to one of the MPU's
     * entries, a reset -- is g4mh_jit_gen, one for all the PEs; see there.
     */
    uint64_t jit_ctx;

    /*
     * Never zero. What a translated block's inlined store tests when it
     * must never be taken -- see g4mh_fast_mem -- because the IR's store
     * guard is "a byte in the cpu that must be zero", and with more than
     * one PE no byte here can say that no core holds a reservation.
     */
    uint8_t fast_store_never;

    /*
     * MEI's REG for a block transfer: which register of PREPARE's,
     * DISPOSE's, PUSHSP's or POPSP's list the refused word belonged to,
     * which the instruction's encoding cannot say. Written only where one
     * of those raises an exception, read only when MEI is built for one.
     */
    uint8_t mei_reg;

    /* Set while an MDP from saving onto a register bank is entered:
     * MEI's type for it differs from the table read's, with one code. */
    uint8_t mei_bank;

    /*
     * What asked for a system reset, which stops every core, or NULL.
     * The run reports it (emu_cpu_status_t::reset_by).
     */
    const char *reset_by;

    /*
     * The address the last refused access was of, for MEA: written there
     * by the exception's entry and not by the access, because the entry is
     * what decides whose MEA it is, the guest's or the host's.
     */
    uint32_t fault_addr;

    /*
     * Data accesses that the bus answered with an error, and the address of
     * the last: no exception of the core's (g4mh_access_error). Counted here
     * for the state dump, since a guest that has not asked the ECM for them
     * is told nothing.
     */
    struct g4mh_ecm *ecm;
    uint32_t access_errors;
    uint32_t access_error_at;

    /*
     * The performance counters are brought up to `retired` when something
     * reads them or changes what they count (g4mh_pm_settle): the count
     * they were last brought up to; and, where a block's helper changed
     * the mode before the block's instructions were counted, the PMCTRL
     * bit of the mode those are to be billed to, or 0.
     */
    uint64_t pm_from;
    uint32_t pm_late;

    /*
     * Whether blocks inline the peripheral window: set by the JIT's bind
     * once this core's bus has counted EMU_JIT_PT_ARM_AT accesses the
     * blocks left to the helper, as RV32 and ARMv7-M do. Cleared at
     * reset: a new guest earns it afresh.
     */
    bool pt_armed;

#if G4MH_EXT_FXU
    /*
     * The FXU's vector registers, wr0-wr31, 128 bits each as four ways:
     * wr[n][0] is w0, bits 31:0 (table 3.56). Last, because it is cold
     * and large and nothing hot may sit behind it. Every PE has the
     * array and only PE0 can reach it: CU1 is fixed to 0 elsewhere.
     */
    uint32_t wr[32][4];
#endif
} g4mh_cpu_t;

/*
 * The JIT's generation: writes to the MPU's entries, and resets, on any
 * PE, so every block is discarded when the configuration it was
 * checked against changes. **One for all of them**, as PowerPC's is:
 * where the PEs take turns they share a table of blocks, and the
 * framework compares the generation each binds with the last it saw --
 * each PE handing its own, once PE0 wrote an MPU register every switch
 * between it and another PE flushed every block (19 in
 * test_mc_one_generation's 2,416 instructions). A write on one PE
 * discards the others' blocks too: rare, and correct. Atomic, because
 * under EMU_SMP the PEs are threads.
 */
extern uint32_t g4mh_jit_gen;

static inline void g4mh_jit_gen_bump(void)
{
    __atomic_fetch_add(&g4mh_jit_gen, 1u, __ATOMIC_RELAXED);
}

/* Recompute the JIT's context from PSW and the PE; see jit_ctx. */
/*
 * The flags, from the split form translated code keeps into PSW, and
 * back (see jit_flags). Both are no-ops when the form they would produce
 * is already the current one, so a caller need not know which it is.
 */
static inline uint32_t g4mh_flags_packed(const g4mh_cpu_t *c)
{
    const uint32_t f = c->jit_flags;

    if (!c->jit_split) {
        return c->psw;
    }
    return (c->psw & ~G4MH_PSW_FLAGS) | (((f >> 30) & 1u) ? G4MH_PSW_Z : 0u) |
           (((f >> 31) & 1u) ? G4MH_PSW_S : 0u) |
           (((f >> 28) & 1u) ? G4MH_PSW_OV : 0u) |
           (((f >> 29) & 1u) ? G4MH_PSW_CY : 0u);
}

static inline void g4mh_flags_pack(g4mh_cpu_t *c)
{
    if (c->jit_split) {
        c->psw = g4mh_flags_packed(c);
        c->jit_split = false;
    }
}

static inline void g4mh_flags_unpack(g4mh_cpu_t *c)
{
    if (!c->jit_split) {
        const uint32_t p = c->psw;

        c->jit_flags = ((p & G4MH_PSW_Z) ? (1u << 30) : 0u) |
                       ((p & G4MH_PSW_S) ? (1u << 31) : 0u) |
                       ((p & G4MH_PSW_OV) ? (1u << 28) : 0u) |
                       ((p & G4MH_PSW_CY) ? (1u << 29) : 0u);
        c->jit_split = true;
    }
}

#define G4MH_CTX_UM 1u /* user mode                          */
#define G4MH_CTX_GM 2u /* a guest's; matters with the MPU on */
#define G4MH_CTX_PE_SH 2u /* six bits                           */
#define G4MH_CTX_MPM_SH 8u /* MPE, SVP and GMPE, with the MPU on */
#define G4MH_CTX_SPID_SH 16u /* five bits, likewise                */

static inline void g4mh_jit_ctx_refresh(g4mh_cpu_t *c)
{
    uint64_t x = ((c->psw & G4MH_PSW_UM) != 0u) ? G4MH_CTX_UM : 0u;

#if G4MH_EXT_MPU
    if (EMU_UNLIKELY(c->mpu_active)) {
        x |= (c->vm == G4MH_VM_GUEST ? G4MH_CTX_GM : 0u) |
             (uint64_t)c->mpu->mpm << G4MH_CTX_MPM_SH |
             (uint64_t)c->spid << G4MH_CTX_SPID_SH;
    }
#endif
#if G4MH_PE_COUNT > 1
    x |= (uint64_t)c->coreid << G4MH_CTX_PE_SH;
#endif
    c->jit_ctx = x;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

void g4mh_cpu_init(g4mh_cpu_t *c, emu_bus_t *bus, uint32_t coreid);
void g4mh_cpu_reset(g4mh_cpu_t *c, uint32_t reset_pc);

/*
 * Boot protocol, the G4MH counterpart of rv_hart_boot: a stack pointer at
 * the top of guest RAM in r3 (sp), the core id in r6 and the RAM size in
 * r7 -- the first two argument registers of the RH850 calling convention.
 */
void g4mh_cpu_boot(g4mh_cpu_t *c, uint32_t ram_base, uint32_t ram_size);

/* ------------------------------------------------------------------ */
/* Exceptions and interrupts                                           */
/* ------------------------------------------------------------------ */

/*
 * Take an exception.
 *
 * `cause` goes to EIIC or FEIC and `ret_pc` to EIPC or FEPC, chosen by
 * whether the cause is an FE-level one -- which is the whole of what
 * separates the two levels: FE has its own save registers so that an
 * exception occurring inside an EI handler does not destroy the EI return
 * state, and it ignores PSW.ID.
 */
void g4mh_cpu_exception(g4mh_cpu_t *c, g4mh_exc_t cause, uint32_t ret_pc);

/*
 * Enter `cause` at an address the caller has already resolved. Only the
 * interrupt delivery path needs this, and only because the table
 * reference method reads the vector out of memory -- see
 * g4mh_cpu_irq_vector.
 */
void g4mh_cpu_exception_at(g4mh_cpu_t *c, g4mh_exc_t cause, uint32_t ret_pc,
                           uint32_t handler);

/*
 * The handler address for user interrupt `channel`, by whichever of the
 * two methods applies: direct vector (base + an offset chosen by
 * *priority*), or table reference (the word at INTBP + channel * 4).
 *
 * Returns the exception if the table read faulted -- MDP 95H, to be
 * raised at the interrupted pc -- in which case nothing has been modified
 * and the caller must **not** acknowledge the channel: the architecture
 * cancels acceptance and leaves the request pending so it is taken again
 * once the protection exception has been handled. G4MH_EXC_NONE
 * otherwise.
 */
g4mh_exc_t g4mh_cpu_irq_vector(g4mh_cpu_t *c, uint32_t channel,
                               uint32_t *out);

/*
 * Accept EI interrupt `ch` of priority `pri` at `pc`: its vector, the
 * register bank if it uses one, the controller's acknowledgement and the
 * priority ceiling -- or the exception one of those raised, with the
 * interrupt left pending. Both backends call this; it was two copies.
 */
void g4mh_cpu_take_eiint(g4mh_cpu_t *c, uint32_t ch, unsigned pri, uint32_t pc);

/*
 * EIRET and FERET (`fe`), after their privilege check: the pc to go on at.
 * PSW comes back, and in the host's mode PSWH with it, which is the one
 * way into a guest; EIRET drops the priority ceiling besides.
 */
uint32_t g4mh_cpu_eret(g4mh_cpu_t *c, bool fe);

/* RESBANK, after its privilege check: G4MH_EXC_NONE, or SYSERR 1DH with
 * no bank in use, or the MDP a read took. */
g4mh_exc_t g4mh_resbank(g4mh_cpu_t *c);

/* True if `cause` is taken at FE level rather than EI. */
bool g4mh_exc_is_fe(g4mh_exc_t cause);

/*
 * The channel of a pending, enabled EI interrupt, or -1. Honours PSW.ID
 * and PSW.NP, so it reports nothing while interrupts are masked.
 */
int g4mh_cpu_pending_irq(const g4mh_cpu_t *c);

/*
 * Raise and lower the EI priority ceiling, which is what makes nested
 * interrupts work: ISPR in 16-priority mode, PSW.EIMASK in 64-priority
 * mode, both gated by INTCFG.
 *
 * `ack` is called when an interrupt is *acknowledged* and not when an
 * exception vectors -- an exception is not an interrupt and must leave
 * the ceiling alone -- and `eiret` when EIRET returns from one.
 */
int g4mh_cpu_pending_irq_pri(const g4mh_cpu_t *c, unsigned *priority);
void g4mh_cpu_ack_priority(g4mh_cpu_t *c, unsigned pri);
void g4mh_cpu_eiret_priority(g4mh_cpu_t *c);

/*
 * True if an FE-level interrupt is pending and deliverable. Honours
 * PSW.NP and *not* PSW.ID, which is the point of the level: a guest that
 * has masked EI interrupts still takes this one.
 *
 * And, in a guest, a BGEIINT: of the two that take a guest's place for
 * another's interrupt it is the one of EI level, but like the other it is
 * an exception with a fixed vector and no acknowledgement, and it comes
 * before a guest's own FEINT. So what g4mh_cpu_pending_irq_pri answers is
 * a channel, and all the rest is here.
 */
bool g4mh_cpu_pending_fe(const g4mh_cpu_t *c);

/*
 * Whether a core parked in HALT goes on: once an interrupt is asked of it,
 * "even if the conditions (values of PSW.ID and PSW.NP) for acknowledging it
 * are not satisfied" (R01US0209EJ0220, HALT), and whatever ISPR, PLMR and
 * PSW.EIMASK say of it, a G4MH2 being one that those do not hold there (its
 * note 1). A mask of the controller's does: EICn's, FEINTMSK, and a guest's
 * interrupt that another partition is bound to. If it cannot be taken the
 * core goes on behind the HALT.
 */
bool g4mh_cpu_halt_ends(const g4mh_cpu_t *c);

/* Take one of those at `pc`, both backends; false if none. */
bool g4mh_cpu_take_fe(g4mh_cpu_t *c, uint32_t pc);

/* ------------------------------------------------------------------ */
/* Memory (permission-checked, used by the interpreter)                */
/* ------------------------------------------------------------------ */

/*
 * Alignment is checked here rather than in the bus so a misaligned access
 * can be reported as MAE, and so the bus can assume aligned accesses on
 * its fast paths. G4MH allows misaligned data accesses on most parts, but
 * reporting them is the conservative choice: a guest that relies on them
 * gets a clear exception rather than a silently split access.
 */
g4mh_exc_t g4mh_load(g4mh_cpu_t *c, uint32_t addr, uint32_t size,
                     bool sign_extend, uint32_t *out);
g4mh_exc_t g4mh_store(g4mh_cpu_t *c, uint32_t addr, uint32_t size,
                      uint32_t val);

/*
 * LD.DW and ST.DW: word-aligned, and one eight-byte span to the MPU,
 * which must lie in a single area and not wrap past 0xFFFFFFFF. Nothing
 * is written or loaded when the MPU refuses. Shared with the JIT's
 * helper, which takes these while the MPU is on.
 */
g4mh_exc_t g4mh_load_dw(g4mh_cpu_t *c, uint32_t addr, uint32_t *lo,
                        uint32_t *hi);
g4mh_exc_t g4mh_store_dw(g4mh_cpu_t *c, uint32_t addr, uint32_t lo,
                         uint32_t hi);

/*
 * The FXU's quad-word: 16-byte aligned (MAE otherwise, unlike a
 * double-word's word alignment) and one 16-byte span to the MPU, w[0] at
 * the lowest address. Nothing loaded or written when refused.
 */
g4mh_exc_t g4mh_load_qw(g4mh_cpu_t *c, uint32_t addr, uint32_t w[4]);
g4mh_exc_t g4mh_store_qw(g4mh_cpu_t *c, uint32_t addr, const uint32_t w[4]);

/*
 * The MDP cause for an access of `size` bytes at `addr` that the MPU
 * refuses, with table 3.115's detail: the read and write bits of the
 * current mode for what was refused of what was wanted, `rd` and `wr`, and
 * `kind` (G4MH_EXC_D_RMW, G4MH_EXC_D_BL or 0) for the instruction. It asks
 * the MPU again, whose entries refused being part of the cause; and leaves
 * the address for MEA.
 */
g4mh_exc_t g4mh_mdp(g4mh_cpu_t *c, uint32_t addr, uint32_t size, bool rd,
                    bool wr, uint32_t kind);

/* MIP, for an instruction at `pc` that g4mh_fetch_permitted refused. */
g4mh_exc_t g4mh_mip(g4mh_cpu_t *c, uint32_t pc);

/* A data access that the bus answered with an error: the ECM's to report,
 * and no exception. */
void g4mh_access_error(g4mh_cpu_t *c, uint32_t addr);

/*
 * An exception from one word of PREPARE, DISPOSE, PUSHSP or POPSP, while
 * moving register `reg` (0 for POPSP's r3, table 3.38 note 3).
 */
static inline g4mh_exc_t g4mh_exc_block(g4mh_cpu_t *c, g4mh_exc_t e,
                                        uint32_t reg)
{
    c->mei_reg = (uint8_t)reg;
    return G4MH_EXC_IS_MDP(G4MH_EXC_CODE(e)) ? (e | G4MH_EXC_D_BL) : e;
}

/*
 * A word read "subject to memory protection with the supervisor
 * privilege" whatever PSW.UM is: SYSCALL's table and an interrupt's
 * (R01US0209EJ0220 SYSCALL caution 2; R01UH0923EJ0130 table 3.76 note 2).
 */
g4mh_exc_t g4mh_load_sv(g4mh_cpu_t *c, uint32_t addr, uint32_t *out);

#if G4MH_EXT_MPU
/*
 * Whether the MPU lets the instruction at `pc` execute in the mode
 * given: every halfword of it, which may lie in two areas. Call only with
 * the MPU on; the caller raises MIP with MEA = pc.
 */
bool g4mh_fetch_permitted(const g4mh_cpu_t *c, uint32_t pc, bool user);
#endif

/* ------------------------------------------------------------------ */
/* Reservations                                                        */
/* ------------------------------------------------------------------ */

/*
 * Everything one core can do to another core's state -- the interrupt
 * controllers, the inter-CPU devices, BOOTCTRL, this reservation table --
 * is done holding this. Empty unless the host runs cores in parallel
 * (EMU_SMP, emu/emu_lock.h), and recursive, so it is taken at every
 * public way in and nested calls cost a compare.
 */
extern emu_lock_t g4mh_sys_lock;

/*
 * The host bytes behind a read-modify-write of `size` bytes at `addr`,
 * after the checks g4mh_load and g4mh_store would make -- alignment and
 * the MPU for reading, and for writing too if `write`. NULL with *exc
 * set if one of those
 * refuses; NULL with *exc clear if the target is not plain RAM, and the
 * instruction must take the ordinary path. An SMP host uses it to make
 * CAXI, the bit operations and STC atomic against other cores' plain
 * stores, which no lock can do since a plain store takes none.
 */
uint8_t *g4mh_rmw_ptr(g4mh_cpu_t *c, uint32_t addr, uint32_t size, bool write,
                      g4mh_exc_t *exc);

/*
 * Break any core's reservation covering `addr`.
 *
 * Called by every store that could be observed by another core. The
 * check is gated on g4mh_any_reservation() so a guest that never takes
 * one pays a single predictable branch -- the same shape as the RISC-V
 * frontend's fetch_guard, and for the same reason: this is on the store
 * path, which every guest pays whether it uses the feature or not.
 */
void g4mh_ll_break(uint32_t addr);

/* True while any core holds a reservation. */
bool g4mh_any_reservation(void);

/* Register a core with the reservation tracker at init. */
void g4mh_ll_register(g4mh_cpu_t *c);

/*
 * Whether the part's devices are brought to the time each time it is told:
 * a timer runs that would say something by itself (g4mh_frontend.c). For the
 * tests, as nothing that a guest reads depends on it.
 */
bool g4mh_counting(void);

/* LDL.W takes a reservation; STC.W, CLL and every exception drop one. */
void g4mh_ll_take(g4mh_cpu_t *c, uint32_t addr);
void g4mh_ll_drop(g4mh_cpu_t *c);

/* ------------------------------------------------------------------ */
/* System registers                                                    */
/* ------------------------------------------------------------------ */

/*
 * LDSR/STSR. `bank` is the selID. Reads of an unimplemented register give
 * zero and writes are dropped, which is what the architecture specifies
 * for a reserved system register rather than an exception.
 */
uint32_t g4mh_sr_read(const g4mh_cpu_t *c, unsigned bank, unsigned reg);
void g4mh_sr_write(g4mh_cpu_t *c, unsigned bank, unsigned reg, uint32_t val);

/*
 * May LDSR (`write`) or STSR reach (bank, reg) in the current mode:
 * G4MH_EXC_NONE, UCPOP for a coprocessor register whose PSW.CUn is clear,
 * or PIE for an SV register in user mode -- in that order, figure 3.3.
 * A register the manual does not list counts as SV. What an allowed
 * write then does is g4mh_sr_write's (SVLOCK, PSW in user mode is the
 * caller's: only LDSR has a mode).
 */
g4mh_exc_t g4mh_sr_access(const g4mh_cpu_t *c, unsigned bank, unsigned reg,
                          bool write);

/*
 * LDSR and STSR as an instruction makes them: g4mh_sr_access, then the
 * write -- PSW's five flags only, from user mode -- or the read. Out of
 * line, so the interpreter's loop carries a call for each and not their
 * bodies.
 */
g4mh_exc_t g4mh_ldsr(g4mh_cpu_t *c, unsigned bank, unsigned reg, uint32_t val);
g4mh_exc_t g4mh_stsr(g4mh_cpu_t *c, unsigned bank, unsigned reg,
                     uint32_t *out);

/* ------------------------------------------------------------------ */
/* Virtualization (g4mh_hv.c)                                          */
/* ------------------------------------------------------------------ */

/* HVCFG.HVE as a guest leaves it, or as the part's option bytes do: a
 * reset has it 0 until this is called (g4mh_frontend.c). */
void g4mh_hv_enable(g4mh_cpu_t *c, bool on);

/* The function's registers as a reset leaves them. */
void g4mh_hv_reset(g4mh_cpu_t *c);

/* Go to the host's mode or a guest's: the registers there are two of
 * exchanged, and what the MPU and the blocks are asked by with them. */
void g4mh_hv_enter(g4mh_cpu_t *c, unsigned vm);

/* Is `cause`, raised in a guest, the host's to handle (GMCFG)? */
bool g4mh_hv_takes(const g4mh_cpu_t *c, g4mh_exc_t cause);

/* An interrupt a guest's execution can end at, in the order they are
 * accepted in (R01UH0865EJ0140 table 4.1). */
typedef enum g4mh_hv_irq {
    G4MH_HV_NONE = 0,
    G4MH_HV_FENMI,
    G4MH_HV_FEINT, /* the host's                            */
    G4MH_HV_EIINT,
    G4MH_HV_BGFEINT, /* another guest's: the host is told     */
    G4MH_HV_BGEIINT,
    G4MH_HV_GMFEINT, /* this guest's own                      */
    G4MH_HV_GMEIINT
} g4mh_hv_irq_t;

/* The one to be accepted now, in a guest, and an EI one's channel and
 * priority. */
g4mh_hv_irq_t g4mh_hv_pending(const g4mh_cpu_t *c, int *ch, unsigned *pri);

/* The cause a BGFEINT or a BGEIINT gives the host. */
uint32_t g4mh_hv_bg_cause(const g4mh_cpu_t *c, g4mh_hv_irq_t what, int ch);

/* Would an EI interrupt of priority `pri` pass this ceiling: ISPR or a
 * PSW's EIMASK as an INTCFG says, and a PLMR. */
bool g4mh_ceiling_admits(uint32_t intcfg, uint32_t plmr, uint32_t psw,
                         uint32_t ispr, unsigned pri);

/* IMSR: what keeps the interrupts that are waiting from being taken. */
uint32_t g4mh_imsr(const g4mh_cpu_t *c);

/* LDM.GSR and STM.GSR (`store`): a guest's registers and memory. */
g4mh_exc_t g4mh_gsr(g4mh_cpu_t *c, uint32_t adr, bool store);

/*
 * The system registers, where the virtualization function is on: what an
 * LDSR or STSR may reach (PIE, or G4MH_EXC_NONE), after the coprocessors'
 * question; `user_ok` is whether user mode may, by the U2B's tables.
 */
g4mh_exc_t g4mh_hv_access(const g4mh_cpu_t *c, unsigned bank, unsigned reg,
                          bool write, bool user_ok);

/* The CU bits a guest's PSW may have (GMCFG.GCUn). */
uint32_t g4mh_hv_guest_cu(const g4mh_cpu_t *c);

/* A write to a register of the function's own or to one of sr[9]'s; false
 * for any other. */
bool g4mh_hv_write(g4mh_cpu_t *c, unsigned bank, unsigned reg, uint32_t val);

/* What a register that the function changes the meaning of reads as; false
 * for one it does not. */
bool g4mh_hv_read(const g4mh_cpu_t *c, unsigned bank, unsigned reg,
                  uint32_t *out);

/* ------------------------------------------------------------------ */
/* Floating point                                                      */
/* ------------------------------------------------------------------ */

#if G4MH_EXT_FPU
/*
 * Execute one floating-point instruction. `sub` is instruction bits
 * 26..16, which is what the interpreter's Format X switch already keys
 * on, and reg3 is the field the manual calls reg3 (instruction bits
 * 31..27).
 *
 * Single and double precision, the latter in general-register pairs --
 * see the note at the top of g4mh_fpu.c for exactly what is and is not
 * implemented, and for why the `.D` sub-opcodes being the `.S` ones
 * with bit 4 set is not a rule to extrapolate from.
 */
g4mh_exc_t g4mh_fpu_exec(g4mh_cpu_t *c, uint32_t sub, uint32_t reg1,
                         uint32_t reg2, uint32_t reg3);
#endif

#if G4MH_EXT_FXU
/*
 * The FXU's 32-bit instructions sit in the FPU's sub-opcode range --
 * FMAF.S4 and its family at 0x4C0-0x4C6, CMPF.S4 at 0x580-0x59E, the
 * rest at 0x5A0-0x5DE -- and g4mh_fpu_exec hands them on; its 48-bit
 * ones (LDV, STV, CMOVF.W4, SHFLV.W4) share ST.H disp23's slot, at
 * w1[4:0] = 11101B, where ST.H's displacement bit 0 cannot be 1. Both
 * check CU1 first: UCPOP 81H on a PE without the FXU.
 */
static inline bool g4mh_fxu_owns(uint32_t sub)
{
    return (sub & 0x7F8u) == 0x4C0u || (sub >= 0x580u && sub < 0x5E0u);
}
g4mh_exc_t g4mh_fxu_exec(g4mh_cpu_t *c, uint32_t sub, uint32_t reg1,
                         uint32_t reg2, uint32_t reg3);
g4mh_exc_t g4mh_fxu_exec48(g4mh_cpu_t *c, uint32_t w0, uint32_t w1,
                           uint32_t w2);
#endif

/* ------------------------------------------------------------------ */
/* Backends                                                            */
/* ------------------------------------------------------------------ */

/*
 * The backends, g4mh_run, g4mh_invalidate and g4mh_step live in
 * g4mh_backend.h -- the counterpart of rv32/rv_backend.h. They were here,
 * which made this file about architectural state *and* about execution
 * engines, and left the two frontends asymmetric in a way that is exactly
 * where they drift apart.
 */

/* ------------------------------------------------------------------ */
/* Performance counters (g4mh_pm.c)                                    */
/* ------------------------------------------------------------------ */

/*
 * Bring the counters up to `retired`, in the mode the core is in, or up to
 * the count given: an instruction that changes what they count, or whose
 * time it is, has itself been counted by the old rule, and is not in
 * `retired` yet. Called at a slice's end, before one of their registers is
 * read or written, and before the mode changes; nothing is paid by any
 * other instruction.
 */
void g4mh_pm_settle(g4mh_cpu_t *c);
void g4mh_pm_settle_at(g4mh_cpu_t *c, uint64_t upto);

/* An exception has been entered: the events that are counted by them. */
void g4mh_pm_exception(g4mh_cpu_t *c, uint32_t cause);

/* `pm_active`, after a PMCTRLn has been written. */
void g4mh_pm_refresh(g4mh_cpu_t *c);

/* PMCTRLn's enable bit for the mode the core is in; 0 in the conventional
 * mode, which has none and counts always. */
uint32_t g4mh_pm_who(const g4mh_cpu_t *c);

/* ------------------------------------------------------------------ */
/* Code flash                                                          */
/* ------------------------------------------------------------------ */

/*
 * Say where code flash is backed, before bringing a core up.
 *
 * Flash is where code is *executed from*, so on a target it is the host
 * part's own flash holding the guest image: pass that pointer with
 * `writable` false and the region costs no RAM at all, which is the
 * arrangement the RV32 side already uses for its ROM region. A guest
 * write then faults, which is what a real part does and what this
 * frontend cannot otherwise model without a flash sequencer.
 *
 * A platform that does not call this gets a writable arena of
 * G4MH_FLASH_KIB instead -- the host runner needs one, because its ELF
 * loader writes the image straight into guest memory. Firmware builds set
 * G4MH_FLASH_KIB=0 so that arena does not exist.
 */
void g4mh_set_flash(const void *base, uint32_t size, bool writable);

#ifdef __cplusplus
}
#endif

/*
 * ADF's semantics, shared by the interpreter and the JIT's helper so the
 * two cannot drift. See the note beside the definition for why the IR
 * cannot express a three-input add's flags.
 */
void g4mh_adf(g4mh_cpu_t *c, uint32_t r1, uint32_t r2, uint32_t rd,
              uint32_t cond);

/* list12's register bits, and PREPARE's save-and-drop-sp half. Shared so
 * the interpreter and the JIT's helper cannot drift; see g4mh_cpu.c. */
bool g4mh_list12_has(uint32_t list, unsigned reg);
g4mh_exc_t g4mh_prepare(g4mh_cpu_t *c, uint32_t list, uint32_t imm5,
                        uint32_t *sp_out);

g4mh_exc_t g4mh_dispose(g4mh_cpu_t *c, uint32_t list, uint32_t imm5,
                        uint32_t rt, uint32_t *target_out);

/*
 * SET1 / NOT1 / CLR1 / TST1 on the byte at `adr`, shared by the
 * interpreter's two encodings and the JIT's helper. `op` is numbered as
 * both encodings number it -- Format VIII's bits[15:14], Format IX's
 * (sub - 0x0E0) >> 1 -- so a caller passes the field straight through.
 * On an SMP host the three that write are one host atomic.
 */
enum {
    G4MH_BITOP_SET = 0,
    G4MH_BITOP_NOT = 1,
    G4MH_BITOP_CLR = 2,
    G4MH_BITOP_TST = 3,
};
g4mh_exc_t g4mh_bitop(g4mh_cpu_t *c, uint32_t op, uint32_t adr, uint32_t bit);

#endif /* G4MH_G4MH_CPU_H */
