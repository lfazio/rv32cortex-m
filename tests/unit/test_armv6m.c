/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv6m.c - the Cortex-M0+, which is the ARMv7-M frontend's sources
 * asked for less (armv7m_is_v6).
 *
 * There is no such part here to ask, as there was an M7, an M33 and an M55
 * for the others. What stands in for one is the manual's own tables (ARM
 * DDI 0419E), written out below as tables and not as the conditions the
 * frontend has: every encoding there is against A5.2 and A5.3, every
 * register of the System Control Space against B3, every lockup against
 * Table B1-7. And ARMv7-M's interpreter, which was held against its part:
 * what both cores have, they do alike.
 */

#include "tests.h"

#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_decode.h"
#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"
#include "emu/emu_gdb.h"
#include "emu/emu_jit.h"

#include <string.h>

#define RAM 0x20000000u
#define RAM_SIZE 0x10000u
#define CODE (RAM + 0x1000u)
#define HANDLER (RAM + 0x2000u) /* a B to itself, each vector's */
#define HARD (RAM + 0x2100u)    /* but HardFault's, which has its own */
#define SCS 0xE000E000u

extern const emu_cpu_ops_t armv6m_frontend;
#if EMU_GUEST_ARCH_ARMV7M
extern const emu_cpu_ops_t armv7m_frontend;
#endif

static uint8_t g_ram[RAM_SIZE];
static emu_bus_t g_bus;
static armv7m_cpu_t g_cpu;

static void put32(uint32_t at, uint32_t v)
{
    memcpy(&g_ram[at - RAM], &v, 4u);
}

static uint32_t get32(uint32_t at)
{
    uint32_t v;

    memcpy(&v, &g_ram[at - RAM], 4u);
    return v;
}

static void put16(uint32_t at, uint16_t v) { memcpy(&g_ram[at - RAM], &v, 2u); }

/* A core out of reset in RAM that is all its own, about to run at CODE. */
static armv7m_cpu_t *start_as(const emu_cpu_ops_t *ops)
{
    armv7m_cpu_t *const c = &g_cpu;

    memset(g_ram, 0, sizeof(g_ram));
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", RAM, g_ram, RAM_SIZE));
    ops->init((emu_cpu_t *)(void *)c, &g_bus, 0u);
    CHECK(ops->add_core_devices((emu_cpu_t *)(void *)c, &g_bus, 0u));
    for (uint32_t v = 1u; v < 48u; v++) {
        put32(RAM + 4u * v, HANDLER | 1u);
    }
    put32(RAM + 4u * 3u, HARD | 1u);
    put16(HANDLER, 0xE7FEu);
    put16(HARD, 0xE7FEu);
    c->vtor = RAM;
    c->r[ARMV7M_SP] = RAM + 0x8000u;
    c->msp = RAM + 0x8000u;
    c->psp = RAM + 0x9000u;
    c->r[ARMV7M_LR] = CODE + 0x101u;
    c->r[ARMV7M_PC] = CODE;
    return c;
}

static armv7m_cpu_t *start(void) { return start_as(&armv6m_frontend); }

static uint32_t step(armv7m_cpu_t *c, uint32_t n)
{
    uint32_t retired = 0u;

    (void)armv7m_run(c, n, &retired);
    return retired;
}

/* BX LR at HANDLER, where the core is, and the return it makes, which the
 * next step begins with: a NOP at `to`, where that goes. */
static void step_back(armv7m_cpu_t *c, uint32_t to)
{
    put16(HANDLER, 0x4770u);
    put16(to, 0xBF00u);
    (void)step(c, 2u);
}

/* ------------------------------------------------------------------ */
/* Which encodings there are                                           */
/* ------------------------------------------------------------------ */

/*
 * A5.2's tables, a line each: what bits, what they are, and which operation
 * this tree calls it. RUNS is an instruction, NONE is UNDEFINED, and OPEN is
 * UNPREDICTABLE: a choice, on which the two decoders have to agree and the
 * manual has nothing to say. The first line that matches is the one, so an
 * exception stands above its rule.
 */
enum { RUNS, NONE, OPEN };

typedef struct {
    uint16_t mask, bits;
    uint8_t what;
    uint8_t op;
} row_t;

#define OP(x) (uint8_t)ARMV7M_OP_##x

static const row_t k_a5_2[] = {
    /* A5-2: shift by an immediate, add, subtract, move, compare. */
    {0xFFC0u, 0x0000u, RUNS, OP(MOV)},
    {0xF800u, 0x0000u, RUNS, OP(LSL)},
    {0xF800u, 0x0800u, RUNS, OP(LSR)},
    {0xF800u, 0x1000u, RUNS, OP(ASR)},
    {0xFA00u, 0x1800u, RUNS, OP(ADD)}, /* register and three bits */
    {0xFA00u, 0x1A00u, RUNS, OP(SUB)},
    {0xF800u, 0x2000u, RUNS, OP(MOV)},
    {0xF800u, 0x2800u, RUNS, OP(CMP)},
    {0xF800u, 0x3000u, RUNS, OP(ADD)},
    {0xF800u, 0x3800u, RUNS, OP(SUB)},
    /* A5-3: data processing. */
    {0xFFC0u, 0x4000u, RUNS, OP(AND)},
    {0xFFC0u, 0x4040u, RUNS, OP(EOR)},
    {0xFFC0u, 0x4080u, RUNS, OP(LSL)},
    {0xFFC0u, 0x40C0u, RUNS, OP(LSR)},
    {0xFFC0u, 0x4100u, RUNS, OP(ASR)},
    {0xFFC0u, 0x4140u, RUNS, OP(ADC)},
    {0xFFC0u, 0x4180u, RUNS, OP(SBC)},
    {0xFFC0u, 0x41C0u, RUNS, OP(ROR)},
    {0xFFC0u, 0x4200u, RUNS, OP(TST)},
    {0xFFC0u, 0x4240u, RUNS, OP(RSB)},
    {0xFFC0u, 0x4280u, RUNS, OP(CMP)},
    {0xFFC0u, 0x42C0u, RUNS, OP(CMN)},
    {0xFFC0u, 0x4300u, RUNS, OP(ORR)},
    {0xFFC0u, 0x4340u, RUNS, OP(MUL)},
    {0xFFC0u, 0x4380u, RUNS, OP(BIC)},
    {0xFFC0u, 0x43C0u, RUNS, OP(MVN)},
    /* A5-4: the high registers, and branches to one. */
    {0xFFFFu, 0x44FFu, OPEN, 0u},      /* ADD pc, pc                */
    {0xFF00u, 0x4400u, RUNS, OP(ADD)},
    {0xFFC0u, 0x4500u, OPEN, 0u},      /* CMP of two low ones       */
    {0xFF78u, 0x4578u, OPEN, 0u},      /* CMP with the pc as Rm     */
    {0xFF87u, 0x4587u, OPEN, 0u},      /* and as Rn                 */
    {0xFF00u, 0x4500u, RUNS, OP(CMP)},
    {0xFF00u, 0x4600u, RUNS, OP(MOV)},
    {0xFF78u, 0x4778u, OPEN, 0u},      /* BX pc, BLX pc             */
    {0xFF87u, 0x4700u, RUNS, OP(BX)},
    {0xFF87u, 0x4780u, RUNS, OP(BLX)},
    {0xFF00u, 0x4700u, OPEN, 0u},      /* with bits that should be 0 */
    {0xF800u, 0x4800u, RUNS, OP(LDR)},
    /* A5-5: one load or store. */
    {0xFE00u, 0x5000u, RUNS, OP(STR)},
    {0xFE00u, 0x5200u, RUNS, OP(STRH)},
    {0xFE00u, 0x5400u, RUNS, OP(STRB)},
    {0xFE00u, 0x5600u, RUNS, OP(LDRSB)},
    {0xFE00u, 0x5800u, RUNS, OP(LDR)},
    {0xFE00u, 0x5A00u, RUNS, OP(LDRH)},
    {0xFE00u, 0x5C00u, RUNS, OP(LDRB)},
    {0xFE00u, 0x5E00u, RUNS, OP(LDRSH)},
    {0xF800u, 0x6000u, RUNS, OP(STR)},
    {0xF800u, 0x6800u, RUNS, OP(LDR)},
    {0xF800u, 0x7000u, RUNS, OP(STRB)},
    {0xF800u, 0x7800u, RUNS, OP(LDRB)},
    {0xF800u, 0x8000u, RUNS, OP(STRH)},
    {0xF800u, 0x8800u, RUNS, OP(LDRH)},
    {0xF800u, 0x9000u, RUNS, OP(STR)},
    {0xF800u, 0x9800u, RUNS, OP(LDR)},
    {0xF800u, 0xA000u, RUNS, OP(ADR)},
    {0xF800u, 0xA800u, RUNS, OP(ADD)},
    /* A5-6: "other encodings in this space are UNDEFINED". */
    {0xFF80u, 0xB000u, RUNS, OP(ADD)},
    {0xFF80u, 0xB080u, RUNS, OP(SUB)},
    {0xFFC0u, 0xB200u, RUNS, OP(SXTH)},
    {0xFFC0u, 0xB240u, RUNS, OP(SXTB)},
    {0xFFC0u, 0xB280u, RUNS, OP(UXTH)},
    {0xFFC0u, 0xB2C0u, RUNS, OP(UXTB)},
    {0xFFFFu, 0xB400u, OPEN, 0u},      /* PUSH of nothing           */
    {0xFE00u, 0xB400u, RUNS, OP(PUSH)},
    {0xFFFFu, 0xB662u, RUNS, OP(CPSIE)},
    {0xFFFFu, 0xB672u, RUNS, OP(CPSID)},
    {0xFFE0u, 0xB660u, OPEN, 0u},      /* bits 3:0 are not 0010     */
    {0xFFC0u, 0xBA00u, RUNS, OP(REV)},
    {0xFFC0u, 0xBA40u, RUNS, OP(REV16)},
    {0xFFC0u, 0xBAC0u, RUNS, OP(REVSH)},
    {0xFFFFu, 0xBC00u, OPEN, 0u},
    {0xFE00u, 0xBC00u, RUNS, OP(POP)},
    {0xFF00u, 0xBE00u, RUNS, OP(BKPT)},
    /* A5-7: hints, and where IT is not. */
    {0xFFFFu, 0xBF10u, RUNS, OP(YIELD)},
    {0xFFFFu, 0xBF20u, RUNS, OP(WFE)},
    {0xFFFFu, 0xBF30u, RUNS, OP(WFI)},
    {0xFFFFu, 0xBF40u, RUNS, OP(SEV)},
    {0xFF0Fu, 0xBF00u, RUNS, OP(NOP)}, /* and those not allocated   */
    {0xF000u, 0xB000u, NONE, 0u},
    {0xF8FFu, 0xC000u, OPEN, 0u},
    {0xF8FFu, 0xC800u, OPEN, 0u},
    {0xF800u, 0xC000u, RUNS, OP(STM)},
    {0xF800u, 0xC800u, RUNS, OP(LDM)},
    /* A5-8. */
    {0xFF00u, 0xDE00u, NONE, 0u},
    {0xFF00u, 0xDF00u, RUNS, OP(SVC)},
    {0xF000u, 0xD000u, RUNS, OP(BCC)},
    {0xF800u, 0xE000u, RUNS, OP(B)},
};

/* And A5.3's, over a pair. MSR's and MRS's should-be bits, registers 13 and
 * 15, and a special register this core has not, are UNPREDICTABLE. */
static uint8_t a5_3(uint16_t w0, uint16_t w1, uint8_t *op)
{
    static const uint8_t k_special[] = {0u, 1u, 2u, 3u, 5u, 6u, 7u, 8u, 9u,
                                        16u, 20u};
    const uint32_t op1 = (w0 >> 4) & 0x7Fu;
    const uint32_t op2 = (w1 >> 12) & 7u;

    if ((w0 >> 11) != 0x1Eu || (w1 & 0x8000u) == 0u) {
        return NONE;
    }
    if ((op2 & 5u) == 5u) {
        *op = OP(BL);
        return RUNS;
    }
    if ((op2 & 5u) != 0u) {
        return NONE;
    }
    if ((op1 >> 1) == 0x1Cu || (op1 >> 1) == 0x1Fu) {
        const bool msr = (op1 >> 1) == 0x1Cu;
        const uint32_t r = msr ? (w0 & 15u) : ((w1 >> 8) & 15u);
        const bool should = msr ? (op1 & 1u) == 0u && (w1 & 0x2F00u) == 0x0800u
                                : (w0 & 0x1Fu) == 0x0Fu && (w1 & 0x2000u) == 0u;

        if (op2 == 2u && op1 == 0x7Fu) {
            return NONE; /* UDF */
        }
        *op = msr ? OP(MSR) : OP(MRS);
        if (should && r != 13u && r != 15u) {
            for (unsigned i = 0u; i < sizeof(k_special); i++) {
                if ((w1 & 0xFFu) == k_special[i]) {
                    return RUNS;
                }
            }
        }
        return OPEN;
    }
    if (op1 == 0x3Bu) {
        const uint32_t which = (w1 >> 4) & 15u;

        if (which < 4u || which > 6u) {
            return NONE;
        }
        *op = which == 4u ? OP(DSB) : which == 5u ? OP(DMB) : OP(ISB);
        return (w0 & 15u) == 15u && (w1 & 0x2F00u) == 0x0F00u ? RUNS : OPEN;
    }
    return NONE;
}

/* True if one step of it raised UNDEFINSTR, which this core keeps to
 * itself: the handler is told of a HardFault and no more. */
static bool undefined_to_interp(uint16_t w0, uint16_t w1)
{
    armv7m_cpu_t *const c = &g_cpu;

    armv7m_reset_state(c);
    c->bus = &g_bus;
    c->state = EMU_STATE_RUNNING;
    c->vtor = RAM;
    for (uint32_t r = 0u; r < 13u; r++) {
        c->r[r] = RAM + 0x4000u;
    }
    c->r[ARMV7M_SP] = RAM + 0x8000u;
    c->r[ARMV7M_LR] = CODE + 0x101u;
    c->r[ARMV7M_PC] = CODE;
    put16(CODE, w0);
    put16(CODE + 2u, w1);
    (void)step(c, 1u);
    return (c->cfsr & (1u << 16)) != 0u;
}

typedef struct {
    uint32_t n, runs, none, open, wrong;
} tally_t;

static void ask(uint16_t w0, uint16_t w1, uint8_t what, uint8_t op, tally_t *t)
{
    armv7m_insn_t d;
    bool dec;
    bool run;

    armv6m_decode(w0, w1, &d);
    dec = d.op == ARMV7M_OP_UNDEF || d.op == ARMV7M_OP_UDF;
    run = undefined_to_interp(w0, w1);
    t->n++;
    t->runs += what == RUNS;
    t->none += what == NONE;
    t->open += what == OPEN;
    if (dec != run || (what != OPEN && dec != (what == NONE)) ||
        (what == RUNS && d.op != op) || d.len != (armv7m_is_32bit(w0) ? 4u : 2u)) {
        if (t->wrong++ < 8u) {
            printf("    armv6m %04x %04x: decoder %s, interpreter %s, the manual "
                   "%s\n", w0, w1, armv7m_op_name(d.op), run ? "UNDEFINED" : "runs",
                   what == RUNS ? armv7m_op_name(op) : what == NONE ? "UNDEFINED"
                                                                    : "open");
        }
    }
}

static void test_encodings(void)
{
    tally_t narrow = {0u, 0u, 0u, 0u, 0u};
    tally_t wide = {0u, 0u, 0u, 0u, 0u};

    (void)start();
    for (uint32_t w = 0u; w < 0xE800u; w++) {
        const row_t *r = NULL;

        for (unsigned i = 0u; i < sizeof(k_a5_2) / sizeof(k_a5_2[0]); i++) {
            if ((w & k_a5_2[i].mask) == k_a5_2[i].bits) {
                r = &k_a5_2[i];
                break;
            }
        }
        CHECK(r != NULL);
        if (r == NULL) {
            continue;
        }
        ask((uint16_t)w, 0u, r->what, r->op, &narrow);
    }
    CHECK_EQ(narrow.wrong, 0u);
    CHECK_EQ(narrow.n, 0xE800u);
    /*
     * How many there are of each, counted by hand from the tables:
     * UNDEFINED are UDF's 256, IT's 240, and of 1011's other lines B1, B3,
     * B9 and BB (CBZ, CBNZ), B7 and B8, 256 each, B600-B65F, B680-B6FF and
     * BA80-BABF.
     */
    CHECK_EQ(narrow.none, 256u + 240u + 6u * 256u + 96u + 128u + 64u);

    /*
     * Of the second halfwords all, for the first ones that name an
     * instruction by theirs, and a spread for each of the others.
     */
    for (uint32_t w0 = 0xE800u; w0 <= 0xFFFFu; w0++) {
        const bool all = w0 == 0xF000u || (w0 & 0xFFF0u) == 0xF380u ||
                         w0 == 0xF3AFu || (w0 & 0xFFF0u) == 0xF3B0u ||
                         w0 == 0xF3EFu || w0 == 0xF3FFu || w0 == 0xF7FFu;
        const uint32_t step_by = all ? 7u : 499u;

        for (uint32_t k = w0 % step_by; k <= 0xFFFFu; k += step_by) {
            uint8_t op = 0u;
            const uint8_t what = a5_3((uint16_t)w0, (uint16_t)k, &op);

            ask((uint16_t)w0, (uint16_t)k, what, op, &wide);
        }
    }
    CHECK_EQ(wide.wrong, 0u);
    CHECK(wide.runs > 70000u && wide.none > 1000000u && wide.open > 20000u);
}

#if EMU_GUEST_ARCH_ARMV7M
/*
 * What both cores have they do alike, to every register, flag and byte:
 * each sixteen-bit encoding of this one, thrice, on registers that are
 * small numbers, addresses and noise -- on ARMv7-M with its UNALIGN_TRP set,
 * which here is always. A store to nowhere is the one difference: refused
 * at once here, and retired there with a BusFault pending behind it.
 */
static void test_as_armv7m(void)
{
    /* Each its RAM, of which an instruction here reaches the 5 KB that a
     * register points into and what is about the stack. */
    static const uint32_t k_from[2] = {0x4000u, 0x7E00u};
    static const uint32_t k_len[2] = {0x1100u, 0x0620u};
    static uint8_t ram[2][RAM_SIZE];
    static uint8_t fill[0x1100];
    static emu_bus_t bus[2];
    static armv7m_cpu_t cpu[2];
    uint32_t ran = 0u;
    uint32_t stores = 0u;
    uint32_t differ = 0u;
    uint32_t seed = 0x2545F491u;

    for (unsigned v7 = 0u; v7 < 2u; v7++) {
        const emu_cpu_ops_t *const ops = v7 != 0u ? &armv7m_frontend
                                                  : &armv6m_frontend;

        (void)start_as(ops);
        memcpy(ram[v7], g_ram, RAM_SIZE);
        emu_bus_init(&bus[v7]);
        CHECK(emu_bus_add_ram(&bus[v7], "ram", RAM, ram[v7], RAM_SIZE));
        ops->init((emu_cpu_t *)(void *)&cpu[v7], &bus[v7], 0u);
    }
    for (uint32_t i = 0u; i < sizeof(fill); i++) {
        fill[i] = (uint8_t)(i * 37u + (i >> 8));
    }
    for (uint32_t w = 0u; w < 3u * 0xE800u; w++) {
        const uint16_t w0 = (uint16_t)(w % 0xE800u);
        const uint32_t kind = w / 0xE800u;
        uint32_t regs[13];
        armv7m_insn_t d;
        bool same;

        armv6m_decode(w0, 0u, &d);
        if (d.op == ARMV7M_OP_UNDEF) {
            continue;
        }
        for (uint32_t r = 0u; r < 13u; r++) {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            regs[r] = kind == 0u   ? RAM + 0x4000u + (seed & 0xFFCu)
                      : kind == 1u ? (seed & 4u) != 0u
                                         ? seed & 0x3Fu
                                         : RAM + 0x4000u + (seed & 0xFFFu)
                                   : seed;
        }
        for (unsigned v7 = 0u; v7 < 2u; v7++) {
            armv7m_cpu_t *const c = &cpu[v7];

            armv7m_reset_state(c);
            c->state = EMU_STATE_RUNNING;
            c->access_priv = true;
            c->vtor = RAM;
            c->ccr |= 1u << 3;
            memcpy(c->r, regs, sizeof(regs));
            c->msp = c->r[ARMV7M_SP] = RAM + 0x8000u;
            c->r[ARMV7M_LR] = CODE + 0x101u;
            c->r[ARMV7M_PC] = CODE;
            c->xpsr = (c->xpsr & 0x0FFFFFFFu) | (seed >> 3) << 28;
            for (unsigned i = 0u; i < 2u; i++) {
                memcpy(&ram[v7][k_from[i]], fill, k_len[i]);
            }
            memcpy(&ram[v7][CODE - RAM], &w0, 2u);
            (void)step(c, 1u);
        }
        const armv7m_cpu_t *const c6 = &cpu[0];
        const armv7m_cpu_t *const c7 = &cpu[1];
        const bool later = armv7m_is_pending(c7, 3u) || armv7m_is_pending(c7, 5u);

        if (later) {
            same = (c6->xpsr & 0x1FFu) == 3u && (c7->xpsr & 0x1FFu) == 0u;
        } else {
            same = c6->state == c7->state && memcmp(c6->r, c7->r, sizeof(c6->r)) == 0 &&
                   ((c6->xpsr ^ c7->xpsr) & 0xF10001FFu) == 0u;
            for (unsigned i = 0u; i < 2u; i++) {
                same = same && memcmp(&ram[0][k_from[i]], &ram[1][k_from[i]],
                                      k_len[i]) == 0;
            }
        }
        ran += (c6->xpsr & 0x1FFu) == 0u;
        stores += later;
        if (!same && differ++ < 8u) {
            printf("    armv6m %04x: pc %08x against %08x, exception %u against "
                   "%u\n", w0, c6->r[ARMV7M_PC], c7->r[ARMV7M_PC],
                   c6->xpsr & 0x1FFu, c7->xpsr & 0x1FFu);
        }
    }
    CHECK_EQ(differ, 0u);
    CHECK(ran > 90000u && stores > 1000u);
}
#endif

/* ------------------------------------------------------------------ */
/* The System Control Space                                            */
/* ------------------------------------------------------------------ */

static uint32_t scs(uint32_t off)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK(emu_bus_read(&g_bus, SCS + off, 4u, &v) == EMU_FAULT_NONE);
    return v;
}

static void scs_set(uint32_t off, uint32_t v)
{
    CHECK(emu_bus_write(&g_bus, SCS + off, 4u, v) == EMU_FAULT_NONE);
}

/*
 * What each reads out of reset, and once it has had all ones written to it
 * and then all noughts. All the rest of the 4 KB is nought whatever is
 * written. Three are asked apart: AIRCR, which wants its key, ICSR and the
 * enables.
 */
static void test_registers(void)
{
    static const struct {
        uint16_t off;
        uint32_t reset, ones, noughts;
    } k_regs[] = {
        {0x010u, 0x00000000u, 0x00000007u, 0u},          /* SYST_CSR    */
        {0x014u, 0x00000000u, 0x00FFFFFFu, 0u},          /* SYST_RVR    */
        {0x018u, 0x00000000u, 0x00000000u, 0u},          /* SYST_CVR    */
        {0x400u, 0u, 0xC0C0C0C0u, 0u},                   /* IPR0-IPR7   */
        {0x404u, 0u, 0xC0C0C0C0u, 0u},
        {0x408u, 0u, 0xC0C0C0C0u, 0u},
        {0x40Cu, 0u, 0xC0C0C0C0u, 0u},
        {0x410u, 0u, 0xC0C0C0C0u, 0u},
        {0x414u, 0u, 0xC0C0C0C0u, 0u},
        {0x418u, 0u, 0xC0C0C0C0u, 0u},
        {0x41Cu, 0u, 0xC0C0C0C0u, 0u},
        {0xD00u, 0x410CC601u, 0x410CC601u, 0x410CC601u}, /* CPUID       */
        {0xD08u, 0u, 0xFFFFFF80u, 0u},                   /* VTOR        */
        {0xD10u, 0u, 0x00000016u, 0u},                   /* SCR         */
        {0xD14u, 0x00000208u, 0x00000208u, 0x00000208u}, /* CCR         */
        {0xD1Cu, 0u, 0xC0000000u, 0u},                   /* SHPR2       */
        {0xD20u, 0u, 0xC0C00000u, 0u},                   /* SHPR3       */
        {0xD90u, 0x00000800u, 0x00000800u, 0x00000800u}, /* MPU_TYPE    */
        {0xD94u, 0u, 0x00000007u, 0u},                   /* MPU_CTRL    */
        {0xDA0u, 0u, 0x1707FF3Fu, 0u},                   /* MPU_RASR    */
    };
    armv7m_cpu_t *c;
    uint32_t seen = 0u;

    for (uint32_t off = 0u; off < 0x1000u; off += 4u) {
        unsigned i;

        if (off == 0x008u || off == 0x01Cu || off == 0x100u || off == 0x180u ||
            off == 0x200u || off == 0x280u || off == 0xD04u || off == 0xD0Cu ||
            off == 0xD98u || off == 0xD9Cu) {
            continue; /* below; ACTLR and SYST_CALIB are the part's own */
        }
        c = start();
        c->vtor = 0u;
        for (i = 0u; i < sizeof(k_regs) / sizeof(k_regs[0]); i++) {
            if (k_regs[i].off == off) {
                seen++;
                break;
            }
        }
        const bool is = i < sizeof(k_regs) / sizeof(k_regs[0]);

        if (scs(off) != (is ? k_regs[i].reset : 0u)) {
            printf("    armv6m: %03x reads %08x at reset\n", off, scs(off));
            CHECK(false);
        }
        scs_set(off, 0xFFFFFFFFu);
        if (scs(off) != (is ? k_regs[i].ones : 0u)) {
            printf("    armv6m: %03x reads %08x after ones\n", off, scs(off));
            CHECK(false);
        }
        scs_set(off, 0u);
        CHECK_EQ(scs(off), is ? k_regs[i].noughts : 0u);
    }
    CHECK_EQ(seen, sizeof(k_regs) / sizeof(k_regs[0]));

    /* The MPU's eight regions, each its own, on no less than 256 bytes. */
    c = start();
    for (uint32_t r = 0u; r < 8u; r++) {
        scs_set(0xD98u, r);
        CHECK_EQ(scs(0xD98u), r);
        scs_set(0xD9Cu, 0xFFFFFFE0u - (r << 12));
        scs_set(0xDA0u, 0x03000011u + (r << 1));
    }
    for (uint32_t r = 0u; r < 8u; r++) {
        scs_set(0xD98u, r);
        CHECK_EQ(scs(0xD9Cu), (0xFFFFFF00u - (r << 12)) | r);
        CHECK_EQ(scs(0xDA0u), 0x03000011u + (r << 1));
    }
    /* RBAR names its region when VALID says so. */
    scs_set(0xD9Cu, 0x20000300u | 0x10u | 5u);
    CHECK_EQ(scs(0xD98u), 5u);
    CHECK_EQ(scs(0xD9Cu), 0x20000305u);

    /* 32 interrupts: set and cleared by ones, each pair of registers one
     * thing read twice; and there is no second word. */
    c = start();
    scs_set(0x100u, 0x80000001u);
    scs_set(0x100u, 0x00000100u);
    CHECK_EQ(scs(0x100u), 0x80000101u);
    scs_set(0x180u, 0x00000001u);
    CHECK_EQ(scs(0x180u), 0x80000100u);
    c->primask = 1u;
    scs_set(0x200u, 0xC0000000u);
    CHECK_EQ(scs(0x280u), 0xC0000000u);
    CHECK_EQ(scs(0xD04u), 1u << 22 | (16u + 31u) << 12); /* 30 is not enabled */
    scs_set(0x280u, 0x80000000u);
    CHECK_EQ(scs(0x200u), 0x40000000u);
    armv6m_frontend.set_irq((emu_cpu_t *)(void *)c, 31u, true);
    CHECK_EQ(scs(0x200u), 0xC0000000u);
    armv6m_frontend.set_irq((emu_cpu_t *)(void *)c, 32u, true); /* no such */
    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        CHECK_EQ(c->pending[w], w == 1u ? 0xC000u : 0u);
    }

    /* AIRCR: nothing without the key, and no PRIGROUP with it. */
    c = start();
    scs_set(0xD0Cu, 0x05FA0700u);
    CHECK_EQ(scs(0xD0Cu) & 0xFFFFu, 0u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);
    scs_set(0xD0Cu, 0xFA050004u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);
    CHECK(!armv7m_is_pending(c, 2u));
    scs_set(0xD0Cu, 0x05FA0704u); /* SYSRESETREQ, and with it */
    CHECK_EQ(c->state, EMU_STATE_HALTED);
    CHECK_EQ(scs(0xD0Cu) & 0xFFFFu, 0u);
    c = start();

    /* ICSR: the three it pends, and no RETTOBASE. */
    c->primask = 1u;
    scs_set(0xD04u, 1u << 28 | 1u << 26);
    CHECK_EQ(scs(0xD04u), 1u << 28 | 1u << 26 | 14u << 12);
    scs_set(0xD04u, 1u << 27);
    CHECK_EQ(scs(0xD04u), 1u << 26 | 15u << 12);
    scs_set(0xD04u, 1u << 25);
    CHECK_EQ(scs(0xD04u), 0u);
    CHECK(armv7m_take(c, 14u, CODE));
    CHECK_EQ(scs(0xD04u), 14u);

    /* A word at a time, and the privileged alone. */
    for (uint32_t size = 1u; size < 4u; size++) {
        uint32_t v = 0u;

        CHECK(emu_bus_read(&g_bus, SCS + 0x400u, size, &v) != EMU_FAULT_NONE);
        CHECK(emu_bus_write(&g_bus, SCS + 0x400u, size, 0x40u) != EMU_FAULT_NONE);
    }
    CHECK_EQ(scs(0x400u), 0u);
    c->access_priv = false;
    {
        uint32_t v = 0u;

        CHECK(emu_bus_read(&g_bus, SCS + 0xD00u, 4u, &v) != EMU_FAULT_NONE);
        CHECK(emu_bus_write(&g_bus, SCS + 0xD08u, 4u, 0u) != EMU_FAULT_NONE);
        CHECK(emu_bus_read(&g_bus, SCS + 0xD28u, 4u, &v) != EMU_FAULT_NONE);
    }
    c->access_priv = true;
}

/* ------------------------------------------------------------------ */
/* Special registers                                                   */
/* ------------------------------------------------------------------ */

/* MSR and MRS, by SYSm, of r0 and into r1. */
static void msr(armv7m_cpu_t *c, uint32_t sysm, uint32_t v)
{
    c->r[0] = v;
    put16(c->r[ARMV7M_PC], 0xF380u);
    put16(c->r[ARMV7M_PC] + 2u, (uint16_t)(0x8800u | sysm));
    CHECK_EQ(step(c, 1u), 1u);
}

static uint32_t mrs(armv7m_cpu_t *c, uint32_t sysm)
{
    put16(c->r[ARMV7M_PC], 0xF3EFu);
    put16(c->r[ARMV7M_PC] + 2u, (uint16_t)(0x8100u | sysm));
    CHECK_EQ(step(c, 1u), 1u);
    return c->r[1];
}

static void test_special(void)
{
    armv7m_cpu_t *const c = start();

    /* APSR has four flags, IPSR six bits, and neither is written by its
     * other names; CONTROL has nPRIV and SPSEL. */
    msr(c, 0u, 0xFFFFFFFFu);
    CHECK_EQ(mrs(c, 0u), 0xF0000000u);
    CHECK_EQ(mrs(c, 3u), 0xF0000000u);
    CHECK_EQ(c->xpsr, 0xF1000000u);
    msr(c, 3u, 0u);
    CHECK_EQ(mrs(c, 3u), 0u);
    msr(c, 5u, 0xFFFFFFFFu);
    CHECK_EQ(c->xpsr, 0x01000000u);
    msr(c, 16u, 0xFFFFFFFFu);
    CHECK_EQ(mrs(c, 16u), 1u);
    msr(c, 16u, 0u);
    msr(c, 9u, RAM + 0x9107u);
    CHECK_EQ(mrs(c, 9u), RAM + 0x9104u);
    msr(c, 8u, RAM + 0x7FFFu);
    CHECK_EQ(mrs(c, 8u), RAM + 0x7FFCu);
    CHECK_EQ(c->r[ARMV7M_SP], RAM + 0x7FFCu);
    msr(c, 20u, 0xFFFFFFFEu);
    CHECK_EQ(mrs(c, 20u), 2u);
    CHECK_EQ(c->r[ARMV7M_SP], RAM + 0x9104u);
    msr(c, 20u, 0xFFFFFFFFu);
    /* And now unprivileged: the special registers read as nought and stay as
     * they are, but for the flags; CPS is nothing. */
    CHECK_EQ(mrs(c, 20u), 3u);
    msr(c, 16u, 1u);
    msr(c, 20u, 0u);
    CHECK_EQ(c->primask, 0u);
    CHECK_EQ(c->control, 3u);
    CHECK_EQ(mrs(c, 8u), 0u);
    msr(c, 0u, 0xA0000000u);
    CHECK_EQ(mrs(c, 0u), 0xA0000000u);
    put16(c->r[ARMV7M_PC], 0xB672u);
    CHECK_EQ(step(c, 1u), 1u);
    CHECK_EQ(c->primask, 0u);
}

/* ------------------------------------------------------------------ */
/* Faults, all of them HardFault                                       */
/* ------------------------------------------------------------------ */

/* The one instruction at CODE, and the frame of the HardFault it has to
 * have been: where from. */
static void hard_fault_from(armv7m_cpu_t *c, uint16_t w0, uint16_t w1,
                            uint32_t from, const char *what)
{
    put16(CODE, w0);
    put16(CODE + 2u, w1);
    (void)step(c, 1u);
    if ((c->xpsr & 0x3Fu) != 3u || get32(c->msp + 24u) != from ||
        c->r[ARMV7M_PC] != HARD || c->state != EMU_STATE_RUNNING) {
        printf("    armv6m: %s: exception %u at %08x, frame's pc %08x\n", what,
               c->xpsr & 0x3Fu, c->r[ARMV7M_PC], get32(c->msp + 24u));
        CHECK(false);
    }
    CHECK_EQ(c->r[ARMV7M_LR], 0xFFFFFFF9u);
    CHECK_EQ(c->r[ARMV7M_SP], RAM + 0x7FE0u);
    /* Not one status register to say why. */
    for (uint32_t off = 0xD24u; off < 0xD40u; off += 4u) {
        CHECK_EQ(scs(off), 0u);
    }
}

static void test_faults(void)
{
    static const struct {
        const char *what;
        uint16_t w0, w1;
        uint32_t r0;
    } k_faults[] = {
        {"udf", 0xDE00u, 0u, RAM},
        {"it", 0xBF08u, 0u, RAM},
        {"cbz", 0xB100u, 0u, RAM},
        {"movw", 0xF240u, 0x0000u, RAM},
        {"ldr odd", 0x6801u, 0u, RAM + 0x4001u},
        {"ldr half", 0x6801u, 0u, RAM + 0x4002u},
        {"ldrh odd", 0x8801u, 0u, RAM + 0x4001u},
        {"ldrsh odd", 0x5E41u, 0u, RAM + 0x4001u}, /* r1 is nought */
        {"str half", 0x6001u, 0u, RAM + 0x4002u},
        {"strh odd", 0x8001u, 0u, RAM + 0x4001u},
        {"ldm half", 0xC80Eu, 0u, RAM + 0x4002u},
        {"stm half", 0xC00Eu, 0u, RAM + 0x4002u},
        {"ldr nowhere", 0x6801u, 0u, 0x60000000u},
        {"ldrb nowhere", 0x7801u, 0u, 0x60000001u},
        {"str nowhere", 0x6001u, 0u, 0x60000000u},
        {"strb nowhere", 0x7001u, 0u, 0x60000003u},
        {"stm nowhere", 0xC00Eu, 0u, 0x60000000u},
        {"byte of the scs", 0x7801u, 0u, SCS + 0xD00u},
        {"half of the scs", 0x8001u, 0u, SCS + 0x400u},
    };

    for (unsigned i = 0u; i < sizeof(k_faults) / sizeof(k_faults[0]); i++) {
        for (unsigned masked = 0u; masked < 2u; masked++) {
            armv7m_cpu_t *const c = start();

            c->r[0] = k_faults[i].r0;
            c->primask = masked; /* PRIMASK stops no HardFault */
            hard_fault_from(c, k_faults[i].w0, k_faults[i].w1, CODE,
                            k_faults[i].what);
            /* The base is what it was, a load or a store having failed. */
            CHECK_EQ(get32(c->msp), k_faults[i].r0);
        }
    }
    /* A branch to where there is nothing, and to an address without its bit
     * 0, are faults of where they went. */
    {
        armv7m_cpu_t *c = start();

        c->r[0] = 0x60000001u;
        put16(CODE, 0x4700u);
        (void)step(c, 2u);
        CHECK_EQ(c->xpsr & 0x3Fu, 3u);
        CHECK_EQ(get32(c->msp + 24u), 0x60000000u);

        c = start();
        c->r[0] = CODE + 0x40u;
        put16(CODE, 0x4700u);
        (void)step(c, 2u);
        CHECK_EQ(c->xpsr & 0x3Fu, 3u);
        CHECK_EQ(get32(c->msp + 24u), CODE + 0x40u);
        CHECK_EQ(get32(c->msp + 28u) & (1u << 24), 0u);
    }
    /* SVC is SVCall where it can be, and HardFault where that is masked or
     * no more urgent than what is running; behind it, both. */
    {
        armv7m_cpu_t *c = start();

        put16(CODE, 0xDF00u);
        (void)step(c, 1u);
        CHECK_EQ(c->xpsr & 0x3Fu, 11u);
        CHECK_EQ(get32(c->msp + 24u), CODE + 2u);
        put16(HANDLER, 0xDF00u);
        (void)step(c, 1u);
        CHECK_EQ(c->xpsr & 0x3Fu, 3u);
        CHECK_EQ(get32(c->msp + 24u), HANDLER + 2u);
        CHECK_EQ(c->r[ARMV7M_LR], 0xFFFFFFF1u);
        c = start();
        c->primask = 1u;
        hard_fault_from(c, 0xDF00u, 0u, CODE + 2u, "svc masked");
    }
}

/* Table B1-7: what is a lockup, at which address, and still in what. */
static void test_lockups(void)
{
    static const struct {
        const char *what;
        uint16_t w0;
        uint32_t r0;
    } k_in[] = {
        {"udf", 0xDE00u, 0u},
        {"svc", 0xDF00u, 0u},
        {"ldr nowhere", 0x6801u, 0x60000000u},
        {"str nowhere", 0x6001u, 0x60000000u},
        {"ldr odd", 0x6801u, RAM + 0x4001u},
        {"bx to nowhere", 0x4700u, 0x60000001u},
    };
    armv7m_cpu_t *c;

    for (unsigned i = 0u; i < sizeof(k_in) / sizeof(k_in[0]); i++) {
        for (uint32_t exc = 2u; exc < 4u; exc++) { /* NMI, HardFault */
            c = start();
            CHECK(armv7m_take(c, exc, CODE));
            c->r[0] = k_in[i].r0;
            put16(c->r[ARMV7M_PC], k_in[i].w0);
            (void)step(c, 4u);
            if (c->state != EMU_STATE_HALTED) {
                printf("    armv6m: %s in %u: no lockup\n", k_in[i].what, exc);
            }
            CHECK_EQ(c->state, EMU_STATE_HALTED);
            CHECK_EQ(c->r[ARMV7M_PC], 0xFFFFFFFEu);
            CHECK_EQ(c->xpsr & 0x3Fu, exc);
        }
    }
    /* No vector for HardFault to be read, for a fault and for NMI. */
    c = start();
    c->vtor = 0x60000000u;
    put16(CODE, 0xDE00u);
    (void)step(c, 4u);
    CHECK_EQ(c->state, EMU_STATE_HALTED);
    CHECK_EQ(c->r[ARMV7M_PC], 0xFFFFFFFEu);
    /* No room for a frame: a HardFault instead, whose own does not fit. */
    c = start();
    c->r[ARMV7M_SP] = RAM + 16u;
    put16(CODE, 0xDF00u);
    (void)step(c, 4u);
    CHECK((c->xpsr & 0x3Fu) == 3u || c->state == EMU_STATE_HALTED);
}

/*
 * A store waits for its answer here: the frame's pc is the store's, where
 * ARMv7-M's is wherever the core had come to. So does the stacking of an
 * exception, on a process stack that has no memory: HardFault, its own
 * frame on the main one.
 */
static void test_stacking(void)
{
    armv7m_cpu_t *c = start();

    c->control = 2u;
    c->r[ARMV7M_SP] = 0x60000100u;
    put16(CODE, 0xDF00u);
    (void)step(c, 1u);
    CHECK_EQ(c->xpsr & 0x3Fu, 3u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);
    CHECK_EQ(c->r[ARMV7M_PC], HARD);
    /* Entered from thread mode on the process stack. */
    CHECK_EQ(c->r[ARMV7M_LR], 0xFFFFFFFDu);

    /* Whose return has nothing to take a frame from: HardFault again, and
     * from the main stack, where a handler's frames are, a lockup. */
    c = start();
    CHECK(armv7m_take(c, 11u, CODE));
    c->psp = 0x60000000u;
    c->r[ARMV7M_LR] = 0xFFFFFFFDu;
    step_back(c, CODE);
    CHECK_EQ(c->xpsr & 0x3Fu, 3u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);
    c = start();
    CHECK(armv7m_take(c, 11u, CODE));
    c->r[ARMV7M_SP] = 0x60000000u;
    step_back(c, CODE);
    CHECK_EQ(c->state, EMU_STATE_HALTED);
    CHECK_EQ(c->r[ARMV7M_PC], 0xFFFFFFFEu);
}

/* ------------------------------------------------------------------ */
/* Entry and return                                                    */
/* ------------------------------------------------------------------ */

static void test_returns(void)
{
    /* Back, to each of the three, from a frame the entry made: the padding
     * that aligned it is given back, the flags with it. */
    for (uint32_t to = 0u; to < 3u; to++) {
        for (uint32_t pad = 0u; pad < 8u; pad += 4u) {
            static const uint32_t k_lr[3] = {0xFFFFFFF1u, 0xFFFFFFF9u, 0xFFFFFFFDu};
            armv7m_cpu_t *const c = start();
            uint32_t sp;

            scs_set(0xD20u, 0x40u << 16); /* PendSV over SVCall */
            scs_set(0xD1Cu, 0x80u << 24);
            if (to == 0u) {
                CHECK(armv7m_take(c, 11u, CODE));
            } else if (to == 2u) {
                c->control = 2u;
                c->r[ARMV7M_SP] = c->psp;
            }
            c->r[ARMV7M_SP] -= pad;
            sp = c->r[ARMV7M_SP];
            c->xpsr |= 0xA0000000u;
            c->r[0] = 0x11u;
            c->r[12] = 0x22u;
            c->r[ARMV7M_LR] = 0x33u;
            CHECK(armv7m_take(c, 14u, CODE + 0x20u));
            CHECK_EQ(c->r[ARMV7M_LR], k_lr[to]);
            CHECK_EQ(c->r[ARMV7M_PC], HANDLER);
            {
                const uint32_t f = (sp - 32u) & ~7u;

                CHECK_EQ(to == 2u ? c->psp : c->r[ARMV7M_SP], f);
                CHECK_EQ(get32(f + 28u),
                         0xA1000000u | (to == 0u ? 11u : 0u) | (pad != 0u ? 1u << 9 : 0u));
                CHECK_EQ(get32(f + 24u), CODE + 0x20u);
                CHECK_EQ(get32(f + 20u), 0x33u);
                CHECK_EQ(get32(f + 16u), 0x22u);
            }
            c->r[0] = 0u;
            c->r[12] = 0u;
            c->xpsr &= 0x0FFFFFFFu;
            step_back(c, CODE + 0x20u);
            CHECK_EQ(c->r[ARMV7M_PC], CODE + 0x22u);
            CHECK_EQ(c->r[ARMV7M_SP], sp);
            CHECK_EQ(c->xpsr, 0xA1000000u | (to == 0u ? 11u : 0u));
            CHECK_EQ(c->r[0], 0x11u);
            CHECK_EQ(c->r[12], 0x22u);
            CHECK_EQ(c->r[ARMV7M_LR], 0x33u);
        }
    }
    /* A frame's xPSR has bits this core has not: Q, GE and IT stay out of
     * it, as does a number past the sixth bit. */
    {
        armv7m_cpu_t *c = start();

        CHECK(armv7m_take(c, 11u, CODE));
        put32(c->r[ARMV7M_SP] + 28u, 0x5F0FFC00u);
        step_back(c, CODE);
        CHECK_EQ(c->xpsr, 0x51000000u);

        /* To unprivileged code the number is not even looked at: from a
         * frame it wrote itself it gets thread mode, where the privileged
         * thread's is an error. */
        for (uint32_t npriv = 0u; npriv < 2u; npriv++) {
            c = start();
            c->control = 2u | npriv;
            c->r[ARMV7M_SP] = c->psp;
            CHECK(armv7m_take(c, 11u, CODE));
            put32(c->psp + 28u, 0x01000003u);
            step_back(c, CODE);
            CHECK_EQ(c->xpsr & 0x3Fu, npriv != 0u ? 0u : 3u);
            CHECK_EQ(c->r[ARMV7M_PC], npriv != 0u ? CODE + 2u : HARD);
        }
    }
    /* An EXC_RETURN has ones but in its last four bits; one with a frame of
     * floating point is not one of them, nor the reserved ones. */
    {
        static const uint32_t k_bad[] = {0xFFFFFFE9u, 0xFFFFFFEDu, 0xFFFFFFF0u,
                                         0xFFFFFFF3u, 0xFFFFFFF5u, 0xFFFFFFFFu,
                                         0xFFFFFFB9u, 0xF0000009u};

        for (unsigned i = 0u; i < sizeof(k_bad) / sizeof(k_bad[0]); i++) {
            armv7m_cpu_t *const c = start();

            CHECK(armv7m_take(c, 11u, CODE));
            c->r[ARMV7M_LR] = k_bad[i];
            step_back(c, CODE);
            CHECK_EQ(c->xpsr & 0x3Fu, 3u);
        }
    }
    /* The vector is at VTOR and four times the number, added. */
    {
        armv7m_cpu_t *const c = start();

        c->vtor = RAM + 0x80u;
        put32(RAM + 0x80u + 4u * 40u, (HANDLER + 0x10u) | 1u);
        CHECK(armv7m_take(c, 40u, CODE));
        CHECK_EQ(c->r[ARMV7M_PC], HANDLER + 0x10u);
    }
}

/* Four priorities, of which the lower number runs, and at one number the
 * lower interrupt; nothing pre-empts its own. */
static void test_priorities(void)
{
    for (uint32_t a = 0u; a < 4u; a++) {
        for (uint32_t b = 0u; b < 4u; b++) {
            armv7m_cpu_t *const c = start();

            scs_set(0x400u, a << 6 | b << 14); /* interrupts 0 and 1 */
            scs_set(0x100u, 3u);
            scs_set(0x200u, 3u);
            put16(CODE, 0xBF00u);
            (void)step(c, 1u);
            CHECK_EQ(c->xpsr & 0x3Fu, a <= b ? 16u : 17u);
            (void)step(c, 1u);
            CHECK_EQ(c->xpsr & 0x3Fu, a <= b ? 16u : 17u); /* the other waits */
            CHECK_EQ(scs(0x200u), a <= b ? 2u : 1u);
        }
    }
    for (uint32_t of = 0u; of < 4u; of++) { /* and in a handler */
        for (uint32_t in = 0u; in < 4u; in++) {
            armv7m_cpu_t *const c = start();

            scs_set(0x400u, of << 6);
            scs_set(0xD1Cu, in << 30);
            scs_set(0x100u, 1u);
            CHECK(armv7m_take(c, 11u, CODE));
            scs_set(0x200u, 1u);
            (void)step(c, 1u);
            CHECK_EQ(c->xpsr & 0x3Fu, of < in ? 16u : 11u);
        }
    }
}

/* ------------------------------------------------------------------ */
/* The MPU                                                             */
/* ------------------------------------------------------------------ */

static bool load_faults(uint32_t at)
{
    armv7m_cpu_t *const c = &g_cpu;

    c->r[ARMV7M_PC] = CODE;
    c->r[ARMV7M_SP] = RAM + 0x8000u;
    c->control = 0u;
    c->xpsr = 0x01000000u;
    memset(c->active, 0, sizeof(c->active));
    c->r[0] = at;
    put16(CODE, 0x7801u);
    (void)step(c, 1u);
    return (c->xpsr & 0x3Fu) == 3u;
}

static void test_mpu(void)
{
    /* No access, on one region of each size over all of RAM open: refused
     * inside and not outside, from 256 bytes up; and what would be less is
     * no region. */
    for (uint32_t size = 0u; size < 13u; size++) {
        const uint32_t at = RAM + 0x6000u;
        const uint32_t bytes = 2u << size;
        armv7m_cpu_t *const c = start();

        c->mpu_rbar[0] = 0u;
        c->mpu_rasr[0] = 3u << 24 | 31u << 1 | 1u;
        scs_set(0xD98u, 1u);
        scs_set(0xD9Cu, at);
        scs_set(0xDA0u, size << 1 | 1u);
        scs_set(0xD94u, 1u);
        CHECK_EQ(load_faults(at), size >= 7u);
        CHECK(!load_faults(at - 1u));
        if (size >= 7u) {
            CHECK(load_faults(at + bytes - 1u));
            CHECK(!load_faults(at + bytes));
        }
    }
    /* An eighth at a time, of the smallest too. */
    for (uint32_t srd = 0u; srd < 8u; srd++) {
        armv7m_cpu_t *const c = start();

        c->mpu_rbar[0] = 0u;
        c->mpu_rasr[0] = 3u << 24 | 31u << 1 | 1u;
        scs_set(0xD9Cu, (RAM + 0x6000u) | 0x11u);
        scs_set(0xDA0u, 1u << (8u + srd) | 7u << 1 | 1u);
        scs_set(0xD94u, 1u);
        for (uint32_t i = 0u; i < 8u; i++) {
            CHECK_EQ(load_faults(RAM + 0x6000u + 32u * i + 31u), i != srd);
        }
    }
}

/* What gdb is told it has: seventeen registers and no floating point. */
static void test_gdb_target(void)
{
    const emu_gdb_target_t *const t =
        armv6m_frontend.gdb_target != NULL ? armv6m_frontend.gdb_target() : NULL;

    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(strstr(t->target_xml, "armv6s-m") != NULL);
        CHECK(strstr(t->target_xml, "m-profile") != NULL);
        CHECK(strstr(t->target_xml, "xpsr") != NULL);
        CHECK(strstr(t->target_xml, "vfp") == NULL);
        CHECK(strstr(t->target_xml, "fpscr") == NULL);
    }
    if (t != NULL) { /* and what it writes there, less what there is not */
        emu_cpu_t *const cpu = (emu_cpu_t *)(void *)start();

        t->reg_set(cpu, 16u, 0xFFFFFFFFu);
        CHECK_EQ((uint32_t)t->reg_get(cpu, 16u), 0xF100003Fu);
        t->reg_set(cpu, 16u, 0u);
        CHECK_EQ((uint32_t)t->reg_get(cpu, 16u), 0u);
    }
}

void test_armv6m(void)
{
    test_encodings();
#if EMU_GUEST_ARCH_ARMV7M
    test_as_armv7m();
#endif
    test_registers();
    test_special();
    test_faults();
    test_lockups();
    test_stacking();
    test_returns();
    test_priorities();
    test_mpu();
    test_gdb_target();
}
