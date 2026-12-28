/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_ataritt.c - the Atari TT, what it has that an STE has not.
 *
 * Expected values are the TT030 Hardware Reference Manual's (June 1990) and
 * the MC146818A's data sheet's. What the manual does not say and tt.h
 * chooses -- how long a line is, what is on the lines of a missing chip --
 * is marked where it is asked. The chips themselves have tests of their
 * own: test_scsi.c, test_z85c30.c, test_mc68901.c.
 */

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_dev.h"
#include "emu/emu_jit.h"
#include "emu/emu_machine.h"
#include "m68k/m68k_cpu.h"

#include "../../src/frontend/m68k/st/tt.h"

#include <stdio.h>
#include <string.h>

extern const emu_cpu_ops_t atari_tt_frontend;

#define MB 0x100000u
#define ROM 0xE00000u
#define FAST_RAM 0x01000000u
#define IMAGE 0xFF000000u
#define IO 0xFF8000u
#define LOOP 0x20u /* in the ROM: bra.s * */
#define HANDLER 0x4000u /* in RAM: one for each vector, the same */
#define CODE 0x10000u

#define SCU 0xFF8E00u
#define RTC 0xFF8961u
#define VIDEO 0xFF8200u
#define SCSI_DMA 0xFF8700u
#define NCR 0xFF8781u
#define SCC_DMA 0xFF8C00u
#define SCC 0xFF8C81u
#define MFP2 0xFFFA81u

static uint8_t g_ram[26u * MB];
static uint8_t g_rom[0x100];
#define PIXELS (1280u * 960u)
#define BEYOND 0x12345678u
static uint32_t g_pixels[PIXELS + 1u];
static uint32_t g_end; /* past the last picture's last pixel */
static uint32_t g_seen[1280u * 960u]; /* the last that was shown */
static uint8_t g_disk[256u * 512u];
static uint32_t g_wide;
static uint32_t g_high;
static uint32_t g_shown;
static uint8_t g_lit[EMU_FB_DRIVES]; /* what each drive did */

static emu_bus_t g_bus;
static emu_fb_t g_fb;
static emu_machine_io_t g_io;
static m68k_cpu_t *c;
static st_t *s;
static tt_t *t;

static uint8_t g_sent[64];
static uint32_t g_nsent;
static const char *g_typed;
static uint32_t g_told;

static void shown(void *ctx, const emu_fb_frame_t *f)
{
    CHECK(ctx == &g_fb);
    CHECK(f->pixels == g_pixels);
    CHECK_EQ(f->stride, 4u * f->width);
    CHECK_EQ(f->format, EMU_FB_FMT_XRGB8888);
    CHECK(f->palette == NULL);
    if (g_end == f->width * f->height) {
        CHECK_EQ(g_pixels[g_end], BEYOND);
    }
    g_end = f->width * f->height;
    g_pixels[g_end] = BEYOND;
    g_wide = f->width;
    g_high = f->height;
    memcpy(g_seen, f->pixels, (size_t)f->stride * f->height);
    memcpy(g_lit, f->drive, sizeof(g_lit));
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
    CHECK(disk->data == g_disk);
    g_told++;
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

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool g_no_rom;
static bool g_no_ram;

static bool switch_on(uint32_t ram, const char *options)
{
    const emu_cpu_ops_t *const ops = &atari_tt_frontend;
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
    g_io.display = &g_fb;
    g_io.serial_tx = serial_tx;
    g_io.serial_rx = serial_rx;
    g_io.serial_ctx = &g_nsent;
    g_io.disk_written = disk_written;
    g_io.disk_ctx = &g_told;
    g_io.options = options;

    if (ops->attach(&g_io) != NULL) {
        return false;
    }
    ops->init(cpu, &g_bus, 0u);
    CHECK(ops->add_core_devices(cpu, &g_bus, 0u));
    s = c->iack_ctx;
    t = tt_of(s);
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
    CHECK(switch_on(6u * MB, options));
}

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

static void wr(uint32_t addr, uint32_t size, uint32_t v)
{
    CHECK_EQ(store(addr, size, v), EMU_FAULT_NONE);
}

static void wb(uint32_t addr, uint32_t v)
{
    wr(addr, 1u, v);
}

/* What is due by now done, and the processor told of the next, whichever
 * was moved by which. */
static void events(void)
{
    st_events(s);
    for (uint32_t i = ST_EV_VIDEO + 1u; i < ST_EV_COUNT; i++) {
        CHECK(s->at[i] == ST_NEVER || c->deadline <= s->at[i] << 2);
    }
}

/* The clock, moved to `when`, of 8 MHz, and everything due by then done. */
static void at(uint64_t when)
{
    while (c->deadline <= when << 2) {
        c->cycles = c->deadline;
        events();
    }
    CHECK(c->cycles <= when << 2);
    c->cycles = when << 2;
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

static uint32_t handler(void)
{
    return (c->pc >= HANDLER && c->pc < HANDLER + 0x1000u)
               ? (c->pc - HANDLER) / 16u
               : 0u;
}

/* The vector the processor goes to if it runs with this mask, or 0. */
static uint32_t vector_taken(uint32_t mask)
{
    c->pc = ROM + LOOP;
    c->r[15] = 0x8000u;
    c->sr_sys = M68K_SR_S | (mask << M68K_SR_I_SHIFT);
    c->attn.why.irq = 1u;
    run_insns(2u);
    c->sr_sys = M68K_SR_S | M68K_SR_I;
    return handler();
}

#include "tos_mmu.h"

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

static void test_sizes(void)
{
    static const uint8_t k[][3] = {/* MB: given, ST-RAM, TT-RAM */
                                   {2u, 2u, 0u},    {3u, 2u, 0u},   {4u, 4u, 0u},
                                   {5u, 4u, 0u},    {6u, 2u, 4u},   {7u, 2u, 4u},
                                   {8u, 4u, 4u},    {9u, 4u, 4u},   {10u, 10u, 0u},
                                   {13u, 10u, 0u},  {14u, 10u, 4u}, {17u, 10u, 4u},
                                   {18u, 2u, 16u},  {19u, 2u, 16u}, {20u, 4u, 16u},
                                   {25u, 4u, 16u},  {26u, 10u, 16u}};
    uint32_t v;

    CHECK(!switch_on(2u * MB - 0x10000u, NULL));
    CHECK(strstr(c->halt_why, "at least 2 MB") != NULL);
    g_no_ram = true;
    CHECK(!switch_on(2u * MB, NULL));
    CHECK(strstr(c->halt_why, "at least 2 MB") != NULL);
    g_no_ram = false;
    g_no_rom = true; /* a program alone: its stack at the RAM's end */
    CHECK(switch_on(4u * MB, NULL));
    CHECK_EQ(c->r[15], 4u * MB);
    CHECK_EQ(load(ROM, 4u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(load(IMAGE + ROM, 4u, &v), EMU_FAULT_LOAD);
    g_no_rom = false;
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t st = k[i][1] * MB;
        const uint32_t fast = k[i][2] * MB;

        CHECK(switch_on(k[i][0] * MB, NULL));
        CHECK_EQ(c->pc, ROM + LOOP);
        CHECK_EQ(c->r[15], 0x8000u);
        wr(st - 4u, 4u, 0x12345678u);
        CHECK_EQ(get32(&g_ram[st - 4u]), 0x12345678u);
        CHECK_EQ(rd(IMAGE + st - 4u, 4u), 0x12345678u);
        if (st < 10u * MB) { /* a choice: ones up to where there could be some */
            wr(st, 4u, 0u);
            CHECK_EQ(rd(st, 4u), 0xFFFFFFFFu);
            CHECK_EQ(rd(IMAGE + 10u * MB - 2u, 2u), 0xFFFFu);
        }
        CHECK_EQ(load(10u * MB, 4u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(load(ROM - 4u, 4u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(load(IMAGE + 10u * MB, 2u, &v), EMU_FAULT_LOAD);
        if (fast != 0u) {
            wr(FAST_RAM, 4u, 0x9ABCDEF0u);
            CHECK_EQ(get32(&g_ram[st]), 0x9ABCDEF0u);
            wr(FAST_RAM + fast - 1u, 1u, 0x5Au);
            CHECK_EQ(g_ram[st + fast - 1u], 0x5Au);
        }
        CHECK_EQ(load(FAST_RAM + fast, 4u, &v), EMU_FAULT_LOAD);
    }
    CHECK_EQ(rd(0u, 4u), 0x8000u); /* the ROM's first eight bytes */
    CHECK_EQ(rd(4u, 4u), ROM + LOOP);
    CHECK_EQ(rd(IMAGE + ROM + 4u, 4u), ROM + LOOP);
    CHECK_EQ(store(0u, 4u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(store(ROM, 4u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(rd(0xFA0000u, 2u), 0xFFFFu);
    CHECK_EQ(rd(IMAGE + 0xFBFFFEu, 2u), 0xFFFFu);
    CHECK_EQ(load(0xFE000000u, 2u, &v), EMU_FAULT_LOAD); /* the VME bus */

    CHECK(switch_on(2u * MB, "monitor=mono"));
    CHECK_EQ(rb(0xFFFA01u) & 0x80u, 0u);
    CHECK(switch_on(2u * MB, "monitor=colour,port=modem1"));
    CHECK_EQ(rb(0xFFFA01u) & 0x80u, 0x80u);
    CHECK(!switch_on(2u * MB, "port=modem3"));
    CHECK(!switch_on(2u * MB, "monitor=green"));
}

/* The code at CODE, by whom, and the vector it ended at, or 0. */
static uint32_t run_code(const uint16_t *w, uint32_t n, bool super)
{
    for (uint32_t i = 0u; i < n; i++) {
        g_ram[CODE + 2u * i] = (uint8_t)(w[i] >> 8);
        g_ram[CODE + 2u * i + 1u] = (uint8_t)w[i];
    }
    g_ram[CODE + 2u * n] = 0x60u;
    g_ram[CODE + 2u * n + 1u] = 0xFEu;
    c->pc = CODE;
    m68k_set_sr(c, M68K_SR_S | M68K_SR_I);
    c->r[15] = 0x8000u;
    m68k_set_sr(c, (super ? M68K_SR_S : 0u) | M68K_SR_I);
    c->ext.code_span = 0u; /* where it found its code, for whoever it was */
    run_insns(n + 2u);
    CHECK(c->state != EMU_STATE_HALTED);
    m68k_set_sr(c, M68K_SR_S | M68K_SR_I);
    return handler();
}
#define RUN_CODE(super, ...)                                                   \
    run_code((const uint16_t[]){__VA_ARGS__},                                  \
             sizeof((const uint16_t[]){__VA_ARGS__}) / 2u, super)

/* The first 2 KB and the chips are for the supervisor, by the cycle's
 * function code and not by who runs. */
static void test_protection(void)
{
    fresh(NULL);
    g_ram[0x7FEu] = 0x5Au;
    CHECK_EQ(RUN_CODE(true, 0x1038u, 0x07FEu), 0u); /* move.b $7FE.w,d0 */
    CHECK_EQ(c->r[0] & 0xFFu, 0x5Au);
    CHECK_EQ(RUN_CODE(false, 0x1038u, 0x07FEu), 2u);
    CHECK_EQ(RUN_CODE(false, 0x11C0u, 0x07FEu), 2u); /* move.b d0,$7FE.w */
    CHECK_EQ(RUN_CODE(false, 0x1039u, 0xFF00u, 0x07FEu), 2u); /* the image */
    CHECK_EQ(RUN_CODE(false, 0x1038u, 0x0800u), 0u);
    CHECK_EQ(RUN_CODE(true, 0x1039u, 0x00FFu, 0x8001u), 0u);
    CHECK_EQ(RUN_CODE(false, 0x1039u, 0x00FFu, 0x8001u), 2u);
    CHECK_EQ(RUN_CODE(true, 0x1038u, 0x8001u), 0u); /* by a short address */
    CHECK_EQ(RUN_CODE(false, 0x1038u, 0x8001u), 2u);

#if EMU_HAVE_JIT
    /* and a block finds them there, for the supervisor alone, without a call to
     * the interpreter: every other program looks at them all the time */
    {
        const emu_region_t *r = NULL;

        m68k_set_sr(c, M68K_SR_S | M68K_SR_I);
        CHECK(m68k_code_plain(c, 8u, 4u, true, &r) == &g_ram[8]);
        CHECK(m68k_code_plain(c, 0x7FCu, 4u, false, &r) == &g_ram[0x7FCu]);
        CHECK(r == NULL); /* not to be kept, for a user would find it */
        CHECK(m68k_code_plain(c, 0x800u, 4u, true, &r) == &g_ram[0x800u]);
        r = NULL;
        m68k_set_sr(c, M68K_SR_I);
        CHECK(m68k_code_plain(c, 0x7FCu, 4u, false, &r) == NULL);
        CHECK(m68k_code_plain(c, 0x800u, 4u, true, &r) == &g_ram[0x800u]);
        m68k_set_sr(c, M68K_SR_S | M68K_SR_I);
    }
#endif

    /* MOVES asks in another's name */
    CHECK_EQ(RUN_CODE(true, 0x7001u, 0x4E7Bu, 0x0000u, /* movec d0,sfc */
                      0x0E38u, 0x0000u, 0x07FEu), /* moves.b $7FE.w,d0 */
             2u);
    CHECK_EQ(RUN_CODE(true, 0x7005u, 0x4E7Bu, 0x0000u, 0x0E38u, 0x0000u, 0x07FEu),
             0u);
    CHECK_EQ(c->r[0], 0x5Au);

    /* and a table search in the supervisor's, for a user's program: 256
     * pages of 16 MB, their table where a user may not look */
    for (uint32_t i = 0u; i < 256u; i++) {
        put32(&g_ram[0x400u + 4u * i], i << 24 | 1u);
    }
    put32(&g_ram[0x9000u], 0x7FFF0002u); /* the root: short, no limit */
    put32(&g_ram[0x9004u], 0x00000400u);
    put32(&g_ram[0x9008u], 0x80F08900u);
    CHECK_EQ(RUN_CODE(true, 0x41F9u, 0x0000u, 0x9000u, /* lea $9000,a0 */
                      0xF010u, 0x4C00u, /* pmove (a0),crp */
                      0xF028u, 0x4000u, 0x0008u), /* pmove 8(a0),tc */
             0u);
    CHECK_EQ(g_ram[0x403u], 0x09u); /* it was used, and says so */
    CHECK_EQ(RUN_CODE(false, 0x7007u, 0x1239u, 0x0100u, 0x0000u), 0u);
    CHECK_EQ(c->r[0], 7u);
    CHECK_EQ(g_ram[0x407u], 0x09u); /* and TT-RAM's page now */
    CHECK_EQ(RUN_CODE(false, 0x1038u, 0x07FEu), 2u);
}

/* ------------------------------------------------------------------ */
/* The I/O map: V of the manual                                        */
/* ------------------------------------------------------------------ */

static bool answers(uint32_t off)
{
    static const uint16_t k[][2] = {
        {0x0000u, 0x0002u}, {0x0200u, 0x0264u}, {0x0400u, 0x0600u},
        {0x0700u, 0x0716u}, {0x0780u, 0x0790u}, {0x0960u, 0x0964u},
        {0x0C00u, 0x0C16u}, {0x0C80u, 0x0C88u}, {0x0E00u, 0x0E20u},
        {0x1200u, 0x1202u}, {0x7A00u, 0x7A40u}, {0x7A80u, 0x7AC0u}};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        if (off >= k[i][0] && off < k[i][1]) {
            return true;
        }
    }
    return false;
}

static void test_io_map(void)
{
    uint32_t wrong = 0u;
    uint32_t asked = 0u;

    fresh(NULL);
    for (uint32_t off = 0u; off < 0x8000u; off += 2u) {
        const uint32_t page = off >> 8;
        const emu_fault_t want = answers(off) ? EMU_FAULT_NONE : EMU_FAULT_LOAD;
        uint32_t v;

        /* an STE's: test_atarist.c's */
        if (page == 0x06u || page == 0x08u || page == 0x7Cu || page == 0x7Du ||
            (page == 0x09u && (off < 0x0960u || off >= 0x0964u))) {
            continue;
        }
        asked++;
        wrong += load(IO + off, 2u, &v) != want;
        wrong += load(IMAGE + IO + off, 2u, &v) != want;
        wrong += load(IO + off + 1u, 1u, &v) != want;
        if (off < 0x7A00u || off >= 0x7A40u) {
            wrong += load(IO + off, 1u, &v) != want;
        }
        if (want != EMU_FAULT_NONE) {
            wrong += store(IO + off, 2u, 0u) != EMU_FAULT_STORE;
            wrong += store(IO + off + 1u, 1u, 0u) != EMU_FAULT_STORE;
        }
    }
    CHECK_EQ(asked, 0x4000u - 5u * 128u + 2u);
    CHECK_EQ(wrong, 0u);
    for (uint32_t off = 0x0964u; off < 0x0A00u; off += 2u) { /* past the clock */
        uint32_t v;

        CHECK_EQ(load(IO + off, 2u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(load(IO + off + 1u, 1u, &v), EMU_FAULT_LOAD);
    }

    /* a chip on the low half of the bus leaves ones on the other */
    fresh(NULL);
    wr(SCU + 0x08u, 2u, 0x1234u);
    CHECK_EQ(rd(SCU + 0x08u, 2u), 0xFF34u);
    CHECK_EQ(rb(SCU + 0x08u), 0xFFu);
    CHECK_EQ(rb(SCU + 0x09u), 0x34u);
    wb(SCU + 0x08u, 0x56u); /* and it hears nothing of that one */
    CHECK_EQ(rb(SCU + 0x09u), 0x34u);
    wb(MFP2 + 0x16u, 0x50u);
    CHECK_EQ(rd(MFP2 + 0x15u, 2u), 0xFF50u);
    CHECK_EQ(rb(MFP2 + 0x15u), 0xFFu);
    wb(MFP2 + 0x15u, 0x60u);
    CHECK_EQ(rb(MFP2 + 0x16u), 0x50u);
    wr(MFP2 + 0x2Fu, 2u, 0u);
    CHECK_EQ(rd(MFP2 + 0x2Fu, 2u), 0xFFFFu); /* past its last register */
    wr(NCR - 1u, 2u, 0xFFA5u);
    CHECK_EQ(t->ncr.odr, 0xA5u);
    wb(NCR - 1u, 0x5Au);
    CHECK_EQ(t->ncr.odr, 0xA5u);
    wb(NCR + 1u, 0u);
    wb(NCR, 0u);
    CHECK_EQ(rd(NCR + 1u, 2u), 0xFF00u);
    CHECK_EQ(rb(NCR + 1u), 0xFFu);
    wb(NCR + 1u, 0x02u);
    CHECK_EQ(rb(NCR + 2u), 0u);
    wr(NCR + 1u, 2u, 0x0002u);
    CHECK_EQ(rb(NCR + 2u), 0x02u);
    CHECK_EQ(rd(SCC - 1u, 2u), 0xFF44u);
    CHECK_EQ(rb(SCC - 1u), 0xFFu);
    wb(SCC - 1u, 0x01u);
    CHECK_EQ(rb(SCC), 0x44u);
    wr(SCC - 1u, 2u, 0x0001u);
    CHECK_EQ(rb(SCC), 0x07u);

    /* the memory's register, and the switches: a floppy of 1.44 MB and the
     * sound, and nothing else is said of the rest */
    wb(0xFF8001u, 0xFAu);
    CHECK_EQ(rb(0xFF8001u), 0x0Au);
    CHECK_EQ(rd(0xFF8000u, 2u), 0xFF0Au);
    CHECK_EQ(rb(0xFF8000u), 0xFFu);
    wb(0xFF8000u, 0x05u);
    CHECK_EQ(rb(0xFF8001u), 0x0Au);
    wr(0xFF8000u, 2u, 0x0005u);
    CHECK_EQ(rb(0xFF8001u), 0x05u);
    g_ram[2u * MB - 1u] = 0x5Au; /* and the RAM stays where it is */
    g_ram[0x120000u] = 0xA5u;
    CHECK_EQ(rb(2u * MB - 1u), 0x5Au);
    CHECK_EQ(rb(IMAGE + 0x120000u), 0xA5u);
    CHECK_EQ(rb(0x120000u), 0xA5u);
    CHECK_EQ(rd(2u * MB, 2u), 0xFFFFu);

    /* what it has of an STE's: the sound, and the floppy's density */
    wr(0xFF8900u, 2u, 0u);
    CHECK_EQ(rd(0xFF8900u, 2u), 0u);
    wr(0xFF860Eu, 2u, 0u);
    CHECK_EQ(rb(0xFF9200u) & 0xC0u, 0x80u);
    CHECK_EQ(rd(0xFF9200u, 2u), rb(0xFF9200u) << 8 | rb(0xFF9201u));
    wr(0xFF9200u, 2u, 0u);
    CHECK_EQ(rb(0xFF9200u) & 0xC0u, 0x80u);
}

/* ------------------------------------------------------------------ */
/* The interrupts and their two masks: II.5                            */
/* ------------------------------------------------------------------ */

static void test_scu(void)
{
    fresh(NULL);
    for (uint32_t i = 1u; i < 16u; i += 2u) {
        CHECK_EQ(rb(SCU + i), 0u);
    }
    CHECK_EQ(rb(SCU + 0x11u), 0xFFu);
    wb(SCU + 1u, 0xFFu);
    wb(SCU + 0xDu, 0xFFu);
    CHECK_EQ(rb(SCU + 1u), 0xFEu); /* bit 0 is nobody's */
    CHECK_EQ(rb(SCU + 0xDu), 0xFEu);
    wb(SCU + 9u, 0xA5u);
    wb(SCU + 0xBu, 0x5Au);
    wb(SCU + 3u, 0xFFu); /* read only */
    wb(SCU + 0xFu, 0xFFu);
    CHECK_EQ(rb(SCU + 9u), 0xA5u);
    CHECK_EQ(rb(SCU + 0xBu), 0x5Au);
    CHECK_EQ(rb(SCU + 3u), 0u);
    CHECK_EQ(rb(SCU + 0xFu), 0u);

    /* level 1, by a bit; its state comes before the mask */
    wb(SCU + 5u, 0xFFu);
    CHECK_EQ(rb(SCU + 5u), 1u);
    CHECK_EQ(rb(SCU + 3u), 1u << 1);
    CHECK_EQ(vector_taken(0u), 25u);
    CHECK_EQ(vector_taken(1u), 0u);
    CHECK_EQ(vector_taken(0u), 25u); /* until it is taken away */
    wb(SCU + 1u, 0xFCu);
    CHECK_EQ(vector_taken(0u), 0u);
    CHECK_EQ(rb(SCU + 3u), 1u << 1);
    wb(SCU + 1u, 0x02u);
    CHECK_EQ(vector_taken(0u), 25u);
    wb(SCU + 5u, 0xFEu);
    CHECK_EQ(rb(SCU + 5u), 0u);
    CHECK_EQ(vector_taken(0u), 0u);

    /* level 3 goes to the VME bus and comes back: both masks */
    wb(SCU + 7u, 0x01u);
    CHECK_EQ(rb(SCU + 7u), 1u);
    CHECK_EQ(rb(SCU + 3u), 1u << 3);
    CHECK_EQ(rb(SCU + 0xFu), 1u << 3);
    for (uint32_t i = 0u; i < 4u; i++) {
        wb(SCU + 1u, ((i & 1u) != 0u) ? 0x08u : 0xF6u);
        wb(SCU + 0xDu, ((i & 2u) != 0u) ? 0x08u : 0xF6u);
        CHECK_EQ(vector_taken(2u), (i == 3u) ? 27u : 0u);
    }
    wb(SCU + 7u, 0x00u);
    CHECK_EQ(vector_taken(0u), 0u);

    /* level 6, the two MFPs': behind the second mask alone */
    wb(SCU + 1u, 0u);
    wb(SCU + 0xDu, 1u << 6);
    wb(0xFFFA17u, 0x40u);
    wb(MFP2 + 0x16u, 0x50u);
    wb(0xFFFA09u, 0x20u); /* timer C of each */
    wb(0xFFFA15u, 0x20u);
    wb(MFP2 + 0x08u, 0x20u);
    wb(MFP2 + 0x14u, 0x20u);
    wb(0xFFFA23u, 1u);
    wb(MFP2 + 0x22u, 1u);
    wb(0xFFFA1Du, 0x10u);
    later(ST_US(10u));
    CHECK_EQ(rb(SCU + 0xFu), 1u << 6);
    CHECK_EQ(rb(SCU + 3u), 0u);
    CHECK_EQ(vector_taken(5u), 0x45u);
    CHECK_EQ(vector_taken(5u), 0u);
    wb(0xFFFA1Du, 0u);
    wb(MFP2 + 0x1Cu, 0x10u);
    later(ST_US(10u));
    CHECK_EQ(vector_taken(6u), 0u);
    wb(SCU + 0xDu, 0xBEu);
    CHECK_EQ(vector_taken(5u), 0u);
    wb(SCU + 0xDu, 0x40u);
    CHECK_EQ(vector_taken(5u), 0x55u);
    CHECK_EQ(rb(SCU + 0xFu), 0u);
    /* one timer's end leaves the other's to come, with nobody asking */
    wb(MFP2 + 0x08u, 0x30u); /* C, and D twice as long */
    wb(MFP2 + 0x14u, 0x30u);
    wb(MFP2 + 0x24u, 2u);
    wb(MFP2 + 0x1Cu, 0x11u);
    later(ST_US(2u));
    CHECK_EQ(t->mfp.ipr, 0x20u);
    later(ST_US(2u));
    CHECK_EQ(t->mfp.ipr, 0x30u);
    wb(MFP2 + 0x1Cu, 0x10u);
    wb(MFP2 + 0x08u, 0x20u);
    CHECK_EQ(vector_taken(5u), 0x55u);
    /* both at once: the TT's own, a choice, and then the other */
    wb(0xFFFA1Du, 0x10u);
    later(ST_US(10u));
    CHECK_EQ(vector_taken(5u), 0x55u);
    CHECK_EQ(vector_taken(5u), 0x45u);
    CHECK_EQ(vector_taken(5u), 0u);

    /* the video's, once each, and gone when they are taken */
    wb(0xFFFA1Du, 0u);
    wb(MFP2 + 0x1Cu, 0u);
    wb(SCU + 0xDu, 0u);
    wb(SCU + 1u, (1u << 2) | (1u << 4));
    later(ST_MS(20u));
    CHECK_EQ(rb(SCU + 3u), (1u << 2) | (1u << 4));
    CHECK_EQ(vector_taken(1u), 28u);
    CHECK_EQ(rb(SCU + 3u), 1u << 2);
    CHECK_EQ(vector_taken(1u), 26u);
    CHECK_EQ(vector_taken(1u), 0u);
    CHECK_EQ(rb(SCU + 3u), 0u);

    /* the RESET line takes the masks and the requests, and not the two
     * registers that only power does */
    wb(SCU + 5u, 1u);
    wb(SCU + 7u, 1u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(rb(SCU + 1u) | rb(SCU + 3u) | rb(SCU + 5u) | rb(SCU + 7u) |
                 rb(SCU + 0xDu) | rb(SCU + 0xFu),
             0u);
    CHECK_EQ(rb(SCU + 9u), 0xA5u);
    CHECK_EQ(rb(SCU + 0xBu), 0x5Au);
    wb(SCU + 1u, 0xFEu);
    CHECK_EQ(vector_taken(0u), 0u);
    fresh(NULL);
    CHECK_EQ(rb(SCU + 9u) | rb(SCU + 0xBu), 0u);
}

/* ------------------------------------------------------------------ */
/* The clock: the MC146818A's data sheet                               */
/* ------------------------------------------------------------------ */

#define PIE 0x40u
#define AIE 0x20u
#define UIE 0x10u
#define SET 0x80u
#define BINARY 0x04u
#define H24 0x02u

/* Hours go by here, and nobody looks at the picture: the beam waits. */
static void pass(uint64_t v)
{
    t->video.line_at += v;
    s->at[ST_EV_VIDEO] += v;
    later(v);
}

/* At the moment it was switched on, from which its seconds count. */
static void fresh_clock(void)
{
    fresh(NULL);
    c->cycles = 0u;
}

static uint32_t clk(uint32_t reg)
{
    wb(RTC, reg);
    return rb(RTC + 2u);
}

static void set_clk(uint32_t reg, uint32_t v)
{
    wb(RTC, reg);
    wb(RTC + 2u, v);
}

/* year, month, day, weekday, hour, minute, second */
typedef struct {
    uint8_t v[7];
} date_t;
static const uint8_t k_reg[7] = {9u, 8u, 7u, 6u, 4u, 2u, 0u};

static void is_date(int line, const date_t *want)
{
    bool same = true;

    for (uint32_t i = 0u; i < 7u; i++) {
        same = same && clk(k_reg[i]) == want->v[i];
    }
    if (!same) {
        printf("  line %d: %02x-%02x-%02x (%02x) %02x:%02x:%02x\n", line, clk(9u),
               clk(8u), clk(7u), clk(6u), clk(4u), clk(2u), clk(0u));
    }
    CHECK(same);
}
#define IS_DATE(...) is_date(__LINE__, &(const date_t){{__VA_ARGS__}})

static void set_date(uint32_t how, const date_t *d)
{
    set_clk(11u, SET | how);
    for (uint32_t i = 0u; i < 7u; i++) {
        set_clk(k_reg[i], d->v[i]);
    }
    set_clk(11u, how);
}
#define SET_DATE(how, ...) set_date(how, &(const date_t){{__VA_ARGS__}})

static void test_calendar(void)
{
    static const uint8_t k_days[12] = {31u, 28u, 31u, 30u, 31u, 30u,
                                       31u, 31u, 30u, 31u, 30u, 31u};

    /* from the platform's time; the year is from 1968, as TOS has it */
    g_io.wall_time = 951782399u; /* Monday 28 February 2000, 23:59:59 */
    fresh_clock();
    IS_DATE(32u, 2u, 28u, 2u, 23u, 59u, 59u);
    pass(ST_HZ - 1u);
    IS_DATE(32u, 2u, 28u, 2u, 23u, 59u, 59u);
    pass(1u);
    IS_DATE(32u, 2u, 29u, 3u, 0u, 0u, 0u);
    pass(86400ull * ST_HZ);
    IS_DATE(32u, 3u, 1u, 4u, 0u, 0u, 0u);
    g_io.wall_time = 983404799u; /* Wednesday 28 February 2001 */
    fresh_clock();
    pass(ST_HZ);
    IS_DATE(33u, 3u, 1u, 5u, 0u, 0u, 0u);
    g_io.wall_time = 946684799u; /* Friday 31 December 1999 */
    fresh_clock();
    IS_DATE(31u, 12u, 31u, 6u, 23u, 59u, 59u);
    pass(ST_HZ);
    IS_DATE(32u, 1u, 1u, 7u, 0u, 0u, 0u);
    pass(86400ull * ST_HZ);
    IS_DATE(32u, 1u, 2u, 1u, 0u, 0u, 0u);
    g_io.wall_time = 1789516800u + 3661u; /* Wednesday 16 September 2026 */
    fresh_clock();
    IS_DATE(58u, 9u, 16u, 4u, 1u, 1u, 1u);
    g_io.wall_time = 3155759999u; /* Tuesday 31 December 2069 */
    fresh_clock();
    IS_DATE(1u, 12u, 31u, 3u, 23u, 59u, 59u);
    {
        uint32_t year = 1970u;
        uint32_t month = 1u;
        uint32_t day = 1u;
        uint32_t wrong = 0u;

        for (uint32_t n = 0u; n < 49710u; n++) { /* all that 32 bits have */
            const bool leap = year % 4u == 0u && (year % 100u != 0u || year == 2000u);

            mc146818_init(&t->rtc, 86400u * n + 1u);
            wrong += t->rtc.reg[9] != (year - 1968u) % 100u ||
                     t->rtc.reg[8] != month || t->rtc.reg[7] != day ||
                     t->rtc.reg[6] != (n + 4u) % 7u + 1u;
            if (++day > k_days[month - 1u] + ((month == 2u && leap) ? 1u : 0u)) {
                day = 1u;
                month++;
            }
            if (month > 12u) {
                month = 1u;
                year++;
            }
        }
        CHECK_EQ(wrong, 0u);
        CHECK_EQ(year, 2106u);
    }
    g_io.wall_time = 0u; /* none: a day of 1993 */
    fresh_clock();
    IS_DATE(25u, 1u, 1u, 6u, 0u, 0u, 0u);
    for (uint32_t h = 0u; h < 24u; h++) {
        mc146818_init(&t->rtc, 86400u + 3600u * h + 59u * 60u);
        IS_DATE(2u, 1u, 2u, 6u, h, 59u, 0u);
        mc146818_init(&t->rtc, 86400u + 3600u * h);
        IS_DATE(2u, 1u, 2u, 6u, h, 0u, 0u);
    }

    /* the end of every month, in binary and in decimal */
    for (uint32_t i = 0u; i < 96u; i++) {
        const uint32_t month = i % 12u + 1u;
        const uint32_t year = i / 12u % 4u + 96u;
        const uint32_t days = k_days[month - 1u] + (month == 2u && year == 96u);
        const bool bcd = i >= 48u;
#define AS(v) (uint8_t)(bcd ? (v) / 10u * 16u + (v) % 10u : (v))
        const uint8_t next =
            (uint8_t)((month == 12u) ? (year == 99u) ? 0u : year + 1u : year);

        SET_DATE(H24 | (bcd ? 0u : BINARY), AS(year), AS(month), AS(days - 1u), 6u,
                 AS(23u), AS(59u), AS(59u));
        pass(ST_HZ);
        IS_DATE(AS(year), AS(month), AS(days), 7u, 0u, 0u, 0u);
        pass(86400ull * ST_HZ);
        IS_DATE(AS(next), AS(month % 12u + 1u), 1u, 1u, 0u, 0u, 0u);
    }

    /* a month there is none of: 31 days, and the next is one there is */
    for (uint32_t i = 0u; i < 3u; i++) {
        static const uint8_t k_none[3] = {0u, 13u, 255u};

        SET_DATE(H24 | BINARY, 50u, k_none[i], 30u, 1u, 23u, 59u, 59u);
        pass(ST_HZ);
        IS_DATE(50u, k_none[i], 31u, 2u, 0u, 0u, 0u);
        pass(86400ull * ST_HZ);
        IS_DATE((i == 0u) ? 50u : 51u, 1u, 1u, 3u, 0u, 0u, 0u);
    }

    /* table 3's hours, of 24 and of twice 12, in both */
    for (uint32_t how = 0u; how < 4u; how++) {
        const uint32_t mode = how << 1;
        const bool bcd = (mode & BINARY) == 0u;
        const bool twelve = (mode & H24) == 0u;

        SET_DATE(mode, 1u, 1u, 1u, 1u, twelve ? AS(12u) : 0u, AS(59u), AS(9u));
        for (uint32_t h = 0u; h < 24u; h++) {
            const uint32_t of = (h % 12u == 0u) ? 12u : h % 12u;

            IS_DATE(1u, 1u, 1u, 1u,
                    (uint8_t)(twelve ? AS(of) | (h >= 12u ? 0x80u : 0u) : AS(h)),
                    AS(59u), AS(9u));
            pass(3600ull * ST_HZ);
        }
        IS_DATE(1u, 1u, 2u, 2u, twelve ? AS(12u) : 0u, AS(59u), AS(9u));
        pass(ST_HZ);
        CHECK_EQ(clk(0u), AS(10u));
        pass(50u * ST_HZ);
        CHECK_EQ(clk(0u), 0u);
        CHECK_EQ(clk(2u), 0u);
        CHECK_EQ(clk(4u), AS(1u));
    }
#undef AS
}

static void test_clock_registers(void)
{
    uint32_t sum = 0u;

    fresh_clock();
    CHECK_EQ(rb(RTC), 0xFFu); /* the address is written alone */
    CHECK_EQ(clk(10u) & 0x7Fu, 0x2Au); /* 32768 Hz */
    CHECK_EQ(clk(11u), BINARY | H24);
    CHECK_EQ(clk(12u), 0u);
    CHECK_EQ(clk(13u), 0x80u);
    /* what the ROM keeps there, and the checksum it would find */
    for (uint32_t i = 14u; i < 62u; i++) {
        sum += clk(i);
    }
    CHECK_EQ(clk(63u), sum & 0xFFu);
    CHECK_EQ(clk(62u), ~sum & 0xFFu);
    for (uint32_t i = 14u; i < 64u; i++) {
        set_clk(i, 0xFFu - i);
    }
    for (uint32_t i = 14u; i < 64u; i++) {
        CHECK_EQ(clk(i | 0xC0u), 0xFFu - i);
    }
    c->reset_out(c->reset_ctx);
    CHECK_EQ(clk(14u), 0xF1u);
    set_clk(12u, 0xFFu);
    set_clk(13u, 0x7Fu);
    CHECK_EQ(clk(12u), 0u);
    CHECK_EQ(clk(13u), 0x80u);

    /* an update under way: 244 us ahead of it, and the 1984 it takes */
    fresh_clock();
    CHECK_EQ(clk(10u), 0x2Au);
    pass(ST_HZ - ST_US(2240u));
    CHECK_EQ(clk(10u), 0x2Au);
    pass(ST_US(20u));
    CHECK_EQ(clk(10u), 0xAAu);
    set_clk(10u, 0xAAu); /* a bit that is read only */
    pass(ST_US(2220u) + 2u); /* what the roundings left */
    CHECK_EQ(clk(10u), 0x2Au);

    /* SET stops the updates and not the seconds; it takes UIE along */
    fresh_clock();
    SET_DATE(BINARY | H24, 1u, 1u, 1u, 1u, 1u, 1u, 1u);
    set_clk(11u, SET | UIE | AIE | PIE | BINARY | H24);
    CHECK_EQ(clk(11u), SET | AIE | PIE | BINARY | H24);
    pass(ST_HZ - ST_US(1000u));
    CHECK_EQ(clk(10u) & 0x80u, 0u);
    pass(2u * ST_HZ);
    IS_DATE(1u, 1u, 1u, 1u, 1u, 1u, 1u);
    CHECK_EQ(clk(12u) & UIE, 0u);
    set_clk(11u, BINARY | H24);
    pass(ST_US(1000u));
    IS_DATE(1u, 1u, 1u, 1u, 1u, 1u, 2u);

    /* the divider held: no second goes by, and half of one when let go */
    for (uint32_t dv = 6u; dv < 8u; dv++) {
        fresh_clock();
        SET_DATE(BINARY | H24, 1u, 1u, 1u, 1u, 1u, 1u, 1u);
        set_clk(10u, dv << 4);
        CHECK_EQ(clk(10u), dv << 4);
        pass(3u * ST_HZ);
        CHECK_EQ(clk(0u), 1u);
        set_clk(10u, 0x20u);
        pass(ST_HZ / 2u - 1u);
        CHECK_EQ(clk(0u), 1u);
        pass(1u);
        CHECK_EQ(clk(0u), 2u);
        set_clk(10u, 0x2Fu); /* which was not held */
        pass(ST_HZ - 1u);
        CHECK_EQ(clk(0u), 2u);
        pass(1u);
        CHECK_EQ(clk(0u), 3u);
    }
}

static bool rtc_line(void)
{
    return (rb(MFP2) & 0x40u) != 0u;
}

static void test_clock_interrupts(void)
{
    /* the periodic one, table 5: Hz, for a crystal of 32768 */
    static const uint16_t k_hz[16] = {0u,    256u,  128u,  8192u, 4096u, 2048u,
                                      1024u, 512u,  256u,  128u,  64u,   32u,
                                      16u,   8u,    4u,    2u};

    for (uint32_t rs = 0u; rs < 16u; rs++) {
        uint64_t from;

        fresh_clock();
        from = st_now(s);
        pass(777u);
        set_clk(10u, 0x20u | rs);
        (void)clk(12u);
        CHECK(rtc_line());
        set_clk(11u, PIE | BINARY | H24);
        if (rs == 0u) {
            CHECK(t->at[TT_EV_RTC] == ST_NEVER);
            pass(ST_HZ / 2u);
            CHECK_EQ(clk(12u), 0u);
            continue;
        }
        for (uint32_t i = 0u; i < 5u; i++) {
            const uint64_t n = (st_now(s) - from) * k_hz[rs] / ST_HZ + 1u;
            const uint64_t when = from + (n * ST_HZ + k_hz[rs] - 1u) / k_hz[rs];

            CHECK(t->at[TT_EV_RTC] == when);
            at(when - 1u);
            CHECK(rtc_line());
            at(when);
            CHECK(!rtc_line());
            CHECK_EQ(clk(12u), 0xC0u | ((n % k_hz[rs] == 0u) ? UIE : 0u));
            CHECK(rtc_line());
            CHECK_EQ(clk(12u), 0u);
        }
        set_clk(10u, 0x60u | rs);
        CHECK(t->at[TT_EV_RTC] == ST_NEVER);
        pass(ST_HZ);
        CHECK_EQ(clk(12u), 0u);
    }

    /* they are counted from when the divider was let go */
    fresh_clock();
    pass(ST_HZ / 2u + 12345u);
    set_clk(10u, 0x6Eu);
    pass(ST_HZ / 3u);
    set_clk(10u, 0x2Eu); /* 4 Hz */
    (void)clk(12u);
    pass((ST_HZ + 3u) / 4u - 1u);
    CHECK_EQ(clk(12u), 0u);
    pass(1u);
    CHECK_EQ(clk(12u), PIE);
    set_clk(11u, PIE | BINARY | H24);
    CHECK(t->at[TT_EV_RTC] - st_now(s) - ST_HZ / 4u <= 1u);

    /* the update's; a flag comes whether it may interrupt or not */
    fresh_clock();
    pass(ST_HZ - 1u);
    CHECK_EQ(clk(12u) & UIE, 0u);
    pass(1u);
    CHECK_EQ(clk(12u) & (UIE | 0x80u), UIE);
    CHECK_EQ(clk(12u), 0u);
    pass(ST_HZ);
    CHECK(rtc_line());
    set_clk(11u, UIE | BINARY | H24); /* on a flag that is there */
    CHECK(!rtc_line());
    CHECK_EQ(clk(12u) & (UIE | 0x80u), UIE | 0x80u);
    CHECK(rtc_line());
    CHECK(t->at[TT_EV_RTC] == st_now(s) + ST_HZ);
    pass(ST_HZ);
    CHECK(!rtc_line());
    set_clk(11u, BINARY | H24);
    CHECK(rtc_line());
    CHECK(t->at[TT_EV_RTC] == ST_NEVER);
    set_clk(11u, UIE | BINARY | H24);
    CHECK(!rtc_line());
    set_clk(11u, UIE | BINARY | H24 | 0x09u); /* summer time, a square wave */
    c->reset_out(c->reset_ctx); /* takes the flags and the enables */
    CHECK(rtc_line());
    CHECK(t->at[TT_EV_RTC] == ST_NEVER);
    CHECK_EQ(clk(11u), BINARY | H24 | 0x01u);
    CHECK_EQ(clk(12u), 0u);
    CHECK(t->at[TT_EV_RTC] == ST_NEVER);

    /* the alarm: each of its three, or any value from C0 up */
    for (uint32_t any = 0u; any < 8u; any++) {
        uint32_t first = 0u;
        uint32_t want;

        fresh_clock();
        SET_DATE(AIE | BINARY | H24, 1u, 1u, 1u, 1u, 9u, 58u, 57u);
        set_clk(1u, (any & 1u) != 0u ? 0xC0u : 3u);
        set_clk(3u, (any & 2u) != 0u ? 0xFFu : 1u);
        set_clk(5u, (any & 4u) != 0u ? 0xD5u : 10u);
        (void)clk(12u);
        /* seconds from 9:58:57 to the first that is told */
        want = (any == 7u)   ? 1u
               : (any == 6u) ? 6u
               : (any == 5u) ? 123u
               : (any == 4u) ? 126u
               : (any == 3u) ? 63u
               : (any == 2u) ? 66u
               : (any == 1u) ? 123u
                             : 126u;
        for (uint32_t i = 1u; i <= 130u && first == 0u; i++) {
            pass(ST_HZ);
            if (!rtc_line()) {
                first = i;
                CHECK_EQ(clk(12u), 0x80u | AIE | UIE | PIE);
            }
        }
        CHECK_EQ(first, want);
    }

    /* by way of the MFP, on its input 6 (chapter V's table) */
    fresh_clock();
    wb(SCU + 0xDu, 0x40u);
    wb(MFP2 + 0x16u, 0x50u);
    wb(MFP2 + 0x06u, 0x40u);
    wb(MFP2 + 0x12u, 0x40u);
    set_clk(11u, UIE | BINARY | H24);
    pass(ST_HZ - 1u);
    CHECK_EQ(vector_taken(5u), 0u);
    pass(ST_US(10u));
    CHECK_EQ(vector_taken(5u), 0x5Eu);
}

/* ------------------------------------------------------------------ */
/* The picture                                                         */
/* ------------------------------------------------------------------ */

#define MODE 0xFF8262u

/*
 * III.8's modes. The first eight columns are the manual's; how long a line
 * is and how many there are, it does not say: a VGA monitor's 31.3 kHz and
 * 60 Hz, twice an ST's line for each of the ST's, and what 1280 by 960 at
 * some 70 Hz needs. Nor where in them the picture is: tt_video.c's choice.
 */
typedef struct {
    uint32_t mode;
    uint32_t wide;
    uint32_t high;
    uint32_t planes;
    uint32_t across; /* the platform's pixels, to one of them */
    uint32_t down;
    uint32_t cycles; /* in a line */
    uint32_t lines;
    uint32_t first; /* line of the picture, and in it from, to */
    uint32_t on;
    uint32_t off;
} mode_t_;
static const mode_t_ k_mode[6] = {
    {0u, 320u, 200u, 4u, 2u, 2u, 512u, 262u, 37u, 38u, 499u},
    {1u, 640u, 200u, 2u, 1u, 2u, 512u, 262u, 37u, 38u, 499u},
    {2u, 640u, 400u, 1u, 1u, 1u, 256u, 525u, 75u, 38u, 243u},
    {4u, 640u, 480u, 4u, 1u, 1u, 256u, 525u, 35u, 38u, 243u},
    {6u, 1280u, 960u, 1u, 1u, 1u, 112u, 1000u, 30u, 10u, 92u},
    {7u, 320u, 480u, 8u, 2u, 1u, 256u, 525u, 35u, 38u, 243u}};

static uint32_t g_rand = 1u;

static uint32_t draw(uint32_t n)
{
    g_rand = g_rand * 1103515245u + 12345u;
    return (g_rand >> 12) % n;
}

/* At the first cycle of a frame, or where the next one starts. */
static uint64_t frame_start(void)
{
    const uint64_t was = s->video.frames;

    while (s->video.frames == was) {
        c->cycles = s->at[ST_EV_VIDEO] << 2;
        events();
    }
    return st_now(s);
}

static void set_base(uint32_t a)
{
    wb(VIDEO + 1u, a >> 16);
    wb(VIDEO + 3u, a >> 8);
    wb(VIDEO + 0xDu, a);
}

static uint32_t counter(void)
{
    return rb(VIDEO + 5u) << 16 | rb(VIDEO + 7u) << 8 | rb(VIDEO + 9u);
}

static void test_video_registers(void)
{
    fresh(NULL);
    set_base(0x123456u);
    CHECK_EQ(rb(VIDEO + 1u), 0x12u);
    CHECK_EQ(rb(VIDEO + 3u), 0x34u);
    CHECK_EQ(rb(VIDEO + 0xDu), 0x50u); /* eight bytes at a time */
    CHECK_EQ(rd(VIDEO, 2u), 0x0012u);
    wb(VIDEO + 0xDu, 0xFFu);
    CHECK_EQ(rb(VIDEO + 0xDu), 0xF8u);
    wr(VIDEO, 2u, 0xFF21u);
    wb(VIDEO, 0x99u);
    wb(VIDEO + 2u, 0x99u);
    wb(VIDEO + 0xCu, 0x99u);
    CHECK_EQ(t->video.base, 0x213400u); /* the higher two clear it: an STE's */
    wb(VIDEO + 0xDu, 0x56u);
    wb(VIDEO + 3u, 0x35u);
    CHECK_EQ(t->video.base, 0x213500u);
    wb(VIDEO + 5u, 0x99u); /* the counter is read only */
    wb(VIDEO + 0xAu, 0xFFu);
    CHECK_EQ(rb(VIDEO + 0xAu), 3u);
    wb(VIDEO + 0xBu, 0u);
    CHECK_EQ(rb(VIDEO + 0xAu), 3u);

    /* the two mode registers are one mode */
    wr(MODE, 2u, 0xFFFFu);
    CHECK_EQ(rd(MODE, 2u), 0x970Fu);
    CHECK_EQ(rb(0xFF8260u), 3u);
    wb(0xFF8261u, 0u);
    wb(0xFF8260u, 0xFDu);
    CHECK_EQ(rb(0xFF8260u), 1u);
    CHECK_EQ(rb(MODE), 0x91u);
    wb(MODE + 1u, 0x35u);
    CHECK_EQ(rd(MODE, 2u), 0x9105u);
    wb(MODE, 0x04u);
    CHECK_EQ(rd(MODE, 2u), 0x0405u);

    /* 256 colours of twelve bits; sixteen of them an STE's, with the bank */
    for (uint32_t i = 0u; i < 256u; i++) {
        wr(0xFF8400u + 2u * i, 2u, 0xF000u | (i * 17u + 3u));
    }
    for (uint32_t i = 0u; i < 256u; i++) {
        CHECK_EQ(rd(0xFF8400u + 2u * i, 2u), (i * 17u + 3u) & 0xFFFu);
    }
    for (uint32_t bank = 0u; bank < 16u; bank += 5u) {
        wb(MODE + 1u, bank);
        for (uint32_t i = 0u; i < 4096u; i++) {
            /* Rrrr: the capital is the lowest */
            const uint32_t ste =
                (i >> 1 & 0x700u) | (i << 3 & 0x800u) | (i >> 1 & 0x070u) |
                (i << 3 & 0x080u) | (i >> 1 & 0x007u) | (i << 3 & 0x008u);
            const uint32_t at_ = 2u * (i & 15u);

            wr(0xFF8240u + at_, 2u, 0xF000u | ste);
            CHECK_EQ(rd(0xFF8240u + at_, 2u), ste);
            CHECK_EQ(rd(0xFF8400u + 32u * bank + at_, 2u), i);
            CHECK_EQ(t->video.palette[16u * bank + (i & 15u)], i);
        }
    }
    wb(MODE + 1u, 0u);
    CHECK_EQ(rd(0xFF8420u, 2u), 16u * 17u + 3u); /* and no other bank */
    wr(0xFF8402u, 2u, 0x0123u);
    wb(0xFF8402u, 0xF4u);
    CHECK_EQ(rd(0xFF8402u, 2u), 0x0423u);
    wb(0xFF8403u, 0x56u);
    CHECK_EQ(rd(0xFF8402u, 2u), 0x0456u);
    CHECK_EQ(rb(0xFF8402u), 0x04u);
    CHECK_EQ(rb(0xFF8403u), 0x56u);
    wr(0xFF8244u, 2u, 0x0777u);
    wb(0xFF8244u, 0x0Fu);
    CHECK_EQ(rd(0xFF8404u, 2u), 0x0FEEu);
    wb(0xFF8245u, 0xF8u);
    CHECK_EQ(rd(0xFF8404u, 2u), 0x0FF1u);

    /* the RESET line leaves the colours */
    set_base(0x20000u);
    wr(MODE, 2u, 0x9405u);
    wb(VIDEO + 0xAu, 2u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(t->video.base, 0u);
    CHECK_EQ(rd(MODE, 2u), 0u);
    CHECK_EQ(rb(VIDEO + 0xAu), 0u);
    CHECK_EQ(rd(0xFF8404u, 2u), 0x0FF1u);
}

static void test_frames(void)
{
    for (uint32_t i = 0u; i < 6u; i++) {
        const mode_t_ *const m = &k_mode[i];
        const uint32_t bytes = m->wide * m->planes / 8u;
        uint64_t start;
        uint32_t lines = 0u;
        uint32_t frames = 0u;
        uint32_t rows = 0u;
        uint32_t was = 0u;
        bool high = false;
        uint64_t from = 0u;
        uint64_t to = 0u;

        fresh(NULL);
        wb(MODE, m->mode);
        set_base(0x10000u);
        (void)frame_start();
        set_base(0x20008u); /* which is the frame's after this */
        start = frame_start();
        (void)rb(MFP2);
        t->asked = 0u;
        CHECK_EQ(counter(), 0x20008u);
        while (frames == 0u) {
            const uint32_t now = counter();
            bool on;

            CHECK(now >= was && now % 8u == 0u);
            was = now;
            c->cycles += 4u;
            st_events(s);
            lines += (t->asked >> 2) & 1u;
            frames += (t->asked >> 4) & 1u;
            t->asked = 0u;
            on = s->mfp.tbi;
            if (on != high) {
                high = on;
                rows += on;
                from = (on && from == 0u) ? st_now(s) : from;
                to = on ? to : st_now(s);
                if (!on) {
                    CHECK_EQ(counter(), 0x20008u + rows * bytes);
                } else {
                    CHECK_EQ(counter(), 0x20008u + (rows - 1u) * bytes);
                }
            }
        }
        CHECK_EQ(st_now(s) - start, m->cycles * m->lines);
        CHECK_EQ(lines, m->lines); /* level 2, and level 4 */
        CHECK_EQ(rows, m->high); /* timer B's */
        CHECK_EQ(from - start, m->first * m->cycles + m->on);
        CHECK_EQ(to - start, (m->first + m->high - 1u) * m->cycles + m->off);
        CHECK_EQ(g_shown, 3u);
        CHECK(s->leave); /* once a frame the platform has its turn */
        /* across a row the counter goes as the beam does */
        start = st_now(s) + m->first * m->cycles;
        for (uint32_t of = 0u; of < 4u; of++) {
            at(start + m->on + of * (m->off - m->on) / 4u);
            CHECK_EQ(counter(), 0x20008u + of * (m->off - m->on) / 4u * bytes /
                                               (m->off - m->on) / 8u * 8u);
        }
        /* and a register is asked in the middle of an instruction, before
         * what has gone by is made up */
        c->cycles = (start + 9u * m->cycles) << 2;
        CHECK_EQ(counter(), 0x20008u + 9u * bytes);
        c->cycles = (start + 12u * m->cycles) << 2;
        set_base(0x40000u);
        CHECK_EQ(t->video.counter, 0x20008u + 12u * bytes);
        CHECK_EQ(g_wide, m->wide * m->across);
        CHECK_EQ(g_high, m->high * m->down);
        {
            int32_t dots[2];

            tt_video_dots(s, dots);
            CHECK_EQ(dots[0], m->across);
            CHECK_EQ(dots[1], m->down);
        }
    }

    /* the two reserved modes have a frame, and nothing in it */
    for (uint32_t mode = 3u; mode < 6u; mode += 2u) {
        fresh(NULL);
        wb(MODE, mode);
        (void)frame_start();
        g_shown = 0u;
        {
            const uint64_t start = frame_start();

            CHECK_EQ(frame_start() - start, 256u * 525u);
        }
        CHECK_EQ(g_shown, 0u);
        CHECK_EQ(counter(), 0u);
    }
}

/* The colour of a pixel, from the memory and the registers. */
static uint32_t want_at(const mode_t_ *m, uint32_t base, uint32_t how, uint32_t bank,
                        uint32_t x, uint32_t y)
{
    const uint32_t row = base + y * (m->wide * m->planes / 8u);
    uint32_t last = 0u;

    for (uint32_t at_ = (how & 0x80u) != 0u ? 0u : x;; at_++) {
        uint32_t n = 0u;
        uint32_t v;
        uint32_t rgb;

        for (uint32_t p = 0u; p < m->planes; p++) {
            const uint32_t a =
                row + at_ / 16u * 2u * m->planes + 2u * p + (at_ % 16u) / 8u;
            const uint32_t b = (a < s->ram_size) ? g_ram[a] : 0xFFu;

            n |= ((b >> (7u - at_ % 8u)) & 1u) << p;
        }
        if (m->planes == 1u) {
            const bool inverse = (t->video.palette[16u * bank] & 2u) == 0u;

            n ^= inverse ? 1u : 0u;
            if (m->wide == 1280u && at_ == x) {
                return (n != 0u) ? 0u : 0xFFFFFFu;
            }
            v = t->video.palette[254u + n];
        } else {
            v = t->video.palette[(m->planes == 8u) ? n : 16u * bank + n];
        }
        rgb = ((how & 0x10u) != 0u)
                  ? (v & 0xFFu) * 0x010101u /* green's four and blue's */
                  : (v >> 8) * 0x110000u + (v >> 4 & 15u) * 0x1100u + (v & 15u) * 0x11u;
        if (m->planes != 1u && (how & 0x80u) != 0u && n == 0u) {
            rgb = last;
        }
        if (at_ == x) {
            return rgb;
        }
        last = rgb;
    }
}

static uint32_t wrong_pixels(const mode_t_ *m, uint32_t base, uint32_t how,
                             uint32_t bank, uint32_t from, uint32_t to)
{
    uint32_t wrong = 0u;

    for (uint32_t n = 0u; n < 6000u; n++) {
        const uint32_t x = draw(m->wide * m->across);
        const uint32_t y = from * m->down + draw((to - from) * m->down);

        wrong += g_seen[y * m->wide * m->across + x] !=
                 want_at(m, base, how, bank, x / m->across, y / m->down);
    }
    return wrong;
}

/* Every pixel of the rows `from` to `to`. */
static uint32_t wrong_rows(const mode_t_ *m, uint32_t base, uint32_t how, uint32_t bank,
                           uint32_t from, uint32_t to)
{
    uint32_t wrong = 0u;

    for (uint32_t y = from; y < to; y++) {
        for (uint32_t x = 0u; x < m->wide; x++) {
            wrong += g_seen[y * m->down * m->wide * m->across + x * m->across] !=
                     want_at(m, base, how, bank, x, y);
        }
    }
    return wrong;
}

static void random_picture(uint32_t base, uint32_t bytes)
{
    for (uint32_t i = 0u; i < bytes; i++) {
        g_ram[base + i] = (uint8_t)draw(256u) & (uint8_t)draw(256u);
    }
    for (uint32_t i = 0u; i < 256u; i++) {
        wr(0xFF8400u + 2u * i, 2u, draw(4096u));
    }
}

static void test_pictures(void)
{
    static const uint8_t k_how[4] = {0u, 0x10u, 0x80u, 0x90u};
    const uint32_t base = 0x30000u;

    for (uint32_t i = 0u; i < 6u; i++) {
        const mode_t_ *const m = &k_mode[i];
        const uint32_t bytes = m->wide * m->planes / 8u;
        const uint32_t bank3 = 3u;

        fresh(NULL);
        random_picture(base, 154000u);
        set_base(base);
        for (uint32_t n = 0u; n < 8u; n++) {
            const uint32_t how = k_how[n % 4u];
            const uint32_t bank = n * 5u % 16u;

            wr(MODE, 2u, (m->mode | how) << 8 | bank);
            wr(0xFF8400u + 32u * bank, 2u, 0x0F0Du ^ (n >= 4u ? 2u : 0u));
            (void)frame_start();
            memset(g_seen, 0x55, sizeof(g_seen));
            (void)frame_start();
            {
                const uint32_t wrong = wrong_pixels(m, base, how, bank, 0u, m->high);

                CHECK_EQ(wrong, 0u);
                if (wrong != 0u) {
                    printf("  mode %u, how %02x, bank %u\n", (unsigned)m->mode,
                           (unsigned)how, (unsigned)bank);
                }
            }
        }

        /* A colour changed on the way: a row has the colours there are when
         * it is over, whether the change was in it or before it. */
        {
            const uint32_t k_at[8] = {0u, 1u, 7u, 8u, m->high / 2u + 3u,
                                      m->high - 9u, m->high - 2u, m->high - 1u};
            const uint32_t entry = (m->planes == 1u) ? 255u : 16u * bank3 + 1u;

            wr(MODE, 2u, m->mode << 8 | bank3);
            for (uint32_t b = 0u; b < bytes * m->high; b += 2u) {
                const bool first = b / 2u % m->planes == 0u;

                g_ram[base + b] = first ? 0xFFu : 0u; /* all of colour 1 */
                g_ram[base + b + 1u] = first ? 0xFFu : 0u;
            }
            wr(0xFF8400u + 32u * bank3, 2u, 0x0FFFu);
            (void)frame_start();
            for (uint32_t n = 0u; n < 16u; n++) {
                const uint32_t row = k_at[n / 2u];
                const uint64_t start = frame_start();
                uint32_t changed = 0u;

                wr(0xFF8400u + 2u, 2u, 0x0F00u);
                wr(0xFF8400u + 2u * entry, 2u, 0x0F00u);
                at(start + (m->first + row) * m->cycles -
                   ((n % 2u == 0u) ? 1u : 0u) +
                   ((n % 2u != 0u) ? (m->on + m->off) / 2u : 0u));
                wr(0xFF8400u + 2u, 2u, 0x000Fu);
                wr(0xFF8400u + 2u * entry, 2u, 0x000Fu);
                (void)frame_start();
                for (uint32_t y = 0u; y < m->high; y++) {
                    const uint32_t v = g_seen[y * m->down * m->wide * m->across + 5u];

                    changed +=
                        (m->mode == 6u) ? v == 0u : v == (y < row ? 0xFF0000u : 0xFFu);
                }
                CHECK_EQ(changed, m->high);
            }
        }
    }

    /* a picture that runs off the end of the RAM has ones there */
    fresh(NULL);
    random_picture(2u * MB - 0x4000u, 0x4000u);
    set_base(2u * MB - 0x4000u);
    wr(MODE, 2u, 0x0400u);
    (void)frame_start();
    (void)frame_start();
    memset(&g_ram[2u * MB], 0, 1024u); /* whatever is behind it */
    (void)frame_start();
    (void)frame_start();
    CHECK_EQ(wrong_pixels(&k_mode[3], 2u * MB - 0x4000u, 0u, 0u, 0u, 480u), 0u);
    CHECK_EQ(wrong_rows(&k_mode[3], 2u * MB - 0x4000u, 0u, 0u, 49u, 54u), 0u);

    /* the memory as it is when the beam goes by, but for a few rows */
    fresh(NULL);
    wr(MODE, 2u, 0x0700u);
    for (uint32_t i = 0u; i < 256u; i++) {
        wr(0xFF8400u + 2u * i, 2u, i);
    }
    set_base(base);
    memset(&g_ram[base], 0, 153600u);
    (void)frame_start();
    while (counter() != base + 240u * 320u) {
        later(1u);
    }
    memset(&g_ram[base], 0xFF, 153600u);
    (void)frame_start();
    {
        uint32_t first = 0u;

        while (first < 480u && g_seen[first * 640u] == 0u) {
            first++;
        }
        CHECK_EQ(first, 232u); /* eight at a time */
        for (uint32_t y = first; y < 480u; y++) {
            CHECK_EQ(g_seen[y * 640u], 0x00FFFFu);
        }
    }

    /* what a drive did goes out with one */
    s->fdc.drive[0].did = EMU_FB_DRIVE_WRITES;
    (void)frame_start();
    CHECK_EQ(g_lit[0], EMU_FB_DRIVE_WRITES);
    (void)frame_start();
    CHECK_EQ(g_lit[0], EMU_FB_DRIVE_IDLE);

    /* every other frame, and a display too small for one */
    g_io.show_every = 2u;
    fresh(NULL);
    for (uint32_t i = 0u; i < 6u; i++) {
        (void)frame_start();
    }
    CHECK_EQ(g_shown, 3u);
    g_io.show_every = 0u;
    fresh(NULL);
    g_fb.bytes = 640u * 400u * 4u;
    (void)frame_start();
    (void)frame_start();
    CHECK_EQ(g_shown, 2u);
    CHECK_EQ(g_end, 640u * 400u);
    wb(MODE, 4u);
    (void)frame_start();
    (void)frame_start();
    CHECK_EQ(g_shown, 3u);
    CHECK_EQ(g_pixels[640u * 400u], BEYOND);
    g_io.display = NULL;
    s->io.display = NULL; /* or none at all */
    wb(MODE, 0u);
    (void)frame_start();
    (void)frame_start();
    CHECK_EQ(g_shown, 3u);
}

/* A mode changed in the middle: at the next line, and the picture's address
 * goes on from where it was. */
static void test_mode_changed(void)
{
    uint64_t start;
    uint32_t was;

    fresh(NULL);
    set_base(0x30000u);
    wb(MODE, 7u);
    (void)frame_start();
    g_shown = 0u;
    start = frame_start();
    CHECK_EQ(g_shown, 1u);
    at(start + 100u * 256u + 10u);
    was = t->video.counter;
    CHECK_EQ(was, 0x30000u + 65u * 320u);
    wb(MODE, 4u); /* as large, of half the planes: shown on */
    CHECK_EQ(t->video.now, 7u);
    at(start + 101u * 256u);
    CHECK_EQ(t->video.now, 4u);
    CHECK_EQ(t->video.counter, was + 320u);
    at(start + 200u * 256u);
    CHECK_EQ(counter(), was + 320u + 99u * 320u);
    wb(MODE, 0u); /* lines twice as long, 262 of them */
    at(start + 201u * 256u);
    CHECK_EQ(frame_start(), start + 201u * 256u + 61u * 512u);
    CHECK_EQ(g_shown, 2u);
    CHECK_EQ(g_wide, 640u);
    CHECK_EQ(g_high, 480u);
    wb(MODE, 4u);
    (void)frame_start();
    /* what has gone by is the old mode's, and what comes the new one's */
    {
        const mode_t_ *const low = &k_mode[5];
        const mode_t_ *const high = &k_mode[3];

        random_picture(0x30000u, 480u * 320u);
        wr(0xFF8400u, 2u, 0x0FFFu); /* nothing in it is black by chance */
        wb(MODE, 7u);
        (void)frame_start();
        start = frame_start();
        at(start + (35u + 101u) * 256u + 100u); /* in row 101, which stays */
        wb(MODE, 4u);
        (void)frame_start();
        CHECK_EQ(wrong_rows(low, 0x30000u, 0u, 0u, 90u, 102u), 0u);
        CHECK_EQ(wrong_rows(high, 0x30000u, 0u, 0u, 102u, 115u), 0u);
        /* of another size, it is not shown; the rows are black */
        start = frame_start();
        at(start + (35u + 101u) * 256u + 100u);
        wb(MODE, 2u);
        (void)frame_start();
        CHECK_EQ(wrong_rows(high, 0x30000u, 0u, 0u, 90u, 102u), 0u);
        was = 0u;
        for (uint32_t i = 102u * 640u; i < 480u * 640u; i++) {
            was |= g_seen[i];
        }
        CHECK_EQ(was, 0u);
        /* and the RESET line's: grey until then, by its mode's bank */
        wr(0xFF8262u, 2u, 0x1405u);
        (void)frame_start();
        start = frame_start();
        at(start + (35u + 101u) * 256u + 250u);
        c->reset_out(c->reset_ctx);
        (void)frame_start();
        CHECK_EQ(wrong_rows(high, 0x30000u, 0x10u, 5u, 90u, 102u), 0u);
        set_base(0x30000u);
    }
    wb(MODE, 4u);
    (void)frame_start();
    /* at a line past the new mode's last, the frame ends */
    at(st_now(s) + 300u * 256u);
    start = t->video.line_at;
    wb(MODE, 0u);
    CHECK_EQ(frame_start(), start + 256u);
}

/*
 * When the video next matters, asked anywhere, against the machine taken
 * there one event at a time: a line's end with level 2 let in, timer B's
 * count down to nothing, and the frame's end. When the frame is drawn it
 * may be sooner, for some rows.
 */
static void test_due(void)
{
    uint32_t seen[3] = {0u, 0u, 0u};
    uint32_t sooner = 0u;
    uint32_t wrong = 0u;
    uint32_t late = 0u; /* rows left undrawn for longer than eight take */

    for (uint32_t n = 0u; n < 6000u && wrong < 4u; n++) {
        const bool drawn = n >= 3000u;
        const mode_t_ *m = &k_mode[draw(6u)];
        const uint32_t mask = draw(3u) == 0u ? 1u : 2u + 3u * draw(2u);
        const bool low = mask < 2u; /* level 2 is let in */
        const bool let = draw(4u) != 0u;
        const uint32_t count = 1u + draw((draw(4u) == 0u) ? 220u : 4u);
        uint64_t frames;
        uint64_t due;
        uint64_t when;
        uint32_t what = 0u;

        if (n % 3000u == 0u) {
            g_io.show_every = drawn ? 0u : 1u << 20;
            fresh(NULL);
            g_io.show_every = 0u;
        }
        wb(SCU + 1u, let ? 0xFEu : 0xFAu);
        wb(0xFFFA1Bu, 0u);
        wb(0xFFFA03u, 8u * draw(2u));
        wb(0xFFFA07u, 1u);
        wb(0xFFFA13u, 1u);
        c->sr_sys = M68K_SR_S | mask << M68K_SR_I_SHIFT;
        wb(MODE, m->mode);
        (void)frame_start();
        later((uint64_t)m->cycles * draw(m->lines - 2u) + draw(m->cycles));
        if (draw(4u) == 0u) {
            m = &k_mode[draw(6u)];
            wb(MODE, m->mode);
            later(draw(3u) * 100u);
        }
        wb(0xFFFA21u, count);
        wb(0xFFFA1Bu, 8u);
        wb(0xFFFA0Bu, 0xFEu);
        t->asked = 0u;
        frames = s->video.frames;
        due = tt_video_due(s);
        if (drawn && t->video.now == t->video.mode && t->video.line >= m->first &&
            t->video.line < m->first + m->high) {
            late += due > st_now(s) + 9u * m->cycles;
        }
        if (drawn && t->video.now == t->video.mode && t->video.line < m->first) {
            late += due > t->video.line_at +
                              (m->first + 8u - t->video.line) * (uint64_t)m->cycles;
        }
        late += due <= st_now(s);
        while (what == 0u) {
            when = s->at[ST_EV_VIDEO];
            c->cycles = when << 2;
            st_events(s);
            if ((rb(0xFFFA0Bu) & 1u) != 0u) {
                what = 1u;
            } else if (s->video.frames != frames) {
                what = 3u;
            } else if (low && let && (t->asked & 4u) != 0u) {
                what = 2u;
            }
        }
        seen[what - 1u]++;
        if (due > when || (due < when && !drawn)) {
            printf("  due %u: %d of %u (%u), line %u, mode %u of %u\n",
                   (unsigned)n, (int)(int64_t)(due - when), (unsigned)what,
                   (unsigned)count, (unsigned)t->video.line,
                   (unsigned)t->video.now, (unsigned)t->video.mode);
            wrong++;
        }
        sooner += due < when;
    }
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(late, 0u);
    CHECK(sooner > 200u);
    for (uint32_t i = 0u; i < 3u; i++) {
        CHECK(seen[i] > 200u);
    }
}

/* ------------------------------------------------------------------ */
/* The hard disk, and its DMA channel: III.6.1                         */
/* ------------------------------------------------------------------ */

static uint8_t disk_byte(uint32_t i)
{
    return (uint8_t)(i * 11u + (i >> 8) * 3u + 5u);
}

static void with_disk(void)
{
    for (uint32_t i = 0u; i < sizeof(g_disk); i++) {
        g_disk[i] = disk_byte(i);
    }
    g_io.disk.data = g_disk;
    g_io.disk.size = sizeof(g_disk);
    fresh(NULL);
    g_io.disk.data = NULL;
    g_io.disk.size = 0u;
}

static void ncr(uint32_t reg, uint32_t v)
{
    wb(NCR + 2u * reg, v);
}

static uint32_t ncr_is(uint32_t reg)
{
    return rb(NCR + 2u * reg);
}

static void scsi_put(uint32_t phase, uint32_t v)
{
    CHECK_EQ(ncr_is(4u) & 0x3Cu, 0x20u | phase << 2);
    ncr(3u, phase);
    ncr(0u, v);
    ncr(1u, 0x11u);
    ncr(1u, 0x00u);
}

static uint32_t scsi_get(uint32_t phase)
{
    uint32_t v;

    CHECK_EQ(ncr_is(4u) & 0x3Cu, 0x20u | phase << 2);
    ncr(3u, phase);
    v = ncr_is(0u);
    ncr(1u, 0x10u);
    ncr(1u, 0x00u);
    return v;
}

static void scsi_command(uint32_t op, uint32_t lba, uint32_t n)
{
    ncr(3u, 0u);
    ncr(0u, 0x81u);
    ncr(1u, 0x05u);
    CHECK_EQ(ncr_is(4u) & 0x40u, 0x40u);
    ncr(1u, 0x00u);
    scsi_put(2u, op);
    scsi_put(2u, lba >> 16);
    scsi_put(2u, lba >> 8);
    scsi_put(2u, lba);
    scsi_put(2u, n);
    scsi_put(2u, 0u);
}

static uint32_t scsi_finish(void)
{
    uint32_t v;

    later(ST_MS(2u));
    v = scsi_get(3u);
    CHECK_EQ(scsi_get(7u), 0u);
    CHECK_EQ(ncr_is(4u) & 0x40u, 0u);
    return v;
}

static void dma_set(uint32_t dma, uint32_t addr, uint32_t n)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        wb(dma + 1u + 2u * i, addr >> (24u - 8u * i));
        wb(dma + 9u + 2u * i, n >> (24u - 8u * i));
    }
}

static uint32_t dma_is(uint32_t reg)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < 4u; i++) {
        v = v << 8 | rb(reg + 1u + 2u * i);
    }
    return v;
}

#define DMA_AT (SCSI_DMA + 0x00u)
#define DMA_LEFT (SCSI_DMA + 0x08u)
#define DMA_REST (SCSI_DMA + 0x10u)
#define DMA_CTRL (SCSI_DMA + 0x14u)
#define LINE_DMA 0x20u /* the MFP's 5, low */
#define LINE_NCR 0x80u /* and 7, high */

static void test_dma_registers(void)
{
    fresh(NULL);
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t dma = (i == 0u) ? SCSI_DMA : SCC_DMA;

        dma_set(dma, 0x12345678u, 0x9ABCDEF0u);
        CHECK_EQ(dma_is(dma), 0x12345678u);
        CHECK_EQ(dma_is(dma + 8u), 0x9ABCDEF0u);
        CHECK_EQ(rd(dma + 2u, 2u), 0xFF34u);
        CHECK_EQ(rb(dma + 2u), 0xFFu);
        wr(dma + 2u, 2u, 0x1277u);
        wb(dma + 4u, 0x99u);
        CHECK_EQ(dma_is(dma), 0x12775678u);
        for (uint32_t v = 0u; v < 256u; v++) {
            wr(dma + 0x14u, 2u, v);
            CHECK_EQ(rd(dma + 0x14u, 2u), 0xFF00u | (v & 3u));
        }
        wr(dma + 0x10u, 4u >> 1, 0xFFFFu); /* read only */
        CHECK_EQ(rd(dma + 0x10u, 2u), 0u);
    }
    /* the RESET line */
    wb(DMA_CTRL + 1u, 3u);
    wb(SCC_DMA + 0x15u, 3u);
    c->reset_out(c->reset_ctx);
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t dma = (i == 0u) ? SCSI_DMA : SCC_DMA;

        CHECK_EQ(dma_is(dma) | dma_is(dma + 8u) | rb(dma + 0x15u), 0u);
    }

    /* what of the memory a channel reaches */
    CHECK(tt_memory(t, 0u) == s->ram);
    CHECK(tt_memory(t, s->ram_size - 1u) == s->ram + s->ram_size - 1u);
    CHECK(tt_memory(t, s->ram_size) == NULL);
    CHECK(tt_memory(t, IMAGE) == s->ram);
    CHECK(tt_memory(t, IMAGE - 1u) == NULL);
    CHECK(tt_memory(t, FAST_RAM - 1u) == NULL);
    CHECK(tt_memory(t, FAST_RAM) == t->fast);
    CHECK(tt_memory(t, FAST_RAM + t->fast_size - 1u) == t->fast + t->fast_size - 1u);
    CHECK(tt_memory(t, FAST_RAM + t->fast_size) == NULL);
}

/* `n` bytes from block 3 on to `addr`; the residue is put in by hand. */
static void read_disk(uint32_t addr, uint32_t n)
{
    const uint32_t blocks = (n + 511u) / 512u;
    uint8_t *const p = tt_memory(t, addr);
    uint8_t before[8];
    uint8_t after[8];
    uint64_t from;
    uint32_t left;
    uint32_t rest;

    memset(p - 8, 0xC3, n + 16u);
    memset(before, 0xC3, sizeof(before));
    memset(after, 0xC3, sizeof(after));
    scsi_command(0x08u, 3u, blocks);
    ncr(3u, 1u);
    ncr(2u, 0x0Au);
    ncr(7u, 0u);
    dma_set(SCSI_DMA, addr, n);
    wb(DMA_CTRL + 1u, 0u);
    wb(DMA_CTRL + 1u, 2u);
    from = st_now(s);
    CHECK_EQ(rb(MFP2) & (LINE_DMA | LINE_NCR), LINE_DMA);
    CHECK_EQ(p[0], 0xC3u);
    /* a millisecond to find it, and 4 MB a second: both a choice */
    while ((rb(MFP2) & LINE_DMA) != 0u && st_now(s) < from + ST_MS(100u)) {
        later(8u);
    }
    CHECK(st_now(s) - from >= 8000u + n * 2u &&
          st_now(s) - from <= 8000u + (n + 511u) / 512u * 1024u + 16u);
    CHECK_EQ(rb(MFP2) & (LINE_DMA | LINE_NCR), LINE_NCR); /* both ends */
    CHECK_EQ(dma_is(DMA_AT), addr + n);
    CHECK_EQ(dma_is(DMA_LEFT), 0u);
    CHECK_EQ(rb(DMA_CTRL + 1u), 0x40u); /* over, off; said once */
    CHECK_EQ(rb(DMA_CTRL + 1u), 0u);
    CHECK_EQ(rb(MFP2) & LINE_DMA, LINE_DMA);
    CHECK_EQ(ncr_is(5u) & 0x90u, 0x90u);
    (void)ncr_is(7u);
    CHECK_EQ(rb(MFP2) & LINE_NCR, 0u);
    ncr(2u, 0u);
    /* the last bytes, of a long word that was not filled */
    left = (addr + n) & 3u;
    rest = rd(DMA_REST, 2u) << 16 | rd(DMA_REST + 2u, 2u);
    for (uint32_t i = 0u; i < left; i++) { /* the bytes in front too */
        if (n + i >= left) {
            CHECK_EQ(p[n - left + i], 0xC3u);
            p[n - left + i] = (uint8_t)(rest >> (24u - 8u * i));
            CHECK_EQ(rb(DMA_REST + i), p[n - left + i]);
        }
    }
    for (uint32_t i = 0u; i < n; i++) {
        if (p[i] != disk_byte(3u * 512u + i)) {
            CHECK_EQ(p[i], disk_byte(3u * 512u + i));
            break;
        }
    }
    CHECK(memcmp(p - 8, before, 8u) == 0);
    CHECK(memcmp(p + n, after, 8u) == 0);
    if (n % 512u == 0u) {
        CHECK_EQ(scsi_finish(), 0u);
        CHECK_EQ(t->scsi.read, blocks);
        t->scsi.read = 0u;
    } else {
        ncr(1u, 0x80u);
        ncr(1u, 0u);
        (void)ncr_is(7u);
        scsi_command(0x03u, 0u, 0u); /* the attention that leaves */
        for (uint32_t i = 0u; i < 4u; i++) {
            (void)scsi_get(1u);
        }
        (void)scsi_finish();
    }
}

static void test_disk(void)
{
    with_disk();
    scsi_command(0x00u, 0u, 0u);
    CHECK_EQ(scsi_finish(), 2u);
    read_disk(0x20000u, 512u);
    read_disk(0x20000u, 4096u);
    read_disk(FAST_RAM + 0x1000u, 1024u);
    read_disk(IMAGE + 0x20000u, 512u);
    for (uint32_t i = 0u; i < 16u; i++) {
        read_disk(0x20000u + i / 4u, 512u - 4u + i % 4u);
        read_disk(0x20000u + i / 4u, 1u + i % 4u + 4u * (i / 8u));
    }

    /* started once the disk is there, and the channel after the chip */
    scsi_command(0x08u, 9u, 1u);
    later(ST_MS(1u) + 8u);
    CHECK_EQ(ncr_is(4u) & 0x20u, 0x20u);
    ncr(3u, 1u);
    ncr(2u, 0x02u);
    ncr(7u, 0u);
    dma_set(SCSI_DMA, 0x20000u, 512u);
    wb(DMA_CTRL + 1u, 3u); /* the wrong way */
    later(5000u);
    CHECK_EQ(dma_is(DMA_LEFT), 512u);
    wb(DMA_CTRL + 1u, 0u);
    later(5000u);
    CHECK_EQ(dma_is(DMA_LEFT), 512u);
    wb(DMA_CTRL + 1u, 2u);
    later(1023u);
    CHECK_EQ(dma_is(DMA_LEFT), 512u);
    later(1u);
    CHECK_EQ(dma_is(DMA_LEFT), 0u);
    CHECK_EQ(g_ram[0x201FFu], disk_byte(9u * 512u + 511u));
    ncr(2u, 0u);
    CHECK_EQ(scsi_finish(), 0u);

    /* a block at a time */
    scsi_command(0x08u, 9u, 2u);
    later(ST_MS(1u) + 8u);
    ncr(3u, 1u);
    ncr(2u, 0x02u);
    ncr(7u, 0u);
    dma_set(SCSI_DMA, 0x20001u, 1024u);
    wb(DMA_CTRL + 1u, 2u);
    later(1024u);
    CHECK_EQ(dma_is(DMA_LEFT), 512u);
    later(1024u);
    CHECK_EQ(dma_is(DMA_LEFT), 0u);
    ncr(2u, 0u);
    CHECK_EQ(scsi_finish(), 0u);

    /* more asked for than there is: the phase stops it */
    scsi_command(0x08u, 9u, 1u);
    ncr(3u, 1u);
    ncr(2u, 0x0Au);
    ncr(7u, 0u);
    (void)ncr_is(7u);
    dma_set(SCSI_DMA, 0x20000u, 1024u);
    CHECK_EQ(rb(DMA_CTRL + 1u), 0x40u); /* the last one's, which nobody read */
    wb(DMA_CTRL + 1u, 2u);
    later(ST_MS(5u));
    CHECK_EQ(dma_is(DMA_LEFT), 512u);
    CHECK_EQ(rb(DMA_CTRL + 1u), 2u);
    CHECK_EQ(rb(MFP2) & (LINE_DMA | LINE_NCR), LINE_DMA | LINE_NCR);
    ncr(2u, 0u);
    wb(DMA_CTRL + 1u, 0u);
    CHECK_EQ(scsi_finish(), 0u);

    /* a bus error: at the ROM, or past the end of the RAM */
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t to = (i == 0u) ? ROM : 2u * MB - 256u;

        scsi_command(0x08u, 9u, 1u);
        ncr(3u, 1u);
        ncr(2u, 0x02u);
        ncr(7u, 0u);
        dma_set(SCSI_DMA, to, 512u);
        wb(DMA_CTRL + 1u, 2u);
        later(ST_MS(5u));
        CHECK_EQ(rb(MFP2) & LINE_DMA, 0u);
        CHECK_EQ(dma_is(DMA_AT), to + i * 256u + 3u);
        CHECK_EQ(rb(DMA_CTRL + 1u), 0x80u);
        CHECK_EQ(rb(DMA_CTRL + 1u), 0u);
        CHECK_EQ(rb(MFP2) & LINE_DMA, LINE_DMA);
        ncr(1u, 0x80u);
        ncr(1u, 0u);
        scsi_command(0x00u, 0u, 0u);
        CHECK_EQ(scsi_finish(), 2u);
    }
    CHECK_EQ(g_told, 0u);

    /* out, from the RAM a byte at a time, wherever it starts */
    for (uint32_t i = 0u; i < 6u; i++) {
        static const uint32_t k_from[6] = {0x20000u, 0x20001u, 0x20002u,
                                           0x20003u, FAST_RAM, IMAGE + 0x20000u};
        uint8_t *const p = tt_memory(t, k_from[i]);

        for (uint32_t j = 0u; j < 512u; j++) {
            p[j] = (uint8_t)(j * 3u + i);
        }
        scsi_command(0x0Au, 20u + i, 1u);
        ncr(3u, 0u);
        ncr(1u, 1u);
        ncr(2u, 0x0Au);
        dma_set(SCSI_DMA, k_from[i], 512u);
        wb(DMA_CTRL + 1u, 1u);
        wb(DMA_CTRL + 1u, 3u);
        ncr(5u, 0u);
        later(1023u);
        CHECK_EQ(rb(MFP2) & LINE_DMA, LINE_DMA);
        later(1u);
        CHECK_EQ(rb(MFP2) & LINE_DMA, 0u);
        CHECK_EQ(rb(DMA_CTRL + 1u), 0x41u);
        CHECK_EQ(dma_is(DMA_AT), k_from[i] + 512u);
        CHECK(memcmp(&g_disk[(20u + i) * 512u], p, 512u) == 0);
        ncr(2u, 0u);
        ncr(1u, 0u);
        CHECK_EQ(scsi_finish(), 0u);
        CHECK_EQ(t->scsi.wrote, i + 1u);
    }
    CHECK_EQ(g_told, 6u);
    CHECK_EQ(g_disk[26u * 512u], disk_byte(26u * 512u));
    scsi_command(0x0Au, 20u, 1u);
    ncr(3u, 0u);
    ncr(1u, 1u);
    ncr(2u, 0x02u);
    dma_set(SCSI_DMA, 2u * MB - 100u, 512u);
    wb(DMA_CTRL + 1u, 3u);
    ncr(5u, 0u);
    later(ST_MS(5u));
    CHECK_EQ(rb(DMA_CTRL + 1u), 0x81u);
    CHECK_EQ(dma_is(DMA_AT), 2u * MB);

    /* the RESET line is the chip's too, and the residue's */
    CHECK_EQ(t->scsi.left, 412u); /* the target had what there was, no more */
    ncr(1u, 0x80u);
    ncr(1u, 0u);
    scsi_command(0x00u, 0u, 0u);
    CHECK_EQ(scsi_finish(), 2u);
    scsi_command(0x08u, 0u, 1u);
    later(ST_MS(1u) + 8u);
    ncr(3u, 1u);
    ncr(2u, 0x02u);
    ncr(7u, 0u);
    dma_set(SCSI_DMA, 0x20000u, 3u);
    wb(DMA_CTRL + 1u, 2u);
    later(ST_MS(1u));
    CHECK(rd(DMA_REST, 2u) != 0u);
    ncr(1u, 0x02u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(rd(DMA_REST, 2u), 0u);
    CHECK_EQ(ncr_is(1u) | ncr_is(2u) | ncr_is(3u), 0u);

    /* no disk: nobody answers */
    fresh(NULL);
    ncr(0u, 0x81u);
    ncr(1u, 0x05u);
    CHECK_EQ(ncr_is(4u) & 0x40u, 0u);
}

/* A program that a block is read over: what runs is what was read. */
static uint32_t runs_to(uint32_t addr)
{
    c->r[0] = 0u;
    c->pc = addr;
    m68k_set_sr(c, M68K_SR_S | M68K_SR_I);
    run_insns(9u);
    return c->r[0];
}

static void test_code_read(void)
{
    static const uint32_t k_to[3] = {0x20000u, FAST_RAM + 0x2000u, IMAGE + 0x20000u};
    static const uint8_t k_was[4] = {0x70u, 0x01u, 0x60u, 0xFEu}; /* moveq #1,d0 */
    static const uint8_t k_now[4] = {0x70u, 0x02u, 0x60u, 0xFEu}; /* bra.s * */

    with_disk();
    memcpy(&g_disk[7u * 512u], k_now, 4u);
    scsi_command(0x00u, 0u, 0u);
    (void)scsi_finish();
    for (uint32_t i = 0u; i < 3u; i++) {
        memcpy(tt_memory(t, k_to[i]), k_was, 4u);
        CHECK_EQ(runs_to(k_to[i]), 1u);
        scsi_command(0x08u, 7u, 1u);
        ncr(3u, 1u);
        ncr(2u, 0x02u);
        ncr(7u, 0u);
        dma_set(SCSI_DMA, k_to[i], 512u);
        wb(DMA_CTRL + 1u, 2u);
        later(ST_MS(3u));
        CHECK_EQ(dma_is(DMA_LEFT), 0u);
        ncr(2u, 0u);
        CHECK_EQ(scsi_finish(), 0u);
        CHECK_EQ(runs_to(k_to[i]), 2u);
    }
}

/* What the report says of it. */
static char g_report[2048];

static void reported(void *ctx, const char *text)
{
    CHECK(ctx == g_report);
    strncat(g_report, text, sizeof(g_report) - strlen(g_report) - 1u);
}

static void test_report(void)
{
    with_disk();
    t->scsi.read = 12u;
    t->scsi.wrote = 34u;
    g_report[0] = '\0';
    atari_tt_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "ram 2048 + 4096 KB") != NULL);
    CHECK(strstr(g_report, "hard disk sectors read 12, written 34\n") != NULL);
    CHECK(strstr(g_report, "-- m68k --") == NULL); /* it has done nothing */
    run_insns(3u);
    g_report[0] = '\0';
    atari_tt_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "-- m68k --") != NULL);
    s->ram = NULL; /* and before there is a machine, the processor's alone */
    g_report[0] = '\0';
    atari_tt_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "-- m68k --") != NULL);
    CHECK(strstr(g_report, "atari tt") == NULL);
}

/* ------------------------------------------------------------------ */
/* The two serial ports of the Z85C30                                  */
/* ------------------------------------------------------------------ */

#define PORT_A SCC
#define PORT_B (SCC + 4u)

static void scc(uint32_t port, uint32_t reg, uint32_t v)
{
    if (reg != 0u) {
        wb(port, (reg & 7u) | (reg >= 8u ? 8u : 0u));
    }
    wb(port, v);
}

/* Eight bits, at RTxC over sixteen and this divisor. */
static void scc_set_up(uint32_t port, uint32_t loop, uint32_t count)
{
    scc(port, 4u, 0x44u);
    scc(port, 3u, 0xC1u);
    scc(port, 5u, 0x68u);
    scc(port, 11u, 0x50u);
    scc(port, 12u, count - 2u);
    scc(port, 13u, 0u);
    scc(port, 14u, 0x01u | loop);
}

static void test_serial(void)
{
    /* the clocks: 2.4576 MHz on port B, 3.672 on port A */
    fresh(NULL);
    scc_set_up(PORT_B, 0u, 8u); /* 9600 baud: RTxC / (2 * 16 * 8) */
    wb(PORT_B + 2u, 0x55u);
    CHECK(z85c30_next(&t->scc) - st_now(s) - 10ull * ST_HZ / 9600u <= 1u);
    scc_set_up(PORT_A, 0u, 6u); /* 19125: 3672000 / (2 * 16 * 6) */
    later(ST_MS(2u));
    wb(PORT_A + 2u, 0x55u);
    CHECK(z85c30_next(&t->scc) - st_now(s) - 10ull * ST_HZ / 19125u <= 1u);
    CHECK_EQ(g_nsent, 0u); /* the console is on another */
    /* the MFP's timer C is port B's second: by 4, by 5, and by two for the
     * output that turns over */
    CHECK_EQ(t->scc.trxc_hz[Z85C30_B], 0u);
    wb(MFP2 + 0x22u, 5u);
    CHECK_EQ(t->scc.trxc_hz[Z85C30_B], 0u);
    wb(MFP2 + 0x1Cu, 0x10u);
    CHECK_EQ(t->scc.trxc_hz[Z85C30_B], 61440u);
    CHECK_EQ(t->scc.trxc_hz[Z85C30_A], 0u);
    wb(MFP2 + 0x1Cu, 0x07u); /* timer D's */
    CHECK_EQ(t->scc.trxc_hz[Z85C30_B], 0u);
    for (uint32_t i = 1u; i < 8u; i++) {
        static const uint8_t k_by[8] = {0u, 4u, 10u, 16u, 50u, 64u, 100u, 200u};

        wb(MFP2 + 0x22u, 3u);
        wb(MFP2 + 0x1Cu, i << 4);
        CHECK_EQ(t->scc.trxc_hz[Z85C30_B], 2457600u / (6u * k_by[i]));
    }
    wb(MFP2 + 0x22u, 0u);
    wb(MFP2 + 0x1Cu, 0x70u);
    CHECK_EQ(t->scc.trxc_hz[Z85C30_B], 2457600u / (2u * 200u * 256u));

    /* its interrupt: level 5, with a vector of its own */
    fresh(NULL);
    scc_set_up(PORT_B, 0x10u, 8u);
    scc(PORT_A, 2u, 0x60u);
    scc(PORT_A, 9u, 0x09u);
    scc(PORT_B, 1u, 0x10u);
    wb(PORT_B + 2u, 0x5Au);
    wb(SCU + 0xDu, 0x20u);
    later(ST_US(1000u));
    CHECK_EQ(rb(SCU + 0xFu), 0u);
    CHECK_EQ(vector_taken(4u), 0u);
    later(ST_US(100u));
    CHECK_EQ(rb(SCU + 0xFu), 1u << 5);
    CHECK_EQ(rb(SCU + 3u) & (1u << 5), 0u);
    wb(SCU + 0xDu, 0xDFu);
    CHECK_EQ(vector_taken(4u), 0u);
    wb(SCU + 0xDu, 0x20u);
    CHECK_EQ(vector_taken(5u), 0u);
    CHECK_EQ(vector_taken(4u), 0x64u);
    CHECK_EQ(rb(PORT_B + 2u), 0x5Au);
    CHECK_EQ(rb(SCU + 0xFu), 0u);
    scc(PORT_A, 0u, 0x38u);
    CHECK_EQ(vector_taken(4u), 0u);
    /* with no vector the cycle ends in a bus error: spurious */
    scc(PORT_A, 9u, 0x0Au);
    wb(PORT_B + 2u, 0x5Au);
    later(ST_US(1100u));
    CHECK_EQ(vector_taken(4u), 24u);

    /* the RESET line */
    scc(PORT_A, 9u, 0x09u);
    (void)rb(PORT_B + 2u);
    scc(PORT_A, 0u, 0x38u);
    wb(PORT_B + 2u, 0x5Au);
    c->reset_out(c->reset_ctx);
    wb(SCU + 0xDu, 0x20u);
    later(ST_MS(5u));
    CHECK_EQ(vector_taken(4u), 0u);

    /* port A by DMA, to itself: out by the program and in by the channel,
     * a long word and two bytes that stay in the residue */
    fresh(NULL);
    scc_set_up(PORT_A, 0x10u, 2u);
    scc(PORT_A, 1u, 0xE0u); /* a request, for each character in */
    wr(FAST_RAM + 0x104u, 4u, 0u);
    dma_set(SCC_DMA, FAST_RAM + 0x100u, 6u);
    wb(SCC_DMA + 0x15u, 2u);
    CHECK_EQ(rb(MFP2) & 0x04u, 0x04u);
    for (uint32_t i = 0u; i < 6u; i++) {
        CHECK_EQ(dma_is(SCC_DMA + 8u), 6u - i);
        wb(PORT_A + 2u, 0xA0u + i);
        later(ST_US(300u));
    }
    CHECK_EQ(rb(MFP2) & 0x04u, 0u);
    CHECK_EQ(rb(SCC_DMA + 0x15u), 0x40u);
    CHECK_EQ(rb(MFP2) & 0x04u, 0x04u);
    CHECK_EQ(rd(FAST_RAM + 0x100u, 4u), 0xA0A1A2A3u);
    CHECK_EQ(rd(FAST_RAM + 0x104u, 4u), 0u);
    CHECK_EQ(rd(SCC_DMA + 0x10u, 2u), 0xA4A5u);
    /* out: two at once, one of them to the shift register */
    scc(PORT_A, 1u, 0xC0u);
    dma_set(SCC_DMA, FAST_RAM + 0x100u, 4u);
    wb(SCC_DMA + 0x15u, 3u);
    CHECK_EQ(dma_is(SCC_DMA + 8u), 2u);
    later(ST_US(600u)); /* 175 to a character */
    CHECK_EQ(dma_is(SCC_DMA + 8u), 0u);
    CHECK_EQ(rb(SCC_DMA + 0x15u), 0x41u);
    for (uint32_t i = 0u; i < 3u; i++) {
        CHECK_EQ(rb(PORT_A + 2u), 0xA0u + i);
    }
    later(ST_US(200u));
    CHECK_EQ(rb(PORT_A + 2u), 0xA3u);
    /* from where there is nothing */
    dma_set(SCC_DMA, ROM, 4u);
    wb(SCC_DMA + 0x15u, 3u);
    CHECK_EQ(rb(MFP2) & 0x04u, 0u);
    CHECK_EQ(rb(SCC_DMA + 0x15u), 0x81u);
}

/* The machine runs, for so long; its program goes nowhere. */
static void go_on(uint64_t v)
{
    const uint64_t until = c->cycles + (v << 2);

    while (c->cycles < until && c->state != EMU_STATE_HALTED) {
        uint32_t did;

        (void)atari_tt_frontend.run((emu_cpu_t *)(void *)c, 1000u, &did);
    }
    CHECK_EQ(c->pc, ROM + LOOP);
}

static void test_console(void)
{
    /* on the ST's port */
    fresh("port=modem1");
    g_typed = "x";
    wb(0xFFFA1Fu, 0u);
    wb(0xFFFA25u, 1u); /* 19200 baud, by timer D */
    wb(0xFFFA1Du, 1u);
    wb(0xFFFA29u, 0x88u);
    wb(0xFFFA2Bu, 1u);
    wb(0xFFFA2Du, 1u);
    wb(0xFFFA2Fu, 0x41u);
    go_on(ST_MS(40u));
    CHECK_EQ(g_nsent, 1u);
    CHECK_EQ(g_sent[0], 0x41u);
    CHECK_EQ(rb(0xFFFA2Fu), 'x');

    /* on the SCC's port B: clear to send, and a carrier */
    fresh("port=modem2");
    CHECK_EQ(rb(PORT_B) & 0x28u, 0x28u);
    CHECK_EQ(rb(PORT_A) & 0x28u, 0u);
    g_typed = "hi";
    scc_set_up(PORT_B, 0u, 8u);
    scc_set_up(PORT_A, 0u, 8u);
    wb(PORT_B + 2u, 0x42u);
    wb(PORT_A + 2u, 0x43u);
    wb(0xFFFA25u, 1u);
    wb(0xFFFA1Du, 1u);
    wb(0xFFFA29u, 0x88u);
    wb(0xFFFA2Bu, 1u);
    wb(0xFFFA2Du, 1u);
    wb(0xFFFA2Fu, 0x41u);
    go_on(ST_MS(80u));
    CHECK_EQ(g_nsent, 1u);
    CHECK_EQ(g_sent[0], 0x42u);
    CHECK_EQ(rb(PORT_B + 2u), 'h');
    CHECK_EQ(rb(PORT_B + 2u), 'i');
    CHECK_EQ(rb(0xFFFA2Bu) & 0x80u, 0u);
    CHECK(*g_typed == '\0');
}

void test_ataritt(void)
{
    test_sizes();
    test_mmu_option();
    test_protection();
    test_io_map();
    test_scu();
    test_calendar();
    test_clock_registers();
    test_clock_interrupts();
    test_video_registers();
    test_frames();
    test_pictures();
    test_mode_changed();
    test_due();
    test_dma_registers();
    test_disk();
    test_code_read();
    test_report();
    test_serial();
    test_console();
}
