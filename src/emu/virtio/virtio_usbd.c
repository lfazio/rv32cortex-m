/* SPDX-License-Identifier: Apache-2.0 */
/*
 * virtio_usbd.c - a USB device's controller for the guest, as a virtio device
 * of our own: the standard has none (docs/virtio.md has what a driver needs).
 *
 * The guest is the USB device -- descriptors, requests, classes -- and this is
 * what a controller does for one: two queues, in the first the bus's events and
 * in the second what the guest asks for, over the platform's emu_usbd_ops_t.
 *
 * **A transfer is the guest's buffer and the controller's in turn.** It may be as
 * long as the guest likes, in pieces wherever it likes; the controller takes one
 * of its own size at a time, and the run loop's poll gives it the next.
 */
#include "emu/emu_usbd.h"
#include "emu/emu_virtio.h"

#include <string.h>

#include "virtio_glue.h"
#include "virtio.h"
#include "virtio_tinyemu.h"

/* Nobody's number: virtio 1.1, appendix B.3, "for experimental drivers, use
 * 65535 and work backwards". */
#define DEVICE_ID 65535

enum { Q_EVENTS, Q_REQUESTS };

/* A request's first byte; the header is eight, and its data is behind. */
enum { CONNECT = 1, SET_ADDRESS, OPEN, CLOSE_ALL, STALL, TRANSFER };
#define HEADER 8

/* And its answer's first word, of eight bytes with the length that came. */
enum { OK, CANCELLED, REFUSED, FAILED };
#define ANSWER 8

#define EVENT 12

typedef struct {
    int desc;
    uint8_t ep;
    bool going;     /* a piece of it is the controller's */
    uint32_t len;   /* of the whole */
    uint32_t done;  /* so far */
    uint32_t piece; /* of the one that is going */
} request_t;

/* The queue has sixteen places, and a chain has one. */
#define MAX_REQUESTS 16u

/* What the guest has not been told yet: the last reset or unplugging, the last
 * of suspend and resume, and the last SETUP, each with nothing older behind. */
#define MAX_PENDING 3u

static struct {
    VIRTIODevice *dev;
    const emu_usbd_ops_t *hw;
    request_t req[MAX_REQUESTS]; /* oldest first */
    unsigned nreq;
    uint16_t packet[2][EMU_USBD_ENDPOINTS]; /* [in][endpoint], 0: closed */
    uint16_t tag; /* of the last SETUP or reset */
    uint8_t pending[MAX_PENDING][EVENT];
    unsigned npending;
} g_usb;

static uint16_t *packet_of(uint8_t ep)
{
    return &g_usb.packet[(ep & EMU_USBD_IN) != 0u][ep & 0xFu];
}

static bool an_endpoint(uint8_t ep)
{
    return (ep & 0x7Fu) < EMU_USBD_ENDPOINTS;
}

static void happened(const emu_usbd_event_t *e);

/* What the controller has to say, up to now: also behind whatever ends a
 * transfer before its time, whose end may be in there and is no other's. */
static void listen(void)
{
    emu_usbd_event_t e = {0};

    while (g_usb.hw->event(&e)) {
        happened(&e);
        e = (emu_usbd_event_t){0};
    }
}

/* ------------------------------------------------------------------ */
/* Requests                                                            */
/* ------------------------------------------------------------------ */

static void answer(int desc, uint32_t status, uint32_t len)
{
    const uint32_t a[2] = {status, len};

    emu_virtq_write(g_usb.dev, Q_REQUESTS, desc, 0, a, ANSWER);
    emu_virtq_done(g_usb.dev, Q_REQUESTS, desc, (int)(ANSWER + len));
}

static void finish(unsigned k, uint32_t status)
{
    const request_t r = g_usb.req[k];

    g_usb.nreq--;
    for (; k < g_usb.nreq; k++) {
        g_usb.req[k] = g_usb.req[k + 1u];
    }
    answer(r.desc, status, (r.ep & EMU_USBD_IN) != 0u ? 0u : r.done);
}

/* All of them, of one endpoint, or of one number in both directions. */
static void cancel(uint8_t ep, uint8_t mask)
{
    for (unsigned k = 0u; k < g_usb.nreq;) {
        if ((g_usb.req[k].ep & mask) == ep) {
            finish(k, CANCELLED);
        } else {
            k++;
        }
    }
}

#define EVERY 0x00u /* masks for it: cancel(0, EVERY) */
#define ONE 0xFFu
#define NUMBER 0x7Fu

/* The next piece of a request, to the controller. */
static bool go_on(request_t *r)
{
    const uint32_t packet = *packet_of(r->ep);
    const bool in = (r->ep & EMU_USBD_IN) != 0u;
    uint32_t room;
    uint8_t *const buf = g_usb.hw->buffer(r->ep, &room);

    room -= room % packet;
    r->piece = (r->len - r->done < room) ? r->len - r->done : room;
    if (in &&
        !emu_virtq_read(g_usb.dev, Q_REQUESTS, r->desc,
                        HEADER + (int)r->done, buf, (int)r->piece)) {
        return false;
    }
    r->going = g_usb.hw->xfer(r->ep, r->piece);
    return r->going;
}

/* The oldest of each endpoint's goes on, where none of it does yet. */
static void start(uint8_t ep)
{
    for (unsigned k = 0u; k < g_usb.nreq;) {
        if (g_usb.req[k].ep != ep) {
            k++;
        } else if (g_usb.req[k].going || go_on(&g_usb.req[k])) {
            return;
        } else {
            finish(k, FAILED);
        }
    }
}

static void done(const emu_usbd_event_t *e)
{
    request_t *r = NULL;
    unsigned k;

    for (k = 0u; k < g_usb.nreq; k++) {
        r = &g_usb.req[k];
        if (r->ep == e->ep && r->going) {
            break;
        }
    }
    if (k == g_usb.nreq) {
        return; /* one that was cancelled, or an address's empty packet */
    }
    r->going = false;
    if (!e->ok) {
        finish(k, FAILED);
    } else if ((e->ep & EMU_USBD_IN) != 0u) {
        r->done += r->piece;
        if (r->done >= r->len) {
            finish(k, OK);
        }
    } else {
        const uint32_t n = (e->len < r->piece) ? e->len : r->piece;
        uint32_t room;
        const uint8_t *const buf = g_usb.hw->buffer(e->ep, &room);

        if (!emu_virtq_write(g_usb.dev, Q_REQUESTS, r->desc,
                             ANSWER + (int)r->done, buf, (int)n)) {
            finish(k, FAILED);
        } else {
            r->done += n;
            if (n < r->piece || r->done >= r->len) {
                finish(k, OK);
            }
        }
    }
    start(e->ep);
}

static uint32_t open_endpoint(int request)
{
    uint8_t desc[7];
    uint32_t packet, room;
    uint8_t ep, kind;

    if (!emu_virtq_read(g_usb.dev, Q_REQUESTS, request, HEADER, desc,
                        (int)sizeof(desc))) {
        return REFUSED;
    }
    ep = desc[2];
    kind = desc[3] & 3u;
    packet = desc[4] | ((desc[5] & 7u) << 8);

    /* Bulk and interrupt: one that has an appointment each millisecond would
     * miss it, between two slices of the guest's. And what is open, as the
     * control endpoint always is, is not opened. */
    if (desc[0] < 7u || desc[1] != 5u || !an_endpoint(ep) || kind < 2u ||
        packet == 0u || *packet_of(ep) != 0u) {
        return REFUSED;
    }
    (void)g_usb.hw->buffer(ep, &room);
    if (packet > room || !g_usb.hw->open(desc)) {
        return REFUSED;
    }
    *packet_of(ep) = (uint16_t)packet;
    return OK;
}

static void close_endpoints(void)
{
    (void)memset(g_usb.packet, 0, sizeof(g_usb.packet));
    *packet_of(0u) = EMU_USBD_EP0_PACKET;
    *packet_of(EMU_USBD_IN) = EMU_USBD_EP0_PACKET;
}

static uint32_t stall(uint8_t ep, bool on)
{
    if (*packet_of(ep) == 0u) {
        return REFUSED;
    }
    if ((ep & NUMBER) == 0u) {
        /* The whole request, whichever way it goes: the next SETUP ends it. */
        if (on) {
            cancel(0u, NUMBER);
            g_usb.hw->stall(0u, true);
            g_usb.hw->stall(EMU_USBD_IN, true);
            listen();
        }
        return OK;
    }
    if (on) {
        cancel(ep, ONE);
    }
    g_usb.hw->stall(ep, on);
    listen();
    return OK;
}

/* Of a TRANSFER: to be answered later, or what is wrong with it. */
static uint32_t transfer(int desc, uint8_t ep, int readable, int writable)
{
    const bool in = (ep & EMU_USBD_IN) != 0u;

    if (*packet_of(ep) == 0u || g_usb.nreq == MAX_REQUESTS) {
        return REFUSED;
    }
    g_usb.req[g_usb.nreq++] = (request_t){
        .desc = desc,
        .ep = ep,
        .len = (uint32_t)(in ? readable - HEADER : writable - ANSWER),
    };
    start(ep);
    return OK;
}

static int recv_request(int queue, int desc, int readable, int writable)
{
    uint8_t h[HEADER];
    uint32_t status = REFUSED;

    if (queue != Q_REQUESTS) {
        return 0;
    }
    /* With nowhere for an answer it is given back without one, and not done. */
    if (writable < ANSWER) {
        emu_virtq_done(g_usb.dev, queue, desc, 0);
        return 0;
    }
    /* Or the answer to one request of the PC's would be given to the next, that
     * has come and that nobody has looked at. */
    listen();
    if (emu_virtq_read(g_usb.dev, queue, desc, 0, h, HEADER)) {
        const uint8_t ep = h[1];
        const uint32_t tag = h[2] | ((uint32_t)h[3] << 8);
        const uint32_t arg = h[4];

        if (!an_endpoint(ep)) {
            /* refused */
        } else if ((h[0] == SET_ADDRESS || h[0] == STALL || h[0] == TRANSFER) &&
                   (ep & NUMBER) == 0u && tag != g_usb.tag) {
            /* An answer to a request that the PC has given up, and made
             * another: the guest has not read yet that it did. */
            status = CANCELLED;
        } else {
            switch (h[0]) {
            case CONNECT:
                g_usb.hw->connect(arg != 0u);
                if (arg == 0u) {
                    cancel(0u, EVERY);
                    close_endpoints();
                    g_usb.hw->close_all();
                    listen();
                }
                status = OK;
                break;
            case SET_ADDRESS:
                g_usb.hw->set_address((uint8_t)(arg & 0x7Fu));
                status = OK;
                break;
            case OPEN:
                status = open_endpoint(desc);
                break;
            case CLOSE_ALL:
                for (uint8_t k = 1u; k < EMU_USBD_ENDPOINTS; k++) {
                    cancel(k, NUMBER);
                }
                close_endpoints();
                g_usb.hw->close_all();
                listen();
                status = OK;
                break;
            case STALL:
                status = stall(ep, arg != 0u);
                break;
            case TRANSFER:
                status = transfer(desc, ep, readable, writable);
                if (status == OK) {
                    return 0;
                }
                break;
            default:
                break;
            }
        }
    }
    answer(desc, status, 0u);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Events                                                              */
/* ------------------------------------------------------------------ */

/* Two of them, a reset and a cable pulled out, leave nothing to say of what was
 * before; of the others the last of its kind is what is true now. */
static void tell(const emu_usbd_event_t *e)
{
    const bool all = e->kind == EMU_USBD_RESET || e->kind == EMU_USBD_GONE;
    uint8_t *to;
    unsigned n = 0u;

    for (unsigned k = 0u; k < g_usb.npending; k++) {
        const uint8_t kind = g_usb.pending[k][0];
        const bool same = (e->kind == EMU_USBD_SETUP)
                              ? kind == EMU_USBD_SETUP
                              : kind == EMU_USBD_SUSPEND ||
                                    kind == EMU_USBD_RESUME;

        if (!all && !same) {
            (void)memmove(g_usb.pending[n++], g_usb.pending[k], EVENT);
        }
    }
    to = g_usb.pending[n];
    g_usb.npending = n + 1u;
    to[0] = (uint8_t)e->kind;
    to[1] = (e->kind == EMU_USBD_RESET) ? e->speed : 0u;
    to[2] = (uint8_t)g_usb.tag;
    to[3] = (uint8_t)(g_usb.tag >> 8);
    if (e->kind == EMU_USBD_SETUP) {
        (void)memcpy(&to[4], e->setup, sizeof(e->setup));
    } else {
        (void)memset(&to[4], 0, sizeof(e->setup));
    }
}

static void happened(const emu_usbd_event_t *e)
{
    switch (e->kind) {
    case EMU_USBD_DONE:
        if (an_endpoint(e->ep)) {
            done(e);
        }
        return;
    case EMU_USBD_RESET:
    case EMU_USBD_GONE:
        g_usb.tag++;
        cancel(0u, EVERY);
        close_endpoints();
        break;
    case EMU_USBD_SETUP:
        g_usb.tag++;
        cancel(0u, NUMBER);
        break;
    default:
        break;
    }
    tell(e);
}

void emu_virtio_usbd_poll(void)
{
    int desc, writable;

    if (g_usb.dev == NULL) {
        return;
    }
    listen();
    for (unsigned k = 0u; k < MAX_REQUESTS && g_usb.npending != 0u &&
                          emu_virtq_next(g_usb.dev, Q_EVENTS, &desc, &writable);
         k++) {
        if (writable < EVENT || !emu_virtq_write(g_usb.dev, Q_EVENTS, desc, 0,
                                                 g_usb.pending[0], EVENT)) {
            emu_virtq_done(g_usb.dev, Q_EVENTS, desc, 0);
            continue;
        }
        emu_virtq_done(g_usb.dev, Q_EVENTS, desc, EVENT);
        g_usb.npending--;
        (void)memmove(g_usb.pending[0], g_usb.pending[1],
                      g_usb.npending * EVENT);
    }
}

/* ------------------------------------------------------------------ */
/* The device                                                          */
/* ------------------------------------------------------------------ */

/* Its driver's, or a reload: the queues are gone, and the bus is left. */
static void reset(void)
{
    emu_usbd_event_t e;

    g_usb.nreq = 0u;
    g_usb.npending = 0u;
    close_endpoints();
    g_usb.hw->connect(false);
    g_usb.hw->close_all();
    while (g_usb.hw->event(&e)) {
    }
}

const char *emu_virtio_usbd_make(VIRTIOBusDef *bus, const emu_usbd_ops_t *hw,
                                 VIRTIODevice **dev)
{
    const uint8_t config[4] = {EMU_USBD_ENDPOINTS, (uint8_t)hw->speed,
                               EMU_USBD_EP0_PACKET, 0u};
    const char *const why = hw->init();

    if (why != NULL) {
        return why;
    }
    g_usb.hw = hw;
    close_endpoints();
    g_usb.dev = emu_virtio_own_init(bus, DEVICE_ID, config, sizeof(config),
                                    recv_request, reset);
    *dev = g_usb.dev;
    return NULL;
}
