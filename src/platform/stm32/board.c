/* SPDX-License-Identifier: Apache-2.0 */
/*
 * board.c - what the STM32s share and no other part has: the RNG behind
 * `seed`, and DBGMCU's clocks in Sleep.
 *
 * What any microcontroller's firmware needs beside its own board.c --
 * the command line, the guest's clock, the C library's thread-local
 * block, the two ends of a run -- is src/platform/mcu/board.c, where this
 * file's other half went when the RP2350 became the first part here that
 * is not ST's.
 */

#include "board.h"
#include "board_hal.h"

#include "emu_console.h"

/*
 * The entropy source: the part's RNG, through the HAL. The F746 and the
 * N6 have one -- a true RNG fed by analogue noise, a word every 40 or so
 * of its clock's periods -- and the HAL spells it alike on both; the
 * F446 has none, and builds without Zkr.
 *
 * **Never blocks.** HAL_RNG_GenerateRandomNumber waits for DRDY, up to
 * 2 ms; a poll of `seed` must answer at once, so DRDY is tested first
 * and its absence is WAIT, which the guest's loop expects. Each word is
 * two answers, the high half kept for the next poll: no half is handed
 * out twice. A seed or clock error (SECS, CECS) is what Zkr calls BIST:
 * the RNG is brought up again, and the guest asks again.
 *
 * **The guest's window reaches the RNG too** (platform.c): a guest that
 * reads its DR takes words this source then never sees, and one that
 * turns it off leaves `seed` at WAIT. Neither takes the emulator down,
 * which is the line the window draws, so the RNG stays the guest's to
 * reach -- and seed's polls are this file's.
 */
#if defined(RNG) /* the F746 and the N6; RM0390's F446 has none */
#ifndef HAL_RNG_MODULE_ENABLED
#error "the part's hal_conf.h must enable the RNG: board_entropy_source uses it"
#endif

static RNG_HandleTypeDef g_rng;
static uint16_t g_rng_half;
static bool g_rng_half_ready;

static bool rng_start(void)
{
    __HAL_RCC_RNG_CLK_ENABLE();
    g_rng.Instance = RNG;
#ifdef RNG_CED_ENABLE
    g_rng.Init.ClockErrorDetection = RNG_CED_ENABLE;
#endif
    return HAL_RNG_Init(&g_rng) == HAL_OK;
}

static emu_entropy_t stm32_entropy(uint16_t *out)
{
    uint32_t w = 0u;

    if (g_rng_half_ready) {
        g_rng_half_ready = false;
        *out = g_rng_half;
        return EMU_ENTROPY_OK;
    }
    if (__HAL_RNG_GET_FLAG(&g_rng, RNG_FLAG_SECS) ||
        __HAL_RNG_GET_FLAG(&g_rng, RNG_FLAG_CECS)) {
        (void)HAL_RNG_DeInit(&g_rng);
        return rng_start() ? EMU_ENTROPY_TESTING : EMU_ENTROPY_DEAD;
    }
    if (!__HAL_RNG_GET_FLAG(&g_rng, RNG_FLAG_DRDY)) {
        return EMU_ENTROPY_WAIT;
    }
    if (HAL_RNG_GenerateRandomNumber(&g_rng, &w) != HAL_OK) {
        return EMU_ENTROPY_WAIT;
    }
    *out = (uint16_t)w;
    g_rng_half = (uint16_t)(w >> 16);
    g_rng_half_ready = true;
    return EMU_ENTROPY_OK;
}

emu_entropy_fn board_entropy_source(void)
{
    if (!rng_start()) {
        emu_console_printf("emu: the RNG did not start: seed reads DEAD\n");
        return NULL;
    }
    return stm32_entropy;
}
#else
/* No RNG on the part, and so no Zkr by default (CMakeLists.txt). */
emu_entropy_fn board_entropy_source(void)
{
    return NULL;
}
#endif

#if defined(DBGMCU_CR_DBG_SLEEP)
#if defined(EMU_WFI_CHECK) && EMU_WFI_CHECK
static volatile uint32_t g_wfi_cleared; /* DBGMCU_CR after the clear */
#endif

/*
 * The clocks on in Sleep. Measured in the park loop with no probe
 * attached (EMU_WFI_CHECK): on the F746 with DBG_SLEEP set a quarter of a
 * second of WFI counted 53,999,852 cycles; cleared, SysTick still woke the
 * core 250 times but CYCCNT counted 43,558, only the time awake, and the
 * probe could not connect -- neither probe-rs nor OpenOCD reaches a core
 * waiting in WFI without it, and a parked firmware's lwIP clock once ran
 * at 6% of real time (board_idle). The F446 the same since 2026-11-28
 * (scripts/check-wfi-attach.sh TREE stm32f446).
 *
 * Every build, because the register is not the firmware's alone: only a
 * power-on reset clears it, and probe-rs sets 0x7 whenever it attaches,
 * so without this what a firmware did in Sleep depended on what wrote the
 * register last. What it costs is the power Sleep would have saved, on a
 * bench board. (The N6 needs no bit: stm32n6/board.c.)
 */
void board_dbg_sleep_on(void)
{
#if defined(EMU_WFI_CHECK) && EMU_WFI_CHECK
    /*
     * As a power-on reset leaves it, and read back after a barrier: one
     * F746 run without it found bit 0 set again at the park, for a reason
     * not found, with nothing here setting it.
     */
    DBGMCU->CR = 0u;
    __DSB();
    g_wfi_cleared = DBGMCU->CR;
#endif
    DBGMCU->CR |= DBGMCU_CR_DBG_SLEEP;
}

/*
 * -DEMU_WFI_CHECK=ON: the first time the firmware parks, a quarter of a
 * second of WFI by SysTick's millisecond, timed by CYCCNT -- from inside,
 * because the probe sets DBGMCU_CR whenever it attaches and so cannot ask
 * what the firmware's own setting does. board_dbg_sleep_on cleared the
 * register first, as a power-on reset would. With DBG_SLEEP set this
 * prints about a quarter of the core clock in cycles and 250 wake-ups;
 * without it the 250 wake-ups still come, SysTick running, and CYCCNT
 * counts only the time awake -- 45,002 cycles on the F746.
 */
void board_wfi_check(void)
{
#if defined(EMU_WFI_CHECK) && EMU_WFI_CHECK
    static bool checked;

    if (checked) {
        return;
    }
    checked = true;

    uint32_t wakes = 0u;
    uint32_t t0 = HAL_GetTick();

    while (HAL_GetTick() == t0) {
    }
    t0 = HAL_GetTick();
    const uint32_t c0 = DWT->CYCCNT;
    while (HAL_GetTick() - t0 < 250u) {
        __WFI();
        wakes++;
    }
    emu_console_printf("wfi-check cycles %u wakes %u dbgmcu %08x "
                       "cleared %08x\n",
                       (unsigned)(DWT->CYCCNT - c0), (unsigned)wakes,
                       (unsigned)DBGMCU->CR, (unsigned)g_wfi_cleared);
#endif
}
#endif /* DBGMCU_CR_DBG_SLEEP */
