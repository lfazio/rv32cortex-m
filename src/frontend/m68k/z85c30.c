/* SPDX-License-Identifier: Apache-2.0 */
/* z85c30.c - Zilog's SCC, its asynchronous half (z85c30.h). */

#include "m68k/z85c30.h"

#include <string.h>

/* Write registers. */
enum {
    WR1_EXT_IE = 0x01,
    WR1_TX_IE = 0x02,
    WR1_PARITY_SPECIAL = 0x04,
    WR1_RX_MODE = 0x18,
    WR1_RX_FIRST = 0x08,
    WR1_RX_ALL = 0x10,
    WR1_REQ_RECEIVE = 0x20,
    WR1_REQ_ON = 0xC0, /* enabled, and a request and not a wait */

    WR3_RX_ON = 0x01,
    WR3_SYNC_INHIBIT = 0x02,
    WR3_AUTO = 0x20,

    WR4_PARITY = 0x01,
    WR4_EVEN = 0x02,

    WR5_TX_ON = 0x08,
    WR5_BREAK = 0x10,

    WR9_NO_VECTOR = 0x02,
    WR9_VIS = 0x01,
    WR9_MIE = 0x08,
    WR9_HIGH = 0x10,
    WR9_SOFT_IACK = 0x20,

    WR14_BRG = 0x01,
    WR14_BRG_PCLK = 0x02,
    WR14_ECHO = 0x08,
    WR14_LOOP = 0x10,

    WR15_ZERO = 0x02,
};

/* Read register 0; the pins are z85c30.h's. */
enum {
    RR0_RX = 0x01,
    RR0_ZERO = 0x02,
    RR0_TX_EMPTY = 0x04,
    RR0_EOM = 0x40,
    RR0_BREAK = 0x80,
    RR0_LATCHED = 0xF8,
};

/* Read register 1. */
enum {
    RR1_ALL_SENT = 0x01,
    RR1_RESIDUE = 0x06,
    RR1_PARITY = 0x10,
    RR1_OVERRUN = 0x20,
    RR1_FRAMING = 0x40,
};

/* The sources of interrupt, as in RR3: A's three over B's. */
enum { IP_EXT = 0x01, IP_TX = 0x02, IP_RX = 0x04 };

static uint32_t shift_of(uint32_t ch)
{
    return (ch == Z85C30_A) ? 3u : 0u;
}

static uint64_t now_of(const z85c30_t *z)
{
    return z->clock(z->ctx);
}

/* ------------------------------------------------------------------ */
/* Clocks                                                              */
/* ------------------------------------------------------------------ */

static bool is_async(const z85c30_channel_t *c)
{
    return (c->wr[4] & 0x0Cu) != 0u;
}

/* PCLK's periods from one of the baud rate counter's zeros to the next, over
 * `*of`, its clock; 0 if it does not count. */
static uint64_t brg_period(const z85c30_t *z, uint32_t ch, uint32_t *of)
{
    const z85c30_channel_t *const c = &z->ch[ch];

    *of = ((c->wr[14] & WR14_BRG_PCLK) != 0u) ? z->pclk_hz : z->rtxc_hz[ch];
    if ((c->wr[14] & WR14_BRG) == 0u || *of == 0u) {
        return 0u;
    }
    return (((uint32_t)c->wr[13] << 8 | c->wr[12]) + 2ull) * z->pclk_hz;
}

/* How long `halves` half bits take with the clock WR11 has as `source`. */
static uint64_t bits_time(const z85c30_t *z, uint32_t ch, uint32_t source,
                          uint32_t halves)
{
    static const uint8_t k_factor[4] = {1u, 16u, 32u, 64u};
    const z85c30_channel_t *const c = &z->ch[ch];
    const uint64_t clocks = (uint64_t)halves * k_factor[c->wr[4] >> 6];
    uint64_t period = z->pclk_hz;
    uint32_t hz = 0u;

    switch (source & 3u) {
    case 0u:
        hz = z->rtxc_hz[ch];
        break;
    case 1u:
        hz = z->trxc_hz[ch];
        break;
    case 2u: /* two zeros to a clock */
        period = 2u * brg_period(z, ch, &hz);
        break;
    default: /* the DPLL */
        break;
    }
    return (hz == 0u || period == 0u || !is_async(c)) ? Z85C30_NEVER
                                                      : clocks * period / (2ull * hz);
}

/* ------------------------------------------------------------------ */
/* A character on the wire                                             */
/* ------------------------------------------------------------------ */

static uint32_t rx_bits(const z85c30_channel_t *c)
{
    static const uint8_t k_bits[4] = {5u, 7u, 6u, 8u};

    return k_bits[c->wr[3] >> 6];
}

/* Five or fewer say how many by the ones above them (table 5-5). */
static uint32_t tx_bits(const z85c30_channel_t *c, uint8_t v)
{
    static const uint8_t k_bits[4] = {5u, 7u, 6u, 8u};
    uint32_t n = k_bits[(c->wr[5] >> 5) & 3u];

    if (n == 5u) {
        for (uint32_t bit = 0x80u; n > 1u && (v & bit) != 0u; bit >>= 1) {
            n--;
        }
    }
    return n;
}

static uint32_t parity_of(uint32_t v)
{
    uint32_t ones = 0u;

    for (; v != 0u; v &= v - 1u) {
        ones ^= 1u;
    }
    return ones;
}

/* `n` bits of `v` as they follow the start bit, the first lowest: the
 * parity, if there is one, and the ones of the stop bit and the idle line. */
static uint32_t line_of(const z85c30_channel_t *c, uint32_t v, uint32_t n)
{
    uint32_t line = v & ((1u << n) - 1u);

    if ((c->wr[4] & WR4_PARITY) != 0u) {
        const uint32_t odd = parity_of(line);

        line |= (((c->wr[4] & WR4_EVEN) != 0u) ? odd : odd ^ 1u) << n;
        n++;
    }
    return line | (~0u << n);
}

/* ------------------------------------------------------------------ */
/* External and status conditions                                      */
/* ------------------------------------------------------------------ */

static uint8_t conditions(const z85c30_channel_t *c)
{
    return (uint8_t)(c->pins | (c->eom ? RR0_EOM : 0u) | (c->breaking ? RR0_BREAK : 0u));
}

/* The conditions that interrupt, by their bits in RR0 and in WR15. */
static uint8_t watched(const z85c30_channel_t *c)
{
    return ((c->wr[1] & WR1_EXT_IE) != 0u) ? c->wr[15] : 0u;
}

static void latch(z85c30_channel_t *c)
{
    c->held = conditions(c);
    c->closed = true;
}

/* Something in RR0 is about to be `now` where it was `was`. */
static void condition_moved(z85c30_channel_t *c, uint8_t was)
{
    const uint8_t moved = (uint8_t)((was ^ conditions(c)) & watched(c));

    if (moved == 0u) {
        return;
    }
    if (c->closed) {
        c->changed = c->changed || (moved & RR0_BREAK) != 0u;
    } else {
        latch(c);
    }
}

/* The latches open, and close again on what does not stand as it did. */
static void reopen(z85c30_channel_t *c)
{
    const uint8_t was = c->held;
    const bool again = c->changed;

    if (!c->closed) {
        return;
    }
    c->closed = false;
    c->changed = false;
    condition_moved(c, was);
    if (again && !c->closed) {
        latch(c);
    }
}

/* When the baud rate counter's next zero is something to tell. */
static void zero_due(z85c30_t *z, uint32_t ch)
{
    z85c30_channel_t *const c = &z->ch[ch];
    uint32_t of;
    const uint64_t period = brg_period(z, ch, &of);

    c->zero_at = Z85C30_NEVER;
    if ((watched(c) & WR15_ZERO) != 0u && !c->closed && period != 0u) {
        /* there are `of` zeros in `period` periods, to the last */
        const uint64_t since = (now_of(z) - c->brg_from) % period;
        const uint64_t zeros = since * of / period + 1u;

        c->zero_at = now_of(z) - since + (zeros * period + of - 1u) / of;
    }
}

static uint8_t read_0(const z85c30_channel_t *c)
{
    const uint8_t from_latch = c->closed ? watched(c) & RR0_LATCHED : 0u;

    return (uint8_t)((conditions(c) & (uint8_t)~from_latch) | (c->held & from_latch) |
                     (c->count != 0u ? RR0_RX : 0u) | (c->tx_full ? 0u : RR0_TX_EMPTY));
}

/* ------------------------------------------------------------------ */
/* The receiver                                                        */
/* ------------------------------------------------------------------ */

static bool loops(const z85c30_channel_t *c)
{
    return (c->wr[14] & (WR14_LOOP | WR14_ECHO)) == WR14_LOOP;
}

static bool rx_on(const z85c30_channel_t *c)
{
    return (c->wr[3] & WR3_RX_ON) != 0u && is_async(c) &&
           ((c->wr[3] & WR3_AUTO) == 0u || (c->pins & Z85C30_DCD) != 0u ||
            (c->wr[14] & WR14_LOOP) != 0u);
}

/* Which of these errors are a special condition. */
static bool is_special(const z85c30_channel_t *c, uint8_t error)
{
    const uint8_t which = RR1_OVERRUN | RR1_FRAMING |
                          (((c->wr[1] & WR1_PARITY_SPECIAL) != 0u) ? RR1_PARITY : 0u);

    return (error & which) != 0u;
}

/* The modes for a DMA channel hold a character that is special. */
static bool may_lock(const z85c30_channel_t *c)
{
    return (c->wr[1] & WR1_RX_FIRST) != 0u;
}

static void push(z85c30_channel_t *c, uint8_t data, uint8_t error)
{
    if (c->count == Z85C30_FIFO) {
        c->count--;
        error |= RR1_OVERRUN;
    }
    c->data[c->count] = data;
    c->error[c->count] = error;
    c->count++;
}

static void pop(z85c30_channel_t *c)
{
    c->first = false;
    c->count--;
    for (uint32_t i = 0u; i < c->count; i++) {
        c->data[i] = c->data[i + 1u];
        c->error[i] = c->error[i + 1u];
    }
}

/* What is on the line after a start bit. */
static void arrives(z85c30_channel_t *c, uint32_t line)
{
    const uint32_t bits = rx_bits(c);
    const uint32_t all = bits + (c->wr[4] & WR4_PARITY);
    const uint32_t got = line & ((1u << all) - 1u);
    uint8_t error = 0u;

    if (!rx_on(c) || ((c->wr[3] & WR3_SYNC_INHIBIT) != 0u &&
                      (uint8_t)(got | (~0u << all)) == c->wr[6])) {
        return;
    }
    if (all != bits && parity_of(got) != (((c->wr[4] & WR4_EVEN) != 0u) ? 0u : 1u)) {
        error |= RR1_PARITY;
    }
    if (((line >> all) & 1u) == 0u) {
        error |= RR1_FRAMING;
    }
    push(c, (uint8_t)(got | (~0u << all)), error);
}

/* The line stays at 0, or no longer does: a null character is left. */
static void line_breaks(z85c30_channel_t *c, bool on)
{
    const uint8_t was = conditions(c);

    if (c->breaking == on || (on && !rx_on(c))) {
        return;
    }
    c->breaking = on;
    condition_moved(c, was);
    if (!on) {
        const bool odd = (c->wr[4] & (WR4_PARITY | WR4_EVEN)) == WR4_PARITY;

        push(c, 0u, odd ? RR1_PARITY : 0u);
    }
}

static uint8_t read_data(z85c30_channel_t *c)
{
    const uint8_t v = c->data[0];
    const uint8_t error = c->error[0];

    if (c->count == 0u || c->locked) {
        return v;
    }
    c->latched |= error & (RR1_PARITY | RR1_OVERRUN);
    if (may_lock(c) && is_special(c, error)) {
        c->locked = true;
    } else {
        pop(c);
    }
    return v;
}

/* In those modes a character that was not read is lost with its error. */
static void error_reset(z85c30_channel_t *c)
{
    const bool lost = c->count != 0u && may_lock(c) && is_special(c, c->error[0]);

    if (c->locked || lost) {
        pop(c);
    }
    if (c->count == 0u || !(c->locked || lost)) {
        c->error[0] = 0u;
    }
    c->locked = false;
    c->latched = 0u;
}

static uint8_t read_1(const z85c30_channel_t *c)
{
    const bool sent = !is_async(c) || (!c->tx_full && !c->tx_busy);

    return (uint8_t)(c->latched | c->error[0] | RR1_RESIDUE | (sent ? RR1_ALL_SENT : 0u));
}

static bool rx_ip(const z85c30_channel_t *c)
{
    switch (c->wr[1] & WR1_RX_MODE) {
    case 0u:
        return false;
    case WR1_RX_ALL:
        return c->count != 0u;
    case WR1_RX_FIRST:
        return c->locked || (c->first && c->count != 0u);
    default:
        return c->locked;
    }
}

/* ------------------------------------------------------------------ */
/* The transmitter                                                     */
/* ------------------------------------------------------------------ */

static bool tx_on(const z85c30_channel_t *c)
{
    return (c->wr[5] & WR5_TX_ON) != 0u &&
           ((c->wr[3] & WR3_AUTO) == 0u || (c->pins & Z85C30_CTS) != 0u ||
            (c->wr[14] & (WR14_LOOP | WR14_ECHO)) != 0u);
}

static uint64_t tx_time(const z85c30_t *z, uint32_t ch)
{
    const z85c30_channel_t *const c = &z->ch[ch];
    const uint32_t stop = ((c->wr[4] >> 2) & 3u) + 1u;
    const uint32_t bits = 1u + tx_bits(c, c->tx_char) + (c->wr[4] & WR4_PARITY);

    return bits_time(z, ch, c->wr[11] >> 3, 2u * bits + stop);
}

/* The character in the buffer goes, if it can, at `when`. */
static void tx_start(z85c30_t *z, uint32_t ch, uint64_t when)
{
    z85c30_channel_t *const c = &z->ch[ch];
    uint64_t takes;

    if (!c->tx_busy && c->tx_full && tx_on(c)) {
        c->tx_full = false;
        c->tx_ip = (c->wr[1] & WR1_TX_IE) != 0u;
        c->tx_busy = true;
        c->tx_char = c->tx_data;
        c->tx_line = line_of(c, c->tx_char, tx_bits(c, c->tx_char));
        c->tx_end = Z85C30_NEVER;
    }
    if (c->tx_busy && c->tx_end == Z85C30_NEVER) {
        takes = tx_time(z, ch);
        c->tx_end = (takes == Z85C30_NEVER) ? takes : when + takes;
    }
}

static void tx_finish(z85c30_t *z, uint32_t ch)
{
    z85c30_channel_t *const c = &z->ch[ch];
    const uint64_t when = c->tx_end;

    c->tx_busy = false;
    if ((c->wr[5] & WR5_BREAK) == 0u) {
        if (loops(c)) {
            arrives(c, c->tx_line);
        }
        if (z->tx != NULL && (c->wr[14] & WR14_ECHO) == 0u) {
            z->tx(z->ctx, ch, c->tx_char);
        }
    }
    tx_start(z, ch, when);
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

static uint8_t pending(const z85c30_t *z)
{
    uint8_t ip = 0u;

    for (uint32_t i = 0u; i < 2u; i++) {
        const z85c30_channel_t *const c = &z->ch[i];

        ip |= (uint8_t)(((c->closed ? IP_EXT : 0u) | (c->tx_ip ? IP_TX : 0u) |
                         (rx_ip(c) ? IP_RX : 0u))
                        << shift_of(i));
    }
    return ip;
}

static uint8_t highest(uint8_t set)
{
    uint8_t bit = 0x20u;

    while (bit != 0u && (set & bit) == 0u) {
        bit >>= 1;
    }
    return bit;
}

/* The source an acknowledge would take: over all that are under service. */
static uint8_t asks(const z85c30_t *z)
{
    const uint8_t bit = highest(pending(z));

    return ((z->wr9 & WR9_MIE) != 0u && bit > highest(z->service)) ? bit : 0u;
}

bool z85c30_irq(const z85c30_t *z)
{
    return asks(z) != 0u;
}

/* The vector with a source's status in it (table 5-6). */
static uint8_t with_status(const z85c30_t *z, uint8_t bit)
{
    const uint32_t ch = (bit >= 0x08u) ? Z85C30_A : Z85C30_B;
    const z85c30_channel_t *const c = &z->ch[ch];
    const uint8_t what = (uint8_t)(bit >> shift_of(ch));
    uint8_t v = z->vector;
    uint32_t status = 3u; /* nothing's, too */

    if (bit != 0u) {
        const bool special = is_special(c, c->latched | c->error[0]);

        status = (ch == Z85C30_A ? 4u : 0u) | (what == IP_TX    ? 0u
                                               : what == IP_EXT ? 1u
                                               : special        ? 3u
                                                                : 2u);
    }
    if ((z->wr9 & WR9_HIGH) == 0u) {
        return (uint8_t)((v & 0xF1u) | (status << 1));
    }
    v &= 0x8Fu; /* and the other way round */
    return (uint8_t)(v | (status & 1u) << 6 | (status & 2u) << 4 | (status & 4u) << 2);
}

uint32_t z85c30_iack(z85c30_t *z)
{
    uint32_t v = Z85C30_NO_VECTOR;
    uint8_t bit;

    z85c30_run(z);
    bit = asks(z);
    if (bit != 0u) {
        z->service |= bit;
        if ((z->wr9 & WR9_NO_VECTOR) == 0u) {
            v = ((z->wr9 & WR9_VIS) != 0u) ? with_status(z, bit) : z->vector;
        }
    }
    z->moved(z->ctx);
    return v;
}

static uint8_t read_2(z85c30_t *z, uint32_t ch)
{
    const uint8_t v = (ch == Z85C30_A) ? z->vector : with_status(z, highest(pending(z)));

    if ((z->wr9 & WR9_SOFT_IACK) != 0u) {
        z->service |= asks(z);
    }
    return v;
}

z85c30_request_t z85c30_request(const z85c30_t *z, uint32_t ch)
{
    const z85c30_channel_t *const c = &z->ch[ch];

    if ((c->wr[1] & WR1_REQ_ON) != WR1_REQ_ON) {
        return Z85C30_IDLE;
    }
    if ((c->wr[1] & WR1_REQ_RECEIVE) != 0u) {
        return (c->count != 0u && !c->locked) ? Z85C30_RECEIVE : Z85C30_IDLE;
    }
    return c->tx_full ? Z85C30_IDLE : Z85C30_SEND;
}

/* ------------------------------------------------------------------ */
/* Its registers                                                       */
/* ------------------------------------------------------------------ */

static void reset_channel(z85c30_t *z, uint32_t ch)
{
    z85c30_channel_t *const c = &z->ch[ch];

    c->wr[1] &= 0x24u;
    c->wr[3] &= 0xFEu;
    c->wr[4] |= 0x04u;
    c->wr[5] &= 0x61u;
    c->wr[10] &= 0x60u;
    c->wr[14] &= WR14_BRG | WR14_BRG_PCLK;
    c->wr[15] = 0xF8u;
    c->tx_full = false;
    c->tx_ip = false;
    c->tx_busy = false;
    c->tx_end = Z85C30_NEVER;
    c->eom = true;
    c->count = 0u;
    c->error[0] = 0u;
    c->latched = 0u;
    c->locked = false;
    c->first = false;
    c->breaking = false;
    c->changed = false;
    c->closed = false;
    c->zero_at = Z85C30_NEVER;
    z->service &= (uint8_t)~(7u << shift_of(ch));
}

static void reset_all(z85c30_t *z)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        reset_channel(z, i);
        z->ch[i].wr[10] = 0u;
        z->ch[i].wr[11] = 0x08u;
        z->ch[i].wr[14] = 0u;
    }
}

static void command(z85c30_t *z, uint32_t ch, uint8_t v)
{
    z85c30_channel_t *const c = &z->ch[ch];
    const uint8_t was = conditions(c);

    z->pointer = v & 7u;
    if ((v & 0xC0u) == 0xC0u) {
        c->eom = false; /* which does not interrupt */
    }
    switch ((v >> 3) & 7u) {
    case 1u:
        z->pointer |= 8u;
        break;
    case 2u:
        reopen(c);
        zero_due(z, ch);
        break;
    case 3u:
        c->eom = true;
        condition_moved(c, was);
        break;
    case 4u:
        c->first = true;
        break;
    case 5u:
        c->tx_ip = false;
        break;
    case 6u:
        error_reset(c);
        break;
    case 7u:
        z->service &= (uint8_t)~highest(z->service);
        break;
    default:
        break;
    }
}

static void write_1(z85c30_t *z, uint32_t ch, uint8_t v)
{
    z85c30_channel_t *const c = &z->ch[ch];
    const uint8_t was = c->wr[1];

    c->wr[1] = v;
    if (((was ^ v) & WR1_RX_MODE) != 0u) {
        c->first = true;
    }
    c->tx_ip = c->tx_ip && (v & WR1_TX_IE) != 0u;
    if ((v & WR1_EXT_IE) == 0u) {
        c->closed = false;
        c->changed = false;
    }
    zero_due(z, ch);
}

static void write_9(z85c30_t *z, uint8_t v)
{
    z->wr9 = v & 0x3Fu;
    switch (v >> 6) {
    case 1u:
        reset_channel(z, Z85C30_B);
        break;
    case 2u:
        reset_channel(z, Z85C30_A);
        break;
    case 3u:
        reset_all(z);
        break;
    default:
        break;
    }
}

static void write_14(z85c30_t *z, uint32_t ch, uint8_t v)
{
    z85c30_channel_t *const c = &z->ch[ch];
    const uint8_t was = c->wr[14];

    c->wr[14] = v & 0x1Fu; /* the rest is a command to the DPLL */
    if ((v & ~was & WR14_BRG) != 0u) {
        c->brg_from = now_of(z);
    }
    line_breaks(c, loops(c) && (c->wr[5] & WR5_BREAK) != 0u);
    zero_due(z, ch);
}

static void write_reg(z85c30_t *z, uint32_t ch, uint32_t reg, uint8_t v)
{
    z85c30_channel_t *const c = &z->ch[ch];

    switch (reg) {
    case 1u:
        write_1(z, ch, v);
        break;
    case 2u:
        z->vector = v;
        break;
    case 5u:
        c->wr[5] = v;
        line_breaks(c, loops(c) && (v & WR5_BREAK) != 0u);
        break;
    case 8u:
        c->tx_data = v;
        c->tx_full = true;
        c->tx_ip = false;
        break;
    case 9u:
        write_9(z, v);
        break;
    case 12u:
    case 13u:
        c->wr[reg] = v;
        c->brg_from = now_of(z);
        zero_due(z, ch);
        break;
    case 14u:
        write_14(z, ch, v);
        break;
    case 15u:
        c->wr[15] = v & 0xFAu;
        zero_due(z, ch);
        break;
    default: /* 3, 4, 6, 7, 10, 11 */
        c->wr[reg] = v;
        break;
    }
}

void z85c30_write(z85c30_t *z, uint32_t ch, bool data, uint8_t v)
{
    z85c30_run(z);
    if (!data && z->pointer == 0u) {
        command(z, ch, v);
    } else {
        write_reg(z, ch, data ? 8u : z->pointer, v);
        if (!data) {
            z->pointer = 0u;
        }
    }
    tx_start(z, ch, now_of(z));
    z->moved(z->ctx);
}

static uint8_t read_reg(z85c30_t *z, uint32_t ch, uint32_t reg)
{
    z85c30_channel_t *const c = &z->ch[ch];

    switch (reg) {
    case 0u:
    case 4u:
        return read_0(c);
    case 1u:
    case 5u:
        return read_1(c);
    case 2u:
    case 6u:
        return read_2(z, ch);
    case 3u:
    case 7u:
        return (ch == Z85C30_A) ? pending(z) : 0u;
    case 8u:
        return read_data(c);
    case 12u:
        return c->wr[12];
    case 9u:
    case 13u:
        return c->wr[13];
    case 11u:
    case 15u:
        return c->wr[15];
    default: /* 10, and 14, its image: SDLC's and the DPLL's */
        return 0u;
    }
}

uint8_t z85c30_read(z85c30_t *z, uint32_t ch, bool data)
{
    uint8_t v;

    z85c30_run(z);
    v = read_reg(z, ch, data ? 8u : z->pointer);
    if (!data) {
        z->pointer = 0u;
    }
    z->moved(z->ctx);
    return v;
}

/* ------------------------------------------------------------------ */
/* Time, and the machine's side                                        */
/* ------------------------------------------------------------------ */

void z85c30_run(z85c30_t *z)
{
    const uint64_t now = now_of(z);

    for (uint32_t i = 0u; i < 2u; i++) {
        z85c30_channel_t *const c = &z->ch[i];

        while (c->tx_busy && c->tx_end <= now) {
            tx_finish(z, i);
        }
        if (c->zero_at <= now) {
            c->zero_at = Z85C30_NEVER;
            if (!c->closed) {
                latch(c);
            }
        }
    }
}

uint64_t z85c30_next(const z85c30_t *z)
{
    uint64_t when = Z85C30_NEVER;

    for (uint32_t i = 0u; i < 2u; i++) {
        const z85c30_channel_t *const c = &z->ch[i];

        if (c->tx_busy && c->tx_end < when) {
            when = c->tx_end;
        }
        if (c->zero_at < when) {
            when = c->zero_at;
        }
    }
    return when;
}

void z85c30_set_pin(z85c30_t *z, uint32_t ch, uint8_t pin, bool on)
{
    z85c30_channel_t *const c = &z->ch[ch];
    const uint8_t was = conditions(c);

    z85c30_run(z);
    c->pins = on ? c->pins | pin : c->pins & (uint8_t)~pin;
    condition_moved(c, was);
    tx_start(z, ch, now_of(z));
    z->moved(z->ctx);
}

void z85c30_set_trxc(z85c30_t *z, uint32_t ch, uint32_t hz)
{
    if (z->trxc_hz[ch] != hz) {
        z85c30_run(z);
        z->trxc_hz[ch] = hz;
        tx_start(z, ch, now_of(z));
        z->moved(z->ctx);
    }
}

bool z85c30_rx_ready(const z85c30_t *z, uint32_t ch)
{
    const z85c30_channel_t *const c = &z->ch[ch];

    return rx_on(c) && !loops(c) && c->count < Z85C30_FIFO && now_of(z) >= c->rx_next &&
           bits_time(z, ch, c->wr[11] >> 5, 1u) != Z85C30_NEVER;
}

void z85c30_rx(z85c30_t *z, uint32_t ch, uint8_t byte)
{
    z85c30_channel_t *const c = &z->ch[ch];
    const uint32_t bits = rx_bits(c);

    if ((c->wr[14] & WR14_ECHO) != 0u && z->tx != NULL) {
        z->tx(z->ctx, ch, byte);
    }
    arrives(c, line_of(c, byte, bits));
    c->rx_next = now_of(z) + bits_time(z, ch, c->wr[11] >> 5,
                                       2u * (2u + bits + (c->wr[4] & WR4_PARITY)));
    z->moved(z->ctx);
}

void z85c30_init(z85c30_t *z)
{
    memset(z->ch, 0, sizeof(z->ch));
    z->pointer = 0u;
    z->vector = 0u;
    z->service = 0u;
    z->wr9 = 0u;
    reset_all(z);
}

void z85c30_reset(z85c30_t *z)
{
    z->pointer = 0u;
    z->wr9 &= WR9_NO_VECTOR | WR9_VIS;
    reset_all(z);
    for (uint32_t i = 0u; i < 2u; i++) {
        z->ch[i].rx_next = 0u;
    }
}
