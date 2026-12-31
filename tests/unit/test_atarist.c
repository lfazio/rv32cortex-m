/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_atarist.c - the Atari ST, a chip at a time and through its registers.
 *
 * Expected values are Atari's hardware specification's, its STE notes',
 * the keyboard protocol's and the WD1772's data sheet, as st.h lists them;
 * where a number is nobody's but a measurement repeated everywhere -- the
 * cycle a line's picture starts at -- the test says so. What an operating
 * system makes of all this together is boot-emutos.py's to ask.
 *
 * No program runs but where an interrupt is taken: the clock is moved by
 * hand, to a cycle, and what was due by then happens.
 */

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_dev.h"
#include "emu/emu_jit.h"
#include "emu/emu_machine.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_ir.h"

#include "../../src/frontend/m68k/st/st.h"

#include <stdio.h>
#include <string.h>

extern const emu_cpu_ops_t atari_st_frontend;

#define ROM 0xE00000u
#define ROM_SMALL 0xFC0000u
#define LOOP 0x20u /* in the ROM: bra.s * */
#define HANDLER 0x4000u /* in RAM: one for each vector, the same */
#define PAL_FRAME (512u * 313u)
#define NTSC_FRAME (508u * 263u)
#define MONO_FRAME (224u * 501u)

static uint8_t g_ram[4u << 20];
static uint8_t g_rom[0x100];
static uint32_t g_pixels[832u * 552u];
static uint32_t g_wide = 640u;
static uint32_t g_high = 400u;
static uint8_t g_disk[2][80u * 2u * 9u * 512u];

static emu_bus_t g_bus;
static emu_fb_t g_fb;
static emu_input_t g_keys;
static emu_input_t g_mouse;
static emu_machine_io_t g_io;
static uint32_t g_shown;
static uint32_t g_lit[EMU_FB_DRIVES][4]; /* pictures that each drive did each in */
static m68k_cpu_t *c;
static st_t *s;

static uint8_t g_sent[64];
static uint32_t g_nsent;
static const char *g_typed;

static void shown(void *ctx, const emu_fb_frame_t *f)
{
    CHECK(ctx == &g_fb);
    CHECK(f->pixels == g_pixels);
    CHECK_EQ(f->width, g_wide);
    CHECK_EQ(f->height, g_high);
    CHECK_EQ(f->stride, 4u * g_wide);
    CHECK_EQ(f->format, EMU_FB_FMT_XRGB8888);
    for (uint32_t i = 0u; i < EMU_FB_DRIVES; i++) {
        CHECK(f->drive[i] <= EMU_FB_DRIVE_WRITES);
        g_lit[i][f->drive[i] & 3u]++;
    }
    g_shown++;
}

static void serial_tx(void *ctx, uint8_t byte)
{
    CHECK(ctx == &g_nsent);
    if (g_nsent < sizeof(g_sent)) {
        g_sent[g_nsent] = byte;
    }
    g_nsent++;
}

static int serial_rx(void *ctx)
{
    CHECK(ctx == &g_nsent);
    return (g_typed != NULL && *g_typed != '\0') ? (uint8_t)*g_typed++ : -1;
}

/* ------------------------------------------------------------------ */
/* The machine                                                         */
/* ------------------------------------------------------------------ */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool switch_on(uint32_t ram, uint32_t rom_at, const char *options)
{
    const emu_cpu_ops_t *const ops = &atari_st_frontend;
    emu_cpu_t *const cpu = ops->instance(0u);
    emu_boot_info_t info;

    memset(g_ram, 0, sizeof(g_ram));
    memset(g_rom, 0, sizeof(g_rom));
    put32(&g_rom[0], 0x00008000u);
    put32(&g_rom[4], rom_at + LOOP);
    g_rom[LOOP] = 0x60u; /* bra.s * */
    g_rom[LOOP + 1u] = 0xFEu;

    c = (m68k_cpu_t *)(void *)cpu;
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", 0u, g_ram, ram));
    CHECK(emu_bus_add_rom(&g_bus, "flash", ROM, g_rom, sizeof(g_rom)));

    memset(&g_fb, 0, sizeof(g_fb));
    g_fb.pixels = g_pixels;
    g_fb.bytes = sizeof(g_pixels);
    g_fb.present = shown;
    g_fb.ctx = &g_fb;
    g_shown = 0u;
    g_nsent = 0u;
    g_typed = NULL;
    emu_input_init(&g_keys, EMU_INPUT_ID_KEYBOARD);
    emu_input_init(&g_mouse, EMU_INPUT_ID_MOUSE);
    g_io.display = &g_fb;
    g_io.keyboard = &g_keys;
    g_io.mouse = &g_mouse;
    g_io.serial_tx = serial_tx;
    g_io.serial_rx = serial_rx;
    g_io.serial_ctx = &g_nsent;
    g_io.options = options;

    if (ops->attach(&g_io) != NULL) {
        return false;
    }
    ops->init(cpu, &g_bus, 0u);
    CHECK(ops->add_core_devices(cpu, &g_bus, 0u));
    s = c->iack_ctx;
    ops->reset(cpu, ROM);
    memset(&info, 0, sizeof(info));
    info.ram_base = 0u;
    info.ram_size = ram;
    ops->boot(cpu, &info);
    if (c->state == EMU_STATE_HALTED) {
        return false;
    }
    /* the handlers, which are all one instruction */
    for (uint32_t v = 2u; v < 256u; v++) {
        put32(&g_ram[4u * v], HANDLER + 16u * v);
        g_ram[HANDLER + 16u * v] = 0x60u;
        g_ram[HANDLER + 16u * v + 1u] = 0xFEu;
    }
    return true;
}

static void fresh(const char *options)
{
    CHECK(switch_on(1u << 20, ROM, options));
}

/* What the processor's bus cycle of `size` says, whoever is asking. */
static emu_fault_t load(uint32_t addr, uint32_t size, uint32_t *v)
{
    *v = 0xDEADBEEFu;
    return emu_bus_read_slow(&g_bus, addr, size, v);
}

static uint32_t rd(uint32_t addr, uint32_t size)
{
    uint32_t v;

    CHECK_EQ(load(addr, size, &v), EMU_FAULT_NONE);
    return v;
}

static uint32_t rb(uint32_t addr)
{
    return rd(addr, 1u);
}

static void wr(uint32_t addr, uint32_t size, uint32_t v)
{
    CHECK_EQ(emu_bus_write_slow(&g_bus, addr, size, v), EMU_FAULT_NONE);
}

static void wb(uint32_t addr, uint32_t v)
{
    wr(addr, 1u, v);
}

/* The clock, moved to `t` and everything due by then done at its time. */
static void at(uint64_t t)
{
    while (c->deadline <= t) {
        c->cycles = c->deadline;
        st_events(s);
    }
    CHECK(c->cycles <= t);
    c->cycles = t;
    st_events(s); /* what may be late, for whoever looks without asking */
}

static void later(uint64_t t)
{
    at(c->cycles + t);
}

/* Instructions, with no device getting its turn between them. */
static void run_insns(uint32_t n)
{
    const uint64_t due = c->deadline;
    uint32_t did;

    c->deadline = ST_NEVER;
    (void)m68k_run_until(c, n, &did);
    c->deadline = (due < c->deadline) ? due : c->deadline;
}

/* The vector the processor goes to if it runs with the mask at `mask`, or
 * 0 if it is not interrupted. */
static uint32_t vector_taken(uint32_t mask)
{
    c->pc = ROM + LOOP;
    c->r[15] = 0x8000u;
    c->sr_sys = M68K_SR_S | (mask << M68K_SR_I_SHIFT);
    c->attn.why.irq = 1u;
    run_insns(2u);
    c->sr_sys = M68K_SR_S | M68K_SR_I;
    return (c->pc >= HANDLER && c->pc < HANDLER + 0x1000u)
               ? (c->pc - HANDLER) / 16u
               : 0u;
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

static void test_start(void)
{
    fresh(NULL);
    CHECK_EQ(c->pc, ROM + LOOP);
    CHECK_EQ(c->r[15], 0x8000u);
    CHECK_EQ(c->sr_sys, M68K_SR_S | M68K_SR_I);
    CHECK_EQ(rd(0u, 4u), 0x8000u); /* the ROM's first eight bytes */
    CHECK_EQ(rd(4u, 4u), ROM + LOOP);
    CHECK_EQ(emu_bus_write_slow(&g_bus, 0u, 2u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(emu_bus_write_slow(&g_bus, ROM, 2u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(rd(ROM + LOOP, 2u), 0x60FEu);

    /* the smaller ROM, where it says it is */
    CHECK(switch_on(1u << 20, ROM_SMALL, NULL));
    CHECK_EQ(c->pc, ROM_SMALL + LOOP);
    CHECK_EQ(rd(ROM_SMALL + LOOP, 2u), 0x60FEu);
    CHECK_EQ(rd(4u, 4u), ROM_SMALL + LOOP);
    {
        uint32_t v;

        CHECK_EQ(load(ROM, 2u, &v), EMU_FAULT_LOAD);
    }

    CHECK(!switch_on(0x1F000u, ROM, NULL)); /* less than one ever had */
    CHECK(!switch_on(1u << 20, ROM, "model=tt"));
    CHECK(!switch_on(1u << 20, ROM, "monitor=green"));
    CHECK(!switch_on(1u << 20, ROM, "monitor=mono,borders"));
}

/* RAM goes down to what a machine could have; past it nothing answers and
 * nothing objects, up to 4 MB. */
static void test_sizes(void)
{
    static const struct {
        uint32_t given;
        uint32_t has;
    } k[] = {
        {0x20000u, 0x20000u},   {0x3FFFFu, 0x20000u},   {0x40000u, 0x40000u},
        {0x80000u, 0x80000u},   {0xFFFFFu, 0x80000u},   {0x100000u, 0x100000u},
        {0x200000u, 0x200000u}, {0x280000u, 0x280000u}, {0x3FFFFFu, 0x280000u},
        {0x400000u, 0x400000u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK(switch_on(k[i].given, ROM, NULL));
        CHECK_EQ(s->ram_size, k[i].has);
        s->memory = 0u;
        wb(0xFF8001u, (uint32_t)(((s->bank[0] - 1u) << 2) |
                                 (s->bank[1] != 0u ? s->bank[1] - 1u : 0u)));
        wr(k[i].has - 2u, 2u, 0x1234u);
        CHECK_EQ(g_ram[k[i].has - 2u], 0x12u);
        CHECK_EQ(g_ram[k[i].has - 1u], 0x34u);
        if (k[i].has < 0x400000u) {
            wr(k[i].has, 2u, 0x1234u);
            CHECK_EQ(rd(k[i].has, 2u), 0xFFFFu);
            CHECK_EQ(rb(0x3FFFFFu), 0xFFu);
            if (k[i].has < k[i].given) {
                CHECK_EQ(g_ram[k[i].has], 0u);
            }
        }
        {
            uint32_t v;

            CHECK_EQ(load(0x400000u, 2u, &v), EMU_FAULT_LOAD);
            CHECK_EQ(load(0xDFFFFEu, 2u, &v), EMU_FAULT_LOAD);
        }
    }
}

static void test_protection(void)
{
    static const uint32_t k_io[] = {0xFF8001u, 0xFF8201u, 0xFF8240u, 0xFF8606u,
                                    0xFF8800u, 0xFFFA01u, 0xFFFC00u};
    uint32_t v;

    fresh(NULL);
    wb(0xFF8001u, 5u); /* two of 512 KB */
    wr(0x7FEu, 2u, 0x5AA5u);
    wr(0x800u, 2u, 0x600Du);
    CHECK_EQ(rd(0x7FEu, 2u), 0x5AA5u);
    CHECK_EQ(emu_bus_write_slow(&g_bus, 0x6FFu, 1u, 0x77u), EMU_FAULT_NONE);
    CHECK_EQ(g_ram[0x6FFu], 0x77u);
    CHECK_EQ(rb(0x6FFu), 0x77u);

    c->sr_sys = 0u;
    CHECK_EQ(load(0x7FEu, 2u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(load(8u, 1u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_write_slow(&g_bus, 0x7FEu, 2u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(load(0x800u, 2u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x600Du);
    for (uint32_t i = 0u; i < sizeof(k_io) / sizeof(k_io[0]); i++) {
        CHECK_EQ(load(k_io[i], 1u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(emu_bus_write_slow(&g_bus, k_io[i], 1u, 0u), EMU_FAULT_STORE);
    }
    c->sr_sys = M68K_SR_S;
    CHECK_EQ(g_ram[0x7FEu], 0x5Au);
    for (uint32_t i = 0u; i < sizeof(k_io) / sizeof(k_io[0]); i++) {
        CHECK_EQ(load(k_io[i], 1u, &v), EMU_FAULT_NONE);
    }
    /* told the wrong memory, it protects the same 2 KB */
    wb(0xFF8001u, 0x0Au);
    c->sr_sys = 0u;
    CHECK_EQ(load(0x7FEu, 2u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_write_slow(&g_bus, 0x7FEu, 2u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(load(0x800u, 2u, &v), EMU_FAULT_NONE);
    c->sr_sys = M68K_SR_S;
}

/* A program can be run in the first 2 KB, and TOS does, from its handlers
 * there: the fetch asks the same question. */
static void test_low_code(void)
{
    uint16_t w;

    fresh(NULL);
    wb(0xFF8001u, 5u);
    wr(0x600u, 2u, 0x7055u); /* moveq #$55,d0 */
    wr(0x602u, 2u, 0x60FEu);
    c->pc = 0x600u;
    run_insns(2u);
    CHECK_EQ(c->r[0], 0x55u);
    CHECK_EQ(c->pc, 0x602u);
    c->sr_sys = 0u;
    CHECK_EQ(emu_bus_fetch16_slow(&g_bus, 0x600u, &w), EMU_FAULT_FETCH);
    c->sr_sys = M68K_SR_S;
    CHECK_EQ(emu_bus_fetch16_slow(&g_bus, 0xFF8800u, &w), EMU_FAULT_FETCH);
}

static char g_report[2048];

static void reported(void *ctx, const char *text)
{
    CHECK(ctx == g_report);
    CHECK(strlen(g_report) + strlen(text) < sizeof(g_report));
    strncat(g_report, text, sizeof(g_report) - strlen(g_report) - 1u);
}

/* What the machine says at its end, which is all there is to go by when a
 * ROM has put its screen where there is no memory. */
static void test_report(void)
{
    fresh("model=ste");
    wb(0xFF8001u, 0x0Au);
    g_report[0] = '\0';
    atari_st_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "-- atari ste --\n  ram 1024 KB, taken for 2048 + "
                           "2048, frames 0,") != NULL);
    wb(0xFF8001u, 0x04u);
    g_report[0] = '\0';
    atari_st_frontend.report(reported, g_report);
    CHECK(strstr(g_report, " KB, taken for 512 + 128, frames 0,") != NULL);
    wb(0xFF8001u, 0x05u);
    g_report[0] = '\0';
    atari_st_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "  ram 1024 KB, frames 0,") != NULL);
}

/*
 * How a ROM finds out what memory it has: two banks of 2 MB, says it, and
 * looks for where a word written comes back. 128 KB chips do not have the
 * tenth and ninth of the ten address pins, 512 KB ones the tenth, so what
 * is at 8 is at 208H too, or at 408H, or nowhere else.
 */
static void test_sizing(void)
{
    static const struct {
        uint32_t ram;
        uint32_t back[2]; /* where each bank's word comes back; 0: not */
    } k[] = {
        {0x20000u, {0x200u, 0u}},  {0x40000u, {0x200u, 0x200u}},
        {0x80000u, {0x400u, 0u}},  {0x100000u, {0x400u, 0x400u}},
        {0x280000u, {0u, 0x400u}}, {0x400000u, {0u, 0u}},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK(switch_on(k[i].ram, ROM, NULL));
        wb(0xFF8001u, 0x0Au);
        CHECK_EQ(rb(0xFF8001u), 0x0Au);
        for (uint32_t b = 0u; b < 2u; b++) {
            const uint32_t base = b * 0x200000u + 0x1000u;

            for (uint32_t step = 0x200u; step <= 0x400u; step <<= 1) {
                wr(base + step, 2u, 0u);
            }
            wr(base, 2u, 0xA5C3u);
            wb(base + 3u, 0x3Cu);
            if (s->bank[b] == 0u) {
                CHECK_EQ(rd(base, 2u), 0xFFFFu);
                continue;
            }
            CHECK_EQ(rd(base, 2u), 0xA5C3u);
            CHECK_EQ(rb(base + 3u), 0x3Cu);
            CHECK_EQ(rd(base + 0x200u, 2u),
                     k[i].back[b] == 0x200u ? 0xA5C3u : 0u);
            CHECK_EQ(rd(base + 0x400u, 2u), k[i].back[b] != 0u ? 0xA5C3u : 0u);
            /* The high half of the address goes to the same pins after it.
             * 128 KB: 17 bits, so 20000H is bit 6 of the high half here,
             * and 80000H and 100000H the ones no pin takes. */
            CHECK_EQ(rd(base + 0x100000u, 2u), s->bank[b] == 3u ? 0u : 0xA5C3u);
        }
        /* and told the truth, every byte has one place again */
        wb(0xFF8001u, (uint32_t)(((s->bank[0] - 1u) << 2) |
                                 (s->bank[1] != 0u ? s->bank[1] - 1u : 0u)));
        wr(0x1200u, 2u, 0x1111u);
        wr(0x1400u, 2u, 0x2222u);
        wr(0x1000u, 2u, 0x3333u);
        CHECK_EQ(rd(0x1200u, 2u), 0x1111u);
        CHECK_EQ(rd(0x1400u, 2u), 0x2222u);
        CHECK_EQ(g_ram[0x1000u], 0x33u);
    }

    /* An STE's says it otherwise: a bank is there again at each multiple of
     * its size and nowhere else. TOS 2.06 tries 256 KB on, then 512. */
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK(switch_on(k[i].ram, ROM, "model=ste"));
        wb(0xFF8001u, 0x0Au);
        for (uint32_t b = 0u; b < 2u; b++) {
            const uint32_t base = b * 0x200000u + 0x1000u;
            const uint32_t size = 0x8000u << (2u * s->bank[b]);

            if (s->bank[b] == 0u) {
                CHECK_EQ(rd(base, 2u), 0xFFFFu);
                continue;
            }
            wr(base, 2u, 0xA5C3u);
            for (uint32_t step = 2u; step < 0x200000u - 0x1000u; step <<= 1) {
                CHECK_EQ(rd(base + step, 2u), (step >= size) ? 0xA5C3u : 0u);
            }
        }
        CHECK_EQ(g_ram[0x1000u], 0xA5u);
        CHECK_EQ(g_ram[0x1001u], 0xC3u);
        wb(0xFF8001u, (uint32_t)(((s->bank[0] - 1u) << 2) |
                                 (s->bank[1] != 0u ? s->bank[1] - 1u : 0u)));
        CHECK_EQ(rd(0x1000u, 2u), 0xA5C3u);
        CHECK(!s->aliased);
    }

    /* Every address of the bank reaches a byte of it, and none twice:
     * smaller chips told to be larger, and larger told to be smaller. */
    CHECK(switch_on(0x80000u, ROM, NULL));
    wb(0xFF8001u, 0x00u); /* 128 KB each, of a machine with one of 512 */
    for (uint32_t a = 0x1000u; a < 0x20000u; a += 2u) {
        wr(a, 2u, a >> 1);
    }
    {
        uint32_t wrong = 0u;

        for (uint32_t a = 0x1000u; a < 0x20000u; a += 2u) {
            wrong += rd(a, 2u) != a >> 1;
        }
        CHECK_EQ(wrong, 0u);
        CHECK_EQ(rd(0x20000u, 2u), 0xFFFFu); /* the bank that is not there */
    }
}

static void test_io_map(void)
{
    static const uint32_t k_nothing[] = {
        0xFF8002u, 0xFF8210u, 0xFF823Fu, 0xFF8280u, 0xFF8600u,
        0xFF860Eu, 0xFF8900u, 0xFF8A00u, 0xFF9200u, 0xFFFA00u,
        0xFFFA40u, 0xFFFE00u, 0xFF0000u, 0xFEFFFEu, 0xF00000u};
    uint32_t v;

    fresh(NULL);
    for (uint32_t i = 0u; i < sizeof(k_nothing) / sizeof(k_nothing[0]); i++) {
        CHECK_EQ(load(k_nothing[i], 1u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(emu_bus_write_slow(&g_bus, k_nothing[i], 1u, 0u),
                 EMU_FAULT_STORE);
    }
    CHECK_EQ(s->bus_errors, 24u); /* the last three are not the page's */
    fresh("model=ste"); /* where it is written to, and there is no register */
    wr(0xFF860Eu, 2u, 0x0003u);
    CHECK_EQ(load(0xFF860Eu, 2u, &v), EMU_FAULT_NONE);
    CHECK_EQ(load(0xFF8610u, 2u, &v), EMU_FAULT_LOAD);
    fresh(NULL);
    /* All a chip's address lines reach answers, a register there or not. */
    for (uint32_t a = 0xFF8240u; a < 0xFF8280u; a += 2u) {
        CHECK_EQ(load(a, 2u, &v), EMU_FAULT_NONE);
        CHECK_EQ(emu_bus_write_slow(&g_bus, a, 2u, 0u), EMU_FAULT_NONE);
    }
    wb(0xFF8265u, 0x05u); /* which is how a program knows an STE */
    CHECK(rb(0xFF8265u) != 0x05u);
    /* the cartridge port, empty */
    CHECK_EQ(rd(0xFA0000u, 2u), 0xFFFFu);
    CHECK_EQ(rb(0xFBFFFFu), 0xFFu);
    CHECK_EQ(emu_bus_write_slow(&g_bus, 0xFA0000u, 2u, 0u), EMU_FAULT_STORE);
    /* a word of a chip that has one half of the bus */
    wb(0xFF8001u, 0x05u);
    CHECK_EQ(rd(0xFF8000u, 2u) & 0xFFu, 0x05u);
    CHECK_EQ(rd(0xFFFA02u, 2u) & 0xFFu, rb(0xFFFA03u));
    wr(0xFFFA16u, 2u, 0x1248u);
    CHECK_EQ(rb(0xFFFA17u), 0x48u); /* the vector register */
    wr(0xFF8800u, 2u, 0x00AAu); /* select 0 */
    wr(0xFF8802u, 2u, 0x3CFFu);
    CHECK_EQ(rd(0xFF8800u, 2u), 0x3CFFu);
    CHECK_EQ(rb(0xFF8801u), 0xFFu);
    CHECK_EQ(rd(0xFFFC04u, 2u) >> 8, rb(0xFFFC04u));
    CHECK_EQ(rb(0xFFFC01u), 0xFFu);
}

/* ------------------------------------------------------------------ */
/* The picture                                                         */
/* ------------------------------------------------------------------ */

/* At the start of a frame: the first cycle of line 0. */
static uint64_t frame_start(void)
{
    const uint64_t was = s->video.frames;

    while (s->video.frames == was) {
        c->cycles = c->deadline;
        st_events(s);
    }
    return c->cycles;
}

static void test_frame(void)
{
    static const struct {
        uint8_t sync;
        uint8_t mode;
        uint32_t lines;
        uint32_t line;
        uint32_t first;
        uint32_t rows;
        uint32_t on;
        uint32_t wide;
    } k[] = {
        /* 50 Hz, 60 Hz, and 71 of the monochrome monitor */
        {2u, 0u, 313u, 512u, 63u, 200u, 56u, 320u},
        {0u, 1u, 263u, 508u, 34u, 200u, 52u, 320u},
        {0u, 2u, 501u, 224u, 34u, 400u, 4u, 160u},
        {2u, 2u, 501u, 224u, 34u, 400u, 4u, 160u}, /* whatever the rate */
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        uint64_t t;
        uint32_t lines = 0u;
        uint32_t pictures = 0u;

        fresh(NULL);
        wb(0xFF8001u, 5u);
        wb(0xFF820Au, k[i].sync);
        wb(0xFF8260u, k[i].mode);
        CHECK_EQ(rb(0xFF820Au), k[i].sync);
        CHECK_EQ(rb(0xFF8260u), k[i].mode);
        wb(0xFF8201u, 0x02u);
        wb(0xFF8203u, 0x34u);
        (void)frame_start();
        t = frame_start();

        /* The vertical blank is level 4, vector 28, once a frame; it and
         * the horizontal one, level 2, vector 26, are cleared by being
         * taken. */
        CHECK_EQ(vector_taken(4u), 0u);
        CHECK_EQ(vector_taken(3u), 28u);
        CHECK_EQ(vector_taken(3u), 0u);
        CHECK_EQ(vector_taken(1u), 26u);
        CHECK_EQ(vector_taken(1u), 0u);
        c->cycles = t;
        at(t + k[i].line - 1u);
        CHECK_EQ(vector_taken(1u), 0u);
        c->cycles = t + k[i].line - 1u;
        at(t + k[i].line);
        CHECK_EQ(vector_taken(1u), 26u);
        c->cycles = t + k[i].line;

        for (uint32_t l = 1u; l < k[i].lines; l++) {
            const uint64_t line = t + (uint64_t)l * k[i].line;
            const bool picture = l >= k[i].first && l < k[i].first + k[i].rows;
            const uint32_t bytes = k[i].wide / 2u;
            const uint32_t addr =
                0x023400u + ((l < k[i].first)               ? 0u
                             : (l < k[i].first + k[i].rows) ? l - k[i].first
                                                            : k[i].rows) *
                                bytes;

            at(line);
            m68k_set_line(c, 2u, false);
            lines++;
            /* the address counter: two bytes fetched in four cycles, from
             * the picture's start to its end */
            at(line + k[i].on);
            if (rd(0xFF8204u, 2u) % 0x100u != addr >> 16 ||
                rb(0xFF8207u) != ((addr >> 8) & 0xFFu) ||
                rb(0xFF8209u) != (addr & 0xFFu)) {
                CHECK_EQ(l, 0xFFFFFFFFu);
                break;
            }
            at(line + k[i].on + 40u);
            if (rb(0xFF8209u) != ((addr + (picture ? 20u : 0u)) & 0xFFu)) {
                CHECK_EQ(l, 0xFFFFFFFEu);
                break;
            }
            at(line + k[i].on + k[i].wide);
            if (rb(0xFF8209u) != ((addr + (picture ? bytes : 0u)) & 0xFFu)) {
                CHECK_EQ(l, 0xFFFFFFFDu);
                break;
            }
            pictures += picture ? 1u : 0u;
        }
        CHECK_EQ(lines, k[i].lines - 1u);
        CHECK_EQ(pictures, k[i].rows);
        CHECK_EQ(vector_taken(3u), 0u); /* not before its time */
        {
            const uint64_t frames = s->video.frames;
            const uint64_t end = t + (uint64_t)k[i].lines * k[i].line;

            c->cycles = end - 20u;
            at(end - 1u);
            CHECK_EQ64(s->video.frames, frames);
            at(end);
            CHECK_EQ64(s->video.frames, frames + 1u);
        }
    }
}

/* The base is taken for the frame that begins and not before. */
static void test_base(void)
{
    uint64_t t;

    fresh(NULL);
    wb(0xFF820Au, 2u);
    wb(0xFF8201u, 0x01u);
    wb(0xFF8203u, 0x20u);
    CHECK_EQ(rb(0xFF8201u), 0x01u);
    CHECK_EQ(rb(0xFF8203u), 0x20u);
    CHECK_EQ(rb(0xFF820Du), 0xFFu); /* an STE's */
    t = frame_start();
    wb(0xFF8203u, 0x55u);
    CHECK_EQ(rb(0xFF8207u), 0x20u);
    wb(0xFF8207u, 0x77u); /* read only, but on an STE */
    CHECK_EQ(rb(0xFF8207u), 0x20u);
    at(t + PAL_FRAME);
    CHECK_EQ(rb(0xFF8207u), 0x55u);
    CHECK_EQ(rb(0xFF8205u), 0x01u);

    fresh("model=ste");
    wb(0xFF8201u, 0x01u);
    wb(0xFF8203u, 0x20u);
    wb(0xFF820Du, 0x47u);
    CHECK_EQ(rb(0xFF820Du), 0x46u);
    wb(0xFF8203u, 0x21u); /* clears it: an ST's program does not know it */
    CHECK_EQ(rb(0xFF820Du), 0x00u);
    wb(0xFF820Du, 0x47u);
    wb(0xFF8201u, 0x02u);
    CHECK_EQ(rb(0xFF820Du), 0x00u);
    wb(0xFF820Du, 0x47u);
    (void)frame_start();
    CHECK_EQ(rb(0xFF8205u), 0x02u);
    CHECK_EQ(rb(0xFF8207u), 0x21u);
    CHECK_EQ(rb(0xFF8209u), 0x46u);
    wb(0xFF8205u, 0x03u); /* and the counter can be written, at once */
    wb(0xFF8207u, 0x45u);
    wb(0xFF8209u, 0x67u);
    CHECK_EQ(rb(0xFF8205u), 0x03u);
    CHECK_EQ(rb(0xFF8207u), 0x45u);
    CHECK_EQ(rb(0xFF8209u), 0x66u);
}

static void test_palette(void)
{
    fresh(NULL);
    wr(0xFF8240u, 2u, 0xFFFFu);
    CHECK_EQ(rd(0xFF8240u, 2u), 0x0777u);
    wr(0xFF825Eu, 2u, 0x0123u);
    CHECK_EQ(rd(0xFF825Eu, 2u), 0x0123u);
    CHECK_EQ(rb(0xFF825Eu), 0x01u);
    CHECK_EQ(rb(0xFF825Fu), 0x23u);
    wb(0xFF825Eu, 0x07u);
    CHECK_EQ(rd(0xFF825Eu, 2u), 0x0723u);
    wb(0xFF825Fu, 0x55u);
    CHECK_EQ(rd(0xFF825Eu, 2u), 0x0755u);
    CHECK_EQ(rd(0xFF8240u, 2u), 0x0777u);
    /* a reset does not touch the colours, and does the mode */
    wb(0xFF8260u, 1u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(rd(0xFF825Eu, 2u), 0x0755u);
    CHECK_EQ(rb(0xFF8260u), 0u);

    fresh("model=ste");
    wr(0xFF8240u, 2u, 0xFFFFu);
    CHECK_EQ(rd(0xFF8240u, 2u), 0x0FFFu);
}

static uint32_t pixel(uint32_t x, uint32_t y)
{
    return g_pixels[g_wide * y + x];
}

static void test_colours(void)
{
    static const struct {
        uint16_t reg;
        uint32_t st;
        uint32_t ste;
    } k[] = {
        /* of three bits, 0 is none and 7 all of it; the STE's fourth is
         * the lowest and sits above the other three */
        {0x000u, 0x000000u, 0x000000u}, {0x777u, 0xFFFFFFu, 0xEEEEEEu},
        {0x700u, 0xFF0000u, 0xEE0000u}, {0x070u, 0x00FF00u, 0x00EE00u},
        {0x007u, 0x0000FFu, 0x0000EEu}, {0x888u, 0x000000u, 0x111111u},
        {0xFFFu, 0xFFFFFFu, 0xFFFFFFu}, {0x100u, 0x240000u, 0x220000u},
        {0x9A4u, 0x244891u, 0x335588u},
    };

    for (uint32_t ste = 0u; ste < 2u; ste++) {
        for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            fresh(ste != 0u ? "model=ste" : NULL);
            wr(0xFF8240u, 2u, k[i].reg);
            (void)frame_start();
            CHECK_EQ(g_shown, 1u);
            CHECK_EQ(pixel(0u, 0u), ste != 0u ? k[i].ste : k[i].st);
            CHECK_EQ(pixel(639u, 399u), ste != 0u ? k[i].ste : k[i].st);
        }
    }
}

/* A different colour in each register, so that a pixel names its own. */
static void name_colours(void)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        wr(0xFF8240u + 2u * i, 2u, ((i >> 3) << 8) | (i & 7u));
    }
}

static uint32_t colour_at(uint32_t x, uint32_t y)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        if (pixel(x, y) == s->video.rgb[i]) {
            return i;
        }
    }
    return 99u;
}

#define SCREEN 0x010000u

static void screen(uint8_t mode)
{
    wb(0xFF8001u, 5u);
    wb(0xFF8201u, SCREEN >> 16);
    wb(0xFF8203u, (SCREEN >> 8) & 0xFFu);
    wb(0xFF8260u, mode);
    name_colours();
}

static void word_at(uint32_t off, uint32_t v)
{
    g_ram[SCREEN + off] = (uint8_t)(v >> 8);
    g_ram[SCREEN + off + 1u] = (uint8_t)v;
}

/*
 * Low resolution: four words are sixteen pixels, a bit of each word in
 * order from the lowest; medium, two. The same pixel is looked for at both
 * ends of the first line, of the second and of the last.
 */
static void test_pixels(void)
{
    static const uint32_t k_line[] = {0u, 1u, 199u};

    fresh(NULL);
    screen(0u);
    for (uint32_t i = 0u; i < 3u; i++) {
        const uint32_t at_line = 160u * k_line[i];

        word_at(at_line + 0u, 0x8001u); /* x 0: 1+4+8, x 15: 1+2 */
        word_at(at_line + 2u, 0x0001u);
        word_at(at_line + 4u, 0x8000u);
        word_at(at_line + 6u, 0x8000u);
        word_at(at_line + 152u, 0x0100u); /* x 311: 1+2 */
        word_at(at_line + 154u, 0x0101u); /* x 319: 2+8 */
        word_at(at_line + 158u, 0x0001u);
    }
    (void)frame_start(); /* whose base was read before it was written */
    (void)frame_start();
    for (uint32_t i = 0u; i < 3u; i++) {
        for (uint32_t two = 0u; two < 2u; two++) { /* two rows, two wide */
            const uint32_t y = 2u * k_line[i] + two;

            CHECK_EQ(colour_at(0u, y), 13u);
            CHECK_EQ(colour_at(1u, y), 13u);
            CHECK_EQ(colour_at(2u, y), 0u);
            CHECK_EQ(colour_at(29u, y), 0u);
            CHECK_EQ(colour_at(30u, y), 3u);
            CHECK_EQ(colour_at(31u, y), 3u);
            CHECK_EQ(colour_at(32u, y), 0u);
            CHECK_EQ(colour_at(622u, y), 3u);
            CHECK_EQ(colour_at(638u, y), 10u);
            CHECK_EQ(colour_at(639u, y), 10u);
        }
    }
    CHECK_EQ(colour_at(0u, 4u), 0u);

    fresh(NULL);
    screen(1u);
    for (uint32_t i = 0u; i < 3u; i++) {
        const uint32_t at_line = 160u * k_line[i];

        word_at(at_line + 0u, 0x8001u); /* x 0: 1, x 15: 1+2 */
        word_at(at_line + 2u, 0x0001u);
        word_at(at_line + 4u, 0x0000u); /* x 16: 2 */
        word_at(at_line + 6u, 0x8000u);
        word_at(at_line + 158u, 0x0001u); /* x 639: 2 */
    }
    (void)frame_start();
    (void)frame_start();
    for (uint32_t i = 0u; i < 3u; i++) {
        for (uint32_t two = 0u; two < 2u; two++) {
            const uint32_t y = 2u * k_line[i] + two;

            CHECK_EQ(colour_at(0u, y), 1u);
            CHECK_EQ(colour_at(1u, y), 0u);
            CHECK_EQ(colour_at(15u, y), 3u);
            CHECK_EQ(colour_at(16u, y), 2u);
            CHECK_EQ(colour_at(17u, y), 0u);
            CHECK_EQ(colour_at(639u, y), 2u);
        }
    }

    /* High: a bit a pixel, and register 0's lowest bit which is ink. */
    for (uint32_t white = 0u; white < 2u; white++) {
        const uint32_t ink = white != 0u ? 0u : 0xFFFFFFu;

        fresh("monitor=mono");
        screen(2u);
        wr(0xFF8240u, 2u, white);
        word_at(0u, 0x8001u);
        word_at(78u, 0x0001u);
        word_at(80u * 399u, 0x4000u);
        word_at(80u * 399u + 78u, 0x0002u);
        (void)frame_start();
        (void)frame_start();
        CHECK_EQ(pixel(0u, 0u), ink);
        CHECK_EQ(pixel(1u, 0u), ink ^ 0xFFFFFFu);
        CHECK_EQ(pixel(15u, 0u), ink);
        CHECK_EQ(pixel(639u, 0u), ink);
        CHECK_EQ(pixel(0u, 1u), ink ^ 0xFFFFFFu);
        CHECK_EQ(pixel(1u, 399u), ink);
        CHECK_EQ(pixel(638u, 399u), ink);
        CHECK_EQ(pixel(639u, 399u), ink ^ 0xFFFFFFu);
    }
}

/* A colour changed between two lines, as a horizontal blank handler does,
 * is the lines' after it. */
static void test_raster(void)
{
    uint64_t t;

    fresh(NULL);
    screen(0u);
    wb(0xFF820Au, 2u);
    wr(0xFF8240u, 2u, 0x700u);
    (void)frame_start();
    t = c->cycles;
    at(t + 512u * (63u + 100u) + 20u);
    wr(0xFF8240u, 2u, 0x007u);
    at(t + PAL_FRAME);
    CHECK_EQ(pixel(320u, 199u), 0xFF0000u);
    CHECK_EQ(pixel(320u, 200u), 0x0000FFu);
}

/* The STE's scrolling: pixels to the left, by a register that fetches the
 * words that come in on the right, or by the one that does not. */
static void test_scroll(void)
{
    static const struct {
        uint32_t reg;
        uint8_t mode;
        uint32_t next; /* where the second line begins */
    } k[] = {
        {0xFF8265u, 0u, 160u + 8u + 20u}, {0xFF8264u, 0u, 160u + 20u},
        {0xFF8265u, 1u, 160u + 4u + 20u}, {0xFF8265u, 2u, 80u + 2u + 20u},
        {0xFF8264u, 2u, 80u + 20u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t wide = k[i].mode == 0u ? 2u : 1u;
        const uint32_t high = k[i].mode == 2u ? 1u : 2u;
        const uint32_t line = k[i].mode == 2u ? 80u : 160u;

        fresh("model=ste");
        screen(k[i].mode);
        wr(0xFF8240u, 2u, 0u);
        wb(k[i].reg, 0xF5u);
        CHECK_EQ(rb(0xFF8265u), 0x05u);
        wb(0xFF820Fu, 10u); /* words */
        CHECK_EQ(rb(0xFF820Fu), 10u);
        word_at(0u, 0x0600u); /* x 5 and 6: at 0 and 1 */
        word_at(line, 0x0800u); /* the word past the line's: its x 4 */
        word_at(k[i].next, 0x0400u); /* x 5 of the second line */
        (void)frame_start();
        (void)frame_start();
        if (k[i].mode == 2u) {
            CHECK_EQ(pixel(0u, 0u), 0xFFFFFFu);
            CHECK_EQ(pixel(1u, 0u), 0xFFFFFFu);
            CHECK_EQ(pixel(2u, 0u), 0u);
            CHECK_EQ(pixel(639u, 0u), 0xFFFFFFu);
            CHECK_EQ(pixel(638u, 0u), 0u);
            CHECK_EQ(pixel(0u, 1u), 0xFFFFFFu);
        } else {
            CHECK_EQ(colour_at(0u, 0u), 1u);
            CHECK_EQ(colour_at(wide, 0u), 1u);
            CHECK_EQ(colour_at(2u * wide, 0u), 0u);
            CHECK_EQ(colour_at(639u, 0u), 1u);
            CHECK_EQ(colour_at(639u - wide, 0u), 0u);
            CHECK_EQ(colour_at(0u, high), 1u);
            CHECK_EQ(colour_at(wide, high), 0u);
        }
    }
}

/* Timer B counts the ends of the picture's lines. */
static void test_timer_b(void)
{
    uint64_t t;

    fresh(NULL);
    wb(0xFF820Au, 2u);
    t = frame_start();
    wb(0xFFFA21u, 5u);
    wb(0xFFFA1Bu, 8u);
    wb(0xFFFA07u, 1u);
    wb(0xFFFA13u, 1u);
    wb(0xFFFA17u, 0x40u);
    at(t + 512u * 66u + 100u);
    CHECK_EQ(rb(0xFFFA21u), 2u);
    at(t + 512u * 67u + 376u - 1u); /* the fifth's end, but one */
    CHECK_EQ(vector_taken(5u), 0u);
    c->cycles = t + 512u * 67u + 375u;
    at(t + 512u * 67u + 376u);
    CHECK_EQ(vector_taken(6u), 0u);
    CHECK_EQ(vector_taken(5u), 0x48u);
    c->cycles = t + 512u * 67u + 376u;
    at(t + PAL_FRAME - 1u);
    CHECK_EQ(rb(0xFFFA21u), 5u); /* 200 lines are forty of them */
}

/* ------------------------------------------------------------------ */
/* The borders                                                         */
/* ------------------------------------------------------------------ */

#define SYNC 0xFF820Au
#define MODE 0xFF8260u

static uint32_t address(void)
{
    return (rb(0xFF8205u) << 16) | (rb(0xFF8207u) << 8) | rb(0xFF8209u);
}

/* A write of `reg` at a cycle of a line, and one that takes it back. */
typedef struct {
    uint32_t at;
    uint32_t reg;
    uint8_t v;
    uint32_t back_at;
    uint8_t back;
} pulse_t;

static void pulse(uint64_t line, const pulse_t *p)
{
    at(line + p->at);
    wb(p->reg, p->v);
    at(line + p->back_at);
    wb(p->reg, p->back);
}

/*
 * What a line fetches when the rate is another for a moment. The bytes are
 * those Alien's "Overscan Techniques" has for each (part II, 1 and 4), and
 * the places his positions of four cycles; the last three rows are a pulse
 * that comes or ends too early for the place it is for.
 */
static void test_line_lengths(void)
{
    static const struct {
        uint8_t sync;
        uint32_t bytes;
        uint32_t n;
        pulse_t p[2];
    } k[] = {
        {2u, 160u, 0u, {{0u, 0u, 0u, 0u, 0u}, {0u, 0u, 0u, 0u, 0u}}},
        {0u, 160u, 0u, {{0u, 0u, 0u, 0u, 0u}, {0u, 0u, 0u, 0u, 0u}}},
        /* the right border */
        {2u, 204u, 1u, {{372u, SYNC, 0u, 380u, 2u}, {0u, 0u, 0u, 0u, 0u}}},
        /* a word less */
        {2u, 158u, 1u, {{368u, SYNC, 0u, 376u, 2u}, {0u, 0u, 0u, 0u, 0u}}},
        /* nothing */
        {2u, 0u, 1u, {{52u, SYNC, 0u, 60u, 2u}, {0u, 0u, 0u, 0u, 0u}}},
        /* the left border, at 50 Hz and at 60 */
        {2u, 186u, 1u, {{0u, MODE, 2u, 8u, 0u}, {0u, 0u, 0u, 0u, 0u}}},
        {0u, 184u, 1u, {{0u, MODE, 2u, 8u, 0u}, {0u, 0u, 0u, 0u, 0u}}},
        /* the right one at 60, and one that ends in high resolution */
        {0u, 204u, 1u, {{368u, SYNC, 2u, 372u, 0u}, {0u, 0u, 0u, 0u, 0u}}},
        {2u,
         204u,
         2u,
         {{372u, SYNC, 0u, 380u, 2u}, {456u, MODE, 2u, 468u, 0u}}},
        /* the last end is one at 60 Hz too, as in the line that opens the
         * lower border */
        {2u,
         204u,
         2u,
         {{372u, SYNC, 0u, 380u, 2u}, {460u, SYNC, 0u, 468u, 2u}}},
        /* both */
        {2u, 230u, 2u, {{0u, MODE, 2u, 8u, 0u}, {372u, SYNC, 0u, 380u, 2u}}},
        /* an end where the monochrome monitor's is */
        {2u, 80u, 2u, {{0u, MODE, 2u, 8u, 0u}, {160u, MODE, 2u, 168u, 0u}}},
        {2u, 54u, 1u, {{160u, MODE, 2u, 168u, 0u}, {0u, 0u, 0u, 0u, 0u}}},
        /* two bytes more: a start at 60 Hz and an end at 50 */
        {2u, 162u, 1u, {{48u, SYNC, 0u, 56u, 2u}, {0u, 0u, 0u, 0u, 0u}}},
        {2u, 160u, 1u, {{376u, SYNC, 0u, 384u, 2u}, {0u, 0u, 0u, 0u, 0u}}},
        {2u, 160u, 1u, {{364u, SYNC, 0u, 368u, 2u}, {0u, 0u, 0u, 0u, 0u}}},
        {2u, 160u, 1u, {{4u, MODE, 2u, 12u, 0u}, {0u, 0u, 0u, 0u, 0u}}},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t wide = (k[i].sync == 2u) ? 512u : 508u;
        uint64_t line;
        uint32_t from;

        fresh(NULL);
        wb(SYNC, k[i].sync);
        wb(0xFFFA21u, 200u); /* timer B counts one end for each */
        wb(0xFFFA1Bu, 8u);
        line = frame_start() + 100u * wide;
        for (uint32_t l = 0u; l < 3u; l++, line += wide) {
            const uint32_t count = 200u -
                                   (100u - ((wide == 512u) ? 63u : 34u)) -
                                   ((k[i].bytes != 0u) ? l : 0u);

            at(line);
            CHECK_EQ64(s->video.line_at, line);
            CHECK_EQ(rb(0xFFFA21u), count);
            from = address();
            for (uint32_t n = 0u; n < k[i].n; n++) {
                pulse(line, &k[i].p[n]);
            }
            at(line + wide);
            CHECK_EQ(address() - from, k[i].bytes);
        }
        CHECK_EQ(s->video.line, 103u);
    }
}

/* How many lines of the frame that starts have picture, and the first; the
 * rate is 60 Hz from `on` to `off` on each of the lines named. */
static uint32_t rows_with(const uint32_t *lines, uint32_t n, uint32_t on,
                          uint32_t off, uint32_t *first, uint32_t *all)
{
    const uint64_t t = frame_start();
    const uint64_t frames = s->video.frames;
    uint32_t rows = 0u;

    *first = 0u;
    for (*all = 0u; s->video.frames == frames; ++*all) {
        const uint64_t line = t + 512u * *all;
        const uint32_t from = address();

        for (uint32_t i = 0u; i < n; i++) {
            if (lines[i] == *all) {
                const pulse_t p = {on, SYNC, 0u, off, 2u};

                pulse(line, &p);
            }
        }
        at(line + 511u);
        if (address() != from) {
            *first = (rows == 0u) ? *all : *first;
            rows++;
        }
        at(line + 512u);
        if (*all > 400u) {
            break;
        }
    }
    return rows;
}

/*
 * The upper border opens for a picture that starts where 60 Hz has it, and
 * the lower for one that is not over where 50 Hz has it: what counts is the
 * rate near the end of the line before. The frame is as long as ever.
 */
static void test_upper_and_lower(void)
{
    static const struct {
        uint32_t lines[2];
        uint32_t n;
        uint32_t on;
        uint32_t off;
        uint32_t first;
        uint32_t rows;
    } k[] = {
        {{0u, 0u}, 0u, 0u, 0u, 63u, 200u},
        {{33u, 0u}, 1u, 488u, 504u, 34u, 229u}, /* to 263, with 50's end */
        {{262u, 0u}, 1u, 488u, 504u, 63u, 247u}, /* to line 310 */
        {{33u, 262u}, 2u, 488u, 504u, 34u, 276u},
        /* a line early, a line late, and over before anybody looks */
        {{32u, 261u}, 2u, 488u, 504u, 63u, 200u},
        {{34u, 263u}, 2u, 488u, 504u, 63u, 200u},
        {{33u, 262u}, 2u, 480u, 496u, 63u, 200u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        uint32_t first;
        uint32_t all;

        fresh(NULL);
        wb(SYNC, 2u);
        CHECK_EQ(rows_with(k[i].lines, k[i].n, k[i].on, k[i].off, &first, &all),
                 k[i].rows);
        CHECK_EQ(first, k[i].first);
        CHECK_EQ(all, 313u);
    }
}

/* A number below `n`. */
static uint32_t draw(uint32_t *state, uint32_t n)
{
    *state = *state * 1664525u + 1013904223u;
    return (uint32_t)(((uint64_t)(*state >> 4) * n) >> 28);
}

/*
 * GLUE a cycle at a time, as Alien's pseudo-code has it: at each position,
 * what the rate it is has there. The one thing the machine has beside is
 * that it does nothing at the others.
 */
typedef struct {
    uint32_t x;
    uint32_t line;
    uint32_t frames;
    uint8_t sync;
    uint8_t mode;
    bool de;
    bool had; /* a line's picture starts once */
    bool rows;
    bool asked;
    bool next;
    bool sixty;
    uint32_t bytes; /* fetched, all told: two in four cycles of it */
    uint32_t part;
    uint32_t ends;
    uint64_t line_at;
    uint64_t now;
} glue_t;

static void glue_cycle(glue_t *g)
{
    static const struct {
        uint32_t on, off, shut, look, end, first, rows, close, lines;
    } k[3] = {
        {52u, 372u, 460u, 500u, 508u, 34u, 200u, 260u, 263u},
        {56u, 376u, 464u, 500u, 512u, 63u, 200u, 310u, 313u},
        {4u, 164u, 464u, 212u, 224u, 34u, 400u, 500u, 501u},
    };
    const uint32_t f = ((g->mode & 2u) != 0u) ? 2u : (g->sync >> 1) & 1u;

    /* what was fetched in the cycle before this position */
    if (g->de && ++g->part == 4u) {
        g->part = 0u;
        g->bytes += 2u;
    }
    if (g->x == 56u) {
        g->sixty = f == 0u;
    }
    if (g->x == k[f].on && g->rows && !g->had) {
        g->de = g->had = true;
        g->part = 0u;
    } else if (g->de && (g->x == k[f].off || g->x == k[f].shut ||
                         g->x == 464u || g->x == k[f].end || g->x == 512u)) {
        g->de = false;
        g->ends++;
    }
    if (g->x == k[f].look) {
        const uint32_t l = g->line + 1u;

        g->asked = true;
        g->next = l == k[f].first ||
                  (g->rows && l != k[f].first + k[f].rows && l != k[f].close);
    }
    if (g->x == k[f].end || g->x == 512u) {
        g->x = 0u;
        g->line++;
        g->line_at = g->now;
        g->rows = g->asked ? g->next : g->rows;
        g->asked = g->had = false;
        if (g->line >= ((f == 0u && !g->sixty) ? 313u : k[f].lines)) {
            g->line = 0u;
            g->rows = false;
            g->frames++;
            g->bytes = 0u;
        }
    }
}

/*
 * The machine beside that, with the two registers written at any time: most
 * often near a place, and back a few cycles later. It is looked at after a
 * write, at any other time and at a line's end, or not for a frame.
 */
static void test_glue(void)
{
    static const uint16_t k_near[] = {0u,   4u,   52u,  56u,  160u, 164u,
                                      212u, 224u, 372u, 376u, 460u, 464u,
                                      496u, 500u, 504u, 508u};
    uint32_t rand = 12345u;
    uint32_t looks = 0u;
    uint32_t wrong = 0u;
    uint32_t odd = 0u;

    for (uint32_t n = 0u; n < 120u && wrong == 0u; n++) {
        glue_t g;
        uint64_t end;
        uint64_t next;
        uint32_t back = 0u;
        const uint32_t rest = (n % 4u == 0u)   ? 1u
                              : (n % 4u == 1u) ? 700u
                                               : 60000u;

        g_io.show_every = (n % 3u == 0u) ? 1000u : 0u;
        g_wide = (n % 2u == 0u) ? 640u : 832u;
        g_high = (n % 2u == 0u) ? 400u : 552u;
        fresh((n % 2u == 0u) ? NULL : "borders");
        g_io.show_every = 0u;
        wb(SYNC, 2u);
        memset(&g, 0, sizeof(g));
        g.sync = 2u;
        g.now = g.line_at = frame_start();
        wb(0xFFFA21u, 0u); /* timer B counts from 256 */
        wb(0xFFFA1Bu, 8u);
        g.frames = (uint32_t)s->video.frames;
        end = g.now + 3u * PAL_FRAME;
        next = g.now + 5000u;
        while (g.now < end && wrong == 0u) {
            uint32_t r;

            /* up to `next`, whose own cycle is done before the write */
            while (g.now < next) {
                g.now++;
                g.x++;
                glue_cycle(&g);
            }
            at(g.now);
            looks++;
            odd += g.line_at % 4u != 0u ? 1u : 0u;
            if (s->video.line != g.line || s->video.frames != g.frames ||
                s->video.line_at != g.line_at || address() != g.bytes ||
                rb(0xFFFA21u) != (uint8_t)(0u - g.ends)) {
                printf(
                    "  glue %u at %u:%u of frame %u, for %u:%u of %u: address"
                    " %u for %u, ends %u for %u\n",
                    (unsigned)n, (unsigned)s->video.line,
                    (unsigned)(c->cycles - s->video.line_at),
                    (unsigned)s->video.frames, (unsigned)g.line, (unsigned)g.x,
                    (unsigned)g.frames, (unsigned)address(), (unsigned)g.bytes,
                    (unsigned)(uint8_t)(0u - rb(0xFFFA21u)),
                    (unsigned)(uint8_t)g.ends);
                wrong++;
            }
            r = draw(&rand, 8u);
            if (back != 0u) { /* what was changed, as it was */
                g.sync = 2u;
                g.mode = 0u;
                back--;
            } else if (r < 5u) {
                g.sync = (uint8_t)(2u * draw(&rand, 2u));
                back = 1u;
            } else if (r < 7u) {
                g.mode = 2u;
                back = 1u;
            }
            wb(SYNC, g.sync);
            wb(MODE, g.mode);
            if (back != 0u) {
                next = g.now + 4u * (1u + draw(&rand, 6u));
            } else {
                const uint32_t to =
                    k_near[draw(&rand, 16u)] + 4u * draw(&rand, 3u);

                next = g.now + 4u + 4u * draw(&rand, rest);
                if (draw(&rand, 4u) != 0u) { /* near a place, then */
                    next += (to + 512u - (next - g.line_at) % 512u) % 512u;
                }
            }
        }
    }
    CHECK_EQ(wrong, 0u);
    CHECK(looks > 50000u);
    CHECK_EQ(odd, 0u);
    g_wide = 640u;
    g_high = 400u;
}

/* The STE's counter is told in the middle of a line: the next word fetched
 * is that address's, and so are the picture's from there on. */
static void test_counter_written(void)
{
    uint64_t t;

    fresh("model=ste");
    screen(0u);
    wb(SYNC, 2u);
    wr(0xFF8240u, 2u, 0u);
    memset(g_ram + 0x20000u, 0xFF, 0x200u); /* colour 15 */
    (void)frame_start();
    t = frame_start() + 512u * 70u;
    at(t + 56u + 80u);
    CHECK_EQ(address(), SCREEN + 7u * 160u + 40u);
    wb(0xFF8205u, 0x02u);
    wb(0xFF8207u, 0x00u);
    wb(0xFF8209u, 0x28u);
    CHECK_EQ(address(), 0x020028u);
    at(t + 56u + 128u);
    CHECK_EQ(address(), 0x020028u + 24u);
    wb(0xFF8205u, SCREEN >> 16);
    wb(0xFF8207u, (SCREEN >> 8) & 0xFFu);
    wb(0xFF8209u, 64u);
    CHECK_EQ(address(), SCREEN + 64u);
    at(t + 511u);
    CHECK_EQ(address(), SCREEN + 160u);
    (void)frame_start();
    /* 80 cycles are 80 pixels, and 48 more are the other place's */
    CHECK_EQ(colour_at(2u * 79u, 14u), 0u);
    CHECK_EQ(colour_at(2u * 80u, 14u), 15u);
    CHECK_EQ(colour_at(2u * 127u, 14u), 15u);
    CHECK_EQ(colour_at(2u * 128u, 14u), 0u);
}

/*
 * A colour written inside a line. The pixel it changes first is where the
 * author of the MPP viewer has it for each of three routines, by the cycle
 * its write starts at; and in the borders one, a line that starts at 4.
 */
static void test_colour_in_line(void)
{
    static const struct {
        uint32_t at;
        uint32_t x;
    } k[] = {{112u, 33u}, {88u, 9u}, {84u, 5u}};
    uint64_t t;

    fresh(NULL);
    wb(SYNC, 2u);
    wr(0xFF8240u, 2u, 0x700u);
    t = frame_start();
    for (uint32_t i = 0u; i < 3u; i++) {
        at(t + 512u * (70u + i) + k[i].at);
        wr(0xFF8240u, 2u, 0x007u);
        at(t + 512u * (70u + i) + 480u);
        wr(0xFF8240u, 2u, 0x700u);
    }
    /* before the picture's first pixel, and past its last */
    at(t + 512u * 80u + 79u);
    wr(0xFF8240u, 2u, 0x070u);
    at(t + 512u * 80u + 399u);
    wr(0xFF8240u, 2u, 0x700u);
    at(t + 512u * 80u + 480u);
    wr(0xFF8240u, 2u, 0x070u);
    at(t + 512u * 81u + 398u);
    wr(0xFF8240u, 2u, 0x700u);
    (void)frame_start();
    for (uint32_t i = 0u; i < 3u; i++) {
        for (uint32_t two = 0u; two < 2u; two++) {
            const uint32_t y = 2u * (7u + i) + two;

            CHECK_EQ(pixel(2u * k[i].x - 1u, y), 0xFF0000u);
            CHECK_EQ(pixel(2u * k[i].x, y), 0x0000FFu);
            CHECK_EQ(pixel(639u, y), 0x0000FFu);
        }
    }
    CHECK_EQ(pixel(639u, 33u), 0xFF0000u);
    CHECK_EQ(pixel(0u, 34u), 0x00FF00u);
    CHECK_EQ(pixel(639u, 34u), 0x00FF00u);
    CHECK_EQ(pixel(0u, 36u), 0x00FF00u);
    CHECK_EQ(pixel(637u, 36u), 0x00FF00u);
    CHECK_EQ(pixel(638u, 36u), 0xFF0000u);

    /* medium resolution has two pixels where low has one */
    fresh(NULL);
    wb(SYNC, 2u);
    wb(MODE, 1u);
    t = frame_start();
    at(t + 512u * 70u + 112u);
    wr(0xFF8240u, 2u, 0x007u);
    (void)frame_start();
    CHECK_EQ(pixel(65u, 14u), 0u);
    CHECK_EQ(pixel(66u, 14u), 0x0000FFu);

    /* and a monochrome one shows register 0's lowest bit the same way */
    fresh("monitor=mono");
    wb(MODE, 2u);
    (void)frame_start();
    t = frame_start();
    at(t + 224u * 50u + 63u);
    wr(0xFF8240u, 2u, 1u);
    (void)frame_start();
    CHECK_EQ(pixel(4u * 36u - 1u, 16u), 0u);
    CHECK_EQ(pixel(4u * 36u, 16u), 0xFFFFFFu);
}

/* What the picture's words are is what memory had when a colour was last
 * written after they were fetched, or at the picture's end. */
static void test_fetched_when(void)
{
    uint64_t t;

    fresh(NULL);
    screen(0u);
    wb(SYNC, 2u);
    (void)frame_start();
    t = frame_start() + 512u * 63u;
    at(t + 56u + 100u); /* 100 cycles of it: 50 bytes, six groups */
    wr(0xFF825Eu, 2u, 0x222u);
    word_at(5u * 8u, 0xFFFFu); /* behind the beam */
    word_at(10u * 8u, 0xFFFFu); /* and ahead of it */
    (void)frame_start();
    CHECK_EQ(colour_at(2u * 80u, 0u), 0u);
    CHECK_EQ(colour_at(2u * 160u, 0u), 1u);
}

/* The processor's own instructions: a long word is two colours, the bus
 * cycles of `movel %a0@+,%a1@+` being its reads and then its writes, and
 * those of `movew %d0,%a1@` the write alone. One that would start between
 * two of the display's waits for the second: the read of `%a0@-` at 2. */
static void test_colour_by_program(void)
{
    static const struct {
        uint16_t op;
        uint8_t first; /* cycle of its first write to a colour */
        uint8_t n;
        uint8_t back; /* where the address registers start past it */
    } k[] = {
        {0x22D8u, 8u, 2u, 0u}, /* movel %a0@+,%a1@+    */
        {0x32C0u, 0u, 1u, 0u}, /* movew %d0,%a1@+      */
        {0x22C1u, 0u, 2u, 0u}, /* movel %d1,%a1@+      */
        {0x32E0u, 8u, 1u, 1u}, /* movew %a0@-,%a1@+    */
        {0x3300u, 4u, 1u, 2u}, /* movew %d0,%a1@-      */
        {0x4CD8u, 0u, 0u, 0u}, /* moveml %a0@+,... : it writes none */
    };

    for (uint32_t i = 0u; i < 2u * sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t reg = i & 1u; /* the colour that is looked at */
        const uint32_t n = k[i / 2u].n;
        const uint32_t x = 100u + k[i / 2u].first + 4u * reg - 79u;
        uint64_t t;

        fresh(NULL);
        screen(0u);
        for (uint32_t w = 0u; w < 32000u; w += 8u) {
            word_at(w, (reg != 0u) ? 0xFFFFu : 0u);
        }
        wr(0xFF8240u, 2u, 0u);
        wr(0xFF8242u, 2u, 0u);
        wb(SYNC, 2u);
        put32(&g_ram[0x7000u], 0x07000070u);
        t = frame_start() + 512u * 70u;
        at(t + 100u);
        g_ram[0x6000u] = (uint8_t)(k[i / 2u].op >> 8);
        g_ram[0x6001u] = (uint8_t)k[i / 2u].op;
        g_ram[0x6002u] = 0x00u; /* moveml's list: %d2 */
        g_ram[0x6003u] = 0x04u;
        c->pc = 0x6000u;
        c->r[0] = 0x700u;
        c->r[1] = 0x07000070u;
        c->r[8] = 0x7000u + ((k[i / 2u].back == 1u) ? 2u : 0u);
        c->r[9] = 0xFF8240u + ((k[i / 2u].back == 2u) ? 2u : 0u);
        run_insns(1u);
        CHECK(c->pc >= 0x6002u && c->pc <= 0x6004u);
        c->pc = ROM + LOOP;
        at(t + 511u);
        (void)frame_start();
        if (n <= reg) {
            CHECK_EQ(pixel(639u, 14u), 0u);
            continue;
        }
        /* register 0 is the first word's; 79 is where the picture's first
         * pixel is */
        CHECK_EQ(pixel(2u * x - 1u, 14u), 0u);
        CHECK_EQ(pixel(2u * x, 14u), (reg != 0u) ? 0x00FF00u : 0xFF0000u);
    }
}

/*
 * And the blitter's, one every four cycles while it keeps the bus: a line's
 * pixels are the halftone's colours four at a time, from the bus cycle after
 * the one the bus changes hands in, over three lines and their borders.
 */
static void test_colour_by_blitter(void)
{
    uint32_t wrong = 0u;
    uint64_t t;

    fresh("blitter");
    wb(0xFF8001u, 5u);
    wb(SYNC, 2u);
    for (uint32_t i = 0u; i < 16u; i++) {
        wr(0xFF8A00u + 2u * i, 2u, (i < 8u) ? i : (i - 8u) << 4 | 0x700u);
    }
    for (uint32_t i = 0u; i < 3u; i++) {
        wr(0xFF8A28u + 2u * i, 2u, 0xFFFFu);
    }
    wr(0xFF8A2Eu, 2u, 0u); /* nor does the address move */
    wr(0xFF8A30u, 2u, 0u);
    wr(0xFF8A32u, 2u, 0xFFu);
    wr(0xFF8A34u, 2u, 0x8240u);
    wr(0xFF8A36u, 2u, 1u);
    wr(0xFF8A38u, 2u, 400u);
    wr(0xFF8A3Au, 2u, 0x0103u); /* the halftone alone, stored */
    t = frame_start() + 512u * 70u;
    s->leave = false; /* the frame's end has been seen */
    at(t + 99u); /* what is asked for is due a period later */
    wb(0xFF8A3Cu, 0xC0u);
    c->cycles = t + 100u;
    st_events(s);
    CHECK_EQ64(c->cycles, t + 104u + 4u * 400u);
    (void)frame_start();
    for (uint32_t l = 0u; l < 4u; l++) {
        for (uint32_t x = 0u; x < 320u; x++) {
            const uint32_t cycle = 512u * l + 79u + x;
            uint32_t n = 399u;
            uint32_t want = 0u;

            if (cycle < 104u + 4u * 400u) {
                n = (cycle - 104u) / 4u;
            }
            if (cycle >= 104u) {
                const uint32_t i = n & 15u;

                want = (i < 8u) ? i * 255u / 7u
                                : 0xFF0000u | ((i - 8u) * 255u / 7u) << 8;
            }
            wrong += pixel(2u * x, 14u + 2u * l) != want ? 1u : 0u;
        }
    }
    CHECK_EQ(wrong, 0u);
}

/* The counter goes past the last of 4 MB to the first, in a line too. */
static void test_counter_wraps(void)
{
    CHECK(switch_on(4u << 20, ROM, NULL));
    screen(0u);
    wb(0xFF8001u, 10u);
    wb(0xFF8201u, 0x3Fu);
    wb(0xFF8203u, 0xFFu);
    wb(SYNC, 2u);
    memset(g_ram + 0x3FFF00u, 0, 0x100u);
    memset(g_ram, 0, 0x100u);
    memset(g_ram + 0x10u, 0xFF, 8u); /* the second line's 15th group */
    (void)frame_start();
    at(frame_start() + 512u * 65u);
    CHECK_EQ(address(), 0x40u);
    (void)frame_start();
    CHECK_EQ(colour_at(2u * 223u, 2u), 0u);
    CHECK_EQ(colour_at(2u * 224u, 2u), 15u);
    CHECK_EQ(colour_at(2u * 239u, 2u), 15u);
    CHECK_EQ(colour_at(2u * 240u, 2u), 0u);
}

/* What a monitor shows around the picture: colour 0, or more of it. */
static void test_borders(void)
{
    static const uint8_t k_sync[] = {2u, 0u};

    g_wide = 832u;
    g_high = 552u;
    for (uint32_t i = 0u; i < 2u; i++) {
        /* the picture is 52 pixels in at 50 Hz and 48 at 60, 29 lines down */
        const uint32_t x = (k_sync[i] == 2u) ? 104u : 96u;
        const uint32_t y = 58u;

        fresh("borders");
        screen(0u);
        wb(SYNC, k_sync[i]);
        for (uint32_t b = 0u; b < 32000u; b += 2u) { /* colour 9 */
            word_at(b, ((b & 6u) == 0u || (b & 6u) == 6u) ? 0xFFFFu : 0u);
        }
        wr(0xFF8240u, 2u, 0x070u);
        (void)frame_start();
        (void)frame_start();
        (void)frame_start();
        CHECK_EQ(g_shown, 3u);
        CHECK_EQ(pixel(0u, 0u), 0x00FF00u);
        /* 60 Hz has 263 lines, and the view starts at its line 5 */
        CHECK_EQ(pixel(831u, 515u), 0x00FF00u);
        CHECK_EQ(pixel(0u, 516u), (i == 0u) ? 0x00FF00u : 0u);
        CHECK_EQ(pixel(831u, 551u), (i == 0u) ? 0x00FF00u : 0u);
        CHECK_EQ(colour_at(x, y), 9u);
        CHECK_EQ(pixel(x - 1u, y), 0x00FF00u);
        CHECK_EQ(pixel(x, y - 1u), 0x00FF00u);
        CHECK_EQ(colour_at(x + 639u, y + 399u), 9u);
        CHECK_EQ(pixel(x + 640u, y + 399u), 0x00FF00u);
        CHECK_EQ(pixel(x, y + 400u), 0x00FF00u);
    }

    /* a line with both open is picture from side to side: 230 bytes, and
     * what is past them is the border; a moment of high resolution in the
     * middle of the next is nothing this monitor shows */
    {
        static const pulse_t k_left = {0u, MODE, 2u, 8u, 0u};
        static const pulse_t k_right = {372u, SYNC, 0u, 380u, 2u};
        static const pulse_t k_black = {200u, MODE, 2u, 212u, 0u};
        uint64_t t;

        fresh("borders");
        screen(0u);
        wb(SYNC, 2u);
        memset(g_ram + SCREEN, 0xFF, 32000u);
        wr(0xFF8240u, 2u, 0x070u);
        (void)frame_start();
        t = frame_start() + 512u * 100u;
        pulse(t, &k_left);
        pulse(t, &k_right);
        pulse(t + 512u, &k_black);
        (void)frame_start();
        CHECK_EQ(colour_at(0u, 2u * 66u), 15u);
        CHECK_EQ(colour_at(831u, 2u * 66u), 15u);
        CHECK_EQ(pixel(0u, 2u * 67u), 0x00FF00u);
        CHECK_EQ(colour_at(2u * (181u - 4u) - 1u, 2u * 67u), 15u);
        CHECK_EQ(pixel(2u * (181u - 4u), 2u * 67u), 0u);
        CHECK_EQ(pixel(2u * (193u - 4u) - 1u, 2u * 67u), 0u);
        CHECK_EQ(colour_at(2u * (193u - 4u), 2u * 67u), 15u);
        CHECK_EQ(colour_at(2u * (376u - 4u) - 1u, 2u * 67u), 15u);
        CHECK_EQ(pixel(2u * (376u - 4u), 2u * 67u), 0x00FF00u);
    }

    /* a picture in high resolution has none to show, and a frame buffer
     * with room for a picture alone gets none with borders */
    fresh("borders");
    wb(MODE, 2u);
    (void)frame_start(); /* begun before that */
    g_shown = 0u;
    g_wide = 640u;
    g_high = 400u;
    (void)frame_start();
    CHECK_EQ(g_shown, 1u);
    g_wide = 832u;
    g_high = 552u;
    fresh("borders");
    g_fb.bytes = 640u * 400u * 4u;
    (void)frame_start();
    g_shown = 0u;
    (void)frame_start();
    CHECK_EQ(g_shown, 0u);
    g_wide = 640u;
    g_high = 400u;
}

/*
 * An interrupt no chip answers with a vector ends with the E clock, which
 * is a tenth of the processor's (UM, 3.7): its acknowledge, ten periods
 * into the 44, takes until the first tenth that is ten or more away, and
 * the next access waits for a fourth period. By hand, from each place in
 * twenty; lines are 512 apart, which goes round all five.
 */
static void test_e_clock(void)
{
    static const uint8_t k_took[5] = {
        52u, /* from 0: 10 and 10 is 20; 30 more are 50, and 52 */
        56u, /* 4: 14 to 30, and 60                             */
        52u, /* 8: 18 to 30, and 60                             */
        60u, /* 12: 22 to 40, and 70: 72                        */
        56u, /* 16: 26 to 40, and 72                            */
    };
    uint32_t seen = 0u;

    fresh(NULL);
    wb(SYNC, 2u);
    (void)frame_start();
    m68k_set_line(c, 4u, false); /* the frame's */
    for (uint32_t i = 0u; i < 40u; i++) {
        const uint64_t line = s->video.line_at + 512u;
        uint64_t from;

        at(line);
        c->pc = ROM + LOOP;
        c->r[15] = 0x8000u;
        c->sr_sys = M68K_SR_S | (1u << M68K_SR_I_SHIFT);
        c->attn.why.irq = 1u;
        from = c->cycles;
        run_insns(1u);
        CHECK_EQ(c->pc, HANDLER + 16u * 26u);
        CHECK_EQ(c->cycles - from, k_took[from % 20u / 4u]);
        seen |= 1u << (from % 20u / 4u);
        c->sr_sys = M68K_SR_S | M68K_SR_I;
    }
    CHECK_EQ(seen, 0x1Fu);
}

/* One frame in so many, for a run nobody watches. */
static void test_show_every(void)
{
    g_io.show_every = 4u;
    fresh(NULL);
    for (uint32_t i = 0u; i < 9u; i++) {
        (void)frame_start();
    }
    CHECK_EQ64(s->video.frames, 9u);
    CHECK_EQ(g_shown, 3u);
    g_io.show_every = 0u;
}

/* ------------------------------------------------------------------ */
/* The keyboard                                                        */
/* ------------------------------------------------------------------ */

#define KBD 0xFFFC00u
#define KBD_DATA 0xFFFC02u
#define MIDI 0xFFFC04u
#define KBD_BYTE 10240u /* cycles: ten bits at 7812.5 baud, 1.28 ms */

/* What the keyboard says in `t` cycles, up to 64 bytes. */
static uint8_t g_said[64];

static uint32_t hear(uint64_t t)
{
    const uint64_t end = c->cycles + t;
    uint32_t n = 0u;

    memset(g_said, 0, sizeof(g_said));
    while (c->cycles < end) {
        at(c->cycles + 256u);
        while ((rb(KBD) & 1u) != 0u) {
            const uint8_t v = (uint8_t)rb(KBD_DATA);

            if (n < sizeof(g_said)) {
                g_said[n] = v;
            }
            n++;
        }
    }
    return n;
}

static void say(const uint8_t *v, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        while ((rb(KBD) & 2u) == 0u) {
            later(256u);
        }
        wb(KBD_DATA, v[i]);
    }
}

#define SAY(...)                                                               \
    do {                                                                       \
        const uint8_t v_[] = {__VA_ARGS__};                                    \
        say(v_, sizeof(v_));                                                   \
    } while (0)

/* All of what was heard, and nothing else. */
#define HEARD(ms, ...)                                                         \
    do {                                                                       \
        const uint8_t v_[] = {__VA_ARGS__};                                    \
        CHECK_EQ(hear(ST_MS(ms)), sizeof(v_));                                 \
        for (uint32_t i_ = 0u; i_ < sizeof(v_); i_++) {                        \
            CHECK_EQ(g_said[i_], v_[i_]);                                      \
        }                                                                      \
    } while (0)

static void keyboard(const char *options)
{
    fresh(options);
    wb(KBD, 3u);
    wb(KBD, 0x96u); /* by 64, 8 bits and one stop, receiver's interrupt */
}

static void test_acia(void)
{
    uint64_t t;

    fresh(NULL);
    CHECK_EQ(rb(KBD) & 1u, 0u);
    wb(KBD, 3u);
    wb(KBD, 0x16u);
    CHECK_EQ(rb(KBD), 0x02u); /* room for a byte, and none come */
    wb(KBD_DATA, 0x80u);
    CHECK_EQ(rb(KBD), 0x02u); /* it is on its way already */
    wb(KBD_DATA, 0x01u);
    CHECK_EQ(rb(KBD), 0x00u);
    t = c->cycles;
    at(t + KBD_BYTE - 1u);
    CHECK_EQ(rb(KBD), 0x00u);
    at(t + KBD_BYTE);
    CHECK_EQ(rb(KBD), 0x02u);
    /* The reset's answer, F1, within 300 ms of the command's end. */
    at(t + 2u * KBD_BYTE + ST_MS(300u));
    CHECK_EQ(rb(KBD), 0x03u);
    CHECK_EQ(rb(0xFFFA01u) & 0x10u, 0x10u); /* no interrupt was asked for */
    wb(KBD, 0x96u);
    CHECK_EQ(rb(KBD), 0x83u);
    CHECK_EQ(rb(0xFFFA01u) & 0x10u, 0u);
    CHECK_EQ(rb(KBD_DATA), 0xF1u);
    CHECK_EQ(rb(KBD), 0x02u);
    CHECK_EQ(rb(0xFFFA01u) & 0x10u, 0x10u);

    /* Two keys unread: the second is lost, and the status says so until
     * the data is read. */
    emu_input_post(&g_keys, 30u, 1u);
    (void)frame_start();
    later(2u * KBD_BYTE);
    emu_input_post(&g_keys, 48u, 1u);
    (void)frame_start();
    later(2u * KBD_BYTE);
    CHECK_EQ(rb(KBD), 0xA3u);
    CHECK_EQ(rb(KBD_DATA), 30u);
    CHECK_EQ(rb(KBD), 0x02u);

    /* The transmitter's interrupt, which is on with bits 6-5 at 01. */
    wb(KBD, 0x36u);
    CHECK_EQ(rb(KBD), 0x82u);
    CHECK_EQ(rb(0xFFFA01u) & 0x10u, 0u);
    wb(KBD, 0x76u);
    CHECK_EQ(rb(KBD), 0x02u);
    wb(KBD, 0x36u);
    wb(KBD_DATA, 0x08u);
    wb(KBD_DATA, 0x08u);
    CHECK_EQ(rb(KBD), 0x00u);
    CHECK_EQ(rb(0xFFFA01u) & 0x10u, 0x10u);
    wb(KBD, 3u); /* a master reset forgets both */
    wb(KBD, 0x16u);
    CHECK_EQ(rb(KBD), 0x02u);

    /* MIDI's is the other half of the address, and sixteen times slower
     * than its clock: 31250 baud, 320 us a byte. */
    wb(MIDI, 3u);
    wb(MIDI, 0x15u);
    CHECK_EQ(rb(MIDI), 0x02u);
    wb(MIDI + 2u, 0x90u);
    wb(MIDI + 2u, 0x40u);
    CHECK_EQ(rb(MIDI), 0x00u);
    CHECK_EQ(rb(KBD), 0x02u);
    later(2559u);
    CHECK_EQ(rb(MIDI), 0x00u);
    later(1u);
    CHECK_EQ(rb(MIDI), 0x02u);
    wb(MIDI, 0x35u); /* either of the two pulls the one line */
    CHECK_EQ(rb(0xFFFA01u) & 0x10u, 0u);
}

/* An interrupt a byte: channel 6 of the MFP, on the line's fall. */
static void test_keyboard_interrupt(void)
{
    keyboard(NULL);
    wb(0xFFFA09u, 0x40u);
    wb(0xFFFA15u, 0x40u);
    wb(0xFFFA17u, 0x48u);
    emu_input_post(&g_keys, 57u, 1u);
    (void)frame_start();
    m68k_set_line(c, 4u, false);
    CHECK_EQ(vector_taken(5u), 0u);
    later(KBD_BYTE);
    CHECK_EQ(vector_taken(5u), 0x46u);
    CHECK_EQ(rb(KBD_DATA), 0x39u);
}

/*
 * The processor is stopped at the times that matter and no others
 * (st_events), so each has to be one of them. A machine asked at every
 * cycle what has happened is the reference: the MFP's interrupts, each
 * with its cycle and its vector, are the same from one asked only at its
 * deadlines. Timer B counting lines by either end and measuring a pulse,
 * with input 3's own edge and without, in frames that are drawn and that
 * are not, with level 2 let in and masked; timer A on its own clock beside
 * it, and a key pressed that the machine finds at a frame's start.
 */
#define SEEN_MAX 4096u
typedef struct {
    uint32_t n;
    uint32_t at[SEEN_MAX];
    uint8_t vector[SEEN_MAX];
} seen_t;

/* The writes that open the borders: the right one of every line, and the
 * upper and the lower. The nth's cycle in the frame, and the rate it sets. */
static uint32_t opening(uint32_t n, uint8_t *sync)
{
    static const uint16_t k_at[4] = {372u, 380u, 488u, 504u};
    const uint32_t line = n / 4u;
    const bool twice = line % 313u == 33u || line % 313u == 262u;

    *sync = ((n & 1u) == 0u && ((n & 2u) == 0u || twice)) ? 0u : 2u;
    return 512u * line + k_at[n & 3u];
}

static void look_out(uint32_t how, bool every_cycle, seen_t *out)
{
    uint64_t start;
    uint64_t frame;
    uint32_t opened = 0u;
    uint8_t sync = 2u;

    out->n = 0u;
    g_io.show_every = ((how & 1u) != 0u) ? 1000u : 0u;
    keyboard(NULL);
    g_io.show_every = 0u;
    wb(0xFF820Au, 2u);
    frame = frame_start(); /* the one frame in a thousand is over */
    wb(0xFFFA03u, ((how & 2u) != 0u) ? 0x08u : 0u); /* line 3: which edge */
    /* timer B: 1, 3, 5 or 7 lines, or 800 clocks of pulse */
    wb(0xFFFA21u, ((how & 64u) != 0u) ? 200u : 1u + ((how >> 2) & 3u) * 2u);
    wb(0xFFFA1Fu, 200u);
    wb(0xFFFA19u, 3u); /* timer A: 3,200 clocks, 1.3 ms */
    wb(0xFFFA07u, 0x21u);
    wb(0xFFFA13u, 0x21u);
    wb(0xFFFA09u, ((how & 32u) != 0u) ? 0x48u : 0x40u); /* the keyboard's */
    wb(0xFFFA15u, ((how & 32u) != 0u) ? 0x48u : 0x40u); /* and input 3's */
    wb(0xFFFA17u, 0x40u);
    c->sr_sys = M68K_SR_S | (((how & 16u) != 0u) ? 1u : 5u) << M68K_SR_I_SHIFT;
    wb(0xFFFA1Bu, ((how & 64u) != 0u) ? 9u : 8u); /* a pulse, by 4 */
    start = c->cycles;
    emu_input_post(&g_keys, 57u, 1u);
    while (c->cycles - start < 2u * PAL_FRAME) {
        /* first what the registers' own writes have raised */
        while (s->mfp.irq_on && out->n < SEEN_MAX) {
            const uint32_t v = mc68901_iack(&s->mfp);

            if (v == 0x46u) {
                (void)rb(KBD_DATA);
            }
            out->at[out->n] = (uint32_t)(c->cycles - start);
            out->vector[out->n++] = (uint8_t)v;
        }
        if ((how & 128u) != 0u) {
            const uint64_t next = frame + opening(opened, &sync);

            if (every_cycle ? c->cycles + 1u == next : c->deadline >= next) {
                c->cycles = next;
                st_events(s);
                wb(0xFF820Au, sync);
                opened++;
                continue;
            }
        }
        c->cycles = every_cycle ? c->cycles + 1u : c->deadline;
        st_events(s);
    }
}

static void test_deadlines(void)
{
    static seen_t want;
    static seen_t got;
    uint32_t vectors = 0u;

    for (uint32_t how = 0u; how < 256u; how++) {
        if ((how & 64u) != 0u && (how & 12u) != 0u) {
            continue; /* a pulse, measured from one count */
        }
        look_out(how, true, &want);
        look_out(how, false, &got);
        CHECK(want.n > 20u && want.n < SEEN_MAX);
        CHECK_EQ(got.n, want.n);
        for (uint32_t i = 0u; i < want.n && i < got.n; i++) {
            vectors |= 1u << (want.vector[i] & 15u);
            if (got.at[i] != want.at[i] || got.vector[i] != want.vector[i]) {
                printf("  how %02x: interrupt %u is %02x at %u, for %02x at"
                       " %u\n",
                       (unsigned)how, (unsigned)i, got.vector[i],
                       (unsigned)got.at[i], want.vector[i],
                       (unsigned)want.at[i]);
                CHECK(false);
                break;
            }
        }
    }
    CHECK_EQ(vectors, 0x2148u); /* timers A and B, the keyboard and input 3 */
}

/*
 * When the video next matters, asked anywhere in a frame after a few writes
 * of the rate, against the machine taken there one event at a time: the end
 * of a line that is drawn, of any line with level 2 let in, timer B's count
 * down to nothing, and the frame's end. It is that time and no later; at 60
 * Hz a frame's end may be told early, since a line decides at its start
 * whether it can be the last of 263.
 */
static void test_due(void)
{
    static const uint16_t k_line[] = {0u,   31u,  32u,  33u,  34u,  61u,  62u,
                                      63u,  64u,  120u, 232u, 233u, 234u, 235u,
                                      259u, 260u, 261u, 262u, 263u, 264u, 308u,
                                      309u, 310u, 311u, 312u};
    static const uint16_t k_near[] = {0u,   4u,   52u,  56u,  160u, 212u, 220u,
                                      368u, 372u, 456u, 460u, 496u, 500u, 504u};
    uint32_t rand = 777u;
    uint32_t seen[4] = {0u, 0u, 0u, 0u};
    uint32_t wrong = 0u;

    for (uint32_t n = 0u; n < 8000u && wrong < 4u; n++) {
        uint64_t due;
        uint64_t when;
        uint64_t frames;
        uint32_t line;
        uint32_t what = 0u;
        uint32_t writes;
        uint32_t asked;
        bool may_end;
        const bool drawn = n >= 4000u;
        const bool low = draw(&rand, 3u) == 0u;
        const uint8_t count =
            (uint8_t)(1u + draw(&rand, (draw(&rand, 4u) == 0u) ? 220u : 4u));

        if (n % 4000u == 0u) {
            g_io.show_every = drawn ? 0u : 1u << 20;
            fresh(NULL);
            g_io.show_every = 0u;
            (void)frame_start();
        }
        wb(SYNC, 2u);
        wb(MODE, 0u);
        wb(0xFFFA1Bu, 0u);
        wb(0xFFFA03u, 8u * draw(&rand, 2u));
        wb(0xFFFA07u, 1u); /* timer B alone */
        wb(0xFFFA13u, 1u);
        c->sr_sys = M68K_SR_S | (low ? 1u : 5u) << M68K_SR_I_SHIFT;
        when = frame_start() + 512u * k_line[draw(&rand, 25u)];
        at(when);
        for (writes = draw(&rand, 5u); writes != 0u; writes--) {
            const uint32_t place =
                k_near[draw(&rand, 14u)] + 4u * draw(&rand, 3u);

            when = c->cycles + 4u;
            when += (place + 512u - (when - s->video.line_at) % 512u) % 512u;
            at(when);
            if (draw(&rand, 4u) == 0u) {
                wb(MODE, 2u * draw(&rand, 2u));
            } else {
                wb(SYNC, 2u * draw(&rand, 2u));
            }
        }
        wb(0xFFFA21u, count);
        wb(0xFFFA1Bu, 8u);
        wb(0xFFFA0Bu, 0xFEu); /* nothing pending yet */
        frames = s->video.frames;
        due = st_video_due(s);
        may_end = s->video.sync == 0u && s->video.mode == 0u &&
                  (s->video.line >= 262u || !s->video.sixty);
        asked = (uint32_t)(c->cycles - s->video.line_at);
        while (what == 0u) {
            const bool on =
                s->video.de_on != 0xFFFFu && s->video.de_off == 0xFFFFu;

            line = s->video.line;
            when = s->at[ST_EV_VIDEO];
            c->cycles = when;
            st_events(s);
            if ((rb(0xFFFA0Bu) & 1u) != 0u) {
                what = 1u;
            } else if (drawn && on &&
                       (s->video.line != line || s->video.de_off != 0xFFFFu)) {
                what = 2u;
            } else if (s->video.frames != frames) {
                what = 4u;
            } else if (low && s->video.line != line) {
                what = 3u;
            }
        }
        seen[what - 1u]++;
        if (due > when || (due < when && !may_end)) {
            printf("  due %u: %d of %u (%u), line %u:%u sync %u mode %u\n",
                   (unsigned)n, (int)(int64_t)(due - when), (unsigned)what,
                   (unsigned)count, (unsigned)line, (unsigned)asked,
                   s->video.sync, s->video.mode);
            wrong++;
        }
    }
    CHECK_EQ(wrong, 0u);
    for (uint32_t i = 0u; i < 4u; i++) {
        CHECK(seen[i] > 200u);
    }
}

/* Codes are positions: what a PC has under one, where they differ. */
static void test_keys(void)
{
    static const struct {
        uint16_t ev;
        uint8_t st;
    } k[] = {
        {1u, 0x01u},   {2u, 0x02u},   {14u, 0x0Eu},  {15u, 0x0Fu},
        {28u, 0x1Cu},  {29u, 0x1Du},  {42u, 0x2Au},  {44u, 0x2Cu},
        {54u, 0x36u},  {56u, 0x38u},  {57u, 0x39u},  {58u, 0x3Au},
        {59u, 0x3Bu},  {68u, 0x44u},  {55u, 0x66u},  {74u, 0x4Au},
        {78u, 0x4Eu},  {71u, 0x67u},  {82u, 0x70u},  {83u, 0x71u},
        {96u, 0x72u},  {98u, 0x65u},  {102u, 0x47u}, {103u, 0x48u},
        {105u, 0x4Bu}, {106u, 0x4Du}, {108u, 0x50u}, {110u, 0x52u},
        {111u, 0x53u}, {87u, 0x62u},  {88u, 0x61u},  {86u, 0x60u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        keyboard(NULL);
        emu_input_post(&g_keys, k[i].ev, 1u);
        emu_input_post(&g_keys, k[i].ev, 0u);
        HEARD(40u, k[i].st, (uint8_t)(k[i].st | 0x80u));
    }
    keyboard(NULL);
    emu_input_post(&g_keys, 113u, 1u); /* a volume key: nothing here is */
    CHECK_EQ(hear(ST_MS(40u)), 0u);
}

static void move(uint32_t x, uint32_t y)
{
    emu_input_motion(&g_mouse, x, y);
    (void)frame_start();
}

static void test_mouse(void)
{
    keyboard(NULL);
    wb(0xFF8260u, 1u); /* a pixel of the window across is one of these */
    move(100u, 100u); /* where it is to begin with is not a movement */
    CHECK_EQ(hear(ST_MS(20u)), 0u);
    move(105u, 100u);
    HEARD(20u, 0xF8u, 5u, 0u);
    move(105u, 110u); /* down is positive; two of its lines are one here */
    HEARD(20u, 0xF8u, 0u, 5u);
    move(95u, 90u);
    HEARD(20u, 0xF8u, 0xF6u, 0xF6u);
    move(395u, 90u); /* 300 is more than a byte says */
    HEARD(40u, 0xF8u, 127u, 0u, 0xF8u, 127u, 0u, 0xF8u, 46u, 0u);

    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 1u);
    HEARD(40u, 0xFAu, 0u, 0u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 1u);
    HEARD(40u, 0xFBu, 0u, 0u);
    move(394u, 90u);
    HEARD(20u, 0xFBu, 0xFFu, 0u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 0u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 0u);
    HEARD(40u, 0xF9u, 0u, 0u, 0xF8u, 0u, 0u);

    SAY(0x0Fu); /* Y=0 at the bottom */
    later(ST_MS(5u));
    move(394u, 100u);
    HEARD(20u, 0xF8u, 0u, 0xFBu);
    SAY(0x10u);
    SAY(0x0Bu, 4u, 3u); /* thresholds: X 4, Y 3 */
    later(ST_MS(5u));
    move(397u, 104u);
    CHECK_EQ(hear(ST_MS(20u)), 0u);
    move(398u, 104u);
    HEARD(20u, 0xF8u, 4u, 2u); /* either reached sends both */
    move(398u, 108u);
    CHECK_EQ(hear(ST_MS(20u)), 0u);
    move(398u, 110u);
    HEARD(20u, 0xF8u, 0u, 3u);
    SAY(0x12u);
    later(ST_MS(5u));
    move(300u, 200u);
    CHECK_EQ(hear(ST_MS(40u)), 0u);
    /* and its buttons are the joysticks' triggers, whose wires they are */
    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 1u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 1u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 0u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 0u);
    HEARD(80u, 0xFEu, 0x80u, 0xFFu, 0x80u, 0xFEu, 0x00u, 0xFFu, 0x00u);
    SAY(0x08u);
    later(ST_MS(5u));
    move(300u, 210u); /* and what it did meanwhile is gone */
    HEARD(20u, 0xF8u, 0u, 5u);

    /* In low resolution a pixel is two of the window's each way. */
    keyboard(NULL);
    move(100u, 100u);
    move(110u, 110u);
    HEARD(20u, 0xF8u, 5u, 5u);
    move(111u, 110u); /* half of one, and the other half */
    CHECK_EQ(hear(ST_MS(20u)), 0u);
    move(112u, 110u);
    HEARD(20u, 0xF8u, 1u, 0u);
    /* A pointer with no edges goes round: it is how far that counts. */
    keyboard(NULL);
    move(0u, 2u);
    move(0u - 4u, 0u - 2u);
    HEARD(20u, 0xF8u, 0xFEu, 0xFEu);
    /* and in high, one */
    keyboard(NULL);
    wb(0xFF8260u, 2u);
    move(100u, 100u);
    move(110u, 110u);
    HEARD(20u, 0xF8u, 10u, 10u);
}

static void test_mouse_absolute(void)
{
    keyboard(NULL);
    wb(0xFF8260u, 2u);
    move(10u, 10u);
    SAY(0x09u, 0x01u, 0x2Cu, 0x00u, 0xC8u); /* to 300, 200 */
    SAY(0x0Eu, 0x00u, 0x00u, 0x64u, 0x00u, 0x32u); /* at 100, 50 */
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 0u, 0u, 100u, 0u, 50u);
    move(20u, 5u);
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 0u, 0u, 110u, 0u, 45u);
    move(320u, 5u); /* to the edge and no further */
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 0u, 0x01u, 0x2Cu, 0u, 45u);
    move(0u, 400u);
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 0u, 0u, 0u, 0u, 200u);
    SAY(0x0Cu, 2u, 5u); /* so many counts to one of its own */
    later(ST_MS(5u));
    move(11u, 388u);
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 0u, 0u, 5u, 0u, 198u);
    move(12u, 385u); /* the counts left over were kept */
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 0u, 0u, 6u, 0u, 197u);

    /* Buttons since the last question: right down 1, up 2; left 4, 8. */
    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 1u);
    (void)frame_start();
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 4u, 0u, 6u, 0u, 197u);
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 0u, 0u, 6u, 0u, 197u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 0u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 1u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 0u);
    (void)frame_start();
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 11u, 0u, 6u, 0u, 197u);
    /* or without being asked: 1 at a press, 2 at a release */
    SAY(0x07u, 1u);
    later(ST_MS(5u));
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 1u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 0u);
    HEARD(40u, 0xF7u, 1u, 0u, 6u, 0u, 197u);
    SAY(0x0Du);
    HEARD(40u, 0xF7u, 2u, 0u, 6u, 0u, 197u);
    SAY(0x07u, 2u);
    later(ST_MS(5u));
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 1u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 0u);
    HEARD(40u, 0xF7u, 3u, 0u, 6u, 0u, 197u);

    SAY(0x0Au, 3u, 2u); /* as cursor keys, one for so many */
    later(ST_MS(5u));
    move(18u, 382u);
    HEARD(40u, 0x4Du, 0xCDu, 0x4Du, 0xCDu, 0x48u, 0xC8u);
    move(15u, 385u);
    HEARD(40u, 0x4Bu, 0xCBu, 0x50u, 0xD0u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 1u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT, 0u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 1u);
    emu_input_post(&g_mouse, EMU_INPUT_BTN_RIGHT, 0u);
    HEARD(40u, 0x74u, 0xF4u, 0x75u, 0xF5u);
}

static void test_joystick(void)
{
    /* While the mouse is on, the trigger is its right button. */
    keyboard("joystick");
    emu_input_post(&g_keys, 103u, 1u);
    HEARD(40u, 0xFFu, 0x01u);
    emu_input_post(&g_keys, 97u, 1u);
    HEARD(40u, 0xF9u, 0u, 0u);
    emu_input_post(&g_keys, 97u, 1u); /* a key repeating */
    CHECK_EQ(hear(ST_MS(40u)), 0u);
    emu_input_post(&g_keys, 108u, 1u);
    HEARD(40u, 0xFFu, 0x03u);
    emu_input_post(&g_keys, 97u, 0u);
    HEARD(40u, 0xF8u, 0u, 0u);
    SAY(0x15u);
    later(ST_MS(5u));
    emu_input_post(&g_keys, 97u, 1u); /* a button, whatever the joystick does */
    HEARD(40u, 0xF9u, 0u, 0u);

    keyboard("joystick");
    SAY(0x12u);
    later(ST_MS(5u));
    emu_input_post(&g_keys, 103u, 1u);
    HEARD(40u, 0xFFu, 0x01u);
    emu_input_post(&g_keys, 97u, 1u);
    HEARD(40u, 0xFFu, 0x81u);
    emu_input_post(&g_keys, 97u, 1u); /* a key repeating */
    CHECK_EQ(hear(ST_MS(40u)), 0u);
    emu_input_post(&g_keys, 103u, 0u);
    emu_input_post(&g_keys, 108u, 1u);
    emu_input_post(&g_keys, 105u, 1u);
    emu_input_post(&g_keys, 97u, 0u);
    emu_input_post(&g_keys, 105u, 0u);
    emu_input_post(&g_keys, 106u, 1u);
    HEARD(80u, 0xFFu, 0x80u, 0xFFu, 0x82u, 0xFFu, 0x86u, 0xFFu, 0x06u, 0xFFu,
          0x02u, 0xFFu, 0x0Au);
    SAY(0x16u); /* asked for both */
    HEARD(40u, 0xFDu, 0x00u, 0x0Au);
    SAY(0x15u); /* and only when asked */
    later(ST_MS(5u));
    emu_input_post(&g_keys, 106u, 0u);
    CHECK_EQ(hear(ST_MS(40u)), 0u);
    SAY(0x16u);
    HEARD(40u, 0xFDu, 0x00u, 0x02u);
    emu_input_post(&g_keys, 30u, 1u); /* another key is a key */
    HEARD(40u, 0x1Eu);

    /* Monitoring: every so many hundredths, the buttons, then the sticks. */
    emu_input_post(&g_keys, 97u, 1u);
    (void)frame_start();
    SAY(0x17u, 5u);
    later(2u * KBD_BYTE + 256u);
    HEARD(149u, 0x01u, 0x02u, 0x01u, 0x02u, 0x01u, 0x02u);
    SAY(0x14u);
    (void)hear(ST_MS(60u));
    CHECK_EQ(hear(ST_MS(100u)), 0u);
}

static void test_ikbd_commands(void)
{
    static const struct {
        uint8_t say[8];
        uint8_t n;
        uint8_t back[8];
    } k_status[] = {
        /* A report is the command that would set what is, from a header */
        {{0x07u, 0x04u, 0x87u}, 3u, {0xF6u, 0x07u, 0x04u}},
        {{0x88u}, 1u, {0xF6u, 0x08u}},
        {{0x09u, 1u, 2u, 3u, 4u, 0x89u}, 6u, {0xF6u, 0x09u, 1u, 2u, 3u, 4u}},
        {{0x0Au, 7u, 8u, 0x8Au}, 4u, {0xF6u, 0x0Au, 7u, 8u}},
        {{0x0Bu, 7u, 8u, 0x8Bu}, 4u, {0xF6u, 0x0Bu, 7u, 8u}},
        {{0x0Cu, 7u, 8u, 0x8Cu}, 4u, {0xF6u, 0x0Cu, 7u, 8u}},
        {{0x0Fu, 0x8Fu}, 2u, {0xF6u, 0x0Fu}},
        {{0x90u}, 1u, {0xF6u, 0x10u}},
        {{0x92u}, 1u, {0xF6u, 0x00u}},
        {{0x12u, 0x92u}, 2u, {0xF6u, 0x12u}},
        {{0x94u}, 1u, {0xF6u, 0x14u}},
        {{0x15u, 0x95u}, 2u, {0xF6u, 0x15u}},
        {{0x9Au}, 1u, {0xF6u, 0x00u}},
        {{0x1Au, 0x9Au}, 2u, {0xF6u, 0x1Au}},
    };

    for (uint32_t i = 0u; i < sizeof(k_status) / sizeof(k_status[0]); i++) {
        keyboard(NULL);
        say(k_status[i].say, k_status[i].n);
        CHECK_EQ(hear(ST_MS(40u)), 8u);
        for (uint32_t b = 0u; b < 8u; b++) {
            CHECK_EQ(g_said[b], k_status[i].back[b]);
        }
    }

    /* A reset puts all of it back, and answers. */
    keyboard(NULL);
    SAY(0x0Fu);
    SAY(0x0Bu, 9u, 9u);
    SAY(0x12u);
    SAY(0x80u, 0x01u);
    HEARD(300u, 0xF1u);
    SAY(0x8Bu);
    HEARD(40u, 0xF6u, 0x0Bu, 1u, 1u, 0u, 0u, 0u, 0u);
    SAY(0x8Fu);
    HEARD(40u, 0xF6u, 0x10u, 0u, 0u, 0u, 0u, 0u, 0u);
    SAY(0x92u);
    HEARD(40u, 0xF6u, 0x00u, 0u, 0u, 0u, 0u, 0u, 0u);
    SAY(0x80u, 0x02u); /* not a reset without its second byte */
    CHECK_EQ(hear(ST_MS(300u)), 0u);

    /* Paused, it keeps what it has until any other command. */
    SAY(0x13u);
    later(ST_MS(5u));
    emu_input_post(&g_keys, 30u, 1u);
    emu_input_post(&g_keys, 30u, 0u);
    CHECK_EQ(hear(ST_MS(40u)), 0u);
    SAY(0x11u);
    HEARD(40u, 0x1Eu, 0x9Eu);

    /* A program for its memory is taken and not run; what follows it is
     * a command again. */
    SAY(0x20u, 0x00u, 0xB0u, 3u, 0x16u, 0x16u, 0x16u, 0x88u);
    HEARD(40u, 0xF6u, 0x08u, 0u, 0u, 0u, 0u, 0u, 0u);
}

static void test_clock(void)
{
    keyboard(NULL); /* the platform has no date: it has none */
    SAY(0x1Cu);
    HEARD(40u, 0xFCu, 0u, 0u, 0u, 0u, 0u, 0u);
    SAY(0x1Bu, 0x99u, 0x12u, 0x31u, 0x23u, 0x59u, 0x58u);
    later(ST_HZ * 3u + ST_HZ / 2u);
    SAY(0x1Cu);
    HEARD(40u, 0xFCu, 0x00u, 0x01u, 0x01u, 0x00u, 0x00u, 0x01u);
    SAY(0x1Bu, 0x04u, 0x02u, 0x28u, 0x23u, 0x59u, 0x59u); /* a leap year's */
    later(ST_HZ * 2u + ST_HZ / 2u);
    SAY(0x1Cu);
    HEARD(40u, 0xFCu, 0x04u, 0x02u, 0x29u, 0x00u, 0x00u, 0x01u);
    /* a digit that is not decimal leaves the one that was there */
    SAY(0x1Bu, 0xFFu, 0xFFu, 0xF7u, 0x1Fu, 0xF5u, 0x30u);
    SAY(0x1Cu);
    HEARD(40u, 0xFCu, 0x04u, 0x02u, 0x27u, 0x10u, 0x05u, 0x30u);

    g_io.wall_time = 951782399u; /* 28 February 2000, 23:59:59 */
    keyboard(NULL);
    later(ST_HZ + 1000u);
    SAY(0x1Cu);
    HEARD(40u, 0xFCu, 0x00u, 0x02u, 0x29u, 0x00u, 0x00u, 0x00u);
    g_io.wall_time = 0u;
}

/* ------------------------------------------------------------------ */
/* The disk                                                            */
/* ------------------------------------------------------------------ */

#define FDC 0xFF8604u
#define DMA 0xFF8606u
#define TURN (ST_HZ / 5u)

static uint8_t disk_byte(uint32_t i)
{
    return (uint8_t)(i * 31u + (i >> 9) * 7u + (i >> 5));
}

/* A drive with a disk of 9 sectors, 2 sides and 80 tracks in it, side 0
 * selected, the head somewhere over it. */
static void drive(bool read_only)
{
    for (uint32_t d = 0u; d < 2u; d++) {
        for (uint32_t i = 0u; i < sizeof(g_disk[0]); i++) {
            g_disk[d][i] = (uint8_t)(disk_byte(i) ^ (d != 0u ? 0xFFu : 0u));
        }
        g_disk[d][0x18] = 9u;
        g_disk[d][0x19] = 0u;
        g_disk[d][0x1A] = 2u;
        g_disk[d][0x1B] = 0u;
        g_io.floppy[d].data = g_disk[d];
        g_io.floppy[d].size = sizeof(g_disk[d]);
        g_io.floppy[d].read_only = read_only;
    }
    fresh(NULL);
    wb(0xFF8001u, 5u);
    wb(0xFF8800u, 7u);
    wb(0xFF8802u, 0xC0u);
    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x05u); /* drive A, side 0: active low, both */
}

static uint32_t reg(uint32_t n)
{
    wr(DMA, 2u, 0x80u | (n << 1));
    return rd(FDC, 2u);
}

static void set(uint32_t n, uint32_t v)
{
    wr(DMA, 2u, 0x80u | (n << 1));
    wr(FDC, 2u, v);
}

static bool done(void)
{
    return (rb(0xFFFA01u) & 0x20u) == 0u;
}

/* A command, to its interrupt: how long it took. */
static uint64_t command(uint32_t v)
{
    const uint64_t t = c->cycles;

    set(0u, v);
    CHECK_EQ(done(), false);
    while (!done() && c->cycles < t + 100u * (uint64_t)TURN) {
        later(1000u);
    }
    CHECK_EQ(done(), true);
    return c->cycles - t;
}

static void dma(uint32_t addr, uint32_t sectors, bool write)
{
    const uint32_t mode = write ? 0x190u : 0x90u;

    wb(0xFF860Du, addr & 0xFFu);
    wb(0xFF860Bu, (addr >> 8) & 0xFFu);
    wb(0xFF8609u, addr >> 16);
    wr(DMA, 2u, mode ^ 0x100u); /* its direction changed is its reset */
    wr(DMA, 2u, mode);
    wr(FDC, 2u, sectors);
}

/* With the direction bit as the DMA has it, which every access carries. */
static uint64_t command_dma(uint32_t v, bool write)
{
    const uint64_t t = c->cycles;

    wr(DMA, 2u, write ? 0x180u : 0x80u);
    wr(FDC, 2u, v);
    CHECK_EQ(done(), false);
    while (!done() && c->cycles < t + 100u * (uint64_t)TURN) {
        later(1000u);
    }
    CHECK_EQ(done(), true);
    return c->cycles - t;
}

static uint32_t dma_address(void)
{
    return (rb(0xFF8609u) << 16) | (rb(0xFF860Bu) << 8) | rb(0xFF860Du);
}

static uint32_t sector_wrong(uint32_t mem, uint32_t track, uint32_t side,
                             uint32_t sector)
{
    const uint32_t from = ((track * 2u + side) * 9u + sector - 1u) * 512u;
    uint32_t wrong = 0u;

    for (uint32_t i = 0u; i < 512u; i++) {
        wrong += g_ram[mem + i] != g_disk[0][from + i];
    }
    return wrong;
}

static void test_fdc_registers(void)
{
    drive(false);
    set(1u, 0x12u);
    set(2u, 0x34u);
    set(3u, 0x56u);
    CHECK_EQ(reg(1u) & 0xFFu, 0x12u);
    CHECK_EQ(reg(2u) & 0xFFu, 0x34u);
    CHECK_EQ(reg(3u) & 0xFFu, 0x56u);
    wb(0xFF8609u, 0xFFu); /* 22 bits, and even */
    wb(0xFF860Bu, 0x5Au);
    wb(0xFF860Du, 0xFFu);
    CHECK_EQ(dma_address(), 0x3F5AFEu);
    /* the count, and the DMA status: no error, and whether it is zero */
    dma(0x8000u, 3u, false);
    CHECK_EQ(rd(DMA, 2u) & 3u, 3u);
    wr(FDC, 2u, 0u);
    CHECK_EQ(rd(DMA, 2u) & 3u, 1u);
    wr(DMA, 2u, 0x88u); /* the hard disk's, which is not there */
    CHECK_EQ(rd(FDC, 2u) & 0xFFu, 0xFFu);
}

static void test_seek(void)
{
    uint64_t t;

    drive(false);
    s->fdc.drive[0].head = 10u;
    /* The motor starts, six turns go by, and ten steps of 3 ms. */
    t = command(0x03u);
    CHECK(t >= 6u * (uint64_t)TURN + ST_MS(30u));
    CHECK(t <= 6u * (uint64_t)TURN + ST_MS(31u));
    /* turning, up to speed, at track 0, and an index pulse somewhere */
    CHECK_EQ(reg(0u) & 0xFDu, 0xA4u);
    CHECK_EQ(done(), false); /* reading the status takes the interrupt */
    CHECK_EQ(reg(1u) & 0xFFu, 0u);

    set(3u, 40u);
    t = command(0x13u); /* already turning */
    CHECK(t >= ST_MS(120u) && t <= ST_MS(121u));
    CHECK_EQ(s->fdc.drive[0].head, 40u);
    CHECK_EQ(reg(0u) & 0xFDu, 0xA0u);
    CHECK_EQ(reg(1u) & 0xFFu, 40u);
    set(3u, 30u);
    t = command(0x10u); /* at 6 ms */
    CHECK(t >= ST_MS(60u) && t <= ST_MS(61u));
    CHECK_EQ(s->fdc.drive[0].head, 30u);
    set(3u, 35u);
    t = command(0x12u); /* 2 ms: the 1772's own */
    CHECK(t >= ST_MS(10u) && t <= ST_MS(11u));
    set(3u, 30u);
    t = command(0x11u); /* 12 */
    CHECK(t >= ST_MS(60u) && t <= ST_MS(61u));

    (void)command(0x53u); /* step in, and tell the register */
    CHECK_EQ(s->fdc.drive[0].head, 31u);
    CHECK_EQ(reg(1u) & 0xFFu, 31u);
    (void)command(0x43u); /* in, and do not */
    CHECK_EQ(s->fdc.drive[0].head, 32u);
    CHECK_EQ(reg(1u) & 0xFFu, 31u);
    (void)command(0x33u); /* as before */
    CHECK_EQ(s->fdc.drive[0].head, 33u);
    CHECK_EQ(reg(1u) & 0xFFu, 32u);
    (void)command(0x73u); /* out */
    CHECK_EQ(s->fdc.drive[0].head, 32u);
    CHECK_EQ(reg(1u) & 0xFFu, 31u);
    (void)command(0x23u);
    CHECK_EQ(s->fdc.drive[0].head, 31u);
    CHECK_EQ(reg(1u) & 0xFFu, 31u);
    CHECK_EQ(reg(0u) & 0x10u, 0u);

    /* Verified: the ID says 31 and so does the register; and then not. */
    t = command(0x17u);
    CHECK_EQ(reg(0u) & 0x10u, 0u);
    set(1u, 50u);
    set(3u, 50u);
    t = command(0x17u);
    CHECK(t >= 5u * (uint64_t)TURN); /* five turns of looking */
    CHECK_EQ(reg(0u) & 0x10u, 0x10u);

    /* The motor stops ten turns after the last command. */
    later(9u * (uint64_t)TURN);
    CHECK_EQ(reg(0u) & 0x80u, 0x80u);
    later(2u * (uint64_t)TURN);
    CHECK_EQ(reg(0u) & 0x80u, 0u);
    /* and a command that says it need not wait does not */
    t = command(0x0Bu);
    CHECK(t < 2u * (uint64_t)TURN);

    /* Nothing selected: a Restore gives up, no track 0 and no index. */
    wb(0xFF8802u, 0x07u);
    t = command(0x03u);
    CHECK(t >= ST_MS(255u * 3u));
    CHECK_EQ(reg(0u) & 0xDFu, 0x80u);
}

static void test_read_sectors(void)
{
    uint64_t t;

    drive(false);
    (void)command(0x03u);
    memset(&g_ram[0x10000u], 0, 0x3000u);
    dma(0x10000u, 1u, false);
    set(2u, 4u);
    t = command_dma(0x80u, false);
    CHECK(t <= TURN + TURN / 9u); /* it comes round once a turn */
    CHECK_EQ(reg(0u) & 0x7Fu, 0u);
    CHECK_EQ(sector_wrong(0x10000u, 0u, 0u, 4u), 0u);
    CHECK_EQ(g_ram[0x10200u], 0u);
    CHECK_EQ(dma_address(), 0x10200u);
    CHECK_EQ(rd(DMA, 2u) & 3u, 1u);

    /* the other side, another track */
    wb(0xFF8802u, 0x04u);
    set(3u, 42u);
    (void)command(0x13u);
    dma(0x10000u, 1u, false);
    set(2u, 9u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(sector_wrong(0x10000u, 42u, 1u, 9u), 0u);

    /* the second drive, whose disk is another */
    wb(0xFF8802u, 0x03u);
    (void)command(0x03u);
    dma(0x10000u, 1u, false);
    set(2u, 9u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(g_ram[0x10003u], g_disk[1][8u * 512u + 3u]);

    /* All of a track in a turn; it looks for a tenth until it gives up. */
    wb(0xFF8802u, 0x05u);
    set(3u, 7u);
    set(1u, 42u);
    (void)command(0x13u);
    dma(0x10000u, 9u, false);
    set(2u, 1u);
    t = command_dma(0x90u, false);
    CHECK(t >= 6u * (uint64_t)TURN && t <= 7u * (uint64_t)TURN + TURN / 9u);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
    for (uint32_t i = 1u; i <= 9u; i++) {
        CHECK_EQ(sector_wrong(0x10000u + 512u * (i - 1u), 7u, 0u, i), 0u);
    }
    CHECK_EQ(g_ram[0x11200u], 0u);
    CHECK_EQ(dma_address(), 0x11200u);

    /* Fewer asked of the DMA than come: the rest is lost, and says so. */
    memset(&g_ram[0x10000u], 0, 0x3000u);
    dma(0x10000u, 1u, false);
    set(2u, 8u);
    (void)command_dma(0x90u, false);
    CHECK_EQ(reg(0u) & 0x04u, 0x04u);
    CHECK_EQ(sector_wrong(0x10000u, 7u, 0u, 8u), 0u);
    CHECK_EQ(g_ram[0x10200u], 0u);

    /* Sectors that are not there, and a track that is not this one. */
    static const uint8_t k_none[] = {0u, 10u, 255u};
    for (uint32_t i = 0u; i < sizeof(k_none); i++) {
        dma(0x10000u, 1u, false);
        set(2u, k_none[i]);
        t = command_dma(0x80u, false);
        CHECK(t >= 5u * (uint64_t)TURN && t <= 5u * (uint64_t)TURN + ST_MS(1u));
        CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
        CHECK_EQ(dma_address(), 0x10000u);
    }
    dma(0x10000u, 1u, false);
    set(2u, 1u);
    set(1u, 8u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);

    /* memory that is not there is not written, and the DMA goes on */
    set(1u, 7u);
    dma(0x0FFF00u, 1u, false);
    (void)command_dma(0x80u, false);
    CHECK_EQ(g_ram[0x0FFFFFu], g_disk[0][7u * 18u * 512u + 255u]);
    CHECK_EQ(g_ram[0x100000u], 0u);
    CHECK_EQ(dma_address(), 0x100100u);
}

/*
 * A sector read over the program that is running, which is the same bytes: a
 * word that the processor had fetched by then is held, and by when that is
 * depends on how long ago it was. Each sixteen bytes are a loop, and the one
 * that runs is where the disk's next sixteen go, stepped an instruction a time.
 */
static void test_read_over_next(void)
{
    enum { AT = 0x10000 };
    uint32_t both = 0u;
    uint32_t one = 0u;
    uint32_t none = 0u;
    uint32_t apart = 0u;

    drive(false);
    (void)command(0x03u);
    for (uint32_t i = 0u; i < 512u; i += 2u) {
        /* moveq, exg, a move of an immediate word, moveq, bra.s */
        static const uint16_t k_loop[8] = {0x7001u, 0xC141u, 0x363Cu, 0x1234u,
                                           0x7202u, 0x7403u, 0x7604u, 0x60F0u};
        const uint32_t w = k_loop[i / 2u % 8u];

        g_disk[0][3u * 512u + i] = (uint8_t)(w >> 8);
        g_disk[0][3u * 512u + i + 1u] = (uint8_t)w;
        g_ram[AT + i] = (uint8_t)(w >> 8);
        g_ram[AT + i + 1u] = (uint8_t)w;
    }
    for (uint32_t turn = 0u; turn < 4u; turn++) {
        dma(AT, 1u, false);
        set(2u, 4u);
        wr(DMA, 2u, 0x80u);
        wr(FDC, 2u, 0x80u);
        c->sr_sys = M68K_SR_S | M68K_SR_I;
        c->state = EMU_STATE_RUNNING;
        while (!done()) {
            const uint32_t to = s->fdc.address;
            const uint64_t due = s->at[ST_EV_FDC];
            uint64_t end;
            uint32_t want = 0u;
            uint32_t got = 0u;

            if (c->pc < to || c->pc >= to + 16u) { /* at any of its places */
                c->pc = to + 2u * ((to / 16u + 3u * turn) % 3u);
                c->attn.why.held = 0u;
            }
            (void)atari_st_frontend.step((emu_cpu_t *)(void *)c);
            end = c->cycles;
            if (s->fdc.address == to) {
                continue;
            }
            for (uint32_t i = 0u; i < 2u; i++) {
                const uint32_t at = c->pc + 2u * i;

                /* read by 8 periods ago, or by 4 */
                if (at >= to && at < to + 16u && end - due <= 8u - 4u * i) {
                    want |= 1u << i;
                }
                if (c->attn.why.held != 0u && c->held[(at >> 1) & 1u].at == at) {
                    got |= 1u << i;
                }
            }
            apart += want != got;
            both += got == 3u;
            one += got == 1u;
            none += got == 0u;
        }
    }
    CHECK_EQ(apart, 0u);
    printf("  a sector over the program: both words %u, one %u, none %u\n",
           both, one, none);
    CHECK(both > 10u && one > 10u);
    CHECK_EQ(sector_wrong(AT, 0u, 0u, 4u), 0u);
}

static void test_write_sectors(void)
{
    const uint32_t at_disk = (3u * 2u * 9u + 4u) * 512u; /* 3, 0, 5 */

    drive(false);
    (void)command(0x03u);
    set(3u, 3u);
    (void)command(0x13u);
    for (uint32_t i = 0u; i < 1024u; i++) {
        g_ram[0x10000u + i] = (uint8_t)(i * 13u + (i >> 8) + 1u);
    }
    dma(0x10000u, 2u, true);
    wr(DMA, 2u, 0x184u);
    wr(FDC, 2u, 5u);
    (void)command_dma(0xB0u, true); /* two, then it asks and gets nothing */
    CHECK_EQ(memcmp(&g_disk[0][at_disk], &g_ram[0x10000u], 1024u), 0);
    CHECK_EQ(g_disk[0][at_disk - 1u], disk_byte(at_disk - 1u));
    CHECK_EQ(g_disk[0][at_disk + 1024u], disk_byte(at_disk + 1024u));
    CHECK_EQ(reg(0u) & 0x04u, 0x04u);
    CHECK_EQ(dma_address(), 0x10400u);

    drive(true); /* protected: at once, and nothing written */
    (void)command(0x03u);
    CHECK_EQ(reg(0u) & 0x40u, 0x40u);
    dma(0x10000u, 1u, true);
    wr(DMA, 2u, 0x184u);
    wr(FDC, 2u, 1u);
    (void)command_dma(0xA0u, true);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x40u);
    CHECK_EQ(g_disk[0][100], disk_byte(100u));
    dma(0x10000u, 1u, false);
    (void)command_dma(0x80u, false); /* and it reads */
    CHECK_EQ(reg(0u) & 0x7Fu, 0u);
}

/*
 * An ID field, six bytes: they are in the DMA chip until sixteen are. The
 * CRC of track 0, side 0, sector 1 of 512 bytes is CA6F on every disk of
 * that format there is.
 */
static void test_read_address(void)
{
    uint32_t seen = 0u;
    uint32_t first;

    drive(false);
    (void)command(0x03u);
    memset(&g_ram[0x10000u], 0, 0x3000u);
    dma(0x10000u, 1u, false);
    for (uint32_t i = 0u; i < 16u; i++) { /* 96 bytes: six of its sixteens */
        (void)command_dma(0xC0u, false);
    }
    CHECK_EQ(dma_address(), 0x10060u);
    first = g_ram[0x10002u];
    for (uint32_t i = 0u; i < 16u; i++) {
        const uint8_t *const id = &g_ram[0x10000u + 6u * i];

        CHECK_EQ(id[0], 0u);
        CHECK_EQ(id[1], 0u);
        CHECK_EQ(id[2], (first - 1u + i) % 9u + 1u); /* as they come by */
        CHECK_EQ(id[3], 2u);
        if (id[2] == 1u) {
            CHECK_EQ(id[4], 0xCAu);
            CHECK_EQ(id[5], 0x6Fu);
            seen++;
        }
    }
    CHECK(seen >= 1u);
    CHECK_EQ(reg(2u) & 0xFFu, 0u); /* the track goes in the sector register */
}

static void test_tracks(void)
{
    static const uint8_t k_id[] = {0xA1u, 0xA1u, 0xA1u, 0xFEu, 0x00u,
                                   0x00u, 0x01u, 0x02u, 0xCAu, 0x6Fu};
    uint32_t n = 0u;
    uint32_t fields = 0u;
    uint32_t wrong = 0u;
    const uint8_t *p;

    drive(false);
    (void)command(0x03u);
    memset(&g_ram[0x10000u], 0, 0x3000u);
    dma(0x10000u, 13u, false);
    (void)command_dma(0xE0u, false);
    CHECK_EQ(dma_address() - 0x10000u, 6250u / 16u * 16u); /* one turn */
    p = &g_ram[0x10000u];
    for (uint32_t i = 0u; i < 6200u; i++) {
        if (memcmp(&p[i], k_id, 4u) == 0) {
            CHECK_EQ(p[i + 6u], ++fields);
            if (fields == 1u) {
                CHECK_EQ(memcmp(&p[i], k_id, sizeof(k_id)), 0);
            }
            while (memcmp(&p[i], "\xA1\xA1\xA1\xFB", 4u) != 0) {
                i++;
            }
            wrong +=
                memcmp(&p[i + 4u], &g_disk[0][(fields - 1u) * 512u], 512u) != 0;
        }
    }
    CHECK_EQ(fields, 9u);
    CHECK_EQ(wrong, 0u);

    /* A format, as the data sheet has it: F5 writes A1, F7 two of CRC. */
    memset(&g_ram[0x10000u], 0x4E, 0x3000u);
    for (uint32_t sector = 1u; sector <= 9u; sector++) {
        uint8_t *q = &g_ram[0x10000u + 60u + 610u * (sector - 1u)];

        memset(q, 0x00, 12u);
        memset(q + 12, 0xF5, 3u);
        q[15] = 0xFEu;
        q[16] = 5u;
        q[17] = 1u;
        q[18] = (uint8_t)sector;
        q[19] = 2u;
        q[20] = 0xF7u;
        memset(q + 21, 0x4E, 22u);
        memset(q + 43, 0x00, 12u);
        memset(q + 55, 0xF5, 3u);
        q[58] = 0xFBu;
        memset(q + 59, (int)(0x10u + sector), 512u);
        q[571] = 0xF7u;
    }
    wb(0xFF8802u, 0x04u); /* side 1 */
    set(3u, 5u);
    (void)command(0x13u);
    dma(0x10000u, 13u, true);
    (void)command_dma(0xF0u, true);
    CHECK_EQ(reg(0u) & 0x7Fu, 0u);
    n = (5u * 2u + 1u) * 9u * 512u;
    CHECK_EQ(g_disk[0][n - 1u], disk_byte(n - 1u));
    wrong = 0u;
    for (uint32_t i = 0u; i < 9u * 512u; i++) {
        wrong += g_disk[0][n + i] != 0x11u + i / 512u;
    }
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(g_disk[0][n + 9u * 512u], disk_byte(n + 9u * 512u));
}

static void test_force_interrupt(void)
{
    drive(false);
    (void)command(0x03u);
    (void)reg(0u);
    dma(0x10000u, 9u, false);
    set(2u, 10u);
    wr(DMA, 2u, 0x80u);
    wr(FDC, 2u, 0x80u);
    later(ST_MS(5u));
    CHECK_EQ(rd(FDC, 2u) & 1u, 1u);
    wr(FDC, 2u, 0xD0u); /* stops, and says nothing */
    CHECK_EQ(done(), false);
    CHECK_EQ(rd(FDC, 2u) & 1u, 0u);
    later(10u * (uint64_t)TURN);
    CHECK_EQ(done(), false);
    wr(FDC, 2u, 0xD8u); /* at once, and reading does not take it */
    CHECK_EQ(done(), true);
    (void)rd(FDC, 2u);
    CHECK_EQ(done(), true);
    wr(FDC, 2u, 0xD0u);
    CHECK_EQ(done(), false);
    (void)command(0x03u);
    (void)reg(0u);
    wr(FDC, 2u, 0xD4u); /* at each index pulse */
    CHECK_EQ(done(), false);
    later(TURN);
    CHECK_EQ(done(), true);
    CHECK_EQ(rd(FDC, 2u) & 0x82u, 0x80u | (rd(FDC, 2u) & 2u));
    CHECK_EQ(done(), false);
    later(TURN);
    CHECK_EQ(done(), true);
}

/* What a disk is, where its boot sector does not say. */
static void test_geometry(void)
{
    static const struct {
        uint32_t size;
        uint8_t spt;
        uint8_t sides;
        uint32_t want_spt;
        uint32_t want_sides;
        uint32_t want_tracks;
    } k[] = {
        {737280u, 9u, 2u, 9u, 2u, 80u},
        {737280u, 0u, 0u, 9u, 2u, 80u},
        {368640u, 0u, 0u, 9u, 1u, 80u},
        {368640u, 9u, 1u, 9u, 1u, 80u},
        {409600u, 0u, 0u, 10u, 1u, 80u},
        {737280u, 7u, 2u, 9u, 2u, 80u},
        {737280u, 9u, 3u, 9u, 2u, 80u},
        {512u, 0u, 0u, 0u, 0u, 0u},
        {737279u, 9u, 2u, 0u, 0u, 0u},
        {368640u, 9u, 2u, 9u, 2u, 40u},
        /* by the size alone: more tracks, more sectors, and the higher
         * densities, on two sides before one */
        {819200u, 0u, 0u, 10u, 2u, 80u},
        {901120u, 0u, 0u, 11u, 2u, 80u},
        {1474560u, 0u, 0u, 18u, 2u, 80u},
        {1638400u, 0u, 0u, 20u, 2u, 80u},
        {1720320u, 0u, 0u, 21u, 2u, 80u},
        {2949120u, 0u, 0u, 36u, 2u, 80u},
        {718848u, 0u, 0u, 9u, 2u, 78u},
        {792576u, 0u, 0u, 9u, 2u, 86u},
        {801792u, 0u, 0u, 0u, 0u, 0u},
        {184320u, 0u, 0u, 9u, 1u, 40u},
        {552960u, 0u, 0u, 9u, 2u, 60u},
        /* and what a boot sector may say */
        {512u, 1u, 1u, 1u, 1u, 1u},
        {44032u, 1u, 1u, 1u, 1u, 86u},
        {44544u, 1u, 1u, 0u, 0u, 0u},
        {49152u, 48u, 2u, 48u, 2u, 1u},
        {50176u, 49u, 2u, 0u, 0u, 0u},
        {92160u, 9u, 2u, 9u, 2u, 10u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        drive(false);
        g_disk[0][0x18] = k[i].spt;
        g_disk[0][0x1A] = k[i].sides;
        g_io.floppy[0].size = k[i].size;
        fresh(NULL);
        CHECK_EQ(s->fdc.drive[0].sectors, k[i].want_spt);
        if (k[i].want_spt != 0u) {
            CHECK_EQ(s->fdc.drive[0].sides, k[i].want_sides);
            CHECK_EQ(s->fdc.drive[0].tracks, k[i].want_tracks);
        }
    }
    memset(g_io.floppy, 0, sizeof(g_io.floppy));
}

/* An empty drive: no index and nothing found, and it steps. */
static void test_no_disk(void)
{
    memset(g_io.floppy, 0, sizeof(g_io.floppy));
    fresh(NULL);
    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x05u);
    s->fdc.drive[0].head = 3u;
    (void)command(0x03u);
    /* No disk is light through the sensor, as a protected one is. */
    CHECK_EQ(reg(0u) & 0xFFu, 0xE4u);
    dma(0x10000u, 1u, false);
    set(2u, 1u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
    (void)command_dma(0xC0u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
    (void)command_dma(0xE0u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
    wb(0xFF8802u, 0x03u); /* and no second drive */
    s->fdc.drive[1].head = 0u;
    (void)command(0x03u);
    CHECK_EQ(reg(0u) & 0x04u, 0u);
}

/* A disk of one side, forty tracks: its other side is not the next track,
 * and the head goes past its last. */
static void test_one_side(void)
{
    drive(false);
    g_disk[0][0x1A] = 1u;
    g_io.floppy[0].size = 40u * 9u * 512u;
    fresh(NULL);
    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x05u);
    (void)command(0x03u);
    set(3u, 39u);
    (void)command(0x13u);
    dma(0x10000u, 1u, false);
    set(2u, 1u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0u);
    CHECK_EQ(memcmp(&g_ram[0x10000u], &g_disk[0][39u * 9u * 512u], 512u), 0);

    wb(0xFF8802u, 0x04u); /* side 1 */
    set(3u, 7u);
    (void)command(0x13u);
    dma(0x10000u, 1u, false);
    set(2u, 1u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
    CHECK_EQ(dma_address(), 0x10000u);

    wb(0xFF8802u, 0x05u); /* no track 40: not an ID on it */
    set(3u, 40u);
    (void)command(0x13u);
    (void)command_dma(0xC0u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
}

/* ------------------------------------------------------------------ */
/* When it comes by                                                    */
/* ------------------------------------------------------------------ */

/* Nothing here happens but at an event's time, so a loop from one to the
 * next has the cycle of anything. */
#define UNTIL(what)                                                            \
    do {                                                                       \
        const uint64_t from_ = c->cycles;                                      \
                                                                               \
        while (!(what) && c->cycles < from_ + 20u * (uint64_t)TURN) {          \
            at(c->deadline);                                                   \
        }                                                                      \
        CHECK(what);                                                           \
    } while (0)

#define NEAR(got, want, within)                                                \
    do {                                                                       \
        const uint64_t g_ = (got);                                             \
        const uint64_t w_ = (want);                                            \
                                                                               \
        if (g_ + (within) < w_ || g_ > w_ + (within)) {                        \
            CHECK_EQ64(g_, w_);                                                \
        }                                                                      \
    } while (0)

static uint64_t bytes_of(uint32_t n, uint32_t turn)
{
    return (uint64_t)n * TURN / turn;
}

/* The front of an index pulse, as a program finds it: in the status after
 * a type I command, or a forced interrupt with none going on. */
static uint64_t index_pulse(void)
{
    const uint64_t t = c->cycles;

    wr(DMA, 2u, 0x80u);
    wr(FDC, 2u, 0xD0u);
    wr(FDC, 2u, 0xD0u);
    while ((rd(FDC, 2u) & 2u) != 0u && c->cycles < t + 2u * (uint64_t)TURN) {
        later(4u);
    }
    while ((rd(FDC, 2u) & 2u) == 0u && c->cycles < t + 2u * (uint64_t)TURN) {
        later(4u);
    }
    CHECK(c->cycles < t + 2u * (uint64_t)TURN);
    return c->cycles;
}

static void start_command(uint32_t v, bool write)
{
    wr(DMA, 2u, write ? 0x180u : 0x80u);
    wr(FDC, 2u, v);
}

/* Drive A with 20 tracks' sides of `spt` sectors, two to a track. */
static void drive_of(uint32_t spt)
{
    drive(false);
    g_disk[0][0x18] = (uint8_t)spt;
    g_io.floppy[0].size = spt * 20u * 512u;
    fresh(NULL);
    wb(0xFF8001u, 5u);
    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x05u);
    (void)command(0x03u);
}

typedef struct {
    uint32_t spt;
    uint32_t turn; /* its bytes */
    uint32_t gap; /* ... before the first sector's */
    uint32_t zeros;
    uint32_t each;
} format_t;

/* TOS's format, and what is left of the gaps with eleven to a track; and
 * both on a disk that goes by at twice and at four times the rate. */
static const format_t k_format[] = {
    {9u, 6250u, 60u, 12u, 614u},  {10u, 6250u, 60u, 12u, 614u},
    {11u, 6250u, 10u, 3u, 566u},  {18u, 12500u, 60u, 12u, 614u},
    {21u, 12500u, 10u, 3u, 566u}, {36u, 25000u, 60u, 12u, 614u},
};

static void test_when(void)
{
    for (uint32_t i = 0u; i < sizeof(k_format) / sizeof(k_format[0]); i++) {
        const format_t *const k = &k_format[i];
        const uint32_t n[3] = {1u, 2u, k->spt};

        drive_of(k->spt);
        CHECK_EQ(s->fdc.drive[0].tracks, 10u);
        for (uint32_t j = 0u; j < 3u; j++) {
            /* the zeros, A1 A1 A1 FE, the ID and its CRC; a gap of 22,
             * twelve zeros, A1 A1 A1 FB; and the first sixteen */
            const uint32_t id = k->gap + k->zeros + 4u + k->each * (n[j] - 1u);
            uint64_t t;

            dma(0x10000u, 1u, false);
            set(2u, n[j]);
            t = index_pulse() +
                bytes_of(id + 6u + 22u + 12u + 4u + 16u, k->turn);
            start_command(0x80u, false);
            UNTIL(dma_address() == 0x10010u);
            NEAR(c->cycles, t, 12u);
            UNTIL(done());
            if (k->turn == 6250u) {
                NEAR(c->cycles, t + bytes_of(512u - 16u + 2u, k->turn), 50u);
            }
            CHECK_EQ(
                memcmp(&g_ram[0x10000u], &g_disk[0][(n[j] - 1u) * 512u], 512u),
                0);
        }
    }

    /* The head settles for 30 ms, where that is asked for: the third
     * sector's ID a little after, and a little before. */
    drive(false);
    (void)command(0x03u);
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t third = 76u + 2u * 614u;
        const uint64_t settled = TURN + bytes_of(third, 6250u) +
                                 ((i == 0u) ? 0u : 2u * ST_US(300u)) -
                                 ST_US(300u);
        uint64_t t;

        dma(0x10000u, 1u, false);
        set(2u, 3u);
        t = index_pulse();
        at(t + settled - ST_MS(30u) - ST_US(20u));
        start_command(0x84u, false);
        UNTIL(dma_address() == 0x10010u);
        NEAR(c->cycles,
             t + (1u + i) * (uint64_t)TURN + bytes_of(third + 60u, 6250u), 12u);
        UNTIL(done());

        /* and after a seek, before the ID that verifies it */
        t = index_pulse();
        set(3u, 0u);
        at(t + settled - ST_MS(30u) - ST_US(120u));
        start_command(0x17u, false);
        UNTIL(done());
        NEAR(c->cycles, t + TURN + bytes_of(third + 614u * i + 6u, 6250u), 12u);
        CHECK_EQ(rd(FDC, 2u) & 0x1Cu, 0x04u);

        t = index_pulse();
        at(t + settled - ST_US(20u));
        start_command(0xC0u, false);
        UNTIL(done());
        NEAR(c->cycles, t + TURN + bytes_of(third + 614u * i + 6u, 6250u), 12u);
    }
}

/* A turn of a track, whole, held against one laid out here. */
static uint8_t g_want[12800];

static uint32_t fill(uint32_t to, uint32_t v, uint32_t n)
{
    CHECK(to + n <= sizeof(g_want));
    memset(&g_want[to], (int)v, n);
    return to + n;
}

static uint32_t copy(uint32_t to, const uint8_t *v, uint32_t n)
{
    CHECK(to + n <= sizeof(g_want));
    memcpy(&g_want[to], v, n);
    return to + n;
}

/* The CRC of what is in it from `from`, marks and all, `flip`ped. */
static uint32_t add_crc(uint32_t from, uint32_t to, uint32_t flip)
{
    uint32_t v = 0xFFFFu;

    for (uint32_t i = from; i < to; i++) {
        v = ((v >> 8) | (v << 8)) & 0xFFFFu;
        v ^= g_want[i];
        v ^= (v & 0xFFu) >> 4;
        v ^= (v << 12) & 0xFFFFu;
        v ^= (v & 0xFFu) << 5;
    }
    v ^= flip;
    to = fill(to, v >> 8, 1u);
    return fill(to, v & 0xFFu, 1u);
}

/* From the zeros before its ID; `id` with its CRC, or NULL to make one. */
static uint32_t lay_id(uint32_t to, uint32_t zeros, const uint8_t *id,
                       uint32_t given)
{
    uint32_t from;

    to = fill(to, 0u, zeros);
    from = to;
    to = fill(to, 0xA1u, 3u);
    to = fill(to, 0xFEu, 1u);
    to = copy(to, id, given);
    return (given == 4u) ? add_crc(from, to, 0u) : to;
}

static uint32_t lay_data(uint32_t to, uint32_t mark, const uint8_t *v,
                         uint32_t n, uint32_t flip)
{
    uint32_t from;

    to = fill(to, 0x4Eu, 22u);
    to = fill(to, 0u, 12u);
    from = to;
    to = fill(to, 0xA1u, 3u);
    to = fill(to, mark, 1u);
    to = copy(to, v, n);
    return add_crc(from, to, flip);
}

static uint32_t track_wrong(uint32_t bytes)
{
    uint32_t wrong = 0u;

    for (uint32_t i = 0u; i < bytes / 16u * 16u; i++) {
        wrong += g_ram[0x10000u + i] != g_want[i];
    }
    return wrong;
}

static void test_track_layout(void)
{
    for (uint32_t i = 0u; i < 5u; i++) { /* the last's is past what is kept */
        const format_t *const k = &k_format[i];
        const uint32_t blocks = (k->turn + 15u) / 16u;
        uint64_t t;

        drive_of(k->spt);
        wb(0xFF8802u, 0x04u);
        set(3u, 3u);
        (void)command(0x13u);
        (void)fill(0u, 0x4Eu, sizeof(g_want));
        for (uint32_t n = 0u; n < k->spt; n++) {
            const uint8_t id[4] = {3u, 1u, (uint8_t)(n + 1u), 2u};
            const uint32_t to = lay_id(k->gap + n * k->each, k->zeros, id, 4u);

            (void)lay_data(to, 0xFBu, &g_disk[0][(7u * k->spt + n) * 512u],
                           512u, 0u);
        }
        dma(0x10000u, 25u, false);
        t = index_pulse() + TURN;
        start_command(0xE0u, false);
        UNTIL(done());
        NEAR(c->cycles, t + blocks * ((uint64_t)TURN * 16u / k->turn), 12u);
        CHECK_EQ(rd(FDC, 2u) & 0x7Fu, 0u);
        CHECK_EQ(dma_address() - 0x10000u, k->turn / 16u * 16u);
        CHECK_EQ(track_wrong(k->turn), 0u);
    }
}

/* What a format sends for one sector, from 0x10000 + `to`. */
static uint32_t send_sector(uint32_t to, uint32_t track, uint32_t side,
                            uint32_t sector, uint32_t v)
{
    uint8_t *const q = &g_ram[0x10000u + to];

    memset(q, 0x4E, 614u);
    memset(q, 0x00, 12u);
    memset(q + 12, 0xF5, 3u);
    q[15] = 0xFEu;
    q[16] = (uint8_t)track;
    q[17] = (uint8_t)side;
    q[18] = (uint8_t)sector;
    q[19] = 2u;
    q[20] = 0xF7u;
    memset(q + 43, 0x00, 12u);
    memset(q + 55, 0xF5, 3u);
    q[58] = 0xFBu;
    memset(q + 59, (int)v, 512u);
    q[571] = 0xF7u;
    return to + 614u;
}

/* How many of the disk's bytes a format changed that it should not have:
 * `sectors` has a bit for each of track 0, side 0's that should be. */
static uint32_t format_wrong(uint32_t sectors)
{
    uint32_t wrong = 0u;

    for (uint32_t i = 0u; i < 20u * 512u; i++) {
        const uint32_t n = i / 512u;
        const uint32_t was = (i == 0x18u)                 ? 9u
                             : (i == 0x1Au)               ? 2u
                             : (i == 0x19u || i == 0x1Bu) ? 0u
                                                          : disk_byte(i);

        wrong +=
            g_disk[0][i] != (((sectors >> n & 1u) != 0u) ? 0xA0u + n : was);
    }
    return wrong;
}

static void test_format(void)
{
    uint8_t *const p = &g_ram[0x10000u];
    uint32_t to = 60u;
    uint64_t t;

    /* A tenth sector on a disk whose file has nine, and one of another
     * track: this disk has nowhere to keep either. */
    drive(false);
    (void)command(0x03u);
    memset(p, 0x4E, 0x3000u);
    for (uint32_t n = 0u; n < 10u; n++) {
        to = send_sector(to, (n == 4u) ? 1u : 0u, 0u, n + 1u, 0xA0u + n);
    }
    dma(0x10000u, 13u, true);
    (void)command_dma(0xF0u, true);
    CHECK_EQ(reg(0u) & 0x7Fu, 0u);
    CHECK_EQ(format_wrong(0x1EFu), 0u);

    /* A mark that no address follows, and data that none came before. */
    drive(false);
    (void)command(0x03u);
    (void)send_sector(60u, 0u, 0u, 3u, 0xA2u);
    p[60u + 14u] = 0x4Eu; /* F5 F5 4E FE: the FE is a byte like another */
    dma(0x10000u, 13u, true);
    (void)command_dma(0xF0u, true);
    CHECK_EQ(format_wrong(0u), 0u);

    /* Less than a turn sent: the rest is zeros, and it says so. */
    memset(p, 0x4E, 0x3000u);
    to = 60u;
    for (uint32_t n = 0u; n < 9u; n++) {
        to = send_sector(to, 0u, 0u, n + 1u, 0xA0u + n);
    }
    dma(0x10000u, 12u, true);
    (void)command_dma(0xF0u, true);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x04u);
    CHECK_EQ(format_wrong(0x1FFu), 0u);

    /* And nothing: over with the first bytes that do not come. */
    drive(false);
    (void)command(0x03u);
    dma(0x10000u, 1u, true);
    wr(FDC, 2u, 0u);
    t = index_pulse() + TURN;
    dma(0x10000u, 0u, true);
    start_command(0xF0u, true);
    UNTIL(done());
    NEAR(c->cycles, t + bytes_of(16u, 6250u), 12u);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x04u);
    CHECK_EQ(format_wrong(0u), 0u);
}

/* The motor, the head and what stops them. */
static void test_drive(void)
{
    uint64_t t;
    uint32_t seen = 0u;

    drive(false);
    set(0u, 0x03u);
    later(ST_MS(500u)); /* on, and not yet at speed */
    CHECK_EQ(reg(0u) & 0xA1u, 0x81u);
    UNTIL(done());
    CHECK_EQ(reg(0u) & 0xA1u, 0xA0u);

    set(3u, 0u);
    t = c->cycles;
    start_command(0x13u, false); /* to where it is: no step */
    UNTIL(done());
    NEAR(c->cycles, t + ST_US(120u), 1u);
    /* Ten turns more, to the cycle. */
    t = c->cycles + 10u * (uint64_t)TURN;
    at(t - 1u);
    CHECK_EQ(rd(FDC, 2u) & 0x80u, 0x80u);
    at(t);
    CHECK_EQ(rd(FDC, 2u) & 0x80u, 0u);
    for (uint32_t i = 0u; i < 100u; i++) {
        later(TURN / 100u);
        seen |= rd(FDC, 2u);
    }
    CHECK_EQ(seen, 0x04u); /* no index pulse from a disk that is still */
    wr(FDC, 2u, 0xD4u); /* nor an interrupt at one */
    later(2u * (uint64_t)TURN);
    CHECK_EQ(done(), false);

    /* A pulse is 4 ms, and the interrupt at one is at its front. */
    (void)command(0x03u);
    t = index_pulse();
    while ((rd(FDC, 2u) & 2u) != 0u) {
        later(4u);
    }
    NEAR(c->cycles, t + ST_MS(4u), 8u);
    wr(FDC, 2u, 0xD4u);
    for (uint32_t i = 1u; i <= 3u; i++) {
        UNTIL(done());
        NEAR(c->cycles, t + i * (uint64_t)TURN, 8u);
        (void)rd(FDC, 2u);
        CHECK_EQ(done(), false);
    }

    /* Stopped while it looks for a sector: that command's status, which
     * has no track 0 in it; and once more, a type I's, which has. */
    dma(0x10000u, 1u, false);
    set(2u, 77u);
    start_command(0x80u, false);
    later(ST_MS(5u));
    wr(FDC, 2u, 0xD0u);
    t = c->cycles + 10u * (uint64_t)TURN;
    CHECK_EQ(rd(FDC, 2u) & 0xFDu, 0x80u);
    wr(FDC, 2u, 0xD0u);
    CHECK_EQ(rd(FDC, 2u) & 0xFDu, 0xA4u);
    at(t - 1u);
    CHECK_EQ(rd(FDC, 2u) & 0x80u, 0x80u);
    at(t);
    CHECK_EQ(rd(FDC, 2u) & 0x80u, 0u);

    /* A step goes the way the last one went, or the last seek -- if it
     * went anywhere. */
    (void)command(0x03u);
    s->fdc.drive[0].head = 10u;
    set(1u, 10u);
    set(3u, 12u);
    (void)command(0x13u);
    t = c->cycles;
    start_command(0x33u, false);
    UNTIL(done());
    NEAR(c->cycles, t + ST_MS(3u) + ST_US(120u), 1u);
    CHECK_EQ(s->fdc.drive[0].head, 13u);
    set(3u, 5u);
    (void)command(0x13u);
    (void)command(0x33u);
    CHECK_EQ(s->fdc.drive[0].head, 4u);
    set(3u, 4u);
    (void)command(0x13u);
    (void)command(0x33u);
    CHECK_EQ(s->fdc.drive[0].head, 3u);
    CHECK_EQ(reg(1u) & 0xFFu, 3u);

    /* It stops at both ends. */
    for (uint32_t i = 0u; i < 5u; i++) {
        (void)command(0x63u);
        CHECK_EQ(s->fdc.drive[0].head, (i < 3u) ? 2u - i : 0u);
    }
    s->fdc.drive[0].head = 83u;
    for (uint32_t i = 0u; i < 4u; i++) {
        (void)command(0x43u);
        CHECK_EQ(s->fdc.drive[0].head, (i < 2u) ? 84u + i : 85u);
    }
    wb(0xFF8802u, 0x07u); /* no drive: 255 steps for a track 0 */
    t = c->cycles;
    start_command(0x03u, false);
    UNTIL(done());
    NEAR(c->cycles, t + ST_MS(3u * 255u) + ST_US(120u), 1u);
    dma(0x10000u, 1u, false);
    set(2u, 1u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);

    /* Reset, in the middle of a sector: stopped, and nothing asked for. */
    drive(false);
    (void)command(0x03u);
    memset(&g_ram[0x10000u], 0, 0x400u);
    dma(0x10000u, 1u, false);
    set(2u, 1u);
    start_command(0x80u, false);
    UNTIL(dma_address() == 0x10100u);
    c->reset_out(c->reset_ctx);
    wb(0xFF8001u, 5u);
    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x05u);
    CHECK_EQ(done(), false);
    CHECK_EQ(reg(0u) & 0xFFu, 0x04u);
    later(2u * (uint64_t)TURN);
    CHECK_EQ(done(), false);
    CHECK_EQ(dma_address(), 0x10100u);
    CHECK_EQ(g_ram[0x10100u], 0u);
    set(1u, 55u);
    set(2u, 66u);
    set(3u, 77u);
    drive(false); /* and switched on it knows nothing */
    CHECK_EQ(reg(1u) | reg(2u) | reg(3u), 0u);
    CHECK_EQ(dma_address(), 0u);
}

/* The DMA chip pointed the wrong way, or nowhere. */
static void test_dma(void)
{
    drive(false);
    (void)command(0x03u);
    memset(&g_ram[0x10000u], 0x55, 0x400u);

    CHECK_EQ(rb(FDC), 0u); /* the high halves */
    CHECK_EQ(rb(DMA), 0u);
    CHECK_EQ(rb(0xFF8608u), 0xFFu);
    CHECK_EQ(rb(0xFF860Au), 0xFFu);
    CHECK_EQ(rb(0xFF860Cu), 0xFFu);
    dma(0x10000u, 3u, false);
    CHECK_EQ(rd(DMA, 2u), 3u);
    wr(DMA, 2u, 0x190u); /* turned round, it has forgotten its count */
    CHECK_EQ(rd(DMA, 2u), 1u);

    dma(0x10000u, 1u, false); /* off: the disk's bytes go nowhere */
    set(2u, 1u);
    wr(DMA, 2u, 0xC0u);
    wr(FDC, 2u, 0x80u);
    UNTIL(done());
    CHECK_EQ(rd(FDC, 2u) & 0x7Fu, 0x04u);
    CHECK_EQ(dma_address(), 0x10000u);
    CHECK_EQ(g_ram[0x10000u], 0x55u);

    dma(0x10000u, 1u, false); /* to memory, and a sector to be written */
    set(2u, 3u);
    start_command(0xA0u, false);
    UNTIL(done());
    CHECK_EQ(rd(FDC, 2u) & 0x7Fu, 0x04u);
    CHECK_EQ(dma_address(), 0x10000u);
    CHECK_EQ(format_wrong(0u), 0u);

    dma(0xFFF00u, 1u, true); /* from the end of memory: then it is ones */
    memset(&g_ram[0xFFF00u], 0xA2, 0x100u);
    memset(&g_ram[0x100000u], 0xA2, 0x100u);
    wr(DMA, 2u, 0x184u);
    wr(FDC, 2u, 3u);
    start_command(0xA0u, true);
    UNTIL(done());
    CHECK_EQ(rd(FDC, 2u) & 0x7Fu, 0u);
    CHECK_EQ(g_disk[0][2u * 512u + 255u], 0xA2u);
    for (uint32_t i = 256u; i < 512u; i++) {
        CHECK_EQ(g_disk[0][2u * 512u + i], 0xFFu);
    }

    /* An ID off track 0, and its track in the sector register. */
    drive(false);
    (void)command(0x03u);
    wb(0xFF8802u, 0x04u);
    set(3u, 5u);
    (void)command(0x13u);
    dma(0x10000u, 1u, false);
    for (uint32_t i = 0u; i < 3u; i++) {
        (void)command_dma(0xC0u, false);
    }
    CHECK_EQ(g_ram[0x10000u], 5u);
    CHECK_EQ(g_ram[0x10001u], 1u);
    CHECK_EQ(reg(2u) & 0xFFu, 5u);
}

/* ------------------------------------------------------------------ */
/* A disk as it was read: .STX                                         */
/* ------------------------------------------------------------------ */

/*
 * Written here from the format's description, a field at a time, and read
 * by the controller: three tracks of it.
 */
static uint8_t g_stx[131072];
static uint32_t g_stx_end;

static void le(uint32_t at_byte, uint32_t v, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        g_stx[at_byte + i] = (uint8_t)(v >> (8u * i));
    }
}

typedef struct {
    uint8_t track, side, number, size;
    uint16_t bits; /* from the index */
    uint16_t us; /* 0: as long as a sector takes */
    uint8_t flags;
} stx_sector_t;

/* What is in byte i of the nth sector. */
static uint8_t stx_byte(uint32_t n, uint32_t i)
{
    return (uint8_t)(0x5Bu + 29u * n + i + (i >> 8));
}

static uint8_t fuzzy_mask(uint32_t n, uint32_t i)
{
    return (i >= 16u * n && i < 16u * n + 16u) ? 0x0Fu : 0xFFu;
}

#define STX_IMAGE 6240u
#define STX_ALONE 6001u

/* How a track's record is: with an image of it, that says where its first
 * sync is or that does not, or with its timing left out. */
enum { NO_IMAGE, IMAGE, IMAGE_ALONE, NO_TIMING };

/* The ticks of block b of a track's nth sector, where it is uneven. */
static uint32_t uneven_ticks(uint32_t n, uint32_t b)
{
    return (n == 0u) ? ((b < 8u) ? 200u : 100u) : 250u + 9u * n + b * 5u % 16u;
}

static uint8_t image_byte(uint32_t i)
{
    return (uint8_t)(i * 7u + (i >> 8) + 3u);
}

static void stx_track(uint8_t track, const stx_sector_t *t, uint32_t n,
                      uint32_t how, uint32_t turn)
{
    const uint32_t start = g_stx_end;
    const uint32_t about = start + 16u;
    uint32_t fuzzy = 0u;
    uint32_t at_byte = about + 16u * n;
    uint32_t data;
    bool uneven = false;

    for (uint32_t i = 0u; i < n; i++) {
        if ((t[i].flags & 0x80u) != 0u) {
            for (uint32_t b = 0u; b < 512u; b++) {
                g_stx[at_byte++] = fuzzy_mask(i, b);
            }
            fuzzy += 512u;
        }
        uneven = uneven || (t[i].flags & 1u) != 0u;
    }
    data = at_byte;
    if (how == IMAGE_ALONE) {
        le(at_byte, STX_ALONE, 2u);
        at_byte += 2u;
        for (uint32_t i = 0u; i < STX_ALONE; i++) {
            g_stx[at_byte++] = image_byte(i);
        }
    }
    if (how == IMAGE) {
        le(at_byte, 0x20u, 2u); /* a sync's place, and how long it is */
        le(at_byte + 2u, STX_IMAGE, 2u);
        at_byte += 4u;
        for (uint32_t i = 0u; i < STX_IMAGE; i++) {
            g_stx[at_byte++] = image_byte(i);
        }
    }
    for (uint32_t i = 0u; i < n; i++) {
        const uint32_t d = about + 16u * i;

        le(d, (how == IMAGE_ALONE) ? 2u + t[i].bits / 8u + 44u : at_byte - data,
           4u);
        le(d + 4u, t[i].bits, 2u);
        le(d + 6u, t[i].us, 2u);
        g_stx[d + 8u] = t[i].track;
        g_stx[d + 9u] = t[i].side;
        g_stx[d + 10u] = t[i].number;
        g_stx[d + 11u] = t[i].size;
        g_stx[d + 12u] = 0xC5u;
        g_stx[d + 13u] = (uint8_t)i;
        g_stx[d + 14u] = t[i].flags;
        g_stx[d + 15u] = 0u;
        for (uint32_t b = 0u; b < (128u << t[i].size) &&
                              (t[i].flags & 0x10u) == 0u && how != IMAGE_ALONE;
             b++) {
            g_stx[at_byte++] = stx_byte(i, b);
        }
    }
    at_byte += (at_byte - data) & 1u;
    if (uneven && g_stx[11] == 2u && how != NO_TIMING) {
        const uint32_t head = at_byte;

        at_byte += 4u;
        for (uint32_t i = 0u; i < n; i++) {
            for (uint32_t b = 0u;
                 b < (8u << t[i].size) && (t[i].flags & 1u) != 0u; b++) {
                /* the other way round, these */
                g_stx[at_byte++] = (uint8_t)(uneven_ticks(i, b) >> 8);
                g_stx[at_byte++] = (uint8_t)uneven_ticks(i, b);
            }
        }
        le(head, 5u, 2u);
        le(head + 2u, at_byte - head, 2u);
    }
    le(start, at_byte - start, 4u);
    le(start + 4u, fuzzy, 4u);
    le(start + 8u, n, 2u);
    le(start + 10u,
       0x21u | ((how == IMAGE)         ? 0xC0u
                : (how == IMAGE_ALONE) ? 0x40u
                                       : 0u),
       2u);
    le(start + 12u, turn, 2u);
    g_stx[start + 14u] = track;
    g_stx[start + 15u] = 0u;
    g_stx_end = at_byte;
    g_stx[10]++;
}

static void stx_file(uint8_t revision)
{
    static const stx_sector_t k_first[] = {
        {0u, 0u, 1u, 2u, 800u, 0u, 0x00u},
        {0u, 0u, 2u, 2u, 6000u, 17098u, 0x08u}, /* slow, its CRC wrong */
        {0u, 0u, 3u, 2u, 11000u, 0u, 0x80u}, /* some of it never the same */
        {0u, 0u, 4u, 1u, 16000u, 0u, 0x20u}, /* 256 bytes, deleted */
        {0u, 0u, 5u, 2u, 20000u, 0u, 0x10u}, /* no data behind it */
        {0u, 0u, 6u, 2u, 24000u, 0u, 0x18u}, /* its ID's CRC wrong */
        {0u, 0u, 7u, 2u, 28000u, 0u, 0x80u},
        {9u, 0u, 8u, 2u, 34000u, 0u, 0x00u}, /* it says another track */
        {0u, 0u, 1u, 2u, 40000u, 0u, 0x00u}, /* a second 1 */
    };
    static const stx_sector_t k_uneven[] = {
        {0x02u, 0u, 1u, 2u, 1000u, 0u, 0x01u}};

    memset(g_stx, 0, sizeof(g_stx));
    memcpy(g_stx, "RSY", 4u);
    le(4u, 3u, 2u);
    le(6u, 0xCCu, 2u);
    g_stx[11] = revision;
    g_stx_end = 16u;
    stx_track(0x00u, k_first, sizeof(k_first) / sizeof(k_first[0]), IMAGE,
              6250u);
    /* one with nothing to say of its sectors: only their bytes */
    le(g_stx_end, 16u + 3u * 512u, 4u);
    le(g_stx_end + 8u, 3u, 2u);
    le(g_stx_end + 12u, 6250u, 2u);
    g_stx[g_stx_end + 14u] = 0x81u; /* track 1, side 1 */
    for (uint32_t i = 0u; i < 3u * 512u; i++) {
        g_stx[g_stx_end + 16u + i] = stx_byte(20u + i / 512u, i % 512u);
    }
    g_stx_end += 16u + 3u * 512u;
    g_stx[10]++;
    stx_track(0x02u, k_uneven, 1u, NO_IMAGE, 6250u);
}

static void stx_drive(uint32_t size)
{
    memset(g_io.floppy, 0, sizeof(g_io.floppy));
    g_io.floppy[0].data = g_stx;
    g_io.floppy[0].size = size;
    fresh(NULL);
    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x05u);
    memset(&g_ram[0x10000u], 0, 0x3000u);
}

static uint32_t stx_wrong(uint32_t mem, uint32_t n, uint32_t bytes)
{
    uint32_t wrong = 0u;

    for (uint32_t i = 0u; i < bytes; i++) {
        wrong += g_ram[mem + i] != stx_byte(n, i);
    }
    return wrong;
}

static uint32_t read_one(uint32_t sector)
{
    dma(0x10000u, 1u, false);
    set(2u, sector);
    (void)command_dma(0x80u, false);
    return reg(0u) & 0x7Fu;
}

/* The microseconds from a sector's bytes [16, `to`) arriving, as a program
 * sees it that watches the DMA's address: what Copylock does. */
static uint32_t watch(uint32_t sector, uint32_t from, uint32_t to)
{
    uint64_t t;
    uint64_t t0;

    dma(0x10000u, 1u, false);
    set(2u, sector);
    wr(DMA, 2u, 0x80u);
    wr(FDC, 2u, 0x80u);
    t = c->cycles;
    while (dma_address() < 0x10000u + from &&
           c->cycles < t + 3u * (uint64_t)TURN) {
        later(8u);
    }
    t0 = c->cycles;
    while (dma_address() < 0x10000u + to &&
           c->cycles < t0 + 3u * (uint64_t)TURN) {
        later(8u);
    }
    t = c->cycles - t0;
    later(ST_MS(20u));
    return (uint32_t)(t * 1000000u / ST_HZ);
}

static void test_stx(void)
{
    static const uint8_t k_where[] = {1u, 2u, 3u, 4u, 5u, 7u, 8u, 1u};
    uint8_t before[512];
    uint32_t moved = 0u;
    uint32_t us;

    stx_file(0u);
    stx_drive(g_stx_end);
    (void)command(0x03u);
    CHECK_EQ(reg(0u) & 0x40u, 0u); /* it can be written */

    /* Two sectors of one number: the next to come by. */
    CHECK_EQ(read_one(1u), 0u);
    us = (stx_wrong(0x10000u, 0u, 512u) == 0u) ? 0u : 8u;
    CHECK_EQ(stx_wrong(0x10000u, us, 512u), 0u);
    CHECK_EQ(read_one(1u), 0u);
    CHECK_EQ(stx_wrong(0x10000u, 8u - us, 512u), 0u);

    /* The bytes come all the same, and then it says they are wrong. */
    CHECK_EQ(read_one(2u), 0x08u);
    CHECK_EQ(stx_wrong(0x10000u, 1u, 512u), 0u);
    CHECK_EQ(dma_address(), 0x10200u);
    us = watch(2u, 16u, 512u);
    CHECK(us >= 17098u * 31u / 32u - 3u && us <= 17098u * 31u / 32u + 3u);
    us = watch(1u, 16u, 512u); /* and one that is as it should be */
    CHECK(us >= 16384u * 31u / 32u - 6u && us <= 16384u * 31u / 32u + 3u);

    /* Bits that are read differently each time: those, and no others. */
    CHECK_EQ(read_one(3u), 0u);
    memcpy(before, &g_ram[0x10000u], sizeof(before));
    for (uint32_t turn = 0u; turn < 8u; turn++) {
        uint32_t wrong = 0u;

        CHECK_EQ(read_one(3u), 0u);
        for (uint32_t i = 0u; i < 512u; i++) {
            wrong += ((g_ram[0x10000u + i] ^ stx_byte(2u, i)) &
                      fuzzy_mask(2u, i)) != 0u;
            moved |= (uint32_t)(g_ram[0x10000u + i] ^ before[i]);
        }
        CHECK_EQ(wrong, 0u);
    }
    CHECK_EQ(moved, 0xF0u);
    CHECK_EQ(read_one(7u), 0u); /* the second mask is the second's */
    moved = 0u;
    for (uint32_t i = 0u; i < 512u; i++) {
        moved +=
            ((g_ram[0x10000u + i] ^ stx_byte(6u, i)) & fuzzy_mask(6u, i)) != 0u;
    }
    CHECK_EQ(moved, 0u);

    CHECK_EQ(read_one(4u), 0x20u); /* a deleted one says so, and is short */
    CHECK_EQ(stx_wrong(0x10000u, 3u, 256u), 0u);
    CHECK_EQ(dma_address(), 0x10100u);
    CHECK_EQ(read_one(5u), 0x10u); /* no data: not found */
    CHECK_EQ(read_one(6u), 0x18u); /* and with its own CRC wrong, both */
    CHECK_EQ(read_one(8u), 0x10u); /* another track's */
    set(1u, 9u);
    CHECK_EQ(read_one(8u), 0u); /* unless that is what is asked for */
    CHECK_EQ(stx_wrong(0x10000u, 7u, 512u), 0u);
    set(1u, 0u);

    /* The IDs, in the order they come by: every one, and what each says. */
    dma(0x10000u, 1u, false);
    for (uint32_t i = 0u; i < 24u; i++) {
        (void)command_dma(0xC0u, false);
        if ((reg(0u) & 8u) != 0u) {
            /* sector 6, whose CRC is wrong: it is one of nine */
            us = (moved == 0u) ? i : us;
            CHECK_EQ(i, us + 9u * moved);
            moved++;
        }
    }
    CHECK(moved >= 2u && moved <= 3u);
    {
        const uint8_t *const p = &g_ram[0x10000u];
        uint32_t i = 0u;

        while (i < 9u && !(p[6u * i + 2u] == 1u && p[6u * i + 5u] == 0u)) {
            i++;
        }
        CHECK(i < 9u);
        for (uint32_t k = 1u; k < sizeof(k_where) - 1u; k++) {
            const uint32_t n = i + k + ((k >= 5u) ? 1u : 0u); /* past the 6 */

            CHECK_EQ(p[6u * n + 2u], k_where[k]);
            CHECK_EQ(p[6u * n + 4u], 0xC5u);
            CHECK_EQ(p[6u * n + 5u], n - i);
        }
    }

    /* The track as it was read, which only the file can know. */
    dma(0x10000u, 13u, false);
    (void)command_dma(0xE0u, false);
    CHECK_EQ(dma_address(), 0x10000u + STX_IMAGE);
    moved = 0u;
    for (uint32_t i = 0u; i < STX_IMAGE; i++) {
        moved += g_ram[0x10000u + i] != image_byte(i);
    }
    CHECK_EQ(moved, 0u);

    /* Which says it is of no bytes: a turn is laid out like any other. */
    le(16u + 16u + 9u * 16u + 2u * 512u + 2u, 0u, 2u);
    dma(0x10000u, 13u, false);
    (void)command_dma(0xE0u, false);
    CHECK_EQ(dma_address(), 0x10000u + 6240u);
    CHECK_EQ(g_ram[0x10000u + 6000u], 0x4Eu);

    /* A track that has no more than its sectors. */
    set(3u, 1u);
    (void)command(0x13u);
    CHECK_EQ(read_one(1u), 0x10u); /* not on this side */
    wb(0xFF8802u, 0x04u);
    CHECK_EQ(read_one(3u), 0u);
    CHECK_EQ(stx_wrong(0x10000u, 22u, 512u), 0u);
    CHECK_EQ(read_one(4u), 0x10u);
    wb(0xFF8802u, 0x05u);

    /* What is written is there to read, in memory. */
    memset(&g_ram[0x11000u], 0xA7, 512u);
    set(3u, 0u);
    (void)command(0x13u);
    dma(0x11000u, 1u, true);
    wr(DMA, 2u, 0x184u);
    wr(FDC, 2u, 7u);
    (void)command_dma(0xA0u, true);
    CHECK_EQ(reg(0u) & 0x7Fu, 0u);
    g_ram[0x11000u] = 0u;
    CHECK_EQ(read_one(4u), 0x20u);
    CHECK_EQ(read_one(7u), 0u);
    CHECK_EQ(g_ram[0x10000u], 0xA7u);
    CHECK_EQ(g_ram[0x101FFu], 0xA7u);

    /* Speed that changes inside a sector: what a file that did not measure
     * it means, by quarters, and then what one that did says. */
    for (uint32_t revision = 0u; revision <= 2u; revision += 2u) {
        static const uint16_t k_block[2][4] = {{508u, 532u, 484u, 508u},
                                               {800u, 400u, 400u, 400u}};

        stx_file((uint8_t)revision);
        stx_drive(g_stx_end);
        (void)command(0x03u);
        set(3u, 2u);
        (void)command(0x13u);
        for (uint32_t q = 0u; q < 4u; q++) {
            const uint32_t want = 7u * k_block[revision / 2u][q];

            us = watch(1u, 128u * q + 16u, 128u * q + 128u);
            CHECK(us >= want - 3u && us <= want + 3u);
        }
        CHECK_EQ(stx_wrong(0x10000u, 0u, 512u), 0u);
    }
}

/*
 * More of the format: tracks of other lengths, several sectors of uneven
 * speed and of several sizes, an image without its sync's place that the
 * sector is part of, and records that say nothing or lie past the last
 * track; and each sector's bytes at the time the file gives them.
 */
static const stx_sector_t k_mixed[] = {
    {0u, 0u, 1u, 2u, 80u, 0u, 0x00u}, /* right behind the index */
    {0u, 0u, 2u, 2u, 8000u, 0u, 0x81u},
    {0u, 0u, 3u, 3u, 14000u, 0u, 0x01u}, /* 1,024 bytes */
    {0u, 0u, 4u, 2u, 24000u, 0u, 0x81u},
    {0u, 0u, 5u, 1u, 30000u, 0u, 0x28u}, /* deleted, its CRC wrong */
    {0u, 0u, 6u, 2u, 36000u, 0u, 0x10u}, /* an ID alone */
};
#define MIXED (sizeof(k_mixed) / sizeof(k_mixed[0]))

static const stx_sector_t k_inside[] = {{1u, 0u, 1u, 2u, 16000u, 0u, 0x01u}};
static const stx_sector_t k_short[] = {{2u, 0u, 1u, 2u, 16000u, 0u, 0u}};
static const stx_sector_t k_least[] = {{4u, 0u, 1u, 2u, 16000u, 0u, 0u}};
static const stx_sector_t k_untimed[] = {{6u, 0u, 1u, 2u, 16000u, 0u, 1u}};
static const stx_sector_t k_empty[] = {{5u, 0u, 1u, 2u, 16000u, 0u, 0x10u}};

static void stx_mixed(void)
{
    memset(g_stx, 0, sizeof(g_stx));
    memcpy(g_stx, "RSY", 4u);
    le(4u, 3u, 2u);
    g_stx[11] = 2u;
    /* a track no drive reaches, and long; and one with nothing at all */
    le(16u, 70000u, 4u);
    le(16u + 8u, 1u, 2u);
    g_stx[16u + 14u] = 0x56u;
    le(70016u, 16u, 4u);
    g_stx[70016u + 14u] = 3u;
    g_stx[10] = 2u;
    g_stx_end = 70032u;
    stx_track(0u, k_mixed, MIXED, NO_IMAGE, 6000u);
    stx_track(1u, k_inside, 1u, IMAGE_ALONE, 6250u);
    stx_track(2u, k_short, 1u, NO_IMAGE, 3999u); /* not a length */
    stx_track(4u, k_least, 1u, NO_IMAGE, 4000u);
    stx_track(6u, k_untimed, 1u, NO_TIMING, 6250u);
    stx_track(5u, k_empty, 1u, NO_IMAGE, 6250u); /* the last in the file */
}

static void to_track(uint32_t track)
{
    set(3u, track);
    (void)command(0x13u);
}

/* The one sector of a track, from its ID's place in the turn: where that
 * is, and how long each sixteen bytes take, in ticks of 4 us. */
static void one_sector(uint32_t sector, uint64_t id, uint32_t turn,
                       uint32_t blocks, uint32_t (*ticks)(uint32_t, uint32_t),
                       uint32_t which)
{
    uint64_t t;

    dma(0x10000u, 2u, false);
    set(2u, sector);
    t = index_pulse() + id + bytes_of(44u, turn);
    start_command(0x80u, false);
    for (uint32_t b = 0u; b < blocks; b++) {
        t +=
            (ticks != NULL) ? ST_US(4u * ticks(which, b)) : bytes_of(16u, turn);
        UNTIL(dma_address() == 0x10010u + 16u * b);
        NEAR(c->cycles, t, 12u + b);
    }
    UNTIL(done());
}

static uint32_t quarters(uint32_t which, uint32_t b)
{
    static const uint8_t k[4] = {127u, 133u, 121u, 127u};

    (void)which;
    return k[b / 8u];
}

static uint32_t eighths(uint32_t which, uint32_t b)
{
    return uneven_ticks(which, b);
}

static void test_stx_mixed(void)
{
    uint32_t wrong = 0u;
    uint32_t to;

    stx_mixed();
    stx_drive(g_stx_end);
    (void)command(0x03u);
    for (uint32_t i = 0u; i < 5u; i++) {
        const stx_sector_t *const k = &k_mixed[i];

        memset(&g_ram[0x10000u], 0, 0x400u);
        one_sector(k->number, bytes_of(k->bits / 8u, 6000u), 6000u,
                   8u << k->size, (k->flags & 1u) != 0u ? eighths : NULL, i);
        wrong = 0u;
        for (uint32_t b = 0u; b < 128u << k->size; b++) {
            wrong +=
                ((g_ram[0x10000u + b] ^ stx_byte(i, b)) &
                 ((k->flags & 0x80u) != 0u ? fuzzy_mask(i, b) : 0xFFu)) != 0u;
        }
        CHECK_EQ(wrong, 0u);
        CHECK_EQ(reg(0u) & 0x7Fu, k->flags & 0x28u);
    }

    /* The track, which the file does not have: from its sectors. */
    (void)fill(0u, 0x4Eu, sizeof(g_want));
    for (uint32_t i = 0u; i < MIXED; i++) {
        const stx_sector_t *const k = &k_mixed[i];
        const uint8_t id[6] = {0u, 0u, k->number, k->size, 0xC5u, (uint8_t)i};
        const uint32_t start = k->bits / 8u; /* of the ID, past its marks */
        uint8_t data[1024];

        for (uint32_t b = 0u; b < sizeof(data); b++) {
            data[b] = stx_byte(i, b);
        }
        to = lay_id((start > 16u) ? start - 16u : 0u, 12u, id, 6u);
        if ((k->flags & 0x10u) == 0u) {
            (void)lay_data(to, (k->flags & 0x20u) != 0u ? 0xF8u : 0xFBu, data,
                           128u << k->size,
                           (k->flags & 0x08u) != 0u ? 0xFFFFu : 0u);
        }
    }
    dma(0x10000u, 13u, false);
    (void)command_dma(0xE0u, false);
    CHECK_EQ(dma_address() - 0x10000u, 6000u);
    CHECK_EQ(track_wrong(6000u), 0u);

    to_track(1u); /* in the image, and timed all the same */
    one_sector(1u, bytes_of(2000u, 6250u), 6250u, 32u, eighths, 0u);
    wrong = 0u;
    for (uint32_t b = 0u; b < 512u; b++) {
        wrong += g_ram[0x10000u + b] != image_byte(2044u + b);
    }
    CHECK_EQ(wrong, 0u);
    dma(0x10000u, 13u, false);
    (void)command_dma(0xE0u, false);
    CHECK_EQ(dma_address() - 0x10000u, 6000u); /* of 6001 */
    wrong = 0u;
    for (uint32_t b = 0u; b < 6000u; b++) {
        wrong += g_ram[0x10000u + b] != image_byte(b);
    }
    CHECK_EQ(wrong, 0u);

    to_track(2u);
    one_sector(1u, bytes_of(2000u, 6250u), 6250u, 32u, NULL, 0u);
    CHECK_EQ(stx_wrong(0x10000u, 0u, 512u), 0u);
    to_track(4u);
    one_sector(1u, bytes_of(2000u, 4000u), 4000u, 32u, NULL, 0u);
    to_track(6u);
    one_sector(1u, bytes_of(2000u, 6250u), 6250u, 32u, quarters, 0u);

    to_track(3u); /* a record of nothing */
    CHECK_EQ(read_one(1u), 0x10u);
    dma(0x10000u, 1u, false);
    (void)command_dma(0xC0u, false);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x10u);
    to_track(5u); /* the file ends with this ID */
    dma(0x10000u, 1u, false);
    for (uint32_t i = 0u; i < 3u; i++) {
        (void)command_dma(0xC0u, false);
        CHECK_EQ(reg(0u) & 0x7Fu, 0u);
    }
    CHECK_EQ(g_ram[0x10000u], 5u);
    CHECK_EQ(g_ram[0x10004u], 0xC5u);
    to_track(0u);
    wb(0xFF8802u, 0x04u); /* side 1 has no track, 86 being no track of it */
    CHECK_EQ(read_one(1u), 0x10u);

    /* More bytes than the DMA was told of, in the middle of a sector: what
     * is written then is zeros. */
    wb(0xFF8802u, 0x05u);
    memset(&g_ram[0x11000u], 0xA7, 1024u);
    dma(0x11000u, 1u, true);
    wr(DMA, 2u, 0x184u);
    wr(FDC, 2u, 3u);
    (void)command_dma(0xA0u, true);
    CHECK_EQ(reg(0u) & 0x7Fu, 0x04u);
    dma(0x10000u, 2u, false);
    set(2u, 3u);
    (void)command_dma(0x80u, false);
    CHECK_EQ(g_ram[0x101FFu], 0xA7u);
    CHECK_EQ(g_ram[0x10200u], 0u);
    CHECK_EQ(g_ram[0x103FFu], 0u);

    /* What is not one: too short to say, or of another version. */
    stx_drive(16u);
    CHECK_EQ(s->fdc.drive[0].pasti, true);
    stx_drive(15u);
    CHECK_EQ(s->fdc.drive[0].pasti, false);
    g_stx[4] = 4u;
    stx_drive(512u);
    CHECK_EQ(s->fdc.drive[0].pasti, false);
    drive(false);
    g_disk[0][4] = 3u; /* a boot sector may have a 3 there */
    g_disk[0][5] = 0u;
    fresh(NULL);
    CHECK_EQ(s->fdc.drive[0].pasti, false);
    CHECK_EQ(s->fdc.drive[0].tracks, 80u);
}

/*
 * What a file says is where to look, and it may say anything: cut short at
 * every length, and with bytes changed at random, each asked for a sector,
 * the IDs and the track. The sanitizers are what fails here.
 */
static void ask_all(void)
{
    static const uint8_t k_commands[] = {0x0Bu, 0x88u, 0xC8u, 0xE8u,
                                         0xA8u, 0x5Bu, 0x98u, 0xF8u};

    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x05u);
    for (uint32_t i = 0u; i < sizeof(k_commands); i++) {
        const bool write =
            (k_commands[i] & 0xE0u) == 0xA0u || k_commands[i] == 0xF8u;

        dma(0x10000u, 2u, write);
        wr(DMA, 2u, write ? 0x184u : 0x84u);
        wr(FDC, 2u, 1u + i);
        wr(DMA, 2u, write ? 0x180u : 0x80u);
        wr(FDC, 2u, k_commands[i]);
        later(((k_commands[i] & 0xE0u) == 0xE0u ? 2u : 1u) * (uint64_t)TURN);
        wr(FDC, 2u, 0xD0u);
    }
}

static void test_stx_damaged(void)
{
    uint32_t r = 2463534242u;
    uint32_t reads = 0u;

    g_io.show_every = 1000u; /* no pictures: this is minutes of the machine */
    stx_file(2u);
    for (uint32_t size = 1u; size < g_stx_end;
         size += (size < 200u) ? 13u : 631u) {
        stx_file(2u);
        stx_drive(size);
        ask_all();
    }
    for (uint32_t i = 0u; i < 300u; i++) {
        stx_file((i & 1u) != 0u ? 2u : 0u);
        for (uint32_t k = 0u; k < 6u; k++) {
            r ^= r << 13;
            r ^= r >> 17;
            r ^= r << 5;
            /* mostly in the first track's record, which says the most */
            g_stx[(r >> 8) % ((k < 4u) ? 180u : g_stx_end)] = (uint8_t)r;
        }
        stx_drive(g_stx_end);
        ask_all();
        reads += s->fdc.reads;
    }
    CHECK(reads > 100u); /* they were still disks */
    g_io.show_every = 0u;
    memset(g_io.floppy, 0, sizeof(g_io.floppy));
}

/* A disk changed for another: none for a second, which the system sees as
 * the write protection coming and going. */
static uint64_t g_change_at;

static bool new_disk(void *ctx, uint64_t frame, unsigned *which,
                     emu_media_t *disk)
{
    CHECK(ctx == &g_change_at);
    if (frame != g_change_at) {
        return false;
    }
    *which = 0u;
    disk->data = g_disk[1];
    disk->size = sizeof(g_disk[1]);
    disk->read_only = false;
    return true;
}

static void test_change_disk(void)
{
    g_io.new_disk = new_disk;
    g_io.disk_ctx = &g_change_at;
    g_change_at = 100u;
    drive(false);
    (void)command(0x03u);
    CHECK_EQ(read_one(9u), 0u);
    CHECK_EQ(g_ram[0x10003u], g_disk[0][8u * 512u + 3u]);
    CHECK_EQ(reg(0u) & 0x40u, 0u);
    while (s->video.frames < 101u) {
        later(1000u);
    }
    CHECK_EQ(read_one(9u), 0x10u);
    (void)command(0x0Bu); /* the sensor is a type I command's to see */
    CHECK_EQ(reg(0u) & 0x40u, 0u); /* that was more than a second */
    CHECK_EQ(read_one(9u), 0u);
    CHECK_EQ(g_ram[0x10003u], g_disk[1][8u * 512u + 3u]);

    g_change_at = s->video.frames + 2u;
    while (s->video.frames < g_change_at + 1u) {
        later(1000u);
    }
    CHECK_EQ(done(), false); /* it was doing nothing, and has nothing to say */
    (void)command(0x0Bu);
    CHECK_EQ(reg(0u) & 0x40u, 0x40u);
    later(ST_MS(1000u));
    CHECK_EQ(reg(0u) & 0x40u, 0u);

    /* Taken out while its sectors are being read. */
    dma(0x10000u, 9u, false);
    set(2u, 1u);
    (void)index_pulse();
    start_command(0x90u, false);
    g_change_at = s->video.frames + 3u;
    while (s->video.frames < g_change_at) {
        CHECK_EQ(done(), false);
        later(1000u);
    }
    later(1000u);
    CHECK_EQ(done(), true);
    CHECK_EQ(rd(FDC, 2u) & 0x7Fu, 0x14u);
    g_io.new_disk = NULL;
    memset(g_io.floppy, 0, sizeof(g_io.floppy));
}

/* That a disk is written on is said once, of that disk, and before the
 * first of its bytes is. */
static struct {
    uint32_t times[2];
    uint32_t others;
    uint32_t late; /* a byte that had already changed */
    uint8_t was[2][16];
} g_told;

#define TOLD_AT 512u /* track 0, side 0, sector 2 */

static void disk_written(void *ctx, const emu_media_t *disk)
{
    CHECK(ctx == &g_change_at);
    for (uint32_t d = 0u; d < 2u; d++) {
        if (disk->data == g_disk[d]) {
            CHECK_EQ(disk->size, sizeof(g_disk[d]));
            g_told.times[d]++;
            g_told.late +=
                memcmp(&disk->data[TOLD_AT], g_told.was[d], 16u) != 0;
            return;
        }
    }
    g_told.others++;
}

static void write_two(uint32_t v)
{
    memset(&g_ram[0x11000u], (int)v, 512u);
    dma(0x11000u, 1u, true);
    wr(DMA, 2u, 0x184u);
    wr(FDC, 2u, 2u);
    (void)command_dma(0xA0u, true);
}

/* What goes out with the pictures, for a light, since the last time. */
static uint32_t lit(uint32_t which)
{
    const uint32_t n = g_shown;
    uint32_t did = 0u;

    while (g_shown == n) {
        later(1000u);
    }
    for (uint32_t i = EMU_FB_DRIVE_TURNS; i <= EMU_FB_DRIVE_WRITES; i++) {
        did |= (g_lit[which][i] != 0u) ? 1u << i : 0u;
    }
    CHECK_EQ(g_lit[which ^ 1u][EMU_FB_DRIVE_IDLE], g_shown);
    g_shown = 0u;
    memset(g_lit, 0, sizeof(g_lit));
    return did;
}

#define TURNED (1u << EMU_FB_DRIVE_TURNS)
#define READ (1u << EMU_FB_DRIVE_READS)
#define WROTE (1u << EMU_FB_DRIVE_WRITES)

static void test_drive_lights(void)
{
    static const uint32_t k_port[2] = {0x05u, 0x03u};

    for (uint32_t d = 0u; d < 2u; d++) {
        drive(false);
        later(1000u);
        g_shown = 0u;
        memset(g_lit, 0, sizeof(g_lit));
        wb(0xFF8802u, k_port[d]);
        CHECK_EQ(lit(d), 0u);
        s->fdc.drive[d].head = 5u;
        /* up to speed first, which is six turns: 60 pictures */
        start_command(0x03u, false);
        later(6u * (uint64_t)TURN - 1000u);
        CHECK(g_lit[d][EMU_FB_DRIVE_TURNS] >= 59u);
        CHECK_EQ(lit(d), TURNED | READ);
        later(ST_MS(40u));
        CHECK_EQ(lit(d), TURNED);
        /* a step, which is over before the picture is */
        (void)command(0x53u);
        CHECK_EQ(lit(d), READ);
        (void)command(0x73u);
        (void)command(0x03u);
        CHECK_EQ(lit(d), READ);
        CHECK_EQ(lit(d), TURNED);
        /* a sector and an address; and nine sectors, in each picture of two turns */
        CHECK_EQ(read_one(3u), 0u);
        CHECK(g_lit[d][EMU_FB_DRIVE_READS] > 0u);
        CHECK_EQ(g_lit[d][EMU_FB_DRIVE_TURNS], 0u);
        CHECK_EQ(lit(d), READ);
        dma(0x10000u, 9u, false);
        set(2u, 1u);
        (void)index_pulse();
        CHECK_EQ(lit(d), TURNED);
        start_command(0x90u, false);
        later((uint64_t)TURN - 1000u);
        CHECK(g_shown >= 9u);
        CHECK_EQ(lit(d), READ);
        CHECK_EQ(done(), false);
        set(0u, 0xD0u); /* in the middle of a picture */
        CHECK_EQ(lit(d), READ);
        CHECK_EQ(lit(d), TURNED);
        /* what changes the file: a sector, one marked as deleted, a track */
        write_two(0x5Au);
        CHECK_EQ(lit(d), WROTE);
        dma(0x11000u, 1u, true);
        (void)command_dma(0xA1u, true);
        CHECK_EQ(lit(d), WROTE);
        dma(0x10000u, 13u, true);
        (void)command_dma(0xF0u, true);
        CHECK_EQ(lit(d), WROTE);
        /* what the disk refuses is not one */
        s->fdc.drive[d].disk.read_only = true;
        CHECK_EQ(lit(d), TURNED);
        write_two(0xA5u);
        CHECK_EQ(lit(d), READ);
        /* ten turns later the motor stops; and it is the drive that is chosen
         * which is told of */
        later(9u * (uint64_t)TURN);
        CHECK_EQ(lit(d), TURNED);
        later(2u * (uint64_t)TURN);
        CHECK_EQ(lit(d), TURNED);
        CHECK_EQ(lit(d), 0u);
        wb(0xFF8802u, 0x07u);
        (void)command(0x0Bu);
        CHECK_EQ(lit(d), 0u);
        CHECK_EQ(lit(d ^ 1u), 0u);
        /* nor is there a light on a drive that is not there */
        s->fdc.drive[d].present = false;
        wb(0xFF8802u, k_port[d]);
        (void)command(0x0Bu);
        CHECK_EQ(lit(d), 0u);
    }
    memset(g_io.floppy, 0, sizeof(g_io.floppy));
}

static void test_told_of_writing(void)
{
    g_io.new_disk = new_disk;
    g_io.disk_written = disk_written;
    g_io.disk_ctx = &g_change_at;
    g_change_at = ~(uint64_t)0u;
    drive(false);
    memset(&g_told, 0, sizeof(g_told));
    memcpy(g_told.was[0], &g_disk[0][TOLD_AT], 16u);
    memcpy(g_told.was[1], &g_disk[1][TOLD_AT], 16u);
    (void)command(0x03u);
    CHECK_EQ(read_one(2u), 0u);
    dma(0x10000u, 13u, false);
    (void)command_dma(0xE0u, false); /* reading is not writing */
    CHECK_EQ(g_told.times[0], 0u);
    dma(0x11000u, 1u, true);
    wr(DMA, 2u, 0x184u);
    wr(FDC, 2u, 10u);
    (void)command_dma(0xA0u, true); /* nor is what found no sector */
    CHECK_EQ(reg(0u) & 0x10u, 0x10u);
    CHECK_EQ(g_told.times[0], 0u);

    write_two(0x5Au);
    CHECK_EQ(g_disk[0][TOLD_AT], 0x5Au);
    CHECK_EQ(g_told.times[0], 1u);
    write_two(0x5Bu);
    CHECK_EQ(g_disk[0][TOLD_AT], 0x5Bu);
    CHECK_EQ(g_told.times[0], 1u); /* once is enough */

    wb(0xFF8800u, 14u);
    wb(0xFF8802u, 0x03u); /* the other drive has another disk */
    (void)command(0x03u);
    write_two(0x5Cu);
    CHECK_EQ(g_disk[1][TOLD_AT], 0x5Cu);
    CHECK_EQ(g_told.times[1], 1u);
    CHECK_EQ(g_told.times[0], 1u);
    wb(0xFF8802u, 0x05u);

    /* A disk put in is another, were it the same; and a format writes. */
    memcpy(g_told.was[1], &g_disk[1][TOLD_AT], 16u);
    g_change_at = s->video.frames + 2u;
    while (s->video.frames < g_change_at + 80u) {
        later(1000u);
    }
    memset(&g_ram[0x10000u], 0x4E, 0x3000u);
    (void)send_sector(60u, 0u, 0u, 2u, 0xA2u);
    dma(0x10000u, 13u, true);
    (void)command_dma(0xF0u, true);
    CHECK_EQ(g_disk[1][TOLD_AT], 0xA2u);
    CHECK_EQ(g_told.times[1], 2u);
    CHECK_EQ(g_told.times[0], 1u);

    drive(true); /* and one that cannot be written is not */
    write_two(0x5Du);
    CHECK_EQ(g_told.times[0], 1u);
    CHECK_EQ(g_told.others, 0u);
    CHECK_EQ(g_told.late, 0u);

    g_io.disk_written = NULL; /* and nobody need be asking */
    drive(false);
    (void)command(0x03u);
    write_two(0x5Eu);
    CHECK_EQ(g_disk[0][TOLD_AT], 0x5Eu);
    g_io.new_disk = NULL;
    memset(g_io.floppy, 0, sizeof(g_io.floppy));
}

/* ------------------------------------------------------------------ */
/* The sound                                                           */
/* ------------------------------------------------------------------ */

static int16_t g_pcm[96000];
static uint32_t g_npcm;

static void audio(void *ctx, const int16_t *pairs, uint32_t n)
{
    CHECK(ctx == &g_npcm);
    for (uint32_t i = 0u; i < n; i++) {
        CHECK_EQ(pairs[2u * i], pairs[2u * i + 1u]);
        if (g_npcm < sizeof(g_pcm) / sizeof(g_pcm[0])) {
            g_pcm[g_npcm] = pairs[2u * i];
        }
        g_npcm++;
    }
}

static void psg(uint32_t r, uint32_t v)
{
    wb(0xFF8800u, r);
    wb(0xFF8802u, v);
}

static void sound(void)
{
    g_io.audio = audio;
    g_io.audio_ctx = &g_npcm;
    g_io.audio_hz = 48000u;
    fresh(NULL);
    g_npcm = 0u;
}

static void listen(uint32_t ms)
{
    g_npcm = 0u;
    s->psg.have = 0u;
    later(ST_MS(ms));
    st_psg_run(s);
    st_psg_flush(s);
}

static uint32_t rises(void)
{
    uint32_t n = 0u;
    bool low = false;

    for (uint32_t i = 0u; i < g_npcm; i++) {
        if (g_pcm[i] < -200) {
            low = true;
        } else if (low && g_pcm[i] > 200) {
            low = false;
            n++;
        }
    }
    return n;
}

static int32_t swing(uint32_t from, uint32_t to)
{
    int32_t low = 32767;
    int32_t high = -32768;

    for (uint32_t i = from; i < to; i++) {
        low = (g_pcm[i] < low) ? g_pcm[i] : low;
        high = (g_pcm[i] > high) ? g_pcm[i] : high;
    }
    return high - low;
}

/* Tones: a sixteenth of 2 MHz over the period; volumes 3 dB apart. */
static void test_tones(void)
{
    int32_t loud;
    int32_t half;

    sound();
    CHECK_EQ(swing(0u, g_npcm), -65535); /* nothing made until time passes */
    listen(100u);
    CHECK(g_npcm >= 4799u && g_npcm <= 4801u);
    CHECK_EQ(swing(0u, g_npcm), 0);

    for (uint32_t ch = 0u; ch < 3u; ch++) {
        sound();
        psg(2u * ch, 284u & 0xFFu); /* A: 441.3 Hz on this crystal */
        psg(2u * ch + 1u, 284u >> 8);
        psg(7u, 0x3Fu ^ (1u << ch));
        psg(8u + ch, 15u);
        listen(1000u);
        CHECK(rises() >= 440u && rises() <= 442u);
        loud = swing(24000u, g_npcm);
        CHECK(loud >= 10780 && loud <= 11100); /* it leans: the capacitor */
        psg(8u + ch, 13u); /* two down is half */
        listen(500u);
        half = swing(12000u, g_npcm);
        CHECK(half >= loud / 2 - 40 && half <= loud / 2 + 40);
        psg(8u + ch, 0u);
        listen(500u);
        CHECK(swing(12000u, g_npcm) <= 1);
        psg(8u + ch, 15u);
        psg(7u, 0x3Fu); /* neither tone nor noise: it is held, not silent */
        listen(500u);
        CHECK(swing(12000u, g_npcm) <= 60);
        psg(2u * ch + 1u, 0u); /* an octave and a half up, of 12 bits */
        psg(7u, 0x3Fu ^ (1u << ch));
        listen(1000u);
        CHECK(rises() >= 4470u && rises() <= 4477u); /* 28: 4476 */
    }
}

/* A sound that is a register written: each write where it was in time. */
static void test_samples(void)
{
    uint32_t wrong = 0u;

    sound();
    psg(7u, 0x3Fu);
    psg(8u, 0u);
    listen(10u);
    g_npcm = 0u;
    for (uint32_t i = 0u; i < 480u; i++) { /* a square of ten samples */
        psg(8u, ((i / 5u) & 1u) != 0u ? 0u : 15u);
        later(ST_HZ / 48000u);
    }
    st_psg_run(s);
    st_psg_flush(s);
    CHECK(g_npcm >= 478u && g_npcm <= 481u);
    for (uint32_t i = 6u; i + 1u < g_npcm; i++) {
        const bool step = (g_pcm[i] > g_pcm[i - 1u] + 1000) ||
                          (g_pcm[i] < g_pcm[i - 1u] - 1000);

        /* a step is one sample, or two where it falls inside one */
        wrong += step && (i % 5u > 1u && i % 5u < 4u);
    }
    CHECK_EQ(wrong, 0u);
    CHECK(rises() >= 40u);
}

/* The ten shapes of the data sheet's figure, as where the level is at four
 * points of the first four ramps: L or H, and where it moves, / or \. */
static void test_envelopes(void)
{
    static const char *const k_shapes[16] = {
        "\\LLL", "\\LLL", "\\LLL",    "\\LLL", "/LLL",   "/LLL",
        "/LLL",  "/LLL",  "\\\\\\\\", "\\LLL", "\\/\\/", "\\HHH",
        "////",  "/HHH",  "/\\/\\",   "/LLL"};

    sound();
    psg(7u, 0x3Fu);
    psg(8u, 0x1Fu); /* the envelope's, whatever the four bits say */
    psg(11u, 0xE8u); /* 1000: a ramp is 32000 ticks, 127.7 ms */
    psg(12u, 0x03u);
    for (uint32_t shape = 0u; shape < 16u; shape++) {
        const uint64_t t = c->cycles;

        CHECK_EQ(strlen(k_shapes[shape]), 4u);
        psg(13u, shape);
        for (uint32_t ramp = 0u; ramp < 4u; ramp++) {
            uint32_t v[2];

            for (uint32_t i = 0u; i < 2u; i++) {
                /* at an eighth and at seven eighths of it */
                at(t + 32000u * 32u * ramp + 32000u * 4u * (1u + 6u * i));
                g_npcm = 0u;
                st_psg_run(s);
                s->psg.have = 0u;
                later(3000u);
                /* what comes out, without what the capacitor takes */
                st_psg_run(s);
                v[i] = (uint32_t)(s->psg.out[2u * (s->psg.have - 1u)] +
                                  s->psg.level / 256);
            }
            switch (k_shapes[shape][ramp]) {
            case '/':
                CHECK(v[0] < 200u && v[1] > 4000u);
                break;
            case '\\':
                CHECK(v[0] > 4000u && v[1] < 200u);
                break;
            case 'H':
                CHECK(v[0] > 10700u && v[1] > 10700u);
                break;
            default:
                CHECK_EQ(v[0], 0u);
                CHECK_EQ(v[1], 0u);
                break;
            }
        }
    }
    /* The levels, one by one: 32 to a ramp, four to a halving. */
    for (uint32_t shape = 8u; shape < 16u; shape += 2u) {
        uint64_t t;

        psg(13u, shape);
        t = c->cycles;
        for (uint32_t n = 0u; n < 32u * 6u; n++) {
            const bool up = ((shape & 4u) != 0u) !=
                            ((shape & 2u) != 0u && (n / 32u) % 2u == 1u);
            const uint32_t want = up ? n % 32u : 31u - n % 32u;
            static const double k_quarter[4] = {1.0, 1.189207115, 1.414213562,
                                                1.681792831};
            const double level =
                (want == 0u) ? 0.0
                             : 10780.0 * k_quarter[(want + 1u) % 4u] /
                                   (double)(1u << (8u - (want + 1u) / 4u));
            int32_t got;

            at(t + 32u * (1000u * n + 500u));
            st_psg_run(s);
            s->psg.have = 0u;
            later(400u);
            st_psg_run(s);
            got = s->psg.out[2u * (s->psg.have - 1u)] + s->psg.level / 256;
            CHECK(got >= (int32_t)level - 1 && got <= (int32_t)level + 2);
        }
    }
    /* Its shortest: a ramp is 32 ticks of 250 kHz, 0 the same as 1. */
    psg(13u, 8u);
    for (uint32_t p = 0u; p <= 4u; p++) {
        const uint32_t want = 250664u / 32u / ((p != 0u) ? p : 1u);

        psg(11u, p);
        psg(12u, 0u);
        listen(1000u);
        CHECK(rises() + 10u >= want && rises() <= want + 10u);
    }
    /* Written with what it already has, it begins again. */
    psg(13u, 13u);
    later(ST_MS(300u));
    psg(13u, 13u);
    st_psg_run(s);
    CHECK_EQ(s->psg.step, 0u);
}

/* Seventeen bits that come round after 131071 steps, a prime, so not
 * before; a step is sixteen of its clock's periods over the register. */
static void test_noise(void)
{
    uint32_t ones = 0u;
    uint32_t n[2];
    bool early = false;

    sound();
    psg(6u, 1u);
    psg(7u, 0x37u);
    psg(8u, 15u);
    st_psg_run(s);
    s->psg.shift = 1u;
    s->psg.noise = 0u;
    s->psg.at = c->cycles;
    for (uint32_t i = 0u; i < 131071u; i++) {
        later(64u);
        st_psg_run(s);
        ones += s->psg.shift & 1u;
        early = early || (s->psg.shift == 1u && i != 131070u);
    }
    CHECK_EQ(s->psg.shift, 1u);
    CHECK(!early);
    CHECK_EQ(ones, 65536u); /* which is what every such sequence has */
    for (uint32_t i = 0u; i < 2u; i++) {
        psg(6u, (i == 0u) ? 15u : 30u);
        listen(1000u);
        n[i] = rises();
    }
    CHECK(n[0] > 1700u && n[0] < 2500u); /* a quarter of 8355 steps */
    CHECK(n[1] > n[0] * 9u / 20u && n[1] < n[0] * 11u / 20u);

    /* Each channel's own switch lets it in. */
    for (uint32_t i = 0u; i < 3u; i++) {
        psg(7u, 0x3Fu & ~(8u << i));
        for (uint32_t k = 0u; k < 3u; k++) {
            for (uint32_t v = 0u; v < 3u; v++) {
                psg(8u + v, (v == k) ? 15u : 0u);
            }
            listen(200u); /* what held the level before is forgotten */
            listen(100u);
            CHECK_EQ(rises() > 50u, i == k);
        }
    }

    /* More than there is room for is given as it fills. */
    listen(100u);
    g_npcm = 0u;
    c->cycles += ST_MS(60u); /* with no frame to ask for it */
    st_psg_run(s);
    CHECK_EQ(g_npcm, 2048u);
    CHECK(s->psg.have > 800u && s->psg.have < 850u);

    /* Nobody listening, or at no rate: nothing is made. */
    for (uint32_t i = 0u; i < 2u; i++) {
        g_io.audio = (i == 0u) ? NULL : audio;
        g_io.audio_hz = (i == 0u) ? 48000u : 0u;
        fresh(NULL);
        g_npcm = 0u;
        psg(8u, 15u);
        later(ST_MS(50u));
        st_psg_run(s);
        CHECK_EQ(s->psg.have, 0u);
        CHECK_EQ(g_npcm, 0u);
    }
    g_io.audio = NULL;
    g_io.audio_hz = 0u;
}

/* ------------------------------------------------------------------ */
/* The rest                                                            */
/* ------------------------------------------------------------------ */

static void test_psg(void)
{
    static const uint8_t k_bits[16] = {0xFFu, 0x0Fu, 0xFFu, 0x0Fu, 0xFFu, 0x0Fu,
                                       0x1Fu, 0xFFu, 0x1Fu, 0x1Fu, 0x1Fu, 0xFFu,
                                       0xFFu, 0x0Fu, 0xFFu, 0xFFu};

    fresh(NULL);
    for (uint32_t i = 0u; i < 16u; i++) { /* the ports' pins are pulled up */
        wb(0xFF8800u, i);
        CHECK_EQ(rb(0xFF8800u), (i < 14u) ? 0u : 0xFFu);
        CHECK_EQ(rb(0xFF8802u), 0xFFu); /* to write to, not to read */
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        wb(0xFF8800u, i);
        wb(0xFF8802u, 0xFFu);
        CHECK_EQ(rb(0xFF8800u), k_bits[i]);
        wb(0xFF8802u, i);
        CHECK_EQ(rb(0xFF8800u), i & k_bits[i]);
    }
    wb(0xFF8800u, 5u);
    CHECK_EQ(rb(0xFF8800u), 5u);
    CHECK_EQ(rb(0xFF8804u), 5u); /* four bytes, over and over */
    wb(0xFF88FCu, 6u);
    CHECK_EQ(rb(0xFF8800u), 6u);
    wb(0xFF8800u, 0x10u); /* there is no such one */
    wb(0xFF8802u, 0x77u);
    CHECK_EQ(rb(0xFF8800u), 0xFFu);
    wb(0xFF8800u, 0u);
    CHECK_EQ(rb(0xFF8800u), 0u);
}

/* The lines nothing moves: carrier and clear to send, no ring, no printer,
 * and the monitor. */
static void test_lines(void)
{
    fresh(NULL);
    CHECK_EQ(rb(0xFFFA01u), 0xF9u);
    fresh("monitor=mono");
    CHECK_EQ(rb(0xFFFA01u), 0x79u);
}

/* The MFP's clock is its own crystal: 2457600 Hz against 8021247. */
static void test_mfp_time(void)
{
    uint64_t t;

    fresh(NULL);
    wb(0xFFFA07u, 0x20u);
    wb(0xFFFA13u, 0x20u);
    wb(0xFFFA17u, 0x40u);
    t = c->cycles;
    wb(0xFFFA1Fu, 192u);
    wb(0xFFFA19u, 6u); /* by 100: 7.8125 ms, which is 62666.0 cycles */
    at(t + 62600u);
    CHECK_EQ(rb(0xFFFA0Bu) & 0x20u, 0u);
    at(t + 62680u);
    CHECK_EQ(rb(0xFFFA0Bu) & 0x20u, 0x20u);
    CHECK_EQ(vector_taken(5u), 0x4Du);
    /* a hundred of them on, it is not a hundred errors late */
    at(t + 100u * 62666u - 60u);
    wb(0xFFFA0Bu, 0xDFu);
    at(t + 100u * 62666u + 60u);
    CHECK_EQ(rb(0xFFFA0Bu) & 0x20u, 0x20u);
}

static void test_serial(void)
{
    static const char k_in[] = "ab";

    fresh(NULL);
    wb(0xFFFA29u, 0x88u); /* by 16, 8 bits, one stop */
    wb(0xFFFA25u, 1u);
    wb(0xFFFA1Du, 1u); /* timer D by 4: 19200 baud */
    wb(0xFFFA2Bu, 1u);
    wb(0xFFFA2Du, 1u);
    CHECK_EQ(rb(0xFFFA2Du) & 0x80u, 0x80u);
    wb(0xFFFA2Fu, 'S');
    later(ST_MS(1u));
    CHECK_EQ(g_nsent, 1u);
    CHECK_EQ(g_sent[0], 'S');
    wb(0xFFFA2Fu, 'T');
    later(ST_MS(1u));
    CHECK_EQ(g_nsent, 2u);
    CHECK_EQ(g_sent[1], 'T');

    /* and what is typed comes in, as the machine runs */
    g_typed = k_in;
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t n = 0u;

        while ((rb(0xFFFA2Bu) & 0x80u) == 0u && n < 50000u) {
            (void)atari_st_frontend.run((emu_cpu_t *)(void *)c, 100u, NULL);
            n += 100u;
        }
        CHECK_EQ(rb(0xFFFA2Fu), (uint8_t)k_in[i]);
    }
}

static uint32_t g_slept;

static void sleep_us(uint32_t us)
{
    g_slept += us;
}

/*
 * The run hook: a budget kept, a frame at most, STOP as time that passes
 * and not instructions, and a STOP that nothing can end as the end.
 */
static void test_run(void)
{
    const emu_cpu_ops_t *const ops = &atari_st_frontend;
    emu_cpu_t *const cpu = ops->instance(0u);
    uint64_t t;
    uint32_t n;
    uint32_t us;

    fresh(NULL);
    wb(0xFF8001u, 5u);
    t = c->cycles; /* the 40 of the processor's own start */
    CHECK_EQ64(t, 40u);
    CHECK_EQ(ops->run(cpu, 100u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(n, 100u);
    CHECK_EQ64(c->cycles - t, 1200u); /* bra.s is 10, and starts on a fourth */
    n = 0u;
    CHECK_EQ(ops->run(cpu, 1000000u, &n), EMU_RUN_BUDGET);
    CHECK_EQ64(s->video.frames, 1u);
    CHECK(c->cycles >= NTSC_FRAME && c->cycles < NTSC_FRAME + 12u);
    CHECK_EQ(n, (NTSC_FRAME - 40u + 11u) / 12u - 100u);

    wr(0x2000u, 2u, 0x4E72u); /* stop #$2500 */
    wr(0x2002u, 2u, 0x2500u);
    wr(0x2004u, 2u, 0x60FEu);
    c->pc = 0x2000u;
    t = c->cycles;
    CHECK_EQ(ops->run(cpu, 1000000u, &n), EMU_RUN_BUDGET);
    CHECK_EQ(n, 1u);
    CHECK_EQ64(s->video.frames, 2u);
    CHECK(c->cycles - t <= NTSC_FRAME + 4u &&
          c->cycles - t >= NTSC_FRAME - 24u);
    c->state = EMU_STATE_RUNNING;
    c->attn.why.state = 0u;
    wr(0x2002u, 2u, 0x2700u);
    c->pc = 0x2000u;
    CHECK_EQ(ops->run(cpu, 1000000u, &n), EMU_RUN_WFI);
    CHECK_EQ(n, 1u);

    /* The wall's clock, kept once a frame; without one, or without a way
     * to wait, it does not. */
    g_io.sleep_us = sleep_us;
    fresh(NULL);
    g_slept = 0u;
    us = 5000000u;
    ops->set_time(cpu, us);
    (void)ops->run(cpu, 1000000u, &n);
    CHECK_EQ(g_slept, 0u); /* the first says when it began */
    (void)ops->run(cpu, 1000000u, &n);
    CHECK(g_slept >= 16650u && g_slept <= 16660u); /* a frame, in us */
    g_slept = 0u;
    ops->set_time(cpu, us + 16656u + 10000u);
    (void)ops->run(cpu, 1000000u, &n);
    CHECK(g_slept >= 6640u && g_slept <= 6664u);
    g_slept = 0u;
    ops->set_time(cpu, us + 1000000u); /* a second away: it is let off */
    (void)ops->run(cpu, 1000000u, &n);
    CHECK_EQ(g_slept, 0u);
    (void)ops->run(cpu, 1000000u, &n);
    CHECK(g_slept >= 16650u && g_slept <= 16660u);
    g_io.sleep_us = NULL;
}

/* ------------------------------------------------------------------ */
/* The blitter                                                         */
/* ------------------------------------------------------------------ */

#define BLIT 0xFF8A00u
#define FORM_W 256 /* pixels, and FORM_H lines: a plane of the picture */
#define FORM_H 64
#define PITCH (FORM_W / 8)
#define FORM_BYTES ((uint32_t)(PITCH * FORM_H))
#define SRC_FORM 0x20000u
#define DST_FORM 0x30000u

static uint32_t g_random;

/* A long word, as a 68000 has it from its bus: in two. */
static uint32_t rl(uint32_t addr)
{
    const uint32_t high = rd(addr, 2u);

    return (high << 16) | rd(addr + 2u, 2u);
}

static void wl(uint32_t addr, uint32_t v)
{
    wr(addr, 2u, v >> 16);
    wr(addr + 2u, 2u, v & 0xFFFFu);
}

static uint32_t below(uint32_t n)
{
    g_random ^= g_random << 13;
    g_random ^= g_random >> 17;
    g_random ^= g_random << 5;
    return (g_random >> 7) % n;
}

/* A machine whose memory is where it says, as its ROM would leave it. */
static void with_memory(const char *options)
{
    fresh(options);
    wb(0xFF8001u, 5u); /* two banks of 512 KB */
    CHECK(!s->aliased);
}

/* The clock runs until it is done. How long it took, from its first turn. */
static uint64_t blitted(void)
{
    const uint64_t from = c->cycles + 1u;

    while ((rb(BLIT + 0x3Cu) & 0x80u) != 0u) {
        if (c->deadline > c->cycles) {
            c->cycles = c->deadline;
        }
        s->leave = false;
        st_events(s);
    }
    return c->cycles - from;
}

static void test_blit_registers(void)
{
    /* what each word keeps of FFFF: the manual's map */
    static const uint16_t k[32] = {
        0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu,
        0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu,
        0xFFFEu, 0xFFFEu, 0x00FFu, 0xFFFEu, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFEu,
        0xFFFEu, 0x00FFu, 0xFFFEu, 0xFFFFu, 0xFFFFu, 0x030Fu, 0x6FCFu, 0x0000u};
    uint32_t v;

    fresh(NULL);
    CHECK_EQ(load(BLIT, 2u, &v), EMU_FAULT_LOAD); /* how it is looked for */
    CHECK_EQ(emu_bus_write_slow(&g_bus, BLIT + 0x3Cu, 1u, 0u), EMU_FAULT_STORE);
    for (uint32_t m = 0u; m < 2u; m++) {
        fresh((m == 0u) ? "blitter" : "model=ste");
        for (uint32_t i = 0u; i < 32u; i++) {
            CHECK_EQ(rd(BLIT + 2u * i, 2u), 0u);
        }
        for (uint32_t i = 0u; i < 32u; i++) { /* but BUSY, which would go */
            wr(BLIT + 2u * i, 2u, (i == 30u) ? 0x7FFFu : 0xFFFFu);
        }
        for (uint32_t i = 0u; i < 32u; i++) {
            CHECK_EQ(rd(BLIT + 2u * i, 2u), k[i]);
            CHECK_EQ(rb(BLIT + 2u * i), k[i] >> 8);
            CHECK_EQ(rb(BLIT + 2u * i + 1u), k[i] & 0xFFu);
        }
        /* a byte is for the last four alone */
        for (uint32_t i = 0u; i < 0x3Au; i++) {
            wb(BLIT + i, 0x55u);
        }
        for (uint32_t i = 0u; i < 29u; i++) {
            CHECK_EQ(rd(BLIT + 2u * i, 2u), k[i]);
        }
        wb(BLIT + 0x3Au, 2u);
        wb(BLIT + 0x3Bu, 3u);
        wb(BLIT + 0x3Cu, 5u);
        wb(BLIT + 0x3Du, 0x89u);
        CHECK_EQ(rl(BLIT + 0x3Au), 0x02030589u);
        CHECK_EQ(load(BLIT + 0x40u, 2u, &v), EMU_FAULT_LOAD);
        c->reset_out(c->reset_ctx);
        CHECK_EQ(rl(BLIT + 0x3Au), 0u);
        CHECK_EQ(rd(BLIT, 2u), 0u);
    }
}

static uint32_t form_bit(const uint8_t *form, int32_t x, int32_t y)
{
    return ((uint32_t)form[y * PITCH + (x >> 3)] >> (7 - (x & 7))) & 1u;
}

/*
 * Rectangles, by the pixel: what each is afterwards is worked out from
 * where it came from, and no register comes into it but the halftone's
 * line. The registers are set up as the manual's example does, and also
 * from right to left, for which it has no table: a line starts with an
 * extra read if its first word needs bits of two, and ends without one if
 * its last word needs none of what would be read.
 */
static void test_blit_rectangles(void)
{
    static uint8_t src[FORM_BYTES];
    static uint8_t dst[FORM_BYTES];
    uint32_t seen = 0u; /* the kinds there were, below */

    with_memory("blitter");
    g_random = 0x2F6E2B1u;
    for (uint32_t n = 0u; n < 6000u; n++) {
        const bool same_form = below(4u) == 0u;
        const bool smudge = below(8u) == 0u;
        const int32_t w =
            smudge ? 16 * (int32_t)(1u + below(6u))
                   : (int32_t)(1u + below(below(2u) != 0u ? 90u : 20u));
        const int32_t h = (int32_t)(1u + below(20u));
        const int32_t sx = 16 + (int32_t)below(100u);
        const int32_t sy = (int32_t)below(FORM_H - 20u);
        const int32_t dx =
            smudge ? 16 * (int32_t)(1u + below(6u)) : 16 + (int32_t)below(100u);
        const int32_t dy = (int32_t)below(FORM_H - 20u);
        const uint32_t from = same_form ? DST_FORM : SRC_FORM;
        const bool over = sy * FORM_W + sx < dy * FORM_W + dx;
        const bool left = same_form ? over : below(2u) != 0u;
        const bool up = same_form ? over : below(2u) != 0u;
        const uint32_t hop = same_form ? 2u : below(4u);
        const uint32_t op = below(16u);
        const uint32_t line = below(16u);
        const bool hog = below(2u) != 0u;
        const bool src_op = op != 0u && op != 5u && op != 10u && op != 15u;
        const bool dst_op = op != 0u && op != 3u && op != 12u && op != 15u;
        const bool reads = src_op && (hop >= 2u || (hop == 1u && smudge));

        /* the destination's words, and the pixels of the outer two */
        const int32_t d0 = dx >> 4;
        const int32_t d1 = (dx + w - 1) >> 4;
        const uint32_t x = (uint32_t)(d1 - d0) + 1u;
        const uint32_t skew = (uint32_t)(dx - sx) & 15u;
        uint32_t m0 = 0xFFFFu >> (dx & 15);
        uint32_t m1 = (0xFFFFu << (15 - ((dx + w - 1) & 15))) & 0xFFFFu;
        const uint32_t of_low = 0xFFFFu >> skew; /* pixels the later has */
        /* the word of the source with a destination word's last pixels */
        const int32_t s0 = (16 * d0 - dx + sx + 15) >> 4;
        const int32_t s1 = (16 * d1 - dx + sx + 15) >> 4;
        uint32_t reading;
        uint32_t cost;
        uint32_t unit = 0u;
        bool extra;
        bool no_final;
        int32_t start;
        uint16_t halftone[16];
        uint64_t took;
        uint32_t wrong = 0u;

        if (x == 1u) {
            m0 = m1 = m0 & m1;
        }
        if (!left) {
            extra = (m0 & ~of_low) != 0u;
            no_final = (m1 & of_low) == 0u;
            start = extra ? s0 - 1 : s0;
        } else {
            extra = (m1 & of_low) != 0u;
            no_final = (m0 & ~of_low) == 0u;
            start = extra ? s1 : s1 - 1;
        }
        /* the manual's table, for a line of more than a word */
        if (!left && x > 1u) {
            const uint32_t spans = (uint32_t)(((sx + w - 1) >> 4) - (sx >> 4));
            const bool to_left = (sx & 15) > (dx & 15);

            CHECK_EQ(extra, to_left);
            CHECK_EQ(no_final, (spans + 1u == x) ? to_left : spans + 1u < x);
            CHECK_EQ((uint32_t)start, (uint32_t)(sx >> 4));
        }
        if (reads) {
            seen |= 1u << ((extra ? 1u : 0u) + (no_final ? 2u : 0u) +
                           (left ? 4u : 0u) + (x == 1u ? 8u : 0u));
        }
        reading = x + (extra ? 1u : 0u) - (no_final ? 1u : 0u);

        for (uint32_t i = 0u; i < FORM_BYTES; i++) {
            g_ram[SRC_FORM + i] = (uint8_t)below(256u);
            g_ram[DST_FORM + i] = (uint8_t)below(256u);
        }
        memcpy(src, &g_ram[from], FORM_BYTES);
        memcpy(dst, &g_ram[DST_FORM], FORM_BYTES);
        for (uint32_t i = 0u; i < 16u; i++) {
            halftone[i] = (uint16_t)below(0x10000u);
            wr(BLIT + 2u * i, 2u, halftone[i]);
        }
        {
            const int32_t xi = left ? -2 : 2;
            const int32_t yi = up ? -PITCH : PITCH;
            const int32_t row = up ? h - 1 : 0;

            wr(BLIT + 0x20u, 2u, (uint16_t)xi);
            wr(BLIT + 0x22u, 2u, (uint16_t)(yi - ((int32_t)reading - 1) * xi));
            wl(BLIT + 0x24u, from + (uint32_t)((sy + row) * PITCH + 2 * start));
            wr(BLIT + 0x28u, 2u, left ? m1 : m0);
            /* a mask that no word of the line has is not used */
            wr(BLIT + 0x2Au, 2u, (x > 2u) ? 0xFFFFu : below(0x10000u));
            wr(BLIT + 0x2Cu, 2u, (x == 1u) ? below(0x10000u) : left ? m0 : m1);
            wr(BLIT + 0x2Eu, 2u, (uint16_t)xi);
            wr(BLIT + 0x30u, 2u, (uint16_t)(yi - (d1 - d0) * xi));
            wl(BLIT + 0x32u, DST_FORM + (uint32_t)((dy + row) * PITCH +
                                                   2 * (left ? d1 : d0)));
        }
        wr(BLIT + 0x36u, 2u, x);
        wr(BLIT + 0x38u, 2u, (uint32_t)h);
        wb(BLIT + 0x3Au, hop);
        wb(BLIT + 0x3Bu, op);
        wb(BLIT + 0x3Du, skew | (extra ? 0x80u : 0u) | (no_final ? 0x40u : 0u));
        c->cycles = (c->cycles + 3u) & ~(uint64_t)3u;
        wb(BLIT + 0x3Cu,
           0x80u | (hog ? 0x40u : 0u) | (smudge ? 0x20u : 0u) | line);
        CHECK_EQ(rb(BLIT + 0x3Cu) & 0x80u, 0x80u);
        took = blitted();

        for (int32_t y = 0; y < FORM_H; y++) {
            for (int32_t px = 0; px < FORM_W; px++) {
                const int32_t i = px - dx;
                const int32_t j = y - dy;
                uint32_t want = form_bit(dst, px, y);

                if (i >= 0 && i < w && j >= 0 && j < h) {
                    const uint32_t one = form_bit(src, sx + i, sy + j);
                    const uint32_t turn = (uint32_t)(up ? h - 1 - j : j);
                    uint32_t l = (up ? line - turn : line + turn) & 15u;
                    uint32_t tone;
                    uint32_t in = 1u;

                    if (smudge) { /* the last four of the word it is in */
                        l = 0u;
                        for (int32_t b = 12; b < 16; b++) {
                            l = (l << 1) |
                                form_bit(src, sx + (i & ~15) + b, sy + j);
                        }
                    }
                    tone = ((uint32_t)halftone[l] >> (15 - (px & 15))) & 1u;
                    in = ((hop & 2u) != 0u) ? one : 1u;
                    in &= ((hop & 1u) != 0u) ? tone : 1u;
                    /* the table's columns are ~s~d, ~sd, s~d, sd */
                    want = (op >> (3u - 2u * in - form_bit(dst, px, y))) & 1u;
                }
                wrong += want != form_bit(&g_ram[DST_FORM], px, y);
            }
        }
        CHECK_EQ(wrong, 0u);
        if (wrong != 0u) {
            printf(
                "  blit %u: %d,%d to %d,%d %dx%d hop %u op %u skew %u%s%s%s%s"
                "%s: %u pixels\n",
                n, sx, sy, dx, dy, w, h, hop, op, skew, extra ? " fxsr" : "",
                no_final ? " nfsr" : "", left ? " left" : "", up ? " up" : "",
                smudge ? " smudge" : "", wrong);
            return;
        }

        /* the time: an access is four periods, and a turn is 64; and four
         * more before the first, for the bus to be let go of */
        cost = 0u;
        for (uint32_t i = 0u; i < x; i++) {
            const uint32_t m = (x == 1u)      ? m0
                               : (i == 0u)    ? (left ? m1 : m0)
                               : (i + 1u < x) ? 0xFFFFu
                                              : (left ? m0 : m1);

            unit = 1u + ((dst_op || m != 0xFFFFu || (no_final && i + 1u == x))
                             ? 1u
                             : 0u);
            if (reads) {
                unit += (i == 0u && extra) ? 1u : 0u;
                unit += (i + 1u == x && no_final) ? 0u : 1u;
            }
            cost += unit;
        }
        cost *= (uint32_t)h;
        CHECK_EQ64(took,
                   4u + 4u * (uint64_t)cost +
                       (hog ? 0u : 256u * (uint64_t)((cost - unit) / 64u)));

        CHECK_EQ(rd(BLIT + 0x38u, 2u), 0u);
        CHECK_EQ(rd(BLIT + 0x36u, 2u), x);
        CHECK_EQ(rb(BLIT + 0x3Cu) & 15u,
                 (up ? line - (uint32_t)h : line + (uint32_t)h) & 15u);
        /* the addresses are a rectangle further */
        CHECK_EQ(rl(BLIT + 0x32u),
                 DST_FORM + (uint32_t)((up ? dy - 1 : dy + h) * PITCH +
                                       2 * (left ? d1 : d0)));
        if (reads) {
            CHECK_EQ(
                rl(BLIT + 0x24u),
                from + (uint32_t)((up ? sy - 1 : sy + h) * PITCH + 2 * start));
        }
        /* nothing is left to do, and it says so */
        wb(BLIT + 0x3Cu, 0x80u);
        CHECK_EQ(rb(BLIT + 0x3Cu), 0u);
    }
    /* every pair of flags, both ways, and in a line of one word; which has
     * to read something, so there it is not the last flag alone */
    CHECK_EQ(seen, 0xFFFFu & ~(1u << 10) & ~(1u << 14));
}

/* `x` words a line and `y` lines of them, one after another, from `from` to
 * `to`: a copy, started as `how` says. */
static void blit_copy(uint32_t from, uint32_t to, uint32_t x, uint32_t y,
                      uint32_t how)
{
    wl(BLIT + 0x20u, 0x00020002u);
    wl(BLIT + 0x24u, from);
    wl(BLIT + 0x28u, 0xFFFFFFFFu);
    wl(BLIT + 0x2Cu, 0xFFFF0002u);
    wr(BLIT + 0x30u, 2u, 2u);
    wl(BLIT + 0x32u, to);
    wr(BLIT + 0x36u, 2u, x);
    wr(BLIT + 0x38u, 2u, y);
    wr(BLIT + 0x3Au, 2u, 0x0203u);
    wr(BLIT + 0x3Cu, 2u, how << 8);
}

/* It has all of the bus: the ROM, the chips, and what is not there. */
static void test_blit_anywhere(void)
{
    with_memory("model=ste");
    for (uint32_t i = 0u; i < 16u; i++) {
        g_rom[0x40u + i] = (uint8_t)(0x31u * i + 5u);
    }
    blit_copy(ROM + 0x40u, 0x40000u, 8u, 1u, 0xC0u);
    (void)blitted();
    CHECK(memcmp(&g_ram[0x40000u], &g_rom[0x40u], 16u) == 0);
    /* a palette in one go, which is what some do with it */
    blit_copy(0x40000u, 0xFF8240u, 8u, 1u, 0x80u);
    (void)blitted();
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(rd(0xFF8240u + 2u * i, 2u),
                 rd(0x40000u + 2u * i, 2u) & 0xFFFu);
    }
    /* the first eight bytes are the ROM's, and are not written */
    wl(8u, 0x01020304u);
    blit_copy(0x40000u, 0u, 8u, 1u, 0xC0u);
    (void)blitted();
    CHECK_EQ(g_ram[0], 0u);
    CHECK_EQ(rl(0u), 0x8000u);
    CHECK(memcmp(&g_ram[8], &g_rom[0x48u], 8u) == 0);
    blit_copy(0u, 0x40100u, 8u, 1u, 0xC0u);
    (void)blitted();
    CHECK(memcmp(&g_ram[0x40100u], g_rom, 8u) == 0);
    CHECK(memcmp(&g_ram[0x40108u], &g_rom[0x48u], 8u) == 0);
    /* past the RAM, and where a processor would have a bus error */
    blit_copy(0x100000u - 2u, 0x40200u, 2u, 1u, 0xC0u);
    wr(0x100000u - 2u, 2u, 0x1234u);
    (void)blitted();
    CHECK_EQ(rl(0x40200u), 0x1234FFFFu);
    blit_copy(0xF00000u, 0x40204u, 2u, 1u, 0xC0u);
    (void)blitted();
    CHECK_EQ(rl(0x40204u), 0xFFFFFFFFu);
    blit_copy(0x40000u, 0xF00000u, 2u, 1u, 0xC0u);
    (void)blitted();
    blit_copy(0x40000u, ROM + 0x40u, 1u, 1u, 0xC0u);
    g_rom[0x40u] ^= 0xFFu;
    (void)blitted();
    CHECK_EQ(g_rom[0x40u], 0xFAu);
    CHECK_EQ(s->bus_errors, 0u);

    /* memory the machine has not been told the size of: 1 MB in banks set
     * for 128 KB each, where it is what the processor sees that is copied */
    fresh("blitter");
    CHECK(s->aliased);
    for (uint32_t i = 0u; i < 8u; i++) {
        wr(0x20100u + 2u * i, 2u, 0x1111u * (i + 1u));
    }
    blit_copy(0x20100u, 0x3C00u, 8u, 1u, 0xC0u);
    (void)blitted();
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(rd(0x3C00u + 2u * i, 2u), 0x1111u * (i + 1u));
    }
    CHECK_EQ(g_ram[0x7801u], 0x11u); /* a chip's 9 pins, given 8 */
    CHECK_EQ(g_ram[0x3C01u], 0u);
}

/* The interrupt line is BUSY: the MFP's is asked for as it falls. */
static void test_blit_interrupt(void)
{
    with_memory("model=ste");
    wb(0xFFFA09u, 0x08u); /* its input 3 enabled ... */
    wb(0xFFFA15u, 0x08u); /* ... not masked, and 1 to 0 */
    CHECK_EQ(rb(0xFFFA01u) & 0x08u, 0u);
    blit_copy(0x20000u, 0x30000u, 100u, 2u, 0x80u);
    CHECK_EQ(rb(0xFFFA01u) & 0x08u, 0x08u);
    CHECK_EQ(rb(0xFFFA0Du) & 0x08u, 0u);
    CHECK_EQ(vector_taken(5u), 0u);
    (void)blitted();
    CHECK_EQ(rb(0xFFFA01u) & 0x08u, 0u);
    CHECK_EQ(rb(0xFFFA0Du) & 0x08u, 0x08u);
    CHECK_EQ(vector_taken(5u), 3u); /* its base is 0 */
}

/* A program at `CODE`, until it stops. */
static void run_program(const uint16_t *w, uint32_t n)
{
    enum { CODE = 0x6000 };

    for (uint32_t i = 0u; i < n; i++) {
        g_ram[CODE + 2u * i] = (uint8_t)(w[i] >> 8);
        g_ram[CODE + 2u * i + 1u] = (uint8_t)w[i];
    }
    c->pc = CODE;
    c->sr_sys = M68K_SR_S | M68K_SR_I;
    c->state = EMU_STATE_RUNNING;
    for (uint32_t i = 0u; i < 100000u && c->state == EMU_STATE_RUNNING; i++) {
        (void)atari_st_frontend.run((emu_cpu_t *)(void *)c, 1000u, NULL);
    }
    CHECK_EQ(c->state, EMU_STATE_WFI);
}

/*
 * Who has the bus when. A copy of 20,000 words is 40,000 cycles: with HOG
 * the program's next instruction is after all of it; without, the program
 * has as long again; and the loop of the manual's example, which starts it
 * again after 7 cycles and waits one for it, has it at nine tenths of
 * HOG's speed.
 */
static void test_blit_turns(void)
{
    static const uint16_t k_hog[] = {
        0x41F8u, 0x8A3Cu, /* lea (0xFF8A3C).w,%a0 */
        0x10BCu, 0x00C0u, /* moveb #0xC0,%a0@     */
        0x1210u, /* moveb %a0@,%d1       */
        0x4E72u, 0x2700u, /* stop #0x2700         */
    };
    static const uint16_t k_share[] = {
        0x41F8u, 0x8A3Cu, 0x7007u, /* moveq #7,%d0 */
        0x7200u, /* moveq #0,%d1         */
        0x10BCu, 0x0080u, /* moveb #0x80,%a0@     */
        0x5281u, /* l: addql #1,%d1      */
        0x0110u, /* btst %d0,%a0@        */
        0x66FAu, /* bnes l               */
        0x4E72u, 0x2700u,
    };
    static const uint16_t k_again[] = {
        0x41F8u, 0x8A3Cu, 0x7007u, 0x7200u,
        0x10BCu, 0x0080u, 0x01D0u, /* l: bset %d0,%a0@     */
        0x4E71u, /* nop                  */
        0x66FAu, /* bnes l               */
        0x4E72u, 0x2700u,
    };
    const uint32_t words = 20000u;
    const uint64_t alone = 4u * 2u * words;
    const uint32_t turns = 2u * words / 64u;
    uint64_t from;
    uint64_t took;

    for (uint32_t k = 0u; k < 3u; k++) {
        with_memory("blitter");
        for (uint32_t i = 0u; i < 2u * words; i++) {
            g_ram[0x40000u + i] = (uint8_t)(i * 0x9E37u >> 7);
        }
        blit_copy(0x40000u, 0x60000u, 200u, words / 200u, 0u);
        CHECK_EQ(rd(BLIT + 0x38u, 2u), words / 200u); /* not started */
        from = c->cycles;
        if (k == 0u) {
            run_program(k_hog, 7u);
        } else if (k == 1u) {
            run_program(k_share, 11u);
        } else {
            run_program(k_again, 11u);
        }
        took = c->cycles - from;
        CHECK_EQ(rd(BLIT + 0x38u, 2u), 0u);
        CHECK(memcmp(&g_ram[0x40000u], &g_ram[0x60000u], 2u * words) == 0);
        if (k == 0u) {
            CHECK_EQ(c->r[1] & 0xFFu, 0x44u); /* BUSY is clear */
            CHECK(took >= alone && took < alone + 100u);
        } else if (k == 1u) {
            /* 256 periods each time, of 28 the turn of the loop */
            CHECK(c->r[1] >= turns * 256u / 28u - 2u);
            /* and the instruction it is in, 10 at most, ends first */
            CHECK(took >= 2u * alone - 256u &&
                  took < 2u * alone + 10u * turns + 100u);
        } else {
            CHECK(took >= alone + 32u * (turns - 1u) &&
                  took < alone + 32u * (turns + 1u) + 100u);
        }
    }
}

/* What else is due comes in between, and a long one that keeps the bus is
 * still left at each frame's end. */
static void test_blit_frames(void)
{
    uint64_t frames;
    uint32_t left = 0u;

    with_memory("blitter");
    frames = s->video.frames;
    blit_copy(0x40000u, 0x60000u, 8u, 0u, 0xC0u); /* 65,536 lines: 512K words */
    c->pc = ROM + LOOP;
    c->sr_sys = M68K_SR_S | M68K_SR_I;
    while (s->blit.y_count != 0u && left < 100u) {
        (void)atari_st_frontend.run((emu_cpu_t *)(void *)c, 1000000u, NULL);
        left++;
    }
    /* 4,194,304 periods, in frames of 160,256 on a machine just reset at
     * 50 Hz or 133,604 at 60 */
    CHECK(s->video.frames - frames >= 26u && s->video.frames - frames <= 32u);
    CHECK(left >= 26u && left <= 33u);
    CHECK_EQ(s->blit.words, 512u * 1024u);
}

/*
 * What it writes over, two words of which the processor has already. A
 * loop starts it over what comes next, forty times, with one routine and
 * another in turn; the first two words are the routine from the time before
 * and the rest are the new one's. In sums that double, so that which came
 * first shows. The third routine's instruction is three words long, and is
 * made of both.
 */
static void test_blit_over_next(void)
{
    enum { NEXT = 0x6000 + 2 * 19, TURNS = 40 };
    static const uint16_t k_program[] = {
        0x7E27u, /* moveq #39,%d7           */
        0x21C9u, 0x8A24u, /* l: movel %a1,0x8A24.w   */
        0x21CAu, 0x8A32u, /* movel %a2,0x8A32.w      */
        0x31FCu, 0x0006u, 0x8A36u, /* movew #6,0x8A36.w       */
        0x31FCu, 0x0001u, 0x8A38u, /* movew #1,0x8A38.w       */
        0xD281u, /* addl %d1,%d1            */
        0xD884u, /* addl %d4,%d4            */
        0xC34Du, /* exg %a1,%a5             */
        0x4E71u, 0x4E71u, /* nop; nop                */
        0x11FCu, 0x00C0u, 0x8A3Cu, /* moveb #0xC0,0x8A3C.w    */
        0x5281u, 0x5281u, 0x5284u, /* addql #1,%d1; the same; addql #1,%d4 */
        0x5284u, 0x4E71u, 0x4E71u, /* the same; nop; nop      */
        0x51CFu, 0xFFCEu, /* dbf %d7,l               */
        0x4E72u, 0x2700u, /* stop #0x2700            */
    };
    static const uint16_t k_long[] = {0x263Cu, 0x1234u, 0x5678u, 0x4E71u, 0x4E71u, 0x4E71u};
    static const uint16_t k_new[] = {0x263Cu, 0x9ABCu, 0xDEF0u, 0x4E71u, 0x4E71u, 0x4E71u};

    for (uint32_t k = 0u; k < 4u; k++) {
        const bool jit = (k & 1u) != 0u;
        const uint32_t how = ((k & 2u) != 0u) ? 0x80u : 0xC0u; /* to share, or not */
        uint16_t w[sizeof(k_program) / 2u];
        uint32_t d1 = 0u;
        uint32_t d4 = 0u;

        with_memory("blitter");
        if (!atari_st_frontend.select_backend((emu_cpu_t *)(void *)c, jit)) {
            continue;
        }
        memcpy(w, k_program, sizeof(w));
        w[17] = (uint16_t)how;
        for (uint32_t i = 0u; i < 6u; i++) {
            const uint16_t one = w[19u + i];

            wr(0x7000u + 2u * i, 2u, one);
            /* addql #3 where it is #1 */
            wr(0x7100u + 2u * i, 2u, (one != 0x4E71u) ? one + 0x0400u : one);
        }
        blit_copy(0x7000u, NEXT, 6u, 1u, 0u);
        c->r[9] = 0x7100u;
        c->r[10] = NEXT;
        c->r[13] = 0x7000u;
        c->r[1] = c->r[4] = 0u;
        for (uint32_t i = 0u; i < TURNS; i++) {
            const uint32_t was = ((i & 1u) == 0u) ? 1u : 3u;

            d1 = 2u * d1 + 2u * was;
            d4 = 2u * d4 + 2u * (4u - was);
        }
        run_program(w, sizeof(w) / 2u);
        CHECK_EQ(c->r[1], d1);
        CHECK_EQ(c->r[4], d4);

        for (uint32_t i = 0u; i < 6u; i++) {
            w[19u + i] = k_long[i];
            wr(0x7000u + 2u * i, 2u, k_new[i]);
        }
        w[0] = 0x7E00u; /* once */
        c->r[9] = 0x7000u;
        run_program(w, sizeof(w) / 2u);
        CHECK_EQ(c->r[3], 0x1234DEF0u);
        CHECK_EQ(rl(NEXT + 2u), 0x9ABCDEF0u);
        CHECK(atari_st_frontend.select_backend((emu_cpu_t *)(void *)c, false));
    }
}

#if EMU_HAVE_JIT
/* It writes over a routine that has been translated, and the next call is
 * of the new one. */
static void test_blit_over_code(void)
{
    static const uint16_t k_program[] = {
        0x7400u, /* moveq #0,%d2              */
        0x323Cu, 0x03E7u, /* movew #999,%d1            */
        0x4EB9u, 0x0000u, 0x7000u, /* l: jsr 0x7000             */
        0xD480u, /* addl %d0,%d2              */
        0x51C9u, 0xFFF6u, /* dbra %d1,l                */
        0x13FCu, 0x00C0u, 0xFFFFu, 0x8A3Cu, /* moveb #0xC0,0xFFFF8A3C */
        0x323Cu, 0x03E7u, /* movew #999,%d1            */
        0x4EB9u, 0x0000u, 0x7000u, /* m: jsr 0x7000             */
        0xD480u, /* addl %d0,%d2              */
        0x51C9u, 0xFFF6u, /* dbra %d1,m                */
        0x4E72u, 0x2700u, /* stop #0x2700              */
    };
    uint64_t native;

    with_memory("blitter");
    CHECK(atari_st_frontend.select_backend((emu_cpu_t *)(void *)c, true));
    wr(0x7000u, 2u, 0x7001u); /* moveq #1,%d0 */
    wr(0x7002u, 2u, 0x4E75u); /* rts          */
    wr(0x7100u, 2u, 0x7005u); /* moveq #5,%d0 */
    wr(0x7102u, 2u, 0x4E75u);
    blit_copy(0x7100u, 0x7000u, 2u, 1u, 0u);
    native = m68k_ir_get_stats()->native;
    run_program(k_program, sizeof(k_program) / sizeof(k_program[0]));
    CHECK_EQ(c->r[2], 1000u + 5000u);
    CHECK(m68k_ir_get_stats()->native > native); /* it was translated */
    CHECK(atari_st_frontend.select_backend((emu_cpu_t *)(void *)c, false));
}
#endif

/* Stopped by a write of BUSY as 0, and gone on with where it was. */
static void test_blit_stopped(void)
{
    with_memory("blitter");
    for (uint32_t i = 0u; i < 400u; i++) {
        g_ram[0x40000u + i] = (uint8_t)(i * 13u + 1u);
    }
    blit_copy(0x40000u, 0x60000u, 20u, 10u, 0x80u);
    c->cycles++;
    st_events(s);
    wb(BLIT + 0x3Cu, rb(BLIT + 0x3Cu) & 0x7Fu);
    CHECK_EQ(rd(BLIT + 0x38u, 2u), 9u); /* 32 words: one line and 12 */
    CHECK_EQ(rd(BLIT + 0x36u, 2u), 8u);
    CHECK_EQ(rl(BLIT + 0x24u), 0x40040u);
    CHECK_EQ(rb(BLIT + 0x3Cu), 1u);
    later(5000u);
    CHECK_EQ(rl(0x60040u), 0u); /* and does nothing */
    wb(BLIT + 0x3Cu, 0x81u);
    (void)blitted();
    CHECK(memcmp(&g_ram[0x40000u], &g_ram[0x60000u], 400u) == 0);
    CHECK_EQ(g_ram[0x60190u], 0u);
}

/* ------------------------------------------------------------------ */
/* An STE's sound                                                      */
/* ------------------------------------------------------------------ */

#define SND 0xFF8900u
#define TUNE 0x20000u

/* 127 of 128, times 96, at 2 dB a step: from a calculator. */
static const int32_t k_master[41] = {
    1,    2,    2,    2,    3,    4,    5,    6,    8,    10,   12,
    15,   19,   24,   31,   39,   49,   61,   77,   97,   122,  153,
    193,  243,  306,  386,  485,  611,  769,  968,  1219, 1535, 1932,
    2433, 3062, 3855, 4854, 6110, 7693, 9684, 12192};
static const int32_t k_side[21] = {122,  153,  193,  243,  306,  386,  485,
                                   611,  769,  968,  1219, 1535, 1932, 2433,
                                   3062, 3855, 4854, 6110, 7693, 9684, 12192};

static int16_t g_pair[2][96000];

static void audio_both(void *ctx, const int16_t *pairs, uint32_t n)
{
    CHECK(ctx == &g_npcm);
    for (uint32_t i = 0u; i < n && g_npcm < 96000u; i++, g_npcm++) {
        g_pair[0][g_npcm] = pairs[2u * i];
        g_pair[1][g_npcm] = pairs[2u * i + 1u];
    }
}

/* Heard at 192 kHz: a sample of the chip's fastest is four of those. */
static void ste_sound(const char *options)
{
    g_io.audio = audio_both;
    g_io.audio_ctx = &g_npcm;
    g_io.audio_hz = 192000u;
    with_memory(options);
    g_npcm = 0u;
}

static void frame_at(uint32_t base, uint32_t end)
{
    for (uint32_t i = 0u; i < 3u; i++) {
        wb(SND + 3u + 2u * i, base >> (16u - 8u * i));
        wb(SND + 0xFu + 2u * i, end >> (16u - 8u * i));
    }
}

static uint32_t counter(void)
{
    return (rb(SND + 9u) << 16) | (rb(SND + 0xBu) << 8) | rb(SND + 0xDu);
}

/* Sent, and waited for as TOS 2.06 does. */
static void microwire(uint32_t function, uint32_t data)
{
    wr(SND + 0x24u, 2u, 0x07FFu);
    wr(SND + 0x22u, 2u, 0x0400u | (function << 6) | data);
    later(128u);
    CHECK_EQ(rd(SND + 0x22u, 2u), 0u);
}

static void test_sound_registers(void)
{
    /* what each byte of the odd ones keeps of FF; the counter none */
    static const uint8_t k[20] = {0x03u, 0x3Fu, 0xFFu, 0xFEu, 0x3Fu, 0xFFu,
                                  0xFEu, 0x3Fu, 0xFFu, 0xFEu, 0u};
    uint32_t v;

    fresh("model=ste");
    CHECK_EQ(load(SND + 0x40u, 2u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_write_slow(&g_bus, SND + 0x40u, 2u, 0u), EMU_FAULT_STORE);
    for (uint32_t i = 0u; i < 0x40u; i += 2u) {
        CHECK_EQ(rd(SND + i, 2u), 0u);
    }
    for (uint32_t i = 1u; i < 10u; i++) { /* not the control, yet */
        wb(SND + 2u * i + 1u, 0xFFu);
        wb(SND + 2u * i, 0x00u); /* there is no high half */
    }
    for (uint32_t i = 1u; i < 10u; i++) {
        CHECK_EQ(rd(SND + 2u * i, 2u), k[i]);
        CHECK_EQ(rb(SND + 2u * i + 1u), k[i]);
        CHECK_EQ(rb(SND + 2u * i), 0u);
    }
    wr(SND + 0x20u, 2u, 0xFFFFu);
    CHECK_EQ(rd(SND + 0x20u, 2u), 0x83u);
    /* the counter is where the next frame starts, while there is none */
    frame_at(0x123456u, 0x3ABCDEu);
    CHECK_EQ(counter(), 0x123456u);
    wb(SND + 0xDu, 0x00u);
    CHECK_EQ(counter(), 0x123456u);
    CHECK_EQ(rd(SND + 0xEu, 2u), 0x3Au);
    CHECK_EQ(rd(SND + 0x10u, 2u), 0xBCu);
    CHECK_EQ(rd(SND + 0x12u, 2u), 0xDEu);
    wr(SND, 2u, 0xFFFFu);
    CHECK_EQ(rd(SND, 2u), 3u);
    c->reset_out(c->reset_ctx);
    for (uint32_t i = 0u; i < 0x40u; i += 2u) {
        CHECK_EQ(rd(SND + i, 2u), 0u);
    }
}

/*
 * A frame played once, at each rate, in stereo and mono. By `t` after it is
 * started as many words have been fetched as have been taken to be played,
 * one at the start and one each time its samples have lasted, and four
 * more; the wire falls with the last, and the sound ends with its samples.
 */
static void test_sound_frames(void)
{
    ste_sound("model=ste");
    g_random = 0x51D0A3u;
    for (uint32_t n = 0u; n < 400u; n++) {
        const uint32_t rate = n & 3u;
        const bool mono = (n & 4u) != 0u;
        const uint32_t lasts = 1280u >> rate; /* cycles a sample */
        const uint32_t word = lasts * (mono ? 2u : 1u);
        const uint32_t words = 1u + below((n < 40u) ? 8u : 200u);
        const uint32_t samples = words * (mono ? 2u : 1u);
        const uint32_t base = TUNE + 2u * below(0x1000u);
        const uint32_t end = base + 2u * words;
        uint32_t checked = 0u;
        uint32_t wrong = 0u;
        double begun;
        uint64_t from;

        for (uint32_t i = 0u; i < 2u * words + 16u; i++) {
            g_ram[base + i] = (uint8_t)below(256u);
        }
        wb(SND + 0x21u, rate | (mono ? 0x80u : 0u));
        frame_at(base, end);
        CHECK_EQ(rb(0xFFFA01u) & 0x80u, 0x80u);
        st_psg_run(s);
        st_psg_flush(s);
        g_npcm = 0u;
        from = c->cycles;
        /* the sample being made was begun a little before */
        begun = (double)s->psg.at - (double)from - s->psg.phase / 192000.0;
        wb(SND + 1u, 1u);
        while (c->cycles - from < (uint64_t)word * words + 500u) {
            const uint64_t t = c->cycles - from;
            const uint64_t had = t / word + 5u;
            const bool on = had < words;

            if (below(4u) != 0u) { /* and at times nobody looks */
                CHECK_EQ(counter(), on ? base + 2u * (uint32_t)had : base);
                CHECK_EQ(rb(SND + 1u), on ? 1u : 0u);
                CHECK_EQ(rb(0xFFFA01u) & 0x80u, on ? 0u : 0x80u);
            }
            later(4u * (1u + below(word / 2u)));
        }
        st_psg_run(s);
        st_psg_flush(s);

        /* What was heard, but for where one sample turns into the next, up to
         * 32 cycles late, the YM2149's step, or as early for who looks. */
        for (uint32_t i = 0u; i < g_npcm; i++) {
            const double t = begun + i * ((double)ST_HZ / 192000.0);
            const uint32_t is = (t < 0.0) ? 0u : (uint32_t)(t / lasts);
            const double into = t - (double)is * lasts;

            if (into < 32.0 || into > (double)lasts - 74.0) {
                continue;
            }
            for (uint32_t side = 0u; side < 2u; side++) {
                const int8_t v = (is >= samples) ? 0
                                 : mono ? (int8_t)g_ram[base + is]
                                        : (int8_t)g_ram[base + 2u * is + side];

                wrong += g_pair[side][i] != 96 * v;
            }
            checked++;
        }
        CHECK_EQ(wrong, 0u);
        CHECK(checked >= samples);
        if (wrong != 0u) {
            printf("  frame %u: rate %u%s, %u words: %u wrong of %u\n", n, rate,
                   mono ? " mono" : "", words, wrong, 2u * checked);
            return;
        }
    }
}

/* One after another without a gap, the addresses being for the next, and
 * timer A counting them: TOS's and Atari's way to follow a sound. */
static void test_sound_repeats(void)
{
    const uint32_t second = TUNE + 0x1000u;

    for (uint32_t mono = 0u; mono < 2u; mono++) {
        const uint32_t idle = (mono == 0u) ? 0x80u : 0u;
        uint64_t from;

        with_memory((mono == 0u) ? "model=ste" : "model=ste,monitor=mono");
        wb(0xFFFA03u, idle); /* the edge there is when a frame ends */
        wb(0xFFFA07u, 0xA0u); /* timer A's interrupt, and input 7's */
        wb(0xFFFA13u, 0xA0u);
        wb(0xFFFA17u, 0x48u);
        wb(0xFFFA1Fu, 3u);
        wb(0xFFFA19u, 8u); /* counts the falls of its input */
        CHECK_EQ(rb(0xFFFA01u) & 0x80u, idle);
        wb(SND + 0x21u, 3u);
        frame_at(TUNE, TUNE + 200u); /* 100 words of 160 cycles */
        from = c->cycles;
        wb(SND + 1u, 3u);
        CHECK_EQ(rb(0xFFFA01u) & 0x80u, idle ^ 0x80u);
        frame_at(second, second + 100u); /* and then 50, over and over */
        CHECK_EQ(rb(0xFFFA0Bu) & 0xA0u, 0u);
        at(from + 95u * 160u - 1u);
        CHECK_EQ(counter(), TUNE + 198u);
        CHECK_EQ(rb(0xFFFA1Fu), 3u);
        CHECK_EQ(rb(0xFFFA0Bu) & 0x80u, 0u);
        at(from + 95u * 160u);
        CHECK_EQ(rb(0xFFFA0Bu) & 0x80u, 0x80u);
        wb(0xFFFA0Bu, 0x7Fu);
        CHECK_EQ(counter(), second);
        CHECK_EQ(rb(0xFFFA1Fu), 2u);
        CHECK_EQ(rb(SND + 1u), 3u);
        CHECK_EQ(rb(0xFFFA01u) & 0x80u, idle ^ 0x80u); /* and is up again */
        at(from + 96u * 160u);
        CHECK_EQ(counter(), second + 2u);
        at(from + 145u * 160u - 1u);
        CHECK_EQ(rb(0xFFFA1Fu), 2u);
        CHECK_EQ(rb(0xFFFA0Bu) & 0xA0u, 0u);
        at(from + 145u * 160u);
        CHECK_EQ(rb(0xFFFA1Fu), 1u);
        CHECK_EQ(vector_taken(5u), 0x4Fu);
        CHECK_EQ(s->sound.frames, 2u);
        at(from + 195u * 160u);
        CHECK_EQ(rb(0xFFFA1Fu), 3u); /* and from the start */
        CHECK_EQ(rb(0xFFFA0Bu) & 0x20u, 0x20u);
        /* Told to stop repeating, it plays this one to its end. */
        at(from + 200u * 160u);
        wb(SND + 1u, 1u);
        CHECK_EQ(counter(), second + 10u);
        at(from + 245u * 160u - 1u);
        CHECK_EQ(rb(SND + 1u), 1u);
        at(from + 245u * 160u);
        CHECK_EQ(rb(SND + 1u), 0u);
        CHECK_EQ(rb(0xFFFA01u) & 0x80u, idle);
        CHECK_EQ(s->sound.frames, 4u);
        later(ST_MS(10u));
        CHECK_EQ(s->sound.frames, 4u);
    }
}

/* The loudest there is of one side, a while from now. */
static int32_t loudest(uint32_t side)
{
    int32_t most = 0;

    later(ST_MS(40u)); /* for the filters */
    st_psg_run(s);
    st_psg_flush(s);
    g_npcm = 0u;
    later(ST_MS(2u));
    st_psg_run(s);
    st_psg_flush(s);
    for (uint32_t i = 0u; i < g_npcm; i++) {
        const int32_t v = g_pair[side][i];

        most = (v > most) ? v : (-v > most) ? -v : most;
    }
    return most;
}

static bool near(int32_t got, int32_t want, int32_t by)
{
    if (got < want - by || got > want + by) {
        printf("  got %d want %d\n", got, want);
        return false;
    }
    return true;
}

/* The same 100 words, `left` and `right` in each, every other one negated
 * if `alternate`: 25 kHz, which is all treble. */
static void hum(int8_t left, int8_t right, bool alternate)
{
    for (uint32_t i = 0u; i < 100u; i++) {
        const int32_t sign = (alternate && (i & 1u) != 0u) ? -1 : 1;

        g_ram[TUNE + 2u * i] = (uint8_t)(sign * left);
        g_ram[TUNE + 2u * i + 1u] = (uint8_t)(sign * right);
    }
    wb(SND + 1u, 0u);
    wb(SND + 0x21u, 3u);
    frame_at(TUNE, TUNE + 200u);
    wb(SND + 1u, 3u);
}

/* A sine of `length` samples, over and over at a rate. */
static void whistle(uint32_t rate, uint32_t length, double cosine, double sine)
{
    double x = 60.0;
    double y = 0.0;

    for (uint32_t i = 0u; i < length; i++) {
        const double was = x;
        const int32_t v = (int32_t)(x + 128.5) - 128;

        g_ram[TUNE + 2u * i] = (uint8_t)v;
        g_ram[TUNE + 2u * i + 1u] = (uint8_t)-v;
        x = x * cosine - y * sine;
        y = was * sine + y * cosine;
    }
    wb(SND + 1u, 0u);
    wb(SND + 0x21u, rate);
    frame_at(TUNE, TUNE + 2u * length);
    wb(SND + 1u, 3u);
}

/* The power of a side over 40 ms, once the filters have settled. */
static double power(uint32_t side)
{
    double sum = 0.0;

    later(ST_MS(20u));
    st_psg_run(s);
    st_psg_flush(s);
    g_npcm = 0u;
    later(ST_MS(40u));
    st_psg_run(s);
    st_psg_flush(s);
    CHECK(g_npcm > 7600u && g_npcm < 7720u);
    for (uint32_t i = 0u; i < g_npcm; i++) {
        sum += (double)g_pair[side][i] * g_pair[side][i];
    }
    return sum;
}

/* Within a decibel, of a power. */
static bool about(double got, double want)
{
    if (got < want * 0.7943 || got > want * 1.2589) {
        printf("  %g times what it should be\n", got / want);
        return false;
    }
    return true;
}

/* The data sheet gives the tone controls at 100 Hz and at 10 kHz: 2 dB a
 * step, 12 up and 12 down. Each leaves the other's end alone. */
static void test_sound_tones(void)
{
    /* 10^(n/5): from a calculator */
    static const double k[13] = {0.063096, 0.1,  0.158489, 0.251189, 0.398107,
                                 0.630957, 1.0,  1.584893, 2.511886, 3.981072,
                                 6.309573, 10.0, 15.848932};

    ste_sound("model=ste");
    for (uint32_t high = 0u; high < 2u; high++) {
        double flat;

        if (high == 0u) { /* two waves in 125 samples of 6258 Hz */
            whistle(0u, 125u, 0.994951, 0.100362);
        } else { /* and twenty in a hundred of 50066 */
            whistle(3u, 100u, 0.309017, 0.951057);
        }
        flat = power(0u);
        for (uint32_t i = 0u; i < 16u; i++) {
            const double want = flat * k[(i < 12u) ? i : 12u];

            microwire(1u + high, i);
            CHECK(about(power(0u), want));
            CHECK(about(power(1u), want));
        }
        microwire(1u + high, 6u);
        for (uint32_t i = 0u; i < 16u; i += 5u) {
            microwire(2u - high, i);
            CHECK(about(power(0u), flat));
        }
        microwire(2u - high, 6u);
    }
}

/* The LMC1992: its data sheet's decibels, and what each control is for. */
static void test_sound_volumes(void)
{
    ste_sound("model=ste");
    hum(127, -127, false);
    CHECK_EQ(loudest(0u), 127u * 96u); /* as a ROM would leave it */
    CHECK_EQ(g_pair[0][0], 127u * 96u);
    CHECK_EQ(g_pair[1][0], -127 * 96);
    for (uint32_t i = 0u; i < 64u; i += (i < 38u) ? 3u : 1u) {
        microwire(3u, i);
        CHECK(near(loudest(0u), k_master[(i < 40u) ? i : 40u], 2));
        CHECK(near(loudest(1u), k_master[(i < 40u) ? i : 40u], 2));
    }
    for (uint32_t i = 0u; i < 32u; i++) {
        microwire(5u, i);
        microwire(4u, 31u - i);
        CHECK(near(loudest(0u), k_side[(i < 20u) ? i : 20u], 2));
        CHECK(near(loudest(1u), k_side[(31u - i < 20u) ? 31u - i : 20u], 2));
    }

    /* Louder than there is: it stays at the end, and does not go round. */
    ste_sound("model=ste");
    hum(127, -128, false);
    microwire(1u, 12u);
    CHECK_EQ(loudest(0u), 32767u);
    CHECK_EQ(g_pair[0][10], 32767);
    CHECK_EQ(g_pair[1][10], -32768);

    /* RESET stops the sound; the volumes have no such wire. Power has. */
    microwire(1u, 6u);
    microwire(3u, 30u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(rb(0xFFFA01u) & 0x80u, 0x80u);
    CHECK_EQ(loudest(0u), 0u);
    CHECK_EQ(rb(SND + 1u), 0u);
    hum(127, -127, false);
    CHECK(near(loudest(0u), k_master[30], 2));
    ste_sound("model=ste");
    hum(127, -127, false);
    CHECK_EQ(loudest(0u), 127u * 96u);
}

/* The wire: what goes out, to whom, and what the registers read as. */
static void test_microwire(void)
{
    static const struct {
        uint16_t mask;
        uint16_t data;
        uint8_t master;
    } k[] = {
        {0x07FFu, 0x04C0u | 21u, 21u}, /* Atari's own example is 20 */
        {0x07FFu, 0x0CC0u | 22u,
         22u}, /* what the mask leaves out is not sent */
        {0x0FFEu, 0x09D1u, 40u}, /* TOS 2.06's: one place up, and a last one */
        {0x07FFu, 0x00C0u | 11u, 40u}, /* another device's address, each */
        {0x07FFu, 0x02C0u | 11u, 40u},
        {0x07FFu, 0x06C0u | 11u, 40u},
        {0xFFFFu, 0x80C0u | 12u, 12u}, /* bits between are nobody's */
        {0xFFFFu, 0xBEC0u | 13u, 13u},
        {0xFFFFu, 0x04C0u | 14u, 13u}, /* and the address comes first */
        {0xF0FFu, 0x90C0u | 15u, 13u}, /* 12 is the function's top bit here */
        {0xF0FFu, 0x80C0u | 15u, 15u},
        {0xC1FFu, 0x80C0u | 16u, 16u},
        {0x03FFu, 0x02C0u | 17u, 16u}, /* a bit short: all of it, or none */
        {0x0000u, 0x04C0u | 18u, 16u},
    };

    fresh("model=ste");
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        wr(SND + 0x24u, 2u, k[i].mask);
        CHECK_EQ(rd(SND + 0x24u, 2u), k[i].mask);
        wr(SND + 0x22u, 2u, k[i].data);
        for (uint32_t t = 0u; t < 20u; t++) {
            const uint32_t m = k[i].mask;
            const uint32_t n = (t < 16u) ? t : 16u;
            const uint32_t d = ((uint32_t)k[i].data << n) & 0xFFFFu;

            CHECK_EQ(rd(SND + 0x24u, 2u),
                     ((m << n) | (m >> (16u - n))) & 0xFFFFu);
            CHECK_EQ(rd(SND + 0x22u, 2u), d);
            CHECK_EQ(rb(SND + 0x22u), d >> 8);
            CHECK_EQ(rb(SND + 0x23u), d & 0xFFu);
            later(4u); /* and a bit takes eight cycles to go */
            CHECK_EQ(rd(SND + 0x22u, 2u), d);
            later(4u);
        }
        CHECK_EQ(s->sound.master, k[i].master);
    }
}

/* The YM2149's goes through the same chip, which can leave it out. */
static void test_sound_mixed(void)
{
    static int16_t st[4000];
    uint32_t wrong = 0u;
    uint32_t loud = 0u;

    for (uint32_t ste = 0u; ste < 2u; ste++) {
        ste_sound((ste == 0u) ? "model=st" : "model=ste");
        psg(0u, 200u);
        psg(7u, 0x3Eu);
        psg(8u, 15u);
        later(ST_MS(20u));
        st_psg_run(s);
        st_psg_flush(s);
        CHECK(g_npcm > 3000u && g_npcm < 4000u);
        for (uint32_t i = 0u; i < g_npcm && i < 4000u; i++) {
            if (ste == 0u) {
                st[i] = g_pair[0][i];
                loud += st[i] > 4000;
            } else {
                wrong += g_pair[0][i] != st[i] || g_pair[1][i] != st[i];
            }
        }
    }
    CHECK_EQ(wrong, 0u); /* the same chip, and the same sound */
    CHECK(loud > 1000u);
    {
        const int32_t all = loudest(0u);

        microwire(0u, 2u);
        CHECK_EQ(loudest(0u), 0u);
        microwire(0u, 0u);
        CHECK(near(loudest(0u), all / 4, 2));
        microwire(0u, 1u);
        CHECK(near(loudest(0u), all, 8));
        /* one is added to the other */
        psg(7u, 0x3Fu);
        hum(10, 20, false);
        CHECK(near(loudest(0u), 960, 8));
        CHECK(near(loudest(1u), 1920, 8));
        psg(7u, 0x3Eu);
        CHECK(near(loudest(0u), all + 960, 60));
    }
}

/* What a program does to a sound that is playing. */
static void test_sound_changed(void)
{
    uint32_t wrong = 0u;
    uint64_t from;

    /* Written over behind where it is, by one that knows the time: what was
     * played is what was there. */
    ste_sound("model=ste");
    memset(&g_ram[TUNE], 100, 8000u);
    wb(SND + 0x21u, 3u);
    frame_at(TUNE, TUNE + 8000u);
    st_psg_flush(s);
    g_npcm = 0u;
    from = c->cycles;
    wb(SND + 1u, 1u);
    for (uint32_t i = 1u; i <= 20u; i++) {
        at(from + 160u * 200u * i);
        memset(&g_ram[TUNE], 0, 2u * (200u * i - 14u));
    }
    st_psg_run(s);
    st_psg_flush(s);
    for (uint32_t i = 4u; i + 4u < g_npcm; i++) {
        wrong += g_pair[0][i] != 9600;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(g_npcm > 10000u);

    /* Stopped, it stops: there and not after what is in the FIFO. */
    ste_sound("model=ste");
    wb(0xFFFA1Fu, 9u);
    wb(0xFFFA19u, 8u);
    hum(100, 100, false);
    later(5000u);
    CHECK(counter() != TUNE);
    { /* which is to read: written to, it goes on */
        const uint32_t was = counter();

        wb(SND + 0xBu, 0x55u);
        CHECK_EQ(counter(), was);
    }
    st_psg_run(s);
    st_psg_flush(s);
    g_npcm = 0u;
    wb(SND + 1u, 0u);
    CHECK_EQ(counter(), TUNE);
    CHECK_EQ(rb(0xFFFA01u) & 0x80u, 0x80u);
    CHECK_EQ(rb(0xFFFA1Fu), 8u); /* the wire fell */
    later(5000u);
    st_psg_run(s);
    st_psg_flush(s);
    CHECK(g_npcm > 100u);
    for (uint32_t i = 2u; i < g_npcm; i++) {
        wrong += g_pair[0][i] != 0;
    }
    CHECK_EQ(wrong, 0u);
    wb(SND + 1u, 0u);
    CHECK_EQ(rb(0xFFFA1Fu), 8u);

    /* In mono too, between the two samples of a word: what is started then
     * is heard from its first, and the one left out is never. */
    ste_sound("model=ste");
    memset(&g_ram[TUNE], 100, 200u);
    memset(&g_ram[TUNE + 0x1000u], 50, 200u);
    wb(SND + 0x21u, 0x80u);
    frame_at(TUNE, TUNE + 200u);
    wb(SND + 1u, 1u);
    later(640u);
    wb(SND + 1u, 0u);
    frame_at(TUNE + 0x1000u, TUNE + 0x10C8u);
    st_psg_run(s);
    st_psg_flush(s);
    g_npcm = 0u;
    wb(SND + 1u, 1u);
    later(6400u);
    st_psg_run(s);
    st_psg_flush(s);
    for (uint32_t i = 2u; i < g_npcm; i++) {
        wrong += g_pair[0][i] != 4800;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(g_npcm > 140u);
    wb(SND + 1u, 0u);
    wb(SND + 0x21u, 3u);
    wb(0xFFFA1Fu, 8u);
    wb(0xFFFA19u, 8u);

    /* A frame of nothing, over and over, until it is one of something. */
    frame_at(TUNE, TUNE);
    wb(SND + 1u, 3u);
    CHECK_EQ(rb(0xFFFA01u) & 0x80u, 0u);
    later(ST_MS(5u));
    CHECK_EQ(rb(SND + 1u), 3u);
    CHECK_EQ(rb(0xFFFA1Fu), 8u);
    CHECK_EQ(counter(), TUNE);
    wb(SND + 0x13u, 100u);
    CHECK_EQ(counter(), TUNE + 10u);
    later(160u * 45u);
    CHECK_EQ(rb(0xFFFA1Fu), 7u);
    /* and once, which is over at once */
    wb(SND + 1u, 0u);
    frame_at(TUNE, TUNE);
    wb(SND + 1u, 1u);
    CHECK_EQ(rb(SND + 1u), 0u);
    CHECK_EQ(rb(0xFFFA01u) & 0x80u, 0x80u);
    CHECK_EQ(rb(0xFFFA1Fu), 5u); /* the stop's, and its own */

    /* Another in the time that the FIFO lasts, and nothing is missed. */
    ste_sound("model=ste");
    hum(50, 50, false);
    wb(SND + 1u, 0u);
    st_psg_run(s);
    st_psg_flush(s);
    g_npcm = 0u;
    from = c->cycles;
    wb(SND + 1u, 1u);
    at(from + 95u * 160u + 300u);
    CHECK_EQ(rb(SND + 1u), 0u);
    wb(SND + 1u, 1u);
    CHECK_EQ(counter(), TUNE + 2u); /* one had been played since */
    at(from + 190u * 160u);
    st_psg_run(s);
    st_psg_flush(s);
    for (uint32_t i = 2u; i < g_npcm; i++) {
        wrong += g_pair[0][i] != 4800;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(g_npcm > 700u);
    g_io.audio = NULL;
    g_io.audio_hz = 0u;

    /* And with nobody listening it takes as long. */
    with_memory("model=ste");
    frame_at(TUNE, TUNE + 200u);
    wb(SND + 0x21u, 3u);
    from = c->cycles;
    wb(SND + 1u, 1u);
    at(from + 95u * 160u - 1u);
    CHECK_EQ(s->sound.frames, 0u);
    at(from + 95u * 160u);
    CHECK_EQ(s->sound.frames, 1u);
}

/* ------------------------------------------------------------------ */
/* An STE's controller ports                                           */
/* ------------------------------------------------------------------ */

static void test_pads(void)
{
    /* the Compendium's table: a row, a key of it, and what is low */
    static const struct {
        uint16_t key;
        uint16_t pad;
        uint8_t row;
        uint16_t fires; /* of FF9200 */
        uint16_t lines; /* of FF9202 */
    } k[] = {
        {103u, 0x220u, 0u, 0u, 0x0100u}, {108u, 0x221u, 0u, 0u, 0x0200u},
        {105u, 0x222u, 0u, 0u, 0x0400u}, {106u, 0x223u, 0u, 0u, 0x0800u},
        {97u, 0x130u, 0u, 2u, 0u},       {100u, 0x131u, 1u, 2u, 0u},
        {0u, 0x134u, 2u, 2u, 0u},        {0u, 0x13Bu, 3u, 2u, 0u},
        {0u, 0x13Au, 0u, 1u, 0u},
    };
    const uint32_t joy = 0xFF9200u;
    uint32_t v;

    CHECK(!switch_on(1u << 20, ROM, "pad"));
    CHECK(!switch_on(1u << 20, ROM, "model=st,pad"));

    /* Nothing plugged in: every line is high, and the high byte with them,
     * where TOS looks for a Mega STE's switches. */
    fresh("model=ste");
    CHECK_EQ(rd(joy, 2u), 0xFFFFu);
    CHECK_EQ(rd(joy + 2u, 2u), 0xFFFFu);
    for (uint32_t a = 0x10u; a < 0x24u; a += 2u) {
        CHECK_EQ(load(joy + a, 2u, &v), EMU_FAULT_NONE);
    }
    CHECK_EQ(load(joy + 0x24u, 2u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_write_slow(&g_bus, joy + 0x24u, 2u, 0u), EMU_FAULT_STORE);
    emu_input_post(&g_keys, 97u, 1u); /* which is then a key as any other */
    st_ikbd_poll(s);
    CHECK_EQ(s->ikbd.count, 1u);

    fresh("model=ste,pad,joystick");
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t host = 0u; host < 2u; host++) {
            const uint32_t code = (host == 0u) ? k[i].key : k[i].pad;

            if (code == 0u) {
                continue;
            }
            emu_input_post(&g_keys, code, 1u);
            st_ikbd_poll(s);
            for (uint32_t rows = 0u; rows < 16u; rows++) {
                const bool seen = (rows >> k[i].row & 1u) == 0u;

                if ((rows & 1u) != 0u) {
                    wr(joy + 2u, 2u, 0xFFF0u | rows);
                } else {
                    wb(joy + 3u, 0xF0u | rows);
                }
                wb(joy + 2u, 0x00u); /* the high half drives nothing */
                v = 0xFFFFu & ~(seen ? k[i].fires : 0u);
                CHECK_EQ(rd(joy, 2u), v);
                CHECK_EQ(rb(joy + 1u), v & 0xFFu);
                v = (0xFFF0u | rows) & ~(uint32_t)(seen ? k[i].lines : 0u);
                CHECK_EQ(rd(joy + 2u, 2u), v);
                CHECK_EQ(rb(joy + 2u), v >> 8);
                CHECK_EQ(rb(joy + 3u), v & 0xFFu);
            }
            emu_input_post(&g_keys, code, 0u);
            st_ikbd_poll(s);
            wb(joy + 3u, 0xF0u);
            CHECK_EQ(rd(joy, 2u), 0xFFFFu);
            CHECK_EQ(rd(joy + 2u, 2u), 0xFFF0u);
        }
    }
    /* two of a row at once, and one let go */
    wb(joy + 3u, 0xFEu);
    emu_input_post(&g_keys, 0x220u, 1u);
    emu_input_post(&g_keys, 0x222u, 1u);
    st_ikbd_poll(s);
    CHECK_EQ(rb(joy + 2u), 0xFAu);
    emu_input_post(&g_keys, 0x220u, 0u);
    st_ikbd_poll(s);
    CHECK_EQ(rb(joy + 2u), 0xFBu);
    CHECK_EQ(s->ikbd.count, 0u); /* and the keyboard heard none of it */
    CHECK_EQ(s->ikbd.joy[1], 0u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(rd(joy + 2u, 2u), 0xFFFFu);
}

/* A floppy in the place of the ROM, which is told by what it says of itself. */
static void test_no_rom(void)
{
    static uint8_t image[1024];

    image[0x0C] = 2u; /* bytes a sector, and sectors */
    image[0x13] = 2u;
    CHECK(strstr(st_no_rom(image, 1024u), "--floppy") != NULL);
    CHECK(st_no_rom(image, 1023u) == NULL);
    CHECK(st_no_rom(image, 512u) == NULL);
    image[0x13] = 1u;
    CHECK(st_no_rom(image, 1024u) == NULL);
    CHECK(st_no_rom(image, 512u) != NULL);
    CHECK(st_no_rom(image, 511u) == NULL);
    image[0x14] = 1u;
    CHECK(st_no_rom(image, 512u) == NULL);
    image[0x14] = 0u;
    image[0x0B] = 1u;
    CHECK(st_no_rom(image, 512u) == NULL);
    image[0x0B] = 0u;
    image[0x0C] = 4u;
    CHECK(st_no_rom(image, 512u) == NULL);
    memcpy(image, "RSY", 4u);
    CHECK(st_no_rom(image, 1024u) != NULL);
    CHECK(st_no_rom(image, 4u) != NULL);
    CHECK(st_no_rom(image, 3u) == NULL);
    image[3] = 1u;
    CHECK(st_no_rom(image, 1024u) == NULL);
    image[0] = 0x0Eu;
    image[1] = 0x0Fu;
    CHECK(st_no_rom(image, 1024u) != NULL);
    CHECK(st_no_rom(image, 1u) == NULL);
    image[1] = 0x0Eu;
    CHECK(st_no_rom(image, 1024u) == NULL);
}

void test_atarist(void)
{
    test_start();
    test_sizes();
    test_protection();
    test_low_code();
    test_sizing();
    test_report();
    test_io_map();

    test_frame();
    test_base();
    test_palette();
    test_colours();
    test_pixels();
    test_raster();
    test_scroll();
    test_timer_b();
    test_line_lengths();
    test_upper_and_lower();
    test_glue();
    test_counter_written();
    test_colour_in_line();
    test_fetched_when();
    test_colour_by_program();
    test_colour_by_blitter();
    test_counter_wraps();
    test_borders();
    test_e_clock();
    test_show_every();

    test_blit_registers();
    test_blit_rectangles();
    test_blit_anywhere();
    test_blit_interrupt();
    test_blit_turns();
    test_blit_frames();
    test_blit_over_next();
    test_blit_stopped();
#if EMU_HAVE_JIT
    test_blit_over_code();
#endif

    test_acia();
    test_keyboard_interrupt();
    test_due();
    test_deadlines();
    test_keys();
    test_mouse();
    test_mouse_absolute();
    test_joystick();
    test_ikbd_commands();
    test_clock();

    test_fdc_registers();
    test_seek();
    test_read_sectors();
    test_read_over_next();
    test_write_sectors();
    test_read_address();
    test_tracks();
    test_force_interrupt();
    test_geometry();
    test_no_disk();
    test_one_side();
    test_when();
    test_track_layout();
    test_format();
    test_drive();
    test_dma();
    test_stx();
    test_stx_mixed();
    test_stx_damaged();
    test_change_disk();
    test_told_of_writing();
    test_drive_lights();
    test_no_rom();

    test_tones();
    test_samples();
    test_envelopes();
    test_noise();

    test_sound_registers();
    test_sound_frames();
    test_sound_repeats();
    test_sound_volumes();
    test_sound_tones();
    test_microwire();
    test_sound_mixed();
    test_sound_changed();
    test_pads();

    test_psg();
    test_lines();
    test_mfp_time();
    test_serial();
    test_run();
}
