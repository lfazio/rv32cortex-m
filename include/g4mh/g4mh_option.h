/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_option.h - the option bytes, RH850/U2B section 63.12.
 *
 * Words of flash that the part reads at every reset, before the first
 * instruction: which cores there are, whether a watchdog is already
 * counting, whether the PLL is. They are flash, so they are part of the
 * program: a project's image has a segment for them beside its code, and
 * they are what it was shipped with where it has none.
 *
 * So this is a memory and not a device. It is filled with a U2B6's shipping
 * values when the address space is built, an ELF's segment then lands in it
 * like any other, and a reset reads it. A guest reads it as well, and cannot
 * write it: that takes the flash sequencer, which is not modelled.
 *
 * Three of its words are looked at here, and OPBT26 and OPBT27 for WDTB0's
 * two counts. The others are for what this machine does not have, or for
 * what it has without the choice (the crystal's frequency changes no clock
 * that is counted). The reset vectors are not looked at either: an image
 * says where it starts.
 */
#ifndef G4MH_OPTION_H
#define G4MH_OPTION_H

#include <stdbool.h>
#include <stdint.h>

#include "g4mh/g4mh_clock.h"
#include "g4mh/g4mh_wdtb.h"

/*
 * The Configuration Setting Area is at FF32_0800H, whichever of its two
 * copies is valid (table 63.11): from the software's own 32 words at 300H,
 * the reset vectors at 380H and OPBT0 at 3A0H to the last at 47CH.
 */
#define G4MH_OPTION_BASE 0xFF320B00u
#define G4MH_OPTION_WORDS 96u
#define G4MH_OPTION_SIZE (4u * G4MH_OPTION_WORDS)
#define G4MH_OPBT(n) (40u + (n)) /* the word of the area that is OPBTn */

/* OPBT1: the window watchdogs'. */
#define G4MH_OPBT1_WS0_SHIFT 16u
#define G4MH_OPBT1_VAC 0x00040000u
#define G4MH_OPBT1_INT0 0x00080000u
#define G4MH_OPBT1_OVF_SHIFT 20u
#define G4MH_OPBT1_WMS0 0x00800000u
#define G4MH_OPBT1_RUN(n) (0x01000000u << (n))
/* OPBT3: "PEn is disabled", which PE0 has none of. */
#define G4MH_OPBT3_DISABLE(pe) (0x01000000u << (pe))
/* OPBT9: "PEn_HVE", what HVCFG.HVE and IHVCFG.IHVE are out of reset. */
#define G4MH_OPBT9_HVE_SHIFT 8u
#define G4MH_OPBT9_HVE_MASK 0x3Fu
/* OPBT11: the clocks'. */
#define G4MH_OPBT11_STARTUPPLL 0x10000000u /* 0: started by the reset */
#define G4MH_OPBT11_CKDIVMD_SHIFT 30u

typedef struct g4mh_options {
    g4mh_wdtb_options_t wdtb[G4MH_WDTB_COUNT];
    g4mh_clock_options_t clock; /* geared_up is not theirs to say */
    uint32_t disabled;          /* a bit for each PE there is not */
    uint32_t hve;               /* and for each that starts virtualized */
} g4mh_options_t;

/* A U2B6 as it is shipped (table 63.48). */
void g4mh_option_ship(uint32_t area[G4MH_OPTION_WORDS]);

/* What a reset takes from them. */
void g4mh_option_read(const uint32_t area[G4MH_OPTION_WORDS],
                      g4mh_options_t *out);

#endif /* G4MH_OPTION_H */
