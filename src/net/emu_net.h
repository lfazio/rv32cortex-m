/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_net.h - the board's network transport, as the firmware sees it.
 *
 * Why this exists: running the architecture suite on hardware means one
 * guest image per test, and there are 274 of them. Rebuilding and
 * reflashing the firmware for each is minutes per test and wears the
 * part; pushing the image over a wire is seconds. The Nucleo already has
 * a wire that works -- the ST-LINK's virtual COM port -- and the stack
 * runs PPP or SLIP over it; or the part's own Ethernet controller is the
 * link (EMU_NET_LINK=eth, emu_ether.h), or a network card that the board is on
 * its USB connector (=usb), and then the UART is left alone:
 * the console stays on it, and is on telnet as well.
 *
 * The consequence of a serial link, and the thing to understand before
 * using one: the UART stops being a console the moment emu_net_init() succeeds. SLIP
 * frames and printable text cannot share a serial line, so from that
 * point the console is a telnet connection and the UART carries nothing
 * but IP. Everything printed before then went to the UART and can be
 * read with a terminal; everything after is buffered until a telnet
 * client arrives.
 *
 * That is deliberate rather than incidental. The alternative -- keeping
 * text on the UART and framing around it -- makes a corrupted SLIP
 * stream indistinguishable from a working one, and the failure it
 * produces (a host that never answers a ping) says nothing about why.
 * With a hard handover, the banner on the UART is the last thing the
 * board says before the link is the only channel, so "the banner printed
 * and then nothing" localises the fault to the link and not to the
 * firmware.
 */
#ifndef EMU_NET_H
#define EMU_NET_H

#include <stdbool.h>
#include <stdint.h>

#ifndef EMU_NET_ETHER
#define EMU_NET_ETHER 0 /* frames: eth or usb */
#endif
#ifndef EMU_NET_USB
#define EMU_NET_USB 0
#endif
#ifndef EMU_HAVE_VIRTIO
#define EMU_HAVE_VIRTIO 0
#endif
/* The guest's network card on the same link: net_ether.c. */
#define EMU_NET_STATION (EMU_NET_ETHER && EMU_HAVE_VIRTIO)
#if EMU_NET_STATION
#include "emu/emu_virtio.h"
#endif

/*
 * Bring the stack up and, on a serial link, hand the console UART to it:
 * nothing may write to the UART afterwards.
 *
 * Returns false if the interface would not start, and why: the UART is
 * left alone and the caller should carry on with a serial console --
 * a board that cannot reach the network is still a board that can run a
 * guest and say so.
 */
bool emu_net_init(const char **why);

/* True once the stack is up: on a serial link, the UART is no console. */
bool emu_net_active(void);

/*
 * Service the stack. Called from the run loop between guest slices,
 * which at the default slice is every few hundred microseconds -- far
 * more often than the receive ring can fill, and often enough that no
 * separate timer is needed.
 */
void emu_net_poll(void);

/*
 * Whether emu_net_poll() would do anything now: a byte has arrived,
 * output is queued, or a timer is due. Reads only plain state, so the
 * run loop asks it on its own task and hands the stack a turn -- a task
 * switch each way, 1,742 cycles on the F746 -- only when there is
 * something to do.
 */
bool emu_net_wants_poll(void);

/*
 * The console, once the UART is gone. Output is buffered and delivered
 * to whichever telnet client is connected; input comes from the same
 * connection, and is what the guest's virtual UART reads.
 *
 * Output produced with no client connected is kept until the buffer
 * fills and then dropped, with a count reported when one connects. The
 * boot banner therefore survives, which is what it is for.
 */
void emu_net_console_putc(uint8_t c);
int emu_net_console_getc(void);

/*
 * The guest part's outputs, as emu_pins_text has them, a datagram to the
 * peer's EMU_PINS_PORT. On the stack's task.
 */
struct emu_pins;
void emu_net_pins_send(const struct emu_pins *pins, uint32_t seq, uint32_t ms);

/* The board's address, as dotted quad, for the banner. */
const char *emu_net_addr_str(void);
/* And what carries it: "PPP", "SLIP" or the controller's name. */
const char *emu_net_link_name(void);

/*
 * What is new of a link with a cable: true each time that it has changed
 * since `*seen`, which the caller keeps and starts at 0. A serial link has
 * nothing to say. Not while the stack has its turn.
 */
typedef struct {
    bool up;
    bool full; /* duplex */
    bool given; /* the address, by a DHCP server */
    uint16_t mbps;
    const char *addr; /* NULL: none yet */
    const char *theirs; /* what the other end is given, NULL: not by us */
} emu_net_link_t;

bool emu_net_link_news(uint32_t *seen, emu_net_link_t *l);

/* What arrived and nobody had room for: bytes of a serial line, or frames. */
uint32_t emu_net_rx_drops(void);

#if EMU_NET_STATION
/* The guest's end of the link, its hardware address, and the frames for it that
 * it was too far behind to have. */
const emu_virtio_wire_t *emu_net_guest_wire(void);
void emu_net_guest_mac(uint8_t mac[6]);
uint32_t emu_net_guest_dropped(void);
#endif

/* ------------------------------------------------------------------ */
/* Guest images over TFTP                                              */
/* ------------------------------------------------------------------ */

/*
 * The two halves a guest image is built as, and the two names the TFTP
 * server answers to. Uploading either suspends the emulator, lands the
 * image and restarts it.
 *
 * TFTP rather than something better-suited, and the reason is not
 * inertia. Programming a block of flash takes milliseconds during which
 * the bank is busy; board_flash_write runs from ITCM and survives that,
 * but the UART receive interrupt handler does not -- it is in flash and
 * cannot be fetched. Any protocol that streams ahead would have the host
 * transmitting into exactly that window. TFTP acknowledges one block
 * before the next is sent, so nothing is ever in flight while flash is
 * being written. Moving to raw TCP would mean relocating the vector
 * table and the ISR into ITCM to regain a property this gets for free.
 *
 * The cost is that TFTP carries no length (lwIP implements no tsize
 * option), so a transfer that overruns the flash arena fails and the
 * caller erases and retries -- one wasted upload per erase cycle.
 */

/*
 * Implemented by the platform, called by the TFTP server.
 *
 * begin() stops the guest and says where the image will land; data()
 * takes one chunk at byte offset `off`, always in order; end() either
 * commits and restarts, or discards. A discarded upload must leave the
 * board exactly as it was, because the usual cause is a harness dying
 * mid-transfer and the next thing it does is retry.
 */
bool emu_net_image_begin(void);
bool emu_net_image_data(const void *data, uint32_t len, uint32_t off);
void emu_net_image_end(uint32_t len, bool ok);
/*
 * A transfer that stopped before its last block: `len` bytes were
 * written and none of it is an image. Not end(false), which erases --
 * that is the recovery for a full arena, and an erase leaves the board
 * deaf for seconds, which is how a transfer comes to be abandoned.
 */
void emu_net_image_abandon(uint32_t len);

/* ------------------------------------------------------------------ */
/* Internal to src/net/                                                */
/* ------------------------------------------------------------------ */

struct netif;
/* net_ether.c, for a link that carries Ethernet frames. */
signed char emu_net_ether_init(struct netif *netif);
/* After the link's own, which has `mac`. */
void emu_net_ether_start(const uint8_t mac[6]);
bool emu_net_ether_ready(void);
void emu_net_ether_poll(struct netif *netif);

bool emu_net_telnet_init(void);
void emu_net_telnet_poll(void);
/* Console output a connected client has not been sent yet. */
bool emu_net_telnet_pending(void);
bool emu_net_tftp_init(void);

/*
 * Tear down a TFTP session whose client stopped talking. lwIP's own
 * timeout for this does not fire -- see the note on the definition --
 * and without it one killed client wedges every later upload until the
 * board is reset.
 */
void emu_net_tftp_poll(void);

/* How many times emu_net_tftp_poll() has rebuilt the server. */
uint32_t emu_net_tftp_reclaims(void);

/* ------------------------------------------------------------------ */
/* gdb                                                                 */
/* ------------------------------------------------------------------ */

/*
 * The stub debugs the *guest*. A probe on SWD shows Cortex-M state,
 * which is the right tool for a firmware bug and useless for a guest
 * one; this attaches gdb to the emulated program instead.
 *
 * Declared with forward types so a platform that compiles no network
 * still sees a consistent header. The protocol is ISA-agnostic and
 * lives in src/emu/emu_gdb.c; the register map comes from the frontend.
 */
struct emu_core;
struct emu_gdb_target;
struct emu_gdb_flash_ops;

bool emu_net_gdb_init(struct emu_core *core,
                      const struct emu_gdb_target *target,
                      const struct emu_gdb_flash_ops *flash);

/* True while a debugger is connected, in which case the run loop must
 * go through emu_net_gdb_run() so breakpoints and stepping work. */
bool emu_net_gdb_attached(void);

uint32_t emu_net_gdb_run(uint32_t budget, uint32_t *retired);

/* Send what the stub has queued; the stack's poll calls it. */
void emu_net_gdb_poll(void);
bool emu_net_gdb_pending(void);

#endif /* EMU_NET_H */
