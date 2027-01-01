/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_virtio.h - virtio-mmio devices, over TinyEMU's implementation.
 *
 * The devices themselves are `third_party/tinyemu/virtio.c`, vendored
 * unmodified; `src/emu/virtio/virtio_glue.c` is the four functions it
 * calls into its host. This header is what the *platform* uses, and it
 * exists so nothing outside src/emu/virtio/ has to know TinyEMU's types
 * -- a platform names an address, an interrupt and a backing file.
 *
 * **Everything here is virtio-mmio.** The PCI transport is refused at
 * run time with a message; see virtio_nopci.c for why that is better
 * than a stub.
 *
 * The guest finds these through its device tree, which must agree with
 * the addresses and interrupt numbers passed here. Nothing checks that
 * agreement -- it is two descriptions of one machine, and the usual
 * failure is a driver that probes and finds nothing.
 */

#ifndef EMU_VIRTIO_H
#define EMU_VIRTIO_H

#include <stdbool.h>
#include <stdint.h>

#include "emu/emu_bus.h"

/* 0 on a board, which has no files, no heap and no terminal of its own: there
 * the devices are the two over a platform's hardware, emu_virtio_add_net_wire
 * and emu_virtio_add_usbd. */
#ifndef EMU_VIRTIO_HOSTED
#define EMU_VIRTIO_HOSTED 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * How a device raises its interrupt line.
 *
 * The platform supplies this because only it knows what is listening:
 * on the RISC-V host that is the APLIC, and on a machine with no
 * interrupt controller there is nothing to call. `level` is 0 or 1 --
 * virtio-mmio is level triggered, and the device lowers the line when
 * the guest acknowledges by writing InterruptACK.
 */
typedef void (*emu_virtio_irq_fn)(void *ctx, int irq_num, int level);

/*
 * Bring up the subsystem. Called once, before any device is added.
 *
 * The bus is where devices are mapped and where their queues are read
 * from: virtio walks descriptor rings in guest RAM directly, through
 * emu_bus_host_ptr, so a bus whose RAM is not host-backed cannot carry
 * these devices at all.
 */
bool emu_virtio_init(emu_bus_t *bus, emu_virtio_irq_fn irq, void *irq_ctx);

/*
 * Put the devices back on a bus that has been rebuilt empty, as a reload
 * does (a guest uploaded over TFTP or gdb): emu_bus_init forgets every
 * region, and TinyEMU has no way to free a device and make it again.
 * The device set is the command line's, which a reload does not change,
 * so the same devices go back at the same addresses -- each reset, as
 * the new guest's driver would do at probe, so that nothing the previous
 * guest set up reaches the new one's RAM.
 *
 * True with nothing to do when no device was ever added.
 */
bool emu_virtio_remap(emu_bus_t *bus);

/* Each device reset where it is: the guest that used them starts again. */
void emu_virtio_reset(void);

/*
 * And on another core's bus, the devices as they are: every core sees them
 * at the same addresses, and a kernel lets whichever it likes drive one. For
 * after the last device was added, or after emu_virtio_remap.
 */
bool emu_virtio_share(emu_bus_t *bus);

/*
 * A console on virtio-mmio.
 *
 * Separate from the NS16550 the platform already provides, and not a
 * replacement for it: a Linux guest uses the NS16550 or the SBI console
 * for early output and can move to this one once drivers are up. Both
 * can exist, and on this emulator both end up at the same terminal.
 */
bool emu_virtio_add_console(uint32_t base, int irq_num);

/*
 * A filesystem, as virtio-9p.
 *
 * `root` is a host directory the guest sees; `tag` is the name it
 * mounts by:
 *
 *     mount -t 9p -o trans=virtio,version=9p2000.L <tag> /mnt
 *
 * 9p rather than virtio-blk for the first filesystem because it needs
 * no image to build and no partition table to get right -- the host
 * directory *is* the filesystem, so there is nothing between changing a
 * file and the guest seeing it.
 */
bool emu_virtio_add_9p(uint32_t base, int irq_num, const char *tag,
                       const char *root);

/*
 * A disk, backed by a host file.
 *
 * Sectors are 512 bytes, which virtio-blk defines and the backing file
 * does not get a say in; a file whose length is not a multiple of that
 * has an unreachable tail, which is reported at start-up.
 *
 * `writable` opens read-write and falls back to read-only with a
 * message rather than silently -- a disk that turns out to be read-only
 * is something a guest discovers much later, as a filesystem that will
 * not mount.
 */
bool emu_virtio_add_block(uint32_t base, int irq_num, const char *path,
                          bool writable);

/*
 * A network interface on virtio-mmio.
 *
 * `spec` names the backend:
 *
 *   "loop"      every frame the guest transmits is handed straight
 *               back to it. Needs no host configuration and no
 *               privileges, which is what makes it testable -- it
 *               proves the TX queue is consumed, the backend reached,
 *               the RX queue filled and the interrupt delivered,
 *               without asserting anything about the host's network.
 *
 *   "tap:NAME"  a tap interface that **already exists**. Creating one
 *               needs CAP_NET_ADMIN, which would mean running the whole
 *               emulator privileged for one ioctl; attaching to a
 *               persistent tap owned by the user needs nothing:
 *
 *                 sudo ip tuntap add dev tap0 mode tap user $USER
 *                 sudo ip addr add 192.168.100.1/24 dev tap0
 *                 sudo ip link set tap0 up
 *
 * The MAC is fixed and locally administered (02:00:00:00:00:01). Fixed
 * rather than random because a guest that caches its address, and a
 * DHCP server handing out leases by MAC, both behave far more
 * predictably when it does not move between runs.
 */
bool emu_virtio_add_net(uint32_t base, int irq_num, const char *spec);

/*
 * The same interface over a link that the platform has: a board's own Ethernet
 * or USB, with the emulator's stack on it too (src/net/net_ether.c). Frames of
 * up to EMU_VIRTIO_FRAME bytes, without their FCS. Every call is made on the
 * guest's task.
 */
#define EMU_VIRTIO_FRAME 1514u

typedef struct {
    uint8_t mac[6];

    /* Room for one frame, NULL while there is none: the guest's queue stops
     * there, and is looked at again by emu_virtio_net_poll. Then that it goes. */
    uint8_t *(*tx)(void);
    void (*tx_send)(uint32_t len);

    /* The oldest frame for the guest, which stays until rx_done; NULL: none. */
    const uint8_t *(*rx)(uint32_t *len);
    void (*rx_done)(void);
} emu_virtio_wire_t;

bool emu_virtio_add_net_wire(uint32_t base, int irq_num,
                             const emu_virtio_wire_t *wire);

/*
 * Move whatever the host has into the guest's receive queue.
 *
 * **Must be called from the run loop**, and is a no-op for the loopback
 * backend, which completes inside the transmit. The tap fd is
 * non-blocking and this returns as soon as a read would wait, because
 * it runs on the thread the guest runs on -- a blocking read here stops
 * the emulated machine until a packet arrives, which on an idle network
 * is for ever.
 *
 * It also stops as soon as the guest has no receive buffer posted, so a
 * busy interface cannot starve the guest of the cycles it needs to post
 * more.
 */
void emu_virtio_net_poll(void);

/*
 * A USB device's controller, for a guest that is the device (docs/virtio.md):
 * a virtio device of our own over the platform's `hw`, which is its alone. False,
 * and `why`, where that does not start. Its poll belongs beside the network's.
 */
struct emu_usbd_ops;
bool emu_virtio_add_usbd(uint32_t base, int irq_num,
                         const struct emu_usbd_ops *hw, const char **why);
void emu_virtio_usbd_poll(void);

/* Frames transmitted, received, and dropped for want of a buffer. */
void emu_virtio_net_stats(uint64_t *tx, uint64_t *rx, uint64_t *dropped);

/*
 * A keyboard and a mouse on virtio-mmio.
 *
 * Separate devices, as they are on real hardware and as Linux expects:
 * one evdev node each, so a guest can grab the mouse without taking the
 * keyboard with it.
 *
 * These are *additional* to the emulator's own simple input devices at
 * 0x3000_1000 and 0x3000_2000, not a replacement. Those are a ring a
 * bare-metal guest polls, which is what DOOM and Quake use; these are
 * what an operating system's driver binds to. Both can exist, and both
 * are fed from the same events.
 */
bool emu_virtio_add_keyboard(uint32_t base, int irq_num);
bool emu_virtio_add_mouse(uint32_t base, int irq_num);

/*
 * Post an event to whichever of the above exist.
 *
 * evdev codes, which is what the devices carry and what the SDL layer
 * already converts to for the simple devices -- so one conversion feeds
 * both and the two cannot disagree about what a key is.
 *
 * The mouse is *relative*: dx, dy and a wheel, plus a button bitmask
 * that is the current state rather than a change. That is the shape
 * virtio's mouse has, and it differs from the simple device beside it,
 * which reports an absolute position because a guest that missed an
 * event still has to know where the pointer is.
 *
 * Both are no-ops when the device was never created, so a caller does
 * not have to ask first.
 */
#if defined(EMU_HAVE_VIRTIO) && !EMU_HAVE_VIRTIO
/* A build without the devices: whoever draws the window posts all the same. */
static inline void emu_virtio_key_event(bool down, uint16_t evdev_code)
{
    (void)down;
    (void)evdev_code;
}
static inline void emu_virtio_mouse_event(int dx, int dy, int dz,
                                          unsigned int buttons)
{
    (void)dx;
    (void)dy;
    (void)dz;
    (void)buttons;
}
#else
void emu_virtio_key_event(bool down, uint16_t evdev_code);
void emu_virtio_mouse_event(int dx, int dy, int dz, unsigned int buttons);
#endif

/*
 * How many devices have been added, which is what a device-tree builder
 * needs to know and what a start-up banner should report.
 */
unsigned emu_virtio_count(void);

#ifdef __cplusplus
}
#endif

#endif /* EMU_VIRTIO_H */
