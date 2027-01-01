/* SPDX-License-Identifier: Apache-2.0 */
/*
 * usb_dev.c - the board's USB connector for the guest's virtio-usb device:
 * emu_usbd_ops_t over the part's controller, where the emulator's own link is
 * not on it (usb_net.c is that).
 *
 * Of tinyusb there is its driver of the controller alone, what its device stack
 * is on top of, and this is in that stack's place: no descriptor and no class
 * here, which the guest has. The interrupt moves the controller's FIFOs and
 * queues what happened; everything else is on the run loop's task.
 */
#include "board.h"
#include "board_api.h"
#include "board_hal.h"
#include "emu/emu_usbd.h"
#include "usb_part.h"

#include "tusb.h"

#include "device/dcd.h"
#include "device/usbd_pvt.h"

#include <string.h>

/*
 * A transfer's buffer on each side of each endpoint, and as large as is worth a
 * visit of the run loop's, which is where the next piece is handed over: at 12
 * Mb/s half a millisecond, and at 480 forty microseconds.
 */
#if TUD_OPT_HIGH_SPEED
#define BUFFER 2048u
#define PLACE __attribute__((section(".netram"), aligned(4)))
#define PACKET 512u
#else
#define BUFFER 512u
#define PLACE __attribute__((aligned(4)))
#define PACKET 64u
#endif

static uint8_t g_ep0[2][EMU_USBD_EP0_PACKET] __attribute__((aligned(4)));
static uint8_t g_buf[2][EMU_USBD_ENDPOINTS - 1u][BUFFER] PLACE;

/* From the interrupt to the task. One for each transfer, and the bus's own, of
 * which a reset makes all that is before it nothing. */
#define MAX_EVENTS 32u
static emu_usbd_event_t g_events[MAX_EVENTS];
static volatile uint32_t g_head, g_tail;

/* ------------------------------------------------------------------ */
/* What the driver asks of the stack that it is under                  */
/* ------------------------------------------------------------------ */

uint32_t tusb_time_millis_api(void)
{
    return HAL_GetTick();
}

void tusb_time_delay_ms_api(uint32_t ms)
{
    HAL_Delay(ms);
}

/* Between the task and the interrupt, which needs none. */
void usbd_spin_lock(bool in_isr)
{
    if (!in_isr) {
        dcd_int_disable(0u);
    }
}

void usbd_spin_unlock(bool in_isr)
{
    if (!in_isr) {
        dcd_int_enable(0u);
    }
}

void tusb_int_handler(uint8_t rhport, bool in_isr)
{
    (void)in_isr;
    dcd_int_handler(rhport);
}

void dcd_event_handler(const dcd_event_t *from, bool in_isr)
{
    emu_usbd_event_t *const e = &g_events[g_tail % MAX_EVENTS];

    (void)in_isr; /* always */
    if (g_tail - g_head >= MAX_EVENTS) {
        return; /* of SETUPs that nobody has answered for seconds */
    }
    switch (from->event_id) {
    case DCD_EVENT_BUS_RESET_END:
        e->kind = EMU_USBD_RESET;
        e->speed = (from->bus_reset.speed == TUSB_SPEED_HIGH) ? EMU_USBD_HIGH
                                                              : EMU_USBD_FULL;
        break;
    case DCD_EVENT_UNPLUGGED:
        e->kind = EMU_USBD_GONE;
        break;
    case DCD_EVENT_SUSPEND:
        e->kind = EMU_USBD_SUSPEND;
        break;
    case DCD_EVENT_RESUME:
        e->kind = EMU_USBD_RESUME;
        break;
    case DCD_EVENT_SETUP_RECEIVED:
        e->kind = EMU_USBD_SETUP;
        (void)memcpy(e->setup, &from->setup_received, sizeof(e->setup));
        break;
    case DCD_EVENT_XFER_COMPLETE:
        e->kind = EMU_USBD_DONE;
        e->ep = from->xfer_complete.ep_addr;
        e->ok = from->xfer_complete.result == XFER_RESULT_SUCCESS;
        e->len = from->xfer_complete.len;
        break;
    default:
        return;
    }
    __DMB();
    g_tail++;
}

/* ------------------------------------------------------------------ */
/* The guest's controller                                              */
/* ------------------------------------------------------------------ */

static const char *dev_init(void)
{
    const tusb_rhport_init_t as = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_AUTO,
    };
    const char *const why = usb_part_init();

    if (why != NULL) {
        return why;
    }
    if (!dcd_init(0u, &as)) {
        return "the USB controller does not start";
    }
    dcd_disconnect(0u); /* and is the guest's to connect */
    dcd_int_enable(0u);
    return NULL;
}

static void dev_connect(bool on)
{
    if (on) {
        dcd_connect(0u);
    } else {
        dcd_disconnect(0u);
    }
}

static void dev_set_address(uint8_t address)
{
    dcd_set_address(0u, address);
}

static bool dev_open(const uint8_t desc[7])
{
    tusb_desc_endpoint_t d;

    /* What the driver has no room for is a breakpoint there. */
    (void)memcpy(&d, desc, sizeof(d));
    return tu_edpt_packet_size(&d) <= PACKET && dcd_edpt_open(0u, &d);
}

static void dev_close_all(void)
{
    dcd_edpt_close_all(0u);
}

static void dev_stall(uint8_t ep, bool on)
{
    if (on) {
        dcd_edpt_stall(0u, ep);
    } else {
        dcd_edpt_clear_stall(0u, ep);
    }
}

static uint8_t *dev_buffer(uint8_t ep, uint32_t *size)
{
    const unsigned in = (ep & EMU_USBD_IN) != 0u;
    const unsigned k = ep & 0xFu;

    *size = (k == 0u) ? EMU_USBD_EP0_PACKET : BUFFER;
    return (k == 0u) ? g_ep0[in] : g_buf[in][k - 1u];
}

static bool dev_xfer(uint8_t ep, uint32_t len)
{
    uint32_t size;
    uint8_t *const buf = dev_buffer(ep, &size);

    return dcd_edpt_xfer(0u, ep, buf, (uint16_t)len, false);
}

static bool dev_event(emu_usbd_event_t *e)
{
    if (g_head == g_tail) {
        return false;
    }
    __DMB();
    *e = g_events[g_head % MAX_EVENTS];
    __DMB();
    g_head++;
    return true;
}

static const emu_usbd_ops_t k_ops = {
    .speed = TUD_OPT_HIGH_SPEED ? EMU_USBD_HIGH : EMU_USBD_FULL,
    .init = dev_init,
    .connect = dev_connect,
    .set_address = dev_set_address,
    .open = dev_open,
    .close_all = dev_close_all,
    .stall = dev_stall,
    .buffer = dev_buffer,
    .xfer = dev_xfer,
    .event = dev_event,
};

const emu_usbd_ops_t *board_usbd(const char *spec)
{
    (void)spec; /* there is the one */
    return &k_ops;
}
