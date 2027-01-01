/* SPDX-License-Identifier: Apache-2.0 */
/*
 * platform.c - what the stm32f746 owes the shared runner.
 *
 * The runner is emu_main.c and is the same on every board. This is the
 * rest: where guest RAM is, which peripheral addresses the guest may
 * reach, and which real interrupt lines are bridged to it. See
 * emu_board.h for why the division falls here.
 */

#include "stm32f7xx_hal.h"
#include "board.h"
#include "emu_board.h"

#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"
#include "emu/emu_memmap.h"

const char *const board_core_name = "Cortex-M7";

/*
 * Guest RAM is not a fixed-size array: the link script places it between
 * the firmware's .bss and the stack and gives it everything in between,
 * so the guest automatically receives all the SRAM the ARM side is not
 * using (see .guest_ram in the link script).
 */
extern uint8_t __guest_ram_start[];
extern uint8_t __guest_ram_end[];

/*
 * Mutable, because a board that can be reloaded moves these: an image
 * arriving over TFTP or through gdb's `load` repoints them and the
 * address space is rebuilt around the new numbers.
 */
const uint8_t *board_img = NULL;
uint32_t board_img_size = 0u;

uint8_t *board_ram = NULL;
uint32_t board_ram_size = 0u;

/*
 * A difference of two linker symbols, which C will not accept in a static
 * initialiser however constant it is at run time -- which is why the
 * runner reads variables here rather than a macro.
 */
void board_ram_init(void)
{
    board_ram = __guest_ram_start;
    board_ram_size = (uint32_t)(__guest_ram_end - __guest_ram_start);
}

/*
 * Peripheral passthrough policy.
 *
 * Guest 0x40000000..0x5FFFFFFF maps one-to-one onto the STM32's own
 * peripheral space, so a guest driver uses exactly the addresses printed
 * in RM0385 with no translation to reason about. This is what keeps
 * peripheral drivers in the guest and the ARM-side port thin: moving to
 * another STM32 means changing the clock setup and this table, not writing
 * new drivers.
 *
 * Only what would take the emulator down with the guest is withheld:
 *
 *   PWR           dropping over-drive at 180 MHz stalls the core
 *   RCC CR/PLL    reconfiguring the PLL kills the clock the emulator runs on
 *   FLASH         the flash controller can erase this firmware underneath us
 *
 * Note what is deliberately *not* withheld: the rest of RCC, including
 * AHB1ENR/APB1ENR/APB2ENR and the peripheral reset registers. A guest
 * driver has to be able to ungate its own peripheral's clock, and denying
 * that would push every driver back into the firmware.
 *
 * This table is the same as the F446's, and that is a checked result
 * rather than an assumption: all three withheld blocks sit at identical
 * addresses in RM0385 and RM0390 -- PWR at 0x40007000, RCC at 0x40023800,
 * the flash interface at 0x40023C00. What this part adds (LPTIM1, SPDIFRX,
 * I2C4, CAN2, HDMI-CEC, UART7/8, SAI2, LCD-TFT, Ethernet, CRYP/HASH/RNG)
 * all falls inside spans that were already read-write, and none of it can
 * take the emulator down with the guest.
 *
 * The console moved to USART3 for this board, and USART3 at 0x40004800 is
 * inside the guest's read-write span -- exactly as USART2 was on the F446.
 * A guest that reprograms it silences the console, which is the same
 * bargain as everywhere else here: the guest owns the peripherals.
 */
static const board_region_t g_periph_map[] = {
    /* APB1 up to PWR: timers, RTC, WWDG, SPI2/3, USART2/3, UART4/5, I2C */
    {"apb1", 0x40000000u, 0x00007000u, EMU_PERM_RW},
    {"pwr", 0x40007000u, 0x00000400u, EMU_PERM_R},
    /* Rest of APB1, all of APB2, GPIO and CRC */
    {"apb1b+apb2", 0x40007400u, 0x0001C400u, EMU_PERM_RW},
    /* RCC clock tree: CR, PLLCFGR, CFGR, CIR */
    {"rcc-clock", 0x40023800u, 0x00000010u, EMU_PERM_R},
    /* RCC resets and peripheral clock enables: the guest's to drive */
    {"rcc-periph", 0x40023810u, 0x000003F0u, EMU_PERM_RW},
    /* Flash interface: ACR, keys, control, option bytes */
    {"flash-ctl", 0x40023C00u, 0x00000400u, EMU_PERM_R},
#if EMU_NET && EMU_NET_USB
    /* BKPSRAM, DMA1/2, Ethernet, USB OTG HS; then not OTG_FS at 0x50000000,
     * which is the emulator's while it is its link: a guest finds nothing
     * there, and is told so by a fault. Then the rest of AHB2. */
    {"ahb1b", 0x40024000u, 0x0FFDC000u, EMU_PERM_RW},
    {"ahb2", 0x50040000u, 0x0FFC0000u, EMU_PERM_RW},
#elif EMU_NET && EMU_NET_ETHER
    /* BKPSRAM and DMA1/2; then not the Ethernet controller at 0x40028000,
     * which is the emulator's while it is its link: a guest finds nothing
     * there, and is told so by a fault. */
    {"ahb1b", 0x40024000u, 0x00004000u, EMU_PERM_RW},
    /* DMA2D, USB OTG HS, and AHB2 up to 0x5FFFFFFF */
    {"ahb1c+ahb2", 0x4002A000u, 0x1FFD6000u, EMU_PERM_RW},
#else
    /* BKPSRAM, DMA1/2, USB OTG HS, and AHB2 up to 0x5FFFFFFF */
    {"ahb1b+ahb2", 0x40024000u, 0x1FFDC000u, EMU_PERM_RW},
#endif
};

/*
 * Bridging the NVIC to the APLIC.
 *
 * An interrupt is the one thing the passthrough window cannot carry. A
 * guest driver reaches a peripheral by using its address, but when that
 * peripheral raises an interrupt the NVIC vectors here, into the emulator,
 * with the guest nowhere in sight.
 *
 * The handshake is forced by one fact: nothing on this side can service the
 * device. Only the guest's driver knows how, and it will not run until the
 * emulator returns from the ISR. A level-triggered peripheral therefore
 * re-asserts the moment the handler exits, and the emulator would spin in
 * interrupt entry forever without the guest ever making progress. So the
 * line is masked on entry and stays masked until the guest clears the
 * APLIC pending bit, which is its way of saying the device has been dealt
 * with -- see board_irq_unmask, reached through the APLIC's eoi hook.
 *
 * Adding a peripheral is one table entry and one handler; the table is the
 * policy, the same way g_periph_map is for addresses.
 */
/*
 * An APLIC source number *is* the NVIC line number, so there is no mapping
 * table -- and, more to the point, none in the guest either. A driver that
 * would call HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn) writes that same 54 to the
 * APLIC's setienum, and the two numbering spaces never have to be
 * reconciled. It is the reason RV_APLIC_SOURCES is 128 rather than 32.
 */
static const IRQn_Type g_bridged[] = {
    TIM6_DAC_IRQn,
};

static bool irq_is_bridged(uint32_t source)
{
    for (unsigned i = 0; i < sizeof(g_bridged) / sizeof(g_bridged[0]); i++) {
        if ((uint32_t)g_bridged[i] == source) {
            return true;
        }
    }
    return false;
}

static void irq_line_entry(IRQn_Type irqn)
{
    NVIC_DisableIRQ(irqn);
    emu_raise_irq((uint32_t)irqn, true);
}

void board_irq_unmask(void *ctx, uint32_t source)
{
    (void)ctx;
    if (irq_is_bridged(source)) {
        NVIC_ClearPendingIRQ((IRQn_Type)source);
        NVIC_EnableIRQ((IRQn_Type)source);
    }
}

/*
 * Enable the bridged lines at the NVIC. Priority is left at the default:
 * these handlers do almost nothing, and the emulator has no other interrupt
 * to rank them against.
 */
void board_irqs_init(void)
{
    for (unsigned i = 0; i < sizeof(g_bridged) / sizeof(g_bridged[0]); i++) {
        NVIC_EnableIRQ(g_bridged[i]);
    }
}

void TIM6_DAC_IRQHandler(void)
{
    irq_line_entry(TIM6_DAC_IRQn);
}

#if defined(EMU_NMI_BUTTON) && EMU_NMI_BUTTON
/*
 * The user button, B1 on PC13 (UM1974), as the guest's NMI pin: EXTI13
 * on its rising edge, which is a press -- the board pulls it down.
 * Opt-in, because a guest that drives GPIOC or the EXTI through the
 * peripheral window would be fighting the board for them.
 *
 * Without a finger: EXTI's SWIER is the same request in software, and
 * scripts/check-nmi-button.sh writes it through the probe while a long
 * guest runs.
 */
static volatile bool g_nmi_pressed;

void board_nmi_button_init(void)
{
    /*
     * The press is made through the probe while the firmware waits in
     * WFI, which board_hw_init's DBGMCU_CR.DBG_SLEEP lets it reach.
     */
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    GPIOC->MODER &= ~(3u << (13u * 2u)); /* input, as out of reset */
    SYSCFG->EXTICR[3] = (SYSCFG->EXTICR[3] & ~(0xFu << 4)) | (2u << 4);
    EXTI->RTSR |= 1u << 13;
    EXTI->FTSR &= ~(1u << 13);
    EXTI->PR = 1u << 13;
    EXTI->IMR |= 1u << 13;
    NVIC_ClearPendingIRQ(EXTI15_10_IRQn);
    NVIC_EnableIRQ(EXTI15_10_IRQn);
}

void EXTI15_10_IRQHandler(void)
{
    if ((EXTI->PR & (1u << 13)) != 0u) {
        EXTI->PR = 1u << 13;
        g_nmi_pressed = true;
    }
}

bool board_nmi_pending(void)
{
    if (!g_nmi_pressed) {
        return false;
    }
    g_nmi_pressed = false;
    return true;
}
#endif
/*
 * The passthrough windows. Identity-mapped, so a guest driver writing
 * what its datasheet says reaches the real peripheral -- the point of
 * this emulator, and necessarily per-part.
 */
BOARD_REGIONS_FIT(g_periph_map);

const board_region_t *board_regions(unsigned *count)
{
    *count = (unsigned)(sizeof(g_periph_map) / sizeof(g_periph_map[0]));
    return g_periph_map;
}
