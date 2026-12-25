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
#include "tz.h"

extern void s_vectors(void);
extern void s_back(void);
extern void s_back_lr(void);
extern void ns_back_lr(void);
extern void s_run(uint32_t pc, uint32_t psp);
extern uint32_t ns_run(uint32_t pc);
extern uint32_t call_ns(uint32_t fn, uint32_t arg);
extern void s_fp_read(volatile uint32_t *to);
extern void s_fp_load(uint32_t pat);
extern void s_fp_word(uint32_t v);
extern void s_vlstm(volatile uint32_t *at);
extern void s_vlldm(volatile uint32_t *at);
extern void diff_putc(char c);
extern void diff_stop(void) __attribute__((noreturn));

volatile uint32_t s_in[16];
volatile uint32_t s_out[16];
static volatile uint32_t s_fp[34];
static volatile uint32_t s_stub[16] __attribute__((aligned(32)));
static volatile uint32_t s_psp_stack[NSTACK] __attribute__((aligned(256)));
static volatile uint32_t s_buf[64] __attribute__((aligned(256)));

/* What a run ends with, on top of which its frames are pushed. */
#define TOP(stack) ((uint32_t)&(stack)[NSTACK - 8u])

/* Past the end of the RAM of either, in a region that is Non-secure. */
#define HOLE 0x20082000u

/* ------------------------------------------------------------------ */
/* The console                                                         */
/* ------------------------------------------------------------------ */

static void puts_(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

static void putx(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static void emit(const char *name)
{
    puts_("t ");
    puts_(name);
    for (uint32_t i = 0u; i < ns_nlog; i++) {
        diff_putc(' ');
        putx(ns_log[i]);
    }
    diff_putc('\n');
    ns_nlog = 0u;
}

/* rp2350_con.c's, for a fault before there is anything to log it. */
void board_fault(const uint32_t *frame, uint32_t ipsr);

/* ------------------------------------------------------------------ */
/* Handlers                                                            */
/* ------------------------------------------------------------------ */

static void fp_now(uint32_t write)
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
#define MANY 8u

void s_bail(uint32_t under)
{
    volatile uint32_t *k = &s_psp_stack[64];

    logv(0xBA110000u | MRS(ipsr));
    MSR(psplim, 0u);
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
            if (exc <= 7u) {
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
#define OP_STACK 0x55000000u /* the word (a >> 16 & 0xFF) of MSP ^= a & 0xFFFF */
#define OP_ICSR 0x56000000u  /* ICSR = a << 8                                  */
#define OP_ISPR 0x57000000u  /* pend the interrupts of a's low bits            */
#define OP_MPU 0x58000000u   /* MPU_CTRL = a's low bits                        */

uint32_t s_gate_echo(uint32_t a, uint32_t lr)
{
    volatile uint32_t *const msp =
        (volatile uint32_t *)((uint32_t)__builtin_frame_address(0));

    (void)msp;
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
    default:
        break;
    }
    return a + 1u;
}

/* ------------------------------------------------------------------ */
/* A context                                                           */
/* ------------------------------------------------------------------ */

static void step(uint32_t when, uint32_t act, uint32_t a, uint32_t b)
{
    volatile step_t *const s = &ns_steps[ns_nsteps++];

    s->when = when;
    s->act = act;
    s->a = a;
    s->b = b;
}

#define KEY 0x05FA0000u
#define PRIS (1u << 14)
#define BFHFNMINS (1u << 13)
#define FAULTS_S 0x000F0000u  /* SHCSR: MemManage to SecureFault */
#define FAULTS_NS 0x00070000u

/* Where the stacks of a run are at first. */
static uint32_t s_top, ns_top;

/* Everything as it is before each test. */
static void clean(void)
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
    NSV(FPCCR) = 0x80000000u;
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

/* Where a context runs: the state, and which of its stacks. */
enum { S_MSP, S_PSP, NS_MSP, NS_PSP };

/* `n` halfwords for it to run, and then its way back. */
static void code(uint32_t bg, const uint16_t *hw, uint32_t n)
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

#define CODE(bg, ...)                                                          \
    do {                                                                       \
        static const uint16_t hw_[] = {__VA_ARGS__};                           \
        code((bg), hw_, sizeof(hw_) / 2u);                                     \
    } while (0)

static void log_stack(const volatile uint32_t *k)
{
    for (uint32_t i = 0u; i < NSTACK; i++) {
        if (k[i] != FILL) {
            logv((uint32_t)&k[i]);
            logv(placed(k[i]));
        }
    }
}

static void run(uint32_t bg)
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

static void go(uint32_t bg, const char *name)
{
    run(bg);
    emit(name);
}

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
    MSR(psplim, 0x20004000u);
    MSR(msplim_ns, 0x20010101u);
    MSR(psplim_ns, 0xFFFFFFFFu);
    logv(MRS(msplim_ns));
    logv(MRS(psplim_ns));
    MSR(psplim_ns, 0x20010208u);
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
    MSR(sp_ns, 0x20010443u); /* CONTROL_NS says which: PSP_NS */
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

/* The IDAU's region number and its valid bit are the part's. */
#define TT_MASK 0x007FFFFFu

static void tt(uint32_t addr)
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

static void region(volatile uint32_t *base, uint32_t n, uint32_t lo,
                   uint32_t hi, uint32_t ap)
{
    base[1] = n;             /* RNR, from MPU_CTRL */
    base[2] = lo | ap;       /* AP[2:1] and XN */
    base[3] = (hi & ~0x1Fu) | 1u;
}

#define MPU_S (&MPU_CTRL)
#define MPU_NS (&NSV(MPU_CTRL))

static void mpu_clear(volatile uint32_t *base)
{
    base[0] = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        base[1] = i;
        base[3] = 0u;
        base[2] = 0u;
    }
    barrier();
}

static void t_tt(void)
{
    static const uint32_t at[] = {
        0x20000000u, 0x20004000u, 0x2000C000u, 0x2000C3FFu, 0x2000C400u,
        0x20010000u, 0x20010100u, 0x20017FFFu, 0x20018000u, 0x2001A000u,
        0x20082000u, 0xE000E000u, 0xE002E000u, 0xE0000000u, 0xE0020000u,
        0xF0000000u, 0xFFFFFFFFu,
    };

    for (uint32_t round = 0u; round < 4u; round++) {
        clean();
        mpu_clear(MPU_S);
        mpu_clear(MPU_NS);
        if (round != 0u) {
            /* Regions whose permissions differ, over parts of each. */
            region(MPU_S, 1u, 0x20004000u, 0x2000401Fu, 6u);
            region(MPU_S, 2u, 0x2000C000u, 0x2000C01Fu, 2u);
            region(MPU_S, 3u, 0x20010000u, 0x200100FFu, 0u);
            region(MPU_NS, 4u, 0x20010000u, 0x200100FFu, 6u);
            region(MPU_NS, 5u, 0x20010100u, 0x2001011Fu, 2u);
            region(MPU_NS, 6u, 0x20004000u, 0x200040FFu, 2u);
            region(MPU_NS, 7u, 0x20017FE0u, 0x20018FFFu, 4u);
            MPU_CTRL = 5u;
            NSV(MPU_CTRL) = (round == 2u) ? 1u : 5u;
        }
        if (round == 3u) { /* unprivileged, so its code needs a region */
            region(MPU_NS, 3u, 0x20010200u, 0x20017FDFu, 2u);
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
    SAU_RBAR = 0x2001A000u;
    SAU_RLAR = 0x2001A001u;
    SAU_RNR = 7u;
    SAU_RBAR = 0x2001A000u;
    SAU_RLAR = 0x2001A003u;
    barrier();
    tt(0x2001A000u);
    tt(0x2001A01Fu);
    tt(0x2001A020u);
    SAU_RNR = 6u;
    SAU_RLAR = 0u;
    barrier();
    tt(0x2001A000u);
    SAU_RNR = 7u;
    SAU_RLAR = 0u;
    barrier();
    emit("tz-tt-sau");
}

/* ------------------------------------------------------------------ */
/* Gates                                                               */
/* ------------------------------------------------------------------ */

/* One instruction, r3 being an address, in each of the four contexts that
 * `bgs` names; whatever it raises is skipped. */
static void one(const char *name, uint32_t bgs, uint32_t enc, uint32_t r3)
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

#define BGS_S 3u
#define BGS_NS 12u
#define BX_R3 0x4718u
#define BLX_R3 0x4798u
#define BXNS_R3 0x471Cu
#define BLXNS_R3 0x479Cu
#define LDR_R2_R3 0x681Au
#define STR_R2_R3 0x601Au
#define SG 0xE97FE97Fu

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
/* Entry and return                                                    */
/* ------------------------------------------------------------------ */

/* What is made pending, as a set. */
#define P_SV_S 1u
#define P_SV_NS 2u
#define P_ST_S 4u
#define P_ST_NS 8u
#define P_IRQ_S 16u
#define P_IRQ_NS 32u

static void pend_set(uint32_t set)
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
static void prios(void)
{
    SHPR3 = 0x40C00000u;
    NSV(SHPR3) = 0x40C00000u;
    NVIC_IPR = 0x00008080u;
}

/* cpsie i; isb; nop; nop -- and before it whatever a test needs. */
static void enter(const char *name, uint32_t bg, uint32_t set)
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
        {"tz-f-load-s", BGS_NS, LDR_R2_R3, 0x20004000u},
        {"tz-f-store-s", BGS_NS, STR_R2_R3, 0x20004000u},
        {"tz-f-load-nsc", BGS_NS, LDR_R2_R3, 0x2000C000u},
        {"tz-f-load-hole", BGS_S | BGS_NS, LDR_R2_R3, HOLE},
        {"tz-f-udf", BGS_S | BGS_NS, 0xDE00u, 0u},
        {"tz-f-svc", BGS_S | BGS_NS, 0xDF00u, 0u},
        {"tz-f-arm", BGS_S | BGS_NS, BX_R3, 0x20010000u},
        {"tz-f-to-s", BGS_NS, BX_R3, 0x20004001u},
        {"tz-f-to-ns", BGS_S, BX_R3, 0x20010001u},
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

#define STKOFHFNMIGN (1u << 10)
#define BFHFNMIGN (1u << 8)
#define S_MEMORY 0x2000D000u /* nobody's, and not the Non-secure state's */

/* Two regions over one place are nobody's: refused to privileged code too.
 * Everything else is as without an MPU. */
static void refuse(volatile uint32_t *mpu, uint32_t lo, uint32_t hi,
                   uint32_t on)
{
    region(mpu, 6u, lo, hi, 0u);
    region(mpu, 7u, lo, hi, 0u);
    mpu[0] = on ? 5u : 0u;
    barrier();
}

static void clean_all(void)
{
    clean();
    mpu_clear(MPU_S);
    mpu_clear(MPU_NS);
}

static uint32_t top_of(uint32_t bg)
{
    return bg < NS_MSP ? TOP(s_psp_stack) : TOP(ns_psp_stack);
}

/* What a fault's handler does for a context on its PSP: the MPUs off, and a
 * frame that can be returned to. */
static void mend_faults(uint32_t bg)
{
    step(ALWAYS, ACT_MEND, top_of(bg), 0u);
}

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

/* What is wrong with a stack: nothing answers there, it is the other
 * state's, or the MPU of the state whose it is says no -- to all of the
 * frame, or to one half of it. */
enum { BAD_HOLE, BAD_STATE, BAD_MPU, BAD_MPU_HALF, BAD_MPU_FIRST, BAD_N };

static volatile uint32_t *mpu_of(uint32_t bg)
{
    return bg < NS_MSP ? MPU_S : MPU_NS;
}

/* The MPU's part of that, `on` at once or not. */
static void bad_mpu(uint32_t bg, uint32_t bad, uint32_t on)
{
    const uint32_t lo = top_of(bg) - (bad == BAD_MPU_FIRST ? 0x40u : 0x20u);

    s_top = TOP(s_psp_stack) - (bad == BAD_MPU ? 0u : 0x10u);
    ns_top = TOP(ns_psp_stack) - (bad == BAD_MPU ? 0u : 0x10u);
    refuse(mpu_of(bg), lo, lo + 0x1Fu, on);
}

/* The faults there are, and at what priority. */
static void faults(uint32_t i)
{
    if (i == 1u) {
        SHCSR = 0u;
        NSV(SHCSR) = 0u;
    } else if (i == 2u) {
        SHPR1 = 0xE0E0E0E0u;
        NSV(SHPR1) = 0x00E000E0u;
    }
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

static void fp_in_use(uint32_t bg)
{
    if (bg < NS_MSP) {
        s_fp_load(S_FP);
    } else {
        call_ns((uint32_t)ns_fp_use, 0u);
        ns_nlog = 0u;
    }
}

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
#define VMOV_S0 0xEEB0u, 0x0A40u
#define VLSTM_R3 0xEC23u, 0x0A00u
#define VLLDM_R3 0xEC33u, 0x0A00u

static void t_vlstm(void)
{
    static const uint16_t k[][8] = {
        {VMOV_S0, VLSTM_R3},
        {VMOV_S0, VLLDM_R3},
        {VMOV_S0, VLSTM_R3, VLLDM_R3},
        {VMOV_S0, VLSTM_R3, VLSTM_R3},
        {VMOV_S0, VLSTM_R3, VMOV_S0},
        {VMOV_S0, VLSTM_R3, VMOV_S0, VLLDM_R3},
        {VLSTM_R3},
        {VLLDM_R3},
    };
    static const uint8_t len[] = {4u, 4u, 6u, 6u, 6u, 8u, 2u, 2u};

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
        {"tz-edge-ns", 8u, 0x20017FFEu, 0xF04Fu},
        {"tz-edge-nsc", 8u, 0x2000C3FEu, 0xE97Fu},
        {"tz-edge-nsc-in", 8u, 0x2000C3FCu, 0xE97FE97Fu},
        {"tz-edge-nsc-half", 8u, 0x2000C3F8u, 0xE97F0000u},
        {"tz-edge-s-ns", 2u, 0x2000FFFEu, 0xF04Fu},
        {"tz-edge-s-nsc", 2u, 0x2000BFFEu, 0xF04Fu},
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
                region(MPU_S, 2u, 0x2000C000u, 0x2000C3FFu, 1u); /* XN */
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
        region(MPU_S, 2u, 0x2000C000u, 0x2000C3FFu, i ? 2u : 0u);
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
        MSR(msplim_ns, 0x20010000u);
        MSR(psplim_ns, 0x20010008u);
        user("tz-user-mrs", 0xF3EF8200u | r, 0xFFFFFFFFu);
        user("tz-user-mrs-ns", 0xF3EF8280u | r, 0xFFFFFFFFu);
    }
    for (uint32_t r = 8u; r < 32u; r++) {
        if (r == 8u || r == 9u || r == 0x14u) {
            continue; /* the stacks these run on */
        }
        clean();
        s_in[3] = ns_in[3] = 0x20010000u;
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
        static const uint32_t at[] = {0x2000E000u, 0x2000E020u, 0x2000E040u,
                                      0x20014800u, 0x20014820u, 0x20014840u,
                                      0x20014860u, 0xE000ED00u, 0xE0001000u};

        for (uint32_t i = 0u; i < sizeof(at) / sizeof(at[0]); i++) {
            for (uint32_t op = 0u; op < 4u; op++) {
                clean_all();
                region(MPU_S, 0u, 0x20000000u, 0x2000BFFFu, 2u);
                region(MPU_S, 1u, 0x2000E000u, 0x2000E01Fu, 0u);
                region(MPU_S, 2u, 0x2000E020u, 0x2000E03Fu, 6u);
                region(MPU_S, 3u, 0x20014800u, 0x2001481Fu, 4u);
                region(MPU_S, 4u, 0x20010000u, 0x200147FFu, 2u);
                region(MPU_NS, 0u, 0x20010000u, 0x200147FFu, 2u);
                region(MPU_NS, 1u, 0x20014800u, 0x2001481Fu, 0u);
                region(MPU_NS, 2u, 0x20014820u, 0x2001483Fu, 6u);
                region(MPU_NS, 3u, 0x20014840u, 0x2001485Fu, 4u);
                region(MPU_NS, 4u, 0x2000E000u, 0x2000E03Fu, 6u);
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
        tt(0x20010000u);
        tt(0x20004000u);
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
            SAU_RBAR = 0x2000E000u;
            SAU_RLAR = 0x2000E020u | 1u;
        }
        region(MPU_S, r, 0x2000E020u, 0x2000E03Fu, 0u);
        region(MPU_NS, r, 0x2000E040u, 0x2000E05Fu, 2u);
        MPU_CTRL = 5u;
        NSV(MPU_CTRL) = 1u;
        barrier();
        tt(0x2000DFFFu);
        tt(0x2000E000u);
        tt(0x2000E01Fu);
        tt(0x2000E020u);
        tt(0x2000E03Fu);
        tt(0x2000E040u);
        tt(0x2000E05Fu);
        tt(0x2000E060u);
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

int main(void)
{
    /* Nobody's memory, and what is after the last of the gates. */
    for (uint32_t a = 0x2000C400u; a < 0x20010000u; a += 4u) {
        REG(a) = 0u;
    }
    REG(0x2000C400u) = 0xDE00DE00u;
    VTOR = (uint32_t)s_vectors;
    NSV(VTOR) = (uint32_t)ns_vectors;
    SAU_CTRL = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        SAU_RNR = i;
        SAU_RBAR = 0u;
        SAU_RLAR = 0u;
    }
    SAU_RNR = 1u;
    SAU_RBAR = 0x20010000u;
    SAU_RLAR = 0x20017FE1u;
    SAU_RNR = 2u;
    SAU_RBAR = 0x2000C000u;
    SAU_RLAR = 0x2000C3E3u;
    SAU_RNR = 3u;
    SAU_RBAR = 0x20080000u;
    SAU_RLAR = 0x2FFFFFE1u;
    SAU_CTRL = 1u;
    barrier();
    puts_("SYS-BEGIN\n");
    t_registers();
    t_specials();
    t_tt();
    t_gates();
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
    t_code();
    t_user();
    t_bytes();
    t_ranges();
    t_attribution();
    t_narrow();
    puts_("DIFF-END\n");
    diff_stop();
}
