/* SPDX-License-Identifier: Apache-2.0 */
/*
 * lwipopts.h - what this firmware asks of lwIP.
 *
 * Every option here is chosen against one budget: the linker script hands
 * the guest whatever SRAM is left over after the firmware's .bss, so each
 * kilobyte the stack takes is a kilobyte the largest architecture test
 * does not get. The sizing work that made 274/274 fit left roughly 60 KiB
 * of headroom over the worst test's 222 KiB, and this is what spends part
 * of it. Read `ram` in the boot banner after changing anything below --
 * it prints what actually survived, not what was intended.
 *
 * Two structural decisions drive most of the rest:
 *
 *   NO_SYS = 1. There is no RTOS, so lwIP is a library the run loop calls
 *   between guest slices rather than a thread. That rules out the socket
 *   and netconn APIs and leaves the raw callback API, which is what
 *   net_telnet.c and net_tftp.c are written against.
 *
 *   A serial link, SLIP or PPP, is point to point. There is no ARP, no
 *   Ethernet header and no broadcast, so all of that is off there -- not as
 *   a size optimisation but because none of it means anything on a line with
 *   exactly two ends. On a link that carries Ethernet frames it is on.
 */
#ifndef EMU_LWIPOPTS_H
#define EMU_LWIPOPTS_H

/*
 * The link, chosen by EMU_NET_LINK: PPP or SLIP over the console's UART, or
 * one that carries Ethernet frames (emu_ether.h). Both are defined on lwIP's
 * own target too (cmake/lwip.cmake): its sources are what read this file.
 */
#ifndef EMU_NET_LINK_PPP
#define EMU_NET_LINK_PPP 0
#endif
#ifndef EMU_NET_ETHER
#define EMU_NET_ETHER 0
#endif
#ifndef EMU_NET_USB
#define EMU_NET_USB 0
#endif

#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_NETCONN 0
#define LWIP_SOCKET 0
#define LWIP_TIMERS 1

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/*
 * lwIP's own heap and pools, not libc's: this firmware has no malloc and
 * deliberately links nothing that would bring one in.
 */
#define MEM_LIBC_MALLOC 0
#define MEMP_MEM_MALLOC 0
#define MEM_ALIGNMENT 4

/*
 * The heap serves outgoing data (PBUF_RAM), so it has to cover the TCP
 * send buffer of every connection that can be open at once plus the UDP
 * datagrams TFTP builds. One telnet client and one TFTP transfer.
 */
#define MEM_SIZE 6144

/*
 * The pool serves incoming data. SLIP fills these one byte at a time and
 * chains them, so the buffer size is a granularity rather than a limit:
 * a full-MTU frame takes three. Eight is two such frames in flight.
 */
#define PBUF_POOL_SIZE 8
#if EMU_NET_ETHER
/* Here a frame is copied in whole, and one with a block of TFTP's, 560 bytes
 * and the two in front of them, is one buffer. */
#define PBUF_POOL_BUFSIZE 592
#else
#define PBUF_POOL_BUFSIZE 512
#endif

/*
 * No link-layer header to leave room for -- SLIP frames its packets with
 * escape bytes rather than prefixing them, so an outgoing pbuf needs no
 * headroom at all. The default 14 is Ethernet's.
 */
#if EMU_NET_ETHER
/* Two bytes in front of the fourteen, which puts the IP header behind them on
 * a word (net_ether.c takes them off). */
#define ETH_PAD_SIZE 2
#define PBUF_LINK_HLEN (14 + ETH_PAD_SIZE)
#else
#define PBUF_LINK_HLEN 0
#endif
#define PBUF_LINK_ENCAPSULATION_HLEN 0

#define MEMP_NUM_PBUF 8
#define MEMP_NUM_UDP_PCB 4
#define MEMP_NUM_TCP_PCB 4
#define MEMP_NUM_TCP_PCB_LISTEN 2
#define MEMP_NUM_TCP_SEG 8

/*
 * One timeout slot for the TFTP server, on top of what the stack itself
 * needs.
 *
 * The default is LWIP_NUM_SYS_TIMEOUT_INTERNAL, which counts exactly the
 * timers lwIP's own modules register and nothing an application adds.
 * Starting the TFTP server therefore overflows it, and the failure is
 * loud but arrives long after the cause -- the server comes up fine,
 * announces itself, and then the *first transfer* dies with
 *
 *   sys_timeout: timeout != NULL, pool MEMP_SYS_TIMEOUT is empty
 *
 * which is a message about memory pools appearing while debugging a file
 * transfer. Anything else registering a timeout needs another slot here.
 *
 * Written in terms of a macro that is not defined yet: lwipopts.h is
 * included from the top of opt.h, and this is not expanded until
 * memp_std.h uses it, by which time it is. That is the documented idiom
 * rather than an accident.
 *
 * Four rather than one, and the headroom is deliberate. sys_timeout()
 * does not fail loudly enough to be worth running to the edge of: when
 * the pool is empty it asserts and then *returns*, leaving the caller's
 * timer simply not registered. For the TFTP server that timer is the
 * only thing that would ever close an abandoned session, so a single
 * leaked slot turns "a client was killed" into "no upload works again
 * until reset" -- which is what happened, and which took a board reset
 * per occurrence to clear. emu_net_tftp_poll() is the actual recovery;
 * this is so the situation is rarer to begin with. Each slot costs about
 * a dozen bytes.
 */
#define MEMP_NUM_SYS_TIMEOUT (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 4)

/* ------------------------------------------------------------------ */
/* Protocols                                                           */
/* ------------------------------------------------------------------ */

#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_UDP 1
#define LWIP_TCP 1
#define LWIP_ICMP 1 /* ping is the bring-up test */
#define LWIP_RAW 0
/* On a link with others on it somebody gives the addresses, or nobody does
 * and it is EMU_NET_ADDR's (net.c). */
/* Asked for on a cable that others are on; over USB the board is the server
 * (net_dhcpd.c), and takes a question from somebody with no address. */
#define LWIP_DHCP (EMU_NET_ETHER && !EMU_NET_USB)
#if EMU_NET_USB
#define LWIP_IP_ACCEPT_UDP_PORT(port) ((port) == PP_NTOHS(67))
#endif
#define LWIP_DHCP_DOES_ACD_CHECK 0
#define LWIP_DHCP_GET_NTP_SRV 0
#define LWIP_AUTOIP 0
#define LWIP_IGMP 0
#define LWIP_DNS 0

/*
 * Point to point: the peer is whatever is on the other end of the wire,
 * and there is no address to resolve. Turning ARP off also drops the
 * whole Ethernet path, which is most of what LWIP_ETHERNET brings. On
 * Ethernet both are what there is.
 */
#define LWIP_ARP EMU_NET_ETHER
#define LWIP_ETHERNET EMU_NET_ETHER
#define LWIP_NETIF_HOSTNAME EMU_NET_ETHER
#define LWIP_NETIF_STATUS_CALLBACK EMU_NET_ETHER
#define LWIP_NETIF_LINK_CALLBACK 0

/*
 * IP fragments would need a reassembly buffer as large as the datagram,
 * which is exactly the RAM this is trying not to spend. Nothing here
 * sends anything that needs fragmenting: the largest is a TFTP data
 * packet at 544 bytes, well inside the MTU.
 */
#define IP_REASSEMBLY 0
#define IP_FRAG 0

/* ------------------------------------------------------------------ */
/* SLIP                                                                */
/* ------------------------------------------------------------------ */

#define LWIP_HAVE_SLIPIF 1
/*
 * Both default to !NO_SYS and would therefore already be 0, but stating
 * them is worth a line: the first says the byte loop is driven by
 * slipif_poll() from the run loop, and the second says sio_tryread is
 * called from thread context and may not be re-entered from an ISR. The
 * UART interrupt fills a ring in board.c and stops there.
 */
#define SLIP_USE_RX_THREAD 0
#define SLIP_RX_FROM_ISR 0

/*
 * The MTU, and with it the size of a fully received frame. 1500 matches
 * what the host end gets by default from `ip link set sl0 mtu 1500`;
 * both ends must agree, because SLIP carries no length and no way to
 * negotiate one -- a mismatch shows up as large transfers failing while
 * ping works.
 */
#define SLIP_MAX_SIZE 1500

/* ------------------------------------------------------------------ */
/* TCP                                                                 */
/* ------------------------------------------------------------------ */

/*
 * 536 is the segment size any IPv4 path must accept without fragmenting.
 * Telnet is a trickle of console output and TFTP does not use TCP at
 * all, so there is nothing here to gain from a larger one, and every
 * byte of TCP_SND_BUF comes out of MEM_SIZE above.
 */
#define TCP_MSS 536
#define TCP_SND_BUF (2 * TCP_MSS)
#define TCP_WND (2 * TCP_MSS)
#define TCP_SND_QUEUELEN ((4 * TCP_SND_BUF) / TCP_MSS)
#define TCP_LISTEN_BACKLOG 0
#define LWIP_TCP_SACK_OUT 0

/* ------------------------------------------------------------------ */
/* Diagnostics                                                         */
/* ------------------------------------------------------------------ */

/*
 * Statistics are counters in .bss and a debug build routes every message
 * through LWIP_PLATFORM_DIAG, which arch/cc.h has deliberately made a
 * no-op. Turn LWIP_DEBUG on together with a real DIAG when the stack
 * itself is under suspicion, not before.
 */
#define LWIP_STATS 0
#define LWIP_STATS_DISPLAY 0

/* ------------------------------------------------------------------ */
/* PPP over serial                                                     */
/* ------------------------------------------------------------------ */

/*
 * The link layer, chosen by EMU_NET_LINK. Everything below is off unless
 * PPP is the one selected, so a SLIP build is byte-identical to what it
 * was.
 *
 * **Turn off far more than is turned on.** lwIP's PPP carries the whole
 * of the protocol family -- CHAP, MS-CHAP, EAP, MPPE, CCP, VJ header
 * compression, IPv6CP, dial-up scripting -- and every one of those is
 * RAM this part spends on the guest, which is already at 99.99% of the
 * 320 KiB. What is left is the minimum that brings a link up: LCP to
 * agree the line works, IPCP to agree the addresses, and nothing else.
 *
 * VJ compression is the one worth naming, because leaving it on is
 * tempting at 921600: it costs 16 TCP state slots in .bss and buys
 * nothing here, since the traffic is telnet keystrokes and TFTP blocks
 * rather than long-lived bulk streams with compressible headers.
 */
#if EMU_NET_LINK_PPP

#define PPP_SUPPORT 1
#define PPPOS_SUPPORT 1
#define PPP_IPV4_SUPPORT 1
#define PPP_IPV6_SUPPORT 0

/* No authentication: the peer is a cable, not a network. */
#define PAP_SUPPORT 0
#define CHAP_SUPPORT 0
#define MSCHAP_SUPPORT 0
#define EAP_SUPPORT 0
#define MPPE_SUPPORT 0
#define CCP_SUPPORT 0
#define VJ_SUPPORT 0

/* No modem to dial and no session to negotiate over Ethernet. */
#define PPPOE_SUPPORT 0
#define PPPOL2TP_SUPPORT 0
#define PPP_NOTIFY_PHASE 1 /* the status callback needs it */

/*
 * One interface, and no more: PPP_NUM_TIMEOUTS_PER_PCB is multiplied by
 * this to size the timer pool, and the default of 0 would compile the
 * timers out from under LCP.
 */
#define MEMP_NUM_PPP_PCB 1
#define MEMP_NUM_PPPOS_INTERFACES 1

/*
 * lwIP registers PPP's timeouts through the same pool the TFTP server
 * uses, and running that pool to the edge is what makes a leak fatal --
 * this port already learned that when starting TFTP overflowed a pool
 * sized only for lwIP's own timers.
 */
#undef MEMP_NUM_SYS_TIMEOUT
#define MEMP_NUM_SYS_TIMEOUT                                                   \
    (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 4 + PPP_NUM_TIMEOUTS_PER_PCB)

#endif /* EMU_NET_LINK_PPP */

/*
 * Checked at compile time rather than trusted: this port supplies no
 * sys_arch.c, so anything that pulled in the threading API would fail to
 * link with a name that does not obviously mean "NO_SYS was overridden".
 */
#if !NO_SYS
#error "this port has no sys_arch; NO_SYS must stay 1"
#endif

#endif /* EMU_LWIPOPTS_H */
