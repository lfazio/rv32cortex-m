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
extern void s_vlstm(volatile uint32_t *at);
extern void s_vlldm(volatile uint32_t *at);
extern void diff_putc(char c);
extern void diff_stop(void) __attribute__((noreturn));

volatile uint32_t s_in[16];
volatile uint32_t s_out[16];
static volatile uint32_t s_fp[34];
static volatile uint32_t s_stub[8] __attribute__((aligned(32)));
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

/* Every Secure exception: saved[] is r0 to r12 and EXC_RETURN. */
void s_hook(uint32_t *saved, uint32_t apsr)
{
    const uint32_t exc = MRS(ipsr);
    const uint32_t er = saved[13];
    const uint32_t n = ns_entries;
    const uint32_t msp = (uint32_t)&saved[14];
    uint32_t *const frame = frame_of(er, msp);
    const uint32_t below =
        (er & 0x40u) != 0u && ((er & 0x20u) == 0u || (er & 1u) == 0u) ? 10u : 0u;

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

        if (ns_steps[i].when != n) {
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

static void go(uint32_t bg, const char *name)
{
    const volatile uint32_t *const out = (bg < NS_MSP) ? s_out : ns_out;
    uint32_t left = 0u;

    if (bg < NS_MSP) {
        s_run((uint32_t)s_stub | 1u, bg == S_PSP ? TOP(s_psp_stack) : 0u);
    } else {
        MSR(control_ns, (bg == NS_PSP) ? 2u : 0u);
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

int main(void)
{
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
    puts_("DIFF-END\n");
    diff_stop();
}
