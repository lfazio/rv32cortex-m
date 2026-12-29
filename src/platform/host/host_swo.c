/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_swo.c - the guest's trace pin, for whoever reads it (--swo).
 *
 * A port of this machine's, on which the bytes are what a probe's server gives
 * (OpenOCD's `tpiu config`, a J-Link's port 2332), or a file of them. What is on
 * them is the frontend's (docs/trace.md).
 *
 * **Nothing is lost to a slow reader: it is waited for**, and the guest with it,
 * whose clock is its instructions and does not see the wait. What leaves the pin
 * before anybody has come is kept for the first who does, as much as there is
 * room for; and what a reader that went away had not taken, for the next.
 */

#include "emu_console.h"
#include "emu_run.h"
#include "host_swo.h"

#include "emu/emu_cpu.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define KEPT (1024u * 1024u)

static struct {
    int listen; /* -1: a file, which `out` is */
    int out;    /* -1: nobody has come        */
    const char *where;
    uint8_t *bytes;
    uint32_t n;
    uint64_t lost;
} g = {.listen = -1, .out = -1};

/* Is somebody there, or at the door? */
static bool reader(void)
{
    if (g.out < 0 && g.listen >= 0) {
        g.out = accept(g.listen, NULL, NULL);
        if (g.out >= 0) {
            int one = 1;

            (void)setsockopt(g.out, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        }
    }
    return g.out >= 0;
}

/* The scheduler's tick is a signal, and ends whatever waits (EINTR). */
static ssize_t some(const uint8_t *b, size_t n)
{
    return g.listen >= 0 ? send(g.out, b, n, MSG_NOSIGNAL) : write(g.out, b, n);
}

static void hand_on(void)
{
    uint32_t done = 0u;

    while (done < g.n && reader()) {
        const ssize_t n = some(g.bytes + done, g.n - done);

        if (n >= 0) {
            done += (uint32_t)n;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd p = {.fd = g.out, .events = POLLOUT};

            (void)poll(&p, 1, 100);
        } else if (errno != EINTR) {
            (void)close(g.out);
            g.out = -1;
            if (g.listen < 0) {
                break; /* a file that takes no more */
            }
        }
    }
    g.n -= done;
    memmove(g.bytes, g.bytes + done, g.n);
}

static void swo_bytes(void *ctx, const uint8_t *bytes, uint32_t n)
{
    (void)ctx;
    if (n == 0u) {
        hand_on();
        return;
    }
    if (n > KEPT - g.n) {
        hand_on();
    }
    if (n > KEPT - g.n) {
        /* All of it: what is left in the middle of a stream is of no use. */
        g.lost += g.n;
        g.n = 0u;
    }
    memcpy(g.bytes + g.n, bytes, n);
    g.n += n;
}

static void swo_end(void)
{
    hand_on();
    if (g.lost + g.n != 0u) {
        emu_console_printf("emu: --swo %s: %llu bytes that nobody took\n", g.where,
                           (unsigned long long)(g.lost + g.n));
    }
}

static bool open_port(uint32_t port)
{
    struct sockaddr_in a = {.sin_family = AF_INET,
                            .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                            .sin_port = htons((uint16_t)port)};
    int one = 1;

    g.listen = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (g.listen < 0) {
        return false;
    }
    (void)setsockopt(g.listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    return bind(g.listen, (struct sockaddr *)&a, sizeof(a)) == 0 &&
           listen(g.listen, 1) == 0;
}

bool host_swo_start(emu_system_t *sys, bool parallel, const char *where, bool wait)
{
    const emu_core_t *const core = &sys->core[0];
    const size_t digits = strspn(where, "0123456789");

    if (core->ops->set_swo == NULL ||
        !core->ops->set_swo(core->cpu, parallel, swo_bytes, NULL)) {
        emu_console_printf("emu: --swo: this guest's part has no trace pin\n");
        return false;
    }
    g.where = where;
    g.bytes = malloc(KEPT);
    if (g.bytes == NULL) {
        return false;
    }
    if (where[0] != '\0' && where[digits] == '\0') { /* a number is a port */
        const unsigned long port = strtoul(where, NULL, 10);

        if (digits > 5u || port == 0u || port > 65535u ||
            !open_port((uint32_t)port)) {
            emu_console_printf("emu: --swo %s: not a port to be had\n", where);
            return false;
        }
        emu_console_printf("emu: the trace p%s is on localhost:%s\n",
                           parallel ? "ort" : "in", where);
        /* A guest is over in milliseconds, and nobody would have come. */
        while (wait && !reader()) {
            struct pollfd p = {.fd = g.listen, .events = POLLIN};

            (void)poll(&p, 1, 100);
        }
    } else {
        g.out = open(where, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (g.out < 0) {
            emu_console_printf("emu: --swo %s: %s\n", where, strerror(errno));
            return false;
        }
    }
    (void)atexit(swo_end);
    return true;
}
