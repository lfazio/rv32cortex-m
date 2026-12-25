/* SPDX-License-Identifier: Apache-2.0
 *
 * sysret.h - more of the system suite, for all three cores: included by
 * sys.c after what it uses. Each was first asked of the Cortex-M33 with
 * its Security Extension (tz.c), where the answer was not the emulator's,
 * and is asked here of a core without: what a return has read before it
 * tail-chains, a vector that cannot be fetched, RETTOBASE in Thread mode,
 * STIR by the byte, and an FPSCR no VMSR could have written.
 */

/* ---- a frame that cannot be read, beside an exception that waits ---- */

static volatile uint32_t g_chain;

static void hook_chain(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 11u && g_chain != 0u) {
        g_chain = 0u;
        ICSR = 1u << 28;
        barrier();
    }
    hook_stk(frame, excret, exc);
}

static void chain_case(const char *name, uint32_t base, uint32_t to)
{
    g_ua_base = base;
    for (uint32_t low = 0u; low < 2u; low++) {
        SHPR8(4) = SHPR8(5) = low ? 0x80u : 0u;
        g_unstack_to = to;
        g_chain = 1u;
        sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
        stk_emit(name);
    }
    SHPR8(4) = SHPR8(5) = 0u;
}

static void t_unstk_chain(void)
{
    const uint32_t end = (uint32_t)__ram_end;
    const uint32_t b = (uint32_t)g_mpubuf;

    g_hook = hook_chain;
    SHCSR |= 7u << 16;
    SHPR8(11) = 0x40u;
    SHPR8(14) = 0x40u;
    chain_case("unstk-chain-good", b, b + 256u);
    chain_case("unstk-chain-bus", end, end + 0x40u);
    chain_case("unstk-chain-bus-half", end, end - 16u);
    for (uint32_t i = 0u; i < sizeof(g_mpubuf); i++) {
        g_mpubuf[i] = 0u;
    }
    mpu_background();
    mpu_buffer(3u, 32u, 5u, 0u, 0u);
    MPU_CTRL = 1u;
    barrier();
    chain_case("unstk-chain-mm", b, b + 32u);
    chain_case("unstk-chain-mm-pc", b, b + 16u);
    chain_case("unstk-chain-mm-r0", b, b + 48u);
    mpu_off();
    SHPR8(11) = 0u;
    SHPR8(14) = 0u;
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

/*
 * ---- what a return that stops has loaded ----
 *
 * The frame is `k` words before the memory that refuses it, or its first `k`
 * are in it, and the fault's handler, entered on that frame, logs the
 * registers it was given.
 */

extern void sys_regs_entry(void);
uint32_t sys_regs_out[6];
uint32_t sys_ret_flip;

static volatile uint32_t g_fp_frame;
static volatile uint32_t g_frame_psr;
static volatile uint32_t g_fp_off;

static void regs_frame(uint32_t *f, uint32_t words)
{
    for (uint32_t i = 0u; i < words; i++) {
        f[i] = 0xF0F00000u + i * 0x101u;
    }
    if (words > 6u) {
        f[6] = (uint32_t)sys_after_stacking & ~1u;
    }
    if (words > 7u) {
        f[7] = g_frame_psr;
    }
    if (words > 24u) {
        f[24] = 0x91000000u;
    }
}

static void hook_regs(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 11u) {
        const uint32_t to = g_unstack_to;

        if (to != 0u) {
            if (to < g_ua_base) {
                regs_frame((uint32_t *)to, (g_ua_base - to) / 4u);
            }
            if (g_fp_frame) {
                __asm__ volatile("vmov s0, %0\n vmov s7, %0\n vmov s15, %0\n"
                                 "vmsr fpscr, %1"
                                 ::"r"(0x5A5A5A5Au), "r"(0x60000000u)
                                 : "s0", "s7", "s15");
                sys_ret_flip = 0x10u;
                if (g_fp_off) {
                    CPACR = 0u;
                    barrier();
                }
            }
        }
    } else {
        CPACR = 0x00F00000u;
        barrier();
        if ((excret & 0x10u) == 0u) {
            uint32_t v[4];

            __asm__ volatile("vmov %0, s0\n vmov %1, s7\n vmov %2, s15\n"
                             "vmrs %3, fpscr"
                             : "=r"(v[0]), "=r"(v[1]), "=r"(v[2]), "=r"(v[3]));
            for (uint32_t i = 0u; i < 4u; i++) {
                logv(v[i]);
            }
            sys_ret_flip = 0x10u;
        }
        for (uint32_t i = 0u; i < 6u; i++) {
            logv(sys_regs_out[i]);
        }
        if (exc == 6u) {
            logv(CFSR);
            logv(HFSR);
            CFSR = CFSR;
        }
    }
    hook_stk(frame, excret, exc);
    if (exc >= 3u && exc <= 6u) {
        stk_repair(); /* whichever frame was refused, this one is good */
    }
}

/* PendSV over the SVC: its frame says there is no exception to go back to. */
static uint32_t *g_nested;

static void hook_nested(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 11u) {
        ICSR = 1u << 28;
        barrier();
        logv(MRS(ipsr));
    } else if (exc == 14u) {
        g_nested = frame;
        frame[0] = 0xF0F00000u;
        frame[7] = (frame[7] & ~0x1FFu) | 0xF8000000u;
    } else {
        logv(excret);
        logv(CFSR);
        logv(HFSR);
        logv((uint32_t)frame - (uint32_t)g_nested);
        logv(frame[7]);
        logv(SHCSR & 0xFFFFu);
        for (uint32_t i = 0u; i < 6u; i++) {
            logv(sys_regs_out[i]);
        }
        CFSR = CFSR;
        frame[7] |= 11u;
    }
}

/* An exception over code that used the unit, which has been turned off
 * since: its half of the frame is saved at once, or its place kept. */
static void hook_fp_off(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 11u) {
        frame[24] ^= 0x10000000u;
    }
    CPACR = 0x00F00000u;
    barrier();
    logv(excret);
    logv(g_fp_sp - (uint32_t)frame);
    logv(FPCCR & 0xC0000001u);
    logv(SHCSR & 0xFFFFu);
    logv(CFSR);
    logv(HFSR);
    logv(frame[6] == 0x0B0B0B00u ? 0xDEADu : frame[6] - g_resume);
    logv(frame[7]);
    logv(frame[8]);
    logv(frame[24]);
    if (frame[6] == 0x0B0B0B00u) { /* never written: the M7's */
        frame[6] = g_resume;
        frame[7] = 1u << 24;
    }
    if (g_phase != 0u) {
        logv(get_s0()); /* the unit on, and all of it saved at entry */
    }
    CFSR = CFSR;
    HFSR = HFSR;
}

/* What a frame does not write is there to be read. */
static void fill_below(uint32_t sp)
{
    for (uint32_t a = sp - 0x70u; a < sp; a += 4u) {
        *(volatile uint32_t *)a = 0x0B0B0B00u;
    }
}

static void t_fp_off(void)
{
    g_hook = hook_fp_off;
    for (uint32_t i = 0u; i < 7u; i++) {
        uint32_t f;

        g_phase = i == 6u;
        SHCSR = (i & 1u) ? 0u : 7u << 16;
        SHPR8(11) = i >= 4u ? 0u : 0x40u;
        SHPR8(6) = i >= 4u ? 0x80u : 0u;
        FPCCR = (i & 6u) == 2u ? 3u << 30 : 1u << 31;
        CPACR = 0x00F00000u;
        barrier();
        set_s0(0x3F800000u);
        __asm__ volatile("vmsr fpscr, %0" ::"r"(0x20000000u));
        CPACR = g_phase ? 0x00F00000u : 0u;
        barrier();
        g_fp_sp = sys_read_sp();
        fill_below(g_fp_sp);
        __asm__ volatile("mov r4, sp\n adr.w r5, 1f\n str r5, [%1]\n"
                         "svc #0x42\n 1: mov %0, sp\n mov sp, r4"
                         : "=&r"(f)
                         : "r"(&g_resume)
                         : "r4", "r5", "lr", "memory");
        logv(f - g_fp_sp); /* where a return left the stack */
        barrier();
        CPACR = 0x00F00000u;
        barrier();
        logv(get_s0());
        __asm__ volatile("vmrs %0, fpscr" : "=r"(f));
        logv(f);
        emit("fp-off-push");
    }
    g_phase = 0u;
    SHCSR = 0u;
    SHPR8(11) = 0u;
    SHPR8(6) = 0u;
    FPCCR = 3u << 30;
    __asm__ volatile("vmsr fpscr, %0" ::"r"(0u));
    g_hook = 0;
}

static void t_unstk_regs(void)
{
    const uint32_t end = (uint32_t)__ram_end;
    const uint32_t b = (uint32_t)g_mpubuf;
    const uint32_t hole = b + 128u;
    uint32_t keep[8];

    for (uint32_t i = 3u; i < 7u; i++) {
        g_vtab[i] = sys_regs_entry;
    }
    g_vtab[11] = sys_regs_entry;
    barrier();
    CPACR = 0x00F00000u;
    barrier();
    FPCCR = 3u << 30;
    g_hook = hook_regs;
    SHCSR |= 7u << 16;
    g_frame_psr = 0xF9000000u;
    g_ua_base = hole;
    mpu_background();
    mpu_buffer(3u, 128u, 5u, 0u, 0u);
    MPU_CTRL = 1u;
    barrier();
    for (uint32_t k = 0u; k <= 8u; k++) {
        g_unstack_to = hole - 4u * k;
        sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
        stk_emit("unstk-regs-mm");
    }
    g_fp_frame = 1u;
    for (uint32_t k = 6u; k <= 26u; k += k < 10u ? 1u : k < 24u ? 7u : 1u) {
        g_unstack_to = hole - 4u * k;
        sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
        stk_emit("unstk-regs-mm-fp");
    }
    /* And refused at the start of it, the rest there to be read. */
    for (uint32_t k = 1u; k <= 14u; k += k < 8u ? 1u : 6u) {
        for (uint32_t fp = 0u; fp < 2u; fp++) {
            mpu_off();
            regs_frame((uint32_t *)(hole + 32u - 4u * k), 26u);
            mpu_background();
            mpu_buffer(3u, 128u, 5u, 0u, 0u);
            MPU_CTRL = 1u;
            barrier();
            g_fp_frame = fp;
            g_unstack_to = hole + 32u - 4u * k;
            if (g_unstack_to >= hole) {
                sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
                stk_emit("unstk-regs-mm-low");
            }
        }
    }
    g_unstack_to = 0u;
    g_fp_frame = 0u;
    mpu_off();

    g_unstack_to = hole - 32u; /* a frame that does not say Thread mode */
    g_frame_psr = 0xF900000Bu;
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    stk_emit("unstk-regs-ipsr");
    g_unstack_to = hole - 4u * 26u;
    g_fp_frame = 1u;
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    stk_emit("unstk-regs-ipsr-fp");
    g_fp_off = 1u; /* a good frame, the unit off, and one that is not */
    g_frame_psr = 0xF9000000u;
    g_unstack_to = hole - 4u * 26u;
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    stk_emit("unstk-regs-off");
    g_frame_psr = 0xF900000Bu;
    g_unstack_to = hole - 4u * 26u;
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    stk_emit("unstk-regs-off-ipsr");
    g_fp_off = 0u;
    g_fp_frame = 0u;
    g_frame_psr = 0xF9000000u;

    for (uint32_t i = 0u; i < 8u; i++) {
        keep[i] = ((volatile uint32_t *)(end - 32u))[i];
    }
    g_ua_base = end;
    g_unstack_to = end - 16u;
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    g_unstack_to = end - 28u; /* xPSR alone */
    sys_stacking((uint32_t)PSTACK_TOP, 0u, 0u);
    for (uint32_t i = 0u; i < 8u; i++) {
        ((volatile uint32_t *)(end - 32u))[i] = keep[i];
    }
    stk_emit("unstk-regs-bus");

    g_hook = hook_nested; /* one that says there is no exception */
    SHPR8(11) = 0x40u;
    sys_do_svc();
    stk_emit("unstk-regs-nested");
    SHPR8(11) = 0u;
    for (uint32_t i = 3u; i < 7u; i++) {
        g_vtab[i] = sys_exc_entry;
    }
    g_vtab[11] = sys_exc_entry;
    barrier();
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

/* ---- a vector that is not there ---- */

static void hook_vect(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    (void)frame;
    logv(excret);
    if (exc == 3u) {
        logv(CFSR);
        logv(HFSR);
        logv((ICSR >> 11) & 1u);
        logv((NVIC_ISPR(1) >> 16) & 1u);
        HFSR = HFSR;
        VTOR = (uint32_t)g_vtab;
        NVIC_ICER(1) = 1u << 16;
        NVIC_ICPR(1) = 1u << 16;
        barrier();
    }
}

/*
 * Interrupt 48's is the 65th, the first word past the end of the RAM. The
 * table is over the main stack's callers, which are waiting: this runs on
 * the process stack, and the handlers below the table.
 */
static void vect_body(void)
{
    volatile uint32_t *const table =
        (volatile uint32_t *)((uint32_t)__ram_end - 0x100u);
    static uint32_t keep[64];
    const uint32_t msp = MRS(msp);

    MSR(msp, (uint32_t)table - 0x100u);
    for (uint32_t i = 0u; i < 64u; i++) {
        keep[i] = table[i];
        table[i] = (uint32_t)sys_exc_entry;
    }
    barrier();
    VTOR = (uint32_t)table;
    barrier();
    NVIC_ISER(1) = 1u << 16;
    NVIC_ISPR(1) = 1u << 16;
    barrier();
    VTOR = (uint32_t)g_vtab;
    NVIC_ICER(1) = 1u << 16;
    for (uint32_t i = 0u; i < 64u; i++) {
        table[i] = keep[i];
    }
    MSR(msp, msp);
    barrier();
}

static void t_vect(void)
{
    g_hook = hook_vect;
    sys_thread_on_psp(vect_body, 0u, PSTACK_TOP);
    emit("vect-bus");
    g_hook = 0;
}

/* ---- RETTOBASE ---- */

/* In a handler, with its own exception active and one more, and without. */
static void hook_rettobase(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    const uint32_t was = SHCSR;

    (void)frame;
    (void)excret;
    if (exc == 11u) {
        logv((ICSR >> 11) & 1u);
        SHCSR = was | (1u << 10);
        barrier();
        logv((ICSR >> 11) & 1u);
        SHCSR = was & ~(1u << 7);
        barrier();
        logv((ICSR >> 11) & 1u);
        SHCSR = (was & ~(1u << 7)) | (1u << 10);
        barrier();
        logv((ICSR >> 11) & 1u);
        SHCSR = was;
        barrier();
    }
}

/* ---- a branch to where there is no code, and to ARM state ---- */

static void t_even(void)
{
    const uint32_t to[] = {(uint32_t)__ram_end + 0x40u, 0xE0001000u,
                           V8M ? 0xE0100000u : 0xF0000000u, /* sys.c */
                           (uint32_t)g_mpubuf + 0x40u};

    irqs_reset();
    g_hook = hook_xn;
    SHCSR |= 7u << 16;
    mpu_background();
    mpu_buffer(3u, 0u, 0u, 0u, 0u); /* execute never */
    MPU_CTRL = 1u;
    barrier();
    for (uint32_t i = 0u; i < 8u; i++) {
        sys_do_bx(to[i / 2u] | (i & 1u));
    }
    mpu_off();
    emit("even-no-code");
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

/* ---- the fault addresses, written, and with nothing in them ---- */

static void far_now(uint32_t v)
{
    logv(MMFAR);
    logv(BFAR);
    MMFAR = v;
    BFAR = v + 0x100u;
    barrier();
    logv(MMFAR);
    logv(BFAR);
}

static void hook_far(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    (void)excret;
    if (exc >= 4u && exc <= 6u) {
        logv(CFSR);
        far_now(0x11111111u);
        CFSR = CFSR;
        barrier();
        far_now(0x22222222u);
        frame[6] = g_resume & ~1u;
    }
}

/* Left as they are, for the next fault to find. */
static void hook_far_kept(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    (void)excret;
    if (exc >= 4u && exc <= 6u) {
        logv(CFSR);
        logv(MMFAR);
        logv(BFAR);
        frame[6] = g_resume & ~1u;
    }
}

static void t_far(void)
{
    const uint32_t bus = (uint32_t)__ram_end + 0x40u;
    const uint32_t mm = (uint32_t)g_mpubuf + 0x40u;

    irqs_reset();
    g_hook = hook_far;
    SHCSR |= 7u << 16;
    g_resume = (uint32_t)sys_after_load;
    (void)sys_do_load(bus);
    emit("far-bus");
    mpu_background();
    mpu_buffer(0u, 0u, 0u, 0u, 0u);
    MPU_CTRL = 1u;
    barrier();
    (void)sys_do_load(mm);
    emit("far-mm");
    g_hook = hook_far_kept;
    for (uint32_t i = 0u; i < 4u; i++) {
        CFSR = CFSR;
        (void)sys_do_load((i & 2u) ? mm : bus);
        (void)sys_do_load((i & 1u) ? mm + 4u : bus + 4u);
        emit("far-two");
    }
    CFSR = CFSR;
    mpu_off();
    CFSR = 0u; /* and with nothing in them */
    barrier();
    far_now(0x33333333u);
    far_now(0x44444444u);
    emit("far-none");
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

static void t_rettobase(void)
{
    static const uint32_t active[] = {0u, 1u << 7, (1u << 7) | (1u << 10), 0u};

    for (uint32_t i = 0u; i < sizeof(active) / sizeof(active[0]); i++) {
        SHCSR = active[i];
        barrier();
        logv((ICSR >> 11) & 1u);
    }
    emit("rettobase-thread");
    g_hook = hook_rettobase;
    sys_do_svc();
    g_hook = 0;
    emit("rettobase-handler");
}

/*
 * ---- a byte or a halfword of the System Control Space ----
 *
 * Its registers are words, but for the priorities and CFSR: what the rest
 * make of less is the core's.
 */

static volatile uint32_t g_stir; /* what: 31:8, the width: 5:4, where: 1:0 */

static void hook_step(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    (void)excret;
    if (exc >= 3u && exc <= 6u) {
        const uint16_t hw = *(const volatile uint16_t *)frame[6];

        const uint32_t cfsr = CFSR;

        logv(cfsr);
        logv(HFSR);
        CFSR = cfsr;
        HFSR = HFSR;
        if ((cfsr & 0x400u) == 0u) { /* imprecise: the store is behind */
            frame[6] += (hw >> 11) >= 0x1Du ? 4u : 2u;
        }
    }
    if (exc == 11u) {
        MSR(control, MRS(control) & ~1u); /* SVC #0x44: privileged again */
    }
}

static void stir_store(void)
{
    const uint32_t how = g_stir;
    const uint32_t at = 0xE000EF00u + (how & 3u);

    if ((how & 0x30u) == 0u) {
        __asm__ volatile("strb %0, [%1]" ::"r"(how >> 8), "r"(at));
    } else if ((how & 0x30u) == 0x10u) {
        __asm__ volatile("strh %0, [%1]" ::"r"(how >> 8), "r"(at));
    } else {
        __asm__ volatile("str %0, [%1]" ::"r"(how >> 8), "r"(at));
    }
    __asm__ volatile("dsb" ::: "memory");
}

static void t_stir(void)
{
    static const uint32_t how[] = {
        0x220u,   0x200u,   0x210u,   0x201u,   0x202u,   0x203u,  0x212u, 0x20220u,
        0x10200u, 0x10210u, 0x10201u, 0x10202u, 0x10203u, 0x10212u};

    g_hook = hook_step;
    irqs_reset();
    SHCSR |= 7u << 16;
    for (uint32_t who = 0u; who < 3u; who++) {
        CCR = (CCR & ~2u) | (who == 2u ? 2u : 0u);
        barrier();
        for (uint32_t i = 0u; i < sizeof(how) / sizeof(how[0]); i++) {
            g_stir = how[i];
            sys_thread_on_psp(stir_store, who != 0u, PSTACK_TOP);
            logv(NVIC_ISPR(0) & 0xFFu);
            NVIC_ICPR(0) = 0xFFFFFFFFu;
            barrier();
        }
        emit(who == 0u   ? "stir-priv"
             : who == 1u ? "stir-unpriv"
                         : "stir-unpriv-allowed");
    }
    CCR &= ~2u;
    SHCSR &= ~(7u << 16);
    irqs_reset();
    g_hook = 0;
}

static void narrow_reads(uint32_t a)
{
    uint32_t v;

    for (uint32_t i = 0u; i < 4u; i++) {
        __asm__ volatile("mov %0, #0x5A00\n ldrb %0, [%1]" : "=&r"(v)
                         : "r"(a + i));
        barrier();
        logv(v);
    }
    for (uint32_t i = 0u; i < 4u; i += 2u) {
        __asm__ volatile("mov %0, #0x5A000\n ldrh %0, [%1]" : "=&r"(v)
                         : "r"(a + i));
        barrier();
        logv(v);
    }
}

static void t_narrow(void)
{
    /* The register, what it holds first, and what is written to a part. */
    static const struct {
        uint32_t off;
        uint32_t put;
        uint32_t was;
    } k[] = {
        {0x014u, 0x98761234u, 0x00ABCDEFu}, /* SYST_RVR */
        {0x100u, 0x0101u, 0x00000000u}, /* NVIC_ISER */
        {0x180u, 0x0101u, 0xFFFFFFFFu}, /* NVIC_ICER */
        {0x200u, 0x0101u, 0x00000000u}, /* NVIC_ISPR */
        {0x280u, 0x0101u, 0xFFFFFFFFu}, /* NVIC_ICPR */
        {0x400u, 0x8040u, 0x20202020u}, /* NVIC_IPR */
        {0xD08u, 0x20024280u, 0x20001000u}, /* VTOR */
        {0xD0Cu, 0x05FAu, 0x05FA0300u}, /* AIRCR, whose key is a half */
        {0xD10u, 0x1414u, 0x00000004u}, /* SCR */
        {0xD18u, 0x8040u, 0x00202020u}, /* SHPR1 */
        {0xD24u, 0x0007u, 0x00000000u}, /* SHCSR */
#if !V8M || __ARM_ARCH_8_1M_MAIN__
        /* On the M33 no storage: the address of the read, with no fault. */
        {0xD34u, 0x98761234u, 0x89ABCDE0u}, /* MMFAR */
        {0xD38u, 0x98761234u, 0x89ABCDE0u}, /* BFAR */
#endif
        {0xD88u, 0x0F00F0u, 0x00300000u}, /* CPACR */
        {0xD94u, 0x0000u, 0x00000004u}, /* MPU_CTRL */
        {0xD98u, 0x0101u, 0x00000006u}, /* MPU_RNR */
        {0xD9Cu, 0x80424140u, 0x20202020u}, /* MPU_RBAR */
        {0xDA0u, 0x80424140u, 0x20202020u}, /* MPU_RLAR, or RASR */
#if V8M
        {0xDC0u, 0x44EE4F04u, 0xFF44EE04u}, /* MPU_MAIR0 */
#endif
        {0xF34u, 0x80000000u, 0xC0000000u}, /* FPCCR */
        {0xF38u, 0x98761238u, 0x20001000u}, /* FPCAR */
        {0xF3Cu, 0x0340u, 0x00800000u}, /* FPDSCR */
    };

    g_hook = hook_step;
    irqs_reset();
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t a = 0xE000E000u + k[i].off;
        volatile uint32_t *const r = (volatile uint32_t *)a;
        const uint32_t save = *r;

        SHCSR |= 7u << 16;
        logv(k[i].off);
        *r = k[i].was;
        barrier();
        SHCSR |= 7u << 16;
        narrow_reads(a);
        for (uint32_t j = 0u; j < 6u; j++) {
            *r = k[i].was;
            barrier();
            SHCSR |= 7u << 16;
            if (j < 4u) {
                __asm__ volatile("strb %0, [%1]" ::"r"(k[i].put), "r"(a + j));
            } else {
                __asm__ volatile("strh %0, [%1]"
                                 ::"r"(k[i].put), "r"(a + 2u * (j - 4u)));
            }
            barrier();
            /* The RP2350 has coprocessors of its own, below CP10, and
             * DebugMonitor is the Secure state's on both ARMv8-M boards,
             * where this runs in the other. */
            logv(k[i].off == 0xD88u   ? *r & 0x00F00000u
                 : k[i].off == 0xD24u ? *r & ~(V8M ? 0x100u : 0u)
                                      : *r);
        }
        irqs_reset();
        *r = k[i].off == 0xD0Cu ? 0x05FA0000u : save;
        barrier();
        emit("scs-narrow");
    }
    irqs_reset();
    SHCSR = 7u << 16;
    logv(0xD00u);
    narrow_reads(0xE000ED00u); /* CPUID, ICSR, MVFR0, MPU_TYPE: to be read */
    __asm__ volatile("vmsr fpscr, %0" ::"r"(0u)); /* its flags are the */
    barrier();
    NVIC_ICPR(2) = 0xFFFFFFFFu; /* F746's interrupt 81 */
    barrier();
    logv(0xD04u);
    narrow_reads(0xE000ED04u);
    logv(0xF40u);
    narrow_reads(0xE000EF40u);
    logv(0xD90u);
    narrow_reads(0xE000ED90u);
    emit("scs-narrow-read");
    SHCSR = 0u;
    CPACR = 0x00F00000u;
    barrier();
    g_hook = 0;
}

/* ---- FPSCR from a frame ---- */

static volatile uint32_t g_fpscr_in;

static void hook_fpscr(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc == 14u && (excret & 0x10u) == 0u) {
        frame[24] = g_fpscr_in;
    }
}

static void t_fpscr_pop(void)
{
    static const uint32_t in[] = {0xF1F1F1F1u, 0xFFFFFFFFu, 0x0E0E0E0Eu};
    uint32_t was;

    g_hook = hook_fpscr;
    CPACR = 0x00F00000u;
    barrier();
    FPCCR = FPCCR & ~(1u << 30);
    __asm__ volatile("vmrs %0, fpscr" : "=r"(was));
    for (uint32_t i = 0u; i < sizeof(in) / sizeof(in[0]); i++) {
        uint32_t f;

        g_fpscr_in = in[i];
        set_s0(0x40000000u);
        ICSR = 1u << 28;
        barrier();
        __asm__ volatile("vmrs %0, fpscr" : "=r"(f));
        logv(f);
        __asm__ volatile("vmsr fpscr, %0" ::"r"(was));
    }
    FPCCR = FPCCR | (1u << 30);
    emit("fpscr-pop");
    g_hook = 0;
}

static void t_returns(void)
{
    t_unstk_chain();
    t_unstk_regs();
    t_fp_off();
    t_vect();
    t_rettobase();
    t_even();
    t_far();
    t_stir();
    t_narrow();
    t_fpscr_pop();
}
