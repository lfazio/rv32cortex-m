/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_etm.c - the Embedded Trace Macrocell of a Cortex-M7, an M33 and an M55:
 * every branch that a program takes or does not take, every exception, and where each
 * went (docs/trace.md).
 *
 * The packets are the ETMv4 specification's (IHI 0064, chapter 6), and the choices
 * that it leaves are those of an STM32F746, an RP2350 and an STM32N6, as they answered
 * tests/armv7m-diff/etm.c: what an address is said as, when a context is, which
 * routines' returns need none, what a comparator of the DWT starts and stops.
 *
 * **The time is instructions**, one a cycle, as the other units have it: a cycle
 * count of this trace is a count of instructions. Nothing is ever lost, so that there
 * is no Overflow packet, and TRCSTALLCTLR has nothing to do. A timestamp is 0, which
 * is the part's: it has nothing to tell the time by.
 *
 * What the part does otherwise, for running two instructions at once or for the
 * room in its buffer: where among the atoms a cycle count, a timestamp or a
 * synchronization falls, which atoms share a packet, and that a comparator which has
 * one of a pair has them both. The single-shot control is an instruction behind its
 * comparator here, and one or two pairs there.
 */
#include "armv7m/armv7m_etm.h"

#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_decode.h"

#include "emu/emu_bus.h"

#if ARMV81M_ANY
#include "armv81m.h"
#endif

#include <stddef.h>
#include <string.h>

#if ARMV7M_TU

/* Registers, and in TRCCONFIGR */
#define PRGCTLR 0x004u
#define STATR 0x00Cu
#define SYNC_PERIOD 0x034u
#define BRANCHES (1u << 3)
#define CYCLES (1u << 4)
#define TIMES (1u << 11)
#define RETURNS (1u << 12)

#define STARTED (1u << 9) /* TRCVICTLR.SSSTATUS */
#define SYNC_AT 1024u     /* bytes: TRCSYNCPR's, which is fixed */
#define FIRED (1u << 31)  /* TRCSSCSR0.STATUS */

#define LAZY_SAVE 0x19u
#define TAIL_CHAINED 0xFFFFFFFEu
#define THREAD 0u
#define HANDLER 3u

/* Whose it is. The two of ARMv8-M have much in common, and it is `e.part != M7`. */
#if !ARMV8M_ANY
#define PART(c) M7
#elif !ARMV81M_ANY
#define PART(c) (armv7m_is_v8(c) ? M33 : M7)
#else
#define PART(c) (!armv7m_is_v8(c) ? M7 : armv7m_is_v81(c) ? M55 : M33)
#endif
enum { M7, M33, M55, PARTS };

#define ATOMS 24u  /* a packet's most */
#define DEEP 2u    /* the return stack: TRCIDR... has it nowhere, and it is 2 */
#define TOKENS 6u

enum {
    CONFIGR,
    AUXCTLR,
    EVENTCTL0R,
    EVENTCTL1R,
    STALLCTLR,
    TSCTLR,
    CCCTLR,
    TRACEIDR,
    VICTLR,
    VIPCSSCTLR,
    EXTINSELR,
    CNTRLDVR0,
    RSCTLR2,
    RSCTLR3,
    SSCCR0,
    SSCSR0,
    SSPCICR0,
    PDCR,
    ITCTRL,
    REGISTERS
};

/* What can be written, as the part reads it back; and what is always there. An M33 has
 * fewer of them than an M7, and an M55 what twice the comparators need. */
#define SAME(v) {v, v, v}
#define LESS(m7, v8) {m7, v8, v8}
static const struct {
    uint16_t at;
    uint16_t fixed;
    uint32_t writable[PARTS];
} k_register[REGISTERS] = {
    [CONFIGR] = {0x010u, 1u, SAME(0x00001F18u)},
    [AUXCTLR] = {0x018u, 0u, LESS(0x00000D75u, 0x0000000Fu)},
    [EVENTCTL0R] = {0x020u, 0u, LESS(0x00008787u, 0x00008383u)},
    [EVENTCTL1R] = {0x024u, 0u, SAME(0x00001803u)},
    [STALLCTLR] = {0x02Cu, 0u, SAME(0x0000010Cu)},
    [TSCTLR] = {0x030u, 0u, LESS(0x00000087u, 0x00000083u)},
    [CCCTLR] = {0x038u, 0u, SAME(0x00000FFFu)},
    [TRACEIDR] = {0x040u, 0u, SAME(0x0000007Fu)},
    [VICTLR] = {0x080u, 0u, LESS(0x00090E87u, 0x00090E83u)},
    [VIPCSSCTLR] = {0x08Cu, 0u, {0x000F000Fu, 0x000F000Fu, 0x00FF00FFu}},
    [EXTINSELR] = {0x120u, 0u, {0u, 0u, 0xFFFFFFFFu}},
    [CNTRLDVR0] = {0x140u, 0u, SAME(0x0000FFFFu)},
    [RSCTLR2] = {0x208u, 0u, {0x003700FFu, 0x0033000Fu, 0x003300FFu}},
    [RSCTLR3] = {0x20Cu, 0u, {0x001700FFu, 0x0013000Fu, 0x001300FFu}},
    [SSCCR0] = {0x280u, 0u, SAME(0x01000000u)},
    [SSCSR0] = {0x2A0u, 8u, SAME(0x80000000u)},
    [SSPCICR0] = {0x2C0u, 0u, {0x0000000Fu, 0x0000000Fu, 0x000000FFu}},
    [PDCR] = {0x310u, 0u, SAME(0x00000008u)},
    [ITCTRL] = {0xF00u, 0u, SAME(0x00000001u)},
};

static const struct {
    uint16_t at;
    uint32_t v[PARTS];
} k_id[] = {
    {0x180u, {1u, 0u, 0u}},
    {0x190u, SAME(0x00000001u)},
    {0x1E0u, LESS(0x080006E1u, 0x280006E1u)},
    {0x1E4u, {0x4100F400u, 0x4100F422u, 0x4100F454u}},
    {0x1E8u, SAME(0x00000004u)},
    {0x1ECu, LESS(0x07090004u, 0x0F090004u)},
    {0x1F0u, {0x00114000u, 0x00114000u, 0x00118000u}},
    {0x1F4u, {0x90C70002u, 0x90C70004u, 0x90C70884u}},
    {SYNC_PERIOD, SAME(10u)},
    {0x314u, SAME(0x00000001u)},
    {0xFA0u, SAME(0x0000000Fu)},
    {0xFB8u, LESS(0x000000C0u, 0x000000CCu)},
    {0xFBCu, {0x47704A13u, 0x47724A13u, 0x47754A13u}},
    {0xFCCu, SAME(0x00000013u)},
    {0xFD0u, SAME(0x00000004u)},
    {0xFE0u, {0x00000075u, 0x00000021u, 0x00000022u}},
    {0xFE4u, LESS(0x000000B9u, 0x000000BDu)},
    {0xFE8u, {0x0000000Bu, 0x0000002Bu, 0x0000004Bu}},
    {0xFF0u, SAME(0x0000000Du)},
    {0xFF4u, SAME(0x00000090u)},
    {0xFF8u, SAME(0x00000005u)},
    {0xFFCu, SAME(0x000000B1u)},
};

/* What an instruction is to a trace. */
struct insn {
    bool valid;
    bool branch;      /* it has an atom: a branch, or an ISB */
    bool isb;
    bool done;        /* its condition holds                 */
    bool indirect;
    bool link;
    bool conditional; /* and is no branch                    */
    bool selects;     /* by a condition, outside an IT block */
    uint8_t kind;     /* TRCCONFIGR.COND's: 1 loads, 2 stores, 4 the others */
    uint8_t level;
    uint32_t pc;
    uint32_t after;
};

static struct etm {
    uint32_t reg[REGISTERS];
    uint32_t claim;
    uint8_t part;
    bool locked; /* an M7's: the others have none */
    bool enabled;

    /* From here on it is new each time that it is turned on. */
    struct insn k;
    bool ahead; /* blocks run: k is where they began since the last branch, and it is
                 * not known yet how far they have come                         */
    bool spent; /* the step's one instruction was made before the exception  */
    bool chain; /* a handler has returned, and it is not known yet to where  */
    bool open;  /* it is to go on to the next branch, or nobody would know how far
                 * the last instructions went (IHI 0064, appendix D)          */

    /* ViewInst, and what it is made of */
    bool waits; /* ARMv8-M: for a barrier, or an exception, behind the turning on */
    bool tracing;
    bool begun;   /* the first packet of all has been sent   */
    bool zero;    /* the counter's, now                      */
    uint32_t counter;
    bool fires; /* the single-shot control, at the next one  */
    uint64_t time;

    /* The packets */
    uint32_t since;    /* bytes since the last synchronization         */
    uint32_t last[3];  /* addresses, as whoever reads this has them    */
    uint32_t level;    /* and the context                              */
    bool afresh;       /* neither is known, and both are to be said    */
    bool again;        /* ARMv8-M: the context is, and the same        */
    bool flush;        /* an M55's, behind what a trace begins with    */
    bool uncommitted;  /* a branch or exception not said to be certain */
    bool due;          /* an address: where the last one went          */
    bool moved;        /* and something was run there                  */
    uint32_t due_at;
    uint32_t due_level;
    uint32_t atoms; /* the oldest in bit 0: taken */
    uint32_t held;
    uint32_t tokens; /* the conditional instructions', the newest highest */
    uint32_t tokens_held;
    bool time_due;
    bool counted; /* the last count's time is known */
    uint64_t count_at;
    bool opening; /* no branch yet since the trace came on */
    uint32_t stack[DEEP];
    uint32_t depth;
} e;

/* ------------------------------------------------------------------ */
/* Packets                                                             */
/* ------------------------------------------------------------------ */

static void out(const uint8_t *b, uint32_t n)
{
    e.since += n;
    armv7m_tu_etm_says(e.reg[TRACEIDR], b, n);
}

static void out1(uint32_t b)
{
    const uint8_t v = (uint8_t)b;

    out(&v, 1u);
}

/* Seven bits a byte, the lowest first. */
static uint32_t sevens(uint8_t *b, uint32_t v)
{
    uint32_t n = 0u;

    do {
        b[n] = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v != 0u) {
            b[n] |= 0x80u;
        }
        n++;
    } while (v != 0u);
    return n;
}

static bool option(uint32_t bit)
{
    return (e.reg[CONFIGR] & bit) != 0u;
}

static uint32_t conditions(void)
{
    return (e.reg[CONFIGR] >> 8) & 7u;
}

/* Synchronization, and what a reader has to know before anything else. */
static void synchronize(void)
{
    static const uint8_t k_async[12] = {[11] = 0x80u};
    uint8_t b[8] = {0x01u, 0x05u};
    uint32_t n = 4u;

    e.since = 0u;
    out(k_async, sizeof(k_async));
    b[2] = (uint8_t)((option(CYCLES) ? 1u : 0u) | (conditions() << 1));
    b[3] = e.uncommitted ? 1u : 0u;
    if (e.part != M7) { /* nothing is ever uncertain, and it is not said */
        b[1] = 1u;
        n = 3u;
    }
    if (option(CYCLES)) {
        b[1] |= 8u;
        n += sevens(&b[n], e.reg[CCCTLR]);
    }
    out(b, n);
    e.flush = e.part == M55 && conditions() != 0u;
    memset(e.last, 0, sizeof(e.last));
    e.afresh = true;
    e.depth = 0u;
}

/* An address, in the fewest bytes that say it to one who has the last three; and
 * the context, where it is another -- which on ARMv8-M is one packet with all of it. */
static void address(uint32_t at, uint32_t level)
{
    const bool context = e.afresh || e.again || level != e.level;
    const bool whole = e.afresh || (context && e.part != M7);
    const uint32_t other = at ^ e.last[0];
    const uint32_t short7 = e.part == M33 ? 7u : 8u; /* one of the 8 bits is not used */
    uint8_t b[6] = {0x9Bu, (uint8_t)((at >> 1) & 0x7Fu), (uint8_t)(at >> 8),
                    (uint8_t)(at >> 16), (uint8_t)(at >> 24), (uint8_t)level};
    uint32_t n = 5u;
    uint32_t same = 3u;

    if (!whole) {
        for (same = 0u; same < 3u && e.last[same] != at; same++) {
        }
    }
    if (same < 3u) {
        b[0] = (uint8_t)(0x90u + same);
        n = 1u;
    } else if (!whole && (other >> 16) == 0u) {
        b[0] = 0x96u;
        n = 2u;
        if ((other >> short7) != 0u) {
            b[1] |= 0x80u;
            n = 3u;
        }
    } else if (context) {
        b[0] = 0x83u;
        n = 6u;
    }
    out(b, n);
    if (context && n != 6u) {
        const uint8_t c[2] = {0x81u, (uint8_t)level};

        out(c, 2u);
    }
    e.last[2] = e.last[1];
    e.last[1] = e.last[0];
    e.last[0] = at;
    e.level = level;
    e.afresh = false;
    e.again = false;
}

/* The oldest of the atoms that are held, as many as one byte has. */
static uint32_t atom_packet(uint32_t a, uint32_t n, uint8_t *b)
{
    static const uint8_t k_five[4][2] = {{0x1Eu, 0xF5u}, {0x00u, 0xD5u},
                                         {0x0Au, 0xD6u}, {0x15u, 0xD7u}};
    static const uint8_t k_four[4][2] = {{0x0Eu, 0xDCu}, {0x00u, 0xDDu},
                                         {0x0Au, 0xDEu}, {0x05u, 0xDFu}};
    uint32_t taken = 0u;

    while (taken < n && ((a >> taken) & 1u) != 0u) {
        taken++;
    }
    if (taken >= 3u && taken < n) { /* and one that is not */
        *b = (uint8_t)(0xE0u | (taken - 3u));
        return taken + 1u;
    }
    if (taken >= 4u) {
        *b = (uint8_t)(0xC0u | (taken - 4u));
        return taken;
    }
    for (uint32_t i = 0u; n >= 5u && i < 4u; i++) {
        if ((a & 0x1Fu) == k_five[i][0]) {
            *b = k_five[i][1];
            return 5u;
        }
    }
    for (uint32_t i = 0u; n >= 4u && i < 4u; i++) {
        if ((a & 0xFu) == k_four[i][0]) {
            *b = k_four[i][1];
            return 4u;
        }
    }
    if (n >= 3u) {
        *b = (uint8_t)(0xF8u | (a & 7u));
        return 3u;
    }
    *b = (uint8_t)(n == 2u ? 0xD8u | (a & 3u) : 0xF6u | (a & 1u));
    return n;
}

static void let_atoms(void)
{
    while (e.held != 0u) {
        uint8_t b;
        const uint32_t n = atom_packet(e.atoms, e.held, &b);

        out1(b);
        e.atoms >>= n;
        e.held -= n;
    }
}

/* ARMv8-M's, behind a barrier: the context, though it is the same, where there was no
 * address to say it with. */
static void let_context(uint32_t level)
{
    const uint8_t c[2] = {0x81u, (uint8_t)level};

    if (e.again && !e.afresh) {
        let_atoms();
        out(c, 2u);
    }
}

/* Where the last branch went, if anything was run there. */
static void let_address(void)
{
    let_atoms();
    if (e.due && e.moved) {
        e.due = false;
        address(e.due_at, e.due_level);
    }
}

static void let_tokens(void)
{
    if (e.tokens_held == 0u) {
        return;
    }
    if (e.part != M55 || e.due) { /* an M55's atoms may still be behind them */
        let_address();
    }
    if (e.tokens_held == 1u) {
        out1(0x48u | (e.tokens >> 10));
    } else {
        const uint8_t b[2] = {(uint8_t)(0x50u | (e.tokens >> 8)), (uint8_t)e.tokens};

        out(b, 2u);
    }
    e.tokens_held = 0u;
}

/* What a packet of another kind than the last has to come behind. */
static void let_go(void)
{
    let_tokens();
    let_address();
}

/* The cycles since the last count, or that they are not known: there was none, or the
 * counter's 12 bits (TRCIDR2) have been past their end. */
static bool since_count(uint32_t *n)
{
    const uint64_t cycles = e.time - e.count_at;

    *n = (uint32_t)cycles;
    return e.counted && cycles < 4096u;
}

static void say_count(void)
{
    const uint32_t least = e.reg[CCCTLR];
    /* Behind the header, how many it says to be certain: nothing where all are. */
    const uint32_t says = e.part == M7 ? 1u : 0u;
    uint32_t n;
    const bool known = since_count(&n);
    uint8_t b[4] = {0x0Eu, 1u};
    uint32_t size = 1u + says;

    if (known && n < least) {
        return;
    }
    let_atoms();
    if (!known) {
        b[0] = 0x0Fu;
    } else if (n - least < 4u) {
        b[0] = (uint8_t)(0x10u | (n - least));
        size = 1u;
    } else if (n - least < 16u) {
        b[0] = 0x0Cu;
        b[1] = (uint8_t)(n - least);
        size = 2u;
    } else {
        size += sevens(&b[1u + says], n - least);
    }
    out(b, size);
    e.counted = true;
    e.count_at = e.time;
    e.uncommitted = false;
}

static void say_time(void)
{
    uint8_t b[4] = {0x02u, 0u};
    uint32_t n = 2u;
    uint32_t cycles;

    if (!e.time_due || !option(TIMES)) {
        return;
    }
    let_atoms();
    if (option(CYCLES) && since_count(&cycles)) {
        b[0] = 0x03u;
        n += sevens(&b[2], cycles);
    }
    out(b, n);
    e.time_due = false;
}

static void go_to(uint32_t at, uint32_t level)
{
    e.due = true;
    e.moved = false;
    e.due_at = at;
    e.due_level = level;
}

/* ------------------------------------------------------------------ */
/* What is traced                                                      */
/* ------------------------------------------------------------------ */

static void start(void)
{
    if (!e.begun) {
        e.begun = true;
        synchronize();
        e.time_due = true;
    }
}

static void trace_on(const struct insn *k)
{
    start();
    out1(0x04u);
    e.tracing = true;
    e.opening = true;
    e.afresh = e.afresh || e.part == M7;
    e.depth = 0u;
    go_to(k->pc, k->level);
}

static void commit(void)
{
    static const uint8_t k_commit[2] = {0x2Du, 1u};

    if (e.uncommitted && e.part == M7) {
        out(k_commit, 2u);
        e.uncommitted = false;
    }
}

/* It ends for now. */
static void trace_off(void)
{
    let_go();
    commit();
    e.tracing = false;
}

static uint32_t selected(uint32_t field, uint32_t matches);

static bool resource(uint32_t n, uint32_t matches)
{
    const uint32_t r = n == 2u ? e.reg[RSCTLR2] : n == 3u ? e.reg[RSCTLR3] : 0u;
    const uint32_t select = r & 0xFFu;
    bool on = false;

    if (n < 2u) {
        return n == 1u;
    }
    switch ((r >> 16) & 7u) {
    case 1u:
        on = (select & matches) != 0u;
        break;
    case 2u:
        on = (select & 1u) != 0u && e.zero;
        break;
    case 3u:
        on = (select & 1u) != 0u && e.fires;
        break;
    default: /* external inputs, of which there are none; and what is not there */
        break;
    }
    return on != (((r >> 20) & 1u) != 0u);
}

/* An event field: one resource, or a pair of them together. What is not there, past
 * the second pair, is never true. */
static uint32_t selected(uint32_t field, uint32_t matches)
{
    const uint32_t n = field & 7u;

    if ((field & 0x80u) == 0u) {
        return resource(n, matches);
    }
    return (resource(2u * n, matches) && resource(2u * n + 1u, matches)) !=
           (n == 1u && ((e.reg[RSCTLR2] >> 21) & 1u) != 0u);
}

static void count_down(void)
{
    e.time++;
    e.zero = e.counter == 0u;
    e.counter = e.zero ? e.reg[CNTRLDVR0] : e.counter - 1u;
}

/* A branch taken, to where the trace has to say; unless it is a return, to where
 * the reader has been told that it would be. A call that is the first branch of a
 * trace tells them nothing. */
static void went(const struct insn *k, uint32_t to, bool first)
{
    const bool returns = option(RETURNS) && !option(BRANCHES);

    if (returns && k->link && !first) {
        if (e.depth == DEEP) {
            memmove(&e.stack[0], &e.stack[1], sizeof(e.stack[0]) * (DEEP - 1u));
            e.depth--;
        }
        e.stack[e.depth++] = k->after;
    }
    if (k->indirect && returns && e.depth != 0u && e.stack[e.depth - 1u] == to &&
        !e.afresh) {
        e.depth--;
    } else if (k->indirect || option(BRANCHES)) {
        go_to(to, k->level);
    }
}

static void trace(const struct insn *k, uint32_t to, bool returns)
{
    e.moved = true;
    if (k->conditional && (conditions() & k->kind) != 0u) {
        e.tokens = (e.tokens_held == 0u ? 0xFFFu : e.tokens) >> 2 |
                   (k->done ? 1u : 0u) << 10;
        if (++e.tokens_held == TOKENS) {
            let_tokens();
        }
    }
    if (!k->branch) {
        return;
    }
    if (e.since >= SYNC_AT) { /* there is no other place: no program is without one */
        let_go();
        synchronize();
    }
    if (e.due || e.held == ATOMS) {
        let_address();
    }
    let_context(k->level);
    if (e.flush) {
        e.flush = false;
        out1(0x43u);
    }

    const bool blind = e.afresh; /* no address since the synchronization */
    const bool first = blind || e.opening;

    e.opening = false;
    e.atoms |= (k->done ? 1u : 0u) << e.held;
    e.held++;
    e.uncommitted = true;
    if (option(CYCLES)) {
        say_count();
    }
    if (k->done && !returns) { /* to where an EXC_RETURN goes is said later */
        went(k, to, first);
    }
    if (blind && !e.due) {
        go_to(to, k->level);
    }
    e.time_due = e.time_due || (k->isb && k->done);
    e.again = e.part != M7 && k->isb;
    e.moved = false; /* nothing has been run behind it */
    say_time();
}

static bool viewed(const struct insn *k, uint32_t matches)
{
    const uint32_t v = e.reg[VICTLR];

    return (v & STARTED) != 0u && selected(v, matches) != 0u &&
           ((v >> (16u + k->level)) & 1u) == 0u;
}

/* The instruction has been made, and `to` is what follows it. */
static void made(uint32_t to, bool returns)
{
    const struct insn k = e.k;
    const uint32_t matches = armv7m_tu_matches(k.pc);
    const uint32_t startstop = e.reg[VIPCSSCTLR];
    uint32_t events = 0u;

    count_down();
    if (e.waits) {
        e.waits = !(k.isb && k.done);
        return;
    }
    if ((startstop & 0xFFu & matches) != 0u) {
        e.reg[VICTLR] |= STARTED;
    }
    e.fires = (e.reg[SSPCICR0] & matches) != 0u &&
              ((e.reg[SSCSR0] & FIRED) == 0u || e.reg[SSCCR0] != 0u);
    if (e.fires) {
        e.reg[SSCSR0] |= FIRED;
    }
    if (viewed(&k, matches) || e.open) {
        if (!e.tracing) {
            trace_on(&k);
        }
        trace(&k, to, returns);
        e.open = !k.branch;
    } else if (e.tracing) {
        trace_off();
    }
    if (((startstop >> 16) & matches) != 0u) {
        e.reg[VICTLR] &= ~STARTED;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        if (((e.reg[EVENTCTL1R] >> i) & 1u) != 0u &&
            selected(e.reg[EVENTCTL0R] >> (8u * i), matches) != 0u) {
            events |= 1u << i;
        }
    }
    if (events != 0u) {
        start();
        let_address();
        out1(0x70u | events);
    }
    if (selected(e.reg[TSCTLR], matches) != 0u) {
        e.time_due = true;
    }
}

/* ------------------------------------------------------------------ */
/* What an instruction is                                              */
/* ------------------------------------------------------------------ */

static bool holds(uint32_t xpsr, uint32_t cond)
{
    const bool n = (xpsr & ARMV7M_N) != 0u;
    const bool z = (xpsr & ARMV7M_Z) != 0u;
    const bool c = (xpsr & ARMV7M_C) != 0u;
    const bool v = (xpsr & ARMV7M_V) != 0u;
    const bool is[8] = {z, c, n, v, c && !z, n == v, !z && n == v, true};

    return is[(cond >> 1) & 7u] != ((cond & 1u) != 0u && cond != 15u);
}

static bool read16(const armv7m_cpu_t *c, uint32_t at, uint32_t *v)
{
    /* Where there may be code: a device is not to be read for it. */
    return at < 0xA0000000u && (at >> 29) != 2u &&
           emu_bus_read(c->bus, at, 2u, v) == EMU_FAULT_NONE;
}

static uint32_t narrow_kind(uint32_t w)
{
    if ((w & 0xF000u) == 0x5000u) {
        return (w & 0x0E00u) < 0x0600u ? 2u : 1u;
    }
    if ((w >= 0x6000u && w < 0xA000u) || (w & 0xF000u) == 0xC000u) {
        return (w & 0x0800u) != 0u ? 1u : 2u;
    }
    if ((w & 0xF800u) == 0x4800u || (w & 0xFE00u) == 0xBC00u) {
        return 1u;
    }
    return (w & 0xFE00u) == 0xB400u ? 2u : 4u;
}

static void narrow(const armv7m_cpu_t *c, uint32_t w, struct insn *k)
{
    k->branch = true;
    if ((w & 0xF000u) == 0xD000u && (w & 0x0E00u) != 0x0E00u) {
        k->done = holds(c->xpsr, (w >> 8) & 15u); /* its own, in an IT block too */
    } else if ((w & 0xF500u) == 0xB100u) {
        k->done = (c->r[w & 7u] == 0u) != ((w & 0x0800u) != 0u);
    } else if ((w & 0xF800u) == 0xE000u) {
        /* B */
    } else if ((w & 0xFF07u) == 0x4700u || (e.part != M7 && (w & 0xFF00u) == 0x4700u)) {
        k->indirect = true; /* BX and BLX, whose last bits an ARMv8-M does not look
                             * at, and to the Non-secure state */
        k->link = (w & 0x80u) != 0u;
    } else if ((w & 0xFD87u) == 0x4487u || (w & 0xFF00u) == 0xBD00u) {
        k->indirect = true; /* ADD and MOV to the pc, and POP */
    } else {
        k->branch = false;
        k->kind = (uint8_t)narrow_kind(w);
    }
}

#if ARMV81M_ANY
/* ARMv8.1-M's loops (armv81m.c): the two that may go round or past one are direct
 * branches, made or not. DLS, LCTP and a branch told in advance are none. */
static void loops(const armv7m_cpu_t *c, uint32_t w, uint32_t w1, struct insn *k)
{
    const uint32_t left = c->r[ARMV7M_LR];
    const uint32_t size = (w >> 4) & 3u;

    k->kind = 4u;
    k->branch = (w & 0x0780u) == 0u && (w1 & 0x2000u) == 0u;
    if (!k->branch) {
        return;
    }
    if ((w & 0x4Fu) == 0x0Fu) { /* LE, that no count ends, and LETP */
        k->done = size == 0u   ? left > 1u
                  : size == 1u ? left > (16u >> armv81m_ltpsize(c))
                               : true;
    } else { /* WLS and WLSTP, past the loop */
        k->done = c->r[w & 15u] == 0u;
    }
}
#endif

static void wide(const armv7m_cpu_t *c, uint32_t w, uint32_t w1, struct insn *k)
{
    k->branch = true;
#if ARMV8M_ANY
    if (e.part != M7 && ((w & 0xFFF0u) == 0xE8D0u || (w & 0xFFF0u) == 0xF3B0u)) {
        uint16_t n = (uint16_t)w; /* TBB's and ISB's should-be bits, which an ARMv8-M */
        uint16_t n1 = (uint16_t)w1; /* does not look at */

        (void)armv8m_canonical(&n, &n1);
        w = n;
        w1 = n1;
    }
#endif
#if ARMV81M_ANY
    if (e.part == M55 && (w & 0xF800u) == 0xF000u && (w1 & 0xD001u) == 0xC001u) {
        loops(c, w, w1, k);
        return;
    }
#endif
    if ((w & 0xF800u) == 0xF000u && (w1 & 0x8000u) != 0u) {
        if ((w1 & 0x1000u) != 0u) {
            k->link = (w1 & 0x4000u) != 0u;
            return;
        }
        if ((w & 0x0380u) != 0x0380u) {
            k->done = holds(c->xpsr, (w >> 6) & 15u);
            return;
        }
        k->isb = w == 0xF3BFu && (w1 & 0xFFF0u) == 0x8F60u;
        k->branch = k->isb;
        k->kind = 4u;
        return;
    }
    if (((w & 0xFFF0u) == 0xE8D0u && (w1 & 0xFFE0u) == 0xF000u) || /* TBB, TBH */
        ((w & 0xFF70u) == 0xF850u && (w1 >> 12) == 15u) ||         /* LDR      */
        ((w & 0xFE50u) == 0xE810u && (w1 & 0x8000u) != 0u &&       /* LDM      */
         (e.part == M7 || w != 0xE89Fu))) {                        /* not CLRM */
        k->indirect = true;
        return;
    }
    k->branch = false;
    if (((w & 0xFE50u) == 0xF810u && (w1 >> 12) == 15u) ||
        (e.part != M7 && (w & 0xFFF0u) == 0xE840u && (w1 & 0xF03Fu) == 0xF000u)) {
        k->kind = 4u; /* PLD and PLI, which load nothing, and TT */
#if ARMV81M_ANY
    } else if (e.part == M55 && (w == 0xE89Fu || (w & 0xFFBFu) == 0xEC9Fu)) {
        k->kind = 4u; /* CLRM and VSCCLRM */
    } else if (e.part == M55 && (w & 0xFFF0u) == 0xEA50u && (w1 & 0xC000u) == 0x8000u) {
        k->kind = 4u; /* CSEL and its kin, a condition of whose own they have */
        k->selects = true;
        k->done = holds(c->xpsr, (w1 >> 4) & 15u);
#endif
    } else if ((w & 0xFE00u) == 0xE800u || (w & 0xFE00u) == 0xF800u ||
        ((w & 0xFE00u) == 0xEC00u && (w & 0xFFE0u) != 0xEC40u)) {
        k->kind = (w & 0x10u) != 0u ? 1u : 2u;
    } else {
        k->kind = 4u;
    }
}

static uint32_t level_of(const armv7m_cpu_t *c)
{
    return armv7m_handler_mode(c) ? HANDLER : THREAD;
}

void armv7m_etm_next(const armv7m_cpu_t *c, uint32_t pc, bool any)
{
    const uint32_t it = armv7m_it_get(c->xpsr);
    const bool in_it = (it & 15u) != 0u;
    struct insn k = {.valid = any,
                     .done = !in_it || holds(c->xpsr, it >> 4),
                     .pc = pc,
                     .level = (uint8_t)level_of(c)};
    uint32_t w = 0u;
    uint32_t w1 = 0u;

    if (any && read16(c, pc, &w)) {
        if (armv7m_insn_len((uint16_t)w) == 2u) {
            k.after = pc + 2u;
            narrow(c, w, &k);
        } else if (read16(c, pc + 2u, &w1)) {
            k.after = pc + 4u;
            wide(c, w, w1, &k);
        }
    }
    k.conditional = (in_it && !k.branch) || k.selects;
    e.k = k;
    e.ahead = false;
    e.spent = false;
}

void armv7m_etm_made(const armv7m_cpu_t *c)
{
    if (e.k.valid && !e.spent) {
        const uint32_t to = c->r[ARMV7M_PC];

        made(to, armv7m_is_exc_return(c, to) && armv7m_handler_mode(c));
    }
    e.k.valid = false; /* an interrupt that the JIT's dispatcher takes now is behind it */
}

/* ------------------------------------------------------------------ */
/* Translated code                                                     */
/* ------------------------------------------------------------------ */

/* An event field that is the same whatever is run, comparators of the pc apart, for
 * which the JIT stands aside: not the counter's. */
static bool steady(uint32_t field)
{
    const uint32_t n = field & 7u;
    const uint32_t first = (field & 0x80u) != 0u ? 2u * n : n;
    const uint32_t last = (field & 0x80u) != 0u ? first + 1u : n;

    return !((first <= 2u && last >= 2u && ((e.reg[RSCTLR2] >> 16) & 7u) == 2u) ||
             (first <= 3u && last >= 3u && ((e.reg[RSCTLR3] >> 16) & 7u) == 2u));
}

/*
 * Is a branch all that has to be told? An instruction that is none changes nothing
 * then that the one before it had not, but the time, and that something has been run
 * since the last branch (made, trace). The registers do not change while it is on.
 */
bool armv7m_etm_quiet(void)
{
    if (conditions() != 0u || !steady(e.reg[VICTLR]) || !steady(e.reg[TSCTLR])) {
        return false;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t event = e.reg[EVENTCTL0R] >> (8u * i);

        if (((e.reg[EVENTCTL1R] >> i) & 1u) != 0u &&
            (!steady(event) || selected(event, 0u) != 0u)) {
            return false;
        }
    }
    return true;
}

bool armv7m_etm_atom(const armv7m_cpu_t *c, uint16_t w, uint16_t w1)
{
    struct insn k = {.valid = true};

    if (armv7m_insn_len(w) == 2u) {
        narrow(c, w, &k);
    } else {
        wide(c, w, w1, &k);
    }
    return k.branch;
}

static void expect(uint32_t pc, uint32_t level)
{
    e.k = (struct insn){.valid = true, .done = true, .pc = pc,
                        .level = (uint8_t)level};
    e.ahead = true;
    e.spent = false;
}

void armv7m_etm_resume(const armv7m_cpu_t *c)
{
    const uint32_t pc = c->r[ARMV7M_PC];

    armv7m_etm_reached(c, pc); /* by the blocks of the run before, if nobody asked */
    /* An EXC_RETURN is the interpreter's, and no instruction. */
    if (!(armv7m_is_exc_return(c, pc) && armv7m_handler_mode(c))) {
        expect(pc, level_of(c));
    }
}

void armv7m_etm_rest(void)
{
    e.ahead = false;
}

/* How many instructions there are from `at` to `end`, which have been fetched. */
static uint32_t between(const armv7m_cpu_t *c, uint32_t at, uint32_t end)
{
    uint32_t n = 0u;
    uint16_t w;

    while (at < end && emu_bus_fetch16(c->bus, at, &w) == EMU_FAULT_NONE) {
        at += armv7m_insn_len(w);
        n++;
    }
    return n;
}

void armv7m_etm_reached(const armv7m_cpu_t *c, uint32_t pc)
{
    if (!e.ahead || pc == e.k.pc) {
        return;
    }
    made(pc, false); /* one for them all */
    if (option(CYCLES)) {
        e.time += between(c, e.k.pc, pc) - 1u;
    }
    e.k.pc = pc;
}

void armv7m_etm_branch(const armv7m_cpu_t *c, uint32_t pc, uint32_t to,
                       uint32_t kind)
{
    const uint32_t level = e.k.level;

    armv7m_etm_reached(c, pc);
    e.k.branch = true;
    e.k.isb = kind == ARMV7M_ETM_ISB;
    e.k.done = kind != ARMV7M_ETM_DIRECT || (to & 1u) != 0u;
    e.k.link = kind == ARMV7M_ETM_CALL || kind == ARMV7M_ETM_INDIRECT_CALL;
    e.k.indirect = kind == ARMV7M_ETM_INDIRECT || kind == ARMV7M_ETM_INDIRECT_CALL;
    e.k.after = pc + (kind == ARMV7M_ETM_INDIRECT_CALL ? 2u : 4u); /* a call's: BLX is
                                                                    * a halfword */
    to &= ~1u;
    made(to, false);
    expect(to, level);
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

static void exception(uint32_t type, uint32_t from, uint32_t level)
{
    uint8_t b[3] = {0x06u, (uint8_t)((type & 31u) << 1), (uint8_t)(type >> 5)};
    bool where = true; /* from where it returns to is where a branch had gone */

    let_go();
    if (e.moved) {
        let_context(e.level);
    }
    e.again = false; /* said, or what comes behind the exception says it */
    if (e.chain) {
        /* a handler's, that it goes on from as if there had been a return */
    } else if (e.due) {
        from = e.due_at;
        level = e.due_level;
    } else {
        where = false;
    }
    b[1] |= where ? 0x40u : 0x01u;
    if (type > 31u) {
        b[1] |= 0x80u;
        out(b, 3u);
    } else {
        out(b, 2u);
    }
    address(from, level);
    e.open = false;
    e.uncommitted = true;
    if (e.part == M7) {
        e.depth = 0u;
    }
}

void armv7m_etm_enter(const armv7m_cpu_t *c, uint32_t exc, uint32_t from)
{
    const uint32_t handler = c->r[ARMV7M_PC];
    const bool ahead = e.ahead;

    armv7m_etm_reached(c, from);
    if (e.k.valid && !e.chain && from != e.k.pc) {
        made(from, false); /* an SVC, which has been made */
        e.spent = true;
    }
    e.waits = false;
    if (e.tracing) {
        const uint32_t level = !e.chain        ? e.k.level
                               : e.part == M33 ? HANDLER
                               : (c->r[ARMV7M_LR] & 8u) != 0u ? THREAD
                                                              : HANDLER;

        exception(exc < 24u ? exc : exc - 16u + 0x200u,
                  e.chain ? TAIL_CHAINED : from, level);
        go_to(handler, HANDLER);
        if (option(TIMES)) {
            e.time_due = true;
            e.moved = true;
            let_address();
            say_time();
        }
    }
    e.chain = false;
    if (ahead) {
        expect(handler, HANDLER);
        return;
    }

    const bool spent = e.spent;

    armv7m_etm_next(c, handler, true);
    e.spent = spent;
}

void armv7m_etm_exit(void)
{
    e.chain = true;
    e.due = false;
    e.waits = false;
    if (e.part == M7) {
        e.depth = 0u;
    }
    if (e.tracing) {
        let_go();
        out1(0x07u);
        e.time_due = true;
        say_time();
    }
}

void armv7m_etm_return(const armv7m_cpu_t *c)
{
    const uint32_t to = c->r[ARMV7M_PC];

    e.chain = false;
    if (e.tracing) {
        go_to(to, level_of(c));
    }
    armv7m_etm_next(c, to, true);
}

void armv7m_etm_lazy(const armv7m_cpu_t *c, uint32_t pc)
{
    armv7m_etm_reached(c, pc);
    if (e.tracing && e.part == M7) {
        exception(LAZY_SAVE, e.k.pc, e.k.level);
        go_to(e.k.pc, e.k.level);
    }
}

void armv7m_etm_flush(void)
{
    if (e.enabled) {
        let_atoms();
    }
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

bool armv7m_etm_enabled(void)
{
    return e.enabled;
}

static void turn_on(bool debugger)
{
    memset(&e.k, 0, sizeof(e) - offsetof(struct etm, k));
    e.enabled = true;
    e.waits = e.part != M7 && !debugger;
    e.counter = e.reg[CNTRLDVR0];
}

static void turn_off(void)
{
    static const uint8_t k_discard[2] = {0u, 3u};

    if (e.tracing) {
        trace_off();
    }
    if (e.begun) {
        out(k_discard, 2u);
    }
    e.enabled = false;
}

void armv7m_etm_cut(void)
{
    e.enabled = e.enabled && e.part != M7;
}

void armv7m_etm_reset(const armv7m_cpu_t *c)
{
    memset(&e, 0, sizeof(e));
    e.part = PART(c);
    for (uint32_t i = 0u; i < REGISTERS; i++) {
        e.reg[i] = k_register[i].fixed;
    }
    e.locked = e.part == M7;
}

uint32_t armv7m_etm_read(uint32_t off, bool debugger)
{
    for (uint32_t i = 0u; i < REGISTERS; i++) {
        if (k_register[i].at == off) {
            return e.reg[i];
        }
    }
    for (uint32_t i = 0u; i < sizeof(k_id) / sizeof(k_id[0]); i++) {
        if (k_id[i].at == off) {
            return k_id[i].v[e.part];
        }
    }
    switch (off) {
    case PRGCTLR:
        return e.enabled ? 1u : 0u;
    case STATR: /* idle, and its registers to be believed */
        return e.enabled ? 0u : 3u;
    case 0xFA4u:
        return e.claim;
    case 0xFB4u:
        return debugger || e.part != M7 ? 0u : e.locked ? 3u : 1u;
    default:
        return 0u;
    }
}

void armv7m_etm_write(uint32_t off, uint32_t v, bool debugger)
{
    if (off == 0xFB0u) {
        e.locked = v != 0xC5ACCE55u && e.part == M7;
        return;
    }
    if (e.locked && !debugger) {
        return;
    }
    if (off == PRGCTLR) {
        if ((v & 1u) != 0u && !e.enabled) {
            turn_on(debugger);
        } else if ((v & 1u) == 0u && e.enabled) {
            turn_off();
        }
    } else if (off == 0xFA0u) {
        e.claim |= v & 15u;
    } else if (off == 0xFA4u) {
        e.claim &= ~v;
    } else if (!e.enabled) { /* and while it traces nothing of it can be changed */
        for (uint32_t i = 0u; i < REGISTERS; i++) {
            if (k_register[i].at == off) {
                e.reg[i] = (v & k_register[i].writable[e.part]) | k_register[i].fixed;
            }
        }
    }
}

#endif /* ARMV7M_TU */
