/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz.c - the Security Extension, asked of a Cortex-M33 (an RP2350's, from
 * the state it starts in) and of the frontend `armv8m-tz`: run.py --suite
 * tz --board rp2350. tz.h says how the image is laid out.
 *
 * A test is one line: what each handler saw, in the order they were
 * entered, and what the context they interrupted came back with. Nothing
 * here says what is right -- the board does.
 */
#include "tz_ask.h"

extern void diff_putc(char c);
extern void diff_stop(void) __attribute__((noreturn));

volatile uint32_t s_in[16];
volatile uint32_t s_out[16];
volatile uint32_t s_fp[34];
volatile uint32_t s_stub[16] __attribute__((aligned(32)));
volatile uint32_t s_psp_stack[NSTACK] __attribute__((aligned(256)));
volatile uint32_t s_buf[64] __attribute__((aligned(256)));

/* ------------------------------------------------------------------ */
/* The console                                                         */
/* ------------------------------------------------------------------ */

/* TZ_HOLD: where the text waits for the end. A probe that reads the console in the
 * Secure state's memory is refused while tz_dbg.c has closed it, and comes no more. */
#ifdef TZ_HOLD
static uint32_t held;
static void out(char c)
{
    ((volatile char *)TZ_HOLD)[held++] = c;
}
#else
#define out diff_putc
#endif

static void puts_(const char *s)
{
    while (*s != '\0') {
        out(*s++);
    }
}

static void putx(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        out("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

void emit(const char *name)
{
    puts_("t ");
    puts_(name);
    for (uint32_t i = 0u; i < ns_nlog; i++) {
        out(' ');
        putx(ns_log[i]);
    }
    out('\n');
    ns_nlog = 0u;
}

/* rp2350_con.c's, for a fault before there is anything to log it. */
void board_fault(const uint32_t *frame, uint32_t ipsr);

/* ------------------------------------------------------------------ */
/* Handlers                                                            */
/* ------------------------------------------------------------------ */

void fp_now(uint32_t write)
{
    logv(FPCCR);
    logv(NSV(FPCCR));
    logv(FPCAR);
    logv(NSV(FPCAR));
    s_fp_read(s_fp);
    log_fp(s_fp);
    logv(FPCCR);
    logv(NSV(FPCCR));
    logv(MRS(control));
    if (write != 0u) {
        s_fp_load(S_FP);
    }
}

/* Where the frame of an entry is, whose EXC_RETURN is `er`; `msp` is what
 * MSP was then. */
static uint32_t *frame_of(uint32_t er, uint32_t msp)
{
    const uint32_t s = er & 0x40u;
    const uint32_t spsel =
        (((er & 1u) != 0u) == (s != 0u))
            ? er & 4u
            : (s != 0u ? MRS(control) & 2u : MRS(control_ns) & 2u);
    const uint32_t psp = (er & 8u) != 0u && spsel != 0u;
    uint32_t sp;

    if (s != 0u) {
        sp = psp ? MRS(psp) : msp;
        if ((er & 0x20u) == 0u || (er & 1u) == 0u) {
            sp += 0x28u;
        }
    } else {
        sp = psp ? MRS(psp_ns) : MRS(msp_ns);
    }
    return (uint32_t *)sp;
}

static uint32_t placed(uint32_t v)
{
    return place(place(v, s_stub, (uint32_t)s_code, (uint32_t)s_code_end),
                 ns_stub, (uint32_t)ns_code, (uint32_t)ns_code_end);
}

static void skip(uint32_t er, uint32_t msp)
{
    uint32_t *const frame = frame_of(er, msp);

    frame[6] = (uint32_t)((er & 0x40u) ? s_back : ns_back) & ~1u;
    frame[7] = (frame[7] & 0xF81F03FFu) | (1u << 24);
}

static void log_fault(void)
{
    logv(CFSR);
    logv(NSV(CFSR));
    logv(HFSR);
    logv(SFSR);
    logv((SFSR & 0x40u) ? SFAR : 0u);
    logv((CFSR & 0x80u) ? MMFAR : 0u);
    logv((CFSR & 0x8000u) ? BFAR : 0u);
}

/*
 * A test whose handlers do not come to an end: out of whatever is active,
 * to the end of the context, on a frame made for it. The one a Non-secure
 * exception returns by has r4 to r11 under it, and a Secure one's has not.
 * clean() puts down what is left active.
 */
#ifdef TZ_DEBUG /* each step is one */
#define MANY 24u
#else
#define MANY 8u
#endif

void s_bail(uint32_t under)
{
    volatile uint32_t *k = &s_psp_stack[64];

    logv(0xBA110000u | MRS(ipsr));
    MSR(psplim, 0u);
    MSR(control, MRS(control) & ~1u);
    if (under != 0u) {
        k[0] = 0xFEFA125Bu;
        k += 10;
    }
    k[6] = (uint32_t)s_back & ~1u;
    k[7] = 1u << 24;
    MSR(psp, (uint32_t)&s_psp_stack[64]);
}

static volatile uint32_t s_no_frame[18];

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
    case SR_PSP_NS:
        MSR(psp_ns, v);
        break;
    case SR_PSPLIM_NS:
        MSR(psplim_ns, v);
        break;
    case SR_CONTROL_NS:
        MSR(control_ns, v);
        break;
    default:
        MSR(faultmask_ns, v);
        logv(MRS(faultmask_ns));
        break;
    }
}

/* A frame for a context on its PSP, whichever state it is of, `sp` being
 * what is to be left of the stack; with r4 to r11 and the FP registers under
 * and over it if `er` says that they are there. */
static void mend(uint32_t er, uint32_t sp)
{
    const uint32_t fp = (er & 0x10u) != 0u ? 0u : 0x48u;
    const uint32_t all =
        (er & 0x40u) != 0u && fp != 0u && (FPCCR & (1u << 26)) != 0u ? 0x40u
                                                                    : 0u;
    uint32_t at = sp - 0x20u - fp - all;

    if ((er & 8u) == 0u) {
        return;
    }
    make_frame((volatile uint32_t *)at,
               (uint32_t)((er & 0x40u) ? s_back : ns_back));
    if ((er & 0x40u) == 0u) {
        MSR(psp_ns, at);
        return;
    }
    if ((er & 0x20u) == 0u || (er & 1u) == 0u) {
        at -= 0x28u;
        *(volatile uint32_t *)at = 0xFEFA125Au | (fp != 0u ? 0u : 1u);
        for (uint32_t i = 2u; i < 10u; i++) {
            ((volatile uint32_t *)at)[i] = CLOBBER + 2u + i;
        }
    }
    MSR(psp, at);
}

/* Every Secure exception: saved[] is r0 to r12 and EXC_RETURN. */
void s_hook(uint32_t *saved, uint32_t apsr)
{
    const uint32_t exc = MRS(ipsr);
    const uint32_t er = saved[13];
    const uint32_t n = ns_entries;
    const uint32_t msp = (uint32_t)&saved[14];
    uint32_t *frame = frame_of(er, msp);
    const uint32_t below =
        (er & 0x40u) != 0u && ((er & 0x20u) == 0u || (er & 1u) == 0u) ? 10u : 0u;

    if (!can_read((uint32_t)(frame - below)) ||
        !can_read((uint32_t)(frame + 7))) {
        frame = (uint32_t *)&s_no_frame[10]; /* where nobody can look */
    }

    ns_entries = n + 1u;
    if (n >= MANY) {
        s_bail(0u);
        saved[13] = 0xFFFFFFFDu;
        return;
    }
    logv(0xE5010000u | exc);
    logv(er);
    if (placed(frame[6]) == CODE_AT) {
        logv(CODE_AT); /* and the registers are the compiler's */
    } else {
        logv(apsr);
        log_regs(saved, 13u);
    }
    logv(msp);
    logv(MRS(psp));
    logv(MRS(control));
    logv(MRS(msp_ns));
    logv(MRS(psp_ns));
    logv(MRS(control_ns));
    logv(ICSR);
    if (exc >= 3u && exc <= 7u) {
        log_fault();
    }
    for (uint32_t i = 0u;
         i < 8u + below && placed(frame[6]) != CODE_AT; i++) {
        logv(placed(*(frame - below + i)));
    }
    for (uint32_t i = 0u; i < ns_nsteps; i++) {
        const uint32_t a = ns_steps[i].a;
        const uint32_t b = ns_steps[i].b;

        if (ns_steps[i].when != n && ns_steps[i].when != ALWAYS) {
            continue;
        }
        switch (ns_steps[i].act) {
        case ACT_SKIP:
            skip(er, msp);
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
        case ACT_CALL_NS:
            logv(call_ns(a, b));
            logv(MRS(ipsr));
            break;
        case ACT_CPSIE:
            __asm__ volatile("cpsie i\n isb");
            break;
        case ACT_FNC: /* under the room that ns_run left (tz.S) */
            ((volatile uint32_t *)(s_saved - ROOM))[-1] ^= a;
            break;
        case ACT_MSR:
            special(a, b);
            break;
        case ACT_NEXT:
            if (exc <= 7u || exc == 12u) {
                frame[6] += insn_len(frame[6]);
            }
            break;
        case ACT_PRIV:
            if (exc == 11u) {
                MSR(control, MRS(control) & ~1u);
            }
            break;
        case ACT_MEND:
            if (exc <= 7u) {
                mend(er, a);
            }
            break;
        case ACT_FP_WORD:
            s_fp_word(S_FP + 7u);
            break;
        case ACT_SP_NS:
            logv(MRS(sp_ns));
            break;
        case ACT_BAIL:
            s_bail(0u);
            saved[13] = 0xFFFFFFFDu;
            return;
#ifdef TZ_V81M
        case ACT_S_SPSEL:
            saved[13] ^= 4u;
            break;
#endif
        default:
            break;
        }
    }
    logv(0xE5FF0000u | n);
}

/* The gate a Non-secure handler asks when the frame is not its own. */
void s_gate_skip(uint32_t er, uint32_t msp)
{
    skip(er, msp);
}

/*
 * The other gate: what the Secure state is entered with -- or, by the top
 * byte of its argument, something done for the caller.
 */
uint32_t s_gate_echo(uint32_t a, uint32_t lr)
{
    logv(0x6A7E0000u);
    logv(lr);
    logv(MRS(xpsr) & 0x010001FFu);
    logv(MRS(control));
    logv(MRS(control_ns));
    switch (a & 0xFF000000u) {
    case OP_ICSR:
        ICSR = a << 8;
        barrier();
        break;
    case OP_ISPR:
        NVIC_ISPR = a & 0xFFu;
        barrier();
        break;
    case OP_MPU:
        MPU_CTRL = a & 0xFFu;
        barrier();
        break;
#ifdef TZ_DEBUG
    case OP_BASEPRI:
        MSR(basepri, a & 0xFFu);
        break;
#endif
    case OP_SHCSR:
        NSV(SHCSR) = a & 0xFFFFFFu;
        barrier();
        logv(SHCSR);
        logv(NSV(SHCSR));
        break;
    default:
        break;
    }
    return a + 1u;
}

/* ------------------------------------------------------------------ */
/* A context                                                           */
/* ------------------------------------------------------------------ */

void step(uint32_t when, uint32_t act, uint32_t a, uint32_t b)
{
    volatile step_t *const s = &ns_steps[ns_nsteps++];

    s->when = when;
    s->act = act;
    s->a = a;
    s->b = b;
}

uint32_t s_top, ns_top;

/* Everything as it is before each test. */
void clean(void)
{
    MSR(primask, 1u);
    MSR(faultmask, 0u);
    MSR(basepri, 0u);
    MSR(faultmask_ns, 0u);
    MSR(primask_ns, 0u);
    MSR(basepri_ns, 0u);
    MSR(msplim_ns, 0u);
    MSR(psplim_ns, 0u);
    MSR(psplim, 0u);
    ICSR = PENDSVCLR | PENDSTCLR;
    NSV(ICSR) = PENDSVCLR | PENDSTCLR;
    NVIC_ICER = 0xFFu;
    NVIC_ICPR = 0xFFu;
    NVIC_ITNS = 0xAAu; /* the odd ones are Non-secure */
    NVIC_IPR = 0u;
    SHPR1 = SHPR2 = SHPR3 = 0u;
    NSV(SHPR1) = 0u;
    NSV(SHPR2) = 0u;
    NSV(SHPR3) = 0u;
    AIRCR = KEY;
    NSV(AIRCR) = KEY;
    SHCSR = FAULTS_S;
    NSV(SHCSR) = FAULTS_NS;
    CFSR = 0xFFFFFFFFu;
    NSV(CFSR) = 0xFFFFFFFFu;
    HFSR = 0xFFFFFFFFu;
    SFSR = 0xFFFFFFFFu;
    MPU_CTRL = 0u;
    NSV(MPU_CTRL) = 0u;
    CCR = 0x200u;
    NSV(CCR) = 0x200u;
    NSACR = 0xC00u;
    CPACR |= 0xFu << 20;
    NSV(CPACR) |= 0xFu << 20;
    FPCCR = 0xC0000000u | (1u << 2);
    NSV(FPCCR) = 0xC0000000u; /* LSPEN is one, and both write it */
    barrier();
    for (uint32_t i = 0u; i < NSTACK; i++) {
        s_psp_stack[i] = FILL;
        ns_msp_stack[i] = FILL;
        ns_psp_stack[i] = FILL;
    }
    for (uint32_t i = 0u; i < 13u; i++) {
        s_in[i] = S_PAT + i;
        ns_in[i] = NS_PAT + i;
    }
    s_in[13] = 0x90000000u;
    ns_in[13] = 0x60000000u;
    for (uint32_t i = 0u; i < 16u; i++) {
        s_out[i] = 0u;
        ns_out[i] = 0u;
    }
    MSR(msp_ns, TOP(ns_msp_stack));
    MSR(psp_ns, TOP(ns_psp_stack));
    MSR(control_ns, 0u);
    MSR(control, 0u);
    s_top = TOP(s_psp_stack);
    ns_top = TOP(ns_psp_stack);
    NSV(VTOR) = (uint32_t)ns_vectors;
    ns_entries = 0u;
    ns_nsteps = 0u;
}

/* `n` halfwords for it to run, and then its way back. */
void code(uint32_t bg, const uint16_t *hw, uint32_t n)
{
    volatile uint16_t *const to =
        (volatile uint16_t *)(bg < NS_MSP ? s_stub : ns_stub);

    for (uint32_t i = 0u; i < n; i++) {
        to[i] = hw[i];
    }
    if ((n & 1u) != 0u) {
        to[n++] = 0xBF00u;
    }
    to[n] = 0xF8DFu; /* ldr pc, [pc, #0] */
    to[n + 1u] = 0xF000u;
    ((volatile uint32_t *)to)[n / 2u + 1u] =
        (uint32_t)(bg < NS_MSP ? s_back : ns_back) | 1u;
    barrier();
}

void log_stack(const volatile uint32_t *k)
{
    for (uint32_t i = 0u; i < NSTACK; i++) {
        if (k[i] != FILL) {
            logv((uint32_t)&k[i]);
            logv(placed(k[i]));
        }
    }
}

void run(uint32_t bg)
{
    const volatile uint32_t *const out = (bg < NS_MSP) ? s_out : ns_out;
    uint32_t left = 0u;

    if (bg < NS_MSP) {
        s_run((uint32_t)s_stub | 1u, bg == S_PSP ? s_top : 0u);
    } else {
        MSR(psp_ns, ns_top);
        MSR(control_ns, MRS(control_ns) | ((bg == NS_PSP) ? 2u : 0u));
        left = ns_run((uint32_t)ns_stub);
    }
    logv(0xB0000000u | bg);
    logv(left);
    log_regs(out, 13u);
    logv(out[13]);
    logv(out[14] & 0xF80F01FFu);
    logv(out[15]);
    logv(MRS(xpsr) & 0x1FFu);
    logv(MRS(control));
    logv(MRS(control_ns));
    logv(MRS(primask_ns));
    logv(SHCSR);
    logv(NSV(SHCSR));
    if (bg == S_PSP) {
        log_stack(s_psp_stack);
    }
    if (bg == NS_PSP) {
        log_stack(ns_psp_stack);
    }
}

void go(uint32_t bg, const char *name)
{
    run(bg);
    emit(name);
}

void tt(uint32_t addr)
{
    uint32_t v;

    __asm__ volatile("tt %0, %1" : "=r"(v) : "r"(addr));
    logv(v & TT_MASK);
    __asm__ volatile("ttt %0, %1" : "=r"(v) : "r"(addr));
    logv(v & TT_MASK);
    __asm__ volatile("tta %0, %1" : "=r"(v) : "r"(addr));
    logv(v & TT_MASK);
    __asm__ volatile("ttat %0, %1" : "=r"(v) : "r"(addr));
    logv(v & TT_MASK);
}

void region(volatile uint32_t *base, uint32_t n, uint32_t lo,
                   uint32_t hi, uint32_t ap)
{
    base[1] = n;             /* RNR, from MPU_CTRL */
    base[2] = lo | ap;       /* AP[2:1] and XN */
    base[3] = (hi & ~0x1Fu) | 1u;
}

void mpu_clear(volatile uint32_t *base)
{
    base[0] = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        base[1] = i;
        base[3] = 0u;
        base[2] = 0u;
    }
    barrier();
}

void pend_set(uint32_t set)
{
    NVIC_ISER = 3u;
    if ((set & P_SV_S) != 0u) {
        ICSR = PENDSVSET;
    }
    if ((set & P_ST_S) != 0u) {
        ICSR = PENDSTSET;
    }
    if ((set & P_SV_NS) != 0u) {
        NSV(ICSR) = PENDSVSET;
    }
    if ((set & P_ST_NS) != 0u) {
        NSV(ICSR) = PENDSTSET;
    }
    NVIC_ISPR = (set >> 4) & 3u;
    barrier();
}

/* The Secure SysTick and PendSV at 0x40 and 0xC0, the Non-secure ones the
 * same, and the interrupts between. */
void prios(void)
{
    SHPR3 = 0x40C00000u;
    NSV(SHPR3) = 0x40C00000u;
    NVIC_IPR = 0x00008080u;
}

/* cpsie i; isb; nop; nop -- and before it whatever a test needs. */
void enter(const char *name, uint32_t bg, uint32_t set)
{
    CODE(bg, 0xB662u, 0xF3BFu, 0x8F6Fu, 0xBF00u, 0xBF00u);
    if (bg >= NS_MSP) {
        MSR(primask_ns, 1u);
        pend_set(set);
        MSR(primask, 0u);
    } else {
        pend_set(set);
    }
    go(bg, name);
}

/* One instruction, r3 being an address, in each of the four contexts that
 * `bgs` names; whatever it raises is skipped. */
void one(const char *name, uint32_t bgs, uint32_t enc, uint32_t r3)
{
    for (uint32_t bg = 0u; bg < 4u; bg++) {
        uint16_t hw[3];

        if ((bgs & (1u << bg)) == 0u) {
            continue;
        }
        clean();
        MSR(primask, 0u);
        for (uint32_t i = 0u; i < 4u; i++) {
            step(i, ACT_SKIP, 0u, 0u);
        }
        s_in[3] = ns_in[3] = r3;
        hw[0] = (uint16_t)(enc >> 16);
        hw[1] = (uint16_t)enc;
        code(bg, (enc >> 16) != 0u ? hw : &hw[1], (enc >> 16) != 0u ? 2u : 1u);
        go(bg, name);
    }
}

/* Two regions over one place are nobody's: refused to privileged code too.
 * Everything else is as without an MPU. */
void refuse(volatile uint32_t *mpu, uint32_t lo, uint32_t hi,
                   uint32_t on)
{
    region(mpu, 6u, lo, hi, 0u);
    region(mpu, 7u, lo, hi, 0u);
    mpu[0] = on ? 5u : 0u;
    barrier();
}

void clean_all(void)
{
    clean();
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

uint32_t top_of(uint32_t bg)
{
    return bg < NS_MSP ? TOP(s_psp_stack) : TOP(ns_psp_stack);
}

/* What a fault's handler does for a context on its PSP: the MPUs off, and a
 * frame that can be returned to. */
void mend_faults(uint32_t bg)
{
    step(ALWAYS, ACT_MEND, top_of(bg), 0u);
}

volatile uint32_t *mpu_of(uint32_t bg)
{
    return bg < NS_MSP ? MPU_S : MPU_NS;
}

/* The MPU's part of that, `on` at once or not. */
void bad_mpu(uint32_t bg, uint32_t bad, uint32_t on)
{
    const uint32_t lo = top_of(bg) - (bad == BAD_MPU_FIRST ? 0x40u : 0x20u);

    s_top = TOP(s_psp_stack) - (bad == BAD_MPU ? 0u : 0x10u);
    ns_top = TOP(ns_psp_stack) - (bad == BAD_MPU ? 0u : 0x10u);
    refuse(mpu_of(bg), lo, lo + 0x1Fu, on);
}

/* The faults there are, and at what priority. */
void faults(uint32_t i)
{
    if (i == 1u) {
        SHCSR = 0u;
        NSV(SHCSR) = 0u;
    } else if (i == 2u) {
        SHPR1 = 0xE0E0E0E0u;
        NSV(SHPR1) = 0x00E000E0u;
    }
}

void fp_in_use(uint32_t bg)
{
    if (bg < NS_MSP) {
        s_fp_load(S_FP);
    } else {
        call_ns((uint32_t)ns_fp_use, 0u);
        ns_nlog = 0u;
    }
}

/* ------------------------------------------------------------------ */

static void say(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

#ifndef DBG_QUIET
#define DBG_QUIET 0x200000u
#endif

int main(void)
{
    /* Nobody's memory, and what is after the last of the gates. */
    for (uint32_t a = AT(0x0C400u); a < AT(0x10000u); a += 4u) {
        REG(a) = 0u;
    }
    REG(AT(0x0C400u)) = 0xDE00DE00u;
    VTOR = (uint32_t)s_vectors;
    NSV(VTOR) = (uint32_t)ns_vectors;
    SAU_CTRL = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        SAU_RNR = i;
        SAU_RBAR = 0u;
        SAU_RLAR = 0u;
    }
    SAU_RNR = 1u;
    SAU_RBAR = AT(0x10000u);
    SAU_RLAR = AT(0x17FE1u);
    SAU_RNR = 2u;
    SAU_RBAR = AT(0x0C000u);
    SAU_RLAR = AT(0x0C3E3u);
    SAU_RNR = 3u;
    SAU_RBAR = HOLE - 0x2000u;
    SAU_RLAR = 0x2FFFFFE1u;
    SAU_CTRL = 1u;
    barrier();
    say("SYS-BEGIN\n");
#ifdef TZ_DEBUG
    /* DebugMonitor is a program's only where no debugger is (dbg.c). */
    say("DBG-WAIT\n");
    for (uint32_t i = 0u, quiet = 0u; i < 0x4000000u && quiet < DBG_QUIET; i++) {
        quiet = (REG(0xE000EDF0u) & 1u) != 0u ? 0u : quiet + 1u;
    }
    ask_debug();
#ifdef TZ_HOLD
    for (uint32_t i = 0u; i < held; i++) {
        diff_putc(((volatile char *)TZ_HOLD)[i]);
    }
    held = 0u;
#endif
#else
    ask_state();
    ask_exceptions();
    ask_corners();
#ifdef TZ_V81M
    ask_v81();
#endif
#ifdef TZ_IDAU
    ask_idau();
#endif
#endif
    say("DIFF-END\n");
    diff_stop();
}
