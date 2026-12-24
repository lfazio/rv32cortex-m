/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_sound.c - the STE's DMA sound; the LMC1992 its sound goes through,
 * with the YM2149's; and the MICROWIRE bus that one is told things on.
 *
 * From Atari's "STE Developer Information Addendum", as M. Lodge published
 * it in 1991, and National Semiconductor's data sheet of the LMC1992.
 *
 * A frame is the bytes between two addresses. The chip fetches them a word
 * at a time into a FIFO of four, and plays them from there: a word is two
 * samples, left and right in stereo, one after the other in mono. **The
 * registers with the two addresses are for the next frame**, which starts
 * when the last word of this one is fetched, so nothing is heard between
 * two frames -- and a program hears of the end four words before the sound
 * does. It hears by a wire that is high while there is something to fetch:
 * timer A's input, and exclusive-ored with the monitor's on input 7.
 *
 * On the machine the FIFO is filled between two lines of the picture. Here
 * a word is fetched as soon as there is room for it, but that is worked out
 * late: when a register is asked for, at the end of a frame, with the
 * YM2149's sound, which this one is added to -- and every four lines, since
 * a program may write over what it knows has been played.
 */

#include "st.h"

#include <string.h>

#define ADDRESS 0x3FFFFEu
#define FIFO 4u
#define LATE 2048u /* cycles, four lines */
#define LOUDNESS 96 /* against the YM2149's 32700: not measured on one */

/* 8900, 8920 */
#define PLAY 0x01u
#define REPEAT 0x02u
#define MONO 0x80u
#define RATE 0x03u

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

/* The wire. */
static void active(st_t *s, bool on)
{
    mc68901_set_tai(&s->mfp, on);
    st_line(s, ST_LINE_MONO, s->mono == on);
}

/* The registers' addresses are in use from a frame's start, and whenever
 * there is no frame. */
static void next_frame(st_sound_t *d)
{
    d->at = d->base;
    d->until = d->end;
}

/* What there is room for. */
static void fetch(st_t *s)
{
    st_sound_t *const d = &s->sound;

    while (d->fetching && d->have < FIFO) {
        if (d->at != d->until) {
            d->fifo[(d->first + d->have) % FIFO] = (uint16_t)st_ram16(s, d->at);
            d->have++;
            d->at = (d->at + 2u) & ADDRESS;
        } else if ((d->control & REPEAT) != 0u) {
            /* A frame of nothing, over and over: a wire that stays high,
             * until there are other addresses. */
            next_frame(d);
            if (d->at == d->until) {
                return;
            }
            continue;
        }
        if (d->at == d->until) {
            d->frames++;
            active(s, false);
            next_frame(d);
            if ((d->control & REPEAT) != 0u) {
                active(s, true);
            } else {
                d->fetching = false;
                d->control &= (uint8_t)~PLAY;
            }
        }
    }
}

/* The same, and the first sample at once if none is being played. */
static void fetch_and_play(st_t *s)
{
    st_sound_t *const d = &s->sound;

    fetch(s);
    if (d->next == ST_NEVER && d->have != 0u) {
        d->half = false;
        d->next = st_now(s);
    }
}

/* From one sample to the next: 50066 Hz is a 160th of the clock. */
static uint32_t period(const st_sound_t *d)
{
    return 160u << (RATE - (d->mode & RATE));
}

/* The next sample, or silence once there is none. */
static void sample(st_t *s)
{
    st_sound_t *const d = &s->sound;

    if (d->half && (d->mode & MONO) != 0u) {
        d->out[0] = d->out[1] = (int8_t)d->word;
        d->half = false;
        return;
    }
    if (d->have == 0u) {
        d->out[0] = d->out[1] = 0;
        d->next = ST_NEVER;
        return;
    }
    d->word = d->fifo[d->first];
    d->first = (d->first + 1u) % FIFO;
    d->have--;
    fetch(s);
    d->out[0] = (int8_t)(d->word >> 8);
    d->half = (d->mode & MONO) != 0u;
    d->out[1] = d->half ? d->out[0] : (int8_t)d->word;
}

void st_sound_to(st_t *s, uint64_t when)
{
    st_sound_t *const d = &s->sound;

    while (d->next <= when) {
        const uint64_t at = d->next;

        sample(s);
        if (d->next != ST_NEVER) {
            d->next = at + period(d);
        }
    }
}

/* When the last word of this frame will be fetched, which is to the cycle,
 * or one before it if that is far. The FIFO is full, so each word taken out
 * of it is one fetched. */
static void expect(st_t *s)
{
    const st_sound_t *const d = &s->sound;
    const uint32_t left = ((d->until - d->at) & ADDRESS) / 2u;
    uint64_t when = ST_NEVER;

    if (d->fetching && left != 0u) {
        const bool mono = (d->mode & MONO) != 0u;
        const uint32_t word = period(d) * (mono ? 2u : 1u);
        const uint32_t few = LATE / word;

        when = d->next + ((d->half && mono) ? period(d) : 0u) +
               (uint64_t)word * ((left - 1u < few) ? left - 1u : few);
    }
    st_at(s, ST_EV_SOUND, when);
}

/* Up to now, the YM2149's first: its samples want this one's as it was. */
static void catch_up(st_t *s)
{
    st_psg_run(s);
    st_sound_to(s, st_now(s));
}

void st_sound_event(st_t *s)
{
    catch_up(s);
    expect(s);
}

static void control(st_t *s, uint8_t v)
{
    st_sound_t *const d = &s->sound;
    const bool on = (v & PLAY) != 0u;

    d->control = v & (PLAY | REPEAT);
    if (on && !d->fetching) {
        /* what is left of the frame before is heard first */
        d->fetching = true;
        active(s, true);
        fetch_and_play(s);
    } else if (!on) {
        d->have = 0u;
        d->next = ST_NEVER;
        d->out[0] = d->out[1] = 0;
        if (d->fetching) {
            d->fetching = false;
            next_frame(d);
            active(s, false);
        }
    }
}

/* ------------------------------------------------------------------ */
/* The LMC1992                                                         */
/* ------------------------------------------------------------------ */

/* So many times 2 dB down, of 32768. */
static int32_t down(uint32_t steps)
{
    static const uint16_t k[10] = {32768u, 26029u, 20675u, 16423u, 13045u,
                                   10362u, 8231u,  6538u,  5193u,  4125u};
    int32_t v = 32768;

    for (; steps >= 10u; steps -= 10u) {
        v /= 10; /* 20 dB */
    }
    return (int32_t)((int64_t)v * k[steps] / 32768);
}

/* A tone control's, 0 to 12 for -12 dB to 12, less one: what is added of
 * the part of the sound it is for. */
static int32_t tone(uint32_t v)
{
    static const int32_t k[13] = {-24537, -22406, -19723, -16345, -12093,
                                  -6739,  0,      8484,   19166,  32613,
                                  49541,  70854,  97684};

    return k[(v < 13u) ? v : 12u];
}

void st_sound_last(st_t *s, uint32_t part)
{
    st_sound_t *const d = &s->sound;

    d->sum[0] += (int64_t)d->out[0] * part;
    d->sum[1] += (int64_t)d->out[1] * part;
}

/* A filter's share of a sample: 2 pi of its frequency over the samples',
 * of 32768. */
static int32_t share(const st_t *s, uint32_t hz)
{
    const uint32_t of = (s->io.audio_hz != 0u) ? s->io.audio_hz : 48000u;
    const uint64_t w = (uint64_t)205887u * hz / of;

    return (int32_t)(w * 32768u / (32768u + w));
}

/*
 * Where the tone controls turn. They are shelves of the first order, at
 * 250 Hz and 4 kHz, which has them within a decibel of the data sheet's 12
 * at its 100 Hz and 10 kHz; the capacitors of the board that say so are
 * not known here. As much down is the same curve the other way up, whose
 * filter turns so much further off.
 */
static void turn(st_t *s)
{
    st_sound_t *const d = &s->sound;
    const int32_t bass = tone(d->bass);
    const int32_t treble = tone(d->treble);

    d->bass_at =
        share(s, (bass < 0) ? 250u * 32768u / (uint32_t)(32768 + bass) : 250u);
    d->treble_at = share(
        s, (treble < 0) ? 4000u * (uint32_t)(32768 + treble) / 32768u : 4000u);
}

/* One sample of each side: the chip's input, its two tone controls, its
 * volumes. */
void st_sound_mix(st_t *s, int32_t ym, int32_t out[2])
{
    st_sound_t *const d = &s->sound;
    const int32_t master = down(40u - ((d->master < 40u) ? d->master : 40u));

    /* its input 1 has the YM2149's sound on it, and 2 has not; 0 is
     * documented as input 1's, 12 dB down */
    ym = (d->input == 1u) ? ym : (d->input == 0u) ? ym / 4 : 0;
    for (uint32_t i = 0u; i < 2u; i++) {
        const int32_t in = (int32_t)(d->sum[i] * LOUDNESS / ST_HZ) + ym;
        int64_t v;

        d->sum[i] = 0;

        d->low[i] +=
            (int32_t)(((int64_t)in * 256 - d->low[i]) * d->bass_at / 32768);
        d->mid[i] +=
            (int32_t)(((int64_t)in * 256 - d->mid[i]) * d->treble_at / 32768);
        v = in + ((int64_t)(d->low[i] / 256) * tone(d->bass) +
                  (int64_t)(in - d->mid[i] / 256) * tone(d->treble)) /
                     32768;
        v = v * master / 32768;
        v = v * down(20u - ((d->side[i] < 20u) ? d->side[i] : 20u)) / 32768;
        out[i] = (v > 32767) ? 32767 : (v < -32768) ? -32768 : (int32_t)v;
    }
}

/* Its commands, once its address has gone by: three bits and six. */
static void command(st_t *s, uint32_t v)
{
    st_sound_t *const d = &s->sound;
    const uint8_t data = v & 0x3Fu;

    switch ((v >> 6) & 7u) {
    case 0u:
        d->input = data & 3u;
        break;
    case 1u:
        d->bass = data & 15u;
        turn(s);
        break;
    case 2u:
        d->treble = data & 15u;
        turn(s);
        break;
    case 3u:
        d->master = data;
        break;
    case 4u:
        d->side[1] = data & 31u;
        break;
    case 5u:
        d->side[0] = data & 31u;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* MICROWIRE                                                           */
/* ------------------------------------------------------------------ */

#define SHIFT_CYCLES 8u /* a bit: sixteen take 16 us */

/*
 * The bits of the data that the mask has go out, the highest first. The
 * first two are a device's address, the last nine its command, and it does
 * not look at any between.
 */
static void send(st_t *s)
{
    const st_sound_t *const d = &s->sound;
    uint32_t bits = 0u;
    uint32_t n = 0u;

    for (uint32_t i = 16u; i-- > 0u;) {
        if ((d->wire_mask >> i & 1u) != 0u) {
            bits = (bits << 1) | (d->wire_data >> i & 1u);
            n++;
        }
    }
    if (n >= 11u && (bits >> (n - 2u)) == 2u) {
        command(s, bits);
    }
}

/*
 * The mask goes round once while it does, and is as it was: that is how
 * the Compendium says to wait. The data goes out and leaves nothing: TOS
 * 2.06 waits for zero, with a one below the command that the mask leaves
 * out, for it to be the last to go. (Lodge has them both come back.)
 */
static uint32_t on_the_wire(const st_t *s, uint16_t v, bool round)
{
    const uint64_t until = s->sound.wire_until;
    const uint32_t left =
        (until > st_now(s)) ? (uint32_t)(until - st_now(s)) : 0u;
    const uint32_t n = 16u - (left + SHIFT_CYCLES - 1u) / SHIFT_CYCLES;

    return (((uint32_t)v << n) | (round ? (uint32_t)v >> (16u - n) : 0u)) &
           0xFFFFu;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/* An address is three, of a byte: high, middle, low, on odd addresses. */
static uint32_t *address_of(st_sound_t *d, uint32_t reg, uint32_t *shift)
{
    uint32_t *const k[3] = {&d->base, &d->at, &d->end};
    const uint32_t i = (reg - 2u) / 2u;

    *shift = 8u * (2u - i % 3u);
    return k[i / 3u];
}

void st_sound_reset(st_t *s)
{
    st_sound_t *const d = &s->sound;
    const st_sound_t was = *d;

    memset(d, 0, sizeof(*d));
    d->next = ST_NEVER;
    /*
     * The RESET line does not reach the LMC1992. Its own power-up leaves
     * it at the lowest volume, for a ROM to turn up; it begins here as a
     * ROM leaves it, so that with an ST's something is heard.
     */
    if (was.set_up) {
        d->input = was.input;
        d->bass = was.bass;
        d->treble = was.treble;
        d->master = was.master;
        d->side[0] = was.side[0];
        d->side[1] = was.side[1];
    } else {
        d->input = 1u;
        d->bass = d->treble = 6u;
        d->master = 40u;
        d->side[0] = d->side[1] = 20u;
    }
    d->set_up = true;
    turn(s);
    st_at(s, ST_EV_SOUND, ST_NEVER);
    if (s->ste) {
        active(s, false);
    }
}

bool st_sound_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out)
{
    st_sound_t *const d = &s->sound;
    uint32_t v = 0u;

    if (!s->ste || reg >= 0x40u) {
        return false;
    }
    catch_up(s);
    if (reg < 2u) {
        v = d->control;
    } else if (reg < 0x14u) {
        uint32_t shift;
        const uint32_t *const a = address_of(d, reg & ~1u, &shift);

        v = (*a >> shift) & 0xFFu;
    } else if ((reg & ~1u) == 0x20u) {
        v = d->mode;
    } else if ((reg & ~1u) == 0x22u) {
        v = on_the_wire(s, d->wire_data, false);
    } else if ((reg & ~1u) == 0x24u) {
        v = on_the_wire(s, d->wire_mask, true);
    }
    *out = (size == 2u) ? v : ((reg & 1u) == 0u) ? v >> 8 : v & 0xFFu;
    return true;
}

bool st_sound_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v)
{
    st_sound_t *const d = &s->sound;
    const bool low = size == 2u || (reg & 1u) != 0u;
    const uint8_t byte = (uint8_t)v;

    if (!s->ste || reg >= 0x40u) {
        return false;
    }
    catch_up(s);
    if (reg >= 0x22u && reg < 0x26u) {
        uint16_t *const w = (reg < 0x24u) ? &d->wire_data : &d->wire_mask;

        *w = (size == 2u) ? (uint16_t)v
             : low        ? (uint16_t)((*w & 0xFF00u) | byte)
                          : (uint16_t)((*w & 0xFFu) | (byte << 8));
        if (reg < 0x24u) {
            d->wire_until = st_now(s) + 16u * SHIFT_CYCLES;
            send(s);
        }
        return true;
    }
    if (!low) {
        return true; /* the high half of a register of eight bits */
    }
    reg &= ~1u;
    if (reg == 0u) {
        control(s, byte);
    } else if (reg == 0x20u) {
        d->mode = byte & (MONO | RATE);
    } else if (reg < 0x14u && (reg < 8u || reg >= 0xEu)) {
        uint32_t shift;
        uint32_t *const a = address_of(d, reg, &shift);

        *a = ((*a & ~(0xFFu << shift)) | ((uint32_t)byte << shift)) & ADDRESS;
        if (!d->fetching) {
            next_frame(d);
        } else if (d->at == d->until) {
            fetch_and_play(s);
        }
    }
    expect(s);
    return true;
}
