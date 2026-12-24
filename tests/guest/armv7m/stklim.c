/* SPDX-License-Identifier: Apache-2.0 */
/*
 * stklim.c - ARMv8-M's stack limits, one address under each of them.
 *
 * Every way an instruction moves sp down (stklim.S) is run at the same
 * address with no limit, with a limit it lands exactly on, with one eight
 * bytes higher, and with none again; hot each time, so that a translated
 * block made under one is there to be found under the next. A write to sp
 * below PSPLIM is a UsageFault with UFSR.STKOF, precise, and nothing has
 * moved or been stored; one that lands on it goes ahead.
 *
 * A translator that decided "no limit" when it built the block passes the
 * first two rounds and the last.
 */

#include <stdint.h>

#define UART (*(volatile uint8_t *)0x10000000u)
#define SCB_CFSR (*(volatile uint32_t *)0xE000ED28u)
#define SCB_HFSR (*(volatile uint32_t *)0xE000ED2Cu)
#define SCB_CPACR (*(volatile uint32_t *)0xE000ED88u)
#define UFSR_STKOF (1u << 20)

#define ROUNDS 300u

typedef void way_fn(void);

uint32_t stklim_run(way_fn *way, uint32_t n, uint32_t limit, uint32_t top);
void stklim_fault(uint32_t *frame, uint32_t exc_return);

#define WAYS(X)                                                            \
    X(w_push, 52) X(w_push16, 36) X(w_stmdb, 56) X(w_sub, 128)             \
    X(w_subw, 132) X(w_subr, 128) X(w_mov, 128) X(w_movw, 128)            \
    X(w_str, 128) X(w_strd, 128) X(w_strp, 128) X(w_vpush, 128)

#define X(n, s) extern way_fn n; extern const char n##_at[], n##_out[];
WAYS(X)
#undef X

/* `down`: how far sp goes, as the core keeps it -- a multiple of four. */
static const struct way {
    const char *name;
    way_fn *fn;
    const char *at, *out;
    uint32_t down;
} k_ways[] = {
#define X(n, s) {#n, n, n##_at, n##_out, s},
    WAYS(X)
#undef X
};

static uint32_t g_stack[2048] __attribute__((aligned(16)));
static volatile uint32_t g_refused;
static const struct way *volatile g_way;
static uint32_t g_bad;

static void ps_(const char *s)
{
    while (*s != '\0') {
        UART = (uint8_t)*s++;
    }
}

static void pd_(uint32_t v)
{
    char b[11];
    uint32_t i = sizeof(b);

    b[--i] = '\0';
    do {
        b[--i] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    ps_(&b[i]);
}

static void px_(uint32_t v)
{
    for (int32_t i = 28; i >= 0; i -= 4) {
        UART = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

void stklim_fault(uint32_t *frame, uint32_t exc_return)
{
    const uint32_t cfsr = SCB_CFSR;
    const struct way *const w = g_way;

    if (cfsr != UFSR_STKOF || w == 0 || (exc_return & 4u) == 0u ||
        frame[6] != ((uint32_t)w->at & ~1u)) {
        ps_("STKLIM-FAULT cfsr ");
        px_(cfsr);
        ps_(" pc ");
        px_(frame[6]);
        ps_(" lr ");
        px_(exc_return);
        ps_("\n");
        __asm__ volatile("bkpt #0");
    }
    SCB_CFSR = cfsr;
    SCB_HFSR = 1u << 30;
    g_refused++;
    frame[6] = (uint32_t)w->out & ~1u;
}

/* One round: `want` of the ROUNDS refused, and the rest done. */
static void round_(const struct way *w, const char *what, uint32_t limit,
                   uint32_t want)
{
    const uint32_t top = (uint32_t)&g_stack[2048];
    uint32_t done;

    g_refused = 0u;
    g_way = w;
    done = stklim_run(w->fn, ROUNDS, limit, top);
    ps_(what);
    pd_(done);
    ps_("/");
    pd_(g_refused);
    if (g_refused != want || done != ROUNDS - want) {
        ps_(" FAIL");
        g_bad++;
    }
}

int main(void)
{
    const uint32_t top = (uint32_t)&g_stack[2048];

    SCB_CPACR |= 0xFu << 20;
    __asm__ volatile("dsb\n isb");
    for (uint32_t i = 0u; i < sizeof(k_ways) / sizeof(k_ways[0]); i++) {
        const struct way *const w = &k_ways[i];
        /* A limit's low three bits are zero: the last one sp may reach,
         * and the first it may not. */
        const uint32_t on = (top - w->down) & ~7u;

        ps_(w->name);
        round_(w, ": none ", 0u, 0u);
        round_(w, ", on it ", on, 0u);
        round_(w, ", past it ", on + 8u, ROUNDS);
        round_(w, ", none ", 0u, 0u);
        ps_("\n");
    }
    ps_(g_bad == 0u ? "STKLIM-OK\n" : "STKLIM-FAILED\n");
    return 0;
}
