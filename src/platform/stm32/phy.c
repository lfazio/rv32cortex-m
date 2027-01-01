/* SPDX-License-Identifier: Apache-2.0 */
/* phy.c - see phy.h. */
#include "phy.h"

#include "board.h"
#include "board_hal.h"

#define BMCR 0u /* basic control */
#define BMCR_RESET 0x8000u
#define BMCR_AUTONEG 0x1000u
#define BMCR_RESTART 0x0200u
#define BMSR 1u /* basic status */
#define BMSR_LINK 0x0004u
#define BMSR_AGREED 0x0020u
#define ID1 2u
#define ID2 3u
#define ANAR 4u /* what this end can do */
#define ANLPAR 5u /* and the other */
#define CAN_100_FULL 0x0100u
#define CAN_100_HALF 0x0080u
#define CAN_10_FULL 0x0040u
#define CAN_10_HALF 0x0020u
#define CAN_SELECTOR 0x0001u /* 802.3 */

static void wait_ms(uint32_t ms)
{
    const uint32_t per = board_clock_hz() / 1000u;

    while (ms-- != 0u) {
        const uint32_t since = board_cycles();

        while ((board_cycles() - since) < per) {
        }
    }
}

const char *phy_init(phy_t *p)
{
    uint16_t v = 0xFFFFu;
    bool found = false;

    /* Which of the thirty-two it answers to is two resistors of the board's. */
    for (uint8_t a = 0u; a < 32u && !found; a++) {
        uint16_t id;

        if (p->read(a, ID1, &id) && id != 0xFFFFu && id != 0u) {
            p->addr = a;
            found = true;
        }
    }
    if (!found) {
        return "no PHY answers";
    }

    if (!p->write(p->addr, BMCR, BMCR_RESET)) {
        return "the PHY takes no command";
    }
    for (unsigned k = 0u; k < 500u && (v & BMCR_RESET) != 0u; k++) { /* 0.5 s at most */
        wait_ms(1u);
        (void)p->read(p->addr, BMCR, &v);
    }
    if ((v & BMCR_RESET) != 0u) {
        return "the PHY does not come out of its reset";
    }
    (void)p->write(p->addr, ANAR, CAN_100_FULL | CAN_100_HALF | CAN_10_FULL |
                                      CAN_10_HALF | CAN_SELECTOR);
    (void)p->write(p->addr, BMCR, BMCR_AUTONEG | BMCR_RESTART);
    return NULL;
}

/*
 * An address that nobody gave: bit 1 of the first byte says so, and the other
 * five are the part's serial number, which two parts of one wafer differ in by
 * a few bits, multiplied over all of them (FNV-1a).
 */
void board_ether_mac(uint8_t mac[6])
{
    const uint32_t id[3] = {HAL_GetUIDw0(), HAL_GetUIDw1(), HAL_GetUIDw2()};
    uint64_t h = 0xCBF29CE484222325u;

    for (unsigned k = 0u; k < 12u; k++) {
        h = (h ^ ((id[k / 4u] >> (8u * (k % 4u))) & 0xFFu)) * 0x100000001B3u;
    }
    mac[0] = 0x02u;
    for (unsigned k = 1u; k < 6u; k++) {
        mac[k] = (uint8_t)(h >> (8u * k));
    }
}

emu_ether_link_t phy_link(const phy_t *p)
{
    emu_ether_link_t l = {false, false, 0u};
    uint16_t status;
    uint16_t ours;
    uint16_t theirs;

    /* Twice: the link's bit says that it has been down since it was last
     * read, and only then that it is. */
    if (!p->read(p->addr, BMSR, &status) || !p->read(p->addr, BMSR, &status) ||
        (status & (BMSR_LINK | BMSR_AGREED)) != (BMSR_LINK | BMSR_AGREED) ||
        !p->read(p->addr, ANAR, &ours) || !p->read(p->addr, ANLPAR, &theirs)) {
        return l;
    }

    /* The best that both can, in the order of 802.3's annex 28B. An end that
     * agrees to nothing is heard at its speed and is half duplex. */
    const uint16_t both = ours & theirs;

    l.up = true;
    l.mbps = ((both & (CAN_100_FULL | CAN_100_HALF)) != 0u) ? 100u : 10u;
    l.full = ((both & CAN_100_FULL) != 0u) ||
             ((both & CAN_100_HALF) == 0u && (both & CAN_10_FULL) != 0u);
    return l;
}
