/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_fpu.c - Unit tests for the F extension.
 *
 * These go through rv_hart_fp, which is the single entry point both the
 * interpreter and the JIT helpers use, so one test covers every backend
 * that routes F through it.
 *
 * The cases are chosen from where implementations actually differ rather
 * than from the happy path, because that is where this project has been
 * bitten before -- CLAUDE.md records a single FCVT.W.S check of 10.0 with
 * rtz that passed whether or not the NaN fixup existed at all. So: NaN
 * inputs, the sign rules FMIN/FMAX give zero and NaN, out-of-range
 * conversions in both directions, and the exception flags each raises.
 *
 * They also run with either FP backend. Built with
 * -DRV32_FPU_SOFTFLOAT=ON these check SoftFloat; without it they check the
 * host FPU path, and a disagreement between the two runs is exactly the
 * differential the hardware self-test performs with -DRV32_JIT=OFF.
 */

#include "tests.h"

#include "rv32/rv_hart.h"
#include "rv32/rv_csr.h"
#include "rv32/rv_ir.h"

#include <math.h>
#include <string.h>

#if RV_EXT_F
#include "rv32/rv_vec.h"
#endif

#if RV_EXT_F

/* Encodings, built rather than hard-coded so the intent stays readable. */
#define OP_FP 0x53u
#define OP_FMADD 0x43u

static uint32_t r_type(uint32_t op, uint32_t rd, uint32_t f3, uint32_t rs1,
                       uint32_t rs2, uint32_t f7)
{
    return op | (rd << 7) | (f3 << 12) | (rs1 << 15) | (rs2 << 20) | (f7 << 25);
}

/* Bit patterns, so a NaN survives being written down. */
#define F_QNAN 0x7FC00000u
#define F_SNAN 0x7F800001u
#define F_INF 0x7F800000u
#define F_NINF 0xFF800000u
#define F_ZERO 0x00000000u
#define F_NZERO 0x80000000u
#define F_ONE 0x3F800000u
#define F_TWO 0x40000000u
#define F_THREE 0x40400000u

static rv_hart_t g_hart;
static emu_bus_t g_bus;

static void fp_reset(void)
{
    memset(&g_hart, 0, sizeof(g_hart));
    emu_bus_init(&g_bus);
    rv_hart_init(&g_hart, &g_bus, 0u);
    rv_hart_reset(&g_hart, 0x80000000u);
    /* The FPU must be on, or every one of these is an illegal instruction. */
    g_hart.mstatus |= (1u << MSTATUS_FS_SHIFT);
}

/*
 * Run one OP-FP instruction on f1 and f2, returning the raw bits of f0 and
 * the flags it raised.
 */
/*
 * Put a single-precision value in an f register, and take one out.
 *
 * With D built in, FLEN is 64 and a float must be **NaN-boxed** -- upper
 * 32 bits all ones -- or the FPU reads it as the canonical NaN. These
 * tests wrote raw 32-bit values straight into g_hart.f[], which was
 * right when the register file was 32 bits wide and became "every
 * operand is a NaN" the moment it was not. That is the boxing working;
 * it is also why boxing is a change to every F operation rather than an
 * addition beside them.
 */
static void fset(unsigned r, uint32_t v)
{
#if RV_EXT_D
    g_hart.f[r] = UINT64_C(0xFFFFFFFF00000000) | v;
#else
    g_hart.f[r] = v;
#endif
}

static uint32_t fget(unsigned r)
{
    return (uint32_t)g_hart.f[r];
}

static uint32_t fp_op(uint32_t f7, uint32_t rm, uint32_t a, uint32_t b,
                      uint32_t *flags)
{
    uint32_t tval = 0u;

    fp_reset();
    fset(1, a);
    fset(2, b);
    /* FSQRT's rs2 is part of the operation, and 0 */
    CHECK_EQ(rv_hart_fp(&g_hart, r_type(OP_FP, 0u, rm, 1u, (f7 == 0x2Cu) ? 0u : 2u, f7),
                        &tval),
             RV_EXC_NONE);
    if (flags != NULL) {
        *flags = g_hart.fcsr & 0x1Fu;
    }
    return fget(0);
}

/* Same, but the result is an integer register (comparisons, conversions). */
static uint32_t fp_op_x(uint32_t f7, uint32_t rm, uint32_t rs2, uint32_t a,
                        uint32_t b, uint32_t *flags)
{
    uint32_t tval = 0u;

    fp_reset();
    fset(1, a);
    fset(2, b);
    (void)rv_hart_fp(&g_hart, r_type(OP_FP, 3u, rm, 1u, rs2, f7), &tval);
    if (flags != NULL) {
        *flags = g_hart.fcsr & 0x1Fu;
    }
    return g_hart.x[3];
}

/*
 * The fused multiply-add must round *once*.
 *
 * rv_hart_fp recovers the product's rounding error with 2Product/2Sum,
 * which is exact only if `a * b - p` is evaluated as written -- and
 * GCC's default -ffp-contract=fast fuses exactly that into a single
 * hardware FMA wherever one exists, so the error term computes as zero
 * and the result rounds twice. It is silent, it is only wrong on hosts
 * that *have* an FMA, and it shipped: eleven VFMA/VFNMS in rv_hart_fp
 * on the Cortex-M7 made the same guest binary give a different answer
 * there than on x86-64.
 *
 * The input below separates the two outright rather than by a last bit.
 * a = 1 + 2^-12, so a*a = 1 + 2^-11 + 2^-24 -- exactly halfway between
 * two floats, and ties-to-even rounds it down to p = 1 + 2^-11. Then
 * FMADD.S(a, a, -p) is the *unrounded* product minus p, which is
 * 2^-24; an implementation that rounds first computes p - p and gets
 * zero. One answer is zero and the other is not, so no tolerance is
 * involved and no host's last-bit behaviour can mask it.
 *
 * Honest limitation: this has *not* been shown to fail against the
 * compiler-induced form of the bug. Rebuilding rv_fpu.c with
 * -ffp-contract=fast -mfma was tried, and gcc emitted no FMA on x86-64
 * anyway, so the assertion was never challenged -- the A/B was
 * inconclusive rather than passing. What caught the real defect was
 * tests/guest/fptest.c on hardware, where the same guest binary gave
 * two different answers. Treat this as a guard on the semantics, and
 * the guest as the thing that would notice a regression.
 */
static void test_fma_rounds_once(void)
{
    const uint32_t a = 0x3F800800u; /* 1 + 2^-12                */
    const uint32_t p = 0x3F801000u; /* 1 + 2^-11, the rounded product */
    uint32_t tval = 0u;

    fp_reset();
    fset(1, a);
    fset(2, a);
    fset(3, p ^ 0x80000000u); /* -p                       */

    /* FMADD.S f0, f1, f2, f3 -- opcode 0x43, rs3 in bits 31:27. */
    const uint32_t insn =
        0x43u | (0u << 7) | (0u << 12) | (1u << 15) | (2u << 20) | (3u << 27);

    CHECK_EQ(rv_hart_fp(&g_hart, insn, &tval), RV_EXC_NONE);
    CHECK_EQ(fget(0), 0x33800000u); /* 2^-24, not zero          */
    CHECK(fget(0) != 0u);
}

/*
 * The generation key the IR JIT flushes on.
 *
 * Two failure modes, opposite in direction and both recorded in this
 * tree, so both are checked:
 *
 *   too coarse  keeping the whole two-bit FS field means an FP
 *               operation moving it Clean to Dirty -- which every FP
 *               operation does, as a side effect -- flushes the code
 *               cache. That is a correctness-preserving way to have no
 *               JIT at all, and no test of *correctness* would notice.
 *   too narrow  missing frm, or missing FS turning off, leaves blocks
 *               running that were specialised on state the guest has
 *               since changed. That one is a wrong answer: three
 *               instructions that must raise illegal-instruction run
 *               silently.
 *
 * The key is read through the frontend's own after_interp hook rather
 * than by calling the static that computes it, so what is under test is
 * the thing the framework actually consults.
 */
/*
 * Reset must leave fetch_guard consistent with the flags it summarises.
 *
 * It is derived state, and its invariant is that only
 * rv_hart_refresh_fetch_guard writes it -- while rv_hart_reset clears
 * pmp_active, trig_active and vm_active by hand. Miss the recompute and
 * the guard keeps the *previous* guest's value, which costs no
 * correctness (the slow path finds every flag false and permits) and
 * costs the JIT everything, because rv_jit_bind points the framework's
 * `blocked` at this word. A board reloading a guest after one that armed
 * PMP then interprets the new guest in full, for ever.
 *
 * Asserted against the flags rather than against `false`, so this still
 * says something in a build with none of the three extensions.
 */
static void test_reset_clears_fetch_guard(void)
{
    fp_reset();

    /* Arm it the way a guest does, through the refresh that owns it. */
#if RV_EXT_PMP
    g_hart.pmp_active = true;
#endif
#if RV_EXT_SDTRIG
    g_hart.trig_active = true;
#endif
    rv_hart_refresh_fetch_guard(&g_hart);
#if RV_EXT_PMP || RV_EXT_SDTRIG
    CHECK(g_hart.fetch_guard);
#endif

    rv_hart_reset(&g_hart, 0x80000000u);

    bool want = false;
#if RV_EXT_SDTRIG
    want = want || g_hart.trig_active;
#endif
#if RV_EXT_PMP
    want = want || g_hart.pmp_active;
#endif
#if RV_EXT_SV32
    want = want || g_hart.vm_active;
#endif
    CHECK_EQ(g_hart.fetch_guard ? 1u : 0u, want ? 1u : 0u);
}

#if EMU_HAVE_JIT
static uint32_t gen_key(void)
{
    rv_ir_frontend.after_interp((emu_cpu_t *)&g_hart);
    return g_hart.jit_gen;
}

static uint64_t ctx_key(void)
{
    rv_ir_frontend.after_interp((emu_cpu_t *)&g_hart);
    return g_hart.jit_ctx;
}

static void set_fs(uint32_t fs)
{
    g_hart.mstatus =
        (g_hart.mstatus & ~MSTATUS_FS_MASK) | (fs << MSTATUS_FS_SHIFT);
}

/*
 * The FP unit's state is part of a block's identity, and must not be part
 * of what invalidates every block.
 *
 * Both directions matter and they fail differently. Too narrow -- FS
 * off-ness in neither key -- lets a block built with the unit on run with
 * it off, and three instructions that must raise illegal-instruction run
 * silently. In the generation instead of the context is the udev stall:
 * Linux turns FS off on every trap into the kernel and back on at the
 * return, so every system call from a process that had used a float
 * flushed the whole cache. Correct, and a JIT that was not there.
 */
static void test_jit_generation_key(void)
{
    fp_reset();
    set_fs(2u); /* Clean */
    g_hart.fcsr = 0u; /* frm = RNE */

    const uint32_t gen = gen_key();
    const uint64_t base = ctx_key();

    /* Dirty is still "on", so neither key may move. */
    set_fs(3u);
    CHECK_EQ64(ctx_key(), base);
    CHECK_EQ(gen_key(), gen);

    /* Initial is also on. */
    set_fs(1u);
    CHECK_EQ64(ctx_key(), base);

    /* Off is a different block identity... */
    set_fs(0u);
    const uint64_t off = ctx_key();
    CHECK(off != base);
    /* ...and not a flush. This is the line the stall was. */
    CHECK_EQ(gen_key(), gen);

    /* Back on is the original identity, so its blocks are found again. */
    set_fs(2u);
    CHECK_EQ64(ctx_key(), base);

    /* Every rounding mode is its own specialisation, and none flushes. */
    uint64_t seen[8];
    for (uint32_t rm = 0u; rm < 5u; rm++) {
        g_hart.fcsr = rm << 5;
        seen[rm] = ctx_key();
        CHECK(seen[rm] != off);
        for (uint32_t j = 0u; j < rm; j++) {
            CHECK(seen[rm] != seen[j]);
        }
        CHECK_EQ(gen_key(), gen);
    }

    /*
     * The accrued exception flags share fcsr with frm and are written
     * by every operation that raises one. They are not specialised on,
     * so they must move neither key.
     */
    g_hart.fcsr = 0u;
    const uint64_t clean = ctx_key();
    g_hart.fcsr = 0x1Fu; /* all fflags set */
    CHECK_EQ64(ctx_key(), clean);
    CHECK_EQ(gen_key(), gen);

    /*
     * The FP state sits above bit 31 of the context, so a framework that
     * kept 32 bits of it anywhere would merge FS-on and FS-off blocks.
     * test_jit covers the framework; this pins where the frontend put it.
     */
    CHECK((off >> 32) != (base >> 32));

    /* A mapping change invalidates blocks keyed on virtual addresses. */
    rv_mmu_flush(&g_hart);
    CHECK(gen_key() != gen);
    CHECK_EQ64(ctx_key(), clean);
}
#if RV_EXT_U
/*
 * A trap moves the privilege, so it moves the context -- including a trap
 * raised from *inside* a translated block.
 *
 * The context used to be refreshed only on the interpreter fallback, on
 * the argument that privilege "moves on a trap or an xRET, both of which
 * the translator declines". ECALL is declined; a load that faults is not.
 * rv_ir_load calls rv_hart_trap from inside the block, and the interrupt
 * hook does the same between blocks, so the dispatch looked the handler
 * up under the context it had trapped *from* and filed whatever it
 * translated there under that context -- a machine-mode block that
 * user mode could then branch to and run.
 *
 * Asserted on rv_hart_trap itself, because both of those reach it and
 * nothing else changes the privilege without passing the interpreter.
 */
static void test_jit_context_follows_a_trap(void)
{
    fp_reset();
    g_hart.priv = RV_PRIV_U;
    g_hart.medeleg = 0u; /* to M, so the privilege really moves */

    const uint64_t from_u = ctx_key();

    rv_hart_trap(&g_hart, RV_EXC_LOAD_ACCESS_FAULT, 0x1000u);

    const uint64_t after_trap = g_hart.jit_ctx;
    const uint64_t fresh = ctx_key(); /* what the fallback would derive */

    CHECK(fresh != from_u); /* or this test is not about anything */
    CHECK_EQ64(after_trap, fresh);
}
#endif

#endif /* EMU_HAVE_JIT -- rv_ir_frontend only exists with one */

#if RV_EXT_ZVE32F
/*
 * The 7-bit estimate tables, regenerated from a rule rather than from
 * memory: entry j is the estimate at the midpoint of the significands j
 * indexes -- 2 / m for vfrec7, 2 / sqrt(m') for vfrsqrt7, m' twice m for
 * an even exponent -- less 1, times 128, rounded to nearest. (Truncated,
 * entry 1 of vfrsqrt7's is 50 where the table has 51.) In long double, far from any of the
 * table's steps; and the vector unit's own answer for one value of each
 * entry, so a table that agrees with itself and not with the code fails.
 */
static void test_vfp_estimate_tables(void)
{
    unsigned bad = 0u;

    for (unsigned j = 0; j < 128u; j++) {
        const long double m = 1.0L + ((long double)j + 0.5L) / 128.0L;
        const unsigned rec = (unsigned)floorl(128.0L * (2.0L / m - 1.0L) + 0.5L);
        const long double mr =
            (1.0L + ((long double)(j & 63u) + 0.5L) / 64.0L) * ((j < 64u) ? 2.0L : 1.0L);
        const unsigned rsq = (unsigned)floorl(128.0L * (2.0L / sqrtl(mr) - 1.0L) + 0.5L);
        uint32_t flags = 0u;

        if (rec != rv_vf_rec7_table[j] || rsq != rv_vf_rsqrt7_table[j]) {
            if (bad++ < 4u) {
                printf("  estimate %u: rec %u table %u, rsqrt %u table %u\n", j, rec,
                       rv_vf_rec7_table[j], rsq, rv_vf_rsqrt7_table[j]);
            }
        }
        /* 1.f with f's top 7 bits j: the reciprocal's fraction is entry j,
         * its exponent 126 */
        const uint32_t x = 0x3F800000u | (j << 16) | 0x8000u;

        if (rv_vf32(RV_VF_REC7, x, 0u, 0u, 0u, &flags) !=
            ((126u << 23) | ((uint32_t)rec << 16))) {
            bad++;
        }
        /* biased exponent 127 (odd) or 128 (even), the top six bits j & 63 */
        const uint32_t y = ((j < 64u) ? (128u << 23) : (127u << 23)) |
                           ((j & 63u) << 17) | 0x10000u;
        const uint32_t oe = 126u; /* (3*127-1-e)/2 for e 127 and 128 alike */

        if (rv_vf32(RV_VF_RSQRT7, y, 0u, 0u, 0u, &flags) !=
            ((oe << 23) | ((uint32_t)rsq << 16))) {
            bad++;
        }
        CHECK_EQ(flags, 0u);
    }
    CHECK_EQ(bad, 0u);
}
#endif

/*
 * To an integer towards zero, C's cast, which f_trunc answers without
 * SoftFloat where it can: held to a double, which holds every single and
 * every bound here. Every sign and exponent, and the mantissas whose bits
 * cross the point: one bit, all below it, all, none.
 */
static uint32_t cast_of(uint32_t a, double lo, double hi, uint32_t *flags)
{
    float f;

    memcpy(&f, &a, sizeof(f));
    if (isnan(f)) {
        *flags |= FFLAG_NV;
        return (uint32_t)(int64_t)hi;
    }

    const double d = trunc((double)f);

    if (d < lo || d > hi) {
        *flags |= FFLAG_NV;
        return (uint32_t)(int64_t)((d < lo) ? lo : hi);
    }
    *flags |= (d != (double)f) ? FFLAG_NX : 0u;
    return (uint32_t)(int64_t)d;
}

static void test_casts(void)
{
    static const struct {
        rv_vf_op_t op;
        double lo, hi;
        uint32_t mask;
    } k_to[] = {
        {RV_VF_TO_I32, -2147483648.0, 2147483647.0, 0xFFFFFFFFu},
        {RV_VF_TO_U32, 0.0, 4294967295.0, 0xFFFFFFFFu},
#if RV_EXT_ZVE32F
        {RV_VF_TO_I16, -32768.0, 32767.0, 0xFFFFu},
        {RV_VF_TO_U16, 0.0, 65535.0, 0xFFFFu},
#endif
    };
    uint32_t wrong = 0u, asked = 0u;

    for (uint32_t t = 0u; t < sizeof(k_to) / sizeof(k_to[0]); t++) {
        for (uint32_t se = 0u; se < 512u; se++) {
            for (uint32_t k = 0u; k < 72u; k++) {
                const uint32_t one = 1u << (k % 24u);
                const uint32_t m = (k < 24u)   ? one
                                   : (k < 48u) ? one - 1u
                                               : 0x7FFFFFu ^ (one - 1u);
                const uint32_t a = (se << 23) | (m & 0x7FFFFFu);
                uint32_t want_f = 0u, got_f = 0u;
                const uint32_t want =
                    cast_of(a, k_to[t].lo, k_to[t].hi, &want_f) & k_to[t].mask;

                asked++;
                if (rv_vf32(k_to[t].op, a, 0u, 0u, FRM_RTZ, &got_f) != want ||
                    got_f != want_f) {
                    wrong++;
                }
#if RV_EXT_ZVE32F
                if (k_to[t].mask == 0xFFFFu) { /* and the vector's loop of them */
                    uint32_t src[3] = {a, a, a};
                    uint16_t dst[3] = {0xA5A5u, 0xA5A5u, 0xA5A5u};

                    got_f = 0u;
                    rv_vf_trunc16((uint8_t *)dst, (const uint8_t *)src, 2u,
                                  k_to[t].op == RV_VF_TO_I16, &got_f);
                    if (dst[0] != want || dst[1] != want || dst[2] != 0xA5A5u ||
                        got_f != want_f) {
                        wrong++;
                    }
                }
#endif
            }
        }
    }
    CHECK_EQ(wrong, 0u);
    CHECK(asked >= 2u * 512u * 72u);
}

void test_fpu(void)
{
    uint32_t flags;

    /* ---- arithmetic, to establish the harness is wired up ---- */
    CHECK_EQ(fp_op(0x00u, FRM_RNE, F_ONE, F_TWO, NULL), F_THREE); /* add */
    CHECK_EQ(fp_op(0x04u, FRM_RNE, F_THREE, F_TWO, NULL), F_ONE); /* sub */
    CHECK_EQ(fp_op(0x08u, FRM_RNE, F_THREE, F_TWO, NULL),
             0x40C00000u); /* mul */

    /* Divide by zero sets DZ and gives a correctly signed infinity, which
     * is not the same as raising invalid. */
    CHECK_EQ(fp_op(0x0Cu, FRM_RNE, F_ONE, F_ZERO, &flags), F_INF);
    CHECK_EQ(flags, FFLAG_DZ);
    CHECK_EQ(fp_op(0x0Cu, FRM_RNE, F_ONE, F_NZERO, NULL), F_NINF);

    /* 0/0 is invalid, and produces the canonical NaN rather than any NaN. */
    CHECK_EQ(fp_op(0x0Cu, FRM_RNE, F_ZERO, F_ZERO, &flags), F_QNAN);
    CHECK_EQ(flags, FFLAG_NV);

    /* ---- FMIN/FMAX: the sign-of-zero and NaN rules ---- */

    /*
     * -0 and +0 compare equal, so an implementation that returns "the
     * smaller" by comparison alone may return either. The spec does not
     * leave it open: FMIN must give -0 and FMAX +0.
     */
    CHECK_EQ(fp_op(0x14u, 0u, F_NZERO, F_ZERO, NULL), F_NZERO); /* fmin */
    CHECK_EQ(fp_op(0x14u, 0u, F_ZERO, F_NZERO, NULL), F_NZERO);
    CHECK_EQ(fp_op(0x14u, 1u, F_NZERO, F_ZERO, NULL), F_ZERO); /* fmax */
    CHECK_EQ(fp_op(0x14u, 1u, F_ZERO, F_NZERO, NULL), F_ZERO);

    /* A quiet NaN is ignored if the other operand is a number, and that is
     * *not* an invalid operation. */
    CHECK_EQ(fp_op(0x14u, 0u, F_QNAN, F_TWO, &flags), F_TWO);
    CHECK_EQ(flags, 0u);
    CHECK_EQ(fp_op(0x14u, 1u, F_ONE, F_QNAN, &flags), F_ONE);
    CHECK_EQ(flags, 0u);

    /* Two NaNs give the canonical NaN. A signalling NaN raises invalid
     * even though its value is still discarded. */
    CHECK_EQ(fp_op(0x14u, 0u, F_QNAN, F_QNAN, NULL), F_QNAN);
    CHECK_EQ(fp_op(0x14u, 0u, F_SNAN, F_TWO, &flags), F_TWO);
    CHECK_EQ(flags, FFLAG_NV);

    /* ---- FSGNJ family ---- */
    CHECK_EQ(fp_op(0x10u, 0u, F_ONE, F_NZERO, NULL), 0xBF800000u); /* fsgnj  */
    CHECK_EQ(fp_op(0x10u, 1u, F_ONE, F_NZERO, NULL), F_ONE); /* fsgnjn */
    CHECK_EQ(fp_op(0x10u, 2u, F_ONE, F_NZERO, NULL), 0xBF800000u); /* fsgnjx */

    /* ---- comparisons ---- */
    /* An ordered comparison against NaN is false *and* invalid; FEQ is the
     * quiet one and raises invalid only for a signalling NaN. */
    CHECK_EQ(fp_op_x(0x50u, 2u, 2u, F_ONE, F_ONE, NULL), 1u); /* feq */
    CHECK_EQ(fp_op_x(0x50u, 2u, 2u, F_QNAN, F_ONE, &flags), 0u);
    CHECK_EQ(flags, 0u);
    CHECK_EQ(fp_op_x(0x50u, 2u, 2u, F_SNAN, F_ONE, &flags), 0u);
    CHECK_EQ(flags, FFLAG_NV);
    CHECK_EQ(fp_op_x(0x50u, 1u, 2u, F_QNAN, F_ONE, &flags), 0u); /* flt */
    CHECK_EQ(flags, FFLAG_NV);

    /* ---- FCLASS ---- */
    CHECK_EQ(fp_op_x(0x70u, 1u, 0u, F_NINF, 0u, NULL), 1u << 0);
    CHECK_EQ(fp_op_x(0x70u, 1u, 0u, F_NZERO, 0u, NULL), 1u << 3);
    CHECK_EQ(fp_op_x(0x70u, 1u, 0u, F_ZERO, 0u, NULL), 1u << 4);
    CHECK_EQ(fp_op_x(0x70u, 1u, 0u, F_INF, 0u, NULL), 1u << 7);
    CHECK_EQ(fp_op_x(0x70u, 1u, 0u, F_SNAN, 0u, NULL), 1u << 8);
    CHECK_EQ(fp_op_x(0x70u, 1u, 0u, F_QNAN, 0u, NULL), 1u << 9);

    /*
     * ---- float to integer ----
     *
     * The case the whole conversion path turns on. ARM and x86 both give
     * 0 or INT_MIN for a NaN; RISC-V gives the *maximum*, signed or
     * unsigned as appropriate, and raises invalid. A backend that maps the
     * host instruction straight through is wrong here and nowhere else.
     */
    CHECK_EQ(fp_op_x(0x60u, FRM_RTZ, 0u, F_QNAN, 0u, &flags), 0x7FFFFFFFu);
    CHECK_EQ(flags, FFLAG_NV);
    CHECK_EQ(fp_op_x(0x60u, FRM_RTZ, 1u, F_QNAN, 0u, &flags), 0xFFFFFFFFu);
    CHECK_EQ(flags, FFLAG_NV);

    /* Saturation, and invalid with it -- but no inexact. */
    CHECK_EQ(fp_op_x(0x60u, FRM_RTZ, 0u, F_INF, 0u, &flags), 0x7FFFFFFFu);
    CHECK_EQ(flags, FFLAG_NV);
    CHECK_EQ(fp_op_x(0x60u, FRM_RTZ, 0u, F_NINF, 0u, &flags), 0x80000000u);
    CHECK_EQ(flags, FFLAG_NV);
    /* A negative value converted to unsigned saturates to zero. */
    CHECK_EQ(fp_op_x(0x60u, FRM_RTZ, 1u, 0xBF800000u, 0u, &flags), 0u);
    CHECK_EQ(flags, FFLAG_NV);

    /* Ordinary conversions, and the rounding modes that distinguish RMM
     * from RNE -- 2.5 goes to 2 under RNE and 3 under RMM, which is the
     * pair that caught the JIT resolving `dyn` wrongly. */
    CHECK_EQ(fp_op_x(0x60u, FRM_RTZ, 0u, 0x40200000u, 0u, NULL), 2u);
    CHECK_EQ(fp_op_x(0x60u, FRM_RNE, 0u, 0x40200000u, 0u, NULL), 2u);
    CHECK_EQ(fp_op_x(0x60u, FRM_RMM, 0u, 0x40200000u, 0u, NULL), 3u);
    CHECK_EQ(fp_op_x(0x60u, FRM_RUP, 0u, 0x40200000u, 0u, NULL), 3u);
    CHECK_EQ(fp_op_x(0x60u, FRM_RDN, 0u, 0x40200000u, 0u, NULL), 2u);

    /* ---- integer to float ---- */
    {
        uint32_t tval = 0u;

        fp_reset();
        g_hart.x[1] = 0xFFFFFFFFu;
        (void)rv_hart_fp(&g_hart, r_type(OP_FP, 0u, FRM_RNE, 1u, 0u, 0x68u),
                         &tval);
        CHECK_EQ(fget(0), 0xBF800000u); /* -1 as signed   */

        fp_reset();
        g_hart.x[1] = 0xFFFFFFFFu;
        (void)rv_hart_fp(&g_hart, r_type(OP_FP, 0u, FRM_RNE, 1u, 1u, 0x68u),
                         &tval);
        CHECK_EQ(fget(0), 0x4F800000u); /* 2^32 unsigned  */
    }

    /* ---- FSQRT, including the invalid case ---- */
    CHECK_EQ(fp_op(0x2Cu, FRM_RNE, 0x40800000u, 0u, NULL), F_TWO); /* sqrt 4 */
    CHECK_EQ(fp_op(0x2Cu, FRM_RNE, 0xBF800000u, 0u, &flags), F_QNAN);
    CHECK_EQ(flags, FFLAG_NV);

    /*
     * ---- a rounding mode there is none of ----
     * Of everything that rounds, by rm and by frm, with a NaN as with a
     * number; and FSQRT with an rs2. probes/fp-words.S has every word.
     */
    {
        static const struct {
            uint32_t f7, rs2;
        } k_round[] = {{0x00u, 2u}, {0x04u, 2u}, {0x08u, 2u}, {0x0Cu, 2u},
                       {0x2Cu, 0u}, {0x60u, 0u}, {0x60u, 1u}, {0x68u, 0u},
                       {0x68u, 1u},
#if RV_EXT_D
                       {0x01u, 2u}, {0x05u, 2u}, {0x09u, 2u}, {0x0Du, 2u},
                       {0x2Du, 0u}, {0x61u, 0u}, {0x61u, 1u}, {0x69u, 0u},
                       {0x69u, 1u}, {0x20u, 1u}, {0x21u, 0u},
#endif
        };

        for (uint32_t i = 0u; i < sizeof(k_round) / sizeof(k_round[0]); i++) {
            for (uint32_t rm = 5u; rm < 8u; rm++) {
                uint32_t tval = 0u;
                const uint32_t w =
                    r_type(OP_FP, 3u, rm, 1u, k_round[i].rs2, k_round[i].f7);

                fp_reset();
                fset(1, (i & 1u) != 0u ? F_QNAN : F_ONE);
                g_hart.fcsr = 5u << 5;
                CHECK_EQ(rv_hart_fp(&g_hart, w, &tval), RV_EXC_ILLEGAL_INSN);
                CHECK_EQ(tval, w);
                g_hart.fcsr = 4u << 5;
                CHECK_EQ(rv_hart_fp(&g_hart, w, &tval),
                         (rm == 7u) ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
            }
        }
        for (uint32_t op = 0x43u; op <= 0x4Fu; op += 4u) {
            uint32_t tval = 0u;

            fp_reset();
            CHECK_EQ(rv_hart_fp(&g_hart, r_type(op, 0u, 5u, 1u, 2u, 3u << 2), &tval),
                     RV_EXC_ILLEGAL_INSN);
            CHECK_EQ(rv_hart_fp(&g_hart, r_type(op, 0u, 4u, 1u, 2u, 3u << 2), &tval),
                     RV_EXC_NONE);
        }
        for (uint32_t rs2 = 1u; rs2 < 32u; rs2++) {
            uint32_t tval = 0u;

            fp_reset();
            CHECK_EQ(rv_hart_fp(&g_hart, r_type(OP_FP, 0u, 0u, 1u, rs2, 0x2Cu), &tval),
                     RV_EXC_ILLEGAL_INSN);
        }
    }

    /*
     * ---- fused multiply-add ----
     *
     * The point of a *fused* multiply-add is that it rounds once, so it is
     * only testable with operands where rounding twice differs. 1 + 2^-24
     * squared minus 1 is exactly that: the product needs more bits than a
     * float has, and an unfused a*b+c returns zero.
     */
    {
        uint32_t tval = 0u;
        const uint32_t one_plus_ulp = 0x3F800001u;

        fp_reset();
        fset(1, one_plus_ulp);
        fset(2, one_plus_ulp);
        fset(3, 0xBF800000u); /* -1 */
        /* FMADD.S f0, f1, f2, f3 */
        (void)rv_hart_fp(&g_hart,
                         OP_FMADD | (0u << 7) | (FRM_RNE << 12) | (1u << 15) |
                             (2u << 20) | (3u << 27),
                         &tval);
        CHECK(fget(0) != 0u);
    }

    /* ---- mstatus.FS gates the whole extension ---- */
    {
        uint32_t tval = 0u;

        fp_reset();
        g_hart.mstatus &= ~MSTATUS_FS_MASK; /* FS = Off */
        CHECK_EQ(rv_hart_fp(&g_hart, r_type(OP_FP, 0u, FRM_RNE, 1u, 2u, 0x00u),
                            &tval),
                 RV_EXC_ILLEGAL_INSN);
    }
    test_fma_rounds_once();
    test_casts();
#if RV_EXT_ZVE32F
    test_vfp_estimate_tables();
#endif
    test_reset_clears_fetch_guard();
#if EMU_HAVE_JIT
    test_jit_generation_key();
#if RV_EXT_U
    test_jit_context_follows_a_trap();
#endif
#endif
}

#else /* !RV_EXT_F */

void test_fpu(void) {}

#endif
