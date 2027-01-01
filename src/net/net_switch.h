/* SPDX-License-Identifier: Apache-2.0 */
/*
 * net_switch.h - three ends on one link: the wire, the emulator's own stack and
 * the guest's network card.
 *
 * The guest's card (virtio-net) is a second station on the emulator's link, with
 * an address of its own. What decides where a frame goes is here, and the frames
 * that are between the guest's task and the stack's; net_ether.c moves them.
 */
#ifndef NET_SWITCH_H
#define NET_SWITCH_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "emu_ether.h"

enum { NET_WIRE = 1u, NET_US = 2u, NET_GUEST = 4u };

/* The shortest frame that says whom it is for, who sent it and what it is. */
#define NET_SHORTEST 14u

/* The ends that a frame from one of them goes to. */
uint32_t net_ends(const uint8_t to[6], uint32_t from, const uint8_t us[6],
                  const uint8_t guest[6]);

/*
 * Frames on their way, one end putting and the other taking, each on a task of
 * its own. A power of two of them: the counts run on.
 */
#define NET_RING 4u

typedef struct {
    uint16_t len;
    uint8_t frame[EMU_ETHER_FRAME];
} net_held_t;

typedef struct {
    net_held_t at[NET_RING];
    atomic_uint put, taken;
} net_ring_t;

/* Room for a frame, NULL: none; then that it is there. */
uint8_t *net_ring_room(net_ring_t *r);
void net_ring_put(net_ring_t *r, uint32_t len);

/* The oldest, NULL: none; it stays until net_ring_taken. */
const uint8_t *net_ring_oldest(net_ring_t *r, uint32_t *len);
void net_ring_taken(net_ring_t *r);

#endif /* NET_SWITCH_H */
