/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_machine.c - the Commodore Amiga as a frontend: its memory map, what
 * the two CIAs are wired to, its events, and an emu_cpu_ops_t.
 *
 *   00_0000  chip memory, which the chips reach too; the ROM until CIA A says
 *   20_0000  8 MB for boards: fast memory, once the system has placed it
 *   A0_0000  the CIAs, A at odd addresses and B at even ones
 *   C0_0000  "slow" memory, on the chips' bus and out of their reach; where
 *            there is none, the chips' registers again
 *   DF_F000  the chips' registers
 *   E8_0000  a board that has not been placed
 *   F8_0000  the ROM, 512 KB, or 256 twice
 *
 * The later ones have only the last quarter of the CIAs' place for them, no
 * slow memory, and what amiga_board.c has from D8_0000 on. A 3000's and a
 * 4000's fast memory ends at 0800_0000, where 24 bits do not reach.
 *
 * Nothing on this bus fails, except where a 3000's Gary has been told to: where
 * nothing answers a read is of all ones. The platform's RAM is one piece, chip
 * memory the front of it.
 */

#include "amiga.h"

#include "../m68k_ops.h"
#include "m68k/m68k_disasm.h"

#include "emu/emu_cpu.h"
#include "emu/emu_dev.h"

#include <string.h>

#define MB 0x100000u
#define KB 1024u

#define CHIP_SPACE 0x200000u
#define BOARD_SPACE 0x200000u
#define CIA_SPACE 0xA00000u
#define SLOW_BASE 0xC00000u
#define SLOW_MOST 0x180000u
#define CLOCK_BASE 0xDC0000u
#define CONFIG_BASE 0xE80000u
#define ROM 0xF80000u
#define ROM_256 0xFC0000u
#define SPACE 0x1000000u
#define NEAR_END 0x08000000u
#define RAM_AT 0x08000000u /* where the platform's is until boot shares it out */

#define E_CLOCK 5u /* colour clocks in a period of the CIAs' */

/* The picture: hires pixels of Denise's line, and lines. */
#define PICTURE_LEFT 218u
#define PICTURE_WIDE 720u

static amiga_t g_amiga;

amiga_t *amiga_machine(void)
{
    return &g_amiga;
}

uint64_t amiga_now(const amiga_t *a)
{
    const uint64_t by_cpu = a->cpu->cycles / a->cck;

    return (by_cpu > a->agnus.at) ? by_cpu : a->agnus.at;
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

void amiga_catch_up(amiga_t *a, uint64_t now)
{
    agnus_run(a, now);
    /* The bus may be there already, a processor's access having waited for it,
     * and something of these be due in the very slot. */
    amiga_audio_run(&a->audio, a->agnus.at);
    mos8520_run(&a->cia[0]);
    mos8520_run(&a->cia[1]);
    amiga_board_run(a);
}

static uint64_t sooner(uint64_t a, uint64_t b)
{
    return (a < b) ? a : b;
}

void amiga_plan(amiga_t *a)
{
    uint64_t next = sooner(agnus_next(a), amiga_board_next(a));

    if ((a->intena & 0xFu << AMIGA_INT_AUD0) != 0u) {
        next = sooner(next, amiga_audio_next(&a->audio));
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint64_t due = mos8520_next(&a->cia[i]);

        if (due != MOS8520_NEVER) {
            next = sooner(next, due * E_CLOCK);
        }
    }
    a->cpu->deadline = next * a->cck;
}

/* ------------------------------------------------------------------ */
/* The picture                                                         */
/* ------------------------------------------------------------------ */

static uint32_t first_shown(const amiga_t *a)
{
    return a->pal ? 28u : 22u;
}

static uint32_t rows_shown(const amiga_t *a)
{
    return a->pal ? 284u : 240u;
}

static void draw(amiga_t *a, uint32_t line)
{
    const uint32_t row = line - first_shown(a);
    uint32_t *out;

    if (!a->drawn || row >= rows_shown(a)) {
        return;
    }
    out = (uint32_t *)(void *)a->io.display->pixels + 2u * row * PICTURE_WIDE;
    if ((a->agnus.bplcon0 & 4u) != 0u) {
        /* the long frame's lines are the upper of each two */
        memcpy(out + (a->agnus.lof ? 0u : PICTURE_WIDE), &a->denise.out[PICTURE_LEFT],
               PICTURE_WIDE * 4u);
        return;
    }
    memcpy(out, &a->denise.out[PICTURE_LEFT], PICTURE_WIDE * 4u);
    memcpy(out + PICTURE_WIDE, out, PICTURE_WIDE * 4u);
}

static void present(amiga_t *a)
{
    emu_fb_t *const fb = a->io.display;
    const uint32_t each = (a->io.show_every != 0u) ? a->io.show_every : 1u;
    const uint32_t n = (uint32_t)(a->agnus.frames % each);

    if (a->shown) {
        emu_fb_frame_t f;

        memset(&f, 0, sizeof(f));
        f.pixels = fb->pixels;
        f.width = PICTURE_WIDE;
        f.height = 2u * rows_shown(a);
        f.stride = f.width * 4u;
        f.format = EMU_FB_FMT_XRGB8888;
        fb->frames++;
        fb->present(fb->ctx, &f);
    }
    a->shown = fb != NULL && fb->present != NULL && n == 0u &&
               fb->bytes >= PICTURE_WIDE * 2u * 284u * 4u;
    /* and the one before it, which has the other lines if they interlace */
    a->drawn = a->shown || (fb != NULL && fb->present != NULL && n + 1u == each &&
                            fb->bytes >= PICTURE_WIDE * 2u * 284u * 4u);
}

void amiga_line_over(amiga_t *a, uint32_t line)
{
    const uint64_t at = a->agnus.at;

    draw(a, line);
    amiga_disk_run(a, at);
    amiga_audio_run(&a->audio, at);
    amiga_input_run(a, at);
    amiga_serial_run(a, at);
    mos8520_tod(&a->cia[1]);
}

void amiga_frame_over(amiga_t *a)
{
    mos8520_tod(&a->cia[0]);
    present(a);
    amiga_audio_flush(&a->audio);
    amiga_input_poll(a);
    amiga_disk_poll(a);
    a->leave = true;
}

/* ------------------------------------------------------------------ */
/* The CIAs                                                            */
/* ------------------------------------------------------------------ */

static bool map(amiga_t *a);

static uint64_t cia_clock(void *ctx)
{
    const amiga_t *const a = ctx;

    return a->agnus.at / E_CLOCK;
}

static void cia_irq(void *ctx, bool on)
{
    (void)on;
    amiga_interrupts(ctx);
}

static void cia_a_port(void *ctx, uint32_t which, uint8_t pins)
{
    amiga_t *const a = ctx;

    if (which != 0u) {
        return; /* the parallel port, with nothing on it */
    }
    a->audio.filter = (pins & 2u) == 0u;
    if (a->overlay != ((pins & 1u) != 0u)) {
        a->overlay = (pins & 1u) != 0u;
        (void)map(a);
    }
}

static void cia_b_port(void *ctx, uint32_t which, uint8_t pins)
{
    if (which == 1u) {
        amiga_disk_port(ctx, pins);
    }
}

static void cia_a_sp(void *ctx, bool high)
{
    amiga_input_handshake(ctx, high);
}

/* A processor's cycle there keeps to the E clock, and takes ten periods of it
 * at the least where another takes four. */
static void wait_for_e(amiga_t *a)
{
    m68k_cpu_t *const c = a->cpu;
    const uint32_t e = E_CLOCK * a->cck;
    const uint64_t from = c->cycles + 4u;

    c->cycles += (from + 2u * e - 1u) / e * e - from - 4u;
}

static uint32_t cia_read(amiga_t *a, uint32_t addr, uint32_t size)
{
    const uint32_t reg = addr >> 8 & 15u;
    uint32_t v = 0xFFFFu;

    if ((addr & 0x1000u) == 0u && (size == 2u || (addr & 1u) != 0u)) {
        if (reg == MOS8520_PRA) {
            a->cia[0].pins[0] =
                (uint8_t)(3u | amiga_disk_says(a) | amiga_input_fire(a));
        }
        v = (v & 0xFF00u) | mos8520_read(&a->cia[0], reg);
    }
    if ((addr & 0x2000u) == 0u && (size == 2u || (addr & 1u) == 0u)) {
        v = (v & 0xFFu) | (uint32_t)mos8520_read(&a->cia[1], reg) << 8;
    }
    wait_for_e(a);
    return v;
}

static void cia_write(amiga_t *a, uint32_t addr, uint32_t size, uint32_t v)
{
    const uint32_t reg = addr >> 8 & 15u;

    if ((addr & 0x1000u) == 0u && (size == 2u || (addr & 1u) != 0u)) {
        mos8520_write(&a->cia[0], reg, (uint8_t)v);
    }
    if ((addr & 0x2000u) == 0u && (size == 2u || (addr & 1u) == 0u)) {
        mos8520_write(&a->cia[1], reg, (uint8_t)(v >> 8));
    }
    wait_for_e(a);
}

/* ------------------------------------------------------------------ */
/* Everything that is not memory                                       */
/* ------------------------------------------------------------------ */

/* The processor has the slot it wants, sooner or later. A 68000's instruction
 * has two of them in its own time for each access. A later one counts as if
 * it had what it wants beside it, and is done in less: it is where the bus is
 * then, and not behind, where the chips would wait for it. */
static void on_the_bus(amiga_t *a)
{
    m68k_cpu_t *const c = a->cpu;
    const uint32_t slots = agnus_wait(a);

    if (a->core != M68K_MODEL_68000) {
        const uint64_t there = a->agnus.at * a->cck;

        c->cycles = (c->cycles < there) ? there : c->cycles;
    } else if (slots > 2u) {
        c->cycles += (uint64_t)(slots - 2u) * a->cck;
    }
}

/* The memory board, before it is placed: a nibble in the upper half of each
 * even byte, all but the first two upside down. */
static uint32_t config_read(const amiga_t *a, uint32_t reg)
{
    static const uint16_t k_maker = 2011u; /* for boards that nobody sells */
    uint32_t size = 0u;
    uint32_t v;

    if (a->fast_at != 0u || a->fast_size == 0u) {
        return 0xFFu;
    }
    /* 1 is 64 KB, and each after it twice that; 8 MB is 0 */
    while (size < 7u && 0x8000u << size != a->fast_size) {
        size++;
    }
    size = (a->fast_size == 8u * MB) ? 0u : size;
    v = 0xE0u | size; /* Zorro II, and to be put in the list of free memory */
    switch (reg) {
    case 0x00u:
        return v & 0xF0u;
    case 0x02u:
        return v << 4 & 0xF0u;
    case 0x06u:
        v = 1u; /* the product */
        break;
    case 0x10u:
        v = (uint32_t)k_maker >> 12;
        break;
    case 0x12u:
        v = (uint32_t)k_maker >> 8;
        break;
    case 0x14u:
        v = (uint32_t)k_maker >> 4;
        break;
    case 0x16u:
        v = k_maker;
        break;
    case 0x40u:
    case 0x42u:
        return 0u;
    default:
        v = 0u;
        break;
    }
    return ~v << 4 & 0xF0u;
}

static void config_write(amiga_t *a, uint32_t reg, uint32_t v)
{
    if (a->fast_at != 0u || a->fast_size == 0u) {
        return;
    }
    if (reg == 0x4Au) {
        a->place = v >> 4 & 15u;
    } else if (reg == 0x48u) {
        const uint32_t at = (v & 0xF0u) << 16 | a->place << 16;

        if (at >= BOARD_SPACE && at + a->fast_size <= CIA_SPACE) {
            a->fast_at = at;
            (void)map(a);
        }
    } else if (reg == 0x4Cu) {
        a->fast_size = 0u; /* it is told to keep quiet */
    }
}

/* The board's own, in which amiga_board.c knows who is where. */
static bool board_at(uint32_t addr)
{
    return addr >> 19 == 0xD80000u >> 19 || addr >> 19 == 0xF00000u >> 19;
}

/* Is it the custom chips'? On an early board their registers are all there is
 * in the megabytes from C0_0000 that memory or the clock does not have. */
static bool chips_at(const amiga_t *a, uint32_t addr)
{
    switch (a->board.kind) {
    case AMIGA_GARY:
        return addr >= SLOW_BASE && addr < 0xE00000u && (addr & 0xFF0000u) != CLOCK_BASE;
    case AMIGA_GAYLE:
        return addr >> 16 == 0xDFu;
    default:
        return addr >> 14 == 0xDFC000u >> 14;
    }
}

static bool cias_at(const amiga_t *a, uint32_t addr)
{
    return (a->board.kind == AMIGA_GARY) ? addr >= CIA_SPACE && addr < SLOW_BASE
                                         : addr >> 16 == 0xBFu;
}

static bool config_at(uint32_t addr)
{
    return addr >> 16 == CONFIG_BASE >> 16;
}

static emu_fault_t hole_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    const struct amiga_hole *const h = ctx;
    amiga_t *const a = h->a;
    const uint32_t addr = h->base + off;
    uint32_t v = 0xFFFFu;

    if (chips_at(a, addr)) {
        amiga_catch_up(a, amiga_now(a));
        v = amiga_reg_read(a, addr & 0x1FEu);
        on_the_bus(a);
    } else if (cias_at(a, addr)) {
        amiga_catch_up(a, amiga_now(a));
        v = cia_read(a, addr, size);
        amiga_plan(a);
    } else if (config_at(addr)) {
        v = config_read(a, addr & 0xFEu) << 8 | 0xFFu;
    } else if (addr < CHIP_SPACE && !a->overlay) {
        v = amiga_get(a, addr); /* what there is, over and over */
    } else if (board_at(addr)) {
        bool there;

        amiga_catch_up(a, amiga_now(a));
        there = amiga_board_read(a, addr, size, out);
        amiga_plan(a);
        if (there) {
            return EMU_FAULT_NONE;
        }
        if (!amiga_board_nobody(a)) {
            return EMU_FAULT_LOAD;
        }
    } else if (!amiga_board_nobody(a)) {
        return EMU_FAULT_LOAD;
    }
    *out = (size == 2u) ? v : ((addr & 1u) != 0u) ? v & 0xFFu : v >> 8 & 0xFFu;
    return EMU_FAULT_NONE;
}

static emu_fault_t hole_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    const struct amiga_hole *const h = ctx;
    amiga_t *const a = h->a;
    const uint32_t addr = h->base + off;

    /* a byte is on both halves of the bus */
    v = (size == 2u) ? v & 0xFFFFu : (v & 0xFFu) * 0x101u;
    if (chips_at(a, addr)) {
        amiga_catch_up(a, amiga_now(a));
        on_the_bus(a);
        amiga_reg_write(a, addr & 0x1FEu, (uint16_t)v);
        amiga_plan(a);
    } else if (cias_at(a, addr)) {
        amiga_catch_up(a, amiga_now(a));
        cia_write(a, addr, size, v);
        amiga_plan(a);
    } else if (config_at(addr)) {
        config_write(a, addr & 0xFEu, v >> 8);
    } else if (addr < CHIP_SPACE && !a->overlay) {
        uint8_t *const p = a->chip + (addr & (a->mask | 1u));

        if (size == 2u) {
            p[0] = (uint8_t)(v >> 8);
            p[1] = (uint8_t)v;
        } else {
            p[0] = (uint8_t)v;
        }
        amiga_wrote(a, addr & a->mask);
    } else if (board_at(addr)) {
        bool there;

        amiga_catch_up(a, amiga_now(a));
        there = amiga_board_write(a, addr, size, v);
        amiga_plan(a);
        if (!there && !amiga_board_nobody(a)) {
            return EMU_FAULT_STORE;
        }
    } else if (!amiga_board_nobody(a)) {
        return EMU_FAULT_STORE;
    }
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_hole = {.read = hole_read, .write = hole_write};

void amiga_wrote(amiga_t *a, uint32_t addr)
{
#if EMU_HAVE_JIT
    if (m68k_code_at(a->cpu, addr, 2u)) {
        m68k_code_wrote(a->cpu, addr, 2u);
    }
#else
    (void)a;
    (void)addr;
#endif
}

static void blitted(void *ctx, uint32_t addr)
{
    amiga_wrote(ctx, addr);
}

/* ------------------------------------------------------------------ */
/* The map                                                             */
/* ------------------------------------------------------------------ */

/* A ROM is chosen by its address, and what is written to it is lost: nothing
 * that a 68000 would call an error (Xenon 2 does, with an AND). */
static emu_fault_t rom_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)v;
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_rom = {.write = rom_write};

static bool add_rom(amiga_t *a, const char *name, uint32_t base, uint32_t size)
{
    const emu_region_t r = {
        .base = base,
        .size = size,
        .host = (void *)(uintptr_t)a->rom,
        .ops = &k_rom,
        .name = name,
        .kind = EMU_MEM_ROM,
        .perm = EMU_PERM_RWX,
        .widths = EMU_WANY,
    };

    return emu_bus_add(a->bus, &r);
}

static bool remember(amiga_t *a, uint32_t base, bool ok)
{
    a->mapped[a->nmapped++] = base;
    return ok;
}

/* Up to `to`, where 0 is the end of 32 bits. */
static bool add_hole(amiga_t *a, uint32_t from, uint32_t to)
{
    struct amiga_hole *const h = &a->hole[a->nholes++];
    const emu_region_t r = {
        .base = from,
        .size = to - from,
        .ops = &k_hole,
        .ctx = h,
        .name = "amiga",
        .kind = EMU_MEM_MMIO,
        .perm = EMU_PERM_R | EMU_PERM_W,
        .widths = EMU_W8 | EMU_W16,
    };

    h->a = a;
    h->base = from;
    return remember(a, from, emu_bus_add(a->bus, &r));
}

/* From the bottom: memory, and holes between it. */
static bool map(amiga_t *a)
{
    const struct {
        const char *name;
        uint32_t base;
        uint32_t size;
        uint8_t *host; /* NULL: the ROM */
    } memory[] = {
        {"chip-ram", 0u, a->overlay ? 0u : a->chip_size, a->chip},
        {"rom-at-0", 0u, a->overlay ? a->rom_size : 0u, NULL},
        {"fast-ram", a->fast_at, (a->fast_at != 0u) ? a->fast_size : 0u, a->fast},
        {"slow-ram", SLOW_BASE, a->slow_size, a->slow},
        {"rom-low", ROM, (a->rom_size == 256u * KB) ? a->rom_size : 0u, NULL},
        {"rom", (a->rom_size == 256u * KB) ? ROM_256 : ROM, a->rom_size, NULL},
        {"near-ram", NEAR_END - a->near_size, a->near_size, a->near},
    };
    const bool wide = a->board.kind == AMIGA_FAT_GARY;
    uint32_t at = 0u;
    bool ok = true;

    while (a->nmapped != 0u) {
        (void)emu_bus_remove(a->bus, a->mapped[--a->nmapped]);
    }
    a->nholes = 0u;
    for (uint32_t i = 0u; i < sizeof(memory) / sizeof(memory[0]); i++) {
        const uint32_t base = memory[i].base;

        if (memory[i].size == 0u) {
            continue;
        }
        if (at < base) {
            ok = ok && add_hole(a, at, base);
        }
        ok = ok && remember(a, base,
                            (memory[i].host != NULL)
                                ? emu_bus_add_ram(a->bus, memory[i].name, base,
                                                  memory[i].host, memory[i].size)
                                : add_rom(a, memory[i].name, base, memory[i].size));
        at = base + memory[i].size;
    }
    return ok && ((!wide && at >= SPACE) || add_hole(a, at, wide ? 0u : SPACE));
}

/* ------------------------------------------------------------------ */
/* Putting it together                                                 */
/* ------------------------------------------------------------------ */

static void audio_irq(void *ctx, uint32_t voice)
{
    amiga_raise(ctx, AMIGA_INT_AUD0 + voice);
}

static bool audio_pending(void *ctx, uint32_t voice)
{
    const amiga_t *const a = ctx;

    return (a->intreq >> (AMIGA_INT_AUD0 + voice) & 1u) != 0u;
}

static void audio_out(void *ctx, const int16_t *pairs, uint32_t n)
{
    const amiga_t *const a = ctx;

    if (a->io.audio != NULL) {
        a->io.audio(a->io.audio_ctx, pairs, n);
    }
}

/* The pin RESET, by its instruction too. */
static void reset_chips(void *ctx)
{
    amiga_t *const a = ctx;

    agnus_reset(a);
    amiga_audio_reset(&a->audio, a->agnus.at);
    amiga_denise_reset(&a->denise);
    amiga_disk_reset(a);
    mos8520_reset(&a->cia[0]);
    mos8520_reset(&a->cia[1]);
    amiga_board_reset(a);
    amiga_regs_reset(a);
    a->fast_at = 0u;
    a->overlay = true;
    (void)map(a);
    amiga_plan(a);
}

static void instruction_reset(void *ctx)
{
    amiga_t *const a = ctx;

    amiga_catch_up(a, amiga_now(a));
    reset_chips(a);
}

static void power_on(amiga_t *a)
{
    a->agnus.at = a->cpu->cycles / a->cck;
    a->blit.chip = a->chip;
    a->blit.mask = a->mask;
    a->blit.wrote = blitted;
    a->blit.ctx = a;
    a->audio.irq = audio_irq;
    a->audio.pending = audio_pending;
    a->audio.out = audio_out;
    a->audio.ctx = a;
    a->audio.clock_hz = a->pal_made ? 3546895u : 3579545u;
    a->audio.out_hz = (a->io.audio != NULL) ? a->io.audio_hz : 0u;
    amiga_denise_init(&a->denise, a->chips);
    for (uint32_t i = 0u; i < 2u; i++) {
        mos8520_t *const c = &a->cia[i];

        c->clock = cia_clock;
        c->irq = cia_irq;
        c->port = (i == 0u) ? cia_a_port : cia_b_port;
        c->sp = (i == 0u) ? cia_a_sp : NULL;
        c->ctx = a;
        mos8520_init(c);
    }
    amiga_disk_start(a);
    amiga_input_start(a);
    amiga_board_start(a);
    reset_chips(a);
}

enum { NO_DISK = 0, IDE, SCSI };

static const struct {
    char name[9];
    uint8_t chips;
    uint8_t cck; /* the processor's periods in a colour clock */
    uint8_t core;
    uint8_t board;
    uint8_t clock;
    uint8_t disk;
    bool fpu;
    uint16_t chip; /* KB */
    uint16_t slow;
} k_model[] = {
    {"500", AMIGA_OCS, 2u, M68K_MODEL_68000, AMIGA_GARY, AMIGA_OKI, NO_DISK, false, 512u, 512u},
    {"500+", AMIGA_ECS, 2u, M68K_MODEL_68000, AMIGA_GARY, AMIGA_OKI, NO_DISK, false, 1024u, 0u},
    {"600", AMIGA_ECS, 2u, M68K_MODEL_68000, AMIGA_GAYLE, AMIGA_NO_CLOCK, IDE, false, 1024u, 0u},
    {"1000", AMIGA_OCS, 2u, M68K_MODEL_68000, AMIGA_GARY, AMIGA_NO_CLOCK, NO_DISK, false, 512u, 0u},
    {"2000", AMIGA_OCS, 2u, M68K_MODEL_68000, AMIGA_GARY, AMIGA_OKI, NO_DISK, false, 512u, 512u},
#if M68K_020
    /* 14 MHz, and 25 as near as a whole number of them comes */
    {"1200", AMIGA_AGA, 4u, M68K_MODEL_68EC020, AMIGA_GAYLE, AMIGA_NO_CLOCK, IDE, false, 2048u, 0u},
    {"3000", AMIGA_ECS, 7u, M68K_MODEL_68030, AMIGA_FAT_GARY, AMIGA_RICOH, SCSI, true, 2048u, 0u},
    {"4000", AMIGA_AGA, 7u, M68K_MODEL_68030, AMIGA_FAT_GARY, AMIGA_RICOH, IDE, false, 2048u, 0u},
    {"4000/040", AMIGA_AGA, 7u, M68K_MODEL_68040, AMIGA_FAT_GARY, AMIGA_RICOH, IDE, true, 2048u, 0u},
#endif
};

static uint32_t number(const char *s)
{
    uint32_t v = 0u;

    while (*s >= '0' && *s <= '9' && v < 100000u) {
        v = 10u * v + (uint32_t)(*s++ - '0');
    }
    return (*s == '\0') ? v : UINT32_MAX;
}

static const char *amiga_attach(const emu_machine_io_t *io)
{
    amiga_t *const a = &g_amiga;
    char v[16];
    uint32_t which = 0u;

    a->io = *io;
    if (emu_machine_option(io->options, "model", v, sizeof(v))) {
        while (which < sizeof(k_model) / sizeof(k_model[0]) &&
               strcmp(v, k_model[which].name) != 0) {
            which++;
        }
        if (which == sizeof(k_model) / sizeof(k_model[0])) {
#if M68K_020
            return "model is 500, 500+, 600, 1000, 1200, 2000, 3000, 4000 or 4000/040";
#else
            return "model is 500, 500+, 600, 1000 or 2000";
#endif
        }
    }
    a->model = k_model[which].name;
    a->chips = (amiga_chips_t)k_model[which].chips;
    a->cck = k_model[which].cck;
    a->core = k_model[which].core;
    a->fpu = k_model[which].fpu;
    a->board.kind = (amiga_gary_t)k_model[which].board;
    a->board.clock = (amiga_clock_t)k_model[which].clock;
    a->board.ide_here = k_model[which].disk == IDE;
    a->board.scsi_here = k_model[which].disk == SCSI;
    a->want_chip = k_model[which].chip * KB;
    a->want_slow = k_model[which].slow * KB;
    a->pal_made = !emu_machine_option(io->options, "ntsc", v, sizeof(v));
    a->input.stick_keys = emu_machine_option(io->options, "joystick", v, sizeof(v));
    a->drives = 1u;
    if (emu_machine_option(io->options, "drives", v, sizeof(v))) {
        a->drives = number(v);
        if (a->drives < 1u || a->drives > AMIGA_DRIVES) {
            return "drives is 1 or 2";
        }
    }
    if (emu_machine_option(io->options, "chip", v, sizeof(v))) {
        a->want_chip = number(v) * KB;
        if (a->want_chip != 256u * KB && a->want_chip != 512u * KB &&
            a->want_chip != MB && a->want_chip != 2u * MB) {
            return "chip is 256, 512, 1024 or 2048 KB";
        }
    }
    if (emu_machine_option(io->options, "slow", v, sizeof(v))) {
        a->want_slow = number(v) * KB;
        if (a->want_slow > SLOW_MOST || a->want_slow % (256u * KB) != 0u) {
            return "slow is up to 1536 KB, by 256";
        }
        if (a->want_slow != 0u && a->board.kind != AMIGA_GARY) {
            return "this Amiga has no slow memory";
        }
    }
    if (emu_machine_option(io->options, "chips", v, sizeof(v))) {
        if (a->board.kind != AMIGA_GARY || (strcmp(v, "ocs") != 0 && strcmp(v, "ecs") != 0)) {
            return "chips is ocs or ecs, of a 500, 500+, 1000 or 2000";
        }
        a->chips = (v[0] == 'e') ? AMIGA_ECS : AMIGA_OCS;
    }
    if (emu_machine_option(io->options, "clock", v, sizeof(v)) &&
        a->board.clock == AMIGA_NO_CLOCK) {
        a->board.clock = AMIGA_OKI; /* on a board that a shop sold */
    }
    if (emu_machine_option(io->options, "fpu", v, sizeof(v))) {
        if (a->core == M68K_MODEL_68000) {
            return "this Amiga has no place for a coprocessor";
        }
        a->fpu = true;
    }
    if (io->disk.data != NULL && !a->board.ide_here && !a->board.scsi_here) {
        return "this Amiga has no hard disk";
    }
    return NULL;
}

/* What the platform gives, shared out: chip memory first, then the slow or
 * Ramsey's, of which it can have so many megabytes, and the largest board that
 * the rest makes. */
static bool share(amiga_t *a, uint8_t *ram, uint32_t given)
{
    static const uint8_t k_near[] = {16u, 12u, 8u, 4u, 3u, 2u, 1u};
    uint32_t rest;

    if (given < a->want_chip) {
        return false;
    }
    a->chip = ram;
    a->chip_size = a->want_chip;
    a->mask = a->chip_size - 2u;
    rest = given - a->chip_size;
    a->slow_size = (rest < a->want_slow) ? rest & ~(256u * KB - 1u) : a->want_slow;
    a->slow = ram + a->chip_size;
    rest -= a->slow_size;
    a->near = a->slow + a->slow_size;
    a->near_size = 0u;
    for (uint32_t i = 0u; a->board.kind == AMIGA_FAT_GARY && a->near_size == 0u &&
                          i < sizeof(k_near); i++) {
        a->near_size = (k_near[i] * MB <= rest) ? k_near[i] * MB : 0u;
    }
    rest -= a->near_size;
    a->fast = a->near + a->near_size;
    a->fast_size = 0u;
    for (uint32_t size = 8u * MB; size >= 64u * KB; size /= 2u) {
        if (size <= rest) {
            a->fast_size = size;
            break;
        }
    }
    return true;
}

static bool amiga_add_devices(emu_cpu_t *cpu, emu_bus_t *bus, unsigned index)
{
    amiga_t *const a = &g_amiga;
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;

    (void)index;
    a->cpu = c;
    a->bus = bus;
    c->super_size = 0u;
    c->iack = NULL;
    c->reset_out = instruction_reset;
    c->reset_ctx = a;
    /* a 68000's memory cycle begins on an even slot */
    c->bus_round = (a->core == M68K_MODEL_68000) ? 3u : 0u;
    c->timed = true;
    /* nothing is mapped before boot: the ROM and the RAM have to be there */
    return true;
}

static void amiga_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    m68k_ops_init(cpu, bus, coreid);
#if M68K_020
    m68020_set_model((m68k_cpu_t *)(void *)cpu, (m68k_model_t)g_amiga.core,
                     (g_amiga.core == M68K_MODEL_68040) ? M68K_FPU_68040
                     : g_amiga.fpu                      ? M68K_FPU_68882
                                                        : M68K_FPU_NONE);
#endif
}

static bool amiga_select_backend(emu_cpu_t *cpu, bool want_jit)
{
#if M68K_020
    if (g_amiga.core != M68K_MODEL_68000) {
        return m68020_ops_select_backend(cpu, want_jit);
    }
#endif
    return m68k_ops_select_backend(cpu, want_jit);
}

static void amiga_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    m68k_cpu_reset((m68k_cpu_t *)(void *)cpu, reset_pc);
    m68k_ops_reset_backend(cpu);
}

static void amiga_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    amiga_t *const a = &g_amiga;
    const emu_machine_io_t io = a->io;
    const uint64_t host_now = a->host_now;
    emu_bus_t *const bus = a->bus;
    const emu_region_t *r;

    /* nothing is left of the one that was here before */
    memset(a, 0, sizeof(*a));
    (void)amiga_attach(&io); /* what it is, which was good the first time */
    a->cpu = c;
    a->bus = bus;
    a->host_now = host_now;
    r = emu_bus_find(bus, info->ram_base);
    if (r == NULL || r->kind != EMU_MEM_RAM || !share(a, r->host, r->size)) {
        c->halt_why = "an Amiga needs RAM for its chip memory: --ram";
        m68k_ops_halt(cpu);
        return;
    }
    (void)emu_bus_remove(a->bus, info->ram_base);
    r = emu_bus_find(a->bus, ROM);
    if (r == NULL || r->kind != EMU_MEM_ROM ||
        (r->size != 256u * KB && r->size != 512u * KB)) {
        c->halt_why = "an Amiga's ROM has 256 or 512 KB";
        m68k_ops_halt(cpu);
        return;
    }
    a->rom = r->host;
    a->rom_size = r->size;
    /* and whatever else the platform has put there is no part of an Amiga */
    while (emu_bus_region_count(a->bus) != 0u) {
        (void)emu_bus_remove(a->bus, a->bus->regions[0].base);
    }
    a->overlay = true;
    if (!map(a)) {
        c->halt_why = "the bus has no room for an Amiga";
        m68k_ops_halt(cpu);
        return;
    }
    power_on(a);
    (void)m68k_cpu_reset_vectors(c);
}

/* ------------------------------------------------------------------ */
/* Running it                                                          */
/* ------------------------------------------------------------------ */

static void amiga_set_time(emu_cpu_t *cpu, uint64_t now)
{
    (void)cpu;
    g_amiga.host_now = now;
}

/* Keep to the wall's clock, as an Atari does (st_machine.c). */
static void pace(amiga_t *a)
{
    const uint64_t clocks = a->agnus.at;
    const uint64_t hz = a->audio.clock_hz;
    const uint64_t mine = clocks / hz * 1000000u + clocks % hz * 1000000u / hz;

    if (a->io.sleep_us == NULL || a->host_now == 0u) {
        return;
    }
    if (!a->host_known || a->host_now - a->host_epoch > mine + 200000u) {
        a->host_known = true;
        a->host_epoch = a->host_now - mine;
        return;
    }
    if (mine > a->host_now - a->host_epoch) {
        a->io.sleep_us((uint32_t)(mine - (a->host_now - a->host_epoch)));
    }
}

static emu_run_reason_t go(emu_cpu_t *cpu, uint32_t budget, uint32_t *did, bool step)
{
#if M68K_020
    if (g_amiga.core != M68K_MODEL_68000) {
        return m68020_run_until((m68k_cpu_t *)(void *)cpu, budget, did);
    }
#endif
#if EMU_HAVE_JIT
    if (!step && m68k_backend != &m68k_backend_interp) {
        return m68k_backend->run(cpu, budget, did);
    }
#endif
    (void)step;
    return m68k_run_until((m68k_cpu_t *)(void *)cpu, budget, did);
}

static emu_run_reason_t run_by(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired,
                               bool step)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    amiga_t *const a = &g_amiga;
    emu_run_reason_t reason = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    a->leave = false;
    while (done < budget && !a->leave) {
        uint32_t did = 0u;

        reason = go(cpu, budget - done, &did, step);
        done += did;
        if (reason == EMU_RUN_HALTED) {
            break;
        }
        if (reason == EMU_RUN_WFI && c->state == EMU_STATE_WFI &&
            c->cycles < c->deadline) {
            if ((c->sr_sys & M68K_SR_I) == M68K_SR_I) {
                break; /* nothing here interrupts at level 7 */
            }
            c->cycles = c->deadline;
        }
        reason = EMU_RUN_BUDGET;
        if (c->cycles >= c->deadline) {
            amiga_catch_up(a, amiga_now(a));
            /* what it waited for the bus is over on a memory cycle */
            c->cycles = (c->cycles + c->bus_round) & ~(uint64_t)c->bus_round;
            amiga_plan(a);
        }
    }
    if (a->reset_asked) {
        a->reset_asked = false;
        c->state = EMU_STATE_RUNNING;
        a->overlay = true;
        (void)map(a);
        (void)m68k_cpu_reset_vectors(c);
        reset_chips(a);
        amiga_input_start(a);
    }
    if (a->leave) {
        pace(a);
    }
    if (retired != NULL) {
        *retired = done;
    }
    return reason;
}

static emu_run_reason_t amiga_run(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired)
{
    return run_by(cpu, budget, retired, false);
}

static emu_run_reason_t amiga_step(emu_cpu_t *cpu)
{
    return run_by(cpu, 1u, NULL, true);
}

static void amiga_report(emu_print_fn out, void *ctx)
{
    const amiga_t *const a = &g_amiga;

    m68k_ops_report(out, ctx);
    if (a->cpu == NULL || a->chip == NULL) {
        return;
    }
    out(ctx, "-- amiga ");
    out(ctx, a->model);
    out(ctx, " --\n  chip ram ");
    m68k_out_dec(out, ctx, a->chip_size / KB);
    out(ctx, " KB, slow ");
    m68k_out_dec(out, ctx, a->slow_size / KB);
    out(ctx, ", fast ");
    m68k_out_dec(out, ctx, (a->near_size + a->fast_size) / KB);
    out(ctx, "\n  frames ");
    m68k_out_dec(out, ctx, a->agnus.frames);
    out(ctx, ", accesses to nothing ");
    m68k_out_dec(out, ctx, a->strange);
    out(ctx, "\n  words from the disks ");
    m68k_out_dec(out, ctx, a->disk.reads);
    out(ctx, ", to them ");
    m68k_out_dec(out, ctx, a->disk.writes);
    out(ctx, ", sectors lost ");
    m68k_out_dec(out, ctx, a->disk.lost);
    out(ctx, "\n  words blitted ");
    m68k_out_dec(out, ctx, a->blit.words);
    out(ctx, "\n");
}

#if M68K_ENABLE_DISASM
static size_t amiga_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn,
                           unsigned len)
{
#if M68K_020
    if (g_amiga.core != M68K_MODEL_68000) {
        return (g_amiga.core == M68K_MODEL_68040)   ? m68040_disasm(buf, buflen, pc, insn, len)
               : (g_amiga.core == M68K_MODEL_68030) ? m68030_disasm(buf, buflen, pc, insn, len)
                                                    : m68020_disasm(buf, buflen, pc, insn, len);
    }
#endif
    return m68k_disasm(buf, buflen, pc, insn, len);
}
#endif

static const emu_guest_map_t k_amiga_map = {
    .rom_base = ROM,
    .ram_base = RAM_AT,
    .ram_max = 32u * MB,
};

const emu_cpu_ops_t amiga_frontend = {
    .name = "amiga",
    .desc = "Commodore Amiga",
    .nregs = M68K_NREGS,
    .ncores = 1u,
    .elf_machine = M68K_EM_68K,

    .instance = m68k_ops_instance,
    .init = amiga_init,
    .reset = amiga_reset,
    .boot = amiga_boot,
    .run = amiga_run,
    .step = amiga_step,
    .halt = m68k_ops_halt,
    .status = m68k_ops_status,
    .select_backend = amiga_select_backend,
    .guest_map = &k_amiga_map,
    .attach = amiga_attach,
    .add_core_devices = amiga_add_devices,
    .set_time = amiga_set_time,
    .invalidate = m68k_ops_invalidate,
    .report = amiga_report,
    .dump = m68k_ops_dump,
#if M68K_ENABLE_DISASM
    .disasm = amiga_disasm,
#endif

    .reg_name = m68k_ops_reg_name,
    .reg_read = m68k_ops_reg_read,
    .reg_write = m68k_ops_reg_write,
    .gdb_target = m68k_gdb_target,
#if EMU_ENABLE_TRACE
    .set_trace = m68k_ops_set_trace,
#endif
};
