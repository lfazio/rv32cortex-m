/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_main.c - Host unit tests for the pieces that are awkward to reach
 * from a guest program: RVC expansion of encodings a compiler never emits,
 * and bus permission enforcement.
 */

#include "tests.h"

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

int main(void)
{
#if EMU_GUEST_ARCH_RV32
    test_decode();
#endif
    test_bus();
    test_uart();
#if EMU_GUEST_ARCH_RV32
    test_ecall();
#endif
    test_fb();
#if EMU_GUEST_ARCH_RV32
    test_aplic();
#endif
#if EMU_HAVE_VIRTIO
    test_virtio();
#endif
    test_input();
    test_ir();
    test_jit();
    test_cycles();
    test_cpu();
    test_gdb();
#if EMU_GUEST_ARCH_RV32
    test_fpu();
#endif
#if EMU_GUEST_ARCH_G4MH
    test_g4mh();
#endif
#if EMU_GUEST_ARCH_ARMV7M
    test_armv7m();
#endif
#if EMU_GUEST_ARCH_M68K
    test_m68k();
    test_mc68901();
#if M68K_ATARI_ST
    test_atarist();
#endif
#endif
#if EMU_GUEST_ARCH_PPC
    test_ppc();
    test_ppc_soc();
#endif

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
