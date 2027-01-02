/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv6m_mtb.c - the Micro Trace Buffer of a Cortex-M0+: where the program went,
 * written into the guest's own RAM. From CoreSight MTB-M0+'s manual (ARM DDI 0486B),
 * whose sections are the ones named here; docs/trace.md.
 *
 * A packet is two words, one each time the pc goes anywhere but to the next
 * instruction: where from and where to, with two bits in the lowest places that an
 * instruction's address leaves (2.3.1). Between two of them the program went in a
 * line, so whoever has its code has every instruction.
 *
 * **There is no board behind this one**, as there is none behind the core. Where the
 * manual leaves something open, the choice:
 *
 *   - a branch that goes to the instruction behind it has its packet. The manual
 *     says that the pc changes "non-sequentially", and of the signal that says so
 *     that sequential is "non-branching" (A.5). A reader loses nothing either way;
 *   - the part may be built with or without user and privileged access told apart
 *     (1.5). Without: MASTER's RAMPRIV and SFRWPRIV read as zero;
 *   - nothing is connected to TSTART and TSTOP;
 *   - a system's reset resets it (2.2.1 lets a part keep it through one);
 *   - HALTREQ stops the core when a debugger is there, as the signal that it is does,
 *     and the instruction that reached the watermark is the last one made.
 */

#include "armv7m/armv7m_cpu.h"

#if ARMV6M_MTB

#include "emu/emu_bus.h"

#include <string.h>

/* 3.4 */
#define POSITION 0x0u
#define WRAP (1u << 2)
#define MASTER 0x4u
#define EN (1u << 31)
#define HALTREQ (1u << 9)
#define TSTOPEN (1u << 6)
#define TSTARTEN (1u << 5)
#define MASK 0x1Fu
#define FLOW 0x8u
#define AUTOHALT (1u << 1)
#define AUTOSTOP (1u << 0)
#define BASE 0xCu

/* The RAM that it writes, every Cortex-M0+'s; and the table, two pages on. */
#define SRAM 0x20000000u
#define ROM_TABLE 0x2000u

/* ------------------------------------------------------------------ */
/* The buffer                                                          */
/* ------------------------------------------------------------------ */

/* AWIDTH: the bits of an address within the RAM, all of which has to be there. */
static uint32_t awidth(const armv7m_cpu_t *c)
{
    const emu_region_t *const r = emu_bus_find(c->bus, SRAM);
    const uint32_t size = r != NULL && r->base == SRAM ? r->size : 0u;

    return size < 16u ? 4u : 31u - (uint32_t)__builtin_clz(size);
}

/* POINTER's bits, and WATERMARK's. */
static uint32_t pointer(const armv7m_cpu_t *c)
{
    return ((1u << awidth(c)) - 1u) & ~7u;
}

/* What the core is to ask for, and whether it asks at all. */
static void look(armv7m_cpu_t *c)
{
    const bool on = (c->mtb.master & EN) != 0u;

    c->tu.exceptions = on;
    c->tu.watch = on || ((c->mtb.master & HALTREQ) != 0u && c->mtb.debugger);
    c->tu.aside = c->tu.watch;
    c->jit_blocked = c->tu.watch;
    c->mtb.on = c->mtb.on && on;
}

/* POINTER at the watermark: for as long as it is, whatever brought either there. */
static void flows(armv7m_cpu_t *c)
{
    armv6m_mtb_t *const m = &c->mtb;

    if (((m->position ^ m->flow) & ~7u) == 0u) {
        if ((m->flow & AUTOSTOP) != 0u) {
            m->master &= ~EN;
        }
        if ((m->flow & AUTOHALT) != 0u) {
            m->master |= HALTREQ;
        }
    }
    look(c);
}

static void word(armv7m_cpu_t *c, uint32_t addr, uint32_t v)
{
    if (emu_bus_write(c->bus, addr, 4u, v) == EMU_FAULT_NONE) {
        armv7m_wrote(c, addr);
    }
}

static void packet(armv7m_cpu_t *c, uint32_t from, bool atomic, uint32_t to)
{
    armv6m_mtb_t *const m = &c->mtb;
    const uint32_t most = awidth(c) - 4u;
    const uint32_t mask = (m->master & MASK) < most ? (m->master & MASK) : most;
    const uint32_t within = (16u << mask) - 1u;
    const uint32_t at = m->position & ~7u;
    const uint32_t next = (at + 8u) & within;

    if ((m->master & EN) == 0u) {
        return;
    }
    word(c, SRAM + at, (from & ~1u) | (atomic ? 1u : 0u));
    word(c, SRAM + at + 4u, (to & ~1u) | (m->start ? 1u : 0u));
    m->start = false;
    m->position = (at & ~within) | next | (m->position & WRAP) | (next == 0u ? WRAP : 0u);
    flows(c);
}

/* ------------------------------------------------------------------ */
/* Where the program goes                                              */
/* ------------------------------------------------------------------ */

static void comes_to(armv7m_cpu_t *c, uint32_t pc)
{
    c->mtb.at = pc;
    c->mtb.made = false;
    c->mtb.hw = 0u;
    c->mtb.w1 = 0u;
    if (armv7m_fetch_probe(c, pc, &c->mtb.hw) && armv7m_insn_len(c->mtb.hw) == 4u) {
        (void)armv7m_fetch_probe(c, pc + 2u, &c->mtb.w1);
    }
}

/* Does this one branch, where the next instruction is where it has gone? */
static bool branches(const armv7m_cpu_t *c)
{
    const uint32_t hw = c->mtb.hw;

    if ((hw & 0xF000u) == 0xD000u) { /* B<cond>; 0xE and 0xF are UDF and SVC */
        const uint32_t cond = (hw >> 8) & 0xFu;

        return cond < 0xEu && armv7m_cond_holds(c, cond);
    }
    return (hw & 0xF800u) == 0xE000u ||                             /* B               */
           ((hw & 0xF800u) == 0xF000u && (c->mtb.w1 & 0xD000u) == 0xD000u) || /* BL    */
           (hw & 0xFF00u) == 0x4700u ||                             /* BX, BLX         */
           ((hw & 0xFD00u) == 0x4400u && (hw & 0x87u) == 0x87u) ||  /* ADD, MOV to pc  */
           (hw & 0xFF00u) == 0xBD00u;                               /* POP with pc     */
}

void armv6m_mtb_from(armv7m_cpu_t *c, uint32_t pc)
{
    armv6m_mtb_t *const m = &c->mtb;

    m->from = pc;
    m->entering = true;
    m->made = pc != m->at;
}

void armv6m_mtb_exception(armv7m_cpu_t *c, uint32_t what)
{
    armv6m_mtb_t *const m = &c->mtb;
    const uint32_t pc = c->r[ARMV7M_PC];
    const bool made = m->made;

    if (what == ARMV7M_TU_ENTER) {
        /* With no frame made it is from the return of the one before, whose second
         * packet says "where execution commences". */
        packet(c, m->entering ? m->from : m->at, true, pc);
    } else if (what == ARMV7M_TU_RETURN) {
        packet(c, m->at, true, pc);
    } else {
        return;
    }
    m->entering = false;
    comes_to(c, pc);
    m->made = made;
}

emu_run_reason_t armv6m_mtb_run(armv7m_cpu_t *c, uint32_t budget, uint32_t *retired)
{
    armv6m_mtb_t *const m = &c->mtb;
    emu_run_reason_t why = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    c->tu.watching = true;
    if (m->on && m->at != c->r[ARMV7M_PC]) {
        packet(c, m->at, true, c->r[ARMV7M_PC]); /* a debugger has moved it */
    }
    while (done < budget && c->tu.watch && why == EMU_RUN_BUDGET) {
        uint32_t n = 0u;

        comes_to(c, c->r[ARMV7M_PC]);
        why = armv7m_run(c, 1u, &n);
        done += n;
        if (n != 0u && !m->made && why != EMU_RUN_HALTED) {
            const uint32_t pc = c->r[ARMV7M_PC];

            if (pc != m->at + armv7m_insn_len(m->hw) || branches(c)) {
                packet(c, m->at, false, pc);
            }
        }
        m->at = c->r[ARMV7M_PC];
        m->on = (m->master & EN) != 0u;
        if (why == EMU_RUN_BUDGET && m->debugger && (m->master & HALTREQ) != 0u) {
            why = EMU_RUN_BREAKPOINT;
        }
        if (n == 0u) {
            break; /* it does not run at all */
        }
    }
    c->tu.watching = false;
    if (done < budget && !c->tu.watch && why == EMU_RUN_BUDGET) {
        uint32_t n = 0u;

        why = armv7m_run(c, budget - done, &n); /* and no longer has to be */
        done += n;
    }
    if (retired != NULL) {
        *retired = done;
    }
    return why;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

void armv6m_mtb_reset(armv7m_cpu_t *c)
{
    const bool there = c->mtb.debugger;

    memset(&c->mtb, 0, sizeof(c->mtb));
    c->mtb.debugger = there;
    look(c);
}

void armv6m_mtb_debugger(armv7m_cpu_t *c, bool there)
{
    c->mtb.debugger = there;
    look(c);
}

/* The top of a page: what a debugger knows a component by (Table 3-2). */
static uint32_t id_of(uint32_t off)
{
    switch (off) {
    case 0xFB8u:
        return 0xFu; /* AUTHSTATUS: DBGEN and NIDEN high */
    case 0xFBCu:
        return 0x47700A31u; /* DEVARCH */
    case 0xFCCu:
        return 0x31u; /* DEVTYPE */
    case 0xFD0u:
        return 0x04u; /* PID4, and then PID0 on */
    case 0xFE0u:
        return 0x32u;
    case 0xFE4u:
        return 0xB9u;
    case 0xFE8u:
        return 0x1Bu;
    case 0xFF0u: /* CID */
        return 0x0Du;
    case 0xFF4u:
        return 0x90u;
    case 0xFF8u:
        return 0x05u;
    case 0xFFCu:
        return 0xB1u;
    default:
        return 0u;
    }
}

/* The table, of one entry: how far it is from here to the buffer's registers, in bits
 * 31:12, and that it is there. Of no maker's: it is no part's. */
static uint32_t table(uint32_t off)
{
    switch (off) {
    case 0u:
        return (0u - ROM_TABLE) | 3u;
    case 0xFCCu:
        return 1u; /* MEMTYPE: the system's memory is on this bus */
    case 0xFF0u:
        return 0x0Du;
    case 0xFF4u:
        return 0x10u;
    case 0xFF8u:
        return 0x05u;
    case 0xFFCu:
        return 0xB1u;
    default:
        return 0u;
    }
}

static emu_fault_t mtb_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    const armv7m_cpu_t *const c = (const armv7m_cpu_t *)ctx;

    if (size != 4u || (off >= 0x1000u && off < ROM_TABLE)) {
        return EMU_FAULT_LOAD; /* "use only word size", and nothing in between */
    }
    if (off >= ROM_TABLE) {
        *out = table(off - ROM_TABLE);
        return EMU_FAULT_NONE;
    }
    switch (off) {
    case POSITION:
        *out = c->mtb.position;
        break;
    case MASTER:
        *out = c->mtb.master;
        break;
    case FLOW:
        *out = c->mtb.flow;
        break;
    case BASE:
        *out = SRAM;
        break;
    default:
        *out = id_of(off);
        break;
    }
    return EMU_FAULT_NONE;
}

static emu_fault_t mtb_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)ctx;
    armv6m_mtb_t *const m = &c->mtb;

    if (size != 4u || (off >= 0x1000u && off < ROM_TABLE)) {
        return EMU_FAULT_STORE;
    }
    if (armv7m_tu_waits(c)) {
        return EMU_FAULT_STORE; /* and again, by itself: what is behind it is traced */
    }
    switch (off) {
    case POSITION:
        m->position = v & (pointer(c) | WRAP);
        break;
    case MASTER:
        m->start = (m->start || (m->master & EN) == 0u) && (v & EN) != 0u;
        m->master = v & (EN | HALTREQ | TSTOPEN | TSTARTEN | MASK);
        break;
    case FLOW:
        m->flow = v & (pointer(c) | AUTOHALT | AUTOSTOP);
        break;
    default:
        return EMU_FAULT_NONE;
    }
    flows(c);
    return EMU_FAULT_NONE;
}

const struct emu_dev_ops armv6m_mtb_ops = {
    .read = mtb_read,
    .write = mtb_write,
};

#endif /* ARMV6M_MTB */
