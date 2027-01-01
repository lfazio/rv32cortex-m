/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_dhcpd.c - what the other end of the board's USB cable may ask of its
 * DHCP server (src/net/net_dhcpd.c), against a reading of RFC 2131 written
 * beside it.
 *
 * The input is a question. Its first byte says how much of one: one in four is
 * the packet as it is, and the others give a good header, its addresses out of
 * those that mean something here, and the rest of the input for options.
 *
 * What is held: who is answered, with what, in which fields and options, and
 * that the answer is a packet that ends. Built only with -DEMU_FUZZ=ON.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/net/net_dhcpd.c"

#define HOLD(x)                                                                \
    do {                                                                       \
        if (!(x)) {                                                            \
            (void)fprintf(stderr, "fuzz-dhcpd: %s (line %d)\n", #x, __LINE__); \
            abort();                                                           \
        }                                                                      \
    } while (0)

static const emu_dhcpd_t k_server = {
    {192, 168, 7, 2}, {192, 168, 7, 1}, {255, 255, 255, 0}, 3600u};
static const uint8_t k_zero[16];

typedef struct {
    const uint8_t *at; /* NULL: not there */
    unsigned len;
} field_t;

/* Every option at once, the first of each; false where one goes past the end.
 * What is before it has been said. */
static bool options(const uint8_t *p, size_t n, field_t o[256])
{
    const uint8_t *const end = p + n;

    (void)memset(o, 0, 256u * sizeof(*o));
    while (p != end) {
        const unsigned which = *p++;

        if (which == 255u) {
            return true;
        }
        if (which == 0u) {
            continue;
        }
        if (p == end || (size_t)(end - p) <= *p) {
            return false;
        }
        if (o[which].at == NULL) {
            o[which] = (field_t){p + 1, *p};
        }
        p += 1u + *p;
    }
    return false; /* with no end */
}

static bool is(field_t f, const void *what, unsigned len)
{
    return f.at != NULL && f.len == len && memcmp(f.at, what, len) == 0;
}

static unsigned long g_offers, g_acks, g_naks, g_informs, g_silent, g_direct;

static void stats(void)
{
    (void)fprintf(stderr,
                  "dhcpd: %lu offers, %lu acks, %lu naks, %lu informs, %lu to "
                  "one address, %lu not answered\n",
                  g_offers, g_acks, g_naks, g_informs, g_direct, g_silent);
}

static void check(const uint8_t *q, size_t n)
{
    static uint8_t a[EMU_DHCPD_ANSWER];
    static field_t in[256], out[256];
    bool all = false;
    const uint32_t len = emu_dhcpd_answer(&k_server, q, (uint32_t)n, a, &all);
    unsigned say = 0u;

    if (n > 240u && q[0] == 1u && q[1] == 1u && q[2] == 6u &&
        memcmp(&q[24], k_zero, 4u) == 0 &&
        memcmp(&q[236], "\x63\x82\x53\x63", 4u) == 0) {
        (void)options(&q[240], n - 240u, in);
        if (is(in[53], "\1", 1u)) {
            say = 2u;
        } else if (is(in[53], "\3", 1u) &&
                   (in[54].at == NULL || is(in[54], k_server.us, 4u))) {
            const bool right = (in[50].at != NULL && in[50].len == 4u)
                                   ? is(in[50], k_server.them, 4u)
                                   : memcmp(&q[12], k_server.them, 4u) == 0;

            say = right ? 5u : 6u;
        } else if (is(in[53], "\10", 1u) && memcmp(&q[12], k_zero, 4u) != 0) {
            say = 8u;
        }
    }
    if (say == 0u) {
        HOLD(len == 0u);
        g_silent++;
        return;
    }
    HOLD(len >= 300u && len <= sizeof(a));
    HOLD(a[0] == 2u && a[1] == 1u && a[2] == 6u && a[3] == 0u);
    HOLD(memcmp(&a[4], &q[4], 4u) == 0 && memcmp(&a[10], &q[10], 2u) == 0);
    HOLD(memcmp(&a[8], k_zero, 2u) == 0 && memcmp(&a[20], k_zero, 8u) == 0);
    HOLD(memcmp(&a[28], &q[28], 16u) == 0);
    for (unsigned k = 44u; k < 236u; k++) {
        HOLD(a[k] == 0u); /* no server's name, and no file to start from */
    }
    HOLD(memcmp(&a[12], (say == 5u || say == 8u) ? &q[12] : k_zero, 4u) == 0);
    HOLD(memcmp(&a[16], (say == 2u || say == 5u) ? k_server.them : k_zero,
                4u) == 0);
    HOLD(all == (say == 6u || memcmp(&q[12], k_zero, 4u) == 0));

    HOLD(options(&a[240], len - 240u, out));
    const uint8_t type = (uint8_t)((say == 8u) ? 5u : say);

    HOLD(is(out[53], &type, 1u) && is(out[54], k_server.us, 4u));
    HOLD((out[1].at != NULL) == (say != 6u));
    HOLD(say == 6u || is(out[1], k_server.mask, 4u));
    HOLD((out[51].at != NULL) == (say == 2u || say == 5u));
    HOLD(out[51].at == NULL || is(out[51], "\x00\x00\x0E\x10", 4u));
    HOLD((out[61].at != NULL) == (in[61].at != NULL));
    HOLD(in[61].at == NULL || is(out[61], in[61].at, in[61].len));
    for (unsigned k = 1u; k < 255u; k++) {
        HOLD(out[k].at == NULL || k == 1u || k == 51u || k == 53u || k == 54u ||
             k == 61u);
    }
    g_offers += say == 2u;
    g_acks += say == 5u;
    g_naks += say == 6u;
    g_informs += say == 8u;
    g_direct += !all;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static bool told;

    if (!told) {
        told = true;
        if (getenv("FUZZ_STATS") != NULL) {
            (void)atexit(stats);
        }
    }
    if (size < 4u) {
        return 0;
    }

    /* Its length to the byte, so that a read past it is one. */
    const bool whole = (data[0] & 3u) == 0u;
    const size_t rest = size - 4u;
    uint8_t lead[16];
    size_t leads = 0u;
    static const uint8_t *const who[4] = {k_zero, k_server.them, k_server.us,
                                          (const uint8_t *)"\x0A\0\0\1"};

    if (!whole) {
        static const uint8_t k_type[8] = {1, 3, 3, 3, 8, 4, 7, 2};

        /* The three options that decide, there or not, before the input's. */
        lead[leads++] = 53u;
        lead[leads++] = 1u;
        lead[leads++] = k_type[data[1] & 7u];
        if ((data[1] & 0x08u) != 0u) {
            lead[leads++] = 50u;
            lead[leads++] = 4u;
            (void)memcpy(&lead[leads], who[(data[1] >> 4) & 3u], 4u);
            leads += 4u;
        }
        if ((data[1] & 0x40u) != 0u) {
            lead[leads++] = 54u;
            lead[leads++] = 4u;
            (void)memcpy(&lead[leads], who[(data[1] & 0x80u) ? 3u : 2u], 4u);
            leads += 4u;
        }
    }

    const size_t n = whole ? rest : 240u + leads + rest;
    uint8_t *const q = (uint8_t *)malloc((n != 0u) ? n : 1u);

    HOLD(q != NULL);
    if (whole) {
        (void)memcpy(q, &data[4], rest);
    } else {
        for (size_t k = 0u; k < 240u; k++) {
            q[k] = (uint8_t)(data[2] * (k + 1u) + data[3]);
        }
        q[0] = q[1] = 1u;
        q[2] = 6u;
        (void)memcpy(&q[12], who[(data[0] >> 2) & 3u], 4u);
        (void)memcpy(&q[24], k_zero, 4u);
        (void)memcpy(&q[236], "\x63\x82\x53\x63", 4u);
        if ((data[0] & 0xF0u) == 0xF0u) {
            q[(data[2] % 3u == 2u) ? 236u + data[3] % 4u : data[3] % 28u] ^=
                1u; /* one of them wrong */
        }
        (void)memcpy(&q[240], lead, leads);
        (void)memcpy(&q[240u + leads], &data[4], rest);
    }
    check(q, n);
    free(q);
    return 0;
}
