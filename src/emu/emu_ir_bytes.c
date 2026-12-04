/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_ir_bytes.c - emitted bytes per IR operation. See emu_ir_bytes.h.
 */

#include "emu/emu_ir_bytes.h"

#if EMU_JIT_BYTE_STATS

#include "emu/emu_ir.h"
#include "emu/emu_types.h"

#include <string.h>

typedef struct {
    uint32_t count;
    uint32_t bytes;
} pending_t;

/* Per core: two cores translating at once must not mix their blocks. */
static EMU_PER_CORE pending_t g_pending[EMU_IR_OP_COUNT];
static EMU_PER_CORE uint32_t g_pending_bytes;

/*
 * Not per core, and so not exact under SMP, where two cores committing
 * at once can lose an increment. It is a histogram built for a single
 * core's measurement; say so rather than pay for atomics in it.
 */
static uint64_t g_count[EMU_IR_OP_COUNT];
static uint64_t g_bytes[EMU_IR_OP_COUNT];
static emu_ir_bytes_totals_t g_totals;

static EMU_PER_CORE uint32_t g_last_end;

void emu_ir_bytes_note_end(uint32_t end)
{
    g_last_end = end;
}

uint32_t emu_ir_bytes_last_end(void)
{
    return g_last_end;
}

void emu_ir_bytes_overlap(uint32_t guest, uint32_t dup, uint32_t code,
                          int partway)
{
    g_totals.spanned++;
    g_totals.span += guest;
    g_totals.dup += dup;
    g_totals.dup_code += code;
    if (dup != 0u) {
        g_totals.overlapped++;
    }
    if (partway) {
        g_totals.partway++;
    }
}

void emu_ir_bytes_begin(void)
{
    memset(g_pending, 0, sizeof(g_pending));
    g_pending_bytes = 0u;
}

void emu_ir_bytes_op(uint32_t op, uint32_t bytes)
{
    if (op >= EMU_IR_OP_COUNT) {
        return;
    }
    g_pending[op].count++;
    g_pending[op].bytes += bytes;
    g_pending_bytes += bytes;
}

void emu_ir_bytes_commit(uint32_t guest, uint32_t bytes)
{
    for (uint32_t i = 0; i < EMU_IR_OP_COUNT; i++) {
        g_count[i] += g_pending[i].count;
        g_bytes[i] += g_pending[i].bytes;
    }
    g_totals.blocks++;
    g_totals.guest += guest;
    g_totals.bytes += bytes;
    /* What the operations did not account for: frame, exits, FP setup. */
    if (bytes > g_pending_bytes) {
        g_totals.frame += bytes - g_pending_bytes;
    }
    emu_ir_bytes_begin();
}

uint32_t emu_ir_bytes_report(emu_ir_bytes_totals_t *totals,
                             emu_ir_bytes_row_t *rows, uint32_t max)
{
    uint32_t n = 0u;

    *totals = g_totals;
    for (uint32_t i = 0; i < EMU_IR_OP_COUNT; i++) {
        if (g_count[i] == 0u) {
            continue;
        }
        /* Insertion by bytes, largest first, keeping the top `max`. */
        uint32_t at = n;

        while (at > 0u && rows[at - 1u].bytes < g_bytes[i]) {
            at--;
        }
        if (at >= max) {
            continue;
        }
        const uint32_t last = (n < max) ? n : max - 1u;

        for (uint32_t k = last; k > at; k--) {
            rows[k] = rows[k - 1u];
        }
        /* emu_ir_op_name's, which every operation must have
         * (test_ir.c, test_every_op_is_named): a second table here
         * went without the DSP's for a day, and printed "?" for them. */
        rows[at].name = emu_ir_op_name((uint8_t)i);
        rows[at].count = g_count[i];
        rows[at].bytes = g_bytes[i];
        if (n < max) {
            n++;
        }
    }
    return n;
}

#endif /* EMU_JIT_BYTE_STATS */
