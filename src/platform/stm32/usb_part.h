/* SPDX-License-Identifier: Apache-2.0 */
/*
 * usb_part.h - what each part does for its USB device (usb_net.c).
 */
#ifndef USB_PART_H
#define USB_PART_H

/* The controller's clocks, its PHY and its pins, before the stack resets it:
 * NULL, or why it will not work. Its interrupt goes to tusb_int_handler. */
const char *usb_part_init(void);

#endif /* USB_PART_H */
