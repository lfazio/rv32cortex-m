/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_ops.h - what the frontend's two machines share of their
 * emu_cpu_ops_t: everything that is the processor's and not the board's.
 * One of them runs at a time, on the one core.
 */
#ifndef M68K_OPS_H
#define M68K_OPS_H

#include "emu/emu_cpu.h"
#include "emu/emu_gdb.h"

#include "m68k/m68k_cpu.h"

const emu_gdb_target_t *m68k_gdb_target(void);

emu_cpu_t *m68k_ops_instance(unsigned index);
void m68k_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid);
void m68k_ops_reset_backend(emu_cpu_t *cpu);
void m68k_ops_invalidate(emu_cpu_t *cpu, uint32_t addr, uint32_t len);
void m68k_ops_halt(emu_cpu_t *cpu);
void m68k_ops_status(const emu_cpu_t *cpu, emu_cpu_status_t *out);
bool m68k_ops_select_backend(emu_cpu_t *cpu, bool want_jit);
void m68k_ops_set_nmi(emu_cpu_t *cpu);
const char *m68k_ops_reg_name(unsigned r);
uint32_t m68k_ops_reg_read(const emu_cpu_t *cpu, unsigned r);
void m68k_ops_reg_write(emu_cpu_t *cpu, unsigned r, uint32_t v);
void m68k_ops_dump(const emu_cpu_t *cpu, emu_print_fn out, void *ctx);
void m68k_ops_report(emu_print_fn out, void *ctx);
#if EMU_ENABLE_TRACE
void m68k_ops_set_trace(emu_cpu_t *cpu, emu_trace_fn fn, void *user);
#endif

#if M68K_020
emu_run_reason_t m68020_ops_run(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired);
emu_run_reason_t m68020_ops_step(emu_cpu_t *cpu);
#endif

#if M68K_ATARI_ST || M68K_AMIGA
/*
 * For a machine that has a clock: as many as `budget`, by the interpreter or
 * by translated code, and none that starts at the deadline or after it. Either
 * comes back then, translated code saying it waits. `step` is the
 * interpreter's, always.
 */
emu_run_reason_t m68k_ops_until(emu_cpu_t *cpu, uint32_t budget, uint32_t *did, bool step);
#endif

/* A number, for a report: there is no printf below the platform. */
void m68k_out_dec(emu_print_fn out, void *ctx, uint64_t v);

#endif /* M68K_OPS_H */
