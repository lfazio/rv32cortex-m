/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vecbench.c - integer vector kernels, for what the JIT does with the
 * vector unit (Zve32x, -DRV32_EXT_ZVE32X=ON; docs/frontend/rv32-vector.md).
 *
 * Written with the RVV intrinsics rather than left to the vectoriser, so
 * the vector code is the same whatever GCC's cost model decides: each
 * kernel is a strip-mined loop -- vsetvli at its head, vl elements a
 * trip -- as compiled vector code is. They cover what such loops spend
 * their time in:
 *
 *   add     vle32, vadd.vv, vse32 at LMUL 2
 *   axpy    vmacc.vx at LMUL 4
 *   dot     a widening multiply-accumulate, 16 into 32 bits, and vredsum
 *   copy    vle8 / vse8 at LMUL 8: a memcpy
 *   avg     vaaddu on bytes, rounding to nearest-up (vxrm)
 *   clip    vnclip from 32 to 16 bits with saturation (vxsat)
 *   max     vmax.vv and vredmax
 *   gather  vlse32, a strided load, and vmul
 *   blend   an 8-bit alpha blend: vwmaccu.vx from bytes into halfwords,
 *           twice, and vnclipu.wi back to bytes -- bit 8, which the
 *           default leaves out, so that its figures, older than this
 *           kernel, stay what they were
 *   absdiff |a - b| in 16 bits, those under a threshold zeroed: two
 *           compares into v0 (vmslt.vx), a masked vrsub (the absolute
 *           value) and vmerge -- bit 9, outside the default too
 *   split   bytes into fields: a separator is a space or below it (two
 *           compares and vmor), counted (vcpop), the first of a strip
 *           found (vfirst), and each byte given its field's number
 *           (viota) -- bit 10, outside the default too
 *
 * Every kernel's result goes into one checksum, printed with minstret's
 * count between the markers; the host divides its cycles by that. A
 * trap prints its cause and pc and exits 1 rather than spinning.
 */

#include <riscv_vector.h>
#include <stddef.h>
#include <stdint.h>

#define UART_THR (*(volatile uint8_t *)0x10000000u)

#ifndef VECBENCH_ROUNDS
#define VECBENCH_ROUNDS 40
#endif

/*
 * Which kernels run, a bit each in the order of the loop below: add,
 * axpy, dot, copy, avg, clip, max, gather, blend, absdiff, split. The
 * first eight by default (blend is 0x100, absdiff 0x200, split 0x400);
 * one at a time says what each costs on a board, where a PC profile of
 * translated code cannot name the kernel it is in. The checksum is the
 * default's only with all of them.
 */
#ifndef VECBENCH_ONLY
#define VECBENCH_ONLY 0xFFu
#endif
#define K_ON(k) ((VECBENCH_ONLY >> (k)) & 1u)

#define N 1024

#define csr_read(name)                                                         \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("csrr %0, " name : "=r"(v_));                         \
        v_;                                                                    \
    })

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (uint8_t)*s++;
    }
}

static void puthex(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        UART_THR = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

static void putu(uint32_t v)
{
    char tmp[10];
    unsigned n = 0;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n != 0u) {
        UART_THR = (uint8_t)tmp[--n];
    }
}

static __attribute__((noreturn)) void exit_(int code)
{
    register int a0 __asm__("a0") = code;
    register int a7 __asm__("a7") = 93;

    __asm__ volatile("ecall" : : "r"(a0), "r"(a7));
    for (;;) {
    }
}

/* Any trap: its cause and where, then out. */
static __attribute__((interrupt("machine"), aligned(4))) void on_trap(void)
{
    puts_("VECBENCH-TRAP mcause ");
    puthex(csr_read("mcause"));
    puts_(" mepc ");
    puthex(csr_read("mepc"));
    puts_(" mtval ");
    puthex(csr_read("mtval"));
    puts_("\n");
    exit_(1);
}

static int32_t g_a[N], g_b[N], g_c[N];
static int16_t g_h[N], g_k[N];
static uint8_t g_s[4 * N], g_d[4 * N];

static uint32_t g_seed = 0x2545F491u;

static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

static uint32_t mix(uint32_t acc, uint32_t v)
{
    return ((acc << 5) | (acc >> 27)) ^ v;
}

static uint32_t sum_words(const void *p, size_t bytes)
{
    const uint32_t *w = p;
    uint32_t acc = 0u;

    for (size_t i = 0; i < bytes / 4u; i++) {
        acc = mix(acc, w[i]);
    }
    return acc;
}

/* ------------------------------------------------------------------ */
/* Kernels                                                             */
/* ------------------------------------------------------------------ */

static void k_add(int32_t *c, const int32_t *a, const int32_t *b, size_t n)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e32m2(n);
        const vint32m2_t x = __riscv_vle32_v_i32m2(a, vl);
        const vint32m2_t y = __riscv_vle32_v_i32m2(b, vl);

        __riscv_vse32_v_i32m2(c, __riscv_vadd_vv_i32m2(x, y, vl), vl);
        a += vl;
        b += vl;
        c += vl;
        n -= vl;
    }
}

static void k_axpy(int32_t *y, const int32_t *x, int32_t k, size_t n)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e32m4(n);
        vint32m4_t acc = __riscv_vle32_v_i32m4(y, vl);

        acc = __riscv_vmacc_vx_i32m4(acc, k, __riscv_vle32_v_i32m4(x, vl), vl);
        __riscv_vse32_v_i32m4(y, acc, vl);
        x += vl;
        y += vl;
        n -= vl;
    }
}

static int32_t k_dot(const int16_t *a, const int16_t *b, size_t n)
{
    const size_t vlmax = __riscv_vsetvlmax_e32m2();
    vint32m2_t acc = __riscv_vmv_v_x_i32m2(0, vlmax);

    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e16m1(n);

        acc = __riscv_vwmacc_vv_i32m2_tu(acc, __riscv_vle16_v_i16m1(a, vl),
                                         __riscv_vle16_v_i16m1(b, vl), vl);
        a += vl;
        b += vl;
        n -= vl;
    }
    const vint32m1_t z = __riscv_vmv_s_x_i32m1(0, 1);

    return __riscv_vmv_x_s_i32m1_i32(
        __riscv_vredsum_vs_i32m2_i32m1(acc, z, vlmax));
}

static void k_copy(uint8_t *d, const uint8_t *s, size_t n)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e8m8(n);

        __riscv_vse8_v_u8m8(d, __riscv_vle8_v_u8m8(s, vl), vl);
        d += vl;
        s += vl;
        n -= vl;
    }
}

static void k_avg(uint8_t *d, const uint8_t *a, const uint8_t *b, size_t n)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e8m2(n);
        const vuint8m2_t x = __riscv_vle8_v_u8m2(a, vl);
        const vuint8m2_t y = __riscv_vle8_v_u8m2(b, vl);

        __riscv_vse8_v_u8m2(d, __riscv_vaaddu_vv_u8m2(x, y, __RISCV_VXRM_RNU, vl),
                            vl);
        a += vl;
        b += vl;
        d += vl;
        n -= vl;
    }
}

static void k_clip(int16_t *d, const int32_t *a, size_t n)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e16m1(n);
        const vint32m2_t x = __riscv_vle32_v_i32m2(a, vl);

        __riscv_vse16_v_i16m1(d, __riscv_vnclip_wx_i16m1(x, 4, __RISCV_VXRM_RNU, vl),
                              vl);
        a += vl;
        d += vl;
        n -= vl;
    }
}

static int32_t k_max(const int32_t *a, const int32_t *b, size_t n)
{
    const size_t vlmax = __riscv_vsetvlmax_e32m4();
    vint32m4_t m = __riscv_vmv_v_x_i32m4(INT32_MIN, vlmax);

    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e32m4(n);
        const vint32m4_t x = __riscv_vmax_vv_i32m4(__riscv_vle32_v_i32m4(a, vl),
                                                   __riscv_vle32_v_i32m4(b, vl), vl);

        m = __riscv_vmax_vv_i32m4_tu(m, m, x, vl);
        a += vl;
        b += vl;
        n -= vl;
    }
    const vint32m1_t z = __riscv_vmv_s_x_i32m1(INT32_MIN, 1);

    return __riscv_vmv_x_s_i32m1_i32(__riscv_vredmax_vs_i32m4_i32m1(m, z, vlmax));
}

/* Every fourth word of a, times b: a strided load. */
static void k_gather(int32_t *c, const int32_t *a, const int32_t *b, size_t n)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e32m2(n);
        const vint32m2_t x =
            __riscv_vlse32_v_i32m2(a, 4 * (ptrdiff_t)sizeof(int32_t), vl);

        __riscv_vse32_v_i32m2(c, __riscv_vmul_vv_i32m2(x, __riscv_vle32_v_i32m2(b, vl), vl),
                              vl);
        a += 4u * vl;
        b += vl;
        c += vl;
        n -= vl;
    }
}

/*
 * d = (a * w + b * (255 - w) + 128) >> 8, saturated to a byte: the
 * products summed in halfwords (vwmaccu.vx, e8 into e16), rounded,
 * shifted and clipped back by vnclipu.wi under rnu.
 */
static void k_blend(uint8_t *d, const uint8_t *a, const uint8_t *b, size_t n,
                    uint8_t w)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e8m2(n);
        vuint16m4_t acc = __riscv_vmv_v_x_u16m4(0, vl);

        acc = __riscv_vwmaccu_vx_u16m4(acc, w, __riscv_vle8_v_u8m2(a, vl), vl);
        acc = __riscv_vwmaccu_vx_u16m4(acc, (uint8_t)(255u - w),
                                       __riscv_vle8_v_u8m2(b, vl), vl);
        __riscv_vse8_v_u8m2(d, __riscv_vnclipu_wx_u8m2(acc, 8, __RISCV_VXRM_RNU, vl),
                            vl);
        a += vl;
        b += vl;
        d += vl;
        n -= vl;
    }
}

static void k_absdiff(int16_t *d, const int16_t *a, const int16_t *b, size_t n,
                      int16_t t)
{
    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e16m2(n);
        vint16m2_t x = __riscv_vsub_vv_i16m2(__riscv_vle16_v_i16m2(a, vl),
                                             __riscv_vle16_v_i16m2(b, vl), vl);
        const vbool8_t neg = __riscv_vmslt_vx_i16m2_b8(x, 0, vl);

        x = __riscv_vrsub_vx_i16m2_mu(neg, x, x, 0, vl);

        const vbool8_t small = __riscv_vmslt_vx_i16m2_b8(x, t, vl);

        __riscv_vse16_v_i16m2(d, __riscv_vmerge_vxm_i16m2(x, 0, small, vl), vl);
        a += vl;
        b += vl;
        d += vl;
        n -= vl;
    }
}

/* d = each byte's field, modulo 256; returns how many separators there
 * are, mixed with where each strip's first one is. */
static uint32_t k_split(uint8_t *d, const uint8_t *s, size_t n)
{
    uint32_t count = 0u, where = 0u;

    while (n > 0u) {
        const size_t vl = __riscv_vsetvl_e8m2(n);
        const vuint8m2_t x = __riscv_vle8_v_u8m2(s, vl);
        const vbool4_t sep = __riscv_vmor_mm_b4(__riscv_vmseq_vx_u8m2_b4(x, 0x20u, vl),
                                                __riscv_vmsltu_vx_u8m2_b4(x, 0x20u, vl),
                                                vl);

        where = where * 33u + (uint32_t)__riscv_vfirst_m_b4(sep, vl);
        __riscv_vse8_v_u8m2(
            d, __riscv_vadd_vx_u8m2(__riscv_viota_m_u8m2(sep, vl), (uint8_t)count, vl),
            vl);
        count += (uint32_t)__riscv_vcpop_m_b4(sep, vl);
        s += vl;
        d += vl;
        n -= vl;
    }
    return count ^ (where << 12);
}

int main(void)
{
    __asm__ volatile("csrw mtvec, %0" : : "r"(on_trap));

    for (size_t i = 0; i < N; i++) {
        g_a[i] = (int32_t)rnd();
        g_b[i] = (int32_t)(rnd() >> 8);
        g_h[i] = (int16_t)rnd();
        g_k[i] = (int16_t)rnd();
    }
    for (size_t i = 0; i < 4u * N; i++) {
        g_s[i] = (uint8_t)rnd();
    }

    puts_("VECBENCH-START\n");
    const uint32_t i0 = csr_read("minstret");
    uint32_t sum = 0u;

    for (int r = 0; r < VECBENCH_ROUNDS; r++) {
        /* the lengths' shortfall, modulo 64: any round count stays in
         * bounds, and the first 64 rounds are what they always were */
        const int q = r % 64;

        if (K_ON(0)) {
            k_add(g_c, g_a, g_b, N - (size_t)q);
            sum = mix(sum, sum_words(g_c, sizeof(g_c)));
        }
        if (K_ON(1)) {
            k_axpy(g_c, g_a, 3 - q, N);
        }
        if (K_ON(2)) {
            sum = mix(sum, (uint32_t)k_dot(g_h, g_k, N - 3u * (size_t)q));
        }
        if (K_ON(3)) {
            k_copy(g_d, g_s, 4u * N - (size_t)q);
        }
        if (K_ON(4)) {
            k_avg(g_d, g_d, g_s + 1, 4u * N - 1u);
        }
        if (K_ON(5)) {
            k_clip(g_h, g_c, N);
        }
        if (K_ON(6)) {
            sum = mix(sum, (uint32_t)k_max(g_c, g_a, N - (size_t)q));
        }
        if (K_ON(7)) {
            k_gather(g_c, g_a, g_b, N / 4u);
        }
        if (K_ON(8)) {
            k_blend(g_d, g_d, g_s + 3, 4u * N - 3u - (size_t)q, (uint8_t)(1 + 4 * q));
        }
        if (K_ON(9)) {
            k_absdiff(g_k, g_h, g_k, N - (size_t)q, (int16_t)(64 + 32 * q));
        }
        if (K_ON(10)) {
            sum = mix(sum, k_split(g_d, g_s + q, 4u * N - (size_t)q));
        }
    }
    sum = mix(sum, sum_words(g_c, sizeof(g_c)));
    sum = mix(sum, sum_words(g_h, sizeof(g_h)));
    sum = mix(sum, sum_words(g_d, sizeof(g_d)));
    if (K_ON(9)) { /* only then: the default's checksum stays what it was */
        sum = mix(sum, sum_words(g_k, sizeof(g_k)));
    }
    sum = mix(sum, csr_read("vxsat"));

    const uint32_t i1 = csr_read("minstret");

    puts_("VECBENCH-END\nsum ");
    puthex(sum);
    puts_("\nguest instructions ");
    putu(i1 - i0);
    puts_("\n");
    return 0;
}
