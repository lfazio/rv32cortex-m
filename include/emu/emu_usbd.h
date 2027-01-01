/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_usbd.h - a USB device's controller, as the guest's virtio device wants it
 * (src/emu/virtio/virtio_usbd.c): the hardware's half, and nothing of a class
 * or a descriptor, which are the guest's.
 *
 * A board's is its own controller (src/platform/stm32/usb_dev.c), and the host's
 * a bus over TCP, USB/IP (src/platform/host/host_usbip.c). Every call is made
 * between the guest's slices or from its writes, never from two places at once.
 */
#ifndef EMU_USBD_H
#define EMU_USBD_H

#include <stdbool.h>
#include <stdint.h>

/* Endpoint 0 and three more, each in both directions. */
#define EMU_USBD_ENDPOINTS 4u
#define EMU_USBD_EP0_PACKET 64u
#define EMU_USBD_IN 0x80u /* of an endpoint's address: to the PC */

typedef enum {
    EMU_USBD_FULL = 1, /* 12 Mb/s */
    EMU_USBD_HIGH = 2, /* 480 */
} emu_usbd_speed_t;

typedef enum {
    EMU_USBD_RESET = 1, /* the bus, and the speed that it came to */
    EMU_USBD_GONE,      /* the cable */
    EMU_USBD_SUSPEND,
    EMU_USBD_RESUME,
    EMU_USBD_SETUP, /* a control transfer's first eight bytes */
    EMU_USBD_DONE,  /* a transfer: the controller's buffer is free again */
} emu_usbd_kind_t;

typedef struct {
    emu_usbd_kind_t kind;
    uint8_t speed;    /* RESET */
    uint8_t ep;       /* DONE: its address */
    bool ok;          /* DONE */
    uint32_t len;     /* DONE: what was moved */
    uint8_t setup[8]; /* SETUP */
} emu_usbd_event_t;

typedef struct emu_usbd_ops {
    emu_usbd_speed_t speed; /* the highest it has */

    /* Off the bus until connect(true). NULL, or why it does not work. */
    const char *(*init)(void);
    void (*connect)(bool on);

    /* The address, and the empty packet that ends the PC's request. */
    void (*set_address)(uint8_t address);

    /* By its descriptor's seven bytes, which are in order. */
    bool (*open)(const uint8_t desc[7]);
    void (*close_all)(void); /* but endpoint 0, and what was going on there */
    void (*stall)(uint8_t ep, bool on);

    /*
     * One transfer at a time on each: through a buffer that is the controller's,
     * as many bytes as it says at most. It is over (DONE) when they have gone,
     * or have come, or a packet shorter than the endpoint's has.
     */
    uint8_t *(*buffer)(uint8_t ep, uint32_t *size);
    bool (*xfer)(uint8_t ep, uint32_t len);

    /* The oldest thing that has happened, once. */
    bool (*event)(emu_usbd_event_t *e);
} emu_usbd_ops_t;

#endif /* EMU_USBD_H */
