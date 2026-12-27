/* SPDX-License-Identifier: Apache-2.0 */
/*
 * pins.c - pins of the guest's part on pins of a Nucleo.
 *
 * Which is which is the table below, a level for a level: an output of the
 * guest's is an output here, one that has let go is an input with the
 * resistor that the guest asked for, and what is on the pin is what the
 * guest reads. The names are an RH850/U2B's, those that Renesas's starter
 * kit has its lamp and its button on; another frontend with ports would have
 * lines of its own.
 *
 * Through the HAL, at the guest's store: HAL_GPIO_WritePin for a level, and
 * HAL_GPIO_Init only when the pin changes what it is.
 */

#include "board.h"
#include "board_hal.h"

#include "emu/emu_pins.h"

typedef struct {
    const char *bank;
    uint8_t pin;
    bool lamp; /* the link's until the guest drives it; else an input */
    GPIO_TypeDef *port;
    uint16_t mask;
} board_pin_t;

static const board_pin_t k_pins[] = {
#if defined(STM32F746xx)
    {"P02", 3u, true, GPIOB, GPIO_PIN_14}, /* red: LD3 */
    {"P02", 8u, true, GPIOB, GPIO_PIN_0}, /* green: LD1 */
    {"P02", 10u, true, GPIOB, GPIO_PIN_7}, /* blue: LD2 */
#if !(defined(EMU_NMI_BUTTON) && EMU_NMI_BUTTON)
    {"P14", 0u, false, GPIOC, GPIO_PIN_13}, /* the button: high pressed */
#endif
#elif defined(STM32F446xx)
    {"P02", 8u, true, GPIOA, GPIO_PIN_5}, /* green: LD2 */
    {"P14", 0u, false, GPIOC, GPIO_PIN_13}, /* the button: low pressed */
#elif defined(STM32N657xx)
    {"P02", 3u, true, GPIOG, GPIO_PIN_10}, /* red: LD2 */
    {"P02", 8u, true, GPIOG, GPIO_PIN_0}, /* green: LD3 */
    {"P02", 10u, true, GPIOG, GPIO_PIN_8}, /* blue: LD1 */
    {"P14", 0u, false, GPIOC, GPIO_PIN_13}, /* the button */
#else
#error "which pins of this board are the guest's?"
#endif
};
#define PINS (sizeof(k_pins) / sizeof(k_pins[0]))

/* What each is now. */
enum { NOT_OURS, INPUT, INPUT_UP, INPUT_DOWN, OUTPUT };
static uint8_t g_is[PINS];
static uint8_t g_bank[PINS]; /* its index in the frontend's */

bool board_pins_have_leds(void)
{
    for (unsigned i = 0u; i < PINS; i++) {
        if (k_pins[i].lamp && g_is[i] != NOT_OURS) {
            return true;
        }
    }
    return false;
}

static void become(unsigned i, unsigned is)
{
    GPIO_InitTypeDef gpio = {0};

    if (g_is[i] == is) {
        return;
    }
    g_is[i] = (uint8_t)is;
    gpio.Pin = k_pins[i].mask;
    gpio.Mode = (is == OUTPUT) ? GPIO_MODE_OUTPUT_PP : GPIO_MODE_INPUT;
    gpio.Pull = (is == INPUT_UP)     ? GPIO_PULLUP
                : (is == INPUT_DOWN) ? GPIO_PULLDOWN
                                     : GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(k_pins[i].port, &gpio);
}

static void on_drive(void *ctx, const emu_pin_bank_t *bank, unsigned index)
{
    (void)ctx;
    for (unsigned i = 0u; i < PINS; i++) {
        const uint16_t bit = (uint16_t)(1u << k_pins[i].pin);

        if (g_bank[i] != index) {
            continue;
        }
        if ((bank->now.driven & bit) != 0u) {
            /* The level first, or the pin starts at the last one's. */
            HAL_GPIO_WritePin(k_pins[i].port, k_pins[i].mask,
                              (bank->now.level & bit) != 0u ? GPIO_PIN_SET
                                                            : GPIO_PIN_RESET);
            become(i, OUTPUT);
        } else if (!k_pins[i].lamp || g_is[i] != NOT_OURS ||
                   (bank->now.out & bit) != 0u) {
            become(i, (bank->now.up & bit) != 0u     ? INPUT_UP
                      : (bank->now.down & bit) != 0u ? INPUT_DOWN
                                                     : INPUT);
        }
    }
}

static uint16_t on_sense(void *ctx, unsigned index, uint16_t *wired)
{
    unsigned level = 0u;

    (void)ctx;
    *wired = 0u;
    for (unsigned i = 0u; i < PINS; i++) {
        if (g_bank[i] == index && g_is[i] != NOT_OURS) {
            *wired = (uint16_t)(*wired | (1u << k_pins[i].pin));
            if (HAL_GPIO_ReadPin(k_pins[i].port, k_pins[i].mask) ==
                GPIO_PIN_SET) {
                level |= 1u << k_pins[i].pin;
            }
        }
    }
    return (uint16_t)level;
}

void board_pins_start(emu_pins_t *pins)
{
    static const emu_pins_board_t k_board = {on_drive, on_sense};

#if defined(STM32F746xx)
    __HAL_RCC_GPIOB_CLK_ENABLE();
#elif defined(STM32F446xx)
    __HAL_RCC_GPIOA_CLK_ENABLE();
#else
    __HAL_RCC_GPIOG_CLK_ENABLE();
#endif
    __HAL_RCC_GPIOC_CLK_ENABLE();
    for (unsigned i = 0u; i < PINS; i++) {
        g_bank[i] = (uint8_t)emu_pins_find(pins, k_pins[i].bank);
    }
    emu_pins_connect(pins, &k_board, NULL);
}
