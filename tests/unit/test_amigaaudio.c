/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_amigaaudio.c - Paula's four voices, against figure 5-8 of the Amiga
 * Hardware Reference Manual written a second time, below, as a machine that is
 * stepped each clock and has a counter for a counter; and against what the
 * chapter says a program sees: which words are played, how often, and when an
 * interrupt comes.
 */
#include "tests.h"

#include "../../src/frontend/m68k/amiga/amiga_audio.h"

#include <stdlib.h>
#include <string.h>

#define LINE 227u /* clocks, of which 0Dh, 0Fh, 11h and 13h are the voices' */

static amiga_audio_t g_a;
static uint8_t g_pending;
static uint32_t g_irqs[AMIGA_VOICES];

static uint32_t g_rand = 1u;

static uint32_t draw(uint32_t n)
{
    g_rand = g_rand * 1103515245u + 12345u;
    return (g_rand >> 12) % n;
}

static void irq(void *ctx, uint32_t voice)
{
    CHECK(ctx == &g_a && voice < AMIGA_VOICES);
    g_pending |= (uint8_t)(1u << (voice & 3u));
    g_irqs[voice & 3u]++;
}

static bool pending(void *ctx, uint32_t voice)
{
    CHECK(ctx == &g_a);
    return (g_pending >> voice & 1u) != 0u;
}

static void fresh(uint64_t now)
{
    memset(&g_a, 0, sizeof(g_a));
    g_a.irq = irq;
    g_a.pending = pending;
    g_a.ctx = &g_a;
    g_a.clock_hz = 3546895u;
    g_pending = 0u;
    memset(g_irqs, 0, sizeof(g_irqs));
    amiga_audio_reset(&g_a, now);
}

/* A word of memory is its address. */
static uint16_t memory(uint32_t addr)
{
    return (uint16_t)(addr >> 1);
}

/* ------------------------------------------------------------------ */
/* The figure, a clock at a time                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    /* registers */
    uint32_t lc;
    uint32_t len, per, dat;
    uint32_t vol;
    /* the five boxes */
    uint32_t sq;
    uint32_t percount, lencount;
    uint32_t pbuf;
    bool intreq2, dr, dsr, on;
    uint32_t pt;
} fig_t;

static fig_t g_f[AMIGA_VOICES];
static uint32_t g_ap, g_av, g_ip;

static void f_fresh(void)
{
    memset(g_f, 0, sizeof(g_f));
    g_ap = g_av = g_ip = 0u;
}

static void f_dat(uint32_t n, uint32_t v);

static bool f_ap(uint32_t n)
{
    return (g_ap >> n & 1u) != 0u;
}

static bool f_av(uint32_t n)
{
    return (g_av >> n & 1u) != 0u;
}

static void f_ir(uint32_t n)
{
    g_ip |= 1u << n;
    g_f[n].intreq2 = false;
}

static void f_dr(fig_t *f)
{
    f->dr = true;
    f->dsr = f->lencount % 0x10000u == 1u; /* LENFIN */
}

static void f_pbufld1(uint32_t n)
{
    g_f[n].pbuf = g_f[n].dat;
    if (f_av(n) && n < 3u) {
        g_f[n + 1u].vol = (g_f[n].dat & 0x40u) != 0u ? 64u : g_f[n].dat & 63u;
    }
}

static void f_enter_010(uint32_t n)
{
    fig_t *const f = &g_f[n];

    f->sq = 2u; /* 010 */
    f_pbufld1(n);
    f->percount = f->per;
    if (f->on && (f_av(n) || !f_ap(n))) {
        f_dr(f);
    }
}

/* One clock: the counters go down, and the one that finishes moves on. */
static void f_clock(void)
{
    for (uint32_t n = 0u; n < AMIGA_VOICES; n++) {
        fig_t *const f = &g_f[n];
        const bool nap = f_av(n) || !f_ap(n);
        bool perfin;

        if (f->sq != 2u && f->sq != 3u) {
            continue;
        }
        perfin = f->percount % 0x10000u == 1u;
        f->percount = (f->percount - 1u) & 0xFFFFu;
        if (!perfin) {
            continue;
        }
        if (f->sq == 2u) {
            f->sq = 3u;
            f->percount = f->per;
            if (f_ap(n)) {
                if ((f->intreq2 && f->on) || !f->on) {
                    f_ir(n);
                }
                if (f->on) {
                    f_dr(f);
                }
                if (n < 3u) { /* pbufld2 */
                    g_f[n + 1u].per = f->dat;
                }
            }
        } else if (f->on || (g_ip >> n & 1u) == 0u) {
            if (nap && ((f->intreq2 && f->on) || !f->on)) {
                f_enter_010(n);
                f_ir(n);
            } else {
                f_enter_010(n);
            }
        } else {
            f->sq = 0u;
            f->intreq2 = false;
            f->dr = false;
        }
    }
}

static void f_dat(uint32_t n, uint32_t v)
{
    fig_t *const f = &g_f[n];

    f->dat = v;
    if (f->sq == 0u && !f->on && (g_ip >> n & 1u) == 0u) {
        f_enter_010(n);
        f_ir(n);
    } else if (f->sq == 1u) {
        f->sq = 5u;
        f_dr(f);
        if (f->lencount != 1u) {
            f->lencount--;
        }
        f_ir(n);
    } else if (f->sq == 5u) {
        f_enter_010(n);
    } else if ((f->sq == 2u || f->sq == 3u) && f->on) {
        if (f->lencount == 1u) {
            f->lencount = f->len == 0u ? 0x10000u : f->len;
            f->intreq2 = true;
        } else {
            f->lencount--;
        }
    }
}

static int32_t f_heard(uint32_t n)
{
    const fig_t *const f = &g_f[n];

    if ((f->sq != 2u && f->sq != 3u) || f_ap(n) || f_av(n)) {
        return 0;
    }
    return (int32_t)(int8_t)(f->sq == 2u ? f->pbuf >> 8 : f->pbuf) * (int32_t)f->vol;
}

static void test_against_figure(void)
{
    uint32_t wrong = 0u;
    uint32_t irqs = 0u;
    uint32_t late = 0u;
    uint32_t loud = 0u;
    uint32_t idle = 0u, turned = 0u;

    for (uint32_t round = 0u; round < 300u; round++) {
        uint64_t now = draw(1000u);
        uint64_t said;

        fresh(now);
        f_fresh();
        for (uint32_t i = 0u; i < 20000u; i++, now++) {
            const uint32_t h = (uint32_t)(now % LINE);
            const uint32_t before = g_ip;
            bool asked = false;

            /* what is due by itself is not after the time that was told */
            said = amiga_audio_next(&g_a);
            f_clock();
            now++;
            if ((g_ip & ~before) != 0u) {
                late += said != now;
                irqs++;
            } else {
                /* and it is a time at which something is */
                late += said < now;
            }
            amiga_audio_run(&g_a, now);
            now--;
            if (h >= 0x0Du && h <= 0x13u && (h & 1u) != 0u) {
                const uint32_t n = (h - 0x0Du) / 2u;
                fig_t *const f = &g_f[n];
                uint32_t addr = 0u;
                /* Agnus is told before it whether the word will interrupt, or
                 * make sooner the next one that is known */
                const bool turns = amiga_audio_turns(&g_a, n);
                const bool wants = amiga_audio_wants(&g_a, n, &addr);

                wrong += wants != (f->dr && f->on);
                wrong += turns && !wants && f->on;
                if (wants) {
                    const bool second = g_a.voice[n].state == AMIGA_VOICE_SECOND;
                    const uint32_t came = g_irqs[n];
                    const uint64_t due = amiga_audio_next(&g_a);
                    bool did;

                    wrong += addr != f->pt;
                    f->pt = f->dsr ? f->lc : f->pt + 2u;
                    f->dr = false;
                    f_dat(n, memory(addr));
                    amiga_audio_word(&g_a, n, memory(addr));
                    asked = true;
                    did = g_irqs[n] != came || amiga_audio_next(&g_a) < due;
                    late += did && !turns;
                    /* another voice's may still be the sooner */
                    idle += !did && !g_a.voice[n].say && turns && !second;
                    turned += did;
                }
            }
            if (draw(round % 3u == 0u ? 40u : 400u) == 0u) {
                const uint32_t n = draw(4u);
                fig_t *const f = &g_f[n];
                uint32_t v = draw(65536u);

                switch (draw(9u)) {
                case 0u:
                    f->lc = 2u * v;
                    amiga_audio_write(&g_a, n, 0u, (uint16_t)(f->lc >> 16));
                    amiga_audio_write(&g_a, n, 2u, (uint16_t)f->lc);
                    break;
                case 1u:
                    f->len = draw(6u);
                    amiga_audio_write(&g_a, n, 4u, (uint16_t)f->len);
                    break;
                case 2u:
                    v = (draw(20u) == 0u) ? 0u : 1u + draw(400u);
                    f->per = v;
                    amiga_audio_write(&g_a, n, 6u, (uint16_t)v);
                    break;
                case 3u:
                    f->vol = (v & 0x40u) != 0u ? 64u : v & 63u;
                    amiga_audio_write(&g_a, n, 8u, (uint16_t)v);
                    break;
                case 4u:
                    f_dat(n, v);
                    amiga_audio_write(&g_a, n, 10u, (uint16_t)v);
                    break;
                case 5u: { /* their DMA */
                    for (uint32_t k = 0u; k < 4u; k++) {
                        fig_t *const g = &g_f[k];
                        const bool on = (v >> k & 1u) != 0u;

                        g->on = on;
                        if (on && g->sq == 0u) {
                            g->sq = 1u;
                            g->lencount = g->len == 0u ? 0x10000u : g->len;
                            g->dr = g->dsr = true;
                        } else if (!on && (g->sq == 1u || g->sq == 5u)) {
                            g->sq = 0u;
                            g->dr = false;
                        }
                    }
                    amiga_audio_dma(&g_a, v & 15u);
                    break;
                }
                case 6u:
                    g_av = v & 15u & (v >> 4);
                    g_ap = v >> 8 & 15u & (v >> 12);
                    g_a.attached = (uint8_t)(g_av | g_ap << 4);
                    amiga_audio_write(&g_a, 0u, 12u, 0u); /* listened to */
                    break;
                default:
                    g_ip &= v;
                    g_pending &= (uint8_t)v;
                    break;
                }
            }
            (void)asked;
            wrong += g_pending != g_ip;
            wrong += g_a.level[0] != f_heard(1u) + f_heard(2u);
            wrong += g_a.level[1] != f_heard(0u) + f_heard(3u);
            loud += g_a.level[0] != 0 || g_a.level[1] != 0;
        }
    }
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(late, 0u);
    CHECK(irqs > 1000u);
    CHECK(turned > 1000u);
    CHECK_EQ(idle, 0u);
    CHECK(loud > 500000u);
}

/* ------------------------------------------------------------------ */
/* What a program sees                                                 */
/* ------------------------------------------------------------------ */

static uint32_t g_words;

/* So many clocks, with a word of memory for each slot that wants one. */
static void pass(uint64_t *now, uint64_t until)
{
    while (*now < until) {
        const uint32_t h = (uint32_t)(*now % LINE);
        uint32_t addr;

        amiga_audio_run(&g_a, *now);
        if (h >= 0x0Du && h <= 0x13u && (h & 1u) != 0u &&
            amiga_audio_wants(&g_a, (h - 0x0Du) / 2u, &addr)) {
            amiga_audio_word(&g_a, (h - 0x0Du) / 2u, memory(addr));
            g_words++;
        }
        (*now)++;
    }
    amiga_audio_run(&g_a, until);
}

/* A sound of so many words, over and over: each is heard, in its order, for
 * two periods, and an interrupt comes when the last one begins. */
static void test_loop(void)
{
    static const uint32_t k_words[] = {1u, 2u, 3u, 7u, 16u};

    for (uint32_t i = 0u; i < sizeof(k_words) / sizeof(k_words[0]); i++) {
        const uint32_t words = k_words[i];
        const uint32_t period = 447u; /* "a 1 kHz sine of eight samples" */
        const uint32_t n = i & 3u;
        uint64_t now = 0u;
        uint32_t wrong = 0u;
        uint32_t seen = 0u;

        fresh(0u);
        g_words = 0u;
        amiga_audio_write(&g_a, n, 0u, 1u);
        amiga_audio_write(&g_a, n, 2u, 0x0400u);
        amiga_audio_write(&g_a, n, 4u, (uint16_t)words);
        amiga_audio_write(&g_a, n, 6u, (uint16_t)period);
        amiga_audio_write(&g_a, n, 8u, 64u);
        amiga_audio_dma(&g_a, 1u << n);
        /* the word to throw away, and the interrupt that says the registers
         * can be written for the next sound */
        pass(&now, LINE);
        CHECK_EQ(g_words, 1u);
        CHECK_EQ(g_irqs[n], 1u);
        CHECK_EQ(g_a.level[0] | g_a.level[1], 0);
        /* a line after it, the sound */
        pass(&now, LINE + 0x0Eu + 2u * n);
        CHECK_EQ(g_a.voice[n].state, AMIGA_VOICE_HIGH);
        for (uint32_t k = 0u; k < 5u * words; k++) {
            const uint16_t want = memory(0x10400u + 2u * (k % words));

            /* the last one's beginning is what interrupts, from the second
             * time round: the first time there was nobody to say it */
            seen += (k % words == words - 1u && (k != 0u || words > 1u)) ? 1u : 0u;
            pass(&now, now + 10u);
            wrong += g_a.voice[n].word != want;
            wrong += g_a.voice[n].state != AMIGA_VOICE_HIGH;
            wrong += g_irqs[n] != 1u + seen;
            pass(&now, now + period);
            wrong += g_a.voice[n].word != want;
            wrong += g_a.voice[n].state != AMIGA_VOICE_LOW;
            pass(&now, now + period - 10u);
        }
        CHECK_EQ(wrong, 0u);
        g_pending = 0xFFu;
        /* and it stops by itself once its DMA is off, and it is not answered */
        amiga_audio_dma(&g_a, 0u);
        pass(&now, now + 2u * period);
        CHECK_EQ(g_a.voice[n].state, AMIGA_VOICE_IDLE);
        CHECK_EQ64(amiga_audio_next(&g_a), AMIGA_AUDIO_NEVER);
    }
}

/* With no DMA, by its interrupts: each asks for the word after the next. */
static void test_by_hand(void)
{
    uint64_t now = 0u;

    fresh(0u);
    amiga_audio_write(&g_a, 1u, 6u, 200u);
    amiga_audio_write(&g_a, 1u, 8u, 0x7Fu); /* its highest bit says 64 */
    amiga_audio_write(&g_a, 1u, 10u, 0x7F80u);
    CHECK_EQ(g_irqs[1], 1u);
    CHECK_EQ(g_a.level[0], 127 * 64);
    amiga_audio_write(&g_a, 1u, 10u, 0x0102u); /* the next */
    g_pending = 0u;
    pass(&now, 200u);
    CHECK_EQ(g_a.level[0], -128 * 64);
    CHECK_EQ64(amiga_audio_next(&g_a), 400u);
    pass(&now, 400u);
    CHECK_EQ(g_irqs[1], 2u);
    CHECK_EQ(g_a.level[0], 1 * 64);
    amiga_audio_write(&g_a, 1u, 8u, 0x20u);
    CHECK_EQ(g_a.level[0], 1 * 32);
    /* and nobody answers: silence when the word is over */
    pass(&now, 799u);
    CHECK_EQ(g_a.level[0], 2 * 32);
    pass(&now, 800u);
    CHECK_EQ(g_a.level[0], 0);
    CHECK_EQ(g_irqs[1], 2u);
}

/* ------------------------------------------------------------------ */
/* Out of the plug                                                     */
/* ------------------------------------------------------------------ */

static int64_t g_energy[2];
static int32_t g_most[2];
static uint32_t g_pairs;
static uint32_t g_skip;
static int16_t g_left[400]; /* the first of them */

static void out(void *ctx, const int16_t *pairs, uint32_t n)
{
    CHECK(ctx == &g_a);
    CHECK(n > 0u && n <= AMIGA_AUDIO_OUT);
    for (uint32_t i = 0u; i < n; i++, g_pairs++) {
        if (g_pairs < 400u) {
            g_left[g_pairs] = pairs[2u * i];
        }
        for (uint32_t side = 0u; side < 2u && g_pairs >= g_skip; side++) {
            const int32_t v = pairs[2u * i + side];

            g_energy[side] += (int64_t)v * v;
            g_most[side] = (abs(v) > g_most[side]) ? abs(v) : g_most[side];
        }
    }
}

/* A square wave of so many hertz, for a quarter of a second, and how loud it
 * is on its side: the mean of the squares. */
static int64_t loudness(uint32_t hz, bool filter, uint32_t voices)
{
    const uint32_t clock = 3546895u;

    fresh(0u);
    g_a.out = out;
    g_a.out_hz = 48000u;
    g_a.filter = filter;
    g_energy[0] = g_energy[1] = 0;
    g_most[0] = g_most[1] = 0;
    g_pairs = 0u;
    g_skip = 4000u;
    for (uint32_t n = 0u; n < 4u; n++) {
        if ((voices >> n & 1u) != 0u) {
            amiga_audio_write(&g_a, n, 6u, (uint16_t)(clock / (2u * hz)));
            amiga_audio_write(&g_a, n, 8u, 64u);
            amiga_audio_write(&g_a, n, 10u, 0x7F81u);
        }
    }
    for (uint64_t t = 1u; t <= clock / 4u; t += 50u) {
        amiga_audio_run(&g_a, t); /* it goes on for as long as it is answered */
        g_pending = 0u;
    }
    amiga_audio_flush(&g_a);
    CHECK(g_pairs >= 11990u && g_pairs <= 12000u);
    return g_energy[0] / (int64_t)(g_pairs - g_skip);
}

static void test_out(void)
{
    int64_t plain;
    int64_t v;

    /* which side: 1 and 2 left, 0 and 3 right */
    for (uint32_t n = 0u; n < 4u; n++) {
        (void)loudness(500u, false, 1u << n);
        CHECK_EQ(g_most[(n == 1u || n == 2u) ? 1 : 0], 0);
        CHECK(g_most[(n == 1u || n == 2u) ? 0 : 1] > 15000);
    }
    /* two voices as loud as they can be fill it, and no more */
    (void)loudness(500u, false, 6u);
    CHECK(g_most[0] > 32000 && g_most[0] <= 32768);

    /* the filter: nothing at 500 Hz, and much at 12 kHz, "30 dB" */
    plain = loudness(500u, false, 2u);
    v = loudness(500u, true, 2u);
    CHECK(v * 100 > plain * 85);
    plain = loudness(12000u, false, 2u);
    v = loudness(12000u, true, 2u);
    CHECK(v * 25 < plain); /* 14 dB at least, and 17 of a sine wave */
    CHECK(v * 100 > plain);

    /* a level that is held is silence, after a while */
    fresh(0u);
    g_a.out = out;
    g_a.out_hz = 48000u;
    g_energy[0] = 0;
    g_pairs = 0u;
    g_skip = 40000u;
    amiga_audio_write(&g_a, 1u, 6u, 60000u);
    amiga_audio_write(&g_a, 1u, 8u, 64u);
    amiga_audio_write(&g_a, 1u, 10u, 0x4040u);
    for (uint64_t t = 1u; t <= 3546895u; t += 5000u) {
        amiga_audio_run(&g_a, t);
        g_pending = 0u;
    }
    amiga_audio_flush(&g_a);
    CHECK_EQ64(g_energy[0], 0u);
}

/* A level that begins and is held, for so many of its samples. */
static void held(uint32_t hz, bool filter)
{
    fresh(0u);
    g_a.out = out;
    g_a.out_hz = hz;
    g_a.filter = filter;
    g_pairs = 0u;
    amiga_audio_write(&g_a, 1u, 6u, 60000u);
    amiga_audio_write(&g_a, 1u, 8u, 64u);
    amiga_audio_write(&g_a, 1u, 10u, 0x4040u);
}

static void samples(uint64_t *t, uint32_t hz, uint32_t n)
{
    const uint64_t until = ((uint64_t)g_pairs + n) * 3546895u / hz + 1u;

    while (*t < until) {
        *t = (*t + 5000u < until) ? *t + 5000u : until;
        amiga_audio_run(&g_a, *t);
        g_pending = 0u;
    }
    amiga_audio_flush(&g_a);
}

/* 1 - e^-x, by its series: there is no libm here. */
static double part_of(double x)
{
    double term = 1.0, sum = 0.0;

    for (uint32_t i = 1u; i < 30u; i++) {
        term *= -x / i;
        sum -= term;
    }
    return sum;
}

/* Two stages of 5 kHz and the capacitor, by the formula, sample by sample; and
 * neither turning the filter on nor off is heard by itself. */
static void test_filter(void)
{
    static const uint32_t k_hz[] = {48000u, 44100u, 32000u, 22050u};

    for (uint32_t i = 0u; i < 4u; i++) {
        const double x = 2.0 * 3.14159265358979 * 5000.0 / k_hz[i];
        const double part = part_of((x < 1.0) ? x : 1.0); /* no faster */
        double one = 0.0, two = 0.0, all = 0.0;
        double worst = 0.0, off;
        uint64_t t = 0u;

        held(k_hz[i], true);
        samples(&t, k_hz[i], 300u);
        CHECK_EQ(g_pairs, 300u);
        for (uint32_t k = 0u; k < 300u; k++) {
            one += (8192.0 - one) * part;
            two += (one - two) * part;
            all += two - all / 1024.0;
            off = two - all / 1024.0 - g_left[k];
            off = (off < 0.0) ? -off : off;
            worst = (off > worst) ? off : worst;
        }
        /* of 8,192: its series is cut short, and best where a host plays */
        CHECK(worst < ((i < 2u) ? 20.0 : 100.0));
    }
    {
        uint64_t t = 0u;
        int32_t most = 0;

        held(48000u, false);
        samples(&t, 48000u, 1u); /* a sample alone goes out too */
        CHECK_EQ(g_pairs, 1u);
        CHECK(g_left[0] > 8000);
        samples(&t, 48000u, 100u);
        g_a.filter = true;
        samples(&t, 48000u, 100u);
        g_a.filter = false;
        samples(&t, 48000u, 100u);
        for (uint32_t k = 1u; k < 300u; k++) {
            most = (abs(g_left[k] - g_left[k - 1u]) > most) ? abs(g_left[k] - g_left[k - 1u])
                                                            : most;
        }
        CHECK(most < 20);
        /* and nobody need listen */
        held(48000u, false);
        g_a.out = NULL;
        for (t = 1u; t < 3546895u; t += 50000u) {
            amiga_audio_run(&g_a, t);
        }
        CHECK_EQ(g_a.have, 0u);
    }
}

void test_amigaaudio(void)
{
    test_filter();
    test_against_figure();
    test_loop();
    test_by_hand();
    test_out();
}
