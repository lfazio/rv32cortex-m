/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vecall.c - every encoding of the vector unit's, the reserved ones too,
 * against Spike.
 *
 * vecgen.c asks for the operations a compiler reaches for, from a list;
 * this asks for all there is to ask. OP-V is walked by funct3 and funct6,
 * 448 of them, and by vs1 where that is part of the operation, and the
 * loads and stores by width, addressing mode, segment fields and mew.
 * Each at every SEW and LMUL ELEN allows, plain and masked, with registers
 * drawn so that groups meet in the ways permitted and in those reserved,
 * and with operands from the corners of what the element is: a whole of
 * SEW, a single or a double. What is refused traps, and is counted; an
 * access that a build without misaligned ones refuses at some element
 * leaves its vstart and address in the sum.
 *
 * A case is vecgen's: vsetvli, the instruction and ret in RAM, called
 * between a load of the 32 registers and a store of them. One line an
 * encoding: a checksum of every case's registers, scalar results, vl,
 * fflags, vxsat, and for a store the memory; and how many were refused.
 * The floating-point ones have four times the cases.
 *
 * -DVECALL_SHOW=n prints the cases of line n one by one, for finding
 * which of them differs. A board whose code buffer has compacted
 * translates at the eighth entry: -DVECALL_REPS=10 there.
 */

#include <stdbool.h>
#include <stdint.h>

#define UART_THR (*(volatile uint8_t *)0x10000000u)
#ifndef VECALL_REPS
#define VECALL_REPS 1u
#endif
#ifndef VECALL_CASES
#define VECALL_CASES 16u
#endif
#ifndef VECALL_SHOW
#define VECALL_SHOW 0xFFFFFFFFu
#endif

#if defined(__riscv_v_elen) && __riscv_v_elen == 64
#define SEWS 4u /* 8 to 64 bits */
#else
#define SEWS 3u
#endif
#define ELEN_LG (SEWS - 1u) /* log2 of ELEN's bytes */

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
static volatile uint32_t g_refused, g_at;

/*
 * A reserved form in the stub is an answer, and so is an element whose
 * address is misaligned; anything else is the end.
 */
static __attribute__((interrupt("machine"), aligned(4))) void on_trap(void)
{
    const uint32_t cause = csr_read("mcause");
    const uint32_t epc = csr_read("mepc");

    if ((cause == 2u || cause == 4u || cause == 6u) &&
        epc == (uint32_t)(uintptr_t)&g_stub[1]) {
        g_refused++;
        if (cause != 2u) {
            g_at = cause ^ (csr_read("vstart") << 8) ^ (csr_read("mtval") << 4);
            csr_write("vstart", 0u);
        }
        csr_write("mepc", epc + 4u);
        return;
    }
    puts_("VECALL-TRAP mcause ");
    puthex(cause, 8);
    puts_(" mepc ");
    puthex(epc, 8);
    puts_(" mtval ");
    puthex(csr_read("mtval"), 8);
    puts_("\n");
    exit_(1);
}

typedef uint32_t __attribute__((may_alias)) word_t;

/* What an access may reach: strides and indices are kept inside it. */
#define MEM_HALF 2560u
static uint8_t g_mem[2u * MEM_HALF] __attribute__((aligned(16)));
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

static uint32_t mix_all(uint32_t h, const void *p, uint32_t bytes)
{
    const word_t *const w = (const word_t *)p;

    for (uint32_t i = 0; i < bytes / 4u; i++) {
        h = mix(h, w[i]);
    }
    return h;
}

#define IVV 0u
#define FVV 1u
#define MVV 2u
#define IVI 3u
#define IVX 4u
#define FVF 5u
#define MVX 6u

/* NaNs of both kinds, zeros of both signs, ties and the integers' ends. */
static const uint32_t k_fl[24] = {
    0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7FC00000u, 0x7F800001u,
    0xFFC00001u, 0xFF800001u, 0x7F800000u, 0xFF800000u, 0x3F000000u, 0x3FC00000u,
    0xC0200000u, 0x4F000000u, 0xCF000000u, 0x5F000000u, 0x5F800000u, 0xDF000000u,
    0xCF000001u, 0x00000001u, 0x80000001u, 0x7F7FFFFFu, 0x007FFFFFu, 0xBEFFFFFFu,
};
/* The doubles' the same, high word first; six at a single's ends: its
 * largest, half a step past it, its smallest normal and subnormal; and
 * what a reciprocal overflows from and is subnormal for. */
#define NDB 40u
static const uint32_t k_db[NDB][2] = {
    {0x00000000u, 0u}, {0x80000000u, 0u}, {0x3FF00000u, 0u}, {0xBFF00000u, 0u},
    {0x7FF80000u, 0u}, {0x7FF00000u, 1u}, {0xFFF80000u, 1u}, {0xFFF00000u, 1u},
    {0x7FF00000u, 0u}, {0xFFF00000u, 0u}, {0x3FE00000u, 0u}, {0x3FF80000u, 0u},
    {0xC0040000u, 0u}, {0x41E00000u, 0u}, {0xC1E00000u, 0u}, {0xC1E00000u, 0x00100000u},
    {0x41EFFFFFu, 0xFFE00000u}, {0x43E00000u, 0u}, {0xC3E00000u, 0u}, {0x43F00000u, 0u},
    {0x43EFFFFFu, 0xFFFFFFFFu}, {0x00000000u, 1u}, {0x80000000u, 1u}, {0x000FFFFFu, 0xFFFFFFFFu},
    {0x7FEFFFFFu, 0xFFFFFFFFu}, {0x3FF00000u, 1u}, {0x47EFFFFFu, 0xE0000000u},
    {0x47EFFFFFu, 0xF0000000u}, {0x38100000u, 0u}, {0x380FFFFFu, 0xF0000000u},
    {0x36A00000u, 0u}, {0x36800000u, 0u},
    {0x00080000u, 0u}, {0x80040000u, 0u}, {0x0003FFFFu, 0xFFFFFFFFu}, {0x80020000u, 0u},
    {0x7FD00000u, 0u}, {0xFFE00000u, 0u}, {0x7FC80000u, 0u}, {0x00100000u, 0u},
};

/* All 32 registers in, the stub, all 32 out, and x12 and f12. */
static __attribute__((noinline)) void call_stub(uint32_t vl, uint32_t x, uint32_t x2,
                                                const uint32_t *f, uint32_t *xr,
                                                uint32_t *fr)
{
    register uint32_t a0 __asm__("a0") = vl;
    register uint32_t a1 __asm__("a1") = x;
    register uint32_t a2 __asm__("a2") = 0x5A5A5A5Au;
    register uint32_t a3 __asm__("a3") = x2;

    __asm__ volatile(
#if defined(__riscv_flen) && __riscv_flen == 64
        "fld fa1, (%[f])\n"
        "fld fa2, 8(%[f])\n"
#elif defined(__riscv_flen)
        "flw fa1, (%[f])\n"
        "flw fa2, 8(%[f])\n"
#endif
        "mv t0, %[in]\n"
        "vl8re32.v v0, (t0)\naddi t0, t0, 128\n"
        "vl8re32.v v8, (t0)\naddi t0, t0, 128\n"
        "vl8re32.v v16, (t0)\naddi t0, t0, 128\n"
        "vl8re32.v v24, (t0)\n"
        "jalr ra, %[stub]\n"
        "mv t0, %[out]\n"
        "vs8r.v v0, (t0)\naddi t0, t0, 128\n"
        "vs8r.v v8, (t0)\naddi t0, t0, 128\n"
        "vs8r.v v16, (t0)\naddi t0, t0, 128\n"
        "vs8r.v v24, (t0)\n"
#if defined(__riscv_flen) && __riscv_flen == 64
        "fsd fa2, (%[fr])\n"
#elif defined(__riscv_flen)
        "fsw fa2, (%[fr])\n"
#endif
        : "+r"(a2)
        : [in] "r"(g_in), [out] "r"(g_out), [stub] "r"(g_stub), "r"(a0), "r"(a1),
          "r"(a3), [f] "r"(f), [fr] "r"(fr)
        : "t0", "ra", "memory"
#if defined(__riscv_flen)
          , "fa1", "fa2"
#endif
    );
    *xr = a2;
}

/* A register number: aligned for the group most times, any at others. */
static uint32_t reg(uint32_t align)
{
    const uint32_t r = rnd();

    return ((r >> 8) % 8u == 0u) ? r & 31u : r & 31u & ~(align - 1u);
}

typedef struct {
    uint32_t sew, vlmax, vtype, grp, vl, align;
    int32_t lg;
} shape_t;

/* A vtype this ELEN holds, and a vl under it or one past. */
static shape_t shape(uint32_t sew)
{
    shape_t s;

    s.sew = sew;
    s.lg = (int32_t)(rnd() % 7u) - 3;
    if (s.lg < (int32_t)sew - (int32_t)ELEN_LG) {
        s.lg = (int32_t)sew - (int32_t)ELEN_LG;
    }
    s.vlmax = (s.lg >= 0) ? (16u << s.lg) >> sew : (16u >> -s.lg) >> sew;
    s.vtype = ((uint32_t)s.lg & 7u) | (sew << 3) | 0xC0u; /* ta, ma */
    s.grp = (s.lg > 0) ? 1u << s.lg : 1u;
    s.align = (rnd() & 1u) ? s.grp : (s.grp < 8u) ? 2u * s.grp : 8u;
    s.vl = (rnd() % 3u == 0u) ? rnd() % (s.vlmax + 1u) : s.vlmax + (rnd() & 1u);
    return s;
}

/* The registers' contents: noise, and corners as wide as `what` asks. */
static void fill(uint32_t what)
{
    word_t *const in = (word_t *)(void *)g_in;

    for (uint32_t i = 0; i < 128u; i += 2u) {
        const uint32_t r = rnd();
        const uint32_t k = (r >> 8) % 32u;

        in[i] = rnd();
        in[i + 1u] = rnd();
        if (what == 0u || (r & 7u) == 0u) {
            continue;
        }
        if (what == 1u) { /* integers: 0, 1, -1 and the ends of each width */
            static const uint32_t k_i[8] = {0u,          1u,          0xFFFFFFFFu,
                                            0x80000000u, 0x7FFFFFFFu, 0x80808080u,
                                            0x7F7F7F7Fu, 0x80008000u};

            if ((r & 0x10u) != 0u) {
                in[i] = k_i[k & 7u];
                in[i + 1u] = ((r & 0x20u) != 0u) ? k_i[(r >> 13) & 7u] : in[i];
                if ((r & 0xC0u) == 0u) { /* the ends of 64 bits */
                    in[i] = 0u - ((r >> 16) & 1u);
                    in[i + 1u] = 0x80000000u - ((r >> 16) & 1u);
                }
            }
        } else if (what == 2u || (r & 0x70u) == 0u) { /* singles */
            in[i] = k_fl[k % 24u];
            in[i + 1u] = k_fl[(r >> 16) % 24u];
            if ((r >> 24) % 4u == 0u) { /* that exponent, any fraction */
                in[i] ^= rnd() & 0x7FFFFFu;
            }
        } else {
            const uint32_t d = (r >> 8) % NDB;

            in[i] = k_db[d][1];
            in[i + 1u] = k_db[d][0];
            if ((r >> 24) % 4u == 0u) {
                in[i] ^= rnd();
                in[i + 1u] ^= rnd() & 0xFFFFFu;
            }
        }
    }
    /* v0: all, none, or as it came */
    const uint32_t m = rnd() % 4u;

    for (uint32_t i = 0; m < 2u && i < 4u; i++) {
        in[i] = (m == 0u) ? 0xFFFFFFFFu : 0u;
    }
}

static void show(uint32_t j, const shape_t *s, uint32_t line)
{
    puts_("  case ");
    puthex(j, 3);
    puts_(" insn ");
    puthex(g_stub[1], 8);
    puts_(" vtype ");
    puthex(s->vtype, 2);
    puts_(" vl ");
    puthex(s->vl, 2);
    puts_(" -> ");
    puthex(line, 8);
    puts_((g_refused != 0u) ? " refused\n" : "\n");
}

/* Run the word in the stub under `s`, and add what it left to `line`. */
static uint32_t run(uint32_t line, uint32_t word, const shape_t *s, uint32_t x,
                    uint32_t x2, const uint32_t *f, bool store)
{
    uint32_t xr = 0u;
    uint32_t fr[2] __attribute__((aligned(8))) = {0u, 0u};

    g_stub[0] = (s->vtype << 20) | (10u << 15) | (7u << 12) | 0x57u; /* vsetvli x0, a0 */
    g_stub[1] = word;
    g_stub[2] = 0x00008067u; /* ret */
    __asm__ volatile("fence.i" : : : "memory");
#if defined(__riscv_flen)
    csr_write("fflags", 0u);
#endif
    csr_write("vxsat", 0u);
    g_at = 0u;
    for (uint32_t k = 0; k < VECALL_REPS; k++) {
        call_stub(s->vl, x, x2, f, &xr, fr);
    }
#if defined(__riscv_flen)
    line = mix(line, csr_read("fflags"));
#endif
    line = mix(line, csr_read("vxsat"));
    line = mix(line, csr_read("vl"));
    line = mix(line, g_at);
    line = mix_all(line, g_out, sizeof(g_out));
    if (store) {
        line = mix_all(line, g_mem, sizeof(g_mem));
    }
    return mix(mix(mix(line, xr), fr[0]), fr[1]);
}

/* OP-V's encodings: vs1 or vs2 fixed where it names the operation. */
static uint32_t one_op(uint32_t line, uint32_t f3, uint32_t f6, uint32_t ext,
                       uint32_t j)
{
    const bool fp = f3 == FVV || f3 == FVF;
    /* FP has SEW 32 and up, but for two conversions at 16 */
    const uint32_t sew = !fp                  ? j % SEWS
                         : (rnd() % 8u == 0u) ? rnd() % SEWS
                                              : 2u + rnd() % (SEWS - 2u) -
                                                    ((f6 == 0x12u && (j & 1u)) ? 1u : 0u);
    const shape_t s = shape(sew);
    const bool unmasked = (f6 == 0x17u && f3 != MVV) ? (rnd() & 1u) != 0u
                          : (f6 == 0x10u || f6 == 0x17u || f6 >= 0x18u || f6 == 0x27u)
                              ? rnd() % 4u != 0u
                              : (rnd() & 1u) != 0u;
    /* vmadc's kind and the mask's have a form apiece: draw vm evenly there */
    const uint32_t vm = (f6 >= 0x10u && f6 <= 0x13u && f3 != MVV && f3 != FVV && !fp)
                            ? rnd() & 1u
                            : unmasked;
    const uint32_t vd = reg(s.align);
    uint32_t vs2 = reg(s.align);
    uint32_t r1 = ext;
    uint32_t f[4] __attribute__((aligned(8)));
    /* a scalar near a slide's edges, a corner, or any */
    const uint32_t xs[5] = {rnd(), rnd() % (s.vlmax + 2u), rnd() % 4u, 0u - rnd() % 3u,
                            0x80000000u - (rnd() & 1u)};
    const uint32_t x = xs[rnd() % 5u];
    const uint32_t k = rnd();

    if (ext > 31u) {
        r1 = (f3 == IVX || f3 == MVX || f3 == FVF) ? 11u
             : (f3 == IVI)                         ? rnd() % 32u
                                                   : reg(s.align);
    }
    /* vmv.v and vmv.s.x are vs2 0: asked for, most times */
    if (((f6 == 0x17u && f3 != MVV && vm != 0u) || (f6 == 0x10u && r1 == 11u)) &&
        rnd() % 4u != 0u) {
        vs2 = 0u;
    }
    if (f3 == IVI && f6 == 0x27u && rnd() % 4u != 0u) { /* vmv<n>r.v */
        r1 = (1u << (rnd() % 4u)) - 1u;
    }
    fill(fp ? ((sew == 3u || rnd() % 3u == 0u) ? 3u : 2u) : rnd() % 4u != 0u);
    if (f3 == MVV && (f6 == 0x14u || f6 == 0x10u || f6 == 0x17u) && (j & 4u) != 0u) {
        /* a mask with one bit in it */
        word_t *const in = (word_t *)(void *)g_in;
        const uint32_t m = (f6 == 0x17u) ? r1 : vs2;

        for (uint32_t i = 0; i < 4u; i++) {
            in[4u * m + i] = 0u;
        }
        in[4u * m + rnd() % 4u] = 1u << (rnd() % 32u);
    }
    if (f3 == IVV && (f6 == 0x0Cu || f6 == 0x0Eu) && (j & 3u) != 3u) {
        /* a gather's indices in range, or just past it */
        const uint32_t w = (f6 == 0x0Eu) ? 1u : sew;

        for (uint32_t i = 0; i < s.vlmax; i++) {
            const uint32_t at = 16u * r1 + (i << w);
            const uint32_t n = rnd() % (s.vlmax + 2u);

            for (uint32_t b = 0; b < (1u << w) && at + b < sizeof(g_in); b++) {
                g_in[at + b] = (b < 4u) ? (uint8_t)(n >> (8u * b)) : 0u;
            }
        }
    }
    /*
     * vfredusum with no element active: a NaN in vs1 may be copied, as it
     * is here, or made the canonical one with its flag, as Spike has it.
     * The specification gives the choice, so it is not asked: element 0 is.
     */
    if (f3 == FVV && f6 == 0x01u && vm == 0u) {
        ((word_t *)(void *)g_in)[0] |= 1u;
    }
    /* f11: a double's corner, a boxed single's, or a single that is not */
    if ((k & 3u) == 0u || sew == 3u) {
        f[0] = k_db[(k >> 8) % NDB][1];
        f[1] = k_db[(k >> 8) % NDB][0];
    } else {
        f[0] = k_fl[(k >> 8) % 24u];
        f[1] = ((k & 0x70u) == 0u) ? 0u : 0xFFFFFFFFu;
    }
    f[2] = 0x5A5A5A5Au;
    f[3] = 0xA5A5A5A5u;
#if defined(__riscv_flen)
    /* to nearest mostly, as C runs; now and then one there is not */
    csr_write("frm", ((k >> 16) % 4u == 0u) ? (k >> 20) % 5u
                     : ((k >> 16) % 32u == 1u) ? 5u
                                               : 0u);
#endif
    csr_write("vxrm", (k >> 24) & 3u);

    const uint32_t rd =
        ((f3 == MVV || f3 == FVV) && f6 == 0x10u) ? 12u : vd; /* x12, f12 */

    line = run(line,
               (f6 << 26) | ((uint32_t)vm << 25) | (vs2 << 20) | (r1 << 15) |
                   (f3 << 12) | (rd << 7) | 0x57u,
               &s, x, 0u, f, false);
#if defined(__riscv_flen)
    csr_write("frm", 0u);
#endif
    return line;
}

/* The loads and stores: the word's fields but registers, from `form`. */
static uint32_t one_access(uint32_t line, uint32_t form, uint32_t j)
{
    static const uint32_t k_none[4] __attribute__((aligned(8))) = {0u, 0u, 0u, 0u};
    const bool store = (form & 0x20u) != 0u; /* STORE-FP is 0x27 */
    const uint32_t width = (form >> 12) & 7u;
    const uint32_t eew = (width == 0u) ? 0u : width - 4u;
    const uint32_t mop = (form >> 26) & 3u;
    const uint32_t nf = form >> 29;
    const shape_t s = shape(j % SEWS);
    /* the registers a field takes: EMUL's, and for indexed data LMUL's */
    const int32_t emul = s.lg + (int32_t)eew - (int32_t)s.sew;
    const uint32_t ig = (emul > 0 && emul < 4) ? 1u << emul : 1u;
    const uint32_t dg = ((mop & 1u) != 0u) ? s.grp : ig;
    const uint32_t vm = rnd() & 1u;
    const uint32_t eb = 1u << (((mop & 1u) != 0u) ? s.sew : eew);
    uint32_t vd = reg(dg);
    uint32_t r2;
    uint32_t base = MEM_HALF + ((rnd() % 4u == 0u) ? rnd() % 16u : 8u * (rnd() % 8u));
    uint32_t stride = 0u;

    /* a segment's fields fit above vd, most times */
    if (nf != 0u && vd + (nf + 1u) * dg > 32u && rnd() % 8u != 0u) {
        vd = 32u - (nf + 1u) * dg;
        vd = (vd > 32u) ? 8u : vd & ~(dg - 1u);
    }
    fill(0u);
    if (mop == 0u) { /* lumop, sumop */
        static const uint8_t k_op[8] = {0u, 0u, 0u, 0u, 8u, 11u, 16u, 1u};
        const uint32_t r = rnd() % 16u;

        r2 = (r < 8u) ? k_op[r] : (r < 15u) ? 0u : rnd() % 32u;
        if (r2 == 8u && rnd() % 4u != 0u) { /* whole registers */
            vd &= ~nf;
        }
    } else if (mop == 2u) {
        static const int8_t k_n[8] = {0, 1, -1, 2, -2, 3, 1, 1};
        const int32_t n = k_n[rnd() % 8u];

        r2 = 13u;
        stride = (uint32_t)(n * (int32_t)eb * ((rnd() & 1u) ? (int32_t)nf + 1 : 1));
        if (s.vlmax * eb * (nf + 1u) * 3u > MEM_HALF - 128u) { /* keep inside */
            stride = (rnd() & 1u) ? eb : 0u - eb;
        }
    } else { /* indices: bytes from the base, some behind it at 32 bits */
        r2 = reg(ig);
        for (uint32_t i = 0; i < s.vlmax; i++) {
            const uint32_t at = 16u * r2 + (i << eew);
            uint32_t v = rnd() % ((eew == 0u) ? 256u : 1024u);

            v = (rnd() % 8u == 0u) ? v : v & ~(eb - 1u);
            v = (eew == 2u && (v & 0x100u) != 0u) ? 0u - v : v;
            for (uint32_t b = 0; b < (1u << eew) && at + b < sizeof(g_in); b++) {
                g_in[at + b] = (b < 4u) ? (uint8_t)(v >> (8u * b)) : 0u;
            }
        }
    }
    if (store) {
        for (uint32_t i = 0; i < sizeof(g_mem) / 4u; i++) {
            ((word_t *)(void *)g_mem)[i] = 0u;
        }
    }
    return run(line,
               form | ((vm != 0u || (mop == 0u && (r2 & 8u) != 0u)) ? 1u << 25 : 0u) |
                   (r2 << 20) | (11u << 15) | (vd << 7),
               &s, (uint32_t)(uintptr_t)g_mem + base, stride, k_none, store);
}

static uint32_t g_line, g_sum, g_all_refused;

static uint32_t begin(void)
{
    g_refused = 0u;
    return 0u;
}

static void end(uint32_t line, uint32_t a, uint32_t b, uint32_t c)
{
    puts_("g ");
    puthex(a, 1);
    puts_(" ");
    puthex(b, 2);
    puts_(" ");
    puthex(c, 2);
    puts_(" ");
    puthex(line, 8);
    puts_(" ");
    puthex(g_refused / VECALL_REPS, 3);
    puts_("\n");
    g_sum = mix(g_sum, line);
    g_all_refused += g_refused / VECALL_REPS;
    g_line++;
}

/*
 * One line's cases, or if it is the one to show, each on its own. Of a line
 * whose first VECALL_CASES were all refused, no more: it is no operation.
 */
#define CASES(n, expr)                                                         \
    do {                                                                       \
        for (uint32_t j = 0; j < (n); j++) {                                   \
            if (j == VECALL_CASES && g_line != VECALL_SHOW &&                  \
                g_refused == j * VECALL_REPS) {                                \
                break;                                                         \
            }                                                                  \
            if (g_line == VECALL_SHOW) {                                       \
                const shape_t none = {0u, 0u, g_stub[0] >> 20, 0u, 0u, 0u, 0}; \
                shape_t s = none;                                              \
                                                                               \
                g_refused = 0u;                                                \
                line = 0u;                                                     \
                line = (expr);                                                 \
                s.vtype = g_stub[0] >> 20;                                     \
                s.vl = csr_read("vl");                                         \
                show(j, &s, line);                                             \
            } else {                                                           \
                line = (expr);                                                 \
            }                                                                  \
        }                                                                      \
    } while (0)

int main(void)
{
    csr_write("mtvec", (uint32_t)(uintptr_t)on_trap);
    __asm__ volatile("csrs mstatus, %0" : : "r"((1u << 9) | (1u << 13)));
    for (uint32_t i = 0; i < sizeof(g_mem) / 4u; i++) {
        ((word_t *)(void *)g_mem)[i] = rnd();
    }
    for (uint32_t f3 = 0; f3 < 7u; f3++) {
#if !defined(__riscv_flen)
        if (f3 == FVV || f3 == FVF) {
            continue; /* refused, all of them: with no f register to name */
        }
#endif
        for (uint32_t f6 = 0; f6 < 64u; f6++) {
            /* where vs1 is part of the operation, each of it */
            const bool each = (f3 == MVV || f3 == FVV) &&
                              ((f6 >= 0x10u && f6 <= 0x14u) && f6 != 0x11u);

            for (uint32_t e = 0; e < (each ? 32u : 1u); e++) {
                const uint32_t ext = each ? e : 0xFFu;
                uint32_t line = begin();

                /* floating point has the corners, and five roundings */
                CASES((f3 == FVV || f3 == FVF) ? 4u * VECALL_CASES : VECALL_CASES,
                      one_op(line, f3, f6, ext, j));
                end(line, f3, f6, ext);
            }
        }
    }
    /* mew is bit 28, and refused with every width */
    for (uint32_t i = 0; i < 2u * 4u * 5u * 8u; i++) {
        const uint32_t w = i & 3u;
        const uint32_t mode = (i / 8u) % 5u; /* mop, or with mew set mop 0 */
        const uint32_t nf = i / 40u;
        const bool store = (i & 4u) != 0u;
        const uint32_t form = (nf << 29) | ((mode == 4u) ? 1u << 28 : mode << 26) |
                              (((w == 0u) ? 0u : w + 4u) << 12) |
                              (store ? 0x27u : 0x07u);
        uint32_t line = begin();

        CASES(VECALL_CASES, one_access(line, form, j));
        end(line, 7u + (store ? 1u : 0u), (mode << 4) | nf, w);
        if (store) { /* a load after it reads what was here before */
            for (uint32_t k = 0; k < sizeof(g_mem) / 4u; k++) {
                ((word_t *)(void *)g_mem)[k] = rnd();
            }
        }
    }
    puts_("VECALL-END\nsum ");
    puthex(g_sum, 8);
    puts_(" refused ");
    puthex(g_all_refused, 4);
    puts_(" lines ");
    puthex(g_line, 4);
    puts_("\n");
    return 0;
}
