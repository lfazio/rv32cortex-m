/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_disasm.h - 68000 disassembly, for tracing and the monitor.
 */
#ifndef M68K_DISASM_H
#define M68K_DISASM_H

#include <stddef.h>
#include <stdint.h>

/* Build the disassembler (useful for tracing; costs flash). */
#ifndef M68K_ENABLE_DISASM
#define M68K_ENABLE_DISASM 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Format the instruction whose words are w[0..nwords-1], in the syntax
 * objdump and gdb print, and always NUL terminate. Returns the characters
 * written. Their syntax and not Motorola's because theirs can be compared:
 * tests/m68k-check/check.py holds the two equal over every operation word.
 *
 * With fewer words than the instruction has, the ones missing print as
 * `????` -- never as zeros, which would be a value.
 */
size_t m68k_disasm_words(char *buf, size_t buflen, uint32_t pc, const uint16_t *w,
                         unsigned nwords);

/*
 * For emu_cpu_ops_t.disasm. `insn` is four words, the first in the low
 * bits; a 68000 instruction can be five (`move.l #imm,abs.l`), whose last
 * is then `????`.
 */
size_t m68k_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn, unsigned len);

#ifdef __cplusplus
}
#endif

#endif /* M68K_DISASM_H */
