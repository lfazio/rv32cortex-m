/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rt.c - the rest of what GCC calls: 64-bit shifts, multiply and divide,
 * and the memory functions. rt.S says why not libgcc's.
 */

#include <stddef.h>
#include <stdint.h>

/* A guest may bring its own. */
#define WEAK __attribute__((weak))

typedef union {
    uint64_t v;
    struct {
        uint32_t hi, lo;
    } w;
} u64_t;

uint64_t __ashldi3(uint64_t v, int n);
uint64_t __lshrdi3(uint64_t v, int n);
int64_t __ashrdi3(int64_t v, int n);
uint64_t __muldi3(uint64_t a, uint64_t b);
uint64_t __udivdi3(uint64_t n, uint64_t d);
uint64_t __umoddi3(uint64_t n, uint64_t d);
int64_t __divdi3(int64_t n, int64_t d);
int64_t __moddi3(int64_t n, int64_t d);
void *memcpy(void *d, const void *s, size_t n) WEAK;
void *memset(void *d, int c, size_t n) WEAK;
int memcmp(const void *a, const void *b, size_t n) WEAK;

uint64_t __ashldi3(uint64_t v, int n)
{
    u64_t x = {.v = v};

    if (n >= 32) {
        x.w.hi = x.w.lo << (n - 32);
        x.w.lo = 0u;
    } else if (n != 0) {
        x.w.hi = (x.w.hi << n) | (x.w.lo >> (32 - n));
        x.w.lo <<= n;
    }
    return x.v;
}

uint64_t __lshrdi3(uint64_t v, int n)
{
    u64_t x = {.v = v};

    if (n >= 32) {
        x.w.lo = x.w.hi >> (n - 32);
        x.w.hi = 0u;
    } else if (n != 0) {
        x.w.lo = (x.w.lo >> n) | (x.w.hi << (32 - n));
        x.w.hi >>= n;
    }
    return x.v;
}

int64_t __ashrdi3(int64_t v, int n)
{
    u64_t x = {.v = (uint64_t)v};
    const int32_t hi = (int32_t)x.w.hi;

    if (n >= 32) {
        x.w.lo = (uint32_t)(hi >> (n - 32));
        x.w.hi = (uint32_t)(hi >> 31);
    } else if (n != 0) {
        x.w.lo = (x.w.lo >> n) | (x.w.hi << (32 - n));
        x.w.hi = (uint32_t)(hi >> n);
    }
    return (int64_t)x.v;
}

/* 32 by 32 to 64, from four 16-bit products. */
static uint64_t mul32(uint32_t a, uint32_t b)
{
    const uint32_t ll = (uint32_t)(uint16_t)a * (uint16_t)b;
    const uint32_t lh = (uint32_t)(uint16_t)a * (uint16_t)(b >> 16);
    const uint32_t hl = (uint32_t)(uint16_t)(a >> 16) * (uint16_t)b;
    const uint32_t hh = (uint32_t)(uint16_t)(a >> 16) * (uint16_t)(b >> 16);
    const uint32_t mid = lh + (ll >> 16);
    const uint32_t mid2 = hl + (uint16_t)mid;
    u64_t r;

    r.w.hi = hh + (mid >> 16) + (mid2 >> 16);
    r.w.lo = (mid2 << 16) | (uint16_t)ll;
    return r.v;
}

uint64_t __muldi3(uint64_t a, uint64_t b)
{
    const u64_t x = {.v = a}, y = {.v = b};
    u64_t r = {.v = mul32(x.w.lo, y.w.lo)};

    r.w.hi += x.w.hi * y.w.lo + x.w.lo * y.w.hi;
    return r.v;
}

static uint64_t udivmod64(uint64_t n, uint64_t d, uint64_t *rem)
{
    uint64_t q = 0u, r = 0u;

    for (int i = 0; i < 64; i++) {
        const uint32_t over = (uint32_t)(r >> 63);

        r = (r << 1) | (n >> 63);
        n <<= 1;
        q <<= 1;
        if (over != 0u || r >= d) {
            r -= d;
            q |= 1u;
        }
    }
    *rem = r;
    return q;
}

uint64_t __udivdi3(uint64_t n, uint64_t d)
{
    uint64_t r;

    return udivmod64(n, d, &r);
}

uint64_t __umoddi3(uint64_t n, uint64_t d)
{
    uint64_t r;

    (void)udivmod64(n, d, &r);
    return r;
}

static uint64_t mag(int64_t v)
{
    return (v < 0) ? 0u - (uint64_t)v : (uint64_t)v;
}

int64_t __divdi3(int64_t n, int64_t d)
{
    uint64_t r;
    const uint64_t q = udivmod64(mag(n), mag(d), &r);

    return (int64_t)(((n < 0) != (d < 0)) ? 0u - q : q);
}

int64_t __moddi3(int64_t n, int64_t d)
{
    uint64_t r;

    (void)udivmod64(mag(n), mag(d), &r);
    return (int64_t)((n < 0) ? 0u - r : r);
}

/* Built -fno-tree-loop-distribute-patterns, or GCC makes each a call to
 * itself. */
void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *p = d;
    const uint8_t *q = s;

    while (n-- != 0u) {
        *p++ = *q++;
    }
    return d;
}

void *memset(void *d, int c, size_t n)
{
    uint8_t *p = d;

    while (n-- != 0u) {
        *p++ = (uint8_t)c;
    }
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a;
    const uint8_t *q = b;

    for (; n != 0u; n--, p++, q++) {
        if (*p != *q) {
            return *p - *q;
        }
    }
    return 0;
}
