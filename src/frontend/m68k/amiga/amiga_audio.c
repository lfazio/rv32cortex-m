/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_audio.c - Paula's four voices: figure 5-8 of the Amiga Hardware
 * Reference Manual, arc by arc, and the text round it.
 *
 * Three things that the figure leaves to the text, or to nobody:
 *
 *   - "because of pipelining in Agnus, the first data word must be thrown
 *     away": the pointer goes back to the beginning after the word that is
 *     asked for with a restart, not before. So the word that a voice begins
 *     with is from wherever the pointer was, and the one after it is the
 *     sound's first; and a sound's last word, asked for with the counter at
 *     1, is what the restart comes with. The request for the second word "has
 *     already gone out" when the first arrives.
 *   - AUDxVOL is heard as soon as it is written. The figure has the counter
 *     that makes a volume of the bits loaded from it at each start.
 *   - a voice that modulates the next one is not heard itself.
 */
#include "amiga_audio.h"

#include <stddef.h>
#include <string.h>

#define ATTACH_VOLUME 0x01u
#define ATTACH_PERIOD 0x10u

static bool attached(const amiga_audio_t *a, uint32_t n, uint32_t what)
{
    return (a->attached & (what << n)) != 0u;
}

/* "No attach stuff or else attach volume." */
static bool napnav(const amiga_audio_t *a, uint32_t n)
{
    return attached(a, n, ATTACH_VOLUME) || !attached(a, n, ATTACH_PERIOD);
}

static uint32_t of_none(uint32_t v)
{
    return (v == 0u) ? 0x10000u : v;
}

/* ------------------------------------------------------------------ */
/* What is heard                                                       */
/* ------------------------------------------------------------------ */

/* "Channels 1 and 2 are connected to the left-side stereo output jack." */
static void listen(amiga_audio_t *a)
{
    a->level[0] = a->level[1] = 0;
    for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
        const amiga_voice_t *const v = &a->voice[n];
        const uint32_t byte = (v->state == AMIGA_VOICE_LOW) ? v->word : v->word >> 8;

        if (v->state != AMIGA_VOICE_HIGH && v->state != AMIGA_VOICE_LOW) {
            continue;
        }
        if (!attached(a, n, ATTACH_VOLUME) && !attached(a, n, ATTACH_PERIOD)) {
            a->level[(n == 1u || n == 2u) ? 0 : 1] +=
                (int32_t)(int8_t)(byte & 0xFFu) * (int32_t)v->volume;
        }
    }
}

void amiga_audio_flush(amiga_audio_t *a)
{
    if (a->have != 0u) {
        a->out(a->ctx, a->pairs, a->have);
    }
    a->have = 0u;
}

/* The board's: two stages that begin at 4 kHz and are 30 dB down at 12, as
 * the manual draws them (figure 5-5), and the capacitor before the plug, by
 * which a level that is held is silence. */
static int16_t through(amiga_audio_t *a, uint32_t side, int32_t v)
{
    int32_t *const low = a->low[side];

    v *= 256;
    if (a->filter) {
        /* 1 - e^-x, x being 2 pi times 5 kHz of a sample, in 4096ths */
        const int32_t x =
            (a->out_hz > 31416u) ? (int32_t)(31416u * 4096u / a->out_hz) : 4096;
        const int32_t part =
            x - x * x / 8192 + x * x / 4096 * x / 24576 - x * x / 4096 * x / 4096 * x / 98304;

        low[0] += (int32_t)((int64_t)(v - low[0]) * part / 4096);
        low[1] += (int32_t)((int64_t)(low[0] - low[1]) * part / 4096);
    } else {
        low[0] = low[1] = v;
    }
    a->held[side] += low[1] - a->held[side] / 1024;
    v = (low[1] - (int32_t)(a->held[side] / 1024)) / 128; /* two voices: 32,768 */
    if (v > 32767) {
        v = 32767;
    } else if (v < -32768) {
        v = -32768;
    }
    return (int16_t)v;
}

/* So many clocks of what is heard now. */
static void last(amiga_audio_t *a, uint64_t clocks)
{
    uint64_t left = clocks * a->out_hz; /* a sample being clock_hz */

    if (a->out == NULL || a->out_hz == 0u) {
        return; /* nobody would hear it */
    }
    while (left != 0u) {
        const uint32_t room = a->clock_hz - a->phase;
        const uint32_t part = (left < room) ? (uint32_t)left : room;

        for (uint32_t side = 0u; side < 2u; side++) {
            a->sum[side] += (int64_t)a->level[side] * part;
        }
        a->phase += part;
        left -= part;
        if (a->phase == a->clock_hz) {
            for (uint32_t side = 0u; side < 2u; side++) {
                a->pairs[2u * a->have + side] =
                    through(a, side, (int32_t)(a->sum[side] / (int64_t)a->clock_hz));
                a->sum[side] = 0;
            }
            a->phase = 0u;
            if (++a->have == AMIGA_AUDIO_OUT) {
                amiga_audio_flush(a);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* The figure                                                          */
/* ------------------------------------------------------------------ */

/* AUDxDR, and AUDxDSR with it at the sound's last word. */
static void ask(amiga_voice_t *v)
{
    v->request = true;
    v->restart = v->left == 1u;
}

/* The next one's volume or period, if that is what the word is for. */
static void to_next(amiga_audio_t *a, uint32_t n, uint32_t what)
{
    const uint16_t word = a->voice[n].data;

    if (!attached(a, n, what) || n + 1u == AMIGA_VOICES) {
        return;
    }
    amiga_audio_write(a, n + 1u, (what == ATTACH_VOLUME) ? 8u : 6u, word);
}

/* 000 or 101 or 011 to 010: the word that is there is begun. */
static void begin(amiga_audio_t *a, uint32_t n)
{
    amiga_voice_t *const v = &a->voice[n];

    v->state = AMIGA_VOICE_HIGH;
    v->word = v->data;
    v->until = a->at + of_none(v->period);
    if (v->on && napnav(a, n)) {
        ask(v);
    }
    to_next(a, n, ATTACH_VOLUME);
}

static void idle(amiga_voice_t *v)
{
    v->state = AMIGA_VOICE_IDLE;
    v->until = AMIGA_AUDIO_NEVER;
    v->request = false;
    v->say = false;
}

static void say(amiga_audio_t *a, uint32_t n)
{
    a->voice[n].say = false;
    a->irq(a->ctx, n);
}

/* The period is over. */
static void over(amiga_audio_t *a, uint32_t n)
{
    amiga_voice_t *const v = &a->voice[n];

    if (v->state == AMIGA_VOICE_HIGH) {
        v->state = AMIGA_VOICE_LOW;
        v->until = a->at + of_none(v->period);
        if (attached(a, n, ATTACH_PERIOD)) {
            if (v->say || !v->on) {
                say(a, n);
            }
            if (v->on) {
                ask(v);
            }
            to_next(a, n, ATTACH_PERIOD);
        }
    } else if (!v->on && a->pending(a->ctx, n)) {
        idle(v); /* nobody has answered the last interrupt */
    } else {
        const bool asks = napnav(a, n) && (v->say || !v->on);

        begin(a, n);
        if (asks) {
            say(a, n);
        }
    }
}

/* A word is there: AUDxDAT, whoever writes it. */
static void came(amiga_audio_t *a, uint32_t n, uint16_t word)
{
    amiga_voice_t *const v = &a->voice[n];

    v->data = word;
    switch (v->state) {
    case AMIGA_VOICE_IDLE:
        if (!v->on && !a->pending(a->ctx, n)) {
            begin(a, n);
            say(a, n);
        }
        break;
    case AMIGA_VOICE_FIRST: /* to be thrown away */
        v->state = AMIGA_VOICE_SECOND;
        ask(v); /* before it counts: it "has already gone out" */
        if (v->left != 1u) {
            v->left--;
        }
        say(a, n);
        break;
    case AMIGA_VOICE_SECOND:
        begin(a, n);
        break;
    default:
        if (v->on) {
            if (v->left == 1u) {
                v->left = of_none(v->length);
                v->say = true;
            } else {
                v->left--;
            }
        }
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

void amiga_audio_run(amiga_audio_t *a, uint64_t now)
{
    while (a->at < now) {
        uint64_t next = now;

        for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
            next = (a->voice[n].until < next) ? a->voice[n].until : next;
        }
        last(a, next - a->at);
        a->at = next;
        for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
            if (a->voice[n].until == next) {
                over(a, n);
            }
        }
        listen(a);
    }
}

uint64_t amiga_audio_next(const amiga_audio_t *a)
{
    uint64_t next = AMIGA_AUDIO_NEVER;

    for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
        const amiga_voice_t *const v = &a->voice[n];
        uint64_t at = v->until;

        if (at == AMIGA_AUDIO_NEVER || (v->on && !v->say)) {
            continue; /* a word has to come first */
        }
        if (v->state == AMIGA_VOICE_HIGH && !attached(a, n, ATTACH_PERIOD)) {
            at += of_none(v->period);
        }
        next = (at < next) ? at : next;
    }
    return next;
}

bool amiga_audio_turns(const amiga_audio_t *a, uint32_t voice)
{
    const amiga_voice_t *const v = &a->voice[voice];

    return v->request && (v->state == AMIGA_VOICE_FIRST || v->left == 1u);
}

/* ------------------------------------------------------------------ */
/* What is written, and Agnus                                          */
/* ------------------------------------------------------------------ */

void amiga_audio_write(amiga_audio_t *a, uint32_t voice, uint32_t reg, uint16_t w)
{
    amiga_voice_t *const v = &a->voice[voice & 3u];

    switch (reg) {
    case 0u:
        v->location = (v->location & 0xFFFFu) | (uint32_t)w << 16;
        break;
    case 2u:
        v->location = (v->location & 0xFFFF0000u) | w;
        break;
    case 4u:
        v->length = w;
        break;
    case 6u:
        v->period = w;
        break;
    case 8u:
        v->volume = ((w & 0x40u) != 0u) ? 64u : (uint8_t)(w & 0x3Fu);
        break;
    case 10u:
        came(a, voice & 3u, w);
        break;
    default:
        break;
    }
    listen(a);
}

void amiga_audio_dma(amiga_audio_t *a, uint32_t on)
{
    for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
        amiga_voice_t *const v = &a->voice[n];

        v->on = (on >> n & 1u) != 0u;
        if (v->on && v->state == AMIGA_VOICE_IDLE) {
            v->state = AMIGA_VOICE_FIRST;
            v->left = of_none(v->length);
            v->request = true;
            v->restart = true;
        } else if (!v->on && (v->state & 1u) != 0u && v->state != AMIGA_VOICE_LOW) {
            idle(v);
        }
    }
    listen(a);
}

bool amiga_audio_wants(amiga_audio_t *a, uint32_t voice, uint32_t *addr)
{
    amiga_voice_t *const v = &a->voice[voice & 3u];

    if (!v->request || !v->on) {
        return false;
    }
    *addr = v->pointer;
    v->pointer = v->restart ? v->location : v->pointer + 2u;
    v->request = false;
    return true;
}

void amiga_audio_word(amiga_audio_t *a, uint32_t voice, uint16_t w)
{
    came(a, voice & 3u, w);
    listen(a);
}

void amiga_audio_reset(amiga_audio_t *a, uint64_t now)
{
    for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
        amiga_voice_t *const v = &a->voice[n];

        memset(v, 0, sizeof(*v));
        idle(v);
    }
    a->attached = 0u;
    a->at = now;
    a->phase = 0u;
    a->sum[0] = a->sum[1] = 0;
    listen(a);
}
