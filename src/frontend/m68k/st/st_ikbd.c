/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_ikbd.c - the two 6850 ACIAs, and the keyboard's own processor at the
 * far end of one of them. MIDI's far end is an empty socket.
 *
 * The keyboard is modelled as its protocol, not as the 6301 that speaks
 * it: a program that loads code of its own into the controller (commands
 * 20 and 22) has the bytes swallowed and nothing run.
 */

#include "st.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* The ACIAs                                                           */
/* ------------------------------------------------------------------ */

enum { KBD, MIDI };

#define ACIA_RESET 3u /* control, bits 1-0 */
#define ACIA_RX_IRQ 0x80u /* control */

/* Ten bits, of a 500 kHz clock divided by what the control register says:
 * by 64 on the keyboard's, 7812.5 baud, and by 16 on MIDI's, 31250. */
static uint64_t byte_time(const st_acia_t *a)
{
    static const uint8_t k_divide[4] = {1u, 16u, 64u, 64u};

    return 10u * 16u * (uint64_t)k_divide[a->control & 3u];
}

static bool acia_asks(const st_acia_t *a)
{
    if ((a->control & 3u) == ACIA_RESET) {
        return false;
    }
    return ((a->control & ACIA_RX_IRQ) != 0u && (a->rx_full || a->overrun)) ||
           ((a->control & 0x60u) == 0x20u && !a->tx_full);
}

static void acia_settle(st_t *s)
{
    st_line(s, ST_LINE_ACIA,
            !(acia_asks(&s->acia[KBD]) || acia_asks(&s->acia[MIDI])));
}

static void acia_load(st_t *s, uint32_t i, uint64_t now)
{
    st_acia_t *const a = &s->acia[i];

    if (!a->tx_full || a->tx_busy) {
        return;
    }
    a->tx_shift = a->tx_data;
    a->tx_full = false;
    a->tx_busy = true;
    a->tx_end = now + byte_time(a);
    st_at(s, (i == KBD) ? ST_EV_KBD : ST_EV_MIDI, a->tx_end);
}

/* A character has left. */
void st_acia_event(st_t *s, uint32_t i, uint64_t when)
{
    st_acia_t *const a = &s->acia[i];

    a->tx_busy = false;
    if (i == KBD) {
        st_ikbd_receive(s, a->tx_shift);
    }
    acia_load(s, i, when);
    acia_settle(s);
}

static void acia_receive(st_t *s, uint32_t i, uint8_t v)
{
    st_acia_t *const a = &s->acia[i];

    if ((a->control & 3u) == ACIA_RESET) {
        return;
    }
    if (a->rx_full) {
        a->overrun = true; /* and the character is lost */
    } else {
        a->rx_data = v;
        a->rx_full = true;
    }
    acia_settle(s);
}

/* Four registers: control and data, the keyboard's and then MIDI's, each
 * the even byte of a word. */
uint8_t st_acia_read(st_t *s, uint32_t reg)
{
    st_acia_t *const a = &s->acia[(reg >> 2) & 1u];

    if ((reg & 1u) != 0u) {
        return 0xFFu;
    }
    if ((reg & 2u) == 0u) {
        return (uint8_t)((a->rx_full ? 0x01u : 0u) | (a->tx_full ? 0u : 0x02u) |
                         (a->overrun ? 0x20u : 0u) |
                         (acia_asks(a) ? 0x80u : 0u));
    }
    a->rx_full = false;
    a->overrun = false;
    acia_settle(s);
    return a->rx_data;
}

void st_acia_write(st_t *s, uint32_t reg, uint8_t v)
{
    const uint32_t i = (reg >> 2) & 1u;
    st_acia_t *const a = &s->acia[i];

    if ((reg & 1u) != 0u) {
        return;
    }
    if ((reg & 2u) == 0u) {
        a->control = v;
        if ((v & 3u) == ACIA_RESET) {
            a->rx_full = false;
            a->overrun = false;
            a->tx_full = false;
            a->tx_busy = false;
            st_at(s, (i == KBD) ? ST_EV_KBD : ST_EV_MIDI, ST_NEVER);
        }
    } else if ((a->control & 3u) != ACIA_RESET) {
        a->tx_data = v;
        a->tx_full = true;
        acia_load(s, i, st_now(s));
    }
    acia_settle(s);
}

/* ------------------------------------------------------------------ */
/* What the keyboard sends                                             */
/* ------------------------------------------------------------------ */

#define KBD_BYTE (10u * 16u * 64u) /* cycles, at its own fixed rate */

/* The next thing it will do by itself: a byte arriving, the self-test's
 * end, a sample of the joysticks. */
static void ikbd_next(st_t *s)
{
    st_ikbd_t *const k = &s->ikbd;
    uint64_t when = k->reset_at;

    if (k->count != 0u && !k->on_wire && !k->paused) {
        const uint64_t now = st_now(s);

        k->on_wire = true;
        k->wire_free = ((k->wire_free > now) ? k->wire_free : now) + KBD_BYTE;
    }
    if (k->on_wire && k->wire_free < when) {
        when = k->wire_free;
    }
    if (k->joy_next < when) {
        when = k->joy_next;
    }
    st_at(s, ST_EV_IKBD, when);
}

/* A record goes whole or not at all: half of one would put the program
 * that reads it out of step for good. */
static void send(st_t *s, const uint8_t *v, uint32_t n)
{
    st_ikbd_t *const k = &s->ikbd;

    if (k->count + n > ST_IKBD_QUEUE) {
        return;
    }
    for (uint32_t i = 0u; i < n; i++) {
        k->out[(k->head + k->count++) % ST_IKBD_QUEUE] = v[i];
    }
    ikbd_next(s);
}

static void send_key(st_t *s, uint8_t code)
{
    send(s, &code, 1u);
}

/* ------------------------------------------------------------------ */
/* The clock                                                           */
/* ------------------------------------------------------------------ */

static uint8_t bcd(uint32_t v)
{
    return (uint8_t)(((v / 10u) % 10u) << 4 | (v % 10u));
}

/* Days since 1970 and back (Gregorian; March first, so that the leap day
 * is a year's last). */
static int64_t days_of(uint32_t year, uint32_t month, uint32_t day)
{
    const uint32_t y = year - ((month <= 2u) ? 1u : 0u);
    const uint32_t m = (month + 9u) % 12u;

    return (int64_t)(365u * y + y / 4u - y / 100u + y / 400u +
                     (153u * m + 2u) / 5u + day - 1u) -
           719468;
}

static void date_of(int64_t days, uint32_t *year, uint32_t *month,
                    uint32_t *day)
{
    const uint32_t z = (uint32_t)(days + 719468);
    const uint32_t era = z / 146097u;
    const uint32_t in = z % 146097u;
    const uint32_t y = (in - in / 1460u + in / 36524u - in / 146096u) / 365u;
    const uint32_t d = in - (365u * y + y / 4u - y / 100u);
    const uint32_t m = (5u * d + 2u) / 153u;

    *day = d - (153u * m + 2u) / 5u + 1u;
    *month = (m + 2u) % 12u + 1u;
    *year = y + 400u * era + ((*month <= 2u) ? 1u : 0u);
}

/* Year, month, day, hour, minute, second; the year as two digits, in the
 * hundred years from 1980. */
static void clock_get(const st_t *s, uint32_t f[6])
{
    const int64_t t =
        s->ikbd.clock_base + (int64_t)((st_now(s) - s->ikbd.clock_at) / ST_HZ);
    const uint32_t in = (uint32_t)(t % 86400);

    if (s->ikbd.clock_known) {
        date_of(t / 86400, &f[0], &f[1], &f[2]);
        f[0] %= 100u;
    } else {
        f[0] = f[1] = f[2] = 0u;
    }
    f[3] = in / 3600u;
    f[4] = (in / 60u) % 60u;
    f[5] = in % 60u;
}

static void clock_set(st_t *s, const uint8_t *v)
{
    uint32_t f[6];

    clock_get(s, f);
    for (uint32_t i = 0u; i < 6u; i++) {
        uint32_t tens = f[i] / 10u;
        uint32_t ones = f[i] % 10u;

        /* a digit that is not one leaves what was there */
        tens = ((v[i] >> 4) < 10u) ? v[i] >> 4 : tens;
        ones = ((v[i] & 15u) < 10u) ? v[i] & 15u : ones;
        f[i] = 10u * tens + ones;
    }
    f[1] = (f[1] == 0u) ? 1u : (f[1] > 12u) ? 12u : f[1];
    f[2] = (f[2] == 0u) ? 1u : f[2];
    s->ikbd.clock_base =
        days_of(f[0] + ((f[0] < 80u) ? 2000u : 1900u), f[1], f[2]) * 86400 +
        (int64_t)(f[3] * 3600u + f[4] * 60u + f[5]);
    s->ikbd.clock_at = st_now(s);
    s->ikbd.clock_known = true;
}

/* ------------------------------------------------------------------ */
/* The mouse                                                           */
/* ------------------------------------------------------------------ */

#define LEFT 2u
#define RIGHT 1u

static void report_relative(st_t *s, bool always)
{
    st_ikbd_t *const k = &s->ikbd;

    while (always || k->moved[0] != 0 || k->moved[1] != 0) {
        uint8_t v[3] = {(uint8_t)(0xF8u | k->buttons), 0u, 0u};

        for (uint32_t i = 0u; i < 2u; i++) {
            const int32_t m = k->moved[i];
            const int32_t d = (m > 127) ? 127 : (m < -127) ? -127 : m;

            v[1u + i] = (uint8_t)((i == 1u && k->y_up) ? -d : d);
            k->moved[i] -= d;
        }
        send(s, v, 3u);
        always = false;
    }
}

static void report_absolute(st_t *s)
{
    st_ikbd_t *const k = &s->ikbd;
    const uint8_t v[6] = {0xF7u,
                          k->button_edges,
                          (uint8_t)(k->pos[0] >> 8),
                          (uint8_t)k->pos[0],
                          (uint8_t)(k->pos[1] >> 8),
                          (uint8_t)k->pos[1]};

    k->button_edges = 0u;
    send(s, v, 6u);
}

static int32_t magnitude(int32_t v)
{
    return (v < 0) ? -v : v;
}

static void mouse_moved(st_t *s)
{
    st_ikbd_t *const k = &s->ikbd;

    switch (k->mouse_mode) {
    case 0x08u:
        if (!k->paused && (magnitude(k->moved[0]) >= k->threshold[0] ||
                           magnitude(k->moved[1]) >= k->threshold[1])) {
            report_relative(s, false);
        }
        break;
    case 0x09u:
        for (uint32_t i = 0u; i < 2u; i++) {
            const int32_t per = (k->scale[i] != 0u) ? k->scale[i] : 1;
            const int32_t by = k->moved[i] / per;
            int32_t at = k->pos[i] + ((i == 1u && k->y_up) ? -by : by);

            k->moved[i] -= by * per;
            at = (at < 0) ? 0 : at;
            k->pos[i] = (at > k->max[i]) ? k->max[i] : at;
        }
        break;
    case 0x0Au: {
        static const uint8_t k_key[2][2] = {{0x4Du, 0x4Bu}, {0x50u, 0x48u}};

        for (uint32_t i = 0u; i < 2u; i++) {
            const int32_t per = (k->key_delta[i] != 0u) ? k->key_delta[i] : 1;

            while (magnitude(k->moved[i]) >= per) {
                const bool back = k->moved[i] < 0;

                send_key(s, k_key[i][back ? 1 : 0]);
                send_key(s, k_key[i][back ? 1 : 0] | 0x80u);
                k->moved[i] += back ? per : -per;
            }
        }
        break;
    }
    default: /* off: it is not looked at */
        k->moved[0] = 0;
        k->moved[1] = 0;
        break;
    }
}

static void mouse_button(st_t *s, uint8_t which, bool down)
{
    st_ikbd_t *const k = &s->ikbd;

    k->buttons = (uint8_t)(down ? k->buttons | which : k->buttons & ~which);
    if ((k->button_action & 4u) != 0u || k->mouse_mode == 0x0Au) {
        send_key(s, (uint8_t)((which == LEFT ? 0x74u : 0x75u) |
                              (down ? 0u : 0x80u)));
        return;
    }
    if (k->mouse_mode == 0x08u) {
        report_relative(s, true);
        return;
    }
    k->button_edges |=
        (uint8_t)((down ? 1u : 2u) << ((which == LEFT) ? 2u : 0u));
    if ((k->button_action & (down ? 1u : 2u)) != 0u) {
        report_absolute(s);
    }
}

/* ------------------------------------------------------------------ */
/* The joysticks                                                       */
/* ------------------------------------------------------------------ */

#define TRIGGER 0x80u

/*
 * Two wires are both a joystick's trigger and a button of the mouse, port
 * 1's the right one. Whose they are is the last mouse command's to say:
 * the mouse's from power up, the joysticks' once it is disabled. A game
 * that leaves it enabled -- its threshold high, so as not to hear of it --
 * waits for the trigger as a button, and for the directions as a joystick.
 */
static void joystick(st_t *s, uint32_t i, uint8_t v)
{
    st_ikbd_t *const k = &s->ikbd;
    const uint8_t was = k->joy[i];
    const bool mouse = k->mouse_mode != 0x12u;
    const uint8_t seen = mouse ? (uint8_t)~TRIGGER : 0xFFu;

    k->joy[i] = v;
    if (mouse && ((was ^ v) & TRIGGER) != 0u) {
        mouse_button(s, (i == 1u) ? RIGHT : LEFT, (v & TRIGGER) != 0u);
    }
    if (k->joy_mode == 0x14u && ((was ^ v) & seen) != 0u) {
        const uint8_t r[2] = {(uint8_t)(0xFEu + i), v & seen};

        send(s, r, 2u);
    }
}

static void trigger(st_t *s, uint32_t i, bool down)
{
    const uint8_t v = s->ikbd.joy[i];

    joystick(s, i, (uint8_t)(down ? v | TRIGGER : v & ~TRIGGER));
}

/* Monitoring: the samples come on their own until another mode. */
static void joystick_sample(st_t *s, uint64_t when)
{
    st_ikbd_t *const k = &s->ikbd;

    if (k->joy_mode == 0x17u) {
        const uint8_t v[2] = {
            (uint8_t)(((k->joy[0] >> 7) << 1) | (k->joy[1] >> 7)),
            (uint8_t)(((k->joy[0] & 15u) << 4) | (k->joy[1] & 15u))};
        const uint32_t rate = (k->joy_rate != 0u) ? k->joy_rate : 1u;

        k->joy_next = when + ST_MS(10u) * rate;
        send(s, v, 2u);
    } else {
        const uint8_t v = ((k->joy[1] & 0x80u) != 0u) ? 0xFFu : 0u;

        k->joy_next = when + KBD_BYTE;
        send(s, &v, 1u);
    }
}

/* ------------------------------------------------------------------ */
/* Its commands                                                        */
/* ------------------------------------------------------------------ */

static void defaults(st_ikbd_t *k)
{
    k->head = 0u;
    k->count = 0u;
    k->on_wire = false;
    k->have = 0u;
    k->want = 0u;
    k->skip = 0u;
    k->paused = false;
    k->mouse_mode = 0x08u;
    k->mouse_last = 0x08u;
    k->button_action = 0u;
    k->threshold[0] = k->threshold[1] = 1u;
    k->scale[0] = k->scale[1] = 1u;
    k->key_delta[0] = k->key_delta[1] = 1u;
    k->moved[0] = k->moved[1] = 0;
    k->y_up = false;
    k->button_edges = 0u;
    k->joy_mode = 0x14u;
    k->joy_next = ST_NEVER;
}

/* The bytes that follow a command. */
static uint32_t operands(uint8_t c)
{
    switch (c) {
    case 0x80u:
    case 0x07u:
    case 0x17u:
        return 1u;
    case 0x0Au:
    case 0x0Bu:
    case 0x0Cu:
    case 0x21u:
    case 0x22u:
        return 2u;
    case 0x20u:
        return 3u;
    case 0x09u:
        return 4u;
    case 0x0Eu:
        return 5u;
    case 0x19u:
    case 0x1Bu:
        return 6u;
    default:
        return 0u;
    }
}

/* A status report is the command that would put things as they are, made
 * up to eight bytes. */
static void report_status(st_t *s, uint8_t c)
{
    const st_ikbd_t *const k = &s->ikbd;
    uint8_t v[8] = {0xF6u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};

    switch (c) {
    case 0x87u:
        v[1] = 0x07u;
        v[2] = k->button_action;
        break;
    case 0x88u:
    case 0x89u:
    case 0x8Au:
        v[1] = k->mouse_last;
        if (k->mouse_last == 0x09u) {
            v[2] = (uint8_t)(k->max[0] >> 8);
            v[3] = (uint8_t)k->max[0];
            v[4] = (uint8_t)(k->max[1] >> 8);
            v[5] = (uint8_t)k->max[1];
        } else if (k->mouse_last == 0x0Au) {
            v[2] = k->key_delta[0];
            v[3] = k->key_delta[1];
        }
        break;
    case 0x8Bu:
        v[1] = 0x0Bu;
        v[2] = k->threshold[0];
        v[3] = k->threshold[1];
        break;
    case 0x8Cu:
        v[1] = 0x0Cu;
        v[2] = k->scale[0];
        v[3] = k->scale[1];
        break;
    case 0x8Fu:
    case 0x90u:
        v[1] = k->y_up ? 0x0Fu : 0x10u;
        break;
    case 0x92u:
        v[1] = (k->mouse_mode == 0x12u) ? 0x12u : 0u;
        break;
    case 0x94u:
    case 0x95u:
    case 0x96u:
    case 0x99u:
        v[1] = k->joy_mode;
        break;
    case 0x9Au:
        v[1] = (k->joy_mode == 0x1Au) ? 0x1Au : 0u;
        break;
    default:
        return;
    }
    send(s, v, 8u);
}

static void mouse_mode(st_ikbd_t *k, uint8_t mode)
{
    k->mouse_mode = mode;
    k->moved[0] = 0;
    k->moved[1] = 0;
    if (mode != 0x12u) {
        k->mouse_last = mode;
    }
}

static void command(st_t *s)
{
    st_ikbd_t *const k = &s->ikbd;
    const uint8_t *const c = k->command;

    /* Anything it understands ends a pause. */
    k->paused = false;
    /* The monitoring modes last until another command. */
    if (k->joy_next != ST_NEVER && (c[0] & 0x80u) == 0u && c[0] != 0x1Bu &&
        c[0] != 0x1Cu) {
        k->joy_next = ST_NEVER;
        k->joy_mode = 0x14u;
    }

    switch (c[0]) {
    case 0x80u:
        if (c[1] == 0x01u) {
            defaults(k);
            /* within 300 ms, the specification says */
            k->reset_at = st_now(s) + ST_MS(60u);
        }
        break;
    case 0x07u:
        k->button_action = c[1];
        break;
    case 0x08u:
        mouse_mode(k, 0x08u);
        break;
    case 0x09u:
        mouse_mode(k, 0x09u);
        k->max[0] = (uint16_t)((c[1] << 8) | c[2]);
        k->max[1] = (uint16_t)((c[3] << 8) | c[4]);
        k->pos[0] = 0;
        k->pos[1] = 0;
        k->button_edges = 0u;
        break;
    case 0x0Au:
        mouse_mode(k, 0x0Au);
        k->key_delta[0] = c[1];
        k->key_delta[1] = c[2];
        break;
    case 0x0Bu:
        k->threshold[0] = c[1];
        k->threshold[1] = c[2];
        break;
    case 0x0Cu:
        k->scale[0] = c[1];
        k->scale[1] = c[2];
        break;
    case 0x0Du:
        if (k->mouse_mode == 0x09u) {
            report_absolute(s);
        }
        break;
    case 0x0Eu:
        k->pos[0] = (c[2] << 8) | c[3];
        k->pos[1] = (c[4] << 8) | c[5];
        break;
    case 0x0Fu:
        k->y_up = true;
        break;
    case 0x10u:
        k->y_up = false;
        break;
    case 0x12u:
        mouse_mode(k, 0x12u);
        break;
    case 0x13u:
        k->paused = true;
        break;
    case 0x14u:
    case 0x15u:
    case 0x19u:
    case 0x1Au:
        k->joy_mode = c[0];
        break;
    case 0x16u: {
        const uint8_t v[3] = {0xFDu, k->joy[0], k->joy[1]};

        send(s, v, 3u);
        break;
    }
    case 0x17u:
    case 0x18u:
        k->joy_mode = c[0];
        k->joy_rate = c[1];
        joystick_sample(s, st_now(s));
        break;
    case 0x1Bu:
        clock_set(s, &c[1]);
        break;
    case 0x1Cu: {
        uint32_t f[6];
        uint8_t v[7] = {0xFCu};

        clock_get(s, f);
        for (uint32_t i = 0u; i < 6u; i++) {
            v[1u + i] = bcd(f[i]);
        }
        send(s, v, 7u);
        break;
    }
    case 0x20u:
        k->skip = c[3];
        break;
    case 0x21u: {
        const uint8_t v[8] = {0xF6u, 0x20u};

        send(s, v, 8u);
        break;
    }
    default:
        if ((c[0] & 0x80u) != 0u) {
            report_status(s, c[0]);
        }
        break;
    }
    ikbd_next(s);
}

void st_ikbd_receive(st_t *s, uint8_t v)
{
    st_ikbd_t *const k = &s->ikbd;

    if (k->skip != 0u) {
        k->skip--;
        return;
    }
    if (k->have == 0u) {
        k->want = 1u + operands(v);
    }
    k->command[k->have++] = v;
    if (k->have == k->want) {
        k->have = 0u;
        command(s);
    }
}

void st_ikbd_event(st_t *s, uint64_t when)
{
    st_ikbd_t *const k = &s->ikbd;

    if (k->on_wire && k->wire_free <= when) {
        const uint8_t v = k->out[k->head];

        k->head = (k->head + 1u) % ST_IKBD_QUEUE;
        k->count--;
        k->on_wire = false;
        acia_receive(s, KBD, v);
    }
    if (k->reset_at <= when) {
        /* The second release of its program, which answers F1 where the
         * specification's, the first, answered F0. */
        static const uint8_t k_passed = 0xF1u;

        k->reset_at = ST_NEVER;
        send(s, &k_passed, 1u);
    }
    if (k->joy_next <= when) {
        joystick_sample(s, when);
    }
    ikbd_next(s);
}

/* ------------------------------------------------------------------ */
/* What the platform has                                               */
/* ------------------------------------------------------------------ */

/*
 * An evdev code as the keyboard's own. The two number the same positions
 * the same way up to F10, both having begun as the PC's; past it are the
 * keys an ST has where a PC's are, and three that a PC lacks, put on F11
 * and F12 -- Help and Undo -- and the locks -- the keypad's brackets.
 */
static uint8_t scan_code(uint32_t ev)
{
    static const struct {
        uint8_t ev;
        uint8_t st;
    } k_map[] = {
        {55u, 0x66u},  {69u, 0x63u},  {70u, 0x64u},  {71u, 0x67u},
        {72u, 0x68u},  {73u, 0x69u},  {74u, 0x4Au},  {75u, 0x6Au},
        {76u, 0x6Bu},  {77u, 0x6Cu},  {78u, 0x4Eu},  {79u, 0x6Du},
        {80u, 0x6Eu},  {81u, 0x6Fu},  {82u, 0x70u},  {83u, 0x71u},
        {86u, 0x60u},  {87u, 0x62u},  {88u, 0x61u},  {96u, 0x72u},
        {97u, 0x1Du},  {98u, 0x65u},  {100u, 0x38u}, {102u, 0x47u},
        {103u, 0x48u}, {105u, 0x4Bu}, {106u, 0x4Du}, {108u, 0x50u},
        {110u, 0x52u}, {111u, 0x53u},
    };

    if (ev >= 1u && ev <= 0x44u && ev != 55u) {
        return (uint8_t)ev;
    }
    for (uint32_t i = 0u; i < sizeof(k_map) / sizeof(k_map[0]); i++) {
        if (k_map[i].ev == ev) {
            return k_map[i].st;
        }
    }
    return 0u;
}

/* The joystick in port 1, where a game looks for it: a gamepad's cross and
 * its button, and with `joystick` the arrows and, for the trigger, the
 * right Control or Alt, not every keyboard having both. */
static bool joystick_key(st_t *s, uint32_t ev, bool down)
{
    static const struct {
        uint16_t pad;
        uint8_t key;
        uint8_t bit;
    } k[] = {{0x220u, 103u, 0x01u},  {0x221u, 108u, 0x02u},
             {0x222u, 105u, 0x04u},  {0x223u, 106u, 0x08u},
             {0x130u, 97u, TRIGGER}, {0x131u, 100u, TRIGGER}};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        if (ev == k[i].pad || (s->ikbd.joy_keys && ev == k[i].key)) {
            joystick(s, 1u,
                     (uint8_t)(down ? s->ikbd.joy[1] | k[i].bit
                                    : s->ikbd.joy[1] & ~k[i].bit));
            return true;
        }
    }
    return false;
}

static bool take_event(emu_input_t *in, uint32_t *code, bool *down)
{
    uint32_t w = 0u;

    if (in == NULL ||
        emu_input_ops.read(in, EMU_INPUT_EVENT, 4u, &w) != EMU_FAULT_NONE ||
        (w & EMU_INPUT_EV_VALID) == 0u) {
        return false;
    }
    *code = EMU_INPUT_EV_CODE(w);
    *down = EMU_INPUT_EV_VALUE(w) != 0u;
    return true;
}

void st_ikbd_poll(st_t *s)
{
    st_ikbd_t *const k = &s->ikbd;
    const emu_input_t *const mouse = s->io.mouse;
    uint32_t code;
    bool down;

    while (take_event(s->io.keyboard, &code, &down)) {
        if (st_pads_key(s, code, down) || joystick_key(s, code, down)) {
            continue;
        }
        code = scan_code(code);
        if (code != 0u) {
            send_key(s, (uint8_t)(code | (down ? 0u : 0x80u)));
        }
    }
    if (mouse == NULL) {
        return;
    }
    /* The platform's pointer has a place and a mouse has only travel: its
     * travel, in the picture's pixels, which in low resolution are two of
     * the window's, what is left of one kept for the next. */
    {
        int32_t across[2] = {(s->video.mode == 0u) ? 2 : 1,
                             ((s->video.mode & 2u) == 0u) ? 2 : 1};
        const uint32_t at_now[2] = {mouse->abs_x, mouse->abs_y};
        bool moved = false;

        if (s->board != NULL) {
            s->board->dots(s, across);
        }
        for (uint32_t i = 0u; i < 2u; i++) {
            k->rest[i] += k->host_seen ? (int32_t)(at_now[i] - k->host[i]) : 0;
            k->host[i] = at_now[i];
            k->moved[i] += k->rest[i] / across[i];
            moved = moved || k->rest[i] / across[i] != 0;
            k->rest[i] %= across[i];
        }
        k->host_seen = true;
        if (moved) {
            mouse_moved(s);
        }
    }

    while (take_event(s->io.mouse, &code, &down)) {
        if (code == EMU_INPUT_BTN_LEFT) {
            trigger(s, 0u, down);
        } else if (code == EMU_INPUT_BTN_RIGHT) {
            trigger(s, 1u, down);
        }
    }
}

void st_ikbd_init(st_t *s)
{
    st_ikbd_t *const k = &s->ikbd;
    const bool keys = k->joy_keys;

    memset(s->acia, 0, sizeof(s->acia));
    s->acia[KBD].control = ACIA_RESET;
    s->acia[MIDI].control = ACIA_RESET;
    memset(k, 0, sizeof(*k));
    k->joy_keys = keys;
    defaults(k);
    k->reset_at = ST_NEVER;
    /* Out of power it has no date: day 0 of month 0, until it is set. */
    k->clock_known = s->io.wall_time != 0u;
    k->clock_base = (int64_t)s->io.wall_time;
    k->clock_at = st_now(s);
}
