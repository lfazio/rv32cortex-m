/* SPDX-License-Identifier: Apache-2.0 */
/*
 * falcon_sound.c - the Falcon's sound: a matrix of four sources and four
 * receivers, whose wires carry eight words of 16 bits to a sample's time.
 *
 *     sources    0 the playing DMA   1 the DSP   2 the connector   3 the ADC
 *     receivers    the recording DMA   the DSP     the connector     the DAC
 *
 * Each source has a clock, one of two crystals divided by 256 and a register,
 * and puts out a word an eighth of a sample; each receiver takes the words of
 * the source it was given. Nothing is on the connector, and no microphone:
 * what the ADC hears is silence, or the YM2149 if that is chosen.
 *
 * Between the DMA and the DSP there is another way, a word when the other end
 * is ready for one, as fast as the DMA goes.
 *
 * A DMA channel is an STE's (st_sound.c) with a longer FIFO: its registers'
 * addresses are for the next frame, which begins when the last word of this
 * one is fetched, and a program hears of that by timer A's input and the
 * MFP's input 7.
 *
 * All of it is worked out late, a word at a time and in order, with the DSP
 * run up to each word it sends or gets.
 */

#include "falcon.h"

#include <string.h>

#define VGA_HZ 25175000u
#define ADDRESS 0xFFFFFEu
#define LATE (4u * 2048u) /* of FALCON_HZ, four lines of a television */

enum { PLAYING, DSP, CONNECTOR, ADC, SOURCES };

/* 8900: what a channel does, four bits above for the recording one's; and
 * which of the two each interrupt is about. */
#define ON 0x01u
#define REPEAT 0x02u
#define THE_OTHER 0x80u
/* 8920 */
#define MONO 0x80u
#define SIXTEEN 0x40u
/* 8936 */
#define ADD_ADC 0x01u
#define ADD_MATRIX 0x02u
/* 8938: the YM2149 on the ADC's left, and right */
#define YM_LEFT 0x200u
#define YM_RIGHT 0x100u

/* The DSP's port C and its serial interface, as this end sees them. */
#define SC1 0x010u
#define SRD 0x080u
#define STD 0x100u
#define CRB_RE 0x2000u
#define CRB_TE 0x1000u
#define SSI_EMPTY 0x40u /* what is to be sent was not written */
#define SSI_FULL 0x80u /* what was received was not read */

/* ------------------------------------------------------------------ */
/* The DMA channels                                                    */
/* ------------------------------------------------------------------ */

static uint32_t options(const falcon_sound_t *d, const falcon_channel_t *c)
{
    return (c == &d->record) ? d->control >> 4 : d->control;
}

/* The two wires: high while the channel they are about moves a frame. */
static void wires(falcon_t *f)
{
    const falcon_sound_t *const d = &f->sound;
    const uint32_t on = (d->play.going ? 1u : 0u) | (d->record.going ? 2u : 0u);
    const bool input7 = ((d->control >> 8) & on & 3u) != 0u;

    mc68901_set_tai(&f->s->mfp, ((d->control >> 10) & on & 3u) != 0u);
    st_line(f->s, ST_LINE_MONO, (f->monitor == MONITOR_MONO) == input7);
}

static void next_frame(falcon_channel_t *c)
{
    c->at = c->base;
    c->until = c->end;
}

/* A frame's last word is in the chip: the program hears of it, and the next
 * begins or none does. */
static void frame_ends(falcon_t *f, falcon_channel_t *c)
{
    falcon_sound_t *const d = &f->sound;

    f->s->sound.frames++;
    c->going = false;
    wires(f);
    next_frame(c);
    if ((options(d, c) & REPEAT) != 0u) {
        c->going = true;
        wires(f);
    } else {
        d->control &= (uint16_t)~((c == &d->record) ? ON << 4 : ON);
    }
}

/* What there is room for. */
static void fetch(falcon_t *f)
{
    falcon_channel_t *const c = &f->sound.play;

    while (c->going && c->have < FALCON_FIFO) {
        if (c->at == c->until) { /* a frame of nothing: until it has another */
            next_frame(c);
            if (c->at == c->until) {
                return;
            }
        }
        c->fifo[(c->first + c->have) % FALCON_FIFO] = (uint16_t)st_ram16(f->s, c->at);
        c->have++;
        c->at = (c->at + 2u) & ADDRESS;
        if (c->at == c->until) {
            frame_ends(f, c);
        }
    }
}

/* The next word to play, or silence. */
static uint16_t take(falcon_t *f)
{
    falcon_channel_t *const c = &f->sound.play;
    uint16_t v = 0u;

    if (c->have != 0u) {
        v = c->fifo[c->first];
        c->first = (c->first + 1u) % FALCON_FIFO;
        c->have--;
        fetch(f);
    }
    return v;
}

/* A word that was recorded goes straight to memory. */
static void store(falcon_t *f, uint16_t v)
{
    falcon_channel_t *const c = &f->sound.record;
    st_t *const s = f->s;

    if (!c->going) {
        return;
    }
    if (c->at == c->until) {
        next_frame(c);
        if (c->at == c->until) {
            return;
        }
    }
    if (c->at + 2u <= s->ram_size) {
        s->ram[c->at] = (uint8_t)(v >> 8);
        s->ram[c->at + 1u] = (uint8_t)v;
#if EMU_HAVE_JIT
        m68k_code_wrote(s->cpu, c->at, 2u);
#endif
    }
    c->at = (c->at + 2u) & ADDRESS;
    if (c->at == c->until) {
        frame_ends(f, c);
    }
}

/* ------------------------------------------------------------------ */
/* Clocks                                                              */
/* ------------------------------------------------------------------ */

/* The source that a receiver takes: 8932's four fields. */
static uint32_t source_of(const falcon_sound_t *d, uint32_t receiver)
{
    static const uint8_t k_at[SOURCES] = {1u, 5u, 9u, 13u};

    return (d->to >> k_at[receiver]) & 3u;
}

/* The DSP's receiver is one, and is there: a word has somewhere to go. */
static bool dsp_hears(const falcon_t *f)
{
    return (f->dsp.pcc & SRD) != 0u && (f->dsp.crb & CRB_RE) != 0u;
}

/* A word of the playing DMA's goes when the DSP asks, not by a clock. */
static bool play_waits(const falcon_t *f)
{
    const falcon_sound_t *const d = &f->sound;

    return (d->from & 1u) == 0u && source_of(d, DSP) == PLAYING && dsp_hears(f);
}

static bool record_waits(const falcon_t *f)
{
    const falcon_sound_t *const d = &f->sound;

    return (d->to & 1u) == 0u && source_of(d, PLAYING) == DSP &&
           d->record.going && (f->dsp.pcc & STD) != 0u;
}

/* A line of port C that the DSP drives itself says whether it is ready;
 * otherwise its registers do. */
static bool dsp_ready(const falcon_t *f)
{
    const dsp56001_t *const p = &f->dsp;
    const bool by_hand = (p->pcc & SC1) == 0u && (p->pcddr & SC1) != 0u;

    return (p->ssisr & SSI_FULL) == 0u && (!by_hand || (p->pcd & SC1) != 0u);
}

/*
 * The time of a source's next word. A frame is 256 of the crystal's clocks,
 * times the divider and one; with no divider it is an STE's rates, which come
 * from the other crystal whatever was chosen. Nothing is on the connector, so
 * its clock does not run either.
 */
static void step(falcon_t *f, uint32_t source)
{
    const falcon_sound_t *const d = &f->sound;
    static const uint8_t k_clock[SOURCES] = {1u, 5u, 9u, 13u};
    falcon_lane_t *const l = &f->sound.lane[source];
    const uint32_t clock = (d->from >> k_clock[source]) & 3u;
    const uint32_t by = d->prescale & 15u;
    uint64_t all;

    if ((source == PLAYING && play_waits(f)) || (source == DSP && record_waits(f))) {
        l->slot = 0u;
        l->next += 64u; /* two microseconds: a megabyte in a second */
        return;
    }
    l->slot = (uint8_t)((l->slot + 1u) & 7u);
    if (by == 0u) {
        l->next += 80u << (3u - (d->mode & 3u)); /* 640 of 8 MHz, at most, a frame */
    } else if (clock == 0u) {
        all = l->rest + (uint64_t)(32u * (by + 1u)) * FALCON_HZ;
        l->next += all / VGA_HZ;
        l->rest = (uint32_t)(all % VGA_HZ);
    } else {
        l->next += 32u * (by + 1u);
    }
}

/* Whether anybody would notice this source's words. */
static bool wanted(const falcon_t *f, uint32_t source)
{
    const falcon_sound_t *const d = &f->sound;
    const uint32_t clock = (d->from >> (4u * source + 1u)) & 3u;

    if (source == CONNECTOR || clock == 1u || clock == 3u) {
        return false;
    }
    if (source == PLAYING && (d->play.going || d->play.have != 0u)) {
        return true;
    }
    return (source == DSP && (f->dsp.pcc & 0x1F8u) != 0u) ||
           (source_of(d, DSP) == source && dsp_hears(f)) ||
           (source_of(d, PLAYING) == source && d->record.going) ||
           (source_of(d, ADC) == source && (d->out[0] != 0 || d->out[1] != 0));
}

/* ------------------------------------------------------------------ */
/* The matrix                                                          */
/* ------------------------------------------------------------------ */

static uint16_t loud(int32_t v)
{
    return (uint16_t)((v > 32767) ? 32767 : (v < -32768) ? -32768 : v);
}

/* The playing DMA's word for this eighth. Its frame is taken whole. */
static uint16_t played(falcon_t *f, uint32_t slot)
{
    falcon_sound_t *const d = &f->sound;

    if (slot == 0u) {
        const uint32_t pairs = ((d->mode >> 8) & 3u) + 1u;

        memset(d->frame, 0, sizeof(d->frame));
        for (uint32_t i = 0u; i < pairs; i++) {
            if ((d->mode & SIXTEEN) != 0u) {
                d->frame[2u * i] = take(f);
                d->frame[2u * i + 1u] = take(f);
            } else if ((d->mode & MONO) != 0u) {
                /* a word is two samples of it */
                d->pair = d->second ? (uint16_t)(d->pair << 8) : take(f);
                d->second = !d->second;
                d->frame[2u * i] = d->frame[2u * i + 1u] = d->pair & 0xFF00u;
            } else {
                const uint16_t v = take(f);

                d->frame[2u * i] = v & 0xFF00u;
                d->frame[2u * i + 1u] = (uint16_t)(v << 8);
            }
        }
    }
    return d->frame[slot];
}

/* The YM2149's, if the ADC listens to it; it has a gain of its own. */
static uint16_t heard(const falcon_t *f, uint32_t slot)
{
    const falcon_sound_t *const d = &f->sound;

    if (slot >= 2u || (d->input & ((slot == 0u) ? YM_LEFT : YM_RIGHT)) == 0u) {
        return 0u;
    }
    return loud(f->s->psg.heard);
}

/* A word gets to whoever takes it. */
static void deliver(falcon_t *f, uint32_t source, uint32_t slot, uint16_t v)
{
    falcon_sound_t *const d = &f->sound;

    if (source_of(d, DSP) == source) {
        dsp56001_ssi_receive(&f->dsp, (uint32_t)v << 8, slot == 0u);
    }
    if (source_of(d, PLAYING) == source &&
        slot < 2u * (((d->adder >> 8) & 3u) + 1u)) {
        store(f, v);
    }
    if (source_of(d, ADC) == source && slot / 2u == ((d->mode >> 12) & 3u)) {
        d->half[slot & 1u] = (int16_t)v;
        if ((slot & 1u) != 0u) {
            d->out[0] = d->half[0];
            d->out[1] = d->half[1];
        }
    }
}

/* One word of a source's. */
static void word(falcon_t *f, uint32_t source)
{
    falcon_sound_t *const d = &f->sound;
    const uint32_t slot = d->lane[source].slot;
    uint32_t v = 0u;

    switch (source) {
    case PLAYING:
        if (play_waits(f)) {
            if (d->play.have != 0u && dsp_ready(f)) {
                dsp56001_ssi_receive(&f->dsp, (uint32_t)take(f) << 8, true);
            }
            return;
        }
        deliver(f, source, slot, played(f, slot));
        break;
    case DSP:
        if (record_waits(f)) {
            if ((f->dsp.ssisr & SSI_EMPTY) == 0u && dsp56001_ssi_send(&f->dsp, &v, true)) {
                store(f, (uint16_t)(v >> 8));
            }
            return;
        }
        if (!dsp56001_ssi_send(&f->dsp, &v, slot == 0u)) {
            v = 0u;
        }
        deliver(f, source, slot, (uint16_t)(v >> 8));
        break;
    default:
        deliver(f, source, slot, heard(f, slot));
        break;
    }
}

/* The source whose word is the next, or SOURCES. */
static uint32_t soonest(const falcon_t *f)
{
    const falcon_lane_t *const l = f->sound.lane;
    uint32_t who = SOURCES;

    for (uint32_t i = 0u; i < SOURCES; i++) {
        if (l[i].next != ST_NEVER && (who == SOURCES || l[i].next < l[who].next)) {
            who = i;
        }
    }
    return who;
}

/* Which clocks run, after something they depend on moved: one that begins to
 * starts a frame. */
static void start_clocks(falcon_t *f, uint64_t now)
{
    for (uint32_t i = 0u; i < SOURCES; i++) {
        falcon_lane_t *const l = &f->sound.lane[i];

        if (!wanted(f, i)) {
            if (l->slot == 0u) {
                l->next = ST_NEVER;
            }
        } else if (l->next == ST_NEVER) {
            l->next = now;
            l->rest = 0u;
            l->slot = 0u;
        }
    }
}

/* Every word up to `when`, and the DSP with them; not the DSP beyond. */
static void run_to(falcon_t *f, uint64_t when)
{
    uint32_t who;

    start_clocks(f, when);
    while ((who = soonest(f)) != SOURCES && f->sound.lane[who].next <= when) {
        falcon_dsp_to(f, f->sound.lane[who].next);
        word(f, who);
        step(f, who);
        start_clocks(f, f->sound.lane[who].next);
    }
}

/* ------------------------------------------------------------------ */
/* When something will be heard of                                     */
/* ------------------------------------------------------------------ */

/* The last word of the frame that is being played, no sooner than it is, or
 * one of the next few lines'. */
static void expect(falcon_t *f)
{
    const falcon_sound_t *const d = &f->sound;
    const uint32_t who = soonest(f);
    uint64_t when = ST_NEVER;

    if (who != SOURCES) {
        const uint64_t now = falcon_now(f);

        when = now + LATE;
        for (uint32_t i = 0u; i < 2u; i++) {
            const falcon_channel_t *const c = (i == 0u) ? &d->play : &d->record;
            const uint32_t left = (c->until - c->at) & ADDRESS;

            /* a word takes 64 periods at the soonest */
            if (c->going && left != 0u && left / 2u < LATE / 64u) {
                const uint64_t at = now + (left / 2u) * 64u;

                when = (at < when) ? at : when;
            }
        }
        when = (when + 3u) / 4u;
    }
    falcon_at(f, FALCON_EV_SOUND, when);
}

/* The YM2149's first: its samples want this one's as it was. */
void falcon_sound_run(falcon_t *f)
{
    st_psg_run(f->s);
    run_to(f, falcon_now(f));
    falcon_dsp_to(f, falcon_now(f));
}

void falcon_sound_event(falcon_t *f)
{
    falcon_sound_run(f);
    expect(f);
}

/* ------------------------------------------------------------------ */
/* The DAC                                                             */
/* ------------------------------------------------------------------ */

/* So many times 1.5 dB, of 4096, down and up. */
static int32_t down(uint32_t steps)
{
    static const uint16_t k[16] = {4096u, 3446u, 2900u, 2440u, 2053u, 1727u,
                                   1453u, 1223u, 1029u, 866u,  728u,  613u,
                                   516u,  434u,  365u,  307u};

    return k[steps & 15u];
}

static int32_t up(uint32_t steps)
{
    static const uint16_t k[16] = {4096u,  4868u,  5786u,  6876u,  8173u,  9713u,
                                   11544u, 13720u, 16306u, 19380u, 23033u, 27375u,
                                   32535u, 38667u, 45955u, 54617u};

    return k[steps & 15u];
}

static void sound_to(st_t *s, uint64_t when)
{
    run_to(falcon_of(s), 4u * when);
}

static void sound_last(st_t *s, uint32_t part)
{
    falcon_sound_t *const d = &falcon_of(s)->sound;

    d->sum[0] += (int64_t)d->out[0] * part;
    d->sum[1] += (int64_t)d->out[1] * part;
}

/*
 * What the adder is told to add, and the two attenuators. The YM2149 comes
 * by the ADC, whose gain TOS has at the middle; at that it is here as loud
 * as an ST's, and a word's whole range is three fourths of the platform's.
 */
static void sound_mix(st_t *s, int32_t ym, int32_t out[2])
{
    falcon_sound_t *const d = &falcon_of(s)->sound;

    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t side = 4u * (1u - i); /* the left is the higher half */
        int64_t v = 0;

        if ((d->adder & ADD_MATRIX) != 0u) {
            v = d->sum[i] / ST_HZ * 3 / 4;
        }
        if ((d->adder & ADD_ADC) != 0u &&
            (d->input & ((i == 0u) ? YM_LEFT : YM_RIGHT)) != 0u) {
            v += (int64_t)ym * up(d->input >> side) / up(8u);
        }
        d->sum[i] = 0;
        v = v * down(d->volume >> (side + 4u)) / 4096;
        out[i] = (int16_t)loud((int32_t)v);
    }
}

const st_digital_t falcon_digital = {sound_to, sound_last, sound_mix};

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/* An address is three bytes: high, middle, low, on odd addresses; whose, by
 * a bit of the control register. */
static uint32_t *address_of(falcon_sound_t *d, uint32_t off, uint32_t *shift)
{
    falcon_channel_t *const c =
        ((d->control & THE_OTHER) != 0u) ? &d->record : &d->play;
    uint32_t *const k[3] = {&c->base, &c->at, &c->end};
    const uint32_t i = (off - 2u) / 2u;

    *shift = 8u * (2u - i % 3u);
    return k[i / 3u];
}

/* A channel begins, or is stopped where it is. */
static void channel(falcon_t *f, falcon_channel_t *c)
{
    const bool on = (options(&f->sound, c) & ON) != 0u;

    if (on && !c->going) {
        next_frame(c);
        c->going = true;
        fetch(f);
    } else if (!on) {
        c->going = false;
        c->have = 0u;
        next_frame(c);
    }
}

static uint16_t *kept(falcon_sound_t *d, uint32_t off)
{
    switch (off) {
    case 0x22u:
        return &d->wire[0];
    case 0x24u:
        return &d->wire[1];
    case 0x30u:
        return &d->from;
    case 0x32u:
        return &d->to;
    case 0x34u:
        return &d->prescale;
    case 0x36u:
        return &d->adder;
    case 0x38u:
        return &d->input;
    case 0x3Au:
        return &d->volume;
    case 0x40u:
        return &d->pins;
    case 0x42u:
        return &d->pins_out;
    default:
        return NULL;
    }
}

void falcon_sound_reset(falcon_t *f)
{
    falcon_sound_t *const d = &f->sound;

    memset(d, 0, sizeof(*d));
    d->control = 0x0500u; /* the two interrupts are the playing channel's */
    d->adder = ADD_ADC | ADD_MATRIX;
    d->input = YM_LEFT | YM_RIGHT | 0x88u;
    d->from = 1u;
    d->to = 0x0191u;
    for (uint32_t i = 0u; i < SOURCES; i++) {
        d->lane[i].next = ST_NEVER;
    }
    falcon_at(f, FALCON_EV_SOUND, ST_NEVER);
    wires(f);
}

static uint32_t read_word(falcon_t *f, uint32_t off)
{
    falcon_sound_t *const d = &f->sound;
    const uint16_t *k;

    if (off == 0u) {
        return d->control;
    }
    if (off < 0x14u) {
        uint32_t shift;
        const uint32_t *const a = address_of(d, off, &shift);

        return (*a >> shift) & 0xFFu;
    }
    switch (off) {
    case 0x20u:
        return d->mode;
    case 0x3Cu: /* the converter's own word: valid, and nothing wrong */
        return 0x0400u;
    case 0x42u: /* what no program drives is high, on a pin left alone */
        return (d->pins_out & d->pins) | (~d->pins & 7u);
    default:
        k = kept(d, off);
        return (k != NULL) ? *k : 0u;
    }
}

static void write_word(falcon_t *f, uint32_t off, uint32_t v, uint32_t which)
{
    falcon_sound_t *const d = &f->sound;
    uint16_t *k;

    if (off == 0u) {
        d->control = (uint16_t)(((d->control & ~which) | (v & which)) & 0x0FB3u);
        channel(f, &d->play);
        channel(f, &d->record);
        wires(f);
        return;
    }
    if (off < 0x14u) {
        if ((which & 0xFFu) != 0u && (off < 8u || off >= 0x0Eu)) {
            uint32_t shift;
            uint32_t *const a = address_of(d, off, &shift);
            falcon_channel_t *const c =
                ((d->control & THE_OTHER) != 0u) ? &d->record : &d->play;

            *a = ((*a & ~(0xFFu << shift)) | ((v & 0xFFu) << shift)) & ADDRESS;
            if (!c->going) {
                next_frame(c);
            }
        }
        return;
    }
    if (off == 0x20u) {
        d->mode = (uint16_t)(((d->mode & ~which) | (v & which)) & 0x33C3u);
        return;
    }
    k = kept(d, off);
    if (k != NULL) {
        *k = (uint16_t)((*k & ~which) | (v & which));
    }
}

void falcon_sound_read(falcon_t *f, uint32_t off, uint32_t size, uint32_t *out)
{
    uint32_t v;

    falcon_sound_run(f);
    v = read_word(f, off & ~1u);
    *out = (size == 2u) ? v : ((off & 1u) == 0u) ? v >> 8 : v & 0xFFu;
}

void falcon_sound_write(falcon_t *f, uint32_t off, uint32_t size, uint32_t v)
{
    const uint32_t which = (size == 2u) ? 0xFFFFu : ((off & 1u) != 0u) ? 0xFFu : 0xFF00u;

    falcon_sound_run(f);
    write_word(f, off & ~1u, (which == 0xFF00u) ? v << 8 : v, which);
    start_clocks(f, falcon_now(f));
    expect(f);
}
