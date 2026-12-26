/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_part.h - a later processor by its number, for the runners of
 * tests/m68k-check. A number that is none of them ends the run: one taken
 * for another would be a check of the wrong part.
 */
#ifndef M68K_PART_H
#define M68K_PART_H

#include "m68k/m68k_cpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if M68K_020

static inline m68k_model_t m68k_part(const char *number)
{
    static const struct {
        const char *number;
        m68k_model_t model;
    } k_part[] = {
        {"68020", M68K_MODEL_68020},
        {"68030", M68K_MODEL_68030},
        {"68040", M68K_MODEL_68040},
    };

    for (unsigned i = 0u; i < sizeof(k_part) / sizeof(k_part[0]); i++) {
        if (strcmp(number, k_part[i].number) == 0) {
            return k_part[i].model;
        }
    }
    fprintf(stderr, "no processor %s\n", number);
    exit(2);
}

#endif

#endif /* M68K_PART_H */
