/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_dsp.c - the DSP56001, a few instructions a line.
 *
 * For tests/m68k-check/dsp.py, which holds the other opinion. It reads,
 * all hex,
 *
 *     <steps> <the state, SEEN words> <program, from the pc on>...
 *
 * runs so many instructions, or as many as come before one that asks for
 * an interrupt, and prints the state again, the periods it took, the
 * interrupts asked for and what it is doing, and each word of memory that
 * is not what it was, as <space, 3 more for one outside> <address> <word>.
 *
 * The memory starts out as a function of the address that dsp.py has too:
 * inside, and 16K words outside for each space, whose higher address bits
 * are not looked at. Nothing here decides whether an answer is right.
 */
#include "m68k/dsp56001.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { OUTSIDE = 0x4000, INSIDE = 512, SPACES = 6 };

static uint32_t g_outside[DSP56001_SPACES][OUTSIDE];
static uint32_t g_was[SPACES][OUTSIDE];
static dsp56001_t g_d;

static uint32_t first_word(uint32_t space, uint32_t a)
{
    static const uint32_t k_often[8] = {0u, 0x800000u, 0x7FFFFFu, 0xFFFFFFu,
                                        1u, 0x400000u, 0xC00000u, 0x000080u};
    uint32_t h = (space + 1u) * 0x9E3779B1u + a * 0x85EBCA6Bu;

    h ^= h >> 15;
    h *= 0xC2B2AE35u;
    h ^= h >> 13;
    return (h >> 30 == 0u) ? k_often[(h >> 26) & 7u]
           : (h >> 30 == 1u) ? h & 7u
                             : h & 0xFFFFFFu;
}

static uint32_t *words(uint32_t space, uint32_t *n)
{
    uint32_t *const k_inside[DSP56001_SPACES] = {g_d.x, g_d.y, g_d.p};

    *n = (space >= 3u) ? OUTSIDE : (space == DSP56001_P) ? 512u : 256u;
    return (space >= 3u) ? g_outside[space - 3u] : k_inside[space];
}

/* Every register in one order, for reading and for writing. */
static void each(dsp56001_t *d, void (*one)(uint64_t *v))
{
#define ONE(field)                                                                     \
    do {                                                                               \
        uint64_t v_ = (uint64_t)(field);                                               \
        one(&v_);                                                                      \
        *(&(field)) = v_;                                                              \
    } while (0)
    ONE(d->pc);
    ONE(d->sr);
    ONE(d->omr);
    ONE(d->sp);
    ONE(d->la);
    ONE(d->lc);
    ONE(d->late);
    ONE(d->late_was);
    ONE(d->repeat);
    ONE(d->repeat_lc);
    ONE(d->ipr);
    ONE(d->bcr);
    for (uint32_t i = 0u; i < 2u; i++) {
        uint64_t v = (uint64_t)d->acc[i] & 0xFFFFFFFFFFFFFFull;

        one(&v);
        d->acc[i] = (int64_t)(v << 8) >> 8;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        ONE(d->in[i]);
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        ONE(d->r[i]);
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        ONE(d->n[i]);
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        ONE(d->m[i]);
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        ONE(d->ssh[i]);
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        ONE(d->ssl[i]);
    }
#undef ONE
}

static char *g_at;

static void take(uint64_t *v)
{
    *v = strtoull(g_at, &g_at, 16);
}

static void give(uint64_t *v)
{
    printf("%" PRIx64 " ", *v);
}

int main(void)
{
    static char line[4096];
    uint32_t n;

    for (uint32_t i = 0u; i < DSP56001_SPACES; i++) {
        g_d.outside[i] = g_outside[i];
        g_d.outside_mask[i] = OUTSIDE - 1u;
    }
    dsp56001_init(&g_d);
    dsp56001_reset(&g_d, false);
    for (uint32_t s = 0u; s < SPACES; s++) {
        uint32_t *const w = words(s, &n);

        for (uint32_t a = 0u; a < n; a++) {
            w[a] = g_was[s][a] = first_word(s, a);
        }
    }

    const dsp56001_t was = g_d;

    while (fgets(line, sizeof(line), stdin) != NULL) {
        uint64_t steps;
        uint64_t v;

        g_d = was;
        g_at = line;
        take(&steps);
        each(&g_d, take);
        for (uint32_t a = g_d.pc; *g_at == ' '; a++) {
            take(&v);
            dsp56001_poke_mem(&g_d, DSP56001_P, (uint16_t)a, (uint32_t)v);
        }
        while (steps-- > 0u && g_d.traps == 0u && g_d.state == DSP56001_RUNNING) {
            dsp56001_run(&g_d, g_d.cycles + 1u);
        }
        each(&g_d, give);
        printf("%" PRIx64 " %x %x", g_d.cycles - was.cycles, g_d.traps, g_d.state);
        for (uint32_t s = 0u; s < SPACES; s++) {
            uint32_t *const w = words(s, &n);

            if (memcmp(w, g_was[s], n * sizeof(*w)) == 0) {
                continue;
            }
            for (uint32_t a = 0u; a < n; a++) {
                if (w[a] != g_was[s][a]) {
                    printf(" %x %x %x", s, a, w[a]);
                    w[a] = g_was[s][a];
                }
            }
        }
        putchar('\n');
    }
    return 0;
}
