/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_amigarun.c - an Amiga as the platform has it: its run hook, by programs
 * of a few words; the wall's clock; what it makes of the memory it is given;
 * its RESET; what it says to the platform and what it does without one.
 */

#define FIXTURE_MB 20u
#include "amiga_fixture.h"

#include "emu/emu_jit.h"
#include "m68k/m68k_code.h"
#include "m68k/m68k_disasm.h"

#define PAL_FRAME (313u * 227u) /* colour clocks */
#define SOUND_HZ 44100u

static emu_cpu_t *g_cpu;
static bool g_jit;

static uint32_t g_slept;

static void sleep_us(uint32_t us)
{
    g_slept += us;
}

static int64_t g_loud[2];
static uint32_t g_heard;
static int16_t g_last[2];

static void sound(void *ctx, const int16_t *pairs, uint32_t n)
{
    CHECK(ctx == &g_heard);
    CHECK(n != 0u);
    for (uint32_t i = 0u; i < n; i++) {
        for (uint32_t side = 0u; side < 2u; side++) {
            g_last[side] = pairs[2u * i + side];
            g_loud[side] += (g_last[side] < 0) ? -(int64_t)g_last[side] : g_last[side];
        }
    }
    g_heard += n;
}

/* What the programs are: at this place in the ROM. */
#define SLEEPS 0x100u  /* stop #$2000, over and over */
#define FOR_EVER 0x108u /* stop #$2700 */
#define ANSWERS 0x120u /* the blank's interrupt: a count at 400 */
#define SOUNDS 0x140u  /* voice 1's: where the beam is, to (a0)+, and a word */
#define RESETS 0x160u
#define TIMER_A 0x180u /* CIA A's interrupt: the beam to (a0)+ */
#define TIMER_B 0x1A0u /* and B's, to (a1)+ */

static void program(const char *options, uint32_t ram)
{
    static const uint16_t k_sleeps[] = {0x4E72u, 0x2000u, 0x60FAu, 0x4E71u,
                                        0x4E72u, 0x2700u, 0x60FAu};
    static const uint16_t k_answers[] = {0x33FCu, 0x0020u, 0x00DFu, 0xF09Cu, 0x5278u, 0x0400u,
                                         0x4E73u};
    static const uint16_t k_sounds[] = {0x30F9u, 0x00DFu, 0xF006u, 0x33FCu, 0x0100u, 0x00DFu,
                                        0xF09Cu, 0x33FCu, 0x4000u, 0x00DFu, 0xF0BAu, 0x4E73u};
    static const uint16_t k_resets[] = {0x4E70u, 0x60FEu};
    static const uint16_t k_timer_a[] = {0x30F9u, 0x00DFu, 0xF006u, 0x4A39u, 0x00BFu, 0xED01u,
                                         0x33FCu, 0x0008u, 0x00DFu, 0xF09Cu, 0x4E73u};
    static const uint16_t k_timer_b[] = {0x32F9u, 0x00DFu, 0xF006u, 0x4A39u, 0x00BFu, 0xDD00u,
                                         0x33FCu, 0x2000u, 0x00DFu, 0xF09Cu, 0x4E73u};
    static const struct {
        uint32_t at;
        const uint16_t *words;
        uint32_t n;
    } k[] = {{SLEEPS, k_sleeps, sizeof(k_sleeps) / 2u},
             {ANSWERS, k_answers, sizeof(k_answers) / 2u},
             {SOUNDS, k_sounds, sizeof(k_sounds) / 2u},
             {RESETS, k_resets, sizeof(k_resets) / 2u},
             {TIMER_A, k_timer_a, sizeof(k_timer_a) / 2u},
             {TIMER_B, k_timer_b, sizeof(k_timer_b) / 2u}};

    CHECK(switch_on(ram, options) == NULL);
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t n = 0u; n < k[i].n; n++) {
            put16(&g_rom[k[i].at + 2u * n], k[i].words[n]);
        }
    }
    wb(CIA_A + 0x200u, 3u); /* the ROM away from 0 */
    wb(CIA_A, 2u);
    memset(a->chip, 0, 0x4000u);
    put32(&a->chip[0x6C], ROM_AT + ANSWERS);
    put32(&a->chip[0x70], ROM_AT + SOUNDS);
    put32(&a->chip[0x68], ROM_AT + TIMER_A);
    put32(&a->chip[0x78], ROM_AT + TIMER_B);
    g_cpu = (emu_cpu_t *)(void *)c;
    /* once it is there, as a platform does */
    CHECK(amiga_frontend.select_backend(g_cpu, g_jit));
}

/* Is there a translator for a 68000? */
static bool has_jit(void)
{
    fresh("");
    return amiga_frontend.select_backend((emu_cpu_t *)(void *)c, true);
}

static emu_run_reason_t run(uint32_t budget, uint32_t *n)
{
    *n = 0u;
    return amiga_frontend.run(g_cpu, budget, n);
}

static uint32_t word_at(uint32_t at)
{
    return (uint32_t)a->chip[at] << 8 | a->chip[at + 1u];
}

/* A budget kept, a frame at the most, STOP as time that passes and not as
 * instructions, and a STOP that nothing can end as the end. */
static void test_run(const char *options, uint32_t ram)
{
    uint64_t t;
    uint32_t n;

    program(options, ram);
    CHECK_EQ(run(100u, &n), EMU_RUN_BUDGET);
    CHECK(n >= 100u && n < (g_jit ? 200u : 101u)); /* a block is whole */
    CHECK_EQ64(a->agnus.frames, 0u);
    if (a->core == M68K_MODEL_68000) {
        /* bra.s is 10, and the next begins on the bus's even slot */
        t = c->cycles;
        (void)run(1000u, &n);
        CHECK(n >= 1000u && n < (g_jit ? 1100u : 1001u));
        CHECK_EQ64(c->cycles - t, 12u * n);
        t = c->cycles;
        CHECK_EQ(amiga_frontend.step(g_cpu), EMU_RUN_BUDGET);
        CHECK_EQ64(c->cycles - t, 12u);
    }
    CHECK_EQ(run(100000000u, &n), EMU_RUN_BUDGET);
    CHECK_EQ64(a->agnus.frames, 1u);
    CHECK(c->cycles / a->cck >= PAL_FRAME && c->cycles / a->cck < PAL_FRAME + 8u);

    /* asleep, with nobody to wake it */
    c->pc = ROM_AT + SLEEPS;
    t = c->cycles;
    CHECK_EQ(run(1000000u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(n, 1u);
    CHECK_EQ64(a->agnus.frames, 2u);
    CHECK((c->cycles - t) / a->cck >= PAL_FRAME - 16u &&
          (c->cycles - t) / a->cck <= PAL_FRAME + 8u);
    CHECK_EQ(c->state, EMU_STATE_WFI);

    /* and with the blank to do so: its taking, which counts for one, three of
     * the handler's, bra and stop */
    reg(0x09Au, 0xC020u);
    reg(0x09Cu, 0x0020u);
    (void)run(1000000u, &n);
    CHECK_EQ(n, 0u);
    CHECK_EQ(word_at(0x400u), 0u);
    for (uint32_t i = 1u; i < 10u; i++) {
        CHECK_EQ(run(1000000u, &n), EMU_RUN_BUDGET);
        CHECK_EQ(n, 6u);
        CHECK_EQ(word_at(0x400u), i);
        CHECK_EQ64(a->agnus.frames, 3u + i);
    }

    /* for ever: that is the end, at once */
    c->state = EMU_STATE_RUNNING;
    c->attn.why.state = 0u;
    c->pc = ROM_AT + FOR_EVER;
    m68k_set_sr(c, 0x2700u);
    CHECK_EQ(run(1000000u, &n), EMU_RUN_WFI);
    CHECK_EQ(n, 1u);
    CHECK_EQ64(a->agnus.frames, 12u);
    /* and a halt is */
    c->state = EMU_STATE_RUNNING;
    c->attn.why.state = 0u;
    amiga_frontend.halt(g_cpu);
    CHECK_EQ(run(1000000u, &n), EMU_RUN_HALTED);
    CHECK_EQ(n, 0u);
}

/* The wall's clock, kept once a frame; without one, or without a way to wait,
 * it does not. */
static void test_pace(void)
{
    static const struct {
        const char *with;
        uint32_t us; /* a frame's */
    } k[] = {{"", 20032u}, {"ntsc", 16715u}};

    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t us = k[i].us;
        uint32_t n;

        g_io.sleep_us = sleep_us;
        program(k[i].with, MB);
        g_slept = 0u;
        amiga_frontend.set_time(g_cpu, 0u);
        for (uint32_t f = 0u; f < 3u; f++) {
            (void)run(1000000u, &n);
        }
        CHECK_EQ(g_slept, 0u); /* there is no clock */
        amiga_frontend.set_time(g_cpu, 5000000u);
        (void)run(1000000u, &n);
        CHECK_EQ(g_slept, 0u); /* the first says when it began */
        (void)run(1000000u, &n);
        CHECK(g_slept >= us - 3u && g_slept <= us + 3u);
        g_slept = 0u;
        amiga_frontend.set_time(g_cpu, 5000000u + us + 10000u);
        (void)run(1000000u, &n);
        CHECK(g_slept >= us - 10004u && g_slept <= us - 9996u);
        g_slept = 0u;
        /* a little late it makes up for, a fifth of a second it is let off */
        amiga_frontend.set_time(g_cpu, 5000000u + 3u * us + 199000u);
        (void)run(1000000u, &n);
        CHECK_EQ(g_slept, 0u);
        amiga_frontend.set_time(g_cpu, 5000000u + 3u * us);
        (void)run(1000000u, &n);
        CHECK(g_slept >= us - 5u && g_slept <= us + 5u);
        g_slept = 0u;
        amiga_frontend.set_time(g_cpu, 5000000u + 5u * us + 201000u);
        (void)run(1000000u, &n);
        CHECK_EQ(g_slept, 0u);
        (void)run(1000000u, &n);
        CHECK(g_slept >= us - 3u && g_slept <= us + 3u);
        g_io.sleep_us = NULL;
        program(k[i].with, MB);
        g_slept = 0u;
        for (uint32_t f = 0u; f < 3u; f++) {
            (void)run(1000000u, &n);
        }
        CHECK_EQ(g_slept, 0u);
        amiga_frontend.set_time(g_cpu, 0u);
    }
}

/* How far apart two places of the beam are, of which only 8 bits of the line
 * are known, and 57 lines of a frame are there twice. */
static bool apart(uint32_t was, uint32_t is, uint32_t clocks, uint32_t about)
{
    const uint32_t d = ((is >> 8) * 227u + (is & 0xFFu) + 2u * 256u * 227u -
                        (was >> 8) * 227u - (was & 0xFFu)) %
                       (256u * 227u);
    const uint32_t over = 199u * 227u; /* 256 - 57 */

    return (d + about >= clocks && d <= clocks + about) ||
           (d + about >= clocks + over && d <= clocks + over + about);
}

/* A timer of each CIA interrupts in its own slot, not at the line's end. */
static void test_timers(void)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t base = (i == 0u) ? CIA_A : CIA_B;
        const uint32_t latch = (i == 0u) ? 999u : 698u;
        const uint32_t clocks = 5u * (latch + 1u);
        uint32_t n;
        uint32_t times;

        program("", MB);
        c->r[8] = c->r[9] = 0x1000u;
        reg(0x09Au, 0xE008u);
        wb(base + 0x400u, latch & 0xFFu);
        wb(base + 0x500u, latch >> 8);
        wb(base + 0xD00u, 0x81u);
        wb(base + 0xE00u, 0x11u);
        c->pc = ROM_AT + SLEEPS;
        c->sr_sys = 0x2000u;
        for (uint32_t f = 0u; f < 10u; f++) {
            (void)run(1000000u, &n);
        }
        times = (c->r[8u + i] - 0x1000u) / 2u;
        CHECK_EQ(c->r[9u - i], 0x1000u);
        CHECK(times >= PAL_FRAME * 10u / clocks - 1u && times <= PAL_FRAME * 10u / clocks);
        for (uint32_t k = 1u; k < times; k++) {
            CHECK(apart(word_at(0x1000u + 2u * k - 2u), word_at(0x1000u + 2u * k), clocks, 4u));
        }
    }
}

/* The chips go on by a slot or by a hundred, and are the same: whoever is
 * brought up late sees what is written meanwhile, by the Copper too, when it
 * was written. And no level of the processor's moves before the moment for
 * which it was told to stop. */
static void noise(uint32_t trial)
{
    static const char *const k_with[] = {"slow=0,chip=256", "ntsc,chips=ecs,slow=0,chip=256",
#if defined(M68K_020) && M68K_020
                                         "model=1200,chip=256",
#endif
    };
    static uint8_t image[8u * 11u * 512u];
    uint32_t at = 0x10000u;

    /* a disk that turns, if one is chosen; to be written to or not */
    memset(&g_io, 0, sizeof(g_io));
    for (uint32_t i = 0u; i < sizeof(image); i++) {
        image[i] = (uint8_t)rnd();
    }
    g_io.floppy[0].data = image;
    g_io.floppy[0].size = sizeof(image);
    g_io.floppy[0].read_only = trial % 5u == 0u;
    program(k_with[trial % (sizeof(k_with) / sizeof(k_with[0]))], MB);
    for (uint32_t i = 0u; i < 256u * KB; i += 2u) {
        put16(&a->chip[i], rnd());
    }
    for (uint32_t line = 0u; line < 250u; line++) {
        for (uint32_t n = below(6u); n != 0u; n--) {
            /* DSKLEN to the colours, but for what the Copper runs by */
            const uint32_t r = (below(8u) == 0u) ? 0x09Cu : 0x024u + 2u * below(0x0C0u);
            uint32_t v = rnd();

            if (r >= 0x080u && r < 0x08Eu) {
                continue;
            }
            if (r == 0x096u) {
                v = below(4u) != 0u ? 0x8000u | (v & 0x7FFu) : v & 0x7Fu;
            } else if (r == 0x09Au) {
                v = (v & 0x3FFFu) | (below(8u) != 0u ? 0xC000u : 0u);
            } else if (r == 0x058u || r == 0x05Eu) {
                v = 0x0040u * (1u + below(8u)) + 1u + below(20u);
            } else if (r == 0x05Cu) {
                v = 1u + below(8u);
            } else if (r >= 0x0A0u && r < 0x0E0u && (r & 0xEu) == 4u) {
                v = 1u + below(8u);
            } else if (r >= 0x0A0u && r < 0x0E0u && (r & 0xEu) == 6u) {
                v = 100u + below(400u);
            }
            put16(&a->chip[at], r);
            put16(&a->chip[at + 2u], v);
            at += 4u;
        }
        put16(&a->chip[at], line << 8 | (rnd() & 0xFEu) | 1u);
        put16(&a->chip[at + 2u], 0xFFFEu);
        at += 4u;
    }
    put32(&a->chip[at], 0xFFFFFFFEu);
    reg(0x02Eu, 2u);
    regl(0x080u, 0x10000u);
    for (uint32_t v = 0u; v < 4u; v++) {
        reg(0x0A4u + 16u * v, 2u);
        reg(0x0A6u + 16u * v, 200u + below(200u));
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t base = (i == 0u) ? CIA_A : CIA_B;

        for (uint32_t t = 0u; t < 2u; t++) {
            wb(base + 0x400u + 0x200u * t, rnd());
            wb(base + 0x500u + 0x200u * t, below(4u));
            wb(base + 0xE00u + 0x100u * t, 0x11u);
        }
        wb(base + 0xD00u, (trial & 1u << i) != 0u ? 0x83u : 0x03u);
    }
    wb(CIA_B + 0x300u, 0xFFu);
    wb(CIA_B + 0x100u, 0x7Fu);
    wb(CIA_B + 0x100u, (trial % 3u != 0u) ? 0x77u : 0x7Fu);
    reg(0x07Eu, (trial % 4u != 0u) ? 0x4489u : 0u);
    reg(0x09Eu, 0x8100u | (rnd() & 0x7600u));
    reg(0x09Au, 0xC000u | rnd());
    reg(0x096u, 0x8380u | (rnd() & 0x5Fu));
    regl(0x020u, 0x30000u);
    for (uint32_t i = 0u, v = rnd() | 0x8000u; i < 2u; i++) {
        reg(0x024u, v);
    }
}

static void test_strides(void)
{
    static amiga_t was, one;
    static uint8_t was_mem[256u * KB], one_mem[256u * KB];
    uint32_t asked[8] = {0u};

    for (uint32_t trial = 0u; trial < 1000u; trial++) {
        uint64_t cycles;
        const uint32_t much = 1u + below(3u * 227u);
        uint64_t one_cycles, when, end;
        uint32_t early = 0u;

        noise(trial);
        pass(below(400u * 227u));
        /* what was asked for is answered, so that it can be again */
        (void)rb(CIA_A + 0xD00u);
        (void)rb(CIA_B + 0xD00u);
        reg(0x09Cu, 0x7FFFu);
        a->blit.writes = NULL;
        amiga_plan(a);
        when = c->deadline / a->cck;
        cycles = c->cycles;
        memcpy(&was, a, sizeof(was));
        memcpy(was_mem, a->chip, sizeof(was_mem));
        end = a->agnus.at + much;
        while (a->agnus.at < end) {
            amiga_catch_up(a, a->agnus.at + 1u);
            if (a->levels != was.levels && a->agnus.at < when && !was.blit.busy) {
                early++;
            }
        }
        CHECK_EQ(early, 0u);
        for (uint32_t i = 1u; i < 7u; i++) {
            asked[i] += ((a->levels ^ was.levels) >> i & 1u) != 0u ? 1u : 0u;
        }
        memcpy(&one, a, sizeof(one));
        memcpy(one_mem, a->chip, sizeof(one_mem));
        one_cycles = c->cycles;

        memcpy(a, &was, sizeof(was));
        memcpy(a->chip, was_mem, sizeof(was_mem));
        c->cycles = cycles;
        while (a->agnus.at < end) {
            const uint64_t far = a->agnus.at + 1u + below(300u);

            amiga_catch_up(a, (far < end) ? far : end);
        }
        CHECK_EQ64(c->cycles, one_cycles);
        CHECK_EQ(memcmp(a->chip, one_mem, sizeof(one_mem)), 0);
        if (memcmp(a, &one, sizeof(one)) != 0) {
            const uint8_t *const p = (const uint8_t *)a;
            const uint8_t *const q = (const uint8_t *)&one;
            uint32_t b = 0u;

            while (p[b] == q[b]) {
                b++;
            }
            printf("trial %u, %u slots: byte %u\n", trial, much, b);
            CHECK(false);
        }
    }
    for (uint32_t i = 1u; i < 7u; i++) {
        CHECK(asked[i] > 5u);
    }
}

/* Whatever is asked of a chip is asked of it as it is now, and when the
 * processor is to stop next is found again. */
static void test_now(void)
{
    static const struct {
        uint32_t addr;
        bool write;
        bool plans;
    } k[] = {
        {CHIPS + 0x006u, false, false}, {CHIPS + 0x180u, true, true}, {CIA_A, false, true},
        {CIA_B + 0x100u, false, true},  {CIA_A + 0x400u, true, true}, {0xDA9000u, false, true},
        {0xDAA000u, true, true},        {0xDC0001u, false, true},     {0xDC0035u, true, true},
    };

    program("model=600,clock", 2u * MB);
    for (uint32_t n = 0u; n < 3000u; n++) {
        const uint32_t i = n % (sizeof(k) / sizeof(k[0]));
        uint32_t v = 0u;
        uint64_t now;

        c->cycles += 2u * below((n % 7u == 0u) ? 100000u : 300u);
        now = c->cycles / 2u;
        c->deadline = 0u;
        if (k[i].write) {
            wb(k[i].addr, 0u);
        } else {
            v = (k[i].addr % 2u == 0u) ? rw(k[i].addr) : rb(k[i].addr);
        }
        CHECK(a->agnus.at >= now && a->agnus.at <= now + 8u); /* refresh is before it */
        if (i == 0u) {
            const uint32_t in = (uint32_t)(now % PAL_FRAME);

            CHECK_EQ(v, (in / 227u & 0xFFu) << 8 | in % 227u);
        }
        if (k[i].plans) {
            const uint64_t when = c->deadline;

            CHECK(when != 0u);
            amiga_plan(a);
            CHECK_EQ64(c->deadline, when);
        }
        now = c->cycles / 2u;
        amiga_catch_up(a, amiga_now(a));
    }
}

/* With four planes of high resolution there is no slot for the processor
 * while they are fetched: it waits, and has the first that is free. */
static void test_waits(void)
{
    uint32_t waited = 0u;

    program("", MB);
    reg(0x08Eu, 0x2C81u);
    reg(0x090u, 0x2CC1u);
    reg(0x092u, 0x3Cu);
    reg(0x094u, 0xD4u);
    reg(0x100u, 0xC200u);
    reg(0x096u, 0x8300u);
    while (a->agnus.v != 60u) {
        pass(50u);
    }
    for (uint32_t n = 0u; n < 2000u; n++) {
        uint64_t from;
        uint32_t h;

        if (a->agnus.v > 290u || a->agnus.v < 50u) {
            pass(200u);
            n--;
            continue;
        }
        pass(below(300u));
        c->cycles = a->agnus.at * 2u;
        from = c->cycles;
        h = a->agnus.h;
        (n % 2u != 0u) ? (void)rw(CHIPS + 0x010u) : ww(CHIPS + 0x09Eu, 0u);
        if (h >= 0x3Cu && h <= 0xDBu) {
            CHECK_EQ(a->agnus.h, 0xDDu); /* it had DCh */
            waited++;
        } else if (h < 0x3Au || h == 0xDCu || h == 0xDDu) {
            CHECK_EQ64(a->agnus.at - from / 2u, 1u + (h & 1u));
        }
        /* a memory cycle of its own has two of them */
        CHECK_EQ64(c->cycles, (a->agnus.at - from / 2u <= 2u) ? from
                                                              : 2u * a->agnus.at - 4u);
    }
    CHECK(waited > 500u);
}

/* The two pins of CIA A that are the light and the ROM's place. */
static void test_pins(void)
{
    program("", MB);
    for (uint32_t n = 0u; n < 400u; n++) {
        const uint32_t v = below(4u);

        wb(CIA_A, v);
        CHECK_EQ(a->audio.filter, (v & 2u) == 0u);
        CHECK_EQ(a->overlay, (v & 1u) != 0u);
        CHECK_EQ(rw(6u), ((v & 1u) != 0u) ? LOOP : 0u);
    }
    /* each is read by its own half of the bus and for its own select, and what
     * a read takes back is not taken by another's */
    for (uint32_t n = 0u; n < 3u; n++) {
        for (uint32_t i = 0u; i < 2u; i++) {
            const uint32_t base = (i == 0u) ? CIA_A : CIA_B;

            (void)rb(base + 0xD00u);
            wb(base + 0x400u, 10u);
            wb(base + 0xE00u, 0x08u);
            wb(base + 0x500u, 0u); /* once */
        }
        pass(200u);
        CHECK_EQ(rb(CIA_A - 1u + 0xD00u), 0xFFu);
        CHECK_EQ(rb(CIA_B + 1u + 0xD00u), 0xFFu);
        CHECK_EQ(rw(0xBFFD00u), 0xFFFFu);
        if (n == 0u) {
            CHECK_EQ(rw(0xBFCD00u), 0x0101u); /* both */
        } else if (n == 1u) {
            CHECK_EQ(rw(0xBFED00u), 0xFF01u);
            CHECK_EQ(rw(0xBFDD00u), 0x01FFu);
        } else {
            CHECK_EQ(rb(0xBFCD00u), 0x01u); /* one of them */
            CHECK_EQ(rb(0xBFCD01u), 0x01u);
        }
        CHECK_EQ(rw(0xBFCD00u), 0u);
    }
}

/* A voice that the processor feeds: its interrupt is at its own time. */
static void test_sound(void)
{
    static const uint32_t k_side[4] = {1u, 0u, 0u, 1u};
    uint32_t n;
    uint32_t times;

    g_io.audio = sound;
    g_io.audio_ctx = &g_heard;
    g_io.audio_hz = SOUND_HZ;
    program("", MB);
    g_heard = 0u;
    c->r[8] = 0x1000u;
    reg(0x09Au, 0xC100u);
    reg(0x0B6u, 1000u);
    reg(0x0B8u, 0x40u);
    reg(0x0BAu, 0x4000u);
    c->pc = ROM_AT + SLEEPS;
    m68k_set_sr(c, 0x2000u);
    c->sr_sys = 0x2000u;
    amiga_plan(a);
    for (uint32_t f = 0u; f < 10u; f++) {
        (void)run(1000000u, &n);
    }
    times = (c->r[8] - 0x1000u) / 2u;
    CHECK(times >= PAL_FRAME * 10u / 2000u && times <= PAL_FRAME * 10u / 2000u + 1u);
    for (uint32_t i = 2u; i < times; i++) {
        CHECK(apart(word_at(0x1000u + 2u * i - 2u), word_at(0x1000u + 2u * i), 2000u, 6u));
    }
    /* so many samples as there was time for, all of them here by now */
    CHECK_EQ(g_heard, (uint32_t)(a->agnus.at * SOUND_HZ / a->audio.clock_hz));

    /* one whose interrupt nobody has answered stops, whatever the others' */
    for (uint32_t v = 0u; v < 4u; v++) {
        for (uint32_t bits = 0u; bits < 16u; bits++) {
            program("", MB);
            reg(0x0A6u + 16u * v, 200u);
            reg(0x0AAu + 16u * v, 0x1234u);
            CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x0780u, 0x0080u << v);
            reg(0x09Cu, 0x0780u);
            reg(0x09Cu, 0x8000u | bits << 7);
            pass(500u);
            CHECK_EQ(a->audio.voice[v].state == AMIGA_VOICE_IDLE, (bits >> v & 1u) != 0u);
        }
    }
    /* each of the four, its request and its side */
    for (uint32_t v = 0u; v < 4u; v++) {
        for (uint32_t filter = 0u; filter < 2u; filter++) {
            program("", MB);
            wb(CIA_A, filter != 0u ? 0u : 2u);
            CHECK_EQ(a->audio.filter, filter != 0u);
            reg(0x096u, 0x820Fu);
            for (uint32_t i = 0u; i < 256u; i++) { /* 7 kHz, which it takes away */
                a->chip[0x8000u + i] = (i % 2u != 0u) ? 0x81u : 0x7Fu;
            }
            reg(0x096u, 0x000Fu);
            regl(0x0A0u + 16u * v, 0x8000u);
            reg(0x0A4u + 16u * v, 128u);
            reg(0x0A6u + 16u * v, 250u);
            reg(0x0A8u + 16u * v, 0x40u);
            reg(0x096u, 0x8200u | 1u << v);
            pass(2u * PAL_FRAME);
            CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x0780u, 0x0080u << v);
            g_loud[0] = g_loud[1] = 0;
            g_heard = 0u;
            pass(5u * PAL_FRAME);
            {
                const int64_t mean = g_loud[k_side[v]] / (int64_t)g_heard;

                CHECK(g_heard >= 4300u && g_heard <= 4500u);
                if (filter != 0u) {
                    CHECK(mean > 100 && mean < 6000);
                } else {
                    CHECK(mean > 12000 && mean < 16400);
                }
                CHECK(g_loud[k_side[v] ^ 1u] == 0);
            }
        }
    }
    g_io.audio = NULL;
    g_io.audio_ctx = NULL;
    g_io.audio_hz = 0u;
}

/* The pin RESET, by the instruction: the chips are as when they were switched
 * on, and the processor goes on, in a ROM that is at 0 again too. */
static void test_reset(const char *options, uint32_t ram)
{
    uint32_t n;
    uint64_t t;

    program(options, ram);
    c->pc = ROM_AT + RESETS;
    reg(0x09Au, 0xC020u);
    reg(0x096u, 0x83FFu);
    reg(0x180u, 0x0F00u);
    wb(CIA_A + 0x200u, 0xFFu);
    wb(CIA_B + 0x300u, 0xFFu);
    if (a->fast_size != 0u) {
        wb(0xE8004Au, 0u);
        wb(0xE80048u, 0x20u);
        CHECK_EQ(a->fast_at, 0x200000u);
        ww(0x200000u, 0x1234u);
        CHECK_EQ(rw(0x200000u), 0x1234u);
    }
    CHECK(!a->overlay);
    c->cycles = (c->cycles + 3u) & ~(uint64_t)3u;
    t = c->cycles;
    CHECK_EQ(run(1u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(c->pc, ROM_AT + RESETS + 2u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);
    if (a->core == M68K_MODEL_68000) {
        CHECK_EQ64(c->cycles - t, 132u);
    }
    CHECK(a->overlay);
    CHECK_EQ(a->fast_at, 0u);
    CHECK_EQ(rw(0x200000u), 0xFFFFu);
    CHECK_EQ(rw(0u), 0x0000u);
    CHECK_EQ(rw(6u), LOOP); /* the ROM's */
    CHECK_EQ(rw(CHIPS + 0x002u) & 0x07FFu, 0u);
    CHECK_EQ(rw(CHIPS + 0x01Cu), 0u);
    CHECK_EQ(rb(CIA_A + 0x200u), 0u);
    CHECK_EQ(rb(CIA_B + 0x300u), 0u);
    CHECK(a->agnus.at >= t / a->cck); /* time goes on */
    /* and so does it */
    (void)run(100000000u, &n);
    CHECK_EQ64(a->agnus.frames, 1u);

    /* the beam begins again when it is said, not where it was brought up to */
    reg(0x100u, 0x9200u);
    reg(0x140u, 0x4040u);
    CHECK_EQ(a->denise.con[0], 0x9200u);
    c->cycles += 12345u * a->cck;
    t = c->cycles / a->cck;
    c->deadline = 0u;
    c->reset_out(c->reset_ctx);
    CHECK_EQ64(a->agnus.at, t);
    CHECK_EQ(a->agnus.v, 0u);
    CHECK_EQ(a->agnus.h, 0u);
    CHECK_EQ(a->denise.con[0], 0u);
    CHECK_EQ(a->denise.sprite[0].pos, 0u);
    CHECK_EQ64(c->deadline, (t + 1u) * a->cck);
}

/* A program that starts the machine again from the chip memory, which is not
 * there once it has: the word after the RESET is the one it wrote, and only
 * that one. The ROM's at the same place are of other instructions. */
static void test_reset_from_chip(const char *options, uint32_t ram)
{
    static const struct {
        uint16_t next, rom_next;
        uint32_t pc, d0;         /* once it is round and round */
        uint32_t late_pc, late_d0; /* and if it was elsewhere before it came */
    } k[] = {
        /* jmp (a0); the ROM's, bra.s to itself */
        {0x4ED0u, 0x60FEu, ROM_AT + RESETS + 2u, 0x11111111u, 0x1002u, 0x11111111u},
        /* moveq #5, d0; the ROM's, moveq #6 */
        {0x7005u, 0x7006u, 0x1006u, 6u, 0x1006u, 7u},
        /* move.w #, d0, of the ROM's word; and a nop */
        {0x303Cu, 0x4E71u, 0x1006u, 0x11115240u, 0x1006u, 0x11111112u},
    };
    uint32_t n;

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t late = 0u; late < 2u; late++) {
            program(options, ram);
            put16(&g_rom[0x1000], 0x4E71u);
            put16(&g_rom[0x1002], k[i].rom_next);
            put16(&g_rom[0x1004], 0x5240u); /* addq.w #1, d0 */
            put16(&g_rom[0x1006], 0x60FEu);
            put16(&a->chip[0x1000], 0x4E70u);
            put16(&a->chip[0x1002], k[i].next);
            put16(&a->chip[0x1004], 0x4AFCu);
            c->r[M68K_A0] = ROM_AT + RESETS + 2u;
            c->r[0] = 0x11111111u;
            c->pc = 0x1000u;
            CHECK_EQ(run(1u, &n), EMU_RUN_BUDGET);
            CHECK(a->overlay);
            CHECK_EQ(c->pc, 0x1002u);
            if (late != 0u) {
                c->pc = ROM_AT + RESETS + 2u;
                (void)run(1u, &n);
                c->pc = 0x1002u;
            }
            (void)run(8u, &n);
            CHECK_EQ(c->pc, (late != 0u) ? k[i].late_pc : k[i].pc);
            CHECK_EQ(c->r[0], (late != 0u) ? k[i].late_d0 : k[i].d0);
        }
    }
}

/* The bus is a processor's that writes to the chips as fast as it can, and is
 * never ahead of it: a 25 MHz one has written in less than a slot. */
static void test_no_faster(const char *options)
{
    uint64_t at, cycles;
    uint32_t n;
    uint32_t done = 0u;

    program(options, 4u * MB);
    for (uint32_t i = 0u; i < 64u; i++) {
        put16(&a->chip[0x1000u + 2u * i], 0x3080u); /* move.w d0,(a0) */
    }
    put16(&a->chip[0x1080u], 0x6000u); /* bra.w to the first */
    put16(&a->chip[0x1082u], 0xFF7Eu);
    c->r[M68K_A0] = CHIPS + 0x180u;
    c->pc = 0x1000u;
    (void)run(65u, &n);
    at = a->agnus.at;
    cycles = c->cycles;
    while (done < 65000u) { /* each run is a frame at the most */
        (void)run(65000u - done, &n);
        done += n;
    }
    at = a->agnus.at - at;
    cycles = c->cycles - cycles;
    CHECK(at >= 64000u); /* each has had one at the least */
    /* but for what an instruction has yet to pay */
    CHECK(cycles / a->cck + 8u >= at);
    CHECK(cycles / a->cck <= at + 40u);
}

/* A machine that is switched on after another is as if it were the first. */
static void test_again(void)
{
    static amiga_t first;
    static const char *const k_with[] = {
        "", "ntsc,chips=ecs,drives=2",
        "model=600",
#if defined(M68K_020) && M68K_020
        "model=1200", "model=3000", "model=4000", "model=4000/040",
#endif
    };
    const uint32_t kinds = sizeof(k_with) / sizeof(k_with[0]);

    g_io.audio = sound;
    g_io.audio_ctx = &g_heard;
    g_io.audio_hz = SOUND_HZ;
    for (uint32_t i = 0u; i < kinds * kinds; i++) {
        const uint8_t *const was = (const uint8_t *)&first;
        const uint8_t *const is = (const uint8_t *)amiga_machine();
        uint32_t n;
        uint32_t bad = 0u;

        memset(amiga_machine(), 0, sizeof(amiga_t));
        CHECK(switch_on(6u * MB, k_with[i % kinds]) == NULL);
        memcpy(&first, a, sizeof(first));
        program(k_with[i / kinds], 6u * MB);
        amiga_frontend.set_time(g_cpu, 0u);
        for (uint32_t r = 0x020u; r < 0x200u; r += 2u) {
            uint32_t v = rnd();

            if (r == 0x096u) {
                v = 0x83FFu;
            } else if (r == 0x09Au) {
                v = 0u;
            } else if (r == 0x058u || r == 0x05Cu || r == 0x05Eu) {
                v = 0x0041u; /* the largest takes it a minute */
            }
            reg(r, v);
        }
        for (uint32_t r = 0u; r < 16u; r++) {
            wb(CIA_A + r * 0x100u, 0x11u);
            wb(CIA_B + r * 0x100u, 0x91u);
        }
        wb(0xE8004Au, 0u);
        wb(0xE80048u, 0x20u);
        for (uint32_t f = 0u; f < 3u; f++) {
            (void)run(100000000u, &n);
        }
        a->reset_asked = true;
        CHECK(switch_on(6u * MB, k_with[i % kinds]) == NULL);
        for (uint32_t b = 0u; b < sizeof(first); b++) {
            if (was[b] != is[b]) {
                if (bad < 8u) {
                    printf("%u after %u: byte %u is %02X and was %02X\n", i % kinds, i / kinds, b,
                           is[b], was[b]);
                }
                bad++;
            }
        }
        CHECK_EQ(bad, 0u);
    }
    g_io.audio = NULL;
    g_io.audio_ctx = NULL;
    g_io.audio_hz = 0u;
}

/* Code that something other than the processor has written over is not run as
 * it was: by where memory is there again, by the blitter and by the disk. */
static void test_rewritten(void)
{
    /* a word written over too often is left to the interpreter
     * (m68k_code_restless): each way has a program of its own */
    for (uint32_t way = 0u; way < 4u; way++) {
        uint32_t n;

        program("slow=0,chip=256", MB);
        put16(&a->chip[0x2000], 0x7001u); /* moveq #1,d0 */
        put16(&a->chip[0x2002], 0x5281u); /* addq.l #1,d1 */
        put16(&a->chip[0x2004], 0x60FAu);
        put16(&a->chip[0x3000], 0x7009u);
        c->pc = 0x2000u;
        c->r[1] = 0u;
        for (uint32_t again = 0u; again < 2u; again++) {
            for (uint32_t did = 0u; did < 3300u; did += n) {
                (void)run(3300u - did, &n); /* a frame may end in it */
            }
            CHECK_EQ(c->r[0], (again != 0u) ? 9u : 1u);
            CHECK(c->r[1] >= 1000u * (again + 1u));
#if EMU_HAVE_JIT
            CHECK_EQ(m68k_code_at(c, 0x2000u, 2u), g_jit);
#endif
            if (way == 0u) {
                wb(0x40000u + 0x2001u, 9u);
            } else if (way == 1u) {
                ww(0x1C0000u + 0x2000u, 0x7009u);
            } else if (way == 2u) {
                regl(0x020u, 0x2000u);
                reg(0x096u, 0x8210u);
                reg(0x024u, 0x4000u);
                reg(0x024u, 0x8001u);
                reg(0x024u, 0x8001u);
                a->disk.fifo[0] = 0x7009u; /* the word that came from it */
                a->disk.held = 1u;
                pass(300u);
                CHECK_EQ(a->disk.pt, 0x2002u);
            } else {
                reg(0x040u, 0x09F0u);
                reg(0x042u, 0u);
                regl(0x044u, 0xFFFFFFFFu);
                regl(0x050u, 0x3000u);
                regl(0x054u, 0x2000u);
                reg(0x096u, 0x8240u);
                reg(0x058u, 0x0041u);
                pass(300u);
            }
            CHECK_EQ(word_at(0x2000u), 0x7009u);
        }
    }
}

/*
 * The blitter over the program that is running, with what is there already:
 * a word that the processor had fetched by the slot it is written in is held.
 * Each sixteen bytes are a loop, one of whose instructions asks where the beam
 * is, which brings the machine up to then in the middle of it; the one that
 * runs is where the blitter's next words go. The slots are taken as it writes.
 */
static struct {
    void (*then)(void *ctx, uint32_t addr);
    uint64_t slot[2048]; /* of the word at twice this, plus one */
    bool in[2048];       /* and in an instruction */
} g_over;

static void over(void *ctx, uint32_t addr)
{
    if (addr < 4096u) {
        g_over.slot[addr / 2u] = a->agnus.at + 1u;
        g_over.in[addr / 2u] = c->rested == 0u;
    }
    g_over.then(ctx, addr);
}

static void test_over_next(void)
{
    enum { AT = 0x400, WORDS = 32 * 8 };
    /* moveq, exg, tst.w VHPOSR, moveq, nop, bra.s: and the words of each */
    static const uint16_t k_loop[8] = {0x7001u, 0xC141u, 0x4A79u, 0x00DFu,
                                       0xF006u, 0x7202u, 0x4E71u, 0x60F0u};
    static const uint8_t k_words[8] = {1u, 1u, 3u, 0u, 0u, 1u, 1u, 1u};
    uint32_t seen[2][4] = {{0u}};
    uint32_t apart_ = 0u;

    program("slow=0,chip=256", MB);
    g_over.then = a->blit.writes;
    a->blit.writes = over;
    for (uint32_t i = 0u; i < WORDS; i++) {
        put16(&a->chip[AT + 2u * i], k_loop[i % 8u]);
        put16(&a->chip[0x3000u + 2u * i], k_loop[i % 8u]);
    }
    for (uint32_t turn = 0u; turn < 40u; turn++) {
        c->pc = AT;
        reg(0x040u, 0x09F0u); /* A to D */
        reg(0x042u, 0u);
        regl(0x044u, 0xFFFFFFFFu);
        regl(0x050u, 0x3000u);
        regl(0x054u, AT);
        regl(0x064u, 0u);
        reg(0x096u, 0x8240u);
        reg(0x058u, (8u << 6) | 32u);
        while (a->blit.busy) {
            const uint32_t to = a->blit.ptr[AMIGA_BLIT_D] & 0xFFF0u;
            uint64_t start;
            uint32_t want = 0u;
            uint32_t got = 0u;
            uint32_t words;
            uint32_t how = 0u;

            if ((c->pc & 0xFFF0u) != to) {
                c->pc = to + ((turn % 3u == 0u) ? 0u : (turn % 3u == 1u) ? 4u : 12u);
                c->attn.why.held = 0u;
            }
            words = k_words[c->pc / 2u % 8u];
            start = c->cycles;
            memset(g_over.slot, 0, sizeof(g_over.slot));
            (void)amiga_frontend.step(g_cpu);
            for (uint32_t i = 0u; i < 2u; i++) {
                const uint32_t at = c->pc + 2u * i;
                const uint64_t slot = g_over.slot[at / 2u];

                if (c->attn.why.held != 0u && c->held[i ^ (c->pc >> 1 & 1u)].at == at) {
                    got |= 1u << i;
                }
                if (slot == 0u) {
                    continue;
                }
                if (g_over.in[at / 2u]) {
                    /* the first alone, read as the instruction's last was taken */
                    how = 1u;
                    want |= (i == 0u && (slot - 1u) * a->cck + 8u >= start + 4u * words)
                                ? 1u
                                : 0u;
                } else {
                    want |= ((slot - 1u) * a->cck + 8u >= c->rested + 4u * i) ? 1u << i : 0u;
                }
            }
            /* a word already held, of an instruction a word long, still is */
            apart_ += want != (got & (want | (g_over.slot[c->pc / 2u] != 0u ? 1u : 0u) |
                                      (g_over.slot[c->pc / 2u + 1u] != 0u ? 2u : 0u)));
            seen[how][got]++;
        }
    }
    CHECK_EQ(apart_, 0u);
    printf("  a blit over the program: none %u, the next %u, the one after %u, both %u; "
           "inside an instruction none %u, the next %u\n",
           seen[0][0], seen[0][1], seen[0][2], seen[0][3], seen[1][0], seen[1][1]);
    CHECK(seen[0][1] > 10u && seen[0][3] > 10u && seen[1][0] + seen[1][1] > 10u);
    for (uint32_t i = 0u; i < WORDS; i++) {
        CHECK_EQ(word_at(AT + 2u * i), k_loop[i % 8u]);
    }
}

#if M68K_ENABLE_DISASM
/* Each is taken apart as what it is. */
static void test_disasm(const char *with, bool later, bool mmu, bool mmu40)
{
    char s[64];

    CHECK(switch_on(4u * MB, with) == NULL);
    /* the ways of extb.l d0, which a 68000 has not, and the pflusha
     * of a 68030 and of a 68040 */
    CHECK(amiga_frontend.disasm(s, sizeof(s), 0u, 0x49C0u, 2u) != 0u);
    CHECK_EQ(strstr(s, "extb") != NULL, later);
    CHECK(amiga_frontend.disasm(s, sizeof(s), 0u, 0x2400F000u, 4u) != 0u);
    CHECK_EQ(strstr(s, "pflusha") != NULL, mmu);
    CHECK(amiga_frontend.disasm(s, sizeof(s), 0u, 0xF518u, 2u) != 0u);
    CHECK_EQ(strstr(s, "pflusha") != NULL, mmu40);
}
#endif

#if defined(M68K_020) && M68K_020
/* A Ramsey has so many megabytes, and an expansion the largest board that
 * the rest makes. */
static void test_shares(void)
{
    static const struct {
        uint32_t given, near, fast; /* KB */
    } k[] = {
        {2048u, 0u, 0u},          {2111u, 0u, 0u},          {2112u, 0u, 64u},
        {3071u, 0u, 512u},        {3072u, 1024u, 0u},       {4095u, 1024u, 512u},
        {4096u, 2048u, 0u},       {5120u, 3072u, 0u},       {6143u, 3072u, 512u},
        {6144u, 4096u, 0u},       {7168u, 4096u, 1024u},    {10239u, 4096u, 2048u},
        {10240u, 8192u, 0u},      {14335u, 8192u, 2048u},   {14336u, 12288u, 0u},
        {18431u, 12288u, 2048u},  {18432u, 16384u, 0u},     {20480u, 16384u, 2048u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK(switch_on(k[i].given * KB, "model=3000") == NULL);
        CHECK_EQ(a->near_size, k[i].near * KB);
        CHECK_EQ(a->fast_size, k[i].fast * KB);
        CHECK(a->near == g_ram + 2u * MB);
        CHECK(a->fast == a->near + a->near_size);
        CHECK_EQ(a->slow_size, 0u);
        CHECK(switch_on(k[i].given * KB, "model=1200") == NULL);
        CHECK_EQ(a->near_size, 0u);
    }
}
#endif

/* A program that writes to the ROM goes on, and reads what was there. */
static void test_rom_written(void)
{
    uint32_t n, is;

    program("", MB);
    is = rw(0xFC1230u);
    put16(&a->chip[0x2000], 0xCB79u); /* and.w d5,$FC1230 */
    put32(&a->chip[0x2002], 0xFC1230u);
    put16(&a->chip[0x2006], 0x3039u); /* move.w $FC1230,d0 */
    put32(&a->chip[0x2008], 0xFC1230u);
    put16(&a->chip[0x200C], 0x5281u);
    put16(&a->chip[0x200E], 0x60F0u);
    c->pc = 0x2000u;
    c->r[1] = 0u;
    c->r[5] = 0u;
    for (uint32_t did = 0u; did < 4000u; did += n) {
        (void)run(4000u - did, &n);
        CHECK(c->pc >= 0x2000u && c->pc <= 0x200Eu);
    }
    CHECK(c->r[1] >= 999u);
    CHECK_EQ(c->r[0] & 0xFFFFu, is);
    CHECK_EQ(rw(0xFC1230u), is);
}

/* A step is one instruction, whoever runs the others. */
static void test_step(void)
{
    program("", MB);
    put16(&a->chip[0x2000], 0x7001u); /* moveq #1,d0; addq.l #1,d1; bra.s */
    put16(&a->chip[0x2002], 0x5281u);
    put16(&a->chip[0x2004], 0x60FAu);
    c->pc = 0x2000u;
    for (uint32_t i = 0u; i < 9000u; i++) { /* long enough to be translated */
        const uint32_t was = c->pc;

        CHECK_EQ(amiga_frontend.step(g_cpu), EMU_RUN_BUDGET);
        CHECK_EQ(c->pc, (was == 0x2004u) ? 0x2000u : was + 2u);
    }
    CHECK_EQ(c->r[1], 3000u);
}

/* What it refuses to start with, and what of the platform's it leaves out. */
static const char *boots(uint32_t rom, uint32_t ram, uint32_t ram_base)
{
    const emu_cpu_ops_t *const ops = &amiga_frontend;
    emu_boot_info_t info;

    g_cpu = ops->instance(0u);
    c = (m68k_cpu_t *)(void *)g_cpu;
    a = amiga_machine();
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", ram_base, g_ram, ram));
    if (rom != 0u) {
        CHECK(emu_bus_add_rom(&g_bus, "flash", ops->guest_map->rom_base, g_rom, rom));
    }
    CHECK(emu_bus_add_ram(&g_bus, "more", 0x10000000u, g_ram + 16u * MB, 4096u));
    CHECK(ops->attach(&g_io) == NULL);
    ops->init(g_cpu, &g_bus, 0u);
    CHECK(ops->add_core_devices(g_cpu, &g_bus, 0u));
    ops->reset(g_cpu, ops->guest_map->rom_base);
    memset(&info, 0, sizeof(info));
    info.ram_base = ops->guest_map->ram_base;
    info.ram_size = ram;
    ops->boot(g_cpu, &info);
    return (c->state == EMU_STATE_HALTED) ? c->halt_why : NULL;
}

static bool says(const char *said, const char *part)
{
    return said != NULL && strstr(said, part) != NULL;
}

static void test_boot(void)
{
    static uint8_t big[512u * KB];
    uint32_t v;

    fresh(""); /* for what g_io has */
    CHECK(says(boots(0u, MB, 0x08000000u), "256 or 512 KB"));
    CHECK(says(boots(128u * KB, MB, 0x08000000u), "256 or 512 KB"));
    CHECK(says(boots(ROM_SIZE, 256u * KB, 0x08000000u), "RAM for its chip memory"));
    CHECK(says(boots(ROM_SIZE, MB, 0x09000000u), "RAM for its chip memory"));
    CHECK(boots(ROM_SIZE, MB, 0x08000000u) == NULL);
    CHECK(emu_bus_find(&g_bus, 0x10000000u) == NULL); /* it has no such thing */
    CHECK_EQ(emu_bus_read_slow(&g_bus, 0x01000000u, 2u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(rw(0xFFFFFEu), rw(0xFBFFFEu)); /* a ROM of 256 KB is there twice */

    /* and one of 512, once */
    for (uint32_t i = 0u; i < sizeof(big); i += 2u) {
        put16(&big[i], rnd());
    }
    put32(&big[4], 0xF80100u);
    {
        const emu_cpu_ops_t *const ops = &amiga_frontend;
        emu_boot_info_t info;

        emu_bus_init(&g_bus);
        CHECK(emu_bus_add_ram(&g_bus, "ram", 0x08000000u, g_ram, MB));
        CHECK(emu_bus_add_rom(&g_bus, "flash", 0xF80000u, big, sizeof(big)));
        CHECK(ops->attach(&g_io) == NULL);
        ops->init(g_cpu, &g_bus, 0u);
        CHECK(ops->add_core_devices(g_cpu, &g_bus, 0u));
        ops->reset(g_cpu, 0xF80000u);
        memset(&info, 0, sizeof(info));
        info.ram_base = 0x08000000u;
        info.ram_size = MB;
        ops->boot(g_cpu, &info);
    }
    CHECK_EQ(c->pc, 0xF80100u);
    for (uint32_t i = 0u; i < 4000u; i++) {
        const uint32_t at = below(256u * KB) * 2u;
        const uint32_t want = (uint32_t)big[at] << 8 | big[at + 1u];

        CHECK_EQ(rw(0xF80000u + at), want);
        CHECK_EQ(rw(at), want);
    }
    CHECK_EQ(rw(0xF7FFFEu), 0xFFFFu);
}

/* With nothing connected to it at all it runs, and has nobody to tell. */
static void test_alone(void)
{
    uint32_t n;

    g_alone = true;
    program("", MB);
    reg(0x09Au, 0xC100u);
    c->r[8] = 0x1000u;
    reg(0x0B6u, 1000u);
    reg(0x0B8u, 0x40u);
    reg(0x0BAu, 0x4000u);
    reg(0x032u, 0x0100u); /* and a character for a line that nobody has */
    reg(0x030u, 0x0141u);
    c->pc = ROM_AT + SLEEPS;
    c->sr_sys = 0x2000u;
    for (uint32_t f = 1u; f < 5u; f++) {
        CHECK_EQ(run(1000000u, &n), EMU_RUN_BUDGET);
        CHECK_EQ64(a->agnus.frames, f);
    }
    CHECK(c->r[8] > 0x1000u);
    CHECK_EQ(rw(CHIPS + 0x018u) & 0x3000u, 0x3000u); /* it has gone */
    g_alone = false;
}

static char g_text[2048];

static void collect(void *ctx, const char *s)
{
    CHECK(ctx == &g_text);
    CHECK(strlen(g_text) + strlen(s) < sizeof(g_text));
    (void)strncat(g_text, s, sizeof(g_text) - strlen(g_text) - 1u);
}

static void test_report(void)
{
    uint32_t n;

    program("model=2000,chip=1024", 2u * MB);
    for (uint32_t f = 0u; f < 3u; f++) {
        (void)run(1000000u, &n);
    }
    (void)rw(0x200000u);
    a->disk.reads = 1234u;
    a->disk.writes = 567u;
    a->disk.lost = 89u;
    a->blit.words = 4321u;
    g_text[0] = '\0';
    amiga_frontend.report(collect, &g_text);
    CHECK(says(g_text, "-- amiga 2000 --\n  chip ram 1024 KB, slow 512, fast 512\n"
                       "  frames 3, accesses to nothing 1\n"
                       "  words from the disks 1234, to them 567, sectors lost 89\n"
                       "  words blitted 4321\n"));
    amiga_frontend.report(collect, &g_text);
}

void test_amigarun(void)
{
    const bool jit = has_jit();

    memset(&g_io, 0, sizeof(g_io));
    for (uint32_t i = 0u; i < (jit ? 2u : 1u); i++) {
        g_jit = i != 0u;
        test_run("", MB);
        test_reset("", 2u * MB);
        test_reset_from_chip("", 2u * MB);
        test_timers();
        test_sound();
        test_rewritten();
        test_step();
        test_rom_written();
    }
    g_jit = false;
    test_over_next();
    test_strides();
    test_now();
    test_waits();
    test_pins();
    test_again();
    test_no_faster("");
    test_run("model=600", 2u * MB);
    test_reset("model=600", 2u * MB);
#if defined(M68K_020) && M68K_020
    test_no_faster("model=1200");
    test_no_faster("model=3000");
    test_no_faster("model=4000/040");
    test_run("model=1200", 2u * MB);
    test_run("model=3000", 4u * MB);
    test_reset("model=1200", 3u * MB);
    test_run("model=4000/040", 4u * MB);
    test_reset("model=4000", 7u * MB);
    test_reset("model=4000/040", 7u * MB);
    for (uint32_t i = 0u; i < (jit ? 2u : 1u); i++) {
        g_jit = i != 0u;
        test_reset_from_chip("model=1200", 3u * MB);
        test_reset_from_chip("model=3000", 7u * MB);
        test_reset_from_chip("model=4000/040", 7u * MB);
    }
    g_jit = false;
    test_shares();
#endif
    test_pace();
    test_boot();
    test_alone();
    test_report();
#if M68K_ENABLE_DISASM
    test_disasm("", false, false, false);
#if defined(M68K_020) && M68K_020
    test_disasm("model=1200", true, false, false);
    test_disasm("model=3000", true, true, false);
    test_disasm("model=4000/040", true, false, true);
#endif
#endif
    memset(&g_io, 0, sizeof(g_io));
}
