/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_psg.c - the YM2149: its sound, and its port A, which is where an ST
 * keeps the lines nothing else had room for: the floppy drive and side,
 * RS-232's RTS and DTR, the printer's strobe.
 *
 * The sound is made a tick at a time, eight periods of its 2 MHz clock,
 * which is the unit all of its counters count in, and up to the moment
 * whenever a register is written. That is what a sampled sound needs: it
 * is a volume register written ten thousand times a second, and is heard
 * only if each write is where it was in time. A sample for the platform is
 * the average of what the chip put out while it lasted.
 *
 * On the board the three outputs are one wire; here they are added, where
 * the chip's own transistors make three loud channels less than three
 * times one.
 */

#include "st.h"

#include <string.h>

enum {
    NOISE_PERIOD = 6,
    MIXER = 7,
    VOLUME = 8,
    ENVELOPE_PERIOD = 11,
    SHAPE = 13,
    PORT_A = 14,
    PORT_B = 15
};

#define TICK 32u /* cycles: the chip has a quarter of the clock */

/* ------------------------------------------------------------------ */
/* The sound                                                           */
/* ------------------------------------------------------------------ */

/*
 * The converter has 32 levels of 1.5 dB, a quarter of a halving each; a
 * volume register, of four bits, has every other one. 10900 is a third of
 * a sample's range.
 */
static const uint16_t k_level[32] = {
    0u,    60u,   71u,   84u,   100u,  119u,  142u,  168u,  200u,  238u,  283u,
    337u,  401u,  476u,  567u,  674u,  801u,  953u,  1133u, 1348u, 1603u, 1906u,
    2266u, 2695u, 3205u, 3811u, 4532u, 5390u, 6410u, 7622u, 9065u, 10780u};

/*
 * An envelope's level, 32 steps to a ramp. The shape is four bits:
 * continue, attack, alternate, hold. It goes one ramp, up if `attack`; then
 * without `continue` it is silent; with it, again, the other way at each if
 * `alternate`, or with `hold` stays where it ended -- at the other end, if
 * `alternate` too.
 */
static uint32_t envelope(uint8_t shape, uint32_t step)
{
    const bool up = (shape & 4u) != 0u;
    const uint32_t ramp = step / 32u;
    const uint32_t in = step % 32u;

    if (ramp == 0u) {
        return up ? in : 31u - in;
    }
    if ((shape & 8u) == 0u) {
        return 0u;
    }
    if ((shape & 1u) != 0u) {
        return (up != ((shape & 2u) != 0u)) ? 31u : 0u;
    }
    return (up != ((shape & 2u) != 0u && (ramp & 1u) != 0u)) ? in : 31u - in;
}

static uint32_t period(const st_psg_t *p, uint32_t low, uint32_t high)
{
    const uint32_t v = p->reg[low] | ((uint32_t)high << 8);

    return (v != 0u) ? v : 1u;
}

/* One tick: the counters, and what the three channels put out after it. */
static uint32_t tick(st_psg_t *p)
{
    const uint8_t mixer = p->reg[MIXER];
    uint32_t sum = 0u;

    for (uint32_t i = 0u; i < 3u; i++) {
        if (++p->tone[i] >= period(p, 2u * i, p->reg[2u * i + 1u])) {
            p->tone[i] = 0u;
            p->high ^= (uint8_t)(1u << i);
        }
    }
    if (++p->noise >= 2u * period(p, NOISE_PERIOD, 0u)) {
        p->noise = 0u;
        /* seventeen bits, the first and the fourth fed back */
        p->shift =
            (p->shift >> 1) | (((p->shift ^ (p->shift >> 3)) & 1u) << 16);
    }
    if (++p->envelope >=
        period(p, ENVELOPE_PERIOD, p->reg[ENVELOPE_PERIOD + 1])) {
        p->envelope = 0u;
        /* two ramps say all there is: 32 to 95 over again */
        p->step = (p->step < 95u) ? p->step + 1u : 32u;
    }
    for (uint32_t i = 0u; i < 3u; i++) {
        const bool tone = ((p->high | mixer) >> i & 1u) != 0u;
        const bool noise = ((p->shift & 1u) | (mixer >> (3u + i) & 1u)) != 0u;

        if (tone && noise) {
            const uint8_t v = p->reg[VOLUME + i];

            sum += k_level[(v & 0x10u) != 0u ? envelope(p->reg[SHAPE], p->step)
                           : (v & 15u) != 0u ? 2u * v + 1u
                                             : 0u];
        }
    }
    return sum;
}

void st_psg_flush(st_t *s)
{
    st_psg_t *const p = &s->psg;

    if (p->have != 0u && s->io.audio != NULL) {
        s->io.audio(s->io.audio_ctx, p->out, p->have);
    }
    p->have = 0u;
}

/* The machine's other sound, which this one is added to. */
static const st_digital_t *digital_of(const st_t *s)
{
    static const st_digital_t k_none;
    static const st_digital_t k_ste = {st_sound_to, st_sound_last, st_sound_mix};

    if (s->board != NULL && s->board->sound != NULL) {
        return s->board->sound;
    }
    return s->ste ? &k_ste : &k_none;
}

void st_psg_run(st_t *s)
{
    st_psg_t *const p = &s->psg;
    const st_digital_t *const digital = digital_of(s);
    const uint32_t hz = s->io.audio_hz;

    if (s->io.audio == NULL || hz == 0u) {
        return; /* nobody would hear it */
    }
    for (; p->at + TICK <= st_now(s); p->at += TICK) {
        const uint32_t level = tick(p);
        uint32_t left = TICK * hz; /* of the tick, a sample being ST_HZ */

        if (digital->to != NULL) {
            digital->to(s, p->at);
        }
        while (left != 0u) {
            const uint32_t room = ST_HZ - p->phase;
            const uint32_t part = (left < room) ? left : room;

            p->sum += (uint64_t)level * part;
            if (digital->last != NULL) {
                digital->last(s, part);
            }
            p->phase += part;
            left -= part;
            if (p->phase == ST_HZ) {
                const int32_t v = (int32_t)(p->sum / ST_HZ);
                int32_t out[2];

                /* The board's capacitor: a level held is silence. */
                p->level += (v * 256 - p->level) / 1024;
                out[0] = out[1] = v - p->level / 256;
                p->heard = (int16_t)out[0];
                if (digital->mix != NULL) {
                    digital->mix(s, out[0], out);
                }
                p->out[2u * p->have] = (int16_t)out[0];
                p->out[2u * p->have + 1u] = (int16_t)out[1];
                p->phase = 0u;
                p->sum = 0u;
                if (++p->have == ST_AUDIO) {
                    st_psg_flush(s);
                }
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* The registers                                                       */
/* ------------------------------------------------------------------ */

void st_psg_reset(st_t *s)
{
    memset(&s->psg, 0, sizeof(s->psg));
    s->psg.shift = 1u;
    s->psg.at = st_now(s);
    /* The ports are inputs until register 7 says otherwise, and an input
     * nothing drives is high: no drive selected. */
    s->psg.reg[PORT_A] = 0xFFu;
    s->psg.reg[PORT_B] = 0xFFu;
}

uint8_t st_psg_read(st_t *s, uint32_t reg)
{
    if ((reg & 2u) != 0u) {
        return 0xFFu;
    }
    return (s->psg.select < 16u) ? s->psg.reg[s->psg.select] : 0xFFu;
}

void st_psg_write(st_t *s, uint32_t reg, uint8_t v)
{
    /* What each register holds; the other bits read as zero. */
    static const uint8_t k_bits[16] = {0xFFu, 0x0Fu, 0xFFu, 0x0Fu, 0xFFu, 0x0Fu,
                                       0x1Fu, 0xFFu, 0x1Fu, 0x1Fu, 0x1Fu, 0xFFu,
                                       0xFFu, 0x0Fu, 0xFFu, 0xFFu};
    st_psg_t *const p = &s->psg;

    if ((reg & 2u) == 0u) {
        p->select = v; /* above 15 selects none (data sheet) */
    } else if (p->select < 16u) {
        st_psg_run(s);
        p->reg[p->select] = v & k_bits[p->select];
        if (p->select == PORT_A && s->board != NULL && s->board->port != NULL) {
            s->board->port(s, p->reg[PORT_A]);
        }
        if (p->select == SHAPE) {
            p->step = 0u; /* written, it begins again, the same or not */
            p->envelope = 0u;
        }
    }
}

st_drive_t *st_psg_drive(st_t *s, uint32_t *side)
{
    const uint8_t port = s->psg.reg[PORT_A];

    *side = ((port & 1u) == 0u) ? 1u : 0u;
    if ((port & 2u) == 0u) {
        return &s->fdc.drive[0];
    }
    if ((port & 4u) == 0u) {
        return &s->fdc.drive[1];
    }
    return NULL;
}
