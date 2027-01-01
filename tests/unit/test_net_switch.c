/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_net_switch.c - which end a frame goes to, and the frames between two
 * tasks (src/net/net_switch.c).
 */

#include "tests.h"

#include <limits.h>
#include <string.h>

#include "../../src/net/net_switch.c"

static const uint8_t k_us[6] = {0x02, 0xD4, 0xC6, 0xC5, 0x68, 0xCF};
static const uint8_t k_guest[6] = {0x02, 0xD4, 0xC6, 0xC5, 0x68, 0xCD};

static void test_ends(void)
{
    /* Whom it is for, and where that leads from each of the three. */
    static const struct {
        uint8_t to[6];
        uint32_t wire, us, guest;
    } k[] = {
        /* to everybody, and to a group: the other two */
        {{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
         NET_US | NET_GUEST,
         NET_WIRE | NET_GUEST,
         NET_WIRE | NET_US},
        {{0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB},
         NET_US | NET_GUEST,
         NET_WIRE | NET_GUEST,
         NET_WIRE | NET_US},
        /* to one of us, by its whole address; to itself, nowhere */
        {{0x02, 0xD4, 0xC6, 0xC5, 0x68, 0xCF}, NET_US, 0u, NET_US},
        {{0x02, 0xD4, 0xC6, 0xC5, 0x68, 0xCD}, NET_GUEST, NET_GUEST, 0u},
        /* to somebody else: out, and what the wire brought of it goes nowhere */
        {{0x02, 0xD4, 0xC6, 0xC5, 0x68, 0xCE}, 0u, NET_WIRE, NET_WIRE},
        {{0x06, 0xD4, 0xC6, 0xC5, 0x68, 0xCF}, 0u, NET_WIRE, NET_WIRE},
        {{0x02, 0xD4, 0xC6, 0xC4, 0x68, 0xCD}, 0u, NET_WIRE, NET_WIRE},
        {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 0u, NET_WIRE, NET_WIRE},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK_EQ(net_ends(k[i].to, NET_WIRE, k_us, k_guest), k[i].wire);
        CHECK_EQ(net_ends(k[i].to, NET_US, k_us, k_guest), k[i].us);
        CHECK_EQ(net_ends(k[i].to, NET_GUEST, k_us, k_guest), k[i].guest);
    }
}

/* Put and taken at every fill there is, from a count of `from` on. */
static void ring_from(unsigned from)
{
    static net_ring_t r;
    uint32_t put = 0u, taken = 0u, len;

    (void)memset(&r, 0, sizeof(r));
    atomic_store(&r.put, from);
    atomic_store(&r.taken, from);
    CHECK(net_ring_oldest(&r, &len) == NULL);

    for (unsigned turn = 0u; turn < 40u; turn++) {
        /* 1, 2, 3, 4 and then one that there is no room for */
        const unsigned more = 1u + turn % (NET_RING + 1u);

        for (unsigned k = 0u; k < more; k++) {
            uint8_t *const to = net_ring_room(&r);

            CHECK_EQ(to != NULL, put - taken < NET_RING);
            if (to == NULL) {
                break;
            }
            /* The longest there is, at times: its end is its own. */
            len = (put % 3u == 0u) ? EMU_ETHER_FRAME : 60u + put;
            (void)memset(to, (int)(put + 1u), len);
            net_ring_put(&r, len);
            put++;
        }
        for (unsigned k = 0u; k <= turn % (NET_RING + 1u) && taken != put;
             k++) {
            const uint8_t *const f = net_ring_oldest(&r, &len);
            const uint32_t want =
                (taken % 3u == 0u) ? EMU_ETHER_FRAME : 60u + taken;

            if (f == NULL) {
                CHECK(false);
                return;
            }
            CHECK_EQ(len, want);
            CHECK_EQ(f[0], (uint8_t)(taken + 1u));
            CHECK_EQ(f[len - 1u], (uint8_t)(taken + 1u));
            /* asked for twice, it is the same: it stays until it is taken */
            CHECK(net_ring_oldest(&r, &len) == f);
            net_ring_taken(&r);
            taken++;
        }
        CHECK_EQ(net_ring_oldest(&r, &len) == NULL, put == taken);
    }
    CHECK(put > 40u); /* that it went round */
}

void test_net_switch(void)
{
    test_ends();
    ring_from(0u);
    ring_from(UINT_MAX - 9u); /* and over the end of the counts */
}
