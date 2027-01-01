/* SPDX-License-Identifier: Apache-2.0 */
/*
 * net_ether.c - lwIP over a link that carries Ethernet frames.
 *
 * Copied in and copied out. The controller's buffers are few and the DMA's,
 * and lwIP keeps what it is given for as long as it likes: a segment waits for
 * its acknowledgement in the stack's memory and not in a buffer of the wire's.
 */
#include "emu_net.h"

#if EMU_NET_ETHER

#include "emu_ether.h"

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

static err_t ether_output(struct netif *netif, struct pbuf *p)
{
    const uint32_t since = board_cycles();
    const uint32_t most = (board_clock_hz() / 1000000u) * TX_WAIT_US;
    uint8_t *to;

    (void)netif;
    while ((to = board_ether.tx()) == NULL) {
        if ((board_cycles() - since) > most) {
            return ERR_BUF;
        }
    }

    (void)pbuf_remove_header(p, ETH_PAD_SIZE);

    const uint32_t len = p->tot_len;
    const bool fits = len <= EMU_ETHER_FRAME;

    if (fits) {
        (void)pbuf_copy_partial(p, to, (u16_t)len, 0u);
    }
    (void)pbuf_add_header(p, ETH_PAD_SIZE);
    if (!fits) {
        return ERR_BUF;
    }
    board_ether.tx_send(len);
    board_led_toggle(BOARD_LED_TX);
    return ERR_OK;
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

/*
 * As many as there are, and no more than a few: what is asked for meanwhile is
 * asked for at the next turn, and a guest runs between the two.
 */
void emu_net_ether_poll(struct netif *netif)
{
    for (unsigned k = 0u; k < 16u; k++) {
        uint32_t len;
        const uint8_t *const from = board_ether.rx(&len);

        if (from == NULL) {
            return;
        }

        struct pbuf *const p =
            (len <= EMU_ETHER_FRAME)
                ? pbuf_alloc(PBUF_RAW, (u16_t)(len + ETH_PAD_SIZE), PBUF_POOL)
                : NULL;

        if (p != NULL) {
            (void)pbuf_remove_header(p, ETH_PAD_SIZE);
            (void)pbuf_take(p, from, (u16_t)len);
            (void)pbuf_add_header(p, ETH_PAD_SIZE);
        }
        board_ether.rx_done();
        board_led_toggle(BOARD_LED_RX);
        if (p != NULL && netif->input(p, netif) != ERR_OK) {
            (void)pbuf_free(p);
        }
    }
}

#endif /* EMU_NET_ETHER */
