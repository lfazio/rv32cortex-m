/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_pins.c - the guest part's outputs as datagrams (--pins-udp), from a
 * socket of the process's own, for a runner with no link up.
 */

#include "board_api.h"

#include "emu/emu_pins.h"
#include "host_pins.h"

#include <netdb.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

static int g_sock = -1;

/* "HOST:PORT", the host in brackets where it has colons of its own. */
bool host_pins_open(const char *where)
{
    const char *const colon = strrchr(where, ':');
    const struct addrinfo hints = {.ai_family = AF_UNSPEC,
                                   .ai_socktype = SOCK_DGRAM};
    struct addrinfo *list = NULL;
    char host[256];
    size_t len;

    if (colon == NULL || colon == where || colon[1] == '\0') {
        return false;
    }
    len = (size_t)(colon - where);
    if (where[0] == '[' && where[len - 1u] == ']') {
        where++;
        len -= 2u;
    }
    if (len == 0u || len >= sizeof(host)) {
        return false;
    }
    memcpy(host, where, len);
    host[len] = '\0';
    if (getaddrinfo(host, colon + 1, &hints, &list) != 0) {
        return false;
    }
    for (const struct addrinfo *a = list; a != NULL && g_sock < 0;
         a = a->ai_next) {
        g_sock = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC,
                        a->ai_protocol);
        if (g_sock >= 0 && connect(g_sock, a->ai_addr, a->ai_addrlen) != 0) {
            (void)close(g_sock);
            g_sock = -1;
        }
    }
    freeaddrinfo(list);
    return g_sock >= 0;
}

/* A runner has no pins to connect them to. */
void board_pins_start(emu_pins_t *pins)
{
    (void)pins;
}

bool board_pins_listened(void)
{
    return g_sock >= 0;
}

void board_pins_report(const emu_pins_t *pins, uint32_t seq, uint32_t ms)
{
    char text[EMU_PINS_TEXT];

    if (g_sock >= 0) {
        /* Nobody listening is an error of the one before, and no matter. */
        (void)send(g_sock, text,
                   emu_pins_text(pins, text, sizeof(text), seq, ms),
                   MSG_DONTWAIT | MSG_NOSIGNAL);
    }
}
