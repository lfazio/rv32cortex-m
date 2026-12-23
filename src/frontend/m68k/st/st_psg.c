/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_psg.c - the YM2149. Its registers, and its port A, which is where an
 * ST keeps the lines nothing else had room for: the floppy drive and side,
 * RS-232's RTS and DTR, the printer's strobe. The sound is not made.
 */

#include "st.h"

#include <string.h>

enum { PORT_A = 14, PORT_B = 15 };

void st_psg_reset(st_t *s)
{
    memset(&s->psg, 0, sizeof(s->psg));
    /* The ports are inputs until register 7 says otherwise, and an input
     * nothing drives is high: no drive selected. */
    s->psg.reg[PORT_A] = 0xFFu;
    s->psg.reg[PORT_B] = 0xFFu;
}

uint8_t st_psg_read(st_t *s, uint32_t reg)
{
    if ((reg & 2u) != 0u) {
        return 0xFFu;
    }
    return (s->psg.select < 16u) ? s->psg.reg[s->psg.select] : 0xFFu;
}

void st_psg_write(st_t *s, uint32_t reg, uint8_t v)
{
    /* What each register holds; the other bits read as zero. */
    static const uint8_t k_bits[16] = {0xFFu, 0x0Fu, 0xFFu, 0x0Fu, 0xFFu, 0x0Fu,
                                       0x1Fu, 0xFFu, 0x1Fu, 0x1Fu, 0x1Fu, 0xFFu,
                                       0xFFu, 0x0Fu, 0xFFu, 0xFFu};

    if ((reg & 2u) == 0u) {
        s->psg.select = v; /* above 15 selects none (data sheet) */
    } else if (s->psg.select < 16u) {
        s->psg.reg[s->psg.select] = v & k_bits[s->psg.select];
    }
}

st_drive_t *st_psg_drive(st_t *s, uint32_t *side)
{
    const uint8_t port = s->psg.reg[PORT_A];

    *side = ((port & 1u) == 0u) ? 1u : 0u;
    if ((port & 2u) == 0u) {
        return &s->fdc.drive[0];
    }
    if ((port & 4u) == 0u) {
        return &s->fdc.drive[1];
    }
    return NULL;
}
