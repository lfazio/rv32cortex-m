/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mac.c - the address of an STM32 on a link that carries Ethernet frames.
 */
#include "board.h"
#include "board_hal.h"
#include "emu_ether.h"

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
