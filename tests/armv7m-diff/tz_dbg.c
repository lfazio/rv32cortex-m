/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_dbg.c - whose DebugMonitor is, and what each state is told of it: the
 * suite `tzdbg`, which is tz.c's with these questions in place of its own.
 *
 * DAUTHCTRL says whether the Secure state may be debugged, and so the
 * program can have either answer by itself -- and a debugger that looks at
 * Secure memory meanwhile is told no: it is put back before anything is
 * printed.
 */
#include "tz_ask.h"

#define DFSR REG(0xE000ED30u)
#define DHCSR REG(0xE000EDF0u)
#define DEMCR REG(0xE000EDFCu)
#define DAUTHCTRL REG(0xE000EE04u)
#define DSCSR REG(0xE000EE08u)
#define DAUTHSTATUS REG(0xE000EFB8u)
#define FP_CTRL REG(0xE0002000u)
#define FP_COMP(n) REG(0xE0002008u + 4u * (n))
#define DWT_COMP(n) REG(0xE0001020u + 16u * (n))
#define DWT_FUNCTION(n) REG(0xE0001028u + 16u * (n))

#define TRCENA (1u << 24)
#define MON_REQ (1u << 19)
#define MON_STEP (1u << 18)
#define MON_PEND (1u << 17)
#define MON_EN (1u << 16)
#define FP_ON 3u
#define FP_OFF 2u
#define NOP 0xBF00u
#define BKPT 0xBE05u

#define SPIDENSEL 1u
#define INTSPIDEN 2u

static void dauth(uint32_t v)
{
    DAUTHCTRL = v;
    barrier();
}

static void fresh(uint32_t auth)
{
    clean();
    for (uint32_t i = 0u; i < 4u; i++) {
        DWT_FUNCTION(i) = 0u;
        FP_COMP(i) = 0u;
    }
    FP_CTRL = FP_OFF;
    DEMCR = TRCENA;
    NSV(DEMCR) = TRCENA;
    DFSR = 0x3Fu;
    DHCSR = 0xA05F0000u;
    SHPR3 = 0u;
    dauth(auth);
}

static void done(const char *name)
{
    FP_CTRL = FP_OFF;
    for (uint32_t i = 0u; i < 4u; i++) {
        DWT_FUNCTION(i) = 0u;
    }
    DEMCR = TRCENA;
    NSV(DEMCR) = TRCENA;
    dauth(0u);
    DEMCR = TRCENA;
    emit(name);
}

/* Every register of the two states' views. */
static void look(void)
{
    logv(DEMCR);
    logv(NSV(DEMCR));
    logv(DHCSR & 0xFCFFFFFFu);
    logv(NSV(DHCSR) & 0xFCFFFFFFu);
    logv(DFSR);
    logv(NSV(DFSR));
    logv(SHPR3);
    logv(NSV(SHPR3));
    logv(DSCSR);
    logv(NSV(DSCSR));
    logv(DAUTHCTRL);
    logv(NSV(DAUTHCTRL));
    logv(DAUTHSTATUS);
    logv(NSV(DAUTHSTATUS));
}

static void registers(void)
{
    static const uint8_t k_auth[] = {0u, SPIDENSEL, INTSPIDEN, SPIDENSEL | INTSPIDEN,
                                     4u, 5u, 8u, 13u};

    for (uint32_t i = 0u; i < sizeof(k_auth); i++) {
        fresh(k_auth[i]);
        SHPR3 = 0x40C060E0u;
        look();
        done("td-auth");
    }
    fresh(0u);
    DAUTHCTRL = 0xFFFFFFFEu; /* what is there of it, and by the other's view */
    logv(DAUTHCTRL);
    NSV(DAUTHCTRL) = 0u;
    logv(DAUTHCTRL);
    done("td-auth-writable");

    /* DEMCR, all of it but what steps, by either view. */
    for (uint32_t i = 0u; i < 4u; i++) {
        fresh(i & 1u);
        if ((i & 2u) == 0u) {
            DEMCR = ~MON_STEP;
        } else {
            NSV(DEMCR) = ~MON_STEP;
        }
        barrier();
        logv(DEMCR);
        logv(NSV(DEMCR));
        logv(ICSR);
        logv(NSV(ICSR));
        logv(SHCSR);
        logv(NSV(SHCSR));
        if ((i & 2u) == 0u) {
            NSV(DEMCR) = 0u;
        } else {
            DEMCR = 0u;
        }
        barrier();
        logv(DEMCR);
        logv(NSV(DEMCR));
        done("td-demcr");
    }
    /* ...and by the Non-secure state itself, for whom a Secure alias is no answer. */
    for (uint32_t i = 0u; i < 16u; i++) {
        fresh(0u);
        DEMCR = TRCENA | MON_EN | MON_REQ | ((i & 4u) != 0u ? MON_PEND : 0u);
        dauth(i & 1u);
        barrier();
        logv(DEMCR);
        MSR(primask_ns, 1u);
        ns_in[3] = (uint32_t)&DEMCR;
        ns_in[0] = ((i & 2u) != 0u ? ~MON_STEP : TRCENA) ^ ((i & 8u) != 0u ? MON_STEP : 0u);
        CODE(NS_MSP, LDR_R2_R3, 0x6018u /* str r0, [r3] */, 0xF3BFu, 0x8F4Fu,
             0x681Cu /* ldr r4, [r3] */);
        run(NS_MSP);
        logv(ns_out[2]);
        logv(ns_out[4]);
        logv(DEMCR);
        logv(NSV(DEMCR));
        logv(ICSR);
        DEMCR = TRCENA;
        NSV(DEMCR) = TRCENA;
        barrier();
        done("td-demcr-theirs");
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(i);
        SHPR3 = 0x40C060E0u;
        DFSR = 0u;
        for (uint32_t k = 0u; k < 6u; k++) {
            static const uint32_t k_at[] = {0xE000ED20u, 0xE000ED30u, 0xE000EDF0u,
                                            0xE000EE04u, 0xE000EE08u, 0xE000EFB8u};

            MSR(primask_ns, 1u);
            ns_in[3] = k_at[k];
            CODE(NS_MSP, LDR_R2_R3, NOP);
            run(NS_MSP);
            logv(ns_out[2] & (k == 2u ? 0xFCFFFFFFu : 0xFFFFFFFFu));
        }
        done("td-theirs");
    }
    /* What DHCSR keeps with nobody there: of either state's write, and by its alias. */
    for (uint32_t i = 0u; i < 6u; i++) {
        fresh(i & 1u);
        if (i < 4u) {
            *((i & 2u) == 0u ? &DHCSR : &NSV(DHCSR)) = 0xA05F002Eu;
        } else {
            MSR(primask_ns, 1u);
            ns_in[3] = (uint32_t)&DHCSR;
            ns_in[0] = 0xA05F002Eu;
            CODE(NS_MSP, 0x6018u, 0xF3BFu, 0x8F4Fu, 0x681Cu);
            run(NS_MSP);
            logv(ns_out[4] & 0xFCFFFFFFu);
        }
        barrier();
        logv(DHCSR & 0xFCFFFFFFu);
        logv(NSV(DHCSR) & 0xFCFFFFFFu);
        DHCSR = 0xA05F0000u;
        barrier();
        logv(DHCSR & 0xFCFFFFFFu);
        done("td-dhcsr");
    }
    /* Its priority, and what an access of a byte finds of it. */
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(i);
        SHPR3 = 0xFFFFFFFFu;
        logv(SHPR3);
        logv(NSV(SHPR3));
        NSV(SHPR3) = 0x20202020u;
        logv(SHPR3);
        logv(NSV(SHPR3));
        SHPR3 = 0u;
        logv(SHPR3);
        logv(NSV(SHPR3));
        done("td-priority");
    }
    /* Whose it is changes: not while it waits. */
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(i);
        DEMCR = TRCENA | MON_EN | MON_PEND;
        NSV(DEMCR) = TRCENA | MON_EN | MON_PEND;
        barrier();
        logv(DEMCR);
        dauth(i ^ 1u);
        logv(DEMCR);
        logv(NSV(DEMCR));
        NSV(DEMCR) = TRCENA | MON_EN;
        barrier();
        logv(DEMCR);
        DEMCR = TRCENA | MON_EN;
        barrier();
        logv(DEMCR);
        logv(NSV(DEMCR));
        done("td-while-pending");
    }
    /* DSCSR, whose selection a program may make. */
    for (uint32_t i = 0u; i < 4u; i++) {
        fresh(0u);
        DSCSR = i;
        barrier();
        logv(DSCSR);
        logv(NSV(DSCSR));
        logv(DEMCR);
        DSCSR = 0u;
        barrier();
        done("td-dscsr");
    }
}

/* What a handler does: which event, no more of it, and on. */
static void handled(uint32_t demcr)
{
    step(ALWAYS, ACT_READ, (uint32_t)&DFSR, 0u);
    step(ALWAYS, ACT_READ, (uint32_t)&DEMCR, 0u);
    step(ALWAYS, ACT_WRITE, (uint32_t)&DFSR, 0x3Fu);
    step(ALWAYS, ACT_WRITE, (uint32_t)&DEMCR, demcr);
}

static uint32_t stub(uint32_t bg)
{
    return (uint32_t)(bg < NS_MSP ? s_stub : ns_stub);
}

static void events(void)
{
    for (uint32_t i = 0u; i < 8u; i++) {
        const uint32_t bg = i >> 1;

        /* A BKPT. */
        fresh(i & 1u);
        DEMCR = TRCENA | MON_EN;
        handled(TRCENA | MON_EN);
        step(ALWAYS, ACT_NEXT, 0u, 0u);
        CODE(bg, BKPT, NOP, NOP, NOP);
        MSR(primask, 0u);
        run(bg);
        look();
        done("td-bkpt");

        /* ...that DebugMonitor cannot be taken for: by one state's mask. */
        for (uint32_t k = 0u; k < 4u; k++) {
            fresh(i & 1u);
            DEMCR = TRCENA | MON_EN;
            SHPR3 = 0x40u;
            handled(TRCENA | MON_EN);
            step(ALWAYS, ACT_NEXT, 0u, 0u);
            CODE(bg, BKPT, NOP, NOP, NOP);
            MSR(primask, k == 0u);
            if (k == 1u) {
                MSR(primask_ns, 1u);
            } else if (k == 2u) {
                AIRCR = KEY | PRIS;
                MSR(primask_ns, 1u);
            } else if (k == 3u) {
                MSR(basepri_ns, 0x40u);
            }
            run(bg);
            MSR(primask, 1u);
            look();
            done("td-bkpt-masked");
        }

        /* A comparator of the FPB's: the second instruction. */
        fresh(i & 1u);
        DEMCR = TRCENA | MON_EN;
        handled(TRCENA | MON_EN);
        step(ALWAYS, ACT_WRITE, (uint32_t)&FP_CTRL, FP_OFF);
        CODE(bg, NOP, NOP, NOP, NOP);
        FP_COMP(1) = (stub(bg) + 2u) | 1u;
        FP_CTRL = FP_ON;
        barrier();
        MSR(primask, 0u);
        run(bg);
        logv(FP_CTRL);
        look();
        done("td-fpb");

        /* A watchpoint: of a store, a barrier behind it. */
        fresh(i & 1u);
        DEMCR = TRCENA | MON_EN;
        handled(TRCENA | MON_EN);
        s_in[3] = (uint32_t)s_buf;
        ns_in[3] = (uint32_t)ns_buf;
        CODE(bg, STR_R2_R3, 0xF3BFu, 0x8F4Fu, 0xF3BFu, 0x8F6Fu, NOP, NOP);
        DWT_COMP(1) = bg < NS_MSP ? (uint32_t)s_buf : (uint32_t)ns_buf;
        DWT_FUNCTION(1) = 5u | 1u << 4 | 2u << 10;
        (void)DWT_FUNCTION(1);
        barrier();
        MSR(primask, 0u);
        run(bg);
        logv((DWT_FUNCTION(1) >> 24) & 1u);
        look();
        done("td-dwt");

        /* One instruction at a time. */
        fresh(i & 1u);
        DEMCR = TRCENA | MON_EN;
        step(ALWAYS, ACT_READ, (uint32_t)&DFSR, 0u);
        step(ALWAYS, ACT_WRITE, (uint32_t)&DFSR, 0x3Fu);
        step(0u, ACT_NEXT, 0u, 0u);
        step(0u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN | MON_STEP | MON_REQ);
        step(3u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN);
        CODE(bg, BKPT, NOP, NOP, NOP);
        MSR(primask, 0u);
        run(bg);
        look();
        done("td-step");
    }
}

/* From one state into the other, a step at a time, and back. */
static void across(void)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(i);
        DEMCR = TRCENA | MON_EN;
        step(ALWAYS, ACT_READ, (uint32_t)&DFSR, 0u);
        step(ALWAYS, ACT_WRITE, (uint32_t)&DFSR, 0x3Fu);
        step(0u, ACT_NEXT, 0u, 0u);
        step(0u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN | MON_STEP);
        step(7u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN);
        ns_in[3] = (uint32_t)gate_mid;
        ns_in[0] = 5u;
        CODE(NS_PSP, BKPT, BLX_R3, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP);
        MSR(primask, 0u);
        run(NS_PSP);
        look();
        done("td-step-gate");

        /* A breakpoint behind the gate, and none at its door. */
        for (uint32_t k = 0u; k < 2u; k++) {
            fresh(i);
            DEMCR = TRCENA | MON_EN;
            handled(TRCENA | MON_EN);
            step(ALWAYS, ACT_WRITE, (uint32_t)&FP_CTRL, FP_OFF);
            ns_in[3] = (uint32_t)gate_mid;
            ns_in[0] = 5u;
            CODE(NS_PSP, NOP, BLX_R3, NOP, NOP);
            FP_COMP(1) = (((uint32_t)gate_mid & ~1u) + 4u * k) | 1u;
            FP_CTRL = FP_ON;
            barrier();
            MSR(primask, 0u);
            run(NS_PSP);
            logv(FP_CTRL);
            look();
            done("td-fpb-gate");
        }
    }
    /* Into a handler of the Secure state's, which may be stepped or not. */
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(i);
        DEMCR = TRCENA | MON_EN;
        NVIC_IPR = 0x00000080u;
        NVIC_ISER = 1u;
        NVIC_ISPR = 1u;
        MSR(basepri, 0x80u);
        step(ALWAYS, ACT_READ, (uint32_t)&DFSR, 0u);
        step(ALWAYS, ACT_WRITE, (uint32_t)&DFSR, 0x3Fu);
        step(0u, ACT_NEXT, 0u, 0u);
        step(0u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN | MON_STEP);
        step(5u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN);
        if (i == 0u) {
            step(1u, ACT_MSR, SR_BASEPRI, 0u);
        } else {
            step(1u, ACT_GATE, (uint32_t)gate_echo, OP_BASEPRI);
        }
        CODE(NS_PSP, BKPT, NOP, NOP, NOP, NOP, NOP);
        MSR(primask, 0u);
        run(NS_PSP);
        look();
        done("td-step-irq");
    }
    /* A call of the other state's, where the Secure state may be stepped. */
    fresh(0u);
    DEMCR = TRCENA | MON_EN;
    step(ALWAYS, ACT_READ, (uint32_t)&DFSR, 0u);
    step(ALWAYS, ACT_WRITE, (uint32_t)&DFSR, 0x3Fu);
    step(0u, ACT_NEXT, 0u, 0u);
    step(0u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN | MON_STEP);
    step(4u, ACT_WRITE, (uint32_t)&DEMCR, TRCENA | MON_EN);
    s_in[3] = (uint32_t)ns_nothing & ~1u;
    CODE(S_PSP, BKPT, BLXNS_R3, NOP, NOP, NOP);
    MSR(primask, 0u);
    run(S_PSP);
    look();
    done("td-step-call");

    /* Pending, and the Non-secure state's by PRIS and its own priority. */
    for (uint32_t i = 0u; i < 4u; i++) {
        fresh(i & 1u);
        AIRCR = KEY | ((i & 2u) != 0u ? PRIS : 0u);
        SHPR3 = 0x40u;
        NSV(SHPR3) = 0x40u;
        handled(TRCENA | MON_EN);
        CODE(NS_PSP, NOP, NOP, NOP, NOP);
        DEMCR = TRCENA | MON_EN | MON_PEND;
        MSR(primask, 0u);
        run(NS_PSP);
        look();
        done("td-pend");
    }
}

void ask_debug(void)
{
    MSR(primask, 1u);
    registers();
    events();
    across();
}
