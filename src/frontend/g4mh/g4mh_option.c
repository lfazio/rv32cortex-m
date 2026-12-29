/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_option.c - the option bytes: see g4mh_option.h.
 */

#include "g4mh/g4mh_option.h"

#include <string.h>

/* OPBT0 to OPBT40, the reserved ones as the manual asks for them. */
static const uint32_t k_shipped[] = {
    0x3FE30010u, 0x007B0000u, 0x7FFFFFFFu, 0xF9FB7EFEu, /*  0 */
    0x0C0C0C0Bu, 0xFFFFFFFFu, 0xFFFF3FCFu, 0xFFFFFFFFu, /*  4 */
    0xE04FFFFFu, 0xFFFC077Fu, 0xF9FD288Eu, 0xEFFFFFFFu, /*  8 */
    0xFFFFFFFDu, 0xFFFFFFFFu, 0xFF7F8004u, 0xFF7F0004u, /* 12 */
    0x74FFFF10u, 0xF9AAFCFCu, 0xC26BC1CEu, 0xFFFFC203u, /* 16 */
    0xCB88FFEFu, 0x065503CFu, 0xFD94FE31u, 0xFFFFFDFCu, /* 20 */
    0xFFFFFFFCu, 0xFFC0F3FFu, 0xFFFF0010u, 0xFFFF0000u, /* 24 */
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, /* 28 */
    0x60000055u, 0x60000056u, 0xF0F5EC03u, 0x0A180003u, /* 32 */
    0xF984C8FFu, 0x02EFFF55u, 0x00000000u, 0x00000000u, /* 36 */
    0xFF00FCFFu,                                        /* 40 */
};
#define SHIPPED ((unsigned)(sizeof(k_shipped) / sizeof(k_shipped[0])))

void g4mh_option_ship(uint32_t area[G4MH_OPTION_WORDS])
{
    /* The software's words and the reset vectors are nought. */
    memset(area, 0, G4MH_OPTION_SIZE);
    for (unsigned i = G4MH_OPBT(0u); i < G4MH_OPTION_WORDS; i++) {
        const unsigned n = i - G4MH_OPBT(0u);

        area[i] = (n < SHIPPED) ? k_shipped[n] : 0xFFFFFFFFu;
    }
}

void g4mh_option_read(const uint32_t area[G4MH_OPTION_WORDS],
                      g4mh_options_t *out)
{
    /* CKDIVMD: 11B for 800 MHz, 10B for 640 and 0xB for 480. */
    static const uint16_t k_sscg_mhz[4] = {480u, 480u, 640u, 800u};
    const uint32_t wdtb = area[G4MH_OPBT(1u)];
    const uint32_t clocks = area[G4MH_OPBT(11u)];
    const uint32_t ovf = ((wdtb >> G4MH_OPBT1_OVF_SHIFT) & 7u)
                         << G4MH_WDTB_MD_OVF_SHIFT;

    for (unsigned n = 0u; n < G4MH_WDTB_COUNT; n++) {
        /* Table 33.20: the interval is everyone's, the rest WDTB0's. */
        out->wdtb[n] = (g4mh_wdtb_options_t){
            .default_start = (wdtb & G4MH_OPBT1_RUN(n)) != 0u,
            .vac = (wdtb & G4MH_OPBT1_VAC) != 0u,
            .md = (uint8_t)(ovf | G4MH_WDTB_MD_WIE | G4MH_WDTB_MD_ERM |
                            G4MH_WDTB_MD_WS_MASK),
            .wost = G4MH_WDTB_WOST_RESET,
            .wis = 0u,
        };
    }
    out->wdtb[0].md = (uint8_t)(ovf | G4MH_WDTB_MD_ERM |
                                ((wdtb >> G4MH_OPBT1_WS0_SHIFT) & 3u));
    if ((wdtb & G4MH_OPBT1_INT0) != 0u) {
        out->wdtb[0].md |= G4MH_WDTB_MD_WIE;
    }
    if ((wdtb & G4MH_OPBT1_WMS0) != 0u) {
        out->wdtb[0].md |= G4MH_WDTB_MD_WMS;
    }
    out->wdtb[0].wost = (uint16_t)area[G4MH_OPBT(26u)];
    out->wdtb[0].wis = (uint16_t)area[G4MH_OPBT(27u)];

    out->clock = (g4mh_clock_options_t){
        .sscg_hz =
            1000000u * k_sscg_mhz[clocks >> G4MH_OPBT11_CKDIVMD_SHIFT],
        .start_pll = (clocks & G4MH_OPBT11_STARTUPPLL) == 0u,
        .geared_up = false,
    };
    out->hve =
        (area[G4MH_OPBT(9u)] >> G4MH_OPBT9_HVE_SHIFT) & G4MH_OPBT9_HVE_MASK;
    out->disabled = 0u;
    for (unsigned pe = 1u; pe < G4MH_WDTB_COUNT; pe++) {
        if ((area[G4MH_OPBT(3u)] & G4MH_OPBT3_DISABLE(pe)) != 0u) {
            out->disabled |= 1u << pe;
        }
    }
}
