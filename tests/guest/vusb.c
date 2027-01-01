/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vusb.c - a guest that is a USB device, over the emulator's virtio-usb
 * (docs/virtio.md): a serial port, CDC-ACM, that sends back what it is sent.
 *
 * Everything a PC asks is answered here and not below: descriptors, at both
 * speeds, the standard requests, an endpoint's halt, and the class's line
 * coding. The PC has a driver for it, and the port is /dev/ttyACM there; set to
 * 1200 baud, the run ends.
 *
 * scripts/vusb-check.py asks it everything: on the host over USB/IP, and on a
 * board through that port.
 */
#define VIO_RING 16u
#include "vio.h"

#define USB 65535u /* an experimental device's number */

enum { CONNECT = 1, SET_ADDRESS, OPEN, CLOSE_ALL, STALL, TRANSFER };
enum { OK, CANCELLED, REFUSED, FAILED, WAITING = 0xFF };
enum { RESET = 1, GONE, SUSPEND, RESUME, SETUP };

#define EP_NOTIFY 0x81u
#define EP_OUT 0x02u
#define EP_IN 0x82u
#define BULK 512u

/* ---- what the PC is told -------------------------------------------- */

#define W(v) (uint8_t)(v), (uint8_t)((v) >> 8)

static const uint8_t k_device[18] = {
    18, 1, W(0x0200), 2, 0, 0, 64, W(0x1209), W(0x0002), W(0x0100), 1, 2, 3, 1,
};
static const uint8_t k_qualifier[10] = {10, 6, W(0x0200), 2, 0, 0, 64, 1, 0};

#define CONFIG_LENGTH 67u
#define CONFIGURATION(packet, notify)                                          \
    {                                                                          \
        9, 2, W(CONFIG_LENGTH), 2, 1, 0, 0x80, 50, /* 100 mA */                \
            9, 4, 0, 0, 1, 2, 2, 0, 0,             /* the port's controls */   \
            5, 0x24, 0, W(0x0110),                                             \
            5, 0x24, 1, 0, 1,                                                  \
            4, 0x24, 2, 2, /* line coding, and DTR */                          \
            5, 0x24, 6, 0, 1,                                                  \
            7, 5, EP_NOTIFY, 3, W(16), notify,                                 \
            9, 4, 1, 0, 2, 10, 0, 0, 0, /* and its bytes */                    \
            7, 5, EP_OUT, 2, W(packet), 0,                                     \
            7, 5, EP_IN, 2, W(packet), 0                                       \
    }

static const uint8_t k_full[CONFIG_LENGTH] = CONFIGURATION(64, 16);
static const uint8_t k_high[CONFIG_LENGTH] = CONFIGURATION(512, 9);

static const char *const k_strings[] = {
    "", "rv32cortex-m", "Guest's serial port", "VUSB0001",
};

/* ---- asking the device ---------------------------------------------- */

typedef struct {
    struct {
        uint8_t op, ep;
        uint16_t tag;
        uint32_t arg;
        uint8_t data[BULK];
    } to;
    struct {
        volatile uint32_t status;
        uint32_t len;
        uint8_t data[BULK];
    } from;
} request_t;

/* Two descriptors each, and each its own use. */
#define PAIRS 3u
enum { CONTROL, AT_ONCE, OUT, IN = OUT + PAIRS, REQUESTS = IN + PAIRS };

static request_t g_req[REQUESTS];
static vio_queue_t g_events, g_requests;
static uint8_t g_event[4][16];

static struct {
    bool high;
    uint32_t packet;
    uint8_t configuration;
    bool halted[2]; /* EP_OUT, EP_IN */
    uint16_t tag;
    uint8_t setup[8];
    bool taking; /* the data of a request, and not its end */
    uint8_t line[7];
    bool idle[PAIRS]; /* a buffer that waits for nothing */
    uint32_t sending; /* how many are on their way to the PC */
    uint32_t in_len[PAIRS];
    uint32_t bytes, resets;
    bool over;
} g;

static void ask(uint32_t k, uint8_t op, uint8_t ep, uint32_t arg,
                uint32_t readable, uint32_t writable)
{
    request_t *const r = &g_req[k];

    r->to.op = op;
    r->to.ep = ep;
    r->to.tag = g.tag;
    r->to.arg = arg;
    r->from.status = WAITING;
    g_requests.desc[2u * k] =
        (vio_desc_t){(uint32_t)(uintptr_t)&r->to, 0u, 8u + readable, VIO_F_NEXT,
                     (uint16_t)(2u * k + 1u)};
    g_requests.desc[2u * k + 1u] = (vio_desc_t){
        (uint32_t)(uintptr_t)&r->from, 0u, 8u + writable, VIO_F_WRITE, 0u};
    vio_give(&g_requests, 2u * k);
}

/* What is no transfer is answered before the write that asks is over. */
static uint32_t at_once(uint8_t op, uint8_t ep, uint32_t arg)
{
    ask(AT_ONCE, op, ep, arg, (op == OPEN) ? 7u : 0u, 0u);
    while (g_req[AT_ONCE].from.status == WAITING) {
    }
    return g_req[AT_ONCE].from.status;
}

static bool open_one(const uint8_t *desc)
{
    memcpy(g_req[AT_ONCE].to.data, desc, 7u);
    return at_once(OPEN, 0u, 0u) == OK;
}

/* ---- the bytes ------------------------------------------------------ */

static void take(uint32_t k)
{
    g.idle[k] = false;
    ask(OUT + k, TRANSFER, EP_OUT, 0u, 0u, g.packet);
}

static void take_what_is_idle(void)
{
    if (g.configuration == 0u || g.halted[0]) {
        return;
    }
    for (uint32_t k = 0u; k < PAIRS; k++) {
        if (g.idle[k]) {
            take(k);
        }
    }
}

static void give(uint32_t k, uint32_t len)
{
    g.in_len[k] = len;
    g.sending++;
    ask(IN + k, TRANSFER, EP_IN, 0u, len, 0u);
}

static void came(uint32_t k)
{
    const request_t *const r = &g_req[OUT + k];
    const uint32_t *const from = (const uint32_t *)r->from.data;
    uint32_t *const to = (uint32_t *)g_req[IN + k].to.data;

    if (r->from.status != OK || g.configuration == 0u) {
        g.idle[k] = true; /* halted, or nobody is there */
        return;
    }
    if (r->from.len == 0u) {
        take(k);
        return;
    }
    for (uint32_t i = 0u; 4u * i < r->from.len; i++) {
        to[i] = from[i];
    }
    g.bytes += r->from.len;
    give(k, r->from.len);
}

static void went(uint32_t k)
{
    g.sending--;
    if (g.configuration == 0u) {
        g.idle[k] = true;
        return;
    }
    /* A reader waits for a packet that is not full: an empty one, where
     * nothing else follows. */
    if (g_req[IN + k].from.status == OK && g.in_len[k] == g.packet &&
        g.sending == 0u) {
        give(k, 0u);
        return;
    }
    if (g.halted[0]) {
        g.idle[k] = true;
    } else {
        take(k);
    }
}

/* ---- requests ------------------------------------------------------- */

static void refuse(void)
{
    (void)at_once(STALL, 0u, 1u);
}

/* The empty packet that says it is done. */
static void agree(void)
{
    ask(CONTROL, TRANSFER, 0x80u, 0u, 0u, 0u);
}

static void tell(const void *data, uint32_t len)
{
    const uint32_t most = g.setup[6] | ((uint32_t)g.setup[7] << 8);

    if (len > most) {
        len = most;
    }
    memcpy(g_req[CONTROL].to.data, data, len);
    g.taking = true;
    ask(CONTROL, TRANSFER, 0x80u, 0u, len, 0u);
}

static void configure(uint8_t which)
{
    const uint8_t *const c = g.high ? k_high : k_full;

    g.configuration = 0u;
    (void)at_once(CLOSE_ALL, 0u, 0u);
    g.halted[0] = g.halted[1] = false;
    if (which == 1u) {
        if (!open_one(&c[37]) || !open_one(&c[53]) || !open_one(&c[60])) {
            put("FAIL an endpoint does not open\n");
            refuse();
            return;
        }
        g.configuration = 1u;
        put("configured\n");
    }
    agree();
}

static void descriptor(void)
{
    static const uint8_t language[4] = {4, 3, W(0x0409)};
    static uint8_t text[64];
    uint32_t n = 0u;

    switch (g.setup[3]) {
    case 1:
        tell(k_device, sizeof(k_device));
        return;
    case 2:
        tell(g.high ? k_high : k_full, CONFIG_LENGTH);
        return;
    case 3:
        if (g.setup[2] == 0u) {
            tell(language, sizeof(language));
            return;
        }
        if (g.setup[2] > 3u) {
            break;
        }
        for (const char *s = k_strings[g.setup[2]]; s[n] != '\0'; n++) {
            text[2u + 2u * n] = (uint8_t)s[n];
            text[3u + 2u * n] = 0u;
        }
        text[0] = (uint8_t)(2u * n + 2u);
        text[1] = 3u;
        tell(text, text[0]);
        return;
    case 6:
        tell(k_qualifier, sizeof(k_qualifier));
        return;
    case 7: {
        uint8_t other[CONFIG_LENGTH];

        memcpy(other, g.high ? k_full : k_high, CONFIG_LENGTH);
        other[1] = 7u;
        tell(other, CONFIG_LENGTH);
        return;
    }
    default:
        break;
    }
    refuse();
}

static void halt(uint8_t ep, bool on)
{
    if (g.configuration == 0u || (ep != EP_OUT && ep != EP_IN)) {
        refuse();
        return;
    }
    g.halted[ep >> 7] = on;
    (void)at_once(STALL, ep, on);
    agree();
}

static void status_of(uint8_t to, uint8_t ep)
{
    uint8_t s[2] = {0u, 0u};

    if (to == 2u && (ep == EP_OUT || ep == EP_IN)) {
        s[0] = g.halted[ep >> 7];
    }
    tell(s, sizeof(s));
}

static void requested(void)
{
    const uint8_t *const s = g.setup;

    g.taking = false;
    switch (((uint32_t)s[0] << 8) | s[1]) {
    case 0x8000: case 0x8100: case 0x8200:
        status_of(s[0] & 3u, s[4]);
        return;
    case 0x0005:
        (void)at_once(SET_ADDRESS, 0u, s[2]);
        return;
    case 0x8006:
        descriptor();
        return;
    case 0x8008:
        tell(&g.configuration, 1u);
        return;
    case 0x0009:
        if (s[2] <= 1u) {
            configure(s[2]);
            return;
        }
        break;
    case 0x810A:
        tell("", 1u);
        return;
    case 0x010B:
        if (s[2] == 0u) {
            agree();
            return;
        }
        break;
    case 0x0201: case 0x0203:
        if (s[2] == 0u) { /* ENDPOINT_HALT */
            halt(s[4], s[1] == 3u);
            return;
        }
        break;
    case 0x2120: /* SET_LINE_CODING: seven bytes to come */
        if (s[6] == 7u && s[7] == 0u) {
            g.taking = true;
            ask(CONTROL, TRANSFER, 0u, 0u, 0u, 7u);
            return;
        }
        break;
    case 0xA121:
        tell(g.line, sizeof(g.line));
        return;
    case 0x2122: /* DTR and RTS */
        agree();
        return;
    default:
        break;
    }
    refuse();
}

/* A stage of a request that is over: then its last, or what it was for. */
static void stage(void)
{
    const request_t *const r = &g_req[CONTROL];
    const bool in = (g.setup[0] & 0x80u) != 0u;

    if (r->from.status != OK) {
        g.taking = false; /* the PC has thought of something else */
        return;
    }
    if (g.taking) {
        g.taking = false;
        if (in) {
            ask(CONTROL, TRANSFER, 0u, 0u, 0u, 0u);
        } else {
            memcpy(g.line, r->from.data, sizeof(g.line));
            agree();
        }
        return;
    }
    if (!in && g.setup[1] == 0x20u) {
        const uint32_t baud = g.line[0] | ((uint32_t)g.line[1] << 8) |
                              ((uint32_t)g.line[2] << 16);

        g.over = baud == 1200u;
    }
}

/* ---- events --------------------------------------------------------- */

static void happened(const uint8_t *e)
{
    g.tag = (uint16_t)(e[2] | (e[3] << 8));
    switch (e[0]) {
    case RESET:
        g.high = e[1] == 2u;
        g.packet = g.high ? 512u : 64u;
        g.configuration = 0u;
        g.resets++;
        put(g.high ? "reset, 480 Mb/s\n" : "reset, 12 Mb/s\n");
        break;
    case GONE:
        g.configuration = 0u;
        put("unplugged\n");
        break;
    case SETUP:
        memcpy(g.setup, &e[4], sizeof(g.setup));
        requested();
        break;
    default:
        break;
    }
}

int main(void)
{
    uint32_t which, len;

    put("vusb: ");
    if (!vio_find(USB)) {
        put("no virtio-usb device\nVUSB-END\n");
        return 1;
    }
    put_dec(*vio_reg(&g_vio, VIO_CONFIG) & 0xFFu);
    put(" endpoints, ");
    put((*vio_reg(&g_vio, VIO_CONFIG) & 0xFF00u) == 0x200u ? "480" : "12");
    put(" Mb/s\n");

    vio_queue(&g_events, 0u);
    vio_queue(&g_requests, 1u);
    vio_go();
    for (uint32_t k = 0u; k < 4u; k++) {
        g_events.desc[k] = (vio_desc_t){(uint32_t)(uintptr_t)g_event[k], 0u,
                                        sizeof(g_event[k]), VIO_F_WRITE, 0u};
        vio_give(&g_events, k);
    }
    for (uint32_t k = 0u; k < PAIRS; k++) {
        g.idle[k] = true;
    }
    g.line[1] = 0xC2u; /* 115200, and eight bits */
    g.line[2] = 0x01u;
    g.line[6] = 8u;
    (void)at_once(CONNECT, 0u, 1u);

    while (!g.over) {
        bool some = false;

        while (vio_take(&g_requests, &which, &len)) {
            const uint32_t k = which / 2u;

            some = true;
            if (k == CONTROL) {
                stage();
            } else if (k >= IN) {
                went(k - IN);
            } else if (k >= OUT) {
                came(k - OUT);
            }
        }
        if (vio_take(&g_events, &which, &len)) {
            some = true;
            happened(g_event[which]);
            vio_give(&g_events, which);
        }
        take_what_is_idle();
        if (!some) {
            vio_wait();
        }
    }
    (void)at_once(CONNECT, 0u, 0u);
    put_dec(g.bytes);
    put(" bytes back, ");
    put_dec(g.resets);
    put(" resets\nVUSB-END\n");
    return 0;
}
