/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_pmu.c - a Cortex-M55's performance counters, its record of errors and
 * the registers it has beside an M33's. What each event counts and how each
 * register answers is an STM32N6's (tests/armv7m-diff/pmu.c), where it can be had.
 *
 * **Instructions and cycles are counted by the number**, an instruction a cycle as
 * everywhere here, and translated code runs on. An event of an instruction or an
 * exception has each one looked at before it is run, which armv7m_tu_run does for the
 * DWT and the ETM as well: the JIT stands aside while such a counter runs.
 *
 * Counted as 0: what is of the pipeline, the memories or the caches, which there are
 * none of. Returns are all counted, where the part leaves out one that it predicted.
 */
#include "armv81m_pmu.h"

#include "armv7m/armv7m_decode.h"
#include "armv7m/armv7m_etm.h" /* armv7m_tu_matches */

#include "armv8m_tz.h"

#include <string.h>

#if ARMV81M_PMU

#define COUNTERS 8u
#define CYCLES (1u << 31)
#define ALL (CYCLES | 0xFFu)

/* PMU_CTRL */
#define CTRL_E 1u
#define CTRL_P 2u
#define CTRL_C 4u
#define CTRL_FZO (1u << 9)
#define CTRL_WRITABLE 0xA21u

/* What an instruction or an exception may have been. */
enum {
    LD,
    ST,
    EXC_TAKEN,
    EXC_RETURN,
    PC_WRITE,
    BR_IMMED,
    BR_RETURN,
    UNALIGNED,
    BR,
    LE,
    CALL_S,
    CALL_NS,
    MATCH, /* eight of the DWT's */
    MVE = MATCH + 8,
    FP,
    FP_HP,
    FP_SP,
    FP_MAC,
    INT,
    INT_MAC,
    LDST,
    MVE_LD,
    MVE_ST,
    CONTIG,
    LD_CONTIG,
    ST_CONTIG,
    NONCONTIG,
    LD_NONCONTIG,
    ST_NONCONTIG,
    MULTI,
    LD_MULTI,
    ST_MULTI,
    MVE_UNALIGNED,
    LD_UNALIGNED,
    ST_UNALIGNED,
    REDUCE,
    REDUCE_FP,
    REDUCE_INT,
    PRED, /* ...this one up to twice */
    LOOKED_FOR,

    SW_INCR = LOOKED_FOR,
    TIME, /* INST_RETIRED and CPU_CYCLES */
    CHAIN,
    NOTHING
};

static const uint16_t k_event[LOOKED_FOR] = {
    [LD] = 0x006u,           [ST] = 0x007u,           [EXC_TAKEN] = 0x009u,
    [EXC_RETURN] = 0x00Au,   [PC_WRITE] = 0x00Cu,     [BR_IMMED] = 0x00Du,
    [BR_RETURN] = 0x00Eu,    [UNALIGNED] = 0x00Fu,    [BR] = 0x021u,
    [LE] = 0x100u,           [CALL_S] = 0x114u,       [CALL_NS] = 0x115u,
    [MATCH] = 0x118u,        [MATCH + 1] = 0x119u,    [MATCH + 2] = 0x11Au,
    [MATCH + 3] = 0x11Bu,    [MATCH + 4] = 0x11Cu,    [MATCH + 5] = 0x11Du,
    [MATCH + 6] = 0x11Eu,    [MATCH + 7] = 0x11Fu,    [MVE] = 0x200u,
    [FP] = 0x204u,           [FP_HP] = 0x208u,        [FP_SP] = 0x20Cu,
    [FP_MAC] = 0x214u,       [INT] = 0x224u,          [INT_MAC] = 0x228u,
    [LDST] = 0x238u,         [MVE_LD] = 0x23Cu,       [MVE_ST] = 0x240u,
    [CONTIG] = 0x244u,       [LD_CONTIG] = 0x248u,    [ST_CONTIG] = 0x24Cu,
    [NONCONTIG] = 0x250u,    [LD_NONCONTIG] = 0x254u, [ST_NONCONTIG] = 0x258u,
    [MULTI] = 0x25Cu,        [LD_MULTI] = 0x260u,     [ST_MULTI] = 0x264u,
    [MVE_UNALIGNED] = 0x28Cu, [LD_UNALIGNED] = 0x290u, [ST_UNALIGNED] = 0x294u,
    [REDUCE] = 0x2A0u,       [REDUCE_FP] = 0x2A4u,    [REDUCE_INT] = 0x2A8u,
    [PRED] = 0x2B8u};

#define B(event) (1ull << (event))

static struct {
    uint32_t ctrl;
    uint32_t enabled; /* PMU_CNTENSET */
    uint32_t irqs;    /* PMU_INTENSET: whose overflow is a debug event */
    uint32_t over;    /* PMU_OVSSET */
    bool told;        /* one of those has overflowed, and nobody knows it yet */
    uint16_t type[COUNTERS];
    uint16_t count[COUNTERS];
    uint8_t kind[COUNTERS]; /* and what `type` is, of those above */

    /* The instruction that is about to be made. */
    uint64_t is;
    uint8_t pred;
    bool valid;
    uint32_t svc; /* where it returns to, of an SVC: made as it is taken */
    uint32_t on;  /* the counters that were, before it */

    uint32_t err_addr; /* ERRADDR0, of no error */
    uint32_t rfsr;
    uint32_t cppwr;
    uint32_t own[32];
} g;

/* ------------------------------------------------------------------ */
/* Counting                                                            */
/* ------------------------------------------------------------------ */

static uint8_t kind_of(uint32_t type)
{
    switch (type) {
    case 0x000u:
        return SW_INCR;
    case 0x008u:
    case 0x011u:
        return TIME;
    case 0x01Eu:
        return CHAIN;
    default:
        for (uint8_t i = 0u; i < LOOKED_FOR; i++) {
            if (k_event[i] == type) {
                return i;
            }
        }
        return NOTHING;
    }
}

/* Those that count, and not the cycles'; which alone do not stop the others when
 * they have overflowed. */
static uint32_t counting(void)
{
    if ((g.ctrl & CTRL_E) == 0u ||
        ((g.ctrl & CTRL_FZO) != 0u && (g.over & ~CYCLES) != 0u)) {
        return 0u;
    }
    return g.enabled & ~CYCLES;
}

static void overflows(uint32_t which)
{
    g.over |= which;
    g.told = g.told || (g.irqs & which) != 0u;
}

static void add(uint32_t i, uint32_t n)
{
    const uint32_t v = g.count[i] + n;
    const uint32_t wraps = v >> 16;

    g.count[i] = (uint16_t)v;
    if (wraps != 0u) {
        overflows(1u << i);
        if ((i & 1u) == 0u && g.kind[i + 1u] == CHAIN &&
            ((g.enabled >> (i + 1u)) & 1u) != 0u) {
            add(i + 1u, wraps);
        }
    }
}

bool armv81m_pmu_watches(bool on)
{
    const uint32_t which = on ? counting() : 0u;

    for (uint32_t i = 0u; i < COUNTERS; i++) {
        if (((which >> i) & 1u) != 0u && g.kind[i] < LOOKED_FOR) {
            return true;
        }
    }
    return false;
}

bool armv81m_pmu_times(void)
{
    const uint32_t which = counting();

    for (uint32_t i = 0u; i < COUNTERS; i++) {
        if (((which >> i) & 1u) != 0u && g.kind[i] == TIME) {
            return true;
        }
    }
    return false;
}

/* Of those that count the time, has one an interrupt? A chained counter's is its first
 * half's moment. */
static uint32_t timed(void)
{
    const uint32_t which = counting();
    uint32_t has = 0u;

    for (uint32_t i = 0u; i < COUNTERS; i++) {
        if (((which >> i) & 1u) != 0u && g.kind[i] == TIME &&
            ((g.irqs >> i) & ((i & 1u) == 0u ? 3u : 1u)) != 0u) {
            has |= 1u << i;
        }
    }
    return has | (armv81m_pmu_cycles() ? g.irqs & CYCLES : 0u);
}

bool armv81m_pmu_alarms(void)
{
    return timed() != 0u;
}

uint32_t armv81m_pmu_until(uint32_t cyccnt)
{
    const uint32_t which = timed();
    uint32_t n = 0x40000000u;

    if ((which & CYCLES) != 0u && cyccnt != 0u && 0u - cyccnt < n) {
        n = 0u - cyccnt;
    }
    for (uint32_t i = 0u; i < COUNTERS; i++) {
        if (((which >> i) & 1u) != 0u && 0x10000u - g.count[i] < n) {
            n = 0x10000u - g.count[i];
        }
    }
    return n;
}

bool armv81m_pmu_overflowed(void)
{
    const bool told = g.told;

    g.told = false;
    return told;
}

bool armv81m_pmu_cycles(void)
{
    return (g.ctrl & CTRL_E) != 0u && (g.enabled & CYCLES) != 0u;
}

void armv81m_pmu_went(uint32_t n, bool wrapped)
{
    while (n != 0u && armv81m_pmu_times()) { /* frozen where the first of them wraps */
        const uint32_t which = counting();
        uint32_t step = n;

        for (uint32_t i = 0u; i < COUNTERS && (g.ctrl & CTRL_FZO) != 0u; i++) {
            if (((which >> i) & 1u) != 0u && g.kind[i] == TIME &&
                step > 0x10000u - g.count[i]) {
                step = 0x10000u - g.count[i];
            }
        }
        for (uint32_t i = 0u; i < COUNTERS; i++) {
            if (((which >> i) & 1u) != 0u && g.kind[i] == TIME) {
                add(i, step);
            }
        }
        n -= step;
    }
    if (wrapped && armv81m_pmu_cycles()) {
        overflows(CYCLES);
    }
}

/* Of a store with a reservation that there is not, no store is made. */
static bool refused(const armv7m_cpu_t *c, uint32_t w, uint32_t w1)
{
    return !c->excl_open && ((w & 0xFFF0u) == 0xE840u ||
                             ((w & 0xFFF0u) == 0xE8C0u && (w1 & 0x40u) != 0u));
}

static void tell(uint32_t on, uint64_t is, uint32_t pred)
{
    for (uint32_t i = 0u; i < COUNTERS; i++) {
        if (((on >> i) & 1u) != 0u && g.kind[i] < LOOKED_FOR) {
            add(i, g.kind[i] == PRED ? pred : (uint32_t)(is >> g.kind[i]) & 1u);
        }
    }
}

/* ------------------------------------------------------------------ */
/* What an instruction is                                              */
/* ------------------------------------------------------------------ */

static uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

static uint64_t if_unaligned(uint32_t addr, uint32_t size)
{
    return (addr & (size - 1u)) != 0u ? B(UNALIGNED) : 0u;
}

/* A vector's: each half of it is an access, of `half` bytes. The part says it of
 * eight that are not at a multiple of that, and of fewer only where they do not go
 * past twice their size. */
static bool vector_unaligned(uint32_t addr, uint32_t half)
{
    return (addr & (half - 1u)) != 0u && (half == 8u || (addr & half) == 0u);
}

static uint64_t vector_access(const armv7m_cpu_t *c, uint32_t w, const mve_insn_t *d)
{
    const bool store = bit(w, 20) == 0u;
    uint64_t is = B(MVE) | B(LDST) | (store ? B(ST) | B(MVE_ST) : B(LD) | B(MVE_LD));
    bool unaligned = false;

    if (bit(w, 21) != 0u &&
        (d->row->op == MVE_VLDRVW || d->row->op == MVE_VLDRVD ||
         d->row->op == MVE_VSTRVW || d->row->op == MVE_VSTRVD)) {
        return B(MVE); /* by a vector of addresses, written back: as the part has it */
    }
    switch (d->row->op) {
    case MVE_VLDRX:
    case MVE_VSTRX:
    case MVE_VLDRC:
    case MVE_VSTRC: {
        const bool widens = d->row->op == MVE_VLDRX || d->row->op == MVE_VSTRX;
        const uint32_t ms = !widens ? d->lane : (d->row->flags & F_WH) != 0u;
        const uint32_t imm = (w & 0x7Fu) << ms;
        uint32_t addr = c->r[(w >> 16) & (widens ? 7u : 15u)];

        if (bit(w, 24) != 0u) {
            addr = bit(w, 23) != 0u ? addr + imm : addr - imm;
        }
        unaligned = vector_unaligned(addr, 8u >> (d->lane - ms));
        is |= B(CONTIG) | (store ? B(ST_CONTIG) : B(LD_CONTIG));
        break;
    }
    case MVE_VLD2:
    case MVE_VLD4:
    case MVE_VST2:
    case MVE_VST4:
        unaligned = vector_unaligned(c->r[(w >> 16) & 15u], 8u);
        is |= B(CONTIG) | B(MULTI) |
              (store ? B(ST_CONTIG) | B(ST_MULTI) : B(LD_CONTIG) | B(LD_MULTI));
        break;
    default:
        is |= B(NONCONTIG) | (store ? B(ST_NONCONTIG) : B(LD_NONCONTIG));
        break;
    }
    if (unaligned) {
        is |= B(UNALIGNED) | B(MVE_UNALIGNED) |
              (store ? B(ST_UNALIGNED) : B(LD_UNALIGNED));
    }
    return is;
}

/* How many halves of a vector something keeps an instruction from. */
static uint8_t halves(uint32_t mask)
{
    return (uint8_t)(((mask & 0xFFu) != 0xFFu) + ((mask & 0xFF00u) != 0xFF00u));
}

static uint64_t vector(const armv7m_cpu_t *c, uint32_t w, const mve_insn_t *d)
{
    const uint64_t floats = B(MVE) | B(FP) | (d->lane == 1u ? B(FP_HP) : B(FP_SP));
    const uint64_t ints = B(MVE) | B(INT);

    g.pred = halves(armv81m_mve_mask(c));
    switch (d->row->op) {
    case MVE_VLDRX:
    case MVE_VSTRX:
    case MVE_VLDRC:
    case MVE_VSTRC:
    case MVE_VLDRG:
    case MVE_VSTRG:
    case MVE_VLDRD:
    case MVE_VSTRD:
    case MVE_VLDRVW:
    case MVE_VLDRVD:
    case MVE_VSTRVW:
    case MVE_VSTRVD:
    case MVE_VLD2:
    case MVE_VLD4:
    case MVE_VST2:
    case MVE_VST4:
        g.pred = 0u;
        return vector_access(c, w, d);

    case MVE_VPST:
    case MVE_VMOVQG: /* a lane to a general register */
    case MVE_VMOVRR:
    case MVE_VMOVQQ:
        g.pred = 0u;
        return B(MVE);
    case MVE_VMOVGQ: /* and the other way, which leaves the rest of it */
        g.pred = 2u;
        return B(MVE);
    case MVE_VMULLP:
    case MVE_VMOVN:
    case MVE_VPSEL:
    case MVE_VPNOT:
    case MVE_VCTP:
        return B(MVE);

    case MVE_VCVTSH:
    case MVE_VCVTHS:
        return B(MVE) | B(FP) | B(FP_HP);
    case MVE_VMULF:
    case MVE_VFMA:
    case MVE_VFMS:
    case MVE_VCMLA:
    case MVE_VCMUL:
    case MVE_VFMAR:
    case MVE_VFMASR:
        return floats | B(FP_MAC);
    case MVE_VMAXNMV:
    case MVE_VMAXNMAV:
    case MVE_VMINNMV:
    case MVE_VMINNMAV:
        return floats | B(REDUCE) | B(REDUCE_FP);
    case MVE_VADDF:
    case MVE_VSUBF:
    case MVE_VABDF:
    case MVE_VMAXNM:
    case MVE_VMINNM:
    case MVE_VCADDF:
    case MVE_VABSF:
    case MVE_VNEGF:
    case MVE_VRINT:
    case MVE_VCVTI:
    case MVE_VCVTD:
    case MVE_VCVTFX:
    case MVE_VMAXNMA:
    case MVE_VMINNMA:
    case MVE_VCMPF:
        return floats;

    case MVE_VQDMLADH: /* which write every other lane */
    case MVE_VQRDMLADH:
    case MVE_VQDMLSDH:
    case MVE_VQRDMLSDH:
        g.pred = 2u;
        return ints | B(INT_MAC);
    case MVE_VMUL:
    case MVE_VQDMULH:
    case MVE_VQRDMULH:
    case MVE_VQDMULL:
    case MVE_VMULL:
    case MVE_VMULH:
    case MVE_VRMULH:
    case MVE_VMLAS: /* and VMLA is none, says the part */
    case MVE_VQDMLAH:
    case MVE_VQRDMLAH:
    case MVE_VQDMLASH:
    case MVE_VQRDMLASH:
    case MVE_VRMLALDAVH: /* nor does this reduce anything */
        return ints | B(INT_MAC);
    case MVE_VMLADAV:
    case MVE_VMLALDAV:
        return ints | B(INT_MAC) | B(REDUCE) | B(REDUCE_INT);
    case MVE_VADDV:
    case MVE_VADDLV:
    case MVE_VABAV:
    case MVE_VMAXV:
    case MVE_VMAXAV:
    case MVE_VMINV:
    case MVE_VMINAV:
        return ints | B(REDUCE) | B(REDUCE_INT);
    case MVE_VSHLLI: { /* by 0 it is VMOVL */
        const uint32_t imm = (w >> 16) & 0x1Fu;

        return (imm & (imm >= 16u ? 15u : 7u)) != 0u ? ints : B(MVE);
    }
    default:
        return ints;
    }
}

/* ARMv8.1-M's loops (armv81m.c), and the branches it can tell in advance. */
static uint64_t loop(const armv7m_cpu_t *c, uint32_t w, uint32_t w1)
{
    const uint32_t left = c->r[ARMV7M_LR];
    const uint32_t size = (w >> 4) & 3u;

    if ((w & 0x0780u) != 0u) { /* BF and its kin */
        return B(BR);
    }
    if ((w & 0x4Fu) == 0x0Fu) {
        if ((w1 & 0x2000u) != 0u) { /* LCTP */
            return B(BR) | B(PC_WRITE);
        }

        const bool again = size == 0u   ? left > 1u
                           : size == 1u ? left > (16u >> armv81m_ltpsize(c))
                                        : true;

        return again ? B(BR) | B(PC_WRITE) | B(LE) : B(BR);
    }
    return (w1 & 0x2000u) == 0u && c->r[w & 15u] == 0u /* WLS, past the loop */
               ? B(BR) | B(PC_WRITE)
               : B(BR);
}

/* A branch, made or not. */
static uint64_t branch(bool made, uint64_t is, bool returns)
{
    return is | B(BR) | (returns ? B(BR_RETURN) : 0u) | (made ? B(PC_WRITE) : 0u);
}

/* One that loads the pc, and `others` beside it. Made, the part sees that it is a load
 * or a return only where there are two of them. */
static uint64_t popped(bool made, uint32_t others, bool returns)
{
    const bool seen = (others & (others - 1u)) != 0u;

    return branch(made, made && seen ? B(LD) : 0u, returns && (!made || seen));
}

static uint64_t narrow(const armv7m_cpu_t *c, uint32_t w, bool done)
{
    if ((w & 0xF000u) == 0xD000u && (w & 0x0E00u) != 0x0E00u) {
        return branch(armv7m_cond_holds(c, (w >> 8) & 15u), B(BR_IMMED), false);
    }
    if ((w & 0xF500u) == 0xB100u) {
        return branch((c->r[w & 7u] == 0u) != (bit(w, 11) != 0u), B(BR_IMMED), false);
    }
    if ((w & 0xF800u) == 0xE000u) {
        return branch(done, B(BR_IMMED), false);
    }
    if ((w & 0xFF00u) == 0x4700u) { /* BX and BLX */
        uint64_t is = branch(done, 0u, (w & 0xF8u) == 0x70u);

#if ARMV8M_TZ_ANY
        if (done && (w & 0x84u) == 0x84u && armv7m_is_tz(c) && c->secure &&
            (c->r[(w >> 3) & 15u] & 1u) == 0u) {
            is |= B(CALL_NS);
        }
#endif
        return is;
    }
    if ((w & 0xFD87u) == 0x4487u) { /* ADD and MOV to the pc */
        return branch(done, 0u, (w & 0xFF78u) == 0x4670u);
    }
    if ((w & 0xFF00u) == 0xBD00u) {
        return popped(done, w & 0xFFu, true);
    }
    if (!done) {
        return 0u;
    }
    const uint32_t rn = c->r[(w >> 3) & 7u];
    const uint64_t which = bit(w, 11) != 0u ? B(LD) : B(ST);

    switch (w >> 12) {
    case 0x4u: /* of these the literal's alone is left */
        return bit(w, 11) != 0u ? B(LD) : 0u;
    case 0x5u: {
        static const uint8_t k_size[8] = {4u, 2u, 1u, 1u, 4u, 2u, 1u, 2u};
        const uint32_t op = (w >> 9) & 7u;

        return if_unaligned(rn + c->r[(w >> 6) & 7u], k_size[op]) |
               (op < 3u ? B(ST) : B(LD));
    }
    case 0x6u: /* the offset is a multiple of what is loaded */
        return if_unaligned(rn, 4u) | which;
    case 0x8u:
        return if_unaligned(rn, 2u) | which;
    case 0x7u:
    case 0x9u:
    case 0xCu:
        return which;
    case 0xBu: /* PUSH and POP */
        return (w & 0x0600u) == 0x0400u ? which : 0u;
    default:
        return 0u;
    }
}

/* LDR, STR and their kin of bytes and halfwords. */
static uint64_t single(const armv7m_cpu_t *c, uint32_t w, uint32_t w1)
{
    const uint32_t size = 1u << ((w >> 5) & 3u);
    const uint32_t rn = w & 15u;
    uint32_t addr = c->r[rn];

    if ((w1 >> 12) == 15u) {
        return bit(w, 8) != 0u ? 0u : B(LD); /* PLI, and PLD */
    }
    if (rn == 15u) {
        addr = w1 & 0xFFFu; /* from a multiple of 4 */
    } else if (bit(w, 7) != 0u) {
        addr += w1 & 0xFFFu;
    } else if (bit(w1, 11) == 0u) {
        addr += c->r[w1 & 15u] << ((w1 >> 4) & 3u);
    } else if (bit(w1, 10) != 0u) {
        addr = bit(w1, 9) != 0u ? addr + (w1 & 0xFFu) : addr - (w1 & 0xFFu);
    }
    return if_unaligned(addr, size) | ((w & 0x10u) != 0u ? B(LD) : B(ST));
}

static uint64_t wide(const armv7m_cpu_t *c, uint32_t w, uint32_t w1, bool done)
{
    if (armv81m_claims(w, w1)) {
        const mve_insn_t d = armv81m_mve_decode(w << 16 | w1);

        if (d.row != NULL) {
            return vector(c, w << 16 | w1, &d); /* VCTP is among the loops */
        }
    }
    if ((w & 0xF800u) == 0xF000u && (w1 & 0xD001u) == 0xC001u) {
        return loop(c, w, w1);
    }
    if ((w & 0xF800u) == 0xF000u && (w1 & 0x8000u) != 0u) {
        if ((w1 & 0x1000u) != 0u) { /* B and BL */
            return branch(done, B(BR_IMMED), false);
        }
        if ((w & 0x0380u) != 0x0380u) {
            return branch(armv7m_cond_holds(c, (w >> 6) & 15u), B(BR_IMMED), false);
        }
        if (w == 0xF3BFu && (w1 & 0xFFF0u) == 0x8F60u && done) { /* ISB */
            return branch(true, B(BR_IMMED), false);
        }
        return 0u;
    }
    if ((w & 0xFFF0u) == 0xE8D0u && (w1 & 0xFFE0u) == 0xF000u) { /* TBB */
        return branch(done, done ? B(LD) : 0u, false);
    }
    if ((w & 0xFF70u) == 0xF850u && (w1 >> 12) == 15u) {
        return popped(done, 0u, (w & 15u) == 13u && (w1 & 0x0F00u) == 0x0B00u);
    }
    if ((w & 0xFFDFu) == 0xE89Fu) { /* CLRM */
        return 0u;
    }
    if ((w & 0xFE50u) == 0xE810u && (w1 & 0x8000u) != 0u) {
        return popped(done, w1 & 0x7FFFu, (w & 0x2Fu) == 0x2Du);
    }
    if (!done) {
        return 0u;
    }
    if (w == 0xE97Fu && w1 == 0xE97Fu) { /* SG */
#if ARMV8M_TZ_ANY
        if (armv7m_is_tz(c) && !c->secure) {
            return B(CALL_S);
        }
#endif
        return 0u;
    }
    if ((w & 0xFFF0u) == 0xE840u && (w1 & 0xF03Fu) == 0xF000u) { /* TT */
        return B(LD);
    }
    if ((w & 0xFE00u) == 0xE800u) {
        return bit(w, 4) != 0u ? B(LD) : refused(c, w, w1) ? 0u : B(ST);
    }
    if ((w & 0xFE00u) == 0xF800u) {
        return single(c, w, w1);
    }
    if ((w & 0xFE00u) == 0xEC00u && (w & 0xFFE0u) != 0xEC40u &&
        (w & 0xFFBFu) != 0xEC9Fu) { /* not VMOV of two, nor VSCCLRM */
        return bit(w, 4) != 0u ? B(LD) : B(ST);
    }
    return 0u;
}

static bool code_at(const armv7m_cpu_t *c, uint32_t at, uint16_t *w)
{
    uint32_t v = 0u;

    /* Where there may be code: a device is not to be read for it. */
    if (at >= 0xA0000000u || (at >> 29) == 2u ||
        emu_bus_read(c->bus, at, 2u, &v) != EMU_FAULT_NONE) {
        return false;
    }
    *w = (uint16_t)v;
    return true;
}

void armv81m_pmu_next(const armv7m_cpu_t *c, uint32_t pc)
{
    const uint32_t it = armv7m_it_get(c->xpsr);
    const bool done = (it & 15u) == 0u || armv7m_cond_holds(c, it >> 4);
    uint16_t w = 0u;
    uint16_t w1 = 0u;

    g.is = 0u;
    g.pred = 0u;
    g.svc = 0u;
    g.on = counting();
    g.valid = code_at(c, pc, &w);
    if (!g.valid) {
        return;
    }
    if (armv7m_insn_len(w) == 2u) {
        g.is = narrow(c, w, done);
        g.svc = (w & 0xFF00u) == 0xDF00u ? pc + 2u : 0u;
    } else if (code_at(c, pc + 2u, &w1)) {
        (void)armv8m_canonical(&w, &w1);
        g.is = wide(c, w, w1, done);
    }
    g.is |= (uint64_t)armv7m_tu_matches(pc) << MATCH;
}

void armv81m_pmu_matched(uint32_t which)
{
    tell(g.on, (uint64_t)which << MATCH, 0u);
}

void armv81m_pmu_made(const armv7m_cpu_t *c)
{
    if (g.valid) {
        g.valid = false;
#if ARMV8M_TZ_ANY
        if (!c->secure) { /* an SG where there is no gate */
            g.is &= ~B(CALL_S);
        }
#else
        (void)c;
#endif
        tell(g.on, g.is, g.pred);
    }
}

void armv81m_pmu_exception(const armv7m_cpu_t *c, uint32_t what, uint32_t from)
{
    if (what == ARMV7M_TU_ENTER) {
        const bool svc = g.valid && g.svc != 0u && g.svc == from;

        if (svc) {
            armv81m_pmu_made(c);
        }
        tell(counting(), B(EXC_TAKEN), 0u);
        if (svc) {
            return; /* and nothing else is, this time */
        }
    } else if (what == ARMV7M_TU_EXIT) {
        tell(counting(), B(EXC_RETURN), 0u);
    }
    armv81m_pmu_next(c, c->r[ARMV7M_PC]); /* what is made now, and not what was to be */
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static bool secure(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    return armv7m_is_tz(c) && c->secure;
#else
    (void)c;
    return false;
#endif
}

/* From the Non-secure state, which reads zeros unless faults are its own. */
static bool hidden(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    return armv7m_is_tz(c) && !c->secure && !TZ_BFHFNMINS(c);
#else
    (void)c;
    return false;
#endif
}

static uint32_t id_register(uint32_t r)
{
    static const uint8_t k_id[12] = {0x04u, 0u, 0u,    0u,    0x22u, 0xBDu,
                                     0x0Bu, 0u, 0x0Du, 0x90u, 0x05u, 0xB1u};

    switch (r) {
    case 0xFB8u: /* AUTHSTATUS */
        return 0x00FF00FFu;
    case 0xFBCu: /* DEVARCH, and DEVTYPE */
        return 0x47700A06u;
    case 0xFCCu:
        return 0x16u;
    default:
        return r >= 0xFD0u ? k_id[(r - 0xFD0u) >> 2] : 0u;
    }
}

/* No error is ever on record. */
static uint32_t record_read(const armv7m_cpu_t *c, uint32_t r)
{
    if (r == 0xFC8u) { /* ERRDEVID: there is one record, and who may not know of it */
        return 1u;
    }
    if (hidden(c)) {
        return 0u;
    }
    return r == 0x000u ? 0x101u : r == 0x018u ? g.err_addr : 0u;
}

uint32_t armv81m_pmu_read(const armv7m_cpu_t *c, uint32_t r, uint32_t cyccnt)
{
    if (r >= ARMV81M_RAS_PAGE) {
        return record_read(c, r - ARMV81M_RAS_PAGE);
    }
    r -= ARMV81M_PMU_PAGE;
    if (r < 4u * COUNTERS) {
        return g.count[r >> 2];
    }
    if (r >= 0x400u && r < 0x400u + 4u * COUNTERS) {
        return g.type[(r - 0x400u) >> 2];
    }
    switch (r) {
    case 0x07Cu:
        return cyccnt;
    case 0xC00u:
    case 0xC20u:
        return g.enabled;
    case 0xC40u:
    case 0xC60u:
        return g.irqs;
    case 0xC80u:
    case 0xCC0u:
        return g.over;
    case 0xE00u: /* TYPE: eight counters of 16 bits, and one of 32 */
        return 0x00A05F08u;
    case 0xE04u:
        return g.ctrl;
    default:
        return id_register(r);
    }
}

static void increment(uint32_t which)
{
    which &= counting();
    for (uint32_t i = 0u; i < COUNTERS; i++) {
        if (((which >> i) & 1u) != 0u && g.kind[i] == SW_INCR) {
            add(i, 1u);
        }
    }
}

void armv81m_pmu_write(const armv7m_cpu_t *c, uint32_t r, uint32_t v, uint32_t *cyccnt)
{
    if (r >= ARMV81M_RAS_PAGE) {
        if (r == ARMV81M_RAS_PAGE + 0x018u && !hidden(c)) {
            g.err_addr = v;
        }
        return;
    }
    r -= ARMV81M_PMU_PAGE;
    if (r < 4u * COUNTERS) {
        g.count[r >> 2] = (uint16_t)v;
        return;
    }
    if (r >= 0x400u && r < 0x400u + 4u * COUNTERS) {
        g.type[(r - 0x400u) >> 2] = (uint16_t)v;
        g.kind[(r - 0x400u) >> 2] = kind_of(v & 0xFFFFu);
        return;
    }
    switch (r) {
    case 0x07Cu:
        *cyccnt = v;
        break;
    case 0xC00u:
        g.enabled |= v & ALL;
        break;
    case 0xC20u:
        g.enabled &= ~v;
        break;
    case 0xC40u:
        g.irqs |= v & ALL;
        break;
    case 0xC60u:
        g.irqs &= ~v;
        break;
    case 0xC80u:
        g.over &= ~v;
        break;
    case 0xCA0u:
        increment(v);
        break;
    case 0xCC0u:
        g.over |= v & ALL;
        break;
    case 0xE04u:
        g.ctrl = v & CTRL_WRITABLE;
        if ((v & CTRL_P) != 0u) {
            memset(g.count, 0, sizeof(g.count));
        }
        if ((v & CTRL_C) != 0u) {
            *cyccnt = 0u;
        }
        break;
    default:
        break;
    }
}

/* ---- the System Control Space's ---- */

#define SCS_CPPWR 0x00Cu
#define SCS_RFSR 0xF04u

/* Of CPPWR a coprocessor has a bit, and a second one that the Secure state alone
 * sees, by which it keeps the first from the other. Coprocessor 11's are 10's. */
#define CPPWR_BOTH(v) ((((v) >> 20) & 3u) * 0x00500000u)

static uint32_t cppwr_mask(const armv7m_cpu_t *c)
{
    return secure(c) ? 0x00F00000u : 0x00500000u & ~(g.cppwr >> 1);
}

bool armv81m_scs_read(const armv7m_cpu_t *c, uint32_t r, uint32_t *out)
{
    if (r == SCS_CPPWR) {
        *out = g.cppwr & cppwr_mask(c);
    } else if (r == SCS_RFSR) {
        *out = hidden(c) ? 0u : g.rfsr;
    } else {
        return false;
    }
    return true;
}

bool armv81m_scs_write(const armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    if (r == SCS_CPPWR) {
        const uint32_t mask = cppwr_mask(c);

        g.cppwr = CPPWR_BOTH((g.cppwr & ~mask) | (v & mask));
    } else if (r == SCS_RFSR) {
        if (!hidden(c)) {
            g.rfsr = v & 0x7FFF0003u;
        }
    } else {
        return false;
    }
    return true;
}

/* ---- and the Cortex-M55's own page ---- */

enum { SECURE_ONLY, FAULTS_OWN, ANYBODY }; /* who reads other than zeros */

/* What can be written is kept, and nothing comes of it: there are no caches, error
 * banks or gates to the tightly coupled memories, whose sizes are the N6's. */
static const struct {
    uint16_t at;
    uint8_t who;
    uint32_t reset;
    uint32_t writable;
} k_own[] = {
    {0x000u, FAULTS_OWN, 0x0001300Au, 0x0001301Cu},  /* MSCR */
    {0x004u, FAULTS_OWN, 0x00000165u, 0x000003FFu},  /* PFCR */
    {0x010u, FAULTS_OWN, 0x00000039u, 1u},           /* ITCMCR */
    {0x014u, FAULTS_OWN, 0x00000041u, 1u},           /* DTCMCR */
    {0x018u, FAULTS_OWN, 0x00000007u, 0u},           /* PAHBCR */
    {0x100u, SECURE_ONLY, 0u, 0xC001BFFFu},          /* IEBR0, IEBR1 */
    {0x104u, SECURE_ONLY, 0u, 0xC001BFFFu},
    {0x110u, SECURE_ONLY, 0u, 0xC003DFFFu},          /* DEBR0, DEBR1 */
    {0x114u, SECURE_ONLY, 0u, 0xC003DFFFu},
    {0x120u, SECURE_ONLY, 0u, 0xDFFFFFFFu},          /* TEBR0, TEBR1 */
    {0x128u, SECURE_ONLY, 0u, 0xDFFFFFFFu},
    {0x210u, SECURE_ONLY, 0u, 0xC0001FFDu},          /* DCAICLR, DCADCLR */
    {0x214u, SECURE_ONLY, 0u, 0x40007FFDu},
    {0x300u, FAULTS_OWN, 0x00000333u, 0x00000333u},  /* CPDLPSTATE, DPDLPSTATE */
    {0x304u, FAULTS_OWN, 0x00000003u, 0x00000003u},
    {0x480u, FAULTS_OWN, 0x00000002u, 0u},           /* EVENTMASKA */
    {0x500u, SECURE_ONLY, 0x00000003u, 0x00000003u}, /* ITGU_CTRL, _CFG and LUTs */
    {0x504u, SECURE_ONLY, 0x80000605u, 0u},
    {0x510u, SECURE_ONLY, 0u, 0xFFFFFFFFu},
    {0x514u, SECURE_ONLY, 0u, 0xFFFFFFFFu},
    {0x600u, SECURE_ONLY, 0x00000003u, 0x00000003u}, /* DTGU's */
    {0x604u, SECURE_ONLY, 0x80000705u, 0u},
    {0x610u, SECURE_ONLY, 0u, 0xFFFFFFFFu},
    {0x614u, SECURE_ONLY, 0u, 0xFFFFFFFFu},
    {0x618u, SECURE_ONLY, 0u, 0xFFFFFFFFu},
    {0x61Cu, SECURE_ONLY, 0u, 0xFFFFFFFFu},
    {0x700u, ANYBODY, 0u, 0x0000007Fu},              /* CFGINFOSEL */
};
#define OWN (sizeof(k_own) / sizeof(k_own[0]))

_Static_assert(OWN <= sizeof(g.own) / sizeof(g.own[0]), "room for each");

static uint32_t own_index(const armv7m_cpu_t *c, uint32_t at)
{
    for (uint32_t i = 0u; i < OWN; i++) {
        if (k_own[i].at == at) {
            const bool seen = k_own[i].who == ANYBODY     ? true
                              : k_own[i].who == FAULTS_OWN ? !hidden(c)
                                                           : secure(c);

            return seen ? i : OWN;
        }
    }
    return OWN;
}

static emu_fault_t own_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    const armv7m_cpu_t *const c = (const armv7m_cpu_t *)ctx;
    const uint32_t i = own_index(c, off & ~3u);

    if (!c->access_priv) {
        return EMU_FAULT_LOAD;
    }
    *out = i < OWN ? g.own[i] >> (8u * (off & 3u)) : 0u;
    if (size < 4u) {
        *out &= (1u << (8u * size)) - 1u;
    }
    return EMU_FAULT_NONE;
}

static emu_fault_t own_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    const armv7m_cpu_t *const c = (const armv7m_cpu_t *)ctx;
    const uint32_t i = own_index(c, off & ~3u);

    if (!c->access_priv) {
        return EMU_FAULT_STORE;
    }
    if (i < OWN) { /* of a part of it, the rest is written as 0 */
        const uint32_t w = k_own[i].writable;
        const uint32_t v = size == 4u ? val : val & ((1u << (8u * size)) - 1u);

        g.own[i] = (k_own[i].reset & ~w) | ((v << (8u * (off & 3u))) & w);
    }
    return EMU_FAULT_NONE;
}

const struct emu_dev_ops armv81m_own_ops = {
    .read = own_read,
    .write = own_write,
};

void armv81m_pmu_reset(void)
{
    memset(&g, 0, sizeof(g));
    for (uint32_t i = 0u; i < OWN; i++) {
        g.own[i] = k_own[i].reset;
    }
}

void armv81m_pmu_reset_again(void)
{
    g.valid = false;
    g.cppwr = 0u;
    for (uint32_t i = 0u; i < OWN; i++) {
        if (k_own[i].at < 0x100u || k_own[i].at >= 0x200u) { /* not the error banks */
            g.own[i] = k_own[i].reset;
        }
    }
}

#endif /* ARMV81M_PMU */
