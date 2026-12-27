/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_fixture.h - an Amiga to ask things of, for the test files that do:
 * test_amigaagnus.c for who has the bus, test_amiga.c for the rest of it.
 */
#ifndef AMIGA_FIXTURE_H
#define AMIGA_FIXTURE_H

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_dev.h"
#include "emu/emu_machine.h"
#include "m68k/m68k_cpu.h"

#include "../../src/frontend/m68k/amiga/amiga.h"

#include <stdio.h>
#include <string.h>

extern const emu_cpu_ops_t amiga_frontend;

#define MB 0x100000u
#define KB 1024u
#define ROM_SIZE (256u * KB)
#define ROM_AT 0xFC0000u
#define LOOP 0x20u /* in the ROM: bra.s * */
#define CHIPS 0xDFF000u
#define CIA_A 0xBFE001u
#define CIA_B 0xBFD000u

#define WIDE 720u
#define MOST_HIGH 568u
#define BEYOND 0x12345678u

#ifndef FIXTURE_MB
#define FIXTURE_MB 12u
#endif

static uint8_t g_ram[FIXTURE_MB * MB];
static uint8_t g_rom[ROM_SIZE];
static uint32_t g_pixels[WIDE * MOST_HIGH + 1u];
static uint32_t g_seen[WIDE * MOST_HIGH]; /* the last that was shown */
static uint32_t g_wide;
static uint32_t g_high;
static uint32_t g_shown;
static uint8_t g_lit[EMU_FB_DRIVES]; /* what each drive did in it */

static emu_bus_t g_bus;
static emu_fb_t g_fb;
static emu_input_t g_keyboard;
static emu_input_t g_mouse;
static emu_machine_io_t g_io;
static m68k_cpu_t *c;
static amiga_t *a;

static uint8_t g_sent[64];
static uint32_t g_nsent;
static const char *g_typed;
static uint32_t g_told;
static const uint8_t *g_told_of;
static bool g_alone;          /* nothing is connected to it */
static emu_media_t g_new;     /* a disk to put in, */
static unsigned g_new_in = 9u; /* in which drive */

static void shown(void *ctx, const emu_fb_frame_t *p)
{
    CHECK(ctx == &g_fb);
    CHECK(p->pixels == g_pixels);
    CHECK_EQ(p->stride, 4u * p->width);
    CHECK_EQ(p->format, EMU_FB_FMT_XRGB8888);
    CHECK_EQ(p->width, WIDE);
    CHECK(p->height <= MOST_HIGH);
    CHECK_EQ(g_pixels[WIDE * MOST_HIGH], BEYOND);
    g_wide = p->width;
    g_high = p->height;
    memcpy(g_seen, p->pixels, (size_t)p->stride * p->height);
    memcpy(g_lit, p->drive, sizeof(g_lit));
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

/* Of a string, which has no 0 in it: a 1 is one. */
static int serial_rx(void *ctx)
{
    int c = -1;

    CHECK(ctx == &g_nsent);
    if (g_typed != NULL && *g_typed != '\0') {
        c = (uint8_t)*g_typed++;
    }
    return (c == 1) ? 0 : c;
}

static void disk_written(void *ctx, const emu_media_t *disk)
{
    CHECK(ctx == &g_told);
    CHECK(disk->data == g_told_of);
    g_told++;
}

static bool new_disk(void *ctx, uint64_t frame, unsigned *drive, emu_media_t *disk)
{
    CHECK(ctx == &g_told);
    CHECK_EQ64(frame, a->agnus.frames);
    if (g_new_in > 1u) {
        return false;
    }
    *drive = g_new_in;
    *disk = g_new;
    g_new_in = 9u;
    return true;
}

/* ------------------------------------------------------------------ */

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v >> 16);
    put16(p + 2, v);
}

/* What the platform gives and does not take back is in g_io before this. */
static const char *switch_on(uint32_t ram, const char *options)
{
    const emu_cpu_ops_t *const ops = &amiga_frontend;
    emu_cpu_t *const cpu = ops->instance(0u);
    emu_boot_info_t info;
    const char *wrong;

    memset(g_rom, 0, sizeof(g_rom));
    put32(&g_rom[0], 0x00004000u);
    put32(&g_rom[4], ROM_AT + LOOP);
    put16(&g_rom[LOOP], 0x60FEu);

    c = (m68k_cpu_t *)(void *)cpu;
    a = amiga_machine();
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", ops->guest_map->ram_base, g_ram, ram));
    CHECK(emu_bus_add_rom(&g_bus, "flash", ops->guest_map->rom_base, g_rom,
                          sizeof(g_rom)));

    memset(&g_fb, 0, sizeof(g_fb));
    g_fb.pixels = g_pixels;
    g_fb.bytes = 4u * WIDE * MOST_HIGH;
    g_fb.present = shown;
    g_fb.ctx = &g_fb;
    g_pixels[WIDE * MOST_HIGH] = BEYOND;
    g_shown = 0u;
    g_nsent = 0u;
    g_typed = NULL;
    g_told = 0u;
    g_told_of = g_io.floppy[0].data;
    emu_input_init(&g_keyboard, EMU_INPUT_ID_KEYBOARD);
    emu_input_init(&g_mouse, EMU_INPUT_ID_MOUSE);
    g_io.display = &g_fb;
    g_io.keyboard = &g_keyboard;
    g_io.mouse = &g_mouse;
    g_io.serial_tx = serial_tx;
    g_io.serial_rx = serial_rx;
    g_io.serial_ctx = &g_nsent;
    g_io.new_disk = new_disk;
    g_io.disk_written = disk_written;
    g_io.disk_ctx = &g_told;
    if (g_alone) {
        memset(&g_io, 0, sizeof(g_io));
    }
    g_io.options = options;

    wrong = ops->attach(&g_io);
    if (wrong != NULL) {
        return wrong;
    }
    ops->init(cpu, &g_bus, 0u);
    CHECK(ops->add_core_devices(cpu, &g_bus, 0u));
    ops->reset(cpu, ops->guest_map->rom_base);
    memset(&info, 0, sizeof(info));
    info.ram_base = ops->guest_map->ram_base;
    info.ram_size = ram;
    ops->boot(cpu, &info);
    return (c->state == EMU_STATE_HALTED) ? c->halt_why : NULL;
}

static inline void fresh(const char *options)
{
    const char *const wrong = switch_on(MB, options);

    CHECK(wrong == NULL);
}

/* ------------------------------------------------------------------ */
/* As a program                                                        */
/* ------------------------------------------------------------------ */

static uint32_t rd(uint32_t addr, uint32_t size)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(emu_bus_read_slow(&g_bus, addr, size, &v), EMU_FAULT_NONE);
    return v;
}

static inline uint32_t rb(uint32_t addr)
{
    return rd(addr, 1u);
}

static inline uint32_t rw(uint32_t addr)
{
    return rd(addr, 2u);
}

static inline void wb(uint32_t addr, uint32_t v)
{
    CHECK_EQ(emu_bus_write_slow(&g_bus, addr, 1u, v), EMU_FAULT_NONE);
}

static void ww(uint32_t addr, uint32_t v)
{
    CHECK_EQ(emu_bus_write_slow(&g_bus, addr, 2u, v), EMU_FAULT_NONE);
}

/* A register of the chips, and two of them that are an address. */
static void reg(uint32_t r, uint32_t v)
{
    ww(CHIPS + r, v);
}

static inline void regl(uint32_t r, uint32_t v)
{
    reg(r, v >> 16);
    reg(r + 2u, v & 0xFFFFu);
}

/* The time from now, in colour clocks, with the processor doing nothing. */
static inline void pass(uint64_t clocks)
{
    c->cycles += clocks * a->cck;
    amiga_catch_up(a, c->cycles / a->cck);
}

static inline uint32_t levels(void)
{
    uint32_t v = 0u;

    for (uint32_t i = 1u; i < 8u; i++) {
        v |= (c->line[i] != 0u) ? 1u << i : 0u;
    }
    return v;
}

static uint32_t g_seed = 1u;

static inline uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

static inline uint32_t below(uint32_t n)
{
    return (uint32_t)((uint64_t)rnd() * n >> 32);
}

#endif /* AMIGA_FIXTURE_H */
