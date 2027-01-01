/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_ether.c - the host's Ethernet controller for the IP stack of a board
 * (-DEMU_NET_LINK=eth, emu_ether.h): a TAP device, named by --tap.
 *
 * So that what a board does on a cable -- ARP, DHCP, the address of its own
 * where nobody answers -- is run by every machine that has Linux, and under a
 * debugger. Not the guest's network card, which is virtio's.
 */
#include "board.h"
#include "emu_ether.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/if.h>
#include <linux/if_tun.h>
#endif

static const char *g_name;
static int g_fd = -1;
static uint8_t g_in[EMU_ETHER_FRAME + 1u]; /* one more, to see a longer one */
static uint8_t g_out[EMU_ETHER_FRAME];
static uint32_t g_in_len;
static uint32_t g_dropped;

void host_ether_set_tap(const char *name)
{
    g_name = name;
}

void board_ether_mac(uint8_t mac[6])
{
    /* By the device's name, as a part's is by its serial number. */
    uint64_t h = 0xCBF29CE484222325u;

    for (const char *p = (g_name != NULL) ? g_name : ""; *p != '\0'; p++) {
        h = (h ^ (uint8_t)*p) * 0x100000001B3u;
    }
    mac[0] = 0x02u;
    for (unsigned k = 1u; k < 6u; k++) {
        mac[k] = (uint8_t)(h >> (8u * k));
    }
}

static bool ether_init(const uint8_t mac[6], const char **why)
{
    (void)mac;
    if (g_name == NULL) {
        *why = "no --tap NAME";
        return false;
    }
#if defined(__linux__)
    struct ifreq ifr;

    g_fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (g_fd >= 0) {
        memset(&ifr, 0, sizeof(ifr));
        ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
        (void)snprintf(ifr.ifr_name, IFNAMSIZ, "%s", g_name);
        if (ioctl(g_fd, TUNSETIFF, &ifr) >= 0) {
            return true;
        }
        (void)close(g_fd);
        g_fd = -1;
    }
    *why = strerror(errno);
#else
    *why = "a TAP device is Linux's";
#endif
    return false;
}

static bool ether_rx_ready(void)
{
    struct pollfd p = {g_fd, POLLIN, 0};

    return g_in_len != 0u ||
           (poll(&p, 1, 0) > 0 && (p.revents & POLLIN) != 0);
}

static const uint8_t *ether_rx(uint32_t *len)
{
    while (g_in_len == 0u) {
        const ssize_t n = read(g_fd, g_in, sizeof(g_in));

        if (n <= 0) {
            return NULL;
        }
        if ((size_t)n > EMU_ETHER_FRAME) {
            g_dropped++;
        } else {
            g_in_len = (uint32_t)n;
        }
    }
    *len = g_in_len;
    return g_in;
}

static void ether_rx_done(void)
{
    g_in_len = 0u;
}

static uint8_t *ether_tx(void)
{
    return g_out;
}

static void ether_tx_send(uint32_t len)
{
    /* A frame that the device has no room for is lost, as on a wire. */
    if (write(g_fd, g_out, len) != (ssize_t)len) {
        g_dropped++;
    }
}

static emu_ether_link_t ether_link(void)
{
    return (emu_ether_link_t){g_fd >= 0, true, 100u};
}

static uint32_t ether_dropped(void)
{
    return g_dropped;
}

const emu_ether_ops_t board_ether = {
    .name = "Ethernet, on a TAP device",
    .init = ether_init,
    .rx_ready = ether_rx_ready,
    .rx = ether_rx,
    .rx_done = ether_rx_done,
    .tx = ether_tx,
    .tx_send = ether_tx_send,
    .link = ether_link,
    .dropped = ether_dropped,
};
