/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_pinout.c - the guest part's pins, outside the emulator: see
 * emu_pinout.h.
 */

#include "emu_pinout.h"

#include "board_api.h"
#include "emu/emu_cycles.h"
#include "emu/emu_pins.h"
#include "emu_debug.h"

#if EMU_NET
#include "emu_net.h"
#include "emu_os.h"
#endif

static emu_pins_t *g_pins; /* NULL: a frontend with none */
static bool g_listened; /* reports go somewhere */
static emu_cycles_t g_clock;
static uint32_t g_sent_ms;
static uint32_t g_sent_changes;
static uint32_t g_seq;

#if EMU_NET
typedef struct {
    uint32_t seq;
    uint32_t ms;
} report_args_t;

static void net_pins_job(void *arg)
{
    const report_args_t *const a = (const report_args_t *)arg;

    emu_net_pins_send(g_pins, a->seq, a->ms);
}
#endif

static uint32_t now_ms(void)
{
    return (uint32_t)(emu_cycles_read(&g_clock, board_cycles()) /
                      (board_clock_hz() / 1000u));
}

static void report(uint32_t ms)
{
    g_sent_changes = g_pins->changes;
    g_sent_ms = ms;
#if EMU_NET
    if (emu_board_link_up()) {
        report_args_t a = {g_seq, ms};

        emu_os_net_call(net_pins_job, &a);
    }
#endif
    board_pins_report(g_pins, g_seq, ms);
    g_seq++;
}

void emu_pinout_start(const emu_cpu_ops_t *ops)
{
    g_pins = (ops->pins != NULL) ? ops->pins() : NULL;
    if (g_pins == NULL) {
        return;
    }
    board_pins_start(g_pins);
    emu_cycles_start(&g_clock, board_cycles());
    g_listened = emu_board_link_up() || board_pins_listened();
    if (g_listened) {
        report(0u);
    }
}

void emu_pinout_poll(void)
{
    if (g_pins != NULL && g_listened) {
        const uint32_t ms = now_ms();
        const uint32_t since = ms - g_sent_ms;

        if (since >= EMU_PINOUT_ALIVE_MS ||
            (g_pins->changes != g_sent_changes && since >= EMU_PINOUT_GAP_MS)) {
            report(ms);
        }
    }
}

void emu_pinout_end(void)
{
    if (g_pins != NULL && g_listened && g_pins->changes != g_sent_changes) {
        report(now_ms());
    }
}
