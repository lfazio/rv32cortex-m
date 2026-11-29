/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ppc_fpu.c - the e200z7's embedded FP unit, one operation per line.
 *
 * For tests/ppc-check/efpu.py, which holds the other opinion: it reads
 *
 *     <mnemonic> <spefscr> <rA> <rB> <rD>
 *
 * (hex but for the name), runs ppc_fpu_exec, and prints rD, SPEFSCR,
 * what it returned (0, or the IVOR of the interrupt it asks for) and
 * the CR field a compare wrote. An evfs* name takes both halves of each
 * register instead -- <mnemonic> <spefscr> <rA hi> <rA lo> <rB hi>
 * <rB lo> <rD hi> <rD lo> -- runs ppc_fpu_vexec and prints rD's two
 * halves before the rest. Nothing here decides whether an answer is
 * right.
 */
#include "ppc/ppc_cpu.h"
#include "ppc/ppc_decode.h"
#include "ppc/ppc_fpu.h"

#include <stdio.h>
#include <string.h>

int main(void)
{
    static ppc_cpu_t c;
    char line[256];

    while (fgets(line, sizeof(line), stdin) != NULL) {
        char name[32];
        unsigned spefscr, a, b, d, ah, bh, dh;
        uint32_t id = PPC_M_COUNT;
        uint32_t ret;

        if (sscanf(line, "%31s", name) != 1) {
            continue;
        }
        for (uint32_t k = 0u; k < PPC_M_COUNT; k++) {
            /* The semantics are the decoder's own, found by the name
             * the assembler uses. */
            if (strcmp(ppc_mn_name(k), name) == 0) {
                id = k;
                break;
            }
        }
        if (id == PPC_M_COUNT) {
            printf("? unknown %s\n", name);
            continue;
        }
        c.spefscr = 0u;
        memset(c.crf, 0, sizeof(c.crf));
        if (ppc_mn_sem(id) == PPC_S_EVFS) {
            /*
             * The vector half: <name> <spefscr> <rA hi> <rA lo> <rB hi>
             * <rB lo> <rD hi> <rD lo>, and rD both halves, SPEFSCR, the
             * return and the CR field back.
             */
            if (sscanf(line, "%31s %x %x %x %x %x %x %x", name, &spefscr, &ah, &a,
                       &bh, &b, &dh, &d) != 8) {
                printf("? short %s\n", name);
                continue;
            }
            c.spefscr = spefscr;
            c.gprh[3] = dh;
            c.r[3] = d;
            c.gprh[4] = ah;
            c.r[4] = a;
            c.gprh[5] = bh;
            c.r[5] = b;
            ret = ppc_fpu_vexec(&c, id, 3u, 4u, 5u, 2u);
            printf("%08x %08x %08x %u %x\n", (unsigned)c.gprh[3], (unsigned)c.r[3],
                   (unsigned)c.spefscr, (ret == PPC_EXC_NONE) ? 0u : (unsigned)ret,
                   (unsigned)c.crf[2]);
            continue;
        }
        if (sscanf(line, "%31s %x %x %x %x", name, &spefscr, &a, &b, &d) != 5) {
            printf("? short %s\n", name);
            continue;
        }
        c.spefscr = spefscr;
        c.r[3] = d;
        c.r[4] = a;
        c.r[5] = b;
        ret = ppc_fpu_exec(&c, ppc_mn_sem(id), 3u, 4u, 5u, 2u);
        printf("%08x %08x %u %x\n", (unsigned)c.r[3], (unsigned)c.spefscr,
               (ret == PPC_EXC_NONE) ? 0u : (unsigned)ret, (unsigned)c.crf[2]);
    }
    return 0;
}
