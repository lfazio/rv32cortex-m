/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_falconsound.c - the Falcon's sound: its registers, how fast each of
 * its clocks goes, what gets from a source of the matrix to a receiver, when
 * a program hears of a frame's end, and what the platform is given.
 *
 * The registers are the Atari Compendium's, and the rates XBIOS's: a crystal
 * by 256 and by a divider and one, or an STE's four. What comes out is
 * checked where it goes to memory, against the words that were played, and
 * where it goes to the platform.
 */

#include "falcon_fixture.h"

#define CONTROL (SOUND + 0x00u)
#define MODE (SOUND + 0x20u)
#define FROM (SOUND + 0x30u)
#define TO (SOUND + 0x32u)
#define PRESCALE (SOUND + 0x34u)
#define ADDER (SOUND + 0x36u)
#define INPUT (SOUND + 0x38u)
#define VOLUME (SOUND + 0x3Au)

/* CONTROL: a channel on, and over again; and the recording one's */
#define PLAY 0x01u
#define AGAIN 0x02u
#define RECORD 0x10u
#define RECORD_AGAIN 0x20u
#define THE_RECORDING_ONES 0x80u /* addresses */

/* MODE */
#define STEREO_8 0x00u
#define STEREO_16 0x40u
#define MONO_8 0x80u

/* FROM and TO, four bits to each of the matrix's four: a source has a clock,
 * the 25 MHz crystal's or the 32's, and a receiver a source. */
enum { THE_DMA, DSP, OUTSIDE, CONVERTER };
#define CLOCK_25M 0u
#define CLOCK_32M 2u
#define AT(who, v) ((uint32_t)(v) << (4u * (who) + 1u))
#define DMA_CLOCKED 0x001u /* and not when the DSP asks */
#define DSP_CONNECTED 0x080u

#define FRAME_ENDS_A 0x0400u /* timer A's input, for the playing one */
#define FRAME_ENDS_7 0x0100u /* the MFP's input 7 */

#define PLAYED 0x100000u
#define RECORDED 0x200000u

static void set_address(uint32_t reg, uint32_t v)
{
    wb(SOUND + reg + 1u, v >> 16);
    wb(SOUND + reg + 3u, v >> 8);
    wb(SOUND + reg + 5u, v);
}

static uint32_t address(uint32_t reg)
{
    return rb(SOUND + reg + 1u) << 16 | rb(SOUND + reg + 3u) << 8 |
           rb(SOUND + reg + 5u);
}

/* A channel's frame, or 0 for the playing one. */
static void set_frame(uint32_t which, uint32_t from, uint32_t bytes)
{
    const uint32_t control = rw(CONTROL);

    ww(CONTROL, (control & ~THE_RECORDING_ONES) | which);
    set_address(0x02u, from);
    set_address(0x0Eu, from + bytes);
    ww(CONTROL, control);
}

static uint32_t played_at(void)
{
    ww(CONTROL, rw(CONTROL) & ~THE_RECORDING_ONES);
    return address(0x08u);
}

static uint32_t recorded_at(void)
{
    ww(CONTROL, rw(CONTROL) | THE_RECORDING_ONES);
    return address(0x08u);
}

static uint32_t half(uint32_t a)
{
    return (uint32_t)g_ram[a] << 8 | g_ram[a + 1u];
}

static void random_words(void)
{
    for (uint32_t i = 0u; i < 0x80000u; i++) {
        g_ram[PLAYED + i] = (uint8_t)draw(256u);
    }
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static void test_registers(void)
{
    static const struct {
        uint8_t reg;
        uint16_t reset;
        uint16_t bits;
    } k[] = {
        {0x20u, 0x0000u, 0x33C3u}, {0x22u, 0x0000u, 0xFFFFu}, {0x24u, 0x0000u, 0xFFFFu},
        {0x30u, 0x0001u, 0xFFFFu}, {0x32u, 0x0191u, 0xFFFFu}, {0x34u, 0x0000u, 0xFFFFu},
        {0x36u, 0x0003u, 0xFFFFu}, {0x38u, 0x0388u, 0xFFFFu}, {0x3Au, 0x0000u, 0xFFFFu},
        {0x40u, 0x0000u, 0xFFFFu},
    };
    static const uint8_t k_none[] = {0x14u, 0x16u, 0x18u, 0x1Au, 0x1Cu, 0x1Eu,
                                     0x26u, 0x28u, 0x2Au, 0x2Cu, 0x2Eu, 0x3Eu};

    fresh(NULL);
    for (uint32_t turn = 0u; turn < 2u; turn++) {
        CHECK_EQ(rw(CONTROL), 0x0500u);
        CHECK_EQ(rw(SOUND + 0x42u), 7u); /* pins nobody drives */
        for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            const uint32_t to = SOUND + k[i].reg;

            CHECK_EQ(rw(to), k[i].reset);
            ww(to, 0xFFFFu);
            CHECK_EQ(rw(to), k[i].bits);
            ww(to, 0x5AA5u);
            CHECK_EQ(rw(to), 0x5AA5u & k[i].bits);
            wb(to, 0xC3u);
            CHECK_EQ(rw(to), 0xC3A5u & k[i].bits);
            CHECK_EQ(rb(to), 0xC3u & (uint32_t)k[i].bits >> 8);
            wb(to + 1u, 0x3Cu);
            CHECK_EQ(rw(to), 0xC33Cu & k[i].bits);
            CHECK_EQ(rb(to + 1u), 0x3Cu & k[i].bits);
        }
        for (uint32_t i = 0u; i < sizeof(k_none); i++) {
            ww(SOUND + k_none[i], 0xFFFFu);
            CHECK_EQ(rw(SOUND + k_none[i]), 0u);
        }
        ww(SOUND + 0x3Cu, 0xFFFFu); /* the converter says it is well */
        CHECK_EQ(rw(SOUND + 0x3Cu), 0x0400u);
        /* a pin is what was written if it is one that drives */
        ww(SOUND + 0x40u, 0x0005u);
        ww(SOUND + 0x42u, 0x0004u);
        CHECK_EQ(rw(SOUND + 0x42u), 0x0006u);
        ww(SOUND + 0x42u, 0x0003u);
        CHECK_EQ(rw(SOUND + 0x42u), 0x0003u);
        ww(CONTROL, 0xFFCCu); /* neither channel on */
        CHECK_EQ(rw(CONTROL), 0x0F80u);
        wb(CONTROL, 0x05u);
        CHECK_EQ(rw(CONTROL), 0x0580u);
        wb(CONTROL + 1u, 0x7Eu);
        CHECK_EQ(rw(CONTROL), 0x0532u);
        ww(CONTROL, 0u);
        c->reset_out(c->reset_ctx);
    }

    /* each channel's addresses, even, of 24 bits; and where they are at */
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t which = i * THE_RECORDING_ONES;
        const uint32_t from = 0x123456u + i * 0x111110u;

        ww(CONTROL, which);
        set_address(0x02u, from | 1u);
        set_address(0x0Eu, from + 0x9001u);
        CHECK_EQ(address(0x02u), from);
        CHECK_EQ(address(0x0Eu), from + 0x9000u);
        CHECK_EQ(address(0x08u), from); /* stopped, it is where it would begin */
        set_address(0x08u, 0u); /* and nobody says otherwise */
        CHECK_EQ(address(0x08u), from);
        wb(SOUND + 0x02u, 0x77u); /* the bytes beside them are nothing */
        CHECK_EQ(rw(SOUND + 0x02u), from >> 16);
        ww(SOUND + 0x04u, 0x7700u | (from >> 8 & 0xFFu));
        CHECK_EQ(address(0x02u), from);
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        ww(CONTROL, i * THE_RECORDING_ONES);
        CHECK_EQ(address(0x02u), 0x123456u + i * 0x111110u);
        CHECK_EQ(address(0x0Eu), 0x123456u + i * 0x111110u + 0x9000u);
        CHECK_EQ(address(0x08u), 0x123456u + i * 0x111110u);
    }
    CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER);

    /* a reset stops what plays, and its wires say so */
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh((i == 0u) ? NULL : "monitor=mono");
        ww(FROM, DMA_CLOCKED | AT(THE_DMA, CLOCK_32M));
        ww(PRESCALE, 1u);
        set_frame(0u, PLAYED, 4000u);
        ww(CONTROL, PLAY | AGAIN | FRAME_ENDS_7);
        CHECK(f->at[FALCON_EV_SOUND] != ST_NEVER);
        CHECK_EQ(rb(MFP) >> 7, i);
        ww(CONTROL, PLAY | AGAIN | FRAME_ENDS_7 | FRAME_ENDS_A);
        c->reset_out(c->reset_ctx);
        CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER);
        CHECK_EQ(rb(MFP) >> 7, 1u - i);
        wb(0xFFFA1Fu, 100u); /* nor does timer A see an end that was */
        wb(0xFFFA19u, 8u);
        ww(CONTROL, 0x0500u);
        CHECK_EQ(rb(0xFFFA1Fu), 100u);
        later(ST_MS(1u));
        CHECK_EQ(rw(CONTROL), 0x0500u);
    }
}

static double size_of(double v)
{
    return (v < 0.0) ? -v : v;
}

static bool near_to(uint32_t v, uint32_t want)
{
    return v + 2u >= want && v <= want + 2u;
}

/* ------------------------------------------------------------------ */
/* Clocks                                                              */
/* ------------------------------------------------------------------ */

/* Both channels, one into the other, by one of the crystals. */
static void loop_back(uint32_t clock, uint32_t prescale, uint32_t mode)
{
    ww(CONTROL, 0u);
    ww(FROM, DMA_CLOCKED | AT(THE_DMA, clock));
    ww(TO, DMA_CLOCKED | AT(THE_DMA, THE_DMA) | AT(CONVERTER, OUTSIDE));
    ww(PRESCALE, prescale);
    ww(MODE, mode);
    ww(ADDER, 3u);
}

static void test_rates(void)
{
    static const uint32_t k_ste[4] = {6258u, 12517u, 25033u, 50066u};

    fresh(NULL);
    for (uint32_t i = 0u; i < 2u * 15u + 8u; i++) {
        const bool ste = i >= 30u;
        const uint32_t clock = (i % 2u == 0u) ? CLOCK_25M : CLOCK_32M;
        const uint32_t by = ste ? 0u : i / 2u + 1u;
        const uint32_t speed = ste ? (i - 30u) / 2u : draw(4u);
        const double hz = ste ? k_ste[speed]
                              : ((clock == CLOCK_25M) ? 25175000.0 : 4.0 * ST_HZ) / 256.0 /
                                    (by + 1u);
        const uint64_t time = ST_MS(20u) + draw(5000u);
        const double pairs = hz * (double)time / ST_HZ;
        double got;

        loop_back(clock, by, STEREO_16 | speed);
        set_frame(0u, PLAYED, 0x40000u);
        set_frame(THE_RECORDING_ONES, RECORDED, 0x40000u);
        ww(CONTROL, PLAY | RECORD);
        later(time);
        got = (recorded_at() - RECORDED) / 4.0;
        /* an STE's own are a crystal's that is not quite the machine's */
        CHECK(size_of(got - pairs) <= 1.5 + (ste ? pairs / 700.0 : 0.0));
        got = (played_at() - PLAYED) / 4.0; /* what waits in it is 16 words */
        CHECK(got - pairs >= 8.0 && got - pairs <= 9.0 + (ste ? pairs / 700.0 : 0.0));
    }
    /* the divider's four bits; the connector's clock is on the connector */
    loop_back(CLOCK_32M, 0xFFF3u, STEREO_16);
    set_frame(THE_RECORDING_ONES, RECORDED, 0x40000u);
    ww(CONTROL, PLAY | RECORD);
    later(ST_MS(20u));
    CHECK(size_of((recorded_at() - RECORDED) / 4.0 - 4.0 * ST_HZ / 1024.0 / 50.0) < 1.5);
    for (uint32_t i = 1u; i < 4u; i += 2u) {
        loop_back(i, 3u, STEREO_16);
        ww(CONTROL, PLAY | RECORD);
        later(ST_MS(20u));
        CHECK_EQ(recorded_at(), RECORDED);
        CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER);
    }
}

/* Where it is, read and nothing written before, while its clock is changed
 * again and again: what has gone is by the clock there was. */
static void test_position(void)
{
    double pairs = 0.0;
    double hz = 4.0 * ST_HZ / 512.0;

    fresh(NULL);
    loop_back(CLOCK_32M, 1u, STEREO_16);
    set_frame(0u, PLAYED, 0x80000u);
    ww(CONTROL, PLAY | AGAIN);
    for (uint32_t i = 0u; i < 400u; i++) {
        const uint32_t time = 1u + draw(3000u);
        uint32_t by;

        c->cycles += 2u * time; /* and no event is looked at */
        pairs += hz * time / ST_HZ;
        CHECK(size_of((address(0x08u) - PLAYED) / 4.0 - pairs - 8.0) <= 1.5);
        set_address(0x08u, RECORDED); /* it is not moved */
        CHECK(size_of((address(0x08u) - PLAYED) / 4.0 - pairs - 8.0) <= 1.5);
        /* a clock's next word is when it was to be: half of one, at most */
        by = 1u + draw(15u);
        ww(PRESCALE, by);
        pairs = (address(0x08u) - PLAYED) / 4.0 - 8.0;
        hz = 4.0 * ST_HZ / 256.0 / (by + 1u);
        events();
        CHECK_EQ(address(0x02u), PLAYED);
    }
}

/* ------------------------------------------------------------------ */
/* What is played, and what is recorded of it                          */
/* ------------------------------------------------------------------ */

/* The word that the eighth `slot` of the frame `n` has, of a buffer that is
 * played again and again. */
static uint32_t slot_is(uint32_t mode, uint32_t bytes, uint32_t n, uint32_t slot)
{
    const uint32_t pairs = (mode >> 8 & 3u) + 1u;
    const uint32_t pair = n * pairs + slot / 2u;
    const uint32_t kind = mode & 0xC0u;
    uint32_t at_;

    if (slot >= 2u * pairs) {
        return 0u;
    }
    if (kind == MONO_8) {
        return (uint32_t)g_ram[PLAYED + pair % bytes] << 8;
    }
    if (kind == STEREO_8) {
        at_ = 2u * pair + slot % 2u;
        return (uint32_t)g_ram[PLAYED + at_ % bytes] << 8;
    }
    return half(PLAYED + (4u * pair + 2u * (slot % 2u)) % bytes);
}

static void test_words(void)
{
    uint32_t wrong = 0u;

    fresh(NULL);
    random_words();
    for (uint32_t i = 0u; i < 240u; i++) {
        static const uint8_t k_kind[4] = {STEREO_8, STEREO_16, MONO_8, MONO_8 | STEREO_16};
        const uint32_t mode = k_kind[i % 4u] | (i / 4u % 4u) << 8 | draw(4u);
        const uint32_t takes = 2u * (i / 16u % 4u + 1u); /* words of a frame */
        const uint32_t bytes = 2u * (1u + draw((i % 3u == 0u) ? 40u : 600u));
        const uint32_t want = takes * (2u + draw(100u));
        const uint32_t late = draw(3u) * draw(2000u);

        loop_back(draw(2u) * 2u, 1u + draw(3u), mode);
        ww(ADDER, 3u | (takes / 2u - 1u) << 8);
        set_frame(0u, PLAYED, bytes);
        set_frame(THE_RECORDING_ONES, RECORDED, 2u * want);
        memset(&g_ram[RECORDED - 4u], 0xEEu, 2u * want + 8u);
        ww(CONTROL, PLAY | AGAIN | (late == 0u ? RECORD : 0u));
        later(late);
        ww(CONTROL, PLAY | AGAIN | RECORD);
        later(ST_MS(25u));
        CHECK_EQ(rw(CONTROL), PLAY | AGAIN); /* it stops, at its end */
        CHECK_EQ(half(RECORDED - 2u), 0xEEEEu);
        CHECK_EQ(half(RECORDED + 2u * want), 0xEEEEu);
        {
            /* from which frame on? the first, or whichever it is */
            const uint32_t kind = ((mode & 0xC0u) == 0xC0u) ? mode & ~MONO_8 : mode;
            uint32_t n = 0u;
            uint32_t same = 0u;

            while (n < ((late == 0u) ? 1u : 400u) && same != want) {
                for (same = 0u; same < want; same++) {
                    if (half(RECORDED + 2u * same) !=
                        slot_is(kind, bytes, n + same / takes, same % takes)) {
                        break;
                    }
                }
                n++;
            }
            wrong += same != want;
        }
    }
    CHECK_EQ(wrong, 0u);

    /* once: the last words, and then none */
    loop_back(CLOCK_32M, 1u, STEREO_16);
    set_frame(0u, PLAYED, 200u);
    set_frame(THE_RECORDING_ONES, RECORDED, 400u);
    memset(&g_ram[RECORDED], 0xEEu, 404u);
    ww(CONTROL, PLAY | RECORD | THE_RECORDING_ONES);
    CHECK_EQ(rw(CONTROL), PLAY | RECORD | THE_RECORDING_ONES);
    later(ST_MS(5u));
    CHECK_EQ(rw(CONTROL), THE_RECORDING_ONES);
    CHECK_EQ(address(0x08u), RECORDED);
    CHECK(memcmp(&g_ram[RECORDED], &g_ram[PLAYED], 200u) == 0);
    for (uint32_t i = 200u; i < 400u; i++) {
        wrong |= g_ram[RECORDED + i];
    }
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(g_ram[RECORDED + 400u], 0xEEu);
    CHECK_EQ(played_at(), PLAYED); /* where it would begin again */
    CHECK_EQ(recorded_at(), RECORDED);
    CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER); /* there is nothing to do */

    /* recorded again and again, and over the memory's end */
    loop_back(CLOCK_32M, 1u, STEREO_16);
    set_frame(0u, PLAYED, 400u);
    set_frame(THE_RECORDING_ONES, RECORDED, 80u);
    ww(CONTROL, PLAY | RECORD | RECORD_AGAIN);
    later(ST_MS(5u));
    CHECK_EQ(rw(CONTROL), RECORD | RECORD_AGAIN);
    ww(CONTROL, 0u);
    set_frame(0u, 4u * MB - 40u, 80u);
    set_frame(THE_RECORDING_ONES, RECORDED, 80u);
    ww(CONTROL, PLAY | RECORD);
    later(ST_MS(5u));
    CHECK(memcmp(&g_ram[RECORDED], &g_ram[4u * MB - 40u], 40u) == 0);
    CHECK_EQ(half(RECORDED + 40u), 0xFFFFu);
    CHECK_EQ(half(RECORDED + 78u), 0xFFFFu);
    memset(&g_ram[4u * MB], 0x33u, 64u); /* the array has some more */
    set_frame(0u, PLAYED, 80u);
    set_frame(THE_RECORDING_ONES, 4u * MB - 40u, 80u);
    ww(CONTROL, PLAY | RECORD);
    later(ST_MS(5u));
    CHECK(memcmp(&g_ram[4u * MB - 40u], &g_ram[PLAYED], 40u) == 0);
    CHECK_EQ(half(4u * MB), 0x3333u);
    CHECK_EQ(rw(CONTROL), 0u);

    /* addresses that are written while it plays are the next frame's; and
     * a frame of nothing waits for one */
    set_frame(0u, PLAYED, 160u);
    set_frame(THE_RECORDING_ONES, RECORDED, 480u);
    ww(CONTROL, PLAY | AGAIN | RECORD);
    set_address(0x02u, PLAYED + 0x1000u);
    set_address(0x0Eu, PLAYED + 0x10A0u);
    CHECK(address(0x08u) >= PLAYED && address(0x08u) < PLAYED + 160u);
    later(ST_MS(5u));
    CHECK(memcmp(&g_ram[RECORDED], &g_ram[PLAYED], 160u) == 0);
    CHECK(memcmp(&g_ram[RECORDED + 160u], &g_ram[PLAYED + 0x1000u], 160u) == 0);
    CHECK(memcmp(&g_ram[RECORDED + 320u], &g_ram[PLAYED + 0x1000u], 160u) == 0);
    set_address(0x0Eu, PLAYED + 0x1000u);
    later(ST_MS(5u));
    CHECK_EQ(rw(CONTROL), PLAY | AGAIN);
    CHECK_EQ(played_at(), PLAYED + 0x1000u);
    {
        const uint32_t frames = s->sound.frames;

        set_address(0x0Eu, PLAYED + 0x1010u);
        later(ST_MS(1u));
        CHECK_EQ(address(0x02u), PLAYED + 0x1000u);
        CHECK(s->sound.frames - frames >= 14u); /* four pairs each, of 62 */
    }
    set_frame(THE_RECORDING_ONES, RECORDED, 0u);
    ww(CONTROL, PLAY | AGAIN | RECORD);
    later(ST_MS(5u));
    CHECK_EQ(rw(CONTROL), PLAY | AGAIN | RECORD);
    CHECK_EQ(recorded_at(), RECORDED);
    set_address(0x0Eu, RECORDED + 0x10u);
    later(ST_MS(1u));
    CHECK_EQ(rw(CONTROL), PLAY | AGAIN | THE_RECORDING_ONES);
    for (uint32_t i = 0u; i < 16u; i += 2u) {
        CHECK(half(RECORDED + i) == half(PLAYED + 0x1000u + (i + 0u) % 16u) ||
              half(RECORDED + i) == half(PLAYED + 0x1000u + (i + 4u) % 16u) ||
              half(RECORDED + i) == half(PLAYED + 0x1000u + (i + 8u) % 16u) ||
              half(RECORDED + i) == half(PLAYED + 0x1000u + (i + 12u) % 16u));
    }
    ww(CONTROL, 0u);

    /* played to nobody it goes all the same, to its last word, and what is
     * recorded later has none of it */
    for (uint32_t i = 0u; i < 8u; i++) {
        loop_back(CLOCK_32M, 1u, (i % 2u == 0u) ? STEREO_16 : MONO_8);
        ww(TO, DMA_CLOCKED | AT(THE_DMA, THE_DMA) | AT(CONVERTER, OUTSIDE));
        set_frame(0u, PLAYED, 2u + 2u * draw(40u));
        set_frame(THE_RECORDING_ONES, RECORDED, 160u);
        memset(&g_ram[RECORDED], 0xEEu, 160u);
        ww(CONTROL, PLAY);
        later(ST_MS(5u));
        CHECK_EQ(rw(CONTROL), 0u);
        CHECK_EQ(f->sound.play.have, 0u);
        CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER);
        ww(CONTROL, RECORD);
        later(ST_MS(5u));
        wrong = 0u;
        for (uint32_t j = 0u; j < 160u; j++) {
            wrong |= g_ram[RECORDED + j];
        }
        CHECK_EQ(wrong, 0u);
    }
    /* stopped in the middle of a word of two samples: it is forgotten, also
     * by who goes on recording */
    for (uint32_t i = 0u; i < 32u; i++) {
        loop_back(CLOCK_32M, 1u, MONO_8);
        set_frame(0u, PLAYED, 400u);
        set_frame(THE_RECORDING_ONES, RECORDED, 400u);
        ww(CONTROL, PLAY | RECORD | RECORD_AGAIN);
        later(400u + draw(512u));
        ww(CONTROL, RECORD | RECORD_AGAIN);
        CHECK(!f->sound.second);
        ww(CONTROL, (i % 2u == 0u) ? 0u : RECORD | RECORD_AGAIN);
        later(ST_MS(1u));
        ww(CONTROL, 0u);
        set_frame(THE_RECORDING_ONES, RECORDED, 80u);
        ww(CONTROL, PLAY | RECORD);
        later(ST_MS(5u));
        for (uint32_t j = 0u; j < 20u; j++) {
            CHECK_EQ(half(RECORDED + 4u * j), (uint32_t)g_ram[PLAYED + j] << 8);
        }
    }

    /* stopped, it forgets what it had, and begins again at the start */
    loop_back(CLOCK_32M, 1u, STEREO_16);
    ww(CONTROL, 0u);
    set_frame(0u, PLAYED, 1600u);
    ww(CONTROL, PLAY);
    later(3000u);
    CHECK(played_at() > PLAYED + 32u);
    ww(CONTROL, 0u);
    CHECK_EQ(played_at(), PLAYED);
    CHECK_EQ(f->sound.play.have, 0u);
    set_frame(THE_RECORDING_ONES, RECORDED, 160u);
    ww(CONTROL, PLAY | RECORD);
    later(ST_MS(5u));
    {
        /* its own clock went on by itself, or not: the frame's first pair is
         * the first thing in it */
        uint32_t at_ = 0u;

        while (at_ < 40u && half(RECORDED + at_) == 0u) {
            at_ += 4u;
        }
        CHECK(memcmp(&g_ram[RECORDED + at_], &g_ram[PLAYED], 100u) == 0);
    }
}

/* ------------------------------------------------------------------ */
/* When a frame ends                                                   */
/* ------------------------------------------------------------------ */

static bool input_7(void)
{
    return (rb(MFP) & 0x80u) != 0u;
}

/* What of a frame of `words` has gone when its last is fetched: all but the
 * FIFO's sixteen, and a frame of a sample's time is taken at once. */
static uint64_t fetched_by(uint32_t words, uint32_t period)
{
    const uint32_t before = (words > 16u) ? words - 16u : 0u;

    return (uint64_t)((before + 1u) / 2u - (before != 0u ? 1u : 0u)) * period / 4u;
}

/* A choice: it looks again when the frame's last word could be there, a
 * megabyte a second, and within 64 microseconds. */
static void looked_at(void)
{
    const falcon_channel_t *const p = &f->sound.play;

    ww(SOUND + 0x3Eu, 0u); /* nothing, and it looks */
    if (p->going) {
        const uint32_t left = (p->until - p->at) / 2u;
        const uint32_t most = (left < 128u) ? 16u * left : 2048u;

        CHECK(f->at[FALCON_EV_SOUND] >= st_now(s));
        CHECK(f->at[FALCON_EV_SOUND] <= st_now(s) + most);
    }
}

static void test_ends(void)
{
    uint32_t late = 0u;

    for (uint32_t i = 0u; i < 120u; i++) {
        const bool mono = i % 2u != 0u;
        const uint32_t by = 1u + draw(5u);
        const uint32_t period = 256u * (by + 1u); /* of 32 MHz, a pair */
        const uint32_t words = 2u * (1u + draw((i % 3u == 0u) ? 12u : 700u));
        const uint32_t control = PLAY | (i % 4u >= 2u ? AGAIN : 0u);
        uint64_t start;
        uint64_t due;

        fresh(mono ? "monitor=mono" : NULL);
        loop_back(CLOCK_32M, by, STEREO_16);
        set_frame(0u, PLAYED, 2u * words);
        CHECK_EQ(input_7(), !mono);
        /* timer A counts one */
        wb(0xFFFA07u, 0x20u);
        wb(0xFFFA13u, 0x20u);
        wb(0xFFFA1Fu, 1u);
        wb(0xFFFA19u, 8u);
        wb(0xFFFA0Bu, 0u);
        start = st_now(s);
        ww(CONTROL, control | FRAME_ENDS_A | FRAME_ENDS_7);
        due = start + fetched_by(words, period);
        while ((rb(0xFFFA0Bu) & 0x20u) == 0u && st_now(s) < due + ST_MS(1u)) {
            looked_at();
            if (words > 24u && st_now(s) + 200u < due) {
                CHECK_EQ(input_7(), mono); /* turned over while it plays */
            }
            later(16u);
        }
        CHECK(st_now(s) + 1u >= due);
        CHECK(st_now(s) <= due + 2048u + 32u); /* a choice: how late at most */
        late += st_now(s) > due + 128u;
        if ((control & AGAIN) == 0u) {
            CHECK_EQ(input_7(), !mono);
        }
        ww(CONTROL, 0u);
        CHECK_EQ(input_7(), !mono);
    }
    CHECK(late < 60u);

    /* whose, and to which of the two wires */
    for (uint32_t i = 0u; i < 64u; i++) {
        const uint32_t bits = i / 4u; /* the control's 11 to 8 */
        const uint32_t on = i % 4u;
        uint32_t count;

        fresh(NULL);
        loop_back(CLOCK_32M, 1u, STEREO_16);
        set_frame(0u, PLAYED, 400u);
        set_frame(THE_RECORDING_ONES, RECORDED, 600u);
        wb(0xFFFA1Fu, 100u);
        wb(0xFFFA19u, 8u);
        ww(CONTROL, bits << 8 | ((on & 1u) != 0u ? PLAY : 0u) |
                        ((on & 2u) != 0u ? RECORD : 0u));
        CHECK_EQ(input_7(), (bits & on & 3u) == 0u);
        CHECK_EQ(f->sound.play.going, on & 1u);
        later(ST_MS(10u));
        count = 100u - rb(0xFFFA1Fu);
        /* its input falls when none of its channels goes any more */
        CHECK_EQ(count, ((bits >> 2 & on & 3u) != 0u) ? 1u : 0u);
        CHECK(input_7());
        CHECK_EQ(rw(CONTROL), bits << 8);
    }
    /* again and again: one a frame */
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(NULL);
        loop_back(CLOCK_32M, 1u, STEREO_16);
        set_frame(0u, PLAYED, 400u); /* 100 pairs of 62.7 kHz */
        set_frame(THE_RECORDING_ONES, RECORDED, 400u);
        wb(0xFFFA1Fu, 200u);
        wb(0xFFFA19u, 8u);
        ww(CONTROL, (i == 0u) ? PLAY | AGAIN | FRAME_ENDS_A
                              : PLAY | AGAIN | RECORD | RECORD_AGAIN | 0x0800u);
        later(100u * (100u * 128u) + ((i == 0u) ? 0u : 2500u));
        CHECK_EQ(200u - rb(0xFFFA1Fu), 100u);
        CHECK(s->sound.frames >= 100u);
    }
}

/* ------------------------------------------------------------------ */
/* Through the DSP                                                     */
/* ------------------------------------------------------------------ */

/* A pair of 16 bits, each word twice what it was: JCLR #7,X:SSISR,* for the
 * next, JCLR #6 until the last is gone. */
static void doubles(void)
{
    static const uint32_t k[] = {
        0x08F4ACu, 0x004100u, /* 40: movep #$4100,x:cra: 16 bits, two words */
        0x08F4ADu, 0x003800u, /* 42: movep #$3800,x:crb: a network, both ways */
        0x08F4A1u, 0x0001F8u, /* 44: movep #$1F8,x:pcc: the port is its */
        0x0AAE87u, 0x000046u, /* 46: jclr #7,x:ssisr,* */
        0x08442Fu, /* 48: movep x:rx,x0 */
        0x208E00u, /* 49: move x0,a */
        0x200040u, /* 4A: add x0,a */
        0x0AAE86u, 0x00004Bu, /* 4B: jclr #6,x:ssisr,* */
        0x08CC2Fu, /* 4D: movep a1,x:tx */
        0x0C0046u, /* 4E: jmp $46 */
    };
    uint32_t words[sizeof(k) / 4u];

    memcpy(words, k, sizeof(k));
    dsp_program(words, sizeof(k) / 4u);
}

/* How many words recorded are twice what was played, from the one that is
 * `late` words behind on. */
static uint32_t doubled(uint32_t words, uint32_t late)
{
    uint32_t n = 0u;

    while (late + n < words &&
           half(RECORDED + 2u * (late + n)) == (2u * half(PLAYED + 2u * n) & 0xFFFFu)) {
        n++;
    }
    return n;
}

static void test_through_dsp(void)
{
    const uint32_t words = 1000u;

    for (uint32_t i = 0u; i < 6u; i++) {
        const uint32_t by = 1u + i;

        fresh(NULL);
        random_words();
        doubles();
        ww(FROM, DMA_CLOCKED | AT(THE_DMA, CLOCK_25M) | AT(DSP, CLOCK_25M) | DSP_CONNECTED);
        ww(TO, DMA_CLOCKED | AT(THE_DMA, DSP) | AT(DSP, THE_DMA) | DSP_CONNECTED |
                   AT(CONVERTER, OUTSIDE));
        ww(PRESCALE, by);
        ww(MODE, STEREO_16);
        later(ST_MS(2u));
        set_frame(0u, PLAYED, 2u * words);
        set_frame(THE_RECORDING_ONES, RECORDED, 2u * words);
        ww(CONTROL, PLAY | RECORD);
        later(ST_MS(10u) * (by + 1u));
        CHECK_EQ(rw(CONTROL), 0u);
        {
            uint32_t late = 0u;

            while (late < 8u && doubled(words, late) + late != words) {
                late++;
            }
            CHECK_EQ(late, 2u); /* a pair, and silence for it */
            CHECK_EQ(half(RECORDED) | half(RECORDED + 2u), 0u);
        }

        /* the DSP's line let go of, one way or the other: silence */
        ww(TO, rw(TO) & ~DSP_CONNECTED);
        memset(&g_ram[RECORDED], 0xEEu, 2u * words);
        ww(CONTROL, PLAY | RECORD);
        later(ST_MS(10u) * (by + 1u));
        CHECK_EQ(half(RECORDED + 400u) | half(RECORDED + 402u), 0u);
        ww(TO, rw(TO) | DSP_CONNECTED);
        ww(FROM, rw(FROM) & ~DSP_CONNECTED);
        memset(&g_ram[RECORDED], 0xEEu, 2u * words);
        ww(CONTROL, PLAY | RECORD);
        later(ST_MS(10u) * (by + 1u));
        CHECK_EQ(half(RECORDED + 400u) | half(RECORDED + 402u), 0u);
        /* back to back again, which goes on where it left off */
        ww(FROM, rw(FROM) | DSP_CONNECTED);
        ww(CONTROL, PLAY | RECORD);
        later(ST_MS(10u) * (by + 1u));
        CHECK(half(RECORDED + 400u) != 0u);
    }

    /* when it asks: each word once, as fast as they go */
    for (uint32_t i = 0u; i < 4u; i++) {
        uint64_t took;
        uint32_t late = 0u;

        fresh(NULL);
        random_words();
        doubles();
        ww(FROM, AT(THE_DMA, CLOCK_25M) | AT(DSP, CLOCK_25M) | DSP_CONNECTED);
        ww(TO, AT(THE_DMA, DSP) | AT(DSP, THE_DMA) | DSP_CONNECTED | AT(CONVERTER, OUTSIDE));
        ww(PRESCALE, 1u);
        ww(MODE, STEREO_16);
        if (i != 0u) {
            later(ST_US(100u * i));
        }
        set_frame(0u, PLAYED, 2u * words);
        set_frame(THE_RECORDING_ONES, RECORDED, 2u * words);
        took = st_now(s);
        ww(CONTROL, PLAY | RECORD | AGAIN);
        while ((rw(CONTROL) & RECORD) != 0u && st_now(s) < took + ST_MS(100u)) {
            later(64u);
        }
        took = st_now(s) - took;
        while (late < 4u && doubled(words, late) + late != words) {
            late++;
        }
        CHECK_EQ(late, 0u);
        /* a choice: 64 periods of 32 MHz a word, if the DSP is as fast */
        CHECK(took >= words * 16u && took < words * 16u + 128u);
    }

    /* one of the two ways alone is asked for, and the other has its clock */
    for (uint32_t i = 0u; i < 2u; i++) {
        uint64_t took = 0u;

        fresh(NULL);
        random_words();
        doubles();
        ww(FROM, (i == 0u ? 0u : DMA_CLOCKED) | AT(THE_DMA, CLOCK_32M) |
                     AT(DSP, CLOCK_32M) | DSP_CONNECTED);
        ww(TO, (i == 0u ? DMA_CLOCKED : 0u) | AT(THE_DMA, DSP) | AT(DSP, THE_DMA) |
                   DSP_CONNECTED | AT(CONVERTER, OUTSIDE));
        ww(PRESCALE, 1u);
        ww(MODE, STEREO_16);
        later(ST_MS(1u));
        set_frame(0u, PLAYED, 2u * words);
        set_frame(THE_RECORDING_ONES, RECORDED, 2u * words);
        ww(CONTROL, PLAY | AGAIN | RECORD);
        while ((rw(CONTROL) & RECORD) != 0u && took < ST_MS(20u)) {
            later(64u);
            took += 64u;
        }
        CHECK(took + 128u >= words / 2u * 128u && took <= words / 2u * 128u + 512u);
        { /* what was in the DSP before, or not the first of all; and then
           * every one */
            uint32_t n = 0u;
            uint32_t late = 0u;

            while (late < 6u && n != words - 6u) {
                late++;
                for (n = 0u; n < words - 6u; n++) {
                    if (half(RECORDED + 2u * (n + 6u)) !=
                        (2u * half(PLAYED + 2u * (n + 6u + 2u - late)) & 0xFFFFu)) {
                        break;
                    }
                }
            }
            CHECK_EQ(n, words - 6u);
        }
        ww(CONTROL, 0u);
        later(ST_MS(1u));
    }
}

/* Whether the DMA gives the DSP a word when that asks: its port's lines and
 * its receiver, one by one. */
static void test_asked(void)
{
    static const struct {
        uint16_t pcc, pcddr, pcd, crb;
        uint8_t ssisr;
        bool goes;
    } k[] = {
        {0x080u, 0x000u, 0x000u, 0x2000u, 0x40u, true},
        {0x1F8u, 0x000u, 0x000u, 0x2000u, 0x40u, true},
        {0x178u, 0x000u, 0x000u, 0x2000u, 0x40u, false}, /* not its line */
        {0x080u, 0x000u, 0x000u, 0x0000u, 0x40u, false}, /* it does not listen */
        {0x080u, 0x000u, 0x000u, 0xD000u, 0x40u, false},
        {0x080u, 0x000u, 0x000u, 0x2000u, 0xC0u, false}, /* it has one yet */
        {0x080u, 0x010u, 0x000u, 0x2000u, 0x40u, false}, /* by hand: not now */
        {0x080u, 0x010u, 0x010u, 0x2000u, 0x40u, true},
        {0x080u, 0x010u, 0x1EFu, 0x2000u, 0x40u, false},
        {0x080u, 0x1EFu, 0x000u, 0x2000u, 0x40u, true},
        {0x090u, 0x010u, 0x000u, 0x2000u, 0x40u, true}, /* the port's again */
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        static const uint32_t k_wait[1] = {0x0C0040u}; /* jmp $40 */

        fresh(NULL);
        random_words();
        dsp_program(k_wait, 1u);
        f->dsp.pcc = k[i].pcc;
        f->dsp.pcddr = k[i].pcddr;
        f->dsp.pcd = k[i].pcd;
        f->dsp.cra = 0x4000u; /* 16 bits */
        f->dsp.crb = k[i].crb;
        f->dsp.ssisr = k[i].ssisr;
        ww(FROM, AT(THE_DMA, CLOCK_32M) | DSP_CONNECTED);
        ww(TO, DMA_CLOCKED | AT(DSP, THE_DMA) | DSP_CONNECTED | AT(THE_DMA, OUTSIDE) |
                   AT(CONVERTER, OUTSIDE));
        ww(MODE, STEREO_16);
        set_frame(0u, PLAYED, 40u);
        ww(CONTROL, PLAY);
        later(ST_MS(1u));
        CHECK_EQ(f->dsp.ssisr & 0x80u, k[i].goes ? 0x80u : k[i].ssisr & 0x80u);
        CHECK_EQ(address(0x08u), PLAYED + (k[i].goes ? 34u : 32u)); /* one went */
        CHECK_EQ(rw(CONTROL), PLAY);
        if (k[i].goes) { /* and the others, once each is read */
            for (uint32_t w = 0u; w < 20u; w++) {
                CHECK_EQ(f->dsp.ssisr & 0x80u, 0x80u);
                CHECK_EQ(f->dsp.ssi_rx >> 8, half(PLAYED + 2u * w));
                f->dsp.ssisr &= 0x7Fu;
                CHECK_EQ(rw(CONTROL), (w < 3u) ? PLAY : 0u);
                later(ST_US(20u));
            }
            CHECK_EQ(f->dsp.ssisr & 0x80u, 0u);
            f->dsp.pcc = 0u;
            later(ST_MS(1u));
            CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER);
        }
        /* its other wire let go of, nothing of its is recorded, by the
         * clock, and it may ask as it will */
        ww(CONTROL, 0u);
        f->dsp.pcc = 0x1F8u;
        f->dsp.crb = 0x1000u;
        f->dsp.ssi_tx = 0x123456u;
        f->dsp.ssisr = 0u;
        ww(FROM, AT(THE_DMA, CLOCK_32M) | AT(DSP, CLOCK_32M));
        ww(TO, AT(DSP, THE_DMA) | DSP_CONNECTED | AT(THE_DMA, DSP) |
                   AT(CONVERTER, OUTSIDE));
        ww(PRESCALE, 1u);
        set_frame(THE_RECORDING_ONES, RECORDED, 40u);
        memset(&g_ram[RECORDED], 0xEEu, 40u);
        ww(CONTROL, RECORD);
        later(ST_US(10u));
        CHECK_EQ(rw(CONTROL), RECORD); /* two words in 16 microseconds */
        later(ST_MS(1u));
        CHECK_EQ(rw(CONTROL), 0u);
        for (uint32_t w = 0u; w < 20u; w++) {
            CHECK_EQ(half(RECORDED + 2u * w), 0u);
        }
        f->dsp.pcc = k[i].pcc;
        f->dsp.crb = k[i].crb;
        f->dsp.ssisr = k[i].goes ? 0u : k[i].ssisr;
        /* its wire let go of, they are played by the clock, to nobody */
        ww(TO, rw(TO) & ~DSP_CONNECTED);
        ww(CONTROL, 0u);
        ww(CONTROL, PLAY);
        later(ST_MS(2u));
        CHECK_EQ(rw(CONTROL), 0u);
        CHECK_EQ(f->dsp.ssisr & 0x80u, k[i].goes ? 0u : k[i].ssisr & 0x80u);
    }
}

/* The DSP sends as fast as its clock goes, whoever listens, from when it has
 * told its port to: how many words go in a time. */
static void test_dsp_alone(void)
{
    static const uint32_t k[] = {
        0x08F4ACu, 0x004100u, /* 40: movep #$4100,x:cra */
        0x08F4ADu, 0x001800u, /* 42: movep #$1800,x:crb: it sends */
        0x0AA984u, 0x000044u, /* 44: jclr #4,x:hsr,*: the host's flag 1 */
        0x08F4A1u, 0x0001F8u, /* 46: movep #$1F8,x:pcc */
        0x0AAE86u, 0x000048u, /* 48: jclr #6,x:ssisr,* */
        0x08CC2Fu, /* 4A: movep a1,x:tx */
        0x205800u, /* 4B: move (r0)+ */
        0x0C0048u, /* 4C: jmp $48 */
    };

    for (uint32_t i = 0u; i < 24u; i++) {
        const bool other = i % 2u != 0u; /* a clock that goes already */
        const uint32_t by = 1u + i / 2u % 4u;
        const uint32_t clock = (i / 8u % 2u != 0u) ? CLOCK_32M : CLOCK_25M;
        const double hz = ((clock == CLOCK_25M) ? 25175000.0 : 4.0 * ST_HZ) / 32.0 /
                          (by + 1u);
        const uint32_t time = ST_US(500u) + draw(20000u);
        double want;

        fresh(NULL);
        dsp_program(k, sizeof(k) / sizeof(k[0]));
        /* the DSP by one of the clocks, and the DMA by the other */
        ww(FROM, DMA_CLOCKED | AT(DSP, clock) | AT(THE_DMA, clock ^ CLOCK_32M) |
                     AT(CONVERTER, clock ^ CLOCK_32M) | DSP_CONNECTED);
        ww(TO, DMA_CLOCKED | AT(THE_DMA, OUTSIDE) | AT(CONVERTER, OUTSIDE));
        ww(PRESCALE, by);
        ww(MODE, STEREO_16);
        set_frame(0u, PLAYED, 4000u);
        ww(CONTROL, other ? PLAY | AGAIN : 0u);
        later(ST_MS(1u) + draw(3000u));
        CHECK_EQ(f->dsp.r[0], 0u);
        CHECK_EQ(f->dsp.ssisr & 0x50u, 0x40u);
        wb(DSP_PORT, 0x10u); /* its flag 1 */
        later(time);
        (void)rb(DSP_PORT);
        /* two words of each frame's eight, and the first at once */
        want = hz * time / ST_HZ / 4.0;
        CHECK(size_of(f->dsp.r[0] - want) <= 3.0);
        CHECK_EQ(f->dsp.ssisr & 0x10u, 0u); /* none twice */
    }
}

/* ------------------------------------------------------------------ */
/* What is heard                                                       */
/* ------------------------------------------------------------------ */

static int16_t g_heard[2u * 20000u];
static uint32_t g_nheard;

static void audio(void *ctx, const int16_t *pairs, uint32_t n)
{
    CHECK(ctx == g_heard);
    for (uint32_t i = 0u; i < n && g_nheard < 20000u; i++) {
        g_heard[2u * g_nheard] = pairs[2u * i];
        g_heard[2u * g_nheard + 1u] = pairs[2u * i + 1u];
        g_nheard++;
    }
}

/* The levels of a frame, and what comes after it. */
static void test_levels(void)
{
    fresh(NULL);
    /* one frame of one pair, of one of the sides or of both: it is heard for
     * its time, and then nothing is, and nothing goes on */
    for (uint32_t i = 0u; i < 32u; i++) {
        const uint32_t clock = (i % 2u == 0u) ? CLOCK_25M : CLOCK_32M;
        const uint32_t which = i / 2u % 4u; /* of the frame's pairs */
        const uint32_t left = (i / 8u != 1u) ? 0x1234u + i : 0u;
        const uint32_t right = (i / 8u != 0u) ? 0x9876u - i : 0u;
        uint32_t heard_for = 0u;

        /* everything else by the other clock */
        ww(FROM, DMA_CLOCKED | AT(THE_DMA, clock) | AT(DSP, clock ^ CLOCK_32M) |
                     AT(CONVERTER, clock ^ CLOCK_32M));
        ww(TO, DMA_CLOCKED | AT(CONVERTER, THE_DMA) | AT(THE_DMA, OUTSIDE));
        ww(PRESCALE, 1u);
        ww(MODE, STEREO_16 | which << 8 | which << 12);
        set_frame(0u, PLAYED, 4u * (which + 1u));
        memset(&g_ram[PLAYED], 0x55u, 16u);
        g_ram[PLAYED + 4u * which] = (uint8_t)(left >> 8);
        g_ram[PLAYED + 4u * which + 1u] = (uint8_t)left;
        g_ram[PLAYED + 4u * which + 2u] = (uint8_t)(right >> 8);
        g_ram[PLAYED + 4u * which + 3u] = (uint8_t)right;
        later(draw(1000u));
        CHECK_EQ(f->sound.out[0] | f->sound.out[1], 0);
        ww(CONTROL, PLAY);
        CHECK_EQ(rw(CONTROL), 0u); /* it has it all */
        for (uint32_t t = 0u; t < 800u; t++) {
            const int32_t now[2] = {f->sound.out[0], f->sound.out[1]};

            if ((now[0] | now[1]) != 0) { /* the two sides at once */
                CHECK_EQ(now[0], (int16_t)left);
                CHECK_EQ(now[1], (int16_t)right);
                heard_for++;
            }
            c->cycles += 2u;
            (void)rw(CONTROL);
        }
        /* 512 periods of the crystal, of 163 or 128 of the bus */
        CHECK(near_to(heard_for, (clock == CLOCK_25M) ? 163u : 128u));
        CHECK_EQ(f->sound.out[0] | f->sound.out[1], 0);
        later(ST_MS(1u));
        CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER);
    }

    /* the last pair of what was played to nobody is not what is heard first */
    loop_back(CLOCK_32M, 1u, STEREO_16 | 0x3300u);
    ww(TO, DMA_CLOCKED | AT(CONVERTER, OUTSIDE) | AT(THE_DMA, OUTSIDE));
    memset(&g_ram[PLAYED], 0x40u, 160u);
    memset(&g_ram[PLAYED + 160u], 0x00u, 1600u);
    set_frame(0u, PLAYED, 160u);
    ww(CONTROL, PLAY);
    later(ST_MS(5u));
    ww(TO, DMA_CLOCKED | AT(CONVERTER, THE_DMA) | AT(THE_DMA, OUTSIDE));
    set_frame(0u, PLAYED + 160u, 1600u);
    ww(CONTROL, PLAY);
    for (uint32_t t = 0u; t < 1000u; t++) {
        CHECK_EQ(f->sound.out[0] | f->sound.out[1], 0);
        c->cycles += 2u;
        (void)rw(CONTROL);
    }
    ww(CONTROL, 0u);
}

/* What is recorded begins with a frame of its source's, whatever another
 * clock is at. */
static void test_first_word(void)
{
    static const uint32_t k_wait[1] = {0x0C0040u}; /* jmp $40 */

    fresh(NULL);
    dsp_program(k_wait, 1u);
    f->dsp.pcc = 0x1F8u; /* its port goes, by the other clock */
    for (uint32_t i = 0u; i < 0x2000u; i++) {
        g_ram[PLAYED + 2u * i] = (uint8_t)(i % 8u);
        g_ram[PLAYED + 2u * i + 1u] = (uint8_t)(i / 8u);
    }
    for (uint32_t i = 0u; i < 200u; i++) {
        const uint32_t clock = (i % 2u == 0u) ? CLOCK_25M : CLOCK_32M;
        uint32_t wrong = 0u;

        ww(CONTROL, 0u);
        ww(FROM, DMA_CLOCKED | AT(THE_DMA, clock) | AT(DSP, clock ^ CLOCK_32M) |
                     AT(CONVERTER, clock ^ CLOCK_32M) | DSP_CONNECTED);
        ww(TO, DMA_CLOCKED | AT(CONVERTER, OUTSIDE) | AT(THE_DMA, THE_DMA));
        ww(PRESCALE, 1u + i % 5u);
        ww(MODE, STEREO_16 | 0x300u);
        ww(ADDER, 0x303u);
        set_frame(0u, PLAYED, 0x4000u);
        set_frame(THE_RECORDING_ONES, RECORDED, 64u);
        ww(CONTROL, PLAY | AGAIN);
        later(draw(1500u));
        ww(CONTROL, PLAY | AGAIN | RECORD);
        later(ST_MS(2u));
        CHECK_EQ(rw(CONTROL), PLAY | AGAIN);
        for (uint32_t w = 0u; w < 32u; w++) {
            wrong += g_ram[RECORDED + 2u * w] != w % 8u;
        }
        CHECK_EQ(wrong, 0u);
    }
}

/* So many times 1.5 dB. */
static double decibels(int32_t steps)
{
    const double one = 1.1885022274370185; /* 10 to the 1.5/20th */
    double v = 1.0;

    for (int32_t i = 0; i < steps; i++) {
        v *= one;
    }
    for (int32_t i = 0; i > steps; i--) {
        v /= one;
    }
    return v;
}

/* What is given to the platform, some hundreds of samples at a time, when
 * all of it is from now on. */
static const int16_t *heard_now(void)
{
    later(ST_MS(24u));
    g_nheard = 0u;
    later(ST_MS(24u));
    CHECK(g_nheard >= 512u && g_nheard <= 2000u);
    return &g_heard[2u * (g_nheard - 1u)];
}

static void levels(uint32_t left, uint32_t right)
{
    for (uint32_t i = 0u; i < 4000u; i += 4u) {
        g_ram[PLAYED + i] = (uint8_t)(left >> 8);
        g_ram[PLAYED + i + 1u] = (uint8_t)left;
        g_ram[PLAYED + i + 2u] = (uint8_t)(right >> 8);
        g_ram[PLAYED + i + 3u] = (uint8_t)right;
    }
}

static void test_heard(void)
{
    int32_t out[2];

    g_io.audio = audio;
    g_io.audio_ctx = g_heard;
    g_io.audio_hz = 48000u;
    fresh(NULL);
    g_io.audio = NULL;
    g_io.audio_hz = 0u;

    /* a level of each side, and what the attenuators make of it: the left's
     * is the higher half, and 1.5 dB a step */
    loop_back(CLOCK_25M, 1u, STEREO_16);
    ww(TO, DMA_CLOCKED | AT(CONVERTER, THE_DMA) | AT(THE_DMA, OUTSIDE));
    set_frame(0u, PLAYED, 4000u);
    levels(20000u, 0x10000u - 12000u);
    ww(CONTROL, PLAY | AGAIN);
    for (uint32_t i = 0u; i < 18u; i++) {
        const uint32_t left = i % 16u;
        const uint32_t right = (i * 7u + 3u) % 16u;
        const double want_left = 15000.0 * decibels(-(int32_t)left);
        const double want_right = -9000.0 * decibels(-(int32_t)right);
        const int16_t *now;

        ww(VOLUME, (left << 8) | right << 4);
        now = heard_now();
        CHECK(size_of(now[0] - want_left) <= 3.0);
        CHECK(size_of(now[1] - want_right) <= 3.0);
    }
    ww(VOLUME, 0u);
    ww(ADDER, 1u); /* the matrix's not added */
    CHECK(size_of(heard_now()[0]) <= 3.0);
    CHECK(size_of(heard_now()[1]) <= 3.0);
    ww(ADDER, 3u);

    /* a step from one level to another is the mean of the two in the sample
     * it falls in, and there are as many samples as the platform has */
    levels(0u, 0u);
    for (uint32_t i = 0u; i < 2000u; i++) {
        g_ram[PLAYED + i] = (i % 4u == 0u) ? 0x40u : 0u; /* the left's */
    }
    (void)heard_now();
    g_nheard = 0u;
    later(ST_MS(200u));
    CHECK(g_nheard + 600u >= 9600u && g_nheard <= 9600u + 600u);
    {
        /* 1000 pairs, half of them loud, of 49170 a second: 976 samples */
        uint32_t loud = 0u;
        uint32_t between = 0u;
        uint32_t last = 0u;

        for (uint32_t i = 976u; i < 9u * 976u; i++) {
            const int32_t v = g_heard[2u * i];

            CHECK(v >= -1 && v <= 12288);
            CHECK(g_heard[2u * i + 1u] >= -1 && g_heard[2u * i + 1u] <= 1);
            loud += v >= 12286;
            between += v > 1 && v < 12286;
            /* from one to the next, half of that time: none is early, and
             * none late */
            if (v < 12286 && g_heard[2u * i + 2u] >= 12286) {
                CHECK(last == 0u || size_of(i - last - 976.2) <= 1.5);
                last = i;
            } else if (last != 0u && v >= 12286 && g_heard[2u * i + 2u] < 12286) {
                CHECK(size_of(i - last - 488.1) <= 1.5);
            }
        }
        CHECK(last != 0u);
        CHECK(loud > 8u * 486u && loud < 8u * 490u);
        CHECK(between >= 8u && between <= 17u);
    }

    /* which of the frame's four pairs */
    for (uint32_t i = 0u; i < 4u; i++) {
        ww(CONTROL, 0u);
        ww(MODE, STEREO_16 | 0x300u | i << 12);
        for (uint32_t w = 0u; w < 2000u; w++) {
            g_ram[PLAYED + 2u * w] = (uint8_t)(0x10u * (w % 8u));
            g_ram[PLAYED + 2u * w + 1u] = 0u;
        }
        ww(CONTROL, PLAY | AGAIN);
        {
            const int16_t *const now = heard_now();

            CHECK(size_of(now[0] - 2.0 * i * 0x1000 * 3 / 4) <= 3.0);
            CHECK(size_of(now[1] - (2.0 * i + 1.0) * 0x1000 * 3 / 4) <= 3.0);
        }
    }
    /* stopped, it is quiet, and then there is nothing to do */
    ww(CONTROL, 0u);
    later(ST_MS(1u));
    CHECK_EQ(f->sound.out[0] | f->sound.out[1], 0u);
    later(ST_MS(1u));
    CHECK(f->at[FALCON_EV_SOUND] == ST_NEVER);

    /* the YM2149's part: by the ADC's gain, the left's the higher half, of
     * which the middle is an ST's, if it is what that listens to */
    for (uint32_t i = 0u; i < 400u; i++) {
        const uint32_t input = draw(0x400u);
        const uint32_t adder = draw(4u);
        const uint32_t volume = draw(16u) << 8 | draw(16u) << 4;
        const int32_t ym = (int32_t)draw(30000u) - 15000;

        ww(INPUT, input);
        ww(ADDER, adder);
        ww(VOLUME, volume);
        falcon_digital.mix(s, ym, out);
        for (uint32_t side = 0u; side < 2u; side++) {
            const bool on = (adder & 1u) != 0u &&
                            (input & ((side == 0u) ? 0x200u : 0x100u)) != 0u;
            const uint32_t gain = (side == 0u) ? input >> 4 & 15u : input & 15u;
            const uint32_t less = (side == 0u) ? volume >> 8 : volume >> 4 & 15u;
            double want = on ? ym * decibels((int32_t)gain - 8) : 0.0;

            want *= decibels(-(int32_t)less);
            want = (want > 32767.0) ? 32767.0 : (want < -32768.0) ? -32768.0 : want;
            CHECK(size_of(out[side] - want) <= 3.0 + size_of(want) / 300.0);
        }
    }

    /* each of the two's steps, to the last figure: of 4096, rounded; and
     * what there is no room for is the loudest there is */
    ww(ADDER, 1u);
    for (uint32_t i = 0u; i < 256u; i++) {
        const uint32_t gain = i & 15u;
        const uint32_t less = i >> 4;
        const int64_t up = (int64_t)(4096.0 * decibels((int32_t)gain) + 0.5);
        const int64_t middle = (int64_t)(4096.0 * decibels(8) + 0.5);
        const int64_t down = (int64_t)(4096.0 * decibels(-(int32_t)less) + 0.5);

        for (int32_t ym = -32768; ym < 32768; ym += (int32_t)(1u + draw(1500u))) {
            int64_t want = ym * up / middle * down / 4096;

            want = (want > 32767) ? 32767 : (want < -32768) ? -32768 : want;
            ww(INPUT, 0x300u | gain << 4 | (15u - gain));
            ww(VOLUME, less << 8);
            falcon_digital.mix(s, ym, out);
            CHECK_EQ(out[0], (int32_t)want);
            ww(INPUT, 0x300u | (15u - gain) << 4 | gain);
            ww(VOLUME, less << 4);
            falcon_digital.mix(s, ym, out);
            CHECK_EQ(out[1], (int32_t)want);
        }
    }
    ww(INPUT, 0x088u); /* to neither side */
    falcon_digital.mix(s, 20000, out);
    CHECK_EQ(out[0] | out[1], 0);
    ww(INPUT, 0x388u);
    ww(ADDER, 0u); /* nor added */
    falcon_digital.mix(s, 20000, out);
    CHECK_EQ(out[0] | out[1], 0);

    /* and recorded, when it is that the DMA listens to */
    fresh(NULL);
    loop_back(CLOCK_32M, 1u, STEREO_16);
    ww(FROM, DMA_CLOCKED | AT(CONVERTER, CLOCK_32M));
    ww(TO, DMA_CLOCKED | AT(THE_DMA, CONVERTER) | AT(CONVERTER, OUTSIDE));
    for (uint32_t i = 0u; i < 4u; i++) {
        s->psg.heard = (int16_t)(1234 - 2000 * (int32_t)(i & 1u));
        ww(INPUT, i << 8);
        ww(ADDER, 3u | 0x100u);
        set_frame(THE_RECORDING_ONES, RECORDED, 80u);
        memset(&g_ram[RECORDED], 0xEEu, 80u);
        ww(CONTROL, RECORD);
        later(ST_MS(2u));
        CHECK_EQ(rw(CONTROL), 0u);
        CHECK_EQ(half(RECORDED), (i & 2u) != 0u ? (uint16_t)s->psg.heard : 0u);
        CHECK_EQ(half(RECORDED + 2u), (i & 1u) != 0u ? (uint16_t)s->psg.heard : 0u);
        CHECK_EQ(half(RECORDED + 4u) | half(RECORDED + 6u), 0u); /* one pair */
        CHECK_EQ(half(RECORDED + 72u), half(RECORDED));
    }
}

void test_falconsound(void)
{
    test_registers();
    test_rates();
    test_position();
    test_words();
    test_first_word();
    test_ends();
    test_through_dsp();
    test_asked();
    test_dsp_alone();
    test_levels();
    test_heard();
}
