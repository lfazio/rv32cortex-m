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

/* What makes words go: two crystals, and the DSP's asking, both ways. */
enum { BY_25M, BY_32M, PLAY_ASKED, RECORD_ASKED, LANES, NO_CLOCK = LANES };

/* 8900: what a channel does, four bits above for the recording one's; and
 * which of the two each interrupt is about. */
#define ON 0x01u
#define REPEAT 0x02u
#define THE_OTHER 0x80u
/* 8920 */
#define MONO 0x80u
#define SIXTEEN 0x40u
/* 8930, 8932: the DMA's half of each */
#define BY_CLOCK 0x01u
#define DSP_ON 0x80u
/* 8936 */
#define ADD_ADC 0x01u
#define ADD_MATRIX 0x02u
/* 8938: the YM2149 on the ADC's left, and right */
#define YM_LEFT 0x200u
#define YM_RIGHT 0x100u

/* The DSP's port C and its serial interface, as this end sees them. */
#define PCC_SC1 0x010u
#define PCC_SRD 0x080u
#define PCC_SSI 0x1F8u
#define CRB_RE 0x2000u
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

/* Whether there is a word to play: a frame of nothing may have got one. */
static bool has_word(falcon_t *f)
{
    fetch(f);
    return f->sound.play.have != 0u;
}

/* The next word to play, or silence. */
static uint16_t take(falcon_t *f)
{
    falcon_channel_t *const c = &f->sound.play;
    uint16_t v = 0u;

    if (has_word(f)) {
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
/* Who is connected to whom                                            */
/* ------------------------------------------------------------------ */

/* The source that a receiver takes: 8932's four fields. */
static uint32_t source_of(const falcon_sound_t *d, uint32_t receiver)
{
    return (d->to >> (4u * receiver + 1u)) & 3u;
}

/* A source's clock: 25.175 MHz, or 32. The connector's is on the connector,
 * where nothing is. */
static uint32_t clock_of(const falcon_sound_t *d, uint32_t source)
{
    static const uint8_t k_clock[4] = {BY_25M, NO_CLOCK, BY_32M, NO_CLOCK};

    return k_clock[(d->from >> (4u * source + 1u)) & 3u];
}

/* The DSP's two wires can be let go of: dsptristate. */
static bool dsp_takes(const falcon_sound_t *d, uint32_t source)
{
    return (d->to & DSP_ON) != 0u && source_of(d, DSP) == source;
}

/* The DMA's words go when the DSP asks, not by a clock. */
static bool play_waits(const falcon_sound_t *d)
{
    return (d->from & BY_CLOCK) == 0u && dsp_takes(d, PLAYING);
}

static bool record_waits(const falcon_sound_t *d)
{
    return (d->to & BY_CLOCK) == 0u && source_of(d, PLAYING) == DSP &&
           (d->from & DSP_ON) != 0u;
}

/* Whether anybody would notice this source's words. */
static bool noticed(const falcon_t *f, uint32_t source)
{
    const falcon_sound_t *const d = &f->sound;

    return (source == PLAYING && (d->play.going || d->play.have != 0u || d->second)) ||
           (source == DSP && (f->dsp.pcc & PCC_SSI) != 0u) ||
           (dsp_takes(d, source) && (f->dsp.pcc & PCC_SRD) != 0u) ||
           (source_of(d, PLAYING) == source && d->record.going) ||
           (source_of(d, ADC) == source && (d->out[0] != 0 || d->out[1] != 0));
}

/* This source's words go by that clock. */
static bool goes_by(const falcon_sound_t *d, uint32_t source, uint32_t clock)
{
    return clock_of(d, source) == clock && !(source == PLAYING && play_waits(d)) &&
           !(source == DSP && record_waits(d));
}

static bool needed(const falcon_t *f, uint32_t lane)
{
    const falcon_sound_t *const d = &f->sound;

    if (lane == PLAY_ASKED) {
        return play_waits(d) && (d->play.going || d->play.have != 0u);
    }
    if (lane == RECORD_ASKED) {
        return record_waits(d) && d->record.going;
    }
    for (uint32_t i = 0u; i < SOURCES; i++) {
        if (goes_by(d, i, lane) && noticed(f, i)) {
            return true;
        }
    }
    return false;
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

/* The YM2149's, if the ADC listens to it. */
static uint16_t heard(const falcon_t *f, uint32_t slot)
{
    const falcon_sound_t *const d = &f->sound;

    if (slot >= 2u || (d->input & ((slot == 0u) ? YM_LEFT : YM_RIGHT)) == 0u) {
        return 0u;
    }
    return loud(f->s->psg.heard);
}

/* What a source puts out in this slot. */
static uint16_t word_of(falcon_t *f, uint32_t source, uint32_t slot)
{
    uint32_t v = 0u;

    switch (source) {
    case PLAYING:
        return played(f, slot);
    case DSP:
        if (!dsp56001_ssi_send(&f->dsp, &v, slot == 0u) ||
            (f->sound.from & DSP_ON) == 0u) {
            return 0u;
        }
        return (uint16_t)(v >> 8);
    default:
        return heard(f, slot);
    }
}

/* ... and it gets to whoever takes it. */
static void deliver(falcon_t *f, uint32_t source, uint32_t slot, uint16_t v)
{
    falcon_sound_t *const d = &f->sound;

    if (dsp_takes(d, source)) {
        dsp56001_ssi_receive(&f->dsp, (uint32_t)v << 8, slot == 0u);
    }
    if (source_of(d, PLAYING) == source && d->record.going && d->record_on &&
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

/* A clock's sources, each with its word for the slot. */
static void load(falcon_t *f, uint32_t lane)
{
    falcon_lane_t *const l = &f->sound.lane[lane];

    for (uint32_t i = 0u; i < SOURCES; i++) {
        if (goes_by(&f->sound, i, lane)) {
            l->word[i] = word_of(f, i, l->slot);
            l->full |= (uint8_t)(1u << i);
        }
    }
}

/*
 * A slot of a clock's begins: its sources load the word for it, and the one
 * they had in the last has arrived, whole, unless it goes by another clock
 * since. So a DSP that sends what it has just received is two words behind, a
 * pair, and not one.
 */
static void slot_begins(falcon_t *f, uint32_t lane)
{
    falcon_sound_t *const d = &f->sound;
    falcon_lane_t *const l = &d->lane[lane];
    const falcon_lane_t was = *l;

    l->full = 0u;
    if (l->slot != 0u || needed(f, lane)) {
        load(f, lane);
    }
    for (uint32_t i = 0u; i < SOURCES; i++) {
        if (((was.full >> i) & 1u) != 0u && goes_by(d, i, lane)) {
            deliver(f, i, (was.slot - 1u) & 7u, was.word[i]);
        }
    }
    if (l->full == 0u && needed(f, lane)) { /* by what has just arrived */
        load(f, lane);
    }
    if (((l->full >> source_of(d, PLAYING)) & 1u) != 0u && l->slot == 0u) {
        d->record_on = d->record.going; /* from a frame's first word */
    }
    if (l->full != 0u) {
        l->slot = (l->slot + 1u) & 7u;
    } else { /* nobody would notice: it stands still from here on */
        l->next = ST_NEVER;
    }
}

/* A line of port C that the DSP drives itself says whether it is ready;
 * otherwise its registers do. */
static bool dsp_ready(const falcon_t *f)
{
    const dsp56001_t *const p = &f->dsp;
    const bool by_hand = (p->pcc & PCC_SC1) == 0u && (p->pcddr & PCC_SC1) != 0u;

    return (p->pcc & PCC_SRD) != 0u && (p->crb & CRB_RE) != 0u &&
           (p->ssisr & SSI_FULL) == 0u && (!by_hand || (p->pcd & PCC_SC1) != 0u);
}

/* One word between the DMA and the DSP, if it is ready for it. */
static void word_asked(falcon_t *f, uint32_t lane)
{
    uint32_t v;

    if (!needed(f, lane)) {
        f->sound.lane[lane].next = ST_NEVER;
    } else if (lane == PLAY_ASKED) {
        if (dsp_ready(f) && has_word(f)) {
            dsp56001_ssi_receive(&f->dsp, (uint32_t)take(f) << 8, true);
        }
    } else if ((f->dsp.ssisr & SSI_EMPTY) == 0u && dsp56001_ssi_send(&f->dsp, &v, true)) {
        store(f, (uint16_t)(v >> 8));
    }
}

/* ------------------------------------------------------------------ */
/* Clocks                                                              */
/* ------------------------------------------------------------------ */

/*
 * From a clock's slot to its next. A frame is 256 of the crystal's periods,
 * times the divider and one; with no divider it is an STE's rates, which come
 * from the other crystal whatever was chosen. A word that is asked for takes
 * two microseconds at the least: a megabyte in a second.
 */
static void step(const falcon_sound_t *d, falcon_lane_t *l, uint32_t lane)
{
    const uint32_t by = d->prescale & 15u;

    if (lane >= PLAY_ASKED) {
        l->next += 64u;
    } else if (by == 0u) {
        l->next += 80u << (3u - (d->mode & 3u)); /* 640 of 8 MHz, at most, a frame */
    } else if (lane == BY_32M) {
        l->next += 32u * (by + 1u);
    } else {
        const uint64_t all = l->rest + (uint64_t)(32u * (by + 1u)) * FALCON_HZ;

        l->next += all / VGA_HZ;
        l->rest = (uint32_t)(all % VGA_HZ);
    }
}

/* The clock whose next word is the soonest, or LANES. */
static uint32_t soonest(const falcon_sound_t *d)
{
    uint32_t who = LANES;

    for (uint32_t i = 0u; i < LANES; i++) {
        if (d->lane[i].next != ST_NEVER &&
            (who == LANES || d->lane[i].next < d->lane[who].next)) {
            who = i;
        }
    }
    return who;
}

/* The clocks that stand still and somebody needs now. */
static void start_clocks(falcon_t *f, uint64_t now)
{
    for (uint32_t i = 0u; i < LANES; i++) {
        falcon_lane_t *const l = &f->sound.lane[i];

        if (l->next == ST_NEVER && needed(f, i)) {
            l->next = now;
            l->rest = 0u;
            l->slot = 0u;
            l->full = 0u;
        }
    }
}

/* Every word up to `when`, and the DSP. */
static void run_to(falcon_t *f, uint64_t when)
{
    falcon_sound_t *const d = &f->sound;

    for (;;) {
        const uint32_t who = soonest(d);
        const uint64_t next = (who == LANES) ? ST_NEVER : d->lane[who].next;
        const uint64_t to = (next < when) ? next : when;

        if (f->dsp.cycles < to) {
            dsp56001_run(&f->dsp, to);
            start_clocks(f, f->dsp.cycles); /* its port may be in use since */
            continue;
        }
        if (next > when) {
            return;
        }
        if (who >= PLAY_ASKED) {
            word_asked(f, who);
        } else {
            slot_begins(f, who);
        }
        if (d->lane[who].next != ST_NEVER) {
            step(d, &d->lane[who], who);
        }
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
    uint64_t when = ST_NEVER;

    if (soonest(d) != LANES) {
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
                                   11544u, 13720u, 16306u, 19380u, 23034u, 27375u,
                                   32536u, 38669u, 45958u, 54621u};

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
        c->going = true;
        wires(f); /* a frame can end at once, and is heard of all the same */
        if (c == &f->sound.play) {
            fetch(f);
        } else {
            f->sound.record_on = false;
        }
    } else if (!on) {
        c->going = false;
        c->have = 0u;
        next_frame(c);
        if (c == &f->sound.play) {
            f->sound.second = false;
        }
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
    for (uint32_t i = 0u; i < LANES; i++) {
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
