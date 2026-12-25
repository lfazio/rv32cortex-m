/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_dis.c - the 68000 decoder and disassembler, driven from a script.
 *
 *     m68k-dis [68020|68030] < words
 *
 * Each input line is `pc w0 [w1 ...]` in hex. Each output line is the
 * length the decoder gives in words and, after a tab, the text.
 * tests/m68k-check/check.py is what asks.
 */

#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"
#include "m68k/m68k_disasm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WORDS 12u

int main(int argc, char **argv)
{
    char line[256];
    const uint32_t part = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 10) : 68000u;

#if !M68K_020
    if (part != 68000u) {
        fprintf(stderr, "m68k-dis: built without the later processors\n");
        return 2;
    }
#endif
    while (fgets(line, sizeof(line), stdin) != NULL) {
        char *p = line;
        char text[128];
        uint16_t w[WORDS] = {0};
        unsigned n = 0u;
        uint32_t len;
        const uint32_t pc = (uint32_t)strtoul(p, &p, 16);
        m68k_insn_t d;

        while (n < WORDS) {
            char *end;
            const unsigned long v = strtoul(p, &end, 16);

            if (end == p) {
                break;
            }
            w[n++] = (uint16_t)v;
            p = end;
        }
        if (n == 0u) {
            continue;
        }
#if M68K_020
        if (part != 68000u) {
            const m68k_model_t model = (part == 68030u) ? M68K_MODEL_68030 : M68K_MODEL_68020;

            m68020_decode(w[0], model, &d);
            (void)m68020_disasm_words(text, sizeof(text), pc, w, n, model);
            len = m68020_length(&d, w);
            if (strncmp(text, ".short", 6u) == 0) { /* the word alone, to a listing */
                len = 1u;
            }
            printf("%u\t%s\n", len, text);
            continue;
        }
#endif
        m68k_decode(w[0], &d);
        len = d.words;
        (void)m68k_disasm_words(text, sizeof(text), pc, w, n);
        printf("%u\t%s\n", len, text);
    }
    return 0;
}
