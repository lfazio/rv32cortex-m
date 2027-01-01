/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vnet.c - a guest that is a station on a network, over virtio-net.
 *
 * It asks for an address (DHCP), takes one of its own where nobody answers, and
 * then answers: ARP, pings, and UDP -- on port 7 with what it was sent, and on
 * port 7001 what it is told to do:
 *
 *   ping A.B.C.D    it asks that address, and says whether it came back
 *   bye             the run ends, with how many frames there were
 *
 * So whoever is at the other end can ask it everything (scripts/vnet-check.py),
 * on the host over a TAP device and on a board over its Ethernet or its USB.
 */
#include "vio.h"

#define NET 1u /* virtio's device number */
#define HEAD 12u /* virtio-net's own header, in front of each frame */
#define FRAME 1514u

/* ---- frames --------------------------------------------------------- */

static vio_queue_t g_rx, g_tx;
static uint8_t g_in[VIO_RING][HEAD + FRAME + 2u];
static uint8_t g_out[VIO_RING][HEAD + FRAME + 2u];
static uint32_t g_out_used; /* a bit for each that the device has */
static uint8_t g_mac[6];
static uint8_t g_ip[4];
static uint32_t g_frames_in, g_frames_out;

static void sent_ones(void)
{
    uint32_t which, len;

    while (vio_take(&g_tx, &which, &len)) {
        g_out_used &= ~(1u << which);
    }
}

/* Room for a frame: waits for the device to give one back. */
static uint8_t *out(uint32_t *which)
{
    for (;;) {
        sent_ones();
        for (uint32_t k = 0u; k < VIO_RING; k++) {
            if ((g_out_used & (1u << k)) == 0u) {
                *which = k;
                memset(g_out[k], 0, HEAD);
                return &g_out[k][HEAD];
            }
        }
        vio_wait();
    }
}

static void send(uint32_t which, uint32_t len)
{
    g_tx.desc[which] = (vio_desc_t){(uint32_t)(uintptr_t)g_out[which], 0u,
                                    HEAD + len, 0u, 0u};
    g_out_used |= 1u << which;
    g_frames_out++;
    vio_give(&g_tx, which);
}

static void listen_on(uint32_t which)
{
    g_rx.desc[which] = (vio_desc_t){(uint32_t)(uintptr_t)g_in[which], 0u,
                                    HEAD + FRAME, VIO_F_WRITE, 0u};
    vio_give(&g_rx, which);
}

/* ---- what is in them ------------------------------------------------- */

static uint32_t get16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

/* RFC 1071, over any length. */
static uint32_t sum(const uint8_t *p, uint32_t n, uint32_t s)
{
    for (uint32_t k = 0u; k + 1u < n; k += 2u) {
        s += get16(p + k);
    }
    if ((n & 1u) != 0u) {
        s += (uint32_t)p[n - 1u] << 8;
    }
    while ((s >> 16) != 0u) {
        s = (s & 0xFFFFu) + (s >> 16);
    }
    return s;
}

static void ethernet(uint8_t *f, const uint8_t to[6], uint32_t type)
{
    memcpy(f, to, 6);
    memcpy(f + 6, g_mac, 6);
    put16(f + 12, type);
}

/* An IPv4 header at f + 14, for `n` bytes behind it. */
static void ip(uint8_t *f, const uint8_t to[4], uint32_t protocol, uint32_t n)
{
    static uint16_t id;
    uint8_t *const h = f + 14;

    memset(h, 0, 20);
    h[0] = 0x45u;
    put16(h + 2, 20u + n);
    put16(h + 4, ++id);
    h[8] = 64u;
    h[9] = (uint8_t)protocol;
    memcpy(h + 12, g_ip, 4);
    memcpy(h + 16, to, 4);
    put16(h + 10, ~sum(h, 20u, 0u));
}

static void put_ip(const uint8_t a[4])
{
    for (int k = 0; k < 4; k++) {
        put(k != 0 ? "." : "");
        put_dec(a[k]);
    }
}

/* ---- asking ----------------------------------------------------------- */

/* An address asked for, by ARP and then by a ping. */
static struct {
    uint8_t ip[4], mac[6];
    enum { NOBODY, ASKED, KNOWN, ANSWERED } is;
} g_other;

static const uint8_t k_all[6] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};

static void arp(const uint8_t to[6], uint32_t op, const uint8_t ip_of[4])
{
    uint32_t w;
    uint8_t *const f = out(&w);

    ethernet(f, to, 0x0806u);
    put16(f + 14, 1u);
    put16(f + 16, 0x0800u);
    f[18] = 6u;
    f[19] = 4u;
    put16(f + 20, op);
    memcpy(f + 22, g_mac, 6);
    memcpy(f + 28, g_ip, 4);
    if (op == 2u) {
        memcpy(f + 32, to, 6);
    } else {
        memset(f + 32, 0, 6);
    }
    memcpy(f + 38, ip_of, 4);
    memset(f + 42, 0, 18); /* up to 60 */
    send(w, 60u);
}

static void ask_ping(void)
{
    uint32_t w;
    uint8_t *const f = out(&w);
    uint8_t *const i = f + 34;

    ethernet(f, g_other.mac, 0x0800u);
    memset(i, 0, 40);
    i[0] = 8u;
    put16(i + 4, 0x7EA7u);
    put16(i + 6, 1u);
    for (uint32_t k = 8u; k < 40u; k++) {
        i[k] = (uint8_t)k;
    }
    put16(i + 2, ~sum(i, 40u, 0u));
    ip(f, g_other.ip, 1u, 40u);
    send(w, 74u);
}

/* ---- DHCP, the client's side ------------------------------------------ */

static uint32_t g_dhcp; /* the message sent last: 1 DISCOVER, 3 REQUEST, 0 over */
static uint64_t g_since; /* when it was sent; or when the ping owed was asked for */
static uint8_t g_offer[4], g_server[4];
#define XID 0x564E4554u

static void dhcp_ask(uint32_t type)
{
    static const uint8_t all[4] = {255u, 255u, 255u, 255u};
    uint32_t w;
    uint8_t *const f = out(&w);
    uint8_t *const u = f + 34;
    uint8_t *const b = u + 8;
    uint8_t *o = b + 240;

    g_dhcp = type;
    g_since = now();
    ethernet(f, k_all, 0x0800u);
    memset(u, 0, 8u + 300u);
    b[0] = 1u;
    b[1] = 1u;
    b[2] = 6u;
    put16(b + 4, XID >> 16);
    put16(b + 6, XID & 0xFFFFu);
    b[10] = 0x80u; /* answer to everybody: it has no address yet */
    memcpy(b + 28, g_mac, 6);
    memcpy(b + 236, "\x63\x82\x53\x63", 4);
    *o++ = 53u;
    *o++ = 1u;
    *o++ = (uint8_t)type;
    memcpy(o, "\x0C\x04vnet\x37\x03\x01\x03\x06", 11); /* its name, and what it asks */
    o += 11;
    if (type == 3u) {
        *o++ = 50u;
        *o++ = 4u;
        memcpy(o, g_offer, 4);
        o += 4;
        *o++ = 54u;
        *o++ = 4u;
        memcpy(o, g_server, 4);
        o += 4;
    }
    *o = 255u;
    put16(u, 68u);
    put16(u + 2, 67u);
    put16(u + 4, 308u); /* and no checksum, which UDP allows */
    ip(f, all, 17u, 308u);
    send(w, 34u + 308u);
}

static void dhcp_answer(const uint8_t *b, uint32_t n)
{
    uint32_t type = 0u;

    if (g_dhcp == 0u || n < 241u || b[0] != 2u || get16(b + 4) != XID >> 16 ||
        get16(b + 6) != (XID & 0xFFFFu) || memcmp(b + 28, g_mac, 6) != 0) {
        return;
    }
    for (uint32_t k = 240u; k + 1u < n && b[k] != 255u;) {
        if (b[k] == 0u) {
            k++;
            continue;
        }
        if (b[k] == 53u) {
            type = b[k + 2u];
        } else if (b[k] == 54u && k + 6u <= n) {
            memcpy(g_server, b + k + 2u, 4);
        }
        k += 2u + b[k + 1u];
    }
    if (type == 2u && g_dhcp == 1u) {
        memcpy(g_offer, b + 16, 4);
        dhcp_ask(3u);
    } else if (type == 5u && g_dhcp == 3u) {
        memcpy(g_ip, b + 16, 4);
        g_dhcp = 0u;
        put("vnet: ");
        put_ip(g_ip);
        put(", given by ");
        put_ip(g_server);
        put("\n");
    }
}

/* ---- answering --------------------------------------------------------- */

static bool g_bye;
static struct {
    uint8_t mac[6], ip[4];
    uint32_t port;
    bool owed;
} g_asker; /* who is waiting for what the ping gave */

static void udp(const uint8_t mac[6], const uint8_t to[4], uint32_t from_port,
                uint32_t port, const void *what, uint32_t n)
{
    uint32_t w;
    uint8_t *const f = out(&w);
    uint8_t *const u = f + 34;
    uint8_t pseudo[12];
    uint32_t len = 42u + n;

    ethernet(f, mac, 0x0800u);
    put16(u, from_port);
    put16(u + 2, port);
    put16(u + 4, 8u + n);
    put16(u + 6, 0u);
    memcpy(u + 8, what, n);
    memcpy(pseudo, g_ip, 4);
    memcpy(pseudo + 4, to, 4);
    pseudo[8] = 0u;
    pseudo[9] = 17u;
    put16(pseudo + 10, 8u + n);

    const uint32_t s = ~sum(u, 8u + n, sum(pseudo, 12u, 0u)) & 0xFFFFu;

    put16(u + 6, (s != 0u) ? s : 0xFFFFu);
    ip(f, to, 17u, 8u + n);
    for (; len < 60u; len++) {
        f[len] = 0u;
    }
    send(w, len);
}

static bool told(const uint8_t *what, uint32_t n)
{
    if (n >= 3u && memcmp(what, "bye", 3) == 0) {
        g_bye = true;
        return true;
    }
    if (n > 5u && memcmp(what, "ping ", 5) == 0) {
        uint32_t k = 5u, a = 0u, v = 0u;

        for (; k <= n && a < 4u; k++) {
            if (k < n && what[k] >= '0' && what[k] <= '9') {
                v = v * 10u + (what[k] - '0');
            } else {
                g_other.ip[a++] = (uint8_t)v;
                v = 0u;
            }
        }
        if (a == 4u) {
            g_other.is = ASKED;
            arp(k_all, 1u, g_other.ip);
            return true;
        }
    }
    return false;
}

static void ip_in(uint8_t *f, uint32_t n)
{
    const uint8_t *const h = f + 14;
    const uint32_t total = get16(h + 2);

    if (n < 34u || h[0] != 0x45u || total < 20u || 14u + total > n ||
        sum(h, 20u, 0u) != 0xFFFFu || (get16(h + 6) & 0x3FFFu) != 0u) {
        return; /* broken, or a piece */
    }

    const bool ours = memcmp(h + 16, g_ip, 4) == 0 && g_dhcp == 0u;
    uint8_t *const d = f + 34;
    const uint32_t left = total - 20u;

    if (h[9] == 1u && ours && left >= 8u && sum(d, left, 0u) == 0xFFFFu) {
        if (d[0] == 8u) {
            uint32_t w;
            uint8_t *const g = out(&w);
            const uint32_t len = 34u + left;

            ethernet(g, f + 6, 0x0800u);
            memcpy(g + 34, d, left);
            g[34] = 0u;
            put16(g + 36, 0u);
            put16(g + 36, ~sum(g + 34, left, 0u));
            ip(g, h + 12, 1u, left);
            memset(g + len, 0, (len < 60u) ? 60u - len : 0u);
            send(w, (len < 60u) ? 60u : len);
        } else if (d[0] == 0u && get16(d + 4) == 0x7EA7u &&
                   memcmp(h + 12, g_other.ip, 4) == 0 && left == 40u &&
                   d[39] == 39u) {
            g_other.is = ANSWERED;
        }
    } else if (h[9] == 17u && left >= 8u && get16(d + 4) >= 8u &&
               get16(d + 4) <= left) {
        const uint32_t port = get16(d + 2);
        const uint32_t m = get16(d + 4) - 8u;

        if (port == 68u) {
            dhcp_answer(d + 8, m);
        } else if (port == 7u && ours) {
            udp(f + 6, h + 12, 7u, get16(d), d + 8, m);
        } else if (port == 7001u && ours) {
            memcpy(g_asker.mac, f + 6, 6);
            memcpy(g_asker.ip, h + 12, 4);
            g_asker.port = get16(d);
            g_asker.owed = told(d + 8, m);
        }
    }
}

static void arp_in(const uint8_t *f, uint32_t n)
{
    if (n < 42u || get16(f + 16) != 0x0800u) {
        return;
    }
    if (get16(f + 20) == 1u && g_dhcp == 0u && memcmp(f + 38, g_ip, 4) == 0) {
        arp(f + 22, 2u, f + 28);
    } else if (get16(f + 20) == 2u && g_other.is == ASKED &&
               memcmp(f + 28, g_other.ip, 4) == 0) {
        memcpy(g_other.mac, f + 22, 6);
        g_other.is = KNOWN;
        ask_ping();
    }
}

static void owed(void)
{
    const bool back = g_other.is == ANSWERED;

    if (!g_asker.owed) {
        return;
    }
    if (g_bye) {
        udp(g_asker.mac, g_asker.ip, 7001u, g_asker.port, "bye", 3u);
    } else if (back || now() - g_since > 2000000u) {
        udp(g_asker.mac, g_asker.ip, 7001u, g_asker.port,
            back ? "back" : "nobody", back ? 4u : 6u);
        g_other.is = NOBODY;
    } else {
        return;
    }
    g_asker.owed = false;
}

int main(void)
{
    unsigned asked = 1u;

    if (!vio_find(NET)) {
        put("vnet: no virtio-net here: --net BACKEND, or -DEMU_VIRTIO=ON\n");
        return 2;
    }
    for (uint32_t k = 0u; k < 6u; k++) {
        g_mac[k] = *(volatile uint8_t *)(uintptr_t)(g_vio.base + VIO_CONFIG + k);
    }
    vio_queue(&g_rx, 0u);
    vio_queue(&g_tx, 1u);
    vio_go();
    for (uint32_t k = 0u; k < VIO_RING; k++) {
        listen_on(k);
    }

    put("vnet: ");
    for (uint32_t k = 0u; k < 6u; k++) {
        put(k != 0u ? ":" : "");
        put_hex(g_mac[k], 2);
    }
    put(", interrupt ");
    put_dec(g_vio.irq);
    put("\n");

    dhcp_ask(1u);
    while (!g_bye || g_asker.owed || g_out_used != 0u) {
        uint32_t which, len;
        bool any = false;

        while (vio_take(&g_rx, &which, &len)) {
            uint8_t *const f = &g_in[which][HEAD];
            const bool first = !g_asker.owed;

            any = true;
            g_frames_in++;
            if (len >= HEAD + 14u) {
                if (get16(f + 12) == 0x0806u) {
                    arp_in(f, len - HEAD);
                } else if (get16(f + 12) == 0x0800u) {
                    ip_in(f, len - HEAD);
                }
            }
            if (first && g_asker.owed) {
                g_since = now();
            }
            listen_on(which);
        }
        sent_ones();
        /* Four seconds from each message, as RFC 2131 has it (4.1): a server may
         * look first whether the address is free, and one that was asked says yes
         * after 2.04. */
        if (g_dhcp != 0u && now() - g_since > 4000000u) {
            if (++asked <= 2u) {
                dhcp_ask(1u);
            } else {
                static const uint8_t mine[4] = {192u, 168u, 7u, 3u};

                g_dhcp = 0u;
                memcpy(g_ip, mine, 4);
                put("vnet: ");
                put_ip(g_ip);
                put(", its own: nobody gives one\n");
            }
        }
        owed();
        if (!any) {
            vio_wait();
        }
    }
    put("vnet: ");
    put_dec(g_frames_in);
    put(" frames in, ");
    put_dec(g_frames_out);
    put(" out, ");
    put(g_interrupts != 0u ? "by interrupts" : "WITHOUT AN INTERRUPT");
    put("\nVNET-END\n");
    return g_interrupts != 0u ? 0 : 1;
}
