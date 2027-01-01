/* SPDX-License-Identifier: Apache-2.0 */
/*
 * virtio_tinyemu.c - TinyEMU's virtio.c, compiled here, plus the block
 * request it drops.
 *
 * `third_party/tinyemu/virtio.c` stays byte-identical to upstream -- an
 * update is a copy, not a merge -- so this file does not patch it. It
 * *includes* it. That puts the device struct and the queue helpers, all
 * `static` there, in this translation unit, where one function can be
 * wrapped without a copy of either. If upstream renames or reshapes
 * them, this stops compiling, which is the right failure: the same one
 * virtio_glue.h relies on for the names virtio.c calls out to.
 *
 * **What it adds is completing every block request.** TinyEMU handles
 * IN and OUT and lets anything else fall through a `default: break;`:
 * no status written, descriptor never returned, used ring never moved.
 * The driver waits for ever, and nothing on either side says why.
 *
 * Linux sends one of those on every boot. Reading
 * /sys/block/vda/serial issues VIRTIO_BLK_T_GET_ID whatever features
 * were negotiated, and udev's persistent-storage rules read it for every
 * virtio disk. So the udev worker for vda blocked in the kernel,
 * `udevadm settle` waited out its 120 s, and boot carried on without
 * it. Measured: one dropped request per boot, type 8, a 16-byte header
 * and 21 writable bytes -- the 20-byte ID and its status.
 */

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wundef"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "virtio_glue.h"
#if !EMU_VIRTIO_HOSTED
/* There is no heap: net_recv below answers what these would have served. */
#define malloc(size) ((void)(size), (void *)NULL)
#define free(p) ((void)(p))
#endif
#include "virtio.c"
#pragma GCC diagnostic pop

#include "virtio_tinyemu.h"

/* virtio 1.1, 5.2.6: the ID is up to 20 bytes, NUL-padded. */
#define VIRTIO_BLK_T_GET_ID 8u
#define VIRTIO_BLK_ID_BYTES 20

/*
 * GET_ID answers with an empty serial -- twenty zero bytes -- which is
 * what QEMU reports for a disk configured without one. Nothing here has
 * a serial to give, and an invented one would be read by udev as the
 * identity of a physical disk.
 *
 * Every other type IN and OUT do not cover is refused with UNSUPP, the
 * status the specification provides for exactly this, rather than
 * dropped. The driver then gets an error it can act on; Linux turns it
 * into -EOPNOTSUPP. None of FLUSH, DISCARD or WRITE_ZEROES is offered as
 * a feature, so a conforming driver should not send them -- but "should
 * not" is the case where a request that never completes is hardest to
 * find.
 */
static int block_recv(VIRTIODevice *s, int queue_idx, int desc_idx,
                      int read_size, int write_size)
{
    VIRTIOBlockDevice *const s1 = (VIRTIOBlockDevice *)s;
    BlockRequestHeader h;

    if (memcpy_from_queue(s, &h, queue_idx, desc_idx, 0, sizeof(h)) < 0) {
        return 0;
    }
    /*
     * Upstream assumes a status byte: an IN with nothing writable had
     * malloc(0) and wrote its status at buf[-1], and an OUT asserted --
     * a guest could corrupt the heap or abort the emulator with one
     * descriptor (fuzz-virtio). Such a chain is returned unanswered, as
     * below for the other types.
     */
    if ((h.type == VIRTIO_BLK_T_IN || h.type == VIRTIO_BLK_T_OUT) &&
        write_size < 1) {
        if (s1->req_in_progress) {
            return -1;
        }
        virtio_consume_desc(s, queue_idx, desc_idx, 0);
        return 0;
    }
    if (h.type == VIRTIO_BLK_T_IN || h.type == VIRTIO_BLK_T_OUT) {
        return virtio_block_recv_request(s, queue_idx, desc_idx, read_size,
                                         write_size);
    }

    /*
     * The same rule upstream applies to IN and OUT: one request at a
     * time, and the queue is retried when the one in flight completes.
     */
    if (s1->req_in_progress) {
        return -1;
    }

    /*
     * The status is the last writable byte. A chain with nothing
     * writable has nowhere to put one, so it is returned unanswered
     * rather than kept -- keeping it is the defect this file exists for.
     */
    if (write_size < 1) {
        virtio_consume_desc(s, queue_idx, desc_idx, 0);
        return 0;
    }

    /*
     * Offsets count from the first writable descriptor, so the ID starts
     * at 0 and the status is at write_size - 1 however the driver split
     * the chain.
     */
    if (h.type == VIRTIO_BLK_T_GET_ID) {
        static const uint8_t empty[VIRTIO_BLK_ID_BYTES];
        const uint8_t ok = VIRTIO_BLK_S_OK;
        const int id = (write_size - 1 < VIRTIO_BLK_ID_BYTES)
                           ? write_size - 1
                           : VIRTIO_BLK_ID_BYTES;

        memcpy_to_queue(s, queue_idx, desc_idx, 0, empty, id);
        memcpy_to_queue(s, queue_idx, desc_idx, write_size - 1, &ok, 1);
        virtio_consume_desc(s, queue_idx, desc_idx, id + 1);
        return 0;
    }

    {
        const uint8_t status = VIRTIO_BLK_S_UNSUPP;

        memcpy_to_queue(s, queue_idx, desc_idx, write_size - 1, &status, 1);
        virtio_consume_desc(s, queue_idx, desc_idx, 1);
    }
    return 0;
}

/*
 * A frame to send is a header and then the frame: upstream took the
 * length as what was readable less the header, negative for a chain
 * shorter than one, and allocated that. Returned unanswered instead.
 */
static int net_recv(VIRTIODevice *s, int queue_idx, int desc_idx,
                    int read_size, int write_size)
{
    const VIRTIONetDevice *const s1 = (const VIRTIONetDevice *)s;

    if (queue_idx == 1 && read_size < s1->header_size) {
        virtio_consume_desc(s, queue_idx, desc_idx, 0);
        return 0;
    }
    return virtio_net_recv_request(s, queue_idx, desc_idx, read_size,
                                   write_size);
}

/*
 * The same over the platform's link, without a buffer of the frame's length,
 * which is the guest's to say. One that no wire carries is returned unsent.
 */
static const emu_virtio_wire_t *g_wire;
static bool g_wire_full; /* the queue stopped at a frame that had no room */

static int wire_recv(VIRTIODevice *s, int queue_idx, int desc_idx,
                     int read_size, int write_size)
{
    const int head = ((const VIRTIONetDevice *)s)->header_size;
    const int len = read_size - head;

    (void)write_size;
    if (queue_idx != 1) {
        return 0;
    }
    if (len >= 14 && len <= (int)EMU_VIRTIO_FRAME) {
        uint8_t *const to = g_wire->tx();

        if (to == NULL) {
            g_wire_full = true;
            return -1;
        }
        if (memcpy_from_queue(s, to, queue_idx, desc_idx, head, len) == 0) {
            EthernetDevice *const es = ((VIRTIONetDevice *)s)->es;

            g_wire->tx_send((uint32_t)len);
            es->write_packet(es, to, len); /* to be counted */
        }
    }
    virtio_consume_desc(s, queue_idx, desc_idx, 0);
    return 0;
}

VIRTIODevice *emu_virtio_net_init(VIRTIOBusDef *bus, EthernetDevice *es,
                                  const emu_virtio_wire_t *wire)
{
    VIRTIODevice *const s = virtio_net_init(bus, es);

    g_wire = wire;
    g_wire_full = false;
    if (s != NULL) {
        s->device_recv = (wire != NULL) ? wire_recv : net_recv;
    }
    return s;
}

void emu_virtio_net_resume(EthernetDevice *es)
{
    VIRTIODevice *const s = (VIRTIODevice *)es->device_opaque;

    if (g_wire_full) {
        g_wire_full = false;
        if (s->queue[1].ready) {
            queue_notify(s, 1);
        }
    }
}

bool emu_virtio_net_listens(const EthernetDevice *es)
{
    return ((const VIRTIODevice *)es->device_opaque)->queue[0].ready != 0u;
}

/* ------------------------------------------------------------------ */
/* A device of ours                                                     */
/* ------------------------------------------------------------------ */

static VIRTIODevice g_own;
static int (*g_own_recv)(int queue, int desc, int readable, int writable);
static void (*g_own_reset)(void);

static int own_recv(VIRTIODevice *s, int queue_idx, int desc_idx, int read_size,
                    int write_size)
{
    (void)s;
    return g_own_recv(queue_idx, desc_idx, read_size, write_size);
}

static void own_reset(VIRTIODevice *s)
{
    (void)s;
    g_own_reset();
}

VIRTIODevice *emu_virtio_own_init(VIRTIOBusDef *bus, int device_id,
                                  const uint8_t *config, int config_size,
                                  int (*recv)(int queue, int desc, int readable,
                                              int writable),
                                  void (*reset)(void))
{
    virtio_init(&g_own, bus, (uint32_t)device_id, config_size, own_recv);
    memcpy(g_own.config_space, config, (size_t)config_size);
    g_own.queue[0].manual_recv = TRUE;
    g_own_recv = recv;
    g_own_reset = reset;
    g_own.device_reset = own_reset;
    return &g_own;
}

bool emu_virtq_read(VIRTIODevice *s, int queue, int desc, int at, void *to,
                    int n)
{
    return memcpy_from_queue(s, to, queue, desc, at, n) == 0;
}

bool emu_virtq_write(VIRTIODevice *s, int queue, int desc, int at,
                     const void *from, int n)
{
    return memcpy_to_queue(s, queue, desc, at, from, n) == 0;
}

void emu_virtq_done(VIRTIODevice *s, int queue, int desc, int written)
{
    virtio_consume_desc(s, queue, desc, written);
}

bool emu_virtq_next(VIRTIODevice *s, int queue, int *desc, int *writable)
{
    QueueState *const qs = &s->queue[queue];
    int readable;

    if (!qs->ready || virtio_read16(s, qs->avail_addr + 2) == qs->last_avail_idx) {
        return false;
    }
    *desc = virtio_read16(s, qs->avail_addr + 4 +
                                 (qs->last_avail_idx & (qs->num - 1)) * 2);
    if (get_desc_rw_size(s, &readable, writable, queue, *desc) < 0) {
        *writable = 0;
    }
    qs->last_avail_idx++;
    return true;
}

VIRTIODevice *emu_virtio_block_init(VIRTIOBusDef *bus, BlockDevice *bs)
{
    VIRTIODevice *const s = virtio_block_init(bus, bs);

    if (s != NULL) {
        s->device_recv = block_recv;
    }
    return s;
}
