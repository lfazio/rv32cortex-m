/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vecmaskop.c - what a vector program does with a mask once it has one:
 * the eight mask logicals, vcpop, vfirst, vid and viota, plain and under
 * v0 (EMU_IR_VMLOG, VMSCAN, V_ID, VIOTA); and, built for Zve32f as
 * vecmaskop-f, the single-precision compares that make one (EMU_IR_VFCMP).
 * With vl 0, 1, past a register's middle, one short of the group, the
 * group, and an AVL past it. One checksum a group, the same interpreted,
 * translated on the host and on each board.
 *
 * Each case folds the scalar result, v24's group, and v0, v8 and v16,
 * where the masks come from and which some cases write in place: bits
 * and elements past vl, and masked-off ones, keep what was there.
 *
 * A random mask answers vfirst with 0, 1 or 2 and never asks about a
 * second word, so v8 is drawn sparse as often as dense: one bit
 * anywhere, a bit in sixteen, none, all, and random -- and a last group,
 * `walk`, puts the one bit at each end of each word. And a random float
 * is hardly ever a NaN, an equal or a zero of the other sign, while a
 * group of eight registers with one NaN in eight elements always raises
 * NV: the compares draw their elements from a list, v16 half equal to
 * v8, and put NaNs in one of five ways -- none; signalling ones only
 * where nothing may read them, past vl and masked off; one quiet; one
 * signalling; anywhere. fflags is cleared before each and folded after.
 *
 * Each case is one asm statement, and runs REPS times in a row, for the
 * reasons veccmp.c gives. A trap prints its cause and exits 1.
 */

#include <stddef.h>
#include <stdint.h>

#define UART_THR (*(volatile uint8_t *)0x10000000u)

#define csr_read(name)                                                         \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("csrr %0, " name : "=r"(v_));                         \
        v_;                                                                    \
    })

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
    puts_("VECMASKOP-TRAP mcause ");
    puthex(csr_read("mcause"));
    puts_(" mepc ");
    puthex(csr_read("mepc"));
    puts_("\n");
    exit_(1);
}

static uint8_t g_m[16] __attribute__((aligned(16)));   /* v0 */
static uint8_t g_a[128] __attribute__((aligned(16)));  /* v8's group */
static uint8_t g_b[128] __attribute__((aligned(16)));  /* v16's */
static uint8_t g_d0[128] __attribute__((aligned(16))); /* v24's, before */
/* after a case: v24's group, v0, v8, v16, and the scalar */
static uint8_t g_out[128 + 48 + 4] __attribute__((aligned(16)));

#if defined(__riscv_zve32f)
#define PRE "fmv.w.x ft0, %[s]\ncsrw fflags, zero\n"
#define POST "csrr t1, fflags\n"
#define CLOBBERS "t0", "t1", "ft0", "memory"
#else
#define PRE "mv t1, %[s]\n"
#define POST ""
#define CLOBBERS "t0", "t1", "memory"
#endif

#define RUN(vt, insn)                                                          \
    __asm__ volatile(PRE                                                       \
                     "vl1re8.v v0, (%[m])\n"                                   \
                     "vl8re8.v v8, (%[a])\n"                                   \
                     "vl8re8.v v16, (%[b])\n"                                  \
                     "vl8re8.v v24, (%[d])\n"                                  \
                     "vsetvli t0, %[avl], " vt "\n" insn "\n"                  \
                     "vs8r.v v24, (%[o])\n"                                    \
                     "addi t0, %[o], 128\n"                                    \
                     "vs1r.v v0, (t0)\n"                                       \
                     "addi t0, %[o], 144\n"                                    \
                     "vs1r.v v8, (t0)\n"                                       \
                     "addi t0, %[o], 160\n"                                    \
                     "vs1r.v v16, (t0)\n" POST                                 \
                     "sw t1, 176(%[o])\n"                                      \
                     :                                                         \
                     : [m] "r"(g_m), [a] "r"(g_a), [b] "r"(g_b),               \
                       [d] "r"(g_d0), [o] "r"(g_out), [avl] "r"(avl),          \
                       [s] "r"(sc)                                             \
                     : CLOBBERS)

#if defined(__riscv_zve32f)
#define OPS(X, vt)                                                             \
    X(vt, "vmfeq.vv v24, v8, v16")                                             \
    X(vt, "vmfeq.vf v24, v8, ft0")                                             \
    X(vt, "vmfne.vv v24, v8, v16")                                             \
    X(vt, "vmfne.vf v24, v8, ft0")                                             \
    X(vt, "vmflt.vv v24, v8, v16")                                             \
    X(vt, "vmflt.vf v24, v8, ft0")                                             \
    X(vt, "vmfle.vv v24, v8, v16")                                             \
    X(vt, "vmfle.vf v24, v8, ft0")                                             \
    X(vt, "vmfgt.vf v24, v8, ft0")                                             \
    X(vt, "vmfge.vf v24, v8, ft0")                                             \
    X(vt, "vmfeq.vv v24, v8, v16, v0.t")                                       \
    X(vt, "vmfne.vf v24, v8, ft0, v0.t")                                       \
    X(vt, "vmflt.vv v24, v8, v16, v0.t")                                       \
    X(vt, "vmfle.vf v24, v8, ft0, v0.t")                                       \
    X(vt, "vmfgt.vf v24, v8, ft0, v0.t")                                       \
    X(vt, "vmfge.vf v24, v8, ft0, v0.t")                                       \
    X(vt, "vmflt.vv v0, v8, v16, v0.t")                                        \
    X(vt, "vmfeq.vv v0, v8, v16")                                              \
    X(vt, "vmfle.vf v8, v8, ft0")                                              \
    X(vt, "vmfne.vv v8, v8, v16, v0.t")                                        \
    X(vt, "vmflt.vv v16, v8, v16")
#define NOPS 21u
#else
#define OPS(X, vt)                                                             \
    X(vt, "vmandn.mm v24, v8, v16")                                            \
    X(vt, "vmand.mm v24, v8, v16")                                             \
    X(vt, "vmor.mm v24, v8, v16")                                              \
    X(vt, "vmxor.mm v24, v8, v16")                                             \
    X(vt, "vmorn.mm v24, v8, v16")                                             \
    X(vt, "vmnand.mm v24, v8, v16")                                            \
    X(vt, "vmnor.mm v24, v8, v16")                                             \
    X(vt, "vmxnor.mm v24, v8, v16")                                            \
    X(vt, "vmandn.mm v8, v8, v16")                                             \
    X(vt, "vmorn.mm v16, v8, v16")                                             \
    X(vt, "vmnand.mm v0, v0, v8")                                              \
    X(vt, "vmset.m v24")                                                       \
    X(vt, "vmclr.m v24")                                                       \
    X(vt, "vcpop.m t1, v8")                                                    \
    X(vt, "vcpop.m t1, v8, v0.t")                                              \
    X(vt, "vcpop.m t1, v0, v0.t")                                              \
    X(vt, "vfirst.m t1, v8")                                                   \
    X(vt, "vfirst.m t1, v8, v0.t")                                             \
    X(vt, "vfirst.m t1, v16")                                                  \
    X(vt, "vcpop.m zero, v8")                                                  \
    X(vt, "vid.v v24")                                                         \
    X(vt, "vid.v v24, v0.t")                                                   \
    X(vt, "viota.m v24, v8")                                                   \
    X(vt, "viota.m v24, v8, v0.t")                                             \
    X(vt, "viota.m v24, v0")                                                   \
    X(vt, "viota.m v24, v0, v0.t")
#define NOPS 26u
#endif

/* Past EMU_JIT_HOT_THRESHOLD (8): every case translated at least once. */
#define REPS 10u

#define CASE(vt, insn)                                                         \
    if (op == k++) {                                                           \
        RUN(vt, insn);                                                         \
        return;                                                                \
    }

#define FN(name, vt)                                                           \
    static void name(unsigned op, size_t avl, uint32_t sc)                     \
    {                                                                          \
        unsigned k = 0;                                                        \
                                                                               \
        OPS(CASE, vt)                                                          \
    }

#if !defined(__riscv_zve32f)
FN(op_e8mf4, "e8, mf4, tu, mu")
FN(op_e8mf2, "e8, mf2, tu, mu")
FN(op_e8m1, "e8, m1, tu, mu")
FN(op_e8m2, "e8, m2, tu, mu")
FN(op_e8m4, "e8, m4, tu, mu")
FN(op_e8m8, "e8, m8, tu, mu")
FN(op_e16m1, "e16, m1, tu, mu")
FN(op_e16m2, "e16, m2, tu, mu")
FN(op_e16m8, "e16, m8, tu, mu")
#endif
FN(op_e32m1, "e32, m1, tu, mu")
FN(op_e32m2, "e32, m2, tu, mu")
FN(op_e32m4, "e32, m4, tu, mu")
FN(op_e32m8, "e32, m8, tu, mu")

static const struct {
    void (*fn)(unsigned, size_t, uint32_t);
    const char *name;
    uint32_t lanes;
} k_fns[] = {
#if !defined(__riscv_zve32f)
    {op_e8mf4, "e8mf4", 4u},   {op_e8mf2, "e8mf2", 8u}, {op_e8m1, "e8m1", 16u},
    {op_e8m2, "e8m2", 32u},    {op_e8m4, "e8m4", 64u},  {op_e8m8, "e8m8", 128u},
    {op_e16m1, "e16m1", 8u},   {op_e16m2, "e16m2", 16u}, {op_e16m8, "e16m8", 64u},
#endif
    {op_e32m1, "e32m1", 4u},   {op_e32m2, "e32m2", 8u}, {op_e32m4, "e32m4", 16u},
    {op_e32m8, "e32m8", 32u},
};

static uint32_t mix(uint32_t acc, uint32_t v)
{
    return (((acc << 5) | (acc >> 27)) ^ v) * 0x9E3779B1u;
}

static uint32_t g_seed = 0x2545F491u;

static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_word(uint8_t *p, uint32_t w)
{
    p[0] = (uint8_t)w;
    p[1] = (uint8_t)(w >> 8);
    p[2] = (uint8_t)(w >> 16);
    p[3] = (uint8_t)(w >> 24);
}

#if defined(__riscv_zve32f)
#define QNAN 0x7FC00000u
#define SNAN 0xFF800001u

/* Zeros of both signs, one and its neighbours, denormals, the extremes. */
static const uint32_t k_f[] = {
    0x00000000u, 0x80000000u, 0x3F800000u, 0x3F800001u, 0x3F7FFFFFu, 0xBF800000u,
    0x00000001u, 0x80000001u, 0x007FFFFFu, 0x00800000u, 0x7F7FFFFFu, 0xFF7FFFFFu,
    0x7F800000u, 0xFF800000u, 0x40490FDBu, 0xC2280000u,
};

static uint32_t draw(uint32_t n, uint32_t avl)
{
    const uint32_t how = rnd() % 5u;
    const uint32_t sc = k_f[rnd() & 15u];

    for (uint32_t i = 0; i < 16u; i++) {
        g_m[i] = (uint8_t)rnd();
    }
    for (uint32_t i = 0; i < 32u; i++) {
        const uint32_t r = rnd();
        const uint32_t a = (r & 0x300u) == 0u ? sc : k_f[r & 15u];

        put_word(g_a + 4u * i, a);
        put_word(g_b + 4u * i, (r & 0x400u) != 0u ? a : k_f[(r >> 4) & 15u]);
        if (how == 1u &&
            (i >= avl || i >= n || ((g_m[i / 8u] >> (i % 8u)) & 1u) == 0u)) {
            put_word(((r & 0x800u) != 0u ? g_a : g_b) + 4u * i, SNAN);
        }
        if (how == 4u && (r & 0x7000u) == 0u) {
            put_word(((r & 0x800u) != 0u ? g_a : g_b) + 4u * i,
                     (r & 0x8000u) != 0u ? QNAN : SNAN);
        }
    }
    if (how == 2u || how == 3u) {
        put_word(((rnd() & 1u) != 0u ? g_a : g_b) + 4u * (rnd() % n),
                 (how == 2u) ? QNAN : SNAN);
    }
    /* the scalar a NaN one time in eight */
    return (rnd() & 7u) == 0u ? ((rnd() & 1u) != 0u ? QNAN : SNAN) : sc;
}
#else
static uint32_t draw(uint32_t n, uint32_t avl)
{
    const uint32_t how = rnd() % 5u;
    const uint32_t one = rnd() % n;

    (void)avl;
    for (uint32_t i = 0; i < 128u; i += 4u) {
        const uint32_t a = (how == 0u)   ? 0u
                           : (how == 1u) ? 0xFFFFFFFFu
                           : (how == 2u) ? (rnd() & rnd() & rnd() & rnd())
                                         : rnd();

        put_word(g_a + i, (how == 3u) ? ((one / 32u == i / 4u) ? 1u << (one % 32u) : 0u)
                                      : a);
        put_word(g_b + i, rnd() & rnd());
    }
    for (uint32_t i = 0; i < 16u; i += 4u) {
        put_word(g_m + i, rnd() | ((how == 3u) ? 0xF0F0F0F0u : 0u));
    }
    return rnd();
}
#endif

int main(void)
{
    uint32_t sum = 0u;

    __asm__ volatile("csrw mtvec, %0" : : "r"(on_trap));
    __asm__ volatile("csrs mstatus, %0" : : "r"(0x2200u)); /* VS and FS on */
    for (uint32_t i = 0; i < 128u; i++) {
        g_d0[i] = (uint8_t)(0xA5u ^ (i * 29u));
    }
    puts_("VECMASKOP-START\n");
    for (uint32_t f = 0; f < sizeof(k_fns) / sizeof(k_fns[0]); f++) {
        const uint32_t n = k_fns[f].lanes;
        const size_t avls[6] = {0u, 1u, n / 2u + 1u, n - 1u, n, n + 3u};
        uint32_t line = 0u; /* this group's alone: a line says which */

        for (unsigned op = 0; op < NOPS; op++) {
            for (uint32_t j = 0; j < 12u; j++) {
                const uint32_t sc = draw(n, avls[j % 6u]);

                for (uint32_t k = 0; k < REPS; k++) {
                    k_fns[f].fn(op, avls[j % 6u], sc);
                    for (uint32_t i = 0; i < sizeof(g_out); i += 4u) {
                        line = mix(line, word(g_out + i));
                    }
                }
            }
        }
        puts_(k_fns[f].name);
        puts_(" ");
        puthex(line);
        puts_("\n");
        sum = mix(sum, line);
    }
#if !defined(__riscv_zve32f)
    /*
     * One bit, at each end of each word of a mask of 128: the scans and
     * viota, under a mask that takes it and then one that does not. The
     * draws above left a first bit past 63 to chance, and a vfirst that
     * answered one less there gave the same sum.
     */
    uint32_t walk = 0u;

    for (uint32_t p = 0; p < 16u; p++) {
        const uint32_t bit = 32u * ((p / 2u) % 4u) + ((p & 1u) != 0u ? 31u : 0u);

        for (uint32_t i = 0; i < 128u; i += 4u) {
            put_word(g_a + i, (i == 4u * (bit / 32u)) ? 1u << (bit % 32u) : 0u);
            put_word(g_b + i, ~word(g_a + i));
        }
        for (uint32_t i = 0; i < 16u; i += 4u) {
            put_word(g_m + i, (p < 8u) ? 0xFFFFFFFFu : word(g_b + i));
        }
        for (unsigned op = 13u; op < NOPS; op++) {
            for (uint32_t k = 0; k < REPS; k++) {
                op_e8m8(op, 128u, 0u);
                for (uint32_t i = 0; i < sizeof(g_out); i += 4u) {
                    walk = mix(walk, word(g_out + i));
                }
            }
        }
    }
    puts_("walk ");
    puthex(walk);
    puts_("\n");
    sum = mix(sum, walk);
#endif
    puts_("VECMASKOP-END\nsum ");
    puthex(sum);
    puts_("\n");
    return 0;
}
