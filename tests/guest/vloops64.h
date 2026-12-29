/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vloops64.h - vloops.c's other set: loops over 64-bit integers and
 * doubles, for a hart with Zve64d or V. Built with -DVLOOPS_64=1, as
 * vloops64 with the vector unit and vloops64-s without, in the same frame.
 *
 * As there: no reassociation but where the arithmetic is exact, and a
 * fused multiply-add only where the loop asks for one.
 */

static double g_da[N + 16], g_db[N + 16]; /* in [-4, 4) */
static double g_di[N + 16];               /* small integers: exact sums */

static void ret64(uint64_t v)
{
    g_ret = (uint32_t)v ^ (uint32_t)(v >> 32) * 0x9E3779B1u;
}

static void retd(double v)
{
    uint64_t b;

    __builtin_memcpy(&b, &v, 8);
    ret64(b);
}

/* --- integers of 64 bits -------------------------------------------- */

LOOP l_addl(int n)
{
    const uint64_t *R a = g_a.ul, *R b = g_b.ul;
    uint64_t *R d = g_d.ul;

    for (int i = 0; i < n; i++) {
        d[i] = a[i] + b[i];
    }
}

LOOP l_scalel(int n) /* a product and a sum */
{
    const uint64_t *R a = g_a.ul, *R b = g_b.ul;
    uint64_t *R d = g_d.ul;

    for (int i = 0; i < n; i++) {
        d[i] = a[i] * 0x100000001B3ull + (b[i] ^ (a[i] >> 7));
    }
}

LOOP l_suml(int n) /* words into a long */
{
    const int32_t *R a = g_a.w;
    int64_t s = 0;

    for (int i = 0; i < n; i++) {
        s += a[i];
    }
    ret64((uint64_t)s);
}

LOOP l_dotl(int n) /* a filter's accumulator */
{
    const int32_t *R a = g_a.w, *R b = g_b.w;
    int64_t s = 0;

    for (int i = 0; i < n; i++) {
        s += (int64_t)a[i] * b[i];
    }
    ret64((uint64_t)s);
}

LOOP l_q31(int n) /* the high half of a product, the way C has it */
{
    const int32_t *R a = g_a.w, *R b = g_b.w;
    int32_t *R d = g_d.w;

    for (int i = 0; i < n; i++) {
        d[i] = (int32_t)(((int64_t)a[i] * b[i] + (1 << 30)) >> 31);
    }
}

LOOP l_maxl(int n)
{
    const int64_t *R a = g_a.l;
    int64_t m = a[0];

    for (int i = 1; i < n; i++) {
        m = (a[i] > m) ? a[i] : m;
    }
    ret64((uint64_t)m);
}

LOOP l_clampl(int n)
{
    const int64_t *R a = g_a.l;
    int64_t *R d = g_d.l;

    for (int i = 0; i < n; i++) {
        d[i] = (a[i] < 0) ? 0 : a[i] >> 3;
    }
}

LOOP l_countl(int n)
{
    const int64_t *R a = g_a.l, *R b = g_b.l;
    uint32_t c = 0u;

    for (int i = 0; i < n; i++) {
        c += (a[i] < b[i]) ? 1u : 0u;
    }
    g_ret = c;
}

/* --- doubles --------------------------------------------------------- */

LOOP l_addd(int n)
{
    const double *R a = g_da, *R b = g_db;
    double *R d = g_d.d;

    for (int i = 0; i < n; i++) {
        d[i] = a[i] + b[i];
    }
}

LOOP l_axpyd(int n)
{
    const double *R a = g_da, *R b = g_db;
    double *R d = g_d.d;

    for (int i = 0; i < n; i++) {
        d[i] = 1.25 * a[i] + b[i];
    }
}

LOOP l_fmad(int n)
{
    const double *R a = g_da, *R b = g_db;
    double *R d = g_d.d;

    for (int i = 0; i < n; i++) {
        d[i] = __builtin_fma(a[i], b[i], a[i]);
    }
}

LOOP l_divd(int n)
{
    const double *R a = g_da, *R b = g_db;
    double *R d = g_d.d;

    for (int i = 0; i < n; i++) {
        d[i] = a[i] / b[i];
    }
}

LOOP l_sumd(int n) /* in order: vfredosum */
{
    const double *R a = g_da;
    double s = 0.;

    for (int i = 0; i < n; i++) {
        s += a[i];
    }
    retd(s);
}

EXACT_FP static void l_dotd(int n)
{
    const double *R a = g_di, *R b = g_di + 7;
    double s = 0.;

    for (int i = 0; i < n; i++) {
        s += a[i] * b[i];
    }
    retd(s);
}

EXACT_FP static void l_maxd(int n)
{
    const double *R a = g_da;
    double m = a[0];

    for (int i = 1; i < n; i++) {
        m = (a[i] > m) ? a[i] : m;
    }
    retd(m);
}

LOOP l_ftod(int n) /* singles, computed in double and stored back */
{
    const float *R a = g_fa, *R b = g_fb;
    float *R d = g_d.f;

    for (int i = 0; i < n; i++) {
        d[i] = (float)((double)a[i] * 0.1 + (double)b[i]);
    }
}

LOOP l_itod(int n)
{
    const int32_t *R a = g_a.w;
    double *R d = g_d.d;

    for (int i = 0; i < n; i++) {
        d[i] = (double)a[i] * 0.5;
    }
}

LOOP l_dtoi(int n)
{
    const double *R a = g_da;
    int32_t *R d = g_d.w;

    for (int i = 0; i < n; i++) {
        d[i] = (int32_t)(a[i] * 1000.);
    }
}

#define VLOOPS_TABLE                                                           \
    {"addl", l_addl}, {"scalel", l_scalel}, {"suml", l_suml},                  \
    {"dotl", l_dotl}, {"q31", l_q31}, {"maxl", l_maxl}, {"clampl", l_clampl},  \
    {"countl", l_countl}, {"addd", l_addd}, {"axpyd", l_axpyd},                \
    {"fmad", l_fmad}, {"divd", l_divd}, {"sumd", l_sumd}, {"dotd", l_dotd},    \
    {"maxd", l_maxd}, {"ftod", l_ftod}, {"itod", l_itod}, {"dtoi", l_dtoi},

static void inputs64(void)
{
    for (size_t i = 0; i < N + 16u; i++) {
        g_da[i] = ((double)(int32_t)rnd() + (double)(rnd() >> 8) * 0x1p-24) * 0x1p-29;
        g_db[i] = ((double)(int32_t)rnd() + (double)(rnd() >> 8) * 0x1p-24) * 0x1p-29;
        g_di[i] = (double)((int32_t)(rnd() >> 16) - (1 << 15));
    }
}
