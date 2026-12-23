/* SPDX-License-Identifier: Apache-2.0 */
/*
 * core_portme.c - CoreMark port for an rv32cortex-m guest.
 *
 * Replaces CoreMark's barebones template, whose barebones_clock() is a
 * deliberate #error. Timing comes from the emulated CLINT's mtime, which
 * on the STM32 platform is driven from the ARM DWT cycle counter at 1 MHz,
 * and output goes to the virtual console UART.
 *
 * Built with HAS_FLOAT=0 so nothing here needs soft-float support: guest
 * images link -nostdlib, so pulling in the
 * floating-point helpers would mean linking libgcc for the sake of
 * printing one number. CoreMark reports ticks instead, and the iteration
 * count and tick rate are enough to compute the score.
 *
 * NOTE ON SCORES: a run this short is not a reportable CoreMark score.
 * EEMBC requires at least 10 seconds of execution and a specific
 * disclosure format. What is measured here is the emulator, not the
 * silicon, and the number is only meaningful next to the same workload run
 * natively.
 */

#include "coremark.h"

/* Freestanding, so every compiler here has it -- CC-RH has no
 * __builtin_va_*. */
#include <stdarg.h>

#if VALIDATION_RUN
volatile ee_s32 seed1_volatile = 0x3415;
volatile ee_s32 seed2_volatile = 0x3415;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PERFORMANCE_RUN
volatile ee_s32 seed1_volatile = 0x0;
volatile ee_s32 seed2_volatile = 0x0;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PROFILE_RUN
volatile ee_s32 seed1_volatile = 0x8;
volatile ee_s32 seed2_volatile = 0x8;
volatile ee_s32 seed3_volatile = 0x8;
#endif
volatile ee_s32 seed4_volatile = ITERATIONS;
volatile ee_s32 seed5_volatile = 0;

ee_u32 default_num_contexts = 1;

/* ------------------------------------------------------------------ */
/* Platform                                                            */
/* ------------------------------------------------------------------ */

#if defined(__m68k__)
#define UART_THR   (*(volatile unsigned char *)0xFFFF8000u) /* a 24-bit bus */
#else
#define UART_THR   (*(volatile unsigned char *)0x10000000u)
#endif

static CORETIMETYPE start_time_val, stop_time_val;

#if defined(__arm__)
/* An ARMv7-M guest has no CLINT; see the header for what it has. */
#include "systick_clock.h"

#define GETMYTIME(_t)        (*_t = systick_clock_now())
static void clock_start(void)
{
    systick_clock_start();
}
#elif defined(__powerpc__)
/* An e200z7 guest reads the time base; see the header. */
#include "ppc_clock.h"

#define GETMYTIME(_t)        (*_t = ppc_clock_now())
static void clock_start(void)
{
}
#elif defined(__m68k__)
/* A 68000 guest's clock is its MC68901's timer A; see the header. */
#include "mfp_clock.h"

#define GETMYTIME(_t)        (*_t = mfp_clock_now())
static void clock_start(void)
{
    mfp_clock_start();
}
#elif defined(__CCRH__)
/*
 * G4MH, by CC-RH (scripts/g4mh-build-coremark.sh): the LTSC, which counts
 * 80 MHz (include/g4mh/g4mh_ltsc.h) -- so a count over 80 is the
 * microsecond EE_TICKS_PER_SEC wants. Reading CNTL captures all 64 bits;
 * the low 32 alone wrap at 53.7 s, longer than a run here.
 */
#define LTSC_REG(off) (*(volatile ee_u32 *)(0xFFC78100u + (off)))
#define GETMYTIME(_t)        (*_t = LTSC_REG(0x40u) / 80u)
static void clock_start(void)
{
    if ((LTSC_REG(0x18u) & 1u) == 0u) { /* CSTR.CST: not yet running */
        LTSC_REG(0x10u) = 1u;           /* TCS.TS */
    }
}
#elif defined(COREMARK_LINUX)
/*
 * An RV32 Linux process (scripts/run-linux.sh, LINUX_BENCH=coremark),
 * chosen by COREMARK_LINUX rather than __linux__: the compiler that
 * builds a Linux binary also builds bare-metal guests, and defines
 * __linux__ for both.
 * no libc -- the cross toolchain has none for rv32 -- so the syscalls are
 * written out as boot/initramfs/init.c does them. The clock is
 * clock_gettime64 on CLOCK_MONOTONIC, in microseconds, the
 * EE_TICKS_PER_SEC this port has everywhere; kept in 32 bits, whose wrap
 * a difference survives, so no 64-bit division is needed and none of
 * libgcc either.
 */
static long linux_sys(long n, long a, long b, long c)
{
    register long a7 __asm__("a7") = n;
    register long a0 __asm__("a0") = a;
    register long a1 __asm__("a1") = b;
    register long a2 __asm__("a2") = c;

    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2) : "memory");
    return a0;
}

struct linux_timespec64 {
    long long tv_sec;
    long long tv_nsec;
};

static ee_u32 linux_now_us(void)
{
    struct linux_timespec64 t;

    (void)linux_sys(403, 1 /* CLOCK_MONOTONIC */, (long)&t, 0);
    return (ee_u32)t.tv_sec * 1000000u + (ee_u32)t.tv_nsec / 1000u;
}

#define GETMYTIME(_t)        (*_t = linux_now_us())
static void clock_start(void)
{
}
#else
#define CLINT_MTIME_LO (*(volatile ee_u32 *)0x0200BFF8u)
#define GETMYTIME(_t)        (*_t = CLINT_MTIME_LO)
static void clock_start(void)
{
}
#endif
#define MYTIMEDIFF(fin, ini) ((fin) - (ini))

void start_time(void)
{
    GETMYTIME(&start_time_val);
}

void stop_time(void)
{
    GETMYTIME(&stop_time_val);
}

CORE_TICKS get_time(void)
{
    return (CORE_TICKS)MYTIMEDIFF(stop_time_val, start_time_val);
}

secs_ret time_in_secs(CORE_TICKS ticks)
{
    /* HAS_FLOAT=0, so secs_ret is integral and this is whole seconds. */
    return (secs_ret)(ticks / EE_TICKS_PER_SEC);
}

void portable_init(core_portable *p, int *argc, char *argv[])
{
    (void)argc;
    (void)argv;
    clock_start();
    p->portable_id = 1;
}

void portable_fini(core_portable *p)
{
    p->portable_id = 0;
}

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

#if defined(COREMARK_LINUX)
/*
 * Out through write(2) a line at a time, and the process's own start:
 * gp, then main, then exit_group with what main returned. gp has to be
 * set before any C runs, or the linker's gp-relative globals land near
 * address 0 -- the init next door died of exactly that.
 */
static char g_line[128];
static unsigned g_line_n;

static void linux_flush(void)
{
    if (g_line_n != 0u) {
        (void)linux_sys(64, 1, (long)g_line, (long)g_line_n);
        g_line_n = 0u;
    }
}

void uart_send_char(char c)
{
    g_line[g_line_n++] = c;
    if (c == '\n' || g_line_n == sizeof(g_line)) {
        linux_flush();
    }
}

void linux_exit(int code);

void linux_exit(int code)
{
    linux_flush();
    (void)linux_sys(94, code, 0, 0);
    for (;;) {
    }
}

__attribute__((naked)) void _start(void);

__attribute__((naked)) void _start(void)
{
    __asm__ volatile(".option push\n"
                     ".option norelax\n"
                     "la gp, __global_pointer$\n"
                     ".option pop\n"
                     "lw a0, 0(sp)\n"
                     "addi a1, sp, 4\n"
                     "call main\n"
                     "call linux_exit\n");
}
#else
void uart_send_char(char c)
{
    UART_THR = (unsigned char)c;
}
#endif

/*
 * CoreMark ships an ee_printf, but its barebones copy *defines*
 * uart_send_char with a deliberate #error in the body, so the file cannot
 * be compiled without editing upstream source. Supplying a small printf
 * here keeps the checkout pristine -- which matters, because CoreMark's
 * licence governs how results are reported -- and drops 15 KB of code that
 * only ever prints a handful of integers and strings.
 *
 * Supports the conversions CoreMark actually uses: %d %i %u %x %X %s %c %%,
 * with optional field width, zero padding and an ignored 'l' modifier.
 */
static void emit_str(const char *s)
{
    while (*s != '\0') {
        uart_send_char(*s++);
    }
}

static void emit_num(ee_u32 v, unsigned base, int is_signed,
                     int width, int zero_pad, int upper)
{
    char tmp[12];
    int n = 0;
    int neg = 0;

    if (is_signed && (ee_s32)v < 0) {
        neg = 1;
        v = (ee_u32)(-(ee_s32)v);
    }
    do {
        const unsigned d = v % base;
        tmp[n++] = (char)(d < 10u ? ('0' + d) : ((upper ? 'A' : 'a') + d - 10u));
        v /= base;
    } while (v != 0u);

    if (neg) {
        tmp[n++] = '-';
    }
    for (int pad = width - n; pad > 0; pad--) {
        uart_send_char(zero_pad ? '0' : ' ');
    }
    while (n != 0) {
        uart_send_char(tmp[--n]);
    }
}

int ee_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);

    for (const char *p = fmt; *p != '\0'; p++) {
        if (*p != '%') {
            uart_send_char(*p);
            continue;
        }
        p++;

        int zero_pad = 0;
        if (*p == '0') {
            zero_pad = 1;
            p++;
        }
        int width = 0;
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p++ - '0');
        }
        while (*p == 'l' || *p == 'h') {
            p++;               /* RV32: long and int are the same width */
        }

        switch (*p) {
        case 'd':
        case 'i':
            emit_num((ee_u32)va_arg(ap, int), 10u, 1, width, zero_pad, 0);
            break;
        case 'u':
            emit_num(va_arg(ap, ee_u32), 10u, 0, width, zero_pad, 0);
            break;
        case 'x':
            emit_num(va_arg(ap, ee_u32), 16u, 0, width, zero_pad, 0);
            break;
        case 'X':
            emit_num(va_arg(ap, ee_u32), 16u, 0, width, zero_pad, 1);
            break;
        case 'p':
            emit_str("0x");
            emit_num((ee_u32)(ee_ptr_int)va_arg(ap, void *), 16u, 0,
                     8, 1, 0);
            break;
        case 's':
            emit_str(va_arg(ap, const char *));
            break;
        case 'c':
            uart_send_char((char)va_arg(ap, int));
            break;
        case '%':
            uart_send_char('%');
            break;
        default:
            uart_send_char('%');
            uart_send_char(*p);
            break;
        }
    }

    va_end(ap);
    return 0;
}
