/* SPDX-License-Identifier: Apache-2.0 */
/*
 * platform.c - what the RP2350 owes the shared runner.
 *
 * The runner is emu_main.c and is the same on every board. This is the
 * rest: where guest RAM is, which peripheral addresses the guest may
 * reach, and which real interrupt lines are bridged to it. See
 * emu_board.h for why the division falls here.
 */

#include "board.h"
#include "board_cmsis.h"
#include "emu_board.h"

#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"
#include "emu/emu_memmap.h"

const char *const board_core_name = "Cortex-M33";

/*
 * Guest RAM is what the link script leaves between the firmware's .bss
 * and the end of the striped SRAM, as on the STM32s.
 */
extern uint8_t __guest_ram_start[];
extern uint8_t __guest_ram_end[];

const uint8_t *board_img = NULL;
uint32_t board_img_size = 0u;

uint8_t *board_ram = NULL;
uint32_t board_ram_size = 0u;

void board_ram_init(void)
{
    board_ram = __guest_ram_start;
    board_ram_size = (uint32_t)(__guest_ram_end - __guest_ram_start);
}

/*
 * Peripheral passthrough policy.
 *
 * A guest driver uses the addresses the RP2350 datasheet prints, the
 * XOR, SET and CLR aliases with them. It finds the part as main() finds
 * it in a program built with the Pico SDK: every block out of reset, the
 * crystal and both PLLs running, clk_peri, clk_usb, clk_adc and the
 * timers' ticks on (board.c).
 *
 * Withheld -- readable, not writable -- is what would take the emulator
 * down with the guest:
 *
 *   SYSCFG                 powers SRAM banks down, detaches the debugger
 *   CLOCKS, PSM            the clock the emulator runs on; its power
 *   IO_QSPI, PADS_QSPI     the flash it is fetched from
 *   XOSC, PLLs, ACCESSCTRL, BUSCTRL    likewise, and who may reach what
 *   XIP_CTRL, QMI          the flash's cache and its timing
 *   WATCHDOG, BOOTRAM, ROSC            a reset of the whole chip
 *   POWMAN, TICKS          the voltage; the timers' microsecond
 *
 * RESETS stays the guest's although it could stop the PLLs: it is one
 * register for every block, and a driver that cannot reset its own
 * peripheral is no driver. Not there at all: OTP, whose writes are for
 * ever; the CoreSight window, which is the debugger's; and in SIO the
 * FIFO between the cores, whose other end is core 1 in the boot ROM.
 */
static const board_region_t g_periph_map[] = {
    {.name = "sysinfo", .base = 0x40000000u, .size = 0x00020000u,
     .perm = EMU_PERM_R}, /* SYSINFO, SYSCFG, CLOCKS, PSM */
    {.name = "resets", .base = 0x40020000u, .size = 0x00010000u,
     .perm = EMU_PERM_RW}, /* RESETS, IO_BANK0 */
    {.name = "io-qspi", .base = 0x40030000u, .size = 0x00008000u,
     .perm = EMU_PERM_R},
    {.name = "pads-bank0", .base = 0x40038000u, .size = 0x00008000u,
     .perm = EMU_PERM_RW},
    {.name = "clock-tree", .base = 0x40040000u, .size = 0x00030000u,
     .perm = EMU_PERM_R}, /* PADS_QSPI, XOSC, PLLs, ACCESSCTRL, BUSCTRL */
    {.name = "apb", .base = 0x40070000u, .size = 0x00058000u,
     .perm = EMU_PERM_RW}, /* UART, SPI, I2C, ADC, PWM, TIMER, HSTX_CTRL */
    {.name = "xip+watchdog", .base = 0x400C8000u, .size = 0x00028000u,
     .perm = EMU_PERM_R}, /* XIP_CTRL, QMI, WATCHDOG, BOOTRAM, ROSC */
    {.name = "trng+sha", .base = 0x400F0000u, .size = 0x00010000u,
     .perm = EMU_PERM_RW},
    {.name = "powman+ticks", .base = 0x40100000u, .size = 0x00010000u,
     .perm = EMU_PERM_R},
    {.name = "dma", .base = 0x50000000u, .size = 0x00100000u,
     .perm = EMU_PERM_RW},
    {.name = "usb+pio", .base = 0x50100000u, .size = 0x00400000u,
     .perm = EMU_PERM_RW}, /* USB's DPRAM and registers, PIO0 to PIO2 */
    {.name = "hstx-fifo", .base = 0x50600000u, .size = 0x00100000u,
     .perm = EMU_PERM_RW},
    {.name = "sio-gpio", .base = 0xD0000000u, .size = 0x00000050u,
     .perm = EMU_PERM_RW}, /* CPUID and the GPIO registers */
    {.name = "sio", .base = 0xD0000080u, .size = 0x00000180u,
     .perm = EMU_PERM_RW}, /* the interpolators, spinlocks, MTIME, TMDS */
};
BOARD_REGIONS_FIT(g_periph_map);

const board_region_t *board_regions(unsigned *count)
{
    *count = (unsigned)(sizeof(g_periph_map) / sizeof(g_periph_map[0]));
    return g_periph_map;
}

/*
 * Bridging the NVIC to the guest's interrupt controller.
 *
 * As on the STM32s, and for the reason src/platform/stm32f446/platform.c
 * gives: nothing on this side can service the device, so a line is
 * masked on entry and stays masked until the guest clears its pending
 * bit. A source number is the NVIC's line number, so a driver enables
 * the number the datasheet prints (3.2).
 *
 * **Every line a guest could want, not a list of one**: they share this
 * handler, which reads its own number, so a new driver needs no change
 * here. Not bridged are the lines of what the guest may not write, and
 * SIO's FIFO and doorbells, which are the other core's.
 */
static bool irq_is_bridged(uint32_t line)
{
    switch (line) {
    case IO_IRQ_BANK0_NS_IRQn:
    case IO_IRQ_QSPI_IRQn:
    case IO_IRQ_QSPI_NS_IRQn:
    case SIO_IRQ_FIFO_IRQn:
    case SIO_IRQ_BELL_IRQn:
    case SIO_IRQ_FIFO_NS_IRQn:
    case SIO_IRQ_BELL_NS_IRQn:
    case CLOCKS_IRQ_IRQn:
    case OTP_IRQ_IRQn:
    case PROC0_IRQ_CTI_IRQn:
    case PROC1_IRQ_CTI_IRQn:
    case PLL_SYS_IRQ_IRQn:
    case PLL_USB_IRQ_IRQn:
    case POWMAN_IRQ_POW_IRQn:
    case POWMAN_IRQ_TIMER_IRQn:
        return false;
    default:
        return line < (uint32_t)SPARE_IRQ_0_IRQn;
    }
}

void board_irq_entry(void);
void board_irq_entry(void)
{
    const uint32_t line = (__get_IPSR() & 0x1FFu) - 16u;

    NVIC_DisableIRQ((IRQn_Type)line);
    emu_raise_irq(line, true);
}

void board_irq_unmask(void *ctx, uint32_t source)
{
    (void)ctx;
    if (irq_is_bridged(source)) {
        NVIC_ClearPendingIRQ((IRQn_Type)source);
        NVIC_EnableIRQ((IRQn_Type)source);
    }
}

void board_irqs_init(void)
{
    for (uint32_t line = 0u; line < (uint32_t)SPARE_IRQ_0_IRQn; line++) {
        if (irq_is_bridged(line)) {
            NVIC_EnableIRQ((IRQn_Type)line);
        }
    }
}
