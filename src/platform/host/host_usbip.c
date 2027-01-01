/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_usbip.c - the host's USB connector, for the guest's virtio-usb device:
 * a bus over TCP, as USB/IP has it (the kernel's Documentation/usb/
 * usbip_protocol.rst), on the local interface alone.
 *
 * Two things in one file, the PC's controller and its network end. The first
 * is emu_usbd_ops_t from the other side: it resets the device, asks for its
 * descriptors and gives it an address, which a server has to have done before
 * it can say what it exports, and then makes of each of the client's requests
 * the packets that a cable would carry -- so that a transfer ends with a short
 * one, an answer that never comes is waited for, and a guest that is wrong in
 * any of that is wrong here as on a board. The second says it over a socket:
 * "usbip attach -r localhost -b 1-1" has the device in the kernel of this PC,
 * as root; scripts/vusb-check.py is a client that needs to be nobody.
 */
#include "board.h"
#include "board_api.h"
#include "emu/emu_usbd.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* The device's side: what the guest's transfers wait for               */
/* ------------------------------------------------------------------ */

#define BUFFER 4096u

typedef struct {
    uint8_t buf[BUFFER];
    uint32_t len, done;
    uint16_t packet; /* 0: closed */
    bool going;
    bool halted;
} pipe_t;

static pipe_t g_pipe[2][EMU_USBD_ENDPOINTS]; /* [in][endpoint] */
static bool g_connected; /* the guest's pull-up */
static emu_usbd_speed_t g_speed = EMU_USBD_HIGH;

#define MAX_EVENTS 64u
static emu_usbd_event_t g_events[MAX_EVENTS];
static unsigned g_head, g_tail;

static pipe_t *pipe_of(uint8_t ep)
{
    return &g_pipe[(ep & EMU_USBD_IN) != 0u][ep & 0xFu];
}

static void say(emu_usbd_event_t e)
{
    /* One for each transfer and a few of the bus: it does not fill. */
    g_events[g_tail++ % MAX_EVENTS] = e;
}

static void pipe_done(uint8_t ep, bool ok)
{
    pipe_t *const p = pipe_of(ep);

    p->going = false;
    say((emu_usbd_event_t){
        .kind = EMU_USBD_DONE, .ep = ep, .ok = ok, .len = p->done});
}

/* ------------------------------------------------------------------ */
/* The PC's side: requests, and the packets that they are made of       */
/* ------------------------------------------------------------------ */

#define EPIPE_ 32 /* Linux's numbers, which are the protocol's */
#define ECONNRESET_ 104
#define EOVERFLOW_ 75
#define ENOENT_ 2

#define MAX_REQUEST (1u << 20)
#define MAX_REQUESTS 256u

typedef enum { SETUP, DATA, STATUS } stage_t;

typedef struct request {
    struct request *next;
    uint32_t seq;
    uint8_t ep; /* its address */
    stage_t stage;
    bool ours;      /* of the enumeration, and nobody's out there */
    bool last_zero; /* ends with an empty packet where its length is whole ones */
    uint8_t setup[8];
    uint32_t len, done;
    uint8_t data[];
} request_t;

static request_t *g_requests; /* oldest first */
static unsigned g_nrequests;
static request_t *g_filling; /* one whose data is still on its way here */

static void finished(request_t *r, int status); /* and takes it away */

static request_t *request_new(uint8_t ep, uint32_t len)
{
    request_t *const r = calloc(1u, sizeof(*r) + len);
    request_t **at = &g_requests;

    if (r == NULL) {
        return NULL;
    }
    r->ep = ep;
    r->len = len;
    while (*at != NULL) {
        at = &(*at)->next;
    }
    *at = r;
    g_nrequests++;
    return r;
}

static void request_drop(request_t *r)
{
    for (request_t **at = &g_requests; *at != NULL; at = &(*at)->next) {
        if (*at == r) {
            *at = r->next;
            g_nrequests--;
            free(r);
            return;
        }
    }
}

static request_t *request_of(uint8_t ep)
{
    request_t *r = g_requests;

    while (r != NULL && r->ep != ep) {
        r = r->next;
    }
    return (r != NULL && r == g_filling) ? NULL : r;
}

/* A packet from the device, into what the PC asked for: 0, or what ends it. */
typedef enum { MORE, OVER, TOO_LONG } packet_t;

static packet_t packet_in(uint8_t ep, request_t *r)
{
    pipe_t *const p = pipe_of(ep);
    uint32_t n = p->len - p->done;
    const uint32_t room = r->len - r->done;

    if (n > p->packet) {
        n = p->packet;
    }
    if (n > room) {
        pipe_done(ep, false);
        return TOO_LONG;
    }
    (void)memcpy(&r->data[r->done], &p->buf[p->done], n);
    p->done += n;
    r->done += n;
    if (p->done == p->len) {
        const uint16_t packet = p->packet;

        pipe_done(ep, true);
        return (n < packet || r->done == r->len) ? OVER : MORE;
    }
    return (n < p->packet || r->done == r->len) ? OVER : MORE;
}

/* And one to it. What it has no room for is lost to it. */
static packet_t packet_out(uint8_t ep, request_t *r)
{
    pipe_t *const p = pipe_of(ep);
    uint32_t n = r->len - r->done;
    uint32_t fits = p->len - p->done;
    bool whole;

    if (n > p->packet) {
        n = p->packet;
    }
    whole = n == p->packet;
    if (fits > n) {
        fits = n;
    }
    (void)memcpy(&p->buf[p->done], &r->data[r->done], fits);
    p->done += fits;
    r->done += n;
    if (!whole || p->done == p->len) {
        pipe_done(ep, true);
    }
    return (r->done == r->len && !(whole && r->last_zero)) ? OVER : MORE;
}

static bool control(request_t *r)
{
    const bool in = (r->setup[0] & 0x80u) != 0u;
    const uint8_t data = in ? EMU_USBD_IN : 0u;
    const uint8_t status = in ? 0u : EMU_USBD_IN;
    emu_usbd_event_t e = {.kind = EMU_USBD_SETUP};

    switch (r->stage) {
    case SETUP:
        pipe_of(0u)->halted = false;
        pipe_of(EMU_USBD_IN)->halted = false;
        pipe_of(0u)->going = false;
        pipe_of(EMU_USBD_IN)->going = false;
        (void)memcpy(e.setup, r->setup, sizeof(e.setup));
        say(e);
        r->stage = (r->len != 0u) ? DATA : STATUS;
        return true;
    case DATA:
        if (pipe_of(data)->halted) {
            finished(r, -EPIPE_);
            return true;
        }
        if (!pipe_of(data)->going) {
            return false;
        }
        switch (in ? packet_in(data, r) : packet_out(data, r)) {
        case TOO_LONG:
            finished(r, -EOVERFLOW_);
            break;
        case OVER:
            r->stage = STATUS;
            break;
        default:
            break;
        }
        return true;
    default:
        if (pipe_of(status)->halted) {
            finished(r, -EPIPE_);
            return true;
        }
        if (!pipe_of(status)->going) {
            return false;
        }
        /* Empty, this one: a device that sends more there is out of step. */
        if (in || pipe_of(status)->len == 0u) {
            pipe_of(status)->done = 0u;
            pipe_done(status, true);
            finished(r, 0);
        } else {
            pipe_done(status, false);
            finished(r, -EOVERFLOW_);
        }
        return true;
    }
}

static bool data(request_t *r)
{
    pipe_t *const p = pipe_of(r->ep);

    if (p->halted || p->packet == 0u) {
        finished(r, -EPIPE_);
        return true;
    }
    if (!p->going) {
        return false;
    }
    switch ((r->ep & EMU_USBD_IN) != 0u ? packet_in(r->ep, r)
                                        : packet_out(r->ep, r)) {
    case TOO_LONG:
        finished(r, -EOVERFLOW_);
        break;
    case OVER:
        finished(r, 0);
        break;
    default:
        break;
    }
    return true;
}

/* As many packets as there is somebody at both ends for. */
static void move(void)
{
    bool some = g_connected;

    while (some) {
        some = false;
        for (uint8_t k = 0u; k < 2u * EMU_USBD_ENDPOINTS; k++) {
            const uint8_t ep = (uint8_t)((k >> 1) | ((k & 1u) << 7));
            request_t *const r = request_of(ep);

            if (r != NULL) {
                some |= (ep == 0u) ? control(r) : data(r);
            }
        }
        if (g_tail - g_head > MAX_EVENTS / 2u) {
            return; /* the guest's turn */
        }
    }
}

/* ------------------------------------------------------------------ */
/* What a server knows before it is asked                              */
/* ------------------------------------------------------------------ */

/*
 * A reset, and the requests that any PC begins with. What the client's kernel
 * then asks again is the same to the device as after its own reset, but for
 * the address, which that kernel gives nobody: it knows of no cable.
 */
static struct {
    unsigned step;
    bool known; /* the descriptors are all here */
    uint8_t device[18];
    uint8_t config[1024];
    uint32_t config_len;
} g_seen;

static void ask(uint8_t type, uint8_t what, uint16_t value, uint16_t len)
{
    request_t *const r = request_new(0u, len);

    if (r != NULL) {
        r->ours = true;
        r->setup[0] = type;
        r->setup[1] = what;
        r->setup[2] = (uint8_t)value;
        r->setup[3] = (uint8_t)(value >> 8);
        r->setup[6] = (uint8_t)len;
        r->setup[7] = (uint8_t)(len >> 8);
    }
}

static void enumerate(const request_t *r, int status)
{
    uint32_t n;

    if (status != 0) {
        fprintf(stderr, "emu: usb: the device answers step %u with %d\n",
                g_seen.step, status);
        return;
    }
    switch (g_seen.step++) {
    case 0:
        if (r->done != sizeof(g_seen.device)) {
            fprintf(stderr, "emu: usb: a device descriptor of %u bytes\n",
                    (unsigned)r->done);
            return;
        }
        (void)memcpy(g_seen.device, r->data, sizeof(g_seen.device));
        ask(0x00u, 5u, 1u, 0u); /* SET_ADDRESS */
        return;
    case 1:
        ask(0x80u, 6u, 0x0200u, 9u); /* the configuration's, its length */
        return;
    case 2:
        n = (r->done >= 4u) ? (uint32_t)(r->data[2] | (r->data[3] << 8)) : 0u;
        if (n < 9u || n > sizeof(g_seen.config)) {
            fprintf(stderr, "emu: usb: a configuration of %u bytes\n",
                    (unsigned)n);
            return;
        }
        ask(0x80u, 6u, 0x0200u, (uint16_t)n);
        return;
    default:
        g_seen.config_len = r->done;
        (void)memcpy(g_seen.config, r->data, r->done);
        g_seen.known = true;
        return;
    }
}

static void bus_reset(void)
{
    while (g_requests != NULL) {
        request_drop(g_requests);
    }
    for (unsigned in = 0u; in < 2u; in++) {
        for (unsigned k = 0u; k < EMU_USBD_ENDPOINTS; k++) {
            g_pipe[in][k].going = false;
            g_pipe[in][k].halted = false;
            g_pipe[in][k].packet = (k == 0u) ? EMU_USBD_EP0_PACKET : 0u;
        }
    }
    (void)memset(&g_seen, 0, sizeof(g_seen));
    g_head = g_tail;
    if (g_connected) {
        say((emu_usbd_event_t){.kind = EMU_USBD_RESET,
                               .speed = (uint8_t)g_speed});
        ask(0x80u, 6u, 0x0100u, sizeof(g_seen.device));
    }
}

/* ------------------------------------------------------------------ */
/* The client                                                          */
/* ------------------------------------------------------------------ */

static int g_port = 3240;
static int g_listen = -1;
static int g_conn = -1;
static bool g_imported;

/* What has come of the message that is being read, and into where. */
static uint8_t g_header[48];
static uint32_t g_got, g_want = 8u;

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void hang_up(void)
{
    if (g_conn >= 0) {
        (void)close(g_conn);
    }
    g_conn = -1;
    g_got = 0u;
    g_want = 8u;
    g_filling = NULL;
    if (g_imported) {
        /* As a cable pulled out and put back. */
        g_imported = false;
        bus_reset();
    }
}

/* All of it, or nobody is there: a client that does not read for a second. */
static void client_tx(const uint8_t *p, uint32_t n)
{
    while (n != 0u && g_conn >= 0) {
        const ssize_t k = send(g_conn, p, n, MSG_NOSIGNAL);

        if (k > 0) {
            p += k;
            n -= (uint32_t)k;
        } else if (k < 0 && errno == EAGAIN) {
            struct pollfd f = {.fd = g_conn, .events = POLLOUT};

            if (poll(&f, 1u, 1000) == 0) {
                (void)shutdown(g_conn, SHUT_RDWR); /* seen by the next read */
                return;
            }
        } else if (!(k < 0 && errno == EINTR)) {
            (void)shutdown(g_conn, SHUT_RDWR);
            return;
        }
    }
}

static void finished(request_t *r, int status)
{
    uint8_t h[48] = {0};
    const bool in = (r->ep == 0u) ? (r->setup[0] & 0x80u) != 0u
                                  : (r->ep & EMU_USBD_IN) != 0u;

    if (r->ours) {
        enumerate(r, status);
        request_drop(r);
        return;
    }
    put32(&h[0], 3u); /* USBIP_RET_SUBMIT */
    put32(&h[4], r->seq);
    put32(&h[20], (uint32_t)status);
    put32(&h[24], r->done);
    client_tx(h, sizeof(h));
    if (in) {
        client_tx(r->data, r->done);
    }
    request_drop(r);
}

/* What a list and an import say of the device: 312 bytes. */
static void describe(uint8_t d[312])
{
    (void)memset(d, 0, 312u);
    (void)snprintf((char *)&d[0], 256u, "/emulated/usb1/1-1");
    (void)snprintf((char *)&d[256], 32u, "1-1");
    put32(&d[288], 1u);
    put32(&d[292], 2u);
    put32(&d[296], (g_speed == EMU_USBD_HIGH) ? 3u : 2u);
    put16(&d[300], g_seen.device[8] | (g_seen.device[9] << 8));
    put16(&d[302], g_seen.device[10] | (g_seen.device[11] << 8));
    put16(&d[304], g_seen.device[12] | (g_seen.device[13] << 8));
    (void)memcpy(&d[306], &g_seen.device[4], 3u); /* class, and the two below */
    d[309] = 0u; /* no configuration yet */
    d[310] = g_seen.device[17];
    d[311] = g_seen.config[4];
}

static void reply_list(void)
{
    uint8_t h[12] = {0x01u, 0x11u, 0x00u, 0x05u};
    uint8_t d[312];

    put32(&h[8], g_seen.known ? 1u : 0u);
    client_tx(h, sizeof(h));
    if (!g_seen.known) {
        return;
    }
    describe(d);
    client_tx(d, sizeof(d));
    /* As many as were promised, whatever the descriptors hold. */
    for (uint32_t at = 0u, k = 0u; k < g_seen.config[4]; k++) {
        uint8_t i[4] = {0};

        while (at + 9u <= g_seen.config_len && g_seen.config[at] != 0u) {
            const uint8_t *const p = &g_seen.config[at];

            at += p[0];
            if (p[1] == 4u && p[3] == 0u) {
                (void)memcpy(i, &p[5], 3u);
                break;
            }
        }
        client_tx(i, sizeof(i));
    }
}

static void reply_import(const uint8_t *busid)
{
    uint8_t h[8] = {0x01u, 0x11u, 0x00u, 0x03u};
    uint8_t d[312];

    if (!g_seen.known || strncmp((const char *)busid, "1-1", 32u) != 0) {
        h[7] = 1u;
        client_tx(h, sizeof(h));
        return;
    }
    describe(d);
    client_tx(h, sizeof(h));
    client_tx(d, sizeof(d));
    g_imported = true;
}

/* A message of an imported device: false for one that cannot be. */
static bool submitted(void)
{
    const uint32_t direction = be32(&g_header[12]);
    const uint32_t number = be32(&g_header[16]);
    const uint32_t len = be32(&g_header[24]);
    const bool control_in = (g_header[40] & 0x80u) != 0u;
    request_t *r;

    if (direction > 1u || number >= EMU_USBD_ENDPOINTS || len > MAX_REQUEST ||
        g_nrequests >= MAX_REQUESTS ||
        (number == 0u && (len != (uint32_t)(g_header[46] |
                                            (g_header[47] << 8)) ||
                          (len != 0u && control_in != (direction == 1u))))) {
        return false;
    }
    r = request_new((uint8_t)(number == 0u ? 0u : number | (direction << 7)),
                    len);
    if (r == NULL) {
        return false;
    }
    r->seq = be32(&g_header[4]);
    r->last_zero = (be32(&g_header[20]) & 0x40u) != 0u; /* URB_ZERO_PACKET */
    (void)memcpy(r->setup, &g_header[40], sizeof(r->setup));
    if (direction == 0u && len != 0u) {
        g_filling = r;
        g_want = len;
    }
    return true;
}

static void unlinked(void)
{
    const uint32_t which = be32(&g_header[20]);
    uint8_t h[48] = {0};

    put32(&h[0], 4u); /* USBIP_RET_UNLINK */
    put32(&h[4], be32(&g_header[4]));
    for (request_t *r = g_requests; r != NULL; r = r->next) {
        if (!r->ours && r->seq == which) {
            request_drop(r);
            put32(&h[20], (uint32_t)-ECONNRESET_);
            break;
        }
    }
    client_tx(h, sizeof(h));
}

/* A whole message, or the data behind one. */
static bool message(void)
{
    g_got = 0u;
    if (g_filling != NULL) {
        g_filling = NULL;
        g_want = sizeof(g_header);
        return true;
    }
    if (g_imported) {
        switch (be32(&g_header[0])) {
        case 1u:
            return submitted();
        case 2u:
            unlinked();
            return true;
        default:
            return false;
        }
    }
    if (g_want == 8u) {
        if (g_header[0] != 0x01u || g_header[2] != 0x80u) {
            return false;
        }
        if (g_header[3] == 0x05u) {
            reply_list();
            return true;
        }
        if (g_header[3] == 0x03u) {
            g_got = 8u;
            g_want = 8u + 32u;
            return true;
        }
        return false;
    }
    g_want = 8u;
    reply_import(&g_header[8]);
    if (g_imported) {
        g_want = sizeof(g_header);
    }
    return true;
}

static void client_rx(void)
{
    /* Not for ever, whatever is sent: the guest has to run. */
    for (unsigned k = 0u; k < 64u && g_conn >= 0; k++) {
        uint8_t *const to = (g_filling != NULL) ? g_filling->data : g_header;
        const ssize_t n = recv(g_conn, &to[g_got], g_want - g_got, 0);

        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            return;
        }
        if (n <= 0) {
            hang_up();
            return;
        }
        g_got += (uint32_t)n;
        if (g_got == g_want && !message()) {
            fprintf(stderr, "emu: usb: a message that is none of USB/IP's\n");
            hang_up();
            return;
        }
    }
}

static void client_poll(void)
{
    int one = 1;

    if (g_conn < 0) {
        g_conn = accept(g_listen, NULL, NULL);
        if (g_conn < 0) {
            return;
        }
        (void)fcntl(g_conn, F_SETFL, O_NONBLOCK);
        (void)setsockopt(g_conn, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    client_rx();
}

/* ------------------------------------------------------------------ */
/* The controller's calls                                              */
/* ------------------------------------------------------------------ */

static const char *usb_init(void)
{
    struct sockaddr_in a = {.sin_family = AF_INET,
                            .sin_port = htons((uint16_t)g_port)};
    int one = 1;

    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    g_listen = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen < 0) {
        return "no socket";
    }
    (void)setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(g_listen, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        listen(g_listen, 1) != 0) {
        return "its port is taken";
    }
    (void)fcntl(g_listen, F_SETFL, O_NONBLOCK);
    return NULL;
}

static void usb_connect(bool on)
{
    if (on != g_connected) {
        g_connected = on;
        if (!on && g_imported) {
            hang_up(); /* the kernel over there sees it unplugged */
        }
        bus_reset();
    }
}

static void usb_set_address(uint8_t address)
{
    pipe_t *const p = pipe_of(EMU_USBD_IN);

    (void)address;
    p->len = 0u;
    p->done = 0u;
    p->going = true;
}

static bool usb_open(const uint8_t desc[7])
{
    pipe_t *const p = pipe_of(desc[2]);

    const uint32_t packet = desc[4] | ((desc[5] & 7u) << 8);

    if (packet > ((g_speed == EMU_USBD_HIGH) ? 512u : 64u)) {
        return false;
    }
    p->packet = (uint16_t)packet;
    p->going = false;
    p->halted = false;
    return true;
}

static void usb_close_all(void)
{
    for (unsigned k = 1u; k < EMU_USBD_ENDPOINTS; k++) {
        g_pipe[0][k].packet = 0u;
        g_pipe[1][k].packet = 0u;
        g_pipe[0][k].going = false;
        g_pipe[1][k].going = false;
    }
}

static void usb_stall(uint8_t ep, bool on)
{
    pipe_t *const p = pipe_of(ep);

    p->halted = on;
    if (on) {
        p->going = false;
    }
}

static uint8_t *usb_buffer(uint8_t ep, uint32_t *size)
{
    *size = BUFFER;
    return pipe_of(ep)->buf;
}

static bool usb_xfer(uint8_t ep, uint32_t len)
{
    pipe_t *const p = pipe_of(ep);

    if (p->packet == 0u || len > BUFFER) {
        return false;
    }
    p->len = len;
    p->done = 0u;
    p->going = true;
    return true;
}

static bool usb_event(emu_usbd_event_t *e)
{
    if (g_head == g_tail) {
        if (g_listen >= 0) {
            client_poll();
        }
        move();
        if (g_head == g_tail) {
            return false;
        }
    }
    *e = g_events[g_head++ % MAX_EVENTS];
    return true;
}

static emu_usbd_ops_t g_ops = {
    .speed = EMU_USBD_HIGH,
    .init = usb_init,
    .connect = usb_connect,
    .set_address = usb_set_address,
    .open = usb_open,
    .close_all = usb_close_all,
    .stall = usb_stall,
    .buffer = usb_buffer,
    .xfer = usb_xfer,
    .event = usb_event,
};

/* PORT, or PORT:full for a connector of 12 Mb/s. */
const emu_usbd_ops_t *board_usbd(const char *spec)
{
    char *end;

    g_port = (int)strtol(spec, &end, 10);
    if (strcmp(end, ":full") == 0) {
        g_speed = EMU_USBD_FULL;
        g_ops.speed = EMU_USBD_FULL;
    } else if (*end != '\0' || end == spec) {
        return NULL;
    }
    return &g_ops;
}
