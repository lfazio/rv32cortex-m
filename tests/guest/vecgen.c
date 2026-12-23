/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vecgen.c - the vector operations a compiler reaches for and an
 * assembler's test never enumerates: the extensions, widening and
 * high-half arithmetic, the narrowing shifts, slides, gathers,
 * vcompress, vmsbf and its siblings, whole-register moves, element 0 in
 * and out, and in single precision the minimum, maximum, sign and
 * conversion operations and the reductions -- each at every SEW and LMUL
 * from 1/4 to 8, plain and masked, with registers drawn so that groups
 * meet, in the ways the specification permits and the ways it reserves.
 *
 * It writes the instruction words itself: a case is a function of three
 * instructions -- vsetvli, the operation, ret -- built in RAM and called
 * between a load of all 32 registers and a store of them. So the
 * translator knows vtype at the operation, a case costs no code, and a
 * reserved form can be asked for, which the assembler would refuse: it
 * traps, the handler steps over it and counts it, and whether it did is
 * part of what is compared.
 *
 * One line an operation: funct3, funct6, the field that extends it, a
 * checksum of every case's registers, scalar result and fflags, and how
 * many of its cases were refused. The same interpreted, translated on
 * the host, and on each board. Each case runs REPS times: a board whose
 * code buffer has compacted translates at the eighth entry.
 */

#include <stddef.h>
#include <stdint.h>

#define UART_THR (*(volatile uint8_t *)0x10000000u)
#define REPS 10u
#ifndef VECGEN_CASES
#define VECGEN_CASES 24u
#endif

#define csr_read(name)                                                         \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("csrr %0, " name : "=r"(v_));                         \
        v_;                                                                    \
    })
#define csr_write(name, v) __asm__ volatile("csrw " name ", %0" : : "r"(v))

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static void puthex(uint32_t v, int digits)
{
    for (int i = 4 * digits - 4; i >= 0; i -= 4) {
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

static uint32_t g_stub[4] __attribute__((aligned(16)));
static volatile uint32_t g_refused;

/* A reserved form in the stub is an answer; anything else is the end. */
static __attribute__((interrupt("machine"), aligned(4))) void on_trap(void)
{
    const uint32_t cause = csr_read("mcause");
    const uint32_t epc = csr_read("mepc");

    if (cause == 2u && epc == (uint32_t)(uintptr_t)&g_stub[1]) {
        g_refused++;
        csr_write("mepc", epc + 4u);
        return;
    }
    puts_("VECGEN-TRAP mcause ");
    puthex(cause, 8);
    puts_(" mepc ");
    puthex(epc, 8);
    puts_("\n");
    exit_(1);
}

typedef uint32_t __attribute__((may_alias)) word_t;

static uint8_t g_in[512] __attribute__((aligned(16)));
static uint8_t g_out[512] __attribute__((aligned(16)));

static uint32_t g_seed = 0x6A09E667u;

static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

static uint32_t mix(uint32_t h, uint32_t v)
{
    return ((h << 5 | h >> 27) ^ v) * 0x01000193u;
}

/* funct3, funct6, and the fields that are part of the operation: 0xFF free */
typedef struct {
    uint8_t f3, f6, r1, vs2;
} op_t;

#define ANY 0xFFu
#define IVV 0u
#define FVV 1u
#define MVV 2u
#define IVI 3u
#define IVX 4u
#define FVF 5u
#define MVX 6u

static const op_t k_ops[] = {
    {IVV, 0x0C, ANY, ANY}, {IVX, 0x0C, ANY, ANY}, {IVI, 0x0C, ANY, ANY}, /* vrgather */
    {IVV, 0x0E, ANY, ANY},                       /* vrgatherei16 */
    {IVX, 0x0E, ANY, ANY}, {IVI, 0x0E, ANY, ANY}, /* vslideup */
    {IVX, 0x0F, ANY, ANY}, {IVI, 0x0F, ANY, ANY}, /* vslidedown */
    {MVX, 0x0E, ANY, ANY}, {MVX, 0x0F, ANY, ANY}, /* vslide1up, vslide1down */
    {MVV, 0x17, ANY, ANY},                       /* vcompress */
    {MVV, 0x14, 1, ANY},   {MVV, 0x14, 2, ANY},   {MVV, 0x14, 3, ANY}, /* vmsbf.. */
    {IVI, 0x27, 0, ANY},   {IVI, 0x27, 1, ANY},   {IVI, 0x27, 3, ANY}, /* vmv<n>r */
    {IVI, 0x27, 7, ANY},   {IVI, 0x27, 2, ANY},
    {MVV, 0x10, 0, ANY},   {MVX, 0x10, ANY, 0},   /* vmv.x.s, vmv.s.x */
    {MVV, 0x12, 2, ANY},   {MVV, 0x12, 4, ANY},   {MVV, 0x12, 5, ANY}, /* extensions */
    {MVV, 0x12, 6, ANY},   {MVV, 0x12, 7, ANY},
    {IVV, 0x2C, ANY, ANY}, {IVX, 0x2C, ANY, ANY}, {IVI, 0x2C, ANY, ANY}, /* vnsrl */
    {IVV, 0x2D, ANY, ANY}, {IVX, 0x2D, ANY, ANY}, {IVI, 0x2D, ANY, ANY}, /* vnsra */
    {MVV, 0x24, ANY, ANY}, {MVV, 0x26, ANY, ANY}, {MVV, 0x27, ANY, ANY}, /* vmulh */
    {MVX, 0x24, ANY, ANY}, {MVX, 0x26, ANY, ANY}, {MVX, 0x27, ANY, ANY},
    {MVV, 0x30, ANY, ANY}, {MVV, 0x31, ANY, ANY}, {MVV, 0x32, ANY, ANY}, /* widening */
    {MVV, 0x33, ANY, ANY}, {MVV, 0x34, ANY, ANY}, {MVV, 0x35, ANY, ANY},
    {MVV, 0x36, ANY, ANY}, {MVV, 0x37, ANY, ANY}, {MVV, 0x38, ANY, ANY},
    {MVV, 0x39, ANY, ANY}, {MVV, 0x3A, ANY, ANY}, {MVV, 0x3B, ANY, ANY},
    {MVV, 0x3C, ANY, ANY}, {MVV, 0x3D, ANY, ANY}, {MVV, 0x3E, ANY, ANY},
    {MVV, 0x3F, ANY, ANY},
    {MVX, 0x30, ANY, ANY}, {MVX, 0x31, ANY, ANY}, {MVX, 0x32, ANY, ANY},
    {MVX, 0x33, ANY, ANY}, {MVX, 0x34, ANY, ANY}, {MVX, 0x35, ANY, ANY},
    {MVX, 0x36, ANY, ANY}, {MVX, 0x37, ANY, ANY}, {MVX, 0x38, ANY, ANY},
    {MVX, 0x3A, ANY, ANY}, {MVX, 0x3B, ANY, ANY}, {MVX, 0x3C, ANY, ANY},
    {MVX, 0x3D, ANY, ANY}, {MVX, 0x3E, ANY, ANY}, {MVX, 0x3F, ANY, ANY},
#if defined(__riscv_zve32f)
    {FVV, 0x04, ANY, ANY}, {FVV, 0x06, ANY, ANY}, /* vfmin, vfmax */
    {FVF, 0x04, ANY, ANY}, {FVF, 0x06, ANY, ANY},
    {FVV, 0x08, ANY, ANY}, {FVV, 0x09, ANY, ANY}, {FVV, 0x0A, ANY, ANY}, /* vfsgnj */
    {FVF, 0x08, ANY, ANY}, {FVF, 0x09, ANY, ANY}, {FVF, 0x0A, ANY, ANY},
    {FVV, 0x01, ANY, ANY}, {FVV, 0x03, ANY, ANY}, /* vfredusum, vfredosum */
    {FVV, 0x05, ANY, ANY}, {FVV, 0x07, ANY, ANY}, /* vfredmin, vfredmax */
    {FVV, 0x10, 0, ANY},   {FVF, 0x10, ANY, 0},   /* vfmv.f.s, vfmv.s.f */
    {FVV, 0x12, 0, ANY},   {FVV, 0x12, 1, ANY},   {FVV, 0x12, 2, ANY}, /* vfcvt */
    {FVV, 0x12, 3, ANY},   {FVV, 0x12, 6, ANY},   {FVV, 0x12, 7, ANY},
    {FVV, 0x12, 10, ANY},  {FVV, 0x12, 11, ANY}, /* vfwcvt.f.x(u) */
    {FVF, 0x0E, ANY, ANY}, {FVF, 0x0F, ANY, ANY}, /* vfslide1 */
    {FVF, 0x17, ANY, ANY}, {FVF, 0x17, ANY, 0},   /* vfmerge, vfmv.v.f */
#endif
};

#define NOPS (sizeof(k_ops) / sizeof(k_ops[0]))

#if defined(__riscv_zve32f)
/* NaNs of both kinds, zeros of both signs, ties and the integers' ends. */
static const uint32_t k_fl[24] = {
    0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7FC00000u, 0x7F800001u,
    0xFFC00001u, 0xFF800001u, 0x7F800000u, 0xFF800000u, 0x3F000000u, 0x3FC00000u,
    0xC0200000u, 0x4F000000u, 0xCF000000u, 0x4F7FFFFFu, 0x4F800000u, 0x4EFFFFFFu,
    0xCF000001u, 0x00000001u, 0x80000001u, 0x7F7FFFFFu, 0x4B7FFFFFu, 0xBEFFFFFFu,
};
#endif

/* All 32 registers in, the stub, all 32 out, and x12 and f12. */
static __attribute__((noinline)) void call_stub(uint32_t vl, uint32_t x, uint32_t f,
                                                uint32_t *xr, uint32_t *fr)
{
    register uint32_t a0 __asm__("a0") = vl;
    register uint32_t a1 __asm__("a1") = x;
    register uint32_t a2 __asm__("a2") = 0x5A5A5A5Au;
    register uint32_t a3 __asm__("a3") = f;

    __asm__ volatile(
#if defined(__riscv_zve32f)
        "fmv.w.x fa1, a3\n"
        "fmv.w.x fa2, a2\n"
#endif
        "mv t0, %[in]\n"
        "vl8re8.v v0, (t0)\naddi t0, t0, 128\n"
        "vl8re8.v v8, (t0)\naddi t0, t0, 128\n"
        "vl8re8.v v16, (t0)\naddi t0, t0, 128\n"
        "vl8re8.v v24, (t0)\n"
        "jalr ra, %[stub]\n"
        "mv t0, %[out]\n"
        "vs8r.v v0, (t0)\naddi t0, t0, 128\n"
        "vs8r.v v8, (t0)\naddi t0, t0, 128\n"
        "vs8r.v v16, (t0)\naddi t0, t0, 128\n"
        "vs8r.v v24, (t0)\n"
#if defined(__riscv_zve32f)
        "fmv.x.w a3, fa2\n"
#endif
        : "+r"(a2), "+r"(a3)
        : [in] "r"(g_in), [out] "r"(g_out), [stub] "r"(g_stub), "r"(a0), "r"(a1)
        : "t0", "ra", "memory"
#if defined(__riscv_zve32f)
          , "fa1", "fa2"
#endif
    );
    *xr = a2;
    *fr = a3;
}

/* A register number: aligned for the group most times, any at others. */
static uint32_t reg(uint32_t align)
{
    const uint32_t r = rnd();

    return ((r >> 8) % 8u == 0u) ? r & 31u : r & 31u & ~(align - 1u);
}

static uint32_t one_case(const op_t *op, uint32_t line, uint32_t j)
{
    const uint32_t fp = op->f3 == FVV || op->f3 == FVF;
    /* SEW and LMUL: SEW / LMUL at most 32; the FP ones' mostly e32 */
    uint32_t sew = fp ? ((op->r1 == 10u || op->r1 == 11u) ? 1u : 2u) : j % 3u;
    int32_t lg = (int32_t)(rnd() % 6u) - 2;

    if (fp && rnd() % 16u == 0u) {
        sew = rnd() % 3u;
    }
    if (lg < (int32_t)sew - 2) {
        lg = (int32_t)sew - 2;
    }
    const uint32_t vlmax = (lg >= 0) ? (16u << lg) >> sew : (16u >> -lg) >> sew;
    const uint32_t vtype = ((uint32_t)lg & 7u) | (sew << 3) | 0xC0u; /* ta, ma */
    const uint32_t grp = (lg > 0) ? 1u << lg : 1u;
    const uint32_t align = (rnd() & 1u) ? grp : (grp < 8u) ? 2u * grp : 8u;
    /* the forms that have no masked one: asked for it one time in eight */
    const uint32_t plain = (op->f3 == MVV && op->f6 == 0x17u) ||
                           (op->f3 == IVI && op->f6 == 0x27u) || op->f6 == 0x10u;
    const uint32_t vm = plain ? (rnd() % 8u != 0u) : rnd() & 1u;
    const uint32_t vd = reg(align), vs2 = (op->vs2 == ANY) ? reg(align) : op->vs2;
    const uint32_t r1 = (op->r1 != ANY)                         ? op->r1
                        : (op->f3 == IVX || op->f3 == MVX || op->f3 == FVF) ? 11u
                        : (op->f3 == IVI)                       ? rnd() % 32u
                                                                : reg(align);
    const uint32_t avls[4] = {vlmax, rnd() % (vlmax + 1u), vlmax, vlmax + 1u};
    const uint32_t vl = avls[rnd() % 4u];
    /* a scalar near a slide's edges, or any */
    const uint32_t xs[4] = {rnd(), rnd() % (vlmax + 2u), rnd() % 4u, 0u - rnd() % 3u};
    const uint32_t x = xs[rnd() % 4u];
    uint32_t f = rnd(), xr = 0u, fr = 0u;
    word_t *const in = (word_t *)(void *)g_in;
    /* vmv.x.s and vfmv.f.s write x12 and f12; the rest a vector group */
    const uint32_t rd = ((op->f3 == MVV || op->f3 == FVV) && op->f6 == 0x10u) ? 12u : vd;

    for (uint32_t i = 0; i < 128u; i++) {
        in[i] = rnd();
#if defined(__riscv_zve32f)
        if (fp && (in[i] >> 28) < 12u) {
            in[i] = k_fl[(in[i] >> 8) % 24u];
        }
#endif
    }
#if defined(__riscv_zve32f)
    f = (fp && f % 4u != 0u) ? k_fl[(f >> 8) % 24u] : f;
#endif
    /* v0: all, none, or as it came; a scanned mask with one bit in it */
    if (j % 4u < 2u) {
        for (uint32_t i = 0; i < 4u; i++) {
            in[i] = (j % 4u == 0u) ? 0xFFFFFFFFu : (i == 0u) ? 0u : in[i];
        }
    }
    if (op->f3 == MVV && (op->f6 == 0x14u || op->f6 == 0x17u) && (j & 4u) != 0u) {
        const uint32_t m = (op->f6 == 0x14u) ? vs2 : r1;

        for (uint32_t i = 0; i < 4u; i++) {
            in[4u * m + i] = 0u;
        }
        in[4u * m + rnd() % 4u] = 1u << (rnd() % 32u);
    }
    /* a gather's indices in range, or just past it */
    if (op->f3 == IVV && (op->f6 == 0x0Cu || op->f6 == 0x0Eu) && (j & 3u) != 3u) {
        const uint32_t w = (op->f6 == 0x0Eu) ? 1u : sew;

        for (uint32_t i = 0; i < vlmax; i++) {
            const uint32_t at = 16u * r1 + (i << w);
            const uint32_t k = rnd() % (vlmax + 2u);

            for (uint32_t b = 0; b < (1u << w) && at + b < sizeof(g_in); b++) {
                g_in[at + b] = (uint8_t)(k >> (8u * b));
            }
        }
    }
    g_stub[0] = (vtype << 20) | (10u << 15) | (7u << 12) | 0x57u; /* vsetvli x0, a0 */
    g_stub[1] = ((uint32_t)op->f6 << 26) | (vm << 25) | (vs2 << 20) | (r1 << 15) |
                ((uint32_t)op->f3 << 12) | (rd << 7) | 0x57u;
    g_stub[2] = 0x00008067u; /* ret */
    __asm__ volatile("fence.i" : : : "memory");
#if defined(__riscv_zve32f)
    /* round to nearest mostly, as C runs; the helper has the others */
    csr_write("frm", (rnd() % 4u == 0u) ? rnd() % 5u : 0u);
    csr_write("fflags", 0u);
#endif
    for (uint32_t k = 0; k < REPS; k++) {
        call_stub(vl, x, f, &xr, &fr);
    }
#if defined(__riscv_zve32f)
    line = mix(line, csr_read("fflags"));
    csr_write("frm", 0u);
#endif
    for (uint32_t i = 0; i < 128u; i++) {
        line = mix(line, ((const word_t *)(const void *)g_out)[i]);
    }
    return mix(mix(line, xr), fr);
}

int main(void)
{
    uint32_t sum = 0u, refused = 0u;

    csr_write("mtvec", (uint32_t)(uintptr_t)on_trap);
    __asm__ volatile("csrs mstatus, %0" : : "r"((1u << 9) | (1u << 13)));
    for (uint32_t i = 0; i < NOPS; i++) {
        uint32_t line = 0u;

        g_refused = 0u;
        for (uint32_t j = 0; j < VECGEN_CASES; j++) {
            line = one_case(&k_ops[i], line, j);
        }
        puts_("g ");
        puthex(k_ops[i].f3, 1);
        puts_(" ");
        puthex(k_ops[i].f6, 2);
        puts_(" ");
        puthex(k_ops[i].r1, 2);
        puts_(" ");
        puthex(line, 8);
        puts_(" ");
        puthex(g_refused / REPS, 2);
        puts_("\n");
        sum = mix(sum, line);
        refused += g_refused / REPS;
    }
    puts_("VECGEN-END\nsum ");
    puthex(sum, 8);
    puts_(" refused ");
    puthex(refused, 4);
    puts_("\n");
    return 0;
}
