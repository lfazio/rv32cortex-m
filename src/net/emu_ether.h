/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_ether.h - a link that carries Ethernet frames, as the stack sees it.
 *
 * What is under it is the platform's: a part's own controller and the PHY
 * beside it, its USB device, or a TAP device on the host. The stack asks for a frame, and
 * for room to put one. net_ether.c is the lwIP half.
 *
 * Every call is made on the stack's task but rx_ready, which the run loop
 * asks between two slices before it gives the stack a turn: it reads, and
 * changes nothing that the others look at.
 */
#ifndef EMU_ETHER_H
#define EMU_ETHER_H

#include <stdbool.h>
#include <stdint.h>

/* The longest frame either way, without its FCS: 1,500 and a header. */
#define EMU_ETHER_FRAME 1514u

typedef struct {
    bool up;
    bool full; /* duplex */
    uint16_t mbps;
} emu_ether_link_t;

typedef struct {
    const char *name; /* "Ethernet": what the console calls it */

    /* False where the part says that it will not work, and then `why` is
     * the reason, for a person. */
    bool (*init)(const uint8_t mac[6], const char **why);

    /* The oldest frame received, which stays until rx_done; NULL: none. */
    bool (*rx_ready)(void);
    const uint8_t *(*rx)(uint32_t *len);
    void (*rx_done)(void);

    /* Room for one frame of EMU_ETHER_FRAME bytes, NULL while there is none,
     * and then that it goes, `len` bytes of it. */
    uint8_t *(*tx)(void);
    void (*tx_send)(uint32_t len);

    /* How the link is now. It may take tens of microseconds to ask, and is
     * asked a few times a second. */
    emu_ether_link_t (*link)(void);

    /* Frames that arrived and found no room, since init. */
    uint32_t (*dropped)(void);

    /* What is sent to this address is wanted too, and what is sent to some:
     * after init. NULL where whatever comes is given. */
    void (*also)(const uint8_t mac[6]);
} emu_ether_ops_t;

/* The one that EMU_NET_LINK names; each platform that has it defines it. */
extern const emu_ether_ops_t board_ether;

/* An address of this part's own, from its serial number: the same at every
 * start, and marked as given by nobody (bit 1 of the first byte). */
void board_ether_mac(uint8_t mac[6]);

#endif /* EMU_ETHER_H */
