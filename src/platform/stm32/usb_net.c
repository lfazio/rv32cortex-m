/* SPDX-License-Identifier: Apache-2.0 */
/*
 * usb_net.c - a network card on the board's USB connector, as the stack's link
 * (-DEMU_NET_LINK=usb): tinyusb's CDC-NCM class under emu_ether.h.
 *
 * The PC finds an Ethernet interface that it has a driver for, and the board is
 * the other end of its cable. tinyusb runs on the IP stack's task, in the calls
 * below and nowhere else; the interrupt moves the controller's FIFOs and queues
 * what happened, which wakes a board that sleeps.
 */
#include "board.h"
#include "board_hal.h"
#include "emu_ether.h"
#include "usb_part.h"

#include "tusb.h"

#include <string.h>

/* A frame each way, copied: a transfer's buffer is the PC's again as soon as
 * its last frame is out of it. */
static uint8_t g_rx[EMU_ETHER_FRAME];
static uint16_t g_rx_len; /* 0: none */
static uint8_t g_tx[EMU_ETHER_FRAME];
static uint32_t g_dropped;

/* The other end's address, which is this end's to say: ours but for a bit. */
static uint8_t g_theirs[6];

/* ------------------------------------------------------------------ */
/* What the PC is told                                                 */
/* ------------------------------------------------------------------ */

enum { STR_LANGUAGE, STR_MAKER, STR_PRODUCT, STR_SERIAL, STR_MAC };

#define EP_NOTIFY 0x81u
#define EP_OUT 0x02u
#define EP_IN 0x82u

/*
 * Numbers that are nobody's: pid.codes keeps 1209:0001 for a device that does
 * not leave the bench. A product needs its own.
 */
static const tusb_desc_device_t k_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x1209,
    .idProduct = 0x0001,
    .bcdDevice = 0x0100,
    .iManufacturer = STR_MAKER,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

#define CONFIG_LENGTH (TUD_CONFIG_DESC_LEN + TUD_CDC_NCM_DESC_LEN)

/* `notify` is when the PC asks whether the link has changed: in milliseconds at
 * full speed, and the power of two of 125 us above it at high speed. */
#define CONFIGURATION(packet, notify)                                          \
    {                                                                          \
        TUD_CONFIG_DESCRIPTOR(1, 2, 0, CONFIG_LENGTH, 0, 100),                 \
            TUD_CDC_NCM_DESCRIPTOR(0, STR_PRODUCT, STR_MAC, EP_NOTIFY, 64,     \
                                   EP_OUT, EP_IN, packet, CFG_TUD_NET_MTU,     \
                                   notify, NCM_NETWORK_CAPS_NTB_INPUT_SIZE)    \
    }

static const uint8_t k_full[] = CONFIGURATION(64, 50);

#if TUD_OPT_HIGH_SPEED
static const uint8_t k_high[] = CONFIGURATION(512, 9);

static const tusb_desc_device_qualifier_t k_qualifier = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .bNumConfigurations = 1,
};

const uint8_t *tud_descriptor_device_qualifier_cb(void)
{
    return (const uint8_t *)&k_qualifier;
}

const uint8_t *tud_descriptor_other_speed_configuration_cb(uint8_t index)
{
    static uint8_t other[CONFIG_LENGTH];

    (void)index;
    (void)memcpy(other,
                 (tud_speed_get() == TUSB_SPEED_HIGH) ? k_full : k_high,
                 sizeof(other));
    other[1] = TUSB_DESC_OTHER_SPEED_CONFIG;
    return other;
}
#endif

const uint8_t *tud_descriptor_device_cb(void)
{
    return (const uint8_t *)&k_device;
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
#if TUD_OPT_HIGH_SPEED
    if (tud_speed_get() == TUSB_SPEED_HIGH) {
        return k_high;
    }
#endif
    return k_full;
}

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t language)
{
    static const char hex[] = "0123456789ABCDEF";
    static uint16_t text[32]; /* its length and its kind, and UTF-16 */
    char mac[13];
    const char *s;
    unsigned n = 0u;

    (void)language;
    for (unsigned k = 0u; k < 12u; k++) {
        mac[k] = hex[(g_theirs[k / 2u] >> ((k & 1u) ? 0u : 4u)) & 0xFu];
    }
    mac[12] = '\0';

    switch (index) {
    case STR_LANGUAGE:
        text[0] = (uint16_t)((TUSB_DESC_STRING << 8) | 4u);
        text[1] = 0x0409u;
        return text;
    case STR_MAKER:
        s = "rv32cortex-m";
        break;
    case STR_PRODUCT:
        s = "Emulator's network";
        break;
    case STR_SERIAL: /* the part's, as the address is */
    case STR_MAC:
        s = mac;
        break;
    default:
        return NULL;
    }
    while (s[n] != '\0' && n < 31u) {
        text[1u + n] = (uint8_t)s[n];
        n++;
    }
    text[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2u * n + 2u));
    return text;
}

/* ------------------------------------------------------------------ */
/* What tinyusb asks for                                               */
/* ------------------------------------------------------------------ */

uint32_t tusb_time_millis_api(void)
{
    return HAL_GetTick();
}

/* False keeps the frame where it is, until tud_network_recv_renew. */
bool tud_network_recv_cb(const uint8_t *src, uint16_t size)
{
    if (g_rx_len != 0u) {
        return false;
    }
    if (size > sizeof(g_rx)) {
        g_dropped++;
        tud_network_recv_renew(); /* to the one behind it */
        return true;
    }
    (void)memcpy(g_rx, src, size);
    g_rx_len = size;
    return true;
}

uint16_t tud_network_xmit_cb(uint8_t *dst, void *ref, uint16_t arg)
{
    (void)memcpy(dst, ref, arg);
    return arg;
}

/* ------------------------------------------------------------------ */
/* The link                                                            */
/* ------------------------------------------------------------------ */

static bool usb_init(const uint8_t mac[6], const char **why)
{
    const tusb_rhport_init_t as = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_AUTO,
    };

    (void)memcpy(g_theirs, mac, sizeof(g_theirs));
    g_theirs[5] ^= 1u;
    *why = usb_part_init();
    if (*why != NULL) {
        return false;
    }
    if (!tusb_init(0u, &as)) {
        *why = "the USB controller does not start";
        return false;
    }
    return true;
}

static bool usb_rx_ready(void)
{
    return g_rx_len != 0u || tud_task_event_ready();
}

static const uint8_t *usb_rx(uint32_t *len)
{
    tud_task();
    *len = g_rx_len;
    return (g_rx_len != 0u) ? g_rx : NULL;
}

static void usb_rx_done(void)
{
    g_rx_len = 0u;
    tud_network_recv_renew();
}

static uint8_t *usb_tx(void)
{
    tud_task(); /* where a transfer that has gone gives its buffer back */
    return (tud_ready() && tud_network_can_xmit(EMU_ETHER_FRAME)) ? g_tx
                                                                  : NULL;
}

static void usb_tx_send(uint32_t len)
{
    tud_network_xmit(g_tx, (uint16_t)len);
}

/* Up once the PC has chosen the configuration; a cable pulled out is a bus that
 * says nothing any more, which is one suspended. */
static emu_ether_link_t usb_link(void)
{
    const bool up = tud_ready();

    return (emu_ether_link_t){
        up, false,
        (uint16_t)(!up                                   ? 0u
                   : tud_speed_get() == TUSB_SPEED_HIGH ? 480u
                                                         : 12u)};
}

static uint32_t usb_dropped(void)
{
    return g_dropped;
}

const emu_ether_ops_t board_ether = {
    .name = "USB",
    .init = usb_init,
    .rx_ready = usb_rx_ready,
    .rx = usb_rx,
    .rx_done = usb_rx_done,
    .tx = usb_tx,
    .tx_send = usb_tx_send,
    .link = usb_link,
    .dropped = usb_dropped,
};
