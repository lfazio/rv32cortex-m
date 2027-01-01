/* SPDX-License-Identifier: Apache-2.0 */
/*
 * usb.c - the F746's USB device, for usb_net.c: OTG_FS and the PHY inside it
 * (RM0385 chapter 37), on the Nucleo's CN13 (UM1974, table 10).
 */
#include "stm32f7xx_hal.h"

#include "usb_part.h"

#include "tusb.h"

const char *usb_part_init(void)
{
    GPIO_InitTypeDef pin = {
        .Pin = GPIO_PIN_11 | GPIO_PIN_12, /* D-, D+ */
        .Mode = GPIO_MODE_AF_PP,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_VERY_HIGH,
        .Alternate = GPIO_AF10_OTG_FS,
    };

    /* 48 MHz within a quarter of a percent, which the part's own oscillator is
     * not: clock_init took the ST-LINK's, or this is where it is missed. */
    if (__HAL_RCC_GET_PLL_OSCSOURCE() != RCC_PLLSOURCE_HSE) {
        return "no 8 MHz from the ST-LINK";
    }
    __HAL_RCC_CLK48_CONFIG(RCC_CLK48SOURCE_PLL);

    __HAL_RCC_GPIOA_CLK_ENABLE();
    HAL_GPIO_Init(GPIOA, &pin);

    /* The board's own 5 V off the connector (U12): the PC's is there. */
    __HAL_RCC_GPIOG_CLK_ENABLE();
    pin = (GPIO_InitTypeDef){.Pin = GPIO_PIN_6, .Mode = GPIO_MODE_OUTPUT_PP};
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_6, GPIO_PIN_RESET);
    HAL_GPIO_Init(GPIOG, &pin);
    __HAL_RCC_USB_OTG_FS_CLK_ENABLE();
    return NULL;
}

void OTG_FS_IRQHandler(void)
{
    tusb_int_handler(0u, true);
}
