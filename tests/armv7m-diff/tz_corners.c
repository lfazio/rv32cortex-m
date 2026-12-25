/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_corners.c - what the other files had not asked: read off the lines of
 * the frontend that no question reached, and off the mutants of the others
 * that none noticed.
 */
#include "tz_ask.h"

#define LAZY 0xC0000004u /* FPCCR: ASPEN and LSPEN */
#define FP_TS (1u << 26)
#define FP_CLRONRET (1u << 28)
#define FNC_RETURN 0xFEFFFFFFu
#define MOV_PC_R3 0x469Fu
#define CPACR_PRIV (5u << 20) /* CP10 and CP11, privileged code's alone */
#define CPACR_ALL (15u << 20)

/* ------------------------------------------------------------------ */
/* A reservation about to be lost                                      */
/* ------------------------------------------------------------------ */

static void t_lserr(void)
{
    /* FPCA set by hand in the handler, which so far has not touched the
     * unit; and then another over it, whose frame has no room for two. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 12u; i++) {
            clean();
            prios();
            FPCCR = LAZY | (i >= 6u ? FP_TS : 0u);
            fp_in_use(bg);
            faults(i / 2u % 3u);
            step(0u, ACT_MSR, SR_CONTROL, 4u);
            step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
            step(ALWAYS, ACT_READ, 0xE000EF34u, 0u);
            enter("tz-lserr-in", bg, (i & 1u) ? P_SV_NS : P_SV_S);
            fp_now(0u);
            emit("tz-lserr-in-after");
        }
    }
    /* A return to the Non-secure state that says it has FP registers, over
     * the Secure state's: to a handler, */
    for (uint32_t i = 0u; i < 6u; i++) {
        clean();
        prios();
        FPCCR = LAZY | (i >= 3u ? FP_TS : 0u);
        fp_in_use(S_PSP);
        faults(i % 3u);
        step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
        step(1u, ACT_LR_XOR, 0x10u, 0u);
        step(ALWAYS, ACT_READ, 0xE000EF34u, 0u);
        step(3u, ACT_BAIL, 0u, 0u);
        enter("tz-lserr-out", S_PSP, P_SV_NS);
        fp_now(0u);
        emit("tz-lserr-out-after");
    }
    /* and to a context, whose own frame is not to be had either. */
    for (uint32_t bad = 0u; bad < 4u; bad++) {
        for (uint32_t i = 0u; i < 6u; i++) {
            const uint32_t ns = i & 1u;

            clean_all();
            prios();
            FPCCR = LAZY;
            faults(i / 2u);
            step(0u, ACT_FP_WRITE, 0u, 0u);
            step(0u, ACT_WRITE, ns ? 0xE002ED04u : 0xE000ED04u, PENDSTSET);
            if (bad == BAD_MPU) {
                bad_mpu(NS_PSP, BAD_MPU, 0u);
                step(1u, ACT_WRITE, ns ? 0xE000ED94u : 0xE002ED94u, 5u);
                step(2u, ACT_WRITE, 0xE002ED94u, 0u);
            } else if (bad < BAD_MPU) {
                step(1u, ACT_MSR, ns ? SR_PSP : SR_PSP_NS,
                     bad == BAD_HOLE ? HOLE + 0x100u : S_MEMORY);
            }
            step(1u, ACT_LR_SET, ns ? 0xFFFFFFACu : 0xFFFFFFADu, 0u);
            step(ALWAYS, ACT_READ, 0xE000EF34u, 0u);
            step(3u, ACT_BAIL, 0u, 0u);
            enter("tz-lserr-two", NS_PSP, P_SV_S);
            fp_now(0u);
            emit("tz-lserr-two-after");
        }
    }
    mpu_clear(MPU_NS);
    /* CLRONRET, which would clear them. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 24u; i++) {
            clean();
            prios();
            FPCCR = ((i & 1u) ? LAZY : 0x80000004u) | FP_CLRONRET;
            NSV(FPCCR) = (i & 1u) ? 0xC0000000u : 0x80000000u;
            fp_in_use(bg);
            faults(i / 8u);
            if ((i & 2u) != 0u) {
                step(0u, ACT_MSR, SR_CONTROL, 4u);
            }
            step(ALWAYS, ACT_READ, 0xE000EF34u, 0u);
            step(3u, ACT_BAIL, 0u, 0u);
            enter("tz-clronret", bg, (i & 4u) ? P_SV_NS : P_SV_S);
            fp_now(0u);
            emit("tz-clronret-after");
        }
    }
}

/* Two things wrong with one frame: the stack, and the FP half of it. */
static void t_two(void)
{
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t bad = 0u; bad <= BAD_N; bad++) {
            for (uint32_t i = 0u; i < 24u; i++) {
                const uint32_t twice = bg == S_PSP && i >= 12u;

                if (bg == S_PSP && bad == BAD_STATE) {
                    continue;
                }
                clean_all();
                prios();
                FPCCR = (i & 1u) ? LAZY : 0x80000004u;
                NSV(FPCCR) = (i & 1u) ? 0xC0000000u : 0x80000000u;
                fp_in_use(bg);
                faults(i / 4u % 3u);
                if (bad == BAD_N) {
                    if (bg == S_PSP) {
                        MSR(psplim, top_of(bg) - 0x20u);
                    } else {
                        MSR(psplim_ns, top_of(bg) - 0x20u);
                    }
                } else if (bad >= BAD_MPU) {
                    bad_mpu(bg, bad, 1u);
                } else if (bg == S_PSP) {
                    s_top = HOLE + 0x100u;
                } else {
                    ns_top = bad == BAD_HOLE ? HOLE + 0x100u : S_MEMORY;
                }
                if (twice) { /* an area reserved before */
                    s_in[3] = (uint32_t)s_buf;
                    s_in[12] = 0xEu;
                    FPCCR = LAZY;
                } else if (i >= 12u) {
                    NSACR = 0u;
                } else if (bg == S_PSP) {
                    CPACR = 0u;
                } else {
                    NSV(CPACR) = 0u;
                }
                step(ALWAYS, ACT_WRITE, 0xE000ED94u, 0u);
                step(ALWAYS, ACT_WRITE, 0xE002ED94u, 0u);
                step(ALWAYS, ACT_WRITE, 0xE000ED88u, CPACR_ALL);
                step(ALWAYS, ACT_WRITE, 0xE002ED88u, CPACR_ALL);
                step(ALWAYS, ACT_WRITE, 0xE000ED8Cu, 0xC00u);
                mend_faults(bg);
                step(4u, ACT_BAIL, 0u, 0u);
                if (twice) {
                    CODE(bg, VLSTM_R3, 0xF38Cu, 0x8814u, 0xF3BFu, 0x8F6Fu,
                         0xB662u, 0xF3BFu, 0x8F6Fu, 0xBF00u, 0xBF00u);
                    pend_set((i & 2u) ? P_SV_NS : P_SV_S);
                    go(bg, "tz-two-lserr");
                } else {
                    enter("tz-two-wrong", bg, (i & 2u) ? P_SV_NS : P_SV_S);
                }
                CPACR = CPACR_ALL;
                NSV(CPACR) = CPACR_ALL;
                FPCAR = (uint32_t)s_buf; /* it may be outstanding */
                barrier();
            }
        }
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

/* ------------------------------------------------------------------ */
/* The unit for privileged code alone                                  */
/* ------------------------------------------------------------------ */

static void t_cp10(void)
{
    static const uint16_t vmov[] = {0xF38Cu, 0x8814u, 0xF3BFu, 0x8F6Fu,
                                    VMOV_S0, 0xDF00u, 0xBF00u};
    static const uint16_t vlstm[] = {0xF38Cu, 0x8814u, 0xF3BFu, 0x8F6Fu,
                                     VLSTM_R3, 0xDF00u, 0xBF00u};
    static const uint16_t frame[] = {0xF38Cu, 0x8814u, 0xF3BFu, 0x8F6Fu,
                                     0xDF00u, 0xBF00u};

    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t op = 0u; op < 3u; op++) {
            for (uint32_t i = 0u; i < 16u; i++) {
                const uint32_t cp = (i & 2u) ? CPACR_PRIV : CPACR_ALL;

                if (op == 1u && bg == NS_PSP) {
                    continue;
                }
                clean();
                FPCCR = ((i & 4u) ? LAZY : 0x80000004u) |
                        ((i & 8u) ? FP_TS : 0u);
                NSV(FPCCR) = (i & 4u) ? 0xC0000000u : 0x80000000u;
                fp_in_use(bg);
                /* SPSEL, and FPCA and SFPA: a frame has an FP half without an
                 * instruction for it. */
                s_in[12] = 0xEu | (i & 1u);
                ns_in[12] = 6u | (i & 1u);
                s_in[3] = (uint32_t)s_buf;
                if (bg == S_PSP) {
                    CPACR = cp;
                } else {
                    NSV(CPACR) = cp;
                }
                step(ALWAYS, ACT_NEXT, 0u, 0u);
                step(ALWAYS, ACT_READ, 0xE000EF34u, 0u);
                step(ALWAYS, ACT_PRIV, 0u, 0u);
                if (op == 2u) {
                    step(0u, ACT_FP_WORD, 0u, 0u);
                    step(1u, ACT_WRITE, 0xE000ED88u, CPACR_ALL);
                    step(1u, ACT_WRITE, 0xE002ED88u, CPACR_ALL);
                }
                step(4u, ACT_BAIL, 0u, 0u);
                if (op == 0u) {
                    code(bg, vmov, 8u);
                } else if (op == 1u) {
                    code(bg, vlstm, 8u);
                } else {
                    code(bg, frame, 6u);
                }
                MSR(primask, 0u);
                run(bg);
                CPACR = CPACR_ALL;
                NSV(CPACR) = CPACR_ALL;
                FPCAR = (uint32_t)s_buf; /* it may be outstanding */
                barrier();
                fp_now(0u);
                emit("tz-cp10-priv");
            }
        }
    }
    /* CONTROL's FPCA, and who may set it. */
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        for (uint32_t i = 0u; i < 4u; i++) {
            static const uint16_t hw[] = {0xF38Cu, 0x8814u, 0xF3BFu, 0x8F6Fu,
                                          0xF383u, 0x8814u, 0xF3BFu, 0x8F6Fu,
                                          0xF3EFu, 0x8214u, 0xDF00u, 0xBF00u};

            clean();
            NSACR = (i & 1u) ? 0u : 0xC00u;
            s_in[12] = ns_in[12] = (bg & 1u ? 2u : 0u) | (i >> 1);
            s_in[3] = ns_in[3] = (bg & 1u ? 0xEu : 0xCu) | (i >> 1);
            step(ALWAYS, ACT_NEXT, 0u, 0u);
            step(ALWAYS, ACT_PRIV, 0u, 0u);
            step(4u, ACT_BAIL, 0u, 0u);
            code(bg, hw, 12u);
            MSR(primask, 0u);
            run(bg);
            logv(bg < NS_MSP ? s_out[2] : ns_out[2]);
            emit("tz-control-fpca");
        }
    }
    /* VLSTM through the pc. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 2u; i++) {
            clean();
            fp_in_use(bg);
            step(ALWAYS, ACT_NEXT, 0u, 0u);
            step(4u, ACT_BAIL, 0u, 0u);
            code(bg, (const uint16_t[]){i ? 0xEC3Fu : 0xEC2Fu, 0x0A00u}, 2u);
            MSR(primask, 0u);
            go(bg, "tz-vlstm-pc");
        }
    }
}

/* What FPCCR says of the faults that could be taken. */
static void t_ready(void)
{
    /* Of each at one priority, over a handler at another's; and of what is
     * enabled in one state or in both. */
    for (uint32_t i = 0u; i < 48u; i++) {
        static const uint8_t shpr[] = {0x00u, 0xA0u, 0xC0u};
        const uint32_t p = shpr[i % 3u] * 0x01010101u;
        const uint32_t en = i / 3u % 4u;

        clean();
        AIRCR = KEY | (i >= 24u ? PRIS : 0u);
        prios();
        SHPR1 = p;
        NSV(SHPR1) = p;
        SHCSR = (en & 1u) ? FAULTS_S : 0u;
        NSV(SHCSR) = (en & 2u) ? FAULTS_NS : 0u;
        FPCCR = LAZY;
        step(0u, ACT_FP_WRITE, 0u, 0u);
        step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
        step(1u, ACT_READ, 0xE000EF34u, 0u);
        step(1u, ACT_READ, 0xE002EF34u, 0u);
        enter("tz-ready", S_PSP, i / 12u % 2u ? P_SV_NS : P_SV_S);
        fp_now(0u);
        emit("tz-ready-after");
    }
    /* And at a priority below 0. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 8u; i++) {
            const uint32_t nmi_ns = i & 1u;

            if (bg == NS_PSP && nmi_ns == 0u) {
                continue;
            }
            clean();
            AIRCR = KEY | (nmi_ns ? BFHFNMINS : 0u);
            FPCCR = LAZY;
            fp_in_use(bg);
            if ((i & 2u) != 0u) {
                MSR(faultmask, 1u);
            }
            if ((i & 4u) != 0u) {
                MSR(faultmask_ns, 1u);
            }
            s_in[2] = ns_in[2] = PENDNMISET;
            s_in[3] = ns_in[3] = (uint32_t)&ICSR;
            step(0u, ACT_READ, 0xE000EF34u, 0u);
            step(0u, ACT_READ, 0xE002EF34u, 0u);
            CODE(bg, 0x601Au, 0xF3BFu, 0x8F4Fu, 0xF3BFu, 0x8F6Fu, 0xBF00u);
            run(bg);
            ICSR = 1u << 30;
            MSR(faultmask, 0u);
            MSR(faultmask_ns, 0u);
            barrier();
            fp_now(0u);
            emit("tz-ready-neg");
        }
    }
}

/* ------------------------------------------------------------------ */
/* Below priority 0                                                    */
/* ------------------------------------------------------------------ */

static void t_masked(void)
{
    /* The Non-secure state's FAULTMASK, over which a HardFault still comes:
     * a stack past its limit, and memory that does not answer or that the
     * MPU refuses, with what says to ignore it and without. */
    for (uint32_t i = 0u; i < 32u; i++) {
        const uint32_t op = i & 3u;

        clean_all();
        AIRCR = KEY | ((i & 8u) ? PRIS : 0u);
        CCR = 0x200u | ((i & 4u) ? STKOFHFNMIGN | BFHFNMIGN : 0u);
        NSV(CCR) = CCR;
        MSR(faultmask_ns, (i & 16u) ? 0u : 1u);
        MSR(psplim_ns, top_of(NS_PSP) - (op == 0u ? 4u : 0x68u));
        ns_in[3] = op == 3u ? (uint32_t)ns_buf : HOLE + 0x100u;
        for (uint32_t n = 0u; n < 4u && (op != 2u || !LATE_ERRORS); n++) {
            step(n, ACT_SKIP, 0u, 0u);
        }
        step(4u, ACT_BAIL, 0u, 0u);
        if (op == 3u) {
            refuse(MPU_NS, (uint32_t)ns_buf, (uint32_t)ns_buf + 0x1Fu, 1u);
        }
        switch (op) {
        case 0u:
            CODE(NS_PSP, 0xB403u, 0xBC03u); /* push, pop {r0, r1} */
            break;
        case 2u:
            CODE(NS_PSP, STR_R2_R3 DSB_AFTER);
            break;
        default:
            CODE(NS_PSP, LDR_R2_R3 FORGET_R2);
            break;
        }
        MSR(primask, 0u);
        run(NS_PSP);
        MSR(faultmask_ns, 0u);
        NSV(MPU_CTRL) = 0u;
        CCR = NSV(CCR) = 0x200u;
        barrier();
        logv(CFSR);
        logv(NSV(CFSR));
        emit("tz-masked-ns");
    }
    /* An NMI's handler, and a HardFault's, whose state's MPU is off. */
    for (uint32_t i = 0u; i < 8u; i++) {
        const uint32_t bg = (i & 1u) ? NS_PSP : S_PSP;
        const uint32_t buf = (i & 1u) ? (uint32_t)ns_buf : (uint32_t)s_buf;

        clean_all();
        AIRCR = KEY | ((i & 1u) ? BFHFNMINS : 0u);
        ((volatile uint32_t *)buf)[0] = FILL;
        refuse(mpu_of(bg), buf, buf + 0x1Fu, 1u);
        s_in[2] = ns_in[2] = PENDNMISET;
        s_in[3] = ns_in[3] = (uint32_t)&ICSR;
        if ((i & 2u) != 0u) {
            SHCSR = 0u;
            NSV(SHCSR) = 0u;
        }
        step(0u, ACT_READ, buf, 0u);
        step(0u, ACT_WRITE, buf, 0x12345678u);
        step(0u, ACT_READ, buf, 0u);
        if ((i & 2u) != 0u) {
            step(0u, ACT_SKIP, 0u, 0u);
        }
        step(4u, ACT_BAIL, 0u, 0u);
        if ((i & 2u) != 0u) {
            CODE(bg, 0xDE00u);
        } else {
            CODE(bg, 0x601Au, 0xF3BFu, 0x8F4Fu, 0xF3BFu, 0x8F6Fu, 0xBF00u);
        }
        if ((i & 4u) != 0u) { /* and the other state's as well */
            refuse(mpu_of(bg ^ 2u), buf, buf + 0x1Fu, 1u);
        }
        MSR(primask, 0u);
        run(bg);
        MPU_CTRL = 0u;
        NSV(MPU_CTRL) = 0u;
        barrier();
        emit("tz-mpu-neg");
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
    /* The active bits of the Non-secure HardFault and NMI, from the Secure
     * state while they are: what is cleared, and what the return is then. */
    for (uint32_t i = 0u; i < 8u; i++) {
        static const uint32_t to[] = {0u, 0x04u, 0x20u, 0x24u};

        clean();
        AIRCR = KEY | BFHFNMINS;
        NSV(SHCSR) = 0u;
        MSR(primask, 0u);
        ns_in[2] = PENDNMISET;
        ns_in[3] = (uint32_t)&ICSR;
        step(0u, ACT_GATE, (uint32_t)gate_echo, OP_SHCSR | to[i & 3u]);
        step(0u, ACT_READ, 0xE000ED04u, 0u);
        step(0u, ACT_SKIP, 0u, 0u);
        step(1u, ACT_BAIL, 0u, 0u);
        if (i >= 4u) {
            CODE(NS_PSP, 0x601Au, 0xF3BFu, 0x8F4Fu, 0xF3BFu, 0x8F6Fu, 0xBF00u);
        } else {
            CODE(NS_PSP, 0xDE00u);
        }
        go(NS_PSP, "tz-active-ns");
    }
}

/* ------------------------------------------------------------------ */
/* Handlers, and the way back                                          */
/* ------------------------------------------------------------------ */

static void t_ways(void)
{
    /* The other stack pointer by the name that CONTROL decides, which in a
     * handler it does not. */
    for (uint32_t i = 0u; i < 4u; i++) {
        clean();
        MSR(control_ns, (i & 1u) ? 2u : 0u);
        MSR(psp_ns, TOP(ns_psp_stack) - 0x40u);
        step(0u, ACT_SP_NS, 0u, 0u);
        enter("tz-sp-ns-handler", (i & 2u) ? S_PSP : S_MSP, P_SV_S);
    }
    /* A handler whose exception is no longer active, and its return. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 4u; i++) {
            clean();
            prios();
            step(0u, ACT_READ, 0xE000ED04u, 0u);
            step(0u, ACT_WRITE, 0xE000ED24u,
                 (i & 1u) || bg == S_PSP ? FAULTS_NS : 0u);
            step(0u, ACT_READ, 0xE000ED04u, 0u);
            if ((i & 2u) != 0u) {
                step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
            }
            step(3u, ACT_BAIL, 0u, 0u);
            mend_faults(bg);
            enter("tz-inactive", bg, (i & 1u) ? P_SV_NS : P_SV_S);
        }
    }
    /* A return to a pc that would be a return, were it branched to. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 8u; i++) {
            static const uint32_t to[] = {0xFFFFFFBCu, 0xFFFFFFFCu,
                                          0xFEFFFFFEu, 0xF0000000u};

            clean();
            prios();
            if (i >= 4u) { /* to the handler below */
                step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
            }
            step(i >= 4u ? 1u : 0u, ACT_FRAME, 6u, to[i & 3u]);
            step(i >= 4u ? 2u : 1u, ACT_BAIL, 0u, 0u);
            enter("tz-ret-to-ret", bg, bg == S_PSP ? P_SV_S : P_SV_NS);
        }
    }
    /* The end of a function that was never called, from the state it would
     * have gone back to: the frame is there, and right or not. */
    for (uint32_t bg = 0u; bg < 2u; bg++) {
        for (uint32_t i = 0u; i < 5u; i++) {
            static const uint32_t psr[] = {0u, 0x00100000u, 1u, 0xBu,
                                           0x010001FFu};

            clean();
            s_in[4] = (uint32_t)s_back | 1u;
            s_in[5] = psr[i];
            s_in[3] = FNC_RETURN;
            step(0u, ACT_SKIP, 0u, 0u);
            step(1u, ACT_BAIL, 0u, 0u);
            CODE(bg, 0xB430u, BX_R3); /* push {r4, r5} */
            MSR(primask, 0u);
            go(bg, "tz-fnc-secure");
        }
    }
    /* Both magic values by an instruction that only branches. */
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        for (uint32_t i = 0u; i < 4u; i++) {
            static const uint32_t to[] = {FNC_RETURN, 0xFEFFFFFEu, 0xFFFFFFFDu,
                                          0xFFFFFFB8u};

            clean();
            s_in[3] = ns_in[3] = to[i];
            step(0u, ACT_SKIP, 0u, 0u);
            step(1u, ACT_BAIL, 0u, 0u);
            CODE(bg, MOV_PC_R3);
            MSR(primask, 0u);
            go(bg, "tz-mov-pc");
        }
    }
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

#define SECOND(r) REG((uint32_t)&(r) + 4u) /* of interrupts 32 to 63 */
#define SPARE 46u /* to 51: of no peripheral's, on an RP2350 */
#define SPARES 0xFC000u

static void t_second(void)
{
    static const uint32_t words[] = {0xE000E104u, 0xE000E108u, 0xE000E204u,
                                     0xE000E304u, 0xE000E384u, 0xE000E388u,
                                     0xE000E3BCu, 0xE000E42Cu, 0xE000E430u,
                                     0xE000E434u};

    /* The registers, and which are whose. */
    for (uint32_t i = 0u; i < sizeof(words) / sizeof(words[0]); i++) {
        for (uint32_t ns = 0u; ns < 2u; ns++) {
            clean();
            SECOND(NVIC_ITNS) = (ns != 0u ? 0x54000u : 0u);
            REG(words[i]) = SPARES;
            barrier();
            logv(REG(words[i]));
            logv(REG(words[i] + NS_VIEW));
            REG(words[i] + NS_VIEW) = 0xE0E0E0E0u & SPARES;
            barrier();
            logv(REG(words[i]));
            logv(REG(words[i] + NS_VIEW));
            SECOND(NVIC_ICER) = SPARES;
            SECOND(NVIC_ICPR) = SPARES;
            REG(0xE000E42Cu) = REG(0xE000E430u) = 0u;
            barrier();
            emit("tz-irq-second");
        }
    }
    /* Taken, one over the other. */
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        for (uint32_t i = 0u; i < 8u; i++) {
            clean();
            prios();
            SECOND(NVIC_ITNS) = (i & 1u ? 1u << (SPARE - 32u) : 0u) |
                                (i & 2u ? 1u << (SPARE + 5u - 32u) : 0u);
            *(volatile uint8_t *)(0xE000E400u + SPARE) = 0x80u;
            *(volatile uint8_t *)(0xE000E400u + SPARE + 5u) =
                (i & 4u) ? 0x40u : 0x80u;
            SECOND(NVIC_ISER) = SPARES;
            step(0u, ACT_WRITE, 0xE000E204u, 1u << (SPARE + 5u - 32u));
            step(ALWAYS, ACT_READ, 0xE000E304u, 0u);
            step(ALWAYS, ACT_READ, 0xE000E204u, 0u);
            SECOND(NVIC_ISPR) = 1u << (SPARE - 32u);
            enter("tz-irq-high", bg, 0u);
            SECOND(NVIC_ICER) = SPARES;
            SECOND(NVIC_ICPR) = SPARES;
            barrier();
        }
    }
    SECOND(NVIC_ITNS) = 0u;
    REG(0xE000E42Cu) = REG(0xE000E430u) = 0u;
    barrier();
    /* BASEPRI, under what the Non-secure PRIMASK comes to. */
    for (uint32_t i = 0u; i < 24u; i++) {
        static const uint8_t pri[] = {0x20u, 0x60u, 0x80u, 0xA0u};

        clean();
        AIRCR = KEY | (i & 4u ? PRIS : 0u);
        NVIC_IPR = pri[i & 3u];
        if (i < 8u) {
            MSR(primask_ns, 1u);
        } else if (i < 16u) {
            MSR(faultmask_ns, 1u);
        } else {
            MSR(basepri_ns, 0x20u);
        }
        MSR(basepri, i >= 16u ? 0xA0u : 0x40u);
        enter("tz-two-masks", S_PSP, P_IRQ_S);
        MSR(basepri, 0u);
        MSR(faultmask_ns, 0u);
    }
    /* The two SysTicks. */
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        for (uint32_t i = 0u; i < 4u; i++) {
            clean();
            prios();
            SYST_RVR = i == 0u ? TICKS(0x2000u) : 0xFFFFFFu;
            NSV(SYST_RVR) = i == 1u ? TICKS(0x2000u) : 0xFFFFFFu;
            SYST_CVR = 0u;
            NSV(SYST_CVR) = 0u;
            if (i >= 2u) { /* both, and neither far from the other */
                SYST_RVR = i == 2u ? TICKS(0x2000u) : TICKS(0x9000u);
                NSV(SYST_RVR) = i == 2u ? TICKS(0x9000u) : TICKS(0x2000u);
            }
            step(0u, ACT_WRITE, 0xE000E010u, 0u);
            step(0u, ACT_WRITE, 0xE002E010u, 0u);
            step(0u, ACT_SKIP, 0u, 0u);
            step(1u, ACT_WRITE, 0xE000E010u, 0u);
            step(1u, ACT_SKIP, 0u, 0u);
            CODE(bg, 0xB662u, 0xE7FEu); /* cpsie i; b . */
            barrier();
            SYST_CSR = i != 1u ? 7u : 0u;
            NSV(SYST_CSR) = i != 0u ? 7u : 0u;
            MSR(primask, bg < NS_MSP ? 1u : 0u);
            run(bg);
            SYST_CSR = 0u; /* a Non-secure handler stops its own alone */
            NSV(SYST_CSR) = 0u;
            emit("tz-systick");
            ICSR = PENDSTCLR;
            NSV(ICSR) = PENDSTCLR;
            barrier();
        }
    }
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */
/* The fault addresses                                                 */
/* ------------------------------------------------------------------ */

/* One register a state, and BFAR in one of them, as AIRCR.BFHFNMINS says. */
static void far_log(void)
{
    logv(CFSR);
    logv(NSV(CFSR));
    logv(SFSR);
    logv(MMFAR);
    logv(BFAR);
    logv(SFAR);
    logv(NSV(MMFAR));
    logv(NSV(BFAR));
    logv(NSV(SFAR));
}

/* A fault with an address: the SAU's, the MPUs' and the bus's. */
static void far_fault(uint32_t kind)
{
    const uint32_t bg = kind < 2u ? NS_PSP : S_PSP;
    static const uint32_t k_off[] = {0x40u, 0x44u, 0x48u, 0x4Cu};

    s_in[3] = ns_in[3] = k_off[kind] + (kind == 0u   ? S_MEMORY
                                        : kind == 1u ? (uint32_t)ns_buf
                                        : kind == 2u ? (uint32_t)s_buf
                                                     : HOLE);
    ns_nsteps = 0u;
    step(ALWAYS, ACT_NEXT, 0u, 0u);
    CODE(bg, LDR_R2_R3);
    MSR(primask, 0u);
    run(bg);
}

static void far_asked(void)
{
    static const uint32_t k_at[] = {0xE000ED34u, 0xE000ED38u, 0xE000EDE8u,
                                    0xE002ED34u, 0xE002ED38u, 0xE002EDE8u};

    for (uint32_t cfg = 0u; cfg < 2u; cfg++) {
        for (uint32_t a = 0u; a < 5u; a++) {
            for (uint32_t b = 0u; b < 5u; b++) {
                clean_all();
                faults(0u);
                AIRCR = KEY | (cfg ? BFHFNMINS : 0u);
                barrier();
                NSV(MMFAR) = 0x5A5A5A5Au; /* the one that keeps it */
                SFAR = 0xA5A5A5A5u;
                refuse(MPU_NS, (uint32_t)ns_buf + 0x40u,
                       (uint32_t)ns_buf + 0x5Fu, 1u);
                refuse(MPU_S, (uint32_t)s_buf + 0x40u,
                       (uint32_t)s_buf + 0x5Fu, 1u);
                if (a < 4u) {
                    far_fault(a);
                }
                far_log();
                if (b < 4u) {
                    far_fault(b);
                    far_log();
                }
                for (uint32_t i = 0u; a == b && i < 6u; i++) {
                    REG(k_at[i]) = 0x11111111u * (i + 1u);
                    barrier();
                    far_log();
                }
                emit("tz-far");
            }
        }
    }
    clean_all();
}

/* ------------------------------------------------------------------ */

static void sau(uint32_t n, uint32_t base, uint32_t limit)
{
    SAU_RNR = n;
    SAU_RLAR = 0u; /* or it is a region from there to where it was */
    SAU_RBAR = base;
    SAU_RLAR = limit;
    barrier();
}

static void t_places(void)
{
    /* Regions that end before they begin, and two of them over one place. */
    for (uint32_t i = 0u; i < 5u; i++) {
        clean_all();
        if (i == 0u) {
            sau(4u, AT(0x0E040u), AT(0x0E021u));
        } else if (i == 1u) {
            sau(4u, AT(0x0E040u), AT(0x0E001u));
        } else {
            sau(i == 2u ? 0u : 4u, AT(0x0E000u), AT(0x0E041u));
            sau(i == 3u ? 0u : 5u, AT(0x0E040u), AT(0x0E061u) | (i == 4u) << 1);
        }
        for (uint32_t a = AT(0x0E000u); a < AT(0x0E0A0u); a += 0x20u) {
            tt(a);
        }
        sau(0u, 0u, 0u);
        sau(4u, 0u, 0u);
        sau(5u, 0u, 0u);
        emit("tz-sau-odd");
    }
    far_asked();
    /* Where there is no code, by a branch of each kind. */
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        for (uint32_t i = 0u; i < 12u; i++) {
            static const uint32_t to[] = {
                HOLE + 0x101u, HOLE + 0x100u, S_HOLE + 1u, S_HOLE,
                0xE0001001u,   0xE0001000u,   0xF0000001u, 0xF0000000u,
                S_MEMORY + 1u, S_MEMORY,      0u /* a buffer of its own, */,
                0u /* which it may not run */,
            };
            const uint32_t buf =
                bg < NS_MSP ? (uint32_t)s_buf : (uint32_t)ns_buf;

            for (uint32_t op = 0u; op < (bg < NS_MSP ? 3u : 2u); op++) {
                static const uint16_t by[] = {BX_R3, BLX_R3, BXNS_R3};

                clean_all();
                faults(op == 1u ? 1u : 0u);
                s_in[3] = ns_in[3] = to[i];
                if (i >= 10u) {
                    s_in[3] = ns_in[3] = buf | (i & 1u);
                    region(mpu_of(bg), 0u, buf, buf + 0x1Fu, 3u);
                    mpu_of(bg)[0] = 5u;
                    barrier();
                }
                step(0u, ACT_SKIP, 0u, 0u);
                step(1u, ACT_BAIL, 0u, 0u);
                code(bg, &by[op], 1u);
                MSR(primask, 0u);
                go(bg, "tz-no-code");
            }
        }
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
    /* An instruction across two attributions. */
    for (uint32_t i = 0u; i < 5u; i++) {
        for (uint32_t op = 0u; op < 3u; op++) {
            for (uint32_t bg = 0u; bg < 4u; bg++) {
                static const uint32_t hw[] = {0xE97FE97Fu, 0x8000F3AFu,
                                              0xE97FF3AFu}; /* sg, nop.w */
                /* What is before and after: S, NS or NSC. */
                static const uint8_t what[] = {0x12u, 0x21u, 0x01u, 0x10u,
                                               0x02u};

                clean();
                REG(AT(0x0E01Cu)) = hw[op] << 16 | 0xBF00u;
                REG(AT(0x0E020u)) = hw[op] >> 16 | 0xDE00u << 16; /* udf */
                if ((what[i] >> 4) != 0u) {
                    sau(4u, AT(0x0E000u),
                        AT(0x0E001u) | ((what[i] >> 4) == 2u ? 2u : 0u));
                }
                if ((what[i] & 15u) != 0u) {
                    sau(5u, AT(0x0E020u),
                        AT(0x0E021u) | ((what[i] & 15u) == 2u ? 2u : 0u));
                }
                s_in[3] = ns_in[3] = AT(0x0E01Fu);
                step(0u, ACT_SKIP, 0u, 0u);
                step(1u, ACT_BAIL, 0u, 0u);
                /* from each state, and from the Secure one to the other */
                code(bg, (const uint16_t[]){bg == S_PSP ? BXNS_R3 : BX_R3},
                     1u);
                MSR(primask, 0u);
                run(bg);
                sau(4u, 0u, 0u);
                sau(5u, 0u, 0u);
                emit("tz-across");
            }
        }
    }
    REG(AT(0x0E01Cu)) = 0u;
    REG(AT(0x0E020u)) = 0u;
}

/* LDRT and its like: as an unprivileged access of the state it is in. */
static void t_unpriv(void)
{
    static const uint16_t ops[] = {0xF853u, 0xF843u, 0xF833u, 0xF803u};

    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t ap = 0u; ap < 8u; ap += 2u) {
            for (uint32_t i = 0u; i < 16u; i++) {
                const uint32_t op = i & 3u;
                const uint32_t far = i & 4u; /* the other state's memory */
                const uint32_t buf = (bg == S_PSP) != (far != 0u)
                                         ? (uint32_t)s_buf
                                         : (uint32_t)ns_buf;
                uint16_t hw[2];

                clean_all();
                for (uint32_t n = 0u; n < 4u; n++) {
                    s_buf[n] = ns_buf[n] = 0x61000000u + n;
                }
                region(MPU_S, 0u, buf, buf + 0x1Fu, ap);
                region(MPU_NS, 0u, buf, buf + 0x1Fu, ap ^ 4u);
                MPU_CTRL = (i & 8u) ? 5u : bg == S_PSP ? 0u : 5u;
                NSV(MPU_CTRL) = (i & 8u) ? 5u : bg == S_PSP ? 5u : 0u;
                s_in[3] = ns_in[3] = buf;
                hw[0] = ops[op];
                hw[1] = 0x2E00u;
                step(0u, ACT_SKIP, 0u, 0u);
                step(1u, ACT_BAIL, 0u, 0u);
                code(bg, hw, 2u);
                MSR(primask, 0u);
                run(bg);
                MPU_CTRL = 0u;
                NSV(MPU_CTRL) = 0u;
                barrier();
                logv(bg == S_PSP ? s_out[2] : ns_out[2]);
                logv(*(volatile uint32_t *)buf);
                emit("tz-unpriv");
            }
        }
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

/* ------------------------------------------------------------------ */

void ask_corners(void)
{
    t_lserr();
    t_two();
    t_cp10();
    t_ready();
    t_masked();
    t_ways();
    t_second();
    t_places();
    t_unpriv();
}
