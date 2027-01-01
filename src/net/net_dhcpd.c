/* SPDX-License-Identifier: Apache-2.0 */
/*
 * net_dhcpd.c - a DHCP server with one address to give (net_dhcpd.h).
 *
 * It names no router and no name server: the PC has its own, and one that took
 * this link for its way out would lose them.
 */
#include "net_dhcpd.h"

#include <string.h>

/* A question's fields, RFC 2131 figure 1. */
#define OP 0u
#define HTYPE 1u
#define HLEN 2u
#define XID 4u
#define FLAGS 10u
#define CIADDR 12u /* the client's, which it has already */
#define YIADDR 16u /* the client's, from now on */
#define GIADDR 24u
#define CHADDR 28u
#define COOKIE 236u
#define OPTIONS 240u

#define OPT_PAD 0u
#define OPT_MASK 1u
#define OPT_ADDRESS 50u
#define OPT_LEASE 51u
#define OPT_TYPE 53u
#define OPT_SERVER 54u
#define OPT_CLIENT 61u
#define OPT_END 255u

#define DISCOVER 1u
#define OFFER 2u
#define REQUEST 3u
#define ACK 5u
#define NAK 6u
#define INFORM 8u

/* What a BOOTP relay or an old client may refuse to be given less than. */
#define SHORTEST 300u

static const uint8_t k_cookie[4] = {0x63u, 0x82u, 0x53u, 0x63u};

/* An option's value and its length, or NULL: not there, or cut short. */
static const uint8_t *option(const uint8_t *q, uint32_t n, uint8_t which,
                             uint8_t *len)
{
    uint32_t at = OPTIONS;

    while (at < n && q[at] != OPT_END) {
        if (q[at] == OPT_PAD) {
            at++;
            continue;
        }
        if (n - at < 2u || n - at - 2u < q[at + 1u]) {
            return NULL;
        }
        if (q[at] == which) {
            *len = q[at + 1u];
            return &q[at + 2u];
        }
        at += 2u + q[at + 1u];
    }
    return NULL;
}

static uint32_t put(uint8_t *a, uint32_t at, uint8_t which, const void *value,
                    uint8_t len)
{
    a[at] = which;
    a[at + 1u] = len;
    (void)memcpy(&a[at + 2u], value, len);
    return at + 2u + len;
}

uint32_t emu_dhcpd_answer(const emu_dhcpd_t *d, const uint8_t *q, uint32_t n,
                          uint8_t a[EMU_DHCPD_ANSWER], bool *to_all)
{
    static const uint8_t none[4] = {0u, 0u, 0u, 0u};
    uint8_t len;

    /* From an Ethernet client, and not through a relay, of which there is none
     * on a cable with two ends. */
    if (n <= OPTIONS || q[OP] != 1u || q[HTYPE] != 1u || q[HLEN] != 6u ||
        memcmp(&q[COOKIE], k_cookie, 4u) != 0 ||
        memcmp(&q[GIADDR], none, 4u) != 0) {
        return 0u;
    }

    const uint8_t *const type = option(q, n, OPT_TYPE, &len);

    if (type == NULL || len != 1u) {
        return 0u;
    }

    const bool held = memcmp(&q[CIADDR], none, 4u) != 0;
    uint8_t say;

    if (*type == DISCOVER) {
        say = OFFER;
    } else if (*type == REQUEST) {
        const uint8_t *const server = option(q, n, OPT_SERVER, &len);

        if (server != NULL && (len != 4u || memcmp(server, d->us, 4u) != 0)) {
            return 0u; /* it has taken another's offer */
        }

        /* The one that it was offered or had once, and when it renews, the one
         * that it has. */
        const uint8_t *wants = option(q, n, OPT_ADDRESS, &len);

        if (wants == NULL || len != 4u) {
            wants = &q[CIADDR];
        }
        say = (memcmp(wants, d->them, 4u) == 0) ? ACK : NAK;
    } else if (*type == INFORM && held) {
        say = ACK;
    } else {
        return 0u; /* what is given back is given again to the next */
    }

    (void)memset(a, 0, EMU_DHCPD_ANSWER);
    a[OP] = 2u;
    a[HTYPE] = 1u;
    a[HLEN] = 6u;
    (void)memcpy(&a[XID], &q[XID], 4u);
    (void)memcpy(&a[FLAGS], &q[FLAGS], 2u);
    (void)memcpy(&a[CHADDR], &q[CHADDR], 16u);
    (void)memcpy(&a[COOKIE], k_cookie, 4u);

    uint32_t at = put(a, OPTIONS, OPT_TYPE, &say, 1u);

    at = put(a, at, OPT_SERVER, d->us, 4u);
    if (say != NAK) {
        if (say != OFFER) {
            (void)memcpy(&a[CIADDR], &q[CIADDR], 4u);
        }
        at = put(a, at, OPT_MASK, d->mask, 4u);
        if (*type != INFORM) {
            const uint8_t lease[4] = {
                (uint8_t)(d->lease_s >> 24), (uint8_t)(d->lease_s >> 16),
                (uint8_t)(d->lease_s >> 8), (uint8_t)d->lease_s};

            (void)memcpy(&a[YIADDR], d->them, 4u);
            at = put(a, at, OPT_LEASE, lease, 4u);
        }
    }

    /* RFC 6842: what the client calls itself comes back to it. */
    const uint8_t *const client = option(q, n, OPT_CLIENT, &len);

    if (client != NULL) {
        at = put(a, at, OPT_CLIENT, client, len);
    }
    a[at++] = OPT_END;
    *to_all = !held || say == NAK;
    return (at < SHORTEST) ? SHORTEST : at;
}

#if EMU_NET && EMU_NET_USB

#include "emu_net.h"

#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"

#define SERVER_PORT 67u
#define CLIENT_PORT 68u
#define LEASE_S 3600u

static emu_dhcpd_t g_server;
#if EMU_NET_STATION
static uint8_t g_pcs[4], g_guests[4];
#endif

static void asked(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                  const ip_addr_t *from, u16_t port)
{
    static uint8_t q[576]; /* what any host takes whole */
    const uint16_t n = pbuf_copy_partial(p, q, (u16_t)sizeof(q), 0u);
    struct pbuf *const a =
        pbuf_alloc(PBUF_TRANSPORT, (u16_t)EMU_DHCPD_ANSWER, PBUF_RAM);
    bool to_all;

    (void)arg;
    (void)from;
    (void)port;
    (void)pbuf_free(p);
#if EMU_NET_STATION
    /* Two stations may ask, the PC and the guest, and each has its own. */
    uint8_t guest[6];

    emu_net_guest_mac(guest);
    (void)memcpy(g_server.them,
                 (n > CHADDR + 6u && memcmp(&q[CHADDR], guest, 6u) == 0)
                     ? g_guests
                     : g_pcs,
                 4u);
#endif
    if (a == NULL) {
        return; /* it asks again */
    }

    uint8_t *const out = (uint8_t *)a->payload;
    const uint32_t len = emu_dhcpd_answer(&g_server, q, n, out, &to_all);

    if (len != 0u) {
        ip_addr_t to = *IP_ADDR_BROADCAST;

        if (!to_all) {
            IP_ADDR4(&to, out[CIADDR], out[CIADDR + 1u], out[CIADDR + 2u],
                     out[CIADDR + 3u]);
        }
        pbuf_realloc(a, (u16_t)len);
        (void)udp_sendto_if(pcb, a, &to, CLIENT_PORT, netif_default);
    }
    (void)pbuf_free(a);
}

bool emu_net_dhcpd_init(const char *them)
{
    struct udp_pcb *const pcb = udp_new();
    ip4_addr_t given;

    if (pcb == NULL || netif_default == NULL || !ip4addr_aton(them, &given) ||
        udp_bind(pcb, IP_ANY_TYPE, SERVER_PORT) != ERR_OK) {
        return false;
    }
    (void)memcpy(g_server.us, netif_ip4_addr(netif_default), 4u);
    (void)memcpy(g_server.mask, netif_ip4_netmask(netif_default), 4u);
    (void)memcpy(g_server.them, &given, 4u);
#if EMU_NET_STATION
    /* The next after ours that is not the PC's. */
    (void)memcpy(g_pcs, &given, 4u);
    (void)memcpy(g_guests, g_server.us, 4u);
    do {
        g_guests[3]++;
    } while (memcmp(g_guests, g_pcs, 4u) == 0);
#endif
    g_server.lease_s = LEASE_S;
    udp_recv(pcb, asked, NULL);
    return true;
}

#endif /* EMU_NET && EMU_NET_USB */
