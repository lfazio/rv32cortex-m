/* SPDX-License-Identifier: Apache-2.0 */
/*
 * falcon_fixture.h - an Atari Falcon to ask things of, for the test files
 * that do: test_atarifalcon.c, and test_falconsound.c for what is heard.
 */
#ifndef FALCON_FIXTURE_H
#define FALCON_FIXTURE_H

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_dev.h"
#include "emu/emu_machine.h"
#include "m68k/m68k_cpu.h"

#include "../../src/frontend/m68k/st/falcon.h"

#include <stdio.h>
#include <string.h>

extern const emu_cpu_ops_t atari_falcon_frontend;

#define MB 0x100000u
#define ROM 0xE00000u
#define LOOP 0x20u /* in the ROM: bra.s * */
#define HANDLER 0x4000u /* in RAM: one for each vector, the same */
#define IO 0xFF8000u

#define VIDEO 0xFF8200u
#define PSG 0xFF8800u
#define SOUND 0xFF8900u
#define SCC 0xFF8C81u
#define DSP_PORT 0xFFA200u
#define MFP 0xFFFA01u

#define PIXELS (1280u * 960u)
#define BEYOND 0x12345678u

static uint8_t g_ram[14u * MB + 64u];
static uint8_t g_rom[0x100];
static uint32_t g_pixels[PIXELS + 1u];
static uint32_t g_end; /* past the last picture's last pixel */
static uint32_t g_seen[PIXELS]; /* the last that was shown */
static uint32_t g_wide;
static uint32_t g_high;
static uint32_t g_shown;
static uint8_t g_lit[EMU_FB_DRIVES]; /* what each drive did */

static emu_bus_t g_bus;
static emu_fb_t g_fb;
static emu_machine_io_t g_io;
static m68k_cpu_t *c;
static st_t *s;
static falcon_t *f;

static uint8_t g_sent[64];
static uint32_t g_nsent;
static const char *g_typed;
static uint32_t g_told;
static const uint8_t *g_told_of;

static void shown(void *ctx, const emu_fb_frame_t *p)
{
    CHECK(ctx == &g_fb);
    CHECK(p->pixels == g_pixels);
    CHECK_EQ(p->stride, 4u * p->width);
    CHECK_EQ(p->format, EMU_FB_FMT_XRGB8888);
    CHECK(p->palette == NULL);
    CHECK(p->width != 0u && p->height != 0u && p->width * p->height <= PIXELS);
    if (g_end == p->width * p->height) {
        CHECK_EQ(g_pixels[g_end], BEYOND);
    }
    g_end = p->width * p->height;
    g_pixels[g_end] = BEYOND;
    g_wide = p->width;
    g_high = p->height;
    memcpy(g_lit, p->drive, sizeof(g_lit));
    memcpy(g_seen, p->pixels, (size_t)p->stride * p->height);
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

static void disk_written(void *ctx, const emu_media_t *disk)
{
    CHECK(ctx == &g_told);
    CHECK(disk->data == g_told_of);
    g_told++;
}

/* ------------------------------------------------------------------ */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool g_no_rom;
static bool g_no_ram;
static bool g_full; /* the bus, of other things */

/* What the platform gives and does not take back is in g_io before this. */
static bool switch_on(uint32_t ram, const char *options)
{
    const emu_cpu_ops_t *const ops = &atari_falcon_frontend;
    emu_cpu_t *const cpu = ops->instance(0u);
    emu_boot_info_t info;

    memset(g_ram, 0, 0x20000u);
    memset(g_rom, 0, sizeof(g_rom));
    put32(&g_rom[0], 0x00008000u);
    put32(&g_rom[4], ROM + LOOP);
    g_rom[LOOP] = 0x60u;
    g_rom[LOOP + 1u] = 0xFEu;

    c = (m68k_cpu_t *)(void *)cpu;
    emu_bus_init(&g_bus);
    CHECK(g_no_ram ||
          emu_bus_add_ram(&g_bus, "ram", ops->guest_map->ram_base, g_ram, ram));
    CHECK(g_no_rom || emu_bus_add_rom(&g_bus, "flash", ops->guest_map->rom_base,
                                      g_rom, sizeof(g_rom)));

    memset(&g_fb, 0, sizeof(g_fb));
    g_fb.pixels = g_pixels;
    g_fb.bytes = 4u * PIXELS;
    g_fb.present = shown;
    g_fb.ctx = &g_fb;
    g_shown = 0u;
    g_end = 0u;
    g_nsent = 0u;
    g_typed = NULL;
    g_told = 0u;
    g_told_of = g_io.disk.data;
    g_io.display = &g_fb;
    g_io.serial_tx = serial_tx;
    g_io.serial_rx = serial_rx;
    g_io.serial_ctx = &g_nsent;
    g_io.disk_written = disk_written;
    g_io.disk_ctx = &g_told;
    g_io.options = options;

    if (s != NULL) {
        s->aliased = true; /* as an ST can leave the state they share */
    }
    if (ops->attach(&g_io) != NULL) {
        return false;
    }
    ops->init(cpu, &g_bus, 0u);
    CHECK(ops->add_core_devices(cpu, &g_bus, 0u));
    for (uint32_t a = 0x40000000u;
         g_full && emu_bus_add_ram(&g_bus, "other", a, g_rom, 16u); a += 16u) {
    }
    s = c->iack_ctx;
    f = falcon_of(s);
    ops->reset(cpu, ROM);
    memset(&info, 0, sizeof(info));
    info.ram_base = ops->guest_map->ram_base;
    info.ram_size = ram;
    ops->boot(cpu, &info);
    if (c->state == EMU_STATE_HALTED) {
        return false;
    }
    for (uint32_t v = 2u; v < 256u; v++) {
        put32(&g_ram[4u * v], HANDLER + 16u * v);
        g_ram[HANDLER + 16u * v] = 0x60u;
        g_ram[HANDLER + 16u * v + 1u] = 0xFEu;
    }
    c->ext.bus_fc = 5u; /* whoever asks below is the supervisor */
    return true;
}

static void fresh(const char *options)
{
    CHECK(switch_on(4u * MB, options));
}

/* ------------------------------------------------------------------ */

static emu_fault_t load(uint32_t addr, uint32_t size, uint32_t *v)
{
    *v = 0xDEADBEEFu;
    return emu_bus_read_slow(&g_bus, addr, size, v);
}

static emu_fault_t store(uint32_t addr, uint32_t size, uint32_t v)
{
    return emu_bus_write_slow(&g_bus, addr, size, v);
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

static uint32_t rw(uint32_t addr)
{
    return rd(addr, 2u);
}

static void wb(uint32_t addr, uint32_t v)
{
    CHECK_EQ(store(addr, 1u, v), EMU_FAULT_NONE);
}

static void ww(uint32_t addr, uint32_t v)
{
    CHECK_EQ(store(addr, 2u, v), EMU_FAULT_NONE);
}

/* What is due by now done, and the processor told of the next, whichever
 * was moved by which. The processor's clock is twice the chips'. */
static void events(void)
{
    st_events(s);
    for (uint32_t i = ST_EV_VIDEO + 1u; i < ST_EV_COUNT; i++) {
        CHECK(s->at[i] == ST_NEVER || c->deadline <= s->at[i] << 1);
    }
    for (uint32_t i = 0u; i < FALCON_EV_COUNT; i++) {
        CHECK(f->at[i] >= s->at[ST_EV_BOARD]);
    }
}

/* The clock, moved to `when`, of 8 MHz, and everything due by then done. */
static void at(uint64_t when)
{
    if (when > st_now(s) + ST_MS(10000u)) {
        CHECK(!"a moment that will come"); /* what was asked about is not due */
        return;
    }
    while (c->deadline <= when << 1) {
        c->cycles = c->deadline;
        events();
    }
    CHECK(c->cycles <= when << 1);
    c->cycles = when << 1;
    events();
}

static void later(uint64_t v)
{
    at(st_now(s) + v);
}

static void run_insns(uint32_t n)
{
    const uint64_t due = c->deadline;
    uint32_t did;

    c->deadline = ST_NEVER;
    (void)m68020_run_until(c, n, &did);
    c->deadline = due;
    c->ext.bus_fc = 5u;
}

static uint32_t g_rand = 1u;

static uint32_t draw(uint32_t n)
{
    g_rand = g_rand * 1103515245u + 12345u;
    return (g_rand >> 12) % n;
}

/* The sound chip's port A: bit 4 the DSP's reset, bit 7 the IDE disk's. */
static void port_a(uint32_t v)
{
    wb(PSG, 14u);
    wb(PSG + 2u, v);
}

/* Not every file that asks has a use for the next two. */
#if defined(__GNUC__)
#define MAYBE __attribute__((unused))
#else
#define MAYBE
#endif

/* The vector the processor goes to if it runs with this mask, or 0. */
MAYBE static uint32_t vector_taken(uint32_t mask)
{
    c->pc = ROM + LOOP;
    c->r[15] = 0x8000u;
    c->sr_sys = M68K_SR_S | (mask << M68K_SR_I_SHIFT);
    c->attn.why.irq = 1u;
    run_insns(2u);
    c->sr_sys = M68K_SR_S | M68K_SR_I;
    return (c->pc >= HANDLER && c->pc < HANDLER + 0x1000u) ? (c->pc - HANDLER) / 16u
                                                          : 0u;
}

/* A program in the DSP, which is let go of its reset with that next. */
MAYBE static void dsp_program(const uint32_t *words, uint32_t n)
{
    port_a(0x10u);
    port_a(0x00u);
    for (uint32_t i = 0u; i < n; i++) {
        dsp56001_poke_mem(&f->dsp, DSP56001_P, (uint16_t)(0x40u + i), words[i]);
    }
    f->dsp.state = DSP56001_RUNNING;
    f->dsp.pc = 0x40u;
}

#endif /* FALCON_FIXTURE_H */
