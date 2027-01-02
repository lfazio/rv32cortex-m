/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_tu.c - the trace units of a Cortex-M7, an M33 and an M55: the DWT, which
 * watches, the ITM, which a program writes to and which makes the packets, and the
 * TPIU, whose pin they leave by, and the ETM's, which is armv7m_etm.c (docs/trace.md).
 *
 * The registers and the packets are the ARMv7-M ARM's, chapters C1.7, C1.8 and
 * C1.10 and appendix D4. Where it leaves a choice, or says less than a debugger
 * sees, this is what an STM32F746 answered (tests/armv7m-diff/swo.c): which of an
 * access's bytes are compared, which comparator's number a packet has when
 * several match, what a user may write. An M33's and an M55's comparators are other
 * registers, the ARMv8-M ARM's (chapters B14 and F1), and what it leaves open is
 * an RP2350's answers and an STM32N657's (swo8.c).
 *
 * **The time is instructions retired**, one a cycle, here as in SysTick: a
 * duration read from these packets counts instructions. Nothing is ever lost --
 * whoever takes the bytes is waited for -- so there is no Overflow packet.
 *
 * Not modelled: global timestamps; and the counters of cycles lost (CPICNT and the
 * four after it are storage, and never overflow), an instruction being one cycle.
 * A comparator's debug event, functions 4 to 7 and ARMv8-M's action 1, is found here and
 * is armv7m_debug.c's from there on.
 */
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_etm.h"

#include "emu/emu_bus.h"

#include "armv81m_pmu.h"

#include <string.h>

#if ARMV7M_TU

/* An M55 has eight. */
#if ARMV81M_ANY
#define COMPARATORS 8u
#define COMPARATORS_OF(c) (armv7m_is_v81(c) ? 8u : 4u)
#else
#define COMPARATORS 4u
#define COMPARATORS_OF(c) ((void)(c), 4u)
#endif

#if ARMV8M_ANY
#define V8 g.v8
#else
#define V8 false
#endif

/* DWT_CTRL */
#define CYCCNTENA 1u
#define CYCTAP (1u << 9)
#define PCSAMPLENA (1u << 12)
#define EXCTRCENA (1u << 16)
#define CYCEVTENA (1u << 22)
#define CTRL_WRITABLE 0x007F1FFFu
#define POSTINIT_FIELD 0x000001E0u

/* DWT_FUNCTIONn */
#define FUNCTION 0xFu
#define EMITRANGE (1u << 5)
#define CYCMATCH (1u << 7)
#define DATAVMATCH (1u << 8)
#define LNK1ENA (1u << 9)
#define MATCHED (1u << 24)
#define FUNCTION_PC 8u /* and 4: a comparator of the pc */
#define EVENT(fn) ((fn) >= 4u && (fn) <= 7u)

/*
 * ARMv8-M's DWT_FUNCTIONn is another register: MATCH, which is what is compared and
 * with what, ACTION and DATAVSIZE. Two in a row make a range, whose end the second
 * has, or a value at an address, and then the value is the second's.
 */
#define V8_WRITABLE 0x00000C3Fu
#define V8_CYCLE 1u
#define V8_PC 2u
#define V8_PC_LIMIT 3u
#define V8_ADDRESS 4u /* and 5 of a store, 6 of a load; 12 to 14, and its value is said */
#define V8_LIMIT 7u
#define V8_VALUE 8u /* and 9 and 10 */
#define V8_LINKED 11u
#define V8_DATA 8u /* the bit that makes of 4 to 6 12 to 14 */
#define ACT_EVENT 1u
#define ACT_MATCH 2u
#define ACT_MORE 3u
#define NUMBERED 4u /* as many as a packet has numbers for */

/* DWT_FUNCTIONn.ID, what each of them can compare: an M33's, and an M55's. Bit 2 is
 * of values, and bit 4 of the second of a pair. */
#if ARMV8M_ANY
static const uint8_t k_can[2][8] = {{0x0Bu, 0x1Au, 0x0Au, 0x1Eu},
                                    {0x0Bu, 0x1Eu, 0x0Au, 0x1Eu, 0x0Au, 0x1Au, 0x0Au,
                                     0x1Au}};
#define CAN(n) ((uint32_t)k_can[g.has == 8u][n] << 27)
#else
#define CAN(n) 0u
#endif
#define CAN_VALUE (4u << 27)
#define CAN_LINK (16u << 27)

/* ITM_TCR */
#define ITMENA 1u
#define TSENA 2u
#define SYNCENA 4u
#define TXENA 8u
#define TCR_WRITABLE 0x007F0C0Fu

/* The local timestamp is sent when it has come to this with nothing else to
 * say: the F746's, which does not wait for the counter's 28 bits. */
#define IDLE_STAMP 1999999u

#define UNLOCK 0xC5ACCE55u

/* The most words one instruction or one frame moves: VLDM's; and a frame. */
#define VALUES 34u
#define FRAME 26u

struct held {
    uint32_t v;
    uint8_t head;
    uint8_t size;
};

/*
 * An access as ARMv8-M's comparators have it, which is the bus's: an M33's has at most
 * a word, and one that is not aligned is two or three of them; an M55's has up to
 * eight bytes, wherever they begin, and of a vector's some may be left out.
 */
struct piece {
    uint32_t addr;
    uint32_t span; /* the bytes from there */
    uint32_t has;  /* and a bit for each that it is about */
    uint32_t size; /* an element's: no value is wider */
    uint64_t v;
    bool write;
    bool refused; /* by the bus: it has no value */

    /* While it is put together. */
    uint32_t room;
    bool vector;
    bool live;
};

static struct {
    emu_swo_fn fn;
    void *ctx;
    bool parallel; /* and not the pin */
} g_swo;

static struct {
    bool on;   /* DEMCR.TRCENA */
    bool said; /* since the last slice's end */

    /* What is on, worked out when a register is written (look). */
    bool step;    /* each instruction has to be seen */
    bool samples; /* a moment of the cycle counter has */
    bool cycle;   /* comparator 0 compares CYCCNT */
    bool pcs;     /* one compares the pc */
    bool pmu;     /* there are performance counters (armv81m_pmu.c) */
    bool looks;   /* one of which counts what has to be looked for */
    bool alarm;   /* or has an interrupt, and counts what passes */
    bool event;   /* a comparator of the pc, or of the cycles, has a debug event */

    uint64_t at; /* of `retired`, how far these have been brought */

    /* The DWT */
    uint32_t ctrl;
    uint32_t cyccnt;
    uint32_t postcnt;
    uint32_t count[5];
    uint32_t comp[COMPARATORS];
    uint32_t mask[COMPARATORS];
    uint32_t function[COMPARATORS];
    bool dwt_locked;
    bool v8;     /* the comparators are ARMv8-M's */
    uint8_t has; /* and how many there are */

    /* The ITM */
    uint32_t ter;
    uint32_t tpr;
    uint32_t tcr;
    bool itm_locked;
    uint64_t stamped; /* the last timestamp's time              */
    uint64_t due_at;  /* and of the packets that have none yet  */
    bool due;

    /* The TPIU */
    uint32_t cspsr;
    uint32_t acpr;
    uint32_t sppr;
    uint32_t ffcr;
    uint32_t itctrl;
    uint32_t claim;

    /* Its formatter: a frame of the two streams, and the byte that is held until
     * it is known whose the next is. */
    uint8_t frame[16];
    uint32_t placed;
    uint32_t stream; /* whose the bytes are that a frame has no name for */
    bool waits;
    uint8_t waiting;
    bool synced; /* on the parallel port, by which there is a mark between frames */

    /* An exception was entered or left in this step, and to where; and where the
     * last that was entered returns to. */
    bool landed;
    uint32_t landed_at;
    uint32_t from;

    /* The exceptions of a translated block, whose time is not known until it ends:
     * an entry, and those that its frame has raised. */
    uint32_t late;
    uint16_t late_what[8];

    /* An instruction's values, which follow all of its addresses; and a return's
     * pcs, which like its values follow the packet that says to where it was. */
    bool returning;
    uint32_t values;
    uint32_t pcs_held;
    uint32_t held_pc;
    struct held value[VALUES];
    uint8_t pc_head[FRAME];

    /* ARMv8-M's: the ranges of pcs that the last instruction was in, by their first
     * comparator, and the access that an M55 is at. */
    uint32_t inside;
    uint32_t place; /* what its own pc has made them ask for */
    uint32_t match;
    struct piece piece;
} g;

/* ------------------------------------------------------------------ */
/* Packets                                                             */
/* ------------------------------------------------------------------ */

static void leave(const uint8_t *b, uint32_t n)
{
    /* SPPR 0 is the parallel port: other pins, and other listeners. */
    if (g_swo.fn != NULL && (g.sppr == 0u) == g_swo.parallel) {
        g_swo.fn(g_swo.ctx, b, n);
        g.said = true;
    }
}

/* Where frames begin, for who came late: the parallel port's alone, an M7 having none
 * on its serial one. */
static const uint8_t k_full_sync[] = {0xFFu, 0xFFu, 0xFFu, 0x7Fu};

/*
 * Two bytes of a frame, or its last one alone (IHI 0029, chapter D4). The first is
 * of the stream that there is, its lowest bit in the frame's sixteenth byte; or it
 * says whose the next are, and that bit that the second is still of the one before.
 */
static void place(uint32_t first, uint32_t bit, uint32_t second)
{
    const uint32_t at = g.placed;

    if (at == 0u && g.sppr == 0u && !g.synced) {
        g.synced = true;
        leave(k_full_sync, sizeof(k_full_sync));
    }

    g.frame[at] = (uint8_t)first;
    g.frame[15] |= (uint8_t)(bit << (at >> 1));
    if (at < 14u) {
        g.frame[at + 1u] = (uint8_t)second;
        g.placed = at + 2u;
    } else {
        g.placed = 0u;
        leave(g.frame, sizeof(g.frame));
        memset(g.frame, 0, sizeof(g.frame));
    }
}

static void place_data(uint8_t b, uint32_t second)
{
    place(b & 0xFEu, b & 1u, second);
}

static void place_id(uint32_t id, bool late, uint32_t second)
{
    g.stream = id;
    place((id << 1) | 1u, late ? 1u : 0u, second);
}

static void put(uint32_t id, uint8_t b)
{
    if (g.waits) {
        g.waits = false;
        if (g.placed == 14u) {
            place_data(g.waiting, 0u);
        } else if (id == g.stream) {
            place_data(g.waiting, b);
            return;
        } else {
            place_id(id, true, g.waiting);
        }
    }
    if (id != g.stream) {
        const bool alone = g.placed == 14u;

        place_id(id, false, b);
        if (!alone) {
            return;
        }
    }
    g.waits = true;
    g.waiting = b;
}

/*
 * The frame as far as it is, sent: the rest of it is nobody's, whose number is 0. The
 * part never does it, whatever FFCR is told, and there the end of a trace is seen when
 * something comes behind it. Here nothing does once the program is over.
 */
static void complete(void)
{
    if (g.waits) {
        g.waits = false;
        if (g.placed == 14u) {
            place_data(g.waiting, 0u);
        } else {
            place_id(0u, true, g.waiting);
        }
    }
    if (g.placed != 0u && g.stream != 0u) {
        place_id(0u, false, 0u);
    }
    while (g.placed != 0u) {
        place_data(0u, 0u);
    }
}

/* Whoever listens may have what has left. */
static void hand_on(void)
{
    if (g.said) {
        g.said = false;
        g_swo.fn(g_swo.ctx, NULL, 0u);
    }
}

/* The parallel port has no other way. */
static bool formats(void)
{
    return g.sppr == 0u || (g.ffcr & 2u) != 0u;
}

static void format(uint32_t id, const uint8_t *b, uint32_t n)
{
    if (g_swo.fn == NULL || id == 0u) {
        return;
    }
    for (uint32_t i = 0u; i < n; i++) {
        put(id, b[i]);
    }
}

static void say(const uint8_t *b, uint32_t n)
{
    if (formats()) {
        format((g.tcr >> 16) & 0x7Fu, b, n);
    } else {
        leave(b, n);
    }
}

/* Without the formatter the ITM's bytes are the only ones that leave. */
void armv7m_tu_etm_says(uint32_t id, const uint8_t *b, uint32_t n)
{
    if (formats()) {
        format(id, b, n);
    }
}

static bool stamps(void)
{
    return g.on && (g.tcr & (ITMENA | TSENA)) == (ITMENA | TSENA);
}

/* A local timestamp: what went by since the one before, up to `t`. */
static void stamp(uint64_t t)
{
    uint32_t v = (uint32_t)(t - g.stamped);
    uint8_t b[5];
    uint32_t n = 1u;

    if (v >= 1u && v <= 6u) {
        b[0] = (uint8_t)(v << 4);
    } else {
        b[0] = 0xC0u;
        do {
            b[n] = (uint8_t)(v & 0x7Fu);
            v >>= 7;
            if (v != 0u) {
                b[n] |= 0x80u;
            }
            n++;
        } while (v != 0u);
    }
    say(b, n);
    g.stamped = t;
}

/* One time for all the packets of one instruction, behind them. */
static void stamp_due(void)
{
    if (g.due) {
        g.due = false;
        stamp(g.due_at);
    }
}

static void packet(uint32_t head, uint32_t v, uint32_t size)
{
    const uint8_t b[5] = {(uint8_t)head, (uint8_t)v, (uint8_t)(v >> 8),
                          (uint8_t)(v >> 16), (uint8_t)(v >> 24)};

    if (stamps()) {
        g.due = true;
        g.due_at = g.at;
    }
    say(b, 1u + size);
}

#define EXCEPTION 0x0Eu /* the header of an exception's packet */

/* The size field: 1, 2 and 3 for 1, 2 and 4 bytes. */
static uint32_t ss(uint32_t size)
{
    return size == 4u ? 3u : size;
}

static bool dwt_speaks(void)
{
    return g.on && (g.tcr & TXENA) != 0u;
}

static void say_held(void)
{
    for (uint32_t i = 0u; i < g.pcs_held; i++) {
        packet(g.pc_head[i], g.held_pc, 4u);
    }
    for (uint32_t i = 0u; i < g.values; i++) {
        packet(g.value[i].head, g.value[i].v, g.value[i].size);
    }
    g.pcs_held = 0u;
    g.values = 0u;
    g.returning = false;
}

/* The pc of the access that comparator n has. */
static void say_pc(uint32_t n, uint32_t pc)
{
    const uint8_t head = (uint8_t)(0x47u | (n << 4));

    if (g.returning && g.pcs_held < FRAME) {
        g.held_pc = pc; /* the return's own, for each of its words */
        g.pc_head[g.pcs_held++] = head;
    } else {
        packet(head, pc, 4u);
    }
}

/* ------------------------------------------------------------------ */
/* What has to be watched                                              */
/* ------------------------------------------------------------------ */

static void empty_paths(armv7m_cpu_t *c)
{
    c->bus->data_span = 0u;
    c->bus->rodata_span = 0u;
}

/* Does CYCCNT run? An M55's has two names, and two enables. */
static bool cycles(void)
{
#if ARMV81M_PMU
    if (g.pmu && armv81m_pmu_cycles()) {
        return g.on;
    }
#endif
    return g.on && (g.ctrl & CYCCNTENA) != 0u;
}

void armv7m_tu_look(armv7m_cpu_t *c)
{
    const bool heard = g_swo.fn != NULL && dwt_speaks();
    const bool counts = cycles();
    const bool exceptions = heard && (g.ctrl & EXCTRCENA) != 0u;
    bool data = false;
    bool events = false;
    bool event_pcs = false;

    g.pcs = false;
    g.cycle = false;
    for (uint32_t n = 0u; g.on && n < g.has; n++) {
        const uint32_t fn = g.function[n] & FUNCTION;

        if (V8) {
            g.pcs = g.pcs || fn == V8_PC;
            g.cycle = g.cycle || (n == 0u && fn == V8_CYCLE && counts);
            data = data || fn >= V8_ADDRESS;
            if (fn != 0u && ((g.function[n] >> 4) & 3u) == ACT_EVENT) {
                events = true;
                event_pcs = event_pcs || fn == V8_PC;
            }
            continue;
        }
        if (fn == 0u) {
            continue;
        }
        events = events || EVENT(fn);
        if ((g.function[n] & CYCMATCH) != 0u) { /* which only the first has */
            g.cycle = counts;
        } else if (fn == FUNCTION_PC || fn == 4u) {
            g.pcs = true;
            event_pcs = event_pcs || fn == 4u;
        } else {
            data = true;
        }
    }
    g.samples = heard && counts && (g.ctrl & (PCSAMPLENA | CYCEVTENA)) != 0u;

#if ARMV81M_PMU
    g.looks = g.pmu && armv81m_pmu_watches(g.on);
    g.alarm = g.pmu && g.on && armv81m_pmu_alarms();
#endif
    armv7m_dbg_look(c, events, event_pcs);

    const bool etm = armv7m_etm_enabled();
    const bool each = data || g.pcs || g.looks;

    const bool moments = g.samples || g.cycle || g.alarm;

    g.step = each || etm || (exceptions && stamps());
    c->tu.data = data;
    c->tu.exceptions = exceptions || g.step || c->dbg.each;
    c->tu.own = g.step || moments;
    c->tu.watch = c->tu.own || c->dbg.each;
    c->tu.aside =
        each || moments || (etm && !armv7m_etm_quiet()) || c->dbg.each;
    c->tu.traced = etm && !c->tu.aside;
    c->jit_blocked = c->tu.aside;
}

/* Something else is about to be said, from inside of a block: what the ETM has to say
 * of the instructions before it comes first. */
static void etm_so_far(const armv7m_cpu_t *c)
{
    if (c->tu.traced) {
        armv7m_etm_reached(c, c->r[ARMV7M_PC]);
    }
}

/* ------------------------------------------------------------------ */
/* The time                                                            */
/* ------------------------------------------------------------------ */

static uint32_t tap_bit(void)
{
    return (g.ctrl & CYCTAP) != 0u ? 10u : 6u;
}

/* The bit of CYCCNT whose turning sends a synchronization packet, or 0. */
static uint32_t sync_bit(void)
{
    const uint32_t tap = (g.ctrl >> 10) & 3u;

    return (tap == 0u || (g.tcr & (ITMENA | SYNCENA)) != (ITMENA | SYNCENA))
               ? 0u
               : 22u + 2u * tap;
}

static uint32_t until_turn(uint32_t bit)
{
    return (1u << bit) - (g.cyccnt & ((1u << bit) - 1u));
}

static uint64_t least(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

/* POSTCNT's clock, and at the end of its count a sample or an event. */
static void tick(const armv7m_cpu_t *c)
{
    if (g.postcnt != 0u) {
        g.postcnt--;
        return;
    }
    g.postcnt = (g.ctrl >> 1) & 15u;
    if (!dwt_speaks()) {
        return;
    }
    if ((g.ctrl & PCSAMPLENA) != 0u) {
        const uint32_t pc = c->r[ARMV7M_PC];

        packet(0x17u,
               armv7m_is_exc_return(c, pc) && armv7m_handler_mode(c) ? c->tu.pc : pc,
               4u);
    } else {
        packet(0x05u, 0x20u, 1u);
    }
}

static void v8_moment(uint32_t pc);

/* Brought up to now: what the cycle counter did meanwhile, and the times. */
static void to_now(const armv7m_cpu_t *c)
{
    const uint64_t now = c->retired;
    const bool counts = cycles();
    const bool ticks = counts && (g.ctrl & (PCSAMPLENA | CYCEVTENA)) != 0u;
    const uint32_t sync = counts ? sync_bit() : 0u;

    while (g.at < now) {
        uint64_t step = least(now - g.at, 0x40000000u);

        stamp_due();
        if (ticks) {
            step = least(step, until_turn(tap_bit()));
        }
        if (sync != 0u) {
            step = least(step, until_turn(sync));
        }
        if (stamps()) {
            step = least(step, g.stamped + IDLE_STAMP - g.at);
        }
        g.at += step;
#if ARMV81M_PMU
        if (g.pmu && g.on) {
            armv81m_pmu_went((uint32_t)step,
                             counts && g.cyccnt + (uint32_t)step < g.cyccnt);
        }
#endif
        if (stamps() && g.at == g.stamped + IDLE_STAMP) {
            stamp(g.at);
        }
        if (!counts) {
            continue;
        }

        const uint32_t was = g.cyccnt;

        g.cyccnt += (uint32_t)step;
        if (sync != 0u && ((was ^ g.cyccnt) >> sync & 1u) != 0u) {
            static const uint8_t k_sync[] = {0u, 0u, 0u, 0u, 0u, 0x80u};

            say(k_sync, sizeof(k_sync));
            if (g.sppr == 0u) {
                complete();
                g.synced = false; /* and the next one has one in front of it */
            }
        }
        if (g.cycle && g.cyccnt == g.comp[0]) { /* the loop stopped there: undisturbed */
            /* The pc, or MATCHED alone, or that and an event; no other does anything. */
            const uint32_t fn = g.function[0] & FUNCTION;

            g.event = g.event || (V8 ? ((g.function[0] >> 4) & 3u) == ACT_EVENT : EVENT(fn));
            if (V8) {
                v8_moment(c->r[ARMV7M_PC]);
                continue;
            }
            if (fn == 1u && dwt_speaks()) {
                packet(0x47u, c->r[ARMV7M_PC], 4u);
            }
            if (fn == 1u || fn == FUNCTION_PC || fn == 4u) {
                g.function[0] |= MATCHED;
            }
        }
        if (ticks && ((was ^ g.cyccnt) >> tap_bit() & 1u) != 0u) {
            tick(c);
        }
    }
    for (uint32_t i = 0u; i < g.late; i++) {
        packet(EXCEPTION, g.late_what[i], 2u);
    }
    g.late = 0u;
}

/* Between two blocks of translated code, which have been counted. */
void armv7m_tu_between(const armv7m_cpu_t *c)
{
    if (g.on) {
        to_now(c);
    }
}

/* How long nothing but the loop is needed, where only moments are watched. */
static uint32_t undisturbed(void)
{
    uint64_t n = 0x40000000u;

    if (g.samples) {
        n = least(n, until_turn(tap_bit()) + ((uint64_t)g.postcnt << tap_bit()));
    }
    if (g.cycle && g.comp[0] != g.cyccnt) {
        n = least(n, (uint32_t)(g.comp[0] - g.cyccnt));
    }
#if ARMV81M_PMU
    if (g.alarm) {
        n = least(n, armv81m_pmu_until(g.cyccnt));
    }
#endif
    return (uint32_t)n;
}

/* ------------------------------------------------------------------ */
/* ARMv8-M's comparators                                               */
/* ------------------------------------------------------------------ */

static uint32_t match_of(uint32_t n)
{
    return n < g.has ? g.function[n] & FUNCTION : 0u;
}

static uint32_t action_of(uint32_t n)
{
    return (g.function[n] >> 4) & 3u;
}

static uint32_t wide_of(uint32_t n)
{
    return 1u << ((g.function[n] >> 10) & 3u);
}

/* Is the next one where the range of comparator n ends? */
static bool ranges(uint32_t n)
{
    const uint32_t limit = match_of(n) == V8_PC ? V8_PC_LIMIT : V8_LIMIT;

    return match_of(n + 1u) == limit && (CAN(n + 1u) & CAN_LINK) != 0u;
}

/* The pc or the address in a range, with no more bytes than differ from the limit's. */
static void say_near(uint32_t head, uint32_t n, uint32_t v)
{
    const uint32_t differs = v ^ g.comp[n];
    const uint32_t size = differs < 0x100u ? 1u : differs < 0x10000u ? 2u : 4u;

    packet(head | (n << 4) | ss(size), v, size);
}

#define NEAR_PC 0x44u
#define NEAR_ADDRESS 0x4Cu

/* The pc of an access, or at a moment: whole, however near what is compared is. */
static void say_whole(uint32_t n, uint32_t pc)
{
    packet(0x47u | (n << 4), pc, 4u);
}

/* That it has matched, and no more: an odd pc of one byte. */
static void say_match(uint32_t n)
{
    packet(0x45u | (n << 4), 1u, 1u);
}

/* Of several that ask for the same packet, the first has its number on it; and there
 * are four numbers. An instruction and the first access that it makes are one in this. */
static void asks(uint32_t *who, uint32_t n)
{
    if (n < *who) {
        *who = n;
    }
}

/* Comparator 0 has the cycle counter's. */
static void v8_moment(uint32_t pc)
{
    g.function[0] |= action_of(0u) == ACT_EVENT ? 0u : MATCHED;
    if (!dwt_speaks()) {
        return;
    }
    if (action_of(0u) == ACT_MORE) {
        say_whole(0u, pc);
    } else if (action_of(0u) == ACT_MATCH) {
        say_match(0u);
    }
}

static bool v8_has(uint32_t n, uint32_t pc)
{
    if (match_of(n) != V8_PC) {
        return n != 0u && match_of(n) == V8_PC_LIMIT && match_of(n - 1u) == V8_PC &&
               ranges(n - 1u) && v8_has(n - 1u, pc);
    }
    return ranges(n) ? pc >= g.comp[n] && pc <= g.comp[n + 1u] : pc == g.comp[n];
}

/*
 * An instruction about to be made. A range says the first that is executed in it, and
 * then nothing until it has been left (RMLMQ, IVHHW); the parts say a second one too,
 * where it is issued with the first, and here nothing is.
 */
static void v8_pc_compared(uint32_t pc)
{
    uint32_t inside = 0u;

    for (uint32_t n = 0u; n < g.has; n++) {
        if (!v8_has(n, pc)) {
            continue;
        }
        if (match_of(n) != V8_PC) {
            g.function[n] |= MATCHED;
            continue;
        }
        if (action_of(n) == ACT_EVENT) {
            g.event = true;
        } else {
            g.function[n] |= MATCHED;
        }
        if (ranges(n)) {
            inside |= 1u << n;
            if ((g.inside >> n & 1u) != 0u) {
                continue;
            }
            if (action_of(n + 1u) == ACT_MORE) {
                asks(&g.place, n + 1u);
            }
        }
        if (action_of(n) == ACT_MATCH) {
            asks(&g.match, n);
        }
    }
    g.inside = inside;
}

/* Which bytes of an access comparator n has the address of, a bit each. */
static uint32_t v8_bytes(uint32_t n, const struct piece *p)
{
    const uint32_t fn = match_of(n);
    const uint32_t kind = fn & 3u;
    const uint32_t from = g.comp[n];
    uint32_t to = from + wide_of(n) - 1u;
    uint32_t has = 0u;

    if ((fn & V8_ADDRESS) == 0u || kind == 3u || kind == (p->write ? 2u : 1u) ||
        (n >= NUMBERED && (fn & V8_DATA) != 0u)) {
        return 0u;
    }
    if (match_of(n + 1u) == V8_LINKED && wide_of(n + 1u) != wide_of(n) &&
        (CAN(n + 1u) & CAN_VALUE) != 0u) {
        return 0u; /* a pair that is none, neither of which has anything */
    }
    if (ranges(n)) {
        if (wide_of(n) != 1u || wide_of(n + 1u) != 1u) {
            return 0u;
        }
        to = g.comp[n + 1u];
    } else if ((from & (wide_of(n) - 1u)) != 0u) {
        return 0u;
    }
    for (uint32_t i = 0u; i < p->span; i++) {
        const uint32_t at = p->addr + i;

        if (at >= from && at <= to) {
            has |= 1u << i;
        }
    }
    return has & p->has;
}

/* Is it there, at `at`? A byte of the value is for one place in a word. */
static bool value_at(uint32_t n, const struct piece *p, uint32_t at)
{
    for (uint32_t i = 0u; i < wide_of(n); i++) {
        const uint32_t k = at + i - p->addr;
        const uint32_t lane = 8u * ((at + i) & 3u);

        if (k >= p->span || (p->has >> k & 1u) == 0u ||
            (((uint32_t)(p->v >> (8u * k)) & ~(g.mask[n] >> lane)) & 0xFFu) !=
                ((g.comp[n] >> lane) & 0xFFu)) {
            return false;
        }
    }
    return true;
}

/* A comparator of a value, alone or behind one that has its address. */
static bool v8_value(uint32_t n, const struct piece *p)
{
    const uint32_t fn = match_of(n);
    const uint32_t wide = wide_of(n);

    if (fn < V8_VALUE || fn > V8_LINKED || (CAN(n) & CAN_VALUE) == 0u || p->refused ||
        wide > p->size || (g.has == 8u && (p->addr & (wide - 1u)) != 0u)) {
        return false;
    }
    if (fn == V8_LINKED) {
        return wide_of(n - 1u) == wide && v8_bytes(n - 1u, p) != 0u &&
               value_at(n, p, g.comp[n - 1u]);
    }
    if (fn == (p->write ? V8_VALUE + 2u : V8_VALUE + 1u)) {
        return false;
    }
    for (uint32_t at = p->addr & ~(wide - 1u); at - p->addr + wide <= p->span ||
                                               at < p->addr;
         at += wide) {
        if (value_at(n, p, at)) {
            return true;
        }
    }
    return false;
}

/* The bytes that matched: an M33's as they are, and of an M55's those alone, by the
 * word, three of which are two packets. */
static void v8_data(uint32_t n, const struct piece *p, uint32_t has)
{
    const uint32_t head = 0x84u | (n << 4) | (p->write ? 8u : 0u);

    if (g.has != 8u) {
        packet(head | ss(p->span), (uint32_t)p->v, p->span);
        return;
    }
    for (uint32_t i = 0u; i < p->span;) {
        uint32_t size = 0u;

        while (size < 4u - (i & 3u) && (has >> (i + size) & 1u) != 0u) {
            size++;
        }
        if (size == 0u) {
            i++;
            continue;
        }
        if (size == 3u) {
            size = ((p->addr + i) & 1u) != 0u ? 1u : 2u;
        }
        packet(head | ss(size), (uint32_t)(p->v >> (8u * i)), size);
        i += size;
    }
}

/* A comparator's debug event, and whether it says MATCHED with it: an M33 if there is a
 * DebugMonitor to have it, and an M55 if that could take it too. */
static bool v8_event(armv7m_cpu_t *c)
{
    return armv7m_dbg_watchpoint(c) || (g.has != 8u && armv7m_dbg_wanted(c));
}

/* One access of the bus, of which several may have something to say; each thing is said
 * once. */
static void v8_access(armv7m_cpu_t *c, const struct piece *p)
{
    uint32_t which = 0u;
    uint32_t events = 0u;
    uint32_t place = g.place;
    uint32_t match = g.match;
    uint32_t address = NUMBERED;
    uint32_t value = NUMBERED;
    uint32_t data = NUMBERED;
    uint32_t has = 0u;

    g.place = NUMBERED;
    g.match = NUMBERED;
    for (uint32_t n = 0u; n < g.has; n++) {
        const uint32_t bytes = v8_bytes(n, p);

        if (bytes != 0u) {
            which |= 1u << n;
            events |= action_of(n) == ACT_EVENT ? 1u << n : 0u;
            if (action_of(n) == ACT_MORE) {
                asks(&place, n);
            }
            if ((match_of(n) & V8_DATA) != 0u) {
                if (action_of(n) >= ACT_MATCH && n < data && !p->refused) {
                    data = n;
                    has = bytes;
                }
            } else if (action_of(n) == ACT_MATCH) {
                asks(&match, n);
            }
            if (ranges(n)) {
                which |= 2u << n;
                if (action_of(n + 1u) == ACT_MORE) {
                    asks(&address, n + 1u);
                }
            }
        } else if (v8_value(n, p)) {
            which |= 1u << n;
            events |= action_of(n) == ACT_EVENT ? 1u << n : 0u;
            if (action_of(n) == ACT_MATCH) {
                asks(&value, n);
            }
        }
    }
    if (events != 0u && !v8_event(c)) {
        which &= ~events;
    }
    for (uint32_t n = 0u; n < g.has; n++) {
        g.function[n] |= (which >> n & 1u) != 0u ? MATCHED : 0u;
    }
#if ARMV81M_PMU
    if (g.looks && which != 0u) {
        armv81m_pmu_matched(which);
    }
#endif
    if (!dwt_speaks()) {
        return;
    }
    if (place < NUMBERED && match_of(place) == V8_PC_LIMIT) {
        say_near(NEAR_PC, place, c->tu.pc);
    } else if (place < NUMBERED) {
        say_whole(place, c->tu.pc);
    }
    if (match < NUMBERED) {
        say_match(match);
    }
    if (address < NUMBERED) {
        say_near(NEAR_ADDRESS, address, p->addr);
    }
    if (value < NUMBERED && (match == NUMBERED || g.has != 8u)) {
        say_match(value); /* an M55 has one of these an access, and not two */
    }
    if (data < NUMBERED) {
        v8_data(data, p, has);
    }
}

/* What an M55's instruction has come to. */
static void v8_whole(armv7m_cpu_t *c)
{
    if (g.piece.live) {
        g.piece.live = false;
        if (g.piece.has != 0u) {
            v8_access(c, &g.piece);
        }
    }
}

/* It is over, and may have made no access at all. */
static void v8_over(armv7m_cpu_t *c)
{
    v8_whole(c);
    if (g.place < NUMBERED || g.match < NUMBERED) {
        v8_access(c, &(const struct piece){0});
    }
}

static void v8_begins(uint32_t addr, uint32_t room, uint32_t size, bool write,
                      bool vector)
{
    g.piece = (struct piece){.addr = addr,
                             .room = room,
                             .size = size,
                             .write = write,
                             .vector = vector,
                             .live = true};
}

/* Half a vector, or one of its elements that has an address of its own: its bytes
 * are one access, whichever of them are active. */
void armv7m_tu_vector(armv7m_cpu_t *c, uint32_t addr, uint32_t room, uint32_t size,
                      bool write)
{
    if (g.has == 8u) {
        v8_whole(c);
        v8_begins(addr, room, size, write, true);
    }
}

/* Words in a row are put together by the two, from the first. */
static void v8_gathered(armv7m_cpu_t *c, uint32_t addr, uint32_t size, uint32_t v,
                        bool write)
{
    struct piece *const p = &g.piece;
    uint32_t k = addr - p->addr;

    if (!p->live || p->write != write || p->size != size || k + size > p->room ||
        k + size < k || (!p->vector && k != p->span)) {
        v8_whole(c);
        v8_begins(addr, 8u, size, write, false);
        k = 0u;
    }
    p->span = p->vector ? p->room : k + size;
    p->has |= ((1u << size) - 1u) << k;
    p->v |= (uint64_t)(size == 4u ? v : v & ((1u << (8u * size)) - 1u)) << (8u * k);
}

/* An M33's: a store by pieces that are aligned, and a load by words, of which a byte or
 * an aligned halfword is asked for as such and anything else as the word. */
static void v8_split(armv7m_cpu_t *c, uint32_t addr, uint32_t size, uint32_t v,
                     bool write, bool refused)
{
    for (uint32_t done = 0u; done < size;) {
        struct piece p = {.addr = addr + done, .write = write, .refused = refused};
        uint32_t n = least(size - done, 4u - (p.addr & 3u));

        if (write && n > 1u && (p.addr & 1u) != 0u) {
            n = 1u;
        } else if (write && n == 3u) {
            n = 2u;
        }
        p.span = n;
        p.has = (1u << n) - 1u;
        p.v = v >> (8u * done);
        if (n == 3u || (n == 2u && (p.addr & 1u) != 0u)) {
            uint32_t word = 0u;

            p.has <<= p.addr & 3u;
            p.addr &= ~3u;
            p.span = 4u;
            (void)emu_bus_read(c->bus, p.addr, 4u, &word);
            p.v = word;
        }
        p.size = p.span;
        v8_access(c, &p);
        done += n;
    }
}

/* One that the bus did not want: an M33 has asked for it by then, and an M55 has sent
 * the store, and never had what it was to load. */
void armv7m_tu_refused(armv7m_cpu_t *c, uint32_t addr, uint32_t size, uint32_t v,
                       bool write)
{
    if (g.has != 8u) {
        v8_split(c, addr, size, v, write, true);
    } else if (write) {
        v8_gathered(c, addr, size, v, true);
    }
}

/* ------------------------------------------------------------------ */
/* The M7's, and what both have                                       */
/* ------------------------------------------------------------------ */

/* A mask takes the low bits of what is compared, and never of the comparator:
 * one with any of those set matches nothing (swo.c `address-masked`). */
static uint32_t masked(uint32_t n)
{
    return (1u << g.mask[n]) - 1u;
}

/* Bytes `lo` to `hi`, against an address of comparator n's. */
static bool touches(uint32_t n, uint32_t lo, uint32_t hi)
{
    const uint32_t m = masked(n);

    return (g.comp[n] & m) == 0u && lo <= (g.comp[n] | m) && hi >= g.comp[n];
}

/* Functions 5, 9, 12 and 14 are of reads, those after them of writes. */
static bool concerns(uint32_t fn, bool write)
{
    switch (fn) {
    case 5u:
    case 9u:
    case 12u:
    case 14u:
        return !write;
    case 6u:
    case 10u:
    case 13u:
    case 15u:
        return write;
    default:
        return true;
    }
}

/*
 * Comparator 1 with DATAVMATCH: a value of DATAVSIZE at any place of the
 * access's, in an access that comparators it is linked to have the address of. Its
 * own number is no link.
 */
static bool value_matches(uint32_t lo, uint32_t hi, uint32_t size, uint32_t v)
{
    const uint32_t f = g.function[1];
    const uint32_t wide = 1u << ((f >> 10) & 3u);
    const uint32_t field = wide == 4u ? 0xFFFFFFFFu : (1u << (8u * wide)) - 1u;
    const uint32_t a = (f >> 12) & 3u;
    const uint32_t b = (f >> 16) & 3u;
    bool found = false;

    if ((a != 1u || b != 1u) && !(a != 1u && touches(a, lo, hi)) &&
        !(b != 1u && touches(b, lo, hi))) {
        return false;
    }
    for (uint32_t at = 0u; at + wide <= size; at++) {
        found = found || ((v >> (8u * at)) & field) == (g.comp[1] & field);
    }
    return found;
}

/*
 * One access. Several comparators may have it, and say one pc or address and one
 * value between them, each from the lowest that asks for it.
 */
void armv7m_tu_access(armv7m_cpu_t *c, uint32_t addr, uint32_t size, uint32_t v,
                      bool write)
{
    /* Those of its bytes that are in its first word are what is compared. */
    const uint32_t hi = (addr & 3u) + size > 4u ? addr | 3u : addr + size - 1u;
    uint32_t place = COMPARATORS;
    uint32_t value = COMPARATORS;
    bool event = false;

    empty_paths(c);
    if (armv7m_dbg_blind(c)) {
        return;
    }
    if (g.has == 8u) {
        v8_gathered(c, addr, size, v, write);
        return;
    }
    if (V8) {
        v8_split(c, addr, size, v, write, false);
        return;
    }
    for (uint32_t n = 0u; n < g.has; n++) {
        const uint32_t f = g.function[n];
        const uint32_t fn = f & FUNCTION;

        if (fn == 0u || fn == 4u || fn == FUNCTION_PC || !concerns(fn, write) ||
            (f & CYCMATCH) != 0u) {
            continue;
        }
        if (n == 1u && (f & DATAVMATCH) != 0u) {
            /* Which says nothing, and only in functions that say nothing. */
            if (((fn >= 9u && fn <= 11u) || (fn >= 5u && fn <= 7u)) &&
                value_matches(addr, hi, size, v)) {
                g.function[n] |= MATCHED;
                event = event || EVENT(fn);
            }
            continue;
        }
        if (!touches(n, addr, hi)) {
            continue;
        }
        g.function[n] |= MATCHED;
        event = event || EVENT(fn);

        const bool range = (f & EMITRANGE) != 0u;

        if (n < place && (fn == 1u || fn == 3u || fn >= 14u ||
                          (range && (fn == 2u || fn >= 12u)))) {
            place = n;
        }
        /* 1 has none, and 12 and 13 with EMITRANGE have the address alone. */
        if (n < value && (fn == 2u || fn == 3u || fn >= 14u ||
                          (!range && fn >= 12u))) {
            value = n;
        }
    }
    if (event) {
        (void)armv7m_dbg_watchpoint(c);
    }
    if (!dwt_speaks()) {
        return;
    }
    if (place < COMPARATORS) {
        if ((g.function[place] & EMITRANGE) != 0u) {
            packet(0x4Eu | (place << 4), addr & 0xFFFFu, 2u);
        } else {
            say_pc(place, c->tu.pc);
        }
    }
    if (value < COMPARATORS) {
        if (g.values == VALUES) { /* an instruction's, and of the frame it faulted to */
            say_held();
        }
        g.value[g.values++] = (struct held){
            v, (uint8_t)(0x84u | (value << 4) | (write ? 8u : 0u) | ss(size)),
            (uint8_t)size};
    }
}

armv7m_exc_t armv7m_tu_unaligned(armv7m_cpu_t *c, uint32_t addr, uint32_t size,
                                 bool unpriv, uint32_t *v, bool write)
{
    armv7m_exc_t x = ARMV7M_X_NONE;
    uint32_t got = 0u;

    c->tu.data = false; /* a byte of it is not an access */
    for (uint32_t i = 0u; i < size && x == ARMV7M_X_NONE; i++) {
        if (write) {
            x = armv7m_mem_write(c, addr + i, 1u, unpriv, (*v >> (8u * i)) & 0xFFu);
        } else {
            uint32_t b = 0u;

            x = armv7m_mem_read(c, addr + i, 1u, unpriv, &b);
            got |= (b & 0xFFu) << (8u * i);
        }
    }
    armv7m_tu_look(c);
    if (x == ARMV7M_X_NONE) {
        if (!write) {
            *v = got;
        }
        armv7m_tu_access(c, addr, size, *v, write);
    }
    return x;
}

/* The ETM's question: which of them compare the pc, and have this one. */
uint32_t armv7m_tu_matches(uint32_t pc)
{
    uint32_t which = 0u;

    for (uint32_t n = 0u; g.on && n < g.has; n++) {
        if (V8 ? v8_has(n, pc)
                 : (g.function[n] & (FUNCTION | CYCMATCH)) == FUNCTION_PC &&
                       (pc & ~masked(n)) == g.comp[n]) {
            which |= 1u << n;
        }
    }
    return which;
}

static void pc_compared(const armv7m_cpu_t *c, uint32_t pc)
{
    if (armv7m_dbg_blind(c)) {
        return;
    }
    if (V8) {
        v8_pc_compared(pc);
        return;
    }
    for (uint32_t n = 0u; n < g.has; n++) {
        const uint32_t fn = g.function[n] & FUNCTION;

        if ((fn == FUNCTION_PC || fn == 4u) && (g.function[n] & CYCMATCH) == 0u &&
            (pc & ~masked(n)) == g.comp[n]) {
            g.function[n] |= MATCHED;
            g.event = g.event || fn == 4u;
        }
    }
}

/* What the comparators of the pc and of the cycles have found, once the instruction has
 * been made; and not if an exception came before it. */
static void events_told(armv7m_cpu_t *c, bool made)
{
    if (!g.event) {
        return;
    }
    g.event = false;
    if (!made) {
        return;
    }
    if (!V8) {
        (void)armv7m_dbg_watchpoint(c);
    } else if (v8_event(c)) {
        for (uint32_t n = 0u; n < g.has; n++) {
            if (action_of(n) == ACT_EVENT &&
                (match_of(n) == V8_CYCLE ? n == 0u && g.cyccnt == g.comp[0]
                                         : match_of(n) == V8_PC && v8_has(n, c->tu.pc))) {
                g.function[n] |= MATCHED;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Exceptions, and the core run under watch                            */
/* ------------------------------------------------------------------ */

void armv7m_tu_from(armv7m_cpu_t *c, uint32_t pc)
{
    g.from = pc;
    if (V8) {
        v8_over(c);
        c->tu.pc = pc; /* whose the frame's stores are */
    }
}

static void etm_told(const armv7m_cpu_t *c, uint32_t what, uint32_t exc)
{
    if (what == ARMV7M_TU_ENTER) {
        armv7m_etm_enter(c, exc, g.from);
    } else if (what == ARMV7M_TU_EXIT) {
        armv7m_etm_exit();
    } else if (what == ARMV7M_TU_RETURN) {
        armv7m_etm_return(c);
    } else {
        armv7m_etm_lazy(c, c->tu.pc);
    }
}

/* No handler, for a fault in a translated block: it got as far as `pc`, and the core's
 * own is where there is no code. */
void armv7m_tu_locks_up(const armv7m_cpu_t *c, uint32_t pc)
{
    armv7m_etm_reached(c, pc);
    armv7m_etm_rest();
}

/* It stops in an exception that it has entered, whose handler is not run: where the
 * block had got to has been told, and lockup() is given that place again. */
void armv7m_tu_stops_in(const armv7m_cpu_t *c)
{
    if (EMU_UNLIKELY(c->tu.traced)) {
        armv7m_etm_rest();
    }
}

/* The DWT's packet of one, with the time behind it or not. */
static void exception_packet(armv7m_cpu_t *c, uint32_t what, uint32_t exc)
{
    const uint32_t v = exc | (what << 12);

    if (c->tu.mode == ARMV7M_TU_LOOSE && stamps() &&
        g.late < sizeof(g.late_what) / sizeof(g.late_what[0])) {
        g.late_what[g.late++] = (uint16_t)v;
        c->irq_maybe = true; /* armv7m_tu_between, before another block runs */
    } else {
        packet(EXCEPTION, v, 2u);
    }
}

/* Out of line: LTO had put it, and what it says it with, in ARMv8-M's run loop, by
 * the exception's return that is inlined there. */
EMU_NOINLINE void armv7m_tu_exception(armv7m_cpu_t *c, uint32_t what, uint32_t exc)
{
    const bool say = dwt_speaks() && (g.ctrl & EXCTRCENA) != 0u;

    v8_whole(c);
    if (armv7m_etm_enabled()) {
        etm_told(c, what, exc);
    }
    if (what == ARMV7M_TU_LAZY) {
        return;
    }
#if ARMV81M_PMU
    if (g.looks) {
        armv81m_pmu_exception(c, what, g.from);
    }
#endif
    if (what == ARMV7M_TU_RETURN) { /* before what it loaded */
        if (say) {
            exception_packet(c, what, exc);
        }
        say_held();
    } else {
        say_held(); /* the frame's */
        if (say) {
            exception_packet(c, what, exc);
        }
    }
    if (what == ARMV7M_TU_EXIT) {
        g.returning = !V8;
        if (V8) {
            c->tu.pc = c->r[ARMV7M_PC] & ~1u; /* and its loads EXC_RETURN's */
        }
    } else {
        g.landed = true;
        g.landed_at = c->r[ARMV7M_PC];
        c->tu.pc = g.landed_at;
        if (c->tu.data) {
            empty_paths(c); /* the vector's read filled them */
        }
    }
    if (c->dbg.each && what != ARMV7M_TU_EXIT) {
        armv7m_dbg_landed(c, what == ARMV7M_TU_ENTER);
    }
}

#if ARMV81M_PMU
/* A counter's overflow, if somebody is to be told of it. */
static void alarms_told(armv7m_cpu_t *c)
{
    if (g.pmu && armv81m_pmu_overflowed()) {
        armv7m_dbg_overflow(c);
    }
}
#endif

/* An instruction that a breakpoint is at, and that is not made. */
void armv7m_tu_before(armv7m_cpu_t *c, uint32_t pc)
{
    if (!c->tu.own) {
        return;
    }
    to_now(c);
    c->tu.pc = pc;
    if (armv7m_etm_enabled()) {
        armv7m_etm_next(c, pc, true);
    }
    if (c->tu.data) {
        empty_paths(c);
    }
    g.landed = false;
}

emu_run_reason_t armv7m_tu_run(armv7m_cpu_t *c, uint32_t budget,
                               uint32_t *retired)
{
    emu_run_reason_t why = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    c->tu.watching = true;
    /* Until a step or a breakpoint is asked for, which is armv7m_dbg_run's. */
    while (done < budget && c->tu.watch && why == EMU_RUN_BUDGET &&
           (c->dbg.running || !c->dbg.each)) {
        const uint32_t pc = c->r[ARMV7M_PC];
        uint32_t want = budget - done;
        uint32_t n = 0u;
#if ARMV81M_PMU
        const bool looks = g.looks; /* and not only once this one has been made */
#endif

        to_now(c);
        events_told(c, true);
#if ARMV81M_PMU
        alarms_told(c);
#endif
        if (g.step) {
            const bool returns =
                armv7m_is_exc_return(c, pc) && armv7m_handler_mode(c);

            want = 1u;
            /* A return's loads are the instruction's before it. */
            if (!returns) {
                c->tu.pc = pc;
                if (g.pcs) {
                    pc_compared(c, pc);
                }
            }
            if (armv7m_etm_enabled()) {
                armv7m_etm_next(c, pc, !returns);
            }
#if ARMV81M_PMU
            if (looks) {
                armv81m_pmu_next(c, pc);
            }
#endif
            if (c->tu.data) {
                empty_paths(c);
            }
            g.landed = false;
        } else {
            want = (uint32_t)least(want, undisturbed());
        }
        why = armv7m_run(c, want, &n);
        done += n;
        if (n != 0u && armv7m_etm_enabled()) {
            armv7m_etm_made(c);
        }
#if ARMV81M_PMU
        if (n != 0u && looks) {
            armv81m_pmu_made(c);
        }
#endif
        if (V8) {
            v8_over(c);
        }
        say_held();
        if (g.pcs && g.landed && c->r[ARMV7M_PC] != g.landed_at) {
            pc_compared(c, g.landed_at); /* its first instruction, gone by with it */
            if (V8) {
                v8_over(c);
            }
        }
        events_told(c, n != 0u);
#if ARMV81M_PMU
        alarms_told(c);
#endif
        if (n == 0u) {
            break; /* it does not run at all */
        }
    }
    c->tu.watching = false;
    if (done < budget && (!c->tu.watch || (c->dbg.each && !c->dbg.running)) &&
        why == EMU_RUN_BUDGET) {
        uint32_t n = 0u;

        why = armv7m_run(c, budget - done, &n); /* and no longer has to be */
        done += n;
    }
    if (retired != NULL) {
        *retired = done;
    }
    return why;
}

/* A stop is not the end: what the ETM and the formatter hold stays with them, as the
 * part's does until there is more, and a debugger that wants it sends some. */
void armv7m_tu_slice(armv7m_cpu_t *c)
{
    c->tu.mode = ARMV7M_TU_OUT;
    etm_so_far(c);
    armv7m_etm_rest();
    if (g.on) {
        to_now(c);
    }
    if (c->state == EMU_STATE_HALTED) {
        armv7m_etm_flush();
        complete();
    }
    hand_on();
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/* PIDR4 to 7, 0 to 3 and CIDR0 to 3, from 0xFD0; and an ARMv8-M's DEVTYPE and DEVARCH,
 * where its units have a class that has them, and one number for them all. */
static uint32_t id_register(uint32_t r, uint32_t part, uint32_t class_)
{
    if (V8 && class_ == 0xE0u) {
        const bool dwt = part == 0xB002u;

        if (r == 0xFBCu) {
            return 0x47701A01u + dwt + (dwt && g.has == 8u ? 0x10000u : 0u);
        }
        if (r == 0xFCCu) {
            return dwt ? 0u : 0x43u;
        }
        part = g.has == 8u ? 0xBD22u : 0xBD21u;
        class_ = 0x90u;
    }

    const uint8_t k_id[12] = {4u, 0u, 0u, 0u, (uint8_t)part, (uint8_t)(part >> 8),
                              0x0Bu, 0u, 0x0Du, (uint8_t)class_, 0x05u, 0xB1u};

    return r < 0xFD0u ? 0u : k_id[(r - 0xFD0u) >> 2];
}

/* The lock is for programs: a debugger's writes pass, and it reads no lock. */
static uint32_t lock_status(const armv7m_cpu_t *c, bool locked)
{
    return c->tu.mode == ARMV7M_TU_OUT || V8 ? 0u : locked ? 3u : 1u;
}

static bool refuses(const armv7m_cpu_t *c, bool locked)
{
    return locked && !V8 && c->tu.mode != ARMV7M_TU_OUT;
}

/* Whose register: less than COMPARATORS, or nobody's. */
static uint32_t comparator(uint32_t r)
{
    return (r - 0x20u) >> 4;
}

static uint32_t itm_read(const armv7m_cpu_t *c, uint32_t r)
{
    if (r < 0x80u) {
        return 1u; /* room for one more, whether the port is on or not */
    }
    if (r >= 0xFBCu) {
        return id_register(r, 0xB001u, 0xE0u);
    }
    switch (r) {
    case 0xE00u:
        return g.ter;
    case 0xE40u:
        return g.tpr;
    case 0xE80u:
        return g.tcr;
    case 0xFB4u:
        return lock_status(c, g.itm_locked);
    default:
        return 0u;
    }
}

static uint32_t dwt_read(const armv7m_cpu_t *c, uint32_t r)
{
    if (r >= 0xFBCu) {
        return id_register(r, 0xB002u, 0xE0u);
    }
    if (r >= 0x08u && r < 0x1Cu) {
        return g.count[(r - 0x08u) >> 2];
    }
    if (comparator(r) < g.has) {
        const uint32_t n = comparator(r);

        switch (r & 0xCu) {
        case 0x0u:
            return g.comp[n];
        case 0x4u:
            return V8 ? 0u : g.mask[n];
        case 0xCu: /* DWT_VMASKn, where a value is compared */
            return V8 && match_of(n) >= V8_VALUE && match_of(n) <= V8_LINKED ? g.mask[n]
                                                                               : 0u;
        case 0x8u: {
            const uint32_t f = g.function[n] | (V8      ? CAN(n)
                                                : n == 1u ? LNK1ENA
                                                          : 0u);

            g.function[n] &= ~MATCHED;
            return f;
        }
        default:
            return 0u;
        }
    }
    switch (r) {
    case 0x00u:
        return (uint32_t)g.has << 28 | g.ctrl;
    case 0x04u:
        return g.cyccnt;
    case 0x1Cu: /* PCSR, "unknown" to a debugger that has the core halted */
        return c->tu.mode == ARMV7M_TU_OUT ? 0xFFFFFFFFu : c->r[ARMV7M_PC];
    case 0xFB4u:
        return lock_status(c, g.dwt_locked);
    default:
        return 0u;
    }
}

static void dwt_write(armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    if (r == 0xFB0u) {
        g.dwt_locked = v != UNLOCK;
        return;
    }
    if (refuses(c, g.dwt_locked)) {
        return;
    }
    if (r == 0x00u) {
        v &= CTRL_WRITABLE;
        if ((v & PCSAMPLENA) != 0u) {
            v &= ~CYCEVTENA; /* one of the two, and reads as such */
        }
        if ((g.ctrl & (PCSAMPLENA | CYCEVTENA)) != 0u) {
            v = (v & ~POSTINIT_FIELD) | (g.ctrl & POSTINIT_FIELD);
        } else {
            g.postcnt = (v & POSTINIT_FIELD) >> 5;
        }
        g.ctrl = v;
    } else if (r == 0x04u) {
        g.cyccnt = v;
    } else if (r >= 0x08u && r < 0x1Cu) {
        g.count[(r - 0x08u) >> 2] = v & 0xFFu;
    } else if (comparator(r) < g.has) {
        static const uint32_t k_function[4] = {0xAFu, 0x00033D2Fu, 0x2Fu, 0x2Fu};
        const uint32_t n = comparator(r);
        const uint32_t writable = V8 ? V8_WRITABLE : k_function[n];

        switch (r & 0xCu) {
        case 0x0u:
            g.comp[n] = v;
            break;
        case 0x4u:
            g.mask[n] = V8 ? 0u : v & 0x1Fu;
            break;
        case 0x8u:
            g.function[n] = (g.function[n] & MATCHED) | (v & writable);
            break;
        case 0xCu: /* DWT_VMASKn, of ARMv8.1-M's that compare a value */
            if (g.has == 8u && (CAN(n) & CAN_VALUE) != 0u) {
                g.mask[n] = v;
            }
            break;
        default:
            break;
        }
    }
    armv7m_tu_look(c);
}

static void itm_write(armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    if (r == 0xFB0u) {
        if (c->access_priv) {
            g.itm_locked = v != UNLOCK;
        }
        return;
    }
    if (refuses(c, g.itm_locked)) {
        return;
    }
    if (r == 0xE00u) {
        uint32_t open = 0xFFFFFFFFu;

        for (uint32_t i = 0u; !c->access_priv && i < 4u; i++) {
            if (((g.tpr >> i) & 1u) != 0u) {
                open &= ~(0xFFu << (8u * i)); /* a user has the other groups */
            }
        }
        g.ter = (g.ter & ~open) | (v & open);
    } else if (r == 0xE40u && c->access_priv) {
        g.tpr = v & 0xFu;
    } else if (r == 0xE80u && c->access_priv) {
        if (!stamps()) {
            g.stamped = g.at; /* where the times begin, if they do now */
        }
        g.tcr = v & TCR_WRITABLE;
        armv7m_tu_look(c);
    }
}

/* A stimulus port. The lock is not for these. */
static void stimulus(const armv7m_cpu_t *c, uint32_t off, uint32_t size, uint32_t v)
{
    const uint32_t port = off >> 2;

    /* Past a port's first byte there is nothing. */
    if ((g.tcr & ITMENA) != 0u && ((g.ter >> port) & 1u) != 0u && (off & 3u) == 0u &&
        (c->access_priv || ((g.tpr >> (port >> 3)) & 1u) == 0u)) {
        packet((port << 3) | ss(size), v, size);
    }
}

static uint32_t part_of(uint32_t v, uint32_t off, uint32_t size)
{
    v >>= 8u * (off & 3u);
    return size == 4u ? v : v & ((1u << (8u * size)) - 1u);
}

/* A byte or a halfword written is a word, and the rest of it is 0 (swo.c `parts`). */
static uint32_t whole_of(uint32_t v, uint32_t off, uint32_t size)
{
    return size == 4u ? v : (v & ((1u << (8u * size)) - 1u)) << (8u * (off & 3u));
}

#if ARMV81M_PMU
/* The three pages behind the FPB: the first is the performance counters' and the last the
 * error records'. */
static emu_fault_t behind_read(armv7m_cpu_t *c, uint32_t off, uint32_t size,
                               uint32_t *out)
{
    if (!c->access_priv) {
        return EMU_FAULT_LOAD;
    }
    if (g.on && (off >> 12) == 3u) {
        if (armv7m_tu_waits(c)) {
            return EMU_FAULT_LOAD;
        }
        to_now(c);
    }
    *out = (off >> 12) == 4u
               ? 0u
               : part_of(armv81m_pmu_read(c, off & ~3u, g.cyccnt), off, size);
    return EMU_FAULT_NONE;
}

static emu_fault_t behind_write(armv7m_cpu_t *c, uint32_t off, uint32_t size,
                                uint32_t val)
{
    if (!c->access_priv) {
        return EMU_FAULT_STORE;
    }
    if (armv7m_tu_waits(c)) {
        return EMU_FAULT_STORE;
    }
    if ((off >> 12) != 4u) {
        to_now(c);
        armv81m_pmu_write(c, off & ~3u, whole_of(val, off, size), &g.cyccnt);
        alarms_told(c);
        armv7m_tu_look(c);
    }
    return EMU_FAULT_NONE;
}
#endif

static emu_fault_t tu_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)ctx;
    const uint32_t r = off & 0xFFCu;
    const bool dwt = off >= 0x1000u;
    uint32_t v = 0u;

#if ARMV81M_PMU
    if (off >= 0x3000u) {
        return behind_read(c, off, size, out);
    }
#endif
    if (dwt && !c->access_priv) {
        return EMU_FAULT_LOAD;
    }
    if (off >= 0x2000u) {
        *out = part_of(armv7m_fpb_read(c, r), off, size);
        return EMU_FAULT_NONE;
    }
    if (g.on && dwt) {
        /* CYCCNT, and MATCHED of a comparator that has it. */
        if (r == 0x04u || comparator(r) < g.has) {
            if (armv7m_tu_waits(c)) {
                return EMU_FAULT_LOAD;
            }
            to_now(c);
        }
        v = dwt_read(c, r);
    } else if (g.on) {
        v = itm_read(c, r);
    }
    *out = part_of(v, off, size);
    return EMU_FAULT_NONE;
}

static emu_fault_t tu_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)ctx;
    const uint32_t r = off & 0xFFCu;
    const bool dwt = off >= 0x1000u;

#if ARMV81M_PMU
    if (off >= 0x3000u) {
        return behind_write(c, off, size, val);
    }
#endif
    if (dwt && !c->access_priv) {
        return EMU_FAULT_STORE;
    }
    if (off >= 0x2000u) { /* which has no need of TRCENA */
        if (armv7m_tu_waits(c)) {
            return EMU_FAULT_STORE;
        }
        armv7m_fpb_write(c, r, whole_of(val, off, size));
        return EMU_FAULT_NONE;
    }
    if (!g.on) {
        return EMU_FAULT_NONE;
    }
    /* A port needs the time only to say it. */
    if (off < 0x80u && !stamps()) {
        etm_so_far(c);
        stimulus(c, off, size, val);
        return EMU_FAULT_NONE;
    }
    if (armv7m_tu_waits(c)) {
        return EMU_FAULT_STORE;
    }
    to_now(c);
    if (off < 0x80u) {
        stimulus(c, off, size, val);
    } else if (dwt) {
        dwt_write(c, r, whole_of(val, off, size));
    } else {
        itm_write(c, r, whole_of(val, off, size));
    }
    return EMU_FAULT_NONE;
}

/* A debugger writes while nothing runs, whose end would hand the bytes on. */
static emu_fault_t and_hand_on(const armv7m_cpu_t *c, emu_fault_t f)
{
    if (c->tu.mode == ARMV7M_TU_OUT) {
        hand_on();
    }
    return f;
}

static emu_fault_t tu_device_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    return and_hand_on((const armv7m_cpu_t *)ctx, tu_write(ctx, off, size, val));
}

const struct emu_dev_ops armv7m_tu_ops = {
    .read = tu_read,
    .write = tu_device_write,
};

#define PINS 0x0Bu /* SSPSR, and what CSPSR takes: 1, 2 or 4 of them */

static uint32_t tpiu_register(uint32_t r)
{
    if (r >= 0xFD0u) {
        return id_register(r, 0xB9A9u, 0x90u);
    }
    switch (r) {
    case 0x000u:
        return PINS;
    case 0x004u:
        return g.cspsr;
    case 0x010u:
        return g.acpr;
    case 0x0F0u:
        return g.sppr;
    case 0x300u: /* FFSR: a formatter that cannot be stopped */
        return 0x08u;
    case 0x304u:
        return g.ffcr;
    case 0xF00u:
        return g.itctrl;
    case 0xFA0u:
        return 0xFu;
    case 0xFA4u:
        return g.claim;
    case 0xFC8u: /* DEVID: NRZ, Manchester, and an ETM's trace beside the ITM's */
        return 0xCA1u;
    case 0xFCCu:
        return 0x11u;
    default:
        return 0u;
    }
}

/* The ETM is the page behind. */
static emu_fault_t etm_write(armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    if (V8 && !c->access_priv) {
        return EMU_FAULT_STORE;
    }
    if (armv7m_tu_waits(c)) {
        return EMU_FAULT_STORE;
    }
    armv7m_etm_write(r, v, c->tu.mode == ARMV7M_TU_OUT);
    armv7m_tu_look(c);
    return EMU_FAULT_NONE;
}

static emu_fault_t tpiu_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    if (off >= 0x1000u) {
        const armv7m_cpu_t *const c = (const armv7m_cpu_t *)ctx;

        if (V8 && !c->access_priv) { /* whose an M7's are as well */
            return EMU_FAULT_LOAD;
        }
        *out = part_of(
            armv7m_etm_read(off & 0xFFCu, c->tu.mode == ARMV7M_TU_OUT), off, size);
        return EMU_FAULT_NONE;
    }
    *out = part_of(tpiu_register(off & ~3u), off, size);
    return EMU_FAULT_NONE;
}

static emu_fault_t tpiu_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    const uint32_t v = whole_of(val, off, size);

    if (off >= 0x1000u) {
        return etm_write((armv7m_cpu_t *)ctx, off & 0xFFCu, v);
    }
    etm_so_far((const armv7m_cpu_t *)ctx);
    switch (off & ~3u) {
    case 0x004u:
        g.cspsr = v & PINS;
        break;
    case 0x010u:
        g.acpr = v & 0x1FFFu;
        break;
    case 0x0F0u:
        if ((g.sppr == 0u) != ((v & 3u) == 0u)) {
            complete();
            g.synced = false;
        }
        g.sppr = v & 3u;
        break;
    case 0x304u:
        if (formats() && (v & 2u) == 0u) {
            complete();
        }
        g.ffcr = (v & 2u) | 0x100u;
        break;
    case 0xF00u:
        g.itctrl = v & 3u;
        break;
    case 0xFA0u:
        g.claim |= v & 0xFu;
        break;
    case 0xFA4u:
        g.claim &= ~v;
        break;
    default:
        break;
    }
    return EMU_FAULT_NONE;
}

static emu_fault_t tpiu_device_write(void *ctx, uint32_t off, uint32_t size,
                                     uint32_t val)
{
    return and_hand_on((const armv7m_cpu_t *)ctx, tpiu_write(ctx, off, size, val));
}

const struct emu_dev_ops armv7m_tpiu_ops = {
    .read = tpiu_read,
    .write = tpiu_device_write,
};

/* ------------------------------------------------------------------ */
/* From outside                                                        */
/* ------------------------------------------------------------------ */

bool armv7m_tu_enabled(void)
{
    return g.on;
}

void armv7m_tu_enable(armv7m_cpu_t *c, bool on)
{
    to_now(c);
    stamp_due();
    g.on = on;
    if (!on) {
        armv7m_etm_cut();
    }
    g.stamped = g.at;
    armv7m_tu_look(c);
}

/* What a probe sets before it listens: NRZ, and no formatter between; or its port. */
static void listened(void)
{
    if (g_swo.fn != NULL) {
        g.sppr = g_swo.parallel ? 0u : 2u;
        g.ffcr = 0x100u;
    }
}

void armv7m_tu_reset(armv7m_cpu_t *c)
{
    memset(&g, 0, sizeof(g));
    memset(&c->tu, 0, sizeof(c->tu));
    armv7m_etm_reset(c);
    g.v8 = armv7m_is_v8(c);
    g.place = NUMBERED;
    g.match = NUMBERED;
    g.has = COMPARATORS_OF(c);
#if ARMV81M_PMU
    g.pmu = armv7m_is_v81(c);
    armv81m_pmu_reset();
#endif
    g.at = c->retired;
    g.dwt_locked = true;
    g.itm_locked = true;
    g.cspsr = 1u;
    g.sppr = 1u;
    g.ffcr = 0x102u;
    listened();
    armv7m_tu_look(c);
}

static bool g_slept;

void armv7m_tu_sleeps(const armv7m_cpu_t *c)
{
    g.from = c->r[ARMV7M_PC];
    g_slept = true;
}

void armv7m_tu_started(armv7m_cpu_t *c)
{
    if (!g_slept) {
        return;
    }
    g_slept = false;
    armv7m_tu_exception(c, ARMV7M_TU_ENTER, 1u);
    armv7m_tu_look(c);
}

void armv7m_tu_set_swo(armv7m_cpu_t *c, bool parallel, emu_swo_fn fn, void *ctx)
{
    g_swo.parallel = parallel;
    g_swo.fn = fn;
    g_swo.ctx = ctx;
    listened();
    armv7m_tu_look(c);
}

#endif /* ARMV7M_TU */
