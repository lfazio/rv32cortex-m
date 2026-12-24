/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sys8.h - the system suite's questions about ARMv8-M alone, included by
 * sys.c: the stack limits, what an exception's entry leaves in the
 * registers it stacked, the MPU's regions through TT, and what the
 * identification registers say. Its assembly is at the end of sys.S.
 *
 * As in sys.c, nothing printed depends on where the code or the stacks
 * are: an address is relative to the limit, or to the buffer it is in.
 */
extern void sys8_run(uint32_t psp, uint32_t limit, uint32_t faultmask);
extern void sys8_after(void);
extern void sys8_exc_entry(void);
extern uint32_t sys8_msp_down(uint32_t room, uint32_t bytes);
extern char sys8_msp_insn[];
extern char sys8_msp_after[];
extern void sys8_regs(uint32_t icsr);
extern void sys8_regs_entry(void);
extern void sys8_clronret(uint32_t icsr);
extern volatile uint32_t sys8_in[16];
extern volatile uint32_t sys8_out[16];
extern volatile uint32_t sys8_msplim;
extern volatile uint16_t sys8_stub[8];

/* The limit: the middle of the process stack, below GOOD_FRAME. */
#define LIMIT ((uint32_t)&g_pstack[256])

static volatile uint32_t g_fill;

/* A value, relative to the limit when it points near it, and a mark for
 * the addresses of code: what the two maps put elsewhere. */
static uint32_t rel(uint32_t v)
{
    if (v == ((uint32_t)sys8_after & ~1u) ||
        v == ((uint32_t)sys_after_stacking & ~1u)) {
        return 0x600u;
    }
    if (v - (uint32_t)sys_stacking <
        (uint32_t)sys_after_stacking - (uint32_t)sys_stacking) {
        return 0x700u; /* where a pending interrupt was taken */
    }
    return (v - LIMIT + 0x1000u < 0x2000u) ? v - LIMIT : v;
}

static void hook_splim(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    logv(excret);
    logv(CFSR);
    logv(HFSR);
    logv(rel((uint32_t)frame));
    if ((excret & 8u) != 0u && (uint32_t)frame >= LIMIT + 4u) {
        /* The frame is whole: which instruction, and its ICI or IT bits. */
        logv(frame[6] - (uint32_t)sys8_stub);
        logv(frame[7] & 0x0700FC00u);
    }
    CFSR = CFSR;
    HFSR = HFSR;
    if (exc == 6u || exc == 3u) {
        /* The eight words above and below the limit, whatever is there. */
        for (int i = -4; i < 4; i++) {
            logv(((volatile uint32_t *)LIMIT)[i]);
        }
        for (uint32_t i = 0u; i < 6u && (uint32_t)frame < LIMIT + 4u; i++) {
            frame[i] = 0u;
        }
        frame[6] = (uint32_t)sys8_after & ~1u;
        frame[7] = 1u << 24;
    }
}

/*
 * One instruction with sp `k` bytes from the limit. r0-r10, r12 and lr
 * hold markers, but for what the instructions under test read: r1 = 64,
 * r3 = -64, r5 = 16 bytes below the limit, r6 the address of a word with
 * that value.
 */
static void splim(const char *name, uint32_t enc, int32_t k, uint32_t fm)
{
    static volatile uint32_t word;

    for (uint32_t i = 0u; i < 512u; i++) {
        g_pstack[i] = 0xC0DE0000u + i;
    }
    for (uint32_t i = 0u; i < 13u; i++) {
        sys8_in[i] = 0xA0A0A000u + i;
    }
    word = LIMIT - 16u;
    sys8_in[1] = 64u;
    sys8_in[3] = (uint32_t)-64;
    sys8_in[5] = LIMIT - 16u;
    sys8_in[6] = (uint32_t)&word;
    if ((enc >> 16) == 0u) {
        sys8_stub[0] = (uint16_t)enc;
        sys8_stub[1] = 0xBF00u; /* nop */
    } else {
        sys8_stub[0] = (uint16_t)(enc >> 16);
        sys8_stub[1] = (uint16_t)enc;
    }
    sys8_stub[2] = 0xF8DFu; /* ldr pc, [pc, #0] */
    sys8_stub[3] = 0xF000u;
    sys8_stub[4] = (uint16_t)((uint32_t)sys8_after | 1u);
    sys8_stub[5] = (uint16_t)((uint32_t)sys8_after >> 16);
    barrier();
    sys8_run(LIMIT + (uint32_t)k, LIMIT, fm);
    logv(0x500u);
    logv(rel(sys8_out[13])); /* sp */
    for (uint32_t i = 0u; i < 13u; i++) {
        /* What it wrote: a marker 0xC0DEnnnn is the word it loaded. */
        if (sys8_out[i] != sys8_in[i]) {
            logv(0x300u | i);
            logv(rel(sys8_out[i]));
        }
    }
    logv(0x501u);
    for (int i = -20; i < 16; i++) {
        const uint32_t v = ((volatile uint32_t *)LIMIT)[i];

        if (v != 0xC0DE0100u + (uint32_t)i && (i < 0 || g_nlog == 0u ||
                                              g_fill != 0u)) {
            logv((uint32_t)i * 4u);
            logv(rel(v));
        }
    }
    emit(name);
}

/*
 * The limit on the process stack, one instruction at a time: which are
 * checked, what a refused one has done, and that nothing else is.
 */
static void t_splim(void)
{
    uint32_t save;

    MSR(psplim, 0xFFFFFFFFu);
    logv(MRS(psplim));
    MSR(psplim, 0u);
    save = MRS(msplim);
    logv(save);
    MSR(msplim, 7u); /* the low three bits, on a limit in force */
    logv(MRS(msplim));
    MSR(msplim, 0u);
    emit("v8-splim-regs");

    g_hook = hook_splim;
    SHCSR |= 1u << 18;
    g_fill = 1u;
    splim("v8-lim-none", 0xBF00u, 48, 0u);
    splim("v8-lim-push", 0xB5FFu, 32, 0u);        /* push {r0-r7, lr} */
    splim("v8-lim-push-exact", 0xB4FFu, 32, 0u);  /* push {r0-r7}     */
    splim("v8-lim-stmdb", 0xE92D57FFu, 48, 0u);   /* 13 registers     */
    splim("v8-lim-str-pre", 0xF84D0D40u, 48, 0u); /* [sp, #-64]!      */
    splim("v8-lim-str-post", 0xF84D0940u, 48, 0u);
    splim("v8-lim-str-nowb", 0xF84D0C40u, 48, 0u);
    splim("v8-lim-strd-pre", 0xE96D0110u, 48, 0u);
    splim("v8-lim-strd-post", 0xE86D0110u, 48, 0u);
    splim("v8-lim-ldr-pre", 0xF85D0D40u, 48, 0u);
    splim("v8-lim-ldr-post", 0xF85D0940u, 48, 0u);
    splim("v8-lim-ldrd-pre", 0xE97D0210u, 48, 0u);
    splim("v8-lim-ldmdb", 0xE93D57FFu, 48, 0u);
    splim("v8-lim-sub-t1", 0xB090u, 48, 0u);
    splim("v8-lim-sub-t2", 0xF1AD0D40u, 48, 0u);
    splim("v8-lim-subw", 0xF2AD0D40u, 48, 0u);
    splim("v8-lim-sub-reg", 0xEBAD0D01u, 48, 0u);
    splim("v8-lim-add-reg", 0x449Du, 48, 0u);    /* add sp, r3 */
    splim("v8-lim-mov", 0x46ADu, 48, 0u);        /* mov sp, r5 */
    splim("v8-lim-movw", 0xEA4F0D05u, 48, 0u);   /* mov.w sp, r5 */
    splim("v8-lim-ldr-sp", 0xF8D6D000u, 48, 0u); /* ldr sp, [r6] */
    splim("v8-lim-msr", 0xF3858809u, 48, 0u);    /* msr psp, r5 */
    /* sp below the limit already, where only MSR can have put it. */
    splim("v8-lim-below-add", 0xB004u, -64, 0u);
    splim("v8-lim-below-pop", 0xF85D0B04u, -64, 0u);
    splim("v8-lim-below-str", 0x9002u, -64, 0u); /* str r0, [sp, #8] */
    splim("v8-lim-ldm-across", 0xE8BD000Fu, -8, 0u);
    splim("v8-lim-ldr-across", 0xF85D0B08u, -4, 0u);
    splim("v8-lim-str-across", 0xF84D0B08u, -4, 0u);
    splim("v8-lim-ldrd-across", 0xE8FD0202u, -4, 0u);
    splim("v8-lim-pop-across", 0xBC07u, -8, 0u);
    splim("v8-lim-stm-across", 0xE8AD000Fu, -8, 0u);
    /* The FP ones, with no FP context to stack behind them. */
    FPCCR = FPCCR & ~(1u << 31);
    barrier();
    splim("v8-lim-vpush", 0xED2D0A10u, 48, 0u);
    splim("v8-lim-vpush-d", 0xED2D0B10u, 48, 0u);
    splim("v8-lim-vldmdb", 0xED3D0A10u, 48, 0u);
    splim("v8-lim-vldm-across", 0xECBD0A04u, -8, 0u);
    splim("v8-lim-vstm-across", 0xECAD0A04u, -8, 0u);
    FPCCR = FPCCR | (1u << 31);
    barrier();
    /* CCR.STKOFHFNMIGN: at priority -1 nothing is checked, and at 256 it
     * says nothing. */
    CCR |= 1u << 10;
    barrier();
    splim("v8-lim-ign-fm", 0xB090u, 48, 1u);
    splim("v8-lim-ign-fm-push", 0xB5FFu, 32, 1u);
    splim("v8-lim-ign", 0xB090u, 48, 0u);
    CCR &= ~(1u << 10);
    /* UsageFault disabled: a HardFault. */
    SHCSR &= ~(1u << 18);
    barrier();
    splim("v8-lim-forced", 0xB090u, 48, 0u);
    g_hook = 0;
}

/* ------------------------------------------------------------------ */

static void hook_stk8(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 6u) {
        logv(CFSR);
        logv(SHCSR & 0xFFFFu);
        CFSR = CFSR;
    }
    hook_stk(frame, excret, exc);
}

static void stk8(const char *name, int32_t k, uint32_t icsr)
{
    for (int i = -12; i < 8; i++) {
        ((volatile uint32_t *)LIMIT)[i] = 0xC0DE0000u + ((uint32_t)i & 0xFFu);
    }
    MSR(psplim, LIMIT);
    sys_stacking(LIMIT + (uint32_t)k, icsr, 0u);
    MSR(psplim, 0u);
    for (int i = -12; i < 8; i++) {
        const uint32_t v = ((volatile uint32_t *)LIMIT)[i];

        if (v != 0xC0DE0000u + ((uint32_t)i & 0xFFu)) {
            logv((uint32_t)i * 4u);
            logv(rel(v));
        }
    }
    stk_emit(name);
}

/* An exception whose frame crosses the limit. */
static void t_splim_entry(void)
{
    const uint32_t b = (uint32_t)g_mpubuf;

    g_hook = hook_stk8;
    g_ua_base = LIMIT;
    SHCSR |= 7u << 16;
    barrier();
    stk8("v8-ent-exact", 32, 0u);
    stk8("v8-ent-straddle", 16, 0u);
    stk8("v8-ent-straddle-2", 24, 0u);
    stk8("v8-ent-pendsv", 16, (uint32_t)&ICSR);
    stk8("v8-ent-below", -16, 0u);
    /* sp at 4 mod 8 with room for the frame and not for its padding. */
    stk8("v8-ent-align", 36, 0u);
    stk8("v8-ent-align-2", 28, 0u);
    SHPR8(6) = 0x80u;
    SHPR8(11) = 0x40u;
    stk8("v8-ent-prio", 16, 0u);
    SHPR8(6) = 0u;
    SHPR8(11) = 0u;
    SHCSR &= ~(1u << 18);
    stk8("v8-ent-forced", 16, 0u);
    SHCSR |= 1u << 18;

    /* The limit and the MPU at once: the frame's low half below the
     * limit, its high half refused. */
    for (uint32_t i = 0u; i < sizeof(g_mpubuf); i++) {
        g_mpubuf[i] = 0u;
    }
    /* r0-r3 refused and the rest allowed, the way round t_stacking does
     * not ask: what is pushed first? */
    g_ua_base = b;
    mpu_background();
    mpu_buffer(3u, 32u, 5u, 0u, 0u);
    MPU_CTRL = 1u;
    barrier();
    sys_stacking(b + 80u, 0u, 0u);
    MPU_CTRL = 0u;
    barrier();
    for (uint32_t i = 0u; i < 4u; i++) {
        logv(rel(*(volatile uint32_t *)(g_mpubuf + 64u + 4u * i)));
    }
    stk_emit("v8-stk-mm-reverse");
    mpu_off();

    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

/* A return whose frame says what the mode denies, and one from a handler
 * that is no longer active: INVPC. */
static void hook_invpc(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    hook_stk8(frame, excret, exc);
    if (exc == 6u) {
        logv(frame[7] & 0x01FFu);
        stk_repair(); /* or the frame that was refused is popped again */
    }
    if (exc == 11u) {
        if (g_phase == 0u) {
            frame[7] |= 11u; /* to Thread mode, with an exception number */
        } else {
            SHCSR &= ~(1u << 7); /* SVCall no longer active */
            barrier();
        }
    }
}

static void t_invpc(void)
{
    g_hook = hook_invpc;
    g_ua_base = (uint32_t)PSTACK_TOP;
    SHCSR |= 7u << 16;
    g_phase = 0u;
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    stk_emit("v8-invpc-ipsr");
    g_phase = 1u;
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    stk_emit("v8-invpc-inactive");
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

/* ------------------------------------------------------------------ */

static void hook_msp(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 11u) {
        logv(sys8_msp_down(128u, 96u));
        logv(sys8_msp_down(128u, 128u));
        logv(sys8_msp_down(128u, 136u));
        return;
    }
    logv(excret);
    logv(CFSR);
    logv(HFSR);
    logv((uint32_t)frame - sys8_msplim);
    logv(frame[6] - ((uint32_t)sys8_msp_insn & ~1u));
    CFSR = CFSR;
    HFSR = HFSR;
    frame[6] = (uint32_t)sys8_msp_after & ~1u;
}

/* The main stack's limit, in a handler. */
static void t_msplim(void)
{
    g_vtab[6] = sys8_exc_entry;
    g_vtab[3] = sys8_exc_entry;
    barrier();
    g_hook = hook_msp;
    SHCSR |= 1u << 18;
    SHPR8(11) = 0x80u;
    sys_do_svc();
    emit("v8-msplim");
    SHCSR &= ~(1u << 18);
    sys_do_svc();
    emit("v8-msplim-forced");
    SHPR8(11) = 0u;
    g_vtab[6] = sys_exc_entry;
    g_vtab[3] = sys_exc_entry;
    barrier();
    g_hook = 0;
}

/* ------------------------------------------------------------------ */

static void hook_clronret(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    (void)frame;
    (void)exc;
    logv(excret);
    __asm__ volatile("vmov s0, %0\n vmov s15, %0\n vmov s16, %0\n vmsr fpscr, %1"
                     ::"r"(0x11111111u), "r"(0x91000010u)
                     : "s0", "s15", "s16");
}

static void t_entry_state(void)
{
    uint32_t save;

    g_vtab[11] = sys8_regs_entry;
    barrier();
    g_vtab[14] = sys8_regs_entry;
    SHPR8(14) = 0xC0u;
    barrier();
    sys8_regs((uint32_t)&ICSR);
    for (uint32_t i = 0u; i < 12u; i++) {
        logv(sys8_out[i]);
    }
    SHPR8(14) = 0u;
    g_vtab[11] = sys_exc_entry;
    g_vtab[14] = sys_exc_entry;
    barrier();
    emit("v8-entry-regs");

    /* FPCCR.CLRONRET, off and on. */
    g_hook = hook_clronret;
    FPDSCR = 0x00C00000u;
    for (uint32_t i = 0u; i < 2u; i++) {
        FPCCR = (3u << 30) | (i << 28);
        barrier();
        logv(FPCCR);
        sys8_clronret((uint32_t)&ICSR);
        for (uint32_t j = 0u; j < 5u; j++) {
            logv(sys8_out[j]);
        }
    }
    FPDSCR = 0u;
    FPCCR = 3u << 30;
    barrier();
    g_hook = 0;
    emit("v8-clronret");

    /* Everything but LSPACT, whose save would go to a stale FPCAR. */
    save = FPCCR;
    FPCCR = 0xFFFFFFFEu;
    barrier();
    logv(FPCCR);
    FPCCR = 0u;
    barrier();
    logv(FPCCR);
    FPCCR = save;
    FPDSCR = 0xFFFFFFFFu;
    logv(FPDSCR);
    FPDSCR = 0u;
    FPCAR = 0xFFFFFFFFu;
    logv(FPCAR);
    barrier();
    emit("v8-fp-writable");
}

/*
 * A frame with an FP half whose basic half crosses the limit: whether
 * space is reserved, what FPCCR says of it, and what the handler's first
 * FP instruction then saves. sys_lazy and its hook are t_lazy's.
 */
static void hook_lazy8(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 6u) {
        logv(CFSR);
        logv(FPCCR);
        logv(FPCAR - g_ua_base);
        logv((uint32_t)frame - g_ua_base);
        CFSR = CFSR;
        return;
    }
    if (exc == 4u && (CFSR & 0x10u) != 0u) {
        logv(CFSR); /* the entry's own: the frame may not be read */
        logv(FPCCR);
        logv((uint32_t)frame - g_ua_base);
        CFSR = CFSR;
        MPU_CTRL = 0u;
        barrier();
        return;
    }
    hook_lazy(frame, excret, exc);
}

static void t_lazy_splim(void)
{
    const uint32_t b = (uint32_t)g_mpubuf;
    const volatile uint32_t *const buf = (const volatile uint32_t *)g_mpubuf;

    g_hook = hook_lazy8;
    g_ua_base = LIMIT;
    SHCSR |= 7u << 16;
    SHPR8(11) = 0x80u;
    for (uint32_t i = 0u; i < 512u; i++) {
        g_pstack[i] = 0u;
    }
    MSR(psplim, LIMIT);
    lazy_case("v8-lazy-lim", LIMIT + 0x48u, 0u, &g_pstack[256 - 8], 26u);
    for (uint32_t i = 0u; i < 512u; i++) {
        g_pstack[i] = 0u;
    }
    MSR(psplim, LIMIT);
    lazy_case("v8-lazy-lim-fp", LIMIT + 0x28u, 0u, &g_pstack[256 - 16], 26u);
    for (uint32_t i = 0u; i < 512u; i++) {
        g_pstack[i] = 0u;
    }
    MSR(psplim, 0u);
    /* ...and saved at entry, LSPEN clear. */
    FPCCR = 1u << 31;
    barrier();
    MSR(psplim, LIMIT);
    lazy_case("v8-nolazy-lim", LIMIT + 0x48u, 0u, &g_pstack[256 - 8], 26u);
    for (uint32_t i = 0u; i < 512u; i++) {
        g_pstack[i] = 0u;
    }
    MSR(psplim, LIMIT);
    lazy_case("v8-nolazy-lim-fp", LIMIT + 0x28u, 0u, &g_pstack[256 - 16], 26u);
    MSR(psplim, 0u);
    /* The MPU's hole over the basic half, over the FP half, and over
     * s8-s15 alone: which half is pushed first, and which words. */
    g_ua_base = b;
    FPCAR = b + 0x200u; /* not written at entry: a stale one is logged */
    lazy_mpu(0x1E0u, 5u, 0u);
    lazy_case("v8-nolazy-mm-basic", b + 0x248u, 0u, buf + 0x1FCu / 4u, 18u);
    lazy_mpu(0x200u, 7u, 0u);
    lazy_case("v8-nolazy-mm-fp", b + 0x248u, 0u, buf + 0x1FCu / 4u, 18u);
    lazy_mpu(0x220u, 5u, 0u);
    lazy_case("v8-nolazy-mm-fp-part", b + 0x248u, 0u, buf + 0x1FCu / 4u, 18u);
    mpu_off();
    FPCCR = 3u << 30;
    SHPR8(11) = 0u;
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

/* ------------------------------------------------------------------ */

static uint32_t tt(uint32_t a)
{
    uint32_t v;

    __asm__ volatile("tt %0, %1" : "=r"(v) : "r"(a));
    return v;
}

static uint32_t ttt(uint32_t a)
{
    uint32_t v;

    __asm__ volatile("ttt %0, %1" : "=r"(v) : "r"(a));
    return v;
}

static uint32_t g_rnd;

static uint32_t rnd(void)
{
    g_rnd ^= g_rnd << 13;
    g_rnd ^= g_rnd >> 17;
    g_rnd ^= g_rnd << 5;
    return g_rnd;
}

/*
 * The MPU through TT, which says for an address what region holds it and
 * what it allows without touching it: eight regions drawn at random in
 * 8 KB nothing else uses, then addresses in it, asked as privileged code
 * and as unprivileged. PRIVDEFENA keeps this code running.
 */
#define TT_WINDOW 0x60000000u

static void tt_unpriv(void)
{
    logv(tt((uint32_t)g_mpubuf));
    logv(ttt((uint32_t)g_mpubuf));
    logv(tt(0xE000ED00u));
    logv(MRS(msplim));
    logv(MRS(psplim));
    MSR(psplim, 0x20000100u); /* ignored: or this stack is below it */
    logv(MRS(psplim));
}

static void t_tt(void)
{
    static const uint32_t k_at[] = {
        0x00000000u, 0x20000000u, 0x40000000u, 0x60000000u, 0xA0000000u,
        0xE0000000u, 0xE000E000u, 0xE000ED00u, 0xE0100000u, 0xFFFFFFFFu,
    };

    for (uint32_t c = 0u; c < 4u; c++) {
        static const uint8_t k_ctrl[4] = {0u, 5u, 1u, 7u};

        if (c == 2u) {
            mpu_background(); /* regions for this code, no default map */
            mpu_range(1u, (uint32_t)g_mpubuf,
                      (uint32_t)g_mpubuf + sizeof(g_mpubuf) - 1u, 3u, 0u);
        } else {
            mpu_off();
        }
        MPU_CTRL = k_ctrl[c];
        barrier();
        for (uint32_t i = 0u; i < sizeof(k_at) / sizeof(k_at[0]); i++) {
            logv(tt(k_at[i]));
            logv(ttt(k_at[i]));
        }
        MPU_CTRL = 0u;
        barrier();
        emit("v8-tt-map");
    }

    /* Asked by unprivileged code; and by privileged code of a region only
     * it may read, or that nobody may write. */
    g_hook = hook_psp; /* whose SVC gives the privilege back */
    for (uint32_t ap = 0u; ap < 4u; ap++) {
        mpu_background();
        MPU_RNR = 1u;
        MPU_RLAR = 0u;
        MPU_RBAR = (uint32_t)g_mpubuf | (ap << 1) | 1u;
        MPU_RLAR = (((uint32_t)g_mpubuf + sizeof(g_mpubuf) - 1u) & ~31u) | 1u;
        MPU_CTRL = 1u;
        barrier();
        logv(tt((uint32_t)g_mpubuf));
        logv(ttt((uint32_t)g_mpubuf));
        sys_thread_on_psp(tt_unpriv, 1u, PSTACK_TOP);
        MPU_CTRL = 0u;
        barrier();
        emit("v8-tt-unpriv");
    }
    g_hook = 0;

    g_rnd = 0x5EED1234u;
    for (uint32_t c = 0u; c < 96u; c++) {
        for (uint32_t r = 0u; r < 8u; r++) {
            const uint32_t v = rnd();
            const uint32_t w = rnd();
            const uint32_t base = TT_WINDOW + ((v & 0xFFu) << 5);
            const uint32_t size = (w & 0x700u) == 0u ? 0xFFu : (w & 0x1Fu);

            MPU_RNR = r;
            MPU_RLAR = 0u;
            MPU_RBAR = base | ((v >> 8) & 0x1Fu);
            /* A base past its limit too, one in thirty-two. */
            MPU_RLAR = ((base + (size << 5)) & ~31u) | ((v >> 13) & 0xEu) |
                       ((v & 0x70000u) != 0u ? 1u : 0u);
            if ((v >> 19 & 31u) == 0u) {
                MPU_RLAR = (base - 32u) | 1u;
            }
        }
        MPU_CTRL = 5u;
        barrier();
        {
            uint32_t h = c;

            for (uint32_t i = 0u; i < 48u; i++) {
                const uint32_t a = TT_WINDOW + (rnd() & 0x3FFFu);

                h = (h ^ tt(a)) * 0x01000193u;
                h = (h ^ ttt(a)) * 0x01000193u;
                h ^= h >> 15;
            }
            logv(h);
        }
        MPU_CTRL = 0u;
        barrier();
        if ((c & 31u) == 31u) {
            emit("v8-tt-random");
        }
    }
    for (uint32_t r = 0u; r < 8u; r++) {
        MPU_RNR = r;
        MPU_RLAR = 0u;
        MPU_RBAR = 0u;
    }
    barrier();
}

static void t_mpu8_regs(void)
{
    MPU_RNR = 4u;
    for (uint32_t i = 0u; i < 4u; i++) {
        REG(0xE000ED9Cu + 8u * i) = 0xFFFFFFFFu - i * 0x01010100u;
        REG(0xE000EDA0u + 8u * i) = 0xFFFFFFFEu - i * 0x10101000u;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        logv(REG(0xE000ED9Cu + 8u * i));
        logv(REG(0xE000EDA0u + 8u * i));
    }
    logv(MPU_RNR);
    /* The aliases replace the low two bits of RNR: 6 + A1 is 5. */
    MPU_RNR = 6u;
    for (uint32_t i = 0u; i < 4u; i++) {
        logv(REG(0xE000ED9Cu + 8u * i));
    }
    for (uint32_t i = 4u; i < 8u; i++) {
        MPU_RNR = i;
        logv(MPU_RBAR);
        logv(MPU_RLAR);
        MPU_RBAR = 0u;
        MPU_RLAR = 0u;
    }
    MPU_MAIR0 = 0xFFFFFFFFu;
    MPU_MAIR1 = 0xFFFFFFFFu;
    logv(MPU_MAIR0);
    logv(MPU_MAIR1);
    logv(REG(0xE000EDC8u));
    logv(REG(0xE000EDCCu));
    MPU_MAIR0 = 0u;
    MPU_MAIR1 = 0u;
    MPU_CTRL = 0xFFFFFFFEu;
    logv(MPU_CTRL);
    MPU_CTRL = 0u;
    barrier();
    emit("v8-mpu-regs");
}

/* ------------------------------------------------------------------ */

static void hook_ids8(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    (void)frame;
    if (exc == 11u) {
        const uint32_t c = MRS(control);

        MSR(control, 0xFFFFFFFEu); /* in Handler mode: SPSEL? */
        barrier();
        logv(MRS(control));
        MSR(control, 2u); /* FPCA alone would reserve a second frame */
        barrier();
        ICSR = 1u << 28; /* a PendSV over it: does EXC_RETURN say so? */
        barrier();
        logv(MRS(control));
        MSR(control, c);
        barrier();
    } else {
        logv(excret);
        logv(MRS(control));
    }
}

#if defined(DIFF_V81M)
#define V8_PFR0 0x0FFFFFFFu
#define V8_CACHES 0u
#else
#define V8_PFR0 0xFFFFFFFFu
#define V8_CACHES 0xFFFFFFFFu
#endif

static void t_ids8(void)
{
    uint32_t save;

    /*
     * But for the fields that say what this part has beside its core: the
     * Security Extension (ID_PFR1, bits 7:4) and the coprocessors
     * (ID_ISAR0, bits 19:16; ID_AFR0 is the implementer's). And of the
     * N6's Cortex-M55, RAS (ID_PFR0, bits 31:28), the caches and AFSR.
     */
    for (uint32_t a = 0xE000ED40u; a < 0xE000ED88u; a += 4u) {
        const uint32_t v = REG(a);

        logv(a == 0xE000ED44u   ? v & ~0xF0u
             : a == 0xE000ED4Cu ? 0u
             : a == 0xE000ED60u ? v & ~0xF0000u
             : a == 0xE000ED40u ? v & V8_PFR0
             : a == 0xE000ED78u || a == 0xE000ED80u ? v & V8_CACHES
                                                    : v);
    }
    emit("v8-id-regs");
    logv(SYST_CALIB);
    SYST_RVR = 0xFFFFFFFFu;
    logv(SYST_RVR);
    SYST_RVR = 0u;
    logv(REG(0xE000E008u)); /* ACTLR   */
    logv(REG(0xE000E00Cu)); /* CPPWR   */
    logv(REG(0xE000ED3Cu) & V8_CACHES); /* AFSR */
    logv(REG(0xE000ECFCu)); /* REVIDR  */
    logv(REG(0xE000ED8Cu)); /* NSACR   */
    logv(REG(0xE000EDD0u)); /* SAU_CTRL, _TYPE */
    logv(REG(0xE000EDD4u));
    logv(REG(0xE000EDE4u)); /* SFSR    */
    logv(REG(0xE000E380u)); /* ITNS    */
    logv(REG(0xE000EFBCu)); /* DDEVARCH and its neighbours */
    logv(REG(0xE000EFE0u));
    logv(REG(0xE000EFE4u));
    logv(REG(0xE000EFE8u));
    logv(REG(0xE000EFF0u));
    emit("v8-scs-regs");

    MSR(primask, 1u);
    save = VTOR;
    VTOR = 0xFFFFFFFFu;
    logv(VTOR);
    VTOR = save;
    barrier();
    for (uint32_t i = 1u; i < 3u; i++) {
        NVIC_ISER(i) = 0xFFFFFFFFu;
        logv(NVIC_ISER(i));
        NVIC_ICER(i) = 0xFFFFFFFFu;
        logv(NVIC_ICER(i));
        NVIC_ISPR(i) = 0xFFFFFFFFu;
        logv(NVIC_ISPR(i));
        NVIC_ICPR(i) = 0xFFFFFFFFu;
        logv(NVIC_ICPR(i));
        NVIC_IABR(i) = 0xFFFFFFFFu;
        logv(NVIC_IABR(i));
    }
    for (uint32_t i = 11u; i < 15u; i++) {
        NVIC_IPR(i) = 0xFFFFFFFFu;
        logv(NVIC_IPR(i));
        NVIC_IPR(i) = 0u;
    }
    MSR(primask, 0u);
    barrier();
    emit("v8-nvic");

    g_hook = hook_ids8;
    SHPR8(11) = 0x80u;
    sys_do_svc();
    SHPR8(11) = 0u;
    g_hook = 0;
    MSR(basepri, 0xFFFFFFFFu);
    logv(MRS(basepri));
    MSR(basepri, 0u);
    MSR(primask, 0xFFFFFFFEu);
    logv(MRS(primask));
    SHCSR = 7u << 16;
    logv(SHCSR);
    SHCSR = 0u;
    SHPR2 = 0xFFFFFFFFu;
    logv(SHPR2);
    SHPR2 = 0u;
    SHPR3 = 0xFFFFFFFFu;
    logv(SHPR3);
    SHPR3 = 0u;
    ICSR = 0u;
    emit("v8-core-regs");
}

/* sys.c's probes, for the encodings ARMv8-M gives a meaning. */
static void t_probe8(void)
{
    static const uint32_t k_enc[] = {
        0xE8D00FAFu, /* lda r0, [r0]                              */
        0xE8D00F8Fu, /* ldab                                      */
        0xE8D00F9Fu, /* ldah                                      */
        0xE8D00FEFu, /* ldaex                                     */
        0xE8C31FE0u, /* stlex r0, r1, [r3] -- the monitor open    */
        0xE8C31FE0u, /* ...and closed by it                       */
        0xE8D00FCFu, /* ldaexb                                    */
        0xE8C31FD0u, /* stlexh r0, r1, [r3]                       */
        0xE8C01FAFu, /* stl r1, [r0]                              */
        0xE8D00FBFu, /* the doubleword's slots, which M has not    */
        0xE8D00FFFu,
        0xE8D0000Fu, /* lda with Rt2, bits 11:8, clear            */
        0xE8D000AFu,
        0xE8D00FA0u, /* and bits 3:0                              */
        0xE841F000u, /* tt r0, [r1]                               */
        0xE841F040u, /* ttt                                       */
        0xE841F080u, /* tta: Secure state only                    */
        0xE841F0C0u, /* ttat                                      */
        0xE841F001u, /* tt with a should-be bit set               */
        0xE841F020u,
        0xE97FE97Fu, /* sg                                        */
        0xE97FE97Eu, /* and beside it, an LDRD                    */
        0x4704BF00u, /* bxns r0                                   */
        0x4784BF00u, /* blxns r0                                  */
        0x4701BF00u, /* bx r0 with a should-be bit                */
        0xEC200A00u, /* vlstm r0                                  */
        0xEC300A00u, /* vlldm r0                                  */
        0xF3EF800Au, /* mrs r0, msplim                            */
        0xF3EF800Bu, /* mrs r0, psplim                            */
        0xF3EF800Cu, /* mrs r0, 12: nothing                       */
        0xF3EF8015u, /* mrs r0, 21                                */
        0xF3EF8018u, /* mrs r0, 24                                */
        0xF3EF8088u, /* mrs r0, msp_ns                            */
        0xF3EF8089u, 0xF3EF808Au, 0xF3EF808Bu,
        0xF3EF8090u, 0xF3EF8091u, 0xF3EF8093u, 0xF3EF8094u,
        0xF3EF8098u, /* mrs r0, sp_ns                             */
        0xEE000010u, /* mcr p0, ...                               */
        0xEE100010u, /* mrc p0                                    */
        0xEE000710u, /* mcr p7                                    */
        0xFE300A20u, /* vselge.f32 s0, s0, s1 -- as the M7 has     */
        0xFE800A20u, /* vmaxnm.f32                                */
    };

    g_hook = hook_probe;
    SHCSR |= 7u << 16;
    for (uint32_t i = 0u; i < sizeof(k_enc) / sizeof(k_enc[0]); i++) {
        probe(k_enc[i]);
    }
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

#if defined(DIFF_V81M)
#include "sys81.h"
#endif

static void t_v8(void)
{
    t_ids8();
    t_mpu8_regs();
    t_probe8();
    t_tt();
    t_entry_state();
    t_splim();
    t_msplim();
    t_splim_entry();
    t_invpc();
    t_lazy_splim();
#if defined(DIFF_V81M)
    t_v81();
#endif
}
