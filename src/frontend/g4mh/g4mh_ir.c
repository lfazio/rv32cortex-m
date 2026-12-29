/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_ir.c - RH850 G4MH to IR.
 *
 * The frontend half of frontend -> IR -> optimisation -> backend. It
 * knows the guest and nothing about any host: no register names, no
 * encodings, no calling convention. Everything it emits goes through
 * emu_ir.h, and what happens to it afterwards -- compiled by
 * src/backend/<host>/jit.c or evaluated by that host's interp.c -- is
 * not this file's business.
 *
 * What that buys, concretely, over the direct translator it replaces:
 * the hand-written one materialised the four PSW flags after *every*
 * arithmetic instruction, because it could not see whether anything
 * would read them. Here the flags are a separate EMU_IR_SETF and the
 * shared optimiser deletes the ones nothing reads. On this guest that is
 * the single largest saving available, since G4MH sets flags on almost
 * everything and x86-64 needs a seto/lahf pair plus masking to
 * materialise them.
 *
 * On flag masks
 * -------------
 * G4MH's arithmetic and logical instructions do *not* define the same
 * set, and the difference is easy to miss because both "set the flags":
 *
 *   ADD/SUB/CMP   Z, S, OV, CY
 *   OR/XOR/AND    Z, S, OV(=0)      -- CY is left exactly as it was
 *
 * Declaring CY as defined by a logical operation would let the optimiser
 * delete an earlier definition of CY that a later conditional still
 * reads, which is a wrong branch rather than a wrong value. The masks
 * below are therefore per-instruction, not per-category.
 */

#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_backend.h"
#include "g4mh/g4mh_decode.h"

#include "emu/emu_ir.h"
#include "g4mh/g4mh_intc.h"

#include <stddef.h>

/*
 * Guest instructions folded into one block. The same 64 the direct
 * translator used: interrupts are delivered between blocks, so this is
 * an interrupt-latency bound as much as a code-size one.
 */
#define G4MH_IR_MAX_BLOCK_INSNS 64u

/*
 * Code cache on a host. Generous where the framework's microcontroller
 * default is not: on a target those bytes are the guest's, but here
 * constant retranslation is what would mask a translator bug behind a
 * fresh translation.
 */
#define G4MH_JIT_CODE_BYTES EMU_HOST_JIT_CODE_BYTES

/*
 * G4MH's sixteen branch conditions onto the IR's ten.
 *
 * At file scope because both the branches and CMOV select on it, and a
 * second copy is a second thing to get wrong. **The table is indexed by
 * the architecture's encoding, so a hole must be a hole**: 0xFF marks
 * what has no IR spelling -- BSA alone now, the saturation flag, which
 * the IR does not have -- and is tested before use, because mapping an
 * unrepresentable condition onto a near neighbour is a silently wrong
 * branch. BV, BN, BNV and BP declined until the IR named the sign and
 * the overflow alone (EMU_IR_C_MI/PL/VS/VC): BN and BP were 16,414 of
 * the 29,522 instructions CoreMark still interpreted under the JIT.
 */
static const uint8_t k_g4mh_cond[16] = {
            EMU_IR_C_VS, /* 0 BV   overflow                       */
            EMU_IR_C_LTU, /* 1 BL   carry set                        */
            EMU_IR_C_EQ, /* 2 BE   zero                             */
            EMU_IR_C_LEU, /* 3 BNH  carry or zero                    */
            EMU_IR_C_MI, /* 4 BN   negative                       */
            EMU_IR_C_ALWAYS, /* 5 BR   unconditional                */
            EMU_IR_C_LT, /* 6 BLT  signed less                      */
            EMU_IR_C_LE, /* 7 BLE  signed less or equal             */
            EMU_IR_C_VC, /* 8 BNV  no overflow                    */
            EMU_IR_C_GEU, /* 9 BNL  carry clear                      */
            EMU_IR_C_NE, /* A BNE  not zero                         */
            EMU_IR_C_GTU, /* B BH   higher                           */
            EMU_IR_C_PL, /* C BP   positive                       */
            0xFFu, /* D BSA  saturated     -- no IR spelling  */
            EMU_IR_C_GE, /* E BGE  signed greater or equal          */
            EMU_IR_C_GT /* F BGT  signed greater                   */
        };

/* Flags each group defines; see the note above. */
#define F_ARITH (EMU_IR_F_Z | EMU_IR_F_S | EMU_IR_F_V | EMU_IR_F_C)
#define F_LOGIC (EMU_IR_F_Z | EMU_IR_F_S | EMU_IR_F_V)

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/*
 * Every exception a helper enters goes through here, and is counted:
 * the interpreter charges an exception one unit of the budget, and the
 * dispatcher charges a block what it retired plus this count's change
 * (emu_jit_hot_t::charged), so a run's total does not depend on which
 * backend took it, or where a block began.
 *
 * And the performance counters: the block's instructions reach `retired`
 * once it has returned, and if the exception leaves a guest they are the
 * guest's still. Whose is kept until the counters are next brought up to
 * date, which is before another instruction of the host's
 * (g4mh_jit_take_irq, since leaving a guest sets irq_dirty).
 */
static void ir_raise(g4mh_cpu_t *c, g4mh_exc_t e)
{
    const uint32_t who = g4mh_pm_who(c);
    const uint8_t vm = c->vm;

    c->ir_traps++;
    /* The exception saves PSW in EIPSW or FEPSW: the flags go back first. */
    g4mh_flags_pack(c);
    g4mh_cpu_exception(c, e, c->pc);
    g4mh_flags_unpack(c);
    if (c->vm != vm) {
        c->pm_late = who;
    }
}

/*
 * The generic accessors the shared lowering calls, going to the same
 * g4mh_load/g4mh_store the interpreter uses so alignment checks and the
 * bus policy are had for free.
 *
 * ir_raise passes g4mh_cpu_exception the return address, and for a data
 * abort that is the faulting instruction itself. pc already holds it: the frontend
 * emits EMU_IR_SETPC before every memory operation for exactly this.
 */
static uint32_t g4mh_ir_load(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                             uint32_t *out)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
    const g4mh_exc_t e = g4mh_load(c, addr, EMU_IR_MEM_SIZE(spec),
                                   (spec & EMU_IR_MEM_SIGNED) != 0u, out);

    if (EMU_UNLIKELY(e != G4MH_EXC_NONE)) {
        ir_raise(c, e);
        return 1u;
    }
    return 0u;
}

static uint32_t g4mh_ir_store(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                              uint32_t val)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
    const g4mh_exc_t e = g4mh_store(c, addr, EMU_IR_MEM_SIZE(spec), val);

    if (EMU_UNLIKELY(e != G4MH_EXC_NONE)) {
        ir_raise(c, e);
        return 1u;
    }
    return 0u;
}

/*
 * The guest RAM a block may access without the helpers -- the region the
 * stack is in, as the ARMv7-M frontend chooses it -- or false.
 *
 * Every G4MH load and store was a helper call until this, and what the
 * helpers do beyond the bus is three things, each answered here:
 *
 *   - alignment: the backend's guard sends a misaligned access to the
 *     helper, which raises MAE with MEA set;
 *   - the MPU: no window while it is on. MPM is in a block's key while it
 *     is not nought (g4mh_jit_ctx_refresh), so one built with the window is
 *     not found once the MPU is on, and is there when it is off again;
 *   - reservations: a store has to break any core's LDL.W reservation on
 *     its word. With one PE that is this core's own, and the store guard
 *     is ll_valid. With more, a core's inline store would test before it
 *     stored where the helper stores and then breaks -- the order that
 *     makes a racing LDL.W see the new value -- so stores are never
 *     inlined there: the guard names fast_store_never, and only loads are.
 */
static bool g4mh_fast_mem(const g4mh_cpu_t *c, emu_ir_fastmem_t *out)
{
#if G4MH_EXT_MPU
    if (c->mpu_active) {
        return false;
    }
#endif
    if (c->bus == NULL) {
        return false;
    }

    emu_region_t *const r = emu_bus_find(c->bus, c->r[3] - 4u);

    if (r == NULL || r->kind != (uint8_t)EMU_MEM_RAM || r->host == NULL ||
        r->size == 0u ||
        (r->perm & (EMU_PERM_R | EMU_PERM_W)) != (EMU_PERM_R | EMU_PERM_W)) {
        return false;
    }
    out->base = r->base;
    out->size = r->size;
    out->host = r->host;
    out->store_guard_offset =
        (G4MH_PE_COUNT == 1u)
            ? (uint32_t)offsetof(g4mh_cpu_t, ll_valid)
            : (uint32_t)offsetof(g4mh_cpu_t, fast_store_never);
    return true;
}

/* ------------------------------------------------------------------ */
/* The target descriptor                                               */
/* ------------------------------------------------------------------ */

static uint32_t g4mh_reg_offset(uint32_t n)
{
    return (uint32_t)offsetof(g4mh_cpu_t, r) + n * 4u;
}

/* r0 reads as zero and discards writes. */
static bool g4mh_reg_zero(uint32_t n)
{
    return n == 0u;
}

/*
 * ADF, through the same g4mh_adf the interpreter calls.
 *
 * A helper rather than open-coded IR, because the flags of a three-input
 * add are not expressible with EMU_IR_SETF's two operands -- see the
 * note beside g4mh_adf. Declining it instead would end the block, and
 * this project has measured that costing more than translating badly.
 *
 * EMU_IR_HELPER and not HELPER_TRAP: an ADF cannot fault.
 *
 * The whole instruction is passed as one constant and decoded here, the
 * way RV32's floating-point fallback does it, which keeps the helper ABI
 * at two arguments however many fields the instruction has.
 */
static uint32_t g4mh_ir_adf_helper(emu_cpu_t *cpu, uint32_t insn,
                                   uint32_t unused)
{
    const uint16_t w0 = (uint16_t)insn;
    const uint16_t w1 = (uint16_t)(insn >> 16);

    (void)unused;
    /* reads the condition and writes all four: through PSW, as C does */
    g4mh_flags_pack((g4mh_cpu_t *)cpu);
    g4mh_adf((g4mh_cpu_t *)cpu, g4mh_reg1(w0), g4mh_reg2(w0),
             ((uint32_t)w1 >> 11) & 0x1Fu,
             ((((uint32_t)w1 & 0x07FFu) >> 1) & 0xFu));
    g4mh_flags_unpack((g4mh_cpu_t *)cpu);
    return 0u;
}

/*
 * PREPARE list12,imm5 -- the 32-bit form, which saves the listed
 * registers and drops sp.
 *
 * A helper because the register list is a twelve-bit field whose mapping
 * to r20-r31 is a table rather than arithmetic, and because every save
 * is a store that can fault. HELPER_TRAP, not HELPER: a non-zero return
 * means the exception was entered and the block must stop there.
 *
 * The wider forms also load ep and are 48 or 64 bits, so they never
 * reach here -- the translate loop sizes them and sends them elsewhere.
 */
static uint32_t g4mh_ir_prepare_helper(emu_cpu_t *cpu, uint32_t insn,
                                       uint32_t unused)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
    const uint16_t w0 = (uint16_t)insn;
    const uint32_t imm5 = ((uint32_t)w0 >> 1) & 0x1Fu;
    const g4mh_exc_t e = g4mh_prepare(c, insn, imm5, NULL);

    (void)unused;
    if (e == G4MH_EXC_NONE) {
        return 0u;
    }
    ir_raise(c, e);
    return 1u;
}

/*
 * The floating-point group, sub >= 0x400, through the same
 * g4mh_fpu_exec the interpreter calls.
 *
 * A helper and not IR floating point, because G4MH keeps single
 * precision in the *general* registers -- there is no separate file for
 * EMU_IR_FGET and FPUT to address, and inventing one would be a second
 * account of where a float lives. The FPU is already a single dispatch
 * taking (sub, reg1, reg2, reg3), which is exactly a helper's shape.
 *
 * HELPER_TRAP: an FP operation can raise, and the block must stop where
 * the exception was entered.
 *
 * The body is guarded rather than the table entry, so a build without
 * the FPU keeps the helper *indices* -- an id is baked into emitted code
 * and a table that shrinks with a build option calls the wrong function.
 */
static uint32_t g4mh_ir_fpu_helper(emu_cpu_t *cpu, uint32_t insn,
                                   uint32_t unused)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;

    (void)unused;
#if G4MH_EXT_FPU
    {
        const uint16_t w0 = (uint16_t)insn;
        const uint16_t w1 = (uint16_t)(insn >> 16);
        g4mh_exc_t e;

        g4mh_flags_pack(c); /* TRFSR writes Z */
        e = g4mh_fpu_exec(c, (uint32_t)w1 & 0x07FFu, g4mh_reg1(w0),
                          g4mh_reg2(w0), ((uint32_t)w1 >> 11) & 0x1Fu);
        g4mh_flags_unpack(c);
        if (e == G4MH_EXC_NONE) {
            return 0u;
        }
        ir_raise(c, e);
        return 1u;
    }
#else
    /* Unreachable: the translator declines the group without an FPU. */
    (void)insn;
    ir_raise(c, G4MH_EXC_RIE);
    return 1u;
#endif
}

/*
 * DISPOSE: pop the listed registers, drop sp, and optionally return
 * through reg1.
 *
 * **The helper only moves memory; the jump is the block's.** Returning
 * non-zero for a taken return would have satisfied HELPER_TRAP's "stop,
 * the pc is authoritative" contract -- and it undercounts by one, because
 * the caller's RETIRE sits after the helper and is skipped on exactly
 * that path. The interpreter said 846 and the JIT 845. That is the same
 * defect EXIT_IF has and the reason `counted` exists; a helper that
 * leaves the block has it too.
 *
 * So the helper always returns success, and the lowering emits the
 * RETIRE and then the jump, reading the target register *after* the
 * helper has run -- which is required anyway, since one of the loads may
 * have restored it.
 */
static uint32_t g4mh_ir_dispose_helper(emu_cpu_t *cpu, uint32_t insn,
                                       uint32_t unused)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
    const uint16_t w0 = (uint16_t)insn;
    const uint16_t w1 = (uint16_t)(insn >> 16);
    const uint32_t rt = (uint32_t)w1 & 0x1Fu;
    uint32_t target = 0u;
    const g4mh_exc_t e =
        g4mh_dispose(c, insn, ((uint32_t)w0 >> 1) & 0x1Fu, rt, &target);

    (void)unused;
    if (e != G4MH_EXC_NONE) {
        ir_raise(c, e);
        return 1u;
    }
    (void)rt;
    (void)target;
    return 0u; /* the jump, if any, is the block's -- see the lowering */
}

/*
 * SET1 / NOT1 / CLR1 / TST1 through the g4mh_bitop the interpreter
 * calls, wherever EMU_IR_BITOP will not do:
 *
 *   - on an SMP host, where g4mh_bitop is one host atomic. EMU_IR_BITOP
 *     is a load, a computation and a store, and with cores really
 *     running at once another core's plain store can land between the
 *     two and be lost. Declining the instruction was right and ended the
 *     block at every bit operation; a helper is right and keeps it whole.
 *   - on a host whose backend cannot lower EMU_IR_BITOP (Thumb-2), where
 *     emitting it anyway cost the whole block at emission.
 *
 * The second argument carries the operation above the bit number, so
 * both encodings fit the two-argument ABI: Format VIII's bit is a
 * constant and Format IX's is a register. HELPER_TRAP, because the
 * access can fault.
 */
static uint32_t g4mh_ir_bitop_helper(emu_cpu_t *cpu, uint32_t adr,
                                     uint32_t op_bit)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
    g4mh_exc_t e;

    g4mh_flags_pack(c); /* each of the four writes Z */
    e = g4mh_bitop(c, (op_bit >> 3) & 3u, adr, op_bit & 7u);
    g4mh_flags_unpack(c);
    if (e == G4MH_EXC_NONE) {
        return 0u;
    }
    ir_raise(c, e);
    return 1u;
}

/*
 * LD.DW / ST.DW while the MPU is on: one eight-byte span to it, through
 * the g4mh_load_dw/g4mh_store_dw the interpreter calls. Two IR word
 * accesses would ask it twice, one word each, and allow an access split
 * across two areas -- or wrapping past 0xFFFFFFFF -- that the manual
 * refuses whole. With the MPU off nothing can refuse, and the two IR
 * accesses stay; any MPU write discards the block.
 *
 * `rd_st` is the even register, with bit 5 set for the store.
 */
static uint32_t g4mh_ir_dw_helper(emu_cpu_t *cpu, uint32_t addr,
                                  uint32_t rd_st)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
    const uint32_t rd = rd_st & 0x1Eu;
    g4mh_exc_t e;

    if ((rd_st & 0x20u) != 0u) {
        e = g4mh_store_dw(c, addr, c->r[rd], c->r[rd + 1u]);
    } else {
        uint32_t lo, hi;

        e = g4mh_load_dw(c, addr, &lo, &hi);
        if (e == G4MH_EXC_NONE) {
            if (rd != 0u) {
                c->r[rd] = lo;
            }
            c->r[rd + 1u] = hi;
        }
    }
    if (e == G4MH_EXC_NONE) {
        return 0u;
    }
    ir_raise(c, e);
    return 1u;
}

/*
 * The FXU's 48-bit forms -- LDV, STV, CMOVF.W4, SHFLV.W4 -- through the
 * g4mh_fxu_exec48 the interpreter calls: `insn` is w0 and w1, `w2` the
 * third halfword. Declined, each ended its block, and these are what a
 * vector loop is made of. HELPER_TRAP: they raise UCPOP, MAE and MDP.
 * Guarded in the body, as the FPU's, so the indices never move.
 */
static uint32_t g4mh_ir_fxu48_helper(emu_cpu_t *cpu, uint32_t insn,
                                     uint32_t w2)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
#if G4MH_EXT_FXU
    /* No flags to pack: the 48-bit forms read PSW's CU1 alone (TRFSRV,
     * which writes Z, is 32-bit and comes through the FPU's helper), and
     * a fault packs them in ir_raise. */
    const g4mh_exc_t e = g4mh_fxu_exec48(c, insn & 0xFFFFu, insn >> 16, w2);

    if (e == G4MH_EXC_NONE) {
        return 0u;
    }
    ir_raise(c, e);
#else
    (void)insn;
    (void)w2;
    ir_raise(c, G4MH_EXC_RIE);
#endif
    return 1u;
}

/*
 * DI and EI: PSW.ID set or cleared, privileged unless MCTL.UIC lets user
 * code run them. MCTL is read here, at run time, not by the translator:
 * a guest writes it, and a block outlives a translate-time reading. `ei`
 * is 1 for EI, whose lowering then leaves the block through the
 * dispatcher, so an interrupt it unmasks is taken before the next
 * instruction, where the interpreter takes it.
 */
static uint32_t g4mh_ir_diei_helper(emu_cpu_t *cpu, uint32_t ei,
                                    uint32_t unused)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;

    (void)unused;
    if ((c->sr[1][G4MH_SR_MCTL] & G4MH_MCTL_UIC) == 0u &&
        (c->psw & G4MH_PSW_UM) != 0u) {
        ir_raise(c, G4MH_EXC_PIE);
        return 1u;
    }
    if (ei != 0u) {
        c->psw &= ~G4MH_PSW_ID;
        c->irq_dirty = true;
    } else {
        c->psw |= G4MH_PSW_ID;
    }
    c->sr[0][G4MH_SR_PSW] = c->psw; /* as the interpreter's group does */
    return 0u;
}

static const void *const g4mh_ir_helpers[] = {
    (const void *)g4mh_ir_dispose_helper,
    (const void *)g4mh_ir_adf_helper,
    (const void *)g4mh_ir_prepare_helper,
    (const void *)g4mh_ir_fpu_helper,
    (const void *)g4mh_ir_bitop_helper,
    (const void *)g4mh_ir_dw_helper,
    (const void *)g4mh_ir_fxu48_helper,
    (const void *)g4mh_ir_diei_helper,
};
#define G4MH_IR_HELPER_DISPOSE 0u
#define G4MH_IR_HELPER_ADF 1u
#define G4MH_IR_HELPER_PREPARE 2u
#define G4MH_IR_HELPER_FPU 3u
#define G4MH_IR_HELPER_BITOP 4u
#define G4MH_IR_HELPER_DW 5u
#define G4MH_IR_HELPER_FXU48 6u
#define G4MH_IR_HELPER_DIEI 7u

/*
 * Whether the MPU was on for the block being translated: a property of the
 * block, MPM being in its key where it is not nought (g4mh_jit_ctx_refresh).
 * Per core because cores translate at once under EMU_SMP.
 */
static EMU_PER_CORE bool g_xl_mpu;

/*
 * One memory bit operation, either encoding: `sel` is the operation as
 * both number it, `addr` the byte's address and `bit` a temp holding the
 * bit number (only its low three bits count, in both paths).
 */
static void lower_bitop(emu_ir_block_t *b, uint32_t pc, uint32_t sel,
                        uint16_t addr, uint16_t bit, uint32_t disp)
{
    (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, pc,
                      0u);
    /*
     * And with the MPU on: EMU_IR_BITOP's load sets Z before its store is
     * refused, and the refusal must name the read-modify-write; the
     * helper checks both permissions first (g4mh_bitop).
     */
    if (EMU_SMP || g_xl_mpu || !emu_ir_can_lower(EMU_IR_BITOP_SET, 1u)) {
        const uint16_t at =
            disp != 0u ? emu_ir_alu(b, EMU_IR_ADD, addr, emu_ir_const(b, disp))
                       : addr;
        const uint16_t op_bit = emu_ir_alu(
            b, EMU_IR_OR, emu_ir_alu(b, EMU_IR_AND, bit, emu_ir_const(b, 7u)),
            emu_ir_const(b, sel << 3));

        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, at, op_bit,
                          G4MH_IR_HELPER_BITOP, 0u);
    } else {
        static const uint8_t k_bitop[4] = {EMU_IR_BITOP_SET, EMU_IR_BITOP_INV,
                                           EMU_IR_BITOP_CLR, EMU_IR_BITOP_TST};

        emu_ir_bitop(b, (emu_ir_op_t)k_bitop[sel], addr, bit, disp, 1u);
    }
}

const emu_ir_target_t g4mh_ir_target = {
    .reg_offset = g4mh_reg_offset,
    .flags_offset = (uint32_t)offsetof(g4mh_cpu_t, jit_flags),
    /*
     * The IR's neutral flags mapped onto jit_flags, the APSR's places and
     * nothing else (g4mh_cpu.h). Order is Z, S, V, C, which is the order
     * of EMU_IR_F_*. CY is a borrow after a subtract, which ARM's C is
     * not, so flags_arm_carry stays false.
     */
    .flag_bit = {1u << 30, 1u << 31, 1u << 28, 1u << 29},
    .flags_alone = true,
    .reg_is_zero = g4mh_reg_zero,
    .pc_offset = (uint32_t)offsetof(g4mh_cpu_t, pc),
    .helpers = g4mh_ir_helpers,
    .helper_count = (uint32_t)(sizeof(g4mh_ir_helpers) /
                               sizeof(g4mh_ir_helpers[0])),
    .load = g4mh_ir_load,
    .store = g4mh_ir_store,
};

/* ------------------------------------------------------------------ */
/* Translation                                                         */
/* ------------------------------------------------------------------ */

/*
 * Lower one 32-bit instruction, given both halfwords.
 *
 * Only the disp16 load and store group so far. The width of the halfword
 * and word forms is carried in *bit 0 of the displacement* rather than
 * in the opcode -- a halfword access is 2-byte aligned and a word access
 * 4-byte, so that bit is free and the encoding spends it -- which means
 * the displacement has to be masked before it is used, and a lowering
 * that forgot would be off by one on every odd-looking displacement.
 */
/*
 * `ends` is set by a lowering that left the block through EMU_IR_EXIT.
 * Everything after an unconditional jump is unreachable, and translating
 * it is not merely wasted buffer: the bytes after a call are frequently
 * not instructions at all.
 */
/* The low half of a value, sign-extended: MULH's and MULHI's operands. */
static uint16_t sext16(emu_ir_block_t *b, uint16_t v)
{
    return emu_ir_emit(b, EMU_IR_SEXT16, 0u, v, EMU_IR_NO_TEMP, 0u, 0u);
}

/*
 * ROTL imm5/reg1, reg2, reg3, which is what CC-RH makes of the usual way to
 * write a rotation in C. CY is bit 0 of the result, a count of 0 included.
 * By a register's count it is two shifts on every host, EMU_IR_ROTL being
 * x86-64's alone: what the boards run is then what the host's tests do.
 */
static void lower_rotl(emu_ir_block_t *b, uint16_t w0, uint16_t w1)
{
    const uint32_t k = (uint32_t)w0 & 0x1Fu;
    const uint16_t v = emu_ir_get(b, ((uint32_t)w0 >> 11) & 0x1Fu);
    uint16_t res = v;

    if ((w1 & 2u) != 0u) {
        const uint16_t n = emu_ir_emit(b, EMU_IR_ANDI, 0u, emu_ir_get(b, k),
                                       EMU_IR_NO_TEMP, 31u, 0u);
        /* right by 32 - n, which for 0 is by 0 */
        const uint16_t m =
            emu_ir_emit(b, EMU_IR_ANDI, 0u,
                        emu_ir_alu(b, EMU_IR_SUB, emu_ir_const(b, 32u), n),
                        EMU_IR_NO_TEMP, 31u, 0u);

        res = emu_ir_alu(b, EMU_IR_OR, emu_ir_alu(b, EMU_IR_SHL, v, n),
                         emu_ir_alu(b, EMU_IR_SHR, v, m));
    } else if (k != 0u) {
        res = emu_ir_emit(b, EMU_IR_ROTLI, 0u, v, EMU_IR_NO_TEMP, k, 0u);
    }
    emu_ir_put(b, ((uint32_t)w1 >> 11) & 0x1Fu, res);
    (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_SHIFT, res,
                      emu_ir_emit(b, EMU_IR_ANDI, 0u, res, EMU_IR_NO_TEMP, 1u,
                                  0u),
                      0u, F_ARITH);
}

static bool lower_one32(emu_ir_block_t *b, uint16_t w0, uint16_t w1,
                        uint32_t pc, bool *ends, bool *counted)
{
    const uint32_t r1 = g4mh_reg1(w0);
    const uint32_t r2 = g4mh_reg2(w0);
    const uint32_t op = g4mh_op6(w0);

    /*
     * JARL [reg1], reg3 (sub-opcode 0x160, reg2 24): the register-indirect
     * call, which is how CoreMark reaches its list comparisons -- 12,892
     * calls interpreted a run, each ending its block. The target is read
     * before the link is written, since reg1 and reg3 may be one
     * register, and its bit 0 is dropped as JMP [reg1] drops it.
     */
    if (op == 0x3Fu && ((uint32_t)w1 & 0x07FFu) == 0x160u && r2 == 0x18u) {
        const uint16_t tgt =
            emu_ir_alu(b, EMU_IR_AND, emu_ir_get(b, r1), emu_ir_const(b, ~1u));

        emu_ir_put(b, ((uint32_t)w1 >> 11) & 0x1Fu, emu_ir_const(b, pc + 4u));
        (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          0u, 0u);
        (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, tgt,
                              EMU_IR_NO_TEMP, 0u, 0u);
        *counted = true;
        *ends = true;
        return true;
    }

    /*
     * DI (reg2 0) and EI (reg2 16) at sub-opcode 0x160, reg3 zero: RESBANK
     * is reg2 0 with reg3 16, any other reg3 is RIE, and PUSHSP, POPSP and
     * CLL share the slot -- all of those decline. What an RTOS's critical
     * sections are made of; no measured guest here runs them in a loop
     * (the "ei" a stale trace build printed for CoreMark was JARL [reg1],
     * above). EI ends the block with an exit whose target is a value,
     * which never chains: through the dispatcher, which takes what EI
     * unmasked before the next instruction, as the interpreter does.
     */
    if (op == 0x3Fu && ((uint32_t)w1 & 0x07FFu) == 0x160u &&
        (r2 == 0x00u || r2 == 0x10u) && ((uint32_t)w1 >> 11) == 0u) {
        const bool ei = (r2 == 0x10u);

        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u,
                          emu_ir_const(b, ei ? 1u : 0u), EMU_IR_NO_TEMP,
                          G4MH_IR_HELPER_DIEI, 0u);
        if (ei) {
            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, 0u, 0u);
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, emu_ir_const(b, pc + 4u),
                              EMU_IR_NO_TEMP, 0u, 0u);
            *counted = true;
            *ends = true;
        }
        return true;
    }

    /*
     * The 0x37 slot: MULHI with reg2, and with reg2 == 0 two instructions
     * of different lengths told apart by bit 0 of the second halfword --
     * set, the 32-bit LOOP; clear, the 48-bit JMP disp32, which the
     * translate loop sizes and sends elsewhere.
     *
     * **LOOP is every counted loop CC-RH writes**, and it declined, so a
     * loop body was a block entered once an iteration with LOOP between
     * entries interpreted. It decrements reg1 with the flags an ADD of -1
     * leaves and branches *back* by an unsigned displacement while the
     * result is not zero; the fall-through goes on in the block.
     */
    if (op == 0x37u) {
        if (r2 != 0u) { /* MULHI imm16, reg1, reg2 */
            emu_ir_put(b, r2,
                       emu_ir_alu(b, EMU_IR_MUL, sext16(b, emu_ir_get(b, r1)),
                                  emu_ir_const(b, (uint32_t)emu_sext(w1, 16))));
            return true;
        }
        if (((uint32_t)w1 & 1u) == 0u) {
            return false;
        }

        const uint16_t x = emu_ir_get(b, r1);
        const uint16_t m1 = emu_ir_const(b, 0xFFFFFFFFu);
        const uint16_t v = emu_ir_alu(b, EMU_IR_ADD, x, m1);

        emu_ir_put(b, r1, v);
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_ADD, x, m1, 0u, F_ARITH);
        (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          0u, 0u);
        *counted = true;
        (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_NE, v,
                          emu_ir_const(b, 0u), pc - ((uint32_t)w1 & 0xFFFEu),
                          0u);
        return true;
    }

    /*
     * DISPOSE, which is what reg2 == 0 means in the MOVHI and SATSUBI
     * slots. It straddles both for the same reason CALLT straddles two:
     * its imm5 is five bits where the opcode field is six, so the
     * opcode's low bit *is* imm5[4].
     */
    if ((op == 0x32u || op == 0x33u) && r2 == 0u) {
        const uint32_t rt = (uint32_t)w1 & 0x1Fu;

        /*
         * **Returning through sp is declined**, because the block reads
         * the target after the helper and the helper has by then written
         * sp. The interpreter reads it before that write, so the two
         * would disagree by exactly the frame size -- on an encoding
         * nothing emits, which is the kind that goes unnoticed.
         */
        if (rt == 3u) {
            return false;
        }

        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u,
                          emu_ir_const(b, (uint32_t)w0 |
                                              ((uint32_t)w1 << 16)),
                          EMU_IR_NO_TEMP, G4MH_IR_HELPER_DISPOSE, 0u);

        if (rt != 0u) {
            /*
             * Pop and return. The RETIRE is emitted here, before the
             * exit, because the instruction did retire -- and the target
             * is read now rather than at translation because the loads
             * above may have restored the register it comes from.
             */
            const uint16_t tgt = emu_ir_alu(b, EMU_IR_AND, emu_ir_get(b, rt),
                                            emu_ir_const(b, ~1u));

            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, 0u, 0u);
            (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, tgt,
                              EMU_IR_NO_TEMP, 0u, 0u);
            *ends = true;
            return true;
        }
        return true;
    }

    /*
     * ADDI imm16, reg1, reg2: ADD with a sign-extended immediate and the
     * arithmetic flags.
     *
     * **It had no lowering at all**, so every block that met one ended
     * there and the ADDI itself was interpreted -- 18.7M times in a G4MH
     * DOOM run, half of everything that run interpreted. CC-RH emits it
     * for arithmetic and, written to r0, as a compare against a constant:
     * `addi -800, r8, r0` is `r8 < 800`. That form is still an ADDI --
     * nothing else lives in reg2 == 0 of this slot, and the interpreter
     * gives it no special case -- and the write to r0 is discarded by the
     * target's zero-register rule like any other.
     */
    if (op == 0x30u) {
        const uint16_t x = emu_ir_get(b, r1);
        const uint16_t y = emu_ir_const(b, (uint32_t)emu_sext(w1, 16));
        const uint16_t s = emu_ir_alu(b, EMU_IR_ADD, x, y);

        emu_ir_put(b, r2, s);
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_ADD, x, y, 0u, F_ARITH);
        return true;
    }

    /*
     * Address formation. Both share their slot with a 48-bit encoding
     * selected by reg2 == 0 -- MOVEA with MOV imm32, MOVHI with DISPOSE
     * -- and this frontend has already been caught once by an ISA that
     * reuses a register field as an opcode extension: decoding on the
     * opcode alone retired six unimplemented instructions as writes into
     * r0. Neither touches the flags.
     */
    if (op == 0x31u || op == 0x32u) {
        if (r2 == 0u) {
            return false;
        }
        const uint32_t imm =
            (op == 0x31u) ? (uint32_t)emu_sext(w1, 16) : ((uint32_t)w1 << 16);

        emu_ir_put(
            b, r2,
            emu_ir_alu(b, EMU_IR_ADD, emu_ir_get(b, r1), emu_ir_const(b, imm)));
        return true;
    }

    /*
     * **Ahead of every other op 0x3F test, the floating-point group
     * included.** Those all classify by `w1 & 0x7FF`, and a branch's w1
     * is a displacement -- so a backward one, whose low halfword is near
     * 0xFFFF, lands in the FP range and was sent to the FP helper, while
     * a forward one with a small displacement fell through and worked.
     * That is what made the two directions fail independently, and it is
     * why this test cannot be filed with its neighbours below.
     */
    /*
     * Bcond disp17, which shares op 0x3F with LD.HU disp16 and is told
     * apart by **reg2 being zero** -- the same opcode-extension trick
     * this frontend has now been caught by four times.
     *
     * This is the *second copy* of the rule: the interpreter has it too,
     * and G4MH keeps separate interpreter and translation paths, so an
     * instruction added to one is absent from the other. Missing it here
     * was not a declined block, which would have been merely slow: the
     * slot fell through to the sub-opcode switch below and a backward
     * branch went somewhere else entirely, while a forward one happened
     * to look right. The unit test A/B's the two backends against each
     * other for exactly that reason.
     *
     *   w0  00000 111111 s cccc      s = disp[16], c = the condition
     *   w1  ddddddddddddddd 1        disp[15:1]
     *
     * The sign is in w0 bit 4 rather than in the displacement halfword,
     * which is why forward and backward fail independently.
     *
     * RETIRE goes *before* the exit and sets `counted`, because unlike
     * the unconditional jump above this one falls through when the
     * condition does not hold -- and there the caller's own RETIRE would
     * be a second count of one instruction.
     */
    if (op == 0x3Fu && ((uint32_t)w1 & 1u) != 0u && r2 != 0u) {
        /*
         * **LD.HU disp16, and declining it here is the whole point.**
         *
         * Bit 0 of w1 separates this pair from every sub-opcode in the
         * slot, and reg2 separates the two: zero is the branch below,
         * non-zero is the load. The load is not lowered -- but it must
         * be *declined here*, before the tests that follow, because
         * those classify by `w1 & 0x7FF` and this w1 is a
         * **displacement**. A displacement whose low 11 bits reach
         * 0x400 lands in the floating-point range and is sent to the FP
         * helper, which raises reserved-instruction on a perfectly
         * ordinary load.
         *
         * That is what it did: Quake's D_PolysetCalcGradients contains
         * `ld.hu -19444[r7], r2`, whose w1 is 0xB40D, and the JIT
         * trapped where the interpreter -- which tests bit 0 first --
         * ran for 900 million instructions without complaint. Same
         * defect as the branch below, one operand apart.
         *
         * **And it is lowered, here, rather than declined**: the test
         * above is what keeps it out of the sub-opcode tests below, and
         * declining is a block ending at every one. CC-RH emits it for
         * every unsigned halfword load with a displacement -- a G4MH
         * DOOM run interpreted 16.0M of them, 44% of everything it
         * interpreted. The address is the interpreter's: reg1 plus the
         * displacement with its marker bit cleared, sign-extended.
         */
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        emu_ir_put(b, r2,
                   emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(2u, 0u),
                               emu_ir_get(b, r1), EMU_IR_NO_TEMP,
                               (uint32_t)emu_sext((uint32_t)w1 & 0xFFFEu, 16),
                               0u));
        return true;
    }

    if (op == 0x3Fu && r2 == 0u && ((uint32_t)w1 & 1u) != 0u) {
        const uint32_t cond = k_g4mh_cond[w0 & 0xFu];
        const uint32_t d = ((((uint32_t)w0 >> 4) & 1u) << 16) |
                           ((uint32_t)w1 & 0xFFFEu);
        const uint32_t target = pc + (uint32_t)emu_sext(d, 17);

        if (cond == 0xFFu) {
            return false;       /* a condition the IR cannot name */
        }

        (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          0u, 0u);
        *counted = true;

        if (cond == (uint32_t)EMU_IR_C_ALWAYS) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, target, 0u);
            *ends = true;
            return true;
        }

        {
            const uint16_t t = emu_ir_emit(b, EMU_IR_GETCOND, (uint8_t)cond,
                                           EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u,
                                           0u);

            (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_NE, t,
                              emu_ir_const(b, 0u), target, 0u);
        }
        return true;
    }

#if G4MH_EXT_FPU
    /*
     * Floating point: the whole sub >= 0x400 range, in one test, because
     * that is how the interpreter splits it and the FP encodings are
     * worth decoding in exactly one place -- the rule this frontend
     * learned the hard way from the shared integer slots.
     */
    if ((op == 0x3Fu) && (((uint32_t)w1 & 0x07FFu) >= 0x400u)) {
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u,
                          emu_ir_const(b, (uint32_t)w0 |
                                              ((uint32_t)w1 << 16)),
                          EMU_IR_NO_TEMP, G4MH_IR_HELPER_FPU, 0u);
        return true;
    }
#endif

    /*
     * PREPARE list12, imm5 -- the 32-bit form.
     *
     * It shares 0x3C/0x3D with the jumps and the disp23 loads, and
     * `w1 & 0x1F == 0x01` is what picks it out. **Its length is the
     * subtle part and is already settled elsewhere**: g4mh_insn_is_48
     * deliberately answers false here, because PREPARE's short form sets
     * the same bit 0 that marks the 48-bit group and is nonetheless four
     * bytes -- answering otherwise would advance the pc two bytes too far
     * and desynchronise everything after. Reaching this case at all means
     * that decision was made correctly upstream.
     *
     * The instruction word carries the register list in its own bits, so
     * the whole 32 bits go across and the helper takes them as the list.
     */
    if ((op == 0x3Cu || op == 0x3Du) && r2 == 0u &&
        (((uint32_t)w1 & 0x1Fu) == 0x01u)) {
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u,
                          emu_ir_const(b, (uint32_t)w0 |
                                              ((uint32_t)w1 << 16)),
                          EMU_IR_NO_TEMP, G4MH_IR_HELPER_PREPARE, 0u);
        return true;
    }

    /*
     * SETF cccc, reg2 -- the instruction, which has nothing to do with
     * EMU_IR_SETF beside sharing a name. It stores the condition itself:
     * reg2 = cond ? 1 : 0.
     *
     * **The condition is in the reg1 field**, which is not a register
     * here at all. This ISA reuses that field as an opcode extension
     * throughout -- CALLT, DISPOSE, MOV imm32 and the pointer-update
     * loads all hide there -- and decoding it as a register is how six
     * unimplemented instructions once retired silently as writes into
     * r0.
     *
     * It defines no flags; it only reads them, which GETCOND already
     * declares for the dead-flag pass.
     */
    if ((op == 0x3Fu) && (((uint32_t)w1 & 0x07FFu) == 0x000u)) {
        const uint32_t cond = k_g4mh_cond[r1 & 0xFu];

        if (cond == 0xFFu) {
            return false;
        }
        emu_ir_put(b, r2,
                   emu_ir_emit(b, EMU_IR_GETCOND, (uint8_t)cond,
                               EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u));
        return true;
    }

    /*
     * ADF: reg3 = reg1 + reg2 + (condition ? 1 : 0).
     *
     * Sub-opcode 0x3A0 under `sub & 0x7E0`, with the condition in bits
     * [4:1] -- the same field CMOV and the branches use, and the same
     * table, so an unrepresentable condition declines here too rather
     * than becoming a near neighbour.
     */
    if ((op == 0x3Fu) && ((((uint32_t)w1 & 0x07FFu) & 0x7E0u) == 0x3A0u)) {
        if (k_g4mh_cond[(((uint32_t)w1 & 0x07FFu) >> 1) & 0xFu] == 0xFFu) {
            return false;
        }
        (void)emu_ir_emit(b, EMU_IR_HELPER, 0u,
                          emu_ir_const(b, (uint32_t)w0 |
                                              ((uint32_t)w1 << 16)),
                          EMU_IR_NO_TEMP, G4MH_IR_HELPER_ADF, 0u);
        return true;
    }

    /*
     * MUL and MULU, which produce a 64-bit product across two registers:
     * the low half to reg2 and **the high half to reg3**.
     *
     * Both destinations are written, and reg2 is also a source, so the
     * operands are read into temps before either is stored -- and when
     * reg3 names reg2 the high half lands last, exactly as the
     * interpreter's two `wr` calls do it. An ISA that varies one bit to
     * mean "and also write reg3" has already caught this frontend out
     * once, in the pointer-update loads.
     *
     * One case for both, matched on `sub & 0x7FD`, which is the mask the
     * interpreter switches on: bit 1 is the signedness and is tested in
     * the body rather than doubling the case.
     *
     * No flags -- a multiply here defines none.
     */
    if ((op == 0x3Fu) && ((((uint32_t)w1 & 0x07FFu) & 0x7FDu) == 0x220u)) {
        const bool uns = (((uint32_t)w1 & 0x07FFu) & 0x2u) != 0u;
        const uint32_t r3 = ((uint32_t)w1 >> 11) & 0x1Fu;
        const uint16_t x = emu_ir_get(b, r2);
        const uint16_t y = emu_ir_get(b, r1);
        const uint16_t lo = emu_ir_alu(b, EMU_IR_MUL, x, y);
        const uint16_t hi =
            emu_ir_alu(b, uns ? EMU_IR_MULHU : EMU_IR_MULHS, x, y);

        emu_ir_put(b, r2, lo);
        emu_ir_put(b, r3, hi);
        return true;
    }

    /*
     * CMOV, in both its forms: reg3 = cond ? {reg1 | imm5} : reg2.
     *
     * Sub-opcode 0x300 with the condition in bits [4:1] and bit 5
     * choosing the register source over the imm5, so the group is
     * `sub & 0x7C0 == 0x300`. **The condition really is `(sub >> 1) &
     * 0xF` and not the three-bit reading**; CLAUDE.md records that only
     * cond 15 can settle it, because every smaller value is consistent
     * with both.
     *
     * **Branch-free, with no EMU_IR_SELECT.** The IR has one and Thumb-2
     * declines it, so using it would lower this on the host and leave
     * the board exactly where it was -- which is the trap the whole
     * SETF/GETCOND episode was: a lowering that cannot reach the backend
     * that needs it. `b ^ ((a ^ b) & -cond)` is four ordinary ALU
     * operations that every backend already has, and GETCOND yields the
     * 0 or 1 that NEG turns into the mask.
     *
     * No flags: CMOV moves a value and defines none.
     */
    if ((op == 0x3Fu) && (((uint32_t)w1 & 0x7C0u) == 0x300u)) {
        const uint32_t sub = (uint32_t)w1 & 0x07FFu;
        const uint32_t cond = k_g4mh_cond[(sub >> 1) & 0xFu];

        if (cond == 0xFFu) {
            return false;
        }

        const uint32_t dst = ((uint32_t)w1 >> 11) & 0x1Fu;
        const uint16_t a = ((sub & 0x20u) != 0u)
                               ? emu_ir_get(b, r1)
                               : emu_ir_const(b, (uint32_t)g4mh_imm5(w0));
        const uint16_t f = emu_ir_get(b, r2);
        const uint16_t c0 = emu_ir_emit(b, EMU_IR_GETCOND, (uint8_t)cond,
                                        EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u);
        const uint16_t m = emu_ir_emit(b, EMU_IR_NEG, 0u, c0, EMU_IR_NO_TEMP,
                                       0u, 0u);
        const uint16_t d = emu_ir_alu(b, EMU_IR_AND,
                                      emu_ir_alu(b, EMU_IR_XOR, a, f), m);

        emu_ir_put(b, dst, emu_ir_alu(b, EMU_IR_XOR, f, d));
        return true;
    }

    /*
     * The imm16 logical group: ORI, XORI, ANDI.
     *
     * **They zero-extend where the arithmetic forms sign-extend**, which
     * is the only thing about them that can be got wrong quietly -- a
     * sign-extended ANDI mask clears the top half of the register
     * instead of preserving it, and every operand with bit 15 clear
     * behaves identically either way.
     *
     * Flags are the logical set: Z and S from the result, OV cleared,
     * **CY left alone**. That last is why the mask is F_LOGIC and not
     * F_ARITH -- writing a zero to CY here would destroy a carry the
     * guest is still carrying between an add and the branch that reads
     * it.
     */
    if (op >= 0x34u && op <= 0x36u) {
        static const uint8_t k_log[3] = {EMU_IR_OR, EMU_IR_XOR, EMU_IR_AND};
        const uint16_t v =
            emu_ir_alu(b, (emu_ir_op_t)k_log[op - 0x34u], emu_ir_get(b, r1),
                       emu_ir_const(b, (uint32_t)w1));

        emu_ir_put(b, r2, v);
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_LOGIC, v, EMU_IR_NO_TEMP,
                          0u, F_LOGIC);
        return true;
    }

    /*
     * Format V: JARL and JR, disp22.
     *
     * One encoding serves both -- reg2 == 0 makes it a JR, because the
     * return address is then written to r0 and discarded -- so there is
     * nothing here to tell them apart and nothing that needs to.
     *
     * **The displacement has its high bits in the first halfword**:
     * disp[21:16] in w0[5:0] and disp[15:1] in w1[15:1], with disp[0]
     * hardwired zero, relative to the address of *this* instruction
     * rather than the next. The natural assumption is the other order,
     * low bits first as RISC-V does it, and the interpreter's comment
     * records that being implemented first and giving plausible-looking
     * displacements for small forward jumps and garbage for the rest.
     * The two must agree; this is a copy of that expression, deliberately.
     *
     * Bit 0 of the second halfword is what separates this from
     * everything else sharing the slot -- the displacement is even, so
     * the bit is free to be an opcode.
     */
    if ((op == 0x3Cu || op == 0x3Du) && (w1 & 1u) == 0u) {
        const uint32_t d =
            ((uint32_t)(w0 & 0x3Fu) << 16) | ((uint32_t)w1 & 0xFFFEu);

        /*
         * The link first, because it is the address after this
         * instruction and every 32-bit form here is four bytes; then the
         * retire, before the exit rather than after it, since a count
         * placed past the exit charges the guest for an instruction it
         * did run and never records it.
         */
        emu_ir_put(b, r2, emu_ir_const(b, pc + 4u));
        (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          0u, 0u);
        (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc + (uint32_t)emu_sext(d, 22), 0u);
        *ends = true;
        return true;
    }

    /*
     * LD.BU disp16, which shares 0x3C/0x3D with the jumps above.
     *
     * **Its displacement bit 0 is carried in the opcode**, not in the
     * second halfword. Every other disp16 form here is naturally
     * aligned, so bit 0 of w1 is free to be an opcode bit -- and this
     * one is a *byte* load, so it has no alignment to spend and the bit
     * has nowhere to live. That is the whole reason 0x3C and 0x3D are
     * one instruction here and two everywhere else, and reading the
     * displacement as `w1` alone halves the reach and lands every odd
     * offset one byte early.
     *
     * reg2 == 0 is not this instruction: it selects the 48-bit forms
     * sharing the slot, which the translate loop has already sized as
     * six bytes and which never reach here.
     *
     * Zero-extended, unlike LD.B in the group above -- the U is the
     * whole difference between them.
     */
    if ((op == 0x3Cu || op == 0x3Du) && ((uint32_t)w1 & 1u) != 0u &&
        r2 != 0u) {
        const uint32_t disp = ((uint32_t)w1 & 0xFFFEu) | (op & 1u);

        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        emu_ir_put(b, r2,
                   emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(1u, 0u),
                               emu_ir_get(b, r1), EMU_IR_NO_TEMP,
                               (uint32_t)emu_sext(disp, 16), 0u));
        return true;
    }

    /*
     * Format VIII: the bit-manipulation group on memory. The operation
     * selector is bits[15:14] -- the *top* of the field every other
     * 32-bit format uses for reg2 -- with the 3-bit bit number below it,
     * so reading a register out of [15:11] here gets nonsense.
     */
    if (op == 0x3Eu) {
        lower_bitop(b, pc, (w0 >> 14) & 3u, emu_ir_get(b, r1),
                    emu_ir_const(b, (w0 >> 11) & 7u),
                    (uint32_t)emu_sext(w1, 16));
        return true;
    }

    /*
     * Format IX, the same four with both operands in registers: the
     * address in reg1 and the bit number in reg2's low three bits.
     * Sub-opcodes 0x0E0-0x0E6, the operation in bits[2:1] numbered as
     * Format VIII numbers it; reg3 is not consulted, as the interpreter
     * does not consult it.
     */
    if (op == 0x3Fu && ((uint32_t)w1 & 0x7F9u) == 0x0E0u) {
        lower_bitop(b, pc, ((uint32_t)w1 >> 1) & 3u, emu_ir_get(b, r1),
                    emu_ir_get(b, r2), 0u);
        return true;
    }

    /*
     * The register-register group, whose operation is a sub-opcode in the
     * second halfword. It is the largest thing this translator declined:
     * instrumenting the decline path and disassembling what came out put
     * it at 93 of 253 on the g4mh guest, ahead of the branches.
     *
     * Only the shifts so far, in both their forms. The sub-opcode's low
     * bit chooses them: even writes reg2, odd writes **reg3** and leaves
     * reg2 alone. Getting that backwards is not a wrong answer in one
     * register, it is a wrong answer in two -- and this frontend has
     * already been caught by a sub-opcode bit that meant "and also write
     * reg3", which ran every `ld.w [rN]+` as an LDL.W that never advanced
     * the pointer.
     */
    if (op == 0x3Fu && ((uint32_t)w1 & 0x07FDu) == 0x0C4u &&
        emu_ir_can_lower(EMU_IR_ROTLI, 0u)) {
        lower_rotl(b, w0, w1);
        return true;
    }
    if (op == 0x3Fu) {
        const uint32_t sub = (uint32_t)w1 & 0x07FFu;
        uint8_t shop;
        bool left;

        switch (sub & ~0x2u) {
        case 0x080u:
            shop = EMU_IR_SHR;
            left = false;
            break;
        case 0x0A0u:
            shop = EMU_IR_SAR;
            left = false;
            break;
        case 0x0C0u:
            shop = EMU_IR_SHL;
            left = true;
            break;
        default:
            return false;
        }

        const uint32_t dst = ((sub & 2u) != 0u) ? ((uint32_t)w1 >> 11) & 0x1Fu
                                                : r2;
        const uint16_t v = emu_ir_get(b, r2);
        const uint16_t n = emu_ir_emit(b, EMU_IR_ANDI, 0u, emu_ir_get(b, r1),
                                       EMU_IR_NO_TEMP, 31u, 0u);
        const uint16_t res = emu_ir_alu(b, (emu_ir_op_t)shop, v, n);

        /*
         * The carry, which is the bit that left: n - 1 from the bottom
         * for a right shift, 32 - n for a left one -- and **zero when n
         * is zero**, which no bit position can express, so it is masked
         * off by whether n was zero at all.
         *
         * At n == 0 the position computed here is 31 or 0, either of
         * which reads a real bit of the operand; only the `n != 0` term
         * stops it reaching the flag. The interpreter's do_shl and
         * friends open with `cy = 0` before testing n for the same
         * reason, and the immediate forms in lower_one settle it at
         * translation time instead.
         */
        const uint16_t pos =
            left ? emu_ir_alu(b, EMU_IR_SUB, emu_ir_const(b, 32u), n)
                 : emu_ir_emit(b, EMU_IR_ADDI, 0u, n, EMU_IR_NO_TEMP,
                               0xFFFFFFFFu, 0u);
        const uint16_t posm = emu_ir_emit(b, EMU_IR_ANDI, 0u, pos,
                                          EMU_IR_NO_TEMP, 31u, 0u);
        const uint16_t bit =
            emu_ir_emit(b, EMU_IR_ANDI, 0u, emu_ir_alu(b, EMU_IR_SHR, v, posm),
                        EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t nz = emu_ir_emit(b, EMU_IR_SETCC, EMU_IR_C_NE, n,
                                        emu_ir_const(b, 0u), 0u, 0u);
        const uint16_t cy = emu_ir_alu(b, EMU_IR_AND, bit, nz);

        emu_ir_put(b, dst, res);
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_SHIFT, res, cy, 0u,
                          F_ARITH);
        return true;
    }

    if (op < 0x38u || op > 0x3Bu) {
        return false;
    }

    /*
     * pc first: a data abort records it, and the store that normally
     * follows an instruction has not run yet.
     */
    (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, pc,
                      0u);

    const bool byte = (op == 0x38u) || (op == 0x3Au);
    const uint32_t size = byte ? 1u : ((w1 & 1u) ? 4u : 2u);
    const uint32_t disp = byte ? (uint32_t)emu_sext(w1, 16)
                               : (uint32_t)emu_sext(w1 & 0xFFFEu, 16);
    const uint16_t base = emu_ir_get(b, r1);

    if (op <= 0x39u) { /* LD.B / LD.H / LD.W */
        /* Byte and halfword loads sign-extend; the word form has
         * nothing to extend. */
        const uint8_t spec = EMU_IR_MEM_AUX(size, size != 4u);

        emu_ir_put(
            b, r2,
            emu_ir_emit(b, EMU_IR_LOAD, spec, base, EMU_IR_NO_TEMP, disp, 0u));
        return true;
    }

    (void)emu_ir_emit(b, EMU_IR_STORE, EMU_IR_MEM_AUX(size, 0u), base,
                      emu_ir_get(b, r2), disp, 0u);
    return true;
}

/*
 * Lower one 48-bit instruction: MOV imm32, and Format XIV's disp23
 * loads and stores.
 *
 * Those are the ones worth lowering, with JR/JARL disp32 and JMP
 * disp32[reg1], which end the block. Those stayed on the interpreter on
 * the grounds that they end a block anyway -- but a declined instruction
 * is an interpreter dispatch and a block lookup every time: CC-RH's
 * `jmp disp32[r0]`, a far jump to a function, was 86% of what CoreMark's
 * blocks still declined once LOOP and the extensions were lowered.
 * PREPARE's wide forms, which write sp, ep and a register list, stay on
 * the interpreter.
 *
 * Field split and sub-opcode table: see the interpreter, which carries
 * the note about where they came from. Anything this declines lands
 * there, which is what makes declining safe rather than merely quiet:
 * the reserved-bit case must raise RIE, and the one implementation of
 * that is the one being fallen back to.
 */
static bool lower_one48(emu_ir_block_t *b, uint16_t w0, uint16_t w1,
                        uint16_t w2, uint32_t pc, bool *ends, bool *counted)
{
    const uint32_t op = g4mh_op6(w0);
    const uint32_t r1 = g4mh_reg1(w0);
    const uint32_t r3 = (w1 >> 11) & 0x1Fu;
    const uint32_t sub = w1 & 0x0Fu;
    const bool is_b = (sub == 0x5u) || (sub == 0xDu && op == 0x3Cu);
    const uint32_t d0 = (w1 >> 4) & 1u;
    uint32_t disp;
    uint16_t base;

    if (g4mh_reg2(w0) != 0u) {
        return false;
    }

    /*
     * JR and JARL disp32 (0x17) and JMP disp32[reg1] (0x37, bit 0 of
     * the second halfword clear): the displacement's high half is in the
     * *third* halfword, as the interpreter's note says. JARL's link is
     * reg1 -- r0 for JR, the write discarded -- and the address after
     * these six bytes; JMP adds reg1, and the target's bit 0 is dropped
     * as for JMP [reg1]. Retired before the exit, as the branches are.
     */
    if (op == 0x17u || (op == 0x37u && ((uint32_t)w1 & 1u) == 0u)) {
        const uint32_t d = ((uint32_t)w2 << 16) | ((uint32_t)w1 & 0xFFFEu);

        if (op == 0x17u) {
            emu_ir_put(b, r1, emu_ir_const(b, pc + 6u));
        }
        (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          0u, 0u);
        if (op == 0x17u) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, pc + d, 0u);
        } else if (r1 == 0u) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, d & ~1u, 0u);
        } else {
            const uint16_t tgt =
                emu_ir_alu(b, EMU_IR_AND,
                           emu_ir_alu(b, EMU_IR_ADD, emu_ir_get(b, r1),
                                      emu_ir_const(b, d)),
                           emu_ir_const(b, ~1u));

            (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, tgt,
                              EMU_IR_NO_TEMP, 0u, 0u);
        }
        *counted = true;
        *ends = true;
        return true;
    }

    /*
     * MOV imm32, reg1 -- in the MOVEA slot, told apart by reg2 == 0.
     *
     * Worth having on its own account: it is how a G4MH guest loads any
     * constant wider than 16 bits, so leaving it to the interpreter
     * ends a block at every address and every large literal. Four of
     * them in one test program cost four fallbacks and made the disp23
     * lowering below look as though it had not fired.
     */
    if (op == 0x31u) {
        emu_ir_put(b, r1, emu_ir_const(b, (uint32_t)w1 | ((uint32_t)w2 << 16)));
        return true;
    }

    if (op != 0x3Cu && op != 0x3Du) {
        return false;
    }
#if G4MH_EXT_FXU
    /* The FXU's, in ST.H disp23's hole: see the interpreter. */
    if (op == 0x3Du && (w1 & 0x1Fu) == 0x1Du) {
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u,
                          emu_ir_const(b, (uint32_t)w0 | ((uint32_t)w1 << 16)),
                          emu_ir_const(b, w2), G4MH_IR_HELPER_FXU48, 0u);
        return true;
    }
#endif
    if (!is_b && d0 != 0u) {
        return false; /* reserved: RIE, on the interp */
    }

    disp = (uint32_t)emu_sext(
        ((uint32_t)w2 << 7) | ((uint32_t)(w1 >> 4) & 0x7Fu), 23);

    /* pc first: a data abort records it. Same reason as lower_one32. */
    (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, pc,
                      0u);
    base = emu_ir_get(b, r1);

    switch ((sub << 1) | (op & 1u)) {
    case (0x5u << 1) | 0u: /* LD.B  */
    case (0x5u << 1) | 1u: /* LD.BU */
    case (0x7u << 1) | 0u: /* LD.H  */
    case (0x7u << 1) | 1u: /* LD.HU */
    case (0x9u << 1) | 0u: { /* LD.W  */
        const uint32_t size = (sub == 0x5u) ? 1u : (sub == 0x7u) ? 2u : 4u;
        /* op6's low bit is the unsigned form for the byte and halfword
         * loads, and 0x3C/LD.W has nothing to extend. */
        const bool sx = (size != 4u) && ((op & 1u) == 0u);

        emu_ir_put(b, r3,
                   emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(size, sx), base,
                               EMU_IR_NO_TEMP, disp, 0u));
        return true;
    }

    case (0x9u << 1) | 1u: /* LD.DW */
    case (0xFu << 1) | 1u: /* ST.DW */
        if (g_xl_mpu) {
            const uint32_t st = ((sub << 1) | (op & 1u)) == ((0xFu << 1) | 1u);

            (void)emu_ir_emit(
                b, EMU_IR_HELPER_TRAP, 0u,
                emu_ir_alu(b, EMU_IR_ADD, base, emu_ir_const(b, disp)),
                emu_ir_const(b, (r3 & 0x1Eu) | (st ? 0x20u : 0u)),
                G4MH_IR_HELPER_DW, 0u);
            return true;
        }
        if (((sub << 1) | (op & 1u)) == ((0xFu << 1) | 1u)) {
            const uint32_t rs = r3 & ~1u;

            (void)emu_ir_emit(b, EMU_IR_STORE, EMU_IR_MEM_AUX(4u, 0u), base,
                              emu_ir_get(b, rs), disp, 0u);
            (void)emu_ir_emit(b, EMU_IR_STORE, EMU_IR_MEM_AUX(4u, 0u), base,
                              emu_ir_get(b, rs + 1u), disp + 4u, 0u);
            return true;
        }
        {
        /*
         * Both loads, then both writes -- not load/write/load/write.
         * The interpreter leaves the first register untouched when the
         * second access faults, and a JIT that wrote as it went would
         * hand the handler a different register file. Nothing computes
         * a wrong answer either way, which is what makes it the kind of
         * divergence that survives.
         */
        const uint32_t rd = r3 & ~1u;
        const uint16_t lo = emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u),
                                        base, EMU_IR_NO_TEMP, disp, 0u);
        const uint16_t hi = emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u),
                                        base, EMU_IR_NO_TEMP, disp + 4u, 0u);
        emu_ir_put(b, rd, lo);
        emu_ir_put(b, rd + 1u, hi);
        return true;
    }

    case (0xDu << 1) | 0u: /* ST.B */
    case (0xDu << 1) | 1u: /* ST.H */
    case (0xFu << 1) | 0u: { /* ST.W */
        const uint32_t size = (sub == 0xDu) ? ((op & 1u) ? 2u : 1u) : 4u;

        (void)emu_ir_emit(b, EMU_IR_STORE, EMU_IR_MEM_AUX(size, 0u), base,
                          emu_ir_get(b, r3), disp, 0u);
        return true;
    }

    default:
        return false;
    }
}

/*
 * Lower one 16-bit instruction. Returns false for anything not modelled,
 * which ends the block -- the caller has emitted nothing for it.
 */
/*
 * `counted` is set by a lowering that emitted its own EMU_IR_RETIRE.
 *
 * A conditional branch has to: the block leaves through EXIT_IF on the
 * taken path, and a RETIRE placed after it by the caller is skipped
 * exactly then -- which undercounts every loop back edge in the guest
 * while computing entirely correct answers.
 */
static bool lower_one(emu_ir_block_t *b, uint16_t w0, uint32_t pc,
                      bool *counted, bool *ends)
{
    const uint32_t r1 = g4mh_reg1(w0);
    const uint32_t r2 = g4mh_reg2(w0);
    const uint32_t op = g4mh_op6(w0);

    /*
     * Format IV: the short load and store forms, addressed off EP.
     *
     * These overlay the 6-bit opcode space with a 4-bit one, so they are
     * decoded on bits[10:7] before the wider switch below gets a chance
     * -- 0x06..0x09 as a 6-bit opcode is SATSUBR and friends, and
     * reaching them by the wrong field would translate the wrong
     * instruction rather than declining.
     *
     * The displacement is unsigned and pre-scaled by the access width:
     * a halfword form spends the bit the alignment leaves free, exactly
     * as the disp16 forms do. It is *not* sign-extended.
     */
    switch (g4mh_op4(w0)) {
    case 0x06: /* SLD.B disp7      */
    case 0x07: /* SST.B disp7      */
    case 0x08: /* SLD.H disp8      */
    case 0x09: { /* SST.H disp8      */
        const uint32_t op4 = g4mh_op4(w0);
        const bool byte = (op4 < 0x08u);
        const uint32_t size = byte ? 1u : 2u;
        const uint32_t disp = byte ? (w0 & 0x7Fu) : ((w0 & 0x7Fu) << 1);

        /* pc first: a data abort records it. */
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          pc, 0u);
        const uint16_t ep = emu_ir_get(b, G4MH_REG_EP);

        if ((op4 & 1u) == 0u) { /* the loads sign-extend */
            emu_ir_put(b, r2,
                       emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(size, 1u), ep,
                                   EMU_IR_NO_TEMP, disp, 0u));
        } else {
            (void)emu_ir_emit(b, EMU_IR_STORE, EMU_IR_MEM_AUX(size, 0u), ep,
                              emu_ir_get(b, r2), disp, 0u);
        }
        return true;
    }
    case 0x0B: { /* Bcond disp9      */
        /*
         * The branches, which are what make a loop body a block. Without
         * them every back edge ended a block, so nothing amortised: the
         * translator paid a full translation for a handful of
         * instructions and handed the branch back to the interpreter.
         *
         * G4MH names sixteen conditions. The IR named ten -- equality,
         * both signed orderings, both unsigned -- on the reasoning that
         * those are what a compiler emits, and CC-RH emits BN and BP
         * too: 16,414 declined in a CoreMark run, each costing a block.
         * The sign and overflow conditions are in the IR now; BSA, on
         * the saturation flag the IR does not have, still declines.
         *
         * **The condition table is indexed by the architecture's
         * encoding, so a hole in it must be a hole and not a wrong
         * answer.** 0xFF marks BSA, and is tested before use --
         * mapping an unrepresentable condition onto a near neighbour
         * would be a silently wrong branch, which is the worst thing
         * available here.
         */
        /* k_g4mh_cond, at file scope: CMOV needs the same map. */
        const uint32_t cond = k_g4mh_cond[w0 & 0xFu];

        if (cond == 0xFFu) {
            return false;
        }

        /*
         * disp[8:4] in bits[15:11], disp[3:1] in bits[6:4], bit 0 always
         * zero, sign-extended from 9 and added to the address of the
         * *branch* rather than of the next instruction.
         */
        const uint32_t d = ((((uint32_t)w0 >> 11) & 0x1Fu) << 4) |
                           ((((uint32_t)w0 >> 4) & 0x7u) << 1);
        const uint32_t target = pc + (uint32_t)emu_sext(d, 9);

        /*
         * The condition is read from PSW into a value, then the exit
         * compares that value against zero. EXIT_IF compares two
         * operands -- it is a frontend with no flags that shaped it --
         * so a flag-testing branch needs the GETCOND in front.
         *
         * RETIRE before the exit, and `counted` so the caller does not
         * add a second one after it.
         */
        (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          0u, 0u);
        *counted = true;

        /*
         * **BR is unconditional, and saying so ends the block.**
         * Expressing it as GETCOND(ALWAYS) into an EXIT_IF is correct --
         * the exit is always taken -- but it leaves the translator
         * walking on into the fall-through, which after an unconditional
         * branch is not code. It then decodes whatever bytes follow and
         * declines them, which is invisible except as sub-opcodes in the
         * decline histogram that appear in no dispatch in the
         * interpreter, because they are not instructions at all. That is
         * how these were found.
         */
        if (cond == (uint32_t)EMU_IR_C_ALWAYS) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, target, 0u);
            *ends = true;
            return true;
        }

        const uint16_t t = emu_ir_emit(b, EMU_IR_GETCOND, (uint8_t)cond,
                                       EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u);

        (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_NE, t,
                          emu_ir_const(b, 0u), target, 0u);
        return true;
    }

    default:
        break;
    }

    switch (op) {
    case 0x00: /* MOV reg1, reg2   */
        /*
         * reg2 == 0 is NOP and reg1 == 0 shares the slot with other
         * encodings. Declining both is what the direct translator did
         * and is still right: reg2 == 0 as an opcode extension has
         * already caught this frontend out once, and the failure mode is
         * a silent write into r0 rather than an exception.
         */
        if (r1 == 0u || r2 == 0u) {
            return false;
        }
        emu_ir_put(b, r2, emu_ir_get(b, r1));
        return true;

    case 0x03: /* JMP [reg1] / SLD.BU, SLD.HU */
        /*
         * **reg2 is the whole discriminator here**, and the two halves
         * are unrelated instructions: a register-indirect jump and a
         * pair of unsigned short loads. This ISA reuses the field as an
         * opcode extension throughout, and decoding on the opcode alone
         * is how six unimplemented instructions once retired as writes
         * into r0.
         */
        if (r2 != 0u) {
            /*
             * The unsigned short loads, off ep. Their opcode is seven
             * bits where this switch dispatches on six, so bit 4 -- part
             * of reg1 for the jump -- picks the width. The displacement
             * is scaled by that width and is *not* sign-extended.
             *
             * The sign-extending SLD.B/.H are a different opcode
             * entirely, in the Format IV overlay handled above, not a
             * variant of these.
             */
            {
                const bool half = (w0 & 0x10u) != 0u;
                const uint32_t disp = half ? ((uint32_t)(w0 & 0xFu) << 1)
                                           : ((uint32_t)(w0 & 0xFu));

                (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP,
                                  EMU_IR_NO_TEMP, pc, 0u);
                emu_ir_put(b, r2,
                           emu_ir_emit(b, EMU_IR_LOAD,
                                       EMU_IR_MEM_AUX(half ? 2u : 1u, 0u),
                                       emu_ir_get(b, G4MH_REG_EP),
                                       EMU_IR_NO_TEMP, disp, 0u));
            }
            return true;
        }

        /*
         * JMP [reg1]. The target is dynamic, so it rides in EXIT's
         * operand rather than its immediate -- the same shape RV32's
         * JALR uses. **Bit 0 is ignored**, not an error: instructions
         * are halfword aligned and the architecture discards it rather
         * than faulting, so masking it is part of the instruction.
         */
        {
            const uint16_t tgt = emu_ir_alu(b, EMU_IR_AND, emu_ir_get(b, r1),
                                            emu_ir_const(b, ~1u));

            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, 0u, 0u);
            (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, tgt,
                              EMU_IR_NO_TEMP, 0u, 0u);
            *counted = true;
            *ends = true;
        }
        return true;

    case 0x04: /* SATSUBR / ZXB    */
    case 0x05: /* SATSUB / SXB     */
    case 0x06: /* SATADD / ZXH     */
    case 0x07: { /* MULH / SXH       */
        /*
         * **reg2 == 0 is a different instruction in each slot**: the
         * extensions of reg1 in place, flags untouched. They were 72% of
         * what CoreMark's blocks declined (ZXB, ZXH, SXH), each ending
         * its block. The saturating forms beside them set SAT and still
         * decline; MULH, signed 16 by 16 into 32 with no flags, is
         * lowered.
         */
        if (r2 == 0u) {
            static const uint8_t k_ext[4] = {EMU_IR_ZEXT8, EMU_IR_SEXT8,
                                             EMU_IR_ZEXT16, EMU_IR_SEXT16};

            emu_ir_put(b, r1,
                       emu_ir_emit(b, (emu_ir_op_t)k_ext[op - 0x04u], 0u,
                                   emu_ir_get(b, r1), EMU_IR_NO_TEMP, 0u, 0u));
            return true;
        }
        if (op != 0x07u) {
            return false;
        }
        emu_ir_put(b, r2,
                   emu_ir_alu(b, EMU_IR_MUL, sext16(b, emu_ir_get(b, r2)),
                              sext16(b, emu_ir_get(b, r1))));
        return true;
    }

    case 0x0C: { /* SUBR reg1, reg2: reg2 = reg1 - reg2 */
        const uint16_t x = emu_ir_get(b, r1);
        const uint16_t y = emu_ir_get(b, r2);

        emu_ir_put(b, r2, emu_ir_alu(b, EMU_IR_SUB, x, y));
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_SUB, x, y, 0u, F_ARITH);
        return true;
    }

    case 0x17: /* MULH imm5, reg2 / JR disp32 */
        /* reg2 == 0 is the 48-bit jump, which never arrives here. */
        if (r2 == 0u) {
            return false;
        }
        emu_ir_put(b, r2,
                   emu_ir_alu(b, EMU_IR_MUL, sext16(b, emu_ir_get(b, r2)),
                              emu_ir_const(b, (uint32_t)g4mh_imm5(w0))));
        return true;

    case 0x08: /* OR  reg1, reg2   */
    case 0x09: /* XOR reg1, reg2   */
    case 0x0A: { /* AND reg1, reg2   */
        static const uint8_t k_alu[3] = {EMU_IR_OR, EMU_IR_XOR, EMU_IR_AND};
        const uint16_t x = emu_ir_get(b, r2);
        const uint16_t y = emu_ir_get(b, r1);
        const uint16_t s = emu_ir_alu(b, (emu_ir_op_t)k_alu[op - 0x08u], x, y);

        emu_ir_put(b, r2, s);
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_LOGIC, s, EMU_IR_NO_TEMP,
                          0u, F_LOGIC);
        return true;
    }

    case 0x0B: { /* TST reg1, reg2   */
        const uint16_t x = emu_ir_get(b, r2);
        const uint16_t y = emu_ir_get(b, r1);
        const uint16_t s = emu_ir_alu(b, EMU_IR_AND, x, y);

        /* No register write: the AND exists only for its flags. The
         * dead-value pass keeps it because the SETF reads it. */
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_LOGIC, s, EMU_IR_NO_TEMP,
                          0u, F_LOGIC);
        return true;
    }

    case 0x0D: /* SUB reg1, reg2   */
    case 0x0E: { /* ADD reg1, reg2   */
        const bool sub = (op == 0x0Du);
        const uint16_t x = emu_ir_get(b, r2);
        const uint16_t y = emu_ir_get(b, r1);
        const uint16_t s = emu_ir_alu(b, sub ? EMU_IR_SUB : EMU_IR_ADD, x, y);

        emu_ir_put(b, r2, s);
        /*
         * The flag source gets the *operands*, not the result: overflow
         * and carry cannot be recovered from the result alone. `a` is
         * the left operand and `b` the right, which is the order
         * EMU_IR_FS_SUB subtracts in.
         */
        (void)emu_ir_emit(b, EMU_IR_SETF, sub ? EMU_IR_FS_SUB : EMU_IR_FS_ADD,
                          x, y, 0u, F_ARITH);
        return true;
    }

    case 0x0F: { /* CMP reg1, reg2   */
        const uint16_t x = emu_ir_get(b, r2);
        const uint16_t y = emu_ir_get(b, r1);

        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_SUB, x, y, 0u, F_ARITH);
        return true;
    }

    case 0x10: /* MOV imm5, reg2   */
        if (r2 == 0u) {
            return false; /* CALLT shares the slot */
        }
        emu_ir_put(b, r2, emu_ir_const(b, (uint32_t)g4mh_imm5(w0)));
        return true;

    case 0x12: { /* ADD imm5, reg2   */
        const uint16_t x = emu_ir_get(b, r2);
        const uint16_t y = emu_ir_const(b, (uint32_t)g4mh_imm5(w0));
        const uint16_t s = emu_ir_alu(b, EMU_IR_ADD, x, y);

        emu_ir_put(b, r2, s);
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_ADD, x, y, 0u, F_ARITH);
        return true;
    }

    case 0x14: /* SHR imm5, reg2   */
    case 0x15: /* SAR imm5, reg2   */
    case 0x16: { /* SHL imm5, reg2   */
        /*
         * The amount is a *constant here*, which is what makes these
         * lowerable at all: the carry a shift defines is the last bit
         * shifted out, and knowing n at translation turns that into one
         * more shift of the source rather than a run-time select on
         * whether n is zero.
         *
         * **Shift by zero is a different instruction, not a degenerate
         * one.** G4MH leaves the value alone, clears OV *and* CY, and
         * still writes Z and S -- so it is a move with FS_LOGIC, which
         * defines exactly those four that way. Reaching it through the
         * general path would compute the carry as bit 31 of the source
         * (n - 1 wrapping to 31) and set CY from it. The interpreter's
         * do_shl/do_shr/do_sar all begin `cy = 0` before testing n for
         * this reason; the same case has to exist here.
         */
        static const uint8_t k_sh[3] = {EMU_IR_SHRI, EMU_IR_SARI,
                                        EMU_IR_SHLI};
        const uint32_t n = (uint32_t)(w0 & 0x1Fu);
        const uint16_t v = emu_ir_get(b, r2);

        if (n == 0u) {
            emu_ir_put(b, r2, v);
            (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_LOGIC, v,
                              EMU_IR_NO_TEMP, 0u, F_ARITH);
            return true;
        }

        const uint16_t res =
            emu_ir_emit(b, (emu_ir_op_t)k_sh[op - 0x14u], 0u, v,
                        EMU_IR_NO_TEMP, n, 0u);
        /*
         * The bit that leaves: n - 1 from the bottom for the right
         * shifts, 32 - n from the bottom for the left one. Both are
         * reads of the *source*, so the shift above and this are
         * independent and the optimiser is free to order them.
         */
        const uint32_t cbit = (op == 0x16u) ? (32u - n) : (n - 1u);
        const uint16_t cy = emu_ir_emit(b, EMU_IR_SHRI, 0u, v,
                                        EMU_IR_NO_TEMP, cbit, 0u);

        emu_ir_put(b, r2, res);
        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_SHIFT, res, cy, 0u,
                          F_ARITH);
        return true;
    }

    case 0x13: { /* CMP imm5, reg2   */
        const uint16_t x = emu_ir_get(b, r2);
        const uint16_t y = emu_ir_const(b, (uint32_t)g4mh_imm5(w0));

        (void)emu_ir_emit(b, EMU_IR_SETF, EMU_IR_FS_SUB, x, y, 0u, F_ARITH);
        return true;
    }

    default:
        return false;
    }
}

/*
 * Build a block of IR starting at `pc`. Returns the number of guest
 * instructions folded in, 0 if nothing at `pc` could be lowered.
 *
 * pc is written after every instruction, as the direct translator did,
 * so that whatever runs next -- a trap, an interrupt, the interpreter
 * picking up where this left off -- sees the right address.
 */
uint32_t g4mh_ir_translate(emu_cpu_t *cpu, uint32_t pc, emu_ir_block_t *b)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;
    uint32_t cur = pc;
    uint32_t count = 0u;

    emu_ir_reset(b);
    b->start_pc = pc;
    b->has_fast = g4mh_fast_mem(c, &b->fast);
    /*
     * The peripheral window, under the RAM window's conditions -- the MPU
     * refuses both -- and once armed (g4mh_jit_bind). Stores keep the RAM
     * window's guard, which the backend tests first for both: with more
     * than one PE it is never clear, so only loads use the window then.
     */
    b->has_pt = b->has_fast && c->pt_armed && emu_ir_pt_window(c->bus, &b->pt);
#if G4MH_EXT_MPU
    g_xl_mpu = c->mpu_active;
#else
    g_xl_mpu = false;
#endif

    while (count < G4MH_IR_MAX_BLOCK_INSNS && !b->overflow) {
        uint16_t w0;

        /*
         * Before a pc a block already begins at, or did: exit to it, which
         * chains, rather than translate a second copy of the code there
         * (emu_jit_entry_known).
         */
        if (count != 0u && emu_jit_entry_known(cur)) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, cur, 0u);
            break;
        }
#if G4MH_EXT_MPU
        /*
         * Execute permission, checked as the interpreter checks it -- on
         * the first halfword, in the mode the block is keyed on -- and
         * the block ends before an instruction the MPU refuses, so the
         * interpreter raises MIP for it. Without this a block translated
         * in supervisor mode ran in user mode, and one translated before
         * an area lost its execute bit kept running.
         */
        if (EMU_UNLIKELY(c->mpu_active) &&
            !g4mh_fetch_permitted(c, cur, (c->jit_ctx & G4MH_CTX_UM) != 0u)) {
            break;
        }
#endif
        if (emu_bus_fetch16(c->bus, cur, &w0) != EMU_FAULT_NONE) {
            break;
        }
        /*
         * The width is settled before the opcode is, and by the same
         * two functions the interpreter uses. Lowering a 48-bit form as
         * a 32-bit one would not compute a wrong answer, it would
         * desynchronise the instruction stream -- so the test is on the
         * form, and only then on whether the opcode is recognised.
         */
        const uint32_t mark = b->count;
        uint32_t len = 2u;
        bool counted = false;
        bool ends = false;
        bool ok;

        if (g4mh_is_16bit(w0)) {
            ok = lower_one(b, w0, cur, &counted, &ends);
        } else {
            uint16_t w1;

            if (g4mh_insn_len(w0) != 4u ||
                emu_bus_fetch16(c->bus, cur + 2u, &w1) != EMU_FAULT_NONE) {
                break;
            }
            if (g4mh_insn_is_48(w0, w1)) {
                uint16_t w2;

                /*
                 * The one 64-bit encoding stays on the interpreter. Not
                 * because it is hard -- it is a PREPARE, which this
                 * backend declines at every width -- but because
                 * lowering it would mean this loop knowing the length in
                 * two places.
                 */
                if (g4mh_insn_is_64(w0, w1)) {
                    break;
                }
                if (emu_bus_fetch16(c->bus, cur + 4u, &w2) != EMU_FAULT_NONE) {
                    break;
                }
                len = 6u;
                ok = lower_one48(b, w0, w1, w2, cur, &ends, &counted);
            } else {
                len = 4u;
                ok = lower_one32(b, w0, w1, cur, &ends, &counted);
            }
        }

        if (!ok) {
            /*
             * Discard whatever the attempt emitted. A lowering can emit
             * part of an instruction before reaching the operand that
             * tells it to decline -- the reg2 == 0 cases above do
             * exactly that -- and a half-instruction left in the block
             * does not fail, it quietly computes something else.
             */
            b->count = mark;
            break;
        }

        cur += len;
        count++;
        if (!counted) {
            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP,
                              EMU_IR_NO_TEMP, 0u, 0u);
        }
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          cur, 0u);
        if (ends) {
            break;
        }
    }

    if (b->overflow) {
        return 0u;
    }
    b->guest_insns = count;
    return count;
}

/* ------------------------------------------------------------------ */
/* What the host's jit.c needs from this frontend                      */
/* ------------------------------------------------------------------ */

static bool g4mh_jit_is_idle(emu_cpu_t *cpu)
{
    return ((g4mh_cpu_t *)cpu)->state == EMU_STATE_WFI;
}

/*
 * Waking is the interpreter's business: a parked G4MH core restarts only
 * when a channel is pending, and deciding that means walking the INTC.
 * Returning false here leaves the framework to report WFI, and the
 * interrupt path below is what actually restarts it.
 */
static bool g4mh_jit_wake(emu_cpu_t *cpu)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;

    if (!g4mh_cpu_pending_fe(c) && g4mh_cpu_pending_irq(c) < 0) {
        return false;
    }
    c->state = EMU_STATE_RUNNING;
    c->irq_dirty = true;
    return true;
}

/*
 * Called only when irq_dirty is set: the flag is bound as the
 * framework's irq_pending (g4mh_jit_bind), which emu_jit_run tests inline
 * -- as every other frontend's is. This frontend called take_irq once a
 * block to test it itself, a call into flash whose cost moved with what
 * else the firmware held: the FXU, which CoreMark never runs, made JIT
 * CoreMark on the F746 2.7% slower by it (docs/frontend/g4mh.md).
 */
static bool g4mh_jit_take_irq(emu_cpu_t *cpu)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;

    if (!c->irq_dirty) {
        return false;
    }
    /* Cleared before the evaluation, not after; see the interpreter. */
    c->irq_dirty = false;
    if (EMU_UNLIKELY(c->pm_late != 0u)) {
        g4mh_pm_settle(c); /* a guest's last block, see ir_raise */
    }

    /*
     * FE level first, exactly as the interpreter does it -- and the
     * duplication is the point rather than an accident: this backend has
     * its own interrupt path, so anything added to the interpreter's is
     * simply absent here. That is the shape of the performance-counter
     * bug (#38) and it recurred immediately: the FEINT delivery was
     * added to the interpreter alone and the JIT, which is the default
     * backend, silently never took one. The test caught it only because
     * it asserts the *cause register* and not merely that a handler ran.
     */
    if (g4mh_cpu_pending_fe(c)) {
        c->state = EMU_STATE_RUNNING;
        g4mh_flags_pack(c); /* FEPSW is PSW, flags and all */
        (void)g4mh_cpu_take_fe(c, c->pc);
        g4mh_flags_unpack(c);
        return true;
    }

    /*
     * The priority ceiling is raised here as well as in the interpreter,
     * and this is the second time that has had to be said: this file is
     * a *separate copy* of the run loop's interrupt check, so anything
     * added there is absent here until someone adds it. FE-level
     * delivery was the first (see the note above); the ISPR ceiling is
     * the second. Both were found by a test asserting a register rather
     * than that a handler ran.
     */
    unsigned ipri = 64u;
    const int ch = g4mh_cpu_pending_irq_pri(c, &ipri);
    if (ch < 0) {
        return false;
    }
    c->state = EMU_STATE_RUNNING;

    /*
     * The rest is no longer a copy: the vector, the register bank, the
     * acknowledgement and the ceiling are g4mh_cpu_take_eiint's, which
     * the interpreter calls too. This file had needed three things added
     * to it after the interpreter had them; the bank would have been the
     * fourth.
     */
    g4mh_flags_pack(c); /* EIPSW is PSW, flags and all */
    g4mh_cpu_take_eiint(c, (uint32_t)ch, ipri, c->pc);
    g4mh_flags_unpack(c);
    return true;
}

/* Once a block, from emu_jit_run: in ITCM beside it (EMU_HOT_TEXT). */
EMU_HOT_TEXT static void g4mh_jit_count(emu_cpu_t *cpu, uint32_t n)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;

    c->retired += n;
}

extern const emu_backend_t g4mh_backend_interp;

/*
 * What a block depends on, and it is not nothing.
 *
 * This used to say "generation stays NULL: nothing is baked into a
 * block", on the ground that every translated instruction reads only its
 * own operands -- true of the instructions, and not of the *fetch*: the
 * MPU decides whether code may execute at all, by mode and by area, and
 * the translator answered that question for the whole block. So the mode,
 * MPM and SPID are the context and the MPU's entries the generation; see
 * jit_ctx in g4mh_cpu.h, and docs/jit/staleness.md for the rule.
 */
static void g4mh_jit_bind(emu_cpu_t *cpu, emu_jit_hot_t *out)
{
    g4mh_cpu_t *const c = (g4mh_cpu_t *)cpu;

    /*
     * Arm the peripheral window, once, between slices -- nothing
     * translated is running, so the flush is safe -- by RV32's rule
     * (EMU_JIT_PT_ARM_AT). Only a backend that inlines the window reads
     * has_pt -- Thumb-2 -- so on x86-64 this costs one flush.
     */
    if (EMU_UNLIKELY(!c->pt_armed) && c->bus != NULL &&
        c->bus->pt_accesses >= EMU_JIT_PT_ARM_AT) {
        c->pt_armed = true;
        emu_jit_flush();
    }
    /* A platform may have written PSW between slices. */
    g4mh_jit_ctx_refresh(c);
    g4mh_flags_unpack(c); /* the run wrapper packed on the way out */
    out->pc = &c->pc;
    out->state = &c->state;
    out->context = &c->jit_ctx;
    out->generation = &g4mh_jit_gen;
    out->irq_pending = &c->irq_dirty;
    out->charged = &c->ir_traps;
}

/*
 * After the interpreter, which is where LDSR, EIRET and FERET -- every
 * instruction that can set PSW.UM -- run: the translator declines all
 * three.
 */
static void g4mh_jit_after_interp(emu_cpu_t *cpu)
{
    g4mh_jit_ctx_refresh((g4mh_cpu_t *)cpu);
    g4mh_flags_unpack((g4mh_cpu_t *)cpu); /* and the flags, see below */
}

/*
 * The interpreter, as the framework calls it for what a block declines:
 * the flags into PSW first, since the interpreter knows no other copy;
 * after_interp unpacks them once the batch is done -- ARMv7-M's
 * a7_interp_run.
 */
static emu_run_reason_t g4mh_interp_run_for_jit(emu_cpu_t *cpu, uint32_t budget,
                                                uint32_t *retired)
{
    g4mh_flags_pack((g4mh_cpu_t *)cpu);
    return g4mh_backend_interp.run(cpu, budget, retired);
}

static const emu_backend_t g4mh_interp_for_jit = {
    .name = "interp",
    .run = g4mh_interp_run_for_jit,
};

const emu_ir_frontend_t g4mh_ir_frontend = {
    .name = "g4mh",
    .translate = g4mh_ir_translate,
    .target = &g4mh_ir_target,
    .bind = g4mh_jit_bind,
    .interp = &g4mh_interp_for_jit,
    .is_idle = g4mh_jit_is_idle,
    .wake = g4mh_jit_wake,
    .take_irq = g4mh_jit_take_irq,
    .irq_not_retired = true, /* as g4mh_run: an entry retires nothing */
    .count = g4mh_jit_count,
    .after_interp = g4mh_jit_after_interp,
    .code_bytes = G4MH_JIT_CODE_BYTES,
    /* r[0..31], pc, psw and the flags beside it */
    .diff_state_bytes = (uint32_t)offsetof(g4mh_cpu_t, jit_flags) + 4u,
};
