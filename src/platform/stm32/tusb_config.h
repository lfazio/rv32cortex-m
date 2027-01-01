/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tusb_config.h - tinyusb as usb_net.c uses it: a device with one function, a
 * network card (CDC-NCM), on the part's first port; and its driver of that port
 * alone for usb_dev.c (EMU_USBD), which has no function at all.
 *
 * Without an operating system, though there is one: every call into it is made
 * on the IP stack's task, and the interrupt only queues (emu_ether.h).
 */
#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

/* CFG_TUSB_MCU comes from cmake/tinyusb.cmake. */
#define CFG_TUSB_OS OPT_OS_NONE
#define CFG_TUSB_DEBUG 0

#define CFG_TUD_ENABLED 1
#if CFG_TUSB_MCU == OPT_MCU_STM32N6
#define CFG_TUD_MAX_SPEED OPT_MODE_HIGH_SPEED
/* Beside the guest's memory with the network's other buffers, and cleared by
 * nobody: what the class keeps of them is elsewhere. */
#define CFG_TUD_MEM_SECTION __attribute__((section(".netram")))
#else
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED
#endif

/* The processor moves every byte, in the controller's own FIFOs: nothing here
 * is behind a cache that a DMA does not see. */
#define CFG_TUD_DWC2_SLAVE_ENABLE 1
#define CFG_TUD_DWC2_DMA_ENABLE 0

#define CFG_TUD_ENDPOINT0_SIZE 64

#define CFG_TUD_NCM !EMU_USBD
/*
 * A transfer holds several frames. 2,048 bytes is the least that either end
 * has to take, and is one of the longest and its headers; enough for what the
 * F746 sends. What it receives has room for two: where a transfer holds one,
 * Linux's driver drops the frame that it had kept for the next when one more
 * comes, 120 of 480 in bursts of eight, and none with this.
 */
#if CFG_TUSB_MCU == OPT_MCU_STM32N6
#define CFG_TUD_NCM_IN_NTB_MAX_SIZE 3200
#define CFG_TUD_NCM_OUT_NTB_MAX_SIZE 3200
#else
#define CFG_TUD_NCM_IN_NTB_MAX_SIZE 2048
#define CFG_TUD_NCM_OUT_NTB_MAX_SIZE 3200
#endif
/* One on the wire while the other is filled or emptied. */
#define CFG_TUD_NCM_IN_NTB_N 2
#define CFG_TUD_NCM_OUT_NTB_N 2

#endif /* TUSB_CONFIG_H */
