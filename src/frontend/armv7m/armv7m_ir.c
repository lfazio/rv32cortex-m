/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_ir.c - ARMv7-M (Thumb-2) to IR, and ARMv8-M Mainline.
 *
 * The frontend half of frontend -> IR -> optimisation -> backend. It
 * knows the guest and nothing about any host.
 *
 * Three outcomes per instruction, and they are counted
 * ----------------------------------------------------
 *   lowered    turned into IR, and from there into host code
 *   helper     a call to the interpreter for this one instruction, from
 *              inside the block -- "a helper call is a translation;
 *              declining is not", which this project measured before
 *              this file existed
 *   declined   the block ends in front of it and the interpreter takes
 *              over: the system instructions, and anything that changes
 *              what a block may assume
 *
 * The helper is armv7m_step_insn, which is the interpreter's own
 * per-instruction core. So an instruction this file does not lower is
 * still executed by the implementation that was checked against a
 * Cortex-M7, and the question a new lowering has to answer is only ever
 * "is this faster", never "is this the same".
 *
 * Flags
 * -----
 * N, Z, C and V are the IR's flag word, jit_nzcv in armv7m_cpu.h: the
 * APSR's own four bits and nothing else, written by EMU_IR_SETF and read
 * by EMU_IR_GETCOND. ARM's C is the inverse of a subtract's borrow, which
 * the IR and every other guest here mean, so the target says
 * flags_arm_carry; and a logical operation leaves V alone and takes C
 * from the shifter, so its SETF defines Z, S and C only -- SETF writes
 * no flag it does not define. Where SETF has no mode -- a carry in, an
 * instruction inside an IT block, whose flags are chosen against the
 * old -- the word is computed and written whole (flags_word).
 *
 * It was four words, read lazily: N and Z the result stored twice, C and
 * V computed arithmetically, `cmp` about twelve host instructions and
 * four stores on Thumb-2 where SUBS, MRS and a bit-field move and one
 * store do now. Before that, all four packed into xPSR at every flag
 * write: seventeen operations, and CoreMark at 3.0 times the
 * interpreter.
 *
 * The cost is a second representation with a rule about which is
 * current: jit_split, and armv7m_flags_pack / _unpack at every crossing
 * between translated code and C that reads flags. They are all in this
 * file but one -- the frontend's run wrapper packs on the way out.
 *
 * What a block may assume
 * -----------------------
 * A block is built for one value of armv7m_jit_ctx -- Thumb state, not
 * inside an IT block, a mode, a privilege, whether the MPU applies -- and
 * is only entered under it. Three things follow, and each is a rule this file keeps:
 *
 *   - an IT block is lowered whole or not at all, so a block never
 *     begins or ends inside one;
 *   - an instruction that can change the context either ends the block
 *     through the dispatcher or is declined;
 *   - whoever changes the context from inside a block -- a fault taken
 *     by a helper, an interworking branch -- rewrites jit_ctx before the
 *     dispatcher looks at it. See ir_fault and exit_interwork.
 *
 * ARMv8-M
 * -------
 * The same instructions and a few more, so the same file, asking
 * armv7m_is_v8 where the two differ: which decoder, what an exception
 * return looks like, the ordered loads and stores (lower_ordered), and
 * **the stack limits**. A write to sp below one is a UsageFault, and
 * nothing here can refuse a register write; so a block built while either
 * limit is set leaves every instruction that writes sp to the
 * interpreter, and one built while none is does not ask. That is a bit of
 * the context: only MSR writes a limit, and MSR is declined.
 *
 * With the Security Extension the state is another bit of it, and what
 * changes it -- SG, BXNS, BLXNS, an exception -- is the interpreter's. Three
 * things here ask whose memory is whose, and the SAU's registers move
 * jit_gen: the fetch (tz_fetch_probe, which says no at a gate), the windows
 * a Non-secure block may read and write without a call (a7_window), and a
 * literal. The fourth way across is a return to FNC_RETURN, which any BX or
 * POP may be: see guard_fnc_return.
 */

#include "armv7m/armv7m_ir.h"

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_decode.h"
#include "armv7m/armv7m_etm.h"
#include "armv7m/armv7m_memmap.h"

#include "armv7m_ir_fp.h"
#include "armv7m_irb.h"
#include "armv7m_mp.h"
#if ARMV8M_TZ_ANY
#include "armv8m_tz.h"
#endif
#if ARMV81M_ANY
#include "armv81m.h"
#endif

#include "emu/emu_bus.h"
#include "emu/emu_ir.h"
#include "emu/emu_jit.h" /* EMU_JIT_HAS_ROM_WINDOW */
#include "emu/emu_memmap.h"

#include <stddef.h>
#include <string.h>

#if EMU_HAVE_JIT

/*
 * Guest instructions per block. Interrupts and SysTick are delivered
 * between blocks, so this is an interrupt-latency bound as much as a
 * size one.
 */
#define A7_MAX_BLOCK_INSNS 64u
/* An IT or a VPT with what it has: whole or not at all, and so the next block's
 * where this one has not the room. Given back, it was the interpreter's for good. */
#define A7_MAX_GROUP 5u

/*
 * Room an instruction may need in the IR. A block that overflows is
 * discarded and its first instruction interpreted for ever, so the
 * translator stops while there is still space for the widest lowering
 * rather than finding out afterwards -- which matters on a Thumb-2 host,
 * where a block is 512 IR instructions and a flag-setting ARM
 * instruction is twenty of them.
 */
#define A7_IR_HEADROOM 120u
#define A7_TEMP_HEADROOM 120u

#define NZCV_N 0x80000000u
#define NZCV_Z 0x40000000u
#define NZCV_C 0x20000000u
#define NZCV_V 0x10000000u

typedef armv7m_exc_t X;

static EMU_PER_CORE armv7m_ir_stats_t g_stats; /* core 0's are reported */

const armv7m_ir_stats_t *armv7m_ir_get_stats(void)
{
    return &g_stats;
}

/* ------------------------------------------------------------------ */
/* What the lowered code calls                                         */
/* ------------------------------------------------------------------ */

/*
 * A fault from inside a block. pc already names the instruction: the
 * translator writes it after every instruction, so it is this one's
 * address until this one has finished.
 *
 * **jit_ctx is rewritten here**, because taking the exception has just
 * changed the mode, and the dispatcher's next lookup is keyed on it. The
 * RV32 frontend learned this as "a trap inside a translated block moves
 * the JIT's context".
 */
static uint32_t ir_fault(armv7m_cpu_t *c, X x)
{
    const uint32_t pc = c->r[R_PC];
    uint16_t w0 = 0u;
    uint16_t w1 = 0u;

    if (x == ARMV7M_X_AGAIN) {
        /* A trace unit's register, which needs the time: the block stops
         * before the instruction, and the interpreter makes it. */
        return 1u;
    }
    c->fault_pc = pc;
    if (armv7m_fetch_probe(c, pc, &w0)) {
        if (armv7m_is_32bit(w0) && armv7m_fetch_probe(c, pc + 2u, &w1)) {
            c->fault_insn = ((uint32_t)w0 << 16) | w1;
        } else {
            c->fault_insn = w0;
        }
    }
    /* The exception stacks xPSR: this is the reader the flags are kept
     * recoverable for. */
    armv7m_flags_pack(c);
    armv7m_raise(c, x, pc);
    armv7m_flags_unpack(c);
    c->jit_ctx = armv7m_jit_ctx(c);
    c->irq_maybe = true;
    return 1u;
}

static EMU_NOINLINE uint32_t finish_imprecise(armv7m_cpu_t *c,
                                              const uint32_t *enc);

static uint32_t a7_ir_load(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                           uint32_t *out)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);
    uint32_t v = 0u;
    X x;

#if ARMV8M_TZ_ANY
    if (EMU_UNLIKELY((spec & A7_MEM_STEP) != 0u)) {
#if ARMV7M_TU
        const uint32_t pc = c->r[R_PC];
        const uint32_t charged = c->ir_charged;

        (void)finish_imprecise(c, NULL);
        if (EMU_UNLIKELY(c->tu.traced) && c->ir_charged != charged) { /* not refused */
            armv7m_etm_branch(c, pc, c->r[R_PC] | 1u, ARMV7M_ETM_INDIRECT);
        }
        return 1u;
#else
        return finish_imprecise(c, NULL);
#endif
    }
#endif
    if ((spec & A7_MEM_ALIGNED) != 0u && (addr & (size - 1u)) != 0u) {
        x = ARMV7M_X_UNALIGNED;
    } else {
        x = armv7m_load_u(c, addr, size, &v);
    }
    if (EMU_UNLIKELY(x != ARMV7M_X_NONE)) {
        return ir_fault(c, x);
    }
    if ((spec & EMU_IR_MEM_SIGNED) != 0u) {
        v = (size == 1u)   ? (uint32_t)(int32_t)(int8_t)v
            : (size == 2u) ? (uint32_t)(int32_t)(int16_t)v
                           : v;
    }
#if EMU_JIT_HAS_ROM_WINDOW
    /* A read of the image a block could not inline: see rom_armed. */
    if (EMU_UNLIKELY(!c->rom_armed) && emu_bus_in_rodata(c->bus, addr)) {
        c->rom_reads++;
    }
#endif
    *out = v;
    return 0u;
}

/* Once a block, from emu_jit_run: in ITCM beside it (EMU_HOT_TEXT). */
EMU_HOT_TEXT static void a7_count(emu_cpu_t *cpu, uint32_t n);

/*
 * A store whose bus error was imprecise: the instruction retires and the
 * BusFault is taken after it, before the next -- where the interpreter
 * takes it. A trapping helper can only stop its block *before* the
 * instruction retires, and the rest of this one (an STM's later words, a
 * writeback) is still to come in the block. So the interpreter runs the
 * instruction again, whole: its earlier stores write the same bytes
 * again, and its registers are written once, since a store's writeback
 * follows its accesses -- what made a precise fault restartable. It is
 * counted here, and the block stops with the pc after it; the dispatcher
 * then takes what is pending. A store to a device register in the same
 * instruction as one into nothing is written twice; nothing else is.
 *
 * **And a store into code** (`smc_stop`): the hit discarded every
 * translation, but this block is running and may hold the instructions
 * the store rewrote. Stopped here, the next instruction is fetched again,
 * which is what the interpreter does. The architecture would allow stale
 * ones until an ISB; the interpreter never runs one, and the JIT is held
 * to it: fuzz-armv7m-jit under CFG_SMC found r1 = 5 against 0 for a
 * movs two instructions on (seeds/armv7m-jit/smc-in-block.S). The rerun
 * writes the same bytes again, which hit nothing: the hit emptied the
 * map. **It reruns the instruction as it was before the store**, `enc`
 * from the helper, because a store into code can rewrite itself: `str
 * r1, [r0]` with r0 at its own address read back as `movs r0, #0` and
 * ran that instead (fuzz-armv7m-jit). An imprecise store's bytes cannot
 * change, and are fetched here.
 */
static bool fetch_insn(armv7m_cpu_t *c, uint32_t pc, uint32_t *enc)
{
    uint16_t w0 = 0u;
    uint16_t w1 = 0u;

    if (!armv7m_fetch_probe(c, pc, &w0) ||
        (armv7m_is_32bit(w0) && !armv7m_fetch_probe(c, pc + 2u, &w1))) {
        return false; /* not reachable: the block was translated from it */
    }
    *enc = (uint32_t)w0 | ((uint32_t)w1 << 16);
    return true;
}

static uint32_t finish_imprecise(armv7m_cpu_t *c, const uint32_t *enc)
{
    const uint32_t pc = c->r[R_PC];
    uint32_t insn = 0u;
    bool ok;

    c->imprecise = false;
    c->smc_stop = false;
    if (enc != NULL) {
        insn = *enc;
    } else if (!fetch_insn(c, pc, &insn)) {
        return 0u;
    }
    const uint16_t w0 = (uint16_t)insn;
    const uint16_t w1 = (uint16_t)(insn >> 16);

    armv7m_flags_pack(c);
    ok = armv7m_step_insn(c, w0, w1, pc);
    armv7m_flags_unpack(c);
    c->imprecise = false;
    c->smc_stop = false;
    c->jit_ctx = armv7m_jit_ctx(c);
    c->irq_maybe = true;
    if (ok) {
        a7_count((emu_cpu_t *)c, 1u);
        c->ir_charged++; /* and the budget: emu_jit_hot_t::charged */
    }
    return 1u;
}

#if ARMV7M_TU
/*
 * Is something to be taken right behind a store to the System Control Space? The
 * rest of a block would come before it, which nobody can tell -- but a trace says
 * where an exception came. Written twice then, which is once for a register that
 * makes something pending.
 */
static EMU_NOINLINE bool raised(const armv7m_cpu_t *c, uint32_t addr)
{
    bool preempts = false;

    if ((addr & 0xFFFDF000u) != 0xE000E000u) {
        return false;
    }
    (void)armv7m_pending_exc(c, &preempts);
    return preempts;
}
#endif

static uint32_t a7_ir_store(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                            uint32_t val)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);
    X x;

    if ((spec & A7_MEM_ALIGNED) != 0u && (addr & (size - 1u)) != 0u) {
        x = ARMV7M_X_UNALIGNED;
    } else {
        uint32_t enc = 0u;
        bool have = false;

        /* A store that can land in code can rewrite itself: its encoding
         * first, for finish_imprecise. The test armv7m_wrote makes. And one
         * to the SCB or the MPU can make itself unreadable. */
        if (EMU_UNLIKELY((addr - c->smc_lo) < c->smc_span ||
                         (addr & 0xFFFDFF00u) == 0xE000ED00u)) {
            have = fetch_insn(c, c->r[R_PC], &enc);
        }
        c->imprecise = false;
        c->smc_stop = false;
        x = armv7m_store_u(c, addr, size, val);
        if (EMU_UNLIKELY(c->imprecise | c->smc_stop)) {
            return finish_imprecise(c, have ? &enc : NULL);
        }
#if ARMV7M_TU
        if (EMU_UNLIKELY(c->tu.traced) && x == ARMV7M_X_NONE && raised(c, addr)) {
            return finish_imprecise(c, have ? &enc : NULL);
        }
#endif
    }
    if (EMU_UNLIKELY(x != ARMV7M_X_NONE)) {
        return ir_fault(c, x);
    }
    return 0u;
}

/*
 * The fallback: one instruction, by the interpreter. `insn` is the first
 * halfword in the low half, as the trace hook carries it.
 *
 * Non-zero means the instruction did not complete -- it faulted, and the
 * exception has been entered -- so the block stops there without
 * counting it, exactly as the interpreter does not count it. When it
 * returns zero, r15 is where execution continues, which the translator
 * either knows to be the next instruction or reads back.
 */
static uint32_t a7_ir_step(emu_cpu_t *cpu, uint32_t insn, uint32_t pc)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    bool ok;

#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.traced)) {
        c->tu.pc = pc; /* should it put the FPU's registers in their frame */
    }
#endif
    armv7m_flags_pack(c);
    c->imprecise = false;
    c->smc_stop = false;
    ok = armv7m_step_insn(c, (uint16_t)insn, (uint16_t)(insn >> 16), pc);
    armv7m_flags_unpack(c);
    c->jit_ctx = armv7m_jit_ctx(c);
    c->irq_maybe = true;
    if (EMU_UNLIKELY(ok && (c->imprecise | c->smc_stop))) {
        /* A store in it was imprecise, or rewrote code: it retired, so
         * count it, and stop the block for the dispatcher -- to take the
         * BusFault before the next instruction, or fetch the next one
         * again -- see finish_imprecise. */
        c->imprecise = false;
        c->smc_stop = false;
        a7_count(cpu, 1u);
        c->ir_charged++;
        return 1u;
    }
    return ok ? 0u : 1u;
}

/*
 * The same for what may branch or change what a block is for: the first
 * floating-point instruction of a context, and one in three of those that
 * only ARMv8.1-M has -- a loop's start and end, a VPT, a write of FPSCR.
 * **Asked afterwards rather than listed**: where the pc is not
 * the next instruction's, or the context not the one before, the
 * instruction is counted here and the block stops, as after an imprecise
 * store, and the dispatcher looks again.
 */
static uint32_t a7_ir_step_ctx(emu_cpu_t *cpu, uint32_t insn, uint32_t pc)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    const uint64_t ctx = c->jit_ctx;
    const uint32_t r = a7_ir_step(cpu, insn, pc);

    if (r == 0u && (c->r[R_PC] != pc + 4u || c->jit_ctx != ctx)) {
        a7_count(cpu, 1u);
        c->ir_charged++;
        return 1u;
    }
    return r;
}

#if ARMV81M_ANY
/*
 * EMU_IR_VMEM's: the access that is not a whole vector of RAM, aligned.
 * The instruction, all of it -- an address written back is what the block
 * then writes there again.
 */
static uint32_t a7_ir_vmem(emu_cpu_t *cpu, uint32_t insn, uint32_t addr,
                           uint32_t vl)
{
    (void)addr;
    (void)vl;
    return a7_ir_step_ctx(cpu, insn, ((const armv7m_cpu_t *)cpu)->r[R_PC]);
}

/* In a VPT block that is translated with all of its members: that one is open, or
 * not any more, changes nothing of what the rest of them are for. */
static uint32_t a7_ir_vmem_vpt(emu_cpu_t *cpu, uint32_t insn, uint32_t addr, uint32_t may)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    const uint32_t pc = c->r[R_PC];
    const uint64_t ctx = c->jit_ctx;
    const uint32_t r = a7_ir_step(cpu, insn, pc);

    (void)addr;
    (void)may;
    if (r != 0u) {
        return r;
    }
    if (c->r[R_PC] != pc + 4u || ((c->jit_ctx ^ ctx) & ~(uint64_t)ARMV81M_CTX_VPT) != 0u) {
        a7_count(cpu, 1u);
        c->ir_charged++;
        return 1u;
    }
    c->jit_ctx = ctx;
    return 0u;
}

/*
 * One that only computes, in a block whose context has the unit on: no
 * check, no decoding and nothing to refuse, so none of a step. `d` is the
 * table's row and, from bit 8, the lane's size. A VPT block that opens or
 * ends with it changes the context, and stops this one -- but not one that was
 * translated with all of its members.
 */
static uint32_t a7_ir_mve(emu_cpu_t *cpu, uint32_t w, uint32_t d)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    const bool vpt = (c->vpr & VPR_MASK) != 0u;
    const mve_insn_t i = {armv81m_mve_row(d & 0xFFu), (d >> 8) & 0xFFu, false};

    c->r[R_PC] += 4u; /* as the interpreter has it, and as it stays */
    (void)armv81m_mve_exec(c, w, i);
    if ((d & A7_MVE_MEMBER) == 0u && ((c->vpr & VPR_MASK) != 0u) != vpt) {
        c->jit_ctx = armv7m_jit_ctx(c);
        a7_count(cpu, 1u);
        c->ir_charged++;
        return 1u;
    }
    return 0u;
}

#if EMU_IR_VECTOR
/* Q0 to Q7, and the four after them. */
static uint32_t a7_vreg_offset(uint32_t n)
{
    return n < ARMV81M_VTMP
               ? (uint32_t)offsetof(armv7m_cpu_t, s) + n * 16u
               : (uint32_t)offsetof(armv7m_cpu_t, vtmp) + (n - ARMV81M_VTMP) * 16u;
}
#endif
#endif

#if ARMV7M_TU
/* A branch of a block that is traced, told to the ETM: at `pc`, to `to`. */
#define TOLD(name, kind)                                                    \
    static uint32_t a7_ir_##name(emu_cpu_t *cpu, uint32_t pc, uint32_t to)  \
    {                                                                       \
        armv7m_etm_branch((const armv7m_cpu_t *)cpu, pc, to, (kind));       \
        return 0u;                                                          \
    }
TOLD(direct, ARMV7M_ETM_DIRECT)
TOLD(call, ARMV7M_ETM_CALL)
TOLD(indirect, ARMV7M_ETM_INDIRECT)
TOLD(indirect_call, ARMV7M_ETM_INDIRECT_CALL)
TOLD(isb, ARMV7M_ETM_ISB)
#undef TOLD
#endif

#if ARMV7M_CORES_PARALLEL
/* A DMB and a DSB, and an ISB, where the cores are the host's threads. */
static uint32_t a7_ir_fence(emu_cpu_t *cpu, uint32_t a, uint32_t b)
{
    (void)a;
    (void)b;
    armv7m_fence_all((const armv7m_cpu_t *)cpu);
    return 0u;
}

static uint32_t a7_ir_synchronise(emu_cpu_t *cpu, uint32_t a, uint32_t b)
{
    (void)a;
    (void)b;
    armv7m_mp_synchronise((armv7m_cpu_t *)cpu);
    return 0u;
}
#endif

static const void *const a7_ir_helpers[] = {
    [A7_HELPER_STEP] = (const void *)a7_ir_step,
#if ARMV7M_CORES_PARALLEL
    [A7_HELPER_FENCE] = (const void *)a7_ir_fence,
    [A7_HELPER_ISB] = (const void *)a7_ir_synchronise,
#endif
    [A7_HELPER_STEP_CTX] = (const void *)a7_ir_step_ctx,
#if ARMV81M_ANY
    [A7_HELPER_VMEM] = (const void *)a7_ir_vmem,
    [A7_HELPER_VMEM_VPT] = (const void *)a7_ir_vmem_vpt,
    [A7_HELPER_MVE] = (const void *)a7_ir_mve,
#endif
#if ARMV7M_TU
    [A7_HELPER_ETM + ARMV7M_ETM_DIRECT] = (const void *)a7_ir_direct,
    [A7_HELPER_ETM + ARMV7M_ETM_CALL] = (const void *)a7_ir_call,
    [A7_HELPER_ETM + ARMV7M_ETM_INDIRECT] = (const void *)a7_ir_indirect,
    [A7_HELPER_ETM + ARMV7M_ETM_INDIRECT_CALL] = (const void *)a7_ir_indirect_call,
    [A7_HELPER_ETM + ARMV7M_ETM_ISB] = (const void *)a7_ir_isb,
#endif
};

static uint32_t a7_reg_offset(uint32_t n)
{
    if (n < 16u) {
        return (uint32_t)offsetof(armv7m_cpu_t, r) + n * 4u;
    }
    switch (n) {
    case R_XPSR:
        return (uint32_t)offsetof(armv7m_cpu_t, xpsr);
    case R_FLAGS:
        return (uint32_t)offsetof(armv7m_cpu_t, jit_nzcv);
#if ARMV81M_ANY
    case R_VPR:
        return (uint32_t)offsetof(armv7m_cpu_t, vpr);
#endif
    default:
        /* R_CTX: the low word of a little-endian 64-bit key. Both hosts
         * are. */
        return (uint32_t)offsetof(armv7m_cpu_t, jit_ctx);
    }
}

static bool a7_reg_zero(uint32_t n)
{
    (void)n;
    return false; /* no register is hardwired on this architecture */
}

static uint32_t a7_count_horizon(emu_cpu_t *cpu);

#if ARMV81M_ANY
_Static_assert(offsetof(armv7m_cpu_t, s) + 28u * 4u <= EMU_IR_NATIVE_V_REACH,
               "q7 is out of a VLDRW's reach");
#endif

static uint32_t a7_freg_offset(uint32_t n)
{
    return n == ARMV7M_IR_FPSCR ? (uint32_t)offsetof(armv7m_cpu_t, fpscr)
                                : (uint32_t)offsetof(armv7m_cpu_t, s) + n * 4u;
}

const emu_ir_target_t armv7m_ir_target = {
    .reg_offset = a7_reg_offset,
    /*
     * The APSR's own layout, in a word that holds nothing else, and
     * ARM's carry: a host with ARM's flags writes it with MRS, and the
     * IR's unsigned conditions are ARM's CS, CC, HI and LS.
     */
    .flags_offset = (uint32_t)offsetof(armv7m_cpu_t, jit_nzcv),
    .flag_bit = {NZCV_Z, NZCV_N, NZCV_V, NZCV_C}, /* Z, S, V, C */
    .flags_arm_carry = true,
    .flags_alone = true, /* jit_nzcv: bits 31:28, and nothing reads the rest */
    .count_events = true, /* a7_count runs SysTick */
    .count_horizon = a7_count_horizon, /* and when it fires next */
    .reg_is_zero = a7_reg_zero,
    .pc_offset = (uint32_t)offsetof(armv7m_cpu_t, r) + R_PC * 4u,
#if ARMV81M_ANY && EMU_IR_VECTOR
    .vreg_offset = a7_vreg_offset,
    /* Nothing emitted here saturates: FPSCR.QC is the interpreter's. */
    .vsat_offset = (uint32_t)offsetof(armv7m_cpu_t, vtmp),
#endif
    .helpers = a7_ir_helpers,
    .helper_count = (uint32_t)(sizeof(a7_ir_helpers) / sizeof(a7_ir_helpers[0])),
    .load = a7_ir_load,
    .store = a7_ir_store,
    .freg_offset = a7_freg_offset,
    .native = armv7m_ir_native,
#if ARMV81M_ANY
    .native_v = armv81m_mve_native,
#endif
    .fpscr_offset = (uint32_t)offsetof(armv7m_cpu_t, fpscr),
};

/*
 * The window a backend may read and write without calling the two
 * functions above.
 *
 * Every load and store was a call into a region walk and an MPU check,
 * and on CoreMark those calls were 44% of all host instructions -- twice
 * what the translated code itself cost. Inlined, an access to RAM is a
 * compare, a branch and a move.
 *
 * It says no whenever an access can mean more than a move, and a block
 * that inlines one is specialised on the answer:
 *
 *   the MPU on          every access needs a permission check
 *   CCR.UNALIGN_TRP     an unaligned access has to fault
 *
 * -- but on ARMv6-M, where that is no switch but the rule, and saying no
 * for it would be saying no for ever. Nor is it needed: what a backend
 * inlines is the aligned access, and any other goes to the two functions
 * above, which refuse it (emu_ir.h; the loop kernels take an aligned run
 * or none). The other cores keep the test, for a guest that turns the trap
 * on is looking for these and not for speed.
 *
 * Both move jit_gen when they are written, so such a block does not
 * survive the change. Privilege needs nothing: with the MPU off the
 * default map lets unprivileged code at RAM, and the System Control
 * Space -- which it may not touch -- is not in the window.
 *
 * The window is the RAM the stack is in. That is the region a compiled
 * program's loads and stores overwhelmingly go to, and asking the bus
 * where sp points finds it on any platform without this file knowing a
 * memory map: an M7's ITCM at nought is one like another. Flash is not in it; a literal load from flash is folded
 * to a constant instead, see lower_ldst.
 *
 * The store guard is smc_watch: once any block has been translated from
 * writable memory, a store has to go the long way round so that
 * armv7m_wrote can see it.
 */
#if ARMV8M_TZ_ANY
/*
 * What of a window the state may touch: all of it to the Secure one; to the
 * other the part around `at` that is Non-secure, or none.
 */
static bool a7_window(const armv7m_cpu_t *c, uint32_t at, uint32_t *base,
                      uint32_t *size, void **host)
{
    const uint32_t end = *base + (*size - 1u);
    uint32_t lo;
    uint32_t hi;

    if (!armv7m_is_tz(c)) {
        return true;
    }
    if (!tz_data_span(c, at, &lo, &hi)) {
        return false;
    }
    if (lo > *base) {
        *host = (uint8_t *)*host + (lo - *base);
        *base = lo;
    }
    *size = ((hi < end) ? hi : end) - *base + 1u;
    return true;
}

/* All of it or nothing, for a window that is not the stack's. */
static bool a7_window_whole(const armv7m_cpu_t *c, uint32_t base, uint32_t size)
{
    uint32_t lo;
    uint32_t hi;

    return !armv7m_is_tz(c) ||
           (size != 0u && tz_data_span(c, base, &lo, &hi) && lo <= base &&
            hi >= base + (size - 1u));
}
#endif

static bool a7_fast_mem(armv7m_cpu_t *c, emu_ir_fastmem_t *out)
{
    emu_region_t *r;

    if ((c->mpu_ctrl & 1u) != 0u ||
        ((c->ccr & (1u << 3)) != 0u && !armv7m_is_v6(c)) || c->bus == NULL) {
        return false;
    }
    r = emu_bus_find(c->bus, c->r[13] - 4u);
    if (r == NULL || r->kind != (uint8_t)EMU_MEM_RAM || r->host == NULL ||
        r->size == 0u ||
        (r->perm & (EMU_PERM_R | EMU_PERM_W)) != (EMU_PERM_R | EMU_PERM_W)) {
        return false;
    }
    out->base = r->base;
    out->size = r->size;
    out->host = r->host;
    out->store_guard_offset = (uint32_t)offsetof(armv7m_cpu_t, smc_watch);
#if ARMV8M_TZ_ANY
    return a7_window(c, c->r[13] - 4u, &out->base, &out->size, &out->host);
#else
    return true;
#endif
}

/* ------------------------------------------------------------------ */
/* Building blocks                                                     */
/* ------------------------------------------------------------------ */

/* Which decoder: the core's. One, in a build with one of the two. */
static void decode(const armv7m_cpu_t *c, uint16_t w0, uint16_t w1, I *d)
{
#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        armv8m_decode(w0, w1, d);
        return;
    }
#endif
#if ARMV6M_ANY
    if (armv7m_is_v6(c)) {
        armv6m_decode(w0, w1, d);
        return;
    }
#endif
    (void)c;
    armv7m_decode(w0, w1, d);
}

/* rd = rn +/- operand: sp plus a multiple of four needs no mask. */
static void wreg_addsub(T *t, const I *d, uint16_t res)
{
    if (d->rd == R_SP && d->rn == R_SP && d->opnd == ARMV7M_OPND_IMM &&
        (d->imm & 3u) == 0u) {
        wreg_aligned(t, d->rd, res);
    } else {
        wreg(t, d->rd, res);
    }
}

/*
 * The flag word written whole, for what SETF has no mode for: a carry in
 * (ADC, SBC), or an instruction inside an IT block, whose flags are chosen
 * against the old ones. `c01` is C as 0 or 1 and `vword` a word whose bit
 * 31 is V; NOT keeps the flag as it was.
 */
static void flags_word(T *t, uint16_t res, uint16_t c01, uint16_t vword)
{
    B *const b = t->b;
    const uint16_t old = G(b, R_FLAGS);
    uint16_t w = OP(b, EMU_IR_OR, ANDK(b, res, NZCV_N),
                    SHL(b, CC(b, EMU_IR_C_EQ, res, K(b, 0u)), 30u));

    w = OP(b, EMU_IR_OR, w, (c01 == NOT) ? ANDK(b, old, NZCV_C) : SHL(b, c01, 29u));
    w = OP(b, EMU_IR_OR, w,
           (vword == NOT) ? ANDK(b, old, NZCV_V) : ANDK(b, SHR(b, vword, 3u), NZCV_V));
    if (t->in_it) {
        w = sel(t, w, old);
    }
    emu_ir_put(b, R_FLAGS, w);
}

/* N and Z from a result; C and V as they were. */
static void flags_nz(T *t, uint16_t res)
{
    if (t->in_it) {
        flags_word(t, res, NOT, NOT);
        return;
    }
    (void)emu_ir_emit(t->b, EMU_IR_SETF, EMU_IR_FS_ZS, res, NOT, 0u,
                      EMU_IR_F_Z | EMU_IR_F_S);
}

/* The carry flag as it stands, 0 or 1. */
static uint16_t carry01(B *b)
{
    return emu_ir_emit(b, EMU_IR_GETCOND, (uint8_t)EMU_IR_C_GEU, NOT, NOT, 0u, 0u);
}

/*
 * Shift_C with a constant amount, as DecodeImmShift gives it: LSR and ASR
 * run to 32, ROR to 31, and RRX is its own type. `*cout` is the carry
 * out as 0/1, or NOT where the carry is unchanged or was not asked for.
 */
static uint16_t shift_imm(T *t, uint16_t v, uint32_t type, uint32_t n,
                          bool want_c, uint16_t *cout)
{
    B *const b = t->b;

    *cout = NOT;
    switch (type) {
    case ARMV7M_SH_LSL:
        if (n == 0u) {
            return v;
        }
        if (want_c) {
            *cout = ANDK(b, SHR(b, v, 32u - n), 1u);
        }
        return SHL(b, v, n);
    case ARMV7M_SH_LSR:
        if (n >= 32u) {
            if (want_c) {
                *cout = SHR(b, v, 31u);
            }
            return K(b, 0u);
        }
        if (want_c) {
            *cout = ANDK(b, SHR(b, v, n - 1u), 1u);
        }
        return SHR(b, v, n);
    case ARMV7M_SH_ASR:
        if (n >= 32u) {
            if (want_c) {
                *cout = SHR(b, v, 31u);
            }
            return SAR(b, v, 31u);
        }
        if (want_c) {
            *cout = ANDK(b, SHR(b, v, n - 1u), 1u);
        }
        return SAR(b, v, n);
    case ARMV7M_SH_ROR: {
        const uint16_t r =
            OP(b, EMU_IR_OR, SHR(b, v, n & 31u), SHL(b, v, (32u - n) & 31u));

        if (want_c) {
            *cout = SHR(b, r, 31u);
        }
        return r;
    }
    default: { /* RRX */
        const uint16_t r =
            OP(b, EMU_IR_OR, SHL(b, carry01(b), 31u), SHR(b, v, 1u));

        if (want_c) {
            *cout = ANDK(b, v, 1u);
        }
        return r;
    }
    }
}

/* The second operand of a data-processing instruction. */
static uint16_t operand2(T *t, const I *d, bool want_c, uint16_t *cout)
{
    *cout = NOT;
    if (d->opnd == ARMV7M_OPND_IMM) {
        if (want_c && d->imm_carry != 2u) {
            *cout = K(t->b, d->imm_carry);
        }
        return K(t->b, d->imm);
    }
    return shift_imm(t, rreg(t, d->rm), d->shift_t, d->shift_n, want_c, cout);
}

/* Does this instruction set the flags, where it is? */
static bool sets_flags(const T *t, const I *d)
{
    return d->setflags == ARMV7M_SF_YES ||
           (d->setflags == ARMV7M_SF_NOT_IN_IT && !t->in_it);
}

/*
 * N and Z from a result, and C where the shifter produced one: FS_SHIFT
 * with V left out of what it defines, since ARM's logical operations keep
 * V -- SETF writes only the flags it defines.
 */
static void flags_logical(T *t, uint16_t res, uint16_t cout)
{
    if (cout == NOT) {
        flags_nz(t, res);
        return;
    }
    if (t->in_it) {
        flags_word(t, res, cout, NOT);
        return;
    }
    (void)emu_ir_emit(t->b, EMU_IR_SETF, EMU_IR_FS_SHIFT, res, cout, 0u,
                      EMU_IR_F_Z | EMU_IR_F_S | EMU_IR_F_C);
}

/*
 * a + m + carry-in, the one adder every ARM arithmetic instruction is:
 * SUB is a + ~m + 1 and SBC is a + ~m + C, which is also why ARM's carry
 * after a subtract is the inverse of a borrow.
 *
 * `cin` is NOT for a carry-in of zero, or a 0/1 value. `one` adds the
 * constant one instead, for SUB and CMP -- kept apart from `cin` so that
 * the common subtract is one SUB and one compare rather than three adds.
 */
static uint16_t adder(T *t, uint16_t a, uint16_t m, bool sub, uint16_t cin,
                      bool flags)
{
    B *const b = t->b;
    uint16_t res;
    uint16_t c01 = NOT;
    uint16_t vword = NOT;

    if (cin == NOT) {
        if (sub) {
            res = OP(b, EMU_IR_SUB, a, m);
        } else {
            res = OP(b, EMU_IR_ADD, a, m);
        }
        if (flags && !t->in_it) {
            /* The common case: the host recomputes it with its own flags. */
            (void)emu_ir_emit(b, EMU_IR_SETF, sub ? EMU_IR_FS_SUB : EMU_IR_FS_ADD, a, m,
                              0u, EMU_IR_F_ALL);
            return res;
        }
        if (flags && sub) {
            c01 = CC(b, EMU_IR_C_GEU, a, m);
            vword = OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, a, m),
                       OP(b, EMU_IR_XOR, a, res));
        } else if (flags) {
            c01 = CC(b, EMU_IR_C_LTU, res, a);
            vword = OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, a, res),
                       OP(b, EMU_IR_XOR, m, res));
        }
    } else {
        /* With a carry in: two adds, and a carry out of either is one. */
        const uint16_t mm = sub ? XORK(b, m, 0xFFFFFFFFu) : m;
        const uint16_t s1 = OP(b, EMU_IR_ADD, a, mm);

        res = OP(b, EMU_IR_ADD, s1, cin);
        if (flags) {
            c01 = OP(b, EMU_IR_OR, CC(b, EMU_IR_C_LTU, s1, a),
                     CC(b, EMU_IR_C_LTU, res, s1));
            vword = OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, a, res),
                       OP(b, EMU_IR_XOR, mm, res));
        }
    }
    if (flags) {
        flags_word(t, res, c01, vword);
    }
    return res;
}

/* ------------------------------------------------------------------ */
/* Leaving a block                                                     */
/* ------------------------------------------------------------------ */

/*
 * Leave if a condition holds: a GETCOND, which pass_cond_forward makes the
 * compare that set the flags where one did in this block -- `cmp; bne`
 * is a compare and a branch -- and the fold of EXIT_IF over SETCC one
 * conditional branch.
 */
static void exit_cond(T *t, uint32_t cond, uint32_t target)
{
    exit_if(t, cond01(t->b, cond), target);
}

/*
 * BXWritePC in Thread mode: bit 0 of the value becomes EPSR.T and the
 * rest is the address.
 *
 * **Thread mode only**, and the caller checks: in Handler mode a value
 * of 0xFxxxxxxx is an exception return, which is the interpreter's.
 *
 * T is written whichever way it goes, and so is the context word --
 * a cleared T is not a mistake this code can refuse, it is an INVSTATE
 * fault the *next* fetch has to take, and what makes that happen is the
 * dispatcher finding no block for a context with T clear.
 */
/*
 * Before a BX, or a load of the pc, does anything: is `v` FNC_RETURN? Then
 * the instruction is a return to the Secure state, which reads that state's
 * stack, may be refused, and refused has not happened -- no register
 * popped. So it is asked first, and the interpreter runs all of it. A load
 * whose predicate is the answer, because a load is what may leave a block
 * halfway; its helper is told that it is not one.
 */
static void guard_fnc_return(T *t, uint16_t v)
{
#if ARMV8M_TZ_ANY
    B *const b = t->b;

    if (armv7m_is_tz(t->c)) {
        (void)emu_ir_mem_if(b, EMU_IR_LOAD,
                            (uint8_t)(EMU_IR_MEM_AUX(4u, 0u) | A7_MEM_STEP), v,
                            NOT, 0u,
                            CC(b, EMU_IR_C_EQ, ANDK(b, v, 0xFFFFFFFEu),
                               K(b, ARMV8M_FNC_RETURN)));
    }
#else
    (void)t;
    (void)v;
#endif
}

/* By `kind` of the ETM's: a call, or none. */
static void exit_interwork(T *t, uint32_t kind, uint16_t v)
{
    B *const b = t->b;
    const uint16_t tbit = ANDK(b, v, 1u);

    (void)kind;
    tell(t, kind, v);
    emu_ir_put(b, R_XPSR,
               OP(b, EMU_IR_OR, ANDK(b, G(b, R_XPSR), ~ARMV7M_T),
                  SHL(b, tbit, 24u)));
    emu_ir_put(b, R_CTX,
               OP(b, EMU_IR_OR, K(b, t->ctx & ~ARMV7M_CTX_T), tbit));
    retire(t);
    /*
     * A plain jump even where T goes clear: the stub compares the
     * context this block has just written, and no block is made for one
     * with T clear, so that one still reaches the dispatcher.
     */
    (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP,
                      ANDK(b, v, 0xFFFFFFFEu), NOT, 0u, 0u);
    t->ends = true;
}

static bool thread_mode(const T *t)
{
    return (t->ctx & ARMV7M_CTX_HANDLER) == 0u;
}

/* ------------------------------------------------------------------ */
/* Lowering                                                            */
/* ------------------------------------------------------------------ */

static bool lower_dp(T *t, const I *d)
{
    B *const b = t->b;
    const bool sf = sets_flags(t, d);
    uint16_t cy;
    uint16_t m;
    uint16_t a;
    uint16_t res;

    /* A write to the pc is a branch, and those have their own rules. */
    if (d->rd == R_PC) {
        return false;
    }
    if (d->opnd != ARMV7M_OPND_IMM && d->opnd != ARMV7M_OPND_REG) {
        return false;
    }

    switch (d->op) {
    case ARMV7M_OP_AND:
    case ARMV7M_OP_BIC:
    case ARMV7M_OP_ORR:
    case ARMV7M_OP_ORN:
    case ARMV7M_OP_EOR:
    case ARMV7M_OP_TST:
    case ARMV7M_OP_TEQ:
        a = rreg(t, d->rn);
        m = operand2(t, d, sf, &cy);
        if (d->op == ARMV7M_OP_BIC || d->op == ARMV7M_OP_ORN) {
            m = XORK(b, m, 0xFFFFFFFFu);
        }
        res = OP(b,
                 (d->op == ARMV7M_OP_AND || d->op == ARMV7M_OP_BIC ||
                  d->op == ARMV7M_OP_TST)
                     ? EMU_IR_AND
                     : (d->op == ARMV7M_OP_ORR || d->op == ARMV7M_OP_ORN)
                           ? EMU_IR_OR
                           : EMU_IR_XOR,
                 a, m);
        if (sf) {
            flags_logical(t, res, cy);
        }
        if (d->op != ARMV7M_OP_TST && d->op != ARMV7M_OP_TEQ) {
            wreg(t, d->rd, res);
        }
        return true;

    case ARMV7M_OP_MOV:
    case ARMV7M_OP_MVN:
        res = operand2(t, d, sf, &cy);
        if (d->op == ARMV7M_OP_MVN) {
            res = XORK(b, res, 0xFFFFFFFFu);
        }
        if (sf) {
            flags_logical(t, res, cy);
        }
        wreg(t, d->rd, res);
        return true;

    case ARMV7M_OP_ADD:
    case ARMV7M_OP_CMN:
        a = rreg(t, d->rn);
        m = operand2(t, d, false, &cy);
        res = adder(t, a, m, false, NOT, sf);
        if (d->op == ARMV7M_OP_ADD) {
            wreg_addsub(t, d, res);
        }
        return true;

    case ARMV7M_OP_SUB:
    case ARMV7M_OP_CMP:
        a = rreg(t, d->rn);
        m = operand2(t, d, false, &cy);
        res = adder(t, a, m, true, NOT, sf);
        if (d->op == ARMV7M_OP_SUB) {
            wreg_addsub(t, d, res);
        }
        return true;

    case ARMV7M_OP_RSB:
        a = rreg(t, d->rn);
        m = operand2(t, d, false, &cy);
        wreg(t, d->rd, adder(t, m, a, true, NOT, sf));
        return true;

    case ARMV7M_OP_ADC:
    case ARMV7M_OP_SBC: {
        const uint16_t cin = carry01(b);

        a = rreg(t, d->rn);
        m = operand2(t, d, false, &cy);
        wreg(t, d->rd, adder(t, a, m, d->op == ARMV7M_OP_SBC, cin, sf));
        return true;
    }

    default:
        return false;
    }
}

/*
 * A shift by a register: the count is the low *byte* of Rm, so it runs
 * to 255, where the IR's shifts take five bits.
 *
 * Everything past 31 is a rule rather than a shift -- LSL and LSR give
 * zero, ASR gives the sign, ROR goes round -- and so is the carry: the
 * last bit out for a count up to 32, zero beyond it for the logical
 * pair, the sign for ASR, and *unchanged* for a count of zero. There is
 * no branch inside a block, so each rule is a mask.
 *
 * It looks like a lot of operations for a shift, and for the flags it
 * is. But the 16-bit forms set flags only because every 16-bit ALU
 * instruction does, and a compiler that writes `lsls r0, r1` wants the
 * value: the carry is overwritten before anything reads it and the dead
 * value pass deletes its whole computation.
 */
static bool lower_shift_reg(T *t, const I *d)
{
    B *const b = t->b;
    const bool sf = sets_flags(t, d);
    const uint32_t type = (uint32_t)d->op - (uint32_t)ARMV7M_OP_LSL;
    uint16_t n;
    uint16_t amt;
    uint16_t zero;
    uint16_t m32; /* ~0 where the count is below 32, else 0 */
    uint16_t res;
    uint16_t cn = NOT;

    if (d->rn >= 15u || d->rm >= 15u || type > ARMV7M_SH_ROR) {
        return false;
    }
    n = G(b, d->rn);
    amt = ANDK(b, G(b, d->rm), 0xFFu);
    zero = K(b, 0u);
    m32 = OP(b, EMU_IR_SUB, zero, CC(b, EMU_IR_C_LTU, amt, K(b, 32u)));

    switch (type) {
    case ARMV7M_SH_LSL:
        res = OP(b, EMU_IR_AND, OP(b, EMU_IR_SHL, n, amt), m32);
        if (sf) {
            /* Bit 32 - count, for a count of 1..32. */
            cn = OP(b, EMU_IR_AND,
                    ANDK(b,
                         OP(b, EMU_IR_SHR, n,
                            ANDK(b, OP(b, EMU_IR_SUB, K(b, 32u), amt), 31u)),
                         1u),
                    CC(b, EMU_IR_C_LEU, amt, K(b, 32u)));
        }
        break;
    case ARMV7M_SH_LSR:
        res = OP(b, EMU_IR_AND, OP(b, EMU_IR_SHR, n, amt), m32);
        if (sf) {
            /* Bit count - 1, for a count of 1..32. */
            cn = OP(b, EMU_IR_AND,
                    ANDK(b,
                         OP(b, EMU_IR_SHR, n,
                            ANDK(b, OP(b, EMU_IR_SUB, amt, K(b, 1u)), 31u)),
                         1u),
                    CC(b, EMU_IR_C_LEU, amt, K(b, 32u)));
        }
        break;
    case ARMV7M_SH_ASR: {
        /* The count, and the count less one, each held at 31. */
        const uint16_t hi = ANDK(b, XORK(b, m32, 0xFFFFFFFFu), 31u);

        res = OP(b, EMU_IR_SAR, n,
                 OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, amt, m32), hi));
        if (sf) {
            const uint16_t am1 = OP(b, EMU_IR_SUB, amt, K(b, 1u));

            cn = ANDK(b,
                      OP(b, EMU_IR_SHR, n,
                         ANDK(b,
                              OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, am1, m32), hi),
                              31u)),
                      1u);
        }
        break;
    }
    default: { /* ROR: a rotation by 32 is the value, with its top bit out */
        const uint16_t r = ANDK(b, amt, 31u);

        res = OP(b, EMU_IR_OR, OP(b, EMU_IR_SHR, n, r),
                 OP(b, EMU_IR_SHL, n,
                    ANDK(b, OP(b, EMU_IR_SUB, K(b, 32u), r), 31u)));
        if (sf) {
            cn = SHR(b, res, 31u);
        }
        break;
    }
    }
    if (sf) {
        /* A count of zero leaves the carry alone. */
        const uint16_t keep = OP(b, EMU_IR_SUB, zero, CC(b, EMU_IR_C_EQ, amt, zero));
        const uint16_t old = carry01(b);

        flags_logical(t, res,
                      OP(b, EMU_IR_XOR, cn,
                         OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, cn, old), keep)));
    }
    wreg(t, d->rd, res);
    return true;
}

/* LSL, LSR, ASR, ROR and RRX as instructions, by a constant. */
static bool lower_shift(T *t, const I *d)
{
    const bool sf = sets_flags(t, d);
    uint32_t type;
    uint16_t cy;
    uint16_t res;

    if (d->rd == R_PC) {
        return false;
    }
    if (d->opnd == ARMV7M_OPND_REGSHIFT) {
        return lower_shift_reg(t, d);
    }
    type = (uint32_t)d->op - (uint32_t)ARMV7M_OP_LSL;
    res = shift_imm(t, rreg(t, d->rn), type, d->imm, sf, &cy);
    if (sf) {
        flags_logical(t, res, cy);
    }
    wreg(t, d->rd, res);
    return true;
}

/* Half of a register as a signed sixteen bits: the top or the bottom. */
static uint16_t half16(B *b, uint16_t v, bool top)
{
    return top ? SAR(b, v, 16u)
               : emu_ir_emit(b, EMU_IR_SEXT16, 0u, v, NOT, 0u, 0u);
}

/* Q, sticky, from a word whose bit 31 says the result overflowed. */
static void set_q(T *t, uint16_t vword)
{
    B *const b = t->b;
    const uint16_t x = G(b, R_XPSR);
    uint16_t nx = OP(b, EMU_IR_OR, x, ANDK(b, SHR(b, vword, 4u), 1u << 27));

    if (t->in_it) {
        nx = sel(t, nx, x);
    }
    emu_ir_put(b, R_XPSR, nx);
}

static bool lower_mul(T *t, const I *d)
{
    B *const b = t->b;

    if (d->rd == R_PC || d->rn == R_PC || d->rm == R_PC) {
        return false;
    }
    switch (d->op) {
    case ARMV7M_OP_SMULBB:
    case ARMV7M_OP_SMULBT:
    case ARMV7M_OP_SMULTB:
    case ARMV7M_OP_SMULTT:
    case ARMV7M_OP_SMLABB:
    case ARMV7M_OP_SMLABT:
    case ARMV7M_OP_SMLATB:
    case ARMV7M_OP_SMLATT: {
        /* The suffix names Rn's half and then Rm's. */
        const bool acc = d->op >= ARMV7M_OP_SMLABB && d->op <= ARMV7M_OP_SMLATT;
        const uint32_t which =
            (uint32_t)d->op - (uint32_t)(acc ? ARMV7M_OP_SMLABB : ARMV7M_OP_SMULBB);
        const uint16_t p = OP(b, EMU_IR_MUL, half16(b, G(b, d->rn), (which & 2u) != 0u),
                              half16(b, G(b, d->rm), (which & 1u) != 0u));

        if (!acc) {
            wreg(t, d->rd, p); /* cannot overflow: 16 x 16 fits */
            return true;
        }
        if (d->ra >= 15u) {
            return false;
        }
        {
            const uint16_t a = G(b, d->ra);
            const uint16_t res = OP(b, EMU_IR_ADD, p, a);

            /* The accumulate can, and says so in Q rather than in V. */
            set_q(t, OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, p, res),
                        OP(b, EMU_IR_XOR, a, res)));
            wreg(t, d->rd, res);
        }
        return true;
    }
    case ARMV7M_OP_UDIV:
    case ARMV7M_OP_SDIV: {
        /*
         * The IR's divide has the host's corners and not the guest's:
         * it must not be given a zero divisor, nor INT_MIN / -1. ARM
         * defines both -- zero, and INT_MIN -- so the divisor is made 1
         * wherever the host would trap, and the quotient cleared where
         * the divisor was zero. Dividing INT_MIN by 1 is already the
         * answer for the other.
         *
         * With CCR.DIV_0_TRP set a zero divisor is a fault, which is the
         * interpreter's to raise; the bit moves the generation.
         */
        const bool sgn = d->op == ARMV7M_OP_SDIV;
        const emu_ir_op_t op = sgn ? EMU_IR_DIVS : EMU_IR_DIVU;
        uint16_t n;
        uint16_t m;
        uint16_t z;
        uint16_t bad;

        if ((t->c->ccr & (1u << 4)) != 0u || !emu_ir_can_lower(op, 0u)) {
            return false;
        }
        n = G(b, d->rn);
        m = G(b, d->rm);
        z = CC(b, EMU_IR_C_EQ, m, K(b, 0u));
        bad = z;
        if (sgn) {
            bad = OP(b, EMU_IR_OR, z,
                     OP(b, EMU_IR_AND, CC(b, EMU_IR_C_EQ, n, K(b, 0x80000000u)),
                        CC(b, EMU_IR_C_EQ, m, K(b, 0xFFFFFFFFu))));
        }
        /* bad ? 1 : m, then 0 where the divisor was zero. */
        m = OP(b, EMU_IR_OR,
               OP(b, EMU_IR_AND, m, OP(b, EMU_IR_SUB, bad, K(b, 1u))), bad);
        wreg(t, d->rd,
             OP(b, EMU_IR_AND, OP(b, op, n, m), OP(b, EMU_IR_SUB, z, K(b, 1u))));
        return true;
    }
    case ARMV7M_OP_MUL: {
        const uint16_t res =
            OP(b, EMU_IR_MUL, G(b, d->rn), G(b, d->rm));

        if (sets_flags(t, d)) {
            flags_nz(t, res);
        }
        wreg(t, d->rd, res);
        return true;
    }
    case ARMV7M_OP_MLA:
    case ARMV7M_OP_MLS: {
        const uint16_t p = OP(b, EMU_IR_MUL, G(b, d->rn), G(b, d->rm));

        if (d->ra >= 15u) {
            return false;
        }
        wreg(t, d->rd,
             OP(b, d->op == ARMV7M_OP_MLA ? EMU_IR_ADD : EMU_IR_SUB,
                G(b, d->ra), p));
        return true;
    }
    case ARMV7M_OP_UMULL:
    case ARMV7M_OP_SMULL:
    case ARMV7M_OP_UMLAL:
    case ARMV7M_OP_SMLAL: {
        const bool sgn = d->op == ARMV7M_OP_SMULL || d->op == ARMV7M_OP_SMLAL;
        const bool acc = d->op == ARMV7M_OP_UMLAL || d->op == ARMV7M_OP_SMLAL;
        const uint16_t n = G(b, d->rn);
        const uint16_t m = G(b, d->rm);
        uint16_t lo = OP(b, EMU_IR_MUL, n, m);
        uint16_t hi = OP(b, sgn ? EMU_IR_MULHS : EMU_IR_MULHU, n, m);

        if (d->ra >= 15u || d->rd == d->ra) {
            return false;
        }
        if (acc) {
            const uint16_t sum = OP(b, EMU_IR_ADD, lo, G(b, d->rd));

            hi = OP(b, EMU_IR_ADD, OP(b, EMU_IR_ADD, hi, G(b, d->ra)),
                    CC(b, EMU_IR_C_LTU, sum, lo));
            lo = sum;
        }
        wreg(t, d->rd, lo);
        wreg(t, d->ra, hi);
        return true;
    }
    default:
        return false;
    }
}

/* REV, REV16, REVSH and CLZ hold their operand twice. A Cortex-M55 refuses
 * sp and pc in the copy the others do not look at: the interpreter's. */
static bool copy_refused(const T *t)
{
    return t->len == 4u && armv7m_sp_or_pc(t->insn & 15u) && armv7m_is_v81(t->c);
}

static bool lower_misc(T *t, const I *d)
{
    B *const b = t->b;

    if (d->rd == R_PC) {
        return false;
    }
    switch (d->op) {
    case ARMV7M_OP_MOVW:
        wreg(t, d->rd, K(b, d->imm));
        return true;
    case ARMV7M_OP_MOVT:
        wreg(t, d->rd,
             OP(b, EMU_IR_OR, ANDK(b, G(b, d->rd), 0xFFFFu), K(b, d->imm << 16)));
        return true;
    case ARMV7M_OP_ADR: {
        const uint32_t base = (t->pc + 4u) & ~3u;

        wreg(t, d->rd, K(b, d->add ? base + d->imm : base - d->imm));
        return true;
    }
    case ARMV7M_OP_SXTB:
    case ARMV7M_OP_SXTH:
    case ARMV7M_OP_UXTB:
    case ARMV7M_OP_UXTH:
    case ARMV7M_OP_SXTAB:
    case ARMV7M_OP_SXTAH:
    case ARMV7M_OP_UXTAB:
    case ARMV7M_OP_UXTAH: {
        static const uint8_t k_ext[8] = {
            EMU_IR_SEXT8,  EMU_IR_SEXT16, EMU_IR_ZEXT8,  EMU_IR_ZEXT16,
            EMU_IR_SEXT8,  EMU_IR_SEXT16, EMU_IR_ZEXT8,  EMU_IR_ZEXT16,
        };
        const uint32_t which = (uint32_t)d->op - (uint32_t)ARMV7M_OP_SXTB;
        uint16_t v;

        if (d->rm == R_PC || d->rn == R_PC || which >= 12u) {
            return false;
        }
        v = G(b, d->rm);
        if (d->imm != 0u) {
            v = OP(b, EMU_IR_OR, SHR(b, v, d->imm), SHL(b, v, 32u - d->imm));
        }
        /* SXTB SXTH UXTB UXTH [SXTB16 UXTB16] SXTAB SXTAH UXTAB UXTAH */
        v = emu_ir_emit(b, (emu_ir_op_t)k_ext[(which < 4u) ? which : which - 2u],
                        0u, v, NOT, 0u, 0u);
        if (d->rn != ARMV7M_NOREG) {
            v = OP(b, EMU_IR_ADD, G(b, d->rn), v);
        }
        wreg(t, d->rd, v);
        return true;
    }
    case ARMV7M_OP_REV:
    case ARMV7M_OP_REV16:
    case ARMV7M_OP_REVSH: {
        uint16_t v;

        if (d->rm == R_PC || copy_refused(t)) {
            return false;
        }
        v = G(b, d->rm);
        if (d->op == ARMV7M_OP_REV) {
            v = OP(b, EMU_IR_OR,
                   OP(b, EMU_IR_OR, SHL(b, v, 24u),
                      SHL(b, ANDK(b, v, 0xFF00u), 8u)),
                   OP(b, EMU_IR_OR, ANDK(b, SHR(b, v, 8u), 0xFF00u),
                      SHR(b, v, 24u)));
        } else {
            v = OP(b, EMU_IR_OR, SHL(b, ANDK(b, v, 0x00FF00FFu), 8u),
                   ANDK(b, SHR(b, v, 8u), 0x00FF00FFu));
            if (d->op == ARMV7M_OP_REVSH) {
                v = emu_ir_emit(b, EMU_IR_SEXT16, 0u, v, NOT, 0u, 0u);
            }
        }
        wreg(t, d->rd, v);
        return true;
    }
    case ARMV7M_OP_CLZ:
        if (d->rm >= 15u || copy_refused(t) || !emu_ir_can_lower(EMU_IR_CLZ, 0u)) {
            return false;
        }
        wreg(t, d->rd, emu_ir_emit(b, EMU_IR_CLZ, 0u, G(b, d->rm), NOT, 0u, 0u));
        return true;
    case ARMV7M_OP_UBFX:
    case ARMV7M_OP_SBFX: {
        const uint32_t lsb = d->imm;
        const uint32_t width = d->imm2;
        uint16_t v;

        if (d->rn == R_PC || width == 0u || lsb + width > 32u) {
            return false;
        }
        v = G(b, d->rn);
        if (d->op == ARMV7M_OP_UBFX) {
            v = SHR(b, v, lsb);
            if (width < 32u) {
                v = ANDK(b, v, (1u << width) - 1u);
            }
        } else {
            v = SAR(b, SHL(b, v, 32u - lsb - width), 32u - width);
        }
        wreg(t, d->rd, v);
        return true;
    }
    case ARMV7M_OP_BFI:
    case ARMV7M_OP_BFC: {
        const uint32_t lsb = d->imm;
        const uint32_t width = d->imm2;
        const uint32_t mask =
            ((width >= 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u)) << lsb;
        uint16_t v;

        if (width == 0u || lsb + width > 32u) {
            return false;
        }
        v = ANDK(b, G(b, d->rd), ~mask);
        if (d->op == ARMV7M_OP_BFI) {
            if (d->rn == R_PC) {
                return false;
            }
            v = OP(b, EMU_IR_OR, v, ANDK(b, SHL(b, G(b, d->rn), lsb), mask));
        }
        wreg(t, d->rd, v);
        return true;
    }
    default:
        return false;
    }
}

/* The value at `addr`, if nothing the guest can do will ever change it. */
bool armv7m_ir_literal(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                          uint32_t *out)
{
    const emu_region_t *const r = emu_bus_find(c->bus, addr);

    if ((c->mpu_ctrl & 1u) != 0u || r == NULL ||
        r->kind != (uint8_t)EMU_MEM_ROM || (r->perm & EMU_PERM_W) != 0u ||
        addr + size > r->base + r->size || (addr & (size - 1u)) != 0u) {
        return false;
    }
#if ARMV8M_TZ_ANY
    if (!a7_window_whole(c, addr, size)) {
        return false; /* the Secure state's, and a fault each time */
    }
#endif
    return emu_bus_read(c->bus, addr, size, out) == EMU_FAULT_NONE;
}

/* LDR and STR and their byte and halfword forms, one access. */
static bool lower_ldst(T *t, const I *d)
{
    B *const b = t->b;
    const bool load = d->op <= ARMV7M_OP_LDRSH;
    const uint8_t spec = EMU_IR_MEM_AUX(d->size, d->sext);
    uint16_t addr;
    uint16_t wb = NOT;
    uint32_t disp = 0u;

    /*
     * LDR pc is a branch, and inside an IT block a conditional one to a
     * computed address, which nothing here emits. Anything else with the
     * pc as its destination is not ours either.
     */
    if (d->rd == R_PC &&
        (t->in_it || !load || d->size != 4u || !thread_mode(t))) {
        return false;
    }
    switch (d->addr) {
    case ARMV7M_ADDR_LITERAL: {
        const uint32_t base = (t->pc + 4u) & ~3u;
        const uint32_t at = d->add ? base + d->imm : base - d->imm;
        uint32_t v = 0u;

        /*
         * A literal in flash is a constant, and is lowered as one.
         *
         * "In flash" is the bus saying the region cannot be written, so
         * what is there now is what will be there for as long as the
         * block exists -- a fresh image flushes every block. And the MPU
         * must be off, since with it on the *permission* to read is
         * something a load checks each time; turning it on moves the
         * generation.
         *
         * This is most of a compiled function's loads from flash: every
         * address and every constant too wide for an immediate arrives
         * this way.
         */
        if (armv7m_ir_literal(t->c, at, d->size, &v)) {
            if (d->sext) {
                v = (d->size == 1u)   ? (uint32_t)(int32_t)(int8_t)v
                    : (d->size == 2u) ? (uint32_t)(int32_t)(int16_t)v
                                      : v;
            }
            if (d->rd == R_PC) {
                guard_fnc_return(t, K(b, v));
                exit_interwork(t, ARMV7M_ETM_INDIRECT, K(b, v));
            } else {
                wreg(t, d->rd, K(b, v));
            }
            return true;
        }
        addr = K(b, at);
        break;
    }
    case ARMV7M_ADDR_IMM: {
        const uint32_t off = d->add ? d->imm : (0u - d->imm);

        if (d->rn == R_PC || (d->wback && d->rn == d->rd)) {
            return false;
        }
        addr = G(b, d->rn);
        if (d->index) {
            disp = off;
        }
        if (d->wback) {
            wb = ADDK(b, addr, off);
        }
        break;
    }
    case ARMV7M_ADDR_REG:
        if (d->rn == R_PC || d->rm == R_PC) {
            return false;
        }
        addr = OP(b, EMU_IR_ADD, G(b, d->rn), SHL(b, G(b, d->rm), d->shift_n));
        break;
    default:
        return false;
    }

    if (load) {
        const uint16_t p = it_access(t);
        const uint16_t v =
            emu_ir_mem_if(b, EMU_IR_LOAD, spec, addr, NOT, disp, p);

        it_access_done(t);
        if (d->rd == R_PC) {
            guard_fnc_return(t, v);
        }
        if (wb != NOT) {
            wreg(t, d->rn, wb);
        }
        if (d->rd == R_PC) {
            exit_interwork(t, ARMV7M_ETM_INDIRECT, v);
        } else {
            wreg(t, d->rd, v);
        }
    } else {
        const uint16_t val = G(b, d->rd);
        const uint16_t p = it_access(t);

        (void)emu_ir_mem_if(b, EMU_IR_STORE, EMU_IR_MEM_AUX(d->size, 0u), addr,
                            val, disp, p);
        it_access_done(t);
        if (wb != NOT) {
            wreg(t, d->rn, wb);
        }
    }
    return true;
}

static bool lower_dual(T *t, const I *d)
{
    B *const b = t->b;
    const bool load = d->op == ARMV7M_OP_LDRD;
    const uint8_t spec = (uint8_t)(EMU_IR_MEM_AUX(4u, 0u) | A7_MEM_ALIGNED);
    const uint32_t off = d->add ? d->imm : (0u - d->imm);
    uint16_t addr;
    uint16_t acc;
    uint32_t disp;

    if (d->rd >= 15u || d->ra >= 15u) {
        return false;
    }
    if (d->addr == ARMV7M_ADDR_LITERAL) {
        const uint32_t base = (t->pc + 4u) & ~3u;

        if (d->wback || !d->index) {
            return false;
        }
        addr = K(b, base + off);
        disp = 0u;
    } else {
        if (d->rn == R_PC || (d->wback && (d->rn == d->rd || d->rn == d->ra))) {
            return false;
        }
        addr = G(b, d->rn);
        disp = d->index ? off : 0u;
    }
    /* The offset is a multiple of four, so the base decides alignment. */
    acc = aligned_base(t, addr);
    if (load) {
        const uint16_t p = it_access(t);
        const uint16_t v1 =
            emu_ir_mem_if(b, EMU_IR_LOAD, spec, acc, NOT, disp, p);
        const uint16_t v2 =
            emu_ir_mem_if(b, EMU_IR_LOAD, spec, acc, NOT, disp + 4u, p);

        it_access_done(t);
        if (d->wback) {
            wreg_aligned(t, d->rn, ADDK(b, addr, off)); /* imm8 x 4 */
        }
        wreg(t, d->rd, v1);
        wreg(t, d->ra, v2);
    } else {
        const uint16_t lo = G(b, d->rd);
        const uint16_t hi = G(b, d->ra);
        const uint16_t p = it_access(t);

        (void)emu_ir_mem_if(b, EMU_IR_STORE, spec, acc, lo, disp, p);
        (void)emu_ir_mem_if(b, EMU_IR_STORE, spec, acc, hi, disp + 4u, p);
        it_access_done(t);
        if (d->wback) {
            wreg_aligned(t, d->rn, ADDK(b, addr, off)); /* imm8 x 4 */
        }
    }
    return true;
}

/* The order of memory, for a core whose neighbour is another thread. */
static void fence(T *t)
{
#if ARMV7M_CORES_PARALLEL
    if (t->c->mp) {
        (void)emu_ir_emit(t->b, EMU_IR_HELPER, 0u, K(t->b, 0u), NOT,
                          A7_HELPER_FENCE, 0u);
    }
#else
    (void)t;
#endif
}

#if ARMV8M_ANY
/*
 * LDA, STL and their bytes and halfwords, not exclusive: a load or a
 * store that has to be aligned, with the fences that armv7m_mp.h gives
 * the interpreter's. Misaligned, the address is taken out of
 * the inlined window as aligned_base does it.
 */
static bool lower_ordered(T *t, const I *d)
{
    B *const b = t->b;
    const bool load = d->op == ARMV7M_OP_LDA || d->op == ARMV7M_OP_LDAB ||
                      d->op == ARMV7M_OP_LDAH;
    const uint8_t spec = (uint8_t)(EMU_IR_MEM_AUX(d->size, 0u) | A7_MEM_ALIGNED);
    uint16_t addr = G(b, d->rn);
    uint16_t p;

    if (b->has_fast && d->size > 1u) {
        addr = OP(b, EMU_IR_OR, addr,
                  ANDK(b, OP(b, EMU_IR_SUB, K(b, 0u),
                             ANDK(b, addr, d->size - 1u)),
                       0xF0000000u));
    }
    if (load) {
        uint16_t v;

        p = it_access(t);
        v = emu_ir_mem_if(b, EMU_IR_LOAD, spec, addr, NOT, 0u, p);
        it_access_done(t);
        if (!ARMV7M_HOST_ORDERED) {
            fence(t);
        }
        wreg(t, d->rd, v);
    } else {
        const uint16_t val = G(b, d->rd);

        if (!ARMV7M_HOST_ORDERED) {
            fence(t);
        }
        p = it_access(t);
        (void)emu_ir_mem_if(b, EMU_IR_STORE, spec, addr, val, 0u, p);
        it_access_done(t);
        fence(t);
    }
    return true;
}

/* An instruction that writes sp, or might: a store to be conservative. */
static bool writes_sp(const I *d)
{
    return d->rd == R_SP || (d->wback && d->rn == R_SP);
}
#endif

/*
 * LDM, STM, PUSH and POP, in the interpreter's order: every load into a
 * value first, then the base, then the registers -- so a fault part way
 * leaves the registers alone -- and the stores one at a time, with
 * whatever landed before a fault left where it landed.
 */
static bool lower_multi(T *t, const I *d)
{
    B *const b = t->b;
    const bool load = d->op == ARMV7M_OP_LDM || d->op == ARMV7M_OP_LDMDB ||
                      d->op == ARMV7M_OP_POP;
    const bool before = d->op == ARMV7M_OP_LDMDB || d->op == ARMV7M_OP_STMDB ||
                        d->op == ARMV7M_OP_PUSH;
    const uint8_t spec = (uint8_t)(EMU_IR_MEM_AUX(4u, 0u) | A7_MEM_ALIGNED);
    const uint32_t list = d->imm & 0xFFFFu;
    const uint32_t count = (uint32_t)__builtin_popcount(list);
    const uint32_t first = before ? (0u - 4u * count) : 0u;
    const uint32_t final = before ? (0u - 4u * count) : 4u * count;
    uint16_t vals[16];
    uint16_t base;
    uint16_t acc;
    uint32_t k = 0u;

    if (d->rn >= 15u || count == 0u || (list & (1u << 13)) != 0u) {
        return false;
    }
    /* POP {pc} under a condition is a conditional computed branch. */
    if ((list & (1u << 15)) != 0u && (t->in_it || !load || !thread_mode(t))) {
        return false;
    }
    /* A dozen loads and their writes: leave the helper the long lists
     * where IR room is short. */
    if (count > 9u && EMU_IR_MAX_INSNS < 1024u) {
        return false;
    }
    base = G(b, d->rn);
    acc = aligned_base(t, base);
    if (!load) {
        for (uint32_t i = 0u; i < 15u; i++) {
            if ((list & (1u << i)) != 0u) {
                vals[i] = G(b, i);
            }
        }
    }
    const uint16_t p = it_access(t);
    for (uint32_t i = 0u; i < 16u; i++) {
        if ((list & (1u << i)) == 0u) {
            continue;
        }
        if (load) {
            vals[i] = emu_ir_mem_if(b, EMU_IR_LOAD, spec, acc, NOT,
                                    first + 4u * k, p);
        } else {
            (void)emu_ir_mem_if(b, EMU_IR_STORE, spec, acc, vals[i],
                                first + 4u * k, p);
        }
        k++;
    }
    it_access_done(t);
    if (load && (list & (1u << 15)) != 0u) {
        guard_fnc_return(t, vals[15]);
    }
    if (d->wback) {
        wreg_aligned(t, d->rn, ADDK(b, base, final)); /* 4 x registers */
    }
    if (load) {
        for (uint32_t i = 0u; i < 15u; i++) {
            if ((list & (1u << i)) != 0u) {
                wreg(t, i, vals[i]);
            }
        }
        if ((list & (1u << 15)) != 0u) {
            exit_interwork(t, ARMV7M_ETM_INDIRECT, vals[15]);
        }
    }
    return true;
}

static bool lower_branch(T *t, const I *d)
{
    B *const b = t->b;

    switch (d->op) {
    case ARMV7M_OP_B:
        if (t->in_it) {
            /* Legal only as the last instruction of the block, where
             * ITSTATE is zero whichever way the condition goes. */
            if (!t->it_last) {
                return false;
            }
            tell(t, ARMV7M_ETM_DIRECT, either(t, t->cond, t->pc + 4u + d->imm));
            exit_if(t, t->cond, t->pc + 4u + d->imm);
            return true;
        }
        tell(t, ARMV7M_ETM_DIRECT, K(b, (t->pc + 4u + d->imm) | 1u));
        exit_const(t, t->pc + 4u + d->imm);
        return true;
    case ARMV7M_OP_BCC:
        if (t->in_it) {
            return false;
        }
        tell(t, ARMV7M_ETM_DIRECT,
             either(t, cond01(b, d->cond), t->pc + 4u + d->imm));
        exit_cond(t, d->cond, t->pc + 4u + d->imm);
        return true;
    case ARMV7M_OP_CBZ:
    case ARMV7M_OP_CBNZ:
        if (t->in_it || d->rn >= 8u) {
            return false;
        }
        tell(t, ARMV7M_ETM_DIRECT,
             either(t,
                    CC(b, (d->op == ARMV7M_OP_CBZ) ? EMU_IR_C_EQ : EMU_IR_C_NE,
                       G(b, d->rn), K(b, 0u)),
                    t->pc + 4u + d->imm));
        retire(t);
        (void)emu_ir_emit(b, EMU_IR_EXIT_IF,
                          (d->op == ARMV7M_OP_CBZ) ? EMU_IR_C_EQ : EMU_IR_C_NE,
                          G(b, d->rn), K(b, 0u), t->pc + 4u + d->imm, 0u);
        return true;
    case ARMV7M_OP_BL:
        if (t->in_it) {
            return false;
        }
        emu_ir_put(b, 14u, K(b, (t->pc + 4u) | 1u));
        tell(t, ARMV7M_ETM_CALL, K(b, (t->pc + 4u + d->imm) | 1u));
        exit_const(t, t->pc + 4u + d->imm);
        return true;
    case ARMV7M_OP_TBB:
    case ARMV7M_OP_TBH: {
        /*
         * A switch: load an entry, double it, add it to the pc. The
         * table is nearly always just after the instruction, in flash,
         * so the load takes the checked path -- and is still far
         * cheaper than the interpreter was, which is what a compiler's
         * every dense `switch` cost.
         */
        const bool half = d->op == ARMV7M_OP_TBH;
        uint16_t idx;
        uint16_t e;

        if (t->in_it || d->rm >= 15u || d->rn == 13u) {
            return false;
        }
        idx = G(b, d->rm);
        e = emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(half ? 2u : 1u, 0u),
                        OP(b, EMU_IR_ADD, rreg(t, d->rn),
                           half ? SHL(b, idx, 1u) : idx),
                        NOT, 0u, 0u);
        e = OP(b, EMU_IR_ADD, K(b, t->pc + 4u), SHL(b, e, 1u));
        tell(t, ARMV7M_ETM_INDIRECT, e);
        retire(t);
        (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, e, NOT, 0u, 0u);
        t->ends = true;
        return true;
    }
    case ARMV7M_OP_BX:
    case ARMV7M_OP_BLX: {
        uint16_t v;

        if (t->in_it || !thread_mode(t) || d->rm > 15u) {
            return false;
        }
        /* The target first: `blx lr` jumps to the old lr, not the new. */
        v = rreg(t, d->rm);
        if (d->op == ARMV7M_OP_BLX) {
            emu_ir_put(b, 14u, K(b, (t->pc + t->len) | 1u));
        } else {
            guard_fnc_return(t, v);
        }
        exit_interwork(t,
                       (d->op == ARMV7M_OP_BLX) ? ARMV7M_ETM_INDIRECT_CALL
                                                : ARMV7M_ETM_INDIRECT,
                       v);
        return true;
    }
    default:
        return false;
    }
}

/*
 * Lower one instruction to IR, or say it cannot be.
 *
 * **Returning false must leave nothing behind**: a lowering may have
 * emitted operands before reaching the field that tells it to decline,
 * and the caller rewinds the block to where the instruction began.
 */
static bool lower_native(T *t, const I *d)
{
    if (d->op >= ARMV7M_OP_VADD) {
        return armv7m_ir_fp(t);
    }
#if ARMV8M_ANY
    if ((t->ctx & ARMV8M_CTX_LIMIT) != 0u && writes_sp(d)) {
        return false; /* the interpreter knows the limit */
    }
#endif
    switch (d->op) {
    case ARMV7M_OP_AND:
    case ARMV7M_OP_BIC:
    case ARMV7M_OP_ORR:
    case ARMV7M_OP_ORN:
    case ARMV7M_OP_EOR:
    case ARMV7M_OP_ADD:
    case ARMV7M_OP_ADC:
    case ARMV7M_OP_SBC:
    case ARMV7M_OP_SUB:
    case ARMV7M_OP_RSB:
    case ARMV7M_OP_MOV:
    case ARMV7M_OP_MVN:
    case ARMV7M_OP_TST:
    case ARMV7M_OP_TEQ:
    case ARMV7M_OP_CMN:
    case ARMV7M_OP_CMP:
        return lower_dp(t, d);

    case ARMV7M_OP_LSL:
    case ARMV7M_OP_LSR:
    case ARMV7M_OP_ASR:
    case ARMV7M_OP_ROR:
    case ARMV7M_OP_RRX:
        return lower_shift(t, d);

    case ARMV7M_OP_MUL:
    case ARMV7M_OP_MLA:
    case ARMV7M_OP_MLS:
    case ARMV7M_OP_UMULL:
    case ARMV7M_OP_SMULL:
    case ARMV7M_OP_UMLAL:
    case ARMV7M_OP_SMLAL:
    case ARMV7M_OP_SMULBB:
    case ARMV7M_OP_SMULBT:
    case ARMV7M_OP_SMULTB:
    case ARMV7M_OP_SMULTT:
    case ARMV7M_OP_SMLABB:
    case ARMV7M_OP_SMLABT:
    case ARMV7M_OP_SMLATB:
    case ARMV7M_OP_SMLATT:
    case ARMV7M_OP_UDIV:
    case ARMV7M_OP_SDIV:
        return lower_mul(t, d);

    case ARMV7M_OP_MOVW:
    case ARMV7M_OP_MOVT:
    case ARMV7M_OP_ADR:
    case ARMV7M_OP_SXTB:
    case ARMV7M_OP_SXTH:
    case ARMV7M_OP_UXTB:
    case ARMV7M_OP_UXTH:
    case ARMV7M_OP_SXTAB:
    case ARMV7M_OP_SXTAH:
    case ARMV7M_OP_UXTAB:
    case ARMV7M_OP_UXTAH:
    case ARMV7M_OP_REV:
    case ARMV7M_OP_REV16:
    case ARMV7M_OP_REVSH:
    case ARMV7M_OP_CLZ:
    case ARMV7M_OP_UBFX:
    case ARMV7M_OP_SBFX:
    case ARMV7M_OP_BFI:
    case ARMV7M_OP_BFC:
        return lower_misc(t, d);

    case ARMV7M_OP_LDR:
    case ARMV7M_OP_LDRB:
    case ARMV7M_OP_LDRH:
    case ARMV7M_OP_LDRSB:
    case ARMV7M_OP_LDRSH:
    case ARMV7M_OP_STR:
    case ARMV7M_OP_STRB:
    case ARMV7M_OP_STRH:
        return lower_ldst(t, d);

    case ARMV7M_OP_LDRD:
    case ARMV7M_OP_STRD:
        return lower_dual(t, d);

    case ARMV7M_OP_LDM:
    case ARMV7M_OP_LDMDB:
    case ARMV7M_OP_STM:
    case ARMV7M_OP_STMDB:
    case ARMV7M_OP_PUSH:
    case ARMV7M_OP_POP:
        return lower_multi(t, d);

#if ARMV8M_ANY
    case ARMV7M_OP_LDA:
    case ARMV7M_OP_LDAB:
    case ARMV7M_OP_LDAH:
    case ARMV7M_OP_STL:
    case ARMV7M_OP_STLB:
    case ARMV7M_OP_STLH:
        return lower_ordered(t, d);

    case ARMV7M_OP_SG:
        /* A NOP, but for an IT block it closes: one that is a gate is not
         * in a block, the Non-secure state having no fetch there
         * (tz_fetch_probe). */
        return !armv7m_is_tz(t->c) || t->cond == NOT;
#endif

    case ARMV7M_OP_B:
    case ARMV7M_OP_BCC:
    case ARMV7M_OP_BL:
    case ARMV7M_OP_BX:
    case ARMV7M_OP_BLX:
    case ARMV7M_OP_CBZ:
    case ARMV7M_OP_CBNZ:
    case ARMV7M_OP_TBB:
    case ARMV7M_OP_TBH:
        return lower_branch(t, d);

    /* The hints do nothing here, as they do nothing in the interpreter. */
    case ARMV7M_OP_NOP:
    case ARMV7M_OP_YIELD:
    case ARMV7M_OP_SEV:
    case ARMV7M_OP_PLD:
    case ARMV7M_OP_PLI:
        return true;

    case ARMV7M_OP_DSB:
    case ARMV7M_OP_DMB:
        fence(t);
        return true;

    /*
     * ISB is where an interrupt the guest has just pended must be taken.
     *
     * The interpreter looks for one before every instruction; a block
     * looks only when it returns to the dispatcher, and a chained exit
     * does not even do that. So `str r1, [ICSR]; dsb; isb; add sp, #4`
     * ran the ADD first and the PendSV found the stack somewhere else --
     * two of the board's system tests, both about the alignment of the
     * frame, and nothing else in fifty-four.
     *
     * The architecture promises exactly this much and no more: the
     * instruction after a write that pends an exception may or may not
     * run first, and the one after an ISB will not. So the block ends
     * here, through the dispatcher: the target is given as a value
     * rather than a constant precisely so that the exit cannot be
     * chained past the check.
     */
    case ARMV7M_OP_ISB:
        if (t->in_it) {
            return false;
        }
        tell(t, ARMV7M_ETM_ISB, K(t->b, t->pc + t->len));
#if ARMV7M_CORES_PARALLEL
        if (t->c->mp) {
            (void)emu_ir_emit(t->b, EMU_IR_HELPER, 0u, K(t->b, 0u), NOT,
                              A7_HELPER_ISB, 0u);
        }
#endif
        retire(t);
        (void)emu_ir_emit(t->b, EMU_IR_EXIT, 0u, K(t->b, t->pc + t->len), NOT,
                          0u, 0u);
        t->ends = true;
        return true;

    default:
        return false;
    }
}

/*
 * Must the block end in front of this instruction?
 *
 * These are the ones that can change what a block assumes, or that the
 * architecture defines as an exception. **Declining them is a design
 * decision, not a gap**: it makes the interpreter fallback the single
 * place the masks, CONTROL and the MPU can be written from, which is
 * where the context and generation are re-derived.
 */
static bool must_decline(const I *d)
{
    switch (d->op) {
    case ARMV7M_OP_UNDEF:
    case ARMV7M_OP_UNPRED:
    case ARMV7M_OP_NOCP:
    case ARMV7M_OP_SVC:
    case ARMV7M_OP_BKPT:
    case ARMV7M_OP_UDF:
    case ARMV7M_OP_CPSIE:
    case ARMV7M_OP_CPSID:
    case ARMV7M_OP_MSR:
    case ARMV7M_OP_MRS:
    case ARMV7M_OP_WFI:
    case ARMV7M_OP_WFE:
    case ARMV7M_OP_IT:
        return true;
    default:
        return false;
    }
}

/*
 * After the interpreter has run this instruction, is the next one
 * certainly the next address?
 *
 * **The default is no.** An instruction that may write the pc ends the
 * block and the pc is read back; saying yes for one that could branch
 * would run the instructions after it as though it had not. So the list
 * is of what is known to fall through, and anything nobody has thought
 * about leaves through the dispatcher -- slower, and right.
 */
static bool helper_falls_through(const I *d)
{
    const uint32_t op = d->op;

    /*
     * A writeback to the pc is a branch whatever the destination is.
     * LDRD, STRD, VLDM and VSTM with Rn = 15 and W set are UNPREDICTABLE,
     * and the interpreter writes the address into r15 -- so the block
     * carried on past `ldrd r10, r4, [pc, #248]!` as though it had not
     * branched, where the interpreter ran from 0x...fc. fuzz-armv7m-jit.
     */
    if (d->wback && d->rn == R_PC) {
        return false;
    }
    if (op >= ARMV7M_OP_VADD) {
        /* The FPU, except a move into a core register named as the pc. */
        const bool to_core =
            (op == ARMV7M_OP_VMOV_CORE || op == ARMV7M_OP_VMOV_CORE2 ||
             op == ARMV7M_OP_VMOV_SCALAR) &&
            d->imm != 0u;

        return !(to_core && (d->rd == R_PC || d->ra == R_PC));
    }
    switch (op) {
    case ARMV7M_OP_CLREX:
    case ARMV7M_OP_TST:
    case ARMV7M_OP_TEQ:
    case ARMV7M_OP_CMN:
    case ARMV7M_OP_CMP:
        return true;
    case ARMV7M_OP_STR:
    case ARMV7M_OP_STRB:
    case ARMV7M_OP_STRH:
    case ARMV7M_OP_STRT:
    case ARMV7M_OP_STRBT:
    case ARMV7M_OP_STRHT:
    case ARMV7M_OP_STRD:
    case ARMV7M_OP_STM:
    case ARMV7M_OP_STMDB:
    case ARMV7M_OP_PUSH:
        return true;
    case ARMV7M_OP_LDM:
    case ARMV7M_OP_LDMDB:
    case ARMV7M_OP_POP:
        return (d->imm & 0x8000u) == 0u;
    default:
        break;
    }
    /* Data processing, multiplies, saturation, bit fields, extension,
     * and the loads: wherever the destination is not the pc. */
    if ((op >= ARMV7M_OP_AND && op <= ARMV7M_OP_PARALLEL) ||
        (op >= ARMV7M_OP_LDR && op <= ARMV7M_OP_STREXH)) {
        return d->rd != R_PC && d->ra != R_PC;
    }
    return false;
}

/* The interpreter, for this instruction, from inside the block. */
static void lower_helper(T *t, const I *d)
{
    B *const b = t->b;

    (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, K(b, t->insn), K(b, t->pc),
                      (d->op >= ARMV7M_OP_VADD) ? A7_HELPER_STEP_CTX : A7_HELPER_STEP,
                      0u);
    if (!helper_falls_through(d)) {
        retire(t);
        (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, G(b, R_PC), NOT, 0u, 0u);
        t->ends = true;
    }
}

static bool fetch(const armv7m_cpu_t *c, uint32_t pc, uint16_t *w0,
                  uint16_t *w1, uint32_t *len)
{
    *w1 = 0u;
    if (!armv7m_fetch_probe(c, pc, w0)) {
        return false;
    }
    *len = armv7m_insn_len(*w0);
    return *len == 2u || armv7m_fetch_probe(c, pc + 2u, w1);
}

static void set_pc(B *b, uint32_t pc)
{
    (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, NOT, NOT, pc, 0u);
}

/*
 * An IT block, whole.
 *
 * Every member is lowered with its writes made conditional, so the
 * result is straight-line code and ITSTATE never has to exist at run
 * time: a register or flag write cannot fault, call out or be
 * interrupted, so nothing can observe it, and at the far end it is zero
 * either way.
 *
 * Loads and stores are the exception, and are predicated rather than
 * selected: the access is skipped outright when the condition fails, and
 * xPSR holds the member's ITSTATE while it runs, so a fault stacks it
 * (it_access). That was 6.4% of Dhrystone interpreted, from 25 blocks
 * a compiler wrote with a `strbeq` or an `ldrls` in them.
 *
 * What is still declined is a computed branch -- LDR pc, POP {pc}, BX --
 * and anything that is not lowered outside a block either. Then the
 * whole block is given back: the IT instruction is declined and the
 * interpreter runs all of it. Half an IT block lowered is not an option,
 * because the other half would begin inside one.
 *
 * Returns the instructions folded in, counting the IT itself, or 0.
 */
static uint32_t lower_it(T *t, const I *it, uint32_t *next_pc, bool *ends)
{
    B *const b = t->b;
    const uint32_t mark = b->count;
    const uint32_t mark_temp = b->next_temp;
    uint32_t state = ((uint32_t)it->cond << 4) | (it->imm & 15u);
    uint32_t cur = t->pc + 2u;
    uint32_t n = 0u;

    /* Members: four less the position of the lowest set mask bit. */
    for (uint32_t low = 0u; low < 4u; low++) {
        if ((it->imm >> low) & 1u) {
            n = 4u - low;
            break;
        }
    }
    if (n == 0u) {
        return 0u;
    }

    (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
    set_pc(b, cur);
    for (uint32_t i = 0u; i < n; i++) {
        uint16_t w0;
        uint16_t w1;
        uint32_t len;
        I d;
        T m = *t;

        if (!fetch(t->c, cur, &w0, &w1, &len)) {
            goto give_back;
        }
#if ARMV81M_ANY
        bool fp81 = false; /* ARMv8.1-M's floating point, which decode has not */

        if (len == 4u && armv7m_is_v81(t->c)) {
            fp81 = armv81m_claims(w0, w1) && (w0 & 0xEC00u) == 0xEC00u;
            if (armv81m_not_in_it(w0, w1) || (!fp81 && armv81m_claims(w0, w1))) {
                goto give_back;
            }
        }
#endif
        decode(t->c, w0, w1, &d);
        m.pc = cur;
        m.len = len;
        m.insn = (uint32_t)w0 | ((uint32_t)w1 << 16);
        m.in_it = true;
        m.it_last = (i + 1u == n);
        m.cond = cond01(b, state >> 4);
        m.cmask = NOT;
        m.itstate = state;
        m.it_xpsr = NOT; /* read at the access: see it_access */
        m.ends = false;
        m.counted = false;
#if ARMV81M_ANY
        const bool ok = fp81 ? armv81m_ir_lower(&m)
                             : !must_decline(&d) && lower_native(&m, &d);
#else
        const bool ok = !must_decline(&d) && lower_native(&m, &d);
#endif

        if (!ok ||
            m.ends || untold(&m)) {
            goto give_back;
        }
        cur += len;
        if (!m.counted) {
            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
        }
        set_pc(b, cur);
        /* ITAdvance. */
        state = ((state & 7u) == 0u) ? 0u
                                     : ((state & 0xE0u) | ((state << 1) & 0x1Fu));
    }
    if (b->overflow) {
        goto give_back;
    }
    g_stats.native += 1u + n;
    *next_pc = cur;
    *ends = false;
    return 1u + n;

give_back:
    b->count = mark;
    b->next_temp = mark_temp;
    return 0u;
}

#if ARMV81M_ANY
/*
 * A VPT block, all of it: see armv81m_ir.c. Returns how many instructions, the one
 * that opens it counted, or 0, and then nothing of it is left here.
 */
static uint32_t lower_vpt(T *t, uint32_t *next_pc)
{
    B *const b = t->b;
    const uint32_t mark = b->count;
    const uint32_t mark_temp = b->next_temp;
    const uint32_t masks = armv81m_ir_opens(t);
    uint32_t cur = t->pc;
    uint32_t n = 1u;
    T m = *t;
    uint32_t insn[5];

    if (masks == 0u) {
        return 0u;
    }
    for (uint32_t rest = masks; rest != 0u; rest = (rest << 1) & 15u) {
        uint16_t w0;
        uint16_t w1;
        uint32_t len;

        if (!fetch(t->c, t->pc + 4u * n, &w0, &w1, &len) || len != 4u) {
            return 0u;
        }
        insn[n] = (uint32_t)w0 | ((uint32_t)w1 << 16);
        if (!armv81m_ir_member(insn[n])) {
            return 0u;
        }
        n++;
    }
    armv81m_ir_open(&m);
    for (uint32_t i = 0u;;) {
        if (m.called) {
            g_stats.helper++;
            g_stats.helper_by_op[armv81m_ir_stat(m.insn)]++;
        } else {
            g_stats.native++;
        }
        cur += 4u;
        (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
        set_pc(b, cur);
        if (++i == n) {
            break;
        }
        m.pc = cur;
        m.insn = insn[i];
        m.called = false;
        (void)armv81m_ir_lower(&m);
    }
    if (b->overflow) {
        b->count = mark;
        b->next_temp = mark_temp;
        return 0u;
    }
    *next_pc = cur;
    return n;
}
#endif

/* Remember that translated code came from memory the guest can write. */
static void smc_mark(armv7m_cpu_t *c, uint32_t lo, uint32_t hi)
{
    const emu_region_t *const r = emu_bus_find(c->bus, lo);
    const uint32_t window = 32u * 4096u *
                            (uint32_t)(sizeof(c->smc_bits) / sizeof(c->smc_bits[0]));

    if (r == NULL || (r->perm & EMU_PERM_W) == 0u) {
        return; /* flash: nothing can change it underneath a block */
    }
#if ARMV7M_CORE_COUNT > 1
    if (c->mp) {
        armv7m_mp_mark(c, lo, hi); /* the other core's stores as well */
        return;
    }
#endif
    lo &= ~0xFFFu;
    hi = (hi + 0xFFFu) & ~0xFFFu;
    c->smc_watch = 1u;
    if (c->smc_span == 0u) {
        c->smc_base = lo & ~(window - 1u);
        c->smc_lo = lo;
        c->smc_span = hi - lo;
        c->smc_wide = false;
        memset(c->smc_bits, 0, sizeof(c->smc_bits));
    } else {
        const uint32_t old_hi = c->smc_lo + c->smc_span;
        const uint32_t new_lo = (lo < c->smc_lo) ? lo : c->smc_lo;
        const uint32_t new_hi = (hi > old_hi) ? hi : old_hi;

        c->smc_lo = new_lo;
        c->smc_span = new_hi - new_lo;
    }
    if (c->smc_lo < c->smc_base || c->smc_lo + c->smc_span > c->smc_base + window) {
        c->smc_wide = true;
        return;
    }
    for (uint32_t a = lo; a < hi; a += 4096u) {
        const uint32_t page = (a - c->smc_base) >> 12;

        c->smc_bits[page >> 5] |= 1u << (page & 31u);
    }
}

uint32_t armv7m_ir_translate(emu_cpu_t *cpu, uint32_t pc, emu_ir_block_t *b)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    const uint32_t ctx = (uint32_t)c->jit_ctx;
    uint32_t cur = pc;
    uint32_t count = 0u;
    uint16_t tail = NOT; /* T::tail's */
    uint16_t bytes = NOT;

    emu_ir_reset(b);
    b->start_pc = pc;
    b->has_fast = a7_fast_mem(c, &b->fast);
    /* Under exactly the RAM window's conditions, and once armed. */
    b->rom_plain = b->has_fast &&
                   emu_ir_rom_window(c->bus, ARMV7M_GUEST_FLASH_BASE, &b->rom);
    b->has_pt = b->has_fast && c->pt_armed &&
                emu_ir_pt_window(c->bus, &b->pt);
#if ARMV8M_TZ_ANY
    b->rom_plain = b->rom_plain && a7_window_whole(c, b->rom.base, b->rom.size);
    b->has_pt = b->has_pt && a7_window_whole(c, b->pt.base, b->pt.size);
#endif
    b->has_rom = b->rom_plain && c->rom_armed;

    /*
     * No block for a core that is not in Thumb state, or is part way
     * through an IT block; and none at an exception-return address,
     * which is not an address.
     */
    if ((ctx & ARMV7M_CTX_T) == 0u || (ctx & ARMV7M_CTX_IT) != 0u ||
        ((ctx & ARMV7M_CTX_HANDLER) != 0u && armv7m_is_exc_return(c, pc))) {
        return 0u;
    }

    while (count < A7_MAX_BLOCK_INSNS && !b->overflow &&
           b->count + A7_IR_HEADROOM <= EMU_IR_MAX_INSNS &&
           b->next_temp + A7_TEMP_HEADROOM <= EMU_IR_MAX_TEMPS) {
        uint16_t w0;
        uint16_t w1;
        uint32_t len;
        I d;
        T t;

        /*
         * Before a pc a block already begins at, or did: exit to it, which
         * chains, rather than translate a second copy of the code there
         * (emu_jit_entry_known).
         */
        if (count != 0u && emu_jit_entry_known(cur)) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, NOT, NOT, cur, 0u);
            break;
        }
        if (!fetch(c, cur, &w0, &w1, &len)) {
            break;
        }

        memset(&t, 0, sizeof(t));
        t.b = b;
        t.c = c;
        t.pc = cur;
        t.len = len;
        t.insn = (uint32_t)w0 | ((uint32_t)w1 << 16);
        t.ctx = ctx;
        t.cond = NOT;
        t.cmask = NOT;
        t.tail = &tail;
        t.bytes = &bytes;
        t.p0 = NOT;

#if ARMV81M_ANY
        if (len == 4u && armv7m_is_v81(c) && armv81m_claims(w0, w1)) {
            if (count + A7_MAX_GROUP > A7_MAX_BLOCK_INSNS && armv81m_ir_opens(&t) != 0u) {
                break;
            }

            const uint32_t n = lower_vpt(&t, &cur);

            if (n != 0u) {
                count += n;
                continue;
            }
            const uint32_t mark = b->count;
            const uint32_t mark_temp = b->next_temp;
            const bool lowered = armv81m_ir_lower(&t);

            if (untold(&t)) { /* a loop's end that is not one of those that tell */
                b->count = mark;
                b->next_temp = mark_temp;
                g_stats.declined++;
                break;
            }
            if (lowered) {
                if (t.called) {
                    g_stats.helper++;
                    g_stats.helper_by_op[armv81m_ir_stat(t.insn)]++;
                } else {
                    g_stats.native++;
                }
            } else {
                b->count = mark;
                b->next_temp = mark_temp;
                t.ends = false;
                t.counted = false;
                tail = NOT;
                bytes = NOT;
                (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, K(b, t.insn),
                                  K(b, t.pc), A7_HELPER_STEP_CTX, 0u);
                g_stats.helper++;
                g_stats.helper_by_op[armv81m_ir_stat(t.insn)]++;
            }
            goto lowered;
        }
#endif
        tail = NOT;
        bytes = NOT;
        decode(c, w0, w1, &d);
        if (d.op == ARMV7M_OP_IT) {
            bool ends = false;
            uint32_t next = cur;

            if (count + A7_MAX_GROUP > A7_MAX_BLOCK_INSNS) {
                break;
            }

            const uint32_t n = lower_it(&t, &d, &next, &ends);

            if (n == 0u) {
                g_stats.declined++;
                g_stats.declined_by_op[d.op]++;
                break;
            }
            count += n;
            cur = next;
            continue;
        }
        if (must_decline(&d)) {
            g_stats.declined++;
            g_stats.declined_by_op[d.op]++;
            break;
        }

        {
            const uint32_t mark = b->count;
            const uint32_t mark_temp = b->next_temp;

            if (lower_native(&t, &d)) {
                g_stats.native++;
            } else {
                /* Whatever the attempt emitted, discard: a half-lowered
                 * instruction does not fail, it computes something else. */
                b->count = mark;
                b->next_temp = mark_temp;
                t.ends = false;
                t.counted = false;
                t.told = false;
                lower_helper(&t, &d);
                g_stats.helper++;
                g_stats.helper_by_op[d.op]++;
            }
            if (untold(&t)) {
                b->count = mark;
                b->next_temp = mark_temp;
                g_stats.declined++;
                g_stats.declined_by_op[d.op]++;
                break;
            }
        }

#if ARMV81M_ANY
lowered:
#endif
        cur += len;
        count++;
        if (!t.counted) {
            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
        }
        if (t.ends) {
            break;
        }
        /*
         * pc after every instruction, so that a fault, an interrupt or
         * the interpreter picking up where the block stopped sees the
         * right address -- and so that the *next* instruction's fault
         * records its own.
         */
        set_pc(b, cur);
    }

    if (b->overflow || count == 0u) {
        return 0u;
    }
    b->guest_insns = count;
    smc_mark(c, pc, cur);
    return count;
}

/* ------------------------------------------------------------------ */
/* What the host's jit.c needs from this frontend                      */
/* ------------------------------------------------------------------ */

/*
 * An interrupt, between blocks -- the same test the interpreter makes
 * between instructions, through the same functions.
 *
 * **Not at an exception-return address.** The interpreter recognises
 * EXC_RETURN before it looks for a pending exception, and this has to
 * agree: taking one here would stack 0xFFFFFFF9 as a return address.
 * The dispatcher finds no block there, the interpreter performs the
 * return, and its own loop takes whatever is pending afterwards.
 */
static bool a7_take_irq(emu_cpu_t *cpu)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    bool preempts = false;
    uint32_t exc;

#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions) && armv7m_has_tu(c)) {
        if (c->dbg.each) {
            return false; /* an entry is a step, and armv7m_dbg_run's */
        }
        armv7m_tu_between(c); /* one of the last block's, or one that comes now */
    }
#endif
    if (armv7m_handler_mode(c) && armv7m_is_exc_return(c, c->r[R_PC])) {
        return false; /* and irq_maybe stays set: the interpreter is next */
    }
    /* Cleared before the look, not after: a line raised by a host
     * interrupt during it must not be lost to the clear. */
    c->irq_maybe = false;
    armv7m_fence_all(c); /* and another core's, armv7m_mp.c's post() */
    exc = armv7m_pending_exc(c, &preempts);
    if (!preempts) {
        return false;
    }
    armv7m_flags_pack(c); /* entry stacks xPSR */
    (void)armv7m_take(c, exc, c->r[R_PC]);
    armv7m_flags_unpack(c);
    c->jit_ctx = armv7m_jit_ctx(c);
    c->irq_maybe = true;
    return true;
}

/*
 * Time, at chain granularity. The interpreter ticks SysTick once per
 * instruction; a chain reports how many it retired when it returns to
 * the dispatcher -- at its limit, or at a check past the loop cap with
 * the interrupt flag up -- and they are applied here. The cost is
 * latency -- the interrupt arrives at the end of the chain that passed
 * zero -- and two things a guest can see: SYST_CVR read in a chain is
 * the value as of its dispatch, and a reload the count crosses takes
 * RVR as it is when the count is applied, so an RVR written within a
 * chain of a CVR write is the period that follows it (the nvic guest
 * waits for CVR to move before changing RVR for that reason).
 *
 * **Counting down by n is the whole of it unless the counter reaches
 * zero**, and it nearly never does: a block is a few dozen instructions
 * and a tick period is thousands. So that case is one subtraction, and
 * only a block that crosses zero is walked an instruction at a time --
 * which keeps the reload, the count flag and a period shorter than a
 * block exactly as the interpreter has them.
 *
 * Walking every block that way was 16% of all host instructions on
 * CoreMark: a loop per block, to decrement a number.
 */
/*
 * How many more instructions may retire before a7_count's SysTick fires:
 * the outer limit of the loop cap's check (emu_jit_ops_t::count_horizon).
 * The counter fires on reaching zero, one instruction a step; at zero it
 * reloads first. Disabled, it fires never. A write to its registers sets
 * the interrupt flag (scs_write), which ends a chain at its next check,
 * so a deadline moved mid-block is read again; and the horizon is held
 * to the interpreter's count to the tick (test_systick_horizon).
 */
static uint32_t systick_fires(uint32_t ctrl, uint32_t value, uint32_t reload)
{
    if ((ctrl & 1u) == 0u) {
        return UINT32_MAX;
    }
    const uint32_t v = value & ARMV7M_SYSTICK_COUNT;

    return (v != 0u) ? v : reload + 1u;
}

static uint32_t a7_count_horizon(emu_cpu_t *cpu)
{
    const armv7m_cpu_t *const c = (const armv7m_cpu_t *)cpu;
    const uint32_t n =
        systick_fires(c->systick_ctrl, c->systick_value, c->systick_reload);

#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) { /* and the other state's, which counts as well */
        const uint32_t o = systick_fires(c->o.systick_ctrl, c->o.systick_value,
                                         c->o.systick_reload);

        return (o < n) ? o : n;
    }
#endif
    return n;
}

static void a7_count(emu_cpu_t *cpu, uint32_t n)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;

    c->retired += n;
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c) && (c->o.systick_ctrl & 1u) != 0u) {
        if ((c->o.systick_value & ARMV7M_SYSTICK_COUNT) <= n) {
            for (uint32_t i = 0u; i < n; i++) {
                tz_systick_tick(c, 1u);
            }
            return;
        }
        c->o.systick_value -= n;
    }
#endif
    if ((c->systick_ctrl & 1u) == 0u) {
        return;
    }
    if ((c->systick_value & ARMV7M_SYSTICK_COUNT) > n) {
        c->systick_value -= n; /* ARMV7M_SYSTICK_ON stays */
        return;
    }
    for (uint32_t i = 0u; i < n; i++) {
        armv7m_systick_tick(c, 1u);
    }
}

/*
 * The interpreter, as the framework's fallback. It reads and writes the
 * flags in xPSR, so they are packed on the way in; a7_after_interp,
 * which the framework calls once the batch is done, unpacks them again.
 */
static emu_run_reason_t a7_interp_run(emu_cpu_t *cpu, uint32_t budget,
                                      uint32_t *retired)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;

    armv7m_flags_pack(c);
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.traced)) {
        armv7m_etm_reached(c, c->r[R_PC]); /* by the blocks before it */
    }
#endif
    return armv7m_run(c, budget, retired);
}

static const emu_backend_t a7_interp_for_jit = {
    .name = "interp",
    .run = a7_interp_run,
};

#if ARMV7M_UNITS
/*
 * Blocks are next, perhaps. They count themselves when they end, so the time
 * is not to be had inside of one; none runs while a unit has to see more than
 * they tell; and the ETM is to hear of them.
 */
static void a7_units(armv7m_cpu_t *c)
{
    c->tu.mode = ARMV7M_TU_LOOSE;
    c->jit_blocked = c->tu.aside;
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.traced)) {
        armv7m_etm_resume(c);
    }
#endif
}
#endif

/* The interpreter ran: whatever it changed, the key and the flags follow. */
static void a7_after_interp(emu_cpu_t *cpu)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;

    armv7m_flags_unpack(c);
    c->jit_ctx = armv7m_jit_ctx(c);
    c->irq_maybe = true;
#if ARMV7M_UNITS
    a7_units(c);
#endif
}

static void a7_bind(emu_cpu_t *cpu, emu_jit_hot_t *out)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;

    /*
     * Arm the image window, once, between slices -- nothing translated is
     * running, so the flush is safe -- as RV32 does; see
     * EMU_JIT_ROM_ARM_AT.
     */
    if (EMU_UNLIKELY(!c->rom_armed) && c->rom_reads >= EMU_JIT_ROM_ARM_AT) {
        c->rom_armed = true;
        emu_jit_flush();
    }
    /*
     * And the peripheral window, by RV32's rule (EMU_JIT_PT_ARM_AT): the
     * bus counts the accesses blocks leave to the helper. Only a backend
     * that inlines the window reads has_pt -- Thumb-2 -- so on x86-64
     * this costs one flush and changes nothing translated.
     */
    if (EMU_UNLIKELY(!c->pt_armed) && c->bus != NULL &&
        c->bus->pt_accesses >= EMU_JIT_PT_ARM_AT) {
        c->pt_armed = true;
        emu_jit_flush();
    }

    armv7m_flags_unpack(c);
    c->jit_ctx = armv7m_jit_ctx(c);
    c->irq_maybe = true;
    out->irq_pending = &c->irq_maybe;
    out->charged = &c->ir_charged;
    out->pc = &c->r[R_PC];
    out->state = (const uint8_t *)&c->state;
    out->generation = &ARMV7M_CODE_GEN(c);
    out->context = &c->jit_ctx;
#if ARMV7M_UNITS
    a7_units(c);
    out->blocked = &c->jit_blocked;
#endif
}

const emu_ir_frontend_t armv7m_ir_frontend = {
    .name = "armv7m",
    .translate = armv7m_ir_translate,
    .target = &armv7m_ir_target,
    .bind = a7_bind,
    .interp = &a7_interp_for_jit,
    .is_idle = NULL,
    .wake = NULL,
    .take_irq = a7_take_irq,
    .irq_not_retired = true, /* as armv7m_run: an entry retires nothing */
    /* Nor a fault, and one that faults again locks up: see the field. */
    .fault_not_charged = true,
    .count = a7_count,
    .after_interp = a7_after_interp,
    .code_bytes = EMU_HOST_JIT_CODE_BYTES,
    /* r0-r15 and xPSR. */
    .diff_state_bytes = (uint32_t)offsetof(armv7m_cpu_t, xpsr) + 4u,
    .diff_words = {(uint32_t)offsetof(armv7m_cpu_t, jit_nzcv),
                   (uint32_t)offsetof(armv7m_cpu_t, jit_ctx)},
};

#endif /* EMU_HAVE_JIT */
