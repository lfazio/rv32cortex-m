/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_dhcpd.c - what the board answers to the PC at the other end of its USB
 * cable (src/net/net_dhcpd.c), by RFC 2131's own tables: 3, what each answer
 * holds, and 4.3.2's four reasons for a DHCPREQUEST.
 */

#include "tests.h"

#include <string.h>

#include "../../src/net/net_dhcpd.c"

static const emu_dhcpd_t k_server = {
    .us = {192, 168, 8, 2},
    .them = {192, 168, 8, 1},
    .mask = {255, 255, 255, 0},
    .lease_s = 0x01020304u,
};

static uint8_t g_q[1024];
static uint32_t g_n;
static uint8_t g_a[EMU_DHCPD_ANSWER];
static bool g_all;

/* A question, without its options: the fields by their offsets in figure 1. */
static void ask(uint8_t type)
{
    static const uint8_t head[12] = {1,    1,    6,    0,    0xDE, 0xAD,
                                     0xBE, 0xEF, 0x12, 0x34, 0x80, 0x00};
    static const uint8_t mac[6] = {2, 0x95, 0x0C, 0x6E, 0xDB, 0x28};
    static const uint8_t cookie[4] = {99, 130, 83, 99};

    (void)memset(g_q, 0, sizeof(g_q));
    (void)memcpy(g_q, head, sizeof(head));
    (void)memset(&g_q[16], 0x5A, 8u); /* what a client leaves at nought, and */
    (void)memcpy(&g_q[28], mac, sizeof(mac));
    (void)memset(&g_q[44], 0x5A, 192u); /* is not to come back if it does not */
    (void)memcpy(&g_q[236], cookie, sizeof(cookie));
    g_q[240] = 53;
    g_q[241] = 1;
    g_q[242] = type;
    g_q[243] = 255;
    g_n = 244u;
}

static void with(uint8_t option, const char *value, uint8_t len)
{
    g_q[g_n - 1u] = option;
    g_q[g_n] = len;
    (void)memcpy(&g_q[g_n + 1u], value, len);
    g_n += 2u + len;
    g_q[g_n - 1u] = 255;
}

static uint32_t answer(void)
{
    g_all = false;
    (void)memset(g_a, 0xA5, sizeof(g_a));
    return emu_dhcpd_answer(&k_server, g_q, g_n, g_a, &g_all);
}

#define NOBODY "\0\0\0\0"
#define THEM "\xC0\xA8\x08\x01"
#define US "\xC0\xA8\x08\x02"
#define OTHER "\xC0\xA8\x01\x5C"

/* The answer whole: the fields of table 3, then `options` and nothing. */
static void is(uint32_t n, const char *ciaddr, const char *yiaddr,
               const char *options, uint32_t len)
{
    unsigned more = 0u;

    CHECK_EQ(n, 300u);
    CHECK_EQ(g_a[0], 2u); /* BOOTREPLY */
    CHECK(memcmp(&g_a[1], &g_q[1], 2u) == 0);
    CHECK_EQ(g_a[3], 0u);
    CHECK(memcmp(&g_a[4], &g_q[4], 4u) == 0); /* xid */
    CHECK_EQ(g_a[8] | g_a[9], 0u);
    CHECK(memcmp(&g_a[10], &g_q[10], 2u) == 0); /* flags */
    CHECK(memcmp(&g_a[12], ciaddr, 4u) == 0);
    CHECK(memcmp(&g_a[16], yiaddr, 4u) == 0);
    CHECK(memcmp(&g_a[20], "\0\0\0\0\0\0\0\0", 8u) == 0); /* siaddr, giaddr */
    CHECK(memcmp(&g_a[28], &g_q[28], 16u) == 0);
    for (unsigned k = 44u; k < 236u; k++) {
        more |= g_a[k]; /* sname and file */
    }
    CHECK_EQ(more, 0u);
    CHECK(memcmp(&g_a[236], "\x63\x82\x53\x63", 4u) == 0);
    CHECK(memcmp(&g_a[240], options, len) == 0);
    for (unsigned k = 240u + len; k < 300u; k++) {
        more |= g_a[k];
    }
    CHECK_EQ(more, 0u);
}

#define OFFERED                                                                \
    "\x35\x01\x02\x36\x04" US "\x01\x04\xFF\xFF\xFF\x00\x33\x04\1\2\3\4\xFF"
#define GIVEN                                                                  \
    "\x35\x01\x05\x36\x04" US "\x01\x04\xFF\xFF\xFF\x00\x33\x04\1\2\3\4\xFF"
#define REFUSED "\x35\x01\x06\x36\x04" US "\xFF"
#define TOLD "\x35\x01\x05\x36\x04" US "\x01\x04\xFF\xFF\xFF\x00\xFF"

static void test_four_steps(void)
{
    ask(1);
    with(50, OTHER, 4); /* what it would like */
    with(55, "\1\3\6\17", 4);
    is(answer(), NOBODY, THEM, OFFERED, sizeof(OFFERED) - 1u);
    CHECK(g_all);

    /* SELECTING: the server's identifier and the address offered. */
    ask(3);
    with(54, US, 4);
    with(50, THEM, 4);
    is(answer(), NOBODY, THEM, GIVEN, sizeof(GIVEN) - 1u);
    CHECK(g_all);

    /* RENEWING and REBINDING: its own address alone, and it is told there. */
    ask(3);
    (void)memcpy(&g_q[12], THEM, 4u);
    is(answer(), THEM, THEM, GIVEN, sizeof(GIVEN) - 1u);
    CHECK(!g_all);

    /* INIT-REBOOT: what it had before, and no server. */
    ask(3);
    with(50, THEM, 4);
    is(answer(), NOBODY, THEM, GIVEN, sizeof(GIVEN) - 1u);
    CHECK(g_all);
}

static void test_refused(void)
{
    /* What it had on another network, asked for, and held. */
    ask(3);
    with(50, OTHER, 4);
    is(answer(), NOBODY, NOBODY, REFUSED, sizeof(REFUSED) - 1u);
    CHECK(g_all);
    ask(3);
    (void)memcpy(&g_q[12], OTHER, 4u);
    is(answer(), NOBODY, NOBODY, REFUSED, sizeof(REFUSED) - 1u);
    CHECK(g_all); /* it has to hear it, whatever address it thinks it has */
    ask(3);
    is(answer(), NOBODY, NOBODY, REFUSED, sizeof(REFUSED) - 1u);
}

static void test_inform(void)
{
    ask(8);
    (void)memcpy(&g_q[12], OTHER, 4u);
    is(answer(), OTHER, NOBODY, TOLD, sizeof(TOLD) - 1u);
    CHECK(!g_all);
    ask(8);
    CHECK_EQ(answer(), 0u);
}

/* Not ours to answer, and nothing that is not a question whole. */
static void test_silent(void)
{
    ask(3);
    with(54, OTHER, 4);
    with(50, THEM, 4);
    CHECK_EQ(answer(), 0u);
    ask(3);
    with(54, US, 3);
    with(50, THEM, 4);
    CHECK_EQ(answer(), 0u);

    for (unsigned type = 0u; type < 256u; type++) {
        ask((uint8_t)type);
        with(50, THEM, 4);
        CHECK((answer() != 0u) == (type == 1u || type == 3u));
    }

    /* Each field that says what it is, wrong by itself. */
    static const uint16_t says[] = {0, 1, 2, 24, 27, 236, 237, 238, 239, 241};

    for (unsigned k = 0u; k < sizeof(says) / sizeof(says[0]); k++) {
        ask(1);
        CHECK(answer() != 0u);
        g_q[says[k]] ^= 0x10u;
        CHECK_EQ(answer(), 0u);
    }

    /* Cut anywhere before its type is whole. */
    ask(1);
    for (g_n = 0u; g_n < 243u; g_n++) {
        CHECK_EQ(answer(), 0u);
    }
    g_n = 243u; /* and with no end */
    CHECK_EQ(answer(), 300u);
}

static void test_options(void)
{
    char id[255];

    /* What is before the type, and between: pads, and an option not ours. */
    ask(0);
    g_n = 241u;
    for (unsigned k = 0u; k < 5u; k++) {
        g_q[g_n - 1u] = 0u;
        g_q[g_n++] = 255;
    }
    with(12, "\x35\x01\x03", 3);
    with(53, "\x01", 1);
    is(answer(), NOBODY, THEM, OFFERED, sizeof(OFFERED) - 1u);

    /* After the end there is nothing. */
    ask(3);
    g_q[g_n] = 50;
    g_q[g_n + 1u] = 4;
    (void)memcpy(&g_q[g_n + 2u], THEM, 4u);
    g_n += 6u;
    CHECK_EQ(answer(), 300u);
    CHECK_EQ(g_a[242], 6u);

    /* A length that goes past the packet: as if it were not there. */
    ask(3);
    with(50, THEM, 4);
    g_n -= 2u;
    CHECK_EQ(answer(), 300u);
    CHECK_EQ(g_a[242], 6u);

    /* No address, in three bytes: the one that it has is meant. */
    ask(3);
    with(50, THEM, 3);
    (void)memcpy(&g_q[12], THEM, 4u);
    CHECK_EQ(answer(), 300u);
    CHECK_EQ(g_a[242], 5u);

    /* What the client calls itself comes back: nothing, in the packet's last
     * two bytes, and the longest there can be. */
    ask(1);
    with(61, "", 0);
    g_n--;
    CHECK_EQ(answer(), 300u);
    CHECK(memcmp(&g_a[261], "\x3D\x00\xFF", 3u) == 0);
    for (unsigned k = 0u; k < sizeof(id); k++) {
        id[k] = (char)(k * 7u + 1u);
    }
    ask(1);
    with(61, id, 255);
    CHECK_EQ(answer(), 240u + 3u + 6u + 6u + 6u + 257u + 1u);
    CHECK_EQ(g_a[261], 61u);
    CHECK_EQ(g_a[262], 255u);
    CHECK(memcmp(&g_a[263], id, 255u) == 0);
    CHECK_EQ(g_a[518], 255u);
}

void test_dhcpd(void)
{
    test_four_steps();
    test_refused();
    test_inform();
    test_silent();
    test_options();
}
