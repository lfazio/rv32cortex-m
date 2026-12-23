/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_gdb.c - what gdb needs to know about the 68000: the counterpart of
 * ppc_gdb.c, and the second big-endian target. The protocol is
 * src/emu/emu_gdb.c.
 *
 * gdb's "org.gnu.gdb.m68k.core": d0 to d7, a0 to a5, fp, sp, ps, pc,
 * eighteen registers checked by name. `ps` is the status register, sixteen
 * bits in a 32-bit register. Not described: the other stack pointer, which
 * gdb has no name for; the state dump prints it.
 */

#include "emu/emu_gdb.h"
#include "m68k/m68k_cpu.h"

#define M68K_GDB_PS 16u
#define M68K_GDB_PC 17u
#define M68K_GDB_NREGS 18u

const emu_gdb_target_t *m68k_gdb_target(void);

static m68k_cpu_t *cpu_of_gdb(const emu_cpu_t *cpu)
{
    /* Same cast m68k_frontend.c makes: the core *is* the cpu. */
    return (m68k_cpu_t *)(void *)(uintptr_t)cpu;
}

static uint64_t m68k_gdb_reg_get(const emu_cpu_t *cpu, unsigned n)
{
    const m68k_cpu_t *const c = cpu_of_gdb(cpu);

    if (n < M68K_NREGS) {
        return c->r[n];
    }
    return (n == M68K_GDB_PS) ? m68k_get_sr(c) : (n == M68K_GDB_PC) ? c->pc : 0u;
}

/* An odd pc is an address error when it is jumped to; one that is simply
 * there is a state the core cannot be in (fuzz-gdb's rule). */
static void m68k_gdb_pc_set(emu_cpu_t *cpu, uint32_t pc)
{
    cpu_of_gdb(cpu)->pc = pc & ~1u;
}

static void m68k_gdb_reg_set(emu_cpu_t *cpu, unsigned n, uint64_t v)
{
    m68k_cpu_t *const c = cpu_of_gdb(cpu);

    if (n < M68K_NREGS) {
        c->r[n] = (uint32_t)v;
    } else if (n == M68K_GDB_PS) {
        m68k_set_sr(c, (uint32_t)v); /* swaps the stacks, as the core does */
    } else if (n == M68K_GDB_PC) {
        m68k_gdb_pc_set(cpu, (uint32_t)v);
    }
}

static uint32_t m68k_gdb_pc_get(const emu_cpu_t *cpu)
{
    return cpu_of_gdb(cpu)->pc;
}

static const char k_m68k_xml[] =
    "<?xml version=\"1.0\"?>"
    "<!DOCTYPE target SYSTEM \"gdb-target.dtd\">"
    "<target version=\"1.0\">"
    "<architecture>m68k:68000</architecture>"
    "<feature name=\"org.gnu.gdb.m68k.core\">"
    "<reg name=\"d0\" bitsize=\"32\"/>"
    "<reg name=\"d1\" bitsize=\"32\"/>"
    "<reg name=\"d2\" bitsize=\"32\"/>"
    "<reg name=\"d3\" bitsize=\"32\"/>"
    "<reg name=\"d4\" bitsize=\"32\"/>"
    "<reg name=\"d5\" bitsize=\"32\"/>"
    "<reg name=\"d6\" bitsize=\"32\"/>"
    "<reg name=\"d7\" bitsize=\"32\"/>"
    "<reg name=\"a0\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"a1\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"a2\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"a3\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"a4\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"a5\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"fp\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"sp\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"ps\" bitsize=\"32\"/>"
    "<reg name=\"pc\" bitsize=\"32\" type=\"code_ptr\"/>"
    "</feature>"
    "</target>";

static const emu_gdb_target_t k_m68k_gdb_target = {
    .nregs = M68K_GDB_NREGS,
    .reg_bytes = 4u,
    .pc_regno = M68K_GDB_PC,
    .reg_get = m68k_gdb_reg_get,
    .reg_set = m68k_gdb_reg_set,
    .pc_get = m68k_gdb_pc_get,
    .pc_set = m68k_gdb_pc_set,
    .stop_signal = 5,
    .arch = "m68k:68000",
    .target_xml = k_m68k_xml,
};

const emu_gdb_target_t *m68k_gdb_target(void)
{
    return &k_m68k_gdb_target;
}
