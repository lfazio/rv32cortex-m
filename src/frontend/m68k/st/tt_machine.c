/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tt_machine.c - the Atari TT030 as a frontend: its memory map, the masks
 * its interrupts go through, its second MFP, and an emu_cpu_ops_t.
 *
 *   0000_0000  the ROM's first eight bytes; ST-RAM, 2, 4 or 10 MB, the
 *              first 2 KB for the supervisor alone; nothing up to 10 MB
 *   00E0_0000  the ROM, 512 KB
 *   00FA_0000  the cartridge port, empty
 *   00FF_8000  the chips
 *   0100_0000  TT-RAM, none, 4 or 16 MB, which only the processor reaches
 *   FF00_0000  the first 16 MB again, where a program built for 24 address
 *              lines finds them by a short address
 *
 * The platform's RAM is one piece: ST-RAM is the front of it.
 */

#include "tt.h"

#include "../m68k_ops.h"

#include "emu/emu_memmap.h"

#include "m68k/m68k_disasm.h"

#include <string.h>

#define ST_SPACE 0xA00000u /* what ST-RAM could be */
#define ROM 0xE00000u
#define IMAGE 0xFF000000u
#define FAST 2u /* 32 MHz, four of the bus's periods in one of 8 */

#define MB 0x100000u

enum { LEVEL_SOFT = 1, LEVEL_VME = 3, LEVEL_SCC = 5, LEVEL_MFP = 6 };

static tt_t g_tt;

tt_t *tt_of(st_t *s)
{
    (void)s;
    return &g_tt;
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

void tt_at(tt_t *t, uint32_t event, uint64_t when)
{
    uint64_t soonest = ST_NEVER;

    t->at[event] = when;
    for (uint32_t i = 0u; i < TT_EV_COUNT; i++) {
        soonest = (t->at[i] < soonest) ? t->at[i] : soonest;
    }
    st_at(t->s, ST_EV_BOARD, soonest);
}

static void tt_event(st_t *s, uint64_t when)
{
    tt_t *const t = tt_of(s);

    for (uint32_t i = 0u; i < TT_EV_COUNT; i++) {
        if (t->at[i] > when) {
            continue;
        }
        tt_at(t, i, ST_NEVER);
        switch (i) {
        case TT_EV_MFP:
            mc68901_run(&t->mfp);
            t->mfp.moved(t);
            break;
        case TT_EV_RTC:
            mc146818_run(&t->rtc);
            t->rtc.moved(t);
            break;
        case TT_EV_SCC:
            tt_scc_event(t);
            break;
        case TT_EV_SCSI:
            tt_scsi_event(t);
            break;
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/*
 * The system control unit has a mask for the motherboard's own requests
 * and one for the VME bus's, and the chips with vectors of their own are
 * behind the second. Level 3 is the VME interrupter's, a bit a program
 * sets, and goes through both (note 3 of the manual's table).
 */
static uint32_t vme_asks(const tt_t *t)
{
    return ((t->mfp_wants[0] || t->mfp_wants[1]) ? 1u << LEVEL_MFP : 0u) |
           (t->scc_wants ? 1u << LEVEL_SCC : 0u) |
           (t->asked & (1u << LEVEL_VME));
}

static void scu_moved(tt_t *t)
{
    const uint32_t vme = vme_asks(t) & t->vme_mask;
    const uint32_t three = 1u << LEVEL_VME;
    const uint32_t on = (t->asked & t->sys_mask & ~three) | (vme & ~three) |
                        (vme & t->sys_mask & three);

    for (uint32_t level = 1u; level < 8u; level++) {
        m68k_set_line(t->s->cpu, level, ((on >> level) & 1u) != 0u);
    }
}

void tt_ask(tt_t *t, uint32_t level, bool on)
{
    const uint8_t bit = (uint8_t)(1u << level);
    const uint8_t was = t->asked;

    t->asked = on ? was | bit : was & (uint8_t)~bit;
    if (t->asked != was) {
        scu_moved(t);
    }
}

void tt_scc_asks(tt_t *t, bool on)
{
    if (t->scc_wants != on) {
        t->scc_wants = on;
        scu_moved(t);
    }
}

static void mfp_wants(tt_t *t, uint32_t which, bool on)
{
    t->mfp_wants[which] = on;
    scu_moved(t);
}

static void st_mfp_irq(st_t *s, bool on)
{
    mfp_wants(tt_of(s), 1u, on);
}

/* The TT's MFP is nearer the processor than the ST's: which of the two
 * answers first, the manual does not say. */
static uint32_t tt_iack(st_t *s, uint32_t level)
{
    tt_t *const t = tt_of(s);
    uint32_t v;

    switch (level) {
    case LEVEL_SCC: /* one that gives no vector answers nothing */
        v = z85c30_iack(&t->scc);
        return (v != Z85C30_NO_VECTOR) ? v : MC68901_SPURIOUS;
    case LEVEL_MFP:
        return mc68901_iack(t->mfp_wants[0] ? &t->mfp : &s->mfp);
    case 2u: /* the video's are latches that this clears */
    case 4u:
        tt_ask(t, level, false);
        break;
    default:
        break;
    }
    return M68K_VEC_AUTO + level;
}

static uint64_t mfp_clock(void *ctx)
{
    const tt_t *const t = ctx;

    return st_mfp_clock(t->s);
}

static void mfp_irq(void *ctx, bool on)
{
    mfp_wants(ctx, 0u, on);
}

static void mfp_moved(void *ctx)
{
    tt_t *const t = ctx;

    tt_at(t, TT_EV_MFP, st_mfp_when(mc68901_next(&t->mfp)));
    tt_scc_clock(t);
}

static uint64_t rtc_clock(void *ctx)
{
    const tt_t *const t = ctx;

    return st_now(t->s);
}

static void rtc_irq(void *ctx, bool on)
{
    tt_t *const t = ctx;

    mc68901_set_input(&t->mfp, TT_LINE_RTC, !on);
}

static void rtc_moved(void *ctx)
{
    tt_t *const t = ctx;

    tt_at(t, TT_EV_RTC, mc146818_next(&t->rtc));
}

static uint8_t scu_read(const tt_t *t, uint32_t reg)
{
    switch (reg) {
    case 0x01u:
        return t->sys_mask;
    case 0x03u:
        return t->asked;
    case 0x05u:
        return (t->asked >> LEVEL_SOFT) & 1u;
    case 0x07u:
        return (t->asked >> LEVEL_VME) & 1u;
    case 0x09u:
        return t->general[0];
    case 0x0Bu:
        return t->general[1];
    case 0x0Du:
        return t->vme_mask;
    case 0x0Fu:
        return (uint8_t)vme_asks(t);
    default: /* it is selected over twice its registers */
        return 0xFFu;
    }
}

static void scu_write(tt_t *t, uint32_t reg, uint8_t v)
{
    switch (reg) {
    case 0x01u:
        t->sys_mask = v & 0xFEu;
        scu_moved(t);
        break;
    case 0x05u:
        tt_ask(t, LEVEL_SOFT, (v & 1u) != 0u);
        break;
    case 0x07u:
        tt_ask(t, LEVEL_VME, (v & 1u) != 0u);
        break;
    case 0x09u:
        t->general[0] = v;
        break;
    case 0x0Bu:
        t->general[1] = v;
        break;
    case 0x0Du:
        t->vme_mask = v & 0xFEu;
        scu_moved(t);
        break;
    default: /* the two states are read alone */
        break;
    }
}

/* ------------------------------------------------------------------ */
/* The I/O page                                                        */
/* ------------------------------------------------------------------ */

/* The switches: no DMA sound is bit 7 clear, and bit 6 clear is a floppy
 * drive of 1.44 MB. The low byte is not theirs. */
#define SWITCHES 0xBFFFu

/* The chips on the odd bytes: ones on the even, which the ST's MFP alone
 * refuses. */
typedef enum { NO_CHIP, THE_SCU, THE_CLOCK, THE_MFP } chip_t;

static chip_t odd_chip(uint32_t off)
{
    if (off >= 0x0E00u && off < 0x0E20u) {
        return THE_SCU;
    }
    if (off >= 0x0960u && off < 0x0964u) {
        return THE_CLOCK;
    }
    return (off >= 0x7A80u && off < 0x7AC0u) ? THE_MFP : NO_CHIP;
}

static uint8_t odd_read(tt_t *t, chip_t chip, uint32_t off)
{
    const uint32_t reg = (off & 0x3Fu) >> 1; /* the MFP's */

    switch (chip) {
    case THE_SCU:
        return scu_read(t, off & 0xFFu);
    case THE_CLOCK:
        return mc146818_read(&t->rtc, (off & 2u) != 0u);
    default:
        return (reg < MC68901_NREGS) ? mc68901_read(&t->mfp, reg) : 0xFFu;
    }
}

static void odd_write(tt_t *t, chip_t chip, uint32_t off, uint8_t v)
{
    const uint32_t reg = (off & 0x3Fu) >> 1;

    switch (chip) {
    case THE_SCU:
        scu_write(t, off & 0xFFu, v);
        break;
    case THE_CLOCK:
        mc146818_write(&t->rtc, (off & 2u) != 0u, v);
        break;
    default:
        if (reg < MC68901_NREGS) {
            mc68901_write(&t->mfp, reg, v);
        }
        break;
    }
}

static st_answer_t tt_read(st_t *s, uint32_t off, uint32_t size, uint32_t *out)
{
    tt_t *const t = tt_of(s);
    const chip_t chip = odd_chip(off);

    if (chip != NO_CHIP) {
        const bool heard = size == 2u || (off & 1u) != 0u;
        const uint32_t v = heard ? odd_read(t, chip, off | 1u) : 0xFFu;

        *out = (size == 2u) ? 0xFF00u | v : v;
        return ST_ANSWERED;
    }
    switch (off >> 8) {
    case 0x02u:
    case 0x04u:
    case 0x05u:
        return tt_video_read(t, off, size, out) ? ST_ANSWERED : ST_REFUSED;
    case 0x07u:
        return tt_scsi_read(t, off & 0xFFu, size, out) ? ST_ANSWERED : ST_REFUSED;
    case 0x0Cu:
        return tt_scc_read(t, off & 0xFFu, size, out) ? ST_ANSWERED : ST_REFUSED;
    case 0x12u:
        if (off >= 0x1202u) {
            return ST_REFUSED;
        }
        *out = (size == 2u)        ? SWITCHES
               : ((off & 1u) == 0u) ? SWITCHES >> 8
                                    : SWITCHES & 0xFFu;
        return ST_ANSWERED;
    default:
        return ST_NOT_MINE;
    }
}

static st_answer_t tt_write(st_t *s, uint32_t off, uint32_t size, uint32_t v)
{
    tt_t *const t = tt_of(s);
    const chip_t chip = odd_chip(off);

    if (chip != NO_CHIP) {
        if (size == 2u || (off & 1u) != 0u) {
            odd_write(t, chip, off | 1u, (uint8_t)v);
        }
        return ST_ANSWERED;
    }
    switch (off >> 8) {
    case 0x00u:
        if (off >= 2u) {
            return ST_REFUSED;
        }
        /* It says how large the chips are, and all of these are what the
         * ROM takes them for. */
        if (size == 2u || off != 0u) {
            s->memory = v & 15u;
        }
        return ST_ANSWERED;
    case 0x02u:
    case 0x04u:
    case 0x05u:
        return tt_video_write(t, off, size, v) ? ST_ANSWERED : ST_REFUSED;
    case 0x07u:
        return tt_scsi_write(t, off & 0xFFu, size, v) ? ST_ANSWERED : ST_REFUSED;
    case 0x0Cu:
        return tt_scc_write(t, off & 0xFFu, size, v) ? ST_ANSWERED : ST_REFUSED;
    case 0x12u:
        return (off < 0x1202u) ? ST_ANSWERED : ST_REFUSED;
    default:
        return ST_NOT_MINE;
    }
}

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

static void tt_board_reset(st_t *s)
{
    tt_t *const t = tt_of(s);

    t->sys_mask = 0u;
    t->vme_mask = 0u;
    t->asked = 0u;
    mc68901_reset(&t->mfp);
    mfp_moved(t);
    mc146818_reset(&t->rtc);
    tt_scsi_reset(t);
    tt_scc_reset(t);
    tt_video_reset(t);
    scu_moved(t);
}

static void tt_power_on(st_t *s)
{
    tt_t *const t = tt_of(s);

    t->s = s;
    for (uint32_t i = 0u; i < TT_EV_COUNT; i++) {
        t->at[i] = ST_NEVER;
    }
    t->general[0] = t->general[1] = 0u;
    t->mfp_wants[0] = t->mfp_wants[1] = false;
    t->scc_wants = false;
    mc68901_init(&t->mfp);
    t->mfp.clock = mfp_clock;
    t->mfp.irq = mfp_irq;
    t->mfp.moved = mfp_moved;
    t->mfp.tx = NULL;
    t->mfp.ctx = t;
    tt_scc_init(t);
    if (t->modem2) {
        s->mfp.tx = NULL;
    }
    tt_video_init(t);
    t->rtc.clock = rtc_clock;
    t->rtc.irq = rtc_irq;
    t->rtc.moved = rtc_moved;
    t->rtc.ctx = t;
    t->rtc.hz = ST_HZ;
    t->rtc.first_year = 1968u;
    mc146818_init(&t->rtc,
                  (s->io.wall_time != 0u) ? s->io.wall_time : 725846400u); /* 1993 */
    tt_scsi_init(t);
}

static bool tt_serial_ready(const st_t *s)
{
    return g_tt.modem2 ? z85c30_rx_ready(&g_tt.scc, Z85C30_B) : mc68901_rx_ready(&s->mfp);
}

static void tt_serial_rx(st_t *s, uint8_t byte)
{
    if (g_tt.modem2) {
        z85c30_rx(&g_tt.scc, Z85C30_B, byte);
    } else {
        mc68901_rx(&s->mfp, byte);
    }
}

static const st_board_t k_tt_board = {
    .read = tt_read,
    .write = tt_write,
    .reset = tt_board_reset,
    .power_on = tt_power_on,
    .event = tt_event,
    .mfp_irq = st_mfp_irq,
    .iack = tt_iack,
    .serial_ready = tt_serial_ready,
    .serial_rx = tt_serial_rx,
    .video_run = tt_video_run,
    .video_due = tt_video_due,
    .dots = tt_video_dots,
};

static const char *tt_attach(const emu_machine_io_t *io)
{
    st_t *const s = st_machine();
    char v[16];

    s->board = &k_tt_board;
    s->fast = FAST;
    s->space = ST_SPACE;
    s->io = *io;
    s->ste = true; /* its sound, and its floppy controller */
    s->blitter = false;
    s->fpu = false; /* the 68030's own, and at no address */
    g_tt.s = s;
    g_tt.modem2 = false;
    if (emu_machine_option(s->io.options, "port", v, sizeof(v))) {
        g_tt.modem2 = strcmp(v, "modem2") == 0;
        if (!g_tt.modem2 && strcmp(v, "modem1") != 0) {
            return "port is modem1 or modem2";
        }
    }
    {
        const char *const wrong = st_mmu_option(s);

        if (wrong != NULL) {
            return wrong;
        }
    }
    return st_common_options(s);
}

static void tt_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;

    m68k_ops_init(cpu, bus, coreid);
    m68020_set_model(c, M68K_MODEL_68030, M68K_FPU_68882);
    c->ext.addr_mask = UINT32_MAX;
    st_mmu(st_machine(), c);
}

static bool tt_add_devices(emu_cpu_t *cpu, emu_bus_t *bus, unsigned index)
{
    st_t *const s = st_machine();

    (void)index;
    st_core_devices(s, (m68k_cpu_t *)(void *)cpu, bus);
    return st_add_cartridge(s, 0u) && st_add_cartridge(s, IMAGE) &&
           st_add_io(s, 0x00FF8000u) && st_add_io(s, 0xFFFF8000u);
}

static void tt_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    st_t *const s = st_machine();

    m68k_cpu_reset((m68k_cpu_t *)(void *)cpu, reset_pc);
    m68k_ops_reset_backend(cpu);
    if (s->cpu != NULL) {
        st_power_on(s);
    }
}

/* The most a machine had of both that fits in `given`. */
static bool fit(st_t *s, uint32_t given)
{
    static const uint8_t k_fitted[][2] = {{10u, 16u}, {4u, 16u}, {2u, 16u},
                                          {10u, 4u},  {10u, 0u}, {4u, 4u},
                                          {2u, 4u},   {4u, 0u},  {2u, 0u}};

    for (uint32_t i = 0u; i < sizeof(k_fitted) / sizeof(k_fitted[0]); i++) {
        if (((uint32_t)k_fitted[i][0] + k_fitted[i][1]) * MB <= given) {
            s->ram_size = k_fitted[i][0] * MB;
            g_tt.fast_size = k_fitted[i][1] * MB;
            return true;
        }
    }
    return false;
}

static void tt_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    st_t *const s = st_machine();
    tt_t *const t = &g_tt;
    emu_region_t *r = emu_bus_find(s->bus, info->ram_base);
    const uint8_t *rom = NULL;
    uint32_t rom_size = 0u;
    bool ok;

    if (r == NULL || r->kind != EMU_MEM_RAM || !fit(s, r->size)) {
        c->halt_why = "an Atari TT has at least 2 MB of RAM";
        m68k_ops_halt(cpu);
        return;
    }
    s->ram = r->host;
    t->fast = s->ram + s->ram_size;
    (void)emu_bus_remove(s->bus, info->ram_base);

    r = emu_bus_find(s->bus, ROM);
    if (r != NULL && r->kind == EMU_MEM_ROM && r->size >= 8u) {
        rom = r->host;
        c->halt_why = st_no_rom(rom, r->size);
        if (c->halt_why != NULL) {
            m68k_ops_halt(cpu);
            return;
        }
        rom_size = r->size;
    }
    ok = st_map_ram(s, 0u, ST_SPACE) && st_map_ram(s, IMAGE, ST_SPACE) &&
         (t->fast_size == 0u ||
          emu_bus_add_ram(s->bus, "tt-ram", TT_FAST_BASE, t->fast, t->fast_size));
    if (rom != NULL) {
        ok = ok && emu_bus_add_rom(s->bus, "vectors", 0u, rom, 8u) &&
             emu_bus_add_rom(s->bus, "rom-image", IMAGE + ROM, rom, rom_size);
    }
    if (!ok) {
        c->halt_why = "the bus has no room for an Atari TT";
        m68k_ops_halt(cpu);
        return;
    }
    s->memory = 0u;
    if (rom != NULL) {
        (void)m68k_cpu_reset_vectors(c);
    } else {
        c->r[M68K_SP] = s->ram_size;
    }
}

static void tt_report(emu_print_fn out, void *ctx)
{
    const st_t *const s = st_machine();

    m68k_ops_report(out, ctx);
    if (s->cpu == NULL || s->ram == NULL) {
        return;
    }
    out(ctx, "-- atari tt --\n  ram ");
    m68k_out_dec(out, ctx, s->ram_size / 1024u);
    out(ctx, " + ");
    m68k_out_dec(out, ctx, g_tt.fast_size / 1024u);
    out(ctx, " KB, ");
    st_report_chips(s, out, ctx);
    out(ctx, "  hard disk sectors read ");
    m68k_out_dec(out, ctx, g_tt.scsi.read);
    out(ctx, ", written ");
    m68k_out_dec(out, ctx, g_tt.scsi.wrote);
    out(ctx, "\n");
}

/* RAM is where the largest of it is until boot has shared it out. */
static const emu_guest_map_t k_tt_map = {
    .rom_base = ROM,
    .ram_base = TT_FAST_BASE,
    .ram_max = 26u * MB,
};

const emu_cpu_ops_t atari_tt_frontend = {
    .name = "atari-tt",
    .desc = "Atari TT030 (MC68030, MC68882)",
    .nregs = M68K_NREGS,
    .ncores = 1u,
    .elf_machine = M68K_EM_68K,

    .instance = m68k_ops_instance,
    .init = tt_init,
    .reset = tt_reset,
    .boot = tt_boot,
    .run = st_run,
    .step = st_step,
    .halt = m68k_ops_halt,
    .status = m68k_ops_status,
    .select_backend = m68k_ops_select_backend,
    .guest_map = &k_tt_map,
    .attach = tt_attach,
    .add_core_devices = tt_add_devices,
    .set_time = st_set_time,
    .invalidate = m68k_ops_invalidate,
    .report = tt_report,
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
