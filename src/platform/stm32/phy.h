/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy.h - the PHY beside an STM32's Ethernet controller, by the registers that
 * IEEE 802.3's clause 22 gives every one of them, so that which it is matters
 * to nobody. The two wires to it are the controller's: read and write.
 */
#ifndef EMU_PHY_H
#define EMU_PHY_H

#include "emu_ether.h"

typedef struct {
    bool (*read)(uint8_t phy, uint8_t reg, uint16_t *value);
    bool (*write)(uint8_t phy, uint8_t reg, uint16_t value);
    uint8_t addr;
} phy_t;

/* Find it, reset it and let it agree with the other end; NULL, or why not. */
const char *phy_init(phy_t *p);
emu_ether_link_t phy_link(const phy_t *p);

#endif
