/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_dis.c - the 68000 decoder and disassembler, driven from a script.
 *
 *     m68k-dis < words
 *
 * Each input line is `pc w0 [w1 ...]` in hex. Each output line is the
 * length the decoder gives in words and, after a tab, the text.
 * tests/m68k-check/check.py is what asks.
 */

#include "m68k/m68k_decode.h"
#include "m68k/m68k_disasm.h"

#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    char line[256];

    while (fgets(line, sizeof(line), stdin) != NULL) {
        char *p = line;
        char text[128];
        uint16_t w[5];
        unsigned n = 0u;
        const uint32_t pc = (uint32_t)strtoul(p, &p, 16);
        m68k_insn_t d;

        while (n < 5u) {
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
        m68k_decode(w[0], &d);
        (void)m68k_disasm_words(text, sizeof(text), pc, w, n);
        printf("%u\t%s\n", d.words, text);
    }
    return 0;
}
