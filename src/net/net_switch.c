/* SPDX-License-Identifier: Apache-2.0 */
/* net_switch.c - see net_switch.h. */
#include "net_switch.h"

#include <string.h>

uint32_t net_ends(const uint8_t to[6], uint32_t from, const uint8_t us[6],
                  const uint8_t guest[6])
{
    uint32_t ends;

    if ((to[0] & 1u) != 0u) { /* to some or to all, and nobody says who */
        ends = NET_WIRE | NET_US | NET_GUEST;
    } else if (memcmp(to, us, 6u) == 0) {
        ends = NET_US;
    } else if (memcmp(to, guest, 6u) == 0) {
        ends = NET_GUEST;
    } else {
        ends = NET_WIRE;
    }
    return ends & ~from;
}

uint8_t *net_ring_room(net_ring_t *r)
{
    const unsigned put = atomic_load_explicit(&r->put, memory_order_relaxed);
    const unsigned taken =
        atomic_load_explicit(&r->taken, memory_order_acquire);

    return (put - taken < NET_RING) ? r->at[put % NET_RING].frame : NULL;
}

void net_ring_put(net_ring_t *r, uint32_t len)
{
    const unsigned put = atomic_load_explicit(&r->put, memory_order_relaxed);

    r->at[put % NET_RING].len = (uint16_t)len;
    atomic_store_explicit(&r->put, put + 1u, memory_order_release);
}

const uint8_t *net_ring_oldest(net_ring_t *r, uint32_t *len)
{
    const unsigned taken =
        atomic_load_explicit(&r->taken, memory_order_relaxed);

    if (atomic_load_explicit(&r->put, memory_order_acquire) == taken) {
        return NULL;
    }
    *len = r->at[taken % NET_RING].len;
    return r->at[taken % NET_RING].frame;
}

void net_ring_taken(net_ring_t *r)
{
    const unsigned taken =
        atomic_load_explicit(&r->taken, memory_order_relaxed);

    atomic_store_explicit(&r->taken, taken + 1u, memory_order_release);
}
