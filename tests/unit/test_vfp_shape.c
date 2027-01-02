/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_vfp_shape.c - what the Thumb-2 backend asks of a VFP instruction before it runs
 * it as it is, asked on a host: of each, which registers it reads and writes and how
 * wide, and which of six units has it. Three of those replay no IR here: a
 * Cortex-M4's, of FPv4, and two of doubles that have some of the halves, or none.
 */
#include "tests.h"

#include "../../src/backend/thumb2/vfp_shape.h"

#include <stdio.h>

static const struct {
    uint32_t w;
    uint32_t units;
    const char *reads;
    const char *wide;
    const char *text;
} k_rows[] = {
#define VFP_ROW(w, units, reads, wide, text) {w, units, reads, wide, text},
#include "vfp_shape_rows.h"
#undef VFP_ROW
};

/* MVFR0 to MVFR2, each as its own manual gives it: M4, M33, M7 with doubles, M55. */
static const uint32_t k_units[4][3] = {
    {0x10110021u, 0x11000011u, 0x00000000u},
    {0x10110021u, 0x11000011u, 0x00000040u},
    {0x10110221u, 0x12000011u, 0x00000040u},
    {0x10110221u, 0x12100211u, 0x00000040u},
};

void test_vfp_shape(void)
{
    for (size_t i = 0u; i < sizeof(k_rows) / sizeof(k_rows[0]); i++) {
        const uint32_t w = k_rows[i].w;
        const vfp_shape_t s = vfp_shape(w);
        const char *const r = k_rows[i].reads;
        const char *const d = k_rows[i].wide;
        bool ok = s.d == (r[0] == 'd') && s.n == (r[1] == 'n') && s.m == (r[2] == 'm') &&
                  s.wd == (r[3] == 'W');

        /* How wide, of those there are. */
        ok = ok && (!(s.d || s.wd) || s.dd == (d[0] == 'D')) &&
             (!s.n || s.nd == (d[1] == 'D')) && (!s.m || s.md == (d[2] == 'D'));
        for (uint32_t u = 0u; u < 4u; u++) {
            ok = ok && vfp_has(k_units[u], w) == ((k_rows[i].units >> u & 1u) != 0u);
        }
        if (!ok) {
            printf("  %s: %d%d%d%d %d%d%d, units %d%d%d%d\n", k_rows[i].text, s.d, s.n, s.m,
                   s.wd, s.dd, s.nd, s.md, vfp_has(k_units[0], w), vfp_has(k_units[1], w),
                   vfp_has(k_units[2], w), vfp_has(k_units[3], w));
        }
        CHECK(ok);
    }
    CHECK(sizeof(k_rows) / sizeof(k_rows[0]) == 165u);

    /* Of 16 bits, and more of them fraction than there are: each of the words that
     * binutils cannot be asked for, and the last that it can, none at all. */
    static const uint32_t k_fixed[] = {
        0xEEBA0A40u, 0xEEBB0A40u, 0xEEBE0A40u, 0xEEBF0A40u, 0xEEBA0B40u, 0xEEBF0B40u,
    };

    for (size_t i = 0u; i < sizeof(k_fixed) / sizeof(k_fixed[0]); i++) {
        for (uint32_t n = 0u; n < 32u; n++) {
            const uint32_t w = k_fixed[i] | n >> 1 | (n & 1u) << 5;

            CHECK_EQ(vfp_has(k_units[2], w), n <= 16u);
            CHECK(vfp_has(k_units[2], w | 0x80u)); /* and of 32, any */
        }
    }
    CHECK(vfp_has(k_units[0], 0xEEFC0A6Fu)); /* vcvtr.u32.f32 s1, s31: no fraction, that */
    CHECK(vfp_has(k_units[0], 0xEEFD0A6Fu));
    /* What no unit has: bits 9 and 8 clear, which are no width. */
    CHECK(!vfp_has(k_units[3], 0xEE321803u));

    /* Halves converted to singles and not to doubles (MVFR1, FPHP 1), by a unit of doubles. */
    static const uint32_t k_fp16[3] = {0x10110221u, 0x11000011u, 0x00000040u};

    CHECK(vfp_has(k_fp16, 0xEEF20A63u));  /* vcvtb.f32.f16 s1, s7 */
    CHECK(vfp_has(k_fp16, 0xEEF30A63u));
    CHECK(!vfp_has(k_fp16, 0xEEB21B63u)); /* vcvtb.f64.f16 d1, s7 */
    CHECK(!vfp_has(k_fp16, 0xEEF30B43u));

    static const uint32_t k_none[3] = {0x10110221u, 0x10000011u, 0x00000040u};

    CHECK(!vfp_has(k_none, 0xEEF20A63u)); /* nor with none of it */
    CHECK(vfp_has(k_none, 0xEE320A23u)); /* vadd.f32 s0, s4, s7: 2, where a conversion says so */
}
