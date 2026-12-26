/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_input.c - the keyboard at the end of CIA A's shift register, and what
 * is plugged into the two ports: a mouse and a joystick.
 *
 * The keyboard is appendix G's of the Amiga Hardware Reference Manual: a
 * processor of its own that sends a byte, waits for the line to be pulled low
 * in answer, and after 143 ms without one sends single bits until there is,
 * then "the last one was lost" (F9) and that one again. The ports are chapter
 * 8's.
 */
#include "amiga.h"

#include "emu/emu_dev.h"

#include <string.h>

#define BYTE_TIME 1700u     /* colour clocks: eight bits of 60 us */
#define PATIENCE 507000u    /* 143 ms */
#define ANSWERED 3u         /* low for a microsecond */
#define SELF_TEST 1000000u  /* 0.28 s from the reset to its first byte */

#define KEY_UP 0x80u
#define KEY_LOST 0xF9u
#define KEY_FULL 0xFAu
#define KEY_INIT 0xFDu
#define KEY_INIT_END 0xFEu

enum { KB_IDLE = 0, KB_SENDING, KB_WAITS, KB_LOST };

/* ------------------------------------------------------------------ */
/* The keyboard                                                        */
/* ------------------------------------------------------------------ */

static void queue(amiga_input_t *k, uint8_t code)
{
    if (k->have < AMIGA_KEYS) {
        k->queue[k->have++] = code;
    } else {
        k->queue[AMIGA_KEYS - 1u] = KEY_FULL;
    }
}

static void wire(amiga_t *a, bool one)
{
    mos8520_t *const c = &a->cia[0];

    mos8520_cnt(c, false);
    c->sp_in = !one; /* a one is low */
    mos8520_cnt(c, true);
    c->sp_in = true;
}

void amiga_input_run(amiga_t *a, uint64_t now)
{
    amiga_input_t *const k = &a->input;

    if (k->state == KB_IDLE) {
        if (k->have == 0u || now < k->at) {
            return;
        }
        k->state = KB_SENDING;
        k->at = now + BYTE_TIME;
        k->code = k->lost ? KEY_LOST : k->queue[0];
        return;
    }
    if (now < k->at) {
        return;
    }
    if (k->state == KB_SENDING) {
        /* bits 6 to 0, and whether it was let go last */
        const uint8_t v = (uint8_t)(k->code << 1 | k->code >> 7);

        for (uint32_t i = 8u; i-- != 0u;) {
            wire(a, (v >> i & 1u) != 0u);
        }
        k->state = KB_WAITS;
    } else {
        /* nobody has said that it came */
        k->lost = k->lost || k->state == KB_WAITS;
        k->state = KB_LOST;
        wire(a, true);
    }
    k->at = now + PATIENCE;
}

/* CIA A's pin SP, from the computer's side. */
void amiga_input_handshake(amiga_t *a, bool high)
{
    amiga_input_t *const k = &a->input;
    const uint64_t now = amiga_now(a);

    if (!high) {
        k->low_at = now;
        return;
    }
    if (now - k->low_at < ANSWERED) {
        return;
    }
    if (k->state == KB_WAITS) {
        if (k->code == KEY_LOST) {
            k->lost = false; /* and now that one again */
        } else {
            k->have--;
            memmove(&k->queue[0], &k->queue[1], k->have);
        }
        k->state = KB_IDLE;
        k->at = now;
    } else if (k->state == KB_LOST) {
        k->state = KB_IDLE;
        k->at = now;
    }
}

/* An evdev code as a place on the Amiga's keyboard, by the figure of appendix
 * G; what a PC has not is where it has something to spare. */
static uint8_t place_of(uint32_t ev)
{
    static const uint8_t k_place[] = {
        /*   0 */ 0xFFu, 0x45u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u,
        /*   8 */ 0x07u, 0x08u, 0x09u, 0x0Au, 0x0Bu, 0x0Cu, 0x41u, 0x42u,
        /*  16 */ 0x10u, 0x11u, 0x12u, 0x13u, 0x14u, 0x15u, 0x16u, 0x17u,
        /*  24 */ 0x18u, 0x19u, 0x1Au, 0x1Bu, 0x44u, 0x63u, 0x20u, 0x21u,
        /*  32 */ 0x22u, 0x23u, 0x24u, 0x25u, 0x26u, 0x27u, 0x28u, 0x29u,
        /*  40 */ 0x2Au, 0x00u, 0x60u, 0x0Du, 0x31u, 0x32u, 0x33u, 0x34u,
        /*  48 */ 0x35u, 0x36u, 0x37u, 0x38u, 0x39u, 0x3Au, 0x61u, 0x5Du,
        /*  56 */ 0x64u, 0x40u, 0x62u, 0x50u, 0x51u, 0x52u, 0x53u, 0x54u,
        /*  64 */ 0x55u, 0x56u, 0x57u, 0x58u, 0x59u, 0x5Au, 0x5Bu, 0x3Du,
        /*  72 */ 0x3Eu, 0x3Fu, 0x4Au, 0x2Du, 0x2Eu, 0x2Fu, 0x5Eu, 0x1Du,
        /*  80 */ 0x1Eu, 0x1Fu, 0x0Fu, 0x3Cu, 0xFFu, 0xFFu, 0x30u, 0x5Fu,
    };
    static const uint8_t k_rest[][2] = {
        {88u, 0x66u},  {96u, 0x43u},  {97u, 0x63u},  {98u, 0x5Cu},  {100u, 0x65u},
        {102u, 0x5Fu}, {103u, 0x4Cu}, {105u, 0x4Fu}, {106u, 0x4Eu},
        {108u, 0x4Du}, {111u, 0x46u}, {125u, 0x66u}, {126u, 0x67u},
        {127u, 0x67u},
    };

    if (ev < sizeof(k_place)) {
        return k_place[ev];
    }
    for (uint32_t i = 0u; i < sizeof(k_rest) / sizeof(k_rest[0]); i++) {
        if (k_rest[i][0] == ev) {
            return k_rest[i][1];
        }
    }
    return 0xFFu;
}

/* ------------------------------------------------------------------ */
/* The ports                                                           */
/* ------------------------------------------------------------------ */

#define STICK_UP 1u
#define STICK_DOWN 2u
#define STICK_LEFT 4u
#define STICK_RIGHT 8u
#define STICK_FIRE 16u
#define STICK_SECOND 32u

/* The joystick in port 1: a gamepad's cross and buttons, and with `joystick`
 * the arrows and the right Control or Alt. */
static bool stick_key(amiga_t *a, uint32_t ev, bool down)
{
    static const struct {
        uint16_t pad;
        uint8_t key;
        uint8_t bit;
    } k[] = {{0x220u, 103u, STICK_UP},   {0x221u, 108u, STICK_DOWN},
             {0x222u, 105u, STICK_LEFT}, {0x223u, 106u, STICK_RIGHT},
             {0x130u, 97u, STICK_FIRE},  {0x131u, 100u, STICK_FIRE},
             {0x133u, 0u, STICK_SECOND}};
    amiga_input_t *const in = &a->input;

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        if (ev == k[i].pad || (in->stick_keys && k[i].key != 0u && ev == k[i].key)) {
            in->stick = (uint8_t)(down ? in->stick | k[i].bit : in->stick & ~k[i].bit);
            return true;
        }
    }
    return false;
}

uint16_t amiga_input_joy(const amiga_t *a, uint32_t port)
{
    const amiga_input_t *const in = &a->input;
    const uint8_t s = in->stick;
    const uint32_t left = (s & STICK_LEFT) != 0u;
    const uint32_t right = (s & STICK_RIGHT) != 0u;
    const uint32_t up = (s & STICK_UP) != 0u;
    const uint32_t down = (s & STICK_DOWN) != 0u;

    if (port == 0u) {
        return (uint16_t)(in->mouse[1] << 8 | in->mouse[0]);
    }
    /* what a mouse's two lines a way would be: up is bit 9 against bit 8 */
    return (uint16_t)(((uint32_t)in->count[1] << 10 | (uint32_t)in->count[0] << 2) |
                      left << 9 | (left ^ up) << 8 | right << 1 | (right ^ down));
}

/* CIA A's port A: the two buttons that are in the way of the drives'. */
uint8_t amiga_input_fire(const amiga_t *a)
{
    return (uint8_t)((((a->input.buttons & 1u) != 0u) ? 0u : 0x40u) |
                     (((a->input.stick & STICK_FIRE) != 0u) ? 0u : 0x80u));
}

/* POTGOR's data bits: the other buttons, which pull a line down that nothing
 * drives high. */
uint16_t amiga_input_pots(const amiga_t *a)
{
    const uint32_t go = a->potgo;
    uint32_t v = 0u;

    for (uint32_t i = 8u; i < 16u; i += 2u) {
        const bool drives = (go >> (i + 1u) & 1u) != 0u;

        v |= (!drives || (go >> i & 1u) != 0u) ? 1u << i : 0u;
    }
    if ((a->input.buttons & 2u) != 0u) {
        v &= ~(1u << 10);
    }
    if ((a->input.buttons & 4u) != 0u) {
        v &= ~(1u << 8);
    }
    if ((a->input.stick & STICK_SECOND) != 0u) {
        v &= ~(1u << 14);
    }
    return (uint16_t)v;
}

void amiga_input_joytest(amiga_t *a, uint16_t v)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint8_t to = (uint8_t)(v >> (8u * i));

        a->input.mouse[i] = (uint8_t)((a->input.mouse[i] & 3u) | (to & 0xFCu));
        a->input.count[i] = to >> 2;
    }
}

/* ------------------------------------------------------------------ */
/* What the platform has                                               */
/* ------------------------------------------------------------------ */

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

static void key(amiga_input_t *k, uint8_t place, bool down)
{
    if (place == 0x62u) { /* it stays down until it is pressed again */
        if (down) {
            k->caps = !k->caps;
            queue(k, (uint8_t)(place | (k->caps ? 0u : KEY_UP)));
        }
        return;
    }
    if (k->held[place & 0x7Fu] != down) {
        k->held[place & 0x7Fu] = down;
        queue(k, (uint8_t)(place | (down ? 0u : KEY_UP)));
    }
}

void amiga_input_poll(amiga_t *a)
{
    amiga_input_t *const k = &a->input;
    const emu_input_t *const mouse = a->io.mouse;
    uint32_t code;
    bool down;

    while (take_event(a->io.keyboard, &code, &down)) {
        if (!stick_key(a, code, down)) {
            const uint8_t place = place_of(code);

            if (place != 0xFFu) {
                key(k, place, down);
            }
        }
    }
    /* Control and both Amiga keys: the keyboard resets the computer */
    if (k->held[0x63] && k->held[0x66] && k->held[0x67]) {
        a->reset_asked = true;
    }
    if (mouse == NULL) {
        return;
    }
    {
        const uint32_t at_now[2] = {mouse->abs_x, mouse->abs_y};

        for (uint32_t i = 0u; i < 2u; i++) {
            /* a count is a pixel of low resolution, two of the picture's */
            k->rest[i] += k->host_seen ? (int32_t)(at_now[i] - k->host[i]) : 0;
            k->host[i] = at_now[i];
            /* a program that reads them once a frame knows of 127 each way */
            if (k->rest[i] > 240 || k->rest[i] < -240) {
                const int32_t part = (k->rest[i] > 0) ? 240 : -240;

                k->mouse[i] = (uint8_t)(k->mouse[i] + part / 2);
                k->rest[i] -= part;
            } else {
                k->mouse[i] = (uint8_t)(k->mouse[i] + k->rest[i] / 2);
                k->rest[i] %= 2;
            }
        }
        k->host_seen = true;
    }
    while (take_event(a->io.mouse, &code, &down)) {
        const uint32_t bit = code - EMU_INPUT_BTN_LEFT;

        if (bit < 3u) {
            k->buttons = down ? k->buttons | 1u << bit : k->buttons & ~(1u << bit);
        }
    }
}

void amiga_input_start(amiga_t *a)
{
    amiga_input_t *const k = &a->input;
    const bool keys = k->stick_keys;

    memset(k, 0, sizeof(*k));
    k->stick_keys = keys;
    k->at = amiga_now(a) + SELF_TEST;
    queue(k, KEY_INIT);
    queue(k, KEY_INIT_END);
}
