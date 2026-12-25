/* SPDX-License-Identifier: Apache-2.0 */
/*
 * report.h - a line for each thing a program checked, on the serial port the
 * platform's console is on. For the one source file of a program.
 */
#ifndef REPORT_H
#define REPORT_H

#include "tos.h"

#define HZ_200 (*(volatile uint32_t *)0x4BAu)

static uint32_t g_fails;

/* A TT's second modem port, which the platform may be on instead. */
#define MODEM_2 7
static uint32_t g_tt;

/* Which disk the files of a check are on, if it is not the floppy. */
static const char *g_on = "";

static void out_char(char c)
{
    Bconout(1, c);
    if (g_tt != 0u) {
        Bconout(MODEM_2, c);
    }
}

static void out(const char *s)
{
    for (; *s != '\0'; s++) {
        if (*s == '\n') {
            out_char('\r');
        }
        out_char(*s);
    }
}

static void out_dec(uint32_t v)
{
    char b[11];
    char *p = &b[10];

    *p = '\0';
    do {
        *--p = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    out(p);
}

static void check(const char *what, int ok, uint32_t v)
{
    out(ok ? "  ok   " : "  FAIL ");
    out(g_on);
    out(what);
    out(" ");
    out_dec(v);
    out("\n");
    g_fails += ok ? 0u : 1u;
}

/* The serial port is an interrupt's, behind a buffer: a STOP that masks it
 * would keep what is left of this in there. */
static void __attribute__((noreturn)) finish(const char *end)
{
    out_dec(g_fails);
    out(" failures\n");
    out(end);
    for (uint32_t i = 0u; i < 60u; i++) {
        Vsync();
    }
    park();
}

#endif /* REPORT_H */
