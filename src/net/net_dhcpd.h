/* SPDX-License-Identifier: Apache-2.0 */
/*
 * net_dhcpd.h - a DHCP server with one address to give (RFC 2131).
 *
 * For a link whose other end is one PC and that the board makes: over its USB
 * connector (EMU_NET_LINK=usb) the PC finds a network card that was not there,
 * and asks it for an address as it asks any.
 */
#ifndef NET_DHCPD_H
#define NET_DHCPD_H

#include <stdbool.h>
#include <stdint.h>

#ifndef EMU_NET
#define EMU_NET 0
#endif
#ifndef EMU_NET_USB
#define EMU_NET_USB 0
#endif

typedef struct {
    uint8_t us[4];
    uint8_t them[4]; /* what is given, to whoever asks */
    uint8_t mask[4];
    uint32_t lease_s;
} emu_dhcpd_t;

/* The longest answer: every option there is here, and a client's identifier of
 * 255 bytes. */
#define EMU_DHCPD_ANSWER 548u

/*
 * The answer to `n` bytes of a question, and its length: 0 where there is none
 * to give. `*to_all` is where it goes: to everybody on the link, or to the
 * address that the client already has.
 */
uint32_t emu_dhcpd_answer(const emu_dhcpd_t *d, const uint8_t *q, uint32_t n,
                          uint8_t a[EMU_DHCPD_ANSWER], bool *to_all);

/* The same on lwIP's default interface, at its address. */
bool emu_net_dhcpd_init(const char *them);

#endif /* NET_DHCPD_H */
