/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_state.c - the questions of the Security Extension's suite about
 * what each state has and may reach: the registers and their two views, TT,
 * the gates, code in the other's memory, and unprivileged code.
 */
#include "tz_ask.h"

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/* One register written through one view, read through both, put back. */
static void rw(volatile uint32_t *r, uint32_t v)
{
    volatile uint32_t *const ns =
        (volatile uint32_t *)((uint32_t)r + NS_VIEW);
    const uint32_t was = *r;
    const uint32_t was_ns = *ns;
    uint32_t a, b, c, d;

    *r = v;
    barrier();
    a = *r;
    b = *ns;
    *r = was;
    barrier();
    *ns = v;
    barrier();
    c = *r;
    d = *ns;
    *ns = was_ns;
    barrier();
    logv(was);
    logv(was_ns);
    logv(a);
    logv(b);
    logv(c);
    logv(d);
}

static void t_registers(void)
{
    clean();
    logv(SAU_TYPE);
    SAU_RNR = 0xFFFFFFFFu;
    logv(SAU_RNR);
    SAU_RNR = 7u;
    SAU_RLAR = 0xFFFFFFFEu; /* not enabled */
    SAU_RBAR = 0xFFFFFFFFu;
    logv(SAU_RBAR);
    logv(SAU_RLAR);
    SAU_RLAR = 0u;
    SAU_RBAR = 0u;
    SAU_CTRL = 0xFFFFFFFDu;
    logv(SAU_CTRL);
    SAU_CTRL = 0xFFFFFFFFu;
    logv(SAU_CTRL);
    SAU_CTRL = 1u;
    logv(NSV(SAU_TYPE));
    logv(NSV(SAU_CTRL));
    logv(NSV(SAU_RBAR));
    emit("tz-sau-regs");

    AIRCR = KEY | 0xE708u;
    NSV(AIRCR) = KEY | 0xE308u;
    logv(AIRCR);
    logv(NSV(AIRCR));
    AIRCR = 0u; /* no key */
    logv(AIRCR);
    AIRCR = KEY;
    logv(AIRCR);
    logv(NSV(AIRCR));
    NSV(AIRCR) = KEY;
    emit("tz-aircr");

    rw(&SCR, 0x1Eu);
    SCR = 8u;
    rw(&SCR, 0x14u);
    SCR = 0u;
    emit("tz-scr");
    rw(&CCR, 0x51Au);
    emit("tz-ccr");
    rw(&SHPR1, 0xFFFFFFFFu);
    rw(&SHPR2, 0xFFFFFFFFu);
    rw(&SHPR3, 0xFFFFFFFFu);
    AIRCR = KEY | BFHFNMINS;
    rw(&SHPR1, 0xFFFFFFFFu);
    AIRCR = KEY;
    emit("tz-shpr");
    SHCSR = 0u;
    NSV(SHCSR) = 0u;
    rw(&SHCSR, 0x000F0000u);
    rw(&SHCSR, 0x0030E000u); /* the pended bits, PRIMASK set */
    AIRCR = KEY | BFHFNMINS;
    rw(&SHCSR, 0x000F0000u);
    rw(&SHCSR, 0x0030E000u);
    AIRCR = KEY;
    emit("tz-shcsr");
    /* An implementation has the coprocessors it has: only the FPU's. */
    NSACR = 0xFFFFFFFFu;
    logv(NSACR & 0xC00u);
    logv(NSV(NSACR) & 0xC00u);
    NSACR = 0x400u;
    logv(NSACR & 0xC00u);
    logv(NSV(CPACR) & 0xF00000u);
    NSACR = 0u;
    logv(NSV(CPACR) & 0xF00000u);
    NSV(CPACR) = 0x500000u;
    logv(NSV(CPACR) & 0xF00000u);
    NSACR = 0xC00u;
    logv(NSV(CPACR) & 0xF00000u);
    NSV(CPACR) = 0xF00000u;
    CPACR = 0x500000u;
    logv(CPACR & 0xF00000u);
    CPACR = 0xF00000u;
    emit("tz-cpacr");
    rw(&FPCCR, 0xFC000000u);
    rw(&FPCCR, 0x00000FFEu);
    FPCCR = 0xC0000000u;
    logv(NSV(FPCCR));
    FPCCR = 0xE0000000u; /* LSPENS */
    logv(NSV(FPCCR));
    NSV(FPCCR) = 0x80000000u;
    logv(FPCCR);
    logv(NSV(FPCCR));
    FPCCR = 0xE0000000u | (1u << 27); /* CLRONRETS */
    NSV(FPCCR) = 0xC0000000u;
    logv(FPCCR);
    logv(NSV(FPCCR));
    FPCCR = 0xC0000004u;
    NSV(FPCCR) = 0x80000000u;
    rw(&FPCAR, 0xFFFFFFFFu);
    rw(&FPDSCR, 0xFFFFFFFFu);
    emit("tz-fpccr");
    rw(&VTOR, 0xFFFFFFFFu);
    emit("tz-vtor");
    MPU_RNR = 0u; /* a warm reset leaves it */
    NSV(MPU_RNR) = 0u;
    rw(&MPU_TYPE, 0u);
    rw(&MPU_RNR, 5u);
    rw(&MPU_RBAR, 0xFFFFFFFFu);
    rw(&MPU_RLAR, 0xFFFFFFFEu);
    rw(&REG(0xE000EDC0u), 0xFFFFFFFFu);
    rw(&MPU_CTRL, 0x6u);
    emit("tz-mpu-regs");
    rw(&SYST_CSR, 0x6u);
    rw(&SYST_RVR, 0xFFFFFFFFu);
    emit("tz-systick-regs");

    NSV(NVIC_ISER) = 0xFFu;
    logv(NVIC_ISER & 0xFFu);
    logv(NSV(NVIC_ISER) & 0xFFu);
    NVIC_ISER = 0xFFu;
    logv(NVIC_ISER & 0xFFu);
    logv(NSV(NVIC_ISER) & 0xFFu);
    NSV(NVIC_ICER) = 0xFFu;
    logv(NVIC_ISER & 0xFFu);
    NVIC_ICER = 0xFFu;
    NSV(NVIC_ISPR) = 0xFFu;
    logv(NVIC_ISPR & 0xFFu);
    NVIC_ISPR = 0xFFu;
    logv(NVIC_ISPR & 0xFFu);
    logv(NSV(NVIC_ISPR) & 0xFFu);
    NSV(NVIC_ICPR) = 0xFFu;
    logv(NVIC_ISPR & 0xFFu);
    NVIC_ICPR = 0xFFu;
    rw(&NVIC_IPR, 0xFFFFFFFFu);
    rw(&NVIC_IPR, 0x12345678u);
    AIRCR = KEY | PRIS;
    rw(&NVIC_IPR, 0xF0F0F0F0u);
    rw(&SHPR3, 0xF0F00000u);
    AIRCR = KEY;
    rw(&NVIC_ITNS, 0x55u);
    NSV(STIR) = 0u; /* a Secure one, and a Non-secure one */
    NSV(STIR) = 1u;
    logv(NVIC_ISPR & 0xFFu);
    STIR = 2u;
    logv(NVIC_ISPR & 0xFFu);
    NVIC_ICPR = 0xFFu;
    emit("tz-nvic-regs");

    /* The fault status, whose bits are cleared by ones. */
    logv(CFSR);
    logv(NSV(CFSR));
    /* The addresses are of the last access there was until one faults: the
     * M33 has one register for the three. Not asked but where RAZ. */
    logv(NSV(BFAR));
    logv(NSV(SFAR));
    logv(NSV(SFSR));
    emit("tz-fault-regs");

    ICSR = PENDSVSET;
    barrier();
    logv(ICSR);
    logv(NSV(ICSR));
    NSV(ICSR) = PENDSVSET | PENDSTSET;
    barrier();
    logv(ICSR);
    logv(NSV(ICSR));
    ICSR = PENDSVCLR;
    barrier();
    logv(ICSR);
    logv(NSV(ICSR));
    ICSR = PENDSTSET;
    barrier();
    logv(ICSR);
    logv(NSV(ICSR));
    NVIC_ISER = 3u;
    SHPR3 = 0xF0F00000u;
    NSV(SHPR3) = 0xF0F00000u;
    NVIC_ISPR = 1u;
    barrier();
    logv(ICSR);
    logv(NSV(ICSR));
    NVIC_ISPR = 2u;
    NVIC_IPR = 0x000000F0u;
    barrier();
    logv(ICSR);
    logv(NSV(ICSR));
    emit("tz-icsr");

    /* Unpend what is there: the two, and which bit is whose. */
    clean();
    call_ns((uint32_t)ns_regs, 0u);
    emit("tz-ns-sees");
    AIRCR = KEY | BFHFNMINS | PRIS;
    LATE();
    NVIC_ISER = 0xFFu;
    NVIC_IPR = 0x80706050u;
    SHPR3 = 0x12345678u;
    NSV(SHPR3) = 0x9ABC0000u;
    call_ns((uint32_t)ns_regs, 0u);
    emit("tz-ns-sees");
}

static void t_specials(void)
{
    clean();
    MSR(psplim, AT(0x04000u));
    MSR(msplim_ns, AT(0x10101u));
    MSR(psplim_ns, 0xFFFFFFFFu);
    logv(MRS(msplim_ns));
    logv(MRS(psplim_ns));
    MSR(psplim_ns, AT(0x10208u));
    MSR(basepri, 0xFFu);
    MSR(basepri_ns, 0x5Fu);
    MSR(primask_ns, 1u);
    MSR(faultmask_ns, 1u);
    MSR(control_ns, 0xFFFFFFFFu);
    logv(MRS(basepri));
    logv(MRS(basepri_ns));
    logv(MRS(primask_ns));
    logv(MRS(faultmask_ns));
    logv(MRS(control_ns));
    logv(MRS(msp_ns));
    MSR(psp_ns, 0xFFFFFFFFu);
    logv(MRS(psp_ns));
    MSR(sp_ns, AT(0x10443u)); /* CONTROL_NS says which: PSP_NS */
    logv(MRS(msp_ns));
    logv(MRS(psp_ns));
    logv(MRS(sp_ns));
    MSR(control_ns, 0u);
    MSR(sp_ns, TOP(ns_msp_stack) - 5u);
    logv(MRS(msp_ns));
    logv(MRS(psp_ns));
    logv(MRS(control));
    call_ns((uint32_t)ns_specials, 0u);
    MSR(control_ns, 2u);
    MSR(psp_ns, TOP(ns_psp_stack));
    call_ns((uint32_t)ns_specials, 0u);
    MSR(basepri, 0u);
    emit("tz-specials");
    clean();
}

/* ------------------------------------------------------------------ */
/* TT                                                                  */
/* ------------------------------------------------------------------ */

static void t_tt(void)
{
    static const uint32_t at[] = {
        AT(0x00000u), AT(0x04000u), AT(0x0C000u), AT(0x0C3FFu), AT(0x0C400u),
        AT(0x10000u), AT(0x10100u), AT(0x17FFFu), AT(0x18000u), AT(0x1A000u),
        HOLE, 0xE000E000u, 0xE002E000u, 0xE0000000u, 0xE0020000u,
        0xF0000000u, 0xFFFFFFFFu,
    };

    for (uint32_t round = 0u; round < 4u; round++) {
        clean();
        mpu_clear(MPU_S);
        mpu_clear(MPU_NS);
        if (round != 0u) {
            /* Regions whose permissions differ, over parts of each. */
            region(MPU_S, 1u, AT(0x04000u), AT(0x0401Fu), 6u);
            region(MPU_S, 2u, AT(0x0C000u), AT(0x0C01Fu), 2u);
            region(MPU_S, 3u, AT(0x10000u), AT(0x100FFu), 0u);
            region(MPU_NS, 4u, AT(0x10000u), AT(0x100FFu), 6u);
            region(MPU_NS, 5u, AT(0x10100u), AT(0x1011Fu), 2u);
            region(MPU_NS, 6u, AT(0x04000u), AT(0x040FFu), 2u);
            region(MPU_NS, 7u, AT(0x17FE0u), AT(0x18FFFu), 4u);
            MPU_CTRL = 5u;
            NSV(MPU_CTRL) = (round == 2u) ? 1u : 5u;
        }
        if (round == 3u) { /* unprivileged, so its code needs a region */
            region(MPU_NS, 3u, AT(0x10200u), AT(0x17FDFu), 2u);
            MSR(control_ns, 1u);
        }
        barrier();
        for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]); i++) {
            logv(at[i]);
            tt(at[i]);
        }
        emit("tz-tt");
        if (round != 2u) { /* its MPU leaves it no code there */
            for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]); i++) {
                call_ns((uint32_t)ns_tt, at[i]);
            }
            emit("tz-tt-ns");
        }
    }
    clean();
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
    /* Two regions of the SAU over one address. */
    SAU_RNR = 6u;
    SAU_RBAR = AT(0x1A000u);
    SAU_RLAR = AT(0x1A001u);
    SAU_RNR = 7u;
    SAU_RBAR = AT(0x1A000u);
    SAU_RLAR = AT(0x1A003u);
    barrier();
    tt(AT(0x1A000u));
    tt(AT(0x1A01Fu));
    tt(AT(0x1A020u));
    SAU_RNR = 6u;
    SAU_RLAR = 0u;
    barrier();
    tt(AT(0x1A000u));
    SAU_RNR = 7u;
    SAU_RLAR = 0u;
    barrier();
    emit("tz-tt-sau");
}

/* ------------------------------------------------------------------ */
/* Gates                                                               */
/* ------------------------------------------------------------------ */

static void t_gates(void)
{
    const uint32_t echo = (uint32_t)gate_echo;

    one("tz-gate-blx", BGS_NS, BLX_R3, echo);
    one("tz-gate-blx-arm", BGS_NS, BLX_R3, echo & ~1u);
    one("tz-gate-bx-second", BGS_NS, BX_R3, echo + 4u);
    one("tz-gate-bx-half", BGS_NS, BX_R3, echo + 2u);
    one("tz-gate-not-sg", BGS_NS, BLX_R3, (uint32_t)gate_not_sg);
    one("tz-gate-at-2", BGS_NS, BLX_R3, (uint32_t)gate_mid);
    one("tz-gate-secure", BGS_NS, BX_R3, (uint32_t)s_back);
    one("tz-gate-secure-arm", BGS_NS, BX_R3, (uint32_t)s_back & ~1u);
    one("tz-sg", BGS_S | BGS_NS, SG, 0u);
    one("tz-bx-to-ns", BGS_S, BX_R3, (uint32_t)ns_back);
    one("tz-bxns-odd", BGS_S, BXNS_R3, (uint32_t)s_back_lr);
    one("tz-blxns-odd", BGS_S, BLXNS_R3, (uint32_t)s_back_lr);
    one("tz-blxns", BGS_S, BLXNS_R3, (uint32_t)ns_nothing & ~1u);
    one("tz-bxns-from-ns", BGS_NS, BXNS_R3, (uint32_t)ns_back);
    one("tz-blxns-from-ns", BGS_NS, BLXNS_R3, (uint32_t)ns_back & ~1u);
    one("tz-bxns-pc", BGS_S, 0x477Cu, 0u);
    one("tz-bxns-sp", BGS_S, 0x476Cu, 0u);
    one("tz-blxns-pc", BGS_S, 0x47FCu, 0u);
    one("tz-blxns-sp", BGS_S, 0x47ECu, 0u);
    one("tz-blxns-lr-sbz", BGS_S, 0x479Du, (uint32_t)ns_nothing & ~1u);
}

/* ------------------------------------------------------------------ */
/* Whose memory code is in                                             */
/* ------------------------------------------------------------------ */

static void t_code(void)
{
    static const struct {
        const char *name;
        uint32_t bgs;
        uint32_t at; /* what is put there, and gone to */
        uint32_t hw;
    } k[] = {
        /* The last halfword of the Non-secure state's, and the next word. */
        {"tz-edge-ns", 8u, AT(0x17FFEu), 0xF04Fu},
        {"tz-edge-nsc", 8u, AT(0x0C3FEu), 0xE97Fu},
        {"tz-edge-nsc-in", 8u, AT(0x0C3FCu), 0xE97FE97Fu},
        {"tz-edge-nsc-half", 8u, AT(0x0C3F8u), 0xE97F0000u},
        {"tz-edge-s-ns", 2u, AT(0x0FFFEu), 0xF04Fu},
        {"tz-edge-s-nsc", 2u, AT(0x0BFFEu), 0xF04Fu},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t bg = 0u; bg < 4u; bg++) {
            volatile uint16_t *const at = (volatile uint16_t *)k[i].at;
            const uint16_t was[2] = {at[0], at[1]};

            if ((k[i].bgs & (1u << bg)) == 0u) {
                continue;
            }
            clean();
            at[0] = (uint16_t)(k[i].hw > 0xFFFFu ? k[i].hw >> 16 : k[i].hw);
            if (k[i].hw > 0xFFFFu) {
                at[1] = (uint16_t)k[i].hw;
            }
            barrier();
            s_in[3] = ns_in[3] = k[i].at | 1u;
            for (uint32_t n = 0u; n < 4u; n++) {
                step(n, ACT_SKIP, 0u, 0u);
            }
            CODE(bg, BX_R3);
            MSR(primask, 0u);
            go(bg, k[i].name);
            at[0] = was[0];
            if (k[i].hw > 0xFFFFu) {
                at[1] = was[1];
            }
            barrier();
        }
    }
    /* A gate the Secure MPU has something to say of, and code each
     * state's own has. */
    for (uint32_t i = 0u; i < 6u; i++) {
        for (uint32_t bg = 0u; bg < 4u; bg++) {
            const uint32_t s = bg < NS_MSP;
            const uint32_t stub = s ? (uint32_t)s_stub : (uint32_t)ns_stub;

            if (s && i >= 3u) {
                continue;
            }
            clean_all();
            faults(i % 3u);
            if (i >= 3u) {
                region(MPU_S, 2u, AT(0x0C000u), AT(0x0C3FFu), 1u); /* XN */
                MPU_CTRL = 5u;
                ns_in[3] = (uint32_t)gate_echo;
                CODE(bg, BLX_R3);
            } else {
                region(s ? MPU_S : MPU_NS, 2u, stub, stub + 0x3Fu, 1u);
                (s ? MPU_S : MPU_NS)[0] = 5u;
                CODE(bg, 0xBF00u);
            }
            barrier();
            for (uint32_t n = 0u; n < 4u; n++) {
                step(n, ACT_SKIP, 0u, 0u);
            }
            MSR(primask, 0u);
            go(bg, "tz-fetch-mpu");
        }
    }
    /* A gate, from unprivileged code: whose privilege does the Secure MPU
     * ask about? The region is for privileged code alone. */
    for (uint32_t i = 0u; i < 2u; i++) {
        clean_all();
        region(MPU_S, 2u, AT(0x0C000u), AT(0x0C3FFu), i ? 2u : 0u);
        MPU_CTRL = 5u;
        barrier();
        MSR(control_ns, 1u);
        MSR(control, 1u * (i >> 1));
        ns_in[3] = (uint32_t)gate_echo;
        for (uint32_t n = 0u; n < 4u; n++) {
            step(n, ACT_SKIP, 0u, 0u);
        }
        CODE(NS_PSP, BLX_R3);
        MSR(primask, 0u);
        go(NS_PSP, "tz-fetch-gate-user");
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

/* ------------------------------------------------------------------ */
/* Unprivileged                                                        */
/* ------------------------------------------------------------------ */

/* One instruction of 32 bits (or two of 16) in unprivileged code of each
 * state: a Secure context asks an SVCall to be privileged again. */
static void user(const char *name, uint32_t op, uint32_t mask)
{
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        const uint16_t hw[] = {0xF38Cu,        0x8814u, 0xF3BFu, 0x8F6Fu,
                               (uint16_t)(op >> 16), (uint16_t)op, 0xDF00u,
                               0xBF00u};
#ifdef TZ_V81M
        /* What TT says goes on a stack too, and the N6's IDAU is in it:
         * ubfx r2, r2, #0, #23. */
        const uint16_t masked[] = {hw[0],   hw[1],   hw[2],   hw[3],   hw[4],
                                   hw[5],   0xF3C2u, 0x0216u, 0xDF00u, 0xBF00u};
#endif

        MSR(primask, 1u);
        MSR(control_ns, 0u);
        MSR(msp_ns, TOP(ns_msp_stack));
        ns_entries = 0u;
        ns_nsteps = 0u;
        s_in[12] = (bg == S_PSP) ? 3u : 1u;
        ns_in[12] = (bg == NS_PSP) ? 3u : 1u;
        step(ALWAYS, ACT_NEXT, 0u, 0u);
        step(ALWAYS, ACT_PRIV, 0u, 0u);
        code(bg, hw, 8u);
#ifdef TZ_V81M
        if (mask == TT_MASK) {
            code(bg, masked, 10u);
        }
#endif
        MSR(primask, 0u);
        run(bg);
        logv((bg < NS_MSP ? s_out[2] : ns_out[2]) & mask);
        logv(NVIC_ISPR & 0xFFu);
        NVIC_ICPR = 0xFFu;
        SFSR = SFSR;
        CFSR = CFSR;
        NSV(CFSR) = NSV(CFSR);
        HFSR = HFSR;
        barrier();
        emit(name);
    }
}

#define LDR_NOP (((uint32_t)LDR_R2_R3 << 16) | 0xBF00u)
#define STR_NOP (((uint32_t)STR_R2_R3 << 16) | 0xBF00u)

static void t_user(void)
{
    static const uint32_t regs[] = {0xE000ED00u, 0xE000EF00u, 0xE002ED00u,
                                    0xE002EF00u, 0xE000E010u};

    for (uint32_t i = 0u; i < sizeof(regs) / sizeof(regs[0]); i++) {
        for (uint32_t ccr = 0u; ccr < 4u; ccr++) {
            clean();
            CCR = 0x200u | ((ccr & 1u) ? 2u : 0u); /* USERSETMPEND */
            NSV(CCR) = 0x200u | ((ccr & 2u) ? 2u : 0u);
            s_in[3] = ns_in[3] = regs[i];
            s_in[2] = ns_in[2] = 2u + (ccr & 1u);
            user("tz-user-str", STR_NOP, 0xFFu);
            if (ccr == 0u) {
                user("tz-user-ldr", LDR_NOP, 0u);
            }
        }
        /* A halfword of it, and a byte: STIR takes them. */
        for (uint32_t k = 0u; k < 6u; k++) {
            static const uint16_t op[] = {0x801Au, 0x701Au, 0x805Au,
                                          0x705Au, 0x70DAu, 0x805Au};

            clean();
            NVIC_ITNS = 0u;
            CCR = NSV(CCR) = (k == 5u) ? 0x200u : 0x202u;
            s_in[3] = ns_in[3] = regs[i];
            s_in[2] = ns_in[2] = 2u;
            step(ALWAYS, ACT_READ, 0xE000E200u, 0u);
            step(ALWAYS, ACT_READ, 0xE002E200u, 0u);
            user("tz-user-narrow", ((uint32_t)op[k] << 16) | 0xBF00u, 0u);
        }
    }
    /* The special registers of the other state, and of its own. */
    for (uint32_t r = 0u; r < 32u; r++) {
        if (r == 0x14u) {
            continue; /* CONTROL, which SFPA makes the FPU's */
        }
        clean();
        MSR(basepri_ns, 0x40u);
        MSR(primask_ns, 0u);
        MSR(msplim_ns, AT(0x10000u));
        MSR(psplim_ns, AT(0x10008u));
        user("tz-user-mrs", 0xF3EF8200u | r, 0xFFFFFFFFu);
        user("tz-user-mrs-ns", 0xF3EF8280u | r, 0xFFFFFFFFu);
    }
    for (uint32_t r = 8u; r < 32u; r++) {
        if (r == 8u || r == 9u || r == 0x14u) {
            continue; /* the stacks these run on */
        }
        clean();
        s_in[3] = ns_in[3] = AT(0x10000u);
        user("tz-user-msr", 0xF3838800u | r, 0u);
        logv(MRS(primask));
        logv(MRS(basepri));
        logv(MRS(faultmask));
        logv(MRS(psplim));
        emit("tz-user-msr-after");
        clean();
        s_in[3] = ns_in[3] = r == 0x18u ? TOP(ns_psp_stack) : 1u;
        user("tz-user-msr-ns", 0xF3838880u | r, 0u);
        logv(MRS(primask_ns));
        logv(MRS(basepri_ns));
        logv(MRS(faultmask_ns));
        logv(MRS(msplim_ns));
        logv(MRS(psplim_ns));
        emit("tz-user-msr-ns-after");
    }
    /* TT, each of the four of it, where the two MPUs differ. */
    for (uint32_t round = 0u; round < 3u; round++) {
        static const uint32_t at[] = {AT(0x0E000u), AT(0x0E020u), AT(0x0E040u),
                                      AT(0x14800u), AT(0x14820u), AT(0x14840u),
                                      AT(0x14860u), 0xE000ED00u, 0xE0001000u};

        for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]); i++) {
            for (uint32_t op = 0u; op < 4u; op++) {
                clean_all();
                region(MPU_S, 0u, AT(0x00000u), AT(0x0BFFFu), 2u);
                region(MPU_S, 1u, AT(0x0E000u), AT(0x0E01Fu), 0u);
                region(MPU_S, 2u, AT(0x0E020u), AT(0x0E03Fu), 6u);
                region(MPU_S, 3u, AT(0x14800u), AT(0x1481Fu), 4u);
                region(MPU_S, 4u, AT(0x10000u), AT(0x147FFu), 2u);
                region(MPU_NS, 0u, AT(0x10000u), AT(0x147FFu), 2u);
                region(MPU_NS, 1u, AT(0x14800u), AT(0x1481Fu), 0u);
                region(MPU_NS, 2u, AT(0x14820u), AT(0x1483Fu), 6u);
                region(MPU_NS, 3u, AT(0x14840u), AT(0x1485Fu), 4u);
                region(MPU_NS, 4u, AT(0x0E000u), AT(0x0E03Fu), 6u);
                if (round != 0u) {
                    MPU_CTRL = 5u;
                    NSV(MPU_CTRL) = round == 1u ? 5u : 0u;
                }
                barrier();
                s_in[3] = ns_in[3] = at[i];
                user("tz-user-tt", 0xE843F200u | (op << 6), TT_MASK);
            }
        }
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
    /* MSR to the Non-secure sp, under its limit. */
    for (uint32_t bg = 0u; bg < 2u; bg++) {
        for (uint32_t i = 0u; i < 12u; i++) {
            const uint32_t process = i & 1u;
            const uint32_t top =
                process ? TOP(ns_psp_stack) : TOP(ns_msp_stack);

            clean();
            faults(i / 4u);
            MSR(control_ns, process << 1);
            MSR(msplim_ns, TOP(ns_msp_stack) - 0x20u);
            MSR(psplim_ns, TOP(ns_psp_stack) - 0x20u);
            s_in[3] = top - ((i & 2u) ? 0x20u : 0x24u);
            step(ALWAYS, ACT_SKIP, 0u, 0u);
            CODE(bg, 0xF383u, 0x8898u);
            MSR(primask, 0u);
            run(bg);
            logv(MRS(msp_ns));
            logv(MRS(psp_ns));
            emit("tz-msr-sp-ns");
        }
    }
}

/* ------------------------------------------------------------------ */
/* Registers a byte at a time, and past the first of them              */
/* ------------------------------------------------------------------ */

#define REG8(a) (*(volatile uint8_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))

static void t_bytes(void)
{
    static const uint32_t at[] = {0xE000E400u, 0xE000E404u, 0xE000E430u,
                                  0xE000ED18u, 0xE000ED1Cu, 0xE000ED20u};

    for (uint32_t cfg = 0u; cfg < 2u; cfg++) {
        for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]); i++) {
            clean();
            AIRCR = KEY | (cfg ? BFHFNMINS : 0u);
            REG(at[i]) = 0u;
            for (uint32_t n = 0u; n < 2u; n++) {
                const uint32_t a = at[i] + (n ? NS_VIEW : 0u);

                for (uint32_t b = 0u; b < 4u; b++) {
                    REG8(a + b) = (uint8_t)(0x50u + 0x20u * b);
                    barrier();
                    logv(REG(at[i]));
                    logv(REG(at[i] + NS_VIEW));
                    logv(REG8(a + b));
                }
                REG16(a + 2u) = 0xA0C0u;
                barrier();
                logv(REG(a));
                logv(REG16(a));
                logv(REG16(a + 2u));
                REG(at[i]) = 0u;
                REG(at[i] + NS_VIEW) = 0u;
            }
            emit("tz-bytes");
        }
        /* The fault status, by what a fault of each state left there. */
        for (uint32_t bg = 0u; bg < 4u; bg += 2u) {
            for (uint32_t b = 0u; b < 4u; b++) {
                for (uint32_t n = 0u; n < 2u; n++) {
                    const uint32_t a = 0xE000ED28u + (n ? NS_VIEW : 0u);

                    clean();
                    AIRCR = KEY | (cfg ? BFHFNMINS : 0u);
                    /* A BusFault that is the Non-secure state's has a
                     * handler that cannot step Secure code. */
                    s_in[3] = cfg ? (uint32_t)s_buf : HOLE;
                    ns_in[3] = HOLE;
                    for (uint32_t k = 0u; k < 4u; k++) {
                        step(k, ACT_NEXT, 0u, 0u);
                    }
                    CODE(bg, LDR_R2_R3, 0xDE00u);
                    MSR(primask, 0u);
                    run(bg);
                    ns_nlog = 0u;
                    logv(CFSR);
                    logv(NSV(CFSR));
                    logv(REG8(a + b));
                    REG8(a + b) = 0xFFu;
                    barrier();
                    logv(CFSR);
                    logv(NSV(CFSR));
                    REG16(a + 2u * (b & 1u)) = 0xFFFFu;
                    barrier();
                    logv(CFSR);
                    logv(NSV(CFSR));
                    logv(NSV(HFSR));
                    emit("tz-cfsr-bytes");
                }
            }
        }
    }
}

static void t_ranges(void)
{
    /* Every bank there is room for, and what is implemented of it. */
    clean();
    for (uint32_t i = 0u; i < 16u; i++) {
        const uint32_t o = 4u * i;

        NVIC_ICER = 0u;
        (&NVIC_ITNS)[i] = 0xFFFFFFFFu;
        barrier();
        logv((&NVIC_ITNS)[i]);
        (&NVIC_ITNS)[i] = 0x5A5A5A5Au;
        barrier();
        logv((&NVIC_ITNS)[i]);
        for (uint32_t r = 0xE000E100u; r < 0xE000E380u; r += 0x80u) {
            if (r == 0xE000E180u || r == 0xE000E280u) {
                continue;
            }
            REG(r + o) = 0xFFFFFFFFu;
            barrier();
            logv(REG(r + o));
            logv(REG(r + o + NS_VIEW));
            REG(r + o + NS_VIEW + 0x80u) = 0xFFFFFFFFu; /* its own away */
            barrier();
            logv(REG(r + o));
            REG(r + o + 0x80u) = 0xFFFFFFFFu;
            barrier();
            logv(REG(r + o));
            REG(r + o + NS_VIEW) = 0xFFFFFFFFu;
            barrier();
            logv(REG(r + o));
            logv(REG(r + o + NS_VIEW));
            REG(r + o + 0x80u) = 0xFFFFFFFFu;
            barrier();
        }
        (&NVIC_ITNS)[i] = 0u;
        barrier();
        emit("tz-banks");
    }
    NVIC_ITNS = 0xFFFF0000u;
    (&NVIC_ITNS)[1] = 0x000AAAAAu;
    for (uint32_t i = 0u; i < 16u; i++) {
        volatile uint32_t *const r = &NVIC_IPR + i;

        *r = 0xF1F2F3F4u;
        barrier();
        logv(*r);
        logv(NSV(*r));
        NSV(*r) = 0x0F1F2F3Fu;
        barrier();
        logv(*r);
        logv(NSV(*r));
        *r = 0u;
    }
    emit("tz-ipr");
    /* STIR, by each view: the one past the last, and the last. */
    for (uint32_t i = 0u; i < 4u; i++) {
        static const uint16_t irq[] = {51u, 52u, 50u, 0x1FFu};

        NSV(STIR) = irq[i];
        barrier();
        logv((&NVIC_ISPR)[1]);
        STIR = irq[i];
        barrier();
        logv((&NVIC_ISPR)[1]);
        (&NVIC_ICPR)[1] = 0xFFFFFFFFu;
        barrier();
    }
    emit("tz-stir");
    /* ISRPENDING, of interrupts of a bank each. */
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t irq = (i & 1u ? 32u : 0u) + (i & 2u ? 17u : 2u);

        (&NVIC_ISER)[irq >> 5] = 1u << (irq & 31u);
        (&NVIC_ISPR)[irq >> 5] = 1u << (irq & 31u);
        barrier();
        logv(ICSR);
        logv(NSV(ICSR));
        (&NVIC_ICPR)[irq >> 5] = 1u << (irq & 31u);
        (&NVIC_ICER)[irq >> 5] = 1u << (irq & 31u);
        barrier();
    }
    (&NVIC_ITNS)[1] = 0u;
    emit("tz-isrpending");
    /* A bit of SHCSR at a time, in a view each, back to nothing after. */
    for (uint32_t cfg = 0u; cfg < 2u; cfg++) {
        for (uint32_t bit = 0u; bit < 20u; bit++) {
            for (uint32_t n = 0u; n < 2u; n++) {
                clean();
                AIRCR = KEY | (cfg ? BFHFNMINS : 0u);
                LATE();
                SHCSR = 0u;
                NSV(SHCSR) = 0u;
                *(n ? &NSV(SHCSR) : &SHCSR) = 1u << bit;
                barrier();
                logv(SHCSR);
                logv(NSV(SHCSR));
                logv(ICSR);
                logv(NSV(ICSR));
                SHCSR = 0u;
                NSV(SHCSR) = 0u;
                barrier();
                logv(SHCSR);
                logv(NSV(SHCSR));
            }
            emit("tz-shcsr-bit");
        }
    }
    /* A reset asked for by the state that may not. */
    clean();
    AIRCR = KEY | 8u; /* SYSRESETREQS */
    barrier();
    logv(AIRCR);
    logv(NSV(AIRCR));
    NSV(AIRCR) = KEY | 4u | 0x300u;
    barrier();
    logv(AIRCR);
    logv(NSV(AIRCR));
    AIRCR = KEY;
    NSV(AIRCR) = KEY;
    emit("tz-reset-refused");
    /* The fault registers, of what there is from a fault on. */
    for (uint32_t cfg = 0u; cfg < 2u; cfg++) {
        clean();
        AIRCR = KEY | (cfg ? BFHFNMINS : 0u);
        SHCSR = 0u;
        NSV(SHCSR) = 0u;
        ns_in[3] = S_MEMORY;
        step(0u, ACT_NEXT, 0u, 0u);
        CODE(NS_PSP, LDR_R2_R3);
        MSR(primask, 0u);
        run(NS_PSP);
        ns_nlog = 0u;
        logv(SFSR);
        logv(SFAR);
        logv(HFSR);
        logv(NSV(HFSR));
        logv(NSV(SFSR));
        logv(NSV(SFAR));
        SFSR = 0x40u;
        barrier();
        logv(SFSR);
        NSV(HFSR) = 0xFFFFFFFFu;
        barrier();
        logv(HFSR);
        NSV(SFSR) = 0xFFFFFFFFu;
        barrier();
        logv(SFSR);
        SFSR = 0xFFu;
        emit("tz-fault-regs-after");
    }
    /* The SysTicks, both, and which one it is that ends. */
    for (uint32_t i = 0u; i < 4u; i++) {
        clean();
        SYST_CSR = 0u;
        NSV(SYST_CSR) = 0u;
        SYST_RVR = (i & 1u) ? 200u : 0x00FFFFFFu;
        NSV(SYST_RVR) = (i & 1u) ? 0x00FFFFFFu : 200u;
        SYST_CVR = 0u;
        NSV(SYST_CVR) = 0u;
        SYST_CSR = 5u | ((i & 2u) ? 2u : 0u);
        NSV(SYST_CSR) = 5u | ((i & 2u) ? 2u : 0u);
        for (volatile uint32_t n = 0u; n < 2000u; n++) {
        }
        logv(ICSR);
        logv(NSV(ICSR));
        logv(SYST_CSR);
        logv(NSV(SYST_CSR));
        logv(SYST_CVR != 0u);
        logv(NSV(SYST_CVR) != 0u);
        logv(NSV(SYST_CVR) <= NSV(SYST_RVR));
        SYST_CSR = 0u;
        NSV(SYST_CSR) = 0u;
        emit("tz-systick");
    }
    clean();
}

/* A part of a word of the extension's own registers, read and written, as
 * sysret.h `scs-narrow` asks it of the rest. */
static void narrow_put(uint32_t a, uint32_t v)
{
    __asm__ volatile("strb %0, [%1]" ::"r"(v), "r"(a));
    barrier();
}

static uint32_t narrow_get(uint32_t a)
{
    uint32_t v;

    __asm__ volatile("ldrb %0, [%1]" : "=r"(v) : "r"(a));
    return v;
}

static void t_narrow(void)
{
    static const struct {
        uint32_t reg;
        uint32_t put;
        uint32_t was;
    } k[] = {
        {0xE000EDD0u, 0x0001u, 1u},                   /* SAU_CTRL */
        {0xE000EDD8u, 0x0101u, 6u},                   /* SAU_RNR */
        {0xE000EDDCu, 0x98764341u, 0x20202020u},      /* SAU_RBAR */
        {0xE000EDE0u, 0x98764362u, 0x20202020u},      /* SAU_RLAR */
        {0xE000ED8Cu, 0x0C0Cu, 0x00000C00u},          /* NSACR */
        {0xE000ED0Cu, 0x05FAu, KEY | BFHFNMINS | 0x300u}, /* AIRCR */
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t n = 0u; n < 2u; n++) {
            volatile uint32_t *const r = &REG(k[i].reg);
            const uint32_t a = k[i].reg + (n ? NS_VIEW : 0u);

            clean();
            SAU_RNR = 6u;
            *r = k[i].was;
            barrier();
            for (uint32_t j = 0u; j < 4u; j++) {
                logv(narrow_get(a + j));
            }
            for (uint32_t j = 0u; j < 6u; j++) {
                *r = k[i].was;
                barrier();
                if (j < 4u) {
                    narrow_put(a + j, k[i].put);
                } else {
                    __asm__ volatile("strh %0, [%1]"
                                     ::"r"(k[i].put), "r"(a + 2u * (j - 4u)));
                    barrier();
                }
                logv(*r);
                logv(REG(k[i].reg + NS_VIEW));
            }
            SAU_CTRL = 1u;
            SAU_RNR = 6u;
            SAU_RBAR = 0u;
            SAU_RLAR = 0u;
            barrier();
            emit("tz-narrow");
        }
    }
    /* And of two that are cleared by writing ones. */
    for (uint32_t i = 0u; i < 6u; i++) {
        static const uint8_t v[] = {0u, 2u, 0x40u, 0u, 0u, 0xFFu};
        static const uint8_t at[] = {1u, 0u, 3u, 3u, 0u, 2u};

        clean();
        NSV(VTOR) = (uint32_t)s_vectors;
        step(0u, ACT_WRITE, 0xE002ED08u, (uint32_t)ns_vectors);
        enter("tz-narrow-hfsr", S_PSP, P_SV_NS);
        NSV(VTOR) = (uint32_t)ns_vectors;
        logv(HFSR);
        narrow_put(0xE000ED2Cu + at[i], v[i]);
        logv(HFSR);
        emit("tz-narrow-hfsr-after");
        clean();
        ns_in[3] = S_MEMORY;
        step(ALWAYS, ACT_NEXT, 0u, 0u);
        CODE(NS_PSP, LDR_R2_R3);
        MSR(primask, 0u);
        run(NS_PSP);
        ns_nlog = 0u;
        logv(SFSR);
        narrow_put(0xE000EDE4u + at[i], v[i]);
        logv(SFSR);
        narrow_put(0xE000EDE4u, 8u);
        logv(SFSR);
        emit("tz-narrow-w1c");
    }
    clean();
}

/* What TT says at the edges of what is always whoever's who asks, and with
 * no unit at all. */
static void t_attribution(void)
{
    static const uint32_t at[] = {
        0xE0000000u, 0xE0002000u, 0xE0003FFFu, 0xE0004000u,
        0xE0004FFFu, 0xE0005000u, 0xE0005FFFu, 0xE0006000u, 0xE000DFFFu,
        0xE000E000u, 0xE000EFFFu, 0xE000F000u, 0xE002DFFFu, 0xE002E000u,
        0xE002EFFFu, 0xE002F000u, 0xE003FFFFu, 0xE0040000u, 0xE0041FFFu,
        0xE0042000u, 0xE00FEFFFu, 0xE00FF000u, 0xE00FFFFFu, 0xE0100000u,
        0xEFFFFFFFu, 0xF0000000u,
    };

    for (uint32_t round = 0u; round < 3u; round++) {
        clean_all();
        if (round == 1u) { /* all of it Non-secure, if the SAU has a say */
            SAU_RNR = 7u;
            SAU_RBAR = 0xD0000000u;
            SAU_RLAR = 0xFFFFFFE1u;
        } else if (round == 2u) {
            SAU_CTRL = 0u;
        }
        barrier();
        for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]); i++) {
            tt(at[i]);
        }
        tt(AT(0x10000u));
        tt(AT(0x04000u));
        SAU_CTRL = 1u;
        barrier();
        emit("tz-tt-ppb");
        for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]) && round < 2u;
             i++) {
            call_ns((uint32_t)ns_tt, at[i]);
        }
        emit("tz-tt-ppb-ns");
        SAU_RNR = 7u;
        SAU_RLAR = 0u;
        SAU_RBAR = 0u;
        barrier();
    }
    /* The same of each 4 KB of the private peripherals, a bit each. */
    clean();
    SAU_RNR = 7u;
    SAU_RBAR = 0xE0000000u;
    SAU_RLAR = 0xFFFFFFE1u;
    barrier();
    for (uint32_t w = 0u; w < 8u; w++) {
        uint32_t ns = 0u;

        for (uint32_t b = 0u; b < 32u; b++) {
            uint32_t v;

            __asm__ volatile("tt %0, %1"
                             : "=r"(v)
                             : "r"(0xE0000000u + ((32u * w + b) << 12)));
            ns |= ((v >> 22) & 1u) << b;
        }
        logv(ns);
    }
    SAU_RLAR = 0u;
    SAU_RBAR = 0u;
    barrier();
    emit("tz-tt-pages");
    /* Each region of the SAU, and each of the MPU's, by its number. */
    for (uint32_t r = 0u; r < 8u; r++) {
        clean_all();
        if (r < 1u || r > 3u) {
            SAU_RNR = r;
            SAU_RBAR = AT(0x0E000u);
            SAU_RLAR = AT(0x0E020u) | 1u;
        }
        region(MPU_S, r, AT(0x0E020u), AT(0x0E03Fu), 0u);
        region(MPU_NS, r, AT(0x0E040u), AT(0x0E05Fu), 2u);
        MPU_CTRL = 5u;
        NSV(MPU_CTRL) = 1u;
        barrier();
        tt(AT(0x0DFFFu));
        tt(AT(0x0E000u));
        tt(AT(0x0E01Fu));
        tt(AT(0x0E020u));
        tt(AT(0x0E03Fu));
        tt(AT(0x0E040u));
        tt(AT(0x0E05Fu));
        tt(AT(0x0E060u));
        if (r < 1u || r > 3u) {
            SAU_RNR = r;
            SAU_RLAR = 0u;
            SAU_RBAR = 0u;
            barrier();
        }
        emit("tz-tt-region");
    }
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

/* ------------------------------------------------------------------ */

void ask_state(void)
{
    t_registers();
    t_specials();
    t_tt();
    t_gates();
    t_code();
    t_user();
    t_bytes();
    t_ranges();
    t_attribution();
    t_narrow();
}
