/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vloops.c - ordinary C loops, for what a compiler makes of them.
 *
 * vecbench.c and vfbench.c are written with intrinsics, so they hold the
 * operations their author thought of. These are plain loops GCC
 * vectorises itself at -O3, and what it reaches for was not what the
 * JIT's list had next: vrgather and vrgatherei16 for anything reversed
 * or permuted, vmv.x.s and vmv.s.x around every reduction, vsext and
 * vzext, vwadd.wv, vmv<n>r.v, vfredosum.
 *
 * **One source, two images.** vloops is built with the vector unit and
 * vloops-s without it, and each prints a line `= name sum` a loop. The
 * second's are the first's reference: the same C, no vector instruction,
 * so a wrong rv_vec.c shows here and not only a JIT that disagrees with
 * it (tests/guest/vloops-check.py). The floats are kept to what does not
 * depend on the order of evaluation: no fast-math but where the
 * arithmetic is exact or the operation has no order.
 *
 * `t name instructions ticks` is each loop's share, the ticks mtime's.
 * A trap prints its cause and exits 1.
 *
 * And for a Cortex-M55, armv81m-vloops and armv81m-vloops-s: the same C
 * for Helium and for the scalar core, where GCC wants other operations --
 * tail-predicated loops, VPT blocks -- and the clock is SysTick, so both
 * figures are instructions.
 *
 * With -DVLOOPS_64=1, vloops64 and vloops64-s: the loops of vloops64.h, of
 * 64-bit integers and doubles, in their place.
 */

#include <stddef.h>
#include <stdint.h>

#define UART_THR (*(volatile uint8_t *)0x10000000u)

#ifndef VLOOPS_ROUNDS
#define VLOOPS_ROUNDS 4
#endif

/* One loop by its name, for a profile of it; or all of them. */
#ifndef VLOOPS_ONLY
#define VLOOPS_ONLY all
#endif
#define NAME_(x) #x
#define NAME(x) NAME_(x)

static int wanted(const char *name)
{
    const char *w = NAME(VLOOPS_ONLY);

    if (w[0] == 'a' && w[1] == 'l' && w[2] == 'l' && w[3] == '\0') {
        return 1;
    }
    while (*w != '\0' && *w == *name) {
        w++;
        name++;
    }
    return *w == *name;
}

#define N 256
#if VLOOPS_64
#define WORDS (2 * (N + 16))
#define LONGS                                                                  \
    int64_t l[N + 16];                                                         \
    uint64_t ul[N + 16];                                                       \
    double d[N + 16];
#else
#define WORDS (N + 16)
#define LONGS
#endif
#define R restrict
#define LOOP static __attribute__((noinline)) void
#define EXACT_FP                                                               \
    __attribute__((noinline, optimize("O3", "associative-math", "no-signed-zeros", \
                                      "no-trapping-math", "finite-math-only")))

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static void puthex(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        UART_THR = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

/* Always ten digits: a time that is one longer retires more. */
static void putu(uint32_t v)
{
    char tmp[10];

    for (unsigned n = 0; n < 10u; n++) {
        tmp[9u - n] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (unsigned n = 0; n < 10u; n++) {
        UART_THR = (uint8_t)tmp[n];
    }
}

/* ---- the machine: a clock, a trap handler, the units turned on ---- */

#if defined(__riscv)

#define csr_read(name)                                                         \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("csrr %0, " name : "=r"(v_));                         \
        v_;                                                                    \
    })

static __attribute__((noreturn)) void exit_(int code)
{
    register int a0 __asm__("a0") = code;
    register int a7 __asm__("a7") = 93;

    __asm__ volatile("ecall" : : "r"(a0), "r"(a7));
    for (;;) {
    }
}

static __attribute__((interrupt("machine"), aligned(4))) void on_trap(void)
{
    puts_("VLOOPS-TRAP mcause ");
    puthex(csr_read("mcause"));
    puts_(" mepc ");
    puthex(csr_read("mepc"));
    puts_("\n");
    exit_(1);
}

static uint32_t clock_insns(void)
{
    return csr_read("minstret");
}

static uint32_t clock_ticks(void)
{
    return csr_read("time");
}

static void machine_start(void)
{
    __asm__ volatile("csrw mtvec, %0" : : "r"((uintptr_t)on_trap));
#ifdef __riscv_vector
    __asm__ volatile("csrs mstatus, %0" : : "r"(0x600u)); /* VS on */
#endif
    __asm__ volatile("csrs mstatus, %0" : : "r"(0x2000u)); /* FS on */
}

#else /* a Cortex-M: start.S turned the FPU on, before anything pushes one */

#define SYST_CSR (*(volatile uint32_t *)0xE000E010u)
#define SYST_RVR (*(volatile uint32_t *)0xE000E014u)
#define SYST_CVR (*(volatile uint32_t *)0xE000E018u)
#define SCB_CFSR (*(volatile uint32_t *)0xE000ED28u)

__attribute__((used)) void on_fault(const uint32_t *frame);
void on_fault(const uint32_t *frame)
{
    puts_("VLOOPS-TRAP cfsr ");
    puthex(SCB_CFSR);
    puts_(" pc ");
    puthex(frame[6]);
    puts_("\n");
    __asm__ volatile("bkpt #1");
}

void HardFault_Handler(void);
__attribute__((naked)) void HardFault_Handler(void)
{
    __asm__ volatile("mov r0, sp\n\tb on_fault");
}

/* SysTick counts instructions here, and no loop is 16 million long. */
static uint32_t clock_insns(void)
{
    return 0u - (SYST_CVR << 8);
}

static uint32_t clock_ticks(void)
{
    return clock_insns();
}

static void machine_start(void)
{
    SYST_RVR = 0xFFFFFFu;
    SYST_CVR = 0u;
    SYST_CSR = 5u; /* the processor clock, and no interrupt */
}

#endif

/* A clock's difference, in instructions or ticks. */
#if defined(__riscv)
#define CLOCK_SINCE(now, then) ((now) - (then))
#else
#define CLOCK_SINCE(now, then) (((now) - (then)) >> 8)
#endif

/* The inputs, filled once, and one output wiped before every loop. */
static union {
    uint8_t b[N * 4 + 64];
    int8_t sb[N * 4 + 64];
    int16_t h[N * 2 + 32];
    uint16_t uh[N * 2 + 32];
    int32_t w[N + 16];
    uint32_t uw[WORDS];
    LONGS
} g_a, g_b;
static float g_fa[N + 16], g_fb[N + 16]; /* in [-2, 2) */
static float g_fi[N + 16];               /* small integers: exact sums */
static union {
    uint8_t b[N * 4 + 64];
    int16_t h[N * 2 + 32];
    uint16_t uh[N * 2 + 32];
    int32_t w[N + 16];
    uint32_t uw[WORDS];
    float f[N + 16];
    LONGS
} g_d;

/* What a loop that returns a value puts it in. */
static uint32_t g_ret;

__attribute__((unused)) static uint32_t bits_of(float f)
{
    uint32_t b;

    __builtin_memcpy(&b, &f, 4);
    return b;
}

#if VLOOPS_64
static uint32_t rnd(void);
#include "vloops64.h"
#else

/* --- integers ------------------------------------------------------- */

LOOP l_sum32(int n)
{
    const int32_t *R a = g_a.w;
    uint32_t s = 0u;

    for (int i = 0; i < n; i++) {
        s += (uint32_t)a[i];
    }
    g_ret = s;
}

LOOP l_dot8(int n)
{
    const int8_t *R a = g_a.sb, *R b = g_b.sb;
    int32_t s = 0;

    for (int i = 0; i < n; i++) {
        s += a[i] * b[i];
    }
    g_ret = (uint32_t)s;
}

LOOP l_dot16(int n)
{
    const int16_t *R a = g_a.h, *R b = g_b.h;
    uint32_t s = 0u;

    for (int i = 0; i < n; i++) {
        s += (uint32_t)(a[i] * b[i]);
    }
    g_ret = s;
}

LOOP l_sad(int n)
{
    const uint8_t *R a = g_a.b, *R b = g_b.b;
    uint32_t s = 0u;

    for (int i = 0; i < n; i++) {
        const int d = a[i] - b[i];

        s += (uint32_t)(d < 0 ? -d : d);
    }
    g_ret = s;
}

LOOP l_max32(int n)
{
    const int32_t *R a = g_a.w;
    int32_t m = a[0];

    for (int i = 1; i < n; i++) {
        m = (a[i] > m) ? a[i] : m;
    }
    g_ret = (uint32_t)m;
}

LOOP l_rev8(int n)
{
    const uint8_t *R s = g_a.b;
    uint8_t *R d = g_d.b;

    for (int i = 0; i < n; i++) {
        d[i] = s[n - 1 - i];
    }
}

LOOP l_rev32(int n)
{
    const uint32_t *R s = g_a.uw;
    uint32_t *R d = g_d.uw;

    for (int i = 0; i < n; i++) {
        d[i] = s[n - 1 - i];
    }
}

LOOP l_count(int n)
{
    const uint8_t *R a = g_a.b;
    uint32_t k = 0u;

    for (int i = 0; i < n; i++) {
        k += (a[i] & 15u) == 3u;
    }
    g_ret = k;
}

LOOP l_thresh(int n)
{
    const uint8_t *R a = g_a.b;
    uint8_t *R d = g_d.b;

    for (int i = 0; i < n; i++) {
        d[i] = (a[i] > 100u) ? 255u : 0u;
    }
}

LOOP l_mix16(int n)
{
    const int16_t *R a = g_a.h, *R b = g_b.h;
    int16_t *R d = g_d.h;

    for (int i = 0; i < n; i++) {
        const int x = a[i] + b[i];

        d[i] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
    }
}

LOOP l_fir8(int n)
{
    const int16_t *R x = g_a.h, *R h = g_b.h;
    int16_t *R d = g_d.h;

    for (int i = 0; i < n; i++) {
        uint32_t s = 0u;

        for (int k = 0; k < 8; k++) {
            s += (uint32_t)(x[i + k] * h[k]);
        }
        d[i] = (int16_t)((int32_t)s >> 15);
    }
}

LOOP l_widen(int n)
{
    const uint8_t *R a = g_a.b;
    uint16_t *R d = g_d.uh;

    for (int i = 0; i < n; i++) {
        d[i] = (uint16_t)(a[i] * 3u + 1u);
    }
}

LOOP l_narrow(int n)
{
    const uint16_t *R a = g_a.uh;
    uint8_t *R d = g_d.b;

    for (int i = 0; i < n; i++) {
        d[i] = (uint8_t)(a[i] >> 4);
    }
}

LOOP l_gray(int n)
{
    const uint8_t *R p = g_a.b;
    uint8_t *R d = g_d.b;

    for (int i = 0; i < n; i++) {
        d[i] = (uint8_t)((p[3 * i] * 77u + p[3 * i + 1] * 150u + p[3 * i + 2] * 29u) >> 8);
    }
}

LOOP l_abs32(int n)
{
    const int32_t *R a = g_a.w;
    int32_t *R d = g_d.w;

    for (int i = 0; i < n; i++) {
        d[i] = (int32_t)(a[i] < 0 ? 0u - (uint32_t)a[i] : (uint32_t)a[i]);
    }
}

LOOP l_negif(int n)
{
    const uint32_t *R a = g_a.uw;
    const int32_t *R c = g_b.w;
    uint32_t *R d = g_d.uw;

    for (int i = 0; i < n; i++) {
        if (c[i] > 0) {
            d[i] = 0u - a[i];
        }
    }
}

LOOP l_condsum(int n)
{
    const int32_t *R a = g_a.w;
    uint32_t s = 0u;

    for (int i = 0; i < n; i++) {
        if (a[i] > 0) {
            s += (uint32_t)a[i];
        }
    }
    g_ret = s;
}

LOOP l_find(int n)
{
    const uint8_t *R a = g_b.b;

    g_ret = 0xFFFFFFFFu;
    for (int i = 0; i < n; i++) {
        if (a[i] == 0xA5u) {
            g_ret = (uint32_t)i;
            break;
        }
    }
}

LOOP l_palette(int n)
{
    const uint8_t *R s = g_a.b;
    const uint16_t *R t = g_b.uh;
    uint16_t *R d = g_d.uh;

    for (int i = 0; i < n; i++) {
        d[i] = t[s[i]];
    }
}

LOOP l_iota(int n)
{
    int32_t *R d = g_d.w;

    for (int i = 0; i < n; i++) {
        d[i] = i * 3;
    }
}

LOOP l_div10(int n)
{
    const uint32_t *R a = g_a.uw;
    uint32_t *R d = g_d.uw;

    for (int i = 0; i < n; i++) {
        d[i] = a[i] / 10u;
    }
}

LOOP l_delta(int n)
{
    const uint32_t *R a = g_a.uw;
    uint32_t *R d = g_d.uw;
    uint32_t p = 7u;

    for (int i = 0; i < n; i++) {
        d[i] = a[i] - p;
        p = a[i];
    }
}

LOOP l_bswap(int n)
{
    const uint32_t *R a = g_a.uw;
    uint32_t *R d = g_d.uw;

    for (int i = 0; i < n; i++) {
        d[i] = __builtin_bswap32(a[i]);
    }
}

LOOP l_deint(int n)
{
    const int16_t *R s = g_a.h;
    int16_t *R l = g_d.h, *R r = g_d.h + N;

    for (int i = 0; i < n; i++) {
        l[i] = s[2 * i];
        r[i] = s[2 * i + 1];
    }
}

LOOP l_argmax(int n)
{
    const int32_t *R a = g_a.w;
    int m = 0;

    for (int i = 1; i < n; i++) {
        m = (a[i] > a[m]) ? i : m;
    }
    g_ret = (uint32_t)m;
}

/* --- single precision ----------------------------------------------- */

LOOP l_axpy(int n)
{
    const float *R a = g_fa, *R b = g_fb;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = __builtin_fmaf(0.75f, b[i], a[i]);
    }
}

LOOP l_sumf(int n)
{
    const float *R a = g_fa;
    float s = 0.f;

    for (int i = 0; i < n; i++) {
        s += a[i];
    }
    g_ret = bits_of(s);
}

LOOP l_dotf(int n)
{
    const float *R a = g_fa, *R b = g_fb;
    float s = 0.f;

    for (int i = 0; i < n; i++) {
        s += a[i] * b[i];
    }
    g_ret = bits_of(s);
}

static EXACT_FP void l_sumi(int n)
{
    const float *R a = g_fi;
    float s = 0.f;

    for (int i = 0; i < n; i++) {
        s += a[i];
    }
    g_ret = bits_of(s);
}

static EXACT_FP void l_maxf(int n)
{
    const float *R a = g_fa;
    float m = a[0], k = a[0];

    for (int i = 1; i < n; i++) {
        m = (a[i] > m) ? a[i] : m;
        k = (a[i] < k) ? a[i] : k;
    }
    g_ret = bits_of(m) ^ (bits_of(k) << 1);
}

LOOP l_clampf(int n)
{
    const float *R a = g_fa;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = (a[i] < -0.5f) ? -0.5f : (a[i] > 1.f) ? 1.f : a[i];
    }
}

LOOP l_fminmax(int n)
{
    const float *R a = g_fa, *R b = g_fb;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = __builtin_fminf(__builtin_fmaxf(a[i], b[i]), 1.25f);
    }
}

LOOP l_absf(int n)
{
    const float *R a = g_fa, *R b = g_fb;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = __builtin_copysignf(__builtin_fabsf(a[i]) * 0.5f, b[i]);
    }
}

LOOP l_itof(int n)
{
    const int32_t *R a = g_a.w;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = (float)a[i] * 0.5f;
    }
}

LOOP l_ftoi(int n)
{
    const float *R a = g_fa;
    int32_t *R d = g_d.w;

    for (int i = 0; i < n; i++) {
        d[i] = (int32_t)(a[i] * 1000.f);
    }
}

LOOP l_pcmtof(int n)
{
    const int16_t *R a = g_a.h;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = (float)a[i] * (1.f / 32768.f);
    }
}

LOOP l_ftopcm(int n)
{
    const float *R a = g_fa;
    int16_t *R d = g_d.h;

    for (int i = 0; i < n; i++) {
        d[i] = (int16_t)(a[i] * 8192.f);
    }
}

LOOP l_mat4(int n)
{
    const float *R a = g_fa, *R b = g_fb;
    float *R o = g_d.f;

    for (int m = 0; m + 16 <= n; m += 16) {
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                float s = 0.f;

                for (int k = 0; k < 4; k++) {
                    /* said, since GCC 15 fuses this one vectorised
                     * under -ffp-contract=off as well, and not scalar */
                    s = __builtin_fmaf(a[m + i * 4 + k], b[m + k * 4 + j], s);
                }
                o[m + i * 4 + j] = s;
            }
        }
    }
}

LOOP l_sqrtf(int n)
{
    const float *R a = g_fb;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = __builtin_sqrtf(a[i] * a[i] + 1.f);
    }
}

#endif /* !VLOOPS_64 */

static const struct {
    const char *name;
    void (*fn)(int n);
} k_loops[] = {
#if VLOOPS_64
    VLOOPS_TABLE
#else
    {"sum32", l_sum32},     {"dot8", l_dot8},       {"dot16", l_dot16},
    {"sad", l_sad},         {"max32", l_max32},     {"rev8", l_rev8},
    {"rev32", l_rev32},     {"count", l_count},     {"thresh", l_thresh},
    {"mix16", l_mix16},     {"fir8", l_fir8},       {"widen", l_widen},
    {"narrow", l_narrow},   {"gray", l_gray},       {"abs32", l_abs32},
    {"negif", l_negif},     {"condsum", l_condsum}, {"find", l_find},
    {"palette", l_palette}, {"iota", l_iota},       {"div10", l_div10},
    {"delta", l_delta},     {"bswap", l_bswap},     {"deint", l_deint},
    {"argmax", l_argmax},   {"axpy", l_axpy},       {"sumf", l_sumf},
    {"dotf", l_dotf},       {"sumi", l_sumi},       {"maxf", l_maxf},
    {"clampf", l_clampf},   {"fminmax", l_fminmax}, {"absf", l_absf},
    {"itof", l_itof},       {"ftoi", l_ftoi},       {"pcmtof", l_pcmtof},
    {"ftopcm", l_ftopcm},   {"mat4", l_mat4},       {"sqrtf", l_sqrtf},
#endif
};

/* Trip counts: either side of a register and of a group, and the lot. */
static const uint16_t k_n[] = {1u, 2u, 3u, 5u, 8u, 15u, 16u, 17u, 31u, 64u, 100u, N};

static uint32_t g_seed = 0x2545F491u;

static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

static uint32_t mix(uint32_t acc, uint32_t v)
{
    return (((acc << 5) | (acc >> 27)) ^ v) * 0x9E3779B1u;
}

/*
 * Not vectorised, in either image: the sums are what the loops are held
 * to, and must not run on what they check.
 */
__attribute__((noinline, optimize("no-tree-vectorize"))) static uint32_t
sum_out(uint32_t acc)
{
    for (size_t i = 0; i < sizeof(g_d.uw) / 4u; i++) {
        acc = mix(acc, g_d.uw[i]);
    }
    return acc;
}

__attribute__((noinline, optimize("no-tree-vectorize"))) static void wipe(void)
{
    for (size_t i = 0; i < sizeof(g_d.uw) / 4u; i++) {
        g_d.uw[i] = 0x01020304u * (uint32_t)i;
        __asm__ volatile("" : : : "memory");
    }
}

int main(void)
{
    machine_start();

    for (size_t i = 0; i < sizeof(g_a.uw) / 4u; i++) {
        g_a.uw[i] = rnd();
        g_b.uw[i] = rnd();
    }
    for (size_t i = 0; i < N + 16u; i++) {
        g_fa[i] = (float)((int32_t)(rnd() >> 8) - (1 << 23)) / (float)(1 << 22);
        g_fb[i] = (float)((int32_t)(rnd() >> 12) - (1 << 19)) / (float)(1 << 18);
        g_fi[i] = (float)((int32_t)(rnd() >> 20) - (1 << 11));
    }
#if VLOOPS_64
    inputs64();
#endif

    puts_("VLOOPS-START\n");
    for (size_t k = 0; k < sizeof(k_loops) / sizeof(k_loops[0]); k++) {
        uint32_t sum = 0u, insns = 0u, ticks = 0u;

        if (!wanted(k_loops[k].name)) {
            continue;
        }
        for (int r = 0; r < VLOOPS_ROUNDS; r++) {
            for (size_t j = 0; j < sizeof(k_n) / sizeof(k_n[0]); j++) {
                g_ret = 0u;
                if (r == 0) {
                    wipe();
                }
                const uint32_t t0 = clock_ticks();
                const uint32_t i0 = clock_insns();

                k_loops[k].fn((int)k_n[j]);
                insns += CLOCK_SINCE(clock_insns(), i0);
                ticks += CLOCK_SINCE(clock_ticks(), t0);
                sum = mix(sum, g_ret);
                if (r == 0) {
                    sum = sum_out(sum);
                }
            }
        }
        puts_("= ");
        puts_(k_loops[k].name);
        puts_(" ");
        puthex(sum);
        puts_("\nt ");
        puts_(k_loops[k].name);
        puts_(" ");
        putu(insns);
        puts_(" ");
        putu(ticks);
        puts_("\n");
    }
    puts_("VLOOPS-END\n");
    return 0;
}
