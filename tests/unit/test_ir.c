/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_ir.c - The optimisation passes between a frontend and a host.
 *
 * These are tested on hand-built IR rather than through a frontend, for
 * the same reason the G4MH tests are hand-assembled: a test that drove
 * the passes through the G4MH lowering would pass whenever the lowering
 * and the pass were wrong in the same direction, and the whole value of
 * a shared optimiser is that it is shared -- a bug here is a bug for
 * every frontend and every host at once.
 *
 * Each test states what the pass must *not* do as well as what it must,
 * because every one of these passes deletes code, and a pass that
 * deletes too much produces a wrong answer some distance away rather
 * than a crash.
 */

#include "tests.h"

#include "emu/emu_bus.h"
#include "emu/emu_crypto.h"
#include "emu/emu_ir.h"

#include <string.h>

/*
 * Forward declaration. The pass tests below run emu_ir_optimise, which
 * takes the target so the register-traffic pass can see which guest
 * register is hardwired to zero. Defined with the rest of the fake
 * machine further down.
 */
static const emu_ir_target_t g_fake_target;

static emu_ir_block_t g_b;

/* Instructions the backend would actually emit. */
static uint32_t live_count(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_b.count; i++) {
        if (!g_b.insn[i].dead) {
            n++;
        }
    }
    return n;
}

static uint32_t count_op(emu_ir_op_t op)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_b.count; i++) {
        if (!g_b.insn[i].dead && g_b.insn[i].op == (uint8_t)op) {
            n++;
        }
    }
    return n;
}

/*
 * Two flag-setting operations in a row with no conditional between them.
 * The first definition is dead: nothing can observe it.
 *
 * This is the case the IR exists for on a flag machine. G4MH sets Z/S/OV/CY
 * on nearly every arithmetic instruction and x86-64 needs `seto`+`lahf`
 * plus masking to materialise them, so deleting the ones nobody reads is
 * the largest single saving available to that frontend.
 */
static void test_dead_flags_removed(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);

    const uint16_t s1 = emu_ir_alu(&g_b, EMU_IR_ADD, a, b);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, s1, b, 0u,
                      EMU_IR_F_ALL); /* dead */

    const uint16_t s2 = emu_ir_alu(&g_b, EMU_IR_SUB, s1, b);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, s2, b, 0u,
                      EMU_IR_F_ALL); /* live: block exit */
    emu_ir_put(&g_b, 3u, s2);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.flags_removed, 1u);
    CHECK_EQ(count_op(EMU_IR_SETF), 1u);
    /* The arithmetic itself must survive -- only the flags were dead. */
    CHECK_EQ(count_op(EMU_IR_ADD), 1u);
    CHECK_EQ(count_op(EMU_IR_SUB), 1u);
}

/*
 * The same shape with a conditional in between. Now the first definition
 * is read, and deleting it would take a branch the wrong way.
 *
 * Without this case the pass above could be implemented as "delete every
 * SETF but the last" and still pass.
 */
static void test_flags_kept_when_read(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);

    const uint16_t s1 = emu_ir_alu(&g_b, EMU_IR_SUB, a, b);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, s1, b, 0u,
                      EMU_IR_F_ALL);
    /* MI: a read pass_cond_forward leaves a read (it forwards a SUB's
     * compare conditions to the operands, and the SETF has no reader
     * then -- test_cond_forwarded) */
    const uint16_t c = emu_ir_emit(&g_b, EMU_IR_GETCOND, EMU_IR_C_MI,
                                   EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u);
    emu_ir_put(&g_b, 4u, c);

    const uint16_t s2 = emu_ir_alu(&g_b, EMU_IR_ADD, a, b);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, s2, b, 0u,
                      EMU_IR_F_ALL);
    emu_ir_put(&g_b, 3u, s2);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.flags_removed, 0u);
    CHECK_EQ(count_op(EMU_IR_SETF), 2u);
}

/*
 * A flag definition at the end of a block is live even though nothing in
 * the block reads it: the next block, an interrupt handler and the
 * debugger can all see the guest's flag word.
 *
 * Checked by asking for a live-out set of nothing and seeing the count
 * change -- which is what proves the parameter is honoured rather than
 * ignored.
 */
static void test_flags_live_out(void)
{
    emu_ir_reset(&g_b);
    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t s = emu_ir_alu(&g_b, EMU_IR_ADD, a, a);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, s, a, 0u, EMU_IR_F_ALL);
    emu_ir_put(&g_b, 2u, s);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.flags_removed, 0u);

    /* Same block, but the frontend proved no later reader exists. */
    emu_ir_reset(&g_b);
    const uint16_t a2 = emu_ir_get(&g_b, 1u);
    const uint16_t s2 = emu_ir_alu(&g_b, EMU_IR_ADD, a2, a2);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, s2, a2, 0u,
                      EMU_IR_F_ALL);
    emu_ir_put(&g_b, 2u, s2);

    emu_ir_optimise(&g_b, &g_fake_target, 0u, &st);
    CHECK_EQ(st.flags_removed, 1u);
}

/*
 * A guest register read straight after it was written comes from the
 * temp, not from memory.
 *
 * This is the measured register-file round trip: a quarter to a third of
 * adjacent instruction pairs in this project's guests are data
 * dependent, and each emits a store immediately followed by a load of
 * the same slot.
 */
static void test_redundant_get_elided(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);
    const uint16_t s = emu_ir_alu(&g_b, EMU_IR_ADD, a, b);
    emu_ir_put(&g_b, 3u, s);

    /* The next guest instruction reads r3 back. */
    const uint16_t reread = emu_ir_get(&g_b, 3u);
    const uint16_t s2 = emu_ir_alu(&g_b, EMU_IR_XOR, reread, a);
    emu_ir_put(&g_b, 4u, s2);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.gets_removed, 1u);
    /* Two real loads remain: r1 and r2. */
    CHECK_EQ(count_op(EMU_IR_GET), 2u);
    /*
     * And the reload became nothing at all rather than a MOV -- the
     * value pass sweeps it up once the operand is taken directly.
     */
    CHECK_EQ(count_op(EMU_IR_MOV), 0u);
}

/*
 * A guest register written twice with nothing observable in between
 * needs only the second store...
 */
static void test_dead_put_removed(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t x = emu_ir_alu(&g_b, EMU_IR_ADD, a, a);
    emu_ir_put(&g_b, 5u, x); /* dead: overwritten below */
    const uint16_t y = emu_ir_alu(&g_b, EMU_IR_XOR, a, a);
    emu_ir_put(&g_b, 5u, y);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.puts_removed, 1u);
    CHECK_EQ(count_op(EMU_IR_PUT), 1u);
}

/*
 * ...and neither may a *faulting* memory operation be stepped over.
 *
 * A store to a register followed by a second store to the same register
 * looks like a dead first store -- unless what sits between them can
 * trap, because then the second never runs and the first is the value
 * the trap handler reads.
 *
 * riscv-tests' rv32mi/ma_addr is exactly this shape:
 *
 *     addi t1, s0, 1     ; t1 = the address about to fault
 *     lh   t1, 1(s0)     ; traps; never writes t1
 *
 * and its handler compares mtval against t1. Deleting the first store
 * left t1 stale and failed one sub-test, while the other 76 riscv-tests,
 * the architecture suite, isatest and every unit test here passed.
 */
static void test_put_kept_across_faulting_load(void)
{
    emu_ir_reset(&g_b);

    const uint16_t base = emu_ir_get(&g_b, 1u);
    const uint16_t addr =
        emu_ir_alu(&g_b, EMU_IR_ADD, base, emu_ir_const(&g_b, 1u));
    emu_ir_put(&g_b, 6u, addr); /* must survive */

    /* The load writes the same guest register, and can fault. */
    emu_ir_put(&g_b, 6u,
               emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(2u, 1u), base,
                           EMU_IR_NO_TEMP, 1u, 0u));

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.puts_removed, 0u);
    CHECK_EQ(count_op(EMU_IR_PUT), 2u);
}

/*
 * ...but a helper call in between can read the register file, so the
 * first store has to stay.
 *
 * This is the case that separates a correct pass from one that just
 * counts stores per register, and it is the direction that produces a
 * wrong answer rather than slow code.
 */
static void test_put_kept_across_helper(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t x = emu_ir_alu(&g_b, EMU_IR_ADD, a, a);
    emu_ir_put(&g_b, 5u, x);
    (void)emu_ir_emit(&g_b, EMU_IR_HELPER, 0u, a, EMU_IR_NO_TEMP, 0u, 0u);
    const uint16_t y = emu_ir_alu(&g_b, EMU_IR_XOR, a, a);
    emu_ir_put(&g_b, 5u, y);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.puts_removed, 0u);
    CHECK_EQ(count_op(EMU_IR_PUT), 2u);
}

/* ------------------------------------------------------------------ */
/* The pc is a register too                                            */
/* ------------------------------------------------------------------ */

#define NOT EMU_IR_NO_TEMP

static void setpc(uint32_t pc)
{
    (void)emu_ir_emit(&g_b, EMU_IR_SETPC, 0u, NOT, NOT, pc, 0u);
}

/* The pc values the surviving SETPCs write, in order, as a bitmap of
 * which of up to 32 emitted ones are still live. A block that ends in
 * one ends in an exit to the same constant instead (pass_tail_exit):
 * the tests of such blocks count that exit beside this. */
static uint32_t live_setpcs(void)
{
    uint32_t map = 0u;
    uint32_t k = 0u;

    for (uint32_t i = 0; i < g_b.count; i++) {
        if (g_b.insn[i].op == (uint8_t)EMU_IR_SETPC) {
            if (!g_b.insn[i].dead) {
                map |= 1u << k;
            }
            k++;
        }
    }
    return map;
}

/* A target whose register 15 *is* the pc, as ARMv7-M's is. */
static uint32_t pcreg_offset(uint32_t n)
{
    return n * 4u;
}

static const emu_ir_target_t g_pcreg_target = {
    .reg_offset = pcreg_offset,
    .pc_offset = 15u * 4u,
};

/*
 * One SETPC per guest instruction is what a frontend emits, and between
 * two instructions that cannot fault only the later one matters.
 */
static void test_dead_setpc_removed(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);

    setpc(0x1000u); /* dead */
    emu_ir_put(&g_b, 2u, emu_ir_alu(&g_b, EMU_IR_ADD, a, a));
    setpc(0x1004u); /* dead */
    emu_ir_put(&g_b, 3u, emu_ir_alu(&g_b, EMU_IR_XOR, a, a));
    setpc(0x1008u); /* the block ends here: the dispatcher reads it */

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.setpcs_removed, 2u);
    CHECK_EQ(live_setpcs(), 0x0u);
    CHECK_EQ(count_op(EMU_IR_EXIT), 1u); /* the third, as the exit */
}

/*
 * A block that stops without a jump ends in its last pc write, and that
 * write becomes an exit to the same constant, which a backend can chain:
 * PowerPC Whetstone's capped blocks went through the dispatcher 46,500
 * times. Not a computed write, which no backend can chain; and not
 * after an exit that always leaves, where the write is never reached and
 * an exit would take a chain slot for nothing.
 */
static void test_tail_setpc_becomes_an_exit(void)
{
    emu_ir_opt_stats_t st;
    const emu_ir_insn_t *last = NULL;

    emu_ir_reset(&g_b);
    emu_ir_put(&g_b, 2u, emu_ir_get(&g_b, 1u));
    setpc(0x3004u);
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    for (uint32_t i = 0; i < g_b.count; i++) {
        if (!g_b.insn[i].dead) {
            last = &g_b.insn[i];
        }
    }
    CHECK(last != NULL);
    if (last != NULL) {
        CHECK_EQ(last->op, (uint32_t)EMU_IR_EXIT);
        CHECK_EQ(last->a, (uint32_t)EMU_IR_NO_TEMP);
        CHECK_EQ(last->imm, 0x3004u);
        CHECK_EQ(last->aux, 0u); /* a constant exit, not a computed jump */
    }
    CHECK_EQ(st.tail_exits, 1u);

    /* A computed pc: left alone. */
    emu_ir_reset(&g_b);
    (void)emu_ir_emit(&g_b, EMU_IR_SETPC, 0u, emu_ir_get(&g_b, 1u),
                      EMU_IR_NO_TEMP, 0u, 0u);
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.tail_exits, 0u);

    /* After an exit that always leaves: left alone. */
    emu_ir_reset(&g_b);
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                      0x4000u, 0u);
    setpc(0x3008u);
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.tail_exits, 0u);
}

/*
 * ...but anything that can fault, or call out, sees the pc -- and that
 * is the direction that produces a wrong answer: a trap recorded at the
 * address of an *earlier* instruction, which a handler then returns to.
 *
 * One case per observer, because the list is a list and the failure
 * mode of a list is a member left off it.
 */
static void test_setpc_kept_before_each_observer(void)
{
    static const emu_ir_op_t k_obs[] = {
        EMU_IR_LOAD,      EMU_IR_STORE,     EMU_IR_HELPER,
        EMU_IR_HELPER_TRAP, EMU_IR_BITOP_SET, EMU_IR_BITOP_CLR,
        EMU_IR_BITOP_INV, EMU_IR_BITOP_TST,
    };

    for (uint32_t k = 0; k < sizeof(k_obs) / sizeof(k_obs[0]); k++) {
        emu_ir_reset(&g_b);

        const uint16_t a = emu_ir_get(&g_b, 1u);

        setpc(0x2000u); /* must survive: the observer runs under it */
        (void)emu_ir_emit(&g_b, k_obs[k], EMU_IR_MEM_AUX(4u, 0u), a, a, 0u,
                          0u);
        setpc(0x2004u);

        emu_ir_opt_stats_t st;
        emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

        CHECK_EQ(st.setpcs_removed, 0u);
        CHECK_EQ(live_setpcs(), 0x1u);
        CHECK_EQ(count_op(EMU_IR_EXIT), 1u); /* the second, as the exit */
    }
}

/*
 * RETIREs between two observation points become one, carrying the sum,
 * and it sits inside its own stretch -- before the observer that ends
 * it, where the count is read.
 *
 * Which RETIRE of a stretch carries the sum does not matter, and a
 * mutant keeping the first rather than the last passes this, correctly:
 * nothing between them reads the count. What matters is that none is
 * carried across an observer, which is the next test, and that the
 * totals are right at each one, which is this.
 */
static void retire(void)
{
    (void)emu_ir_emit(&g_b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                      0u, 0u);
}

static void test_retire_merged_between_observers(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);

    retire();
    retire();
    retire();
    const uint32_t at_load = g_b.count;

    (void)emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u), a,
                      EMU_IR_NO_TEMP, 0u, 0u);
    retire();
    retire();
    const uint32_t at_exit = g_b.count;

    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                      0x3000u, 0u);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.retires_merged, 3u);

    uint32_t live = 0u;
    uint32_t total = 0u;

    for (uint32_t i = 0; i < g_b.count; i++) {
        const emu_ir_insn_t *const in = &g_b.insn[i];

        if (in->dead || in->op != (uint8_t)EMU_IR_RETIRE) {
            continue;
        }
        live++;
        total += in->imm;
        if (live == 1u) {
            CHECK_EQ(in->imm, 3u);
            CHECK(i < at_load);
        } else {
            CHECK_EQ(in->imm, 2u);
            CHECK(i > at_load && i < at_exit);
        }
    }
    CHECK_EQ(live, 2u);
    CHECK_EQ(total, 5u);
}

/* ...and no RETIRE is carried across any observer, one case for each. */
static void test_retire_not_merged_across_an_observer(void)
{
    static const emu_ir_op_t k_obs[] = {
        EMU_IR_LOAD,      EMU_IR_STORE,     EMU_IR_HELPER,
        EMU_IR_HELPER_TRAP, EMU_IR_BITOP_SET, EMU_IR_BITOP_CLR,
        EMU_IR_BITOP_INV, EMU_IR_BITOP_TST, EMU_IR_EXIT_IF,
    };

    for (uint32_t k = 0; k < sizeof(k_obs) / sizeof(k_obs[0]); k++) {
        emu_ir_reset(&g_b);

        const uint16_t a = emu_ir_get(&g_b, 1u);
        const uint8_t aux = (k_obs[k] == EMU_IR_EXIT_IF)
                                ? (uint8_t)EMU_IR_C_EQ
                                : EMU_IR_MEM_AUX(4u, 0u);

        retire();
        (void)emu_ir_emit(&g_b, k_obs[k], aux, a, a, 0x2000u, 0u);
        retire();

        emu_ir_opt_stats_t st;
        emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
        CHECK_EQ(st.retires_merged, 0u);
    }
}

/* EXIT writes the pc, so a SETPC straight before it wrote it for nobody. */
static void test_setpc_dead_before_exit(void)
{
    emu_ir_reset(&g_b);

    setpc(0x3000u);
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, NOT, NOT, 0x4000u, 0u);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.setpcs_removed, 1u);
    CHECK_EQ(live_setpcs(), 0x0u);
    CHECK_EQ(count_op(EMU_IR_EXIT), 1u);
}

/*
 * A conditional exit passes the question through, in both directions.
 *
 * Taken, it writes the pc; not taken, the next SETPC does. So the one
 * before it is dead -- unless the fall-through path reaches something
 * that can fault first, and then it is the address that fault records.
 * The second half is the case a pass that treated EXIT_IF as an
 * overwrite would get wrong, and the first is the one a pass that
 * treated it as an observer would simply never optimise.
 */
static void test_setpc_across_conditional_exit(void)
{
    emu_ir_opt_stats_t st;

    emu_ir_reset(&g_b);
    uint16_t a = emu_ir_get(&g_b, 1u);

    setpc(0x5000u); /* dead either way */
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, (uint8_t)EMU_IR_C_EQ, a, a,
                      0x6000u, 0u);
    setpc(0x5004u);
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.setpcs_removed, 1u);
    CHECK_EQ(live_setpcs(), 0x0u);
    CHECK_EQ(count_op(EMU_IR_EXIT), 1u); /* 0x5004, as the exit */

    emu_ir_reset(&g_b);
    a = emu_ir_get(&g_b, 1u);

    setpc(0x5000u); /* the load below faults at this address */
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, (uint8_t)EMU_IR_C_EQ, a, a,
                      0x6000u, 0u);
    emu_ir_put(&g_b, 2u,
               emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u), a, NOT,
                           0u, 0u));
    setpc(0x5004u);
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.setpcs_removed, 0u);
    CHECK_EQ(live_setpcs(), 0x1u);
    CHECK_EQ(count_op(EMU_IR_EXIT), 1u); /* 0x5004, as the exit */
}

/*
 * Where a guest register is the pc, reading that register reads the pc.
 *
 * ARMv7-M ends a block with EXIT on `GET r15` after something has
 * written it. EXIT overwrites the pc, so without this the SETPC is
 * deleted as dead and the GET hands EXIT whatever was there before.
 * Register 14 is the control: same shape, not the pc, deleted.
 */
static void test_setpc_kept_when_a_register_reads_it(void)
{
    emu_ir_opt_stats_t st;

    emu_ir_reset(&g_b);
    setpc(0x7000u);
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, emu_ir_get(&g_b, 15u), NOT, 0u,
                      0u);
    emu_ir_optimise(&g_b, &g_pcreg_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.setpcs_removed, 0u);
    CHECK_EQ(live_setpcs(), 0x1u);

    emu_ir_reset(&g_b);
    setpc(0x7000u);
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, emu_ir_get(&g_b, 14u), NOT, 0u,
                      0u);
    emu_ir_optimise(&g_b, &g_pcreg_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.setpcs_removed, 1u);
    CHECK_EQ(live_setpcs(), 0x0u);
}

/*
 * The register that is the pc, read on both sides of a SETPC: the second
 * read is the new pc and must not be forwarded from the first. It was
 * -- pass_reg_traffic knew SETPC as nothing but a pc write -- and then
 * pass_dead_puts, seeing no read of r15 after it, deleted the SETPC as
 * overwritten. fuzz-ir's `pc-register-forwarded-across-setpc`.
 *
 * Register 14 is the control: read twice across the same SETPC, it is
 * forwarded, and the SETPC goes.
 */
static void test_pc_register_not_forwarded_across_setpc(void)
{
    for (uint32_t r = 14u; r <= 15u; r++) {
        emu_ir_opt_stats_t st;

        emu_ir_reset(&g_b);
        emu_ir_put(&g_b, 1u, emu_ir_get(&g_b, r));
        setpc(0x7004u);
        emu_ir_put(&g_b, 2u, emu_ir_get(&g_b, r));
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, NOT, NOT, 0x7008u, 0u);
        emu_ir_optimise(&g_b, &g_pcreg_target, EMU_IR_F_ALL, &st);

        CHECK_EQ(st.gets_removed, r == 15u ? 0u : 1u);
        CHECK_EQ(count_op(EMU_IR_GET), r == 15u ? 2u : 1u);
        CHECK_EQ(live_setpcs(), r == 15u ? 0x1u : 0x0u);
    }
}

/* With no target there is no telling which GET reads the pc. */
static void test_setpc_untouched_without_a_target(void)
{
    emu_ir_reset(&g_b);
    setpc(0x8000u);
    setpc(0x8004u);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, NULL, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.setpcs_removed, 0u);
    CHECK_EQ(live_setpcs(), 0x1u);
    CHECK_EQ(count_op(EMU_IR_EXIT), 1u); /* 0x8004, as the exit */
}

#undef NOT

/*
 * A helper may also write the register file, so a read after one cannot
 * be served from a temp captured before it.
 */
static void test_get_not_elided_across_helper(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    emu_ir_put(&g_b, 3u, a);
    (void)emu_ir_emit(&g_b, EMU_IR_HELPER, 0u, a, EMU_IR_NO_TEMP, 0u, 0u);
    const uint16_t reread = emu_ir_get(&g_b, 3u);
    emu_ir_put(&g_b, 4u, reread);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.gets_removed, 0u);
    CHECK_EQ(count_op(EMU_IR_GET), 2u);
}

/*
 * A computed value nothing consumes goes, but one consumed only by a
 * store stays. The first is what makes the other passes pay; the second
 * is the way a dead-value pass most easily becomes a wrong-answer bug.
 */
static void test_dead_values(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    (void)emu_ir_alu(&g_b, EMU_IR_ADD, a, a); /* nothing reads it */
    const uint16_t keep = emu_ir_alu(&g_b, EMU_IR_XOR, a, a);
    emu_ir_put(&g_b, 2u, keep);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.dead_removed, 1u);
    CHECK_EQ(count_op(EMU_IR_ADD), 0u);
    CHECK_EQ(count_op(EMU_IR_XOR), 1u);
    CHECK_EQ(count_op(EMU_IR_PUT), 1u);
}

/*
 * A load nothing reads is still executed.
 *
 * **This is the shape, and it has to be exact to mean anything.** The
 * load's own PUT is overwritten by the next instruction with no load,
 * store, helper or exit in between -- so the dead-store pass removes it,
 * correctly, and the load is then a value with no reader. A test that
 * put anything observable between the two would keep the PUT alive and
 * pass whether or not a LOAD counts as having an effect.
 *
 * It does: it can fault, and on a device it acts. `(void)UART->DR;
 * return 0;` compiles to exactly this.
 */
static void test_unread_load_is_kept(void)
{
    emu_ir_reset(&g_b);

    const uint16_t base = emu_ir_get(&g_b, 1u);

    emu_ir_put(&g_b, 5u,
               emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u), base,
                           EMU_IR_NO_TEMP, 0u, 0u));
    emu_ir_put(&g_b, 5u, emu_ir_const(&g_b, 0u)); /* li a5, 0 */

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    /* The first store really was dead, or this proves nothing... */
    CHECK_EQ(st.puts_removed, 1u);
    CHECK_EQ(count_op(EMU_IR_PUT), 1u);
    /* ...and the load it carried is still there. */
    CHECK_EQ(count_op(EMU_IR_LOAD), 1u);
}

/*
 * The same for the floating-point operations that raise flags, and not
 * for the two that only move bits. A comparison is sometimes executed
 * for its invalid flag and nothing else.
 */
static void test_unread_fp_keeps_its_flags(void)
{
    static const emu_ir_op_t raises[] = {
        EMU_IR_FADD, EMU_IR_FSUB, EMU_IR_FMUL,      EMU_IR_FDIV,
        EMU_IR_FMIN, EMU_IR_FMAX, EMU_IR_FCMP,      EMU_IR_FSQRT,
        EMU_IR_FCVT_TO_I,         EMU_IR_FCVT_FROM_I};
    static const emu_ir_op_t moves[] = {EMU_IR_FSGNJ, EMU_IR_FCLASS};

    for (size_t i = 0; i < sizeof(raises) / sizeof(raises[0]); i++) {
        emu_ir_reset(&g_b);
        const uint16_t x = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        (void)emu_ir_emit(&g_b, raises[i], 0u, x, x, 0u, 0u);

        emu_ir_opt_stats_t st;
        emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
        CHECK_EQ(count_op(raises[i]), 1u);
    }
    for (size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); i++) {
        emu_ir_reset(&g_b);
        const uint16_t x = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        (void)emu_ir_emit(&g_b, moves[i], 0u, x, x, 0u, 0u);

        emu_ir_opt_stats_t st;
        emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
        CHECK_EQ(count_op(moves[i]), 0u);
    }
}

/*
 * And the rule behind both: an operation is removable only if it is on
 * the list of pure ones. Every operation in the enumeration is offered
 * unread, and exactly the listed ones may go.
 *
 * The list is repeated here on purpose. One written from the pass would
 * agree with the pass; this is the second copy that has to be edited
 * for a new operation to become removable, and "kept" is the answer for
 * one nobody has considered.
 */
/*
 * Every operation has a name in emu_ir_op_name, which fuzz-ir's dumps,
 * the byte statistics and the loop census print by: the DSP's had none
 * at first, and a count of them in fuzz-ir's corpus read 0 of "?"s.
 */
static void test_every_op_is_named(void)
{
    for (unsigned op = 0u; op < (unsigned)EMU_IR_OP_COUNT; op++) {
        const char *const n = emu_ir_op_name((uint8_t)op);

        if (n == NULL || strcmp(n, "?") == 0) {
            printf("  op %u has no name\n", op);
        }
        CHECK(n != NULL && strcmp(n, "?") != 0);
    }
}

static void test_only_pure_ops_are_removable(void)
{
    static const emu_ir_op_t pure[] = {
        EMU_IR_GET,     EMU_IR_CONST,   EMU_IR_MOV,     EMU_IR_ADD,
        EMU_IR_SUB,     EMU_IR_AND,     EMU_IR_OR,      EMU_IR_XOR,
        EMU_IR_SHL,     EMU_IR_SHR,     EMU_IR_SAR,     EMU_IR_ROTL,
        EMU_IR_MUL,     EMU_IR_MULHS,   EMU_IR_MULHU,   EMU_IR_DIVS,
        EMU_IR_DIVU,    EMU_IR_REMS,    EMU_IR_REMU,    EMU_IR_MAC,
        EMU_IR_ADDI,    EMU_IR_ANDI,    EMU_IR_ORI,     EMU_IR_XORI,
        EMU_IR_SHLI,    EMU_IR_SHRI,    EMU_IR_SARI,    EMU_IR_ROTLI,
        EMU_IR_NEG,     EMU_IR_NOT,     EMU_IR_BSWAP32, EMU_IR_BSWAP16,
        EMU_IR_HSWAP,   EMU_IR_CLZ,     EMU_IR_CTZ,     EMU_IR_POPCNT,
        EMU_IR_CLMUL,   EMU_IR_AESSB,   EMU_IR_SM4SB,
        EMU_IR_BEXT,    EMU_IR_BSET,    EMU_IR_BCLR,    EMU_IR_BINV,
        EMU_IR_SEXT8,   EMU_IR_SEXT16,  EMU_IR_ZEXT8,   EMU_IR_ZEXT16,
        EMU_IR_GETCOND, EMU_IR_SETCC,   EMU_IR_SELECT,  EMU_IR_FGET,
        EMU_IR_FSGNJ,   EMU_IR_FCLASS,  EMU_IR_CMP3,    EMU_IR_SMUL16,
        EMU_IR_QADD,    EMU_IR_QSUB,    EMU_IR_SPAN_LD};
    unsigned removed = 0;

    for (unsigned op = (unsigned)EMU_IR_NOP + 1u; op < (unsigned)EMU_IR_OP_COUNT;
         op++) {
        bool listed = false;

        for (size_t i = 0; i < sizeof(pure) / sizeof(pure[0]); i++) {
            listed = listed || ((unsigned)pure[i] == op);
        }

        /*
         * One instruction defining a temp nothing reads, and nothing
         * else. Built by hand rather than through emu_ir_emit, which
         * would refuse some of these operand shapes; the pass looks at
         * the operation and the destination and that is all.
         */
        emu_ir_reset(&g_b);
        const uint16_t x = emu_ir_get(&g_b, 1u);
        const uint16_t t = emu_ir_alu(&g_b, EMU_IR_ADD, x, x);

        g_b.insn[g_b.count - 1u].op = (uint8_t)op;
        (void)t;

        emu_ir_opt_stats_t st;
        emu_ir_optimise(&g_b, &g_fake_target, 0u, &st);

        const bool gone = g_b.insn[g_b.count - 1u].dead;

        if (gone != listed) {
            printf("  op %u: %s, and it is %s the pure list\n", op,
                   gone ? "removed" : "kept", listed ? "on" : "not on");
        }
        CHECK_EQ(gone, listed);
        removed += gone ? 1u : 0u;
    }
    /* All fifty were reached: a loop that removed nothing would agree
     * with an empty list just as well. */
    CHECK_EQ(removed, (unsigned)(sizeof(pure) / sizeof(pure[0])));
}

/*
 * A frontend with no condition flags at all -- RISC-V -- must pay
 * nothing. No SETF is ever emitted, so there is nothing for the flag
 * pass to find, and the register passes still apply.
 */
static void test_flagless_frontend(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);
    const uint16_t s = emu_ir_alu(&g_b, EMU_IR_ADD, a, b);
    emu_ir_put(&g_b, 3u, s);
    const uint16_t reread = emu_ir_get(&g_b, 3u);
    emu_ir_put(&g_b, 4u, reread);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    CHECK_EQ(st.flags_removed, 0u);
    CHECK_EQ(st.gets_removed, 1u);
    CHECK(live_count() < g_b.count);
}

/*
 * Reader counts, which a backend needs before it can fuse.
 *
 * The property that matters is that the count is taken *after*
 * everything that deletes code: a value whose only reader was itself
 * removed must come out at zero, not one. A fusion trusting a stale
 * count would fold a value into an instruction and leave the original
 * emitted too -- computing it twice, which is worse than not fusing.
 */
static void test_use_counts(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    /* One reader: the shift below. */
    const uint16_t sh =
        emu_ir_emit(&g_b, EMU_IR_SHLI, 0u, a, EMU_IR_NO_TEMP, 4u, 0u);
    emu_ir_put(&g_b, 2u, emu_ir_alu(&g_b, EMU_IR_ADD, a, sh));

    /* Two readers. */
    const uint16_t t = emu_ir_get(&g_b, 3u);
    emu_ir_put(&g_b, 4u, emu_ir_alu(&g_b, EMU_IR_XOR, t, t));

    /*
     * A value with one live reader and one dead one. This is the case
     * that discriminates: counted before the deletions it has two
     * readers, after them one -- and a fusion that trusted the former
     * would decline to fold something it safely could, or worse, fold
     * something it could not.
     */
    const uint16_t shared = emu_ir_alu(&g_b, EMU_IR_ADD, a, a);
    emu_ir_put(&g_b, 5u, shared); /* live reader */
    (void)emu_ir_alu(&g_b, EMU_IR_SUB, shared, a); /* dead reader */

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    uint32_t sh_uses = 0u, t_uses = 0u, shared_uses = 0u;

    for (uint32_t i = 0; i < g_b.count; i++) {
        const emu_ir_insn_t *const in = &g_b.insn[i];

        if (in->dead) {
            continue;
        }
        if (in->dst == sh) {
            sh_uses = in->uses;
        }
        if (in->dst == t) {
            t_uses = in->uses;
        }
        if (in->dst == shared) {
            shared_uses = in->uses;
        }
    }

    CHECK_EQ(sh_uses, 1u); /* exactly the fusion candidate */
    CHECK_EQ(t_uses, 2u); /* read twice by one instruction */
    /* One live reader, not two: the dead one must not be counted. */
    CHECK_EQ(shared_uses, 1u);
    CHECK(st.single_use > 0u);
}

/*
 * Overflowing the block must be reported and must leave the passes
 * alone: a partially built block is not a correct one, and optimising it
 * would produce something that looked runnable.
 */
static void test_overflow_not_optimised(void)
{
    emu_ir_reset(&g_b);
    for (uint32_t i = 0; i < EMU_IR_MAX_INSNS + 4u; i++) {
        (void)emu_ir_const(&g_b, i);
    }
    CHECK(g_b.overflow);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.dead_removed, 0u);
}

/* ------------------------------------------------------------------ */
/* Lowering, executed                                                  */
/* ------------------------------------------------------------------ */

/*
 * The stand-in guest below is **not** x86-specific and must not be
 * guarded as if it were. It was, and that is what stopped `-DEMU_JIT=OFF`
 * building at all: `test_fp_semantics` and `test_fp_box_reference` test
 * the IR *interpreter*, are called unconditionally from main(), and need
 * this type -- so a build with no JIT lost the type and kept the callers.
 * Only the lowering tests below need the guard.
 */
#include <stddef.h>

/*
 * A stand-in guest, laid out the way a real frontend's state is: a
 * register file, a flag word and a pc, reached by byte offset.
 *
 * The point of these tests is that the emitted bytes are *run*. A
 * lowering can be read and reviewed and still encode the wrong ModRM
 * byte -- and a wrong ModRM does not fail to assemble, it addresses
 * something else. Nothing short of executing it says otherwise.
 */
typedef struct {
    uint32_t r[16];
    uint32_t flags;
    uint32_t pc;
    /*
     * The FP register file, 64 bits wide -- as RV32's is once D widens
     * FLEN, and which is the only width at which EMU_IR_FP_BOX means
     * anything. A test whose file was 32 bits could set the flag and
     * observe nothing, which is the shape of a test that passes against
     * the bug it covers.
     */
    uint64_t f[16];
    uint32_t fe; /* accumulated EMU_IR_FE_* flags */
    /* A data TLB for the probe test, and the store guard beside it. */
    emu_dtlb_entry_t tlb[1024];
    uint8_t guard;
} fake_cpu_t;

/* All-ones in the upper half: what a single-precision value carries. */
#define F_BOXED(v) (UINT64_C(0xFFFFFFFF00000000) | (v))

#define FAKE_F_Z (1u << 0)
#define FAKE_F_S (1u << 1)
#define FAKE_F_V (1u << 2)
#define FAKE_F_C (1u << 3)

static uint32_t fake_reg_offset(uint32_t n)
{
    return (uint32_t)offsetof(fake_cpu_t, r) + n * 4u;
}

static bool fake_reg_is_zero(uint32_t n)
{
    return n == 0u;
}

static uint32_t fake_freg_offset(uint32_t n)
{
    return (uint32_t)(offsetof(fake_cpu_t, f) + n * sizeof(uint64_t));
}

/* How often a block handed its flags over: a call with none changes no `fe`. */
static unsigned g_fake_fp_flag_calls;

static void fake_fp_flags(emu_cpu_t *cpu, uint32_t flags)
{
    g_fake_fp_flag_calls++;
    ((fake_cpu_t *)(void *)cpu)->fe |= flags;
}

/*
 * A tiny guest memory, so the memory operations can be lowered and run
 * rather than declined. Deliberately not the real bus: what is under
 * test is the lowering's call sequence and its trap path, not any
 * frontend's address map.
 */
static uint8_t g_mem[256];

/* How often the lowering fell back, for the tests that ask whether it did. */
static unsigned g_fake_loads;
static unsigned g_fake_stores;

static uint32_t fake_load(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                          uint32_t *out)
{
    (void)cpu;
    g_fake_loads++;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);

    if (addr + size > sizeof(g_mem)) {
        return 1u; /* "trapped" */
    }
    uint32_t v = 0u;
    for (uint32_t i = 0; i < size; i++) {
        v |= (uint32_t)g_mem[addr + i] << (8u * i);
    }
    if ((spec & EMU_IR_MEM_SIGNED) != 0u && size < 4u) {
        const uint32_t sign = 1u << (size * 8u - 1u);
        if ((v & sign) != 0u) {
            v |= ~((sign << 1u) - 1u);
        }
    }
    *out = v;
    return 0u;
}

static uint32_t fake_store(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                           uint32_t val)
{
    (void)cpu;
    g_fake_stores++;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);

    if (addr + size > sizeof(g_mem)) {
        return 1u;
    }
    for (uint32_t i = 0; i < size; i++) {
        g_mem[addr + i] = (uint8_t)(val >> (8u * i));
    }
    return 0u;
}

/* EMU_IR_SPAN's: g_mem again, from an address that ends a page inside it. */
#define SPAN_BASE 0x5F80u
static unsigned g_fake_spans;

static void *fake_span(emu_cpu_t *cpu, uint32_t addr, uint32_t imm)
{
    (void)cpu;
    g_fake_spans++;
    if ((addr & (EMU_IR_SPAN_ALIGN(imm) - 1u)) != 0u || addr < SPAN_BASE ||
        addr - SPAN_BASE > sizeof(g_mem) - EMU_IR_SPAN_BYTES(imm)) {
        return NULL;
    }
    return &g_mem[addr - SPAN_BASE];
}

static const emu_ir_target_t g_fake_target = {
    .reg_offset = fake_reg_offset,
    .flags_offset = (uint32_t)offsetof(fake_cpu_t, flags),
    .flag_bit = {FAKE_F_Z, FAKE_F_S, FAKE_F_V, FAKE_F_C},
    .reg_is_zero = fake_reg_is_zero,
    .pc_offset = (uint32_t)offsetof(fake_cpu_t, pc),
    .helpers = NULL,
    .helper_count = 0u,
    .load = fake_load,
    .store = fake_store,
    .span = fake_span,
    .freg_offset = fake_freg_offset,
    .fp_flags = fake_fp_flags,
};

/*
 * pass_cond_forward: a GETCOND straight after a SUB's SETF is the compare
 * of its operands. Checked by value against the block as built, run by
 * the interpreter, on operands where S and V differ (INT_MIN - 1
 * overflows: LT is true and the result's sign is not), for each of the
 * ten compare conditions -- and that it did happen, and did not where
 * the target has no V or a helper sits between.
 */
static emu_ir_block_t g_b_built;

static void cond_block(uint8_t cond, bool helper_between)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);

    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, a, b, 0u, EMU_IR_F_ALL);
    if (helper_between) {
        (void)emu_ir_emit(&g_b, EMU_IR_HELPER, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u);
    }
    const uint16_t c =
        emu_ir_emit(&g_b, EMU_IR_GETCOND, cond, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u);
    emu_ir_put(&g_b, 4u, c);
}

static void test_cond_forwarded(void)
{
    static const uint32_t pairs[][2] = {
        {0x80000000u, 1u}, {0x7FFFFFFFu, 0xFFFFFFFFu}, {5u, 5u}, {0u, 1u},
        {1u, 0u}, {0xFFFFFFFFu, 0u}, {0u, 0xFFFFFFFFu}, {0x80000000u, 0x80000000u},
    };
    static const uint8_t conds[] = {
        EMU_IR_C_EQ, EMU_IR_C_NE, EMU_IR_C_LT, EMU_IR_C_GE, EMU_IR_C_LTU,
        EMU_IR_C_GEU, EMU_IR_C_LE, EMU_IR_C_GT, EMU_IR_C_LEU, EMU_IR_C_GTU,
    };

    for (uint32_t k = 0; k < sizeof(conds); k++) {
        for (uint32_t p = 0; p < sizeof(pairs) / sizeof(pairs[0]); p++) {
            fake_cpu_t want, got;

            cond_block(conds[k], false);
            g_b_built = g_b;
            memset(&want, 0, sizeof(want));
            want.r[1] = pairs[p][0];
            want.r[2] = pairs[p][1];
            got = want;
            CHECK(emu_ir_interp(&g_b_built, (emu_cpu_t *)&want, &g_fake_target, NULL));

            emu_ir_opt_stats_t st;

            emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
            CHECK_EQ(st.conds_forwarded, 1u);
            CHECK_EQ(count_op(EMU_IR_GETCOND), 0u);
            CHECK(emu_ir_interp(&g_b, (emu_cpu_t *)&got, &g_fake_target, NULL));
            CHECK_EQ(got.r[4], want.r[4]);
            CHECK_EQ(got.flags, want.flags); /* the SETF still ran */
        }
    }
}

/* A target whose r9 is its flag word. */
static uint32_t flags_r9_offset(uint32_t n)
{
    return (n == 9u) ? (uint32_t)offsetof(fake_cpu_t, flags) : fake_reg_offset(n);
}

/*
 * And after an ADD's: Z and S are the sum's, and the carry is the sum below
 * either operand, in whichever sense the target keeps it. V is no compare of
 * two values, so what reads it stays a read of the flags; and so does all of
 * it where the sum is not at hand, or is another's, or the word has been
 * written since (WRITTEN: fuzz-ir's, in seconds). Where the flags are a
 * result's own, Z and S are all there is to ask.
 */
static void test_cond_forwarded_add(void)
{
    static const uint32_t k_pair[][2] = {
        {0u, 0u}, {5u, 0xFFFFFFFBu}, {0x7FFFFFFFu, 1u}, {0xFFFFFFFFu, 1u},
        {0x80000000u, 0x80000000u}, {0xFFFFFFFFu, 0xFFFFFFFFu}, {1u, 2u},
        {0u, 0xFFFFFFFFu}, {0x80000000u, 0x7FFFFFFFu}, {0xFFFFFFFFu, 0u},
    };
    enum { SUM, SWAPPED, NONE, OTHER, FAR, WRITTEN, NO_C, NO_BIT, LOGIC, ZS, SHIFT, HOWS };
    static const uint8_t k_set[HOWS] = {
        [SUM] = EMU_IR_FS_ADD,    [SWAPPED] = EMU_IR_FS_ADD, [NONE] = EMU_IR_FS_ADD,
        [OTHER] = EMU_IR_FS_ADD,  [FAR] = EMU_IR_FS_ADD,     [NO_C] = EMU_IR_FS_ADD,
        [WRITTEN] = EMU_IR_FS_ADD,
        [NO_BIT] = EMU_IR_FS_ADD, [LOGIC] = EMU_IR_FS_LOGIC, [ZS] = EMU_IR_FS_ZS,
        [SHIFT] = EMU_IR_FS_SHIFT,
    };

    for (uint32_t n = 0u; n < (uint32_t)EMU_IR_C_COUNT * HOWS * 2u; n++) {
        const uint8_t cond = (uint8_t)(n % EMU_IR_C_COUNT);
        const uint32_t how = n / EMU_IR_C_COUNT % HOWS;
        emu_ir_target_t t = g_fake_target;
        emu_ir_opt_stats_t st;
        const bool carry = cond == (uint8_t)EMU_IR_C_LTU || cond == (uint8_t)EMU_IR_C_GEU;
        const bool result = cond == (uint8_t)EMU_IR_C_EQ || cond == (uint8_t)EMU_IR_C_NE ||
                            cond == (uint8_t)EMU_IR_C_MI || cond == (uint8_t)EMU_IR_C_PL;
        const bool sum = how == SUM || how == SWAPPED;
        const bool no_carry = how == NO_C || how == NO_BIT || how >= LOGIC;

        if (cond == (uint8_t)EMU_IR_C_ALWAYS) {
            continue;
        }
        t.flags_arm_carry = n >= (uint32_t)EMU_IR_C_COUNT * HOWS;
        t.flag_bit[3] = (how == NO_BIT) ? 0u : FAKE_F_C;
        t.reg_offset = flags_r9_offset;
        emu_ir_reset(&g_b);

        const uint16_t a = emu_ir_get(&g_b, 1u);
        const uint16_t b = emu_ir_get(&g_b, 2u);

        if (how != NONE) {
            emu_ir_put(&g_b, 3u, emu_ir_alu(&g_b, EMU_IR_ADD, (how == SWAPPED) ? b : a,
                                            (how == SWAPPED) ? a : (how == OTHER) ? a : b));
        }
        for (uint32_t i = 0u; how == FAR && i < 8u; i++) { /* out of its sight */
            emu_ir_put(&g_b, 5u + i, emu_ir_alu(&g_b, EMU_IR_XOR, a, emu_ir_get(&g_b, 5u + i)));
        }
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, k_set[how], a, b, 0u,
                          (how == NO_C) ? EMU_IR_F_ALL & ~EMU_IR_F_C : EMU_IR_F_ALL);
        if (how == WRITTEN) {
            emu_ir_put(&g_b, 9u, emu_ir_get(&g_b, 8u));
        }
        emu_ir_put(&g_b, 4u, emu_ir_emit(&g_b, EMU_IR_GETCOND, cond, EMU_IR_NO_TEMP,
                                         EMU_IR_NO_TEMP, 0u, 0u));
        g_b_built = g_b;
        emu_ir_optimise(&g_b, &t, EMU_IR_F_ALL, &st);
        CHECK_EQ(st.conds_forwarded,
                 ((sum && carry) || ((sum || no_carry) && result)) ? 1u : 0u);
        CHECK_EQ(count_op(EMU_IR_GETCOND), 1u - st.conds_forwarded);
        for (uint32_t p = 0u; p < 2u * sizeof(k_pair) / sizeof(k_pair[0]); p++) {
            fake_cpu_t want;
            fake_cpu_t got;

            memset(&want, 0, sizeof(want));
            want.r[1] = k_pair[p / 2u][0];
            want.r[2] = k_pair[p / 2u][1];
            want.flags = ((p & 1u) != 0u) ? FAKE_F_Z | FAKE_F_S | FAKE_F_V | FAKE_F_C : 0u;
            want.r[8] = want.flags;
            got = want;
            CHECK(emu_ir_interp(&g_b_built, (emu_cpu_t *)&want, &t, NULL));
            CHECK(emu_ir_interp(&g_b, (emu_cpu_t *)&got, &t, NULL));
            CHECK_EQ(got.r[4], want.r[4]);
            CHECK_EQ(got.flags, want.flags);
        }
    }
}

static void test_cond_not_forwarded(void)
{
    emu_ir_target_t no_v = g_fake_target;
    emu_ir_opt_stats_t st;

    no_v.flag_bit[2] = 0u; /* LT would read S alone: not a < b */
    cond_block(EMU_IR_C_LT, false);
    emu_ir_optimise(&g_b, &no_v, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.conds_forwarded, 0u);
    CHECK_EQ(count_op(EMU_IR_GETCOND), 1u);

    /* ...but EQ reads only Z, which it has */
    cond_block(EMU_IR_C_EQ, false);
    emu_ir_optimise(&g_b, &no_v, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.conds_forwarded, 1u);

    cond_block(EMU_IR_C_EQ, true); /* a helper may write the flag word */
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
    CHECK_EQ(st.conds_forwarded, 0u);
    CHECK_EQ(count_op(EMU_IR_GETCOND), 1u);
}

/*
 * emu_ir_loop_shape (docs/jit/autovectorisation.md, P1): RV32's
 * matrix_mul_matrix as the passes leave it -- two halfword loads at two
 * induction registers, one stepping by 2 and one by an invariant
 * stride, their product summed, the back edge on the first against an
 * invariant end -- and the same block broken one way at a time, each
 * break its own refusal. `brk` selects the break.
 */
enum {
    LB_NONE, LB_STORE, LB_ADDR, LB_EXIT, LB_CARRIED, LB_CALL, LB_SIDE,
    LB_UNSIGNED, LB_NOLOOP,
    LB_BITEXTRACT, /* not a break: CoreMark's mapped product, a DOT16_F */
    LB_YX,         /* not a break: the strided factor first, as ARMv7-M's smulbb */
    LB_Q,          /* not a break: ARMv7-M's smlabb, its overflow ORed into Q (r17) */
    LB_QBAD,       /* a sticky OR of a bit that is not the overflow's */
};

static void loop_dot_block(uint32_t brk)
{
    emu_ir_block_t *b = &g_b;

    emu_ir_reset(b);
    b->start_pc = 0x1000u;

    const uint16_t a = emu_ir_get(b, 15u);
    const uint16_t x = emu_ir_emit(b, EMU_IR_LOAD,
                                   EMU_IR_MEM_AUX(2u, brk != LB_UNSIGNED), a,
                                   EMU_IR_NO_TEMP, 0u, 0u);
    const uint16_t p = emu_ir_get(b, 12u);
    const uint16_t pa = (brk == LB_ADDR) ? x : p; /* a load's address loaded */
    const uint16_t y =
        emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(2u, true), pa, EMU_IR_NO_TEMP, 0u, 0u);
    const uint16_t a2 = emu_ir_emit(b, EMU_IR_ADDI, 0u, a, EMU_IR_NO_TEMP, 2u, 0u);

    emu_ir_put(b, 15u, a2);
    const uint16_t s = emu_ir_get(b, 10u);
    const uint16_t s2 = emu_ir_emit(b, EMU_IR_SHLI, 0u, s, EMU_IR_NO_TEMP, 1u, 0u);

    emu_ir_put(b, 12u, emu_ir_alu(b, EMU_IR_ADD, s2, p));
    const uint16_t m = (brk == LB_YX) ? emu_ir_alu(b, EMU_IR_MUL, y, x)
                                      : emu_ir_alu(b, EMU_IR_MUL, x, y);
    const uint16_t acc = emu_ir_get(b, 16u);
    uint16_t term = m;

    if (brk == LB_BITEXTRACT) { /* bit_extract(m, 5, 7) * bit_extract(m, 2, 4) */
        const uint16_t h = emu_ir_emit(b, EMU_IR_ANDI, 0u,
                                       emu_ir_emit(b, EMU_IR_SHRI, 0u, m, EMU_IR_NO_TEMP, 5u, 0u),
                                       EMU_IR_NO_TEMP, 127u, 0u);
        const uint16_t l = emu_ir_emit(b, EMU_IR_ANDI, 0u,
                                       emu_ir_emit(b, EMU_IR_SHRI, 0u, m, EMU_IR_NO_TEMP, 2u, 0u),
                                       EMU_IR_NO_TEMP, 15u, 0u);

        term = emu_ir_alu(b, EMU_IR_MUL, h, l);
    }
    const uint16_t res = emu_ir_alu(b, EMU_IR_ADD, acc, term);

    emu_ir_put(b, 16u, res);
    if (brk == LB_Q || brk == LB_QBAD) { /* armv7m_ir.c's set_q, Q at bit 27 */
        const uint16_t q = emu_ir_get(b, 17u);
        const uint16_t v = emu_ir_alu(b, EMU_IR_AND, emu_ir_alu(b, EMU_IR_XOR, term, res),
                                      emu_ir_alu(b, EMU_IR_XOR, acc, res));
        const uint16_t sh = emu_ir_emit(b, EMU_IR_SHRI, 0u, v, EMU_IR_NO_TEMP, 4u, 0u);

        emu_ir_put(b, 17u, emu_ir_alu(b, EMU_IR_OR, q,
                                      emu_ir_alu(b, EMU_IR_AND, sh,
                                                 emu_ir_const(b, (brk == LB_Q) ? 1u << 27
                                                                               : 1u << 26))));
    }
    if (brk == LB_STORE) {
        (void)emu_ir_emit(b, EMU_IR_STORE, EMU_IR_MEM_AUX(4u, false), a, m, 0x40u, 0u);
    }
    if (brk == LB_CARRIED) {
        const uint16_t c = emu_ir_get(b, 20u);

        emu_ir_put(b, 20u, emu_ir_alu(b, EMU_IR_MUL, c, c)); /* r *= r: no step */
    }
    if (brk == LB_CALL) {
        (void)emu_ir_emit(b, EMU_IR_HELPER, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u);
    }
    if (brk == LB_SIDE) {
        (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_EQ, m, emu_ir_const(b, 0u), 0x2000u, 0u);
    }
    const uint16_t end = emu_ir_get(b, 6u);

    (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 6u, 0u);
    (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_NE, (brk == LB_EXIT) ? acc : end, a2,
                      (brk == LB_NOLOOP) ? 0x3000u : 0x1000u, 0u);
    (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0x1020u, 0u);
}

#if defined(EMU_IR_LOOP_SHAPE) && EMU_IR_LOOP_SHAPE
/*
 * The kernels' table at its size: every distinct descriptor gets the next
 * entry, an equal one the entry it had, and the first past the end none
 * -- counted, so a guest whose loops stay scalar for want of room says so.
 */
static void test_kernel_table_full(void)
{
    static uint8_t ram[64];
    const emu_ir_fastmem_t w = {.base = 0x1000u, .size = sizeof(ram), .host = ram};
    emu_ir_dot_t d;
    emu_ir_kernel_stats_t ks0, ks;

    memset(&d, 0, sizeof(d));
    d.ok = true;
    d.xreg = 1u;
    d.yreg = 2u;
    d.ereg = 1u;
    d.acc = 3u;
    d.lreg = 0xFFu;
    d.ysreg = 0xFFu;
    d.xstride = 2;
    d.estep = 2;
    d.insns = 6u;
    emu_ir_kernel_reset();
    emu_ir_kernel_stats(&ks0);
    for (uint32_t i = 0; i < EMU_IR_KERNELS; i++) {
        d.xoff = (int32_t)i; /* a different loop each time */
        CHECK_EQ(emu_ir_kernel_add(&d, &g_fake_target, &w), i);
    }
    d.xoff = 3;
    CHECK_EQ(emu_ir_kernel_add(&d, &g_fake_target, &w), 3u); /* shared */
    d.xoff = (int32_t)EMU_IR_KERNELS;
    CHECK_EQ(emu_ir_kernel_add(&d, &g_fake_target, &w), EMU_IR_NO_KERNEL);
    emu_ir_kernel_stats(&ks);
    CHECK_EQ(ks.kernels, EMU_IR_KERNELS);
    CHECK_EQ(ks.full - ks0.full, 1u);
    CHECK_EQ(ks.made[EMU_IR_LOOP_DOT16] - ks0.made[EMU_IR_LOOP_DOT16], EMU_IR_KERNELS);
    emu_ir_kernel_reset();
    d.xoff = 1000;
    CHECK_EQ(emu_ir_kernel_add(&d, &g_fake_target, &w), 0u); /* room again */
    emu_ir_kernel_reset();
}

/*
 * The C kernel with a sticky Q: its adds one at a time from the sum's own
 * value. 0x7FFF0000 + 0x3FFF0001 overflows, - 0x3FFF0001 overflows back,
 * and + 1 does not: the total is one past where it began, which a check
 * of the total cannot see, nor one of the last step, and SMLABB's Q
 * does. Then from 0, where nothing overflows, and the same loop without
 * `q`, which must leave r4 alone.
 */
static void test_kernel_sticky_q(void)
{
    static uint8_t ram[64];
    static fake_cpu_t c;
    const emu_ir_fastmem_t w = {.base = 0x1000u, .size = sizeof(ram), .host = ram};
    static const int16_t xs[4] = {0x7FFF, -0x7FFF, 1, 0}, ys[4] = {0x7FFF, 0x7FFF, 1, 0};
    emu_ir_dot_t d;

    memset(ram, 0, sizeof(ram));
    for (uint32_t i = 0; i < 4u; i++) {
        memcpy(&ram[2u * i], &xs[i], 2u);
        memcpy(&ram[16u + 2u * i], &ys[i], 2u);
    }
    memset(&d, 0, sizeof(d));
    d.ok = true;
    d.xreg = 1u;
    d.yreg = 2u;
    d.ereg = 1u;
    d.acc = 3u;
    d.lreg = 0xFFu;
    d.lconst = 0x1008u; /* four elements: on while r1 + 2 != 0x1008 */
    d.ec = 2;
    d.ysreg = 0xFFu;
    d.ysconst = 2;
    d.xstride = 2;
    d.estep = 2;
    d.insns = 6u;
    d.q = true;
    d.qreg = 4u;
    d.qbit = 27u;

    emu_ir_kernel_stats_t ks0, ks;

    emu_ir_kernel_stats(&ks0);
    for (uint32_t k = 0; k < 3u; k++) {
        const uint32_t acc0 = (k == 1u) ? 0u : 0x7FFF0000u;

        d.q = k != 2u;
        emu_ir_kernel_reset();
        const uint32_t ix = emu_ir_kernel_add(&d, &g_fake_target, &w);

        memset(&c, 0, sizeof(c));
        c.r[1] = 0x1000u;
        c.r[2] = 0x1010u;
        c.r[3] = acc0;
        c.r[4] = 0x01000000u; /* the word's other bits stay */
        CHECK_EQ(emu_ir_kernel_run((emu_cpu_t *)(void *)&c, ix, 0u), 18u); /* three, the last left */
        CHECK_EQ(c.r[1], 0x1006u);
        CHECK_EQ(c.r[2], 0x1016u);
        CHECK_EQ(c.r[3], acc0 + 1u); /* +p - p + 1 */
        CHECK_EQ(c.r[4], (k == 0u) ? 0x09000000u : 0x01000000u);
    }
    /* The report's: what each call returned, through three resets, and a
     * call that runs nothing -- the array's end past the window. */
    c.r[1] = 0x1000u + (uint32_t)sizeof(ram) - 4u;
    CHECK_EQ(emu_ir_kernel_run((emu_cpu_t *)(void *)&c, 0u, 0u), 0u);
    emu_ir_kernel_stats(&ks);
    CHECK_EQ(ks.calls - ks0.calls, 4u);
    CHECK_EQ(ks.runs - ks0.runs, 3u);
    CHECK_EQ64(ks.iters - ks0.iters, 9u);
    CHECK_EQ64(ks.inline_iters - ks0.inline_iters, 0u);
    CHECK_EQ(ks.made[EMU_IR_LOOP_DOT16] - ks0.made[EMU_IR_LOOP_DOT16], 3u);
    CHECK_EQ64(ks.insns[EMU_IR_LOOP_DOT16] - ks0.insns[EMU_IR_LOOP_DOT16], 54u);
    emu_ir_kernel_reset();
}
#endif

static void test_loop_shape(void)
{
    static const struct {
        uint32_t brk;
        emu_ir_loop_kind_t want;
    } k[] = {
        {LB_NONE, EMU_IR_LOOP_DOT16},          {LB_STORE, EMU_IR_LOOP_AFFINE},
        {LB_ADDR, EMU_IR_LOOP_NO_ADDR},         {LB_EXIT, EMU_IR_LOOP_NO_EXIT},
        {LB_CARRIED, EMU_IR_LOOP_NO_CARRIED},   {LB_CALL, EMU_IR_LOOP_NO_CALL},
        {LB_SIDE, EMU_IR_LOOP_NO_SIDE},         {LB_UNSIGNED, EMU_IR_LOOP_AFFINE},
    };
    emu_ir_loop_t lp;

    for (uint32_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        loop_dot_block(k[i].brk);
        CHECK(emu_ir_loop_shape(&g_b, &lp));
        CHECK_EQ(lp.kind, k[i].want);
    }

    /* The factors the other way round: x is still the one stepping by 2. */
    loop_dot_block(LB_YX);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_DOT16);
    CHECK(lp.dot.ok);
    CHECK_EQ(lp.dot.xreg, 15u);
    CHECK_EQ(lp.dot.yreg, 12u);
    CHECK_EQ((uint32_t)lp.dot.xstride, 2u);

    /* SMLABB's Q: the sum's overflow, a step's, ORed into r17's bit 27 */
    loop_dot_block(LB_Q);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_DOT16);
    CHECK(lp.dot.ok);
    CHECK(lp.dot.q);
    CHECK_EQ(lp.dot.qreg, 17u);
    CHECK_EQ(lp.dot.qbit, 27u);
    loop_dot_block(LB_QBAD); /* bit 26 of the word whose bit 31 overflowed */
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_DOT16);
    CHECK(!lp.dot.ok);
    loop_dot_block(LB_NONE);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK(lp.dot.ok);
    CHECK(!lp.dot.q);

    /* The mapped product: its map, each chain from the product outward. */
    loop_dot_block(LB_BITEXTRACT);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_DOT16_F);
    CHECK(lp.dot.ok);
    CHECK_EQ(lp.dot.fchains, 2u);
    CHECK_EQ(lp.dot.flen[0], 2u);
    CHECK_EQ(lp.dot.flen[1], 2u);
    CHECK_EQ(lp.dot.fop[0][0], (uint32_t)EMU_IR_SHRI);
    CHECK_EQ(lp.dot.fimm[0][0], 5u);
    CHECK_EQ(lp.dot.fop[0][1], (uint32_t)EMU_IR_ANDI);
    CHECK_EQ(lp.dot.fimm[0][1], 127u);
    CHECK_EQ(lp.dot.fop[1][0], (uint32_t)EMU_IR_SHRI);
    CHECK_EQ(lp.dot.fimm[1][0], 2u);
    CHECK_EQ(lp.dot.fop[1][1], (uint32_t)EMU_IR_ANDI);
    CHECK_EQ(lp.dot.fimm[1][1], 15u);
    loop_dot_block(LB_NONE);
    (void)emu_ir_loop_shape(&g_b, &lp);
    CHECK_EQ(lp.inductions, 2u);
    CHECK_EQ(lp.sums, 1u);
    CHECK_EQ(lp.loads, 2u);

    loop_dot_block(LB_NOLOOP); /* no back edge to its start: not a loop */
    CHECK(!emu_ir_loop_shape(&g_b, &lp));
}

/*
 * The byte loops: strcpy's copy to the NUL, memcpy's copy and memset's
 * fill, and a copy-to-NUL whose back edge is on EQ, which is not one.
 */
static void loop_bytes_block(uint32_t kind, bool eq)
{
    emu_ir_block_t *b = &g_b;

    emu_ir_reset(b);
    b->start_pc = 0x1000u;

    const uint16_t d = emu_ir_get(b, 15u);
    const uint16_t d2 = emu_ir_emit(b, EMU_IR_ADDI, 0u, d, EMU_IR_NO_TEMP, 1u, 0u);
    uint16_t v;

    emu_ir_put(b, 15u, d2);
    if (kind == 2u) {
        v = emu_ir_get(b, 11u); /* memset's value: not written */
    } else {
        const uint16_t s = emu_ir_get(b, 12u);

        v = emu_ir_emit(b, EMU_IR_LOAD, EMU_IR_MEM_AUX(1u, false), s, EMU_IR_NO_TEMP, 0u, 0u);
        emu_ir_put(b, 12u, emu_ir_emit(b, EMU_IR_ADDI, 0u, s, EMU_IR_NO_TEMP, 1u, 0u));
    }
    (void)emu_ir_emit(b, EMU_IR_STORE, EMU_IR_MEM_AUX(1u, false), d2, v, 0xFFFFFFFFu, 0u);
    (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 4u, 0u);
    if (kind == 0u) {
        (void)emu_ir_emit(b, EMU_IR_EXIT_IF, eq ? EMU_IR_C_EQ : EMU_IR_C_NE, v,
                          emu_ir_const(b, 0u), 0x1000u, 0u);
    } else {
        (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_NE, emu_ir_get(b, 13u), d2, 0x1000u,
                          0u);
    }
    (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0x1010u, 0u);
}

static void test_loop_shape_bytes(void)
{
    emu_ir_loop_t lp;

    loop_bytes_block(0u, false);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_COPY_NUL);
    loop_bytes_block(0u, true);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_AFFINE);
    loop_bytes_block(1u, false);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_COPY);
    loop_bytes_block(2u, false);
    CHECK(emu_ir_loop_shape(&g_b, &lp));
    CHECK_EQ(lp.kind, EMU_IR_LOOP_FILL);
}

/*
 * pass_fuse: EXIT_IF on a SETCC's 0/1 against zero is the compare, NE
 * taking the condition and EQ its inverse; the SETCC goes.
 */
static void test_branch_on_setcc_folded(void)
{
    for (uint32_t eq = 0; eq < 2u; eq++) {
        emu_ir_reset(&g_b);

        const uint16_t a = emu_ir_get(&g_b, 1u);
        const uint16_t b = emu_ir_get(&g_b, 2u);
        const uint16_t c = emu_ir_emit(&g_b, EMU_IR_SETCC, EMU_IR_C_LTU, a, b, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, eq ? EMU_IR_C_EQ : EMU_IR_C_NE, c,
                          emu_ir_const(&g_b, 0u), 0x1000u, 0u);

        emu_ir_opt_stats_t st;

        emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);
        CHECK_EQ(st.branch_folded, 1u);
        CHECK_EQ(count_op(EMU_IR_SETCC), 0u);
        for (uint32_t i = 0; i < g_b.count; i++) {
            const emu_ir_insn_t *const in = &g_b.insn[i];

            if (!in->dead && in->op == (uint8_t)EMU_IR_EXIT_IF) {
                CHECK_EQ(in->aux, eq ? (uint8_t)EMU_IR_C_GEU : (uint8_t)EMU_IR_C_LTU);
                CHECK_EQ(in->a, a);
                CHECK_EQ(in->b, b);
            }
        }
    }
}

/*
 * pass_fuse: a swap undone is the value it began with, and its reader
 * takes that value and not a copy -- a big-endian guest's `lwz; stw`
 * becomes the load and the store. A halfword swap of a word swap is
 * neither's inverse and stays.
 */
static void test_swap_undone_folded(void)
{
    static const struct {
        emu_ir_op_t in, out;
        uint32_t left; /* swaps that must survive */
    } k_case[] = {
        {EMU_IR_BSWAP32, EMU_IR_BSWAP32, 0u},
        {EMU_IR_BSWAP16, EMU_IR_BSWAP16, 0u},
        {EMU_IR_BSWAP32, EMU_IR_BSWAP16, 2u},
        {EMU_IR_BSWAP16, EMU_IR_BSWAP32, 2u},
    };

    for (uint32_t k = 0; k < sizeof(k_case) / sizeof(k_case[0]); k++) {
        emu_ir_reset(&g_b);

        const uint16_t from = emu_ir_get(&g_b, 1u);
        const uint16_t to = emu_ir_get(&g_b, 2u);
        const uint16_t w = emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, false), from,
                                       EMU_IR_NO_TEMP, 0u, 0u);
        const uint16_t x = emu_ir_emit(&g_b, k_case[k].in, 0u, w, EMU_IR_NO_TEMP, 0u, 0u);
        const uint16_t y = emu_ir_emit(&g_b, k_case[k].out, 0u, x, EMU_IR_NO_TEMP, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_STORE, EMU_IR_MEM_AUX(4u, false), to, y, 0u, 0u);
        emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, NULL);
        CHECK_EQ(count_op(EMU_IR_BSWAP32) + count_op(EMU_IR_BSWAP16), k_case[k].left);
        CHECK_EQ(count_op(EMU_IR_MOV), 0u);
        for (uint32_t i = 0; i < g_b.count; i++) {
            const emu_ir_insn_t *const in = &g_b.insn[i];

            if (!in->dead && in->op == (uint8_t)EMU_IR_STORE) {
                CHECK_EQ(in->b, k_case[k].left == 0u ? w : y);
            }
        }
    }
}

#if defined(EMU_HOST_JIT_X86_64)
#include "emu/emu_x86_64.h"
#include <sys/mman.h>

#define IR_TEST_CODE_BYTES 8192u

/*
 * Lower the current block into an executable mapping and call it.
 *
 * Its own mmap rather than the framework's buffer: that one belongs to
 * the dispatch loop, and this test has no block cache behind it.
 */
static bool lower_and_run_on(fake_cpu_t *cpu, const emu_ir_target_t *t)
{
    static uint8_t *exec;

    if (exec == NULL) {
        void *const p =
            mmap(NULL, IR_TEST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return false;
        }
        exec = (uint8_t *)p;
    }

    emu_ir_optimise(&g_b, t, EMU_IR_F_ALL, NULL);

    /*
     * No prologue or epilogue here: emu_ir_lower emits the whole block
     * including its frame, which is what lets emu_ir_jit.c name no host.
     * Emitting them here as well pushed twice and popped once.
     */
    emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
    const bool ok = emu_ir_lower(&g_b, t);
    if (!ok || emu_jit_overflowed()) {
        return false;
    }

    ((uint32_t (*)(void *))(void *)exec)(cpu);
    return true;
}

static bool lower_and_run(fake_cpu_t *cpu)
{
    return lower_and_run_on(cpu, &g_fake_target);
}

/*
 * The register file round trip, executed: read two guest registers, add
 * them, write a third.
 */
static void test_lower_add(void)
{
    emu_ir_reset(&g_b);
    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);
    const uint16_t s = emu_ir_alu(&g_b, EMU_IR_ADD, a, b);
    emu_ir_put(&g_b, 3u, s);

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 40u;
    cpu.r[2] = 2u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[3], 42u);
}

/*
 * EMU_IR_CMP3, compiled and interpreted, against values written here:
 * the signed and unsigned orders disagree exactly where a sign bit is
 * set, so the pairs are those (INT_MIN against 1, -1 against 0) beside
 * equal ones and plain ones.
 */
static void test_lower_cmp3(void)
{
    static const struct {
        uint32_t a, b;
        uint32_t sgn, uns; /* 8 less, 4 greater, 2 equal */
    } k[] = {
        {1u, 2u, 8u, 8u},           {2u, 1u, 4u, 4u},
        {7u, 7u, 2u, 2u},           {0x80000000u, 1u, 8u, 4u},
        {0xFFFFFFFFu, 0u, 8u, 4u},  {0u, 0xFFFFFFFFu, 4u, 8u},
        {0x7FFFFFFFu, 0x80000000u, 4u, 8u}, {0xFFFFFFFFu, 0xFFFFFFFFu, 2u, 2u},
    };

    if (!emu_ir_can_lower(EMU_IR_CMP3, EMU_IR_C_LT)) {
        return; /* a host without it: the PowerPC frontend does not ask */
    }
    for (uint32_t u = 0; u < 2u; u++) {
        for (uint32_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
            fake_cpu_t cpu, ref;

            emu_ir_reset(&g_b);
            const uint16_t a = emu_ir_get(&g_b, 1u);
            const uint16_t b = emu_ir_get(&g_b, 2u);

            emu_ir_put(&g_b, 3u,
                       emu_ir_emit(&g_b, EMU_IR_CMP3, u ? EMU_IR_C_LTU : EMU_IR_C_LT, a, b,
                                   0u, 0u));
            memset(&cpu, 0, sizeof(cpu));
            cpu.r[1] = k[i].a;
            cpu.r[2] = k[i].b;
            ref = cpu;
            CHECK(emu_ir_interp(&g_b, (emu_cpu_t *)&ref, &g_fake_target, NULL));
            CHECK_EQ(ref.r[3], u ? k[i].uns : k[i].sgn);
            if (!lower_and_run(&cpu)) {
                CHECK(false);
                return;
            }
            CHECK_EQ(cpu.r[3], u ? k[i].uns : k[i].sgn);
        }
    }
}

/*
 * EMU_IR_AESSB and EMU_IR_CLMUL, compiled -- on x86-64, AES-NI and
 * PCLMULQDQ where the CPU has them -- against references written here:
 * the S-box from its definition (the inverse in GF(2^8), then the affine
 * map), not from the table emu_crypto.c holds, and the carry-less product
 * one bit at a time. Every byte and both directions for the S-box; the
 * multiply at its edges -- all-ones, a carry out of bit 31, the identity,
 * zero -- and a spread of others. Where the host declines (a CPU without
 * them, a Thumb-2 build), the test says so and asks nothing.
 */
static uint32_t ref_gmul(uint32_t a, uint32_t b)
{
    uint32_t p = 0u;

    for (int i = 0; i < 8; i++) {
        if (b & 1u) {
            p ^= a;
        }
        a = (a << 1) ^ ((a & 0x80u) ? 0x11Bu : 0u);
        b >>= 1;
    }
    return p & 0xFFu;
}

static uint32_t ref_sbox(uint32_t x)
{
    uint32_t inv = 0u;

    for (uint32_t y = 1u; y < 256u && x != 0u; y++) {
        if (ref_gmul(x, y) == 1u) {
            inv = y;
            break;
        }
    }
    uint32_t r = 0x63u;

    for (int i = 0; i < 5; i++) {
        r ^= ((inv << i) | (inv >> (8 - i))) & 0xFFu;
    }
    return r;
}

/*
 * SM4's S-box from its algebraic form, not its table nor the affine maps
 * the lowering uses: A(I(A x + 0xD3)) + 0xD3, I the inverse modulo
 * x^8+x^7+x^6+x^5+x^4+x^2+1, A the sum of left rotations by 0, 1, 3, 6
 * and 7 -- the form scripts/sm4-affine.py finds reproduces the table.
 */
static uint32_t ref_sm4_rot(uint32_t b)
{
    uint32_t r = 0u;

    for (int k = 0; k < 8; k++) {
        if ((0xCBu >> k) & 1u) {
            r ^= ((b << k) | (b >> (8 - k))) & 0xFFu;
        }
    }
    return r;
}

static uint32_t ref_sm4_sbox(uint32_t x)
{
    const uint32_t y = ref_sm4_rot(x) ^ 0xD3u;
    uint32_t inv = 0u;

    for (uint32_t z = 1u; z < 256u && y != 0u; z++) {
        uint32_t p = 0u, a = y, b = z;

        for (int i = 0; i < 8; i++) {
            if (b & 1u) {
                p ^= a;
            }
            a = (a << 1) ^ ((a & 0x80u) ? 0x1F5u : 0u);
            b >>= 1;
        }
        if ((p & 0xFFu) == 1u) {
            inv = z;
            break;
        }
    }
    return ref_sm4_rot(inv) ^ 0xD3u;
}

static uint64_t ref_clmul(uint32_t a, uint32_t b)
{
    uint64_t r = 0u;

    for (int i = 0; i < 32; i++) {
        if ((b >> i) & 1u) {
            r ^= (uint64_t)a << i;
        }
    }
    return r;
}

/* One op on r1 (and r2), into r3; false if the host declines it. */
static bool run_crypto_op(emu_ir_op_t op, uint8_t aux, uint32_t a,
                          uint32_t b, uint32_t *out)
{
    fake_cpu_t cpu;

    if (!emu_ir_can_lower(op, aux)) {
        return false;
    }
    emu_ir_reset(&g_b);
    const uint16_t x = emu_ir_get(&g_b, 1u);
    const uint16_t y = emu_ir_get(&g_b, 2u);
    emu_ir_put(&g_b, 3u, emu_ir_emit(&g_b, op, aux, x, y, 0u, 0u));
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = a;
    cpu.r[2] = b;
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return false;
    }
    *out = cpu.r[3];
    return true;
}

/*
 * A refusal of what emu_ir_can_lower promised is counted, and a refusal
 * it warned of is not. Called directly: this host's default is "no", so
 * nothing it promises is refused at emission -- the case that happened
 * was Thumb-2's, CLMUL, and the board run of a mutant asks that one.
 */
static void test_unkept_counted(void)
{
    uint8_t op = 0u;
    uint8_t aux = 0u;
    const uint32_t before = emu_ir_unkept(&op, &aux);

    CHECK(emu_ir_can_lower(EMU_IR_ADDI, 0u));
    emu_ir_note_refused((uint8_t)EMU_IR_ADDI, 0u);
    CHECK_EQ(emu_ir_unkept(&op, &aux), before + 1u);
    if (before == 0u) {
        CHECK_EQ((uint32_t)op, (uint32_t)EMU_IR_ADDI);
    }

    /* Every operation this host declines: refused as warned. */
    unsigned declined = 0u;
    for (uint32_t o = 0u; o < (uint32_t)EMU_IR_OP_COUNT; o++) {
        if (!emu_ir_can_lower((emu_ir_op_t)o, 0u)) {
            emu_ir_note_refused((uint8_t)o, 0u);
            declined++;
        }
    }
    CHECK(declined > 0u);
    CHECK_EQ(emu_ir_unkept(&op, &aux), before + 1u);
}

static void test_lower_crypto_ops(void)
{
    uint32_t sbox[256];
    uint32_t got;
    unsigned asked = 0u;

    for (uint32_t x = 0u; x < 256u; x++) {
        sbox[x] = ref_sbox(x);
    }
    for (uint32_t x = 0u; x < 256u; x++) {
        /* Upper bits set, which the operation ignores. */
        if (run_crypto_op(EMU_IR_AESSB, 0u, 0xABCDEF00u | x, 0u, &got)) {
            CHECK_EQ(got, sbox[x]);
            asked++;
        }
        if (run_crypto_op(EMU_IR_AESSB, 1u, x, 0u, &got)) {
            CHECK_EQ(sbox[got & 0xFFu], x); /* the inverse */
            CHECK_EQ(got >> 8, 0u);
        }
        /* SM4's: every byte, the upper bits set and ignored. */
        if (run_crypto_op(EMU_IR_SM4SB, 0u, 0x5A5A5A00u | x, 0u, &got)) {
            CHECK_EQ(got, ref_sm4_sbox(x));
            CHECK_EQ(emu_sm4_sbox(x), ref_sm4_sbox(x)); /* the table too */
            asked++;
        }
    }
    {
        static const uint32_t k[][2] = {
            {0xFFFFFFFFu, 0xFFFFFFFFu}, {0x80000000u, 0x00000002u},
            {0x00000003u, 0x00000003u}, {0x12345678u, 0x00000000u},
            {0x12345678u, 0x00000001u}, {0x00000001u, 0x12345678u},
            {0x80000000u, 0x80000000u}, {0xDEADBEEFu, 0xCAFEF00Du},
        };
        uint32_t lcg = 1u;

        for (unsigned i = 0u; i < 8u + 64u; i++) {
            uint32_t a, b;

            if (i < 8u) {
                a = k[i][0];
                b = k[i][1];
            } else {
                lcg = lcg * 1664525u + 1013904223u;
                a = lcg;
                lcg = lcg * 1664525u + 1013904223u;
                b = lcg;
            }
            const uint64_t p = ref_clmul(a, b);

            for (uint8_t aux = 0u; aux < 3u; aux++) {
                const uint32_t want = (aux == 0u)   ? (uint32_t)p
                                      : (aux == 1u) ? (uint32_t)(p >> 32)
                                                    : (uint32_t)(p >> 31);

                if (run_crypto_op(EMU_IR_CLMUL, aux, a, b, &got)) {
                    CHECK_EQ(got, want);
                    asked++;
                }
            }
        }
    }
    if (asked == 0u) {
        printf("    crypto ops: the host lowers neither, nothing asked\n");
    }
}

/*
 * More exits than the lowering keeps a patch site for.
 *
 * Every exit is a forward jump to the block's epilogue, recorded in a
 * fixed table and patched when the epilogue's address is known. The
 * table held 64 and **an exit past the end was simply not recorded**:
 * its jump kept the zero displacement it was emitted with, which is a
 * jump to the next instruction. So the 65th exit of a block did not
 * leave it. A taken branch fell through into the code after it, and a
 * faulting load's trap exit carried on with the instructions the fault
 * should have stopped.
 *
 * Nothing computed a wrong answer in any suite, because a block needs
 * 65 loads, stores, helper calls and branches between them to get
 * there -- and then needs one of the late ones to actually leave.
 *
 * The lowering refuses such a block now, which costs it to the
 * interpreter and nothing else. This takes exit 68 of 70: with the
 * silent drop it ends at the block's fall-through address with the
 * marker written, having run straight past a branch that was taken.
 */
#if EMU_IR_VECTOR
/*
 * EMU_IR_VOP, lowered and run, against two readings: emu_ir_vop_ref --
 * the IR interpreter's -- and the one below, element by element through
 * C's own int8_t, int16_t and int32_t, which shares no code with it.
 * Every operation, width and form the host says it lowers, groups of
 * 1 to 8, vl from 0 to the group's end with the boundaries in between
 * (a register's last lane, the next's first), and scalars at the edges:
 * 0, -1, the sign bit, a shift count past the width. vd starts as a
 * pattern no operation produces, so a tail written over is seen.
 */
typedef struct {
    uint32_t pc; /* where the block's exit writes: not over v0 */
    uint32_t sat; /* the narrowing clips' saturation word */
    uint32_t pad[2];
    uint8_t v[32][EMU_IR_VREG_BYTES];
} vop_cpu_t;

static uint32_t vop_reg_offset(uint32_t n)
{
    (void)n;
    return 0u; /* no GET or PUT in these blocks */
}

static uint32_t vop_vreg_offset(uint32_t n)
{
    return (uint32_t)offsetof(vop_cpu_t, v) + n * EMU_IR_VREG_BYTES;
}

static const emu_ir_target_t g_vop_target = {
    .reg_offset = vop_reg_offset,
    .vreg_offset = vop_vreg_offset,
    .vsat_offset = (uint32_t)offsetof(vop_cpu_t, sat),
    .pc_offset = (uint32_t)offsetof(vop_cpu_t, pc),
};

static int64_t vop_lane(const uint8_t *p, uint32_t w, bool sign)
{
    if (w == 1u) {
        return sign ? (int64_t)(int8_t)p[0] : (int64_t)p[0];
    }
    if (w == 2u) {
        const uint16_t u = (uint16_t)(p[0] | (p[1] << 8));

        return sign ? (int64_t)(int16_t)u : (int64_t)u;
    }
    const uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);

    return sign ? (int64_t)(int32_t)u : (int64_t)u;
}

/*
 * v / 2^sh rounded by rm, from the quotient and remainder rather than
 * the bits: the remainder against half for rnu and rne, the quotient's
 * parity for rne's tie, any remainder for rod.
 */
static int64_t rnd_mine(int64_t v, unsigned sh, uint32_t rm)
{
    const int64_t p = (int64_t)1 << sh;
    const int64_t q = (v >= 0) ? v / p : -((-v + p - 1) / p); /* floor */
    const int64_t rem = v - q * p;                             /* 0..p-1 */

    switch (rm) {
    case EMU_IR_RM_RNU: return q + ((sh != 0u && 2 * rem >= p) ? 1 : 0);
    case EMU_IR_RM_RNE:
        return q + ((2 * rem > p || (2 * rem == p && sh != 0u && (q & 1) != 0)) ? 1 : 0);
    case EMU_IR_RM_RDN: return q;
    default: return (rem != 0) ? (q | 1) : q; /* rod */
    }
}

static void vop_mine(vop_cpu_t *c, uint32_t op, uint32_t w, bool vx,
                     uint32_t scalar, uint32_t vd, uint32_t vs2, uint32_t vs1,
                     uint32_t vl, uint32_t rm, const uint8_t *mask)
{
    /* The register file as bytes: a group runs past its first row. */
    const uint8_t *const a = (const uint8_t *)c->v + vs2 * EMU_IR_VREG_BYTES;
    const uint8_t *const b = (const uint8_t *)c->v + vs1 * EMU_IR_VREG_BYTES;
    uint8_t *const d = (uint8_t *)c->v + vd * EMU_IR_VREG_BYTES;
    const uint64_t m = (w == 4u) ? 0xFFFFFFFFull : ((1ull << (8u * w)) - 1u);

    if (op >= EMU_IR_V_NSRL && op <= EMU_IR_V_NCLIP) {
        const int64_t smax = (w == 2u) ? 32767 : 127;
        const int64_t umax = (w == 2u) ? 65535 : 255;

        for (uint32_t i = 0; i < vl; i++) {
            uint8_t sbuf[4] = {(uint8_t)scalar, (uint8_t)(scalar >> 8), 0u, 0u};

            /* under a mask an inactive element is not computed, nor can
             * it saturate */
            if (mask != NULL && ((mask[i / 8u] >> (i % 8u)) & 1u) == 0u) {
                continue;
            }
            const int64_t sx = vop_lane(a + i * 2u * w, 2u * w, true);
            const int64_t ux = vop_lane(a + i * 2u * w, 2u * w, false);
            const unsigned sh =
                (unsigned)(vop_lane(vx ? sbuf : b + i * w, w, false) & (16u * w - 1u));
            int64_t r;

            switch (op) {
            case EMU_IR_V_NSRL: r = ux >> sh; break;
            case EMU_IR_V_NSRA: r = sx >> sh; break;
            case EMU_IR_V_NCLIPU:
                r = rnd_mine(ux, sh, rm);
                if (r > umax) {
                    r = umax;
                    c->sat = 1u;
                }
                break;
            default:
                r = rnd_mine(sx, sh, rm);
                if (r > smax || r < -smax - 1) {
                    r = (r > smax) ? smax : -smax - 1;
                    c->sat = 1u;
                }
                break;
            }
            for (uint32_t k = 0; k < w; k++) {
                d[i * w + k] = (uint8_t)((uint64_t)r >> (8u * k));
            }
        }
        return;
    }
    if (op >= EMU_IR_V_WMACCU && op <= EMU_IR_V_WMACCUS) {
        const bool sgn_a = op == EMU_IR_V_WMACC || op == EMU_IR_V_WMACCUS;
        const bool sgn_b = op == EMU_IR_V_WMACC || op == EMU_IR_V_WMACCSU;
        const uint64_t m2 = (w == 2u) ? 0xFFFFFFFFull : 0xFFFFull;

        for (uint32_t i = 0; i < vl; i++) {
            uint8_t sbuf[4] = {(uint8_t)scalar, (uint8_t)(scalar >> 8), 0u, 0u};
            const int64_t x = vop_lane(a + i * w, w, sgn_a);
            const int64_t y = vop_lane(vx ? sbuf : b + i * w, w, sgn_b);
            const int64_t acc = vop_lane(d + i * 2u * w, 2u * w, false);
            const uint64_t r = ((uint64_t)acc + (uint64_t)(x * y)) & m2;

            for (uint32_t k = 0; k < 2u * w; k++) {
                d[i * 2u * w + k] = (uint8_t)(r >> (8u * k));
            }
        }
        return;
    }
    for (uint32_t i = 0; i < vl; i++) {
        const int64_t sa = vop_lane(a + i * w, w, true);
        const int64_t ua = vop_lane(a + i * w, w, false);
        uint8_t sbuf[4] = {(uint8_t)scalar, (uint8_t)(scalar >> 8),
                           (uint8_t)(scalar >> 16), (uint8_t)(scalar >> 24)};
        const uint8_t *const bp = vx ? sbuf : b + i * w;
        const int64_t sb = vop_lane(bp, w, true);
        const int64_t ub = vop_lane(bp, w, false);
        const int64_t ud = vop_lane(d + i * w, w, false); /* vd before */
        const unsigned cnt = (unsigned)(ub & (8u * w - 1u));
        int64_t r;

        switch (op) {
        case EMU_IR_V_ADD: r = ua + ub; break;
        case EMU_IR_V_SUB: r = ua - ub; break;
        case EMU_IR_V_RSUB: r = ub - ua; break;
        case EMU_IR_V_AND: r = ua & ub; break;
        case EMU_IR_V_OR: r = ua | ub; break;
        case EMU_IR_V_XOR: r = ua ^ ub; break;
        case EMU_IR_V_MINU: r = (ua < ub) ? ua : ub; break;
        case EMU_IR_V_MIN: r = (sa < sb) ? sa : sb; break;
        case EMU_IR_V_MAXU: r = (ua > ub) ? ua : ub; break;
        case EMU_IR_V_MAX: r = (sa > sb) ? sa : sb; break;
        case EMU_IR_V_MUL: r = (int64_t)((uint64_t)ua * (uint64_t)ub); break;
        case EMU_IR_V_SLL: r = (int64_t)((uint64_t)ua << cnt); break;
        case EMU_IR_V_SRL: r = ua >> cnt; break;
        case EMU_IR_V_SRA: r = sa >> cnt; break;
        /* the exact average, rounded by the mode */
        case EMU_IR_V_AADDU: r = rnd_mine(ua + ub, 1u, rm); break;
        case EMU_IR_V_AADD: r = rnd_mine(sa + sb, 1u, rm); break;
        case EMU_IR_V_MACC: r = (int64_t)((uint64_t)ud + (uint64_t)ub * (uint64_t)ua); break;
        case EMU_IR_V_NMSAC: r = (int64_t)((uint64_t)ud - (uint64_t)ub * (uint64_t)ua); break;
        case EMU_IR_V_MADD: r = (int64_t)((uint64_t)ub * (uint64_t)ud + (uint64_t)ua); break;
        case EMU_IR_V_NMSUB: r = (int64_t)((uint64_t)ua - (uint64_t)ub * (uint64_t)ud); break;
        case EMU_IR_V_ID: r = (int64_t)i; break;
        default: r = ub; break;
        }
        for (uint32_t k = 0; k < w; k++) {
            d[i * w + k] = (uint8_t)(((uint64_t)r & m) >> (8u * k));
        }
    }
}

static bool vop_run(vop_cpu_t *c)
{
    static uint8_t *exec;

    if (exec == NULL) {
        void *const p =
            mmap(NULL, IR_TEST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return false;
        }
        exec = (uint8_t *)p;
    }
    emu_ir_optimise(&g_b, &g_vop_target, EMU_IR_F_ALL, NULL);
    emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
    if (!emu_ir_lower(&g_b, &g_vop_target) || emu_jit_overflowed()) {
        return false;
    }
    ((uint32_t (*)(void *))(void *)exec)(c);
    return true;
}

static void test_lower_vop(void)
{
    static const uint32_t k_scalars[] = {0u, 1u, 0xFFFFFFFFu, 0x80u,
                                         0x8000u, 0x80000000u, 7u, 33u};
    uint32_t seed = 0x9E3779B9u;
    unsigned ran = 0u;
    unsigned expected = 0u;
    unsigned lowerable = 0u;
    unsigned bad = 0u;

    for (uint32_t op = 0; op < EMU_IR_V_COUNT; op++) {
        for (uint32_t sew = 0; sew < 3u; sew++) {
            for (uint32_t vx = 0; vx < 2u; vx++) {
                const uint8_t aux = EMU_IR_VOP_AUX(op, sew, vx != 0u);

                if (!emu_ir_can_lower(EMU_IR_VOP, aux)) {
                    continue;
                }
                lowerable++;
                for (uint32_t lg = 0; lg < 4u; lg++) {
                    const uint32_t nregs = 1u << lg;
                    const bool wide = EMU_IR_V_IS_WIDE(op);
                    const bool narrow = EMU_IR_V_IS_NARROW(op);

                    /* the averages and the clips, under every rounding mode */
                    const uint32_t nrm = (op == EMU_IR_V_AADDU || op == EMU_IR_V_AADD ||
                                          op == EMU_IR_V_NCLIPU || op == EMU_IR_V_NCLIP)
                                             ? 4u : 1u;

                    expected += 8u * nrm;
                    if ((wide || narrow) && lg == 3u) {
                        ran += 8u * nrm; /* vd would be 16 registers: no such form */
                        continue;
                    }
                    const uint32_t w = 1u << sew;
                    const uint32_t lanes = nregs * EMU_IR_VREG_BYTES / w;
                    const uint32_t k_vls[] = {0u, 1u, EMU_IR_VREG_BYTES / w - 1u,
                                              EMU_IR_VREG_BYTES / w,
                                              EMU_IR_VREG_BYTES / w + 1u,
                                              lanes / 2u + 1u, lanes - 1u, lanes};

                    for (uint32_t vr = 0; vr < 8u * nrm; vr++) {
                        const uint32_t vi = vr / nrm;
                        const uint32_t rm = vr % nrm;
                        const uint32_t vl = (k_vls[vi] > lanes) ? lanes : k_vls[vi];
                        const uint32_t scalar = k_scalars[(op + vi + lg) % 8u];
                        /* vd, vs2, vs1 each the start of its own group */
                        const uint32_t vd = 0u, vs2 = 8u, vs1 = 16u;
                        vop_cpu_t got, want, ref;

                        got.pc = 0u;
                        got.sat = 0u;
                        memset(got.pad, 0, sizeof(got.pad));
                        for (uint32_t i = 0; i < sizeof(got.v); i++) {
                            seed = seed * 1103515245u + 12345u;
                            uint8_t x = (uint8_t)(seed >> 16);
                            /* the edges, often */
                            if ((i % 7u) == 0u) {
                                x = (uint8_t)((i & 8u) ? 0x80u : 0x7Fu);
                            } else if ((i % 11u) == 0u) {
                                x = 0xFFu;
                            }
                            ((uint8_t *)got.v)[i] = x;
                        }
                        for (uint32_t i = 0;
                             i < (wide ? 2u : 1u) * nregs * EMU_IR_VREG_BYTES; i++) {
                            ((uint8_t *)got.v)[vd * EMU_IR_VREG_BYTES + i] =
                                0xA5u; /* no result is all A5 */
                        }
                        want = got;
                        want.pc = 0x1000u; /* the exit's */
                        ref = want;
                        vop_mine(&want, op, w, vx != 0u, scalar, vd, vs2, vs1, vl, rm, NULL);
                        if (narrow) {
                            if (emu_ir_vop_narrow_ref(
                                    (uint8_t *)ref.v + vd * EMU_IR_VREG_BYTES,
                                    (uint8_t *)ref.v + vs2 * EMU_IR_VREG_BYTES,
                                    (uint8_t *)ref.v + vs1 * EMU_IR_VREG_BYTES, NULL,
                                    scalar, aux, nregs, vl, rm)) {
                                ref.sat = 1u;
                            }
                        } else {
                            emu_ir_vop_ref((uint8_t *)ref.v + vd * EMU_IR_VREG_BYTES,
                                           (uint8_t *)ref.v + vs2 * EMU_IR_VREG_BYTES,
                                           (uint8_t *)ref.v + vs1 * EMU_IR_VREG_BYTES,
                                           scalar, aux, nregs, vl, rm);
                        }

                        emu_ir_reset(&g_b);
                        const uint16_t tv = emu_ir_const(&g_b, vl);
                        const uint16_t ts =
                            vx ? emu_ir_const(&g_b, scalar) : EMU_IR_NO_TEMP;
                        (void)emu_ir_emit(&g_b, EMU_IR_VOP, aux, ts, tv,
                                          EMU_IR_VOP_IMM(vd, vs2, vs1, lg) |
                                              EMU_IR_VOP_IMM_RM(rm), 0u);
                        /* Not to pc 0, the block's own start: that is a loop. */
                        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                          EMU_IR_NO_TEMP, 0x1000u, 0u);
                        if (!vop_run(&got)) {
                            bad++;
                            continue;
                        }
                        ran++;
                        if (memcmp(&got, &want, sizeof(got)) != 0 ||
                            memcmp(&ref, &want, sizeof(ref)) != 0) {
                            if (bad++ < 4u) {
                                printf("  vop op %u sew %u vx %u nregs %u vl %u rm %u "
                                       "scalar %08x: lowered %s, ref %s\n",
                                       op, sew, vx, nregs, vl, rm, scalar,
                                       memcmp(&got, &want, sizeof(got)) ? "WRONG"
                                                                         : "ok",
                                       memcmp(&ref, &want, sizeof(ref)) ? "WRONG"
                                                                         : "ok");
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    /* SSE2 alone lowers 36 of the 90 forms; nothing here may have been
     * skipped into a pass. */
    CHECK(lowerable >= 36u);
    CHECK_EQ(ran, expected);
}

/*
 * EMU_IR_VOPM, lowered and run: every single-width form the host lowers
 * under a mask in v24 -- outside every group -- of random bits with the
 * edges forced in (all set, none, alternating), against
 * emu_ir_vopm_ref and against the test's own reading: the unmasked
 * result (vop_mine) kept where the bit is set, vd's old element where
 * not, and for the merge the bit's choice of s1 or s2.
 */
static void test_lower_vopm(void)
{
    uint32_t seed = 0x2545F491u;
    unsigned ran = 0u;
    unsigned expected = 0u;
    unsigned lowerable = 0u;
    unsigned bad = 0u;

    for (uint32_t op = 0; op < EMU_IR_V_COUNT; op++) {
        const bool wide = EMU_IR_V_IS_WIDE(op);
        const bool narrow = EMU_IR_V_IS_NARROW(op);

        for (uint32_t sew = 0; sew < 3u; sew++) {
            for (uint32_t vx = 0; vx < 2u; vx++) {
                const uint8_t aux = EMU_IR_VOP_AUX(op, sew, vx != 0u);

                if (!emu_ir_can_lower(EMU_IR_VOPM, aux)) {
                    continue;
                }
                lowerable++;
                /* a wide or narrow form's vd or vs2 is twice the group:
                 * at most four registers a group, vd's at most eight */
                for (uint32_t lg = 0; lg < ((wide || narrow) ? 3u : 4u); lg++) {
                    for (uint32_t pat = 0; pat < 4u; pat++) {
                        const uint32_t nregs = 1u << lg;
                        const uint32_t w = 1u << sew;
                        /* vd's element width: twice the element's, wide */
                        const uint32_t dw = wide ? 2u * w : w;
                        const uint32_t lanes = nregs * EMU_IR_VREG_BYTES / w;
                        const uint32_t vl = (pat == 3u) ? lanes - 1u : lanes - (lg + pat) % 3u;
                        const uint32_t scalar = 0x80000000u ^ (op * 0x01010101u) ^ pat;
                        const uint32_t vd = 0u, vs2 = 8u, vs1 = 16u, vmr = 24u;
                        vop_cpu_t got, want, ref, un;

                        memset(&got, 0, sizeof(got));
                        for (uint32_t i = 0; i < sizeof(got.v); i++) {
                            seed = seed * 1103515245u + 12345u;
                            ((uint8_t *)got.v)[i] = (uint8_t)(seed >> 16);
                        }
                        for (uint32_t i = 0; i < EMU_IR_VREG_BYTES; i++) {
                            got.v[vmr][i] = (pat == 0u) ? 0xFFu : (pat == 1u) ? 0x00u
                                            : (pat == 2u) ? 0x55u : got.v[vmr][i];
                        }
                        un = got;
                        un.pc = 0x1000u;
                        if (op == EMU_IR_V_MERGE) {
                            vop_mine(&un, EMU_IR_V_MV, w, vx != 0u, scalar, vd, vs2, vs1, vl, 0u, NULL);
                        } else {
                            vop_mine(&un, op, w, vx != 0u, scalar, vd, vs2, vs1, vl, 0u,
                                     narrow ? got.v[vmr] : NULL);
                        }
                        want = got;
                        want.pc = 0x1000u;
                        want.sat = un.sat; /* only active elements set it */
                        expected++;
                        for (uint32_t i = 0; i < vl; i++) {
                            const bool on = ((got.v[vmr][i >> 3] >> (i & 7u)) & 1u) != 0u;
                            uint8_t *const de = (uint8_t *)want.v + vd * EMU_IR_VREG_BYTES + i * dw;

                            if (on) {
                                memcpy(de, (uint8_t *)un.v + vd * EMU_IR_VREG_BYTES + i * dw, dw);
                            } else if (op == EMU_IR_V_MERGE) {
                                memcpy(de, (uint8_t *)got.v + vs2 * EMU_IR_VREG_BYTES + i * w, w);
                            }
                        }
                        ref = got;
                        ref.pc = 0x1000u;
                        if (emu_ir_vopm_ref((uint8_t *)ref.v + vd * EMU_IR_VREG_BYTES,
                                            (uint8_t *)ref.v + vs2 * EMU_IR_VREG_BYTES,
                                            (uint8_t *)ref.v + vs1 * EMU_IR_VREG_BYTES,
                                            (uint8_t *)ref.v + vmr * EMU_IR_VREG_BYTES,
                                            scalar, aux, nregs, vl, 0u)) {
                            ref.sat = 1u;
                        }
                        emu_ir_reset(&g_b);
                        const uint16_t tv = emu_ir_const(&g_b, vl);
                        const uint16_t ts = vx ? emu_ir_const(&g_b, scalar) : EMU_IR_NO_TEMP;

                        (void)emu_ir_emit(&g_b, EMU_IR_VOPM, aux, ts, tv,
                                          EMU_IR_VOPM_IMM(vd, vs2, vs1, lg, vmr), 0u);
                        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                          EMU_IR_NO_TEMP, 0x1000u, 0u);
                        if (!vop_run(&got)) {
                            bad++;
                            continue;
                        }
                        ran++;
                        if (memcmp(&got, &want, sizeof(got)) != 0 ||
                            memcmp(&ref, &want, sizeof(ref)) != 0) {
                            if (bad++ < 4u) {
                                printf("  vopm op %u sew %u vx %u nregs %u vl %u pat %u: "
                                       "lowered %s, ref %s\n", op, sew, vx, nregs, vl, pat,
                                       memcmp(&got, &want, sizeof(got)) ? "WRONG" : "ok",
                                       memcmp(&ref, &want, sizeof(ref)) ? "WRONG" : "ok");
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    CHECK(lowerable >= 50u);
    CHECK_EQ(ran, expected);
}


/*
 * EMU_IR_VRED, lowered and run: every reduction the host lowers, at each
 * width, masked and not, groups of 1 to 8, vl of 0, 1, half, all but one
 * and all, under four masks, with vd disjoint from the sources, vs1
 * itself, vs2's first register and its last -- against emu_ir_vred_ref
 * and against the test's own reading in 64-bit integers.
 */
static uint64_t red_elem(const uint8_t *p, uint32_t w, bool sign)
{
    uint64_t v = 0u;

    for (uint32_t k = 0; k < w; k++) {
        v |= (uint64_t)p[k] << (8u * k);
    }
    if (sign && (v >> (8u * w - 1u)) != 0u) {
        v |= ~(uint64_t)0 << (8u * w);
    }
    return v;
}

static void red_mine(vop_cpu_t *c, uint32_t rop, uint32_t sew, bool masked,
                     uint32_t vd, uint32_t vs2, uint32_t vs1, uint32_t vmr,
                     uint32_t vl)
{
    const uint8_t *const file = (const uint8_t *)c->v;
    const uint32_t w = 1u << sew;
    const bool wide = rop >= EMU_IR_R_WSUMU;
    const uint32_t rw = wide ? 2u * w : w;
    const uint64_t rmask = (rw == 4u) ? 0xFFFFFFFFu : ((uint64_t)1 << (8u * rw)) - 1u;
    const bool sgn = rop == EMU_IR_R_MIN || rop == EMU_IR_R_MAX || rop == EMU_IR_R_WSUM;
    int64_t acc = (int64_t)red_elem(file + vs1 * EMU_IR_VREG_BYTES, rw, sgn && !wide);
    uint8_t out[4];

    if (vl == 0u) {
        return;
    }
    for (uint32_t i = 0; i < vl; i++) {
        if (masked && ((file[vmr * EMU_IR_VREG_BYTES + i / 8u] >> (i % 8u)) & 1u) == 0u) {
            continue;
        }
        const int64_t e = (int64_t)red_elem(file + vs2 * EMU_IR_VREG_BYTES + i * w, w, sgn);

        switch (rop) {
        case EMU_IR_R_SUM:
        case EMU_IR_R_WSUMU:
        case EMU_IR_R_WSUM: acc = (int64_t)(((uint64_t)acc + (uint64_t)e) & rmask); break;
        case EMU_IR_R_AND: acc &= e; break;
        case EMU_IR_R_OR: acc |= e; break;
        case EMU_IR_R_XOR: acc ^= e; break;
        case EMU_IR_R_MINU:
        case EMU_IR_R_MIN: acc = (e < acc) ? e : acc; break;
        default: acc = (e > acc) ? e : acc; break; /* MAXU, MAX */
        }
    }
    for (uint32_t k = 0; k < rw; k++) {
        out[k] = (uint8_t)((uint64_t)acc >> (8u * k));
    }
    memcpy((uint8_t *)c->v + vd * EMU_IR_VREG_BYTES, out, rw);
}

static void test_lower_vred(void)
{
    uint32_t seed = 0x6A09E667u;
    unsigned ran = 0u;
    unsigned lowerable = 0u;
    unsigned bad = 0u;

    for (uint32_t rop = 0; rop < EMU_IR_R_COUNT; rop++) {
        for (uint32_t sew = 0; sew < 3u; sew++) {
            for (uint32_t m = 0; m < 2u; m++) {
                const uint8_t aux = EMU_IR_VRED_AUX(rop, sew, m != 0u);

                if (!emu_ir_can_lower(EMU_IR_VRED, aux)) {
                    continue;
                }
                lowerable++;
                for (uint32_t lg = 0; lg < 4u; lg++) {
                    for (uint32_t pat = 0; pat < 20u; pat++) {
                        const uint32_t nregs = 1u << lg;
                        const uint32_t lanes = nregs * EMU_IR_VREG_BYTES / (1u << sew);
                        const uint32_t vls[5] = {0u, 1u, lanes / 2u + 1u, lanes - 1u, lanes};
                        const uint32_t vl = vls[pat % 5u];
                        const uint32_t vs2 = 8u, vs1 = 24u, vmr = 0u;
                        const uint32_t vds[4] = {28u, vs1, vs2, vs2 + nregs - 1u};
                        const uint32_t vd = vds[pat / 5u];
                        vop_cpu_t got, want, ref;

                        memset(&got, 0, sizeof(got));
                        for (uint32_t i = 0; i < sizeof(got.v); i++) {
                            seed = seed * 1103515245u + 12345u;
                            ((uint8_t *)got.v)[i] = (uint8_t)(seed >> 16);
                        }
                        /* the mask: all, none, alternate, random */
                        for (uint32_t i = 0; i < EMU_IR_VREG_BYTES; i++) {
                            const uint32_t q = (pat + lg) % 4u;

                            got.v[vmr][i] = (q == 0u) ? 0xFFu : (q == 1u) ? 0x00u
                                            : (q == 2u) ? 0xAAu : got.v[vmr][i];
                        }
                        got.pc = 0u;
                        want = got;
                        want.pc = 0x1000u;
                        red_mine(&want, rop, sew, m != 0u, vd, vs2, vs1, vmr, vl);
                        ref = got;
                        ref.pc = 0x1000u;
                        emu_ir_vred_ref((uint8_t *)ref.v + vd * EMU_IR_VREG_BYTES,
                                        (uint8_t *)ref.v + vs2 * EMU_IR_VREG_BYTES,
                                        (uint8_t *)ref.v + vs1 * EMU_IR_VREG_BYTES,
                                        m ? (uint8_t *)ref.v + vmr * EMU_IR_VREG_BYTES
                                          : NULL,
                                        aux, nregs, vl);
                        emu_ir_reset(&g_b);
                        (void)emu_ir_emit(&g_b, EMU_IR_VRED, aux, EMU_IR_NO_TEMP,
                                          emu_ir_const(&g_b, vl),
                                          EMU_IR_VOPM_IMM(vd, vs2, vs1, lg, vmr), 0u);
                        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                          EMU_IR_NO_TEMP, 0x1000u, 0u);
                        if (!vop_run(&got)) {
                            bad++;
                            continue;
                        }
                        ran++;
                        if (memcmp(&got, &want, sizeof(got)) != 0 ||
                            memcmp(&ref, &want, sizeof(ref)) != 0) {
                            if (bad++ < 4u) {
                                printf("  vred rop %u sew %u masked %u nregs %u vl %u vd %u: "
                                       "lowered %s, ref %s\n", rop, sew, m, nregs, vl, vd,
                                       memcmp(&got, &want, sizeof(got)) ? "WRONG" : "ok",
                                       memcmp(&ref, &want, sizeof(ref)) ? "WRONG" : "ok");
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    CHECK(lowerable >= 40u);
    CHECK_EQ(ran, lowerable * 4u * 20u);
}

/*
 * EMU_IR_VCMP, lowered and run: every comparison, width and form, masked
 * and not, groups of 1 to 8, vl of 0, 1, a register's last element and
 * the next's first, all but one and all -- vd disjoint from the sources,
 * at vs2's first register, at vs1's, and at the mask register -- against
 * emu_ir_vcmp_ref and against the test's own reading, an element at a
 * time in order, as the interpreter has it, through C's int64_t. The
 * operands carry the relations random bytes miss: vs1 equal to vs2 or
 * one either side of it, a scalar equal to an element, and the values
 * either side of the sign bit, where signed and unsigned disagree.
 */
static void cmp_mine(vop_cpu_t *c, uint32_t cmp, uint32_t sew, bool vx,
                     bool masked, uint32_t vd, uint32_t vs2, uint32_t vs1,
                     uint32_t vmr, uint32_t scalar, uint32_t vl)
{
    uint8_t *const file = (uint8_t *)c->v;
    const uint32_t w = 1u << sew;

    for (uint32_t i = 0; i < vl; i++) {
        if (masked && ((file[vmr * EMU_IR_VREG_BYTES + i / 8u] >> (i % 8u)) & 1u) == 0u) {
            continue;
        }
        const uint64_t ua = red_elem(file + vs2 * EMU_IR_VREG_BYTES + i * w, w, false);
        const int64_t sa = (int64_t)red_elem(file + vs2 * EMU_IR_VREG_BYTES + i * w, w, true);
        uint8_t sb_bytes[4];

        for (uint32_t k = 0; k < 4u; k++) {
            sb_bytes[k] = (uint8_t)(scalar >> (8u * k));
        }
        const uint8_t *const bp =
            vx ? sb_bytes : file + vs1 * EMU_IR_VREG_BYTES + i * w;
        const uint64_t ub = red_elem(bp, w, false);
        const int64_t sb = (int64_t)red_elem(bp, w, true);
        bool m;

        switch (cmp) {
        case EMU_IR_VC_EQ: m = ua == ub; break;
        case EMU_IR_VC_NE: m = ua != ub; break;
        case EMU_IR_VC_LTU: m = ua < ub; break;
        case EMU_IR_VC_LT: m = sa < sb; break;
        case EMU_IR_VC_LEU: m = ua <= ub; break;
        case EMU_IR_VC_LE: m = sa <= sb; break;
        case EMU_IR_VC_GTU: m = ua > ub; break;
        default: m = sa > sb; break;
        }
        uint8_t *const at = file + vd * EMU_IR_VREG_BYTES + i / 8u;

        *at = (uint8_t)((*at & ~(1u << (i % 8u))) | ((m ? 1u : 0u) << (i % 8u)));
    }
}

static void test_lower_vcmp(void)
{
    uint32_t seed = 0xBB67AE85u;
    unsigned ran = 0u;
    unsigned lowerable = 0u;
    unsigned bad = 0u;
    unsigned cases = 0u;

    for (uint32_t cmp = 0; cmp < EMU_IR_VC_COUNT; cmp++) {
        for (uint32_t sew = 0; sew < 3u; sew++) {
            for (uint32_t form = 0; form < 4u; form++) {
                const bool vx = (form & 1u) != 0u;
                const bool masked = (form & 2u) != 0u;
                const uint8_t aux = EMU_IR_VCMP_AUX(cmp, sew, vx, masked);
                const uint32_t w = 1u << sew;

                if (!emu_ir_can_lower(EMU_IR_VCMP, aux)) {
                    continue;
                }
                lowerable++;
                for (uint32_t lg = 0; lg < 4u; lg++) {
                    for (uint32_t pat = 0; pat < 24u; pat++) {
                        const uint32_t nregs = 1u << lg;
                        const uint32_t per = EMU_IR_VREG_BYTES / w;
                        const uint32_t lanes = nregs * per;
                        const uint32_t vls[6] = {0u, 1u, per - 1u, per + 1u, lanes - 1u,
                                                 lanes};
                        const uint32_t vl = (vls[pat % 6u] > lanes) ? lanes : vls[pat % 6u];
                        const uint32_t vs2 = 8u, vs1 = 16u, vmr = 0u;
                        /* disjoint; vs2's first; vs1's (or v0 when vx); the mask */
                        const uint32_t vds[4] = {28u, vs2, vx ? 30u : vs1,
                                                 masked ? vmr : 29u};
                        const uint32_t vd = vds[pat / 6u];
                        uint32_t scalar;
                        vop_cpu_t got, want, ref;

                        memset(&got, 0, sizeof(got));
                        for (uint32_t i = 0; i < sizeof(got.v); i++) {
                            seed = seed * 1103515245u + 12345u;
                            ((uint8_t *)got.v)[i] = (uint8_t)(seed >> 16);
                        }
                        /* vs2: random, or the values about the sign bit */
                        if ((pat & 1u) != 0u) {
                            static const uint8_t k_edge[4] = {0x7Fu, 0x80u, 0xFFu, 0x00u};

                            for (uint32_t i = 0; i < nregs * EMU_IR_VREG_BYTES; i++) {
                                seed = seed * 1103515245u + 12345u;
                                ((uint8_t *)got.v[vs2])[i] =
                                    ((i + 1u) % w == 0u) ? k_edge[(seed >> 16) & 3u]
                                                         : (uint8_t)(seed >> 20);
                            }
                        }
                        /* vs1: vs2's element, one below it or one above it, or random */
                        for (uint32_t i = 0; i < lanes; i++) {
                            seed = seed * 1103515245u + 12345u;
                            const uint32_t how = (seed >> 16) & 3u;
                            uint64_t e = red_elem((uint8_t *)got.v[vs2] + i * w, w, false);

                            if (how == 3u) {
                                continue;
                            }
                            e += (how == 0u) ? 0u : (how == 1u) ? (uint64_t)-1 : 1u;
                            for (uint32_t k = 0; k < w; k++) {
                                ((uint8_t *)got.v[vs1])[i * w + k] = (uint8_t)(e >> (8u * k));
                            }
                        }
                        /* the scalar: an element of vs2, with junk above SEW, or random */
                        seed = seed * 1103515245u + 12345u;
                        scalar = (uint32_t)red_elem((uint8_t *)got.v[vs2] +
                                                        ((seed >> 16) % lanes) * w, w, false);
                        if (w < 4u) {
                            scalar |= (seed | 1u) << (8u * w); /* junk above SEW */
                        }
                        if ((pat % 3u) == 2u) {
                            scalar = seed ^ 0x5A5A5A5Au;
                        }
                        /* the mask: all, none, alternate, random */
                        for (uint32_t i = 0; i < EMU_IR_VREG_BYTES; i++) {
                            const uint32_t q = (pat + lg + sew) % 4u;

                            got.v[vmr][i] = (q == 0u) ? 0xFFu : (q == 1u) ? 0x00u
                                            : (q == 2u) ? 0xAAu : got.v[vmr][i];
                        }
                        got.pc = 0u;
                        want = got;
                        want.pc = 0x1000u;
                        cmp_mine(&want, cmp, sew, vx, masked, vd, vs2, vs1, vmr, scalar, vl);
                        ref = got;
                        ref.pc = 0x1000u;
                        emu_ir_vcmp_ref((uint8_t *)ref.v + vd * EMU_IR_VREG_BYTES,
                                        (uint8_t *)ref.v + vs2 * EMU_IR_VREG_BYTES,
                                        (uint8_t *)ref.v + vs1 * EMU_IR_VREG_BYTES,
                                        masked ? (uint8_t *)ref.v + vmr * EMU_IR_VREG_BYTES
                                               : NULL,
                                        scalar, aux, nregs, vl);
                        emu_ir_reset(&g_b);
                        (void)emu_ir_emit(&g_b, EMU_IR_VCMP, aux,
                                          vx ? emu_ir_const(&g_b, scalar) : EMU_IR_NO_TEMP,
                                          emu_ir_const(&g_b, vl),
                                          EMU_IR_VOPM_IMM(vd, vs2, vs1, lg, vmr), 0u);
                        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                          EMU_IR_NO_TEMP, 0x1000u, 0u);
                        cases++;
                        if (!vop_run(&got)) {
                            bad++;
                            continue;
                        }
                        ran++;
                        if (memcmp(&got, &want, sizeof(got)) != 0 ||
                            memcmp(&ref, &want, sizeof(ref)) != 0) {
                            if (bad++ < 4u) {
                                printf("  vcmp %u sew %u vx %u masked %u nregs %u vl %u vd %u: "
                                       "lowered %s, ref %s\n", cmp, sew, vx, masked, nregs, vl,
                                       vd, memcmp(&got, &want, sizeof(got)) ? "WRONG" : "ok",
                                       memcmp(&ref, &want, sizeof(ref)) ? "WRONG" : "ok");
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    CHECK_EQ(lowerable, EMU_IR_VC_COUNT * 3u * 4u);
    CHECK_EQ(ran, cases);
    CHECK_EQ(ran, lowerable * 4u * 24u);
}

/*
 * EMU_IR_SPAN and what is in one, lowered and run: by the window and by
 * the TLB, at both ends of each and a step past -- a window's end and a
 * page's are the same address here -- misaligned, for a store with the
 * guard set or a page that may only be read, with the address in a
 * register and, when others want them more, in the frame. The target's
 * `span` counts, so what should have been inline and was not fails too.
 */
static void test_lower_span(void)
{
    enum { NOWHERE, WINDOW, TLB, NWAYS };
    static const struct {
        const char *what;
        uint32_t addr;
        uint32_t bytes;
        uint32_t al;
        bool store;
        bool guard;
        bool readonly;
        bool asks; /* `span`, whatever the way */
        bool traps;
    } k[] = {
        {"first", 0x5F80u, 66u, 2u, false, false, false, false, false},
        {"last", 0x6000u - 66u, 66u, 2u, false, false, false, false, false},
        {"all of it", 0x5F80u, 128u, 4u, false, false, false, false, false},
        {"a word past", 0x6002u - 66u, 66u, 2u, false, false, false, true, false},
        {"a byte past", 0x6001u - 5u, 5u, 1u, false, false, false, true, false},
        {"a long past", 0x6004u - 12u, 12u, 4u, false, false, false, true, false},
        {"past", 0x6000u, 8u, 2u, false, false, false, true, false},
        {"below", 0x5F7Eu, 8u, 2u, false, false, false, true, true},
        {"odd", 0x5F85u, 8u, 2u, false, false, false, true, true},
        {"even, for a long", 0x5F86u, 8u, 4u, false, false, false, true, true},
        {"odd, for a byte", 0x5F85u, 7u, 1u, false, false, false, false, false},
        {"guarded, read", 0x5F90u, 8u, 2u, false, true, false, false, false},
        {"read-only, read", 0x5F90u, 8u, 2u, false, false, true, false, false},
        {"stored", 0x5F90u, 32u, 2u, true, false, false, false, false},
        {"stored last", 0x6000u - 32u, 32u, 2u, true, false, false, false, false},
        {"stored past", 0x6002u - 32u, 32u, 2u, true, false, false, true, false},
        {"stored odd", 0x5F91u, 32u, 2u, true, false, false, true, true},
        {"guarded", 0x5F90u, 32u, 2u, true, true, false, true, false},
        {"read-only", 0x5F90u, 32u, 2u, true, false, true, true, false},
    };
    static fake_cpu_t cpu;
    static uint8_t before[sizeof(g_mem)];

    for (uint32_t i = 0; i < sizeof(g_mem); i++) {
        before[i] = (uint8_t)(0x83u + 37u * i);
    }
    for (uint32_t n = 0; n < sizeof(k) / sizeof(k[0]) * NWAYS * 3u; n++) {
        const uint32_t c = n / (NWAYS * 3u);
        const uint32_t way = (n / 3u) % NWAYS;
        const uint32_t kind = n % 3u; /* 2: interpreted */
        const uint32_t end = k[c].bytes;
        /* Below the memory there is nothing to compare with. */
        const uint8_t *const at =
            (k[c].addr < SPAN_BASE) ? before : &before[k[c].addr - SPAN_BASE];
        const bool asks = k[c].asks && !(k[c].readonly && way == WINDOW);
        uint32_t want13 = 0u;

        if (way == TLB && k[c].addr < SPAN_BASE) {
            continue; /* the page has more below, and g_mem has not */
        }
        memset(&cpu, 0, sizeof(cpu));
        memset(cpu.tlb, 0xFF, sizeof(cpu.tlb));
        memcpy(g_mem, before, sizeof(g_mem));
        cpu.tlb[1].read = 5u;
        cpu.tlb[1].write = k[c].readonly ? EMU_DTLB_NONE : 5u;
        cpu.tlb[1].addend = (uintptr_t)g_mem - SPAN_BASE;
        cpu.guard = k[c].guard ? 1u : 0u;
        cpu.r[1] = k[c].addr;
        cpu.r[6] = 0xCAFEF00Du;
        cpu.r[7] = 0x12345678u;

        emu_ir_reset(&g_b);
        if (way == WINDOW) {
            g_b.has_fast = true;
            g_b.fast.base = SPAN_BASE;
            g_b.fast.size = 0x80u;
            g_b.fast.host = g_mem;
            g_b.fast.store_guard_offset = (uint32_t)offsetof(fake_cpu_t, guard);
        } else if (way == TLB) {
            g_b.has_dtlb = true;
            g_b.dtlb.table_offset = (uint32_t)offsetof(fake_cpu_t, tlb);
            g_b.dtlb.index_mask = 3u;
            g_b.dtlb.store_guard_offset = (uint32_t)offsetof(fake_cpu_t, guard);
        }

        /* others with more uses than the span, for the frame's sake */
        uint16_t others[6];

        for (uint32_t r = 0; r < 6u && kind == 1u; r++) {
            cpu.r[8u + r] = 0x01010101u << r;
            others[r] = emu_ir_get(&g_b, 8u + r);
        }

        /* A register and the flags, written again behind the span: a block
         * that stops there leaves what they were before it. */
        const uint16_t at_reg = emu_ir_get(&g_b, 1u);

        emu_ir_put(&g_b, 15u, emu_ir_const(&g_b, 1u));
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, at_reg, at_reg, 0u,
                          EMU_IR_F_ALL);

        const uint16_t s = emu_ir_emit(
            &g_b, EMU_IR_SPAN, 0u, at_reg, EMU_IR_NO_TEMP,
            EMU_IR_SPAN_IMM(k[c].bytes, k[c].al, k[c].store), 0u);

        emu_ir_put(&g_b, 15u, emu_ir_const(&g_b, 2u));
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, at_reg,
                          emu_ir_const(&g_b, 1u), 0u, EMU_IR_F_ALL);
        if (kind == 1u) {
            /* All live at the span and read for the last time before what
             * is in it: the allocator then leaves the span the frame, at
             * each of the four places its end may have there. */
            const uint32_t adds = 24u + (c + way) % 4u;
            uint16_t x = others[0];

            want13 = cpu.r[8];
            for (uint32_t j = 0; j < adds; j++) {
                x = emu_ir_alu(&g_b, EMU_IR_ADD, x, others[j % 6u]);
                want13 += cpu.r[8u + j % 6u];
            }
            emu_ir_put(&g_b, 13u, x);
        }
#define LD(sz, sg, o)                                                          \
    emu_ir_emit(&g_b, EMU_IR_SPAN_LD, EMU_IR_MEM_AUX(sz, sg), s,               \
                EMU_IR_NO_TEMP, (o), 0u)
#define ST(sz, v, o)                                                           \
    (void)emu_ir_emit(&g_b, EMU_IR_SPAN_ST, EMU_IR_MEM_AUX(sz, 0u), s, (v), (o), 0u)
        if (k[c].store) {
            const uint16_t v = emu_ir_get(&g_b, 6u);

            ST(4u, v, 0u);
            ST(1u, v, 5u);
            ST(2u, emu_ir_get(&g_b, 7u), 6u);
            ST(4u, emu_ir_get(&g_b, 7u), end - 4u);
        } else {
            emu_ir_put(&g_b, 2u, LD(4u, 0u, 0u));
            emu_ir_put(&g_b, 3u, LD(1u, 1u, end - 1u));
            emu_ir_put(&g_b, 4u, LD(1u, 0u, end - 1u));
            emu_ir_put(&g_b, 5u, LD(2u, 1u, 1u));
            emu_ir_put(&g_b, 6u, LD(2u, 0u, 1u));
            emu_ir_put(&g_b, 7u, LD(4u, 0u, end - 4u));
        }
#undef LD
#undef ST
        emu_ir_put(&g_b, 14u, emu_ir_const(&g_b, 0xABCDu));

        g_fake_spans = 0u;

        const bool ran =
            (kind == 2u) ? emu_ir_interp(&g_b, (emu_cpu_t *)&cpu, &g_fake_target, NULL)
                         : lower_and_run(&cpu);
        uint8_t want[sizeof(g_mem)];
        bool ok = ran && g_fake_spans == ((asks || way == NOWHERE || kind == 2u) ? 1u : 0u) &&
                  cpu.r[14] == (k[c].traps ? 0u : 0xABCDu) &&
                  cpu.r[15] == (k[c].traps ? 1u : 2u) &&
                  ((cpu.flags & FAKE_F_Z) != 0u) == k[c].traps;

        memcpy(want, before, sizeof(want));
        if (!k[c].traps && k[c].store) {
            uint8_t *const w = &want[k[c].addr - SPAN_BASE];
            static const uint8_t first[8] = {0x0Du, 0xF0u, 0xFEu, 0xCAu, 0u,
                                             0x0Du, 0x78u, 0x56u};
            static const uint8_t last[4] = {0x78u, 0x56u, 0x34u, 0x12u};

            for (uint32_t i = 0; i < 8u; i++) {
                if (i != 4u) {
                    w[i] = first[i];
                }
            }
            memcpy(&w[end - 4u], last, 4u);
        } else if (!k[c].traps) {
#define B(i) ((uint32_t)at[i])
            ok = ok && cpu.r[2] == (B(0) | B(1) << 8 | B(2) << 16 | B(3) << 24) &&
                 cpu.r[3] == (uint32_t)(int32_t)(int8_t)at[end - 1u] &&
                 cpu.r[4] == B(end - 1u) &&
                 cpu.r[5] == (uint32_t)(int32_t)(int16_t)(B(1) | B(2) << 8) &&
                 cpu.r[6] == (B(1) | B(2) << 8) &&
                 cpu.r[7] == (B(end - 4u) | B(end - 3u) << 8 | B(end - 2u) << 16 |
                              B(end - 1u) << 24);
#undef B
            ok = ok && (kind != 1u || cpu.r[13] == want13);
        }
        CHECK(ok);
        CHECK(memcmp(g_mem, want, sizeof(want)) == 0);
        if (!ok || memcmp(g_mem, want, sizeof(want)) != 0) {
            printf("  span %s, way %u, kind %u: ran %d, asked %u, end %x\n", k[c].what,
                   (unsigned)way, (unsigned)kind, ran, g_fake_spans, (unsigned)cpu.r[14]);
        }
    }
}

/*
 * EMU_IR_VMEM, lowered and run: the inline copy where vl fills the group
 * and every byte is in the window, the element loop where vl is short
 * and its bytes are, the helper everywhere else -- vl 0, an address
 * below the window, an access ending one byte past it, a store while
 * the reservation guard is set -- and the helper's
 * calls counted, so a case that should have been inline and was not
 * fails as surely as a wrong byte. The helper here is the reference: a
 * byte copy of vl elements, from the cpu's own record of the layout.
 */
typedef struct {
    uint32_t pc;
    uint32_t vl_seen;
    int32_t stride; /* EMU_IR_VMEMS's, which its helper reads from here */
    uint8_t guard;
    uint8_t pad[3];
    uint8_t v[32][EMU_IR_VREG_BYTES];
} vmem_cpu_t;

static uint8_t g_vmem_ram[512];
static uint32_t g_vmem_calls;
#define VMEM_BASE 0x1000u

/* c is the layout: vd, bytes of the group, element bytes, store, and
 * from bit 17 whether a mask selects the elements and its register. */
static uint32_t vmem_helper(emu_cpu_t *cpu, uint32_t c, uint32_t addr,
                            uint32_t vl)
{
    vmem_cpu_t *const m = (vmem_cpu_t *)(void *)cpu;
    /* As bytes: m->v[vd][i] past 15 is undefined, and -O3 used it. */
    uint8_t *const reg = (uint8_t *)m->v + (c & 31u) * EMU_IR_VREG_BYTES;
    const uint32_t eb = (c >> 8) & 0xFFu;
    const bool store = (c & 0x10000u) != 0u;

    g_vmem_calls++;
    m->vl_seen = vl;
    for (uint32_t i = 0; i < vl * eb; i++) {
        const uint32_t a = addr + i - VMEM_BASE;
        const uint32_t e = i / eb;

        if ((c & 0x20000u) != 0u &&
            ((m->v[(c >> 18) & 31u][e / 8u] >> (e % 8u)) & 1u) == 0u) {
            continue;
        }
        if (a >= sizeof(g_vmem_ram)) {
            return 1u; /* a fault: the block stops */
        }
        if (store) {
            g_vmem_ram[a] = reg[i];
        } else {
            reg[i] = g_vmem_ram[a];
        }
    }
    return 0u;
}

static const void *const k_vmem_helpers[] = {(const void *)vmem_helper};

static uint32_t vmem_vreg_offset(uint32_t n)
{
    return (uint32_t)offsetof(vmem_cpu_t, v) + n * EMU_IR_VREG_BYTES;
}

static const emu_ir_target_t g_vmem_target = {
    .reg_offset = vop_reg_offset,
    .vreg_offset = vmem_vreg_offset,
    .pc_offset = (uint32_t)offsetof(vmem_cpu_t, pc),
    .helpers = k_vmem_helpers,
    .helper_count = 1u,
};

static bool vmem_run(vmem_cpu_t *c, uint32_t addr, uint32_t vl, uint32_t vd,
                     uint32_t glg, uint32_t frac, uint32_t eew, bool store,
                     bool guard_set, uint32_t mask)
{
    static uint8_t *exec;

    if (exec == NULL) {
        void *const p =
            mmap(NULL, IR_TEST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return false;
        }
        exec = (uint8_t *)p;
    }
    emu_ir_reset(&g_b);
    g_b.has_fast = true;
    g_b.fast.base = VMEM_BASE;
    g_b.fast.size = sizeof(g_vmem_ram);
    g_b.fast.host = g_vmem_ram;
    g_b.fast.store_guard_offset = (uint32_t)offsetof(vmem_cpu_t, guard);
    c->guard = guard_set ? 1u : 0u;

    const uint32_t layout = vd | ((1u << eew) << 8) | (store ? 0x10000u : 0u) |
                            ((mask != 0u) ? 0x20000u | (mask << 18) : 0u);

    emu_ir_vmem(&g_b, 0u, emu_ir_const(&g_b, addr), emu_ir_const(&g_b, vl),
                emu_ir_const(&g_b, layout),
                EMU_IR_VMEM_IMM(vd, glg, eew, store) | EMU_IR_VMEM_FRAC(frac) |
                    ((mask != 0u) ? EMU_IR_VMEM_MASK(mask) : 0u));
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                      0x2000u, 0u);
    emu_ir_optimise(&g_b, &g_vmem_target, EMU_IR_F_ALL, NULL);
    emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
    if (!emu_ir_lower(&g_b, &g_vmem_target) || emu_jit_overflowed()) {
        return false;
    }
    ((uint32_t (*)(void *))(void *)exec)(c);
    return true;
}

static void test_lower_vmem(void)
{
    /* addr, vl, glg, eew, store, guard, inline? */
    static const struct {
        uint32_t addr, vl, glg, eew;
        bool store, guard, fast;
        uint32_t frac; /* a group of 16 >> frac bytes */
        uint32_t mask; /* the register whose bits select, or 0 for none */
    } k[] = {
        {VMEM_BASE + 3u, 16u, 0u, 0u, false, false, true, 0u, 0u},   /* e8 m1, odd */
        {VMEM_BASE + 64u, 8u, 1u, 2u, false, false, true, 0u, 0u},   /* e32 m2 */
        {VMEM_BASE + 0u, 64u, 3u, 1u, false, false, true, 0u, 0u},   /* e16 m8 */
        {VMEM_BASE + 384u, 32u, 3u, 2u, false, false, true, 0u, 0u}, /* ends at the end */
        {VMEM_BASE + 385u, 32u, 3u, 2u, false, false, false, 0u, 0u}, /* a byte past */
        {VMEM_BASE - 16u, 4u, 0u, 2u, false, false, false, 0u, 0u},   /* below: faults */
        {VMEM_BASE + 32u, 7u, 1u, 2u, false, false, true, 0u, 0u},   /* vl short: the loop */
        {VMEM_BASE + 32u, 0u, 0u, 0u, false, false, false, 0u, 0u},  /* vl 0 */
        {VMEM_BASE + 100u, 32u, 2u, 1u, true, false, true, 0u, 0u},  /* store e16 m4 */
        {VMEM_BASE + 101u, 4u, 0u, 2u, true, false, true, 0u, 0u},   /* store, odd */
        {VMEM_BASE + 101u, 4u, 0u, 2u, true, true, false, 0u, 0u},   /* the guard */
        {VMEM_BASE + 200u, 3u, 0u, 2u, true, false, true, 0u, 0u},   /* store short */
        {VMEM_BASE + 500u, 3u, 0u, 2u, false, false, true, 0u, 0u},  /* short, to the end */
        {VMEM_BASE + 501u, 3u, 0u, 2u, false, false, false, 0u, 0u}, /* a byte past */
        {VMEM_BASE + 497u, 15u, 0u, 0u, true, false, true, 0u, 0u},  /* e8 store, to the end */
        {VMEM_BASE + 497u, 16u, 0u, 0u, true, false, false, 0u, 0u}, /* the group: a byte past */
        {VMEM_BASE + 200u, 3u, 0u, 2u, true, true, false, 0u, 0u},   /* short, the guard */
        {VMEM_BASE - 4u, 2u, 0u, 2u, false, false, false, 0u, 0u},   /* short, below */
        /* a fractional LMUL's group, whole: 8, 4 and 2 bytes */
        {VMEM_BASE + 33u, 8u, 0u, 0u, false, false, true, 1u, 0u},
        {VMEM_BASE + 504u, 4u, 0u, 1u, false, false, true, 1u, 0u}, /* to the end */
        {VMEM_BASE + 505u, 4u, 0u, 1u, false, false, false, 1u, 0u}, /* a byte past */
        {VMEM_BASE + 99u, 2u, 0u, 2u, true, false, true, 1u, 0u},
        {VMEM_BASE + 33u, 4u, 0u, 0u, false, false, true, 2u, 0u},
        {VMEM_BASE + 508u, 2u, 0u, 1u, true, false, true, 2u, 0u},
        {VMEM_BASE + 509u, 2u, 0u, 1u, true, false, false, 2u, 0u},
        {VMEM_BASE + 33u, 2u, 0u, 0u, false, false, true, 3u, 0u},
        {VMEM_BASE + 510u, 1u, 0u, 1u, false, false, true, 3u, 0u},
        {VMEM_BASE + 510u, 2u, 0u, 0u, true, false, true, 3u, 0u},
        {VMEM_BASE + 511u, 2u, 0u, 0u, true, false, false, 3u, 0u},
        {VMEM_BASE + 40u, 2u, 0u, 0u, true, true, false, 3u, 0u}, /* the guard */
        {VMEM_BASE + 40u, 1u, 0u, 0u, true, false, true, 3u, 0u}, /* short */
        {VMEM_BASE + 40u, 3u, 0u, 0u, false, false, true, 2u, 0u},
        {VMEM_BASE + 40u, 0u, 0u, 0u, false, false, false, 2u, 0u}, /* vl 0 */
        /* under a mask, v3 or v20: whole groups, short, at every width */
        {VMEM_BASE + 3u, 16u, 0u, 0u, false, false, true, 0u, 3u},
        {VMEM_BASE + 61u, 16u, 0u, 0u, true, false, true, 0u, 20u},
        {VMEM_BASE + 65u, 32u, 2u, 1u, false, false, true, 0u, 20u},
        {VMEM_BASE + 100u, 32u, 2u, 1u, true, false, true, 0u, 3u},
        {VMEM_BASE + 384u, 32u, 3u, 2u, false, false, true, 0u, 20u}, /* to the end */
        {VMEM_BASE + 385u, 32u, 3u, 2u, true, false, false, 0u, 20u}, /* a byte past */
        {VMEM_BASE + 201u, 3u, 0u, 2u, true, false, true, 0u, 3u},    /* short, odd */
        {VMEM_BASE + 40u, 2u, 0u, 1u, false, false, true, 2u, 3u},    /* fractional */
        {VMEM_BASE + 40u, 4u, 0u, 2u, true, true, false, 0u, 3u},     /* the guard */
        {VMEM_BASE + 40u, 0u, 0u, 2u, false, false, false, 0u, 3u},   /* vl 0 */
        {VMEM_BASE - 4u, 4u, 0u, 2u, false, false, false, 0u, 3u},    /* below */
    };
    unsigned bad = 0u;

    for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        vmem_cpu_t got;
        uint8_t ram_want[sizeof(g_vmem_ram)];
        vmem_cpu_t want;

        for (uint32_t j = 0; j < sizeof(g_vmem_ram); j++) {
            g_vmem_ram[j] = (uint8_t)(j * 7u + 1u);
        }
        memset(&got, 0, sizeof(got));
        for (uint32_t j = 0; j < sizeof(got.v); j++) {
            ((uint8_t *)got.v)[j] = (uint8_t)(0xA0u ^ j);
        }
        const uint32_t vd = 8u;

        /* What the access should leave: the reference helper, on copies. */
        want = got;
        memcpy(ram_want, g_vmem_ram, sizeof(ram_want));
        {
            uint8_t save[sizeof(g_vmem_ram)];
            const uint32_t layout =
                vd | ((1u << k[i].eew) << 8) | (k[i].store ? 0x10000u : 0u) |
                ((k[i].mask != 0u) ? 0x20000u | (k[i].mask << 18) : 0u);

            memcpy(save, g_vmem_ram, sizeof(save));
            (void)vmem_helper((emu_cpu_t *)(void *)&want, layout, k[i].addr,
                              k[i].vl);
            memcpy(ram_want, g_vmem_ram, sizeof(ram_want));
            memcpy(g_vmem_ram, save, sizeof(save));
        }
        g_vmem_calls = 0u;
        if (!vmem_run(&got, k[i].addr, k[i].vl, vd, k[i].glg, k[i].frac, k[i].eew,
                      k[i].store, k[i].guard, k[i].mask)) {
            bad++;
            continue;
        }
        want.pc = got.pc; /* the exit's, or the trap's untouched */
        want.vl_seen = got.vl_seen;
        want.guard = got.guard;
        const bool path_ok = (g_vmem_calls == 0u) == k[i].fast;

        if (memcmp(got.v, want.v, sizeof(got.v)) != 0 ||
            memcmp(g_vmem_ram, ram_want, sizeof(ram_want)) != 0 || !path_ok) {
            if (bad++ < 4u) {
                printf("  vmem case %u: %s%s%s\n", i,
                       memcmp(got.v, want.v, sizeof(got.v)) ? "registers " : "",
                       memcmp(g_vmem_ram, ram_want, sizeof(ram_want)) ? "ram "
                                                                       : "",
                       path_ok ? "" : "path");
            }
        }
    }
    CHECK_EQ(bad, 0u);
}

/*
 * EMU_IR_VMLOG, EMU_IR_VMSCAN and EMU_IR_VIOTA, lowered and run, against
 * their references and the test's own reading: a logical by its truth
 * table rather than the operator, a count and an index by walking the
 * bits in order. Every operation, width and group, vl at 0, 1, either
 * side of a word and a doubleword, and either side of the group's end.
 * The bits are drawn dense, all, none, or one set anywhere: a random
 * register answers "the first" in its first word every time.
 */
static const emu_ir_target_t g_vmask_target; /* PUT into pad, below */

static uint32_t vmask_reg_offset(uint32_t n)
{
    return (uint32_t)offsetof(vop_cpu_t, pad) + 4u * n;
}

static bool vmask_run(vop_cpu_t *c, const emu_ir_target_t *t)
{
    static uint8_t *exec;

    if (exec == NULL) {
        void *const p =
            mmap(NULL, IR_TEST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return false;
        }
        exec = (uint8_t *)p;
    }
    emu_ir_optimise(&g_b, t, EMU_IR_F_ALL, NULL);
    emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
    if (!emu_ir_lower(&g_b, t) || emu_jit_overflowed()) {
        return false;
    }
    ((uint32_t (*)(void *))(void *)exec)(c);
    return true;
}

static unsigned mbit(const vop_cpu_t *c, uint32_t reg, uint32_t i)
{
    return ((const uint8_t *)c->v)[reg * EMU_IR_VREG_BYTES + i / 8u] >> (i % 8u) & 1u;
}

/* A mask register's bits, by `how`: random, one set, none, all. */
static void mask_draw(vop_cpu_t *c, uint32_t reg, uint32_t how, uint32_t *seed)
{
    for (uint32_t i = 0; i < EMU_IR_VREG_BYTES; i++) {
        *seed = *seed * 1103515245u + 12345u;
        c->v[reg][i] = (how == 0u) ? (uint8_t)(*seed >> 16) : (how == 3u) ? 0xFFu : 0u;
    }
    if (how == 1u) {
        const uint32_t i = (*seed >> 20) % (8u * EMU_IR_VREG_BYTES);

        c->v[reg][i / 8u] = (uint8_t)(1u << (i % 8u));
    }
}

static const emu_ir_target_t g_vmask_target = {
    .reg_offset = vmask_reg_offset,
    .vreg_offset = vop_vreg_offset,
    .vsat_offset = (uint32_t)offsetof(vop_cpu_t, sat),
    .pc_offset = (uint32_t)offsetof(vop_cpu_t, pc),
};

static void test_lower_vmask(void)
{
    /* op's answer for s2, s1 = 00, 01, 10, 11, from bit 0 up */
    static const uint8_t k_truth[8] = {0x4u, 0x8u, 0xEu, 0x6u, 0xDu, 0x7u, 0x1u, 0x9u};
    uint32_t seed = 0x510E527Fu;
    unsigned bad = 0u, ran = 0u, lowerable = 0u;

    /* kind 0-7 a logical, 8 and 9 the scans, 10 viota */
    for (uint32_t kind = 0; kind < 11u; kind++) {
        for (uint32_t sew = 0; sew < 3u; sew++) {
            for (uint32_t masked = 0; masked < ((kind < 8u) ? 1u : 2u); masked++) {
                const emu_ir_op_t op = (kind < 8u)    ? EMU_IR_VMLOG
                                       : (kind < 10u) ? EMU_IR_VMSCAN
                                                      : EMU_IR_VIOTA;
                const uint32_t sub = (kind < 8u) ? kind : (kind < 10u) ? kind - 8u : 0u;
                const uint8_t aux = EMU_IR_VCMP_AUX(sub, sew, false, masked != 0u);

                if (!emu_ir_can_lower(op, aux)) {
                    continue;
                }
                lowerable++;
                for (uint32_t lg = 0; lg < 4u; lg++) {
                    for (uint32_t pat = 0; pat < 40u; pat++) {
                        const uint32_t w = 1u << sew;
                        const uint32_t lanes = (EMU_IR_VREG_BYTES << lg) / w;
                        const uint32_t vls[10] = {0u, 1u, 31u, 32u, 33u, 63u, 65u, 97u,
                                                  lanes - 1u, lanes};
                        const uint32_t vl =
                            (vls[pat % 10u] > lanes) ? lanes : vls[pat % 10u];
                        const uint32_t vs2 = 8u, vs1 = 9u, vmr = 5u;
                        /* a logical's vd: apart, s2's, s1's; viota's group apart */
                        const uint32_t vds[4] = {24u, vs2, vs1, 24u};
                        const uint32_t vd = (op == EMU_IR_VMLOG) ? vds[(pat / 10u) % 4u] : 24u;
                        const uint32_t imm = EMU_IR_VOPM_IMM(vd, vs2, vs1, lg, vmr);
                        vop_cpu_t got, want, ref;
                        uint32_t n = 0u, first = 0xFFFFFFFFu;

                        memset(&got, 0, sizeof(got));
                        for (uint32_t i = 0; i < sizeof(got.v); i++) {
                            seed = seed * 1103515245u + 12345u;
                            ((uint8_t *)got.v)[i] = (uint8_t)(seed >> 16);
                        }
                        mask_draw(&got, vs2, (pat / 10u + lg) % 4u, &seed);
                        if (pat % 3u == 0u) {
                            mask_draw(&got, vs1, (pat / 3u) % 4u, &seed);
                        }
                        if (pat % 2u == 0u) {
                            mask_draw(&got, vmr, (pat / 2u) % 4u, &seed);
                        }
                        got.pc = 0u;
                        want = got;
                        want.pc = 0x1000u;
                        for (uint32_t i = 0; i < vl; i++) {
                            const unsigned a = mbit(&got, vs2, i);
                            const unsigned act = !masked || mbit(&got, vmr, i);

                            if (op == EMU_IR_VMLOG) {
                                const unsigned r =
                                    (unsigned)k_truth[sub] >> (2u * a + mbit(&got, vs1, i)) & 1u;

                                want.v[vd][i / 8u] = (uint8_t)(
                                    (want.v[vd][i / 8u] & ~(1u << (i % 8u))) | (r << (i % 8u)));
                            } else if (op == EMU_IR_VIOTA && act) {
                                for (uint32_t k = 0; k < w; k++) {
                                    ((uint8_t *)want.v)[vd * EMU_IR_VREG_BYTES + i * w + k] =
                                        (uint8_t)(n >> (8u * k));
                                }
                            }
                            if (act && a) {
                                first = (n == 0u) ? i : first;
                                n++;
                            }
                        }
                        ref = got;
                        ref.pc = 0x1000u;
                        if (op == EMU_IR_VMLOG) {
                            emu_ir_vmlog_ref(ref.v[vd], ref.v[vs2], ref.v[vs1], sub, lanes, vl);
                        } else if (op == EMU_IR_VMSCAN) {
                            want.pad[1] = (sub == EMU_IR_VS_CPOP) ? n : first;
                            ref.pad[1] = emu_ir_vmscan_ref(ref.v[vs2], masked ? ref.v[vmr] : NULL,
                                                           sub, lanes, vl);
                        } else {
                            emu_ir_viota_ref(ref.v[vd], ref.v[vs2], masked ? ref.v[vmr] : NULL,
                                             sew, 1u << lg, vl);
                        }
                        emu_ir_reset(&g_b);
                        const uint16_t r = emu_ir_emit(&g_b, op, aux, EMU_IR_NO_TEMP,
                                                       emu_ir_const(&g_b, vl), imm, 0u);
                        if (op == EMU_IR_VMSCAN) {
                            (void)emu_ir_emit(&g_b, EMU_IR_PUT, 0u, r, EMU_IR_NO_TEMP, 1u, 0u);
                        }
                        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                          EMU_IR_NO_TEMP, 0x1000u, 0u);
                        if (!vmask_run(&got, &g_vmask_target)) {
                            bad++;
                            continue;
                        }
                        ran++;
                        if (memcmp(&got, &want, sizeof(got)) != 0 ||
                            memcmp(&ref, &want, sizeof(ref)) != 0) {
                            if (bad++ < 4u) {
                                printf("  vmask kind %u sew %u masked %u lg %u vl %u vd %u: "
                                       "lowered %s, ref %s\n", kind, sew, masked, lg, vl, vd,
                                       memcmp(&got, &want, sizeof(got)) ? "WRONG" : "ok",
                                       memcmp(&ref, &want, sizeof(ref)) ? "WRONG" : "ok");
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    /* the count is POPCNT's, which not every x86-64 has */
    CHECK(lowerable == 8u * 3u + 3u * 3u * 2u || lowerable == 8u * 3u + 2u * 3u * 2u);
    CHECK_EQ(ran, lowerable * 4u * 40u);
}

/* Element i of w bytes in the group at register reg, and its write. */
static uint64_t vel(const vop_cpu_t *c, uint32_t reg, uint32_t i, uint32_t w)
{
    uint64_t x = 0u;

    for (uint32_t k = w; k-- > 0u;) {
        x = (x << 8) | ((const uint8_t *)c->v)[reg * EMU_IR_VREG_BYTES + i * w + k];
    }
    return x;
}

static void vel_set(vop_cpu_t *c, uint32_t reg, uint32_t i, uint32_t w, uint64_t x)
{
    for (uint32_t k = 0; k < w; k++) {
        ((uint8_t *)c->v)[reg * EMU_IR_VREG_BYTES + i * w + k] = (uint8_t)(x >> (8u * k));
    }
}

static int64_t vel_sx(uint64_t x, uint32_t w)
{
    const uint32_t sh = 64u - 8u * w;

    return (int64_t)(x << sh) >> sh;
}

/*
 * EMU_IR_VFN's meaning as the vector specification words it, every
 * source read from `c`, the state before -- so that a function which
 * reads what it has already written differs -- and the active elements
 * written to `w`. In 64-bit integers throughout, by element index,
 * where emu_ir_vfn.c is C's own types a width at a time.
 */
static void vfn_mine(vop_cpu_t *w, const vop_cpu_t *c, uint32_t kind, uint32_t vd,
                     uint32_t vs2, uint32_t vs1, uint32_t vmr, uint32_t sew,
                     bool masked, bool vx, uint32_t x, uint32_t vlmax, uint32_t vl)
{
    const uint32_t eb = 1u << sew;
    /* the kinds with an operand of twice SEW: read for another, an
     * extension's to m8, it is past the last register */
    const bool twice = kind >= EMU_IR_VN_WADDU && kind <= EMU_IR_VN_NSRA;
    uint32_t packed = 0u;
    bool seen = false;

    for (uint32_t i = 0; i < vl; i++) {
        const bool on = !masked || mbit(c, vmr, i) != 0u;
        const uint64_t bu = vx ? (x & (0xFFFFFFFFu >> (32u - 8u * eb))) : vel(c, vs1, i, eb);
        const int64_t bs = vel_sx(bu, eb);
        const uint64_t a1 = vel(c, vs2, i, eb);
        const uint64_t a2 = twice ? vel(c, vs2, i, 2u * eb) : 0u;
        const uint64_t d2 = twice ? vel(c, vd, i, 2u * eb) : 0u;
        uint32_t rw = eb;
        uint64_t r;

        if (kind == EMU_IR_VN_COMPRESS) {
            if (mbit(c, vs1, i) != 0u) {
                vel_set(w, vd, packed++, eb, a1);
            }
            continue;
        }
        if (kind >= EMU_IR_VN_MSBF && kind <= EMU_IR_VN_MSIF) {
            const bool bit = on && mbit(c, vs2, i) != 0u;
            const bool first = bit && !seen;

            if (on) {
                const bool v = (kind == EMU_IR_VN_MSOF) ? first
                               : (kind == EMU_IR_VN_MSIF) ? !seen
                                                          : !seen && !bit;

                w->v[vd][i / 8u] = (uint8_t)((w->v[vd][i / 8u] & ~(1u << (i % 8u))) |
                                             ((unsigned)v << (i % 8u)));
            }
            seen = seen || bit;
            continue;
        }
        if (!on) {
            continue;
        }
        switch (kind) {
        case EMU_IR_VN_ZEXT: r = vel(c, vs2, i, eb >> vs1); break; /* vs1: log2 f */
        case EMU_IR_VN_SEXT: r = (uint64_t)vel_sx(vel(c, vs2, i, eb >> vs1), eb >> vs1); break;
        case EMU_IR_VN_WADDU: r = a1 + bu; rw *= 2u; break;
        case EMU_IR_VN_WADD: r = (uint64_t)(vel_sx(a1, eb) + bs); rw *= 2u; break;
        case EMU_IR_VN_WSUBU: r = a1 - bu; rw *= 2u; break;
        case EMU_IR_VN_WSUB: r = (uint64_t)(vel_sx(a1, eb) - bs); rw *= 2u; break;
        case EMU_IR_VN_WADDU_W: r = a2 + bu; rw *= 2u; break;
        case EMU_IR_VN_WADD_W: r = a2 + (uint64_t)bs; rw *= 2u; break;
        case EMU_IR_VN_WSUBU_W: r = a2 - bu; rw *= 2u; break;
        case EMU_IR_VN_WSUB_W: r = a2 - (uint64_t)bs; rw *= 2u; break;
        case EMU_IR_VN_WMULU: r = a1 * bu; rw *= 2u; break;
        case EMU_IR_VN_WMULSU: r = (uint64_t)(vel_sx(a1, eb) * (int64_t)bu); rw *= 2u; break;
        case EMU_IR_VN_WMUL: r = (uint64_t)(vel_sx(a1, eb) * bs); rw *= 2u; break;
        case EMU_IR_VN_WMACCU: r = d2 + a1 * bu; rw *= 2u; break;
        case EMU_IR_VN_WMACC: r = d2 + (uint64_t)(vel_sx(a1, eb) * bs); rw *= 2u; break;
        case EMU_IR_VN_WMACCUS:
            r = d2 + (uint64_t)(vel_sx(a1, eb) * (int64_t)bu);
            rw *= 2u;
            break;
        case EMU_IR_VN_WMACCSU: r = d2 + (uint64_t)((int64_t)a1 * bs); rw *= 2u; break;
        case EMU_IR_VN_NSRL: r = a2 >> (bu % (16u * eb)); break;
        case EMU_IR_VN_NSRA: r = (uint64_t)(vel_sx(a2, 2u * eb) >> (bu % (16u * eb))); break;
        case EMU_IR_VN_MULHU: r = (a1 * bu) >> (8u * eb); break;
        case EMU_IR_VN_MULHSU: r = (uint64_t)((vel_sx(a1, eb) * (int64_t)bu) >> (8u * eb)); break;
        case EMU_IR_VN_MULH: r = (uint64_t)((vel_sx(a1, eb) * bs) >> (8u * eb)); break;
        case EMU_IR_VN_SLIDEUP:
            if (i < x) {
                continue;
            }
            r = vel(c, vs2, i - x, eb);
            break;
        case EMU_IR_VN_SLIDEDOWN:
            r = ((uint64_t)i + x < vlmax) ? vel(c, vs2, i + x, eb) : 0u;
            break;
        case EMU_IR_VN_SLIDE1UP: r = (i == 0u) ? x : vel(c, vs2, i - 1u, eb); break;
        case EMU_IR_VN_SLIDE1DOWN: r = (i + 1u == vl) ? x : vel(c, vs2, i + 1u, eb); break;
        case EMU_IR_VN_GATHER: {
            const uint64_t k = vx ? x : bu; /* the scalar whole, not SEW of it */

            r = (k < vlmax) ? vel(c, vs2, (uint32_t)k, eb) : 0u;
            break;
        }
        default: { /* GATHER16 */
            const uint64_t k = vel(c, vs1, i, 2u);

            r = (k < vlmax) ? vel(c, vs2, (uint32_t)k, eb) : 0u;
            break;
        }
        }
        vel_set(w, vd, i, rw, r);
    }
}

/*
 * EMU_IR_VFN: every kind, width, LMUL from a quarter (an eighth for a
 * source) to 8, operand form and mask, with vl at both ends and between
 * and the scalar at every edge a slide or a gather has -- lowered, run
 * and compared whole with vfn_mine, so a register or an element it had
 * no business writing fails as surely as a wrong one. Where RISC-V lets
 * vd meet a source, half the cases do: in place for the slides down and
 * the narrowing shifts, and a narrower source in vd's highest registers.
 */
static void test_lower_vfn(void)
{
    uint32_t seed = 0x1F83D9ABu;
    unsigned bad = 0u, ran = 0u, met = 0u;
    unsigned kinds[EMU_IR_VN_COUNT] = {0u};

    for (uint32_t kind = 0; kind < EMU_IR_VN_MVR; kind++) {
        const bool ext = kind == EMU_IR_VN_ZEXT || kind == EMU_IR_VN_SEXT;
        const bool w_form = kind >= EMU_IR_VN_WADDU_W && kind <= EMU_IR_VN_WSUB_W;
        const bool wide = kind >= EMU_IR_VN_WADDU && kind <= EMU_IR_VN_WMACCSU;
        const bool nar = kind == EMU_IR_VN_NSRL || kind == EMU_IR_VN_NSRA;
        const bool mask_op = kind >= EMU_IR_VN_MSBF && kind <= EMU_IR_VN_MSIF;

        CHECK(emu_ir_can_lower(EMU_IR_VFN, (uint8_t)kind));
        for (uint32_t sew = 0; sew < 3u; sew++) {
            for (int32_t lg = -2; lg < 4; lg++) {
                const uint32_t nlg = (lg > 0) ? (uint32_t)lg : 0u;
                const uint32_t frac = (lg < 0) ? (uint32_t)-lg : 0u;
                const uint32_t vlmax = ((EMU_IR_VREG_BYTES << nlg) >> sew) >> frac;

                /* SEW / LMUL at most ELEN, and no EEW past 32 bits */
                if (sew + frac > 2u || ((wide || nar) && (sew > 1u || lg > 2)) ||
                    (ext && sew == 0u) ||
                    (kind == EMU_IR_VN_GATHER16 && sew == 0u && lg > 2)) {
                    continue;
                }
                for (uint32_t pat = 0; pat < 96u; pat++) {
                    const uint32_t vls[6] = {0u, 1u, vlmax / 2u, vlmax - 1u, vlmax,
                                             vlmax / 3u + 1u};
                    const uint32_t vl = (vls[pat % 6u] > vlmax) ? vlmax : vls[pat % 6u];
                    const bool masked = (pat / 6u) % 2u != 0u &&
                                        kind != EMU_IR_VN_COMPRESS;
                    const bool vx = (pat / 12u) % 2u != 0u;
                    const uint32_t f = (ext && sew == 2u) ? 1u + (pat / 12u) % 2u : 1u;
                    const uint32_t vmr = 5u;
                    uint32_t vd = 16u, vs2 = 8u, vs1 = 24u;
                    vop_cpu_t got, want;
                    uint32_t x;

                    if ((pat / 24u) % 2u != 0u) { /* where they may meet */
                        const int32_t slg = ext ? lg - (int32_t)f : lg;
                        const uint32_t dg = (wide && lg >= 0) ? 2u << nlg : 1u << nlg;

                        if (kind == EMU_IR_VN_SLIDEDOWN || kind == EMU_IR_VN_SLIDE1DOWN || nar) {
                            vs2 = vd;
                            met++;
                        } else if ((ext || (wide && !w_form)) && slg >= 0) {
                            vs2 = vd + dg - (1u << (uint32_t)slg);
                            met++;
                        } else if (kind >= EMU_IR_VN_MULHU && kind <= EMU_IR_VN_MULH) {
                            vs2 = vd;
                            met++;
                        }
                    }
                    if (ext) {
                        vs1 = f; /* its log2, in vs1's field */
                    }
                    memset(&got, 0, sizeof(got));
                    for (uint32_t i = 0; i < sizeof(got.v); i++) {
                        seed = seed * 1103515245u + 12345u;
                        ((uint8_t *)got.v)[i] = (uint8_t)(seed >> 16);
                    }
                    if (mask_op || kind == EMU_IR_VN_COMPRESS) {
                        mask_draw(&got, mask_op ? vs2 : vs1, (pat / 24u + nlg) % 4u, &seed);
                    }
                    if (pat % 4u == 0u) {
                        mask_draw(&got, vmr, (pat / 4u) % 4u, &seed);
                    }
                    if (kind == EMU_IR_VN_GATHER || kind == EMU_IR_VN_GATHER16) {
                        /* an index in range, or at the end of it, mostly */
                        const uint32_t ib = (kind == EMU_IR_VN_GATHER) ? 1u << sew : 2u;

                        for (uint32_t i = 0; i < vlmax; i++) {
                            seed = seed * 1103515245u + 12345u;
                            if ((seed >> 28) != 0u) {
                                vel_set(&got, vs1, i, ib, (seed >> 16) % (vlmax + 2u));
                            }
                        }
                    }
                    seed = seed * 1103515245u + 12345u;
                    {
                        const uint32_t xs[8] = {0u, 1u, vl - 1u, vl, vlmax - 1u, vlmax,
                                                0xFFFFFFFFu, seed ^ (seed >> 13)};

                        x = xs[(seed >> 16) % 8u];
                    }
                    got.pc = 0u;
                    want = got;
                    want.pc = 0x1000u;
                    vfn_mine(&want, &got, kind, vd, vs2, vs1, vmr, sew, masked, vx, x, vlmax,
                             vl);
                    emu_ir_reset(&g_b);
                    (void)emu_ir_emit(&g_b, EMU_IR_VFN, (uint8_t)kind, emu_ir_const(&g_b, x),
                                      emu_ir_const(&g_b, vl),
                                      EMU_IR_VFN_IMM(vd, vs2, vs1, nlg, vmr, sew, masked, vx,
                                                     frac), 0u);
                    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                                      0x1000u, 0u);
                    if (!vmask_run(&got, &g_vmask_target)) {
                        bad++;
                        continue;
                    }
                    ran++;
                    kinds[kind]++;
                    if (memcmp(&got, &want, sizeof(got)) != 0 && bad++ < 6u) {
                        printf("  vfn kind %u sew %u lg %d vl %u/%u masked %u vx %u x %08x vd %u "
                               "vs2 %u: WRONG\n", kind, sew, (int)lg, vl, vlmax, masked, vx, x,
                               vd, vs2);
                    }
                }
            }
        }
        CHECK(kinds[kind] >= 96u * 7u);
    }
    CHECK_EQ(bad, 0u);
    CHECK(met > 4000u);
    CHECK(ran > 30000u);

    /* vmv<n>r.v: whole registers whatever vl, and vd == vs2 is nothing */
    for (uint32_t lg = 0; lg < 4u; lg++) {
        for (uint32_t same = 0; same < 2u; same++) {
            vop_cpu_t got, want;

            for (uint32_t i = 0; i < sizeof(got.v); i++) {
                ((uint8_t *)got.v)[i] = (uint8_t)(i * 13u + (i >> 5));
            }
            got.pc = got.sat = got.pad[0] = got.pad[1] = 0u;
            want = got;
            want.pc = 0x1000u;
            memcpy(want.v[16], got.v[same ? 16 : 8], EMU_IR_VREG_BYTES << lg);
            emu_ir_reset(&g_b);
            (void)emu_ir_emit(&g_b, EMU_IR_VFN, EMU_IR_VN_MVR, EMU_IR_NO_TEMP,
                              emu_ir_const(&g_b, 0u),
                              EMU_IR_VFN_IMM(16u, same ? 16u : 8u, 0u, lg, 0u, 0u, false, false,
                                             0u), 0u);
            (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0x1000u,
                              0u);
            CHECK(vmask_run(&got, &g_vmask_target));
            CHECK(memcmp(&got, &want, sizeof(got)) == 0);
        }
    }
}

/*
 * EMU_IR_VTOX and EMU_IR_XTOV: element 0 out with its sign, and in with
 * the rest of the register as it was -- nothing at all where vl is 0.
 */
static void test_lower_vscalar(void)
{
    static const uint32_t k_x[4] = {0x00000000u, 0x89ABCDEFu, 0x7F6F7F7Fu, 0xFFFF80FFu};

    for (uint32_t sew = 0; sew < 3u; sew++) {
        const uint8_t aux = EMU_IR_VCMP_AUX(0u, sew, false, false);
        const uint32_t w = 1u << sew;

        CHECK(emu_ir_can_lower(EMU_IR_VTOX, aux));
        CHECK(emu_ir_can_lower(EMU_IR_XTOV, aux));
        for (uint32_t c = 0; c < 4u * 32u * 3u; c++) {
            const uint32_t x = k_x[c % 4u], reg = (c / 4u) % 32u;
            const uint32_t vl = ((const uint32_t[3]){0u, 1u, 9u})[c / 128u];
            vop_cpu_t got, want;

            memset(&got, 0, sizeof(got));
            for (uint32_t i = 0; i < sizeof(got.v); i++) {
                ((uint8_t *)got.v)[i] = (uint8_t)(i * 29u + c);
            }
            memcpy(got.v[reg], &k_x[(c + 1u) % 4u], 4u);
            want = got;
            want.pc = 0x1000u;
            want.pad[1] = (uint32_t)vel_sx(vel(&got, reg, 0u, w), w);
            if (vl != 0u) {
                vel_set(&want, reg, 0u, w, x);
            }
            emu_ir_reset(&g_b);
            const uint16_t r = emu_ir_emit(&g_b, EMU_IR_VTOX, aux, EMU_IR_NO_TEMP,
                                           EMU_IR_NO_TEMP, EMU_IR_VOP_IMM(0u, reg, 0u, 0u), 0u);
            (void)emu_ir_emit(&g_b, EMU_IR_XTOV, aux, emu_ir_const(&g_b, x),
                              emu_ir_const(&g_b, vl), EMU_IR_VOP_IMM(reg, 0u, 0u, 0u), 0u);
            /* read before the write above, used after it */
            (void)emu_ir_emit(&g_b, EMU_IR_PUT, 0u, r, EMU_IR_NO_TEMP, 1u, 0u);
            (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0x1000u,
                              0u);
            CHECK(vmask_run(&got, &g_vmask_target));
            CHECK(memcmp(&got, &want, sizeof(got)) == 0);
        }
    }
}

/*
 * EMU_IR_VMEMS, lowered and run: strides forward, backward and zero,
 * the first or the last element at either edge of the window and one
 * past it, the stride bound and one inside it, vl 0, a store with and
 * without the reservation guard -- each against the reference helper
 * on copies, and its calls counted, so that a case meant to be inline
 * and taken by the helper fails as surely as a wrong byte.
 */
static uint32_t vmems_helper(emu_cpu_t *cpu, uint32_t imm, uint32_t addr,
                             uint32_t vl)
{
    vmem_cpu_t *const m = (vmem_cpu_t *)(void *)cpu;
    uint8_t *const reg = (uint8_t *)m->v + EMU_IR_VMEM_VD(imm) * EMU_IR_VREG_BYTES;
    const uint32_t eb = 1u << EMU_IR_VMEM_EEW(imm);
    const bool store = EMU_IR_VMEM_STORE(imm);

    g_vmem_calls++;
    m->vl_seen = vl;
    for (uint32_t i = 0; i < vl; i++) {
        for (uint32_t k = 0; k < eb; k++) {
            const uint32_t a = addr + i * (uint32_t)m->stride + k - VMEM_BASE;

            if (a >= sizeof(g_vmem_ram)) {
                return 1u;
            }
            if (store) {
                g_vmem_ram[a] = reg[i * eb + k];
            } else {
                reg[i * eb + k] = g_vmem_ram[a];
            }
        }
    }
    return 0u;
}

static const void *const k_vmems_helpers[] = {(const void *)vmems_helper};

static const emu_ir_target_t g_vmems_target = {
    .reg_offset = vop_reg_offset,
    .vreg_offset = vmem_vreg_offset,
    .pc_offset = (uint32_t)offsetof(vmem_cpu_t, pc),
    .helpers = k_vmems_helpers,
    .helper_count = 1u,
};

static void test_lower_vmems(void)
{
    static const struct {
        uint32_t off; /* the address less VMEM_BASE */
        int32_t stride;
        uint32_t vl, eew;
        bool store, guard, fast;
    } k[] = {
        {0u, 16, 8u, 2u, false, false, true},         /* e32, every fourth word */
        {5u, 3, 16u, 0u, false, false, true},         /* e8, odd */
        {200u, -6, 10u, 1u, false, false, true},      /* backward */
        {508u, 0, 4u, 2u, false, false, true},        /* stride 0, at the end */
        {500u, 4, 3u, 2u, false, false, true},        /* the last ends at the end */
        {500u, 4, 4u, 2u, false, false, false},       /* and one past: faults */
        {10u, -5, 3u, 0u, false, false, true},        /* the last at 0 */
        {10u, -5, 4u, 0u, false, false, false},       /* one below: faults */
        {0xFFFFFFF0u, 4, 4u, 2u, false, false, false}, /* below the window */
        {0u, (int32_t)EMU_IR_VMEMS_STRIDE_MAX - 1, 1u, 2u, false, false, true},
        {0u, (int32_t)EMU_IR_VMEMS_STRIDE_MAX, 1u, 2u, false, false, false},
        {0u, -(int32_t)EMU_IR_VMEMS_STRIDE_MAX, 1u, 2u, false, false, true},
        {0u, -(int32_t)EMU_IR_VMEMS_STRIDE_MAX - 1, 1u, 2u, false, false, false},
        {100u, 7, 0u, 2u, false, false, true},        /* vl 0 */
        {100u, 6, 5u, 1u, true, false, true},         /* store e16 */
        {100u, 6, 5u, 1u, true, true, false},         /* the guard */
        {300u, -12, 8u, 2u, true, false, true},       /* store backward */
        {7u, 1, 16u, 0u, true, false, true},          /* store e8, stride 1 */
    };
    unsigned bad = 0u;

    for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        static uint8_t *exec;
        vmem_cpu_t got;
        vmem_cpu_t want;
        uint8_t ram_want[sizeof(g_vmem_ram)];
        const uint32_t vd = 8u;
        const uint32_t addr = VMEM_BASE + k[i].off;
        const uint32_t imm = EMU_IR_VMEMS_IMM(vd, k[i].eew, k[i].store, 0u);

        if (exec == NULL) {
            void *const p = mmap(NULL, IR_TEST_CODE_BYTES,
                                 PROT_READ | PROT_WRITE | PROT_EXEC,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (p == MAP_FAILED) {
                bad++;
                break;
            }
            exec = (uint8_t *)p;
        }
        for (uint32_t j = 0; j < sizeof(g_vmem_ram); j++) {
            g_vmem_ram[j] = (uint8_t)(j * 7u + 1u);
        }
        memset(&got, 0, sizeof(got));
        for (uint32_t j = 0; j < sizeof(got.v); j++) {
            ((uint8_t *)got.v)[j] = (uint8_t)(0xA0u ^ j);
        }
        got.stride = k[i].stride;
        got.guard = k[i].guard ? 1u : 0u;
        want = got;
        {
            uint8_t save[sizeof(g_vmem_ram)];

            memcpy(save, g_vmem_ram, sizeof(save));
            (void)vmems_helper((emu_cpu_t *)(void *)&want, imm, addr, k[i].vl);
            memcpy(ram_want, g_vmem_ram, sizeof(ram_want));
            memcpy(g_vmem_ram, save, sizeof(save));
        }
        emu_ir_reset(&g_b);
        g_b.has_fast = true;
        g_b.fast.base = VMEM_BASE;
        g_b.fast.size = sizeof(g_vmem_ram);
        g_b.fast.host = g_vmem_ram;
        g_b.fast.store_guard_offset = (uint32_t)offsetof(vmem_cpu_t, guard);
        emu_ir_vmems(&g_b, 0u, emu_ir_const(&g_b, addr), emu_ir_const(&g_b, k[i].vl),
                     emu_ir_const(&g_b, (uint32_t)k[i].stride), imm);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                          0x2000u, 0u);
        emu_ir_optimise(&g_b, &g_vmems_target, EMU_IR_F_ALL, NULL);
        emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
        if (!emu_ir_lower(&g_b, &g_vmems_target) || emu_jit_overflowed()) {
            bad++;
            continue;
        }
        g_vmem_calls = 0u;
        ((uint32_t (*)(void *))(void *)exec)(&got);
        want.pc = got.pc;
        want.vl_seen = got.vl_seen;
        const bool path_ok = (g_vmem_calls == 0u) == k[i].fast;

        if (memcmp(got.v, want.v, sizeof(got.v)) != 0 ||
            memcmp(g_vmem_ram, ram_want, sizeof(ram_want)) != 0 || !path_ok) {
            if (bad++ < 4u) {
                printf("  vmems case %u: %s%s%s\n", i,
                       memcmp(got.v, want.v, sizeof(got.v)) ? "registers " : "",
                       memcmp(g_vmem_ram, ram_want, sizeof(ram_want)) ? "ram " : "",
                       path_ok ? "" : "path");
            }
        }
    }
    CHECK_EQ(bad, 0u);
}

/*
 * EMU_IR_VFOP, lowered and run, against a reading element by element in
 * the host's scalar SSE -- addss, not the lowering's addps -- with MXCSR
 * set to the mode and its flags read back: a NaN made the canonical one,
 * as RISC-V's is, and the fused forms rounded once by rounding to odd (the
 * sum in double toward zero, its last bit set if inexact, then to single
 * in the mode), so libm is not needed. The interpreter's reference runs
 * beside it with this reading as the target's vfop, which tests its
 * plumbing: which operand is vs2, vs1, the scalar and vd -- and so does
 * x86-64's call to emu_ir_vfop_call, for the fused forms and the modes
 * it has no SSE for. The register file is special values -- signed
 * zeros, subnormals, the largest finite, infinities, quiet and
 * signalling NaNs -- and random bits, in the active lanes and the
 * inactive ones alike: a lane past vl or masked off that raised a flag
 * (a signalling NaN, a zero divisor) fails on fflags alone. RMM is not
 * asked: C cannot set it.
 */
#include <immintrin.h>

#include "../fuzz/vf_ref.h"

typedef struct {
    uint32_t pc;
    uint32_t fe; /* EMU_IR_FE_* the block handed over */
    uint32_t pad[2];
    uint8_t v[32][EMU_IR_VREG_BYTES];
} vfop_cpu_t;

static uint32_t vfop_vreg_offset(uint32_t n)
{
    return (uint32_t)offsetof(vfop_cpu_t, v) + n * EMU_IR_VREG_BYTES;
}

static uint32_t vfop_freg_offset(uint32_t n)
{
    (void)n;
    return 0u; /* no FGET or FPUT in these blocks */
}

static void vfop_fp_flags(emu_cpu_t *cpu, uint32_t flags)
{
    ((vfop_cpu_t *)(void *)cpu)->fe |= flags;
}

/* MXCSR's IE, ZE, OE, UE, PE (bits 0, 2, 3, 4, 5) as EMU_IR_FE_*. */
static uint32_t vf_fe(uint32_t mx)
{
    return ((mx & 0x01u) ? EMU_IR_FE_INVALID : 0u) |
           ((mx & 0x04u) ? EMU_IR_FE_DIVBYZERO : 0u) |
           ((mx & 0x08u) ? EMU_IR_FE_OVERFLOW : 0u) |
           ((mx & 0x10u) ? EMU_IR_FE_UNDERFLOW : 0u) |
           ((mx & 0x20u) ? EMU_IR_FE_INEXACT : 0u);
}

/*
 * A comparison by its own reading, no FPU in it: a NaN from the bits, the
 * order from the sign and magnitude as an integer -- 0 for either zero.
 * NV for a signalling NaN, and for LT and LE a quiet one too.
 */
static uint32_t vfc_mine(uint32_t op, uint32_t a, uint32_t b, uint32_t *flags)
{
    const uint32_t v[2] = {a, b};
    int64_t key[2];
    bool nan = false, snan = false;

    for (unsigned i = 0; i < 2u; i++) {
        const uint32_t mag = v[i] & 0x7FFFFFFFu;

        nan |= mag > 0x7F800000u;
        snan |= mag > 0x7F800000u && (mag & 0x00400000u) == 0u;
        key[i] = ((v[i] >> 31) != 0u) ? -(int64_t)mag : (int64_t)mag;
    }
    if (snan || (nan && op != EMU_IR_VF_FEQ)) {
        *flags |= EMU_IR_FE_INVALID;
    }
    if (nan) {
        return 0u;
    }
    return (op == EMU_IR_VF_FEQ)   ? key[0] == key[1]
           : (op == EMU_IR_VF_FLT) ? key[0] < key[1]
                                   : key[0] <= key[1];
}

/* RNE, RTZ, RDN, RUP as MXCSR's RC field */
static const uint32_t k_vf_rc[4] = {0u, 3u, 1u, 2u};

static float vf_f(uint32_t u)
{
    float f;

    memcpy(&f, &u, 4u);
    return f;
}

static uint32_t vf_u(float f)
{
    uint32_t u;

    memcpy(&u, &f, 4u);
    return u;
}

static uint32_t vf_mine(uint32_t op, uint32_t a, uint32_t b, uint32_t c,
                        uint32_t rm, uint32_t *flags)
{
    const uint32_t saved = _mm_getcsr();
    const uint32_t mode = 0x1F80u | (k_vf_rc[rm & 3u] << 13);
    const uint32_t ng = 0x80000000u;
    volatile float x = vf_f(a), y = vf_f(b);
    volatile float r;
    uint32_t m1 = a, m2 = b, ad = c; /* FMA: m1 * m2 + ad */

    if (op >= EMU_IR_VF_FEQ) { /* EMU_IR_VFCMP's */
        return vfc_mine(op, a, b, flags);
    }
    if (vf_ref_more(op, a, b, rm, flags, &m1)) {
        return m1; /* from the bits */
    }
    _mm_setcsr(mode);
    switch (op) {
    case EMU_IR_VF_ADD: r = x + y; break;
    case EMU_IR_VF_SUB: r = x - y; break;
    case EMU_IR_VF_RSUB: r = y - x; break;
    case EMU_IR_VF_MUL: r = x * y; break;
    case EMU_IR_VF_DIV: r = x / y; break;
    case EMU_IR_VF_RDIV: r = y / x; break;
    case EMU_IR_VF_SQRT: r = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); break;
    default:
        /* vfmacc: vs1 * vs2 + vd; vfmadd: vs1 * vd + vs2 */
        switch (op) {
        case EMU_IR_VF_MACC: m1 = b; m2 = a; ad = c; break;
        case EMU_IR_VF_NMACC: m1 = b ^ ng; m2 = a; ad = c ^ ng; break;
        case EMU_IR_VF_MSAC: m1 = b; m2 = a; ad = c ^ ng; break;
        case EMU_IR_VF_NMSAC: m1 = b ^ ng; m2 = a; ad = c; break;
        case EMU_IR_VF_MADD: m1 = b; m2 = c; ad = a; break;
        case EMU_IR_VF_NMADD: m1 = b ^ ng; m2 = c; ad = a ^ ng; break;
        case EMU_IR_VF_MSUB: m1 = b; m2 = c; ad = a ^ ng; break;
        default: m1 = b ^ ng; m2 = c; ad = a; break; /* NMSUB */
        }
        {
            volatile double p, s;
            uint64_t bits;

            _mm_setcsr(0x1F80u | (3u << 13)); /* toward zero */
            p = (double)vf_f(m1) * (double)vf_f(m2); /* exact */
            s = p + (double)vf_f(ad);
            if ((_mm_getcsr() & 0x20u) != 0u) {
                const double t = s;

                memcpy(&bits, &t, 8u);
                bits |= 1u; /* to odd: the sticky bit */
                memcpy((void *)&s, &bits, 8u);
            } else if (s == 0.0) {
                _mm_setcsr((_mm_getcsr() & 0x3Fu) | mode);
                s = p + (double)vf_f(ad); /* an exact zero's sign is the mode's */
            }
            _mm_setcsr((_mm_getcsr() & 0x3Fu) | mode);
            r = (float)s;
        }
        break;
    }
    const uint32_t mx = _mm_getcsr();

    _mm_setcsr(saved);
    *flags |= vf_fe(mx);
    const uint32_t u = vf_u(r);

    return ((u & 0x7F800000u) == 0x7F800000u && (u & 0x007FFFFFu) != 0u) ? 0x7FC00000u
                                                                          : u;
}

static const emu_ir_target_t g_vfop_target = {
    .reg_offset = vop_reg_offset,
    .vreg_offset = vfop_vreg_offset,
    .freg_offset = vfop_freg_offset,
    .fp_flags = vfop_fp_flags,
    .vfop = vf_mine,
    .pc_offset = (uint32_t)offsetof(vfop_cpu_t, pc),
};

static void test_lower_vfop(void)
{
    static const uint32_t k_special[] = {
        0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x00000001u,
        0x807FFFFFu, 0x00800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u,
        0xFF800000u, 0x7FC00000u, 0x7F800001u, 0xFFC12345u, 0x3F7FFFFFu,
        0x3EAAAAABu, 0x40400000u, 0x0DA24260u, 0x71A2F0E1u, 0x00400000u,
    };
    const uint32_t nspec = (uint32_t)(sizeof(k_special) / sizeof(k_special[0]));
    uint32_t seed = 0x3C6EF372u;
    unsigned ran = 0u;
    unsigned lowerable = 0u;
    unsigned bad = 0u;
    unsigned flagged = 0u; /* arithmetic cases whose flags were not zero */
    unsigned refs = 0u;

    for (uint32_t op = 0; op < EMU_IR_VF_COUNT; op++) {
        for (uint32_t rm = 0; rm < 4u; rm++) {
            const uint8_t aux = EMU_IR_VFOP_AUX(op, rm);
            const bool lower = emu_ir_can_lower(EMU_IR_VFOP, aux);

            lowerable += lower;
            for (uint32_t lg = 0; lg < 4u; lg++) {
                for (uint32_t pat = 0; pat < 40u; pat++) {
                    const uint32_t nregs = 1u << lg;
                    const uint32_t lanes = nregs * EMU_IR_VREG_BYTES / 4u;
                    const uint32_t vls[5] = {0u, 1u, lanes / 2u + 1u, lanes - 1u, lanes};
                    const uint32_t vl = vls[pat % 5u];
                    const bool masked = (pat / 5u) % 2u != 0u;
                    const bool vf = (pat / 10u) % 2u != 0u;
                    const uint32_t vs2 = 8u, vs1 = 24u;
                    const uint32_t vds[2] = {16u, (pat / 20u != 0u) ? vs1 : vs2};
                    const uint32_t vd = vds[(pat / 3u) % 2u];
                    uint32_t scalar;
                    vfop_cpu_t got, want, ref;
                    uint32_t res[32];

                    memset(&got, 0, sizeof(got));
                    for (uint32_t i = 0; i < 32u * EMU_IR_VREG_BYTES / 4u; i++) {
                        seed = seed * 1103515245u + 12345u;
                        const uint32_t w = (seed >> 8) % 4u == 0u
                                               ? seed ^ (seed << 13)
                                               : k_special[(seed >> 16) % nspec];

                        memcpy((uint8_t *)got.v + 4u * i, &w, 4u);
                    }
                    for (uint32_t i = 0; i < EMU_IR_VREG_BYTES; i++) {
                        const uint32_t q = (pat + lg) % 4u;

                        got.v[0][i] = (q == 0u) ? 0xFFu : (q == 1u) ? 0x00u
                                      : (q == 2u) ? 0xAAu : got.v[0][i];
                    }
                    seed = seed * 1103515245u + 12345u;
                    scalar = k_special[(seed >> 16) % nspec];
                    got.pc = 0u;

                    /* mine: every result from the old values, then written */
                    want = got;
                    want.pc = 0x1000u;
                    for (uint32_t i = 0; i < vl; i++) {
                        uint32_t a, b, c;

                        if (masked && ((got.v[0][i / 8u] >> (i % 8u)) & 1u) == 0u) {
                            continue;
                        }
                        memcpy(&a, (uint8_t *)got.v + vs2 * EMU_IR_VREG_BYTES + 4u * i, 4u);
                        memcpy(&b, (uint8_t *)got.v + vs1 * EMU_IR_VREG_BYTES + 4u * i, 4u);
                        memcpy(&c, (uint8_t *)got.v + vd * EMU_IR_VREG_BYTES + 4u * i, 4u);
                        res[i] = vf_mine(op, a, vf ? scalar : b, c, rm, &want.fe);
                    }
                    for (uint32_t i = 0; i < vl; i++) {
                        if (!masked || ((got.v[0][i / 8u] >> (i % 8u)) & 1u) != 0u) {
                            memcpy((uint8_t *)want.v + vd * EMU_IR_VREG_BYTES + 4u * i,
                                   &res[i], 4u);
                        }
                    }
                    flagged += op < EMU_IR_VF_MIN && want.fe != 0u;

                    const uint32_t imm = EMU_IR_VFOP_IMM(vd, vs2, vs1, lg, 0u, masked, vf);

                    ref = got;
                    ref.pc = 0x1000u;
                    emu_ir_vfop_ref(&g_vfop_target, (uint8_t *)&ref, aux, imm, scalar, vl,
                                    &ref.fe);
                    refs++;
                    if (memcmp(&ref, &want, sizeof(ref)) != 0 && bad++ < 4u) {
                        printf("  vfop ref op %u rm %u nregs %u vl %u vd %u masked %u vf %u: "
                               "WRONG\n", op, rm, nregs, vl, vd, masked, vf);
                    }
                    if (!lower) {
                        continue;
                    }
                    emu_ir_reset(&g_b);
                    (void)emu_ir_emit(&g_b, EMU_IR_VFOP, aux, emu_ir_const(&g_b, scalar),
                                      emu_ir_const(&g_b, vl), imm, 0u);
                    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                      EMU_IR_NO_TEMP, 0x1000u, 0u);
                    {
                        static uint8_t *exec;

                        if (exec == NULL) {
                            void *const p = mmap(NULL, IR_TEST_CODE_BYTES,
                                                 PROT_READ | PROT_WRITE | PROT_EXEC,
                                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                            exec = (p == MAP_FAILED) ? NULL : (uint8_t *)p;
                        }
                        emu_ir_optimise(&g_b, &g_vfop_target, EMU_IR_F_ALL, NULL);
                        if (exec == NULL) {
                            bad++;
                            continue;
                        }
                        emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
                        if (!emu_ir_lower(&g_b, &g_vfop_target) || emu_jit_overflowed()) {
                            bad++;
                            continue;
                        }
                        ((uint32_t (*)(void *))(void *)exec)(&got);
                    }
                    ran++;
                    if (memcmp(&got, &want, sizeof(got)) != 0 && bad++ < 4u) {
                        printf("  vfop op %u rm %u nregs %u vl %u vd %u masked %u vf %u: "
                               "lowered %s, fe %x against %x\n",
                               op, rm, nregs, vl, vd, masked, vf,
                               memcmp(got.v, want.v, sizeof(got.v)) ? "WRONG" : "ok",
                               got.fe, want.fe);
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    CHECK_EQ(lowerable, EMU_IR_VF_COUNT * 4u); /* SSE or the call: all */
    CHECK_EQ(ran, lowerable * 4u * 40u);
    CHECK_EQ(refs, EMU_IR_VF_COUNT * 4u * 4u * 40u);
    /* the flags were asked, not just zero */
    CHECK(flagged > EMU_IR_VF_MIN * 4u * 4u * 40u / 2u);
}

/*
 * And its arithmetic, against SSE's and FMA3's: a million pairs and triples
 * whose exponents make the result subnormal, overflow, or cancel, with special
 * values among them, answer and flags. x86 has RISC-V's tininess, after
 * rounding, and its NaN once made canonical.
 */
__attribute__((target("fma"))) static float vf_hw_fma(float a, float b, float c)
{
    volatile float r = _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));

    return r;
}

static uint32_t vf_edge(uint32_t *seed)
{
    static const uint32_t k[] = {
        0u, 1u, 0x007FFFFFu, 0x00800000u, 0x00800001u, 0x3F7FFFFFu, 0x3F800000u,
        0x7F7FFFFFu, 0x7F800000u, 0x7FC00000u, 0x7F800001u, 0x3F000000u,
    };
    const uint32_t s = *seed = *seed * 1664525u + 1013904223u;
    const uint32_t r = (s >> 7) ^ (s << 13), sign = s & 0x80000000u;
    static const uint8_t near[8] = {0u, 1u, 2u, 24u, 64u, 127u, 190u, 253u};

    if ((r & 7u) == 0u) {
        return sign | k[(r >> 3) % (sizeof(k) / sizeof(k[0]))];
    }
    /* few bits, half the time: the exact ones and the ties */
    return sign | (((uint32_t)near[(r >> 3) & 7u] + ((r >> 6) & 3u)) % 255u) << 23 |
           (((r & 0x100u) != 0u) ? (r >> 9) & 0x7FFFFFu : (r << 14) & 0x7C0000u);
}

static void test_vf_ref_arith(void)
{
    const uint32_t ops = __builtin_cpu_supports("fma") ? EMU_IR_VF_MIN : EMU_IR_VF_MACC;
    unsigned bad = 0u, under = 0u, tiny_exact = 0u, over = 0u, exact = 0u;
    uint32_t seed = 0x1F83D9ABu;

    for (uint32_t i = 0; i < 1000000u; i++) {
        const uint32_t op = i % ops;
        uint32_t a = vf_edge(&seed), b = vf_edge(&seed);
        uint32_t c = (i & 0x40u) != 0u ? a ^ 0x80000000u : vf_edge(&seed);

        if (i % 11u == 0u) { /* 1 - k^2 2^-46 of the least normal, which it rounds to */
            const uint32_t k = 1u + (seed >> 9) % 2000u;

            a = 0x3F800000u + k;
            b = 0x00800000u - k;
            c = (op < EMU_IR_VF_MADD) ? seed & 0x80000000u : a;
            if (op >= EMU_IR_VF_MADD) {
                a = 0u;
            }
        }
        const uint32_t saved = _mm_getcsr();
        volatile float x = vf_f(a), y = vf_f(b), z = vf_f(c), g;
        uint32_t flags = 0u, r;

        _mm_setcsr(0x1F80u);
        switch (op) {
        case EMU_IR_VF_ADD: g = x + y; break;
        case EMU_IR_VF_SUB: g = x - y; break;
        case EMU_IR_VF_RSUB: g = y - x; break;
        case EMU_IR_VF_MUL: g = x * y; break;
        case EMU_IR_VF_DIV: g = x / y; break;
        case EMU_IR_VF_RDIV: g = y / x; break;
        case EMU_IR_VF_SQRT: g = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); break;
        case EMU_IR_VF_MACC: g = vf_hw_fma(y, x, z); break;
        case EMU_IR_VF_NMACC: g = vf_hw_fma(-y, x, -z); break;
        case EMU_IR_VF_MSAC: g = vf_hw_fma(y, x, -z); break;
        case EMU_IR_VF_NMSAC: g = vf_hw_fma(-y, x, z); break;
        case EMU_IR_VF_MADD: g = vf_hw_fma(y, z, x); break;
        case EMU_IR_VF_NMADD: g = vf_hw_fma(-y, z, -x); break;
        case EMU_IR_VF_MSUB: g = vf_hw_fma(y, z, -x); break;
        default: g = vf_hw_fma(-y, z, x); break;
        }
        uint32_t fe = vf_fe(_mm_getcsr());
        uint32_t want = vf_u(g);

        _mm_setcsr(saved);
        if (vf_is_nan(want)) {
            want = VF_QNAN;
        }
        if (op >= EMU_IR_VF_MACC) { /* x86 is quiet for inf * 0 + qNaN; RISC-V not */
            const uint32_t m = (op >= EMU_IR_VF_MADD) ? c : a, p = b & 0x7FFFFFFFu;

            if (((m & 0x7FFFFFFFu) == VF_INF && p == 0u) ||
                ((m & 0x7FFFFFFFu) == 0u && p == VF_INF)) {
                fe |= EMU_IR_FE_INVALID;
            }
        }
        r = vf_ref_arith(op, a, b, c, &flags);
        if ((r != want || flags != fe) && bad++ < 10u) {
            printf("  op %u of %08x %08x %08x: %08x %x, x86 %08x %x\n", (unsigned)op,
                   (unsigned)a, (unsigned)b, (unsigned)c, (unsigned)r, (unsigned)flags,
                   (unsigned)want, (unsigned)fe);
        }
        under += (fe & EMU_IR_FE_UNDERFLOW) != 0u;
        over += (fe & EMU_IR_FE_OVERFLOW) != 0u;
        exact += fe == 0u;
        tiny_exact += fe == 0u && (want & 0x7F800000u) == 0u && (want << 1) != 0u;
    }
    CHECK_EQ(bad, 0u);
    /* each was asked, and often */
    CHECK(under > 20000u && over > 20000u && exact > 100000u && tiny_exact > 1000u);
}

/*
 * vf_ref.h's conversions, against the host's own: SSE's instructions,
 * their mode and their flags, over values about every power of two, at a
 * tie and beside it -- the model the fuzzer and the board's replay take
 * their answers from is code too.
 */
static void test_vf_ref_conversions(void)
{
    unsigned bad = 0u, ran = 0u, inexact = 0u;
    uint32_t seed = 0x9B05688Cu;

    for (uint32_t i = 0; i < 60000u; i++) {
        seed = seed * 1103515245u + 12345u;
        const uint32_t e = 96u + (seed >> 16) % 66u; /* 2^-31 to 2^34 */
        const uint32_t k = (seed >> 8) % 24u;
        uint32_t a = ((seed & 1u) << 31) | (e << 23) |
                     ((i % 3u == 0u) ? (seed ^ (seed >> 9)) & 0x7FFFFFu
                                     : (0x7FFFFFu << k) & 0x7FFFFFu);
        const uint32_t rm = (seed >> 12) % 4u;
        const uint32_t saved = _mm_getcsr();
        uint32_t f[4] = {0u}, w[4], r[4];

        if (i % 5u == 0u) {
            a += (seed >> 20) % 3u - 1u; /* a tie's neighbours */
        }
        /* volatile: each conversion after the mode is set, not hoisted */
        volatile int64_t wide_in = (int64_t)(uint64_t)a;
        volatile int32_t word_in = (int32_t)a;
        volatile float x = vf_f(a);

        r[0] = vf_to_int(a, true, rm, &f[0]);
        r[1] = vf_to_int(a, false, rm, &f[1]);
        r[2] = vf_from_int(a, true, rm, &f[2]);
        r[3] = vf_from_int(a, false, rm, &f[3]);
        for (uint32_t c = 0; c < 4u; c++) {
            uint32_t want;

            _mm_setcsr(0x1F80u | (k_vf_rc[rm] << 13));
            if (c < 2u) {
                volatile int64_t q = _mm_cvtss_si64(_mm_set_ss(x));
                const int64_t lo = (c == 0u) ? -2147483648ll : 0ll;
                const int64_t hi = (c == 0u) ? 2147483647ll : 4294967295ll;

                want = vf_fe(_mm_getcsr());
                if (q < lo || q > hi) {
                    want = EMU_IR_FE_INVALID;
                    q = (q < lo) ? lo : hi;
                }
                w[c] = (uint32_t)q;
            } else {
                volatile float g = _mm_cvtss_f32(
                    (c == 2u) ? _mm_cvtsi32_ss(_mm_setzero_ps(), word_in)
                              : _mm_cvtsi64_ss(_mm_setzero_ps(), wide_in));

                want = vf_fe(_mm_getcsr());
                w[c] = vf_u(g);
            }
            _mm_setcsr(saved);
            ran++;
            inexact += want == EMU_IR_FE_INEXACT;
            if ((w[c] != r[c] || want != f[c]) && bad++ < 4u) {
                printf("  vf_ref conversion %u of %08x rm %u: %08x fe %x, the host "
                       "%08x fe %x\n", c, a, rm, r[c], f[c], w[c], want);
            }
        }
    }
    CHECK_EQ(bad, 0u);
    CHECK_EQ(ran, 240000u);
    CHECK(inexact > ran / 8u);
}

/*
 * EMU_IR_VFRED, lowered and run, against the running value taken element
 * by element with vf_mine: every operation and mode, masked and not, vd
 * apart, vs2's first register and vs1. With no element active the answer
 * is vs1's element bit for bit, a signalling NaN included, and no flag;
 * with vl 0 nothing is written. The reference beside it.
 */
static void test_lower_vfred(void)
{
    static const uint32_t k_op[EMU_IR_VFR_COUNT] = {EMU_IR_VF_ADD, EMU_IR_VF_MIN,
                                                    EMU_IR_VF_MAX};
    static const uint32_t k_val[] = {
        0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x00000001u, 0x7F7FFFFFu,
        0x4B800000u, 0x3F800001u, 0xC0490FDBu, 0x7F800000u, 0x7FC00001u, 0x7F800001u,
    };
    uint32_t seed = 0x5BE0CD19u;
    unsigned bad = 0u, ran = 0u, lowerable = 0u, raw = 0u;

    for (uint32_t op = 0; op < EMU_IR_VFR_COUNT; op++) {
        for (uint32_t rm = 0; rm < 4u; rm++) {
            const uint8_t aux = EMU_IR_VFOP_AUX(op, rm);

            if (!emu_ir_can_lower(EMU_IR_VFRED, aux)) {
                continue;
            }
            lowerable++;
            for (uint32_t lg = 0; lg < 4u; lg++) {
                for (uint32_t pat = 0; pat < 60u; pat++) {
                    const uint32_t lanes = 4u << lg;
                    const uint32_t vls[5] = {0u, 1u, lanes / 2u + 1u, lanes - 1u, lanes};
                    const uint32_t vl = vls[pat % 5u];
                    const bool masked = (pat / 5u) % 2u != 0u;
                    const uint32_t vs2 = 8u, vs1 = 24u;
                    const uint32_t vd = ((const uint32_t[3]){17u, vs2, vs1})[(pat / 10u) % 3u];
                    /* NaNs in a third of them: in all, no sum is a number */
                    const uint32_t nval = (pat % 3u == 0u) ? 12u : (pat % 3u == 1u) ? 9u : 10u;
                    const uint32_t imm = EMU_IR_VFOP_IMM(vd, vs2, vs1, lg, 0u, masked, false);
                    vfop_cpu_t got, want, ref;
                    uint32_t acc, act = 0u;

                    memset(&got, 0, sizeof(got));
                    for (uint32_t i = 0; i < 32u * 4u; i++) {
                        seed = seed * 1103515245u + 12345u;
                        memcpy((uint8_t *)got.v + 4u * i, &k_val[(seed >> 16) % nval], 4u);
                    }
                    for (uint32_t i = 0; i < EMU_IR_VREG_BYTES; i++) {
                        const uint32_t q = (pat / 5u + lg) % 4u;

                        got.v[0][i] = (q == 0u) ? 0xFFu : (q == 1u) ? 0x00u
                                      : (q == 2u) ? 0xA6u : (uint8_t)(seed >> i % 8u);
                    }
                    want = got;
                    want.pc = 0x1000u;
                    memcpy(&acc, got.v[vs1], 4u);
                    for (uint32_t i = 0; i < vl; i++) {
                        uint32_t e;

                        if (masked && ((got.v[0][i / 8u] >> (i % 8u)) & 1u) == 0u) {
                            continue;
                        }
                        memcpy(&e, (uint8_t *)got.v + vs2 * EMU_IR_VREG_BYTES + 4u * i, 4u);
                        acc = vf_mine(k_op[op], acc, e, 0u, rm, &want.fe);
                        act++;
                    }
                    if (vl != 0u) {
                        memcpy(want.v[vd], &acc, 4u);
                        raw += act == 0u;
                    }
                    ref = got;
                    ref.pc = 0x1000u;
                    emu_ir_vfred_ref(&g_vfop_target, (uint8_t *)&ref, aux, imm, vl, &ref.fe);
                    emu_ir_reset(&g_b);
                    (void)emu_ir_emit(&g_b, EMU_IR_VFRED, aux, EMU_IR_NO_TEMP,
                                      emu_ir_const(&g_b, vl), imm, 0u);
                    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                      EMU_IR_NO_TEMP, 0x1000u, 0u);
                    if (!vmask_run((vop_cpu_t *)(void *)&got, &g_vfop_target)) {
                        bad++;
                        continue;
                    }
                    ran++;
                    if ((memcmp(&got, &want, sizeof(got)) != 0 ||
                         memcmp(&ref, &want, sizeof(ref)) != 0) && bad++ < 4u) {
                        printf("  vfred op %u rm %u lg %u vl %u vd %u masked %u: lowered "
                               "%s, ref %s\n", op, rm, lg, vl, vd, masked,
                               memcmp(&got, &want, sizeof(got)) ? "WRONG" : "ok",
                               memcmp(&ref, &want, sizeof(ref)) ? "WRONG" : "ok");
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    CHECK_EQ(lowerable, EMU_IR_VFR_COUNT * 4u);
    CHECK_EQ(ran, lowerable * 4u * 60u);
    CHECK(raw > 100u);
}

/*
 * EMU_IR_VFCMP, lowered and run: every comparison and form, masked and
 * not, groups of 1 to 8, vl from 0 to the group, vd apart, at either
 * source's first register and at the mask -- against emu_ir_vfcmp_ref
 * and vfc_mine, the flags as well as the bits. Half the elements of vs1
 * are vs2's, or its with the sign turned. A NaN anywhere in 32 random
 * specials would raise NV every time, so where they may be is drawn:
 * nowhere; signalling, but only where no active element is; one quiet
 * and active; one signalling and active; anywhere.
 */
static void test_lower_vfcmp(void)
{
    static const uint32_t k_plain[] = {
        0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x00000001u, 0x80000001u,
        0x00800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u, 0x3F7FFFFFu,
    };
    const uint32_t nplain = (uint32_t)(sizeof(k_plain) / sizeof(k_plain[0]));
    uint32_t seed = 0x1F83D9ABu;
    unsigned bad = 0u, ran = 0u, lowerable = 0u, nv = 0u, quiet = 0u;

    for (uint32_t cmp = 0; cmp < EMU_IR_VFC_COUNT; cmp++) {
        for (uint32_t form = 0; form < 4u; form++) {
            const bool vf = (form & 1u) != 0u;
            const bool masked = (form & 2u) != 0u;
            const uint8_t aux = EMU_IR_VCMP_AUX(cmp, 2u, vf, masked);

            if (!emu_ir_can_lower(EMU_IR_VFCMP, aux)) {
                continue;
            }
            lowerable++;
            for (uint32_t lg = 0; lg < 4u; lg++) {
                for (uint32_t pat = 0; pat < 100u; pat++) {
                    const uint32_t lanes = 4u << lg;
                    const uint32_t vls[5] = {0u, 1u, lanes / 2u + 1u, lanes - 1u, lanes};
                    const uint32_t vl = vls[pat % 5u];
                    const uint32_t where = (pat / 5u) % 5u; /* the NaNs */
                    const uint32_t vs2 = 8u, vs1 = 16u, vmr = 0u;
                    const uint32_t vds[4] = {28u, vs2, vf ? 30u : vs1, masked ? vmr : 29u};
                    const uint32_t vd = vds[pat / 25u];
                    const uint32_t imm = EMU_IR_VOPM_IMM(vd, vs2, vs1, lg, vmr);
                    vfop_cpu_t got, want, ref;
                    uint32_t e[2][32], scalar, act = 0u, one;

                    memset(&got, 0, sizeof(got));
                    for (uint32_t i = 0; i < 32u * EMU_IR_VREG_BYTES; i++) {
                        seed = seed * 1103515245u + 12345u;
                        ((uint8_t *)got.v)[i] = (uint8_t)(seed >> 16);
                    }
                    for (uint32_t i = 0; i < EMU_IR_VREG_BYTES; i++) {
                        const uint32_t q = (pat + lg) % 4u;

                        got.v[vmr][i] = (q == 0u) ? 0xFFu : (q == 1u) ? 0x00u
                                        : (q == 2u) ? 0xAAu : got.v[vmr][i];
                    }
                    for (uint32_t i = 0; i < vl; i++) {
                        act += !masked || ((got.v[vmr][i / 8u] >> (i % 8u)) & 1u) != 0u;
                    }
                    seed = seed * 1103515245u + 12345u;
                    one = (act != 0u) ? (seed >> 16) % act : 0xFFFFFFFFu;
                    for (uint32_t i = 0, k = 0; i < lanes; i++) {
                        const bool on = i < vl && (!masked ||
                                                   ((got.v[vmr][i / 8u] >> (i % 8u)) & 1u) != 0u);

                        seed = seed * 1103515245u + 12345u;
                        e[0][i] = k_plain[(seed >> 16) % nplain];
                        e[1][i] = ((seed >> 8) & 1u) ? k_plain[(seed >> 22) % nplain]
                                                     : e[0][i] ^ (((seed >> 9) & 1u) << 31);
                        if ((where == 1u && !on) || (where == 4u && ((seed >> 12) & 7u) == 0u)) {
                            e[(seed >> 10) & 1u][i] = 0x7F800001u ^ (seed & 0x80400000u);
                        } else if ((where == 2u || where == 3u) && on && k == one) {
                            e[vf ? 0u : (seed >> 10) & 1u][i] =
                                (where == 2u) ? 0xFFC00001u : 0x7FBFFFFFu;
                        }
                        k += on;
                    }
                    scalar = (where == 4u && pat % 2u != 0u) ? 0x7FC00000u : e[1][lanes / 2u];
                    if (where != 4u && (scalar & 0x7FFFFFFFu) > 0x7F800000u) {
                        scalar = 0x3F800000u;
                    }
                    memcpy((uint8_t *)got.v + vs2 * EMU_IR_VREG_BYTES, e[0], 4u * lanes);
                    memcpy((uint8_t *)got.v + vs1 * EMU_IR_VREG_BYTES, e[1], 4u * lanes);
                    got.pc = 0u;

                    want = got;
                    want.pc = 0x1000u;
                    for (uint32_t i = 0; i < vl; i++) {
                        const uint32_t a = e[0][i], b = vf ? scalar : e[1][i];
                        uint32_t r;

                        if (masked && ((got.v[vmr][i / 8u] >> (i % 8u)) & 1u) == 0u) {
                            continue;
                        }
                        switch (cmp) {
                        case EMU_IR_VFC_EQ: r = vfc_mine(EMU_IR_VF_FEQ, a, b, &want.fe); break;
                        case EMU_IR_VFC_NE: r = !vfc_mine(EMU_IR_VF_FEQ, a, b, &want.fe); break;
                        case EMU_IR_VFC_LT: r = vfc_mine(EMU_IR_VF_FLT, a, b, &want.fe); break;
                        case EMU_IR_VFC_LE: r = vfc_mine(EMU_IR_VF_FLE, a, b, &want.fe); break;
                        case EMU_IR_VFC_GT: r = vfc_mine(EMU_IR_VF_FLT, b, a, &want.fe); break;
                        default: r = vfc_mine(EMU_IR_VF_FLE, b, a, &want.fe); break;
                        }
                        want.v[vd][i / 8u] = (uint8_t)((want.v[vd][i / 8u] & ~(1u << (i % 8u))) |
                                                       (r << (i % 8u)));
                    }
                    nv += want.fe != 0u;
                    quiet += want.fe == 0u && act != 0u;
                    ref = got;
                    ref.pc = 0x1000u;
                    emu_ir_vfcmp_ref(&g_vfop_target, (uint8_t *)&ref, aux, imm, scalar, vl,
                                     &ref.fe);
                    emu_ir_reset(&g_b);
                    (void)emu_ir_emit(&g_b, EMU_IR_VFCMP, aux,
                                      vf ? emu_ir_const(&g_b, scalar) : EMU_IR_NO_TEMP,
                                      emu_ir_const(&g_b, vl), imm, 0u);
                    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP,
                                      EMU_IR_NO_TEMP, 0x1000u, 0u);
                    if (!vmask_run((vop_cpu_t *)(void *)&got, &g_vfop_target)) {
                        bad++;
                        continue;
                    }
                    ran++;
                    if (memcmp(&got, &want, sizeof(got)) != 0 ||
                        memcmp(&ref, &want, sizeof(ref)) != 0) {
                        if (bad++ < 4u) {
                            printf("  vfcmp %u lg %u vl %u vd %u masked %u vf %u nans %u: "
                                   "lowered %s fe %x, ref %s fe %x, want fe %x\n",
                                   cmp, lg, vl, vd, masked, vf, where,
                                   memcmp(got.v, want.v, sizeof(got.v)) ? "WRONG" : "ok", got.fe,
                                   memcmp(ref.v, want.v, sizeof(ref.v)) ? "WRONG" : "ok", ref.fe,
                                   want.fe);
                        }
                    }
                }
            }
        }
    }
    CHECK_EQ(bad, 0u);
    CHECK_EQ(lowerable, EMU_IR_VFC_COUNT * 4u);
    CHECK_EQ(ran, lowerable * 4u * 100u);
    CHECK(nv > ran / 8u && quiet > ran / 4u); /* both answers of the flag asked for */
}

#endif /* EMU_IR_VECTOR */

static void test_lower_more_exits_than_the_table(void)
{
    enum { NEXITS = 70 };

    emu_ir_reset(&g_b);

    const uint16_t sel = emu_ir_get(&g_b, 1u);

    for (uint32_t k = 0; k < (uint32_t)NEXITS; k++) {
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, (uint8_t)EMU_IR_C_EQ, sel,
                          emu_ir_const(&g_b, k), 0x1000u + 4u * k, 0u);
    }
    /* Reached only if no exit was taken. */
    emu_ir_put(&g_b, 2u, emu_ir_const(&g_b, 0xBADu));
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                      0x2000u, 0u);

    fake_cpu_t cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 68u;

    /*
     * Either outcome is a correct lowering: refuse the block, or emit
     * one whose 68th exit leaves. What must not happen is the third.
     */
    if (lower_and_run(&cpu)) {
        CHECK_EQ(cpu.pc, 0x1000u + 4u * 68u);
        CHECK_EQ(cpu.r[2], 0u);
    } else {
        CHECK(!emu_jit_overflowed()); /* refused, not out of room */
    }

    /* And a block that fits is still lowered: the control. */
    emu_ir_reset(&g_b);

    const uint16_t sel2 = emu_ir_get(&g_b, 1u);

    for (uint32_t k = 0; k < 8u; k++) {
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, (uint8_t)EMU_IR_C_EQ, sel2,
                          emu_ir_const(&g_b, k), 0x1000u + 4u * k, 0u);
    }
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP,
                      0x2000u, 0u);
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 5u;
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.pc, 0x1000u + 4u * 5u);
}

/* Register 0 reads as zero and discards writes, as both guests define. */
static void test_lower_zero_register(void)
{
    emu_ir_reset(&g_b);
    const uint16_t z = emu_ir_get(&g_b, 0u);
    const uint16_t c = emu_ir_const(&g_b, 0x1234u);
    const uint16_t s = emu_ir_alu(&g_b, EMU_IR_OR, z, c);
    emu_ir_put(&g_b, 4u, s);
    emu_ir_put(&g_b, 0u, c); /* discarded */

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[0] = 0xDEADBEEFu; /* must not be read */

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[4], 0x1234u);
    CHECK_EQ(cpu.r[0], 0xDEADBEEFu); /* the write went nowhere */
}

/*
 * The same register, written *before* it is read.
 *
 * The test above reads r0 and then writes it, and passed for the whole
 * life of a bug that made 36 of 39 architecture tests fail: the
 * register-traffic pass recorded the discarded write and rewrote the
 * next read into a MOV of the value written, so a guest saw its own
 * discarded result where the architecture guarantees zero. Every
 * lowering handles the hardwired register correctly -- but the pass runs
 * first and rewrites the IR, so all three faithfully compiled the wrong
 * thing.
 *
 * The order is the entire test. Writing r0 is not a corner case: every
 * discarded result and every canonical NOP is one.
 *
 * It is invisible to the differential checker by construction, because
 * the reference interpreter runs the same optimised IR and agrees.
 */
static void test_zero_register_write_then_read(void)
{
    emu_ir_reset(&g_b);

    /* Something the guest computed and threw away, as `add r0, ...`. */
    const uint16_t junk = emu_ir_const(&g_b, 0xA5A5A5A5u);
    emu_ir_put(&g_b, 0u, junk);

    /* ...and then a genuine read of the zero register. */
    const uint16_t z = emu_ir_get(&g_b, 0u);
    const uint16_t v = emu_ir_get(&g_b, 2u);
    emu_ir_put(&g_b, 3u, emu_ir_alu(&g_b, EMU_IR_ADD, z, v));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[0] = 0xDEADBEEFu;
    cpu.r[2] = 7u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[3], 7u); /* 0 + 7, not junk + 7 */
    CHECK_EQ(cpu.r[0], 0xDEADBEEFu);
}

/*
 * And the same thing one level down, on the IR the pass leaves behind:
 * the read must not have become a MOV of the discarded value.
 *
 * Checked separately from the result above because the two fail for
 * different reasons -- this one says the pass declined to track the
 * register, the one above says the whole pipeline agrees on zero.
 */
static void test_zero_register_not_forwarded(void)
{
    emu_ir_reset(&g_b);

    emu_ir_put(&g_b, 0u, emu_ir_const(&g_b, 0xA5A5A5A5u));
    const uint16_t z = emu_ir_get(&g_b, 0u);
    emu_ir_put(&g_b, 3u, emu_ir_alu(&g_b, EMU_IR_ADD, z, emu_ir_get(&g_b, 2u)));

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    /*
     * Nothing was elided: the only candidate was the hardwired register,
     * and r2 is read once. A pass that forwarded r0 would report 1 here
     * and leave a MOV behind for the lowering to compile.
     */
    CHECK_EQ(st.gets_removed, 0u);
}

/*
 * The bit and byte group, which is the reason these are IR operations
 * rather than shift sequences. Each lowers to one host instruction, and
 * each is checked on the input that separates it from its neighbours.
 */
static void test_lower_bit_ops(void)
{
    emu_ir_reset(&g_b);
    const uint16_t v = emu_ir_get(&g_b, 1u);
    emu_ir_put(
        &g_b, 2u,
        emu_ir_emit(&g_b, EMU_IR_BSWAP32, 0u, v, EMU_IR_NO_TEMP, 0u, 0u));
    emu_ir_put(&g_b, 3u,
               emu_ir_emit(&g_b, EMU_IR_HSWAP, 0u, v, EMU_IR_NO_TEMP, 0u, 0u));
    emu_ir_put(
        &g_b, 4u,
        emu_ir_emit(&g_b, EMU_IR_BSWAP16, 0u, v, EMU_IR_NO_TEMP, 0u, 0u));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0x11223344u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[2], 0x44332211u); /* BSWAP32 */
    CHECK_EQ(cpu.r[3], 0x33441122u); /* HSWAP   */
    CHECK_EQ(cpu.r[4], 0x22114433u); /* BSWAP16 */
}

/*
 * A multiply and the one add or subtract that reads it become a MAC
 * (pass_mac), here when a test asks the host for it (emu_ir_x86_mac).
 * MLS is c - a * b, so `a * b - c` is not one and stays two, as does a
 * product read twice; each value is one the wrong sign, the wrong order
 * or a lost carry out of the low half would change.
 */
static void test_lower_mac(void)
{
    const uint32_t a = 0x12345679u, b = 0xFFFFFF85u, c = 0x80000001u;

    emu_ir_reset(&g_b);
    const uint16_t ta = emu_ir_get(&g_b, 1u);
    const uint16_t tb = emu_ir_get(&g_b, 2u);
    const uint16_t tc = emu_ir_get(&g_b, 3u);
    const uint16_t twice = emu_ir_alu(&g_b, EMU_IR_MUL, ta, tb);

    emu_ir_put(&g_b, 4u, emu_ir_alu(&g_b, EMU_IR_ADD, tc, emu_ir_alu(&g_b, EMU_IR_MUL, ta, tb)));
    emu_ir_put(&g_b, 5u, emu_ir_alu(&g_b, EMU_IR_ADD, emu_ir_alu(&g_b, EMU_IR_MUL, ta, tb), tc));
    emu_ir_put(&g_b, 6u, emu_ir_alu(&g_b, EMU_IR_SUB, tc, emu_ir_alu(&g_b, EMU_IR_MUL, ta, tb)));
    emu_ir_put(&g_b, 7u, emu_ir_alu(&g_b, EMU_IR_SUB, emu_ir_alu(&g_b, EMU_IR_MUL, ta, tb), tc));
    emu_ir_put(&g_b, 8u, emu_ir_alu(&g_b, EMU_IR_ADD, twice, tc));
    emu_ir_put(&g_b, 9u, emu_ir_alu(&g_b, EMU_IR_SUB, tc, twice));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = a;
    cpu.r[2] = b;
    cpu.r[3] = c;

    emu_ir_x86_mac = true;
    const bool ran = lower_and_run(&cpu);

    emu_ir_x86_mac = false;
    if (!ran) {
        CHECK(false);
        return;
    }
    CHECK_EQ(count_op(EMU_IR_MAC), 3u);
    CHECK_EQ(count_op(EMU_IR_MUL), 2u);
    /* a * b is 0x40DA73DD mod 2^32, by Python */
    CHECK_EQ(cpu.r[4], 0xC0DA73DEu);
    CHECK_EQ(cpu.r[5], 0xC0DA73DEu);
    CHECK_EQ(cpu.r[6], 0x3F258C24u);
    CHECK_EQ(cpu.r[7], 0xC0DA73DCu);
    CHECK_EQ(cpu.r[8], 0xC0DA73DEu);
    CHECK_EQ(cpu.r[9], 0x3F258C24u);
}

/*
 * Swaps of swaps and of constants, by value: what the fold leaves must
 * compute what the chain did, with the inner swap read twice, the chain
 * of three, the mixed ones and a constant under each. Every byte of the
 * operands differs, so any order but the right one shows.
 */
static void test_lower_swap_chains(void)
{
    const emu_ir_op_t w = EMU_IR_BSWAP32, h = EMU_IR_BSWAP16;
#define SW(op, x) emu_ir_emit(&g_b, (op), 0u, (x), EMU_IR_NO_TEMP, 0u, 0u)
    emu_ir_reset(&g_b);
    const uint16_t v = emu_ir_get(&g_b, 1u);
    const uint16_t w1 = SW(w, v);
    const uint16_t w2 = SW(w, w1);
    const uint16_t h1 = SW(h, v);

    emu_ir_put(&g_b, 2u, w2);
    emu_ir_put(&g_b, 3u, w1);
    emu_ir_put(&g_b, 4u, SW(w, w2));
    emu_ir_put(&g_b, 5u, SW(h, h1));
    emu_ir_put(&g_b, 6u, SW(h, SW(h, h1)));
    emu_ir_put(&g_b, 7u, SW(h, w1));
    emu_ir_put(&g_b, 8u, SW(w, h1));
    emu_ir_put(&g_b, 9u, SW(w, emu_ir_const(&g_b, 0xA1B2C3D4u)));
    emu_ir_put(&g_b, 10u, SW(h, emu_ir_const(&g_b, 0xA1B2C3D4u)));
    emu_ir_put(&g_b, 11u, SW(h, SW(w, emu_ir_const(&g_b, 0xA1B2C3D4u))));
    emu_ir_put(&g_b, 12u, emu_ir_alu(&g_b, EMU_IR_SUB, w2, SW(h, h1)));
#undef SW

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0x11223344u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[2], 0x11223344u);
    CHECK_EQ(cpu.r[3], 0x44332211u);
    CHECK_EQ(cpu.r[4], 0x44332211u);
    CHECK_EQ(cpu.r[5], 0x11223344u);
    CHECK_EQ(cpu.r[6], 0x22114433u);
    CHECK_EQ(cpu.r[7], 0x33441122u);
    CHECK_EQ(cpu.r[8], 0x33441122u);
    CHECK_EQ(cpu.r[9], 0xD4C3B2A1u);
    CHECK_EQ(cpu.r[10], 0xB2A1D4C3u);
    CHECK_EQ(cpu.r[11], 0xC3D4A1B2u);
    CHECK_EQ(cpu.r[12], 0u);
}

/*
 * CLZ and CTZ, on zero as well as on a normal input. Zero is the case a
 * lowering built on bsr/bsf gets wrong -- those leave the destination
 * untouched -- and it is exactly the input a bit search is most often
 * handed.
 */
static void test_lower_bit_counts(void)
{
    emu_ir_reset(&g_b);
    const uint16_t v = emu_ir_get(&g_b, 1u);
    const uint16_t z = emu_ir_get(&g_b, 2u);
    emu_ir_put(&g_b, 3u,
               emu_ir_emit(&g_b, EMU_IR_CLZ, 0u, v, EMU_IR_NO_TEMP, 0u, 0u));
    emu_ir_put(&g_b, 4u,
               emu_ir_emit(&g_b, EMU_IR_CTZ, 0u, v, EMU_IR_NO_TEMP, 0u, 0u));
    emu_ir_put(&g_b, 5u,
               emu_ir_emit(&g_b, EMU_IR_CLZ, 0u, z, EMU_IR_NO_TEMP, 0u, 0u));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0x00100000u; /* bit 20 */
    cpu.r[2] = 0u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[3], 11u);
    CHECK_EQ(cpu.r[4], 20u);
    CHECK_EQ(cpu.r[5], 32u); /* defined for zero */
}

/*
 * The DSP's at their edges: a saturating sum and difference each way
 * past a bound and once short of it, and the four halfword pairings of
 * SMUL16 on operands whose halves differ in sign, -32768 squared among
 * them -- the product a fractional SPE multiply doubles into its one
 * overflow.
 */
static void test_lower_dsp_ops(void)
{
    emu_ir_reset(&g_b);
    const uint16_t max = emu_ir_get(&g_b, 1u);  /* 0x7FFFFFFF */
    const uint16_t one = emu_ir_get(&g_b, 2u);  /* 1 */
    const uint16_t min = emu_ir_get(&g_b, 3u);  /* 0x80000000 */
    const uint16_t m1 = emu_ir_get(&g_b, 4u);   /* -1 */
    const uint16_t h = emu_ir_get(&g_b, 5u);    /* -32767 : 32767 */
    const uint16_t hh = emu_ir_get(&g_b, 6u);   /* -32768 : -32768 */

    emu_ir_put(&g_b, 7u, emu_ir_emit(&g_b, EMU_IR_QADD, 0u, max, one, 0u, 0u));
    emu_ir_put(&g_b, 8u, emu_ir_emit(&g_b, EMU_IR_QADD, 0u, min, m1, 0u, 0u));
    emu_ir_put(&g_b, 9u, emu_ir_emit(&g_b, EMU_IR_QSUB, 0u, min, one, 0u, 0u));
    emu_ir_put(&g_b, 10u, emu_ir_emit(&g_b, EMU_IR_QSUB, 0u, max, m1, 0u, 0u));
    emu_ir_put(&g_b, 11u, emu_ir_emit(&g_b, EMU_IR_QADD, 0u, max, m1, 0u, 0u));
    emu_ir_put(&g_b, 12u, emu_ir_emit(&g_b, EMU_IR_SMUL16, 0u, hh, hh, 0u, 0u));
    emu_ir_put(&g_b, 13u, emu_ir_emit(&g_b, EMU_IR_SMUL16, EMU_IR_SMUL16_AT, h, h, 0u, 0u));
    emu_ir_put(&g_b, 14u, emu_ir_emit(&g_b, EMU_IR_SMUL16, EMU_IR_SMUL16_BT, h, hh, 0u, 0u));
    emu_ir_put(&g_b, 15u,
               emu_ir_emit(&g_b, EMU_IR_SMUL16, EMU_IR_SMUL16_AT | EMU_IR_SMUL16_BT, h, h,
                           0u, 0u));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0x7FFFFFFFu;
    cpu.r[2] = 1u;
    cpu.r[3] = 0x80000000u;
    cpu.r[4] = 0xFFFFFFFFu;
    cpu.r[5] = 0x80017FFFu;
    cpu.r[6] = 0x80008000u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[7], 0x7FFFFFFFu);  /* max + 1 */
    CHECK_EQ(cpu.r[8], 0x80000000u);  /* min + -1 */
    CHECK_EQ(cpu.r[9], 0x80000000u);  /* min - 1 */
    CHECK_EQ(cpu.r[10], 0x7FFFFFFFu); /* max - -1 */
    CHECK_EQ(cpu.r[11], 0x7FFFFFFEu); /* max + -1: no saturation */
    CHECK_EQ(cpu.r[12], 0x40000000u); /* -32768 * -32768 */
    CHECK_EQ(cpu.r[13], 0xC000FFFFu); /* top by bottom: -32767 * 32767 */
    CHECK_EQ(cpu.r[14], 0xC0008000u); /* bottom by top: 32767 * -32768 */
    CHECK_EQ(cpu.r[15], 0x3FFF0001u); /* top by top: -32767 squared */
}

/*
 * Flags, and the thing the whole IR was built for: a SETF whose
 * definition is dead emits nothing at all, while the live one writes the
 * guest's flag word without disturbing the bits around it.
 */
static void test_lower_flags(void)
{
    emu_ir_reset(&g_b);
    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);

    const uint16_t s1 = emu_ir_alu(&g_b, EMU_IR_ADD, a, b);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_LOGIC, s1, EMU_IR_NO_TEMP,
                      0u, EMU_IR_F_ALL); /* dead */
    const uint16_t s2 = emu_ir_alu(&g_b, EMU_IR_SUB, a, a);
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_LOGIC, s2, EMU_IR_NO_TEMP,
                      0u, EMU_IR_F_ALL); /* live */
    emu_ir_put(&g_b, 3u, s2);

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 7u;
    cpu.r[2] = 5u;
    /* A bit outside the four the IR knows about, which must survive. */
    cpu.flags = 0x80000000u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[3], 0u);
    CHECK((cpu.flags & FAKE_F_Z) != 0u); /* 7 - 7 == 0 */
    CHECK((cpu.flags & FAKE_F_S) == 0u);
    CHECK_EQ(cpu.flags & 0x80000000u, 0x80000000u);
}

#endif /* EMU_HOST_JIT_X86_64 */

/*
 * The backend's two execution strategies, run against each other.
 *
 * emu_ir_interp evaluates the IR in C; emu_ir_lower emits x86-64 and the
 * result is called. They share nothing but emu_ir.h, so a disagreement
 * is a real bug in one of them rather than a stale expectation -- the
 * same reason this project runs SoftFloat against the VFP path.
 *
 * This is the check that would have caught lzcnt-decodes-as-bsr without
 * anyone having worked out by hand what CLZ(0x00100000) should be.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void diff_one(uint32_t seed_r1, uint32_t seed_r2)
{
    fake_cpu_t a, b;

    memset(&a, 0, sizeof(a));
    a.r[1] = seed_r1;
    a.r[2] = seed_r2;
    a.flags = 0x80000000u;
    b = a;

    /* The block is optimised in place, so interpret first. */
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, NULL);
    if (!emu_ir_interp(&g_b, (emu_cpu_t *)&a, &g_fake_target, NULL)) {
        CHECK(false);
        return;
    }
    if (!lower_and_run(&b)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(memcmp(&a, &b, sizeof(a)), 0);
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * Every flag at once, on an operation that sets more than one of them.
 *
 * test_lower_flags above expects S, V and C to be *clear* and so cannot
 * see a flag word that comes out empty. It passed for the whole life of a
 * bug that made the x86-64 emitter produce exactly that: it emitted one
 * `setcc` per guest flag and folded each into an accumulator with `shl`
 * and `or`, both of which write ZF, SF, CF and OF -- so only the first
 * flag in the loop saw the operation's real flags and the rest read the
 * previous `or`'s.
 *
 * 0 - 8 is the discriminating input: Z clear, S *set*, V clear, C *set*.
 * Under the bug S and C came out clear, which made a G4MH `blt` fall
 * through and a `for (i = 0; i < 8; i++)` loop run zero times.
 *
 * Checked through lower_and_run rather than by inspecting the emitted
 * bytes, because what is being asserted is agreement with the IR
 * interpreter, which computes the same four flags from the same operands.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_flags_all_four(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);

    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, a, b, 0u, EMU_IR_F_ALL);
    emu_ir_put(&g_b, 3u, emu_ir_alu(&g_b, EMU_IR_SUB, a, b));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0u;
    cpu.r[2] = 8u;
    cpu.flags = 0x80000000u; /* must survive the update */

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(cpu.r[3], (uint32_t)-8);
    CHECK((cpu.flags & FAKE_F_Z) == 0u); /* 0 - 8 != 0        */
    CHECK((cpu.flags & FAKE_F_S) != 0u); /* the result is < 0 */
    CHECK((cpu.flags & FAKE_F_V) == 0u); /* no signed overflow*/
    CHECK((cpu.flags & FAKE_F_C) != 0u); /* borrow            */
    CHECK_EQ(cpu.flags & 0x80000000u, 0x80000000u);
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * The sign flag is the sign of the *result*, not "signed less than".
 *
 * They differ exactly when the subtraction overflows, which is why this
 * needs its own case: 0x80000000 - 1 is a positive result (0x7FFFFFFF)
 * with V set, so S must be *clear* while `setl` -- SF != OF -- would say
 * set. The IR interpreter computes `d & 0x80000000` and is the reference.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_flags_sign_not_less_than(void)
{
    emu_ir_reset(&g_b);

    const uint16_t a = emu_ir_get(&g_b, 1u);
    const uint16_t b = emu_ir_get(&g_b, 2u);

    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, a, b, 0u, EMU_IR_F_ALL);
    emu_ir_put(&g_b, 3u, emu_ir_alu(&g_b, EMU_IR_SUB, a, b));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0x80000000u;
    cpu.r[2] = 1u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }

    CHECK_EQ(cpu.r[3], 0x7FFFFFFFu);
    CHECK((cpu.flags & FAKE_F_S) == 0u); /* result is positive */
    CHECK((cpu.flags & FAKE_F_V) != 0u); /* and it overflowed  */
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

#if defined(EMU_HOST_JIT_X86_64)
static void test_interp_matches_jit(void)
{
    static const uint32_t k_seeds[][2] = {
        {0x00000000u, 0x00000000u}, {0x00000001u, 0xFFFFFFFFu},
        {0x80000000u, 0x80000000u}, {0x11223344u, 0x0000000Fu},
        {0x00100000u, 0x00000001u},
    };

    for (unsigned i = 0; i < sizeof(k_seeds) / sizeof(k_seeds[0]); i++) {
        /* A block touching the value ops, the bit group and the flags. */
        emu_ir_reset(&g_b);
        const uint16_t r1 = emu_ir_get(&g_b, 1u);
        const uint16_t r2 = emu_ir_get(&g_b, 2u);

        const uint16_t sum = emu_ir_alu(&g_b, EMU_IR_ADD, r1, r2);
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, sum, r2, 0u,
                          EMU_IR_F_ALL);
        emu_ir_put(&g_b, 3u, sum);

        emu_ir_put(
            &g_b, 4u,
            emu_ir_emit(&g_b, EMU_IR_BSWAP32, 0u, r1, EMU_IR_NO_TEMP, 0u, 0u));
        emu_ir_put(
            &g_b, 5u,
            emu_ir_emit(&g_b, EMU_IR_HSWAP, 0u, r1, EMU_IR_NO_TEMP, 0u, 0u));
        emu_ir_put(
            &g_b, 6u,
            emu_ir_emit(&g_b, EMU_IR_BSWAP16, 0u, r1, EMU_IR_NO_TEMP, 0u, 0u));
        emu_ir_put(
            &g_b, 7u,
            emu_ir_emit(&g_b, EMU_IR_CLZ, 0u, r1, EMU_IR_NO_TEMP, 0u, 0u));
        emu_ir_put(
            &g_b, 8u,
            emu_ir_emit(&g_b, EMU_IR_CTZ, 0u, r1, EMU_IR_NO_TEMP, 0u, 0u));

        const uint16_t d = emu_ir_alu(&g_b, EMU_IR_SUB, r1, r2);
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_LOGIC, d, EMU_IR_NO_TEMP,
                          0u, EMU_IR_F_ALL);
        emu_ir_put(&g_b, 9u, d);

        emu_ir_put(&g_b, 10u, emu_ir_alu(&g_b, EMU_IR_SHL, r1, r2));
        emu_ir_put(&g_b, 11u, emu_ir_alu(&g_b, EMU_IR_SAR, r1, r2));
        emu_ir_put(&g_b, 12u,
                   emu_ir_emit(&g_b, EMU_IR_BEXT, 0u, r1, r2, 0u, 0u));
        emu_ir_put(&g_b, 13u,
                   emu_ir_emit(&g_b, EMU_IR_BINV, 0u, r1, r2, 0u, 0u));

        diff_one(k_seeds[i][0], k_seeds[i][1]);
    }
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * Loads, stores and the memory bit ops, lowered and executed, and then
 * run again through the IR interpreter for comparison.
 *
 * These were the four the lowering used to decline, and declining is
 * exactly the failure that hides: a frontend emitting them silently
 * loses its whole block to the interpreter while every suite stays
 * green.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_memory(void)
{
    memset(g_mem, 0, sizeof(g_mem));
    g_mem[0x40] = 0x12u;

    emu_ir_reset(&g_b);
    const uint16_t base = emu_ir_get(&g_b, 1u);
    /* r2 = load.b [r1 + 0x40], sign-extended */
    emu_ir_put(&g_b, 2u,
               emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(1u, 1u), base,
                           EMU_IR_NO_TEMP, 0x40u, 0u));
    /* store.w r3 -> [r1 + 0x10] */
    (void)emu_ir_emit(&g_b, EMU_IR_STORE, EMU_IR_MEM_AUX(4u, 0u), base,
                      emu_ir_get(&g_b, 3u), 0x10u, 0u);

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0u;
    cpu.r[3] = 0xDEADBEEFu;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[2], 0x12u);
    CHECK_EQ((uint32_t)g_mem[0x10], 0xEFu);
    CHECK_EQ((uint32_t)g_mem[0x13], 0xDEu);
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * A load whose address the target refuses. The block must stop there --
 * the instructions after it belong to whatever the trap preempted, and
 * running them is not a wrong value but a wrong program.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_memory_trap(void)
{
    memset(g_mem, 0, sizeof(g_mem));

    emu_ir_reset(&g_b);
    const uint16_t base = emu_ir_get(&g_b, 1u);
    emu_ir_put(&g_b, 2u,
               emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u), base,
                           EMU_IR_NO_TEMP, 0u, 0u));
    /* Must not run. */
    emu_ir_put(&g_b, 4u, emu_ir_const(&g_b, 0xABCDu));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0x1000u; /* out of range -> refused */

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[4], 0u);
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * A predicated LOAD and STORE (emu_ir_mem_if), predicate clear and set,
 * three ways: the IR interpreter, the lowering's helper path, and the
 * lowering through the inlined window.
 *
 * "Clear" has to mean *no access*, not an access whose result is thrown
 * away -- the second is what selecting would do, and is wrong for a
 * fault and for a device. So the out-of-range case is the one that
 * decides it: an access the predicate failed to stop traps, the block
 * stops, and the marker after it is never written. A store the
 * predicate failed to stop is visible in memory.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_predicated_memory(void)
{
    static const char *const k_way[] = {"interp", "helper", "window"};

    for (unsigned way = 0u; way < 3u; way++) {
        for (uint32_t far = 0u; far < 2u; far++) {
            for (uint32_t p = 0u; p < 2u; p++) {
                memset(g_mem, 0, sizeof(g_mem));
                g_mem[0x40] = 0x5Au;

                emu_ir_reset(&g_b);
                if (way == 2u) {
                    g_b.has_fast = true;
                    g_b.fast.base = 0u;
                    g_b.fast.size = sizeof(g_mem);
                    g_b.fast.host = g_mem;
                    g_b.fast.store_guard_offset = EMU_IR_NO_GUARD;
                }
                const uint16_t base = emu_ir_get(&g_b, 1u);
                const uint16_t pred = emu_ir_get(&g_b, 5u);

                emu_ir_put(&g_b, 2u,
                           emu_ir_mem_if(&g_b, EMU_IR_LOAD,
                                         EMU_IR_MEM_AUX(1u, 0u), base,
                                         EMU_IR_NO_TEMP, 0x40u, pred));
                (void)emu_ir_mem_if(&g_b, EMU_IR_STORE, EMU_IR_MEM_AUX(4u, 0u),
                                    base, emu_ir_get(&g_b, 3u), 0x10u, pred);
                emu_ir_put(&g_b, 4u, emu_ir_const(&g_b, 0xABCDu));

                fake_cpu_t cpu;
                memset(&cpu, 0, sizeof(cpu));
                cpu.r[1] = far ? 0x1000u : 0u; /* 0x1000 is refused */
                cpu.r[3] = 0xDEADBEEFu;
                cpu.r[5] = p ? 0x80000000u : 0u; /* any non-zero holds */

                bool ok;
                if (way == 0u) {
                    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, NULL);
                    ok = emu_ir_interp(&g_b, (emu_cpu_t *)&cpu, &g_fake_target,
                                       NULL);
                } else {
                    ok = lower_and_run(&cpu);
                }
                if (!ok) {
                    printf("  predicated %s: not run\n", k_way[way]);
                    CHECK(false);
                    continue;
                }
                if (far) {
                    /* Clear: nothing tried, so nothing trapped. */
                    CHECK_EQ(cpu.r[4], p ? 0u : 0xABCDu);
                } else {
                    CHECK_EQ(cpu.r[4], 0xABCDu);
                    CHECK_EQ((uint32_t)g_mem[0x10], p ? 0xEFu : 0u);
                    CHECK_EQ((uint32_t)g_mem[0x13], p ? 0xDEu : 0u);
                    if (p) {
                        CHECK_EQ(cpu.r[2], 0x5Au);
                    }
                }
            }
        }
    }
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * What only a slow path writes (emu_ir_sink), and the two ways out of an
 * access that have to leave the same values behind.
 *
 * One block of six loads, every one of which in turn is sent to an address
 * the target refuses: the whole of the guest's state there, and how many
 * instructions it says it has done, are the IR interpreter's, which knows
 * nothing of sinking. It holds what fuzz-ir went forty seconds without:
 * a value that writes kept for two different accesses both read -- it has
 * to be there for the later of the two -- and one read of a register that
 * a write after it changes. `at` past the last is a run nothing refuses,
 * which ends with no exit, so what it has retired is counted by nothing
 * but the end of the block.
 *
 * **And seven branches out of it**, one before the loads and one after each,
 * of which `out` is taken: the flags they are kept for are written over after
 * the first, again and again, each from two values that nothing else reads.
 * More values are wanted at once than there are registers, and the one that
 * is wanted longest is in the frame: the last that the first exit writes,
 * and the first that is read after it. Where the exit is not taken nothing
 * has loaded it into the host's scratch register (armv7m-spwrite's G).
 */
#if defined(EMU_HOST_JIT_X86_64)
enum { SINK_LOADS = 6 };

static uint16_t sink_op(emu_ir_op_t op, uint16_t a, uint32_t imm)
{
    return emu_ir_emit(&g_b, op, 0u, a, EMU_IR_NO_TEMP, imm, 0u);
}

static void sink_out(uint32_t k)
{
    (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, EMU_IR_C_EQ, emu_ir_get(&g_b, 14u),
                      emu_ir_const(&g_b, k), 0x700u + 4u * k, 0u);
}

static void sink_block(bool exits)
{
    uint16_t x, old;
    uint16_t many[6];

    emu_ir_reset(&g_b);
    g_b.has_fast = true;
    g_b.fast.base = 0u;
    g_b.fast.size = sizeof(g_mem);
    g_b.fast.host = g_mem;
    g_b.fast.store_guard_offset = EMU_IR_NO_GUARD;

    x = sink_op(EMU_IR_XORI, emu_ir_get(&g_b, 1u), 0x55u);
    old = emu_ir_get(&g_b, 4u);
    emu_ir_put(&g_b, 2u, x); /* for the first load alone */
    emu_ir_put(&g_b, 3u, sink_op(EMU_IR_ADDI, x, 1u)); /* for four */
    emu_ir_put(&g_b, 5u, sink_op(EMU_IR_ADDI, old, 9u));
    (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, x, old, 0u,
                      EMU_IR_F_ALL);
    if (exits) {
        for (uint32_t i = 0u; i < 6u; i++) {
            many[i] = sink_op(EMU_IR_ADDI, emu_ir_get(&g_b, 1u + i), 0x111u * i);
        }
        for (uint32_t i = 6u; i-- > 0u;) {
            emu_ir_put(&g_b, 1u + i, many[i]); /* over what was read above */
        }
        (void)emu_ir_emit(&g_b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0u, 0u);
        sink_out(SINK_LOADS);
        emu_ir_put(&g_b, 15u, many[0]); /* written nowhere else: not sunk */
        for (uint32_t i = 0u; i < 6u; i++) {
            emu_ir_put(&g_b, 7u, many[i]);
            (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, many[i],
                              sink_op(EMU_IR_SHLI, many[5u - i], i), 0u, EMU_IR_F_ALL);
            sink_out(SINK_LOADS + 1u + i);
            emu_ir_put(&g_b, 1u + i, sink_op(EMU_IR_XORI, many[i], 3u));
        }
    }
    for (uint32_t i = 0u; i < SINK_LOADS; i++) {
        const uint16_t v =
            emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u),
                        emu_ir_get(&g_b, 8u + i), EMU_IR_NO_TEMP, 4u * i, 0u);

        emu_ir_put(&g_b, 4u, v); /* over what `old` was */
        if (i == 0u) {
            emu_ir_put(&g_b, 2u, v);
        } else if (i == 3u) {
            emu_ir_put(&g_b, 3u, v);
            emu_ir_put(&g_b, 5u, v);
            (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_LOGIC, v,
                              EMU_IR_NO_TEMP, 0u, EMU_IR_F_ALL);
        }
        (void)emu_ir_emit(&g_b, EMU_IR_RETIRE, 0u, EMU_IR_NO_TEMP,
                          EMU_IR_NO_TEMP, 0u, 0u);
        if (exits) {
            (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, v, sink_op(EMU_IR_NOT, x, 0u),
                              0u, EMU_IR_F_ALL);
            sink_out(i);
        }
    }
    if (exits) {
        emu_ir_put(&g_b, 7u, many[0]);
    }
}

/*
 * The flags' word may be a register too. A PUT of it writes over a SETF's
 * bits: they are for the exits before it, and made at one behind it they are
 * wrong. That PUT itself is not moved to an exit, even where the next writes
 * over it: PowerPC, which has no flags, has a field of its CR at that offset.
 */
static void test_sink_flag_word(void)
{
    static emu_ir_sink_t s;
    emu_ir_target_t t = g_fake_target;
    enum { SET = 2, OUT1, WORD, OUT2, WORD2, OUT3, SET2, OUT, COUNT };

    t.reg_offset = flags_r9_offset;
    for (uint32_t access = 0u; access < 2u; access++) {
        emu_ir_reset(&g_b);

        const uint16_t a = emu_ir_get(&g_b, 1u);
        const uint16_t b = emu_ir_get(&g_b, 2u);

        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, a, b, 0u, EMU_IR_F_ALL);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, EMU_IR_C_EQ, a, b, 0x700u, 0u);
        emu_ir_put(&g_b, 9u, a);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, EMU_IR_C_LT, a, b, 0x704u, 0u);
        emu_ir_put(&g_b, 9u, b);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, EMU_IR_C_GTU, a, b, 0x708u, 0u);
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, a, b, 0u, EMU_IR_F_ALL);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0x70Cu, 0u);
        CHECK_EQ(g_b.count, COUNT);
        for (uint32_t i = 0u; i < COUNT; i++) {
            g_b.insn[i].live = g_b.insn[i].defs;
        }
        CHECK_EQ(emu_ir_sink(&g_b, &t, access != 0u, &s), 1u);
        CHECK_EQ(s.until[SET], OUT1);
        CHECK_EQ(s.until[WORD], 0u);
        /* four bits do not write over a word */
        CHECK_EQ(s.until[WORD2], 0u);
        CHECK_EQ(s.until[SET2], 0u);
    }
}

/*
 * Where each write is made, one by one, for a backend with a slow path to an
 * access and for one without: for the flags, the last exit that is before
 * the next flags; for what computes for them alone, theirs. A PUT is kept for
 * an access by the first, unless an exit comes before the next of its
 * register, and for neither by the second, to which an access is where
 * everything has to be in place.
 */
static void test_sink_places(void)
{
    static emu_ir_sink_t s;
    enum { MUL = 2, SUB, PUT, OUT1, ADD, PUT1, OUT2, XOR, XORF, PUT4, PC, LOAD, PUT5, OUT3,
           LAST, PUT2, OUT, COUNT };
    static const uint16_t k_want[2][COUNT] = {
        {[MUL] = OUT1, [SUB] = OUT1, [OUT1] = EMU_IR_SINK_BARRIER, [ADD] = OUT2,
         [OUT2] = EMU_IR_SINK_BARRIER, [OUT3] = EMU_IR_SINK_BARRIER,
         [OUT] = EMU_IR_SINK_BARRIER},
        /* the product is wanted by an exit, where x86-64 does not make one */
        {[SUB] = OUT1, [OUT1] = EMU_IR_SINK_BARRIER, [ADD] = OUT2,
         [OUT2] = EMU_IR_SINK_BARRIER, [XOR] = OUT3, [XORF] = OUT3, [PUT4] = LOAD,
         [PC] = LOAD, [OUT3] = EMU_IR_SINK_BARRIER, [OUT] = EMU_IR_SINK_BARRIER},
    };

    for (uint32_t access = 0u; access < 2u; access++) {
        uint32_t sunk = 0u;

        emu_ir_reset(&g_b);

        const uint16_t a = emu_ir_get(&g_b, 1u);
        const uint16_t b = emu_ir_get(&g_b, 2u);
        const uint16_t m = emu_ir_alu(&g_b, EMU_IR_MUL, a, b);

        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_SUB, m, a, 0u, EMU_IR_F_ALL);
        emu_ir_put(&g_b, 3u, a);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, EMU_IR_C_EQ, a, b, 0x700u, 0u);
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_ADD, a, b, 0u, EMU_IR_F_ALL);
        emu_ir_put(&g_b, 3u, b);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, EMU_IR_C_LT, a, b, 0x704u, 0u);

        const uint16_t x = emu_ir_alu(&g_b, EMU_IR_XOR, a, b);

        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_LOGIC, x, EMU_IR_NO_TEMP, 0u,
                          EMU_IR_F_ALL);
        emu_ir_put(&g_b, 4u, a);
        setpc(0x600u);

        const uint16_t v = emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u), a,
                                       EMU_IR_NO_TEMP, 0u, 0u);

        emu_ir_put(&g_b, 4u, b);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT_IF, EMU_IR_C_NE, v, b, 0x708u, 0u);
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, EMU_IR_FS_LOGIC, v, EMU_IR_NO_TEMP, 0u,
                          EMU_IR_F_ALL);
        emu_ir_put(&g_b, 3u, v);
        (void)emu_ir_emit(&g_b, EMU_IR_EXIT, 0u, EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 0x70Cu, 0u);
        CHECK_EQ(g_b.count, COUNT);
        for (uint32_t i = 0u; i < COUNT; i++) {
            g_b.insn[i].live = g_b.insn[i].defs; /* pass_flag_liveness's */
            sunk += (k_want[access][i] != 0u && k_want[access][i] != EMU_IR_SINK_BARRIER) ? 1u
                                                                                          : 0u;
        }
        CHECK_EQ(emu_ir_sink(&g_b, &g_fake_target, access != 0u, &s), sunk);
        for (uint32_t i = 0u; i < COUNT; i++) {
            CHECK_EQ(s.until[i], k_want[access][i]);
        }
    }
}

static void test_lower_sunk(void)
{
    static uint8_t *exec;

    if (exec == NULL) {
        exec = mmap(NULL, IR_TEST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    }
    if (exec == MAP_FAILED) {
        CHECK(false);
        return;
    }
    for (uint32_t i = 0u; i < sizeof(g_mem); i++) {
        g_mem[i] = (uint8_t)(0x91u * i + 7u);
    }
    enum { OUTS = 2 * SINK_LOADS + 1 };
    for (uint32_t k = 0u; k <= SINK_LOADS + (SINK_LOADS + 1u) * (OUTS + 1u); k++) {
        static fake_cpu_t want;
        static fake_cpu_t got;
        static emu_ir_sink_t sink;
        const bool exits = k > SINK_LOADS;
        const uint32_t at = exits ? (k - SINK_LOADS - 1u) % (SINK_LOADS + 1u) : k;
        const uint32_t out = exits ? (k - SINK_LOADS - 1u) / (SINK_LOADS + 1u) : OUTS;
        const uint32_t first = exits ? 1u : 0u; /* retired before the loads */
        const uint32_t done = first + ((out < at) ? out + 1u : at);
        uint32_t retired = 0u;
        uint32_t n;

        memset(&want, 0, sizeof(want));
        for (uint32_t i = 1u; i < 8u; i++) {
            want.r[i] = 0x1000001u * i;
        }
        for (uint32_t i = 0u; i < SINK_LOADS; i++) {
            want.r[8u + i] = (i == at) ? 0x40000000u : 0x20u;
        }
        want.r[14] = out;
        got = want;
        sink_block(exits);
        CHECK(emu_ir_interp(&g_b, (emu_cpu_t *)&want, &g_fake_target, &retired));
        CHECK_EQ(retired, (out >= SINK_LOADS && out < OUTS) ? first : done);
        CHECK_EQ(want.pc, (out < at || (out >= SINK_LOADS && out < OUTS)) ? 0x700u + 4u * out
                                                                          : 0u);

        emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, NULL);
        /* r2, r3, r5 and the flags as they were first, with what they are
         * computed from; and r4 after every load but the last */
        CHECK(emu_ir_sink(&g_b, &g_fake_target, true, &sink) >= 9u);
        emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
        if (!emu_ir_lower(&g_b, &g_fake_target) || emu_jit_overflowed()) {
            CHECK(false);
            return;
        }
        n = ((uint32_t(*)(void *))(void *)exec)(&got);
        /* by an exit that nothing is linked to yet, or by the end */
        CHECK_EQ(n & ~EMU_JIT_RET_UNLINKED, retired);
        CHECK(memcmp(&got, &want, sizeof(got)) == 0);
        if (memcmp(&got, &want, sizeof(got)) != 0) {
            printf("  sunk, refused at load %u, out at %u:", at, exits ? out : 99u);
            for (uint32_t i = 0u; i < 16u; i++) {
                if (got.r[i] != want.r[i]) {
                    printf(" r%u %08x for %08x", i, got.r[i], want.r[i]);
                }
            }
            printf(" flags %x for %x\n", got.flags, want.flags);
        }
    }
}

/*
 * Every flag setting, every subset of the flags wanted, at guests' layouts
 * of the word and at two no guest here has: one where moving all four in
 * one multiplication would add two of them into one place -- C goes where
 * S is wanted, and -1 as 0 - 1 sets both -- and one lower than the host has
 * them. What else is in the word stays, unless it is the flags' alone.
 */
static void test_lower_flag_layouts(void)
{
    static const uint32_t k_bit[][4] = {
        {1u << 30, 1u << 31, 1u << 28, 1u << 29}, /* ARM's, and the 68000's */
        {1u << 22, 1u << 16, 1u << 30, 1u << 28}, /* C on S */
        {1u << 0, 1u << 1, 1u << 2, 1u << 3},
        {1u << 14, 1u << 15, 1u << 0, 1u << 8}, /* LAHF's own */
    };
    static const uint8_t k_how[] = {EMU_IR_FS_LOGIC, EMU_IR_FS_ADD,
                                    EMU_IR_FS_SUB, EMU_IR_FS_ZS,
                                    EMU_IR_FS_SHIFT};
    static const uint32_t k_val[] = {0u, 1u, 0x7FFFFFFFu, 0x80000000u,
                                     0xFFFFFFFFu};
    static uint8_t *exec;
    uint32_t bad = 0u;

    if (exec == NULL) {
        exec = mmap(NULL, IR_TEST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    }
    if (exec == MAP_FAILED) {
        CHECK(false);
        return;
    }
    for (uint32_t n = 0u; n < 4u * 5u * 16u * 4u; n++) {
        const uint32_t *const bit = k_bit[n & 3u];
        const uint32_t every = bit[0] | bit[1] | bit[2] | bit[3];
        const uint8_t live = (uint8_t)((n >> 2) & 15u);
        const uint8_t how = k_how[(n >> 8) % 5u];
        emu_ir_target_t t = g_fake_target;

        memcpy(t.flag_bit, bit, sizeof(t.flag_bit));
        t.flags_alone = ((n >> 6) & 1u) != 0u;
        t.flags_arm_carry = ((n >> 7) & 1u) != 0u;

        emu_ir_reset(&g_b);
        (void)emu_ir_emit(&g_b, EMU_IR_SETF, how, emu_ir_get(&g_b, 1u),
                          emu_ir_get(&g_b, 2u), 0u, live);
        emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
        if (!emu_ir_lower(&g_b, &t) || emu_jit_overflowed()) {
            CHECK(false);
            return;
        }
        for (uint32_t v = 0u; v < 50u; v++) {
            static fake_cpu_t want;
            static fake_cpu_t got;

            memset(&want, 0, sizeof(want));
            want.r[1] = k_val[v % 5u];
            want.r[2] = k_val[v / 5u % 5u];
            want.flags = (v >= 25u) ? every : 0u;
            want.flags |= t.flags_alone ? 0u : ~every;
            got = want;
            CHECK(emu_ir_interp(&g_b, (emu_cpu_t *)&want, &t, NULL));
            ((uint32_t(*)(void *))(void *)exec)(&got);
            CHECK_EQ(got.flags, want.flags);
            if (got.flags != want.flags && bad++ < 4u) {
                printf("  flags at layout %u, how %u, live %x, %08x and %08x:"
                       " %08x for %08x\n",
                       n & 3u, how, live, want.r[1], want.r[2], got.flags,
                       want.flags);
            }
        }
    }
}

/*
 * A load's value is in one place whichever way the load went. More of them
 * alive at once than there are registers, so that some live in the frame;
 * from the RAM window, the image and the helper in turn, which are three
 * ways to it.
 */
static void test_lower_load_ways(void)
{
    enum { N = 12 };
    static uint8_t rom[64];

    for (uint32_t i = 0u; i < sizeof(rom); i++) {
        rom[i] = (uint8_t)(0x3Bu * i + 1u);
    }
    for (uint32_t i = 0u; i < sizeof(g_mem); i++) {
        g_mem[i] = (uint8_t)(0x91u * i + 7u);
    }
    for (uint32_t turn = 0u; turn < 3u; turn++) {
        uint16_t v[N];
        fake_cpu_t cpu;

        emu_ir_reset(&g_b);
        g_b.has_fast = true;
        g_b.fast.base = 0u;
        g_b.fast.size = 64u;
        g_b.fast.host = g_mem;
        g_b.fast.store_guard_offset = EMU_IR_NO_GUARD;
        g_b.has_rom = true;
        g_b.rom.base = 0x20000000u;
        g_b.rom.size = sizeof(rom);
        g_b.rom.host = rom;
        g_b.rom.store_guard_offset = EMU_IR_NO_GUARD;
        for (uint32_t i = 0u; i < N; i++) {
            v[i] = emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(4u, 0u),
                               emu_ir_get(&g_b, 1u + (i + turn) % 3u),
                               EMU_IR_NO_TEMP, 4u * i, 0u);
        }
        for (uint32_t i = 0u; i < N; i++) {
            emu_ir_put(&g_b, 4u + i, v[i]);
        }
        memset(&cpu, 0, sizeof(cpu));
        cpu.r[1] = 0u; /* the window */
        cpu.r[2] = 0x20000000u; /* the image */
        cpu.r[3] = 0x80u; /* past the window, and the helper has it */
        g_fake_loads = 0u;
        if (!lower_and_run(&cpu)) {
            CHECK(false);
            return;
        }
        CHECK_EQ(g_fake_loads, N / 3u);
        for (uint32_t i = 0u; i < N; i++) {
            const uint32_t from = (i + turn) % 3u;
            const uint8_t *const p = ((from == 1u) ? rom : g_mem) +
                                     ((from == 2u) ? 0x80u : 0u) + 4u * i;

            CHECK_EQ(cpu.r[4u + i], (uint32_t)p[0] | (uint32_t)p[1] << 8 |
                                        (uint32_t)p[2] << 16 |
                                        (uint32_t)p[3] << 24);
        }
    }
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * The image window (emu_ir_rom_window), executed: a load that misses the
 * RAM window and lands in the image is a move from the image's host
 * address, and everything else is still the helper's.
 *
 * As in the TLB test below, the fake helpers trap on any address outside
 * g_mem and every guest address here is outside it -- so a load that
 * falls back stops the block (r4 stays 0), and one inlined when it should
 * not have been reads the wrong host bytes. Each case is the input that
 * decides one branch: inside, the last aligned slot, one past the end,
 * below the base, misaligned, a signed byte, RAM still first, a store to
 * the image (never inlined: it has to fault), and the window not armed.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_rom_window(void)
{
    enum {
        INSIDE, LAST, PAST, BELOW, MISALIGNED, SIGNED, RAM, STORE, UNARMED,
        NCASES
    };
    static const char *const k_case[] = {"inside", "last",   "past",
                                         "below",  "misaligned", "signed",
                                         "ram",    "store",  "unarmed"};
    static uint8_t ram[64];
    static uint8_t rom[32];

    for (unsigned c = 0u; c < NCASES; c++) {
        fake_cpu_t cpu;

        memset(&cpu, 0, sizeof(cpu));
        for (unsigned i = 0; i < sizeof(rom); i++) {
            rom[i] = (uint8_t)(0xA0u + i);
        }
        rom[5] = 0x80u; /* the signed byte */
        memset(ram, 0, sizeof(ram));
        ram[8] = 0x11u;
        ram[9] = 0x22u;
        ram[10] = 0x33u;
        ram[11] = 0x44u;

        emu_ir_reset(&g_b);
        g_b.has_fast = true;
        g_b.fast.base = 0x80000000u;
        g_b.fast.size = sizeof(ram);
        g_b.fast.host = ram;
        g_b.fast.store_guard_offset = EMU_IR_NO_GUARD;
        g_b.has_rom = (c != UNARMED);
        g_b.rom.base = 0x20000000u;
        g_b.rom.size = sizeof(rom);
        g_b.rom.host = rom;
        g_b.rom.store_guard_offset = EMU_IR_NO_GUARD;

        uint32_t va = 0x20000004u;
        uint32_t spec = EMU_IR_MEM_AUX(4u, 0u);

        if (c == LAST) {
            va = 0x2000001Cu;
        } else if (c == PAST) {
            va = 0x20000020u;
        } else if (c == BELOW) {
            va = 0x1FFFFFFCu;
        } else if (c == MISALIGNED) {
            va = 0x20000002u;
        } else if (c == SIGNED) {
            va = 0x20000005u;
            spec = EMU_IR_MEM_AUX(1u, 1u);
        } else if (c == RAM) {
            va = 0x80000008u;
        }

        const uint16_t base = emu_ir_get(&g_b, 1u);
        if (c == STORE) {
            (void)emu_ir_emit(&g_b, EMU_IR_STORE, (uint8_t)spec, base,
                              emu_ir_get(&g_b, 3u), 0u, 0u);
        } else {
            emu_ir_put(&g_b, 2u,
                       emu_ir_emit(&g_b, EMU_IR_LOAD, (uint8_t)spec, base,
                                   EMU_IR_NO_TEMP, 0u, 0u));
        }
        emu_ir_put(&g_b, 4u, emu_ir_const(&g_b, 0xABCDu));

        cpu.r[1] = va;
        cpu.r[3] = 0xCAFEF00Du;
        g_fake_loads = 0u;
        g_fake_stores = 0u;
        if (!lower_and_run(&cpu)) {
            printf("  rom window %s: not run\n", k_case[c]);
            CHECK(false);
            continue;
        }

        if (c == STORE) {
            CHECK_EQ(g_fake_stores, 1u);
            CHECK_EQ(cpu.r[4], 0u);
            CHECK_EQ((uint32_t)rom[4], 0xA4u);
            continue;
        }
        const bool inline_ok = (c == INSIDE || c == LAST || c == SIGNED ||
                                c == RAM);
        if (!inline_ok) {
            CHECK_EQ(g_fake_loads, 1u);
            CHECK_EQ(cpu.r[4], 0u);
            continue;
        }
        CHECK_EQ(g_fake_loads, 0u);
        CHECK_EQ(cpu.r[4], 0xABCDu);
        if (c == INSIDE) {
            CHECK_EQ(cpu.r[2], 0xA7A680A4u);
        } else if (c == LAST) {
            CHECK_EQ(cpu.r[2], 0xBFBEBDBCu);
        } else if (c == SIGNED) {
            CHECK_EQ(cpu.r[2], 0xFFFFFF80u);
        } else {
            CHECK_EQ(cpu.r[2], 0x44332211u);
        }
    }
}
#endif /* EMU_HOST_JIT_X86_64 */

/*
 * The data TLB probe (emu_ir_dtlb_t), executed: a load and a store
 * through a table, each case asking whether the helper ran -- at three
 * sizes, because x86-64 forms the index three ways: `and` with an 8-bit
 * immediate (4 entries), `movzx` of the low byte (256, RV32's size on a
 * host) and `and` with a 32-bit one (512).
 *
 * The fake helpers trap on any address outside g_mem, and every guest
 * address here is at 0x5000 or above -- so a probe that falls back when
 * it should not does not merely count, it stops the block, and a probe
 * that hits when it should not reaches g_mem through an addend the
 * entry does not hold for that page. Each case is the one input that
 * decides one branch of the probe: the tag, a page that aliases the
 * slot, alignment, the sign of a narrow load, the store guard, and a
 * read-only entry.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_dtlb_probe(void)
{
    enum { HIT, TAG, ALIAS, MISALIGNED, SIGNED, GUARD, READONLY, NCASES };
    static const char *const k_case[] = {"hit",    "tag",   "alias",
                                         "misaligned", "signed", "guard",
                                         "read-only"};

    /*
     * 512, not 1024, for the 32-bit form: the alias case's decoy sits at
     * the unmasked index, which has to be inside the table to be found.
     * At 1024 it was past the end, and dropping that mask passed.
     */
    static const uint32_t k_mask[] = {3u, 0xFFu, 0x1FFu};
    static fake_cpu_t cpu; /* 16 KiB of table: not on the stack */

    for (unsigned m = 0u; m < 3u; m++) {
    const uint32_t mask = k_mask[m];

    for (unsigned c = 0u; c < NCASES; c++) {
        const uint32_t vpn = 5u;
        uint32_t va = 0x5010u;

        memset(&cpu, 0, sizeof(cpu));
        memset(cpu.tlb, 0xFF, sizeof(cpu.tlb));
        memset(g_mem, 0, sizeof(g_mem));
        g_mem[0x10] = 0x81u;
        g_mem[0x11] = 0x22u;
        g_mem[0x12] = 0x33u;
        g_mem[0x13] = 0x44u;
        cpu.tlb[vpn & mask].read = vpn;
        cpu.tlb[vpn & mask].write = vpn;
        cpu.tlb[vpn & mask].addend =
            (uintptr_t)g_mem - (uintptr_t)(vpn << 12);

        if (c == TAG) {
            cpu.tlb[vpn & mask].read = vpn + 1u;
            cpu.tlb[vpn & mask].write = vpn + 1u;
        } else if (c == ALIAS) {
            /*
             * The next page to share the slot: tag 5, page 5 + size. And
             * a decoy where an *unmasked* index would land, valid for that
             * page -- without it a probe that forgot the mask finds an
             * empty entry, falls back, and passes.
             */
            const uint32_t alias = vpn + mask + 1u;

            va = (alias << 12) | 0x10u;
            if (alias < 1024u) {
                cpu.tlb[alias].read = alias;
                cpu.tlb[alias].write = alias;
                cpu.tlb[alias].addend =
                    (uintptr_t)g_mem - (uintptr_t)(alias << 12);
            }
        } else if (c == MISALIGNED) {
            va = 0x5011u;
        } else if (c == GUARD) {
            cpu.guard = 1u;
        } else if (c == READONLY) {
            cpu.tlb[vpn & mask].write = EMU_DTLB_NONE;
        }

        emu_ir_reset(&g_b);
        g_b.has_dtlb = true;
        g_b.dtlb.table_offset = (uint32_t)offsetof(fake_cpu_t, tlb);
        g_b.dtlb.index_mask = mask;
        g_b.dtlb.store_guard_offset = (uint32_t)offsetof(fake_cpu_t, guard);

        const uint16_t base = emu_ir_get(&g_b, 1u);
        const uint32_t spec =
            (c == SIGNED) ? EMU_IR_MEM_AUX(1u, 1u) : EMU_IR_MEM_AUX(4u, 0u);

        emu_ir_put(&g_b, 2u,
                   emu_ir_emit(&g_b, EMU_IR_LOAD, (uint8_t)spec, base,
                               EMU_IR_NO_TEMP, 0u, 0u));
        (void)emu_ir_emit(&g_b, EMU_IR_STORE, EMU_IR_MEM_AUX(4u, 0u), base,
                          emu_ir_get(&g_b, 3u), 4u, 0u);
        emu_ir_put(&g_b, 4u, emu_ir_const(&g_b, 0xABCDu));

        cpu.r[1] = va;
        cpu.r[3] = 0xCAFEF00Du;
        g_fake_loads = 0u;
        g_fake_stores = 0u;
        if (!lower_and_run(&cpu)) {
            printf("  dtlb %s, mask %#x: not run\n", k_case[c], mask);
            CHECK(false);
            continue;
        }

        const bool load_hits = (c == HIT || c == SIGNED || c == GUARD ||
                                c == READONLY);
        const bool store_hits = (c == HIT || c == SIGNED);

        if (!load_hits) {
            /* Fell back, and the helper trapped: nothing after it ran. */
            CHECK_EQ(g_fake_loads, 1u);
            CHECK_EQ(cpu.r[4], 0u);
            continue;
        }
        CHECK_EQ(g_fake_loads, 0u);
        CHECK_EQ(cpu.r[2], (c == SIGNED) ? 0xFFFFFF81u : 0x44332281u);
        if (store_hits) {
            CHECK_EQ(g_fake_stores, 0u);
            CHECK_EQ((uint32_t)g_mem[0x14] | (uint32_t)g_mem[0x17] << 24,
                     0xCA00000Du);
            CHECK_EQ(cpu.r[4], 0xABCDu);
        } else {
            CHECK_EQ(g_fake_stores, 1u);
            CHECK_EQ((uint32_t)g_mem[0x14], 0u);
            CHECK_EQ(cpu.r[4], 0u);
        }
    }
    }
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * And a long word that is aligned to two bytes, which is all a 68000 asks:
 * from the last two of a page it is one that hits, since an entry is a
 * promise for as many past it -- or a miss where it is not
 * (emu_ir_dtlb_t::within), though the entry of the page after be there. A
 * word there has nothing past the page, and hits both ways.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_dtlb_past_page(void)
{
    static fake_cpu_t cpu;
    emu_ir_target_t t = g_fake_target;

    t.align_max = 2u;
    for (uint32_t k = 0u; k < 3u * 2u * 2u * 2u * 3u; k++) {
        static const uint32_t k_mask[] = {3u, 0xFFu, 0x1FFu};
        const uint32_t mask = k_mask[k / 24u];
        const bool within = (k & 1u) != 0u;
        const uint32_t size = ((k & 2u) != 0u) ? 4u : 2u;
        const bool next = (k & 4u) != 0u;
        const uint32_t off = (k / 8u % 3u == 0u) ? 0xFFEu : (k / 8u % 3u == 1u) ? 0xFFCu : 0x7FEu;
        const uint32_t vpn = 5u;
        const bool miss = within && size == 4u && off == 0xFFEu;
        uint32_t want = 0u;

        memset(&cpu, 0, sizeof(cpu));
        memset(cpu.tlb, 0xFF, sizeof(cpu.tlb));
        for (uint32_t i = 0u; i < sizeof(g_mem); i++) {
            g_mem[i] = (uint8_t)(3u * i + 1u);
        }
        for (uint32_t i = 0u; i < size; i++) {
            want |= (uint32_t)g_mem[0x10u + i] << (8u * i);
        }
        cpu.tlb[vpn & mask].read = vpn;
        cpu.tlb[vpn & mask].write = vpn;
        cpu.tlb[vpn & mask].addend = (uintptr_t)&g_mem[0x10] - ((vpn << 12) | off);
        if (next) {
            cpu.tlb[(vpn + 1u) & mask].read = vpn + 1u;
            cpu.tlb[(vpn + 1u) & mask].write = vpn + 1u;
            cpu.tlb[(vpn + 1u) & mask].addend = (uintptr_t)&g_mem[0x80] - ((vpn << 12) | off);
        }
        emu_ir_reset(&g_b);
        g_b.has_dtlb = true;
        g_b.dtlb.table_offset = (uint32_t)offsetof(fake_cpu_t, tlb);
        g_b.dtlb.index_mask = mask;
        g_b.dtlb.store_guard_offset = EMU_IR_NO_GUARD;
        g_b.dtlb.within = within;
        {
            const uint16_t at = emu_ir_get(&g_b, 1u);

            emu_ir_put(&g_b, 2u,
                       emu_ir_emit(&g_b, EMU_IR_LOAD, EMU_IR_MEM_AUX(size, 0u), at,
                                   EMU_IR_NO_TEMP, 0u, 0u));
            (void)emu_ir_emit(&g_b, EMU_IR_STORE, EMU_IR_MEM_AUX(size, 0u), at,
                              emu_ir_get(&g_b, 3u), 0u, 0u);
            emu_ir_put(&g_b, 4u, emu_ir_const(&g_b, 0xABCDu));
        }
        cpu.r[1] = (vpn << 12) | off;
        cpu.r[3] = 0xCAFEF00Du;
        g_fake_loads = 0u;
        g_fake_stores = 0u;
        if (!lower_and_run_on(&cpu, &t)) {
            CHECK(false);
            continue;
        }
        /* the helper knows no such address, and stops the block */
        CHECK_EQ(g_fake_loads, miss ? 1u : 0u);
        CHECK_EQ(g_fake_stores, 0u);
        CHECK_EQ(cpu.r[2], miss ? 0u : want);
        CHECK_EQ(cpu.r[4], miss ? 0u : 0xABCDu);
        CHECK_EQ(g_mem[0x10], miss ? 0x31u : 0x0Du);
        CHECK_EQ(g_mem[0x80], 0x81u);
    }
}
#endif

/*
 * The bit ops on memory, both encodings' worth of behaviour: Z reports
 * the bit before the change, TST does not write back, and the bits of
 * the flag word outside Z are left alone.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_bitop_memory(void)
{
    memset(g_mem, 0, sizeof(g_mem));
    g_mem[0x20] = 0x01u;

    emu_ir_reset(&g_b);
    const uint16_t base = emu_ir_get(&g_b, 1u);
    const uint16_t bit1 = emu_ir_const(&g_b, 1u);

    emu_ir_bitop(&g_b, EMU_IR_BITOP_SET, base, bit1, 0x20u, 0u);
    emu_ir_put(&g_b, 5u,
               emu_ir_emit(&g_b, EMU_IR_GETCOND, EMU_IR_C_EQ, EMU_IR_NO_TEMP,
                           EMU_IR_NO_TEMP, 0u, 0u));

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0u;
    cpu.flags = 0x80000000u | FAKE_F_C;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    /* bit 1 was 0 -> set, and Z reports that it had been clear. */
    CHECK_EQ((uint32_t)g_mem[0x20], 0x03u);
    CHECK_EQ(cpu.r[5], 1u);
    /* Only Z moved. */
    CHECK_EQ(cpu.flags & FAKE_F_C, FAKE_F_C);
    CHECK_EQ(cpu.flags & 0x80000000u, 0x80000000u);
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/* TST must not write, checked on a clear bit so a stray write shows. */
#if defined(EMU_HOST_JIT_X86_64)
static void test_lower_bitop_tst(void)
{
    memset(g_mem, 0, sizeof(g_mem));
    g_mem[0x20] = 0x80u;

    emu_ir_reset(&g_b);
    const uint16_t base = emu_ir_get(&g_b, 1u);

    emu_ir_bitop(&g_b, EMU_IR_BITOP_TST, base, emu_ir_const(&g_b, 0u), 0x20u,
                 0u);

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0u;

    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ((uint32_t)g_mem[0x20], 0x80u);
    CHECK((cpu.flags & FAKE_F_Z) != 0u); /* bit 0 was clear */
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/*
 * The extended registers, executed.
 *
 * REX support is otherwise dead code: no lowering uses r8-r15 yet, so
 * every suite passes whether the prefix is right or absent. A wrong or
 * missing REX does not fault -- it names a *different* register, which
 * is the quietest possible failure.
 *
 * r8-r11 are caller-saved in System V, so this needs no save/restore
 * beyond rbx, which carries the cpu pointer.
 */
#if defined(EMU_HOST_JIT_X86_64)
static void test_encode_rex(void)
{
    static uint8_t *exec;

    if (exec == NULL) {
        void *const m =
            mmap(NULL, IR_TEST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) {
            CHECK(false);
            return;
        }
        exec = (uint8_t *)m;
    }

    emu_jit_emit_begin(exec, IR_TEST_CODE_BYTES);
    emu_jit_emit8(0x53); /* push rbx      */
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x89);
    emu_jit_emit8(0xFB); /* mov rbx, rdi  */

    x86_mov_imm32(X86_R8, 0x00001000u);
    x86_mov_imm32(X86_R9, 0x00000234u);
    x86_alu_rr(X86_ADD, X86_R8, X86_R9); /* r8 = 0x1234   */
    x86_st_cpu(X86_R8, (uint32_t)offsetof(fake_cpu_t, r) + 3u * 4u);

    x86_ld_cpu(X86_R10, (uint32_t)offsetof(fake_cpu_t, r) + 1u * 4u);
    x86_shift_imm(X86_R10, X86_SHL, 4u);
    x86_mov_rr(X86_R11, X86_R10);
    x86_st_cpu(X86_R11, (uint32_t)offsetof(fake_cpu_t, r) + 4u * 4u);

    emu_jit_emit8(0x5B); /* pop rbx       */
    emu_jit_emit8(0xC3); /* ret           */
    if (emu_jit_overflowed()) {
        CHECK(false);
        return;
    }

    fake_cpu_t cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.r[1] = 0x0000000Fu;
    ((void (*)(void *))(void *)exec)(&cpu);

    CHECK_EQ(cpu.r[3], 0x00001234u); /* imm, add, store via r8/r9 */
    CHECK_EQ(cpu.r[4], 0x000000F0u); /* load, shift, mov via r10/r11 */
}
#endif /* EMU_HOST_JIT_X86_64 -- needs the lowering */

/* ------------------------------------------------------------------ */

/*
 * The floating-point semantics that are *not* what a host instruction of
 * the same name does.
 *
 * Every case here is one where the obvious lowering is wrong:
 *
 *   FMIN/FMAX  both guests return the other operand for a NaN; every
 *              host minss/maxss returns its second operand regardless,
 *              so "emit minss" is wrong for exactly the input a test
 *              using ordinary numbers never supplies
 *   FCMP       unordered is false for all three comparisons, including
 *              the one spelled "not equal" -- so it cannot be an
 *              inverted equality
 *   FCVT       NaN gives the target's *maximum*, where x86 and ARM both
 *              give zero, and out-of-range saturates rather than wraps
 *   FSGNJ      operates on bits, so it has to work on a NaN
 *
 * A test built from finite, ordered, in-range values passes against an
 * implementation that gets all four wrong.
 */
#define F_NAN 0x7FC00000u
#define F_SNAN 0x7F800001u
#define F_ONE 0x3F800000u
#define F_TWO 0x40000000u
#define F_NEG1 0xBF800000u
#define F_PZERO 0x00000000u
#define F_NZERO 0x80000000u
#define F_PINF 0x7F800000u

static uint32_t fp_eval(emu_ir_op_t op, uint8_t aux, uint32_t x, uint32_t y)
{
    fake_cpu_t cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = x;
    cpu.f[2] = y;

    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t b = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 2u, 0u);
        const uint16_t r = emu_ir_emit(&g_b, op, aux, a, b, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, 0u, r, EMU_IR_NO_TEMP, 3u, 0u);
    }
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, NULL);

    if (!emu_ir_interp(&g_b, (emu_cpu_t *)(void *)&cpu, &g_fake_target,
                       NULL)) {
        return 0xDEADBEEFu;
    }
    return (uint32_t)cpu.f[3];
}

/*
 * The box, through the reference interpreter rather than through emitted
 * code.
 *
 * It matters that this is checked separately. ir_diff_ref compares the
 * compiled block against emu_ir_interp on the *same* IR, so a box the
 * reference also ignored would agree with a backend that ignored it --
 * two consumers of the same misreading, agreeing perfectly. That is the
 * shape of the pass_reg_traffic defect this project already has written
 * down: a checker that compares two consumers validates the consumers,
 * not the input.
 */
static void test_fp_box_reference(void)
{
    fake_cpu_t cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = UINT64_C(0x3FF0000000000000); /* unboxed */
    cpu.f[2] = F_BOXED(F_TWO);

    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, EMU_IR_FP_BOX,
                                       EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t b = emu_ir_emit(&g_b, EMU_IR_FGET, EMU_IR_FP_BOX,
                                       EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 2u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, EMU_IR_FP_BOX, a, EMU_IR_NO_TEMP,
                          3u, 0u);
        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, EMU_IR_FP_BOX, b, EMU_IR_NO_TEMP,
                          4u, 0u);
    }
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, NULL);
    if (!emu_ir_interp(&g_b, (emu_cpu_t *)(void *)&cpu, &g_fake_target,
                       NULL)) {
        CHECK(false);
        return;
    }
    CHECK_EQ64(cpu.f[3], F_BOXED(F_NAN));
    CHECK_EQ64(cpu.f[4], F_BOXED(F_TWO));
}

static void test_fp_semantics(void)
{
    /* Arithmetic, to establish the plumbing works at all. */
    CHECK_EQ(fp_eval(EMU_IR_FADD, 0u, F_ONE, F_ONE), F_TWO);
    CHECK_EQ(fp_eval(EMU_IR_FMUL, 0u, F_TWO, F_TWO), 0x40800000u); /* 4 */
    CHECK_EQ(fp_eval(EMU_IR_FDIV, 0u, F_TWO, F_ONE), F_TWO);

    /* A NaN operand gives the *other* one; two NaNs give the canonical. */
    CHECK_EQ(fp_eval(EMU_IR_FMIN, 0u, F_NAN, F_ONE), F_ONE);
    CHECK_EQ(fp_eval(EMU_IR_FMIN, 0u, F_ONE, F_NAN), F_ONE);
    CHECK_EQ(fp_eval(EMU_IR_FMAX, 0u, F_NAN, F_ONE), F_ONE);
    CHECK_EQ(fp_eval(EMU_IR_FMAX, 0u, F_NAN, F_NAN), F_NAN);
    /* Signed zeros compare equal, and min must still prefer the negative. */
    CHECK_EQ(fp_eval(EMU_IR_FMIN, 0u, F_PZERO, F_NZERO), F_NZERO);
    CHECK_EQ(fp_eval(EMU_IR_FMAX, 0u, F_PZERO, F_NZERO), F_PZERO);

    /* Unordered is false for every comparison, "not equal" included. */
    CHECK_EQ(fp_eval(EMU_IR_FCMP, EMU_IR_C_EQ, F_NAN, F_NAN), 0u);
    CHECK_EQ(fp_eval(EMU_IR_FCMP, EMU_IR_C_LT, F_NAN, F_ONE), 0u);
    CHECK_EQ(fp_eval(EMU_IR_FCMP, EMU_IR_C_LE, F_ONE, F_NAN), 0u);
    CHECK_EQ(fp_eval(EMU_IR_FCMP, EMU_IR_C_EQ, F_ONE, F_ONE), 1u);
    CHECK_EQ(fp_eval(EMU_IR_FCMP, EMU_IR_C_LT, F_NEG1, F_ONE), 1u);
    CHECK_EQ(fp_eval(EMU_IR_FCMP, EMU_IR_C_LE, F_ONE, F_ONE), 1u);

    /* Sign injection is bit manipulation, so a NaN goes through it. */
    CHECK_EQ(fp_eval(EMU_IR_FSGNJ, EMU_IR_FSGNJ_J, F_ONE, F_NEG1), F_NEG1);
    CHECK_EQ(fp_eval(EMU_IR_FSGNJ, EMU_IR_FSGNJ_N, F_ONE, F_NEG1), F_ONE);
    CHECK_EQ(fp_eval(EMU_IR_FSGNJ, EMU_IR_FSGNJ_X, F_NEG1, F_NEG1), F_ONE);
    CHECK_EQ(fp_eval(EMU_IR_FSGNJ, EMU_IR_FSGNJ_J, F_NAN, F_NEG1),
             F_NAN | 0x80000000u);

    /* NaN converts to the maximum, not to zero; range saturates. */
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, F_NAN, 0u), 0x7FFFFFFFu);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ | EMU_IR_F_UNSIGNED,
                     F_NAN, 0u),
             0xFFFFFFFFu);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, F_PINF, 0u),
             0x7FFFFFFFu);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ | EMU_IR_F_UNSIGNED,
                     F_NEG1, 0u),
             0u);

    /* Rounding: 2.5 and 3.5 are the pair that separates the modes. */
    const uint32_t f2h = 0x40200000u; /* 2.5 */
    const uint32_t f3h = 0x40600000u; /* 3.5 */
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RNE, f2h, 0u), 2u);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RNE, f3h, 0u), 4u);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RMM, f2h, 0u), 3u);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, f2h, 0u), 2u);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RUP, f2h, 0u), 3u);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RDN, f2h, 0u), 2u);

    CHECK_EQ(fp_eval(EMU_IR_FCVT_FROM_I, 0u, 0xFFFFFFFFu, 0u), F_NEG1);
    CHECK_EQ(fp_eval(EMU_IR_FCVT_FROM_I, EMU_IR_F_UNSIGNED, 1u, 0u), F_ONE);

    /* The classification bits. */
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_PINF, 0u), 1u << 7);
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_PINF | 0x80000000u, 0u), 1u << 0);
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_PZERO, 0u), 1u << 4);
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_NZERO, 0u), 1u << 3);
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_ONE, 0u), 1u << 6);
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_NEG1, 0u), 1u << 1);
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_NAN, 0u), 1u << 9); /* quiet   */
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, F_SNAN, 0u), 1u << 8); /* signal  */
    CHECK_EQ(fp_eval(EMU_IR_FCLASS, 0u, 1u, 0u), 1u << 5); /* subnorm */

    /* The reference declines square root rather than approximating it. */
    CHECK_EQ(fp_eval(EMU_IR_FSQRT, 0u, F_ONE, 0u), 0xDEADBEEFu);
}

#if defined(EMU_HOST_JIT_X86_64)
/*
 * The same FP cases as the reference, but *executed* -- the emitted SSE
 * is run and its answer compared against the semantics, which is the
 * only thing that catches a wrong ModRM or a mandatory prefix in the
 * wrong order relative to REX.
 *
 * Only the operations emu_ir_can_lower claims are checked here. The rest
 * are the frontend's problem, and asking for one would discard the block
 * rather than fail an assertion, which reads as a passing test.
 */
static uint32_t fp_run(emu_ir_op_t op, uint8_t aux, uint32_t x, uint32_t y)
{
    fake_cpu_t cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = x;
    cpu.f[2] = y;

    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t b = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 2u, 0u);
        const uint16_t r = emu_ir_emit(&g_b, op, aux, a, b, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, 0u, r, EMU_IR_NO_TEMP, 3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        return 0xDEADBEEFu;
    }
    return (uint32_t)cpu.f[3];
}

/*
 * The NaN convention, which is the whole of what separates a host FPU
 * from a guest one for the four exact operations.
 *
 * RISC-V has no NaN payloads: every operation producing a NaN produces
 * 0x7FC00000. x86 propagates an operand's payload and *quietens* a
 * signalling operand rather than replacing it, so each of these is a
 * different wrong answer without the canonicalisation -- and each was a
 * failure in the F suite with it removed.
 *
 * The awkward inputs are the point. An operand NaN with a payload, a
 * signalling NaN, and the invalid operations that manufacture one from
 * finite inputs: a test using ordinary numbers reaches none of them and
 * passes against every version of this.
 */
static void test_lower_fp_nan_canonical(void)
{
    /* A quiet NaN with a payload, which x86 would propagate verbatim. */
    const uint32_t payload = 0x7FC0BEEFu;
    /* A signalling NaN, which x86 quietens by setting bit 22 and keeps. */
    const uint32_t snan = 0x7F800001u;

    CHECK_EQ(fp_run(EMU_IR_FADD, 0u, payload, F_ONE), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FADD, 0u, F_ONE, payload), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FSUB, 0u, payload, F_ONE), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FMUL, 0u, payload, F_ONE), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FDIV, 0u, payload, F_ONE), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FSQRT, 0u, payload, 0u), F_NAN);

    CHECK_EQ(fp_run(EMU_IR_FADD, 0u, snan, F_ONE), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FMUL, 0u, snan, F_ONE), F_NAN);

    /* Invalid operations, where the NaN is made rather than propagated. */
    CHECK_EQ(fp_run(EMU_IR_FSUB, 0u, F_PINF, F_PINF), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FMUL, 0u, 0u, F_PINF), F_NAN);
    CHECK_EQ(fp_run(EMU_IR_FDIV, 0u, 0u, 0u), F_NAN);
    /*
     * The square root of a negative. x86's answer is the *real
     * indefinite* 0xFFC00000, which differs from what the guests want in
     * the sign bit alone -- one bit, and the only operation here where
     * the wrong answer is still a canonical-looking NaN.
     */
    CHECK_EQ(fp_run(EMU_IR_FSQRT, 0u, F_NEG1, 0u), F_NAN);

    /* And an ordinary result is not disturbed by the check. */
    CHECK_EQ(fp_run(EMU_IR_FADD, 0u, F_ONE, F_ONE), F_TWO);
}

/*
 * NaN boxing, EMU_IR_FP_BOX.
 *
 * Only meaningful because fake_cpu_t's file is 64 bits wide. The awkward
 * input is a register whose upper half is *not* all ones: reading it as
 * a single must give the canonical NaN rather than the bits that are
 * there, and nothing about the instruction doing the read looks wrong if
 * it does not -- the failure lands on whatever consumes the value.
 */
static void test_lower_fp_box(void)
{
    fake_cpu_t cpu;

    /* A boxed register reads as its low half. */
    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = F_BOXED(F_TWO);
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, EMU_IR_FP_BOX,
                                       EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 1u, 0u);
        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, EMU_IR_FP_BOX, a, EMU_IR_NO_TEMP,
                          3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    /* The write boxes too, so the whole 64 bits are checked. */
    CHECK_EQ64(cpu.f[3], F_BOXED(F_TWO));

    /* An unboxed one reads as the canonical NaN, whatever it holds. */
    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = UINT64_C(0x3FF0000000000000); /* 1.0 as a double */
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, EMU_IR_FP_BOX,
                                       EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 1u, 0u);
        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, EMU_IR_FP_BOX, a, EMU_IR_NO_TEMP,
                          3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ64(cpu.f[3], F_BOXED(F_NAN));

    /*
     * Without the flag the same register reads raw, which is what FSW
     * and FMV.X.W need and is the reason this is per-instruction rather
     * than a property of the register file.
     */
    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = UINT64_C(0x3FF0000000000000);
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        emu_ir_put(&g_b, 3u, a);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.r[3], 0u); /* the low half, raw */

    /*
     * An unboxed *operand* reaching the arithmetic gives a canonical NaN
     * result, which is the case that made 87 of 378 architecture tests
     * fail when the box was dropped. Two boxed operands multiply
     * normally; one unboxed poisons the result.
     */
    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = F_BOXED(F_TWO);
    cpu.f[2] = (uint64_t)F_TWO; /* no box */
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, EMU_IR_FP_BOX,
                                       EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t b = emu_ir_emit(&g_b, EMU_IR_FGET, EMU_IR_FP_BOX,
                                       EMU_IR_NO_TEMP, EMU_IR_NO_TEMP, 2u, 0u);
        const uint16_t r = emu_ir_emit(&g_b, EMU_IR_FMUL, 0u, a, b, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, EMU_IR_FP_BOX, r, EMU_IR_NO_TEMP,
                          3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ64(cpu.f[3], F_BOXED(F_NAN));
}

static void test_lower_fp(void)
{
    CHECK_EQ(fp_run(EMU_IR_FADD, 0u, F_ONE, F_ONE), F_TWO);
    CHECK_EQ(fp_run(EMU_IR_FSUB, 0u, F_TWO, F_ONE), F_ONE);
    CHECK_EQ(fp_run(EMU_IR_FMUL, 0u, F_TWO, F_TWO), 0x40800000u);
    CHECK_EQ(fp_run(EMU_IR_FDIV, 0u, F_TWO, F_ONE), F_TWO);
    CHECK_EQ(fp_run(EMU_IR_FSQRT, 0u, 0x40800000u, 0u), F_TWO); /* 4 -> 2 */

    /* Bit manipulation, so a NaN must pass through unquietened. */
    CHECK_EQ(fp_run(EMU_IR_FSGNJ, EMU_IR_FSGNJ_J, F_ONE, F_NEG1), F_NEG1);
    CHECK_EQ(fp_run(EMU_IR_FSGNJ, EMU_IR_FSGNJ_N, F_ONE, F_NEG1), F_ONE);
    CHECK_EQ(fp_run(EMU_IR_FSGNJ, EMU_IR_FSGNJ_X, F_NEG1, F_NEG1), F_ONE);
    CHECK_EQ(fp_run(EMU_IR_FSGNJ, EMU_IR_FSGNJ_J, F_NAN, F_NEG1),
             F_NAN | 0x80000000u);

    /*
     * Unordered is false for all three. Equality is the one that cannot
     * come from the operand-order trick, because a NaN sets ZF -- so
     * `sete` alone answers true, and only the parity flag says otherwise.
     */
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_EQ, F_ONE, F_ONE), 1u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_EQ, F_ONE, F_TWO), 0u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_EQ, F_NAN, F_NAN), 0u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_EQ, F_NAN, F_ONE), 0u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_LT, F_NEG1, F_ONE), 1u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_LT, F_ONE, F_NEG1), 0u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_LT, F_NAN, F_ONE), 0u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_LE, F_ONE, F_ONE), 1u);
    CHECK_EQ(fp_run(EMU_IR_FCMP, EMU_IR_C_LE, F_ONE, F_NAN), 0u);

    /*
     * The conversion fixup. x86 reports NaN, both infinities and every
     * out-of-range value as the one "integer indefinite" 0x80000000, and
     * the guests want the maximum for all of those except a large
     * negative -- so all four inputs below have to be separated by
     * re-examining the operand, and a lowering that trusted the
     * conversion gives 0x80000000 for three of them.
     */
    CHECK_EQ(fp_run(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, F_NAN, 0u), 0x7FFFFFFFu);
    CHECK_EQ(fp_run(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, F_PINF, 0u), 0x7FFFFFFFu);
    CHECK_EQ(fp_run(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, F_PINF | 0x80000000u, 0u),
             0x80000000u);
    CHECK_EQ(fp_run(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, 0x40200000u, 0u), 2u);
    CHECK_EQ(fp_run(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RTZ, 0xC0200000u, 0u),
             0xFFFFFFFEu); /* -2.5 -> -2 */
    /* The MXCSR the block sets is round-to-nearest, ties to even. */
    CHECK_EQ(fp_run(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RNE, 0x40200000u, 0u), 2u);
    CHECK_EQ(fp_run(EMU_IR_FCVT_TO_I, EMU_IR_FRM_RNE, 0x40600000u, 0u), 4u);

    CHECK_EQ(fp_run(EMU_IR_FCVT_FROM_I, 0u, 0xFFFFFFFFu, 0u), F_NEG1);
    CHECK_EQ(fp_run(EMU_IR_FCVT_FROM_I, 0u, 2u, 0u), F_TWO);

    /* What this backend declines, it must decline consistently. */
    CHECK(!emu_ir_can_lower(EMU_IR_FMIN, 0u));
    CHECK(!emu_ir_can_lower(EMU_IR_FCLASS, 0u));
    CHECK(!emu_ir_can_lower(EMU_IR_FADD, EMU_IR_FRM_RMM));
    CHECK(!emu_ir_can_lower(EMU_IR_FCVT_TO_I,
                            EMU_IR_FRM_RTZ | EMU_IR_F_UNSIGNED));
    CHECK(emu_ir_can_lower(EMU_IR_FADD, EMU_IR_FRM_RNE));
}

/*
 * The flags a block accumulated reach the frontend once, at the exit --
 * and the sticky bits are *cleared* on entry, which is the half that a
 * test running one block cannot see. Two blocks are run: the first
 * raises inexact, the second raises nothing, and the second must report
 * nothing.
 */
static void test_lower_fp_flags(void)
{
    fake_cpu_t cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = F_ONE;
    cpu.f[2] = 0x40400000u; /* 3.0; 1/3 is inexact */

    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t b = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 2u, 0u);
        const uint16_t r = emu_ir_emit(&g_b, EMU_IR_FDIV, 0u, a, b, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, 0u, r, EMU_IR_NO_TEMP, 3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK((cpu.fe & EMU_IR_FE_INEXACT) != 0u);
    CHECK((cpu.fe & EMU_IR_FE_INVALID) == 0u);

    /* Divide by zero, in its own block, reports itself. */
    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = F_ONE;
    cpu.f[2] = 0u;
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t b = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 2u, 0u);
        const uint16_t r = emu_ir_emit(&g_b, EMU_IR_FDIV, 0u, a, b, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, 0u, r, EMU_IR_NO_TEMP, 3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK((cpu.fe & EMU_IR_FE_DIVBYZERO) != 0u);

    /*
     * And a block that raises nothing reports nothing, which only holds
     * because the prologue clears MXCSR's sticky bits. Without that it
     * would inherit whatever the two blocks above left.
     */
    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = F_ONE;
    cpu.f[2] = F_ONE;
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t b = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 2u, 0u);
        const uint16_t r = emu_ir_emit(&g_b, EMU_IR_FADD, 0u, a, b, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, 0u, r, EMU_IR_NO_TEMP, 3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(cpu.f[3], F_TWO);
    CHECK_EQ(cpu.fe, 0u);
}

/*
 * Which FP blocks may chain.
 *
 * A block with FP arithmetic hands its flags over in the tail, so every
 * exit must pass through it and the block may not chain. A block that
 * only moves floats owes the tail nothing: FGET and FPUT are register
 * moves, and RV32 marks FS Dirty inside the block (`fput` in rv_ir.c).
 * Before it did, a zero-flag fp_flags call in the tail was that mark,
 * and these blocks could not chain -- 2.09% of Whetstone's host
 * instructions under this backend. The calls are counted because a
 * zero-flag call leaves `fe` as it found it.
 */
static void test_lower_fp_move_chains(void)
{
    fake_cpu_t cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = F_ONE;
    g_fake_fp_flag_calls = 0u;
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, 0u, a, EMU_IR_NO_TEMP, 3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ64(cpu.f[3], F_ONE);
    CHECK(emu_jit_layout.chainable);
    CHECK_EQ(g_fake_fp_flag_calls, 0u);

    /* The same move after an add: the tail is owed, and runs once. */
    memset(&cpu, 0, sizeof(cpu));
    cpu.f[1] = F_ONE;
    g_fake_fp_flag_calls = 0u;
    emu_ir_reset(&g_b);
    {
        const uint16_t a = emu_ir_emit(&g_b, EMU_IR_FGET, 0u, EMU_IR_NO_TEMP,
                                       EMU_IR_NO_TEMP, 1u, 0u);
        const uint16_t r = emu_ir_emit(&g_b, EMU_IR_FADD, 0u, a, a, 0u, 0u);

        (void)emu_ir_emit(&g_b, EMU_IR_FPUT, 0u, r, EMU_IR_NO_TEMP, 3u, 0u);
    }
    if (!lower_and_run(&cpu)) {
        CHECK(false);
        return;
    }
    CHECK_EQ64(cpu.f[3], F_TWO);
    CHECK(!emu_jit_layout.chainable);
    CHECK_EQ(g_fake_fp_flag_calls, 1u);
}
#endif /* EMU_HOST_JIT_X86_64 */

/*
 * The third operand has to reach every pass that walks operands.
 *
 * EMU_IR_FMA is the only instruction that reads three temps, so a pass
 * that forgets `c` is correct on every block without an FMA and wrong on
 * the ones that have one -- and "wrong" here is not a declined block. A
 * missed use count lets the register allocator reuse a register that is
 * still being read, which is a wrong answer with no diagnostic.
 *
 * Three things are checked, one per pass that could drop it:
 *
 *   the use counter    c's definition must show a reader
 *   the dead-code pass c's definition must survive
 *   copy forwarding    a GET forwarded into c must be rewritten
 */
static void test_fma_third_operand(void)
{
    emu_ir_reset(&g_b);

    const uint16_t x = emu_ir_get(&g_b, 1u);
    const uint16_t y = emu_ir_get(&g_b, 2u);

    /* The addend is produced by an instruction of its own, so that the
     * dead-code pass has something to delete if it does not see the
     * read. */
    const uint16_t addend = emu_ir_alu(&g_b, EMU_IR_ADD, x, y);
    const uint16_t r = emu_ir_emit3(&g_b, EMU_IR_FMA, 0u, x, y, addend);

    emu_ir_put(&g_b, 3u, r);

    emu_ir_opt_stats_t st;
    emu_ir_optimise(&g_b, &g_fake_target, EMU_IR_F_ALL, &st);

    bool addend_alive = false;
    uint32_t addend_uses = 0u;
    bool fma_reads_addend = false;

    for (uint32_t i = 0; i < g_b.count; i++) {
        const emu_ir_insn_t *const in = &g_b.insn[i];

        if (in->dead) {
            continue;
        }
        if (in->dst == addend) {
            addend_alive = true;
            addend_uses = in->uses;
        }
        if (in->op == (uint8_t)EMU_IR_FMA && in->c == addend) {
            fma_reads_addend = true;
        }
    }

    /* Survived the dead-code sweep: something was seen to read it. */
    CHECK(addend_alive);
    /* Counted: exactly the FMA reads it. */
    CHECK_EQ(addend_uses, 1u);
    /* And the FMA still names it after every rewrite. */
    CHECK(fma_reads_addend);
}

/*
 * The IR interpreter must decline FMA rather than approximate it.
 *
 * It cannot call fmaf(), and `a * b + c` rounds twice -- so an
 * interpreter that computed it would disagree with a correct native
 * lowering in the last bit, and the differential harness would report
 * the *backend* as broken. Declining is the same answer FSQRT gives, for
 * the same reason.
 */
static void test_fma_interp_declines(void)
{
    CHECK_EQ(fp_eval(EMU_IR_FMA, 0u, F_ONE, F_ONE), 0xDEADBEEFu);
}

/*
 * The peripheral window, built from a bus laid out as the F746's is:
 * one contiguous run of identity-mapped passthrough spans, three of them
 * read-only. Its regions are never accessed here -- they name the board's
 * real peripheral addresses -- only described.
 */
static uint8_t g_pt_ram[64];
static uint32_t g_pt_target[4];

static void pt_f746(emu_bus_t *bus)
{
    static const struct {
        uint32_t base, size;
        uint8_t perm;
    } k[] = {
        {0x40000000u, 0x00007000u, EMU_PERM_RW},
        {0x40007000u, 0x00000400u, EMU_PERM_R},
        {0x40007400u, 0x0001C400u, EMU_PERM_RW},
        {0x40023800u, 0x00000010u, EMU_PERM_R},
        {0x40023810u, 0x000003F0u, EMU_PERM_RW},
        {0x40023C00u, 0x00000400u, EMU_PERM_R},
        {0x40024000u, 0x1FFDC000u, EMU_PERM_RW},
    };

    emu_bus_init(bus);
    CHECK(emu_bus_add_ram(bus, "ram", 0x80000000u, g_pt_ram,
                          sizeof(g_pt_ram)));
    /* Out of order on purpose: the run is found by address. */
    for (unsigned i = sizeof(k) / sizeof(k[0]); i-- > 0;) {
        CHECK(emu_bus_add_passthru(bus, "p", k[i].base, k[i].size,
                                   (uintptr_t)k[i].base, k[i].perm, EMU_WANY));
    }
}

static void test_pt_window_from_bus(void)
{
    emu_bus_t bus;
    emu_ir_ptwin_t w;

    pt_f746(&bus);
    CHECK(emu_ir_pt_window(&bus, &w));
    CHECK_EQ(w.base, 0x40000000u);
    CHECK_EQ(w.size, 0x20000000u);
    CHECK_EQ(w.nholes, 3u);
    CHECK_EQ(w.hole[0].off, 0x7000u);
    CHECK_EQ(w.hole[0].len, 0x400u);
    CHECK_EQ(w.hole[1].off, 0x23800u);
    CHECK_EQ(w.hole[1].len, 0x10u);
    CHECK_EQ(w.hole[2].off, 0x23C00u);
    CHECK_EQ(w.hole[2].len, 0x400u);

    /* A gap ends a run: the longer of the two, not both. */
    emu_bus_init(&bus);
    CHECK(emu_bus_add_passthru(&bus, "a", 0x40000000u, 0x1000u, 0x40000000u,
                               EMU_PERM_RW, EMU_WANY));
    CHECK(emu_bus_add_passthru(&bus, "b", 0x40002000u, 0x3000u, 0x40002000u,
                               EMU_PERM_RW, EMU_WANY));
    CHECK(emu_ir_pt_window(&bus, &w));
    CHECK_EQ(w.base, 0x40002000u);
    CHECK_EQ(w.size, 0x3000u);

    /* ...and filling the gap is seen at once: the cache is keyed on the
     * table, not on the bus pointer alone. */
    CHECK(emu_bus_add_passthru(&bus, "gap", 0x40001000u, 0x1000u, 0x40001000u,
                               EMU_PERM_RW, EMU_WANY));
    CHECK(emu_ir_pt_window(&bus, &w));
    CHECK_EQ(w.base, 0x40000000u);
    CHECK_EQ(w.size, 0x5000u);

    /* Not identity-mapped -- a host simulating a window -- is not one. */
    emu_bus_init(&bus);
    CHECK(emu_bus_add_passthru(&bus, "sim", 0x40000000u, sizeof(g_pt_target),
                               (uintptr_t)g_pt_target, EMU_PERM_RW, EMU_WANY));
    CHECK(!emu_ir_pt_window(&bus, &w));

    /* A width restriction is something an inlined access cannot honour. */
    emu_bus_init(&bus);
    CHECK(emu_bus_add_passthru(&bus, "w32", 0x40000000u, 0x1000u, 0x40000000u,
                               EMU_PERM_RW, EMU_W32));
    CHECK(!emu_ir_pt_window(&bus, &w));

    /* More holes than the window holds: the run stops before the fifth. */
    emu_bus_init(&bus);
    for (uint32_t i = 0; i < 6u; i++) {
        CHECK(emu_bus_add_passthru(&bus, "ro", 0x40000000u + i * 0x100u, 0x100u,
                                   0x40000000u + i * 0x100u,
                                   (i == 0u) ? EMU_PERM_RW : EMU_PERM_R,
                                   EMU_WANY));
    }
    CHECK(emu_ir_pt_window(&bus, &w));
    CHECK_EQ(w.nholes, EMU_IR_PT_HOLES);
    CHECK_EQ(w.size, 0x100u * (1u + EMU_IR_PT_HOLES));

    /*
     * And the bus counts what it serves through the window, which is
     * what arms a translator to inline it -- through a simulated target,
     * since the identity regions above name real hardware.
     */
    emu_bus_init(&bus);
    CHECK(emu_bus_add_passthru(&bus, "sim", 0x40000000u, sizeof(g_pt_target),
                               (uintptr_t)g_pt_target, EMU_PERM_RW, EMU_WANY));
    {
        uint32_t v = 0u;

        CHECK_EQ(bus.pt_accesses, 0u);
        CHECK_EQ(emu_bus_write(&bus, 0x40000004u, 4u, 0x55u), EMU_FAULT_NONE);
        CHECK_EQ(emu_bus_read(&bus, 0x40000004u, 4u, &v), EMU_FAULT_NONE);
        CHECK_EQ(v, 0x55u);
        CHECK_EQ(bus.pt_accesses, 2u);
    }
}

void test_ir(void)
{
    test_fma_third_operand();
    test_fma_interp_declines();
    test_dead_flags_removed();
    test_flags_kept_when_read();
    test_cond_forwarded();
    test_cond_forwarded_add();
    test_cond_not_forwarded();
    test_branch_on_setcc_folded();
    test_swap_undone_folded();
    test_loop_shape();
    test_loop_shape_bytes();
#if defined(EMU_IR_LOOP_SHAPE) && EMU_IR_LOOP_SHAPE
    test_kernel_table_full();
    test_kernel_sticky_q();
#endif
    test_flags_live_out();
    test_redundant_get_elided();
    test_dead_put_removed();
    test_put_kept_across_helper();
    test_put_kept_across_faulting_load();
    test_dead_setpc_removed();
    test_tail_setpc_becomes_an_exit();
    test_setpc_kept_before_each_observer();
    test_retire_merged_between_observers();
    test_pt_window_from_bus();
    test_retire_not_merged_across_an_observer();
    test_setpc_dead_before_exit();
    test_setpc_across_conditional_exit();
    test_setpc_kept_when_a_register_reads_it();
    test_pc_register_not_forwarded_across_setpc();
    test_setpc_untouched_without_a_target();
    test_get_not_elided_across_helper();
    test_dead_values();
    test_unread_load_is_kept();
    test_unread_fp_keeps_its_flags();
    test_every_op_is_named();
    test_only_pure_ops_are_removable();
    test_flagless_frontend();
    test_use_counts();
    test_overflow_not_optimised();
    test_fp_semantics();
    test_fp_box_reference();
#if defined(EMU_HOST_JIT_X86_64)
    test_lower_add();
    test_lower_cmp3();
    test_unkept_counted();
    test_lower_crypto_ops();
#if EMU_IR_VECTOR
    test_lower_vop();
    test_lower_vopm();
    test_lower_vred();
    test_lower_vcmp();
    test_lower_vmask();
    test_lower_vfn();
    test_lower_vscalar();
    test_lower_vmems();
    test_lower_vmem();
    test_vf_ref_conversions();
    test_vf_ref_arith();
    test_lower_vfop();
    test_lower_vfred();
    test_lower_vfcmp();
#endif
    test_lower_zero_register();
    test_lower_more_exits_than_the_table();
    test_zero_register_write_then_read();
    test_zero_register_not_forwarded();
    test_lower_bit_ops();
    test_lower_swap_chains();
    test_lower_mac();
    test_lower_bit_counts();
    test_lower_dsp_ops();
    test_lower_flags();
    test_lower_flags_all_four();
    test_lower_flags_sign_not_less_than();
    test_interp_matches_jit();
    test_encode_rex();
    test_lower_fp();
    test_lower_fp_nan_canonical();
    test_lower_fp_box();
    test_lower_fp_flags();
    test_lower_fp_move_chains();
    test_lower_memory();
    test_lower_memory_trap();
    test_lower_predicated_memory();
    test_lower_dtlb_probe();
    test_lower_dtlb_past_page();
    test_lower_span();
    test_lower_rom_window();
    test_sink_places();
    test_sink_flag_word();
    test_lower_sunk();
    test_lower_flag_layouts();
    test_lower_load_ways();
    test_lower_bitop_memory();
    test_lower_bitop_tst();
#endif
}
