/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spike_side.h - one hart of Spike's, inside a fuzzer.
 *
 * Spike (riscv-isa-sim, BSD-3-Clause) is a library as well as a program,
 * and a processor_t needs only something to answer its accesses. This is
 * that something, with a C face: a hart that is put in a state, stepped one
 * instruction at a time and read back. fuzz_rv32_jit.c built with FZ_SPIKE
 * (fuzz-rv32-spike) and fuzz_rv32_vm.c step the interpreter beside it.
 *
 * Nothing of Spike is in this tree. scripts/fetch-spike.sh builds it, at a
 * pinned commit, and its headers and library are used from there.
 */
#ifndef SPIKE_SIDE_H
#define SPIKE_SIDE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * An access that `mem` had nothing for: a device, a ROM, or nobody. False
 * is an access fault. `size` is 1, 2, 4 or 8, `addr` a multiple of it.
 */
typedef struct spk_io {
    bool (*load)(uint32_t addr, uint32_t size, uint8_t *bytes);
    bool (*store)(uint32_t addr, uint32_t size, const uint8_t *bytes);
    /* An instruction's halfword. */
    bool (*fetch)(uint32_t addr, uint8_t *bytes);
    /* The host's address of a byte of RAM, or NULL. */
    uint8_t *(*mem)(uint32_t addr);
} spk_io_t;

/*
 * Once a process. `isa` as Spike's --isa takes it; `vlen` is in it. False,
 * having said why, if Spike refuses it.
 */
bool spk_init(const char *isa, unsigned pmp_entries, unsigned triggers,
              unsigned cache_block, const spk_io_t *io);

/* The hart as reset leaves it, PMP off (Spike's own reset opens it), at pc. */
void spk_reset(uint32_t pc);

/* One instruction, or one trap entered. */
void spk_step(void);

/* What the TLB and the instruction cache of Spike's keep, forgotten. */
void spk_flush(void);

/* The state a step leaves. */
uint32_t spk_pc(void);
void spk_set_pc(uint32_t pc);
unsigned spk_priv(void);
void spk_set_priv(unsigned priv);
bool spk_waiting(void); /* WFI or a WRS, nothing having ended it */
void spk_wake(void);
uint32_t spk_x(unsigned i);
void spk_set_x(unsigned i, uint32_t v);
uint64_t spk_f(unsigned i);
/* False if the bits over 64 are not all ones, as a boxed value has them. */
bool spk_f_boxed(unsigned i);
void spk_set_f(unsigned i, uint64_t v);
/* A vector register's bytes, or NULL without the unit. */
uint8_t *spk_v(unsigned i);

/* A CSR, asked from outside the hart: no side effect and no privilege. False
 * if Spike has none of that number. */
bool spk_csr(unsigned csr, uint32_t *v);
bool spk_set_csr(unsigned csr, uint32_t v);

/* The interrupt lines, which no CSR write reaches. */
void spk_set_mip(uint32_t mask, uint32_t v);
void spk_set_time(uint64_t v);

/* An instruction as Spike's disassembler has it. */
const char *spk_disasm(uint32_t insn);

#ifdef __cplusplus
}
#endif

#endif /* SPIKE_SIDE_H */
