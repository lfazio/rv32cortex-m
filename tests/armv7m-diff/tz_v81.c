/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_v81.c - the Security Extension's suite, what ARMv8.1-M adds to it, for
 * a part that has that (run.py --board n6 --suite tz): FPCXT_S and FPCXT_NS,
 * VSCCLRM, the second VLSTM and VLLDM, CCR.TRD, and a region that nobody
 * privileged may run. The rest of the suite is asked of both.
 */
#include "tz_ask.h"

/* ------------------------------------------------------------------ */
/* The unit, set up without touching it                                */
/* ------------------------------------------------------------------ */

#define FP_ASPEN 0x80000000u
#define FP_LSPEN 0x40000000u
#define FP_TS 0x04000000u
#define FP_S 4u
#define FP_LSPACT 1u

#define FPSCR_WAS 0xA8C2001Fu /* a size of tail in it, and a rounding mode */
#define VPR_WAS 0x0000C35Au
#define FPDSCR_S 0x02800000u
#define FPDSCR_NS 0x01400000u

static void vpr_write(uint32_t v)
{
    register uint32_t r3 __asm__("r3") = v;

    __asm__ volatile(".inst.w 0xEEEC3A10" ::"r"(r3)); /* vmsr vpr, r3 */
}

static void fpscr_write(uint32_t v)
{
    register uint32_t r3 __asm__("r3") = v;

    __asm__ volatile(".inst.w 0xEEE13A10" ::"r"(r3)); /* vmsr fpscr, r3 */
}

/* What a context is to find: with FPCCR.ASPEN clear on both sides nothing
 * is made of these being written, nor of their being read below. */
#define ST_SFPA 1u
#define ST_FPCA 2u
#define ST_ASPEN_S 4u
#define ST_ASPEN_NS 8u
#define ST_ALL 16u

static void fp_is(uint32_t state)
{
    FPCCR = FP_S;
    NSV(FPCCR) = 0u;
    barrier();
    s_fp_load(S_FP);
    fpscr_write(FPSCR_WAS);
    vpr_write(VPR_WAS);
    FPDSCR = FPDSCR_S;
    NSV(FPDSCR) = FPDSCR_NS;
    FPCCR = FP_S | ((state & ST_ASPEN_S) ? FP_ASPEN : 0u);
    NSV(FPCCR) = (state & ST_ASPEN_NS) ? FP_ASPEN : 0u;
    FPCAR = (uint32_t)&s_buf[24];
    NSV(FPCAR) = (uint32_t)&ns_buf[24];
    barrier();
}

static void fp_was(void)
{
    CPACR = 0xF00000u;
    NSV(CPACR) = 0xF00000u;
    NSACR = 0xC00u;
    logv(FPCCR);
    logv(NSV(FPCCR));
    FPCCR = FP_S;
    NSV(FPCCR) = 0u;
    barrier();
    s_fp_read(s_fp);
    log_fp(s_fp);
    FPDSCR = NSV(FPDSCR) = 0x00040000u;
    for (uint32_t n = 0u; n < 64u; n += 8u) {
        logv(s_buf[n]);
    }
    logv(ns_buf[24]);
    logv(ns_buf[40]);
    logv(s_buf[41]);
}

static void bufs(void)
{
    for (uint32_t n = 0u; n < 64u; n++) {
        s_buf[n] = 0x81234560u + n;
        ns_buf[n] = 0x61000000u + n;
    }
}

/* One instruction in a context, CONTROL set just before it: `control` has
 * nPRIV and the two FP bits. */
static uint32_t mended; /* not past it, but out by a frame that is made */

static void insn(const char *name, uint32_t bg, uint32_t control, uint32_t enc)
{
    const uint32_t v = control | ((bg & 1u) ? 2u : 0u);
    const uint16_t hw[] = {0xF38Cu, 0x8814u,
                           0xF3BFu, 0x8F6Fu,
                           (uint16_t)(enc >> 16), (uint16_t)enc,
                           0xF3BFu, 0x8F4Fu,
                           0xF3BFu, 0x8F6Fu,
                           0xF3EFu, 0x8914u, /* mrs r9, control */
                           (control & 1u) ? 0xDF00u : 0xBF00u,
                           0xBF00u};

    s_in[12] = ns_in[12] = v;
    if (mended != 0u) {
        mend_faults(bg);
    } else {
        step(ALWAYS, ACT_NEXT, 0u, 0u);
    }
    step(ALWAYS, ACT_PRIV, 0u, 0u);
    code(bg, hw, sizeof(hw) / sizeof(hw[0]));
    MSR(primask, 0u);
    run(bg);
    MPU_CTRL = 0u;
    for (uint32_t r = 2u; r < 5u; r++) {
        logv(bg < NS_MSP ? s_out[r] : ns_out[r]);
    }
    logv(bg < NS_MSP ? s_out[9] : ns_out[9]);
    fp_was();
    emit(name);
}

static uint32_t control_of(uint32_t state)
{
    return ((state & ST_SFPA) ? 8u : 0u) | ((state & ST_FPCA) ? 4u : 0u);
}

/* ------------------------------------------------------------------ */
/* The instructions                                                    */
/* ------------------------------------------------------------------ */

#define VMRS_FPCXT_S 0xEEFF4A10u /* r4 */
#define VMRS_FPCXT_NS 0xEEFE4A10u
#define VMSR_FPCXT_S 0xEEEF3A10u /* r3 */
#define VMSR_FPCXT_NS 0xEEEE3A10u
#define VSTR_FPCXT_S 0xEDC3EF81u /* [r3, #4] */
#define VLDR_FPCXT_S 0xEDD3EF81u
#define VSTR_FPCXT_NS 0xEDC3CF81u
#define VLDR_FPCXT_NS 0xEDD3CF81u
#define VSCCLRM_S 0xECDF1A04u /* {s3-s6, vpr} */
#define VSCCLRM_D 0xEC9F2B04u /* {d2-d3, vpr} */
#define VLSTM_1 0xEC230A00u
#define VLLDM_1 0xEC330A00u
#define VLSTM_2 0xEC230A80u /* with a list, to D31 */
#define VLLDM_2 0xEC330A80u

static const uint32_t every[] = {
    VMRS_FPCXT_S, VMRS_FPCXT_NS, VMSR_FPCXT_S,  VMSR_FPCXT_NS, VSTR_FPCXT_S,
    VLDR_FPCXT_S, VSTR_FPCXT_NS, VLDR_FPCXT_NS, VSCCLRM_S,     VSCCLRM_D,
    VLSTM_1,      VLLDM_1,       VLSTM_2,       VLLDM_2,
};
#define EVERY (sizeof(every) / sizeof(every[0]))

static uint32_t r3_for(uint32_t enc, uint32_t i)
{
    if (enc == VMSR_FPCXT_S || enc == VMSR_FPCXT_NS) {
        return (i & 1u) ? 0xFFFFFFFFu : 0x05430005u;
    }
    return (uint32_t)s_buf;
}

static void t_states(void)
{
    /* Whose the context is, and whether anybody looks after it. */
    for (uint32_t k = 0u; k < EVERY; k++) {
        for (uint32_t st = 0u; st < ST_ALL; st++) {
            clean();
            bufs();
            fp_is(st);
            s_in[3] = ns_in[3] = r3_for(every[k], st ^ (st >> 2));
            insn("tz81-state", S_PSP, control_of(st), every[k]);
        }
    }
    /* A save outstanding, of either state's, and the unit refused by each
     * that can: privileged and not. */
    for (uint32_t k = 0u; k < EVERY; k++) {
        for (uint32_t i = 0u; i < 24u; i++) {
            const uint32_t how = i >> 2;
            const uint32_t st = ST_ASPEN_S | ST_ASPEN_NS |
                                ((i & 1u) ? ST_SFPA | ST_FPCA : 0u);

            clean();
            bufs();
            fp_is(st);
            if (how == 0u) {
                FPCCR = FP_ASPEN | FP_LSPEN | FP_S | FP_LSPACT;
            } else if (how == 1u) {
                FPCCR = FP_ASPEN | FP_LSPEN;
                NSV(FPCCR) = FP_ASPEN | FP_LSPEN | FP_LSPACT;
            } else if (how == 2u) {
                CPACR = 0u;
            } else if (how == 3u) {
                CPACR = 0x500000u;
            } else if (how == 4u) {
                NSACR = 0u;
            } else {
                FPCCR = FP_ASPEN | FP_LSPEN | FP_S | FP_TS;
            }
            s_in[3] = ns_in[3] = r3_for(every[k], i);
            insn("tz81-refused", S_PSP,
                 control_of(st) | ((i & 2u) ? 1u : 0u), every[k]);
        }
    }
    /* None of them is anything to the Non-secure state, unit or no unit. */
    for (uint32_t k = 0u; k < EVERY; k++) {
        for (uint32_t i = 0u; i < 2u; i++) {
            clean();
            bufs();
            fp_is(ST_ASPEN_S | ST_ASPEN_NS);
            if (i != 0u) {
                NSV(CPACR) = 0u;
            }
            s_in[3] = ns_in[3] = (uint32_t)ns_buf;
            insn("tz81-ns", NS_PSP, 0u, every[k]);
        }
    }
}

/* Where a load or a store of FPCXT goes, and what is left of its base. */
static void t_addresses(void)
{
    static const uint32_t what[] = {0x0040CF80u, 0x0040EF80u, 0x0050CF80u,
                                    0x0050EF80u};
    /* P, U and W: 4 on, 4 on and kept, 4 after, 4 back and kept. */
    static const uint16_t form[] = {0xED80u, 0xEDA0u, 0xECA0u, 0xED20u};

    for (uint32_t k = 0u; k < 4u; k++) {
        for (uint32_t f = 0u; f < 4u; f++) {
            for (uint32_t at = 0u; at < 6u; at++) {
                const uint32_t rn = at == 5u ? 13u : 3u;
                const uint32_t st = (at & 1u)
                                        ? ST_ASPEN_S | ST_ASPEN_NS
                                        : ST_ALL - 1u;

                clean_all();
                bufs();
                fp_is(st);
                s_in[3] = (uint32_t)&s_buf[8];
                if (at == 1u) {
                    s_in[3] += 2u;
                } else if (at == 2u) {
                    s_in[3] = HOLE + 0x100u;
                } else if (at == 3u) {
                    refuse(MPU_S, (uint32_t)s_buf, (uint32_t)s_buf + 0x3Fu, 1u);
                } else if (at == 5u) {
                    s_top -= 0x40u;
                    MSR(psplim, s_top);
                }
                mended = at == 5u;
                insn("tz81-address", S_PSP, control_of(st),
                     what[k] | ((uint32_t)form[f] << 16) | (rn << 16) | 1u);
                mended = 0u;
            }
        }
    }
}

/* The lists of VSCCLRM: none of them, all, and more than there are. */
static void t_lists(void)
{
    static const uint32_t e[] = {
        0xEC9F0A00u, 0xEC9F0A01u, 0xECDF0A1Fu, 0xECDFFA01u, 0xEC9F0A20u,
        0xECDFFA04u, 0xEC9F0AFFu, 0xEC9F0B00u, 0xEC9F0B02u, 0xEC9F0B20u,
        0xEC9FFB02u, 0xEC9FFB06u, 0xECDF0B02u, 0xECDF0B20u, 0xEC9F0B40u,
        0xEC9F0B03u, 0xEC9F0BFEu,
    };

    for (uint32_t i = 0u; i < sizeof(e) / sizeof(e[0]); i++) {
        clean();
        bufs();
        fp_is(ST_ALL - 1u);
        s_in[3] = (uint32_t)&s_buf[32];
        insn("tz81-vscclrm", S_PSP, control_of(ST_ALL - 1u), e[i]);
    }
}

/* Each bit of each of them wrong alone: another instruction, or none, with
 * the unit there and without. Not those that make it a branch or a load of
 * the pc. */
static void t_near(void)
{
    for (uint32_t k = 0u; k < EVERY; k++) {
        for (uint32_t bit = 0u; bit < 26u; bit++) {
            for (uint32_t off = 0u; off < 2u; off++) {
                clean();
                bufs();
                fp_is(ST_ALL - 1u);
                for (uint32_t r = 0u; r < 12u; r++) {
                    s_in[r] = (uint32_t)&s_buf[24];
                }
                if (off != 0u) {
                    CPACR = 0u;
                }
                insn("tz81-near", S_PSP, control_of(ST_ALL - 1u),
                     every[k] ^ (1u << bit));
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* SG and the Secure stack: CCR.TRD                                     */
/* ------------------------------------------------------------------ */

#define CCR_TRD (1u << 20)

/* What Thread mode's Secure sp is at when somebody calls in. */
enum {
    AT_WORDS = 4,            /* the first four: word[] */
    AT_HOLE = AT_WORDS,
    AT_REFUSED,              /* by the MPU */
    AT_PRIV,                 /* by the MPU, to a Thread mode without */
    AT_MSP_HOLE,             /* PSP is, and it is not the one in use */
    AT_MSP_WORD,
    AT_N
};

static void trd(uint32_t at, uint32_t i)
{
    static const uint32_t word[] = {0xFEFA125Au, 0xFEFA125Bu, 0xFEFA125Cu, 0u};
    uint32_t sp = TOP(s_psp_stack) - 0x40u;

    clean_all();
    prios();
    faults((i & 2u) ? 1u : 0u);
    CCR = 0x200u | ((i & 1u) ? CCR_TRD : 0u);
    *(volatile uint32_t *)sp = word[at < AT_WORDS ? at : 0u];
    if (at == AT_HOLE || at == AT_MSP_HOLE) {
        sp = HOLE + 0x100u;
    } else if (at == AT_REFUSED) {
        refuse(MPU_S, sp, sp + 0x1Fu, 1u);
    } else if (at == AT_PRIV) {
        region(MPU_S, 0u, sp, sp + 0x1Fu, 0u);
        region(MPU_S, 1u, AT(0xC000u), AT(0xC3FFu), 2u); /* the gates */
        MPU_CTRL = 5u;
        step(0u, ACT_MSR, SR_CONTROL, 1u);
    }
    ns_in[3] = (uint32_t)gate_echo;
    ns_in[0] = 0x11u;
    /* A PendSV before the call gives Thread mode its other stack, and one
     * after it, or the fault, the first again. */
    step(0u, ACT_MSR, SR_PSP, sp);
    if (at < AT_MSP_HOLE) {
        step(ALWAYS, ACT_S_SPSEL, 0u, 0u);
    }
    step(1u, ACT_GATE, (uint32_t)gate_echo, OP_ICSR | (PENDSVSET >> 8));
    for (uint32_t n = 1u; n < 4u; n++) {
        step(n, ACT_MSR, SR_CONTROL, 0u);
        step(n, ACT_SKIP, 0u, 0u);
        step(n, ACT_WRITE, 0xE000ED94u, 0u); /* and not before the call */
    }
    step(5u, ACT_BAIL, 0u, 0u);
    if ((i & 4u) != 0u) { /* from a handler, which it is nothing to */
        CODE(NS_MSP, 0xB662u, 0xF3BFu, 0x8F6Fu, 0xBF00u, 0xBF00u, 0xDF00u,
             0xBF00u, 0xBF00u);
    } else {
        CODE(NS_MSP, 0xB662u, 0xF3BFu, 0x8F6Fu, 0xBF00u, 0xBF00u, BLX_R3,
             0xDF00u, 0xBF00u, 0xBF00u);
    }
    MSR(primask_ns, 1u);
    pend_set(P_SV_S);
    MSR(primask, 0u);
    run(NS_MSP);
    CCR = 0x200u;
    logv(MRS(psp));
    logv(CFSR);
    logv(SFSR);
    emit("tz81-trd");
}

static void t_trd(void)
{
    for (uint32_t at = 0u; at < AT_N; at++) {
        for (uint32_t i = 0u; i < 8u; i++) {
            trd(at, i);
        }
    }
    clean_all();
    logv(CCR);
    CCR = 0x200u | CCR_TRD;
    logv(CCR);
    logv(NSV(CCR));
    NSV(CCR) = 0x200u | CCR_TRD;
    CCR = 0x200u;
    logv(CCR);
    logv(NSV(CCR));
    emit("tz81-ccr");
}

/* ------------------------------------------------------------------ */
/* The MPU's                                                           */
/* ------------------------------------------------------------------ */

static void mpu_clear_16(void)
{
    clean_all();
    for (uint32_t r = 8u; r < 16u; r++) {
        region(MPU_S, r, 0u, 0u, 0u);
        region(MPU_NS, r, 0u, 0u, 0u);
        MPU_RLAR = NSV(MPU_RLAR) = 0u;
    }
    barrier();
}

static void t_pxn(void)
{
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 4u; i++) {
            const uint32_t s = bg == S_PSP;
            volatile uint32_t *const mpu = mpu_of(bg);
            const uint32_t buf = s ? (uint32_t)s_buf : (uint32_t)ns_buf;
            const uint16_t hw[] = {0xF38Cu, 0x8814u, 0xF3BFu, 0x8F6Fu,
                                   BLX_R3,  0xDF00u, 0xBF00u};

            clean_all();
            bufs();
            *(volatile uint32_t *)buf = 0x47702207u; /* movs r2, #7; bx lr */
            region(mpu, 0u, buf, buf + 0x1Fu, 2u);
            if ((i & 1u) != 0u) {
                mpu[3] |= 1u << 4;
            }
            /* The rest of that state's, for what is not privileged. */
            region(mpu, 9u, AT(s ? 0u : 0x10000u), buf - 1u, 2u);
            region(mpu, 10u, buf + 0x20u, AT(s ? 0xBFFFu : 0x17FFFu), 2u);
            s_in[3] = ns_in[3] = buf | 1u;
            s_in[12] = ns_in[12] = 2u | (i >> 1);
            step(ALWAYS, ACT_PRIV, 0u, 0u);
            step(0u, ACT_SKIP, 0u, 0u);
            step(ALWAYS, ACT_WRITE, s ? 0xE000ED94u : 0xE002ED94u, 0u);
            code(bg, hw, 7u);
            mpu[0] = 5u;
            barrier();
            MSR(primask, 0u);
            run(bg);
            mpu[0] = 0u;
            barrier();
            MSR(control_ns, 0u);
            emit("tz81-pxn");
        }
    }
    mpu_clear_16();
    for (uint32_t r = 0u; r < 16u; r += 5u) {
        region(MPU_S, r, (uint32_t)s_buf, (uint32_t)s_buf + 0x1Fu, 0u);
        region(MPU_NS, r, (uint32_t)s_buf, (uint32_t)s_buf + 0x1Fu, 2u);
        MPU_CTRL = NSV(MPU_CTRL) = 5u;
        barrier();
        tt((uint32_t)s_buf);
        mpu_clear_16();
    }
    emit("tz81-regions");
}

/* ------------------------------------------------------------------ */
/* What the Cortex-M55 has of its own, from either state               */
/* ------------------------------------------------------------------ */

/* A register as it is, after ones and after zeros, and put back as it was: of the
 * first, only where that is not what the last program left. */
static void own(uint32_t bg, uint32_t airc, uint32_t at, bool first)
{
    volatile uint32_t *const out = bg == S_MSP ? s_out : ns_out;

    clean();
    AIRCR = KEY | airc;
    *(volatile uint32_t *)0xE0005010u = 0xFFFFFFFFu; /* ERRSTATUS0: an error that
                                                      * the part had keeps its address */
    barrier();
    ns_in[3] = s_in[3] = at;
    step(ALWAYS, ACT_SKIP, 0u, 0u);
    {
        const uint16_t hw[] = {0x681Cu, 0xF04Fu, 0x35FFu, 0x601Du, /* -1 */
                               0xF3BFu, 0x8F4Fu, 0x681Du, 0x2600u, /* 0 */
                               0x601Eu, 0xF3BFu, 0x8F4Fu, 0x681Eu, 0x601Cu,
                               first ? 0xBF00u : 0x2400u, 0xDF00u};

        code(bg, hw, sizeof(hw) / 2u);
    }
    run(bg);
    logv(at);
    logv(first ? out[4] : 0u);
    logv(out[5]);
    logv(out[6]);
    emit("tz81-own");
}

static void t_own(void)
{
    static const struct {
        uint32_t at;
        bool first;
    } k_regs[] = {
        {0xE0005000u, true},  {0xE0005008u, true},  {0xE0005018u, false},
        {0xE0005E00u, true},  {0xE0005FC8u, true},  {0xE000EF04u, false},
        {0xE000E008u, true},  {0xE000E00Cu, true},  {0xE001E004u, true},
        {0xE001E018u, true},  {0xE001E100u, false}, {0xE001E104u, false},
        {0xE001E110u, false}, {0xE001E114u, false}, {0xE001E120u, false},
        {0xE001E128u, false}, {0xE001E210u, false}, {0xE001E214u, false},
        {0xE001E300u, true},  {0xE001E304u, true},  {0xE001E480u, true},
        {0xE001E484u, true},  {0xE001E500u, true},  {0xE001E504u, true},
        {0xE001E510u, false}, {0xE001E514u, false}, {0xE001E600u, true},
        {0xE001E604u, true},  {0xE001E610u, false}, {0xE001E614u, false},
        {0xE001E618u, false}, {0xE001E61Cu, false}, {0xE001E620u, true},
        {0xE001E700u, false}, {0xE0003E00u, true},  {0xE0003400u, false},
    };

    for (uint32_t i = 0u; i < sizeof(k_regs) / sizeof(k_regs[0]); i++) {
        own(S_MSP, 0u, k_regs[i].at, k_regs[i].first);
        own(NS_MSP, 0u, k_regs[i].at, k_regs[i].first);
        own(NS_MSP, BFHFNMINS, k_regs[i].at, k_regs[i].first);
    }
    own(S_MSP, 0u, 0xE002E008u, true);
    own(S_MSP, 0u, 0xE002E00Cu, true);
    own(S_MSP, 0u, 0xE002EF04u, true);
    own(S_MSP, BFHFNMINS, 0xE002EF04u, true);
    for (uint32_t i = 0u; i < 16u; i++) { /* CPPWR: who may have what of it */
        volatile uint32_t *const cppwr = (volatile uint32_t *)0xE000E00Cu;

        *cppwr = i << 20;
        own(NS_MSP, 0u, (uint32_t)cppwr, true);
        logv(*cppwr);
        emit("tz81-cppwr");
        *cppwr = 0u;
    }
    clean_all();
}

/* The two calls between the states, as the performance counters have them. */
#define NOP_AFTER(w) (0xBF000000u | (w))

static void counted(uint32_t bg, uint32_t insn, uint32_t to)
{
    volatile uint32_t *const pmu = (volatile uint32_t *)0xE0003000u;

    clean();
    *(volatile uint32_t *)0xE000EDFCu |= 1u << 24;
    for (uint32_t i = 0u; i < 5u; i++) {
        static const uint16_t k_event[5] = {0x114u, 0x115u, 0x009u, 0x00Au, 0x006u};

        pmu[0x100u + i] = k_event[i];
        pmu[i] = 0u;
    }
    pmu[0x300u] = 0x1Fu;
    ns_in[3] = s_in[3] = to;
    step(ALWAYS, ACT_SKIP, 0u, 0u);
    {
        const uint16_t hw[] = {(uint16_t)insn, (uint16_t)(insn >> 16), 0xBF00u, 0xDF00u,
                               0xBF00u, 0xBF00u};

        code(bg, hw, 6u);
    }
    pmu[0x381u] = 1u;
    barrier();
    run(bg);
    pmu[0x381u] = 0u;
    barrier();
    for (uint32_t i = 0u; i < 5u; i++) {
        logv(pmu[i]);
    }
    emit("tz81-counted");
}

static void t_counted(void)
{
    const uint32_t echo = (uint32_t)gate_echo;
    const uint32_t ns = (uint32_t)ns_nothing;

    counted(NS_MSP, NOP_AFTER(BLX_R3), echo);
    counted(NS_PSP, NOP_AFTER(BLX_R3), echo);
    counted(NS_MSP, NOP_AFTER(BLX_R3), (uint32_t)gate_not_sg);
    counted(NS_MSP, NOP_AFTER(BLX_R3), ns);
    counted(NS_MSP, 0xE97FE97Fu, 0u); /* SG */
    counted(S_MSP, 0xE97FE97Fu, 0u);
    counted(S_MSP, NOP_AFTER(BLX_R3), echo);
    counted(S_MSP, NOP_AFTER(BLXNS_R3), ns & ~1u);
    counted(S_PSP, NOP_AFTER(BLXNS_R3), ns & ~1u);
    counted(S_MSP, NOP_AFTER(BLXNS_R3), echo);
    counted(S_MSP, NOP_AFTER(BXNS_R3), ns & ~1u);
    counted(S_MSP, 0xBF00BF00u, 0u);
    counted(S_MSP, 0x0A01EC9Fu, 0u); /* VSCCLRM {s0,vpr}: no load */
    counted(NS_MSP, 0x0A01EC9Fu, 0u);
    clean_all();
}

void ask_v81(void)
{
    t_states();
    t_addresses();
    t_lists();
    t_trd();
    t_pxn();
    t_near();
    t_own();
    t_counted();
    clean_all();
}
