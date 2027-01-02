/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_ns.c - the Security Extension's suite, its Non-secure half: all of
 * this file, code and data, is in Non-secure memory (tz.ld).
 */
#include "tz.h"

volatile uint32_t ns_log[NLOG];
volatile uint32_t ns_nlog;
volatile uint32_t ns_entries;
volatile step_t ns_steps[NSTEPS];
volatile uint32_t ns_nsteps;
volatile uint32_t ns_in[16];
volatile uint32_t ns_out[16];
volatile uint32_t ns_fp[34];
volatile uint32_t ns_stub[16] __attribute__((aligned(32)));
volatile uint32_t ns_msp_stack[NSTACK] __attribute__((aligned(256)));
volatile uint32_t ns_psp_stack[NSTACK] __attribute__((aligned(256)));
volatile uint32_t ns_buf[64] __attribute__((aligned(256)));

#define PLACE(v)                                                               \
    place((v), ns_stub, (uint32_t)ns_code, (uint32_t)ns_code_end)

static void fp_now(uint32_t write)
{
    logv(FPCCR);
    logv(FPCAR);
    ns_fp_read(ns_fp);
    log_fp(ns_fp);
    logv(FPCCR);
    logv(MRS(control));
    if (write != 0u) {
        ns_fp_load(NS_FP);
    }
}

/* For one that is where nobody can look. */
static volatile uint32_t ns_no_frame[8];

static void special(uint32_t which, uint32_t v)
{
    switch (which) {
    case SR_PSP:
        MSR(psp, v);
        break;
    case SR_PSPLIM:
        MSR(psplim, v);
        break;
    case SR_CONTROL:
        MSR(control, v);
        break;
    case SR_FAULTMASK:
        MSR(faultmask, v);
        break;
    case SR_BASEPRI:
        MSR(basepri, v);
        break;
    default:
        break;
    }
}

/* Every Non-secure exception: saved[] is r0 to r12 and EXC_RETURN. */
void ns_hook(uint32_t *saved, uint32_t apsr)
{
    const uint32_t exc = MRS(ipsr);
    const uint32_t er = saved[13];
    const uint32_t n = ns_entries;
    const uint32_t sp = ((er & 0xCu) == 0xCu) ? MRS(psp) : (uint32_t)&saved[14];
    uint32_t *frame = (uint32_t *)sp;

    if ((er & 0x40u) == 0u && (!can_read(sp) || !can_read(sp + 28u))) {
        frame = (uint32_t *)ns_no_frame;
    }
    ns_entries = n + 1u;
    if (n >= 8u) {
        gate_bail();
    }
    logv(0xE5000000u | exc);
    logv(er);
    if ((er & 0x40u) == 0u && PLACE(frame[6]) == CODE_AT) {
        logv(CODE_AT); /* and the registers are the compiler's */
    } else {
        logv(apsr);
        log_regs(saved, 13u);
    }
    logv((uint32_t)&saved[14]);
    logv(MRS(psp));
    logv(MRS(control));
    logv(ICSR);
    if (exc >= 3u && exc <= 7u) {
        logv(CFSR);
        logv(HFSR);
        logv((CFSR & 0x80u) ? MMFAR : 0u);
        logv((CFSR & 0x8000u) ? BFAR : 0u);
    }
    if ((er & 0x40u) == 0u && PLACE(frame[6]) != CODE_AT) {
        for (uint32_t i = 0u; i < 8u; i++) {
            logv(PLACE(frame[i]));
        }
    }
    for (uint32_t i = 0u; i < ns_nsteps; i++) {
        const uint32_t a = ns_steps[i].a;
        const uint32_t b = ns_steps[i].b;

        if (ns_steps[i].when != n && ns_steps[i].when != ALWAYS) {
            continue;
        }
        switch (ns_steps[i].act) {
        case ACT_SKIP:
            if ((er & 0x40u) != 0u) {
                gate_skip(er);
            } else {
                frame[6] = (uint32_t)ns_back & ~1u;
                frame[7] = (frame[7] & 0xF80F03FFu) | (1u << 24);
            }
            break;
        case ACT_LR_XOR:
            saved[13] ^= a;
            break;
        case ACT_LR_SET:
            saved[13] = a;
            break;
        case ACT_WRITE:
            REG(a) = b;
            barrier();
            break;
        case ACT_READ:
            logv(REG(a));
            break;
        case ACT_CLOBBER:
            for (uint32_t r = 4u; r < 12u; r++) {
                saved[r] = CLOBBER + r;
            }
            break;
        case ACT_FP:
        case ACT_FP_WRITE:
            fp_now(ns_steps[i].act == ACT_FP_WRITE);
            break;
        case ACT_FRAME:
            frame[a] = b;
            break;
        case ACT_GATE:
            logv(((uint32_t (*)(uint32_t))a)(b));
            break;
        case ACT_CPSIE:
            __asm__ volatile("cpsie i\n isb");
            break;
        case ACT_MSR:
            special(a, b);
            break;
        case ACT_NEXT:
            if ((exc <= 7u || exc == 12u) && (er & 0x40u) == 0u) {
                frame[6] += insn_len(frame[6]);
            }
            break;
        case ACT_PRIV:
            if (exc == 11u) {
                MSR(control, MRS(control) & ~1u);
            }
            break;
        case ACT_MEND: /* on PSP, whatever it holds */
            if (exc <= 7u && (er & 0x4Cu) == 0x0Cu) {
                const uint32_t at =
                    a - 0x20u - ((er & 0x10u) != 0u ? 0u : 0x48u);

                make_frame((volatile uint32_t *)at, (uint32_t)ns_back);
                MSR(psp, at);
            }
            break;
        case ACT_FP_WORD:
            ns_fp_word(NS_FP + 7u);
            break;
        case ACT_BAIL:
            gate_bail();
        default:
            break;
        }
    }
    logv(0xE5FF0000u | n);
}

/* What the Non-secure state sees at the addresses of the registers. */
void ns_regs(void)
{
    static const uint16_t at[] = {
        0x00C, 0x010, 0x014, 0x100, 0x200, 0x300, 0x380, 0x400, 0xD04,
        0xD08, 0xD0C, 0xD10, 0xD14, 0xD18, 0xD1C, 0xD20, 0xD24, 0xD28,
        0xD2C, 0xD88, 0xD8C, 0xD90, 0xD94, 0xD98, 0xD9C, 0xDA0, 0xDC0,
        0xDD0, 0xDD4, 0xDD8, 0xDDC, 0xDE0, 0xDE4, 0xDE8, 0xF34, 0xF38,
        0xF3C,
    };

    for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]); i++) {
        logv(REG(0xE000E000u + at[i]));
    }
}

void ns_specials(void)
{
    logv(MRS(msp));
    logv(MRS(psp));
    logv(MRS(msplim));
    logv(MRS(psplim));
    logv(MRS(primask));
    logv(MRS(basepri));
    logv(MRS(faultmask));
    logv(MRS(control));
    logv(MRS(xpsr) & 0xF80F01FFu);
    /* The other state's names, from the state that has them. */
    logv(MRS(msp_ns));
    logv(MRS(primask_ns));
    logv(MRS(control_ns));
}

void ns_tt(uint32_t addr)
{
    uint32_t v;

    __asm__ volatile("tt %0, %1" : "=r"(v) : "r"(addr));
    logv(v);
    __asm__ volatile("ttt %0, %1" : "=r"(v) : "r"(addr));
    logv(v);
}

void ns_fp_use(void)
{
    fp_now(1u);
}

void ns_nothing(void)
{
}
