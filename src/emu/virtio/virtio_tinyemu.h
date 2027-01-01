/* SPDX-License-Identifier: Apache-2.0 */
/*
 * virtio_tinyemu.h - the TinyEMU entry points this tree wraps.
 *
 * Use this rather than virtio_block_init: it is the same device, except
 * that every request completes. See virtio_tinyemu.c.
 */

#ifndef EMU_VIRTIO_TINYEMU_H
#define EMU_VIRTIO_TINYEMU_H

#include "emu/emu_usbd.h"
#include "emu/emu_virtio.h"
#include "virtio.h"

VIRTIODevice *emu_virtio_block_init(VIRTIOBusDef *bus, BlockDevice *bs);

/*
 * And virtio_net_init's: a frame shorter than its header is refused. With a
 * wire, a frame sent goes to it straight from the guest's memory, and none that
 * it has no room for leaves the queue until emu_virtio_net_resume.
 */
VIRTIODevice *emu_virtio_net_init(VIRTIOBusDef *bus, EthernetDevice *es,
                                  const emu_virtio_wire_t *wire);
void emu_virtio_net_resume(EthernetDevice *es);

/* The guest's driver has given the receive queue: a frame has where to go. */
bool emu_virtio_net_listens(const EthernetDevice *es);

/*
 * A device that is ours (virtio_usbd.c): two queues, of which the guest's
 * notifies bring those of the second to `recv`, and the first is looked at when
 * there is something for it. `reset` is the driver's, or a reload's. One of them.
 */
VIRTIODevice *emu_virtio_own_init(VIRTIOBusDef *bus, int device_id,
                                  const uint8_t *config, int config_size,
                                  int (*recv)(int queue, int desc, int readable,
                                              int writable),
                                  void (*reset)(void));

/* Its queues' chains: what is read from one counts from its first byte, and what
 * is written from the first that is the device's to write. */
bool emu_virtq_read(VIRTIODevice *s, int queue, int desc, int at, void *to,
                    int n);
bool emu_virtq_write(VIRTIODevice *s, int queue, int desc, int at,
                     const void *from, int n);
void emu_virtq_done(VIRTIODevice *s, int queue, int desc, int written);

/* The next that the guest has given, if there is one. */
bool emu_virtq_next(VIRTIODevice *s, int queue, int *desc, int *writable);

/* virtio_usbd.c's: NULL, or why there is none. */
const char *emu_virtio_usbd_make(VIRTIOBusDef *bus, const emu_usbd_ops_t *hw,
                                 VIRTIODevice **dev);

#endif /* EMU_VIRTIO_TINYEMU_H */
