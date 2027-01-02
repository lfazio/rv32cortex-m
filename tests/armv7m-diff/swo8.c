/* SPDX-License-Identifier: Apache-2.0 */
/*
 * swo8.c - what an ARMv8-M's DWT says of an access, asked of an RP2350's Cortex-M33 and
 * of an STM32N6's Cortex-M55.
 *
 * Its comparators are not the M7's that swo.c asks: what one compares, what it does of it
 * and how wide that is are fields of their own, and a pair of them is a range or a value
 * at an address (DDI0553, B14.2 and DWT_FUNCTIONn). Neither part brings an SWO out, so the
 * packets come as etm.c's do, in a formatter's frames that the program keeps and prints
 * (pin.h). swo.py makes a line of each test's, and MATCHED of each comparator after each
 * operation is printed on the console, a bit an operation and the first the highest.
 *
 * Action 1, a debug event, is not asked here: a probe would have the core.
 */
#include "diff.h"
#include "pin.h"

#define REG16(a) (*(volatile uint16_t *)(a))
#define REG8(a) (*(volatile uint8_t *)(a))

#define DEMCR REG(0xE000EDFCu)
#define VTOR REG(0xE000ED08u)
#define CPACR REG(0xE000ED88u)
#define FPCCR REG(0xE000EF34u)

#define STIM(n) REG(0xE0000000u + 4u * (n))
#define BAR REG8(0xE0000000u + 4u * 28u) /* between two operations */
#define ITM_TER REG(0xE0000E00u)
#define ITM_TCR REG(0xE0000E80u)
#define ITM_LAR REG(0xE0000FB0u)

#define DWT_CTRL REG(0xE0001000u)
#define DWT_CYCCNT REG(0xE0001004u)
#define DWT_COMP(n) REG(0xE0001020u + 16u * (n))
#define DWT_FUNCTION(n) REG(0xE0001028u + 16u * (n))
#define DWT_VMASK(n) REG(0xE000102Cu + 16u * (n))
#define DWT_LAR REG(0xE0001FB0u)

#define CYCCNTENA 1u
#define EXCTRCENA (1u << 16)

/* DWT_FUNCTIONn: what is compared, what is done of it, and its size. */
#define F(match, action, size) ((match) | (action) << 4 | (size) << 10)

#ifdef DIFF_PIN
void pin_begin(void);
void pin_flush(void);
void pin_end(void);
#else
static void pin_begin(void)
{
    REG(0xE0040304u) = 0x102u;
}
static void pin_flush(void)
{
}
static void pin_end(void)
{
}
#endif

typedef void op_t(uint32_t addr, uint32_t v);
typedef void op3_t(uint32_t addr, uint32_t v, uint32_t p0);
extern char swo_ops[], swo8_ops[];
extern op_t op_ldr, op_ldrh, op_ldrb, op_str, op_strh, op_strb, op_ldrd, op_strd, op_ldm4,
    op_stm4, op_ldm2, op_vldr, op_vldrd, op_vstrd, op_ldrex, op_pld, op_ldrne, op_svc,
    op_svc_at, op_loop;
extern op3_t op_vldrw, op_vstrw, op_vstrh, op_vstrb, op_vstrbw, op_vldrhw, op_vstrwt,
    op_vldrwt, op_vstrbt, op_vld20w, op_vld21b, op_vst20h, op_vld40w, op_vst43b, op_gather,
    op_scatter, op_gatherd;
extern op_t op_ldrw, op_strw, op_stmdb4, op_strex, op_strexno, op_tbb, op_svc_fp, op_page,
    op_stays, op_round, op_inout, op_vldm4, op_vstm3, op_vldm2d, op_vstm2d, op_ldm3w;
extern uint32_t swo8_alone(uint32_t addr, uint32_t v, uint32_t p0, op3_t *op,
                           volatile uint32_t *function, uint32_t f);
extern void swo_handler(void), swo_fault(void), swo8_float(void), swo8_waits(void);
volatile uint32_t swo_faults;

static uint32_t buf[64] __attribute__((aligned(256)));
static uint32_t vectors[32] __attribute__((aligned(256)));
static uint32_t comparators, test, had[8];

#define AT(n) ((uint32_t)&buf[0] + (n))

static void say(const char *name, uint32_t v)
{
    pin_puts("t ");
    pin_puts(name);
    diff_putc(' ');
    pin_x(v);
    diff_putc('\n');
}

static void drain(uint32_t turns)
{
    op_loop(turns, 0u);
}

static void quiet(void)
{
    for (uint32_t n = 0u; n < comparators; n++) {
        DWT_FUNCTION(n) = 0u;
        (void)DWT_FUNCTION(n);
        had[n] = 0u;
    }
    for (uint32_t n = 0u; n < comparators; n++) {
        DWT_COMP(n) = 0u;
        if (comparators == 8u) {
            DWT_VMASK(n) = 0u;
        }
    }
    DWT_CTRL = CYCCNTENA;
    __asm__ volatile("dsb; isb");
    drain(100u);
}

/* A test: its number, on port 31. */
static void mark(void)
{
    quiet();
    STIM(31u) = ++test;
    drain(100u);
}

/* One comparator: the address or the value first, as the manual has a pair set up. */
static void watch(uint32_t n, uint32_t comp, uint32_t function)
{
    DWT_COMP(n) = comp;
    DWT_FUNCTION(n) = function;
    __asm__ volatile("dsb; isb");
    (void)DWT_FUNCTION(n);
}

static void after(void)
{
    __asm__ volatile("dsb");
    drain(400u); /* a port's byte goes before what the DWT has still to say */
    for (uint32_t n = 0u; n < comparators; n++) {
        had[n] = had[n] << 1 | (DWT_FUNCTION(n) >> 24 & 1u);
    }
    BAR = 0u;
    drain(20u);
}

static void go(op_t *op, uint32_t addr, uint32_t v)
{
    op(addr, v);
    after();
}

/* What matched, of the `k` comparators from n on. */
static void matched(uint32_t n, uint32_t k)
{
    for (uint32_t i = n; i < n + k; i++) {
        say("matched", had[i]);
    }
}

static op_t *const k_six[] = {op_ldr, op_ldrh, op_ldrb, op_str, op_strh, op_strb};
static const uint8_t k_data[] = {4u, 5u, 6u, 12u, 13u, 14u};
static const uint8_t k_action[] = {0u, 2u, 3u};

static void t_registers(void)
{
    say("dwt-ctrl", DWT_CTRL & 0xFF000000u);
    for (uint32_t n = 0u; n < comparators; n++) {
        for (uint32_t m = 1u; m < 16u; m++) { /* which are kept, of those that it has not */
            DWT_FUNCTION(n) = F(m, 2u, 1u);
            __asm__ volatile("dsb");
            say("function", DWT_FUNCTION(n) & ~(1u << 24));
        }
        for (uint32_t m = 0u; m < 16u; m++) { /* whose mask reads as one */
            DWT_FUNCTION(n) = 0u;
            DWT_VMASK(n) = 0xA5A5FF01u;
            DWT_FUNCTION(n) = F(m, 0u, 2u);
            __asm__ volatile("dsb");
            say("vmask", DWT_VMASK(n));
            DWT_VMASK(n) = 0x12345678u; /* and is written */
            DWT_FUNCTION(n) = F(8u, 0u, 2u);
            __asm__ volatile("dsb");
            say("vmask", DWT_VMASK(n));
        }
        DWT_FUNCTION(n) = 0u;
        DWT_VMASK(n) = 0u;
    }
}

/* An address: what is matched, what is done of it, how wide it is. */
static void t_address(void)
{
    for (uint32_t m = 0u; m < sizeof(k_data); m++) {
        for (uint32_t a = 0u; a < 3u; a++) {
            for (uint32_t s = 0u; s < 3u; s++) {
                mark();
                watch(0u, AT(0x10u), F(k_data[m], k_action[a], s));
                for (uint32_t i = 0u; i < 6u; i++) {
                    go(k_six[i], AT(0x10u), 0xC1C2C300u | i);
                }
                matched(0u, 1u);
            }
        }
    }
    for (uint32_t n = 1u; n < comparators; n++) { /* each of the others */
        for (uint32_t m = 0u; m < sizeof(k_data); m += 3u) {
            for (uint32_t a = 1u; a < 3u; a++) {
                mark();
                watch(n, AT(0x10u), F(k_data[m], k_action[a], 2u));
                go(op_ldr, AT(0x10u), 0u);
                go(op_str, AT(0x10u), 0xC4C5C6C7u);
                matched(n, 1u);
            }
        }
    }
}

/* Which accesses touch it, and what is said of them. */
static void t_touch(void)
{
    for (uint32_t s = 0u; s < 3u; s++) {
        for (uint32_t i = 0u; i < 6u; i++) {
            mark();
            for (uint32_t off = 0u; off < 8u; off++) {
                DWT_FUNCTION(0) = 0u;
                __asm__ volatile("dsb; isb");
                buf[7] = 0x1F1E1D1Cu;
                buf[8] = 0x23222120u;
                buf[9] = 0x27262524u;
                watch(0u, AT(0x20u) + (s == 0u ? 2u : 0u), F(12u, 3u, s));
                go(k_six[i], AT(0x1Du + off), 0xD0D1D200u | off);
            }
            matched(0u, 1u);
        }
        for (uint32_t off = 1u; off < 4u; off++) { /* an address that is not its size's */
            mark();
            watch(0u, AT(0x20u) + off, F(4u, 2u, s));
            for (uint32_t at = 0u; at < 8u; at++) {
                go(op_strb, AT(0x20u) + at, at);
            }
            for (uint32_t at = 0u; at < 8u; at += 2u) {
                go(op_strh, AT(0x20u) + at, at);
            }
            go(op_str, AT(0x20u), 0u);
            go(op_str, AT(0x24u), 0u);
            matched(0u, 1u);
        }
    }
}

static void about(uint32_t lo, uint32_t hi)
{
    go(op_str, AT(lo) - 4u, 0xA0u);
    go(op_str, AT(lo) - 2u, 0xA1u);
    go(op_strb, AT(lo) - 1u, 0xA2u);
    go(op_strb, AT(lo), 0xA3u);
    go(op_ldr, AT(lo) & ~3u, 0u);
    go(op_strh, (AT(lo) + 4u) & ~3u, 0xA4u);
    go(op_ldrb, AT(hi), 0u);
    go(op_strb, AT(hi), 0xA5u);
    go(op_strb, AT(hi) + 1u, 0xA6u);
    go(op_str, AT(hi) & ~3u, 0xA7A8A9AAu);
}

/* An access that is not aligned, all of it within a range: in how many, and which. */
static void t_split(void)
{
    static const uint16_t k_f[][2] = {{F(12u, 2u, 0u), F(7u, 0u, 0u)},
                                      {F(4u, 0u, 0u), F(7u, 3u, 0u)},
                                      {F(4u, 2u, 0u), F(7u, 0u, 0u)},
                                      {F(4u, 3u, 0u), F(7u, 0u, 0u)}};

    for (uint32_t f = 0u; f < 4u; f++) {
        for (uint32_t i = 0u; i < 6u; i++) {
            mark();
            for (uint32_t off = 0u; off < 12u; off++) {
                DWT_FUNCTION(0) = 0u;
                __asm__ volatile("dsb; isb");
                buf[7] = 0x1F1E1D1Cu;
                buf[8] = 0x23222120u;
                buf[9] = 0x27262524u;
                buf[10] = 0x2B2A2928u;
                buf[11] = 0x2F2E2D2Cu;
                watch(0u, AT(0x10u), k_f[f][0]);
                watch(1u, AT(0x3Fu), k_f[f][1]);
                go(k_six[i], AT(0x1Cu + off), 0xD0D1D200u | off);
            }
            matched(0u, 1u);
        }
    }
}

static void t_range(void)
{
    for (uint32_t m = 0u; m < sizeof(k_data); m++) {
        for (uint32_t a = 0u; a < 6u; a++) {
            mark();
            watch(0u, AT(0x22u), F(k_data[m], k_action[a % 3u], 0u));
            watch(1u, AT(0x2Cu), F(7u, a < 3u ? 0u : 3u, 0u));
            about(0x22u, 0x2Cu);
            matched(0u, 2u);
        }
    }
    for (uint32_t n = 0u; n < comparators; n++) { /* the others, whoever has no limit too */
        mark();
        watch(n, AT(0x22u), F(4u, 3u, 0u));
        watch((n + 1u) % comparators, AT(0x2Cu), F(7u, 3u, 0u));
        about(0x22u, 0x2Cu);
        matched(0u, comparators);
    }
    static const struct {
        uint8_t lo, hi;
        uint16_t f0, f1;
    } k_odd[] = {
        {0x22u, 0x2Cu, 0u, F(7u, 3u, 0u)},            /* nothing begins it */
        {0x22u, 0x22u, F(4u, 3u, 0u), F(7u, 3u, 0u)}, /* one byte */
        {0x2Cu, 0x22u, F(4u, 3u, 0u), F(7u, 3u, 0u)}, /* backwards */
        {0x24u, 0x2Cu, F(4u, 3u, 2u), F(7u, 3u, 0u)}, /* of a size, one or both */
        {0x24u, 0x2Cu, F(4u, 3u, 2u), F(7u, 3u, 2u)},
        {0x24u, 0x2Cu, F(4u, 3u, 0u), F(7u, 3u, 2u)},
        {0x22u, 0x2Cu, F(2u, 3u, 1u), F(7u, 3u, 0u)}, /* of a pc */
    };

    for (uint32_t i = 0u; i < sizeof(k_odd) / sizeof(k_odd[0]); i++) {
        mark();
        watch(0u, AT(k_odd[i].lo), k_odd[i].f0);
        watch(1u, AT(k_odd[i].hi), k_odd[i].f1);
        about(0x22u, 0x2Cu);
        matched(0u, 2u);
    }
}

/* As go(), with comparator n only then told what it compares. */
static void alone(op3_t *op, uint32_t addr, uint32_t v, uint32_t p0, uint32_t n, uint32_t f)
{
    const uint32_t got = swo8_alone(addr, v, p0, op, &DWT_FUNCTION(n), f);

    after();
    had[n] |= got >> 24 & 1u;
}

static const struct {
    op_t *op;
    uint8_t off;
    uint32_t v;
} k_stored[] = {
    {op_str, 0u, ~0x5A5A5A5Au},  {op_ldr, 0u, 0u},            {op_strh, 0u, ~0x5A5Au},
    {op_strb, 0u, ~0x5Au},       {op_str, 0u, ~0x00005A5Au},  {op_str, 0u, ~0x005A5A00u},
    {op_str, 0u, ~0x5A5A0000u},  {op_str, 0u, ~0x0000005Au},  {op_str, 0u, ~0x00005A00u},
    {op_str, 0u, ~0x005A0000u},  {op_str, 0u, ~0x5A000000u},  {op_str, 1u, ~0x5A5A5A5Au},
    {op_str, 2u, ~0x5A5A5A5Au},  {op_str, 3u, ~0x0000005Au},  {op_strh, 1u, ~0x5A5Au},
    {op_strh, 3u, ~0x5A5Au},     {op_str, 0u, ~0x5B5B5B5Bu},  {op_strd, 0u, ~0x5A5A5A5Au},
    {op_ldrd, 0u, 0u},           {op_strh, 2u, ~0x005Au},     {op_strh, 2u, ~0x5A00u}};

static void stored(uint32_t from, uint32_t to, uint32_t n, uint32_t f)
{
    for (uint32_t k = from; k < to; k++) {
        alone((op3_t *)k_stored[k].op, AT(0x60u) + k_stored[k].off, ~k_stored[k].v, 0u, n,
              f);
    }
}

/* Loads that are not aligned, of a word that has it and its neighbours that have not; the
 * one before it too, and how much of a word is looked at beside what was asked for. */
static void loaded(uint32_t n, uint32_t f)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        for (uint32_t off = 0u; off < 12u; off++) {
            buf[24] = 0u;
            buf[25] = ~0xA5A5A5A5u;
            buf[26] = 0u;
            alone((op3_t *)(i == 0u ? op_ldr : op_ldrh), AT(0x60u) + off, 0u, 0u, n, f);
        }
    }
}

static void clear(void)
{
    for (uint32_t i = 20u; i < 32u; i++) {
        buf[i] = 0u;
    }
}

static void t_value(void)
{
    for (uint32_t n = 1u; n < 4u; n += 2u) {
        for (uint32_t m = 8u; m < 11u; m++) {
            for (uint32_t s = 0u; s < 3u; s++) {
                for (uint32_t a = 0u; a < 2u; a++) {
                    const uint32_t f = F(m, k_action[a], s);

                    mark();
                    clear();
                    DWT_COMP(n) = ~0xA5A5A5A5u;
                    stored(0u, sizeof(k_stored) / sizeof(k_stored[0]), n, f);
                    matched(n, 1u);
                    if (m == 8u) {
                        mark();
                        DWT_COMP(n) = ~0xA5A5A5A5u;
                        loaded(n, f);
                        matched(n, 1u);
                    }
                }
            }
        }
        /* A value whose halves or bytes are not the same, which should be. */
        for (uint32_t s = 0u; s < 2u; s++) {
            static const uint32_t k_v[] = {~0xA5A5A5EDu, ~0xA5A5EDEDu, ~0xA5EDA5EDu,
                                           ~0xEDEDEDEDu};
            mark();
            clear();
            DWT_COMP(n) = ~0xA5A5A5EDu;
            stored(0u, sizeof(k_stored) / sizeof(k_stored[0]), n, F(8u, 0u, s));
            matched(n, 1u);
            had[n] = 0u;
            for (uint32_t i = 0u; i < 4u; i++) {
                alone((op3_t *)op_str, AT(0x60u), k_v[i], 0u, n, F(8u, 0u, s));
                alone((op3_t *)op_strh, AT(0x60u), k_v[i], 0u, n, F(8u, 0u, s));
                alone((op3_t *)op_strb, AT(0x60u), k_v[i], 0u, n, F(8u, 0u, s));
            }
            matched(n, 1u);
        }
    }
}

static void t_linked(void)
{
    for (uint32_t n = 1u; n < 4u; n += 2u) {
        for (uint32_t m = 0u; m < sizeof(k_data); m++) {
            for (uint32_t a = 0u; a < 6u; a++) {
                mark();
                clear();
                const uint32_t f = F(11u, a < 3u ? 0u : 2u, 2u);

                watch(n - 1u, AT(0x60u), F(k_data[m], k_action[a % 3u], 2u));
                DWT_COMP(n) = ~0xA5A5A5A5u;
                stored(0u, 5u, n, f);
                alone((op3_t *)op_str, AT(0x64u), ~0xA5A5A5A5u, 0u, n, f);
                matched(n - 1u, 2u);
            }
        }
        for (uint32_t s = 0u; s < 3u; s++) { /* where in the access it is */
            for (uint32_t off = 0u; off < 4u; off += 1u << s) {
                mark();
                clear();
                watch(n - 1u, AT(0x60u) + off, F(4u, 2u, s));
                DWT_COMP(n) = ~0xA5A5A5A5u;
                stored(0u, sizeof(k_stored) / sizeof(k_stored[0]), n, F(11u, 2u, s));
                matched(n - 1u, 2u);
                mark();
                watch(n - 1u, AT(0x64u) + off, F(4u, 0u, s));
                DWT_COMP(n) = ~0xA5A5A5A5u;
                loaded(n, F(11u, 2u, s));
                matched(n - 1u, 2u);
            }
        }
        static const uint16_t k_odd[][2] = {{0u, F(11u, 2u, 2u)},
                                            {F(4u, 2u, 0u), F(11u, 2u, 2u)},
                                            {F(4u, 2u, 2u), F(11u, 2u, 0u)},
                                            {F(2u, 2u, 1u), F(11u, 2u, 2u)}};

        for (uint32_t i = 0u; i < 4u; i++) {
            mark();
            clear();
            watch(n - 1u, AT(0x60u), k_odd[i][0]);
            DWT_COMP(n) = ~0xA5A5A5A5u;
            stored(0u, 11u, n, k_odd[i][1]);
            matched(n - 1u, 2u);
        }
    }
}

/* ARMv8.1-M's: the bits of a value that are not looked at. */
static void t_vmask(void)
{
    static const uint32_t k_mask[] = {0xFFu, 0xFFFF0000u, 0xF0F0F0F0u, 0xFFFFFFFFu, 1u,
                                      0x0F0F0F0Fu};

    for (uint32_t i = 0u; i < sizeof(k_mask) / sizeof(k_mask[0]); i++) {
        for (uint32_t s = 0u; s < 3u; s++) {
            for (uint32_t k = 0u; k < 2u; k++) { /* with what it takes away, and without */
                mark();
                clear();
                DWT_VMASK(1u) = k_mask[i];
                DWT_FUNCTION(1) = F(8u, 0u, s);
                say("vmask", DWT_VMASK(1u));
                DWT_FUNCTION(1) = 0u;
                DWT_COMP(1u) = ~0xA5A5A5A5u & (k == 0u ? ~k_mask[i] : ~0u);
                stored(0u, 11u, 1u, F(8u, 0u, s));
                static const uint32_t k_v[] = {~0xA5A5A500u, ~0xFFFFA5A5u, ~0xF5F5F5F5u};

                for (uint32_t v = 0u; v < 3u; v++) {
                    alone((op3_t *)op_str, AT(0x60u), k_v[v], 0u, 1u, F(8u, 0u, s));
                }
                matched(1u, 1u);
            }
        }
    }
}

/* Where the program is, and when: what those comparators say. */
static void t_pc(void)
{
    const uint32_t at = (uint32_t)op_ldr & ~1u;

    for (uint32_t a = 0u; a < 3u; a++) {
        mark();
        watch(0u, at, F(2u, k_action[a], 1u));
        go(op_ldr, AT(0x10u), 0u);
        go(op_str, AT(0x10u), 0u);
        matched(0u, 1u);
        mark(); /* its second instruction */
        watch(0u, at + 2u, F(2u, k_action[a], 1u));
        go(op_ldr, AT(0x10u), 0u);
        matched(0u, 1u);
        for (uint32_t b = 0u; b < 2u; b++) { /* two that are in a row, and one behind */
            mark();
            watch(0u, (uint32_t)op_stays - 1u, F(2u, k_action[a], 1u));
            watch(1u, (uint32_t)op_round - 1u + 2u, F(3u, b == 0u ? 0u : 3u, 1u));
            go(op_stays, AT(0x10u), 0u);
            go(op_round, AT(0x10u), 0u);
            go(op_inout, AT(0x10u), 0u);
            matched(0u, 2u);
        }
        mark();
        DWT_CYCCNT = 0u;
        watch(0u, 3000u, F(1u, k_action[a], 0u));
        op_loop(3000u, 0u);
        after();
        matched(0u, 1u);
    }
    for (uint32_t n = 1u; n < comparators; n++) {
        mark();
        watch(n, at, F(2u, 2u, 1u));
        go(op_ldr, AT(0x10u), 0u);
        matched(n, 1u);
    }
    /* A range of any two, and accesses; of one instruction, since two that are issued at
     * once are both said. */
    for (uint32_t n = 0u; n < comparators; n++) {
        mark();
        watch(n, at, F(2u, 0u, 1u));
        watch((n + 1u) % comparators, at, F(3u, 3u, 1u));
        go(op_ldr, AT(0x10u), 0u);
        go(op_str, AT(0x10u), 0u);
        go(op_ldr, AT(0x14u), 0u);
        matched(0u, comparators);
    }
    for (uint32_t i = 0u; i < 25u; i++) { /* of a limit in the same 256, or in others */
        static const int8_t k_from[] = {-4, 0, 6, 8, 12};
        static const int8_t k_to[] = {0, 6, 8, 12, 24};
        const uint32_t from = (uint32_t)op_page - 1u + (uint32_t)k_from[i / 5u];
        const uint32_t to = (uint32_t)op_page - 1u + (uint32_t)k_to[i % 5u];

        mark();
        watch(0u, from, F(2u, 0u, 1u));
        watch(1u, to, F(3u, 3u, 1u));
        go(op_page, 0u, 0u);
        matched(0u, 2u);
    }
    for (uint32_t i = 0u; i < 12u; i++) { /* said for the first that is executed in it */
        static const struct {
            op_t *op;
            uint16_t from;
            uint16_t to;
        } k_in[] = {{op_stays, 0u, 0x1Cu},  {op_stays, 4u, 0x0Cu},  {op_stays, 6u, 0x14u},
                    {op_round, 0u, 0x12u},  {op_round, 8u, 0x12u},  {op_round, 6u, 6u},
                    {op_inout, 0u, 0x1Cu},  {op_inout, 6u, 0x0Cu},  {op_inout, 8u, 0x0Cu},
                    {op_inout, 0u, 0x08u},  {op_page, 0u, 24u},     {op_page, 2u, 8u}};

        for (uint32_t a = 0u; a < 2u; a++) {
            mark();
            watch(0u, (uint32_t)k_in[i].op - 1u + k_in[i].from, F(2u, a * 2u, 1u));
            watch(1u, (uint32_t)k_in[i].op - 1u + k_in[i].to, F(3u, 3u - a * 3u, 1u));
            go(k_in[i].op, 0u, 0u);
            go(k_in[i].op, 0u, 0u);
            matched(0u, 2u);
        }
    }
    for (uint32_t i = 0u; i < 9u; i++) {
        static const uint8_t k_at[] = {0u, 2u, 4u, 6u, 8u, 10u, 12u, 14u, 24u};

        mark();
        watch(1u, (uint32_t)op_page - 1u + k_at[i], F(2u, 2u, 1u));
        go(op_page, 0u, 0u);
        matched(1u, 1u);
    }
    for (uint32_t i = 0u; i < 2u; i++) { /* two that have it, at once or not */
        mark();
        watch(0u, (uint32_t)op_stays - 1u + 4u, F(2u, 0u, 1u));
        watch(1u, (uint32_t)op_stays - 1u + 6u, F(3u, 3u, 1u));
        watch(2u, (uint32_t)op_stays - 1u + 4u + 2u * i, F(2u, 2u, 1u));
        watch(3u, (uint32_t)op_stays - 1u + 0x10u, F(3u, 3u, 1u));
        go(op_stays, 0u, 0u);
        matched(0u, 4u);
    }
    for (uint32_t i = 0u; i < 8u; i++) { /* and of an instruction and what it loads */
        static const uint16_t k_f[][4] = {
            {F(2u, 2u, 1u), F(12u, 3u, 2u), 0u, 0u},
            {F(2u, 2u, 1u), F(4u, 2u, 2u), 0u, 0u},
            {F(4u, 2u, 2u), F(2u, 2u, 1u), 0u, 0u},
            {F(2u, 0u, 1u), F(3u, 3u, 1u), F(4u, 3u, 2u), 0u},
            {F(2u, 2u, 1u), F(3u, 3u, 1u), F(4u, 3u, 2u), F(4u, 2u, 2u)},
            {F(4u, 3u, 2u), F(4u, 2u, 2u), F(2u, 2u, 1u), F(3u, 3u, 1u)},
            {F(4u, 2u, 2u), 0u, F(2u, 0u, 1u), F(3u, 3u, 1u)},
            {F(4u, 3u, 2u), 0u, F(2u, 2u, 1u), 0u}};
        static op_t *const k_op[] = {op_ldr, op_str, op_ldm2, op_stm4};

        for (uint32_t o = 0u; o < 4u; o++) {
            const uint32_t here = (uint32_t)k_op[o] - 1u;

            mark();
            for (uint32_t c = 0u; c < 4u; c++) {
                const uint32_t m = k_f[i][c] & 15u;

                watch(c, m == 0u || m > 3u ? AT(0x10u) : here, k_f[i][c]);
            }
            go(k_op[o], AT(0x10u), 0u);
            go(k_op[o], AT(0x0Cu), 0u); /* whose second it is */
            matched(0u, 4u);
        }
    }
    /* A pc that is near what is compared is said with fewer bytes: the program is its
     * own data here. */
    for (uint32_t i = 0u; i < 3u; i++) {
        const uint32_t where = i == 0u ? at & ~3u : i == 1u ? at & ~0xFFu : at & ~0xFFFFu;

        mark();
        watch(0u, where, F(4u, 3u, 2u));
        go(op_ldr, where, 0u);
        matched(0u, 1u);
    }
}

/* Several words in one instruction, within a range. */
static void t_many(void)
{
    static op_t *const k_op[] = {op_ldrd,  op_strd,  op_ldm2,  op_ldm4, op_stm4, op_vldr,
                                 op_vldrd, op_vstrd, op_ldrex, op_pld,  op_ldrne,
                                 op_strex, op_strexno, op_tbb,  op_vldm4, op_vstm3,
                                 op_vldm2d, op_vstm2d, op_ldm3w};

    for (uint32_t f = 0u; f < 4u; f++) {
        static const uint16_t k_f[][2] = {{F(12u, 2u, 0u), F(7u, 0u, 0u)},
                                          {F(12u, 3u, 0u), F(7u, 3u, 0u)},
                                          {F(4u, 2u, 0u), F(7u, 0u, 0u)},
                                          {F(4u, 0u, 0u), F(7u, 3u, 0u)}};

        for (uint32_t i = 0u; i < sizeof(k_op) / sizeof(k_op[0]); i++) {
            if (f == 1u && (k_op[i] == op_ldm4 || k_op[i] == op_stm4 ||
                            k_op[i] == op_strex || i > 13u)) {
                continue; /* more than an M55 can say in a row */
            }
            mark();
            for (uint32_t w = 0u; w < 64u; w++) {
                buf[w] = k_op[i] == op_tbb ? 0u : 0xB0000000u + w;
            }
            watch(0u, AT(0x44u), k_f[f][0]);
            watch(1u, AT(0x4Fu), k_f[f][1]);
            go(k_op[i], AT(0x40u), 0xE1E2E3E4u); /* from outside it */
            go(k_op[i], AT(0x44u), 0xE1E2E3E4u);
            go(k_op[i], AT(0x4Cu), 0xE1E2E3E4u); /* and out of it */
            matched(0u, 2u);
        }
    }
    for (uint32_t i = 0u; i < 14u; i++) { /* a range that begins and ends inside of it */
        const uint32_t at = 1u + i % 7u;

        mark();
        for (uint32_t w = 0u; w < 64u; w++) {
            buf[w] = 0xB3B2B1B0u + w * 0x04040404u;
        }
        watch(0u, AT(0x40u) + at, F(12u, 2u, 0u));
        watch(1u, AT(0x40u) + (i < 7u ? 0x0Fu : at + 3u), F(7u, 0u, 0u));
        go(op_ldrd, AT(0x40u), 0u);
        go(op_ldr, AT(0x40u), 0u);
        go(op_ldm2, AT(0x40u), 0u);
        matched(0u, 2u);
    }
    mark(); /* downwards, whose order is the lowest's first or is not */
    watch(0u, AT(0x40u), F(4u, 0u, 0u));
    watch(1u, AT(0x5Fu), F(7u, 3u, 0u));
    go(op_stmdb4, AT(0x50u), 0u);
    go(op_stmdb4, AT(0x54u), 0u);
    matched(0u, 2u);
}

/* Where there is no memory: is an access that the bus refuses one? */
static void t_refused(void)
{
    vectors[3] = (uint32_t)swo_fault | 1u;
    vectors[5] = (uint32_t)swo_fault | 1u;
    __asm__ volatile("dsb");
    for (uint32_t i = 0u; i < 2u; i++) {
        mark();
        watch(0u, HOLE, F(i == 0u ? 4u : 12u, 3u, 2u));
        go(op_ldrw, HOLE, 0u);
        go(op_strw, HOLE, 0x11223344u);
        matched(0u, 1u);
        say("faults", swo_faults);
    }
    mark(); /* a register of the core's */
    watch(0u, (uint32_t)&VTOR, F(12u, 3u, 2u));
    go(op_ldrw, (uint32_t)&VTOR, 0u);
    matched(0u, 1u);
    vectors[3] = (uint32_t)swo_handler | 1u;
    vectors[5] = (uint32_t)swo_handler | 1u;
    __asm__ volatile("dsb");
}

/* One access that several have. */
static void t_several(void)
{
    static const uint16_t k_f[][4] = {
        {F(4u, 2u, 2u), F(4u, 2u, 2u), 0u, 0u},
        {F(4u, 2u, 2u), F(4u, 3u, 2u), 0u, 0u},
        {F(4u, 3u, 2u), F(4u, 3u, 2u), F(4u, 2u, 2u), F(4u, 2u, 2u)},
        {F(12u, 2u, 2u), F(12u, 2u, 2u), 0u, 0u},
        {0u, F(12u, 3u, 2u), F(12u, 3u, 2u), F(4u, 2u, 2u)},
        {F(4u, 0u, 2u), F(12u, 2u, 2u), F(4u, 3u, 2u), F(4u, 2u, 2u)},
        {F(4u, 2u, 2u), F(12u, 3u, 2u), F(4u, 3u, 2u), F(12u, 2u, 2u)},
        {F(13u, 3u, 2u), F(14u, 3u, 2u), F(5u, 2u, 2u), F(6u, 2u, 2u)}};

    for (uint32_t i = 0u; i < sizeof(k_f) / sizeof(k_f[0]); i++) {
        mark();
        for (uint32_t c = 0u; c < 4u; c++) {
            watch(c, AT(0x40u), k_f[i][c]);
        }
        go(op_str, AT(0x40u), 0x01020304u);
        go(op_ldr, AT(0x40u), 0u);
        matched(0u, 4u);
    }
    for (uint32_t i = 0u; i < 4u; i++) { /* two ranges, one in the other */
        mark();
        watch(0u, AT(0x40u), F(i < 2u ? 4u : 12u, 3u, 0u));
        watch(1u, AT(0x4Fu), F(7u, (i & 1u) != 0u ? 3u : 0u, 0u));
        watch(2u, AT(0x44u), F(12u, 3u, 0u));
        watch(3u, AT(0x47u), F(7u, 3u, 0u));
        go(op_str, AT(0x40u), 0x01020304u);
        go(op_str, AT(0x44u), 0x05060708u);
        go(op_strd, AT(0x40u), 0x090A0B0Cu);
        matched(0u, 4u);
    }
    if (comparators == 8u) {
        for (uint32_t i = 0u; i < 3u; i++) { /* whose number has no room in a packet */
            static const uint16_t k_g[] = {F(4u, 2u, 2u), F(4u, 3u, 2u), F(12u, 3u, 2u)};

            mark();
            watch(4u, AT(0x40u), k_g[i]);
            watch(1u, AT(0x40u), k_g[i]);
            watch(6u, AT(0x40u), k_g[i]);
            go(op_str, AT(0x40u), 0x01020304u);
            go(op_ldr, AT(0x40u), 0u);
            matched(0u, 8u);
        }
    }
}

/* What an entry and a return do, and where no memory is. */
static void t_exceptions(void)
{
    static const uint16_t k_f[] = {F(12u, 3u, 0u), F(4u, 2u, 0u)};

    for (uint32_t i = 0u; i < 2u; i++) {
        mark();
        watch(0u, (uint32_t)vectors, k_f[i]); /* the table */
        watch(1u, (uint32_t)vectors + 127u, F(7u, 3u, 0u));
        go(op_svc, 0u, 0u);
        matched(0u, 1u);
        for (uint32_t w = 0u; w < 8u; w++) { /* a word of the frame */
            mark();
            DWT_CTRL = CYCCNTENA | EXCTRCENA;
            watch(0u, AT(0x80u) + 4u * w, F(i == 0u ? 4u : 5u, 3u, 2u));
            go(op_svc_at, AT(0xA0u), 0x33u);
            DWT_CTRL = CYCCNTENA;
            matched(0u, 1u);
        }
        mark(); /* all of it, and no value, which is the image's */
        watch(0u, AT(0x80u), F(4u, i == 0u ? 2u : 0u, 0u));
        watch(1u, AT(0x9Fu), F(7u, 3u * i, 0u));
        go(op_svc_at, AT(0xA0u), 0x33u);
        matched(0u, 1u);
    }
    mark(); /* but for r1's */
    watch(0u, AT(0x84u), F(12u, 2u, 2u));
    go(op_svc_at, AT(0xA0u), 0x33u);
    matched(0u, 1u);

    /* The FPU's registers with it: at once, or when the handler uses them, or never. */
    const uint32_t fpccr = FPCCR;

    go(op_svc_fp, AT(0xF0u), 0x33u); /* so that it is not its first time below */
    for (uint32_t i = 0u; i < 4u; i++) {
        FPCCR = (fpccr | 3u << 30) & ~((i & 1u) << 30) & ~1u;
        vectors[11] = (uint32_t)((i & 2u) != 0u ? swo8_float : swo8_waits) | 1u;
        __asm__ volatile("dsb; isb");
        for (uint32_t w = 0u; w < 5u; w++) { /* eight words of the frame's 26 */
            mark();
            drain(500u);
            DWT_CTRL = CYCCNTENA | EXCTRCENA;
            watch(0u, AT(0x88u) + 0x20u * (w & 3u), F(4u, w == 4u ? 3u : 0u, 0u));
            watch(1u, AT(0x8Fu) + 0x20u * (w & 3u) + (w == 4u ? 0u : 0x18u),
                  F(7u, w == 4u ? 0u : 3u, 0u));
            go(op_svc_fp, AT(0xF0u), 0x33u);
            DWT_CTRL = CYCCNTENA;
            matched(0u, 1u);
        }
    }
    for (uint32_t w = 1u; w < 3u; w++) { /* who stores them so late */
        mark();
        DWT_CTRL = CYCCNTENA | EXCTRCENA;
        FPCCR = (fpccr | 3u << 30) & ~1u;
        watch(0u, AT(0x88u) + 0x20u * w, F(4u, 3u, 2u));
        go(op_svc_fp, AT(0xF0u), 0x33u);
        DWT_CTRL = CYCCNTENA;
        matched(0u, 1u);
    }
    FPCCR = fpccr & ~1u;
    vectors[11] = (uint32_t)swo_handler | 1u;
    __asm__ volatile("mrs r0, control; bic r0, #4; msr control, r0; dsb; isb" ::: "r0");
}

static void t_vectors(void)
{
    static op3_t *const k_op[] = {op_vldrw,  op_vstrw,  op_vstrh,  op_vstrb, op_vstrbw,
                                  op_vldrhw, op_vstrwt, op_vldrwt, op_vstrbt,
                                  op_vld20w, op_vld21b, op_vst20h, op_vld40w, op_vst43b,
                                  op_gather, op_scatter, op_gatherd};
    static const uint16_t k_f[][2] = {{F(12u, 2u, 0u), F(7u, 0u, 0u)},
                                      {F(4u, 0u, 0u), F(7u, 3u, 0u)},
                                      {F(4u, 2u, 0u), F(7u, 0u, 0u)},
                                      {F(4u, 3u, 0u), F(7u, 0u, 0u)}};
    static const uint16_t k_p0[] = {0xFFFFu, 0x0F0Fu, 0xFFF0u, 0x1248u, 0u, 0xB6D5u};

    for (uint32_t f = 0u; f < 4u; f++) {
        for (uint32_t i = 0u; i < sizeof(k_op) / sizeof(k_op[0]); i++) {
            mark();
            for (uint32_t w = 0u; w < 64u; w++) {
                buf[w] = 0xB3B2B1B0u + 0x04040404u * w;
            }
            watch(0u, AT(0x40u), k_f[f][0]);
            watch(1u, AT(0x4Bu), k_f[f][1]);
            for (uint32_t p = 0u; p < (i < 6u || i > 8u ? 1u : 6u); p++) {
                k_op[i](AT(0x40u), 0xE1E2E3E4u, i > 8u ? 0u : k_p0[p]);
                after();
            }
            if (k_op[i] != op_gatherd) {
                k_op[i](AT(0x3Cu), 0xE1E2E3E4u, i > 8u ? 0u : 0xFFFFu); /* a beat before */
                after();
            }
            matched(0u, 2u);
        }
    }
    for (uint32_t i = 0u; i < sizeof(k_op) / sizeof(k_op[0]); i++) { /* a value's */
        for (uint32_t s = 0u; s < 3u; s++) {
            mark();
            for (uint32_t w = 0u; w < 64u; w++) {
                buf[w] = ~0xA5A5A5A5u;
            }
            DWT_COMP(1u) = ~0xA5A5A5A5u;
            /* A packet each of a gather's is more than there is room for. */
            alone(k_op[i], AT(0x40u), ~0xA5A5A5A5u, i > 8u ? 0u : 0x0F00u, 1u,
                  F(8u, k_op[i] == op_gather ? 0u : 2u, s));
            matched(1u, 1u);
        }
    }
}

int main(void)
{
    pin_puts("DIFF-BEGIN\n");
    const uint32_t was = VTOR;

    for (uint32_t i = 0u; i < 32u; i++) {
        vectors[i] = (uint32_t)swo_handler | 1u;
    }
    __asm__ volatile("mrs %0, msp" : "=r"(vectors[0]));
    VTOR = (uint32_t)vectors;
    CPACR |= 0xFu << 20;
    DEMCR |= 1u << 24;
    __asm__ volatile("dsb; isb");
    ITM_LAR = 0xC5ACCE55u;
    DWT_LAR = 0xC5ACCE55u;
    comparators = DWT_CTRL >> 28;
    t_registers();
    ITM_TER = 0xFFFFFFFFu;
    pin_begin();
    ITM_TCR = 1u << 16 | 1u << 3 | 1u; /* an ID, the DWT's too, and on */
    quiet();
    STIM(31u) = 0xFFFFu; /* the first of all that leaves may not arrive */
    drain(6000u);
    STIM(30u) = (uint32_t)swo_ops;
    drain(100u);
    STIM(30u) = (uint32_t)buf;
    drain(100u);
    STIM(30u) = (uint32_t)vectors;
    STIM(30u) = (uint32_t)op_loop & ~1u;
    drain(100u);
    STIM(30u) = (uint32_t)swo8_ops;
    drain(100u);
    STIM(30u) = (uint32_t)op_page & ~1u;
    drain(100u);

    t_address();
    t_touch();
    t_split();
    t_range();
    t_value();
    t_linked();
    t_pc();
    t_many();
    t_several();
    t_refused();
    t_exceptions();
    if (comparators == 8u) {
        t_vmask();
        t_vectors();
    }
    quiet();
    STIM(31u) = 0xFFFFu;
    pin_flush();
    for (uint32_t i = 0u; i < 32u; i++) { /* the last frame is full, and is sent */
        STIM(0u) = 0u;
        drain(200u);
    }
    pin_end();
    VTOR = was;
    say("tests", test);
    pin_puts("DIFF-END\n");
    diff_stop();
    return 0;
}
