/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_agnus.c - Agnus: the beam, and who has the chip memory in each of a
 * line's 227 slots, or 228 in every other line of an NTSC picture.
 *
 * From the Amiga Hardware Reference Manual, third edition: figure 6-9 for the
 * slots, chapters 2, 3 and 4 for the Copper, the planes and the sprites, and
 * appendix A. In the figure's order of who comes first: refresh, disk, audio
 * and sprites have odd slots of their own; the planes take whichever they
 * need, a sprite's too; the Copper has even ones that are left, then the
 * blitter any that is, and the processor even ones.
 *
 * What the manual does not say, and what is done here:
 *
 *   - a wait of the Copper is compared in the even slots that are free, and
 *     the one in which it is over is the cycle it takes to wake;
 *   - a register that the Copper writes is written in the slot of the
 *     instruction's second word;
 *   - a fetch of planes begins in the slot DDFSTRT says, and the unit of 8
 *     slots that begins at DDFSTOP or after it is the last (38h to D0h are 20
 *     words, and 3Ch to D4h 40, as the manual counts them);
 *   - the processor's slots are the even ones, until it has missed one: then
 *     it has the first that nobody has, for the A500's logic looks at DBR and
 *     at nothing else (/RE and /RGAE in the A500 and A2000 Technical
 *     Reference). A Copper that never waits has every even slot;
 *   - a sprite's words come from the end of the vertical blanking on: line 25,
 *     20 on an NTSC machine.
 */
#include "amiga.h"

#include <string.h>

#define SLOTS 227u
#define LAST_SLOT (SLOTS - 1u)
#define AUDIO_SLOT 0x0Du /* and every other one after it, a voice's each */
#define FETCH_FIRST 0x18u
#define FETCH_LAST 0xD8u

/*
 * How far the processor goes on before the blitter is brought up to it, in
 * slots: an instruction or two. The words it reads are the processor's to
 * write over as soon as it has had them, and a program that knows it is the
 * faster does not wait: Kickstart 1.3 puts the next line of the text on its
 * first screen where the one before is still being copied from.
 */
#define WITH_BLITTER 4u

static bool dma(const agnus_t *g, uint32_t which)
{
    return (g->dmacon & (AMIGA_DMA_ON | which)) == (AMIGA_DMA_ON | which);
}

uint32_t agnus_lines(const amiga_t *a)
{
    return (a->pal ? 312u : 262u) + (a->agnus.lof ? 1u : 0u);
}

uint32_t agnus_first_line(const amiga_t *a)
{
    return a->pal ? 25u : 20u;
}

/* ------------------------------------------------------------------ */
/* Planes                                                              */
/* ------------------------------------------------------------------ */

static uint32_t planes_of(const amiga_t *a)
{
    const uint32_t n = (uint32_t)a->agnus.bplcon0 >> 12 & 7u;

    if (a->chips == AMIGA_AGA) {
        return ((a->agnus.bplcon0 & 0x10u) != 0u) ? 8u : n;
    }
    return (n == 7u) ? 4u : n;
}

/* Words of 16 bits that are fetched at once. */
static uint32_t words_of(const amiga_t *a, uint32_t field)
{
    static const uint8_t k_words[4] = {1u, 2u, 2u, 4u};

    return k_words[a->agnus.fmode >> field & 3u];
}

static uint64_t fetch(const amiga_t *a, uint32_t addr, uint32_t words)
{
    uint64_t v = 0u;

    addr &= ~(2u * words - 1u);
    for (uint32_t i = 0u; i < 4u; i++) {
        v = v << 16 | ((i < words) ? amiga_get(a, addr + 2u * i) : 0u);
    }
    return v;
}

/* The slot is the planes', in a line of the window. */
static bool plane_slot(amiga_t *a)
{
    /* the order in which they come, plane 1 last */
    static const uint8_t k_order[3][8] = {
        {2u, 1u}, {4u, 2u, 3u, 1u}, {8u, 4u, 6u, 2u, 7u, 3u, 5u, 1u}};
    agnus_t *const g = &a->agnus;
    const bool super = a->chips != AMIGA_OCS && (g->bplcon0 & 0x40u) != 0u;
    const bool hires = (g->bplcon0 & 0x8000u) != 0u;
    const uint32_t words = words_of(a, 0u);
    /* slots in which each plane has its turn, and a unit of whole turns */
    const uint32_t turn = (super ? 2u : hires ? 4u : 8u) * words;
    const uint32_t unit = (turn > 8u) ? turn : 8u;
    uint32_t in;
    uint32_t plane;

    if (!g->fetching) {
        const uint32_t from = (uint32_t)g->ddfstrt & 0xFCu;

        if (!dma(g, AMIGA_DMA_BPL) || planes_of(a) == 0u ||
            g->h != ((from < FETCH_FIRST) ? FETCH_FIRST : from) || g->h >= FETCH_LAST) {
            return false;
        }
        g->fetching = true;
        g->last = false;
        g->asked = false;
        g->phase = 0u;
    }
    if (g->h == ((uint32_t)g->ddfstop & 0xFCu)) {
        g->asked = true;
    }
    if (g->phase % unit == 0u) {
        if (g->last) {
            g->fetching = false;
            return false;
        }
        g->last = g->asked || g->h >= FETCH_LAST;
    }
    in = g->phase % unit;
    g->phase++;
    if (in % turn >= 8u || !dma(g, AMIGA_DMA_BPL)) {
        return false;
    }
    plane = k_order[(turn >= 8u) ? 2u : turn / 4u][in % turn];
    if (plane > planes_of(a)) {
        return false;
    }
    plane--;
    amiga_denise_plane(&a->denise, g->h, plane, fetch(a, g->bplpt[plane], words));
    g->bplpt[plane] += 2u * words;
    if (g->last && in + turn >= unit) {
        g->bplpt[plane] += (uint32_t)(int32_t)(g->bplmod[plane & 1u]);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Sprites                                                             */
/* ------------------------------------------------------------------ */

static bool sprite_slot(amiga_t *a, uint32_t n, uint32_t second)
{
    agnus_t *const g = &a->agnus;
    const uint32_t first = agnus_first_line(a);
    const uint32_t start = g->spr[n].pos >> 8 | (g->spr[n].ctl & 4u) << 6;
    const uint32_t stop = g->spr[n].ctl >> 8 | (g->spr[n].ctl & 2u) << 7;
    const uint32_t words = words_of(a, 2u);
    bool control = g->v == first;
    uint64_t v;

    if (g->v < first || !dma(g, AMIGA_DMA_SPR)) {
        return false;
    }
    if (second == 0u) {
        if (g->v == start) {
            g->spr[n].on = true;
        }
        if (g->v == stop || control) {
            g->spr[n].on = false;
        }
        g->spr[n].reload = g->v == stop || control;
    }
    control = g->spr[n].reload;
    if (!control && !g->spr[n].on) {
        return false;
    }
    v = fetch(a, g->sprpt[n], words);
    g->sprpt[n] += 2u * words;
    if (control) {
        if (second == 0u) {
            g->spr[n].pos = (uint16_t)(v >> 48);
        } else {
            g->spr[n].ctl = (uint16_t)(v >> 48);
        }
    }
    amiga_denise_sprite(&a->denise, g->h, n, (control ? 0u : 2u) + second, v);
    return true;
}

/* ------------------------------------------------------------------ */
/* The Copper                                                          */
/* ------------------------------------------------------------------ */

void agnus_jump(amiga_t *a, uint32_t which)
{
    a->agnus.cop_pc = a->agnus.coplc[which];
    a->agnus.cop = AMIGA_COP_FIRST;
    a->agnus.skip = false;
}

/* Is the beam there, by the bits that count? */
static bool reached(uint32_t v, uint32_t h, uint32_t ir1, uint32_t ir2)
{
    const uint32_t mask = (ir2 & 0x7FFEu) | 0x8000u;

    return (((v & 0xFFu) << 8 | h) & mask) >= (ir1 & mask);
}

static bool blitter_done(const amiga_t *a, uint32_t ir2)
{
    return (ir2 & 0x8000u) != 0u || !a->blit.busy;
}

static bool copper_slot(amiga_t *a)
{
    agnus_t *const g = &a->agnus;

    if (g->cop == AMIGA_COP_STOPPED || !dma(g, AMIGA_DMA_COP)) {
        return false;
    }
    switch (g->cop) {
    case AMIGA_COP_FIRST:
        g->ir1 = amiga_get(a, g->cop_pc);
        g->cop_pc += 2u;
        g->cop = AMIGA_COP_SECOND;
        return true;
    case AMIGA_COP_SECOND: {
        const uint32_t reg = g->ir1 & 0x1FEu;

        g->ir2 = amiga_get(a, g->cop_pc);
        g->cop_pc += 2u;
        g->cop = AMIGA_COP_FIRST;
        if ((g->ir1 & 1u) == 0u) {
            /* the first 40h are never its, and as many are if it is said; the
             * enhanced chips let it have all then */
            const uint32_t from =
                !g->danger ? 0x80u : (a->chips == AMIGA_OCS) ? 0x40u : 0u;

            if (g->skip) {
                g->skip = false;
            } else if (reg < from) {
                g->cop = AMIGA_COP_STOPPED;
            } else {
                amiga_reg_write(a, reg, g->ir2);
            }
        } else if ((g->ir2 & 1u) == 0u) {
            g->skip = false;
            g->cop = AMIGA_COP_WAIT;
        } else {
            g->skip = reached(g->v, g->h, g->ir1, g->ir2) && blitter_done(a, g->ir2);
        }
        return true;
    }
    case AMIGA_COP_WAIT:
        if (reached(g->v, g->h, g->ir1, g->ir2) && blitter_done(a, g->ir2)) {
            g->cop = AMIGA_COP_FIRST;
            return true; /* the cycle it takes to wake */
        }
        return false;
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* The blitter, and the processor                                      */
/* ------------------------------------------------------------------ */

/* The processor is after the chip memory: it runs from it, or from what is on
 * the same bus. */
static bool wanted(const amiga_t *a)
{
    const uint32_t pc = a->cpu->pc;

    return pc < 0x200000u || (pc >= 0xC00000u && pc < 0xD80000u);
}

static bool blitter_slot(amiga_t *a, bool cpu)
{
    agnus_t *const g = &a->agnus;
    bool used;

    if (!a->blit.busy || !dma(g, AMIGA_DMA_BLT)) {
        return false;
    }
    /* "If the 68000 is unsatisfied for three consecutive memory cycles, the
     * blitter will release the bus for one cycle." */
    if (cpu && (g->h & 1u) == 0u && g->starved >= 3u &&
        (g->dmacon & AMIGA_DMA_NASTY) == 0u) {
        return false;
    }
    used = amiga_blit_slot(&a->blit);
    if (!a->blit.busy) {
        amiga_raise(a, AMIGA_INT_BLIT);
    }
    return used;
}

/* ------------------------------------------------------------------ */
/* Slots, lines and frames                                             */
/* ------------------------------------------------------------------ */

static void line_begins(amiga_t *a)
{
    agnus_t *const g = &a->agnus;
    const uint32_t start =
        g->diwstrt >> 8 | (g->high_counts ? (g->diwhigh & 7u) << 8 : 0u);
    const uint32_t stop =
        g->diwstop >> 8 | (g->high_counts ? ((uint32_t)g->diwhigh & 0x700u)
                                          : (~(uint32_t)g->diwstop >> 7 & 0x100u));

    if (g->v == start) {
        g->window = true;
    }
    if (g->v == stop || g->v == 0u) {
        g->window = false;
    }
    g->fetching = false;
    g->length = SLOTS + (g->lol ? 1u : 0u);
    if (g->v == 0u) {
        amiga_raise(a, AMIGA_INT_VERTB);
        agnus_jump(a, 0u);
    }
}

static void line_ends(amiga_t *a)
{
    agnus_t *const g = &a->agnus;

    amiga_denise_line(&a->denise);
    amiga_line_over(a, g->v);
    amiga_denise_next(&a->denise);
    /* what the processor waited for is time it has not had */
    a->cpu->cycles += (uint64_t)g->stolen * a->cck / 2u;
    g->stolen = 0u;
    g->h = 0u;
    g->lol = !a->pal && !g->alike && !g->lol;
    if (++g->v >= agnus_lines(a)) {
        g->v = 0u;
        g->frames++;
        if ((g->bplcon0 & 4u) != 0u) {
            g->lof = !g->lof;
        }
        amiga_frame_over(a);
    }
}

static void slot(amiga_t *a)
{
    agnus_t *const g = &a->agnus;
    const uint32_t h = g->h;
    bool used = false;

    if (h == 0u) {
        line_begins(a);
    }
    if (g->fetching || (g->window && h >= FETCH_FIRST)) {
        used = plane_slot(a);
    }
    if ((h & 1u) != 0u) {
        if (!used && h < 0x35u) {
            if (h < 7u) {
                used = true; /* refresh */
            } else if (h < AUDIO_SLOT) {
                used = amiga_disk_slot(a);
            } else if (h < AUDIO_SLOT + 2u * AMIGA_VOICES) {
                const uint32_t n = (h - AUDIO_SLOT) / 2u;
                uint32_t addr;

                amiga_audio_run(&a->audio, g->at);
                if (amiga_audio_wants(&a->audio, n, &addr)) {
                    amiga_audio_word(&a->audio, n, amiga_get(a, addr));
                    used = true;
                }
            } else {
                used = sprite_slot(a, (h - 0x15u) / 4u, (h - 0x15u) / 2u & 1u);
            }
        }
    } else if (h == LAST_SLOT) {
        used = true; /* the first of the four for refresh */
    } else if (!used) {
        used = copper_slot(a);
    }
    if (a->blit.busy || used) {
        const bool cpu = g->paying || wanted(a);

        if (!used) {
            used = blitter_slot(a, cpu);
        }
        g->starved = used ? g->starved + 1u : 0u;
        /* An even slot that is not the processor's is a memory cycle of four
         * periods. Three of four are waited for, if it had the one before:
         * it does something else some of the time. */
        if ((h & 1u) == 0u) {
            if (used && cpu && !g->paying) {
                g->stolen += g->took ? 4u : 3u;
            }
            g->took = used;
        }
    } else if ((h & 1u) == 0u) {
        g->took = false;
        g->starved = 0u;
    }
    g->had = used;
}

void agnus_run(amiga_t *a, uint64_t to)
{
    agnus_t *const g = &a->agnus;

    while (g->at < to) {
        slot(a);
        g->at++;
        if (++g->h >= g->length) {
            line_ends(a);
        }
    }
}

uint32_t agnus_wait(amiga_t *a)
{
    agnus_t *const g = &a->agnus;
    const uint64_t from = g->at;
    bool its = false; /* it may have an odd one */

    g->paying = true;
    do {
        its = its || (g->h & 1u) == 0u;
        agnus_run(a, g->at + 1u);
    } while (!its || g->had);
    g->paying = false;
    return (uint32_t)(g->at - from);
}

/* ------------------------------------------------------------------ */
/* What will come                                                      */
/* ------------------------------------------------------------------ */

/*
 * When the Copper may next do what the processor hears of, in this line: its
 * list is read as far as the line goes, an instruction two of the even slots
 * and a wait as many as it takes. It is never late. It is early by what the
 * planes take, where a move is skipped, and for a wait that is for the blitter
 * as well.
 */
static uint64_t copper_next(const amiga_t *a)
{
    const agnus_t *const g = &a->agnus;
    uint32_t state = g->cop;
    uint32_t pc = g->cop_pc;
    uint32_t ir1 = g->ir1;
    uint32_t ir2 = g->ir2;

    if (!dma(g, AMIGA_DMA_COP)) {
        return AMIGA_NEVER;
    }
    for (uint32_t h = (g->h + 1u) & ~1u; h < LAST_SLOT; h += 2u) {
        switch (state) {
        case AMIGA_COP_FIRST:
            ir1 = amiga_get(a, pc);
            pc += 2u;
            state = AMIGA_COP_SECOND;
            break;
        case AMIGA_COP_SECOND:
            ir2 = amiga_get(a, pc);
            pc += 2u;
            state = AMIGA_COP_FIRST;
            if ((ir1 & 1u) == 0u) {
                if ((ir1 & 0x1FEu) >= 0x0A0u && (ir1 & 0x1FEu) < 0x0E0u) {
                    return g->at + (h - g->h) + 1u; /* a voice's */
                }
                switch (ir1 & 0x1FEu) {
                case 0x058u: /* a blitter's start, whose end is one */
                case 0x05Eu:
                case 0x088u: /* another list */
                case 0x08Au:
                case 0x096u: /* who has DMA */
                case 0x09Eu: /* which voice another moves */
                case 0x09Au: /* an interrupt is asked for, or let through */
                case 0x09Cu:
                    return g->at + (h - g->h) + 1u;
                default:
                    break;
                }
            } else if ((ir2 & 1u) == 0u) {
                state = AMIGA_COP_WAIT;
                if ((ir2 & 0x7F00u) == 0x7F00u && (g->v & 0xFFu) < ir1 >> 8) {
                    return AMIGA_NEVER; /* not in this line */
                }
            }
            break;
        case AMIGA_COP_WAIT:
            if (reached(g->v, h, ir1, ir2)) {
                state = AMIGA_COP_FIRST;
            }
            break;
        default:
            return AMIGA_NEVER;
        }
    }
    return AMIGA_NEVER;
}

uint64_t agnus_next(const amiga_t *a)
{
    const agnus_t *const g = &a->agnus;
    /* the line's end is always one: what the lines count, and the drives */
    uint64_t next = g->at + g->length - g->h;

    if (g->v == 0u && g->h == 0u) {
        return g->at + 1u; /* the frame's interrupt, and the Copper's list */
    }
    if (a->blit.busy && next > g->at + WITH_BLITTER) {
        next = g->at + WITH_BLITTER;
    }
    if ((a->intena & 1u << AMIGA_INT_INTEN) != 0u) {
        const uint64_t when = copper_next(a);

        next = (when < next) ? when : next;
        for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
            const uint32_t slot = AUDIO_SLOT + 2u * n;

            if ((a->intena >> (AMIGA_INT_AUD0 + n) & 1u) != 0u && g->h <= slot &&
                amiga_audio_turns(&a->audio, n) && next > g->at + (slot - g->h) + 1u) {
                next = g->at + (slot - g->h) + 1u;
            }
        }
    }
    return next;
}

void agnus_reset(amiga_t *a)
{
    agnus_t *const g = &a->agnus;
    const uint64_t at = g->at;

    memset(g, 0, sizeof(*g));
    a->pal = a->pal_made;
    g->at = at;
    g->length = SLOTS;
    g->lof = true;
    amiga_blit_reset(&a->blit);
}
