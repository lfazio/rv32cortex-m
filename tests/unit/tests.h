/* SPDX-License-Identifier: Apache-2.0 */
#ifndef RV32_TESTS_H
#define RV32_TESTS_H

#include <stdint.h>
#include <stdio.h>

extern int g_checks;
extern int g_failures;

#define CHECK_EQ(got, want)                                                    \
    check_eq(__FILE__, __LINE__, #got, (uint32_t)(got), (uint32_t)(want))
/*
 * The 64-bit form, and it exists because the 32-bit one **silently
 * truncates**. CHECK_EQ casts both sides to uint32_t, so every
 * assertion about a double or a register pair compared only the low
 * half: reversing SUBF.D's operands turns 2.0 into -2.0, which differ
 * in the *sign bit* -- the top of the high word -- and six tests of it
 * went on passing.
 *
 * Use this for anything wider than a register. The truncation is not a
 * compiler warning, because the cast is written down.
 */
#define CHECK_EQ64(got, want)                                                  \
    check_eq64(__FILE__, __LINE__, #got, (uint64_t)(got), (uint64_t)(want))
#define CHECK(cond) check_eq(__FILE__, __LINE__, #cond, (cond) ? 1u : 0u, 1u)

void check_eq(const char *file, int line, const char *expr, uint32_t got,
              uint32_t want);
void check_eq64(const char *file, int line, const char *expr, uint64_t got,
                uint64_t want);

#if EMU_GUEST_ARCH_RV32
void test_decode(void);
#endif
void test_bus(void);
void test_uart(void);
#if EMU_GUEST_ARCH_RV32
void test_aplic(void);
void test_rv_harts(void);
#endif
#if EMU_GUEST_ARCH_RV32
void test_ecall(void);
#endif
#if EMU_HAVE_VIRTIO
void test_virtio(void);
#endif
void test_fb(void);
void test_fb_refresh(void);
void test_input(void);
void test_emupins(void);
void test_dhcpd(void);
void test_net_switch(void);
void test_ir(void);
void test_vfp_shape(void);
void test_jit(void);
void test_cycles(void);
void test_cpu(void);
void test_gdb(void);
#if EMU_GUEST_ARCH_RV32
void test_fpu(void);
void test_rv_vec(void);
void test_rv_csr(void);
void test_rv_fp(void);
void test_rv_zfh(void);
#endif
#if EMU_GUEST_ARCH_G4MH
void test_g4mh(void);
void test_g4mh_ecm(void);
void test_g4mh_clock(void);
void test_g4mh_tptm(void);
void test_g4mh_timers(void);
void test_g4mh_port(void);
void test_g4mh_hv(void);
#endif
#if EMU_GUEST_ARCH_ARMV7M
void test_armv7m(void);
void test_armv7m_tu(void);
#endif
void test_armv8m_etm(void); /* any core of ARMv8-M's */
void test_armv8m_dwt(void);
void test_armv81m_pmu(void);
void test_armv81m_native(void);
void test_armv7m_cores(void); /* any Cortex-M */
void test_armvm_window(void); /* any Cortex-M */
void test_armvm_debug(void);  /* any but the M0+ */
#if EMU_GUEST_ARCH_ARMV6M
void test_armv6m(void);
void test_armv6m_mtb(void);
#endif
#if EMU_GUEST_ARCH_M68K
void test_m68k(void);
void test_m68k_fpu(void);
void test_m68020(void);
void test_m68040(void);
void test_m68040_fpu(void);
void test_m68020_ir(void);
void test_m68k_jit(void);
void test_mc68901(void);
void test_z85c30(void);
void test_dsp56001(void);
void test_scsi(void);
void test_ata(void);
#if M68K_ATARI_ST
void test_atarist(void);
void test_ataritt(void);
void test_atarifalcon(void);
void test_falconvideo(void);
void test_falconsound(void);
#endif
#if M68K_AMIGA
void test_mos8520(void);
void test_nibblertc(void);
void test_wd33c93(void);
void test_amigablit(void);
void test_amigaaudio(void);
void test_amigadenise(void);
void test_amigaagnus(void);
void test_amigaboard(void);
void test_amigarun(void);
void test_amiga(void);
#endif
#endif
#if EMU_GUEST_ARCH_PPC
void test_ppc(void);
void test_ppc_soc(void);
#endif

#endif /* RV32_TESTS_H */
