/* SPDX-License-Identifier: Apache-2.0 */
/*
 * usb.c - the N6's USB device, for usb_net.c: OTG1 and its high speed PHY
 * (RM0486 chapters 73 and 74), on the Nucleo's CN8 (UM3417, table 9).
 *
 * The connector's power delivery chip is left without power, as it is out of
 * reset: it shows then the two resistors that say "a device" to a PC, and
 * switches nothing.
 */
#include "stm32n6xx_hal.h"
#include "stm32n6xx_ll_bus.h"
#include "stm32n6xx_ll_rcc.h"

#include "board.h"
#include "usb_part.h"

#include "tusb.h"

#define WAIT_MS 50u

/* USBPHYC_CR: its reference clock is 24 MHz. */
#define PHY_24_MHZ (2u << USB_USBPHYC_CR_FSEL_Pos)

static bool comes(const volatile uint32_t *reg, uint32_t bit)
{
    const uint32_t since = HAL_GetTick();

    while ((*reg & bit) == 0u) {
        if (HAL_GetTick() - since > WAIT_MS) {
            return false;
        }
    }
    return true;
}

const char *usb_part_init(void)
{
    /* The PHY's 3.3 V, which the part ignores until told that it is there. */
    HAL_PWREx_EnableVddUSBVMEN();
    if (!comes(&PWR->SVMCR3, PWR_SVMCR3_USB33RDY)) {
        return "no 3.3 V for the USB";
    }
    HAL_PWREx_EnableVddUSB();

    /* And its clock, half of the board's 48 MHz crystal: the processor goes on
     * from the part's own oscillator. */
    LL_RCC_HSE_Enable();
    if (!comes(&RCC->SR, RCC_SR_HSERDY)) {
        return "the 48 MHz crystal does not start";
    }
    LL_RCC_HSE_SelectHSEDiv2AsDiv2Clock();
    LL_RCC_SetClockSource(LL_RCC_OTGPHY1CKREF_CLKSOURCE_HSE_DIV_2_OSC);

    __HAL_RCC_RIFSC_CLK_ENABLE();
    HAL_RIF_RISC_SetSlaveSecureAttributes(
        RIF_RISC_PERIPH_INDEX_OTG1HS, RIF_ATTRIBUTE_SEC | RIF_ATTRIBUTE_PRIV);

    __HAL_RCC_USB1_OTG_HS_FORCE_RESET();
    __HAL_RCC_USB1_OTG_HS_PHY_FORCE_RESET();
    __HAL_RCC_USB1_OTG_HS_CTL_FORCE_RESET();
    HAL_Delay(1u);
    __HAL_RCC_USB1_OTG_HS_CLK_ENABLE();
    __HAL_RCC_USB1_OTG_HS_CTL_RELEASE_RESET();
    HAL_Delay(1u);
    /* While the PHY is in its reset (74.4.4). */
    MODIFY_REG(USB1_HS_PHYC->USBPHYC_CR, USB_USBPHYC_CR_FSEL, PHY_24_MHZ);
    __HAL_RCC_USB1_OTG_HS_PHY_CLK_ENABLE();
    __HAL_RCC_USB1_OTG_HS_PHY_RELEASE_RESET();
    HAL_Delay(1u);
    __HAL_RCC_USB1_OTG_HS_RELEASE_RESET();
    HAL_Delay(1u);

    /* A board with no guest to run sleeps until the PC speaks: what hears it
     * stays awake, and out of reset nothing does. */
    __HAL_RCC_USB1_OTG_HS_CLK_SLEEP_ENABLE();
    __HAL_RCC_USB1_OTG_HS_PHY_CLK_SLEEP_ENABLE();
    return NULL;
}

void USB1_OTG_HS_IRQHandler(void)
{
    tusb_int_handler(0u, true);
}
