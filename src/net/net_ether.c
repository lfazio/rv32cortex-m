/* SPDX-License-Identifier: Apache-2.0 */
/*
 * net_ether.c - lwIP over a link that carries Ethernet frames.
 *
 * Copied in and copied out. The controller's buffers are few and the DMA's,
 * and lwIP keeps what it is given for as long as it likes: a segment waits for
 * its acknowledgement in the stack's memory and not in a buffer of the wire's.
 *
 * And where the guest has a network card (virtio's), the switch between the
 * three: the guest is another station on the same wire, whose frames come and
 * go by net_switch.h's rings, and who can talk to this stack too.
 */
#include "emu_net.h"

#if EMU_NET_ETHER

#include "emu_ether.h"
#include "net_switch.h"

#include "lwip/etharp.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"

#include "board.h"

#include <string.h>

/*
 * A frame with no room is waited for a little: eight of the longest leave in a
 * millisecond at 100 Mb/s, and one that is dropped is a second of TFTP's.
 */
#define TX_WAIT_US 2000u

#if EMU_NET_STATION
static net_ring_t g_to_guest, g_from_guest;
static uint8_t g_us[6], g_guest[6];
static uint32_t g_not_taken; /* frames for a guest that is behind */
#endif

static err_t ether_output(struct netif *netif, struct pbuf *p)
{
    const uint32_t since = board_cycles();
    const uint32_t most = (board_clock_hz() / 1000000u) * TX_WAIT_US;
    uint8_t *to = NULL;
    err_t err = ERR_OK;

    (void)netif;
    (void)pbuf_remove_header(p, ETH_PAD_SIZE);

    const uint32_t len = p->tot_len;
    const bool fits = len <= EMU_ETHER_FRAME;

#if EMU_NET_STATION
    const uint32_t ends =
        net_ends((const uint8_t *)p->payload, NET_US, g_us, g_guest);

    if (fits && (ends & NET_GUEST) != 0u) {
        uint8_t *const guest = net_ring_room(&g_to_guest);

        if (guest != NULL) {
            (void)pbuf_copy_partial(p, guest, (u16_t)len, 0u);
            net_ring_put(&g_to_guest, len);
        } else {
            g_not_taken++;
        }
    }
    const bool out = (ends & NET_WIRE) != 0u;
#else
    const bool out = true;
#endif

    while (fits && out && (to = board_ether.tx()) == NULL &&
           (board_cycles() - since) <= most) {
    }
    if (to != NULL) {
        (void)pbuf_copy_partial(p, to, (u16_t)len, 0u);
        board_ether.tx_send(len);
        board_led_toggle(BOARD_LED_TX);
    } else if (out) {
        err = ERR_BUF;
    }
    (void)pbuf_add_header(p, ETH_PAD_SIZE);
    return err;
}

err_t emu_net_ether_init(struct netif *netif)
{
    netif->name[0] = 'e';
    netif->name[1] = 'n';
    netif->output = etharp_output;
    netif->linkoutput = ether_output;
    netif->mtu = 1500u;
    netif->hwaddr_len = ETH_HWADDR_LEN;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    return ERR_OK;
}

static void give_us(struct netif *netif, const uint8_t *from, uint32_t len)
{
    struct pbuf *const p =
        (len <= EMU_ETHER_FRAME)
            ? pbuf_alloc(PBUF_RAW, (u16_t)(len + ETH_PAD_SIZE), PBUF_POOL)
            : NULL;

    if (p == NULL) {
        return;
    }
    (void)pbuf_remove_header(p, ETH_PAD_SIZE);
    (void)pbuf_take(p, from, (u16_t)len);
    (void)pbuf_add_header(p, ETH_PAD_SIZE);
    if (netif->input(p, netif) != ERR_OK) {
        (void)pbuf_free(p);
    }
}

#if EMU_NET_STATION
static void give_guest(const uint8_t *from, uint32_t len)
{
    uint8_t *const to =
        (len <= EMU_ETHER_FRAME) ? net_ring_room(&g_to_guest) : NULL;

    if (to == NULL) {
        g_not_taken++;
        return;
    }
    (void)memcpy(to, from, len);
    net_ring_put(&g_to_guest, len);
}

/*
 * What the guest sent. One for the wire that has no room there stays, and the
 * guest's queue stops behind it: its driver waits, as for a slow card. With no
 * cable there is nothing to wait for.
 */
static void guest_poll(struct netif *netif)
{
    for (unsigned k = 0u; k < NET_RING; k++) {
        uint32_t len;
        const uint8_t *const from = net_ring_oldest(&g_from_guest, &len);

        if (from == NULL) {
            return;
        }

        const uint32_t ends = net_ends(from, NET_GUEST, g_us, g_guest);

        if ((ends & NET_WIRE) != 0u && netif_is_link_up(netif)) {
            uint8_t *const to = board_ether.tx();

            if (to == NULL) {
                return;
            }
            (void)memcpy(to, from, len);
            board_ether.tx_send(len);
            board_led_toggle(BOARD_LED_TX);
        }
        if ((ends & NET_US) != 0u) {
            give_us(netif, from, len);
        }
        net_ring_taken(&g_from_guest);
    }
}

/* ------------------------------------------------------------------ */
/* The guest's end, on the guest's task                                */
/* ------------------------------------------------------------------ */

static uint8_t *guest_tx(void)
{
    return net_ring_room(&g_from_guest);
}

static void guest_tx_send(uint32_t len)
{
    net_ring_put(&g_from_guest, len);
}

static const uint8_t *guest_rx(uint32_t *len)
{
    return net_ring_oldest(&g_to_guest, len);
}

static void guest_rx_done(void)
{
    net_ring_taken(&g_to_guest);
}

const emu_virtio_wire_t *emu_net_guest_wire(void)
{
    static emu_virtio_wire_t wire = {
        .tx = guest_tx,
        .tx_send = guest_tx_send,
        .rx = guest_rx,
        .rx_done = guest_rx_done,
    };

    emu_net_guest_mac(wire.mac);
    return &wire;
}

void emu_net_guest_mac(uint8_t mac[6])
{
    board_ether_mac(mac);
    mac[5] ^= 2u; /* and over USB the PC's is ours but for bit 0 */
}

uint32_t emu_net_guest_dropped(void)
{
    return g_not_taken;
}
#endif /* EMU_NET_STATION */

void emu_net_ether_start(const uint8_t mac[6])
{
#if EMU_NET_STATION
    (void)memcpy(g_us, mac, sizeof(g_us));
    emu_net_guest_mac(g_guest);
    if (board_ether.also != NULL) {
        board_ether.also(g_guest);
    }
#else
    (void)mac;
#endif
}

bool emu_net_ether_ready(void)
{
#if EMU_NET_STATION
    uint32_t len;

    if (net_ring_oldest(&g_from_guest, &len) != NULL) {
        return true;
    }
#endif
    return board_ether.rx_ready();
}

/*
 * As many as there are, and no more than a few: what is asked for meanwhile is
 * asked for at the next turn, and a guest runs between the two.
 */
void emu_net_ether_poll(struct netif *netif)
{
#if EMU_NET_STATION
    guest_poll(netif);
#endif
    for (unsigned k = 0u; k < 16u; k++) {
        uint32_t len;
        const uint8_t *const from = board_ether.rx(&len);

        if (from == NULL) {
            return;
        }
#if EMU_NET_STATION
        const uint32_t ends =
            (len >= NET_SHORTEST) ? net_ends(from, NET_WIRE, g_us, g_guest)
                                  : 0u;

        if ((ends & NET_GUEST) != 0u) {
            give_guest(from, len);
        }
        if ((ends & NET_US) != 0u) {
            give_us(netif, from, len);
        }
#else
        give_us(netif, from, len);
#endif
        board_ether.rx_done();
        board_led_toggle(BOARD_LED_RX);
    }
}

#endif /* EMU_NET_ETHER */
