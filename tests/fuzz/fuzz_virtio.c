/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_virtio.c - virtio devices, driven by a guest that writes anything.
 *
 * A guest's virtio driver hands the devices descriptor tables and rings
 * in its own memory, and TinyEMU's devices (third_party/tinyemu, through
 * src/emu/virtio/) follow them: addresses, lengths, flags and `next`
 * links are all the guest's. This is that guest, written by the fuzzer:
 * it programs each device's virtio-mmio registers, sets up queues, writes
 * descriptors and rings into guest RAM, posts buffers and notifies, and
 * sends key and mouse events -- on a console, a read-only disk, a
 * loopback network interface, a keyboard and a mouse.
 *
 * Held to ASan and UBSan -- a device reaching past guest RAM into the
 * host's memory is the failure that matters -- and to libFuzzer's
 * timeout: a device that follows a chain for ever hangs the emulator.
 * Guest RAM ends at an address no page or word boundary falls on, as
 * `--ram` allows.
 *
 * Not here: virtio-9p, which carries out a guest's file operations on a
 * host directory; fuzzing it is fuzzing the host's filesystem.
 *
 * The devices are made once and reset before each input the way a
 * driver resets one, by writing 0 to Status; the loopback's and the
 * input devices' queues are drained by that reset too.
 *
 * FUZZ_BOARD=1 is the same guest with what a board has (fuzz-virtio-board): a
 * network over frames of the platform's, and the USB device over a controller.
 * Both are played here, and the controller looks at what it is asked: nothing on
 * an endpoint that is not open, nothing longer than its buffer, and no transfer
 * where one is going on. A run ends with an abort where it is.
 *
 * FUZZ_STATS=1 prints what the run covered at exit.
 */

#include "emu/emu_bus.h"
#include "emu/emu_usbd.h"
#include "emu/emu_virtio.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RAM_BASE 0x80000000u
#define RAM_SIZE 0xF9FEu /* ends on no word and no page */
#define DEV_BASE 0x10001000u
#define DEV_STRIDE 0x1000u
#ifndef FUZZ_BOARD
#define FUZZ_BOARD 0
#endif
#if FUZZ_BOARD
#define NDEV 2u
#define NOPS 10u
#define NAME "fuzz-virtio-board"
#else
#define NDEV 5u
#define NOPS 8u
#define NAME "fuzz-virtio"
#endif

/* virtio-mmio, version 2. */
#define R_DEV_FEAT_SEL 0x014u
#define R_DRV_FEAT 0x020u
#define R_DRV_FEAT_SEL 0x024u
#define R_QUEUE_SEL 0x030u
#define R_QUEUE_NUM 0x038u
#define R_QUEUE_READY 0x044u
#define R_QUEUE_NOTIFY 0x050u
#define R_INT_ACK 0x064u
#define R_STATUS 0x070u
#define R_DESC_LO 0x080u
#define R_AVAIL_LO 0x090u
#define R_USED_LO 0x0A0u

static uint8_t *g_ram;
static emu_bus_t g_bus;

static struct {
    uint64_t inputs, mmio, queues, posts, chains, keys, irqs;
    uint64_t frames, happened, opened, pieces, ended;
} g_st;

static void stats_at_exit(void)
{
    fprintf(stderr,
            NAME ": %llu inputs, %llu register writes, %llu queues "
            "set up, %llu buffers posted (%llu with a chain), %llu input "
            "events, %llu interrupts raised\n",
            (unsigned long long)g_st.inputs, (unsigned long long)g_st.mmio,
            (unsigned long long)g_st.queues, (unsigned long long)g_st.posts,
            (unsigned long long)g_st.chains, (unsigned long long)g_st.keys,
            (unsigned long long)g_st.irqs);
    if (FUZZ_BOARD) {
        fprintf(stderr,
                NAME ": %llu frames out, %llu things on the bus, %llu endpoints "
                     "opened, %llu pieces of transfers, %llu ended\n",
                (unsigned long long)g_st.frames,
                (unsigned long long)g_st.happened,
                (unsigned long long)g_st.opened,
                (unsigned long long)g_st.pieces,
                (unsigned long long)g_st.ended);
    }
}

static void irq(void *ctx, int num, int level)
{
    (void)ctx;
    (void)num;
    g_st.irqs += level != 0;
}

typedef struct {
    const uint8_t *p;
    size_t n;
} in_t;

static uint32_t take(in_t *in, unsigned bytes)
{
    uint32_t v = 0u;

    for (unsigned i = 0u; i < bytes; i++) {
        v |= (uint32_t)(in->n != 0u ? (in->n--, *in->p++) : 0u) << (8u * i);
    }
    return v;
}

static void reg(unsigned dev, uint32_t off, uint32_t v)
{
    g_st.mmio++;
    (void)emu_bus_write(&g_bus, DEV_BASE + dev * DEV_STRIDE + off, 4u, v);
}

static void ram_put(uint32_t off, const void *src, uint32_t n)
{
    if (off < RAM_SIZE) {
        memcpy(g_ram + off, src, (n < RAM_SIZE - off) ? n : RAM_SIZE - off);
    }
}

static void put16(uint32_t off, uint16_t v)
{
    ram_put(off, &v, 2u);
}

/* A guest address: mostly in RAM, near its end often, sometimes not. */
static uint32_t pick_addr(in_t *in)
{
    const uint32_t sel = take(in, 1u);

    switch (sel % 4u) {
    case 0u:
        return RAM_BASE + take(in, 2u) % RAM_SIZE;
    case 1u:
        return RAM_BASE + RAM_SIZE - (take(in, 1u) % 64u);
    case 2u:
        return RAM_BASE + (take(in, 2u) & ~0xFu);
    default:
        return take(in, 4u);
    }
}

#if FUZZ_BOARD
/* ---- a board's hardware ---------------------------------------------- */

static uint8_t *g_frame[2]; /* out, in: a frame each, and ASan behind it */
static uint32_t g_here_len;
static unsigned g_room, g_here;

static uint8_t *wire_tx(void)
{
    return (g_room != 0u) ? g_frame[0] : NULL;
}

static void wire_tx_send(uint32_t len)
{
    if (len > EMU_VIRTIO_FRAME || g_room == 0u) {
        abort();
    }
    g_room--;
    g_st.frames++;
}

static const uint8_t *wire_rx(uint32_t *len)
{
    *len = g_here_len;
    return (g_here != 0u) ? g_frame[1] : NULL;
}

static void wire_rx_done(void)
{
    g_here--;
}

static const emu_virtio_wire_t k_wire = {
    .mac = {2, 0, 0, 0, 0, 1},
    .tx = wire_tx,
    .tx_send = wire_tx_send,
    .rx = wire_rx,
    .rx_done = wire_rx_done,
};

#define HW_BUFFER 512u
#define HW_EVENTS 16u

static struct {
    uint8_t *buf[2][EMU_USBD_ENDPOINTS];
    bool open[2][EMU_USBD_ENDPOINTS];
    bool going[2][EMU_USBD_ENDPOINTS];
    uint32_t len[2][EMU_USBD_ENDPOINTS];
    bool late; /* what is stopped had just ended */
    emu_usbd_event_t ev[HW_EVENTS];
    unsigned nev;
} g_hw;

static void hw_say(emu_usbd_event_t e)
{
    if (g_hw.nev < HW_EVENTS) {
        g_hw.ev[g_hw.nev++] = e;
    }
}

static void hw_over(unsigned in, unsigned k, uint32_t len, bool ok)
{
    g_hw.going[in][k] = false;
    g_st.ended++;
    hw_say((emu_usbd_event_t){.kind = EMU_USBD_DONE,
                              .ep = (uint8_t)(in << 7 | k),
                              .ok = ok,
                              .len = len});
}

static void hw_stop(unsigned in, unsigned k)
{
    if (g_hw.going[in][k] && g_hw.late) {
        hw_over(in, k, g_hw.len[in][k], true);
    }
    g_hw.going[in][k] = false;
}

static void hw_close_all(void)
{
    for (unsigned k = 1u; k < EMU_USBD_ENDPOINTS; k++) {
        for (unsigned in = 0u; in < 2u; in++) {
            hw_stop(in, k);
            g_hw.open[in][k] = false;
        }
    }
}

static const char *hw_init(void)
{
    /* No malloc of a whole number of packets hides what is behind it. */
    for (unsigned k = 0u; k < EMU_USBD_ENDPOINTS; k++) {
        for (unsigned in = 0u; in < 2u; in++) {
            g_hw.buf[in][k] =
                calloc(1u, (k == 0u) ? EMU_USBD_EP0_PACKET : HW_BUFFER);
            if (g_hw.buf[in][k] == NULL) {
                return "no memory";
            }
        }
    }
    g_hw.open[0][0] = g_hw.open[1][0] = true;
    return NULL;
}

static void hw_connect(bool on)
{
    (void)on;
}

static void hw_set_address(uint8_t address)
{
    if (address > 127u) {
        abort();
    }
}

static bool hw_open(const uint8_t desc[7])
{
    const unsigned in = desc[2] >> 7, k = desc[2] & 0xFu;
    const uint32_t packet = desc[4] | ((desc[5] & 7u) << 8);

    if (k == 0u || k >= EMU_USBD_ENDPOINTS || g_hw.open[in][k] ||
        packet == 0u || packet > HW_BUFFER || (desc[3] & 3u) < 2u) {
        abort();
    }
    if (packet == 13u) {
        return false; /* of which this one has not got any */
    }
    g_hw.open[in][k] = true;
    g_st.opened++;
    return true;
}

static void hw_stall(uint8_t ep, bool on)
{
    if (!g_hw.open[ep >> 7][ep & 0xFu]) {
        abort();
    }
    if (on) {
        hw_stop(ep >> 7, ep & 0xFu);
    }
}

static uint8_t *hw_buffer(uint8_t ep, uint32_t *size)
{
    *size = ((ep & 0xFu) == 0u) ? EMU_USBD_EP0_PACKET : HW_BUFFER;
    return g_hw.buf[ep >> 7][ep & 0xFu];
}

static bool hw_xfer(uint8_t ep, uint32_t len)
{
    const unsigned in = ep >> 7, k = ep & 0xFu;

    if (!g_hw.open[in][k] || g_hw.going[in][k] ||
        len > ((k == 0u) ? EMU_USBD_EP0_PACKET : HW_BUFFER)) {
        abort();
    }
    if (in != 0u && len != 0u && g_hw.buf[in][k][0] == 0xA5u) {
        return false;
    }
    g_hw.going[in][k] = true;
    g_hw.len[in][k] = len;
    g_st.pieces++;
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
    .speed = EMU_USBD_FULL,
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

/* Something on one of the two wires. */
static void outside(in_t *in)
{
    const uint32_t what = take(in, 1u);
    emu_usbd_event_t e = {.kind = (emu_usbd_kind_t)(what % 8u)};

    g_st.happened++;
    switch (what % 8u) {
    case EMU_USBD_RESET:
    case EMU_USBD_GONE:
        /* An endpoint is shut by it, and no word said of what was going on. */
        e.speed = (uint8_t)(1u + (what >> 7));
        g_hw.going[0][0] = g_hw.going[1][0] = false;
        g_hw.late = false;
        hw_close_all();
        hw_say(e);
        break;
    case EMU_USBD_SETUP:
        for (unsigned k = 0u; k < 8u; k++) {
            e.setup[k] = (uint8_t)take(in, 1u);
        }
        g_hw.going[0][0] = g_hw.going[1][0] = false;
        hw_say(e);
        break;
    case EMU_USBD_SUSPEND:
    case EMU_USBD_RESUME:
        hw_say(e);
        break;
    case EMU_USBD_DONE: {
        const unsigned way = what >> 7;
        const uint32_t which = take(in, 1u);

        for (unsigned k = 0u; k < EMU_USBD_ENDPOINTS; k++) {
            const unsigned n = (which + k) % EMU_USBD_ENDPOINTS;
            const uint32_t all = g_hw.len[way][n];

            if (g_hw.going[way][n]) {
                const bool whole = (which & 0x10u) == 0u || way != 0u;
                const uint32_t some = whole ? all : take(in, 2u) % (all + 1u);

                if (way == 0u) {
                    memset(g_hw.buf[0][n], (int)which, some);
                }
                hw_over(way, n, some, (which & 0x60u) != 0x60u);
                break;
            }
        }
        break;
    }
    case 0u:
        g_hw.late = (what & 0x80u) != 0u;
        break;
    default:
        g_room = (what >> 3) & 7u;
        g_here = what >> 6;
        g_here_len = take(in, 2u) % (EMU_VIRTIO_FRAME + 1u);
        break;
    }
}
#endif /* FUZZ_BOARD */

/* Each queue's rings, as the fuzzer last set them, so a post can find
 * them; nothing stops the input from moving them meanwhile. */
static struct {
    uint32_t num, desc, avail, used;
    uint16_t idx;
} g_q[NDEV][2];

#if FUZZ_BOARD
static uint32_t ram16(uint32_t addr)
{
    const uint32_t at = addr - RAM_BASE;

    return (at < RAM_SIZE - 1u) ? g_ram[at] | (uint32_t)g_ram[at + 1u] << 8 : 0u;
}

/* Of the last event that the guest has: what an answer to the PC is marked
 * with, and no random number is. */
static uint32_t last_tag(void)
{
    const uint32_t num = g_q[1][0].num != 0u ? g_q[1][0].num : 1u;
    const uint32_t last = (ram16(g_q[1][0].used + 2u) - 1u) % num;
    const uint32_t d =
        g_q[1][0].desc + 16u * ram16(g_q[1][0].used + 4u + 8u * last);

    return ram16((ram16(d) | ram16(d + 2u) << 16) + 2u);
}
#endif

static void reset_devices(void)
{
    for (unsigned d = 0u; d < NDEV; d++) {
        reg(d, R_STATUS, 0u);
    }
#if FUZZ_BOARD
    g_room = g_here = 0u;
    g_hw.late = false;
    for (unsigned in = 0u; in < 2u; in++) {
        for (unsigned k = 0u; k < EMU_USBD_ENDPOINTS; k++) {
            g_hw.going[in][k] = false;
            memset(g_hw.buf[in][k], 0, 64u);
        }
    }
    emu_virtio_usbd_poll();
    if (g_hw.nev != 0u) {
        abort(); /* which a reset hears, and a poll */
    }
#endif
    memset(g_ram, 0, RAM_SIZE);
    memset(g_q, 0, sizeof(g_q));
}

static void event(in_t *in)
{
    const uint32_t op = take(in, 1u) % NOPS;
    const unsigned d = take(in, 1u) % NDEV;
    const unsigned q = take(in, 1u) % 2u;

    switch (op) {
    case 0u: { /* any register, any value */
        static const uint32_t regs[] = {
            R_DEV_FEAT_SEL, R_DRV_FEAT, R_DRV_FEAT_SEL, R_QUEUE_SEL,
            R_QUEUE_NUM,    R_QUEUE_READY, R_QUEUE_NOTIFY, R_INT_ACK,
            R_STATUS,       R_DESC_LO,  R_AVAIL_LO,     R_USED_LO,
        };
        const uint32_t r = take(in, 1u);
        const uint32_t off =
            (r < 0xC0u) ? regs[r % (sizeof(regs) / sizeof(regs[0]))] : r * 4u;

        reg(d, off, (take(in, 1u) & 1u) ? pick_addr(in) : take(in, 4u));
        break;
    }
    case 1u: { /* a queue, set up as a driver would */
        const uint32_t num = 1u << (take(in, 1u) % 9u);

        g_q[d][q].num = (take(in, 1u) == 0xFFu) ? take(in, 2u) : num;
        g_q[d][q].desc = pick_addr(in) & ~15u;
        g_q[d][q].avail = pick_addr(in) & ~1u;
        g_q[d][q].used = pick_addr(in) & ~3u;
        g_q[d][q].idx = 0u;
        reg(d, R_STATUS, 0xBu); /* ACKNOWLEDGE | DRIVER | FEATURES_OK */
        reg(d, R_QUEUE_SEL, q);
        reg(d, R_QUEUE_NUM, g_q[d][q].num);
        reg(d, R_DESC_LO, g_q[d][q].desc);
        reg(d, R_AVAIL_LO, g_q[d][q].avail);
        reg(d, R_USED_LO, g_q[d][q].used);
        reg(d, R_QUEUE_READY, 1u);
        reg(d, R_STATUS, 0xFu); /* and DRIVER_OK */
        g_st.queues++;
        break;
    }
    case 2u:
    case 3u: { /* a descriptor */
        const uint32_t i = take(in, 1u);
        uint8_t desc[16];
        uint32_t a = pick_addr(in);
        const uint32_t len = (take(in, 1u) & 1u) ? take(in, 4u) : take(in, 2u);
        const uint16_t flags = (uint16_t)(take(in, 1u) & 7u);
        const uint16_t next = (uint16_t)take(in, 1u);

        memcpy(desc, &a, 4u);
        memset(desc + 4, 0, 4u);
        memcpy(desc + 8, &len, 4u);
        memcpy(desc + 12, &flags, 2u);
        memcpy(desc + 14, &next, 2u);
        ram_put(g_q[d][q].desc - RAM_BASE + i * 16u, desc, 16u);
        g_st.chains += (flags & 1u) != 0u;
        break;
    }
    case 4u: { /* post a chain's head and notify */
        const uint32_t num = g_q[d][q].num != 0u ? g_q[d][q].num : 1u;
        const uint32_t a = g_q[d][q].avail - RAM_BASE;

        put16(a + 4u + (g_q[d][q].idx % num) * 2u, (uint16_t)take(in, 1u));
        g_q[d][q].idx++;
        put16(a + 2u, g_q[d][q].idx);
        reg(d, R_QUEUE_NOTIFY, q);
        g_st.posts++;
        break;
    }
    case 5u: { /* bytes into guest RAM: a request header, data */
        uint8_t buf[64];
        const uint32_t off = take(in, 2u) % RAM_SIZE;
        const uint32_t n = take(in, 1u) % sizeof(buf);

        for (uint32_t i = 0u; i < n; i++) {
            buf[i] = (uint8_t)take(in, 1u);
        }
        ram_put(off, buf, n);
        break;
    }
#if FUZZ_BOARD
    case 6u:
        outside(in);
        break;
    case 8u: /* a whole request to the USB device, as a driver would */
    case 9u: {
        /* In 4 KiB of its own: the header, its data, and the answer. */
        const uint32_t i = (take(in, 1u) % 8u) * 2u;
        const uint32_t to = 0x8000u + i * 0x100u;
        const uint32_t num = g_q[1][1].num != 0u ? g_q[1][1].num : 1u;
        const uint32_t a = g_q[1][1].avail - RAM_BASE;
        const uint32_t tag = last_tag();
        uint8_t h[15];
        uint32_t d[8] = {0};

        h[0] = (uint8_t)(take(in, 1u) % 8u);
        h[1] = (uint8_t)take(in, 1u);
        h[2] = (uint8_t)tag;
        h[3] = (uint8_t)(tag >> 8);
        h[4] = (uint8_t)take(in, 1u);
        memset(&h[5], 0, 3u);
        for (unsigned k = 8u; k < 15u; k++) {
            h[k] = (h[0] == 3u || h[0] == 6u) ? (uint8_t)take(in, 1u) : 0u;
        }
        ram_put(to, h, sizeof(h));
        d[0] = RAM_BASE + to;
        d[2] = 8u + ((h[0] == 6u) ? take(in, 2u) % 0x500u : 7u);
        d[3] = 1u | (i + 1u) << 16;
        d[4] = RAM_BASE + to + 0x100u;
        d[6] = 8u + ((h[0] == 6u) ? take(in, 2u) % 0x500u : 0u);
        d[7] = 2u;
        ram_put(g_q[1][1].desc - RAM_BASE + i * 16u, d, sizeof(d));
        put16(a + 4u + (g_q[1][1].idx % num) * 2u, (uint16_t)i);
        g_q[1][1].idx++;
        put16(a + 2u, g_q[1][1].idx);
        reg(1u, R_QUEUE_NOTIFY, 1u);
        g_st.posts++;
        g_st.chains++;
        break;
    }
#else
    case 6u:
        g_st.keys++;
        if (take(in, 1u) & 1u) {
            emu_virtio_key_event(take(in, 1u) & 1u, (uint16_t)take(in, 2u));
        } else {
            emu_virtio_mouse_event((int8_t)take(in, 1u), (int8_t)take(in, 1u),
                                   (int8_t)take(in, 1u), take(in, 1u));
        }
        break;
#endif
    default:
        emu_virtio_net_poll();
        emu_virtio_usbd_poll();
        reg(d, R_INT_ACK, take(in, 1u));
        break;
    }
}

#if FUZZ_BOARD
static bool setup(void)
{
    const char *why;

    g_ram = malloc(RAM_SIZE);
    g_frame[0] = calloc(1u, EMU_VIRTIO_FRAME);
    g_frame[1] = calloc(1u, EMU_VIRTIO_FRAME);
    emu_bus_init(&g_bus);
    return g_ram != NULL && g_frame[0] != NULL && g_frame[1] != NULL &&
           emu_bus_add_ram(&g_bus, "ram", RAM_BASE, g_ram, RAM_SIZE) &&
           emu_virtio_init(&g_bus, irq, NULL) &&
           emu_virtio_add_net_wire(DEV_BASE, 1, &k_wire) &&
           emu_virtio_add_usbd(DEV_BASE + DEV_STRIDE, 2, &k_hw, &why);
}
#else
static bool setup(void)
{
    char disk[] = "/tmp/fuzz-virtio-disk-XXXXXX";
    static uint8_t zeros[8192];
    const int fd = mkstemp(disk);

    if (fd < 0 || write(fd, zeros, sizeof(zeros)) != (ssize_t)sizeof(zeros)) {
        return false;
    }
    (void)close(fd);

    /* Exactly RAM_SIZE on the heap, so a byte past it is ASan's. */
    g_ram = malloc(RAM_SIZE);
    if (g_ram == NULL) {
        return false;
    }
    emu_bus_init(&g_bus);
    if (!emu_bus_add_ram(&g_bus, "ram", RAM_BASE, g_ram, RAM_SIZE) ||
        !emu_virtio_init(&g_bus, irq, NULL) ||
        !emu_virtio_add_console(DEV_BASE, 1) ||
        !emu_virtio_add_block(DEV_BASE + DEV_STRIDE, 2, disk, false) ||
        !emu_virtio_add_net(DEV_BASE + 2u * DEV_STRIDE, 3, "loop") ||
        !emu_virtio_add_keyboard(DEV_BASE + 3u * DEV_STRIDE, 4) ||
        !emu_virtio_add_mouse(DEV_BASE + 4u * DEV_STRIDE, 5)) {
        return false;
    }
    /* Opened, so the name can go; the device keeps its descriptor. */
    (void)unlink(disk);
    /* The console's output is the guest's, and there is a lot of it. */
    if (freopen("/dev/null", "w", stdout) == NULL) {
        return false;
    }
    return true;
}
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static bool once;
    in_t in = {data, size};

    if (!once) {
        once = true;
        if (!setup()) {
            fprintf(stderr, NAME ": could not set the devices up\n");
            abort();
        }
        if (getenv("FUZZ_STATS") != NULL) {
            atexit(stats_at_exit);
        }
    }
    g_st.inputs++;
    reset_devices();
    while (in.n != 0u) {
        event(&in);
    }
    return 0;
}
