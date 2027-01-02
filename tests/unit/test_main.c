/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_main.c - Host unit tests for the pieces that are awkward to reach
 * from a guest program: RVC expansion of encodings a compiler never emits,
 * and bus permission enforcement.
 */

#include "tests.h"

#include <string.h>

int g_checks;
int g_failures;

void check_eq(const char *file, int line, const char *expr, uint32_t got,
              uint32_t want)
{
    g_checks++;
    if (got != want) {
        g_failures++;
        fprintf(stderr, "%s:%d: %s\n    got  0x%08x\n    want 0x%08x\n", file,
                line, expr, got, want);
    }
}

void check_eq64(const char *file, int line, const char *expr, uint64_t got,
                uint64_t want)
{
    g_checks++;
    if (got != want) {
        g_failures++;
        fprintf(stderr, "%s:%d: %s\n    got  0x%016llx\n    want 0x%016llx\n",
                file, line, expr, (unsigned long long)got,
                (unsigned long long)want);
    }
}

/* All of them, or the one named: mutate-file.py runs one, some thousand
 * times. A name that is none runs nothing, and fails. */
#define RUN(test)                                                              \
    do {                                                                       \
        if (only == NULL || strcmp(only, #test) == 0) {                        \
            test();                                                            \
            ran++;                                                             \
        }                                                                      \
    } while (0)

int main(int argc, char **argv)
{
    const char *const only = (argc > 1) ? argv[1] : NULL;
    unsigned ran = 0u;

#if EMU_GUEST_ARCH_RV32
    RUN(test_decode);
#endif
    RUN(test_bus);
    RUN(test_uart);
#if EMU_GUEST_ARCH_RV32
    RUN(test_ecall);
#endif
    RUN(test_fb);
    RUN(test_fb_refresh);
#if EMU_GUEST_ARCH_RV32
    RUN(test_aplic);
#endif
#if EMU_HAVE_VIRTIO
    RUN(test_virtio);
#endif
    RUN(test_input);
    RUN(test_emupins);
    RUN(test_dhcpd);
    RUN(test_net_switch);
    RUN(test_ir);
    RUN(test_vfp_shape);
    RUN(test_jit);
    RUN(test_cycles);
    RUN(test_cpu);
    RUN(test_gdb);
#if EMU_GUEST_ARCH_RV32
    RUN(test_fpu);
    RUN(test_rv_harts); /* it translates, and test_jit is first to */
    RUN(test_rv_vec);
    RUN(test_rv_csr);
    RUN(test_rv_fp);
    RUN(test_rv_zfh);
#endif
#if EMU_GUEST_ARCH_G4MH
    RUN(test_g4mh);
    RUN(test_g4mh_ecm);
    RUN(test_g4mh_clock);
    RUN(test_g4mh_tptm);
    RUN(test_g4mh_timers);
    RUN(test_g4mh_port);
    RUN(test_g4mh_hv);
#endif
#if EMU_GUEST_ARCH_ARMV7M
    RUN(test_armv7m);
    RUN(test_armv7m_tu);
#endif
#if EMU_GUEST_ARCH_ARMV8M || EMU_GUEST_ARCH_ARMV81M || EMU_GUEST_ARCH_ARMV8M_TZ ||      \
    EMU_GUEST_ARCH_ARMV81M_TZ
    RUN(test_armv8m_etm);
    RUN(test_armv8m_dwt);
#endif
#if EMU_GUEST_ARCH_ARMV81M || EMU_GUEST_ARCH_ARMV81M_TZ
    RUN(test_armv81m_pmu);
    RUN(test_armv81m_native);
#endif
#if EMU_GUEST_ARCH_ARMV7M || EMU_GUEST_ARCH_ARMV8M || EMU_GUEST_ARCH_ARMV81M ||         \
    EMU_GUEST_ARCH_ARMV8M_TZ || EMU_GUEST_ARCH_ARMV81M_TZ || EMU_GUEST_ARCH_ARMV6M
    RUN(test_armv7m_cores);
    RUN(test_armvm_window);
#endif
#if EMU_GUEST_ARCH_ARMV7M || EMU_GUEST_ARCH_ARMV8M || EMU_GUEST_ARCH_ARMV81M ||         \
    EMU_GUEST_ARCH_ARMV8M_TZ || EMU_GUEST_ARCH_ARMV81M_TZ
    RUN(test_armvm_debug);
#endif
#if EMU_GUEST_ARCH_ARMV6M
    RUN(test_armv6m);
    RUN(test_armv6m_mtb);
#endif
#if EMU_GUEST_ARCH_M68K
    RUN(test_m68k);
    RUN(test_m68k_fpu);
    RUN(test_m68k_jit);
#if M68K_020
    RUN(test_m68020);
    RUN(test_m68040);
    RUN(test_m68040_fpu);
    RUN(test_m68020_ir);
#endif
    RUN(test_mc68901);
    RUN(test_z85c30);
    RUN(test_dsp56001);
    RUN(test_scsi);
    RUN(test_ata);
#if M68K_ATARI_ST
    RUN(test_atarist);
#if M68K_020
    RUN(test_ataritt);
    RUN(test_atarifalcon);
    RUN(test_falconvideo);
    RUN(test_falconsound);
#endif
#endif
#if M68K_AMIGA
    RUN(test_mos8520);
    RUN(test_nibblertc);
    RUN(test_wd33c93);
    RUN(test_amigablit);
    RUN(test_amigaaudio);
    RUN(test_amigadenise);
    RUN(test_amigaagnus);
    RUN(test_amigaboard);
    RUN(test_amigarun);
    RUN(test_amiga);
#endif
#endif
#if EMU_GUEST_ARCH_PPC
    RUN(test_ppc);
    RUN(test_ppc_soc);
#endif

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0 && ran != 0u) ? 0 : 1;
}
