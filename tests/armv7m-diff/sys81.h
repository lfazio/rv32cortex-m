/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sys81.h - the system suite's questions about ARMv8.1-M alone, included
 * by sys8.h: the interrupts past ARMv8-M's and sixteen MPU regions, PXN,
 * what an exception does with VPR and LTPSIZE, and which of the FPU's
 * encodings are UNDEFINED with it off and which are no coprocessor's.
 *
 * Built for a Cortex-M33 like the rest (run.py), so the instructions an
 * M33's assembler does not know are words here.
 */

/* vmrs Rt, vpr and vmsr vpr, Rt, in r0. */
static uint32_t get_vpr(void)
{
    register uint32_t v __asm__("r0");

    __asm__ volatile(".inst.w 0xEEFC0A10" : "=r"(v));
    return v;
}

static void set_vpr(uint32_t x)
{
    register uint32_t v __asm__("r0") = x;

    __asm__ volatile(".inst.w 0xEEEC0A10" ::"r"(v));
}

static uint32_t get_fpscr(void)
{
    uint32_t v;

    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}

static void t_nvic81(void)
{
    MSR(primask, 1u);
    for (uint32_t i = 3u; i < 9u; i++) {
        NVIC_ISER(i) = 0xFFFFFFFFu;
        logv(NVIC_ISER(i));
        NVIC_ICER(i) = 0xFFFFFFFFu;
    }
    for (uint32_t i = 47u; i < 51u; i++) {
        NVIC_IPR(i) = 0xFFFFFFFFu;
        logv(NVIC_IPR(i));
        NVIC_IPR(i) = 0u;
    }
    MSR(primask, 0u);
    barrier();
    emit("v81-nvic");
}

/* Sixteen regions: each alone in its window, through TT, and through the
 * aliases with RNR in each group of four. */
static void t_mpu81(void)
{
    for (uint32_t r = 0u; r < 16u; r++) {
        MPU_RNR = r;
        MPU_RLAR = 0u;
        MPU_RBAR = (TT_WINDOW + 0x100u * r) | ((r & 3u) << 1);
        MPU_RLAR = (TT_WINDOW + 0x100u * r + 0x60u) | (r & 0x10u) | 1u;
    }
    MPU_CTRL = 5u;
    barrier();
    for (uint32_t r = 0u; r < 17u; r++) {
        logv(tt(TT_WINDOW + 0x100u * r + 0x44u));
        logv(tt(TT_WINDOW + 0x100u * r + 0x84u));
    }
    MPU_CTRL = 0u;
    emit("v81-tt");
    for (uint32_t r = 0u; r < 16u; r += 3u) {
        MPU_RNR = r;
        for (uint32_t i = 0u; i < 4u; i++) {
            logv(REG(0xE000ED9Cu + 8u * i));
            logv(REG(0xE000EDA0u + 8u * i));
        }
    }
    for (uint32_t r = 0u; r < 16u; r++) {
        MPU_RNR = r;
        MPU_RLAR = 0u;
        MPU_RBAR = 0u;
    }
    MPU_RNR = 0u;
    barrier();
    emit("v81-mpu-alias");
}

static void pxn_body(void)
{
    ((void (*)(void))((uint32_t)g_mpubuf + 64u + 1u))();
    logv(0x0C0DEu);
}

/* PXN: a region privileged code may not run, for each AP and XN. */
static void t_pxn(void)
{
    const uint32_t b = (uint32_t)g_mpubuf;

    g_hook = hook_mpu;
    SHCSR |= 1u << 16;
    *(volatile uint16_t *)(g_mpubuf + 64) = 0x4770u; /* bx lr */
    barrier();
    for (uint32_t k = 0u; k < 16u; k++) {
        mpu_background();
        MPU_RNR = 1u;
        MPU_RLAR = 0u;
        MPU_RBAR = b | (k & 7u);
        MPU_RLAR = ((b + sizeof(g_mpubuf) - 1u) & ~31u) |
                   ((k & 8u) != 0u ? 0x10u : 0u) | 1u;
        MPU_CTRL = 1u;
        barrier();
        logv(tt(b + 64u));
        pxn_body();
        sys_thread_on_psp(pxn_body, 1u, PSTACK_TOP);
        MPU_CTRL = 0u;
        barrier();
        emit("v81-pxn");
    }
    mpu_off();
    SHCSR &= ~(1u << 16);
    g_hook = 0;
}

static void hook_vpr(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    if (exc != 14u) {
        return;
    }
    logv(excret);
    logv(FPCCR);
    logv(get_vpr()); /* a new context's, the frame filled first */
    logv(get_fpscr());
    if ((excret & 0x10u) == 0u) { /* there is an FP half */
        logv(frame[24]);
        logv(frame[25]);
    }
    logv(FPCCR);
    set_vpr(0x00335A5Au);
    __asm__ volatile("vmsr fpscr, %0" ::"r"(0u));
    logv(get_vpr());
    logv(get_fpscr());
}

/* VPR and LTPSIZE across an exception, saved late, saved at entry, and
 * where the interrupted code had no FP context. */
static void t_vpr(void)
{
    static const uint32_t k_vpr[3] = {0x00000000u, 0x00F8FF00u, 0xFFFFFFFFu};

    g_hook = hook_vpr;
    CPACR = 0x00F00000u;
    for (uint32_t k = 0u; k < 9u; k++) {
        FPCCR = (k % 3u == 1u) ? 1u << 31 : 3u << 30;
        FPDSCR = (k >= 6u) ? 0xFFFFFFFFu : 0u;
        barrier();
        logv(FPDSCR);
        __asm__ volatile("vmsr fpscr, %0" ::"r"(0x00020000u)); /* LTPSIZE 2 */
        set_vpr(k_vpr[k / 3u]);
        logv(get_vpr());
        logv(get_fpscr());
        if (k % 3u == 2u) {
            MSR(control, MRS(control) & ~4u);
        }
        barrier();
        ICSR = 1u << 28;
        barrier();
        logv(MRS(control));
        logv(get_vpr());
        logv(get_fpscr());
        __asm__ volatile("vmsr fpscr, %0" ::"r"(0x00040000u));
        emit("v81-vpr");
    }
    FPDSCR = 0u;
    FPCCR = 3u << 30;
    barrier();
    g_hook = 0;
}

/* sys.c's probe(), for an instruction that may write lr, with the FPU on
 * or off: push {lr}, the instruction, pop {pc}. */
static void probe81(uint32_t enc, uint32_t on)
{
    typedef uint32_t (*stub_fn)(uint32_t, uint32_t, uint32_t, uint32_t);
    const uint32_t p = (uint32_t)&g_scratch[16];
    uint32_t r;

    for (uint32_t i = 0u; i < 64u; i++) {
        g_scratch[i] = 0x00040000u + i;
    }
    g_stub[0] = 0xB500u;
    g_stub[1] = (uint16_t)(enc >> 16);
    g_stub[2] = (uint16_t)enc;
    g_stub[3] = 0xBD00u;
    CPACR = 0x00F00000u;
    barrier();
    set_vpr(0u);
    __asm__ volatile("vmsr fpscr, %0" ::"r"(0x00040000u));
    CPACR = on != 0u ? 0x00F00000u : 0u;
    barrier();
    g_resume = (uint32_t)&g_stub[3];
    logv(enc);
    r = ((stub_fn)((uint32_t)g_stub | 1u))(p, 0x12345678u, 0x00FF8001u, p);
    logv((r == p) ? 0xAAAA0000u : r);
    CPACR = 0x00F00000u;
    barrier();
    __asm__ volatile("vmsr fpscr, %0" ::"r"(0x00040000u));
    emit(on != 0u ? "v81-fp-on" : "v81-fp-off");
}

static volatile uint32_t g_bit, g_undef, g_nocp;

static void hook_near(uint32_t *frame, uint32_t excret, uint32_t exc)
{
    (void)excret;
    if (exc == 6u) {
        g_undef |= (CFSR & (1u << 16)) != 0u ? g_bit : 0u;
        g_nocp |= (CFSR & (1u << 19)) != 0u ? g_bit : 0u;
        CFSR = CFSR;
        frame[6] = g_resume & ~1u;
    }
}

/*
 * The FPU off: what is NOCP and what is UNDEFINED, whatever the enable
 * says -- the encodings only the Secure state has, and those that are no
 * instruction. r0 and r3 are a buffer, r1 and r2 numbers, lr the return.
 */
static void t_nofp(void)
{
    static const uint32_t k_enc[] = {
        0xEE300A20u, /* vadd.f32 s0, s0, s1 -- the control          */
        0xEEB10BC1u, /* vsqrt.f64 d0, d1                            */
        0xEF200840u, /* vadd.i32 q0, q0, q0                         */
        0xEF201840u, /* ...with an odd Qd                           */
        0xED901F00u, /* vldrw.32 q0, [r0]                           */
        0xEEE11A10u, /* vmsr fpscr, r1                              */
        0xEEF10A10u, /* vmrs r0, fpscr                              */
        0xEEFC0A10u, /* vmrs r0, vpr                                */
        0xEEF40A10u, /* vmrs r0, 4: no register                     */
        0xEEFE0A10u, /* vmrs r0, fpcxt_ns                           */
        0xEEFF0A10u, /* vmrs r0, fpcxt_s                            */
        0xEEEE1A10u, /* vmsr fpcxt_ns, r1                           */
        0xEEEF1A10u, /* vmsr fpcxt_s, r1                            */
        0xED902F80u, /* vldr fpscr, [r0]                            */
        0xEDC08F80u, /* vstr vpr, [r0]                              */
        0xEDC06F80u, /* vstr of no register                         */
        0xEDC0CF80u, /* vstr fpcxt_ns, [r0]                         */
        0xEDD0CF80u, /* vldr fpcxt_ns, [r0]                         */
        0xEDC0EF80u, /* vstr fpcxt_s, [r0]                          */
        0xEDD0EF80u, /* vldr fpcxt_s, [r0]                          */
        0xEC9F0A04u, /* vscclrm {s0-s3, vpr}                        */
        0xEC9F0B00u, /* vscclrm {vpr}                               */
        0xEC200A00u, /* vlstm r0                                    */
        0xEC300A00u, /* vlldm r0                                    */
        0xEC200A80u, /* the forms with d16-d31                      */
        0xEC300A80u,
        0xEC000A00u, /* the load/store row with nothing set         */
        0xEC000900u,
        0xEC500900u, /* mrrc of coprocessor 9                       */
        0xEE000E10u, /* mcr of coprocessor 14                       */
        0xEE000810u, /* and of 8                                    */
        0xEE000710u, /* 7, which is the part's                      */
        0xF021E801u, /* vctp.32 r1                                  */
        0xF02DE801u, /* vctp.32 sp                                  */
        0xF022E001u, /* dlstp.32 lr, r2                             */
        0xF02DE001u, /* dlstp.32 lr, sp                             */
        0xF00FE001u, /* lctp                                        */
        0xF042E001u, /* dls lr, r2                                  */
        0xEA518002u, /* csel r0, r1, r2, eq                         */
    };

    static const uint32_t k_near[] = {
        0xEC200A00u, 0xEC300A00u, 0xEC200A80u, 0xEC300A80u, 0xEC9F0A04u,
        0xEC9F0B04u, 0xEEFE0A10u, 0xEEFF0A10u, 0xEEEE1A10u, 0xEEEF1A10u,
        0xEDC0CF80u, 0xEDD0CF80u, 0xEDC0EF80u, 0xEDD0EF80u, 0xEC60CF80u,
        0xED70EF80u, 0xEE300A20u, 0xED900A00u, 0xEC000A00u,
    };

    g_hook = hook_probe;
    SHCSR |= 7u << 16;
    for (uint32_t on = 0u; on < 2u; on++) {
        for (uint32_t i = 0u; i < sizeof(k_enc) / sizeof(k_enc[0]); i++) {
            probe81(k_enc[i], on);
        }
    }

    /* The FPU off: beside each encoding only the Secure state has, the 25
     * a bit away. Which are UNDEFINED, and which no coprocessor's. */
    CPACR = 0u;
    barrier();
    g_hook = hook_near;
    for (uint32_t i = 0u; i < sizeof(k_near) / sizeof(k_near[0]); i++) {
        g_undef = 0u;
        g_nocp = 0u;
        for (uint32_t b = 0u; b < 25u; b++) {
            const uint32_t enc = k_near[i] ^ (1u << b);

            g_bit = 1u << b;
            g_stub[0] = 0xB500u;
            g_stub[1] = (uint16_t)(enc >> 16);
            g_stub[2] = (uint16_t)enc;
            g_stub[3] = 0xBD00u;
            barrier();
            g_resume = (uint32_t)&g_stub[3];
            ((void (*)(uint32_t))((uint32_t)g_stub | 1u))((uint32_t)g_scratch);
        }
        g_nlog = 0u; /* the handlers' own marks, fifty of them */
        logv(k_near[i]);
        logv(g_undef);
        logv(g_nocp);
        emit("v81-near-fp-off");
    }
    CPACR = 0x00F00000u;
    barrier();
    SHCSR &= ~(7u << 16);
    g_hook = 0;
}

static void t_v81(void)
{
    t_nvic81();
    t_mpu81();
    t_pxn();
    t_vpr();
    t_nofp();
}
