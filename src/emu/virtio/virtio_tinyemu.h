/* SPDX-License-Identifier: Apache-2.0 */
/*
 * virtio_tinyemu.h - the TinyEMU entry points this tree wraps.
 *
 * Use this rather than virtio_block_init: it is the same device, except
 * that every request completes. See virtio_tinyemu.c.
 */

#ifndef EMU_VIRTIO_TINYEMU_H
#define EMU_VIRTIO_TINYEMU_H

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

#endif /* EMU_VIRTIO_TINYEMU_H */
