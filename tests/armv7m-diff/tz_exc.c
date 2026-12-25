/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_exc.c - the questions about exceptions: entry and return, priorities,
 * faults, the frames of either state and the FP registers in them.
 */
#include "tz_ask.h"

/* ------------------------------------------------------------------ */
/* Entry and return                                                    */
/* ------------------------------------------------------------------ */

static void t_entry(void)
{
    static const uint8_t sets[] = {
        P_SV_S,
        P_SV_NS,
        P_SV_S | P_SV_NS,
        P_ST_S | P_SV_NS,
        P_ST_NS | P_SV_S,
        P_IRQ_S | P_IRQ_NS,
        P_IRQ_S | P_ST_NS | P_SV_S,
        P_IRQ_NS | P_ST_S | P_SV_NS,
    };

    for (uint32_t bg = 0u; bg < 4u; bg++) {
        for (uint32_t i = 0u; i < sizeof(sets); i++) {
            clean();
            prios();
            for (uint32_t k = 0u; k < 4u; k++) {
                step(k, ACT_CLOBBER, 0u, 0u);
            }
            enter("tz-entry", bg, sets[i]);
        }
    }
    /* One inside another, by a write of the handler's or by a gate. A
     * handler over this suite's own code clobbers nothing, but for a
     * Non-secure one over the Secure half, which has r4 to r11 kept. */
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        clean();
        prios();
        step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
        step(0u, ACT_CLOBBER, 0u, 0u);
        enter("tz-nested-same", bg, (bg & 1u) ? P_SV_S : P_SV_NS);
        clean();
        prios();
        step(0u, ACT_WRITE, 0xE002ED04u, PENDSTSET);
        step(1u, ACT_CLOBBER, 0u, 0u);
        enter("tz-nested-s-ns", bg, P_SV_S);
        clean();
        prios();
        step(0u, ACT_GATE, (uint32_t)gate_echo, OP_ICSR | (PENDSTSET >> 8));
        step(0u, ACT_CLOBBER, 0u, 0u);
        enter("tz-nested-ns-s", bg, P_SV_NS);
        /* ...and a third, of the first's state, in that. */
        clean();
        prios();
        step(0u, ACT_WRITE, 0xE000E200u, 2u);
        step(1u, ACT_GATE, (uint32_t)gate_echo, OP_ICSR | (PENDSTSET >> 8));
        step(1u, ACT_CLOBBER, 0u, 0u);
        enter("tz-nested-3", bg, P_SV_S);
        clean();
        prios();
        step(0u, ACT_GATE, (uint32_t)gate_echo, OP_ISPR | 1u);
        step(1u, ACT_WRITE, 0xE002ED04u, PENDSTSET);
        step(2u, ACT_CLOBBER, 0u, 0u);
        enter("tz-nested-3", bg, P_SV_NS);
        /* A function of the other state's, from a handler. */
        clean();
        step(0u, ACT_CALL_NS, (uint32_t)ns_specials, 0u);
        enter("tz-handler-calls-ns", bg, P_SV_S);
        clean();
        step(0u, ACT_GATE, (uint32_t)gate_echo, 0x1234u);
        enter("tz-handler-calls-s", bg, P_SV_NS);
    }
}

/* ------------------------------------------------------------------ */
/* Priorities                                                          */
/* ------------------------------------------------------------------ */

/* Is it taken? Of each exception at each priority, under one mask. */
static uint32_t taken(uint32_t state)
{
    static const uint8_t at[] = {0x00u, 0x10u, 0x30u, 0x40u, 0x70u, 0x80u,
                                 0x90u, 0xA0u, 0xC0u, 0xF0u};
    uint32_t got = 0u;
    const uint32_t nlog = ns_nlog;

    for (uint32_t i = 0u; i < sizeof(at) * 2u; i++) {
        volatile uint32_t *const icsr = (i & 1u) ? &NSV(ICSR) : &ICSR;

        ns_entries = 0u;
        SHPR3 = NSV(SHPR3) = (uint32_t)at[i / 2u] << 16;
        barrier();
        *icsr = PENDSVSET;
        barrier();
        if (state != 0u) {
            (void)call_ns((uint32_t)ns_nothing, 0u);
        }
        got |= (uint32_t)(ns_entries != 0u) << i;
        *icsr = PENDSVCLR;
        barrier();
    }
    ns_nlog = nlog;
    return got;
}

static void t_priority(void)
{
    static const uint32_t cfg[] = {0u, PRIS, BFHFNMINS, PRIS | BFHFNMINS};

    for (uint32_t i = 0u; i < 4u; i++) {
        clean();
        AIRCR = KEY | cfg[i] | 0x300u;
        NSV(AIRCR) = KEY | 0x500u;
        MSR(primask, 0u);
        logv(taken(0u));
        MSR(primask_ns, 1u);
        logv(taken(0u));
        MSR(primask_ns, 0u);
        for (uint32_t b = 0x10u; b < 0x100u; b += 0x30u) {
            MSR(basepri_ns, b);
            logv(taken(0u));
            MSR(basepri_ns, 0u);
            MSR(basepri, b);
            logv(taken(0u));
            MSR(basepri, 0u);
        }
        MSR(faultmask_ns, 1u);
        logv(taken(0u));
        MSR(faultmask_ns, 0u);
        MSR(faultmask, 1u);
        logv(taken(0u));
        MSR(faultmask, 0u);
        MSR(primask, 1u);
        logv(taken(1u));
        emit("tz-priority");
        /* The same priority, and what the group makes the same. */
        clean();
        AIRCR = KEY | cfg[i] | 0x700u;
        NSV(AIRCR) = KEY | 0x700u;
        SHPR3 = 0x20600000u;
        NSV(SHPR3) = 0x40100000u;
        NVIC_IPR = 0x00001030u;
        enter("tz-order", NS_MSP, 63u);
        clean();
        AIRCR = KEY | cfg[i];
        enter("tz-order", S_MSP, 63u);
        clean();
        AIRCR = KEY | cfg[i];
        SHPR3 = 0x80900000u;
        NSV(SHPR3) = 0x00100000u;
        NVIC_IPR = 0x00001090u;
        enter("tz-order", S_MSP, 63u);
    }
}

/* ------------------------------------------------------------------ */
/* Faults                                                              */
/* ------------------------------------------------------------------ */

/* What raises one, and in which contexts. */
static void t_faults(void)
{
    static const struct {
        const char *name;
        uint32_t bgs;
        uint32_t enc;
        uint32_t r3;
    } k[] = {
        {"tz-f-load-s", BGS_NS, LDR_R2_R3, AT(0x04000u)},
        {"tz-f-store-s", BGS_NS, STR_R2_R3, AT(0x04000u)},
        {"tz-f-load-nsc", BGS_NS, LDR_R2_R3, AT(0x0C000u)},
        {"tz-f-load-hole", BGS_S | BGS_NS, LDR_R2_R3, HOLE},
        {"tz-f-udf", BGS_S | BGS_NS, 0xDE00u, 0u},
        {"tz-f-svc", BGS_S | BGS_NS, 0xDF00u, 0u},
        {"tz-f-arm", BGS_S | BGS_NS, BX_R3, AT(0x10000u)},
        {"tz-f-to-s", BGS_NS, BX_R3, AT(0x04001u)},
        {"tz-f-to-ns", BGS_S, BX_R3, AT(0x10001u)},
        {"tz-f-xn", BGS_S | BGS_NS, BX_R3, 0xE0000001u},
        {"tz-f-ns-view", BGS_NS, LDR_R2_R3, 0xE002ED08u},
    };

    for (uint32_t cfg = 0u; cfg < 6u; cfg++) {
        for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            for (uint32_t bg = 0u; bg < 4u; bg++) {
                const uint16_t hw = (uint16_t)k[i].enc;

                if ((k[i].bgs & (1u << bg)) == 0u) {
                    continue;
                }
                clean();
                AIRCR = KEY | ((cfg & 1u) ? BFHFNMINS : 0u);
                if (cfg / 2u == 1u) { /* none of its own state's enabled */
                    SHCSR = 0u;
                    NSV(SHCSR) = 0u;
                }
                if (cfg / 2u == 2u) { /* SecureFault and the NS ones only */
                    SHCSR = 1u << 19;
                }
                step(0u, ACT_SKIP, 0u, 0u);
                step(1u, ACT_SKIP, 0u, 0u);
                s_in[3] = ns_in[3] = k[i].r3;
                code(bg, &hw, 1u);
                MSR(primask, 0u);
                go(bg, k[i].name);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Returns that are not                                                */
/* ------------------------------------------------------------------ */

/*
 * A function's return into the Secure state, refused for what the frame
 * says: at which instruction, and with sp where. The handler that is told
 * mends the frame, and the instruction is run again.
 */
static void fnc(uint32_t which)
{
    for (uint32_t bg = NS_MSP; bg <= NS_PSP; bg++) {
        clean();
        prios();
        step(0u, ACT_FNC, 1u, 0u);
        step(1u, ACT_FNC, 1u, 0u);
        switch (which) {
        case 0u: /* bx lr */
            CODE(bg, 0xB662u, 0xF3BFu, 0x8F6Fu, 0x4770u);
            break;
        case 1u: /* push {r4, lr}; pop {r4, pc} */
            CODE(bg, 0xB662u, 0xF3BFu, 0x8F6Fu, 0xB510u, 0xBD10u);
            break;
        case 2u: /* push {r4, lr}; pop.w {r4, pc} */
            CODE(bg, 0xB662u, 0xF3BFu, 0x8F6Fu, 0xB510u, 0xE8BDu, 0x8010u);
            break;
        default: /* push {lr}; ldr.w pc, [sp], #4 */
            CODE(bg, 0xB662u, 0xF3BFu, 0x8F6Fu, 0xB500u, 0xF85Du, 0xFB04u);
            break;
        }
        MSR(primask_ns, 1u);
        pend_set(P_SV_S);
        MSR(primask, 0u);
        go(bg, "tz-fnc-refused");
    }
}

static void t_returns(void)
{
    /* Not SPSEL nor Mode: another stack, and what is on it. */
    static const uint32_t bits[] = {
        0x00000001u, 0x00000002u, 0x00000010u, 0x00000020u, 0x00000040u,
        0x00000041u, 0x00000080u, 0x00000100u, 0x00800000u,
    };

    for (uint32_t i = 0u; i < sizeof(bits) / sizeof(bits[0]); i++) {
        for (uint32_t bg = S_PSP; bg < 4u; bg += 2u) {
            for (uint32_t who = 0u; who < 2u; who++) {
                clean();
                step(0u, ACT_LR_XOR, bits[i], 0u);
                step(1u, ACT_LR_XOR, bits[i], 0u); /* put right */
                step(2u, ACT_SKIP, 0u, 0u);
                enter("tz-ret-bits", bg, who ? P_SV_NS : P_SV_S);
            }
        }
    }
    /* The signature under the frame of Secure code. */
    for (uint32_t i = 0u; i < 3u; i++) {
        clean();
        prios();
        step(0u, ACT_GATE, (uint32_t)gate_echo, OP_ICSR | (PENDSTSET >> 8));
        step(1u, ACT_WRITE, TOP(s_psp_stack) - 0x48u,
             i == 0u ? 0xFEFA125Au : i == 1u ? 0u : 0xFEFA125Bu);
        step(2u, ACT_WRITE, TOP(s_psp_stack) - 0x48u, 0xFEFA125Bu);
        enter("tz-ret-signature", S_PSP, P_SV_NS);
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        fnc(i);
    }
}

/* ------------------------------------------------------------------ */
/* Floating point                                                      */
/* ------------------------------------------------------------------ */

static void t_fp(void)
{
    /* The registers in use by the context of each state, and a handler of
     * each: FPCCR's S, TS, LSPEN and CLRONRET. */
    static const uint32_t fpccr[] = {
        0xC0000000u, 0xC4000000u, 0x80000000u, 0x84000000u, 0xD0000000u,
        0xD4000000u, 0x40000000u,
    };

    for (uint32_t i = 0u; i < sizeof(fpccr) / sizeof(fpccr[0]); i++) {
        for (uint32_t bg = 0u; bg < 4u; bg++) {
            for (uint32_t k = 1u; k < 8u; k++) {
                const uint32_t set = k & 3u;

                if (set == 0u) {
                    continue;
                }
                clean();
                prios();
                FPCCR = fpccr[i];
                NSV(FPCCR) = 0x80000000u | (fpccr[i] & 0x40000000u);
                if (i == 4u) {
                    NSV(FPDSCR) = 0x03C00000u;
                    FPDSCR = 0x01000000u;
                }
                step(0u, ACT_FP_WRITE, 0u, 0u);
                step(1u, ACT_FP, 0u, 0u);
                /* Used by the context, or by its handlers alone. */
                if (k >= 4u) {
                    s_fp_load(S_FP);
                    MSR(control, 0u);
                } else if (bg < NS_MSP) {
                    s_fp_load(S_FP);
                } else {
                    call_ns((uint32_t)ns_fp_use, 0u);
                }
                enter("tz-fp", bg, set);
                fp_now(0u);
                emit("tz-fp-after");
                NSV(FPDSCR) = 0u;
                FPDSCR = 0u;
            }
        }
    }
    /* One handler after another of the same state's, or of the other's. */
    for (uint32_t i = 0u; i < 64u; i++) {
        const uint32_t bg = i & 3u;

        clean();
        prios();
        if (i & 32u) { /* and the unit off in between */
            step(0u, ACT_FP_WRITE, 0u, 0u);
            step(0u, ACT_WRITE, bg < NS_MSP ? 0xE000ED88u : 0xE002ED88u, 0u);
            step(1u, ACT_WRITE, 0xE000ED88u, 0xF00000u);
            step(1u, ACT_WRITE, 0xE002ED88u, 0xF00000u);
        }
        FPCCR = (i & 16u) ? 0xC4000000u : 0xC0000000u;
        NSV(FPCCR) = 0xC0000000u;
        step(0u, ACT_FP_WRITE, 0u, 0u);
        step(1u, ACT_FP, 0u, 0u);
        if (bg < NS_MSP) {
            s_fp_load(S_FP);
        } else {
            call_ns((uint32_t)ns_fp_use, 0u);
        }
        enter("tz-fp-chain", bg,
              ((i & 4u) ? P_ST_NS : P_ST_S) | ((i & 8u) ? P_SV_NS : P_SV_S));
        fp_now(0u);
        emit("tz-fp-after");
    }
    /* The unit kept from the Non-secure state. */
    for (uint32_t i = 0u; i < 4u; i++) {
        clean();
        NSACR = 0u;
        if (i >= 2u) {
            NSV(CPACR) = 0u;
        }
        for (uint32_t n = 0u; n < 4u; n++) {
            step(n, ACT_SKIP, 0u, 0u);
        }
        CODE(NS_MSP, 0xEEB0u, 0x0A40u); /* vmov s0, s0 */
        MSR(primask, 0u);
        go((i & 1u) ? NS_PSP : NS_MSP, "tz-fp-nsacr");
    }
    /* VLSTM and VLLDM, around a function of the other state's. */
    for (uint32_t i = 0u; i < 6u; i++) {
        clean();
        FPCCR = (i & 1u) ? 0xC4000000u : 0xC0000000u;
        for (uint32_t n = 0u; n < 64u; n++) {
            s_buf[n] = FILL;
        }
        if (i != 4u) {
            s_fp_load(S_FP);
        }
        s_vlstm(s_buf);
        logv(FPCCR);
        logv(NSV(FPCCR));
        logv(FPCAR);
        logv(MRS(control));
        if (i >= 2u) {
            call_ns((uint32_t)ns_fp_use, 0u);
        }
        logv(FPCCR);
        logv(MRS(control));
        s_vlldm(s_buf);
        logv(FPCCR);
        logv(MRS(control));
        s_fp_read(s_fp);
        log_fp(s_fp);
        log_stack(s_psp_stack);
        for (uint32_t n = 0u; n < 64u; n++) {
            logv(s_buf[n]);
        }
        emit("tz-vlstm");
    }
}

/* ------------------------------------------------------------------ */
/* Frames that cannot be                                               */
/* ------------------------------------------------------------------ */

/* The limits, from one that all fits above to one that nothing does. */
static void t_limits(void)
{
    static const uint8_t room[] = {0x68u, 0x48u, 0x40u, 0x28u,
                                   0x20u, 0x18u, 0x08u, 0u};

    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < sizeof(room); i++) {
            for (uint32_t who = 0u; who < 6u; who++) {
                const uint32_t lim = top_of(bg) - room[i];

                clean();
                prios();
                if (who >= 4u) { /* no UsageFault to say so */
                    SHCSR = 0u;
                    NSV(SHCSR) = 0u;
                } else if (who >= 2u) { /* one behind what is entered */
                    SHPR1 = 0x00E00000u;
                    NSV(SHPR1) = 0x00E00000u;
                }
                if (bg == S_PSP) {
                    MSR(psplim, lim);
                } else {
                    MSR(psplim_ns, lim);
                }
                mend_faults(bg);
                enter("tz-limit", bg, (who & 1u) ? P_SV_NS : P_SV_S);
            }
        }
    }
    /* On the Non-secure MSP, and one handler over another. */
    for (uint32_t i = 0u; i < sizeof(room); i++) {
        clean();
        prios();
        MSR(msplim_ns, TOP(ns_msp_stack) - room[i]);
        step(ALWAYS, ACT_MSR, SR_PSPLIM_NS, 0u);
        for (uint32_t k = 0u; k < 4u; k++) {
            step(k, ACT_SKIP, 0u, 0u);
        }
        CODE(NS_MSP, 0xB403u, 0xBC03u); /* push, pop {r0, r1} */
        MSR(primask, 0u);
        go(NS_MSP, "tz-limit-push");
    }
    /* CCR.STKOFHFNMIGN: a frame past the limit, where it is no fault. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < sizeof(room); i += 2u) {
            clean();
            AIRCR = KEY | (bg == NS_PSP ? BFHFNMINS : 0u);
            CCR |= STKOFHFNMIGN;
            NSV(CCR) |= STKOFHFNMIGN;
            if (bg == S_PSP) {
                MSR(psplim, top_of(bg) - room[i]);
                MSR(faultmask, 1u);
            } else {
                MSR(psplim_ns, top_of(bg) - room[i]);
                MSR(faultmask_ns, 1u);
            }
            s_in[2] = ns_in[2] = PENDNMISET;
            s_in[3] = ns_in[3] = (uint32_t)&ICSR;
            /* str r2, [r3]; dsb; isb */
            CODE(bg, 0x601Au, 0xF3BFu, 0x8F4Fu, 0xF3BFu, 0x8F6Fu, 0xBF00u);
            go(bg, "tz-limit-ignored");
        }
    }
    MSR(faultmask, 0u);
    MSR(faultmask_ns, 0u);
}

static void t_frames(void)
{
    /* On the way in. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t bad = 0u; bad < BAD_N; bad++) {
            for (uint32_t i = 0u; i < 6u; i++) {
                volatile uint32_t *const top = bg == S_PSP ? &s_top : &ns_top;

                if (bg == S_PSP && bad == BAD_STATE) {
                    continue;
                }
                clean_all();
                prios();
                faults(i / 2u);
                if (bad >= BAD_MPU) {
                    bad_mpu(bg, bad, 1u);
                } else {
                    *top = (bad == BAD_HOLE) ? HOLE + 0x100u : S_MEMORY;
                }
                step(ALWAYS, ACT_WRITE, 0xE000ED94u, 0u);
                if (bg == NS_PSP) {
                    step(ALWAYS, ACT_WRITE, 0xE002ED94u, 0u);
                }
                mend_faults(bg);
                enter("tz-stk", bg, (i & 1u) ? P_SV_NS : P_SV_S);
            }
        }
    }
    /* On the way out: by the handler that returns, or before it by one of
     * the other state's. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t bad = 0u; bad < BAD_N; bad++) {
            for (uint32_t i = 0u; i < 6u; i++) {
                const uint32_t ns = (bg == NS_PSP && (i & 1u)) ? 1u : 0u;

                if (bg == S_PSP && (bad == BAD_STATE || (i & 1u))) {
                    continue;
                }
                clean_all();
                prios();
                faults(i / 2u);
                if (bad >= BAD_MPU) {
                    bad_mpu(bg, bad, 0u);
                    step(0u, ACT_WRITE,
                         (bg == NS_PSP && ns == 0u) ? 0xE002ED94u : 0xE000ED94u,
                         5u);
                } else {
                    step(0u, ACT_MSR,
                         (bg == NS_PSP && ns == 0u) ? SR_PSP_NS : SR_PSP,
                         bad == BAD_HOLE ? HOLE + 0x100u : S_MEMORY);
                }
                step(1u, ACT_WRITE, 0xE000ED94u, 0u);
                if (bg == NS_PSP) {
                    step(1u, ACT_WRITE, 0xE002ED94u, 0u);
                }
                step(1u, ACT_MEND, top_of(bg), 0u);
                step(2u, ACT_MEND, top_of(bg), 0u);
                enter("tz-unstk", bg, ns ? P_SV_NS : P_SV_S);
            }
        }
    }
    /* The same, with another to be entered before it comes to that. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t bad = 0u; bad < BAD_N; bad++) {
            for (uint32_t i = 0u; i < 12u; i++) {
                const uint32_t by_ns = i & 1u;
                const uint32_t to_ns = (i >> 1) & 1u;
                const uint32_t s = bg == S_PSP;

                if (s && (bad == BAD_STATE || by_ns)) {
                    continue;
                }
                clean_all();
                prios();
                faults(i / 4u);
                step(ALWAYS, ACT_WRITE, 0xE000ED94u, 0u);
                if (bad >= BAD_MPU) {
                    bad_mpu(bg, bad, 0u);
                    step(0u, ACT_WRITE,
                         (s || by_ns) ? 0xE000ED94u : 0xE002ED94u, 5u);
                } else {
                    step(0u, ACT_MSR, (s || by_ns) ? SR_PSP : SR_PSP_NS,
                         bad == BAD_HOLE ? HOLE + 0x100u : S_MEMORY);
                }
                step(1u, ACT_READ, 0xE000ED28u, 0u);
                step(1u, ACT_READ, 0xE000ED24u, 0u);
                step(1u, ACT_READ, 0xE002ED28u, 0u);
                step(1u, ACT_READ, 0xE002ED24u, 0u);
                step(1u, ACT_WRITE, 0xE002ED94u, 0u);
                if (!s || !to_ns) {
                    step(1u, ACT_MSR, (s || to_ns) ? SR_PSP : SR_PSP_NS,
                         ((s ? s_top : ns_top) & ~7u) - 0x20u);
                }
                step(ALWAYS, ACT_MEND, top_of(bg), 0u);
                enter("tz-unstk-chain", bg,
                      (by_ns ? P_ST_NS : P_ST_S) | (to_ns ? P_SV_NS : P_SV_S));
            }
        }
    }
    /* The same of a Secure frame that a Non-secure handler returns to, and
     * with a signature that is not the one the return asks for. */
    for (uint32_t bad = BAD_STATE; bad < BAD_N; bad++) {
        for (uint32_t i = 0u; i < 15u; i++) {
            clean_all();
            prios();
            faults((i / 3u) % 3u);
            step(ALWAYS, ACT_WRITE, 0xE000ED94u, 0u);
            if (i >= 9u) {
                if (i < 12u) {
                    s_fp_load(S_FP);
                }
                step(0u, ACT_FP_WRITE, 0u, 0u);
                step(1u, ACT_FP, 0u, 0u);
            }
            if (bad == BAD_STATE) {
                step(0u, ACT_LR_XOR, 0x10u, 0u);
                step(1u, ACT_LR_XOR, 0x10u, 0u);
            } else {
                bad_mpu(S_PSP, bad, 0u);
                step(0u, ACT_GATE, (uint32_t)gate_echo, OP_MPU | 5u);
            }
            enter("tz-unstk-sig", S_PSP,
                  P_ST_NS | ((i % 3u) == 0u ? 0u
                             : (i % 3u) == 1u ? P_SV_S : P_SV_NS));
        }
    }
    /* And of one whose xPSR says another mode. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 16u; i++) {
            const uint32_t ns = bg == NS_PSP ? 1u : 0u;

            clean_all();
            prios();
            faults((i / 4u) % 3u);
            if (i >= 12u) {
                if (ns) {
                    call_ns((uint32_t)ns_fp_use, 0u);
                } else {
                    s_fp_load(S_FP);
                }
                step(0u, ACT_FP_WRITE, 0u, 0u);
                step(1u, ACT_FP, 0u, 0u);
            }
            step(0u, ACT_FRAME, 7u, 0x61000003u);
            step(0u, ACT_FRAME, 0u, 0x0BAD0000u);
            step((i & 2u) ? 1u : 2u, ACT_FRAME, 7u, 0x61000000u);
            enter("tz-unstk-mode", bg,
                  (ns ? P_ST_NS : P_ST_S) |
                      ((i & 1u) ? (ns ? P_SV_NS : P_SV_S) : 0u));
        }
    }
    /* The FP half of a frame that cannot be gone back to. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t bad = 0u; bad < BAD_N; bad++) {
            for (uint32_t i = 0u; i < 4u; i++) {
                const uint32_t s = bg == S_PSP;

                if (bad == BAD_STATE && s) {
                    continue;
                }
                clean_all();
                prios();
                FPCCR = (i & 2u) ? 0xC4000000u : 0xC0000000u;
                NSV(FPCCR) = 0xC0000000u;
                if (s) {
                    s_fp_load(S_FP);
                } else {
                    call_ns((uint32_t)ns_fp_use, 0u);
                }
                step(ALWAYS, ACT_WRITE, 0xE000ED94u, 0u);
                step(0u, ACT_FP_WRITE, 0u, 0u);
                if (bad >= BAD_MPU) {
                    bad_mpu(bg, bad, 0u);
                    step(0u, ACT_WRITE, s ? 0xE000ED94u : 0xE002ED94u, 5u);
                } else {
                    step(0u, ACT_MSR, s ? SR_PSP : SR_PSP_NS,
                         bad == BAD_HOLE ? HOLE + 0x100u : S_MEMORY);
                }
                step(1u, ACT_FP, 0u, 0u);
                step(ALWAYS, ACT_WRITE, 0xE002ED94u, 0u);
                step(ALWAYS, ACT_MEND, top_of(bg), 0u);
                enter("tz-unstk-fp", bg, P_ST_S | ((i & 1u) ? P_SV_S : 0u));
            }
        }
    }
    clean_all();
    /* A vector that cannot be had. */
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        for (uint32_t i = 0u; i < 3u; i++) {
            clean();
            prios();
            AIRCR = KEY | (i == 2u ? BFHFNMINS : 0u);
            NSV(VTOR) = (i == 1u) ? HOLE & ~0x3FFu : (uint32_t)s_vectors;
            step(0u, ACT_WRITE, 0xE002ED08u, (uint32_t)ns_vectors);
            step(0u, ACT_READ, 0xE000ED24u, 0u);
            enter("tz-vector", bg, P_SV_NS);
        }
        clean();
        prios();
        NSV(VTOR) = (uint32_t)s_vectors;
        step(1u, ACT_WRITE, 0xE002ED08u, (uint32_t)ns_vectors);
        enter("tz-vector-tail", bg, P_ST_S | P_SV_NS);
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

/* ------------------------------------------------------------------ */
/* BLXNS, and the way back from it                                     */
/* ------------------------------------------------------------------ */

static void t_calls(void)
{
    for (uint32_t bad = 0u; bad < 8u; bad++) {
        for (uint32_t i = 0u; i < 3u; i++) {
            clean_all();
            faults(i);
            switch (bad) {
            case 0u:
                s_top = HOLE + 0x100u;
                break;
            case 1u:
                s_top = HOLE + 4u; /* the first of the two words only */
                break;
            case 2u:
                refuse(MPU_S, TOP(s_psp_stack) - 0x20u, TOP(s_psp_stack) - 1u,
                       1u);
                break;
            case 3u:
                s_top -= 0x1Cu;
                refuse(MPU_S, TOP(s_psp_stack) - 0x20u, TOP(s_psp_stack) - 1u,
                       1u);
                break;
            case 4u:
                MSR(psplim, TOP(s_psp_stack));
                break;
            case 5u:
                s_top -= 4u;
                MSR(psplim, TOP(s_psp_stack) - 8u);
                break;
            case 6u:
                MSR(psplim, TOP(s_psp_stack) - 8u);
                break;
            default: /* and what a handler returns to lr by */
                s_fp_load(S_FP);
                break;
            }
            s_in[3] = (uint32_t)ns_nothing & ~1u;
            step(ALWAYS, ACT_WRITE, 0xE000ED94u, 0u);
            step(ALWAYS, ACT_MSR, SR_PSPLIM, 0u);
            mend_faults(S_PSP);
            CODE(S_PSP, BLXNS_R3);
            MSR(primask, 0u);
            go(S_PSP, "tz-blxns-stk");
        }
    }
    /* The other end. A SecureFault in the function has the stack moved, and
     * the return finds it so. */
    for (uint32_t bad = 0u; bad < 5u; bad++) {
        for (uint32_t i = 0u; i < 3u; i++) {
            const uint32_t top = TOP(s_psp_stack);

            clean_all();
            code(NS_MSP, (const uint16_t[]){0x6822u, 0xBF00u, 0xBF00u, 0x4770u},
                 4u); /* ldr r2, [r4]; nop; nop; bx lr */
            s_in[3] = (uint32_t)ns_stub;
            s_in[4] = S_MEMORY;
            step(0u, ACT_FRAME, 6u, (uint32_t)ns_stub + 2u);
            if (i == 1u) {
                step(0u, ACT_WRITE, 0xE000ED24u, 0u);
            } else if (i == 2u) {
                step(0u, ACT_WRITE, 0xE000ED18u, 0xE0E0E0E0u);
            }
            switch (bad) {
            case 0u:
                step(0u, ACT_MSR, SR_PSP, HOLE + 0x100u);
                break;
            case 1u:
                step(0u, ACT_MSR, SR_PSP, HOLE - 4u);
                break;
            case 2u:
                refuse(MPU_S, top - 0x20u, top - 1u, 0u);
                step(0u, ACT_WRITE, 0xE000ED94u, 5u);
                break;
            case 3u: /* the second word's alone */
                s_top = top - 0x1Cu;
                refuse(MPU_S, top - 0x20u, top - 1u, 0u);
                step(0u, ACT_MSR, SR_PSP, top - 0x24u);
                step(0u, ACT_WRITE, 0xE000ED94u, 5u);
                break;
            default: /* a handler's */
                step(0u, ACT_WRITE, top - 4u, 0x0000000Bu);
                break;
            }
            step(1u, ACT_WRITE, 0xE000ED94u, 0u);
            step(1u, ACT_WRITE, top - 4u, 0u);
            step(1u, ACT_MSR, SR_PSP, bad == 3u ? top - 0x24u : top - 8u);
            CODE(S_PSP, BLXNS_R3);
            MSR(primask, 0u);
            go(S_PSP, "tz-fnc-stk");
        }
    }
    mpu_clear(MPU_S);
}

/* ------------------------------------------------------------------ */
/* The FPU refused                                                     */
/* ------------------------------------------------------------------ */

static void t_fp_refused(void)
{
    /* On the way in: the unit taken back from the Non-secure state, or its
     * own state's CPACR, with nothing left for later. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t how = 0u; how < 4u; how++) {
            for (uint32_t i = 0u; i < 6u; i++) {
                clean();
                prios();
                s_top -= 0xA0u;
                ns_top -= 0xA0u;
                fp_in_use(bg);
                FPCCR = (FPCCR & 0x3FFFFFFFu) | ((how & 1u) ? 0xC0000000u
                                                            : 0x80000000u);
                faults(i / 2u);
                if (how < 2u) {
                    NSACR = 0u;
                } else if (bg == S_PSP) {
                    CPACR = 0u;
                } else {
                    NSV(CPACR) = 0u;
                }
                step(1u, ACT_WRITE, 0xE000ED88u, 0xF00000u);
                step(1u, ACT_WRITE, 0xE002ED88u, 0xF00000u);
                step(1u, ACT_WRITE, 0xE000ED8Cu, 0xC00u);
                enter("tz-fp-in", bg, (i & 1u) ? P_SV_NS : P_SV_S);
                CPACR = 0xF00000u;
                logv(CPACR & 0xF00000u);
                emit("tz-fp-in-after");
            }
        }
    }
    /* On the way out, of registers that were saved. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t how = 0u; how < 3u; how++) {
            for (uint32_t i = 0u; i < 6u; i++) {
                clean();
                prios();
                s_top -= 0xA0u;
                ns_top -= 0xA0u;
                FPCCR = 0x80000004u | ((i & 1u) ? 0x04000000u : 0u);
                fp_in_use(bg);
                faults(i / 2u);
                step(0u, ACT_WRITE, how == 0u ? 0xE000ED8Cu
                                    : bg == S_PSP ? 0xE000ED88u
                                                  : 0xE002ED88u,
                     0u);
                if (how == 2u) { /* put back at once */
                    step(0u, ACT_WRITE,
                         bg == S_PSP ? 0xE000ED88u : 0xE002ED88u, 0xF00000u);
                    step(0u, ACT_FP_WORD, 0u, 0u);
                }
                step(1u, ACT_WRITE, 0xE000ED88u, 0xF00000u);
                step(1u, ACT_WRITE, 0xE002ED88u, 0xF00000u);
                step(1u, ACT_WRITE, 0xE000ED8Cu, 0xC00u);
                enter("tz-fp-out", bg, P_SV_S);
                CPACR = 0xF00000u;
                fp_now(0u);
                emit("tz-fp-out-after");
            }
        }
    }
    /* A reservation outstanding where there is another to be made. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 6u; i++) {
            const uint32_t ns = i & 1u;

            clean();
            prios();
            fp_in_use(bg);
            faults(i / 2u);
            step(0u, ACT_MSR, SR_CONTROL, 4u); /* FPCA, and no access */
            step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
            step(ALWAYS, ACT_READ, 0xE000EF34u, 0u);
            enter("tz-fp-twice", bg, ns ? P_SV_NS : P_SV_S);
            fp_now(0u);
            emit("tz-fp-twice-after");
        }
    }
    /* ...and where a return, or CLRONRET, is about to lose it. */
    for (uint32_t i = 0u; i < 3u; i++) {
        clean();
        prios();
        fp_in_use(S_PSP);
        faults(i);
        step(0u, ACT_WRITE, 0xE000ED04u, PENDSTSET);
        step(1u, ACT_LR_XOR, 0x10u, 0u);
        step(2u, ACT_LR_XOR, 0x10u, 0u);
        enter("tz-fp-lserr", S_PSP, P_SV_NS);
        fp_now(0u);
        emit("tz-fp-lserr-after");
        clean();
        prios();
        FPCCR |= 1u << 28;
        fp_in_use(S_PSP);
        faults(i);
        step(0u, ACT_MSR, SR_CONTROL, 4u);
        enter("tz-fp-clronret", S_PSP, P_SV_NS);
        fp_now(0u);
        emit("tz-fp-clronret-after");
    }
}

/* The lazy save itself: of the registers of `bg`, for a handler of either
 * state, to where they cannot go. */
static void t_fp_lazy(void)
{
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        const uint32_t s = bg == S_PSP;
        const uint32_t buf = s ? (uint32_t)s_buf : (uint32_t)ns_buf;
        const uint32_t fpcar = s ? 0xE000EF38u : 0xE002EF38u;

        for (uint32_t bad = 0u; bad < 6u; bad++) {
            for (uint32_t i = 0u; i < 10u; i++) {
                const uint32_t by = (i & 1u) ? 1u : 0u; /* the NS one */
                uint32_t to = buf;

                if (s && bad == BAD_STATE) {
                    continue;
                }
                clean_all();
                prios();
                for (uint32_t n = 0u; n < 64u; n++) {
                    s_buf[n] = ns_buf[n] = FILL;
                }
                FPCCR = 0xC0000004u | ((i & 2u) ? 0x04000000u : 0u);
                fp_in_use(bg);
                faults(i / 2u == 4u ? 1u : i / 2u < 3u ? i / 2u : 0u);
                switch (bad) {
                case BAD_HOLE:
                    to = HOLE + 0x100u;
                    break;
                case BAD_STATE:
                    to = S_MEMORY;
                    break;
                case BAD_MPU:
                    refuse(mpu_of(bg), buf, buf + 0x9Fu, 0u);
                    break;
                case BAD_MPU_HALF:
                    refuse(mpu_of(bg), buf + 0x20u, buf + 0x3Fu, 0u);
                    break;
                case 4u: /* the Secure state's own unit, or its loan */
                    step(0u, ACT_WRITE, s ? 0xE000ED88u : 0xE000ED8Cu, 0u);
                    break;
                default:
                    step(0u, ACT_WRITE, s ? 0xE000ED88u : 0xE002ED88u, 0u);
                    break;
                }
                step(0u, ACT_WRITE, fpcar, to);
                if (bad == BAD_MPU || bad == BAD_MPU_HALF) {
                    step(0u, ACT_WRITE, s ? 0xE000ED94u : 0xE002ED94u, 5u);
                }
                if (i / 2u == 3u) { /* disabled since */
                    step(0u, ACT_WRITE, 0xE000ED24u, 0u);
                    step(0u, ACT_WRITE, 0xE002ED24u, 0u);
                } else if (i / 2u == 4u) { /* or enabled */
                    step(0u, ACT_WRITE, 0xE000ED24u, FAULTS_S);
                    step(0u, ACT_WRITE, 0xE002ED24u, FAULTS_NS);
                }
                step(by, ACT_READ, 0xE000EF34u, 0u);
                step(by, ACT_FP_WORD, 0u, 0u);
                step(by, ACT_READ, 0xE000EF34u, 0u);
                step(by + 1u, ACT_READ, 0xE000EF34u, 0u);
                step(by + 1u, ACT_WRITE, 0xE000ED88u, 0xF00000u);
                step(by + 1u, ACT_WRITE, 0xE002ED88u, 0xF00000u);
                step(by + 1u, ACT_WRITE, 0xE000ED8Cu, 0xC00u);
                step(by + 1u, ACT_WRITE, 0xE000ED94u, 0u);
                step(by + 1u, ACT_WRITE, 0xE002ED94u, 0u);
                step(by + 1u, ACT_WRITE, fpcar, buf);
                enter("tz-lazy", bg, by ? P_ST_S | P_SV_NS : P_SV_S);
                CPACR = 0xF00000u;
                NSV(CPACR) = 0xF00000u;
                logv(CFSR);
                logv(NSV(CFSR));
                logv(HFSR);
                logv(SFSR);
                fp_now(0u);
                for (uint32_t n = 0u; n < 40u; n += 8u) {
                    logv(((volatile uint32_t *)buf)[n]);
                }
                emit("tz-lazy-after");
            }
        }
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

/* VLSTM and VLLDM, where they are refused: r3 is the address. */

static void t_vlstm(void)
{
#define VLSTM_THEN VLSTM_R3 DSB_AFTER
#define L(n, stores) ((n) + (stores)*DSB_LEN)
    static const uint16_t k[][8u + DSB_LEN] = {
        {VMOV_S0, VLSTM_THEN},
        {VMOV_S0, VLLDM_R3},
        {VMOV_S0, VLSTM_THEN, VLLDM_R3},
        {VMOV_S0, VLSTM_THEN, VLSTM_R3},
        {VMOV_S0, VLSTM_THEN, VMOV_S0},
        {VMOV_S0, VLSTM_THEN, VMOV_S0, VLLDM_R3},
        {VLSTM_THEN},
        {VLLDM_R3},
    };
    static const uint8_t len[] = {L(4u, 1u), 4u, L(6u, 1u), L(6u, 1u),
                                  L(6u, 1u), L(8u, 1u), L(2u, 1u), 2u};
#undef L

    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t op = 0u; op < sizeof(len); op++) {
            for (uint32_t at = 0u; at < 6u; at++) {
                for (uint32_t cc = 0u; cc < 4u; cc++) {
                    if (bg == NS_PSP && (at != 0u || cc != 0u)) {
                        continue;
                    }
                    clean_all();
                    for (uint32_t n = 0u; n < 64u; n++) {
                        s_buf[n] = 0x61000000u + n;
                    }
                    s_fp_load(S_FP);
                    FPCCR = 0x80000004u | ((cc & 1u) ? 0x40000000u : 0u) |
                            ((cc & 2u) ? 0x04000000u : 0u);
                    s_in[3] = ns_in[3] = (uint32_t)s_buf;
                    switch (at) {
                    case 1u:
                        s_in[3] += 4u;
                        break;
                    case 2u:
                        s_in[3] = HOLE + 0x100u;
                        break;
                    case 3u:
                        refuse(MPU_S, (uint32_t)s_buf, (uint32_t)s_buf + 0x9Fu,
                               1u);
                        break;
                    case 4u:
                        refuse(MPU_S, (uint32_t)s_buf + 0x20u,
                               (uint32_t)s_buf + 0x3Fu, 1u);
                        break;
                    case 5u: /* off, once the first of them has used it */
                        step(0u, ACT_WRITE, 0xE000ED88u, 0u);
                        break;
                    default:
                        break;
                    }
                    for (uint32_t n = 0u; n < 4u; n++) {
                        if (at != 5u || n != 0u) {
                            step(n, ACT_SKIP, 0u, 0u);
                        }
                    }
                    step(ALWAYS, ACT_READ, 0xE000EF34u, 0u);
                    code(bg, k[op], len[op]);
                    if (at == 5u) {
                        CPACR = 0u;
                    }
                    MSR(primask, 0u);
                    run(bg);
                    CPACR = 0xF00000u;
                    barrier();
                    logv(FPCCR);
                    logv(FPCAR);
                    MPU_CTRL = 0u;
                    FPCAR = (uint32_t)s_buf; /* it may be outstanding */
                    barrier();
                    fp_now(0u);
                    for (uint32_t n = 0u; n < 40u; n += 8u) {
                        logv(s_buf[n]);
                    }
                    emit("tz-vlstm-one");
                }
            }
        }
    }
    mpu_clear(MPU_S);
}

/* ------------------------------------------------------------------ */
/* Below priority 0                                                    */
/* ------------------------------------------------------------------ */

static void t_negative(void)
{
    /* The NMI, from everywhere and under each mask. */
    for (uint32_t cfg = 0u; cfg < 4u; cfg++) {
        for (uint32_t bg = 0u; bg < 4u; bg++) {
            for (uint32_t m = 0u; m < 5u; m++) {
                clean();
                prios();
                AIRCR = KEY | ((cfg & 1u) ? BFHFNMINS : 0u) |
                        ((cfg & 2u) ? PRIS : 0u);
                MSR(primask, 0u);
                switch (m) {
                case 1u:
                    MSR(faultmask, 1u);
                    break;
                case 2u:
                    MSR(faultmask_ns, 1u);
                    break;
                case 3u:
                    MSR(primask, 1u);
                    MSR(primask_ns, 1u);
                    break;
                case 4u:
                    MSR(faultmask, 1u);
                    MSR(faultmask_ns, 1u);
                    break;
                default:
                    break;
                }
                s_in[2] = ns_in[2] = PENDNMISET;
                s_in[3] = ns_in[3] = (uint32_t)&ICSR;
                step(0u, ACT_READ, 0xE000ED24u, 0u);
                step(0u, ACT_READ, 0xE002ED24u, 0u);
                step(0u, ACT_CLOBBER, 0u, 0u);
                CODE(bg, 0x601Au, 0xF3BFu, 0x8F4Fu, 0xF3BFu, 0x8F6Fu, 0xBF00u);
                run(bg);
                logv(ns_entries);
                logv(ICSR & 0xC0000000u);
                logv(MRS(faultmask));
                logv(MRS(faultmask_ns));
                ICSR = 1u << 30; /* PENDNMICLR */
                barrier();
                MSR(faultmask, 0u);
                emit("tz-nmi");
            }
        }
    }
    /* A HardFault of each state, and in it the NMI, a FAULTMASK, or the
     * other state's own fault. */
    for (uint32_t cfg = 0u; cfg < 2u; cfg++) {
        for (uint32_t bg = 0u; bg < 4u; bg++) {
            for (uint32_t w = 0u; w < 5u; w++) {
                clean();
                AIRCR = KEY | (cfg ? BFHFNMINS : 0u);
                SHCSR = 0u;
                NSV(SHCSR) = 0u;
                step(0u, ACT_SKIP, 0u, 0u);
                step(0u, ACT_READ, 0xE000ED24u, 0u);
                step(0u, ACT_READ, 0xE002ED24u, 0u);
                switch (w) {
                case 0u:
                    step(0u, ACT_WRITE, 0xE000ED04u, PENDNMISET);
                    step(1u, ACT_READ, 0xE000ED24u, 0u);
                    step(1u, ACT_READ, 0xE002ED24u, 0u);
                    break;
                case 1u:
                    step(0u, ACT_MSR, SR_FAULTMASK, 1u);
                    step(0u, ACT_WRITE, 0xE000ED04u, PENDNMISET);
                    break;
                case 2u:
                    step(0u, ACT_MSR, SR_FAULTMASK_NS, 1u);
                    break;
                case 3u: /* the active bits, which can only be cleared */
                    step(0u, ACT_WRITE, 0xE002ED24u, 0u);
                    step(0u, ACT_READ, 0xE000ED24u, 0u);
                    step(0u, ACT_READ, 0xE002ED24u, 0u);
                    break;
                default:
                    step(0u, ACT_WRITE, 0xE002ED24u, 0x24u);
                    step(0u, ACT_READ, 0xE000ED24u, 0u);
                    step(0u, ACT_READ, 0xE002ED24u, 0u);
                    break;
                }
                CODE(bg, 0xDE00u);
                MSR(primask, 0u);
                run(bg);
                logv(MRS(faultmask));
                logv(MRS(faultmask_ns));
                MSR(faultmask, 0u);
                MSR(faultmask_ns, 0u);
                ICSR = 1u << 30;
                barrier();
                emit("tz-hardfault");
            }
        }
    }
    /* The NMI's own bit, from the NMI. */
    for (uint32_t cfg = 0u; cfg < 2u; cfg++) {
        for (uint32_t w = 0u; w < 3u; w++) {
            clean();
            AIRCR = KEY | (cfg ? BFHFNMINS : 0u);
            MSR(primask, 0u);
            s_in[2] = PENDNMISET;
            s_in[3] = (uint32_t)&ICSR;
            step(0u, ACT_WRITE, w < 2u ? 0xE002ED24u : 0xE000ED24u,
                 w == 1u ? 0x20u : 0u);
            step(0u, ACT_READ, 0xE000ED24u, 0u);
            step(0u, ACT_READ, 0xE002ED24u, 0u);
            CODE(S_PSP, 0x601Au, 0xF3BFu, 0x8F4Fu, 0xF3BFu, 0x8F6Fu, 0xBF00u);
            go(S_PSP, "tz-nmi-active");
        }
    }
    /* CCR.BFHFNMIGN, and MPU_CTRL.HFNMIENA: what an access does where a
     * fault could not be taken. */
    for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
        for (uint32_t i = 0u; i < 4u; i++) {
            clean_all();
            AIRCR = KEY | (bg == NS_PSP ? BFHFNMINS : 0u);
            CCR |= BFHFNMIGN;
            for (uint32_t n = 0u; n < 64u; n++) {
                s_buf[n] = ns_buf[n] = 0x61000000u + n;
            }
            s_in[3] = ns_in[3] = HOLE + 0x100u;
            if ((i & 2u) != 0u) {
                s_in[3] = (uint32_t)s_buf;
                ns_in[3] = (uint32_t)ns_buf;
                refuse(mpu_of(bg), bg == S_PSP ? s_in[3] : ns_in[3],
                       (bg == S_PSP ? s_in[3] : ns_in[3]) + 0x1Fu, 1u);
            }
            if (bg == S_PSP) {
                MSR(faultmask, 1u);
            } else {
                MSR(faultmask_ns, 1u);
            }
            if ((i & 1u) != 0u) {
                CODE(bg, STR_R2_R3);
#ifdef TZ_V81M
            } else if (i == 0u) {
                CODE(bg, LDR_R2_R3 FORGET_R2);
#endif
            } else {
                CODE(bg, LDR_R2_R3);
            }
            run(bg);
            logv(bg == S_PSP ? s_out[2] : ns_out[2]);
            logv(CFSR);
            MSR(faultmask, 0u);
            MSR(faultmask_ns, 0u);
            CCR = 0x200u;
            emit("tz-neg-access");
        }
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

/* ------------------------------------------------------------------ */

void ask_exceptions(void)
{
    t_entry();
    t_priority();
    t_faults();
    t_returns();
    t_fp();
    t_limits();
    t_frames();
    t_calls();
    t_fp_refused();
    t_fp_lazy();
    t_vlstm();
    t_negative();
}
