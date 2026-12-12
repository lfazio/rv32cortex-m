/* SPDX-License-Identifier: Apache-2.0 */
/*
 * veccmp.c - the integer vector compares the JIT lowers (EMU_IR_VCMP):
 * vmseq, vmsne, vmsltu, vmslt, vmsleu, vmsle, vmsgtu and vmsgt, in each
 * form the instruction has (.vv, .vx, .vi), plain and under v0, at e8,
 * e16 and e32 and at mf2 (e8), m1, m2, m4 (e8) and m8, with vl 0, 1,
 * past a register's middle, one short of the group, the group, and an
 * AVL past it. One checksum a group, the same interpreted, translated
 * on the host and on each board.
 *
 * A mask is one register, written where the group's elements are: its
 * bits past vl, and under a mask the masked-off ones, keep what was
 * there. So each case folds three places: v24, written over a pattern
 * no compare makes; v0, written in place (vd the mask register); and
 * v8's and v16's first registers, written in place over a source (vd =
 * vs2 or vs1, the overlap RISC-V allows a mask over a wider source).
 * And v9: the
 * second register of v8's group at m2 and over -- an overlap RISC-V
 * reserves and the translator leaves to the helper -- or past it at m1.
 *
 * The operands carry what random bytes miss: v16 is v8 word by word,
 * equal, one more, one less or random, and v8 holds the values either
 * side of the sign bit, where signed and unsigned disagree; the scalar
 * is an element of v8 half the time, or one of the edges.
 *
 * Each case is one asm statement -- the groups loaded, the vsetvli, the
 * compare, the stores -- so the compare is in a block that set vtype,
 * which is where the JIT lowers it, and runs REPS times in a row, past
 * the board's EMU_JIT_HOT_THRESHOLD (vecops.c says why). A trap prints
 * its cause and exits 1.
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
    puts_("VECCMP-TRAP mcause ");
    puthex(csr_read("mcause"));
    puts_(" mepc ");
    puthex(csr_read("mepc"));
    puts_("\n");
    exit_(1);
}

static uint8_t g_m[16] __attribute__((aligned(16)));
static uint8_t g_a[128] __attribute__((aligned(16)));
static uint8_t g_b[128] __attribute__((aligned(16)));
static uint8_t g_d0[16] __attribute__((aligned(16)));
/* after a case: v24, v0, v8, v9 and v16 */
static uint8_t g_out[80] __attribute__((aligned(16)));

#define RUN(vt, insn)                                                          \
    __asm__ volatile("vl1re8.v v0, (%[m])\n"                                   \
                     "vl8re8.v v8, (%[a])\n"                                   \
                     "vl8re8.v v16, (%[b])\n"                                  \
                     "vl1re8.v v24, (%[d])\n"                                  \
                     "vsetvli t0, %[avl], " vt "\n" insn "\n"                  \
                     "vs1r.v v24, (%[o])\n"                                    \
                     "addi t0, %[o], 16\n"                                     \
                     "vs1r.v v0, (t0)\n"                                       \
                     "addi t0, %[o], 32\n"                                     \
                     "vs1r.v v8, (t0)\n"                                       \
                     "addi t0, %[o], 48\n"                                     \
                     "vs1r.v v9, (t0)\n"                                       \
                     "addi t0, %[o], 64\n"                                     \
                     "vs1r.v v16, (t0)\n"                                      \
                     :                                                         \
                     : [m] "r"(g_m), [a] "r"(g_a), [b] "r"(g_b),               \
                       [d] "r"(g_d0), [o] "r"(g_out), [avl] "r"(avl),          \
                       [s] "r"(sc)                                             \
                     : "t0", "memory")

#define OPS(X, vt)                                                             \
    X(vt, "vmseq.vv v24, v8, v16")                                             \
    X(vt, "vmseq.vx v24, v8, %[s]")                                            \
    X(vt, "vmseq.vi v24, v8, -1")                                              \
    X(vt, "vmsne.vv v24, v8, v16")                                             \
    X(vt, "vmsne.vx v24, v8, %[s]")                                            \
    X(vt, "vmsne.vi v24, v8, 0")                                               \
    X(vt, "vmsltu.vv v24, v8, v16")                                            \
    X(vt, "vmsltu.vx v24, v8, %[s]")                                           \
    X(vt, "vmslt.vv v24, v8, v16")                                             \
    X(vt, "vmslt.vx v24, v8, %[s]")                                            \
    X(vt, "vmsleu.vv v24, v8, v16")                                            \
    X(vt, "vmsleu.vx v24, v8, %[s]")                                           \
    X(vt, "vmsleu.vi v24, v8, -16")                                            \
    X(vt, "vmsle.vv v24, v8, v16")                                             \
    X(vt, "vmsle.vx v24, v8, %[s]")                                            \
    X(vt, "vmsle.vi v24, v8, 15")                                              \
    X(vt, "vmsgtu.vx v24, v8, %[s]")                                           \
    X(vt, "vmsgtu.vi v24, v8, 5")                                              \
    X(vt, "vmsgt.vx v24, v8, %[s]")                                            \
    X(vt, "vmsgt.vi v24, v8, -2")                                              \
    X(vt, "vmseq.vv v24, v8, v16, v0.t")                                       \
    X(vt, "vmsne.vx v24, v8, %[s], v0.t")                                      \
    X(vt, "vmsltu.vv v24, v8, v16, v0.t")                                      \
    X(vt, "vmslt.vx v24, v8, %[s], v0.t")                                      \
    X(vt, "vmsleu.vi v24, v8, 7, v0.t")                                        \
    X(vt, "vmsle.vv v24, v8, v16, v0.t")                                       \
    X(vt, "vmsgtu.vx v24, v8, %[s], v0.t")                                     \
    X(vt, "vmsgt.vi v24, v8, -9, v0.t")                                        \
    X(vt, "vmslt.vv v0, v8, v16, v0.t")                                        \
    X(vt, "vmsgtu.vx v0, v8, %[s], v0.t")                                      \
    X(vt, "vmseq.vv v0, v8, v16")                                              \
    X(vt, "vmsle.vx v8, v8, %[s]")                                             \
    X(vt, "vmsltu.vv v8, v8, v16, v0.t")                                       \
    X(vt, "vmsne.vv v16, v8, v16")                                             \
    X(vt, "vmseq.vv v9, v8, v16")
#define NOPS 35u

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

FN(op_e8mf2, "e8, mf2, tu, mu")
FN(op_e8m1, "e8, m1, tu, mu")
FN(op_e8m2, "e8, m2, tu, mu")
FN(op_e8m4, "e8, m4, tu, mu")
FN(op_e8m8, "e8, m8, tu, mu")
FN(op_e16m1, "e16, m1, tu, mu")
FN(op_e16m2, "e16, m2, tu, mu")
FN(op_e16m8, "e16, m8, tu, mu")
FN(op_e32m1, "e32, m1, tu, mu")
FN(op_e32m2, "e32, m2, tu, mu")
FN(op_e32m8, "e32, m8, tu, mu")

static const struct {
    void (*fn)(unsigned, size_t, uint32_t);
    const char *name;
    uint32_t lanes;
    uint32_t width; /* bytes an element */
} k_fns[] = {
    {op_e8mf2, "e8mf2", 8u, 1u},   {op_e8m1, "e8m1", 16u, 1u},
    {op_e8m2, "e8m2", 32u, 1u},    {op_e8m4, "e8m4", 64u, 1u},
    {op_e8m8, "e8m8", 128u, 1u},   {op_e16m1, "e16m1", 8u, 2u},
    {op_e16m2, "e16m2", 16u, 2u},  {op_e16m8, "e16m8", 64u, 2u},
    {op_e32m1, "e32m1", 4u, 4u},   {op_e32m2, "e32m2", 8u, 4u},
    {op_e32m8, "e32m8", 32u, 4u},
};

static const uint32_t k_sc[] = {0u,      1u,          0xFFFFFFFFu, 0x80u,
                                0x8000u, 0x80000000u, 0x7Fu,       0x7FFFu,
                                0xFEu,   0x7FFFFFFFu};

/* Words either side of the sign bit at each width. */
static const uint32_t k_edges[] = {0x7F7F7F7Fu, 0x80808080u, 0x7FFF8000u,
                                   0x80007FFFu, 0x7FFFFFFFu, 0x80000000u,
                                   0xFFFFFFFFu, 0x00000000u};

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

int main(void)
{
    uint32_t sum = 0u;

    __asm__ volatile("csrw mtvec, %0" : : "r"(on_trap));
    __asm__ volatile("csrs mstatus, %0" : : "r"(0x200u)); /* VS on */
    for (uint32_t i = 0; i < 16u; i++) {
        g_d0[i] = (uint8_t)(0xA5u ^ (i * 29u));
    }
    puts_("VECCMP-START\n");
    for (uint32_t f = 0; f < sizeof(k_fns) / sizeof(k_fns[0]); f++) {
        const uint32_t n = k_fns[f].lanes;
        const uint32_t w = k_fns[f].width;
        const size_t avls[6] = {0u, 1u, n / 2u + 1u, n - 1u, n, n + 3u};
        uint32_t line = 0u; /* this group's alone: a line says which */

        for (unsigned op = 0; op < NOPS; op++) {
            for (uint32_t j = 0; j < 6u; j++) {
                /* v8: random words, a quarter of them at the sign edges */
                for (uint32_t i = 0; i < 128u; i += 4u) {
                    const uint32_t r = rnd();

                    put_word(g_a + i, ((r & 3u) == 0u)
                                          ? k_edges[(r >> 2) % (sizeof(k_edges) / 4u)]
                                          : rnd());
                }
                /* v16: v8 word by word -- equal, one more, one less -- or random */
                for (uint32_t i = 0; i < 128u; i += 4u) {
                    const uint32_t r = rnd() & 3u;
                    const uint32_t a = word(g_a + i);

                    put_word(g_b + i, (r == 0u) ? a : (r == 1u) ? a + 1u
                                                    : (r == 2u) ? a - 1u
                                                                : rnd());
                }
                for (uint32_t i = 0; i < 16u; i++) {
                    g_m[i] = (uint8_t)rnd();
                }
                /* the scalar: an element of v8, junk above it, or an edge */
                uint32_t sc;

                if ((rnd() & 1u) != 0u) {
                    const uint32_t e = rnd() % n;
                    const uint32_t v = (w == 4u) ? word(g_a + 4u * e)
                                       : (w == 2u)
                                           ? (uint32_t)g_a[2u * e] |
                                                 ((uint32_t)g_a[2u * e + 1u] << 8)
                                           : g_a[e];

                    sc = (w == 4u) ? v : v | (rnd() << (8u * w));
                } else {
                    sc = k_sc[rnd() % (sizeof(k_sc) / sizeof(k_sc[0]))];
                }
                for (uint32_t k = 0; k < REPS; k++) {
                    k_fns[f].fn(op, avls[j], sc);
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
    puts_("VECCMP-END\nsum ");
    puthex(sum);
    puts_("\n");
    return 0;
}
