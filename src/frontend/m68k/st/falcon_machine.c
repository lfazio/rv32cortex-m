/* SPDX-License-Identifier: Apache-2.0 */
/*
 * falcon_machine.c - the Atari Falcon030 as a frontend: its memory map, its
 * switches, the DSP's host port, its serial ports, and an emu_cpu_ops_t.
 *
 *   00_0000  the ROM's first eight bytes; RAM, 1, 4 or 14 MB, the first 2 KB
 *            for the supervisor alone; nothing up to 14 MB
 *   E0_0000  the ROM, 512 KB
 *   F0_0000  the IDE disk
 *   FA_0000  the cartridge port, empty
 *   FF_8000  the chips
 *
 * Twenty-four address lines, so a program built for an ST's short addresses
 * finds them where it looks. The processor is at 16 MHz whatever the switch
 * at FF8007 says: slowed to 8, it is for programs that count its time, and
 * no 68030 has a 68000's.
 */

#include "falcon.h"

#include "../m68k_ops.h"

#include "emu/emu_memmap.h"

#include "m68k/m68k_disasm.h"

#include <string.h>

#define RAM_SPACE 0xE00000u /* what RAM could be */
#define ROM 0xE00000u
#define IDE 0xF00000u
#define IDE_SIZE 0x40u
#define IO 0xFF8000u
#define FAST 1u /* 16 MHz */

#define MB 0x100000u

enum { LEVEL_HBL = 2, LEVEL_VBL = 4, LEVEL_SCC = 5, LEVEL_MFP = 6 };

/* The YM2149's port A. */
#define PORT_DSP_RESET 0x10u
#define PORT_IDE_RESET 0x80u

/* The DSP, while a program waits for its interrupt, and otherwise: in ST
 * periods. */
#define DSP_SOON 128u
#define DSP_LATE (ST_HZ / 100u)

static falcon_t g_falcon;

falcon_t *falcon_of(const st_t *s)
{
    (void)s;
    return &g_falcon;
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

void falcon_at(falcon_t *f, uint32_t event, uint64_t when)
{
    uint64_t soonest = ST_NEVER;

    f->at[event] = when;
    for (uint32_t i = 0u; i < FALCON_EV_COUNT; i++) {
        soonest = (f->at[i] < soonest) ? f->at[i] : soonest;
    }
    st_at(f->s, ST_EV_BOARD, soonest);
}

/* ------------------------------------------------------------------ */
/* The DSP                                                             */
/* ------------------------------------------------------------------ */

/* When it is looked at again, if nobody asks before. */
static void dsp_wait(falcon_t *f)
{
    const bool waited_for = (f->dsp.icr & 3u) != 0u && !f->dsp_wants;

    falcon_at(f, FALCON_EV_DSP,
              (f->dsp.state == DSP56001_STOPPED)
                  ? ST_NEVER
                  : st_now(f->s) + (waited_for ? DSP_SOON : DSP_LATE));
}

static void level_six(falcon_t *f)
{
    m68k_set_line(f->s->cpu, LEVEL_MFP, f->mfp_wants || f->dsp_wants);
}

static void dsp_hreq(void *ctx, bool on)
{
    falcon_t *const f = ctx;

    f->dsp_wants = on;
    level_six(f);
}

/* Its memory is one block of 32K words: a program's all of it, X's the
 * second half and Y's the first. */
static void dsp_init(falcon_t *f)
{
    dsp56001_t *const d = &f->dsp;

    memset(f->dsp_ram, 0, sizeof(f->dsp_ram));
    d->outside[DSP56001_P] = f->dsp_ram;
    d->outside_mask[DSP56001_P] = 0x7FFFu;
    d->outside[DSP56001_X] = f->dsp_ram + 0x4000u;
    d->outside_mask[DSP56001_X] = 0x3FFFu;
    d->outside[DSP56001_Y] = f->dsp_ram;
    d->outside_mask[DSP56001_Y] = 0x3FFFu;
    d->mode = 1u; /* it starts by the host's port */
    d->hreq = dsp_hreq;
    d->ctx = f;
    dsp56001_init(d);
    d->cycles = falcon_now(f);
}

/* The port of the sound chip, whose pins are what else there is room for on
 * the board. Out of a reset it is inputs, pulled up. */
static void port_a(st_t *s, uint8_t v)
{
    falcon_t *const f = falcon_of(s);
    const uint8_t was = f->port;

    f->port = v;
    if (((was ^ v) & PORT_DSP_RESET) != 0u) {
        falcon_sound_run(f);
        dsp56001_reset(&f->dsp, (v & PORT_DSP_RESET) != 0u);
        dsp_wait(f);
    }
    if ((v & PORT_IDE_RESET) != 0u && (was & PORT_IDE_RESET) == 0u) {
        ata_reset(&f->ide);
    }
}

static uint32_t dsp_read(falcon_t *f, uint32_t off, uint32_t size)
{
    uint32_t v = 0u;

    falcon_sound_run(f);
    for (uint32_t i = 0u; i < size; i++) {
        v = (v << 8) | dsp56001_host_read(&f->dsp, off + i);
    }
    dsp_wait(f);
    return v;
}

static void dsp_write(falcon_t *f, uint32_t off, uint32_t size, uint32_t v)
{
    falcon_sound_run(f);
    for (uint32_t i = 0u; i < size; i++) {
        dsp56001_host_write(&f->dsp, off + i, (uint8_t)(v >> (8u * (size - 1u - i))));
    }
    dsp_wait(f);
}

/* ------------------------------------------------------------------ */
/* The serial ports                                                    */
/* ------------------------------------------------------------------ */

#define RTXCA_HZ 3672000u
#define RTXCB_HZ 2457600u

static uint64_t scc_clock(void *ctx)
{
    const falcon_t *const f = ctx;

    return st_now(f->s);
}

static void scc_moved(void *ctx)
{
    falcon_t *const f = ctx;

    m68k_set_line(f->s->cpu, LEVEL_SCC, z85c30_irq(&f->scc));
    falcon_at(f, FALCON_EV_SCC, z85c30_next(&f->scc));
}

static void scc_tx(void *ctx, uint32_t ch, uint8_t byte)
{
    const falcon_t *const f = ctx;

    if (ch == Z85C30_B && f->s->io.serial_tx != NULL) {
        f->s->io.serial_tx(f->s->io.serial_ctx, byte);
    }
}

/* Port B is the connector, which the platform's console is on; nothing is
 * on A, the LAN's. */
static void scc_init(falcon_t *f)
{
    z85c30_t *const z = &f->scc;

    z->clock = scc_clock;
    z->moved = scc_moved;
    z->tx = scc_tx;
    z->ctx = f;
    z->pclk_hz = ST_HZ;
    z->rtxc_hz[Z85C30_A] = RTXCA_HZ;
    z->rtxc_hz[Z85C30_B] = RTXCB_HZ;
    z->trxc_hz[Z85C30_A] = 0u;
    z->trxc_hz[Z85C30_B] = RTXCB_HZ;
    z85c30_init(z);
    z85c30_set_pin(z, Z85C30_B, Z85C30_CTS | Z85C30_DCD, true);
}

static bool serial_ready(const st_t *s)
{
    return z85c30_rx_ready(&falcon_of(s)->scc, Z85C30_B);
}

static void serial_rx(st_t *s, uint8_t byte)
{
    z85c30_rx(&falcon_of(s)->scc, Z85C30_B, byte);
}

/* ------------------------------------------------------------------ */
/* Interrupts, the clock                                               */
/* ------------------------------------------------------------------ */

static void mfp_irq(st_t *s, bool on)
{
    falcon_t *const f = falcon_of(s);

    f->mfp_wants = on;
    level_six(f);
}

static uint32_t falcon_iack(st_t *s, uint32_t level)
{
    falcon_t *const f = falcon_of(s);
    uint32_t v;

    switch (level) {
    case LEVEL_SCC:
        v = z85c30_iack(&f->scc);
        return (v != Z85C30_NO_VECTOR) ? v : MC68901_SPURIOUS;
    case LEVEL_MFP: /* the first in the chain */
        return f->mfp_wants ? mc68901_iack(&s->mfp)
                            : dsp56001_host_read(&f->dsp, DSP56001_IVR);
    case LEVEL_HBL: /* latches that this clears */
    case LEVEL_VBL:
        m68k_set_line(s->cpu, level, false);
        break;
    default:
        break;
    }
    return M68K_VEC_AUTO + level;
}

static uint64_t rtc_clock(void *ctx)
{
    const falcon_t *const f = ctx;

    return st_now(f->s);
}

/* On a TT this is an input of the second MFP, which a Falcon has not. So it
 * is nobody's affair when it happens: it is told of when it is read. */
static void rtc_irq(void *ctx, bool on)
{
    (void)ctx;
    (void)on;
}

static void rtc_moved(void *ctx)
{
    (void)ctx;
}

static void falcon_event(st_t *s, uint64_t when)
{
    falcon_t *const f = falcon_of(s);

    for (uint32_t i = 0u; i < FALCON_EV_COUNT; i++) {
        if (f->at[i] > when) {
            continue;
        }
        falcon_at(f, i, ST_NEVER);
        switch (i) {
        case FALCON_EV_SCC:
            z85c30_run(&f->scc);
            scc_moved(f);
            break;
        case FALCON_EV_IDE:
            ata_go(&f->ide);
            break;
        case FALCON_EV_SCSI:
            falcon_scsi_event(f);
            break;
        case FALCON_EV_SOUND:
            falcon_sound_event(f);
            break;
        case FALCON_EV_DSP:
            falcon_sound_run(f);
            dsp_wait(f);
            break;
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* The I/O page                                                        */
/* ------------------------------------------------------------------ */

/* FF8006: the monitor, how much RAM, and what the ROM's chips need. */
static uint8_t board_is(const falcon_t *f)
{
    const uint32_t mb = f->s->ram_size / MB;
    const uint32_t ram = (mb == 1u) ? 0x02u : (mb == 4u) ? 0x12u : 0x22u;

    return (uint8_t)((uint32_t)f->monitor << 6 | ram);
}

/* FF8007 */
#define SWITCH_BLITTER_16 0x04u

static uint32_t switches_read(const falcon_t *f, uint32_t off)
{
    switch (off) {
    case 0x01u:
        return f->s->memory;
    case 0x06u:
        return board_is(f);
    case 0x07u:
        return f->switches;
    default:
        return 0xFFu;
    }
}

static void switches_write(falcon_t *f, uint32_t off, uint8_t v)
{
    if (off == 0x01u) {
        f->s->memory = v;
    } else if (off == 0x07u) {
        f->switches = v;
        f->s->blit_cycle = ((v & SWITCH_BLITTER_16) != 0u) ? 2u : 4u;
    }
}

/* FF9200's high byte is eight switches on the board: there is sound by DMA,
 * and the floppy drive is one of 1.44 MB. */
#define BOARD_SWITCHES 0xBFu

typedef enum {
    NOBODY, /* here: an STE's chip, or a bus error */
    SWITCHES,
    VIDEO,
    DENSITY,
    SOUND,
    CLOCK,
    SERIAL,
    PADS,
    THE_DSP
} who_t;

static who_t whose(uint32_t off)
{
    if (off < 0x10u) {
        return SWITCHES;
    }
    if ((off >= 0x200u && off < 0x300u) || (off >= 0x1800u && off < 0x1C00u)) {
        return VIDEO;
    }
    if (off >= 0x60Eu && off < 0x610u) {
        return DENSITY;
    }
    if (off >= 0x900u && off < 0x944u) {
        return SOUND;
    }
    if (off >= 0x960u && off < 0x964u) {
        return CLOCK;
    }
    if (off >= 0xC80u && off < 0xC88u) {
        return SERIAL;
    }
    if (off >= 0x1200u && off < 0x1202u) {
        return PADS;
    }
    if (off >= 0x2200u && off < 0x2208u) {
        return THE_DSP;
    }
    return NOBODY;
}

/* A chip on the odd bytes, read by one or by a word. */
static uint32_t odd_read(falcon_t *f, who_t who, uint32_t off)
{
    if (who == CLOCK) {
        return mc146818_read(&f->rtc, (off & 2u) != 0u);
    }
    return z85c30_read(&f->scc, (off >> 2) & 1u, (off & 2u) != 0u);
}

static st_answer_t falcon_read(st_t *s, uint32_t off, uint32_t size, uint32_t *out)
{
    falcon_t *const f = falcon_of(s);
    const who_t who = whose(off);
    uint32_t v;

    switch (who) {
    case NOBODY:
        return ST_NOT_MINE;
    case SWITCHES:
        v = switches_read(f, off);
        *out = (size == 2u) ? v << 8 | switches_read(f, off + 1u) : v;
        return ST_ANSWERED;
    case VIDEO:
        falcon_video_read(f, off, size, out);
        return ST_ANSWERED;
    case DENSITY: /* and nothing on its other byte, where TOS looks for a 0 */
        *out = (size == 2u) ? (uint32_t)f->density << 8 : (off & 1u) == 0u ? f->density : 0u;
        return ST_ANSWERED;
    case SOUND:
        falcon_sound_read(f, off & 0xFFu, size, out);
        return ST_ANSWERED;
    case CLOCK:
    case SERIAL:
        v = (size == 2u || (off & 1u) != 0u) ? odd_read(f, who, off | 1u) : 0xFFu;
        *out = (size == 2u) ? 0xFF00u | v : v;
        return ST_ANSWERED;
    case PADS:
        (void)st_pads_read(s, off & 0xFFu, size, out);
        if (size == 2u) {
            *out = (*out & 0xFFu) | (uint32_t)BOARD_SWITCHES << 8;
        } else if ((off & 1u) == 0u) {
            *out = BOARD_SWITCHES;
        }
        return ST_ANSWERED;
    default:
        *out = dsp_read(f, off & 7u, size);
        return ST_ANSWERED;
    }
}

static st_answer_t falcon_write(st_t *s, uint32_t off, uint32_t size, uint32_t v)
{
    falcon_t *const f = falcon_of(s);
    const bool odd = size == 2u || (off & 1u) != 0u;

    switch (whose(off)) {
    case NOBODY:
        return ST_NOT_MINE;
    case SWITCHES:
        if (odd) { /* what may be written is there */
            switches_write(f, off | 1u, (uint8_t)v);
        }
        return ST_ANSWERED;
    case VIDEO:
        falcon_video_write(f, off, size, v);
        return ST_ANSWERED;
    case DENSITY:
        if (size == 2u || !odd) {
            f->density = (uint8_t)((size == 2u) ? v >> 8 : v);
        }
        return ST_ANSWERED;
    case SOUND:
        falcon_sound_write(f, off & 0xFFu, size, v);
        return ST_ANSWERED;
    case CLOCK:
        if (odd) {
            mc146818_write(&f->rtc, (off & 2u) != 0u, (uint8_t)v);
        }
        return ST_ANSWERED;
    case SERIAL:
        if (odd) {
            z85c30_write(&f->scc, (off >> 2) & 1u, (off & 2u) != 0u, (uint8_t)v);
        }
        return ST_ANSWERED;
    case PADS:
        return ST_ANSWERED;
    default:
        dsp_write(f, off & 7u, size, v);
        return ST_ANSWERED;
    }
}

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

static void board_reset(st_t *s)
{
    falcon_t *const f = falcon_of(s);

    s->memory = 0u;
    switches_write(f, 0x07u, 0u);
    f->density = 0u;
    f->port = PORT_DSP_RESET; /* pulled up */
    dsp56001_reset(&f->dsp, true);
    falcon_at(f, FALCON_EV_DSP, ST_NEVER);
    mc146818_reset(&f->rtc);
    z85c30_reset(&f->scc);
    scc_moved(f);
    falcon_disk_reset(f);
    falcon_sound_reset(f);
    falcon_video_reset(f);
}

/* Where the battery keeps the mode to come on with: found by asking TOS 4.04,
 * no document has it. */
#define KEPT_MODE 14u

static void power_on(st_t *s)
{
    falcon_t *const f = falcon_of(s);

    f->s = s;
    for (uint32_t i = 0u; i < FALCON_EV_COUNT; i++) {
        f->at[i] = ST_NEVER;
    }
    f->mfp_wants = f->dsp_wants = false;
    s->mfp.tx = NULL; /* it is on no connector */
    dsp_init(f);
    scc_init(f);
    falcon_video_init(f);
    f->rtc.clock = rtc_clock;
    f->rtc.irq = rtc_irq;
    f->rtc.moved = rtc_moved;
    f->rtc.ctx = f;
    f->rtc.hz = ST_HZ;
    f->rtc.first_year = 1968u;
    mc146818_init(&f->rtc,
                  (s->io.wall_time != 0u) ? s->io.wall_time : 725846400u); /* 1993 */
    mc146818_keep(&f->rtc, KEPT_MODE, (uint8_t)(f->mode >> 8));
    mc146818_keep(&f->rtc, KEPT_MODE + 1u, (uint8_t)f->mode);
    falcon_disk_init(f);
}

static const st_board_t k_board = {
    .read = falcon_read,
    .write = falcon_write,
    .reset = board_reset,
    .power_on = power_on,
    .event = falcon_event,
    .mfp_irq = mfp_irq,
    .iack = falcon_iack,
    .serial_ready = serial_ready,
    .serial_rx = serial_rx,
    .video_run = falcon_video_run,
    .video_due = falcon_video_due,
    .dots = falcon_video_dots,
    .sound = &falcon_digital,
    .port = port_a,
    .disk_read = falcon_scsi_read,
    .disk_write = falcon_scsi_write,
    .dma_moved = falcon_dma_moved,
};

/* An option's value, among `n` names; its default if it is not there, and
 * `n` if it is none of them. */
static uint32_t choice(const st_t *s, const char *key, const char *const *names,
                       uint32_t n, uint32_t otherwise)
{
    char v[16];
    uint32_t i = 0u;

    if (!emu_machine_option(s->io.options, key, v, sizeof(v))) {
        return otherwise;
    }
    while (i < n && strcmp(v, names[i]) != 0) {
        i++;
    }
    return i;
}

/* The word VsetMode takes for a picture of `v`, "640x480x256"; false if there
 * is no such mode on that monitor. */
static bool mode_of(falcon_monitor_t monitor, const char *v, uint16_t *mode)
{
    static const struct {
        uint16_t wide;
        uint16_t high;
        uint16_t word;
        uint8_t least; /* planes, the power of two */
        uint8_t most;
        bool vga;
    } k[] = {
        {320u, 480u, 0x010u, 1u, 4u, true},  {320u, 240u, 0x110u, 1u, 4u, true},
        {640u, 480u, 0x018u, 0u, 3u, true},  {640u, 240u, 0x118u, 0u, 3u, true},
        {640u, 400u, 0x098u, 0u, 0u, true},  {640u, 200u, 0x198u, 1u, 1u, true},
        {320u, 200u, 0x190u, 2u, 2u, true}, /* those three an ST's */
        {320u, 200u, 0x020u, 1u, 4u, false}, {320u, 400u, 0x120u, 1u, 4u, false},
        {640u, 200u, 0x028u, 0u, 4u, false}, {640u, 400u, 0x128u, 0u, 4u, false},
        {384u, 240u, 0x060u, 1u, 4u, false}, {384u, 480u, 0x160u, 1u, 4u, false},
        {768u, 240u, 0x068u, 0u, 4u, false}, {768u, 480u, 0x168u, 0u, 4u, false},
    };
    uint32_t n[3] = {0u, 0u, 0u};

    for (uint32_t i = 0u; i < 3u; i++) {
        while (*v >= '0' && *v <= '9' && n[i] < 100000u) {
            n[i] = 10u * n[i] + (uint32_t)(*v++ - '0');
        }
        if (*v++ != ((i < 2u) ? 'x' : '\0')) {
            return false;
        }
    }
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        if (n[0] != k[i].wide || n[1] != k[i].high || monitor == MONITOR_MONO ||
            (monitor == MONITOR_VGA) != k[i].vga) {
            continue;
        }
        for (uint32_t c = k[i].least; c <= k[i].most; c++) {
            if (n[2] == 1u << (1u << c)) {
                *mode = (uint16_t)(k[i].word | c);
                return true;
            }
        }
    }
    return false;
}

static const char *falcon_attach(const emu_machine_io_t *io)
{
    static const char *const k_monitors[] = {"mono", "colour", "vga", "tv", "color"};
    static const char *const k_cables[] = {"ide", "scsi"};
    st_t *const s = st_machine();
    falcon_t *const f = &g_falcon;
    char v[16];
    uint32_t i;

    s->board = &k_board;
    s->fast = FAST;
    s->space = RAM_SPACE;
    s->io = *io;
    s->ste = true; /* its controller ports */
    s->blitter = true;
    s->fpu = false; /* a 68030's own, and at no address */
    f->s = s;
    i = choice(s, "monitor", k_monitors, 5u, MONITOR_VGA);
    if (i == 5u) {
        return "monitor is vga, colour, tv or mono";
    }
    f->monitor = (i == 4u) ? MONITOR_RGB : (falcon_monitor_t)i;
    s->mono = f->monitor == MONITOR_MONO;
    f->mode = 0u;
    if (emu_machine_option(s->io.options, "mode", v, sizeof(v)) &&
        !mode_of(f->monitor, v, &f->mode)) {
        return "mode is as 640x480x256, one that monitor has: docs/frontend/atarifalcon.md";
    }
    i = choice(s, "disk", k_cables, 2u, 0u);
    if (i == 2u) {
        return "disk is ide or scsi";
    }
    f->scsi_disk = i == 1u;
    f->coprocessor = emu_machine_option(s->io.options, "fpu", v, sizeof(v));
    st_other_options(s);
    s->pads.plugged = emu_machine_option(s->io.options, "pad", v, sizeof(v));
    return st_mmu_option(s);
}

static void falcon_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;

    m68k_ops_init(cpu, bus, coreid);
    m68020_set_model(c, M68K_MODEL_68030,
                     g_falcon.coprocessor ? M68K_FPU_68882 : M68K_FPU_NONE);
    c->ext.addr_mask = M68K_ADDR_MASK;
    st_mmu(st_machine(), c);
}

static bool add_ide(falcon_t *f, emu_bus_t *bus)
{
    static const emu_dev_ops_t k_ide = {.read = falcon_ide_read,
                                        .write = falcon_ide_write};
    const emu_region_t r = {
        .base = IDE,
        .size = IDE_SIZE,
        .ops = &k_ide,
        .ctx = f,
        .name = "ide",
        .kind = EMU_MEM_MMIO,
        .perm = EMU_PERM_R | EMU_PERM_W,
        .widths = EMU_W8 | EMU_W16,
    };

    return emu_bus_add(bus, &r);
}

static bool falcon_add_devices(emu_cpu_t *cpu, emu_bus_t *bus, unsigned index)
{
    st_t *const s = st_machine();

    (void)index;
    st_core_devices(s, (m68k_cpu_t *)(void *)cpu, bus);
    return st_add_cartridge(s, 0u) && add_ide(&g_falcon, bus) && st_add_io(s, IO);
}

static void falcon_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    st_t *const s = st_machine();

    m68k_cpu_reset((m68k_cpu_t *)(void *)cpu, reset_pc);
    m68k_ops_reset_backend(cpu);
    if (s->cpu != NULL) {
        st_power_on(s);
    }
}

static void falcon_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    static const uint8_t k_fitted[] = {14u, 4u, 1u};
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    st_t *const s = st_machine();
    emu_region_t *r = emu_bus_find(s->bus, info->ram_base);
    const uint8_t *rom = NULL;
    uint32_t i = 0u;

    while (r != NULL && i < sizeof(k_fitted) && k_fitted[i] * MB > r->size) {
        i++;
    }
    if (r == NULL || r->kind != EMU_MEM_RAM || i == sizeof(k_fitted)) {
        c->halt_why = "an Atari Falcon has at least 1 MB of RAM";
        m68k_ops_halt(cpu);
        return;
    }
    s->ram = r->host;
    s->ram_size = k_fitted[i] * MB;
    (void)emu_bus_remove(s->bus, info->ram_base);

    r = emu_bus_find(s->bus, ROM);
    if (r != NULL && r->kind == EMU_MEM_ROM && r->size >= 8u) {
        rom = r->host;
        c->halt_why = st_no_rom(rom, r->size);
        if (c->halt_why != NULL) {
            m68k_ops_halt(cpu);
            return;
        }
    }
    if (!st_map_ram(s, 0u, RAM_SPACE) ||
        (rom != NULL && !emu_bus_add_rom(s->bus, "vectors", 0u, rom, 8u))) {
        c->halt_why = "the bus has no room for an Atari Falcon";
        m68k_ops_halt(cpu);
        return;
    }
    if (rom != NULL) {
        (void)m68k_cpu_reset_vectors(c);
    } else {
        c->r[M68K_SP] = s->ram_size;
    }
}

static void falcon_report(emu_print_fn out, void *ctx)
{
    const st_t *const s = st_machine();
    const falcon_t *const f = &g_falcon;

    m68k_ops_report(out, ctx);
    if (s->cpu == NULL || s->ram == NULL) {
        return;
    }
    out(ctx, "-- atari falcon --\n  ram ");
    m68k_out_dec(out, ctx, s->ram_size / 1024u);
    out(ctx, " KB, ");
    st_report_chips(s, out, ctx);
    out(ctx, "  dsp instructions ");
    m68k_out_dec(out, ctx, f->dsp.retired);
    out(ctx, "\n  hard disk sectors read ");
    m68k_out_dec(out, ctx, f->ide.read + f->scsi.read);
    out(ctx, ", written ");
    m68k_out_dec(out, ctx, f->ide.wrote + f->scsi.wrote);
    out(ctx, "\n");
}

static const emu_guest_map_t k_map = {
    .rom_base = ROM,
    .ram_base = 0u,
    .ram_max = RAM_SPACE,
};

const emu_cpu_ops_t atari_falcon_frontend = {
    .name = "atari-falcon",
    .desc = "Atari Falcon030 (MC68030, DSP56001)",
    .nregs = M68K_NREGS,
    .ncores = 1u,
    .elf_machine = M68K_EM_68K,

    .instance = m68k_ops_instance,
    .init = falcon_init,
    .reset = falcon_reset,
    .boot = falcon_boot,
    .run = st_run,
    .step = st_step,
    .halt = m68k_ops_halt,
    .status = m68k_ops_status,
    .select_backend = m68k_ops_select_backend,
    .guest_map = &k_map,
    .attach = falcon_attach,
    .add_core_devices = falcon_add_devices,
    .set_time = st_set_time,
    .invalidate = m68k_ops_invalidate,
    .report = falcon_report,
    .dump = m68k_ops_dump,
#if M68K_ENABLE_DISASM
    .disasm = m68030_disasm,
#endif

    .reg_name = m68k_ops_reg_name,
    .reg_read = m68k_ops_reg_read,
    .reg_write = m68k_ops_reg_write,
    .gdb_target = m68k_gdb_target,
#if EMU_ENABLE_TRACE
    .set_trace = m68k_ops_set_trace,
#endif
};
