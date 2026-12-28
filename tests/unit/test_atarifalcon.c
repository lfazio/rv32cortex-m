/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_atarifalcon.c - the Atari Falcon030: its memory map and switches, the
 * host port of its DSP, its interrupts and its disks. What is seen is
 * test_falconvideo.c's, what is heard test_falconsound.c's, and the chips
 * have tests of their own: test_ata.c, test_scsi.c, test_z85c30.c,
 * test_dsp56001.c.
 *
 * Expected values are the Atari Compendium's register list's. What it does
 * not say and falcon.h chooses is marked where it is asked.
 */

#include "falcon_fixture.h"
#include "falcon_modes.h"

#include "emu/emu_jit.h"

#define RTC 0xFF8961u
#define IDE 0xF00000u
#define DMA_DATA 0xFF8604u
#define DMA_MODE 0xFF8606u

#include "tos_mmu.h"

/* ------------------------------------------------------------------ */
/* Memory, and the options                                             */
/* ------------------------------------------------------------------ */

static void test_sizes(void)
{
    static const uint8_t k[][3] = {/* MB: given, fitted; FF8006 of a VGA's */
                                   {1u, 1u, 0x82u},   {2u, 1u, 0x82u},
                                   {3u, 1u, 0x82u},   {4u, 4u, 0x92u},
                                   {13u, 4u, 0x92u},  {14u, 14u, 0xA2u}};
    uint32_t v;

    CHECK(!switch_on(MB - 0x10000u, NULL));
    CHECK(strstr(c->halt_why, "at least 1 MB") != NULL);
    g_no_ram = true;
    CHECK(!switch_on(4u * MB, NULL));
    CHECK(strstr(c->halt_why, "at least 1 MB") != NULL);
    g_no_ram = false;
    g_full = true;
    CHECK(!switch_on(4u * MB, NULL));
    CHECK(strcmp(c->halt_why, "the bus has no room for an Atari Falcon") == 0);
    g_full = false;
    g_no_rom = true; /* a program alone: its stack at the RAM's end */
    CHECK(switch_on(4u * MB, NULL));
    CHECK_EQ(c->r[15], 4u * MB);
    CHECK_EQ(load(ROM, 4u, &v), EMU_FAULT_LOAD);
    g_no_rom = false;

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t end = k[i][1] * MB;

        CHECK(switch_on(k[i][0] * MB, NULL));
        CHECK_EQ(c->pc, ROM + LOOP);
        CHECK_EQ(c->r[15], 0x8000u);
        CHECK_EQ(rd(0u, 4u), 0x00008000u);
        CHECK_EQ(rb(IO + 6u), k[i][2]);
        CHECK_EQ(store(end - 4u, 4u, 0x12345678u), EMU_FAULT_NONE);
        CHECK_EQ(g_ram[end - 4u], 0x12u);
        CHECK_EQ(g_ram[end - 1u], 0x78u);
        if (end < 14u * MB) { /* a choice: ones up to where there could be some */
            CHECK_EQ(store(end, 4u, 0u), EMU_FAULT_NONE);
            CHECK_EQ(rd(end, 4u), 0xFFFFFFFFu);
            CHECK_EQ(rw(14u * MB - 2u), 0xFFFFu);
        }
        CHECK_EQ(rw(ROM), 0x0000u);
        CHECK_EQ(rw(ROM + LOOP), 0x60FEu);
        CHECK_EQ(load(IDE - 2u, 2u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(load(IDE + 0x40u, 2u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(rw(0xFA0000u), 0xFFFFu); /* no cartridge */
    }

    /* the first 2 KB are the supervisor's */
    c->ext.bus_fc = 1u;
    CHECK_EQ(load(0x7FCu, 4u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(load(0x800u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(load(IO + 6u, 1u, &v), EMU_FAULT_LOAD);
    c->ext.bus_fc = 5u;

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

    /* a processor with 24 address lines, at 16 MHz */
    CHECK_EQ(c->ext.addr_mask, 0xFFFFFFu);
    CHECK_EQ(c->ext.model, M68K_MODEL_68030);
    CHECK_EQ(st_now(s), c->cycles / 2u);
}

static void test_options(void)
{
    static const struct {
        const char *options;
        falcon_monitor_t monitor;
        bool scsi;
        bool fpu;
        bool pad;
        bool joystick;
    } k[] = {
        {NULL, MONITOR_VGA, false, false, false, false},
        {"monitor=mono", MONITOR_MONO, false, false, false, false},
        {"monitor=colour", MONITOR_RGB, false, false, false, false},
        {"monitor=color", MONITOR_RGB, false, false, false, false},
        {"monitor=vga,disk=ide", MONITOR_VGA, false, false, false, false},
        {"disk=scsi,monitor=tv", MONITOR_TV, true, false, false, false},
        {"fpu", MONITOR_VGA, false, true, false, false},
        {"pad,disk=scsi", MONITOR_VGA, true, false, true, false},
        {"joystick", MONITOR_VGA, false, false, false, true},
        {NULL, MONITOR_VGA, false, false, false, false},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        fresh(k[i].options);
        CHECK_EQ(rb(IO + 6u), k[i].monitor << 6 | 0x12u);
        CHECK_EQ(f->scsi_disk, k[i].scsi);
        CHECK_EQ(c->ext.fpu.model, k[i].fpu ? M68K_FPU_68882 : M68K_FPU_NONE);
        CHECK_EQ(s->pads.plugged, k[i].pad);
        CHECK_EQ(s->ikbd.joy_keys, k[i].joystick);
        /* a monochrome monitor holds the MFP's input 7 down */
        CHECK_EQ(rb(MFP) >> 7, k[i].monitor != MONITOR_MONO);
    }
    CHECK(!switch_on(4u * MB, "monitor=ega"));
    CHECK(!switch_on(4u * MB, "disk=esdi"));
    g_io.options = "monitor=";
    CHECK(strcmp(atari_falcon_frontend.attach(&g_io),
                 "monitor is vga, colour, tv or mono") == 0);
    g_io.options = "disk=floppy";
    CHECK(strcmp(atari_falcon_frontend.attach(&g_io), "disk is ide or scsi") == 0);
}

/*
 * The picture it comes on with is a word that the battery keeps, and its
 * checksum with it. Each of TOS's modes on a VGA monitor and, at 50 Hz, on a
 * television, asked for by the size and the colours that the Compendium says
 * its bits are; TOS's own size of it in bytes agrees.
 */
static void test_mode(void)
{
    static const char *const k_no[] = {
        "mode=", "mode=640", "mode=640x480", "mode=640x480x", "mode=640x480x255",
        "mode=640x480x256x", "mode=640x480x256 ", "mode=x480x256", "mode=640,480,256",
        "mode=640x480x65536", "mode=320x480x2", "mode=768x480x16", "mode=640x400x4",
        "mode=640x200x2", "mode=320x200x4", "mode=4294967936x480x16",
        "mode=640x240x65536", "mode=640x200x16", "mode=320x200x256",
        "monitor=colour,mode=640x480x16", "monitor=tv,mode=320x200x2",
        "monitor=mono,mode=640x400x2", "monitor=mono,mode=640x480x16"};
    uint32_t asked = 0u;

    fresh(NULL);
    CHECK_EQ(f->rtc.reg[14u + 14u] << 8 | f->rtc.reg[14u + 15u], 0u);
    CHECK_EQ(f->rtc.reg[62] << 8 | f->rtc.reg[63], 0xFF00u);
    for (uint32_t i = 0u; i < sizeof(k_tos_mode) / sizeof(k_tos_mode[0]); i++) {
        const uint32_t m = k_tos_mode[i].mode;
        const bool vga = k_tos_mode[i].monitor == MONITOR_VGA;
        const bool st = (m & 0x80u) != 0u;
        const bool twice = (m & 0x100u) != 0u; /* a line on a VGA; or fields */
        const uint32_t bits = 1u << (m & 7u);
        uint32_t wide = ((m & 8u) != 0u) ? 640u : 320u;
        uint32_t high = vga ? (st ? 400u : 480u) >> twice : 200u << twice;
        char v[48];

        if (!vga && ((m & 0x20u) == 0u || st)) {
            continue; /* at 60 Hz, and an ST's: as large as another */
        }
        if ((m & 0x40u) != 0u) { /* as far as the borders */
            wide = wide * 6u / 5u;
            high = high * 6u / 5u;
        }
        CHECK_EQ(k_tos_mode[i].bytes, wide * high * bits / 8u);
        (void)snprintf(v, sizeof(v), "monitor=%s,mode=%ux%ux%u", vga ? "vga" : "colour",
                       (unsigned)wide, (unsigned)high, 1u << bits);
        fresh(v);
        CHECK_EQ(f->rtc.reg[14u + 14u] << 8 | f->rtc.reg[14u + 15u], m);
        CHECK_EQ(f->rtc.reg[63], (uint8_t)((m >> 8) + m));
        CHECK_EQ(f->rtc.reg[62], (uint8_t) ~((m >> 8) + m));
        asked++;
    }
    CHECK_EQ(asked, 19u + 36u);
    for (uint32_t i = 0u; i < sizeof(k_no) / sizeof(k_no[0]); i++) {
        g_io.options = k_no[i];
        CHECK(strstr(atari_falcon_frontend.attach(&g_io), "mode is as ") != NULL);
    }
    fresh("mode=640x480x256");
    fresh(NULL); /* and is not the next one's */
    CHECK_EQ(f->rtc.reg[14u + 15u], 0u);
}

/* ------------------------------------------------------------------ */
/* The I/O page                                                        */
/* ------------------------------------------------------------------ */

/* What answers in the pages that are not the ST's own. */
static bool answers(uint32_t off)
{
    static const uint16_t k[][2] = {
        {0x0000u, 0x0010u}, {0x0200u, 0x0300u}, {0x060Eu, 0x0610u}, {0x0900u, 0x0944u},
        {0x0960u, 0x0964u}, {0x0C80u, 0x0C88u}, {0x1200u, 0x1202u}, {0x1800u, 0x1C00u},
        {0x2200u, 0x2208u}, {0x7A00u, 0x7A40u}};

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
        if ((page == 0x06u && off < 0x060Eu) || page == 0x08u || page == 0x0Au ||
            page == 0x7Cu || page == 0x7Du || (page == 0x12u && off >= 0x1202u)) {
            continue;
        }
        asked++;
        wrong += load(IO + off, 2u, &v) != want;
        wrong += load(IO + off + 1u, 1u, &v) != want;
        if (page != 0x7Au) {
            wrong += load(IO + off, 1u, &v) != want;
        }
        if (want != EMU_FAULT_NONE) {
            wrong += store(IO + off, 2u, 0u) != EMU_FAULT_STORE;
            wrong += store(IO + off + 1u, 1u, 0u) != EMU_FAULT_STORE;
        }
    }
    CHECK_EQ(asked, 0x4000u - 4u * 128u - 7u - 127u);
    CHECK_EQ(wrong, 0u);
    wb(0xFF9202u, 0u); /* its pads are an STE's */
    CHECK_EQ(load(0xFF9220u, 2u, &wrong), EMU_FAULT_NONE);

    fresh(NULL);
    /* the memory's register keeps what it is told, and does nothing */
    wb(IO + 1u, 0x5Au);
    CHECK_EQ(rb(IO + 1u), 0x5Au);
    CHECK_EQ(rw(IO), 0xFF5Au);
    wb(IO, 0x11u);
    CHECK_EQ(rb(IO + 1u), 0x5Au);
    ww(IO, 0x1122u);
    CHECK_EQ(rb(IO + 1u), 0x22u);
    CHECK_EQ(rb(IO), 0xFFu);
    CHECK_EQ(rw(3u * MB), 0x0000u);

    /* the switches: the blitter's clock is one of them */
    CHECK_EQ(rb(IO + 7u), 0u);
    CHECK_EQ(s->blit_cycle, 4u);
    wb(IO + 7u, 0x65u);
    CHECK_EQ(rb(IO + 7u), 0x65u);
    CHECK_EQ(rw(IO + 6u), 0x9265u);
    CHECK_EQ(s->blit_cycle, 2u);
    ww(IO + 6u, 0x0061u); /* the other half is read only */
    CHECK_EQ(rw(IO + 6u), 0x9261u);
    CHECK_EQ(s->blit_cycle, 4u);
    wb(IO + 6u, 0u);
    CHECK_EQ(rw(IO + 6u), 0x9261u);
    wb(IO + 8u, 0u);
    CHECK_EQ(rw(IO + 8u), 0xFFFFu);

    /* the floppy's density, and TOS looks for a 0 beside it */
    CHECK_EQ(rw(0xFF860Eu), 0u);
    wb(0xFF860Eu, 0x03u);
    CHECK_EQ(rw(0xFF860Eu), 0x0300u);
    CHECK_EQ(rb(0xFF860Eu), 0x03u);
    CHECK_EQ(rb(0xFF860Fu), 0u);
    wb(0xFF860Fu, 0x77u);
    CHECK_EQ(rw(0xFF860Eu), 0x0300u);
    ww(0xFF860Eu, 0x8001u);
    CHECK_EQ(rw(0xFF860Eu), 0x8000u);

    /* the board's own switches, on the pads' buttons' other half: there is
     * sound, and a drive of 1.44 MB */
    CHECK_EQ(rb(0xFF9200u), 0xBFu);
    CHECK_EQ(rw(0xFF9200u), 0xBF00u | rb(0xFF9201u));
    CHECK_EQ(rb(0xFF9201u) & 0x0Fu, 0x0Fu);
    ww(0xFF9200u, 0u);
    CHECK_EQ(rb(0xFF9200u), 0xBFu);

    /* a chip on the low half of the bus leaves ones on the other */
    CHECK_EQ(rw(SCC - 1u), 0xFF44u);
    CHECK_EQ(rb(SCC - 1u), 0xFFu);
    wb(SCC - 1u, 0x01u); /* and hears nothing of that one */
    CHECK_EQ(rb(SCC), 0x44u);
    ww(SCC - 1u, 0x0001u);
    CHECK_EQ(rb(SCC), 0x07u);

    /* the pads beside the switches: fire and pause, and then the cross */
    s->pads.held[1] = 0x25u;
    ww(0xFF9202u, 0xFFFDu);
    CHECK_EQ(rw(0xFF9202u), 0xFAFDu);
    CHECK_EQ(rw(0xFF9200u), 0xBFFEu);
    CHECK_EQ(rb(0xFF9200u), 0xBFu);
    CHECK_EQ(rb(0xFF9201u), 0xFEu);
    s->pads.held[1] = 0u;
    CHECK_EQ(rw(0xFF9200u), 0xBFFFu);
    CHECK_EQ(rw(0xFF9202u), 0xFFFDu);
    ww(IO + 6u, 0x0004u); /* a word's other half is the monitor's: read alone */
    CHECK_EQ(rw(IO + 6u), 0x9204u);
    wb(IO + 6u, 0xFFu);
    CHECK_EQ(rw(IO + 6u), 0x9204u);

    /* the RESET line */
    wb(IO + 1u, 0x0Au);
    wb(IO + 7u, 0x25u);
    wb(0xFF860Eu, 0x03u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(rb(IO + 1u), 0u);
    CHECK_EQ(rb(IO + 7u), 0u);
    CHECK_EQ(rb(0xFF860Eu), 0u);
    CHECK_EQ(s->blit_cycle, 4u);
}

/* The blitter's own clock: 64 bus cycles of four periods of 16 MHz, or of
 * eight. A word moved is two. */
static void test_blitter(void)
{
    for (uint32_t fast = 0u; fast < 2u; fast++) {
        uint64_t took;

        fresh(NULL);
        wb(IO + 7u, 4u * fast);
        ww(0xFF8A20u, 2u);
        ww(0xFF8A2Eu, 2u);
        ww(0xFF8A24u, 2u);
        ww(0xFF8A26u, 0u);
        ww(0xFF8A32u, 3u);
        ww(0xFF8A34u, 0u);
        ww(0xFF8A28u, 0xFFFFu);
        ww(0xFF8A2Au, 0xFFFFu);
        ww(0xFF8A2Cu, 0xFFFFu);
        ww(0xFF8A36u, 1000u);
        ww(0xFF8A38u, 1u);
        ww(0xFF8A3Au, 0x0203u);
        for (uint32_t i = 0u; i < 2000u; i++) {
            g_ram[0x20000u + i] = (uint8_t)(i * 7u);
            g_ram[0x30000u + i] = 0u;
        }
        took = c->cycles;
        wb(0xFF8A3Cu, 0xC0u); /* the bus until it is done */
        while ((rb(0xFF8A3Cu) & 0x80u) != 0u) {
            c->cycles = (c->deadline > c->cycles) ? c->deadline : c->cycles;
            events();
        }
        took = c->cycles - took;
        CHECK(memcmp(&g_ram[0x20000u], &g_ram[0x30000u], 2000u) == 0);
        CHECK(took >= 2000u * (fast ? 4u : 8u));
        CHECK(took <= 2002u * (fast ? 4u : 8u));
    }
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/* The MFP's timer C, once, in ten microseconds. */
static void timer_c(void)
{
    wb(MFP + 0x16u, 0x40u);
    wb(MFP + 0x08u, 0x20u);
    wb(MFP + 0x14u, 0x20u);
    wb(MFP + 0x22u, 1u);
    wb(MFP + 0x1Cu, 0x10u);
    later(ST_US(3u));
    wb(MFP + 0x1Cu, 0u);
}

/* Ports, clocks, and the reset of a serial chip: test_ataritt.c's helpers. */
#define PORT_A SCC
#define PORT_B (SCC + 4u)

static void scc(uint32_t port, uint32_t reg, uint32_t v)
{
    if (reg != 0u) {
        wb(port, (reg & 7u) | (reg >= 8u ? 8u : 0u));
    }
    wb(port, v);
}

static void scc_set_up(uint32_t port, uint32_t loop, uint32_t source, uint32_t count)
{
    scc(port, 4u, 0x44u);
    scc(port, 3u, 0xC1u);
    scc(port, 5u, 0x68u);
    scc(port, 11u, 0x50u);
    scc(port, 12u, count - 2u);
    scc(port, 13u, 0u);
    scc(port, 14u, 0x01u | source | loop);
}

static void test_interrupts(void)
{
    static const uint32_t k_host[] = {
        0x08F4A0u, 0x000001u, /* 40: movep #1,x:pbc: port B is the host's */
        0x0AA981u, 0x000042u, /* 42: jclr #1,x:hsr,*: the host took the last */
        0x08F4ABu, 0x123456u, /* 44: movep #$123456,x:htx */
        0x0C0046u, /* 46: jmp * */
    };

    fresh(NULL);
    /* the picture's two are latches, and go when they are taken */
    later(ST_MS(20u));
    CHECK_EQ(vector_taken(4u), 0u);
    CHECK_EQ(vector_taken(3u), 28u);
    CHECK_EQ(vector_taken(3u), 0u);
    CHECK_EQ(vector_taken(2u), 0u);
    CHECK_EQ(vector_taken(1u), 26u);
    CHECK_EQ(vector_taken(1u), 0u);

    /* level 6 is the MFP's, and then the DSP's */
    timer_c();
    CHECK_EQ(vector_taken(6u), 0u);
    CHECK_EQ(vector_taken(5u), 0x45u);
    CHECK_EQ(vector_taken(5u), 0u);
    dsp_program(k_host, sizeof(k_host) / 4u);
    wb(DSP_PORT + 3u, 0x60u);
    wb(DSP_PORT, 0x01u); /* when it has something to read */
    CHECK_EQ(vector_taken(5u), 0u);
    later(100u);
    CHECK_EQ(vector_taken(6u), 0u);
    timer_c();
    CHECK_EQ(vector_taken(5u), 0x45u);
    CHECK_EQ(vector_taken(5u), 0x60u);
    CHECK_EQ(vector_taken(5u), 0x60u); /* until it is read */
    CHECK_EQ(rb(DSP_PORT + 5u), 0x12u);
    CHECK_EQ(rw(DSP_PORT + 6u), 0x3456u);
    CHECK_EQ(vector_taken(5u), 0u);
    /* the MFP's going leaves the DSP's */
    timer_c();
    wb(DSP_PORT, 0x02u); /* when it can be written to */
    CHECK_EQ(vector_taken(5u), 0x45u);
    CHECK_EQ(vector_taken(5u), 0x60u);
    wb(DSP_PORT, 0x00u);
    CHECK_EQ(vector_taken(5u), 0u);

    /* level 5 is the serial chip's, with its own vector or none */
    scc_set_up(PORT_B, 0x10u, 0u, 8u);
    scc(PORT_A, 2u, 0x60u);
    scc(PORT_A, 9u, 0x09u);
    scc(PORT_B, 1u, 0x10u);
    wb(PORT_B + 2u, 0x5Au);
    later(ST_US(1000u));
    CHECK_EQ(vector_taken(4u), 0u);
    later(ST_US(100u));
    CHECK_EQ(vector_taken(5u), 0u);
    CHECK_EQ(vector_taken(4u), 0x64u);
    CHECK_EQ(rb(PORT_B + 2u), 0x5Au);
    scc(PORT_A, 0u, 0x38u);
    CHECK_EQ(vector_taken(4u), 0u);
    scc(PORT_A, 9u, 0x0Au);
    wb(PORT_B + 2u, 0x5Au);
    later(ST_US(1100u));
    CHECK_EQ(vector_taken(4u), 24u);
    (void)rb(PORT_B + 2u);
    scc(PORT_A, 0u, 0x38u);

    /* the RESET line takes all of it back */
    scc(PORT_A, 9u, 0x09u);
    wb(PORT_B + 2u, 0x5Au);
    wb(DSP_PORT, 0x02u);
    CHECK_EQ(vector_taken(5u), 0x60u);
    c->reset_out(c->reset_ctx);
    later(ST_MS(5u));
    CHECK_EQ(vector_taken(4u), 0u);
    CHECK_EQ(f->dsp.state, DSP56001_STOPPED);

    /* and nothing is left of the last machine's */
    fresh(NULL);
    dsp_program(k_host, sizeof(k_host) / 4u);
    wb(DSP_PORT, 0x02u);
    CHECK_EQ(vector_taken(5u), 0x0Fu);
    f->mfp_wants = true;
    fresh(NULL);
    CHECK_EQ(vector_taken(4u), 0u);
    CHECK(!f->mfp_wants && !f->dsp_wants);
}

/* ------------------------------------------------------------------ */
/* The DSP: its memory, its reset, and its time                        */
/* ------------------------------------------------------------------ */

static void test_dsp(void)
{
    static const uint32_t k_count[] = {
        0x205800u, /* 40: (r0)+ */
        0x0C0040u, /* 41: jmp $40 */
    };
    uint32_t wrong = 0u;

    fresh(NULL);
    /* one block of 32K words: P's all of it, X's the second half, Y's the
     * first */
    for (uint32_t i = 0u; i < 0x8000u; i++) {
        f->dsp_ram[i] = i * 11u + 3u;
    }
    for (uint32_t a = 0x200u; a < 0x10000u; a += 0x101u) {
        const uint16_t w = (uint16_t)a;

        wrong += dsp56001_peek_mem(&f->dsp, DSP56001_P, w) != (a & 0x7FFFu) * 11u + 3u;
        if (a < 0xFFC0u) {
            wrong += dsp56001_peek_mem(&f->dsp, DSP56001_X, w) !=
                     (0x4000u + (a & 0x3FFFu)) * 11u + 3u;
            wrong += dsp56001_peek_mem(&f->dsp, DSP56001_Y, w) !=
                     (a & 0x3FFFu) * 11u + 3u;
        }
    }
    CHECK_EQ(wrong, 0u);
    f->dsp.p[5] = f->dsp.x[6] = f->dsp.y[7] = 8u;
    f->dsp.r[1] = 9u;
    fresh(NULL);
    CHECK_EQ(f->dsp.p[5] | f->dsp.x[6] | f->dsp.y[7] | f->dsp.r[1], 0u);
    for (uint32_t i = 0u; i < 0x8000u; i++) {
        wrong |= f->dsp_ram[i];
    }
    CHECK_EQ(wrong, 0u);

    /* it is held until the sound chip's port says otherwise, and starts by
     * asking the host's port for a program */
    CHECK_EQ(f->dsp.state, DSP56001_STOPPED);
    CHECK(f->at[FALCON_EV_DSP] == ST_NEVER);
    port_a(0x10u);
    CHECK_EQ(f->dsp.state, DSP56001_STOPPED);
    CHECK(f->at[FALCON_EV_DSP] == ST_NEVER);
    port_a(0xEFu);
    CHECK_EQ(f->dsp.state, DSP56001_BOOTING);
    CHECK(f->at[FALCON_EV_DSP] != ST_NEVER);
    later(100u);
    for (uint32_t i = 0u; i < 2u; i++) {
        CHECK_EQ(rb(DSP_PORT + 2u) & 2u, 2u);
        wb(DSP_PORT + 5u, k_count[i] >> 16);
        ww(DSP_PORT + 6u, k_count[i]);
        later(10u);
        CHECK_EQ(rb(DSP_PORT + 2u) & 6u, 6u); /* it has it */
    }
    CHECK_EQ(f->dsp.p[0], k_count[0]);
    CHECK_EQ(f->dsp.p[1], k_count[1]);
    CHECK_EQ(f->dsp.state, DSP56001_BOOTING);
    port_a(0xEFu); /* the same again is no reset */
    CHECK_EQ(f->dsp.boot_at, 2u);
    port_a(0x6Fu); /* nor is another of its lines */
    CHECK_EQ(f->dsp.boot_at, 2u);
    wb(DSP_PORT, 0x08u); /* that was all of it */
    later(10u);
    (void)rb(DSP_PORT + 2u);
    CHECK_EQ(f->dsp.state, DSP56001_RUNNING);
    port_a(0x7Fu);
    CHECK_EQ(f->dsp.state, DSP56001_STOPPED);
    CHECK(f->at[FALCON_EV_DSP] == ST_NEVER);

    /* the words of its port, and its bytes */
    fresh(NULL);
    port_a(0x00u);
    CHECK_EQ(rw(DSP_PORT), 0x0012u); /* ICR and CVR */
    CHECK_EQ(rw(DSP_PORT + 2u), 0x060Fu); /* ISR and IVR */
    ww(DSP_PORT + 2u, 0xFF45u);
    CHECK_EQ(rw(DSP_PORT + 2u), 0x0645u);
    CHECK_EQ(rb(DSP_PORT + 3u), 0x45u);
    CHECK_EQ(rb(DSP_PORT + 1u), 0x12u);
    wb(DSP_PORT, 0x18u); /* a byte is that byte alone */
    CHECK_EQ(rw(DSP_PORT), 0x1812u);
    wb(DSP_PORT, 0u);
    ww(DSP_PORT, 0x0813u);
    CHECK_EQ(rw(DSP_PORT), 0x0813u);

    /* its time is the machine's: 32 MHz, of which (r0)+ and JMP take two
     * and four periods */
    dsp_program(k_count, 2u);
    f->dsp.bcr = 0u;
    {
        const uint64_t from = f->dsp.cycles;
        const uint64_t was = st_now(s);

        CHECK(from <= 4u * was + 8u && from + 8u >= 4u * was);
        for (uint32_t i = 0u; i < 5u; i++) {
            later(3001u + draw(100u));
            (void)rb(DSP_PORT + 2u);
            CHECK(f->dsp.cycles >= falcon_now(f) && f->dsp.cycles < falcon_now(f) + 8u);
            CHECK_EQ(f->dsp.r[0], (uint16_t)((f->dsp.cycles - from + 4u) / 6u));
        }
    }
    /* and it goes on if nobody asks it anything, not too far behind */
    for (uint32_t i = 0u; i < 100u; i++) {
        later(ST_MS(1u));
        CHECK(f->dsp.cycles + 4u * (ST_HZ / 100u) + 8u >= falcon_now(f));
        CHECK(f->dsp.cycles <= falcon_now(f) + 8u);
    }
    CHECK(f->dsp.cycles + 4u * (ST_HZ / 50u) >= falcon_now(f));
}

/* When it asks for an interrupt nobody is looking: how late that is. */
static void test_dsp_asks(void)
{
    static const uint32_t k[] = {
        0x08F4A0u, 0x000001u, /* 40: movep #1,x:pbc */
        0x44F400u, 0x000000u, /* 42: move #n,x0; n at 43 */
        0x06C400u, 0x000047u, /* 44: do x0,$48 */
        0x000000u, /* 46: nop */
        0x000000u, /* 47: nop */
        0x08F4ABu, 0x000001u, /* 48: movep #1,x:htx */
        0x0C004Au, /* 4A: jmp * */
    };
    uint32_t late = 0u;

    for (uint32_t n = 1u; n < 40u; n++) {
        uint64_t from;
        uint32_t loops = n * 100u;
        uint32_t program[sizeof(k) / 4u];

        fresh(NULL);
        memcpy(program, k, sizeof(k));
        program[3] = loops;
        dsp_program(program, sizeof(k) / 4u);
        f->dsp.bcr = 0u;
        from = st_now(s);
        wb(DSP_PORT, 0x01u);
        while (c->line[6] == 0u && st_now(s) < from + ST_MS(20u)) {
            later(1u);
        }
        /* a NOP is two periods of 32 MHz, and the rest is some thirty */
        CHECK(st_now(s) >= from + loops);
        CHECK(st_now(s) <= from + loops + 150u);
        late += (uint32_t)(st_now(s) - from) - loops > 20u;
    }
    CHECK(late != 0u); /* so it was not asked at each period */

    /* it is looked at often only while its interrupt may come, */
    CHECK(f->dsp_wants);
    (void)rb(DSP_PORT + 2u);
    CHECK(f->at[FALCON_EV_DSP] >= st_now(s) + 1000u);
    (void)rb(DSP_PORT + 7u); /* the word is taken */
    CHECK(!f->dsp_wants);
    CHECK(f->at[FALCON_EV_DSP] <= st_now(s) + 150u);
    wb(DSP_PORT, 0u);
    CHECK(f->at[FALCON_EV_DSP] >= st_now(s) + 1000u);
    wb(DSP_PORT, 1u);
    CHECK(f->at[FALCON_EV_DSP] <= st_now(s) + 150u);
    wb(DSP_PORT, 2u);
    CHECK(f->at[FALCON_EV_DSP] >= st_now(s) + 1000u);
    /* and what is written to it, it has now and not some time ago */
    later(5000u);
    CHECK(f->dsp.cycles + 1000u < falcon_now(f));
    wb(DSP_PORT + 3u, 0x44u);
    CHECK(f->dsp.cycles >= falcon_now(f));
    later(500u);
    c->reset_out(c->reset_ctx);
    CHECK(f->at[FALCON_EV_DSP] == ST_NEVER);
}

/* ------------------------------------------------------------------ */
/* The serial port, the clock                                          */
/* ------------------------------------------------------------------ */

/* The machine runs, for so long; its program goes nowhere. */
static void go_on(uint64_t v)
{
    const uint64_t until = c->cycles + (v << 1);

    while (c->cycles < until && c->state != EMU_STATE_HALTED) {
        uint32_t did;

        (void)atari_falcon_frontend.run((emu_cpu_t *)(void *)c, 1000u, &did);
    }
    CHECK_EQ(c->pc, ROM + LOOP);
}

static void test_serial(void)
{
    /* the clocks: at 1/16 and a divisor, RTxC of each port and PCLK */
    fresh(NULL);
    scc_set_up(PORT_B, 0u, 0u, 8u);
    wb(PORT_B + 2u, 0x55u);
    CHECK(z85c30_next(&f->scc) - st_now(s) - 10ull * ST_HZ / 9600u <= 1u);
    later(ST_MS(2u));
    scc_set_up(PORT_A, 0u, 0u, 6u);
    wb(PORT_A + 2u, 0x55u);
    CHECK(z85c30_next(&f->scc) - st_now(s) - 10ull * ST_HZ / 19125u <= 1u);
    later(ST_MS(2u));
    scc_set_up(PORT_A, 0u, 2u, 26u);
    wb(PORT_A + 2u, 0x55u);
    CHECK(z85c30_next(&f->scc) - st_now(s) - 10ull * 32u * 26u <= 1u);
    CHECK_EQ(f->scc.trxc_hz[Z85C30_A], 0u);
    CHECK_EQ(f->scc.trxc_hz[Z85C30_B], 2457600u); /* a choice */
    CHECK_EQ(g_nsent, 1u); /* the console is on port B, and nothing on A */
    CHECK_EQ(g_sent[0], 0x55u);

    /* clear to send, and a carrier; and the MFP's port is on no connector */
    fresh(NULL);
    CHECK_EQ(rb(PORT_B) & 0x28u, 0x28u);
    CHECK_EQ(rb(PORT_A) & 0x28u, 0u);
    g_typed = "hi";
    wb(0xFFFA25u, 1u);
    wb(0xFFFA1Du, 1u);
    wb(0xFFFA29u, 0x88u);
    wb(0xFFFA2Bu, 1u);
    wb(0xFFFA2Du, 1u);
    wb(0xFFFA2Fu, 0x41u);
    go_on(ST_MS(40u));
    CHECK_EQ(g_nsent, 0u);
    CHECK_EQ(rb(0xFFFA2Bu) & 0x80u, 0u);
    CHECK(strcmp(g_typed, "hi") == 0); /* nobody was ready for it */
    scc_set_up(PORT_B, 0u, 0u, 8u);
    scc_set_up(PORT_A, 0u, 0u, 8u);
    wb(PORT_B + 2u, 0x42u);
    wb(PORT_A + 2u, 0x43u);
    go_on(ST_MS(80u));
    CHECK_EQ(g_nsent, 1u);
    CHECK_EQ(g_sent[0], 0x42u);
    CHECK_EQ(rb(PORT_B + 2u), 'h');
    CHECK_EQ(rb(PORT_B + 2u), 'i');
    CHECK(*g_typed == '\0');
    g_io.serial_tx = NULL;
    s->io.serial_tx = NULL; /* a platform without one */
    wb(PORT_B + 2u, 0x44u);
    later(ST_MS(5u));
}

static uint32_t clk(uint32_t reg)
{
    wb(RTC, reg);
    return rb(RTC + 2u);
}

static uint32_t value(uint32_t reg)
{
    const uint32_t v = clk(reg);

    return ((clk(11u) & 4u) != 0u) ? v : (v >> 4) * 10u + (v & 15u);
}

static void test_clock(void)
{
    uint32_t mode;

    fresh(NULL); /* a platform that does not know the time: 1993 */
    CHECK_EQ(value(9u), 25u); /* from 1968, as TOS has it */
    CHECK_EQ(value(8u), 1u);
    CHECK_EQ(value(7u), 1u);
    CHECK_EQ(value(0u), 0u);
    g_io.wall_time = 725846400u + 86400u * 40u + 3661u;
    fresh(NULL);
    g_io.wall_time = 0u;
    CHECK_EQ(value(9u), 25u);
    CHECK_EQ(value(8u), 2u);
    CHECK_EQ(value(7u), 10u);
    CHECK_EQ(value(2u), 1u);
    CHECK_EQ(value(0u), 1u);
    wb(RTC, 11u);
    CHECK_EQ(rw(RTC + 1u), 0xFF00u | rb(RTC + 2u));
    CHECK_EQ(rb(RTC + 1u), 0xFFu);
    CHECK_EQ(rb(RTC), 0xFFu); /* its address is written alone */
    mode = rb(RTC + 2u);
    wb(RTC - 1u, 0x20u); /* the other half of the bus */
    wb(RTC + 1u, 0x20u);
    CHECK_EQ(rb(RTC + 2u), mode);
    ww(RTC - 1u, 0x0020u);
    ww(RTC + 1u, 0x00A5u);
    CHECK_EQ(clk(0x20u), 0xA5u);

    /* a second goes by, and its interrupt is on no line; it is reported */
    wb(RTC, 11u);
    wb(RTC + 2u, 0x10u | (rb(RTC + 2u) & 6u));
    (void)clk(12u);
    CHECK_EQ(vector_taken(1u), 0u);
    for (uint32_t i = 0u; i < 60u; i++) {
        later(ST_MS(20u));
        (void)vector_taken(1u); /* the picture's */
        (void)vector_taken(1u);
    }
    CHECK_EQ(vector_taken(1u), 0u);
    CHECK_EQ(clk(12u) & 0x90u, 0x90u);
    CHECK_EQ(clk(11u) & 0x70u, 0x10u);
    c->reset_out(c->reset_ctx); /* no more of them, and the time goes on */
    CHECK_EQ(clk(11u) & 0x70u, 0u);
    CHECK_EQ(value(9u), 25u);
}

/* ------------------------------------------------------------------ */
/* The disks                                                           */
/* ------------------------------------------------------------------ */

#define SECTORS 256u
static uint8_t g_disk[SECTORS * 512u];

static uint8_t disk_byte(uint32_t i)
{
    return (uint8_t)(i * 11u + (i >> 8) * 3u + 5u);
}

static void with_disk(uint32_t ram, const char *options)
{
    for (uint32_t i = 0u; i < sizeof(g_disk); i++) {
        g_disk[i] = disk_byte(i);
    }
    g_io.disk.data = g_disk;
    g_io.disk.size = sizeof(g_disk);
    CHECK(switch_on(ram, options));
    g_io.disk.data = NULL;
    g_io.disk.size = 0u;
}

/* The disks' line is the MFP's input 5, low. */
static bool disk_asks(void)
{
    return (rb(MFP) & 0x20u) == 0u;
}

#define IDE_REG(n) (IDE + 4u * (n) + 1u)
#define IDE_STATUS IDE_REG(7u)
#define IDE_ALTERNATE (IDE + 0x39u)

static void ide_command(uint32_t op, uint32_t lba, uint32_t n)
{
    wb(IDE_REG(2u), n);
    wb(IDE_REG(3u), lba);
    wb(IDE_REG(4u), lba >> 8);
    wb(IDE_REG(5u), lba >> 16);
    wb(IDE_REG(6u), 0xE0u);
    wb(IDE_STATUS, op);
}

static void test_ide(void)
{
    uint64_t due;
    uint32_t wrong = 0u;

    fresh(NULL); /* a cable with nothing on it */
    CHECK_EQ(rb(IDE_STATUS), 0xFFu);
    CHECK_EQ(rw(IDE), 0xFFFFu);
    CHECK(!disk_asks());

    /* where the registers are: a long word each, on its second byte, and
     * the port over all of the first */
    with_disk(4u * MB, NULL);
    for (uint32_t i = 2u; i < 7u; i++) {
        wb(IDE_REG(i), 0x20u + i);
    }
    CHECK_EQ(f->ide.count, 0x22u);
    CHECK_EQ(f->ide.sector, 0x23u);
    CHECK_EQ(f->ide.cylinder[0], 0x24u);
    CHECK_EQ(f->ide.cylinder[1], 0x25u);
    CHECK_EQ(f->ide.head, 0x26u);
    for (uint32_t i = 2u; i < 6u; i++) {
        CHECK_EQ(rb(IDE_REG(i)), 0x20u + i);
        CHECK_EQ(rb(IDE_REG(i) + 2u), 0x20u + i); /* A1 goes nowhere */
        CHECK_EQ(rw(IDE_REG(i) - 1u), 0xFF20u + i);
        CHECK_EQ(rb(IDE_REG(i) - 1u), 0xFFu);
        wb(IDE_REG(i) - 1u, 0x77u); /* the other half of the bus */
        CHECK_EQ(rb(IDE_REG(i)), 0x20u + i);
        ww(IDE_REG(i) - 1u, 0x7730u + i);
        CHECK_EQ(rb(IDE_REG(i)), 0x30u + i);
    }
    CHECK_EQ(rb(IDE_STATUS), 0x50u);
    CHECK_EQ(rb(IDE_ALTERNATE), 0x50u);
    for (uint32_t off = 0x20u; off < 0x40u; off++) {
        if (off < 0x38u || off >= 0x3Cu) { /* the second select's others */
            CHECK_EQ(rb(IDE + off), 0xFFu);
            wb(IDE + off, 0x04u);
        }
    }
    CHECK_EQ(rw(IDE + 0x20u), 0xFFFFu);
    ww(IDE + 0x20u, 0x0004u);
    CHECK_EQ(rb(IDE_ALTERNATE), 0x50u);
    CHECK_EQ(rb(IDE_REG(2u)), 0x32u);

    /* a sector's first byte is the bus's high half, by words or bytes */
    ide_command(0x20u, 5u, 2u);
    CHECK_EQ(rb(IDE_ALTERNATE), 0x80u);
    CHECK_EQ(f->at[FALCON_EV_IDE], st_now(s) + 8u * 4000u); /* in microseconds */
    due = f->at[FALCON_EV_IDE];
    wb(IDE_REG(2u), 9u); /* which nothing puts off */
    later(1000u);
    CHECK_EQ(f->at[FALCON_EV_IDE], due);
    at(due - 1u);
    CHECK_EQ(rb(IDE_ALTERNATE), 0x80u);
    CHECK(!disk_asks());
    at(due);
    CHECK_EQ(rb(IDE_ALTERNATE), 0x58u);
    CHECK(f->at[FALCON_EV_IDE] == ST_NEVER);
    CHECK(disk_asks());
    CHECK_EQ(rb(IDE_STATUS), 0x58u);
    CHECK(!disk_asks());
    for (uint32_t i = 0u; i < 512u; i += 2u) {
        const uint32_t w = rw(IDE + (i & 2u));

        wrong += w != ((uint32_t)g_disk[5u * 512u + i] << 8 | g_disk[5u * 512u + i + 1u]);
    }
    CHECK_EQ(wrong, 0u);
    later(8u * 250u - 1u);
    CHECK(!disk_asks());
    later(1u);
    CHECK(disk_asks());
    CHECK_EQ(rb(IDE), g_disk[6u * 512u]); /* each is a word of the drive's */
    CHECK_EQ(rb(IDE + 1u), g_disk[6u * 512u + 3u]);
    for (uint32_t i = 4u; i < 512u; i += 2u) {
        (void)rw(IDE);
    }
    CHECK_EQ(rb(IDE_STATUS), 0x50u);

    /* what it says of itself is words */
    wb(IDE_STATUS, 0xECu);
    later(8u * 250u);
    CHECK_EQ(rb(IDE_STATUS), 0x58u);
    for (uint32_t i = 0u; i < 27u; i++) {
        (void)rw(IDE);
    }
    CHECK_EQ(rw(IDE), 'E' << 8 | 'M');
    CHECK_EQ(rb(IDE), 'U'); /* the high half of the next */
    CHECK_EQ(rb(IDE + 1u), 'T');

    /* and written, by either */
    CHECK_EQ(g_told, 0u);
    ide_command(0x30u, 7u, 1u);
    CHECK_EQ(g_told, 1u);
    ww(IDE, 0x1234u);
    ww(IDE + 2u, 0x5678u);
    wb(IDE, 0x9Au);
    wb(IDE + 1u, 0xBCu);
    for (uint32_t i = 8u; i < 512u; i += 2u) {
        ww(IDE, i);
    }
    CHECK_EQ(g_disk[7u * 512u], 0x12u);
    CHECK_EQ(g_disk[7u * 512u + 1u], 0x34u);
    CHECK_EQ(g_disk[7u * 512u + 2u], 0x56u);
    CHECK_EQ(g_disk[7u * 512u + 3u], 0x78u);
    CHECK_EQ(g_disk[7u * 512u + 4u], 0x9Au);
    CHECK_EQ(g_disk[7u * 512u + 5u], 0x00u);
    CHECK_EQ(g_disk[7u * 512u + 6u], 0x00u);
    CHECK_EQ(g_disk[7u * 512u + 7u], 0xBCu);
    CHECK_EQ(g_disk[7u * 512u + 0x1FEu], 0x01u);
    CHECK_EQ(g_disk[7u * 512u + 0x1FFu], 0xFEu);
    CHECK_EQ(g_disk[8u * 512u], disk_byte(8u * 512u));
    later(8u * 250u);
    CHECK(disk_asks());

    /* its RESET is the sound chip's port A, when that goes up */
    CHECK_EQ(rb(IDE_STATUS), 0x50u);
    port_a(0x7Fu);
    ide_command(0x20u, 5u, 1u);
    port_a(0x6Fu);
    CHECK(f->at[FALCON_EV_IDE] != ST_NEVER);
    port_a(0xEFu);
    CHECK(f->at[FALCON_EV_IDE] == ST_NEVER);
    CHECK_EQ(rb(IDE_STATUS), 0x50u);
    CHECK_EQ(rb(IDE_REG(3u)), 1u);
    ide_command(0x20u, 5u, 1u);
    port_a(0xEFu);
    CHECK(f->at[FALCON_EV_IDE] != ST_NEVER);
    /* and the machine's own */
    c->reset_out(c->reset_ctx);
    CHECK(f->at[FALCON_EV_IDE] == ST_NEVER);
    CHECK_EQ(rb(IDE_STATUS), 0x50u);

    /* a machine that keeps nothing */
    s->io.disk_written = NULL;
    ide_command(0x30u, 7u, 1u);
    CHECK_EQ(rb(IDE_STATUS), 0x58u);
    CHECK_EQ(g_told, 1u);
}

/* The 5380 is behind the DMA chip: 8 for a hard disk, and which register. */
static void ncr(uint32_t reg, uint32_t v)
{
    ww(DMA_MODE, 0x88u | reg);
    ww(DMA_DATA, v);
}

static uint32_t ncr_is(uint32_t reg)
{
    ww(DMA_MODE, 0x88u | reg);
    return rw(DMA_DATA) & 0xFFu;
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

/* The DMA chip's address, and so many blocks, one way or the other. */
static void dma_set(uint32_t addr, uint32_t blocks, bool out)
{
    const uint32_t way = out ? 0x100u : 0u;

    wb(0xFF8609u, addr >> 16);
    wb(0xFF860Bu, addr >> 8);
    wb(0xFF860Du, addr);
    ww(DMA_MODE, 0x190u ^ (0x100u ^ way)); /* the change empties it */
    ww(DMA_MODE, 0x090u | (0x100u ^ way));
    ww(DMA_MODE, 0x090u | way);
    ww(DMA_DATA, blocks);
}

static uint32_t dma_at(void)
{
    return rb(0xFF8609u) << 16 | rb(0xFF860Bu) << 8 | rb(0xFF860Du);
}

/* A 5380 that is set to move bytes by DMA, that way. */
static void ncr_dma(bool out)
{
    const uint32_t way = out ? 0x100u : 0u;

    ww(DMA_MODE, 0x88u | way | 3u);
    ww(DMA_DATA, out ? 0u : 1u);
    ww(DMA_MODE, 0x88u | way | 2u);
    ww(DMA_DATA, 0x02u);
    if (out) {
        ww(DMA_MODE, 0x88u | way | 1u);
        ww(DMA_DATA, 0x01u);
    }
    ww(DMA_MODE, 0x88u | way | (out ? 5u : 7u));
    ww(DMA_DATA, 0u);
}

static void test_scsi_disk(void)
{
    const uint32_t to = 9u * MB + 0x124u; /* 24 bits of an address */
    uint64_t from;

    with_disk(14u * MB, "disk=scsi");
    CHECK_EQ(rb(IDE_STATUS), 0xFFu); /* it is on one cable */
    memset(&g_ram[to - 16u], 0x55u, 2100u);
    scsi_command(0x00u, 0u, 0u); /* there was a reset, it says */
    CHECK_EQ(scsi_finish(), 2u);

    scsi_command(0x08u, 7u, 4u);
    CHECK_EQ(ncr_is(4u) & 0x20u, 0u); /* the head moves */
    from = f->at[FALCON_EV_SCSI];
    CHECK_EQ(from - st_now(s), 8u * f->scsi.wait_us);
    dma_set(to, 4u, false);
    ncr_dma(false);
    CHECK_EQ(f->at[FALCON_EV_SCSI], from);
    at(from);
    /* 2 MB a second, a block at a time */
    CHECK_EQ(f->at[FALCON_EV_SCSI], from + 2048u);
    CHECK_EQ(dma_at(), to);
    for (uint32_t i = 0u; i < 4u; i++) {
        at(from + 2048u * (i + 1u) - 1u);
        CHECK_EQ(dma_at(), to + 512u * i);
        CHECK(!disk_asks());
        later(1u);
        CHECK_EQ(dma_at(), to + 512u * (i + 1u));
        if (i < 3u) {
            from += 8u * f->scsi.wait_us; /* the next block's */
            at(from + 2048u * (i + 1u));
        }
    }
    CHECK_EQ(rb(0xFF8607u) & 2u, 0u);
    CHECK(memcmp(&g_ram[to], &g_disk[7u * 512u], 2048u) == 0);
    CHECK_EQ(g_ram[to - 1u], 0x55u);
    CHECK_EQ(g_ram[to + 2048u], 0x55u);
    /* the bus goes to another phase, which is what the chip interrupts at */
    later(8u * f->scsi.wait_us);
    CHECK(disk_asks());
    CHECK_EQ(ncr_is(5u) & 0x10u, 0x10u);
    (void)ncr_is(7u);
    CHECK(!disk_asks());
    ncr(2u, 0u);
    CHECK_EQ(scsi_finish(), 0u);

    /* and back, elsewhere */
    CHECK_EQ(g_told, 0u);
    scsi_command(0x0Au, 100u, 2u);
    later(ST_MS(20u));
    dma_set(to, 2u, true);
    ncr_dma(true);
    later(ST_MS(5u));
    CHECK(memcmp(&g_disk[100u * 512u], &g_ram[to], 1024u) == 0);
    CHECK_EQ(g_disk[102u * 512u], disk_byte(102u * 512u));
    CHECK_EQ(g_told, 1u);
    CHECK_EQ(f->scsi.read, 4u);
    CHECK_EQ(f->scsi.wrote, 2u);
    ncr(2u, 0u);
    ncr(1u, 0u);
    CHECK_EQ(scsi_finish(), 0u);

    /* the chip asks, and the DMA is set the other way: nothing goes until
     * it is not */
    scsi_command(0x08u, 7u, 1u);
    later(ST_MS(20u));
    ncr_dma(false);
    dma_set(to, 1u, true);
    later(ST_MS(5u));
    CHECK(f->at[FALCON_EV_SCSI] == ST_NEVER);
    CHECK_EQ(dma_at(), to);
    memset(&g_ram[to], 0u, 512u);
    dma_set(to, 1u, false);
    CHECK_EQ(f->at[FALCON_EV_SCSI], st_now(s) + 2048u);
    ww(DMA_MODE, 0x0C0u); /* or off */
    CHECK(f->at[FALCON_EV_SCSI] == ST_NEVER);
    ww(DMA_MODE, 0x088u);
    later(2048u);
    CHECK(memcmp(&g_ram[to], &g_disk[7u * 512u], 512u) == 0);
    ncr(2u, 0u);

    /* the RESET line is the chip's and not the bus's, whose disk goes on */
    ncr(2u, 0x02u);
    c->reset_out(c->reset_ctx);
    CHECK_EQ(ncr_is(1u) | ncr_is(2u) | ncr_is(3u), 0u);
    CHECK_EQ(ncr_is(4u) & 0x40u, 0x40u);
    ncr(1u, 0x80u); /* that is its own */
    ncr(1u, 0x00u);
    CHECK_EQ(ncr_is(4u) & 0x40u, 0u);
    scsi_command(0x00u, 0u, 0u);
    CHECK_EQ(scsi_finish(), 2u);
    scsi_command(0x08u, 7u, 1u);
    CHECK(f->at[FALCON_EV_SCSI] != ST_NEVER);
    c->reset_out(c->reset_ctx);
    CHECK(f->at[FALCON_EV_SCSI] != ST_NEVER);
    later(ST_MS(20u));
    CHECK_EQ(ncr_is(4u) & 0x3Cu, 0x24u);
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
    static const uint8_t k_was[4] = {0x70u, 0x01u, 0x60u, 0xFEu}; /* moveq #1,d0 */
    static const uint8_t k_now[4] = {0x70u, 0x02u, 0x60u, 0xFEu}; /* bra.s * */
    const uint32_t to = 0x20000u;

    with_disk(4u * MB, "disk=scsi");
    memcpy(&g_disk[7u * 512u], k_now, 4u);
    memcpy(&g_ram[to], k_was, 4u);
    CHECK_EQ(runs_to(to), 1u);
    scsi_command(0x00u, 0u, 0u);
    CHECK_EQ(scsi_finish(), 2u);
    scsi_command(0x08u, 7u, 1u);
    dma_set(to, 1u, false);
    ncr_dma(false);
    later(ST_MS(20u));
    CHECK_EQ(runs_to(to), 2u);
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
    f->ide.read = f->ide.wrote = 5u; /* the last machine's */
    with_disk(4u * MB, NULL);
    CHECK_EQ(f->ide.read + f->ide.wrote, 0u);
    s->fdc.reads = 77u;
    f->scsi.read = 12u;
    f->ide.read = 100u;
    f->scsi.wrote = 34u;
    f->ide.wrote = 200u;
    f->dsp.retired = 5678u;
    g_report[0] = '\0';
    atari_falcon_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "-- atari falcon --\n  ram 4096 KB, ") != NULL);
    CHECK(strstr(g_report, "floppy sectors read 77, written 0\n") != NULL);
    CHECK(strstr(g_report, "dsp instructions 5678\n") != NULL);
    CHECK(strstr(g_report, "hard disk sectors read 112, written 234\n") != NULL);
    CHECK(strstr(g_report, "-- m68k --") == NULL); /* it has done nothing */
    run_insns(3u);
    g_report[0] = '\0';
    atari_falcon_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "-- m68k --") != NULL);
    s->ram = NULL; /* and before there is a machine, the processor's alone */
    g_report[0] = '\0';
    atari_falcon_frontend.report(reported, g_report);
    CHECK(strstr(g_report, "-- m68k --") != NULL);
    CHECK(strstr(g_report, "atari falcon") == NULL);
}

void test_atarifalcon(void)
{
    test_sizes();
    test_options();
    test_mmu_option();
    test_mode();
    test_io_map();
    test_blitter();
    test_interrupts();
    test_dsp();
    test_dsp_asks();
    test_serial();
    test_clock();
    test_ide();
    test_scsi_disk();
    test_code_read();
    test_report();
}
