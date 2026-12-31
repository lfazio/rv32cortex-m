/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_machine.c - the Atari ST as a frontend: its memory map, its I/O page,
 * its clock, and an emu_cpu_ops_t of its own. The processor's half of that
 * is m68k_frontend.c's (m68k_ops.h).
 *
 *   00_0000  the ROM's first eight bytes: the reset vectors
 *   00_0008  RAM, the first 2 KB for the supervisor alone
 *   FA_0000  the cartridge port, empty: ones
 *   E0_0000  the ROM, of 256 KB; or FC_0000, of 192: where its own reset
 *            pc says it was built for
 *   FF_8000  the chips
 *
 * RAM is the platform's, down to a size the machine was sold with. An
 * address below 4 MB with no RAM reads as ones and takes writes; anywhere
 * else with nothing on it is a bus error, as is a write to ROM.
 */

#include "st.h"

#include "../m68k_ops.h"

#include "emu/emu_memmap.h"

#include "m68k/m68k_decode.h"
#include "m68k/m68k_disasm.h"

#include <string.h>

#define PROTECTED 0x800u /* what user mode may not touch */
#define RAM_SPACE 0x400000u
#define ROM_256 0xE00000u
#define ROM_192 0xFC0000u
#define CARTRIDGE 0xFA0000u
#define CARTRIDGE_SIZE 0x20000u
#define IO_PAGE 0xFF8000u

enum { LEVEL_HBL = 2, LEVEL_VBL = 4, LEVEL_MFP = 6 };

static st_t g_st;

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

/* A chip's time as the processor counts it: the first of its periods. */
uint64_t st_cpu_time(const st_t *s, uint64_t when)
{
    return (when == ST_NEVER) ? ST_NEVER : when << s->fast;
}

void st_at(st_t *s, uint32_t event, uint64_t when)
{
    const uint64_t at = st_cpu_time(s, when);

    s->at[event] = when;
    s->others_known = s->others_known && event == ST_EV_VIDEO;
    if (at < s->cpu->deadline) {
        s->cpu->deadline = at;
    }
}

static void happen(st_t *s, uint32_t event, uint64_t when)
{
    switch (event) {
    case ST_EV_MFP:
        mc68901_run(&s->mfp);
        s->mfp.moved(s);
        break;
    case ST_EV_KBD:
    case ST_EV_MIDI:
        st_acia_event(s, event - ST_EV_KBD, when);
        break;
    case ST_EV_IKBD:
        st_ikbd_event(s, when);
        break;
    case ST_EV_FDC:
        st_fdc_event(s, when);
        break;
    case ST_EV_BLIT:
        st_blit_event(s);
        break;
    case ST_EV_SOUND:
        st_sound_event(s);
        break;
    case ST_EV_BOARD:
        s->board->event(s, when);
        break;
    default:
        break;
    }
}

static void video_wait(st_t *s);

void st_events(st_t *s)
{
    uint64_t other = ST_NEVER;
    uint32_t event = 0u;

    /* Three in four are the video's, which seldom moves another: the
     * soonest of those is looked for again only when one has moved. */
    s->others_known = false;
    for (;;) {
        const uint64_t now = st_now(s); /* which the blitter moves */

        if (!s->others_known) {
            other = ST_NEVER;
            for (uint32_t i = ST_EV_VIDEO + 1u; i < ST_EV_COUNT; i++) {
                if (s->at[i] < other) {
                    other = s->at[i];
                    event = i;
                }
            }
            s->others_known = true;
        }
        if (s->at[ST_EV_VIDEO] <= other) { /* and first, at one time */
            if (s->at[ST_EV_VIDEO] > now) {
                break;
            }
            if (s->board != NULL) {
                s->board->video_run(s, (other < now) ? other : now);
            } else {
                st_video_run(s, (other < now) ? other : now);
            }
        } else {
            /* A long blit that keeps the bus stops for the platform where
             * a program would: at a frame's end. It is due then, still. */
            if (other > now || (event == ST_EV_BLIT && s->leave)) {
                break;
            }
            s->at[event] = ST_NEVER;
            s->others_known = false;
            s->happening = other;
            happen(s, event, other);
        }
    }

    s->cpu->deadline = st_cpu_time(s, other);
    video_wait(s);
}

/* The video's part in the deadline, after something it depends on moved. */
static void video_wait(st_t *s)
{
    m68k_cpu_t *const c = s->cpu;
    const uint64_t due =
        st_cpu_time(s, (s->board != NULL) ? s->board->video_due(s) : st_video_due(s));

    if (due < c->deadline) {
        c->deadline = due;
    }
    c->held_level = LEVEL_HBL;
    c->held_until = st_cpu_time(s, s->at[ST_EV_VIDEO]);
}

/*
 * The processor's nth read, or write, of the video's registers in this
 * instruction, and where that is by its operation word; a machine round
 * this core starts each bus cycle on a fourth period. One that has no
 * access is not who is asking: a debugger is.
 */
uint64_t st_bus_time(st_t *s, bool write)
{
    m68k_cpu_t *const c = s->cpu;
    m68k_insn_t d;
    uint16_t w;
    uint32_t nth;

    if (s->blit_at != 0u) {
        return s->blit_at;
    }
    if (s->asked_at != c->cycles) {
        s->asked_at = c->cycles;
        s->asked[0] = s->asked[1] = 0u;
    }
    nth = s->asked[write ? 1 : 0]++;
    if (emu_bus_fetch16_be(c->bus, c->pc & M68K_ADDR_MASK, &w) !=
        EMU_FAULT_NONE) {
        return c->cycles;
    }
    m68k_decode(w, &d);
    if (d.op == (uint8_t)M68K_OP_BRA || d.op == (uint8_t)M68K_OP_BCC ||
        d.op == (uint8_t)M68K_OP_STOP) {
        return c->cycles;
    }
    return (c->cycles + m68k_access_time(&d, write, nth) + c->bus_round) &
           ~(uint64_t)c->bus_round;
}

/* Before anything is asked of the machine. */
static void catch_up(st_t *s)
{
    if (s->at[ST_EV_VIDEO] <= st_now(s)) {
        st_events(s);
    }
}

/* ------------------------------------------------------------------ */
/* The MFP                                                             */
/* ------------------------------------------------------------------ */

static uint64_t mfp_clock(void *ctx)
{
    return st_mfp_clock(ctx);
}

static void mfp_irq(void *ctx, bool on)
{
    st_t *const s = ctx;

    if (s->board != NULL) {
        s->board->mfp_irq(s, on);
        return;
    }
    m68k_set_line(s->cpu, LEVEL_MFP, on);
}

uint64_t st_mfp_when(uint64_t next)
{
    uint64_t when;

    if (next == MC68901_NEVER) {
        return ST_NEVER;
    }
    when = st_scale(next, ST_HZ, ST_MFP_HZ);
    while (st_scale(when, ST_MFP_HZ, ST_HZ) < next) {
        when++;
    }
    return when;
}

static void mfp_moved(void *ctx)
{
    st_t *const s = ctx;

    st_at(s, ST_EV_MFP, st_mfp_when(mc68901_next(&s->mfp)));
    video_wait(s); /* timer B may count its lines */
}

static void mfp_tx(void *ctx, uint8_t byte)
{
    const st_t *const s = ctx;

    if (s->io.serial_tx != NULL) {
        s->io.serial_tx(s->io.serial_ctx, byte);
    }
}

void st_line(st_t *s, uint32_t line, bool high)
{
    mc68901_set_input(&s->mfp, line, high);
}

/* What arrived on the serial port, as often as it is asked. */
static void serial_poll(st_t *s)
{
    const st_board_t *const b = s->board;
    int c;

    if (s->io.serial_rx == NULL ||
        !((b != NULL) ? b->serial_ready(s) : mc68901_rx_ready(&s->mfp))) {
        return;
    }
    c = s->io.serial_rx(s->io.serial_ctx);
    if (c >= 0) {
        if (b != NULL) {
            b->serial_rx(s, (uint8_t)c);
        } else {
            mc68901_rx(&s->mfp, (uint8_t)c);
        }
    }
}

/*
 * An acknowledge that nobody answers with a vector is a 6800's bus cycle
 * (UM, 3.7 and figure 10-6): it ends with the E clock, a tenth of the
 * processor's, and takes ten periods to eighteen where another takes four.
 * So a line's interrupt comes 0, 4 or 8 cycles late, over and over in five
 * lines, which programs that want to be steady measure and make up for.
 */
static void wait_for_e(m68k_cpu_t *c)
{
    const uint64_t from = c->cycles + 10u; /* into the exception */

    c->cycles += (from + 19u) / 10u * 10u - from - 4u;
}

/* The acknowledge cycle. The two video interrupts are latches that it
 * clears; only the MFP has vectors of its own. */
static uint32_t iack(void *ctx, uint32_t level)
{
    st_t *const s = ctx;

    catch_up(s);
    if (s->board != NULL) {
        return s->board->iack(s, level);
    }
    if (level == LEVEL_MFP) {
        return mc68901_iack(&s->mfp);
    }
    m68k_set_line(s->cpu, level, false);
    wait_for_e(s->cpu);
    return M68K_VEC_AUTO + level;
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/* Of one byte or two; or of four, on a bus of 32 bits. */
static uint32_t load(const uint8_t *p, uint32_t size)
{
    uint32_t v = 0u;

    while (size-- != 0u) {
        v = (v << 8) | *p++;
    }
    return v;
}

static void store(uint8_t *p, uint32_t size, uint32_t v)
{
    while (size-- != 0u) {
        *p++ = (uint8_t)(v >> (8u * size));
    }
}

static uint32_t ones(uint32_t size)
{
    return UINT32_MAX >> (32u - 8u * size);
}

static bool supervisor(const st_t *s)
{
#if M68K_020
    if (s->cpu->ext.model != M68K_MODEL_68000) {
        return (s->cpu->ext.bus_fc & 4u) != 0u;
    }
#endif
    return (s->cpu->sr_sys & M68K_SR_S) != 0u;
}

/* From 8 to 2 KB: RAM that asks who is there. */
static emu_fault_t low_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    const st_t *const s = ctx;

    if (!supervisor(s)) {
        return EMU_FAULT_LOAD;
    }
    *out = load(s->ram + 8u + off, size);
    return EMU_FAULT_NONE;
}

static emu_fault_t low_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    const st_t *const s = ctx;

    if (!supervisor(s)) {
        return EMU_FAULT_STORE;
    }
    store(s->ram + 8u + off, size, v);
    return EMU_FAULT_NONE;
}

/* Where RAM might have been, and the cartridge port. */
static emu_fault_t void_read(void *ctx, uint32_t off, uint32_t size,
                             uint32_t *out)
{
    (void)ctx;
    (void)off;
    *out = ones(size);
    return EMU_FAULT_NONE;
}

static emu_fault_t void_write(void *ctx, uint32_t off, uint32_t size,
                              uint32_t v)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)v;
    return EMU_FAULT_NONE;
}

static emu_fault_t cartridge_write(void *ctx, uint32_t off, uint32_t size,
                                   uint32_t v)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)v;
    return EMU_FAULT_STORE;
}

/*
 * RAM through a memory controller that has been told of other chips than
 * it has, which is how a program finds out what it has: Atari's own test
 * says two banks of 2 MB and looks for where a pattern comes back.
 *
 * A bank of 128 KB, 512 KB or 2 MB is chips with 8, 9 or 10 address pins,
 * used twice: the low half of a word's address, then the high. Told of
 * more pins than there are, it puts out bits no pin takes, and addresses
 * that differ in them alone are one place.
 *
 * An STE's controller gives each pin the same two bits whatever it was told,
 * so a bank comes back at every multiple of its size. TOS 2.06 looks for
 * that where it finds an STE, and older ones, which do not know of it, find
 * 4 MB on any.
 */
static uint8_t *aliased(const st_t *s, uint32_t addr)
{
    const uint32_t told[2] = {(s->memory >> 2) & 3u, s->memory & 3u};
    const uint32_t bank = (addr < (0x20000u << (2u * told[0]))) ? 0u : 1u;
    const uint32_t in = addr - ((bank == 0u) ? 0u : 0x20000u << (2u * told[0]));
    const uint32_t pins = 7u + s->bank[bank];
    const uint32_t said = 8u + told[bank];
    uint32_t lo;
    uint32_t hi;
    uint32_t at;

    if (s->bank[bank] == 0u || told[bank] == 3u ||
        in >= (0x20000u << (2u * told[bank]))) {
        return NULL;
    }
    lo = (in >> 1) & ((1u << said) - 1u) & ((1u << pins) - 1u);
    hi = (in >> (1u + said)) & ((1u << said) - 1u) & ((1u << pins) - 1u);
    at = s->ste ? in & ((1u << (2u * pins + 1u)) - 1u)
                : (((hi << pins) | lo) << 1) | (in & 1u);
    if (bank == 1u) {
        at += 0x20000u << (2u * (s->bank[0] - 1u));
    }
    return s->ram + at;
}

static emu_fault_t aliased_read(void *ctx, uint32_t off, uint32_t size,
                                uint32_t *out)
{
    const st_t *const s = ctx;
    const uint8_t *p;

    if (off + 8u < PROTECTED && !supervisor(s)) {
        return EMU_FAULT_LOAD;
    }
    p = aliased(s, off + 8u);
    *out = (p != NULL) ? load(p, size) : ones(size);
    return EMU_FAULT_NONE;
}

static emu_fault_t aliased_write(void *ctx, uint32_t off, uint32_t size,
                                 uint32_t v)
{
    const st_t *const s = ctx;
    uint8_t *p;

    if (off + 8u < PROTECTED && !supervisor(s)) {
        return EMU_FAULT_STORE;
    }
    p = aliased(s, off + 8u);
    if (p != NULL) {
        store(p, size, v);
    }
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_low = {.read = low_read, .write = low_write};
static const emu_dev_ops_t k_void = {.read = void_read, .write = void_write};
static const emu_dev_ops_t k_cartridge = {.read = void_read,
                                          .write = cartridge_write};
static const emu_dev_ops_t k_aliased = {.read = aliased_read,
                                        .write = aliased_write};

/* A device a program may run in. */
static bool add_space(st_t *s, const char *name, uint32_t base, uint32_t size,
                      const emu_dev_ops_t *ops)
{
    const emu_region_t r = {
        .base = base,
        .size = size,
        .ops = ops,
        .ctx = s,
        .name = name,
        .kind = EMU_MEM_MMIO,
        .perm = EMU_PERM_RWX,
        .widths = EMU_WANY,
    };

    return emu_bus_add(s->bus, &r);
}

/* All of it where it is, and then nothing up to `space`. */
bool st_map_ram(st_t *s, uint32_t image, uint32_t space)
{
    if (image == 0u) { /* where the system's variables are read from */
        s->cpu->super_host = s->ram + 8u;
        s->cpu->super_base = 8u;
        s->cpu->super_size = PROTECTED - 8u;
    }
    return add_space(s, "ram-low", image + 8u, PROTECTED - 8u, &k_low) &&
           emu_bus_add_ram(s->bus, "ram", image + PROTECTED, s->ram + PROTECTED,
                           s->ram_size - PROTECTED) &&
           (s->ram_size >= space ||
            add_space(s, "ram-none", image + s->ram_size, space - s->ram_size,
                      &k_void));
}

bool st_add_cartridge(st_t *s, uint32_t image)
{
    return add_space(s, "cartridge", image + CARTRIDGE, CARTRIDGE_SIZE, &k_cartridge);
}

/* RAM as the memory register has it. */
static bool map_ram(st_t *s)
{
    const uint8_t fitted =
        (uint8_t)(((s->bank[0] - 1u) << 2) |
                  ((s->bank[1] != 0u) ? s->bank[1] - 1u : 0u));

    /* An empty second bank can be said to be anything. */
    s->aliased = (s->bank[1] != 0u) ? s->memory != fitted
                                    : (s->memory & 0x0Cu) != (fitted & 0x0Cu);
    (void)emu_bus_remove(s->bus, 8u);
    (void)emu_bus_remove(s->bus, PROTECTED);
    (void)emu_bus_remove(s->bus, s->ram_size);
    if (s->aliased) {
        s->cpu->super_size = 0u;
        return add_space(s, "ram-aliased", 8u, RAM_SPACE - 8u, &k_aliased);
    }
    return st_map_ram(s, 0u, RAM_SPACE);
}

/* The most a machine had that fits in `given`, as its two banks. */
static bool fit_ram(st_t *s, uint32_t given)
{
    static const uint8_t k_banks[][2] = {{3u, 3u}, {3u, 2u}, {3u, 0u}, {2u, 2u},
                                         {2u, 0u}, {1u, 1u}, {1u, 0u}};

    for (uint32_t i = 0u; i < sizeof(k_banks) / sizeof(k_banks[0]); i++) {
        uint32_t size = 0u;

        for (uint32_t b = 0u; b < 2u; b++) {
            size += (k_banks[i][b] != 0u)
                        ? 0x20000u << (2u * (k_banks[i][b] - 1u))
                        : 0u;
        }
        if (size <= given) {
            s->bank[0] = k_banks[i][0];
            s->bank[1] = k_banks[i][1];
            s->ram_size = size;
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* The I/O page                                                        */
/* ------------------------------------------------------------------ */

/* The coprocessor's registers in the MFP's page, and its clock: 16 MHz, as
 * on Atari's card for the Mega ST and in the Mega STE. */
#define FPU_AT 0x40u

static uint64_t fpu_now(const st_t *s)
{
    return 2u * st_now(s);
}

static bool io_read_at(st_t *s, uint32_t off, uint32_t size, uint32_t *out)
{
    const uint32_t reg = off & 0xFFu;

    if (s->board != NULL) {
        const st_answer_t a = s->board->read(s, off, size, out);

        if (a != ST_NOT_MINE) {
            return a == ST_ANSWERED;
        }
    }
    switch (off >> 8) {
    case 0x00u:
        if (reg >= 2u) {
            return false;
        }
        *out = (size == 2u)  ? 0xFF00u | s->memory
               : (reg == 1u) ? s->memory
                             : 0xFFu;
        return true;
    case 0x02u:
        return st_video_read(s, reg, size, out);
    case 0x06u:
        return st_fdc_read(s, reg, size, out);
    case 0x08u:
        *out = ((reg & 1u) == 0u) ? st_psg_read(s, reg) : 0xFFu;
        break;
    case 0x09u:
        return st_sound_read(s, reg, size, out);
    case 0x0Au:
        return st_blit_read(s, reg, size, out);
    case 0x12u:
        return st_pads_read(s, reg, size, out);
    case 0x7Au:
        if (reg >= FPU_AT && reg < FPU_AT + 0x20u && s->fpu) {
            *out = m68k_fpcir_read(&s->fpcir, reg - FPU_AT, size, fpu_now(s));
            return true;
        }
        if (reg >= 0x40u || (size == 1u && (reg & 1u) == 0u)) {
            return false; /* the MFP is not there on an even address */
        }
        *out = (reg < 2u * MC68901_NREGS) ? mc68901_read(&s->mfp, reg >> 1)
                                          : 0xFFu;
        if (size == 2u) {
            *out |= 0xFF00u;
        }
        return true;
    case 0x7Cu:
    case 0x7Du:
        *out = (off < 0x7C20u) ? st_acia_read(s, reg) : 0xFFu;
        break;
    default:
        return false;
    }
    /* chips on the high half of the bus */
    if (size == 2u) {
        *out = (*out << 8) | 0xFFu;
    }
    return true;
}

static bool io_write_at(st_t *s, uint32_t off, uint32_t size, uint32_t v)
{
    const uint32_t reg = off & 0xFFu;
    const uint8_t high = (uint8_t)((size == 2u) ? v >> 8 : v);

    if (s->board != NULL) {
        const st_answer_t a = s->board->write(s, off, size, v);

        if (a != ST_NOT_MINE) {
            return a == ST_ANSWERED;
        }
    }
    switch (off >> 8) {
    case 0x00u:
        if (reg >= 2u) {
            return false;
        }
        if (size == 2u || reg == 1u) {
            s->memory = v & 15u;
            return map_ram(s);
        }
        return true;
    case 0x02u:
        return st_video_write(s, reg, size, v);
    case 0x06u:
        return st_fdc_write(s, reg, size, v);
    case 0x08u:
        if ((reg & 1u) == 0u) {
            st_psg_write(s, reg, high);
        }
        return true;
    case 0x09u:
        return st_sound_write(s, reg, size, v);
    case 0x0Au:
        return st_blit_write(s, reg, size, v);
    case 0x12u:
        return st_pads_write(s, reg, size, v);
    case 0x7Au:
        if (reg >= FPU_AT && reg < FPU_AT + 0x20u && s->fpu) {
            m68k_fpcir_write(&s->fpcir, reg - FPU_AT, size, v, fpu_now(s));
            return true;
        }
        if (reg >= 0x40u || (size == 1u && (reg & 1u) == 0u)) {
            return false;
        }
        if (reg < 2u * MC68901_NREGS) {
            mc68901_write(&s->mfp, reg >> 1, (uint8_t)v);
        }
        return true;
    case 0x7Cu:
    case 0x7Du:
        if (off < 0x7C20u) {
            st_acia_write(s, reg, high);
        }
        return true;
    default:
        return false;
    }
}

static emu_fault_t io_read(void *ctx, uint32_t off, uint32_t size,
                           uint32_t *out)
{
    st_t *const s = ctx;

    catch_up(s);
    if (!supervisor(s) || !io_read_at(s, off, size, out)) {
        s->bus_errors++;
        return EMU_FAULT_LOAD;
    }
    return EMU_FAULT_NONE;
}

static emu_fault_t io_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    st_t *const s = ctx;

    catch_up(s);
    if (!supervisor(s) || !io_write_at(s, off, size, v)) {
        s->bus_errors++;
        return EMU_FAULT_STORE;
    }
    video_wait(s);
    return EMU_FAULT_NONE;
}

/* ------------------------------------------------------------------ */
/* A bus cycle that is not the processor's                             */
/* ------------------------------------------------------------------ */

/* RAM at `addr`, or NULL; the first eight bytes are the ROM's. */
static uint8_t *ram_at(const st_t *s, uint32_t addr)
{
    if (s->aliased) {
        return aliased(s, addr);
    }
    return (addr < s->ram_size) ? s->ram + addr : NULL;
}

uint32_t st_dma_read(st_t *s, uint32_t addr)
{
    const uint8_t *p = NULL;
    uint32_t v;

    if (addr >= 8u && addr < s->space) {
        p = ram_at(s, addr);
    } else if (addr >= IO_PAGE) {
        return io_read_at(s, addr - IO_PAGE, 2u, &v) ? v : 0xFFFFu;
    } else {
        const emu_region_t *const r = emu_bus_find(s->bus, addr);

        if (r != NULL && r->host != NULL && r->size - (addr - r->base) >= 2u) {
            p = (const uint8_t *)r->host + (addr - r->base);
        }
    }
    return (p != NULL) ? load(p, 2u) : 0xFFFFu;
}

void st_dma_write(st_t *s, uint32_t addr, uint32_t v)
{
    if (addr >= 8u && addr < s->space) {
        uint8_t *const p = ram_at(s, addr);

        if (p != NULL) {
            m68k_dma_writes(s->cpu, addr, 2u, st_cpu_time(s, s->blit_at));
            store(p, 2u, v);
#if EMU_HAVE_JIT
            m68k_code_wrote(s->cpu, addr, 2u);
#endif
        }
    } else if (addr >= IO_PAGE) {
        (void)io_write_at(s, addr - IO_PAGE, 2u, v);
    }
}

static const emu_dev_ops_t k_io = {.read = io_read, .write = io_write};

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

/* The RESET line: the instruction's, and the button's. */
static void reset_devices(void *ctx)
{
    st_t *const s = ctx;

    catch_up(s);
    mc68901_reset(&s->mfp);
    mfp_moved(s);
    if (s->board == NULL) {
        st_video_reset(s);
    }
    st_psg_reset(s);
    st_fdc_reset(s);
    st_blit_reset(s);
    st_sound_reset(s);
    st_pads_reset(s);
    m68k_fpcir_reset(&s->fpcir);
    if (s->board != NULL) {
        s->board->reset(s);
    }
}

void st_power_on(st_t *s)
{
    for (uint32_t i = 0u; i < ST_EV_COUNT; i++) {
        s->at[i] = ST_NEVER;
    }
    s->cpu->deadline = ST_NEVER;
    s->leave = false;
    s->host_known = false;
    s->bus_errors = 0u;
    s->drive_asks = false;
    s->fpcir.commands = 0u;

    mc68901_init(&s->mfp);
    s->mfp.clock = mfp_clock;
    s->mfp.irq = mfp_irq;
    s->mfp.moved = mfp_moved;
    s->mfp.tx = mfp_tx;
    s->mfp.ctx = s;
    if (s->board != NULL) {
        s->board->power_on(s);
    } else {
        st_video_init(s);
    }
    st_ikbd_init(s);
    st_fdc_init(s);
    s->sound.set_up = false;
    memset(s->pads.held, 0, sizeof(s->pads.held));
    reset_devices(s);

    /* Clear to send and carrier present; no printer, no ring; and the
     * monitor that was asked for. */
    st_line(s, ST_LINE_CTS, false);
    st_line(s, ST_LINE_DCD, false);
    st_line(s, ST_LINE_MONO, !s->mono);
}

st_t *st_machine(void)
{
    return &g_st;
}

const char *st_common_options(st_t *s)
{
    char v[16];

    s->mono = false;
    if (emu_machine_option(s->io.options, "monitor", v, sizeof(v))) {
        if (strcmp(v, "mono") == 0) {
            s->mono = true;
        } else if (strcmp(v, "colour") != 0 && strcmp(v, "color") != 0) {
            return "monitor is colour or mono";
        }
    }
    st_other_options(s);
    return NULL;
}

void st_other_options(st_t *s)
{
    char v[16];

    s->ikbd.joy_keys = emu_machine_option(s->io.options, "joystick", v, sizeof(v));
    s->borders = false;
    s->pads.plugged = false;
    s->blit_cycle = 4u;
}

#if M68K_020
/*
 * A TT's and a Falcon's TOS keeps the 68030's table of translations at
 * 000700, where a program that was written for an ST and takes the machine
 * for itself may put its code: *Gods* does. The processor then goes on until
 * its cache of translations has lost a page.
 */
const char *st_mmu_option(st_t *s)
{
    char v[16];

    s->mmu_off = false;
    if (emu_machine_option(s->io.options, "mmu", v, sizeof(v))) {
        s->mmu_off = strcmp(v, "off") == 0;
        if (!s->mmu_off && strcmp(v, "on") != 0) {
            return "mmu is on or off";
        }
    }
    return NULL;
}

void st_mmu(const st_t *s, m68k_cpu_t *c)
{
    c->ext.mmu_off = s->mmu_off;
    c->ext.lost_why = "a program wrote over the 68030's translation table, which "
                      "TOS keeps at 000700; --machine mmu=off does without it";
}
#endif

static const char *st_attach(const emu_machine_io_t *io)
{
    char v[16];
    const char *wrong;

    g_st.board = NULL;
    g_st.fast = 0u;
    g_st.space = RAM_SPACE;
    g_st.io = *io;
    g_st.ste = false;
    wrong = st_common_options(&g_st);
    if (wrong != NULL) {
        return wrong;
    }
    if (io->disk.data != NULL) {
        return "an Atari ST has no hard disk here: atari-tt has one";
    }
    if (emu_machine_option(io->options, "model", v, sizeof(v))) {
        if (strcmp(v, "ste") == 0) {
            g_st.ste = true;
        } else if (strcmp(v, "st") != 0) {
            return "model is st or ste";
        }
    }
    /* Every STE has one, and an ST could be given one: a Mega ST's socket. */
    g_st.blitter =
        g_st.ste || emu_machine_option(io->options, "blitter", v, sizeof(v));
    g_st.fpu = emu_machine_option(io->options, "fpu", v, sizeof(v));
    g_st.fpcir.fpu.model = M68K_FPU_68881;
    if (g_st.fpu && strcmp(v, "68882") == 0) {
        g_st.fpcir.fpu.model = M68K_FPU_68882;
    } else if (g_st.fpu && v[0] != '\0' && strcmp(v, "68881") != 0) {
        return "fpu is 68881 or 68882";
    }
    g_st.borders = emu_machine_option(io->options, "borders", v, sizeof(v));
    if (g_st.borders && g_st.mono) {
        return "borders are for monitor=colour";
    }
    g_st.pads.plugged = emu_machine_option(io->options, "pad", v, sizeof(v));
    if (g_st.pads.plugged && !g_st.ste) {
        return "pad is for model=ste";
    }
    return NULL;
}

bool st_add_io(st_t *s, uint32_t base)
{
    const emu_region_t r = {
        .base = base,
        .size = 0x8000u,
        .ops = &k_io,
        .ctx = s,
        .name = "st-io",
        .kind = EMU_MEM_MMIO,
        .perm = EMU_PERM_R | EMU_PERM_W,
        .widths = EMU_W8 | EMU_W16, /* a port of 16 bits, to a 68030 too */
    };

    return emu_bus_add(s->bus, &r);
}

void st_core_devices(st_t *s, m68k_cpu_t *c, emu_bus_t *bus)
{
    s->cpu = c;
    s->bus = bus;
    s->ram = NULL;
    s->aliased = false; /* only an ST's memory register says otherwise */
    c->super_size = 0u;
    c->iack = iack;
    c->iack_ctx = s;
    c->reset_out = reset_devices;
    c->reset_ctx = s;
    c->bus_round = 0u;
    c->timed = true;
}

static bool st_add_devices(emu_cpu_t *cpu, emu_bus_t *bus, unsigned index)
{
    st_t *const s = &g_st;

    (void)index;
    st_core_devices(s, (m68k_cpu_t *)(void *)cpu, bus);
    s->cpu->bus_round = 3u;
    return st_add_cartridge(s, 0u) && st_add_io(s, IO_PAGE);
}

static void st_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    m68k_cpu_reset((m68k_cpu_t *)(void *)cpu, reset_pc);
    m68k_ops_reset_backend(cpu);
    if (g_st.cpu != NULL) {
        st_power_on(&g_st);
    }
}

/* A floppy's image: a .STX, a .MSA, or a boot sector that says how many
 * sectors there are, of 512 bytes, where there are. TOS came on one too, to be
 * loaded by the ROM, and as a ROM it is a machine that never shows a picture. */
const char *st_no_rom(const uint8_t *image, uint32_t size)
{
    if ((size >= 4u && memcmp(image, "RSY", 4u) == 0) ||
        (size >= 2u && image[0] == 0x0Eu && image[1] == 0x0Fu) ||
        (size >= 512u && image[0x0Bu] == 0u && image[0x0Cu] == 2u &&
         (((uint32_t)image[0x14u] << 8) | image[0x13u]) * 512u == size)) {
        return "that is the image of a floppy, for --floppy, and not of a ROM";
    }
    return NULL;
}

/*
 * The map, once the image is in it. A flat image is a ROM and was put at
 * the address of the larger kind; one whose reset pc is in the smaller's
 * goes there. The processor then starts as the part does, from the first
 * two longs of it. An ELF says where it starts itself, and has no ROM
 * unless it was linked to be one.
 */
static void st_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    st_t *const s = &g_st;
    emu_region_t *r = emu_bus_find(s->bus, info->ram_base);
    const uint8_t *rom = NULL;

    if (r == NULL || r->kind != EMU_MEM_RAM || !fit_ram(s, r->size)) {
        c->halt_why = "an Atari ST has at least 128 KB of RAM";
        m68k_ops_halt(cpu);
        return;
    }
    s->ram = r->host;
    s->memory = (uint8_t)(((s->bank[0] - 1u) << 2) |
                          ((s->bank[1] != 0u) ? s->bank[1] - 1u : 0u));
    (void)emu_bus_remove(s->bus, info->ram_base);

    r = emu_bus_find(s->bus, ROM_256);
    if (r != NULL && r->kind == EMU_MEM_ROM && r->base == ROM_256 &&
        r->size >= 8u) {
        rom = r->host;
        c->halt_why = st_no_rom(rom, r->size);
        if (((load(rom + 4u, 2u) << 16) | load(rom + 6u, 2u)) >= ROM_192 &&
            r->size <= IO_PAGE - ROM_192) {
            const uint32_t size = r->size;

            (void)emu_bus_remove(s->bus, ROM_256);
            (void)emu_bus_add_rom(s->bus, "rom", ROM_192, rom, size);
        }
    } else {
        r = emu_bus_find(s->bus, ROM_192);
        if (r != NULL && r->kind == EMU_MEM_ROM && r->base == ROM_192) {
            rom = r->host;
        }
    }
    if (c->halt_why != NULL) {
        m68k_ops_halt(cpu);
        return;
    }
    if (!map_ram(s) ||
        (rom != NULL && !emu_bus_add_rom(s->bus, "vectors", 0u, rom, 8u))) {
        c->halt_why = "the bus has no room for an Atari ST";
        m68k_ops_halt(cpu);
        return;
    }
    if (rom != NULL) {
        /* It powers up knowing of no memory; its ROM says what there is. */
        s->memory = 0u;
        (void)map_ram(s);
        (void)m68k_cpu_reset_vectors(c);
    } else {
        c->r[M68K_SP] = s->ram_size;
    }
}

/* ------------------------------------------------------------------ */
/* Running it                                                          */
/* ------------------------------------------------------------------ */

void st_frame_over(st_t *s)
{
    st_psg_run(s);
    st_psg_flush(s);
    st_fdc_poll(s);
    st_ikbd_poll(s);
    s->leave = true;
}

void st_set_time(emu_cpu_t *cpu, uint64_t now)
{
    (void)cpu;
    g_st.host_now = now;
}

/*
 * Keep to the wall's clock: once a frame, wait for it if the machine is
 * ahead. One that falls behind is let off what it owes after a fifth of a
 * second, or it would race to catch up when the host is free again.
 */
static void pace(st_t *s)
{
    const uint64_t mine = st_scale(st_now(s), 1000000u, ST_HZ);

    if (s->io.sleep_us == NULL || s->host_now == 0u) {
        return;
    }
    if (!s->host_known || s->host_now - s->host_epoch > mine + 200000u) {
        s->host_known = true;
        s->host_epoch = s->host_now - mine;
        return;
    }
    if (mine > s->host_now - s->host_epoch) {
        s->io.sleep_us((uint32_t)(mine - (s->host_now - s->host_epoch)));
    }
}

static emu_run_reason_t st_run_by(emu_cpu_t *cpu, uint32_t budget,
                                  uint32_t *retired, bool step)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    st_t *const s = &g_st;
    emu_run_reason_t reason = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    s->leave = false;
    while (done < budget && !s->leave) {
        uint32_t did = 0u;

        c->rested = 0u;
        reason = m68k_ops_until(cpu, budget - done, &did, step);
        done += did;
        if (reason == EMU_RUN_HALTED) {
            break;
        }
        c->rested = c->cycles;
        if (reason == EMU_RUN_WFI && c->state == EMU_STATE_WFI &&
            c->cycles < c->deadline) {
            if ((c->sr_sys & M68K_SR_I) == M68K_SR_I) {
                break; /* nothing here interrupts at level 7 */
            }
            /* STOP: the time until something happens */
            c->cycles = (c->deadline + c->bus_round) & ~(uint64_t)c->bus_round;
        }
        reason = EMU_RUN_BUDGET;
        if (c->cycles >= c->deadline) {
            st_events(s);
            serial_poll(s);
        }
    }
    if (s->leave) {
        pace(s);
    }
    if (retired != NULL) {
        *retired = done;
    }
    return reason;
}

emu_run_reason_t st_run(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired)
{
    return st_run_by(cpu, budget, retired, false);
}

emu_run_reason_t st_step(emu_cpu_t *cpu)
{
    return st_run_by(cpu, 1u, NULL, true);
}

static void st_report(emu_print_fn out, void *ctx)
{
    const st_t *const s = &g_st;

    m68k_ops_report(out, ctx);
    if (s->cpu == NULL || s->ram == NULL) {
        return;
    }
    out(ctx, s->ste ? "-- atari ste --\n  ram " : "-- atari st --\n  ram ");
    m68k_out_dec(out, ctx, s->ram_size / 1024u);
    out(ctx, " KB, ");
    if (s->aliased) {
        /* A ROM that got it wrong, which ends in a black screen: one for an
         * ST finds 4 MB on every STE. */
        out(ctx, "taken for ");
        m68k_out_dec(out, ctx, 128u << (2u * (s->memory >> 2 & 3u)));
        out(ctx, " + ");
        m68k_out_dec(out, ctx, 128u << (2u * (s->memory & 3u)));
        out(ctx, ", ");
    }
    st_report_chips(s, out, ctx);
}

void st_report_chips(const st_t *s, emu_print_fn out, void *ctx)
{
    out(ctx, "frames ");
    m68k_out_dec(out, ctx, s->video.frames);
    out(ctx, ", ms ");
    m68k_out_dec(out, ctx, st_scale(st_now(s), 1000u, ST_HZ));
    out(ctx, ", i/o bus errors ");
    m68k_out_dec(out, ctx, s->bus_errors);
    out(ctx, "\n  floppy sectors read ");
    m68k_out_dec(out, ctx, s->fdc.reads);
    out(ctx, ", written ");
    m68k_out_dec(out, ctx, s->fdc.writes);
    if (s->blitter) {
        out(ctx, "\n  words blitted ");
        m68k_out_dec(out, ctx, s->blit.words);
    }
    if (s->fpu) {
        out(ctx, "\n  coprocessor commands ");
        m68k_out_dec(out, ctx, s->fpcir.commands);
    }
    if (s->ste) {
        out(ctx, "\n  frames of sound ");
        m68k_out_dec(out, ctx, s->sound.frames);
    }
    out(ctx, "\n");
}

static const emu_guest_map_t k_st_map = {
    .rom_base = ROM_256,
    .ram_base = 0u,
    .ram_max = RAM_SPACE,
};

const emu_cpu_ops_t atari_st_frontend = {
    .name = "atari-st",
    .desc = "Atari ST (MC68000)",
    .nregs = M68K_NREGS,
    .ncores = 1u,
    .elf_machine = M68K_EM_68K,

    .instance = m68k_ops_instance,
    .init = m68k_ops_init,
    .reset = st_reset,
    .boot = st_boot,
    .run = st_run,
    .step = st_step,
    .halt = m68k_ops_halt,
    .status = m68k_ops_status,
    .select_backend = m68k_ops_select_backend,
    .guest_map = &k_st_map,
    .attach = st_attach,
    .add_core_devices = st_add_devices,
    .set_time = st_set_time,
    .invalidate = m68k_ops_invalidate,
    .report = st_report,
    .dump = m68k_ops_dump,
#if M68K_ENABLE_DISASM
    .disasm = m68k_disasm,
#endif

    .reg_name = m68k_ops_reg_name,
    .reg_read = m68k_ops_reg_read,
    .reg_write = m68k_ops_reg_write,
    .gdb_target = m68k_gdb_target,

    .set_nmi = m68k_ops_set_nmi,
#if EMU_ENABLE_TRACE
    .set_trace = m68k_ops_set_trace,
#endif
};
