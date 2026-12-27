/* SPDX-License-Identifier: Apache-2.0 */
/*
 * net_pins.c - the guest part's outputs, a datagram to the peer
 * (emu_pinout.h says when, emu_pins.h what is in it).
 *
 * UDP and to one address: there is nobody to connect to, and a report that
 * nobody hears is not kept for anybody. `nc -ul` on the other side shows them.
 */

#include "emu_net.h"

#include "emu/emu_pins.h"

#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"

#ifndef EMU_PINS_PORT
#define EMU_PINS_PORT 5850
#endif

#ifndef EMU_NET_PEER
#define EMU_NET_PEER "192.168.7.1"
#endif

void emu_net_pins_send(const emu_pins_t *pins, uint32_t seq, uint32_t ms)
{
    static struct udp_pcb *pcb;
    ip_addr_t to;
    struct pbuf *p;

    if (pcb == NULL) {
        pcb = udp_new();
    }
    p = pbuf_alloc(PBUF_TRANSPORT, EMU_PINS_TEXT, PBUF_RAM);
    if (pcb != NULL && p != NULL && ipaddr_aton(EMU_NET_PEER, &to)) {
        pbuf_realloc(p, (u16_t)emu_pins_text(pins, (char *)p->payload,
                                             EMU_PINS_TEXT, seq, ms));
        (void)udp_sendto(pcb, p, &to, EMU_PINS_PORT);
    }
    if (p != NULL) {
        (void)pbuf_free(p);
    }
}
