/* SPDX-License-Identifier: Apache-2.0 */
/*
 * copyfile.c - a program for any machine that has EmuTOS, an Amiga with it: it
 * copies \IN.BIN to \OUT.BIN and deletes \GONE.BIN, by GEMDOS alone. What it
 * did is on the disk, where tests/guest/amiga/boot-emutos.py looks.
 */
#include "tos.h"

static uint8_t g_buffer[6000]; /* neither a sector's size nor a cluster's */

int main(void)
{
    long in, out, n;

    in = Fopen("\\IN.BIN", 0);
    out = Fcreate("\\OUT.BIN", 0);
    if (in < 0 || out < 0) {
        return 1;
    }
    while ((n = Fread(in, sizeof(g_buffer), g_buffer)) > 0) {
        if (Fwrite(out, n, g_buffer) != n) {
            return 1;
        }
    }
    (void)Fclose(in);
    (void)Fclose(out);
    (void)Fdelete("\\GONE.BIN");
    return 0;
}
