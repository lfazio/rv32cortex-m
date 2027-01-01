/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_virtio_usbd.c - the guest's USB device (src/emu/virtio/virtio_usbd.c),
 * with a controller that does what it is told here.
 *
 * tests/guest/vusb.c and scripts/vusb-check.py ask it as a guest and a PC would;
 * this asks what those two cannot arrange: what is answered when two things
 * happen at once, in which order, and what a guest asks that has no business to.
 */
#include "tests.h"

#if EMU_HAVE_VIRTIO

#include "emu/emu_bus.h"
#include "emu/emu_usbd.h"
#include "emu/emu_virtio.h"

#include <string.h>

/* ---- a controller --------------------------------------------------- */

/* No whole number of packets, so that the last of it is not used; and more on
 * the last endpoint, for the larger ones. */
#define ROOM 200u
#define ROOM_3 600u

static struct {
    const char *why;
    bool connected;
    uint8_t address;
    unsigned opened, closed, xfers;
    bool no_open, no_xfer;
    bool late; /* what is stopped had just ended, and that is said behind */
    uint8_t desc[7];
    uint8_t buf[2][EMU_USBD_ENDPOINTS][ROOM_3];
    bool going[2][EMU_USBD_ENDPOINTS];
    uint32_t len[2][EMU_USBD_ENDPOINTS];
    bool stalled[2][EMU_USBD_ENDPOINTS];
    emu_usbd_event_t ev[8];
    unsigned nev;
} g_hw;

static void stop(unsigned in, unsigned k)
{
    if (g_hw.going[in][k] && g_hw.late) {
        g_hw.ev[g_hw.nev++] = (emu_usbd_event_t){.kind = EMU_USBD_DONE,
                                                 .ep = (uint8_t)(in << 7 | k),
                                                 .ok = true,
                                                 .len = g_hw.len[in][k]};
    }
    g_hw.going[in][k] = false;
}

static const char *hw_init(void)
{
    return g_hw.why;
}

static void hw_connect(bool on)
{
    g_hw.connected = on;
}

static void hw_set_address(uint8_t address)
{
    g_hw.address = address;
}

static bool hw_open(const uint8_t desc[7])
{
    memcpy(g_hw.desc, desc, 7u);
    g_hw.opened++;
    return !g_hw.no_open;
}

static void hw_close_all(void)
{
    g_hw.closed++;
    for (unsigned k = 1u; k < EMU_USBD_ENDPOINTS; k++) {
        stop(0u, k);
        stop(1u, k);
    }
}

static void hw_stall(uint8_t ep, bool on)
{
    g_hw.stalled[ep >> 7][ep & 0xFu] = on;
    if (on) {
        stop(ep >> 7, ep & 0xFu);
    }
}

static uint8_t *hw_buffer(uint8_t ep, uint32_t *size)
{
    *size = ((ep & 0xFu) == 0u)   ? EMU_USBD_EP0_PACKET
            : ((ep & 0xFu) == 3u) ? ROOM_3
                                  : ROOM;
    return g_hw.buf[ep >> 7][ep & 0xFu];
}

static bool hw_xfer(uint8_t ep, uint32_t len)
{
    CHECK(!g_hw.going[ep >> 7][ep & 0xFu]);
    g_hw.xfers++;
    if (g_hw.no_xfer) {
        return false;
    }
    g_hw.going[ep >> 7][ep & 0xFu] = true;
    g_hw.len[ep >> 7][ep & 0xFu] = len;
    return true;
}

static bool hw_event(emu_usbd_event_t *e)
{
    if (g_hw.nev == 0u) {
        return false;
    }
    *e = g_hw.ev[0];
    g_hw.nev--;
    memmove(g_hw.ev, &g_hw.ev[1], g_hw.nev * sizeof(g_hw.ev[0]));
    return true;
}

static const emu_usbd_ops_t k_hw = {
    .speed = EMU_USBD_HIGH,
    .init = hw_init,
    .connect = hw_connect,
    .set_address = hw_set_address,
    .open = hw_open,
    .close_all = hw_close_all,
    .stall = hw_stall,
    .buffer = hw_buffer,
    .xfer = hw_xfer,
    .event = hw_event,
};

/* Something happens, and is not looked at until `seen`, or a request. */
static void happens(emu_usbd_kind_t kind, uint8_t what)
{
    emu_usbd_event_t e = {.kind = kind, .speed = what};

    /* Each event with both, as a controller's are that uses its memory again. */
    for (unsigned k = 0u; k < 8u; k++) {
        e.setup[k] = (uint8_t)(what + k);
    }
    g_hw.ev[g_hw.nev++] = e;
}

/* A transfer's piece over, of which `len` bytes moved. */
static void over(uint8_t ep, uint32_t len, bool ok)
{
    CHECK(g_hw.going[ep >> 7][ep & 0xFu]);
    g_hw.going[ep >> 7][ep & 0xFu] = false;
    g_hw.ev[g_hw.nev++] = (emu_usbd_event_t){
        .kind = EMU_USBD_DONE, .ep = ep, .ok = ok, .len = len};
}

static bool going(uint8_t ep)
{
    return g_hw.going[ep >> 7][ep & 0xFu];
}

static uint32_t sent(uint8_t ep)
{
    return g_hw.len[ep >> 7][ep & 0xFu];
}

/* ---- a guest -------------------------------------------------------- */

#define RAM 0x80010000u
#define DEV 0x10005000u
#define NUM 16u

/* Two rings, and behind them each queue's buffers. */
enum {
    EVENTS = 0x0000,
    REQUESTS = 0x0200,
    AVAIL = 0x100,
    USED = 0x140,
    EVENT_AT = 0x0400, /* of 16 bytes each */
    TO_AT = 0x1000,    /* of 1 KiB: the header, and data */
    FROM_AT = 0x3000,  /* and its answer */
    SLOT = 0x400,
    SIZE = 0x5000,
};

enum { CONNECT = 1, SET_ADDRESS, OPEN, CLOSE_ALL, STALL, TRANSFER };
enum { OK, CANCELLED, REFUSED, FAILED, NOT_YET = 0xEE };

static uint8_t g_ram[SIZE];
static emu_bus_t *g_bus;
static uint16_t g_given[2]; /* to each queue */

static void put16(uint32_t at, uint32_t v)
{
    g_ram[at] = (uint8_t)v;
    g_ram[at + 1u] = (uint8_t)(v >> 8);
}

static void put32(uint32_t at, uint32_t v)
{
    put16(at, v & 0xFFFFu);
    put16(at + 2u, v >> 16);
}

static uint32_t get16(uint32_t at)
{
    return g_ram[at] | ((uint32_t)g_ram[at + 1u] << 8);
}

static uint32_t get32(uint32_t at)
{
    return get16(at) | (get16(at + 2u) << 16);
}

static void reg(uint32_t at, uint32_t v)
{
    CHECK_EQ(emu_bus_write(g_bus, DEV + at, 4u, v), EMU_FAULT_NONE);
}

static void desc(uint32_t ring, uint32_t k, uint32_t at, uint32_t len,
                 uint32_t flags, uint32_t next)
{
    put32(ring + 16u * k, RAM + at);
    put32(ring + 16u * k + 4u, 0u);
    put32(ring + 16u * k + 8u, len);
    put16(ring + 16u * k + 12u, flags);
    put16(ring + 16u * k + 14u, next);
}

static void give(uint32_t q, uint32_t head)
{
    const uint32_t ring = (q == 0u) ? EVENTS : REQUESTS;

    put16(ring + AVAIL + 4u + 2u * (g_given[q] % NUM), head);
    put16(ring + AVAIL + 2u, ++g_given[q]);
}

static void driver(bool reset)
{
    if (reset) {
        reg(0x070u, 0u);
    }
    memset(g_ram, 0, sizeof(g_ram));
    reg(0x070u, 0xBu);
    for (uint32_t q = 0u; q < 2u; q++) {
        const uint32_t ring = RAM + ((q == 0u) ? EVENTS : REQUESTS);

        g_given[q] = 0u;
        reg(0x030u, q);
        reg(0x038u, NUM);
        reg(0x080u, ring);
        reg(0x090u, ring + AVAIL);
        reg(0x0A0u, ring + USED);
        reg(0x044u, 1u);
    }
    reg(0x070u, 0xFu);
}

static void events_wanted(unsigned n, uint32_t len)
{
    for (unsigned k = 0u; k < n; k++) {
        const uint32_t at = g_given[0] % NUM;

        desc(EVENTS, at, EVENT_AT + 16u * at, len, 2u, 0u);
        give(0u, at);
    }
    reg(0x050u, 0u);
}

static uint32_t events(void)
{
    return get16(EVENTS + USED + 2u);
}

/* The `k`th event is this one. */
static void was(uint32_t k, uint8_t kind, uint8_t speed, uint32_t tag,
                uint8_t setup)
{
    const uint32_t used = EVENTS + USED + 4u + 8u * (k % NUM);
    const uint8_t *const e = &g_ram[EVENT_AT + 16u * get32(used)];

    CHECK(k < events());
    CHECK_EQ(get32(used + 4u), 12u);
    CHECK_EQ(e[0], kind);
    CHECK_EQ(e[1], speed);
    CHECK_EQ(e[2] | (e[3] << 8), tag);
    for (unsigned n = 0u; n < 8u; n++) {
        CHECK_EQ(e[4u + n], (setup != 0u) ? setup + n : 0u);
    }
}

/* In slot k, of 8: `readable` bytes behind the header, and as many of room
 * behind the answer, which is not there yet. */
static void make(uint32_t k, uint8_t op, uint8_t ep, uint32_t tag, uint8_t arg,
                 uint32_t readable, uint32_t writable)
{
    const uint32_t to = TO_AT + k * SLOT, from = FROM_AT + k * SLOT;

    g_ram[to] = op;
    g_ram[to + 1u] = ep;
    put16(to + 2u, tag);
    put32(to + 4u, arg);
    memset(&g_ram[from], NOT_YET, SLOT);
    desc(REQUESTS, 2u * k, to, 8u + readable, 1u, 2u * k + 1u);
    desc(REQUESTS, 2u * k + 1u, from, 8u + writable, 2u, 0u);
}

static void ask(uint32_t k, uint8_t op, uint8_t ep, uint32_t tag, uint8_t arg,
                uint32_t readable, uint32_t writable)
{
    make(k, op, ep, tag, arg, readable, writable);
    give(1u, 2u * k);
    reg(0x050u, 1u);
}

static uint32_t status(uint32_t k)
{
    return g_ram[FROM_AT + k * SLOT];
}

static uint32_t length(uint32_t k)
{
    return get32(FROM_AT + k * SLOT + 4u);
}

static uint32_t answers(void)
{
    return get16(REQUESTS + USED + 2u);
}

/* The last answer given back was to slot k, and this long. */
static void last(uint32_t k, uint32_t len)
{
    const uint32_t at = REQUESTS + USED + 4u + 8u * ((answers() - 1u) % NUM);

    CHECK_EQ(get32(at), 2u * k);
    CHECK_EQ(get32(at + 4u), len);
}

/* One that is answered before the notification is over. */
static uint32_t now(uint8_t op, uint8_t ep, uint32_t tag, uint8_t arg)
{
    const uint32_t before = answers();

    ask(7u, op, ep, tag, arg, 7u, 0u);
    CHECK(answers() != before); /* and what it cancels is before it */
    last(7u, 8u);
    CHECK_EQ(length(7u), 0u);
    return status(7u);
}

static uint32_t open_with(const uint8_t d[7])
{
    memcpy(&g_ram[TO_AT + 7u * SLOT + 8u], d, 7u);
    return now(OPEN, 0u, 0u, 0u);
}

static uint32_t open_one(uint8_t ep, uint8_t kind, uint32_t packet)
{
    const uint8_t d[7] = {
        7u, 5u, ep, kind, (uint8_t)packet, (uint8_t)(packet >> 8), 9u};

    return open_with(d);
}

/* A driver, a PC, and the first two endpoints. */
static void set_up(void)
{
    g_hw = (__typeof__(g_hw)){0};
    driver(true);
    CHECK_EQ(now(CONNECT, 0u, 0u, 1u), OK);
    happens(EMU_USBD_RESET, EMU_USBD_FULL);
    emu_virtio_usbd_poll();
    CHECK_EQ(open_one(0x01u, 2u, 64u), OK);
    CHECK_EQ(open_one(0x81u, 2u, 64u), OK);
    /* And its tag: every one goes on from the last. */
    events_wanted(1u, 12u);
    emu_virtio_usbd_poll();
}

static uint32_t tag_now(void)
{
    const uint32_t used = EVENTS + USED + 4u + 8u * ((events() - 1u) % NUM);

    return get16(EVENT_AT + 16u * get32(used) + 2u);
}

/* ---- events --------------------------------------------------------- */

static void test_events(void)
{
    uint32_t tag;

    set_up();
    tag = tag_now();
    was(0u, EMU_USBD_RESET, EMU_USBD_FULL, tag, 0u);

    /* Each with its tag, and a SETUP's is the next one. */
    events_wanted(8u, 16u);
    happens(EMU_USBD_SETUP, 0x10u);
    happens(EMU_USBD_SUSPEND, 0u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 3u);
    was(1u, EMU_USBD_SETUP, 0u, tag + 1u, 0x10u);
    was(2u, EMU_USBD_SUSPEND, 0u, tag + 1u, 0u);
    happens(EMU_USBD_RESUME, 0u);
    happens(EMU_USBD_GONE, 0u);
    happens(EMU_USBD_RESET, EMU_USBD_HIGH);
    emu_virtio_usbd_poll();
    /* Nothing of what was before a reset, if nobody has been told of it. */
    CHECK_EQ(events(), 4u);
    was(3u, EMU_USBD_RESET, EMU_USBD_HIGH, tag + 3u, 0u);

    /* With nowhere to put them they wait, the last of each kind. */
    set_up();
    tag = tag_now();
    happens(EMU_USBD_SUSPEND, 0u);
    happens(EMU_USBD_SETUP, 0x20u);
    happens(EMU_USBD_RESUME, 0u);
    happens(EMU_USBD_SETUP, 0x30u);
    emu_virtio_usbd_poll();
    happens(EMU_USBD_SUSPEND, 0u);
    happens(EMU_USBD_SETUP, 0x40u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 1u);
    events_wanted(1u, 12u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 2u);
    was(1u, EMU_USBD_SUSPEND, 0u, tag + 2u, 0u);
    events_wanted(3u, 12u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 3u);
    was(2u, EMU_USBD_SETUP, 0u, tag + 3u, 0x40u);

    /* And all three there can be: a reset, asleep, a request. */
    set_up();
    tag = tag_now();
    happens(EMU_USBD_RESET, EMU_USBD_FULL);
    happens(EMU_USBD_SUSPEND, 0u);
    happens(EMU_USBD_SETUP, 0x50u);
    happens(EMU_USBD_RESUME, 0u);
    emu_virtio_usbd_poll();
    /* A buffer that is too small for one is given back, and it stays. */
    events_wanted(1u, 11u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 2u);
    CHECK_EQ(get32(EVENTS + USED + 4u + 8u + 4u), 0u);
    events_wanted(4u, 12u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 5u);
    was(2u, EMU_USBD_RESET, EMU_USBD_FULL, tag + 1u, 0u);
    was(3u, EMU_USBD_SETUP, 0u, tag + 2u, 0x50u);
    was(4u, EMU_USBD_RESUME, 0u, tag + 2u, 0u);

    /* The cable pulled out leaves nothing either. */
    happens(EMU_USBD_SETUP, 0x60u);
    happens(EMU_USBD_GONE, 0u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 6u);
    was(5u, EMU_USBD_GONE, 0u, tag + 4u, 0u);
}

/* ---- what is refused, and what is not ------------------------------- */

static void test_requests(void)
{
    static const struct {
        uint8_t ep, kind;
        uint16_t packet;
        uint8_t status;
    } k_open[] = {
        {0x06u, 2u, 64u, REFUSED}, /* two past the last, before there is 82 */
        {0x02u, 2u, 200u, OK},      {0x82u, 3u, 1u, OK},
        {0x83u, 2u, 601u, REFUSED}, {0x83u, 2u, 0u, REFUSED},
        {0x83u, 1u, 64u, REFUSED},  {0x83u, 0u, 64u, REFUSED},
        {0x04u, 2u, 64u, REFUSED},  {0x84u, 2u, 64u, REFUSED},
        {0x00u, 2u, 64u, REFUSED},  {0x80u, 2u, 64u, REFUSED},
        {0x10u, 2u, 64u, REFUSED},  {0x01u, 2u, 64u, REFUSED},
        {0x81u, 2u, 64u, REFUSED},
        /* Two more of a microframe are in bits that are no size. */
        {0x03u, 3u, 0x0840u, OK},
    };
    static const uint8_t k_no_endpoint[7] = {7u, 4u, 0x83u, 2u, 64u, 0u, 0u};
    static const uint8_t k_short[7] = {6u, 5u, 0x83u, 2u, 64u, 0u, 0u};
    uint32_t tag, n;

    set_up();
    CHECK(g_hw.connected);
    for (unsigned k = 0u; k < sizeof(k_open) / sizeof(k_open[0]); k++) {
        n = g_hw.opened;
        CHECK_EQ(open_one(k_open[k].ep, k_open[k].kind, k_open[k].packet),
                 k_open[k].status);
        CHECK_EQ(g_hw.opened, n + (k_open[k].status == OK));
    }
    CHECK_EQ(g_hw.desc[2], 0x03u); /* as it is in the guest's table */
    CHECK_EQ(g_hw.desc[6], 9u);
    CHECK_EQ(open_with(k_no_endpoint), REFUSED);
    CHECK_EQ(open_with(k_short), REFUSED);
    g_hw.no_open = true;
    CHECK_EQ(open_one(0x83u, 2u, 64u), REFUSED);
    g_hw.no_open = false;
    CHECK_EQ(open_one(0x83u, 2u, 64u), OK); /* refused was not open */

    /* One whose size is in both of its bytes. */
    set_up();
    CHECK_EQ(open_one(0x83u, 2u, 513u), OK);
    ask(0u, TRANSFER, 0x83u, 0u, 0u, 600u, 0u);
    CHECK_EQ(sent(0x83u), 513u);

    /* A descriptor of which the last byte is not there. */
    set_up();
    make(0u, OPEN, 0u, 0u, 0u, 6u, 0u);
    memcpy(&g_ram[TO_AT + 8u], (const uint8_t[]){7u, 5u, 2u, 2u, 64u, 0u}, 6u);
    n = g_hw.opened;
    give(1u, 0u);
    reg(0x050u, 1u);
    CHECK_EQ(status(0u), REFUSED);
    CHECK_EQ(g_hw.opened, n);

    /* No such request, and no such endpoint. */
    CHECK_EQ(now(0u, 0u, 0u, 0u), REFUSED);
    CHECK_EQ(now(7u, 0u, 0u, 0u), REFUSED);
    CHECK_EQ(now(STALL, 0x02u, 0u, 1u), REFUSED); /* not open */
    CHECK_EQ(now(STALL, 0x04u, 0u, 1u), REFUSED);
    CHECK_EQ(now(TRANSFER, 0x02u, 0u, 0u), REFUSED);
    CHECK_EQ(now(TRANSFER, 0x7Fu, 0u, 0u), REFUSED);

    /* A header cut short; and nowhere for an answer, which is then none. */
    make(0u, SET_ADDRESS, 0u, tag_now(), 9u, 0u, 0u);
    desc(REQUESTS, 0u, TO_AT, 7u, 1u, 1u);
    give(1u, 0u);
    reg(0x050u, 1u);
    CHECK_EQ(status(0u), REFUSED);
    n = answers();
    make(0u, SET_ADDRESS, 0u, tag_now(), 9u, 0u, 0u);
    desc(REQUESTS, 1u, FROM_AT, 7u, 2u, 0u);
    give(1u, 0u);
    reg(0x050u, 1u);
    CHECK_EQ(answers(), n + 1u);
    last(0u, 0u);
    CHECK_EQ(status(0u), NOT_YET);
    CHECK_EQ(g_hw.address, 0u);

    /* A queue of events has no requests in it. */
    reg(0x050u, 0u);
    CHECK_EQ(answers(), n + 1u);

    /* An address is the PC's seven bits. */
    tag = tag_now();
    CHECK_EQ(now(SET_ADDRESS, 0u, tag, 0x85u), OK);
    CHECK_EQ(g_hw.address, 5u);

    /* Everything shut, and open again. */
    n = g_hw.closed;
    CHECK_EQ(now(CLOSE_ALL, 0u, 0u, 0u), OK);
    CHECK_EQ(g_hw.closed, n + 1u);
    CHECK_EQ(now(TRANSFER, 0x81u, 0u, 0u), REFUSED);
    CHECK_EQ(open_one(0x81u, 2u, 64u), OK);
    /* As the PC's reset does, with no word to the controller. */
    happens(EMU_USBD_RESET, EMU_USBD_FULL);
    emu_virtio_usbd_poll();
    CHECK_EQ(g_hw.closed, n + 1u);
    CHECK_EQ(open_one(0x81u, 2u, 64u), OK);
    /* And the guest's own going away. */
    CHECK_EQ(now(CONNECT, 0u, 0u, 0u), OK);
    CHECK(!g_hw.connected);
    CHECK_EQ(g_hw.closed, n + 2u);
    CHECK_EQ(open_one(0x81u, 2u, 64u), OK);
}

/* ---- transfers ------------------------------------------------------ */

static void fill(uint32_t k, uint32_t len)
{
    for (uint32_t i = 0u; i < len; i++) {
        g_ram[TO_AT + k * SLOT + 8u + i] = (uint8_t)(i * 7u + k);
    }
}

static void test_to_the_pc(void)
{
    set_up();

    /* In pieces of three packets, which is what 200 bytes hold. */
    fill(0u, 500u);
    ask(0u, TRANSFER, 0x81u, 0u, 0u, 500u, 0u);
    for (uint32_t at = 0u; at < 500u; at += 192u) {
        const uint32_t piece = (500u - at < 192u) ? 500u - at : 192u;

        CHECK_EQ(status(0u), NOT_YET);
        CHECK(going(0x81u));
        CHECK_EQ(sent(0x81u), piece);
        for (uint32_t i = 0u; i < piece; i++) {
            CHECK_EQ(g_hw.buf[1][1][i], (uint8_t)((at + i) * 7u));
        }
        over(0x81u, piece, true);
        emu_virtio_usbd_poll();
    }
    CHECK_EQ(status(0u), OK);
    CHECK_EQ(length(0u), 0u);
    last(0u, 8u);
    CHECK(!going(0x81u));

    /* One byte; then three of them, one behind the other, and an empty one is
     * one. */
    fill(5u, 1u);
    ask(5u, TRANSFER, 0x81u, 0u, 0u, 1u, 0u);
    CHECK_EQ(g_hw.buf[1][1][0], 5u);
    over(0x81u, 1u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(5u), OK);
    fill(1u, 10u);
    fill(3u, 20u);
    ask(1u, TRANSFER, 0x81u, 0u, 0u, 10u, 0u);
    ask(2u, TRANSFER, 0x81u, 0u, 0u, 0u, 0u);
    ask(3u, TRANSFER, 0x81u, 0u, 0u, 20u, 0u);
    CHECK_EQ(sent(0x81u), 10u);
    over(0x81u, 10u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(1u), OK);
    CHECK_EQ(status(2u), NOT_YET);
    CHECK_EQ(sent(0x81u), 0u);
    over(0x81u, 0u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(2u), OK);
    CHECK_EQ(status(3u), NOT_YET);
    CHECK_EQ(sent(0x81u), 20u);
    CHECK_EQ(g_hw.buf[1][1][1], 7u + 3u);
    over(0x81u, 20u, false); /* and one that fails */
    emu_virtio_usbd_poll();
    CHECK_EQ(status(3u), FAILED);
    CHECK_EQ(length(3u), 0u);

    /* A controller that takes none: each fails, and none is left. */
    g_hw.no_xfer = true;
    ask(1u, TRANSFER, 0x81u, 0u, 0u, 10u, 0u);
    CHECK_EQ(status(1u), FAILED);
    g_hw.no_xfer = false;
    ask(1u, TRANSFER, 0x81u, 0u, 0u, 500u, 0u);
    ask(2u, TRANSFER, 0x81u, 0u, 0u, 10u, 0u);
    over(0x81u, 192u, true);
    g_hw.no_xfer = true;
    emu_virtio_usbd_poll();
    CHECK_EQ(status(1u), FAILED);
    CHECK_EQ(status(2u), FAILED);
    g_hw.no_xfer = false;

    /* Data in two places, as a guest's buffers are, one of them nowhere. */
    make(1u, TRANSFER, 0x81u, 0u, 0u, 0u, 0u);
    desc(REQUESTS, 2u, TO_AT + SLOT, 8u, 1u, 12u);
    desc(REQUESTS, 12u, TO_AT + 2u * SLOT, 5u, 1u, 13u);
    desc(REQUESTS, 13u, TO_AT + 3u * SLOT, 6u, 1u, 3u);
    memcpy(&g_ram[TO_AT + 2u * SLOT], "hello", 5u);
    memcpy(&g_ram[TO_AT + 3u * SLOT], " world", 6u);
    give(1u, 2u);
    reg(0x050u, 1u);
    CHECK_EQ(sent(0x81u), 11u);
    CHECK(memcmp(g_hw.buf[1][1], "hello world", 11u) == 0);
    over(0x81u, 11u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(1u), OK);
    make(1u, TRANSFER, 0x81u, 0u, 0u, 0u, 0u);
    desc(REQUESTS, 2u, TO_AT + SLOT, 8u, 1u, 12u);
    desc(REQUESTS, 13u, 0xF0000000u, 6u, 1u, 3u);
    give(1u, 2u);
    reg(0x050u, 1u);
    CHECK(!going(0x81u));
    CHECK_EQ(status(1u), FAILED);
}

static void test_from_the_pc(void)
{
    uint8_t *const hw = g_hw.buf[0][1];

    set_up();
    for (uint32_t i = 0u; i < ROOM; i++) {
        hw[i] = (uint8_t)(i * 5u);
    }

    /* Full, in pieces, and not one byte past what there is room for. */
    ask(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 300u);
    CHECK_EQ(sent(0x01u), 192u);
    over(0x01u, 192u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), NOT_YET);
    CHECK_EQ(sent(0x01u), 108u);
    over(0x01u, 999u, true); /* more than was asked for */
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), OK);
    CHECK_EQ(length(0u), 300u);
    last(0u, 308u);
    for (uint32_t i = 0u; i < 300u; i++) {
        CHECK_EQ(g_ram[FROM_AT + 8u + i],
                 (uint8_t)(((i < 192u) ? i : i - 192u) * 5u));
    }
    CHECK_EQ(g_ram[FROM_AT + 308u], NOT_YET);

    hw[0] = 0x77u;
    ask(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 300u);
    over(0x01u, 1u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(length(0u), 1u);
    CHECK_EQ(g_ram[FROM_AT + 8u], 0x77u);

    /* A short packet is the end: in the first piece, in the second, and an
     * empty one behind a whole number of them. */
    ask(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 500u);
    over(0x01u, 65u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), OK);
    CHECK_EQ(length(0u), 65u);
    ask(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 500u);
    over(0x01u, 192u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), NOT_YET);
    over(0x01u, 0u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), OK);
    CHECK_EQ(length(0u), 192u);

    /* What had come when it failed is said, and is there. */
    ask(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 500u);
    over(0x01u, 192u, true);
    emu_virtio_usbd_poll();
    over(0x01u, 3u, false);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), FAILED);
    CHECK_EQ(length(0u), 192u);
    last(0u, 200u);

    /* Two at once on two endpoints, and each one's end its own. */
    ask(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 64u);
    ask(1u, TRANSFER, 0x81u, 0u, 0u, 10u, 0u);
    ask(2u, TRANSFER, 0x01u, 0u, 0u, 0u, 32u);
    over(0x81u, 10u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), NOT_YET);
    CHECK_EQ(status(1u), OK);
    over(0x01u, 64u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), OK);
    CHECK_EQ(sent(0x01u), 32u);

    /* Nowhere in the guest to write it. */
    set_up();
    make(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 0u);
    desc(REQUESTS, 1u, FROM_AT, 8u, 3u, 12u);
    desc(REQUESTS, 12u, 0xF0000000u, 64u, 2u, 0u);
    give(1u, 0u);
    reg(0x050u, 1u);
    CHECK(going(0x01u));
    over(0x01u, 64u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), FAILED);
    CHECK_EQ(length(0u), 0u);

    /* The same buffer over and over, more than there are places for. */
    set_up();
    make(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 64u);
    for (unsigned k = 0u; k < 16u; k++) {
        give(1u, 0u);
        reg(0x050u, 1u);
        CHECK_EQ(status(0u), NOT_YET);
    }
    give(1u, 0u);
    reg(0x050u, 1u);
    CHECK_EQ(status(0u), REFUSED);
}

/* ---- what ends before its time -------------------------------------- */

static void test_cancelled(void)
{
    uint32_t tag, n;

    /* A request of the PC's: its two stages. */
    set_up();
    tag = tag_now();
    happens(EMU_USBD_SETUP, 0x10u);
    emu_virtio_usbd_poll();
    tag++;
    fill(0u, 100u);
    ask(0u, TRANSFER, 0x80u, tag, 0u, 100u, 0u);
    CHECK_EQ(sent(0x80u), 64u);
    over(0x80u, 64u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(sent(0x80u), 36u);
    over(0x80u, 36u, true);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), OK);
    ask(0u, TRANSFER, 0x00u, tag, 0u, 0u, 0u);
    CHECK_EQ(sent(0x00u), 0u);

    /* Another: what was going on for it, and not the rest. */
    ask(1u, TRANSFER, 0x01u, 0u, 0u, 0u, 64u);
    ask(2u, TRANSFER, 0x81u, 0u, 0u, 64u, 0u);
    g_hw.going[0][0] = false; /* as a controller does by itself */
    happens(EMU_USBD_SETUP, 0x20u);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), CANCELLED);
    CHECK_EQ(status(1u), NOT_YET);
    CHECK_EQ(status(2u), NOT_YET);

    /* An answer to the one before it, in the three ways there are. */
    n = g_hw.xfers;
    CHECK_EQ(now(TRANSFER, 0x80u, tag, 0u), CANCELLED);
    CHECK_EQ(now(STALL, 0x00u, tag, 1u), CANCELLED);
    CHECK_EQ(now(STALL, 0x80u, tag, 1u), CANCELLED);
    CHECK_EQ(now(SET_ADDRESS, 0x00u, tag, 3u), CANCELLED);
    CHECK_EQ(g_hw.xfers, n);
    CHECK(!g_hw.stalled[0][0] && !g_hw.stalled[1][0]);
    CHECK_EQ(g_hw.address, 0u);
    tag++;

    /* And one that the controller has and nobody has looked at yet: the answer
     * must not go to it. */
    happens(EMU_USBD_SETUP, 0x30u);
    CHECK_EQ(now(TRANSFER, 0x80u, tag, 0u), CANCELLED);
    CHECK_EQ(g_hw.xfers, n);
    tag++;
    ask(0u, TRANSFER, 0x80u, tag, 0u, 5u, 0u);
    CHECK(going(0x80u));

    /* A refusal is of the whole request, both ways. */
    CHECK_EQ(now(STALL, 0x00u, tag, 1u), OK);
    CHECK_EQ(status(0u), CANCELLED);
    CHECK(g_hw.stalled[0][0] && g_hw.stalled[1][0]);
    CHECK_EQ(now(STALL, 0x00u, tag, 0u), OK); /* the next SETUP's to end */
    CHECK(g_hw.stalled[0][0] && g_hw.stalled[1][0]);
    CHECK_EQ(status(1u), NOT_YET);

    /* A halt is of one endpoint, one way. */
    ask(3u, TRANSFER, 0x81u, 0u, 0u, 64u, 0u);
    CHECK_EQ(now(STALL, 0x81u, 0u, 1u), OK);
    CHECK(g_hw.stalled[1][1] && !g_hw.stalled[0][1]);
    CHECK_EQ(status(1u), NOT_YET);
    CHECK_EQ(status(2u), CANCELLED);
    CHECK_EQ(status(3u), CANCELLED);
    CHECK_EQ(now(STALL, 0x81u, 0u, 0u), OK);
    CHECK(!g_hw.stalled[1][1]);

    /* One that had ended when it was halted: its end is not the next one's. */
    ask(2u, TRANSFER, 0x81u, 0u, 0u, 64u, 0u);
    over(0x81u, 64u, true);
    make(3u, STALL, 0x81u, 0u, 1u, 0u, 0u);
    give(1u, 6u);
    make(4u, STALL, 0x81u, 0u, 0u, 0u, 0u);
    give(1u, 8u);
    make(5u, TRANSFER, 0x81u, 0u, 0u, 10u, 0u);
    give(1u, 10u);
    reg(0x050u, 1u);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(2u), OK);
    CHECK_EQ(status(5u), NOT_YET);
    CHECK(going(0x81u));

    /* And one that ends while it is being stopped, in each way that stops it: the
     * next on its endpoint is still on its way. */
    for (unsigned k = 0u; k < 4u; k++) {
        const uint8_t ep = (k == 1u) ? 0x80u : 0x81u;

        set_up();
        tag = tag_now();
        ask(0u, TRANSFER, ep, tag, 0u, 5u, 0u);
        g_hw.late = true;
        switch (k) {
        case 0u:
        case 1u:
            CHECK_EQ(now(STALL, ep, tag, 1u), OK);
            break;
        case 2u:
            CHECK_EQ(now(CLOSE_ALL, 0u, 0u, 0u), OK);
            break;
        default:
            CHECK_EQ(now(CONNECT, 0u, 0u, 0u), OK);
            break;
        }
        CHECK_EQ(status(0u), CANCELLED);
        CHECK_EQ(g_hw.nev, 0u);
        if (k >= 2u) {
            CHECK_EQ(open_one(ep, 2u, 64u), OK);
        }
        ask(1u, TRANSFER, ep, tag, 0u, 5u, 0u);
        emu_virtio_usbd_poll();
        CHECK_EQ(status(1u), NOT_YET);
    }

    /* Every endpoint shut; a reset; the cable; the guest gone. */
    for (unsigned k = 0u; k < 4u; k++) {
        set_up();
        tag = tag_now();
        ask(0u, TRANSFER, 0x80u, tag, 0u, 5u, 0u);
        ask(1u, TRANSFER, 0x01u, 0u, 0u, 0u, 64u);
        ask(2u, TRANSFER, 0x81u, 0u, 0u, 64u, 0u);
        switch (k) {
        case 0u:
            CHECK_EQ(now(CLOSE_ALL, 0u, 0u, 0u), OK);
            break;
        case 1u:
            happens(EMU_USBD_RESET, EMU_USBD_FULL);
            break;
        case 2u:
            happens(EMU_USBD_GONE, 0u);
            break;
        default:
            CHECK_EQ(now(CONNECT, 0u, 0u, 0u), OK);
            break;
        }
        emu_virtio_usbd_poll();
        CHECK_EQ(status(0u), (k == 0u) ? NOT_YET : CANCELLED);
        CHECK_EQ(status(1u), CANCELLED);
        CHECK_EQ(status(2u), CANCELLED);
        if (k == 0u) { /* which is on the control endpoint's business */
            over(0x80u, 5u, true);
            emu_virtio_usbd_poll();
            CHECK_EQ(status(0u), OK);
        } else {
            CHECK_EQ(now(TRANSFER, 0x81u, 0u, 0u), REFUSED);
        }
    }

    /* The end of nothing, of what a reset ended, and of an endpoint that there
     * is not. */
    set_up();
    ask(0u, TRANSFER, 0x81u, 0u, 0u, 64u, 0u);
    happens(EMU_USBD_RESET, EMU_USBD_FULL);
    emu_virtio_usbd_poll();
    CHECK_EQ(status(0u), CANCELLED);
    n = answers();
    g_hw.ev[g_hw.nev++] = (emu_usbd_event_t){
        .kind = EMU_USBD_DONE, .ep = 0x81u, .ok = true};
    g_hw.ev[g_hw.nev++] = (emu_usbd_event_t){
        .kind = EMU_USBD_DONE, .ep = 0x8Fu, .ok = true};
    emu_virtio_usbd_poll();
    CHECK_EQ(answers(), n);
}

/* The driver's reset, which is a reload's too: the queues are the last guest's,
 * and nothing is written to them any more. */
static void test_reset(void)
{
    static uint8_t before[SIZE];

    set_up();
    events_wanted(4u, 12u);
    ask(0u, TRANSFER, 0x01u, 0u, 0u, 0u, 64u);
    over(0x01u, 64u, true);
    happens(EMU_USBD_SETUP, 0x10u);
    memcpy(before, g_ram, SIZE);
    reg(0x070u, 0u);
    CHECK(!g_hw.connected);
    CHECK_EQ(g_hw.closed, 2u); /* set_up's own, and this */
    CHECK_EQ(g_hw.nev, 0u);
    emu_virtio_usbd_poll();
    CHECK(memcmp(before, g_ram, SIZE) == 0);

    /* Nor is one that waited told to the next. */
    driver(true);
    events_wanted(4u, 12u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 0u);
    CHECK_EQ(now(TRANSFER, 0x81u, 0u, 0u), REFUSED);
    CHECK_EQ(now(CLOSE_ALL, 0u, 0u, 0u), OK);
    CHECK_EQ(answers(), 2u); /* nobody else's is cancelled by it */
    set_up();
    happens(EMU_USBD_SETUP, 0x10u);
    emu_virtio_usbd_poll(); /* looked at, and nowhere to say it */
    driver(true);
    events_wanted(4u, 12u);
    emu_virtio_usbd_poll();
    CHECK_EQ(events(), 0u);
}

void test_virtio_usbd(emu_bus_t *bus)
{
    const char *why = NULL;
    uint32_t v = 0u;

    g_bus = bus;
    emu_virtio_usbd_poll(); /* before there is one */
    if (!emu_bus_add_ram(bus, "usb", RAM, g_ram, sizeof(g_ram))) {
        CHECK(false);
        return;
    }
    g_hw.why = "no cable";
    CHECK(!emu_virtio_add_usbd(DEV, 5, &k_hw, &why));
    CHECK(why == g_hw.why);
    g_hw.why = NULL;
    if (!emu_virtio_add_usbd(DEV, 5, &k_hw, &why)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(emu_bus_read(bus, DEV + 0x008u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 65535u);
    CHECK_EQ(emu_bus_read(bus, DEV + 0x100u, 4u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, EMU_USBD_ENDPOINTS | (EMU_USBD_HIGH << 8) | (64u << 16));

    /* A driver that does not reset it first. */
    g_hw = (__typeof__(g_hw)){0};
    driver(false);
    ask(0u, TRANSFER, 0x80u, 0u, 0u, 5u, 0u);
    CHECK(going(0x80u));

    /* Tags that are more than a byte. */
    set_up();
    for (unsigned k = 0u; k < 300u; k++) {
        happens(EMU_USBD_SETUP, 0x10u);
        emu_virtio_usbd_poll();
    }
    test_events();
    test_requests();
    test_to_the_pc();
    test_from_the_pc();
    test_cancelled();
    test_reset();
    reg(0x070u, 0u);
}
#endif /* EMU_HAVE_VIRTIO */
