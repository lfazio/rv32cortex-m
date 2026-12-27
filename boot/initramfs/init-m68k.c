/* SPDX-License-Identifier: Apache-2.0 */
/*
 * init-m68k.c - the first process of a Linux on a 68040: init.c's counterpart
 * for scripts/run-linux-m68k.sh, and like it a static program with no library.
 *
 * What it asks is what only an operating system asks of a processor, and what
 * no guest of ours without one can: processes that are switched in the middle
 * of a floating-point calculation, a page written by one of two that share
 * it, an instruction whose access was refused and which is finished by the
 * kernel after a handler has made room -- a 68040 leaves its unfinished
 * writes in the frame, and it is the kernel that makes them -- and a sine,
 * which that processor leaves to Motorola's package in the kernel. Then the
 * disk, and the display with its keyboard.
 *
 * It says what it finds on /dev/console and starts the machine again: the ROM
 * sees that (boot/amiga/loadlinux.c), and stops.
 */

/* The convention: d0 is the number, d1-d5 and a0 the arguments, `trap #0`,
 * and d0 the result. The numbers are the kernel's table for the m68k. */
static long sys(long n, long a, long b, long c, long d, long e, long f)
{
    register long d0 __asm__("d0") = n;
    register long d1 __asm__("d1") = a;
    register long d2 __asm__("d2") = b;
    register long d3 __asm__("d3") = c;
    register long d4 __asm__("d4") = d;
    register long d5 __asm__("d5") = e;
    register long a0 __asm__("a0") = f;

    __asm__ volatile("trap #0"
                     : "+d"(d0)
                     : "d"(d1), "d"(d2), "d"(d3), "d"(d4), "d"(d5), "a"(a0)
                     : "memory");
    return d0;
}

#define sys0(n) sys(n, 0, 0, 0, 0, 0, 0)
#define sys1(n, a) sys(n, a, 0, 0, 0, 0, 0)
#define sys2(n, a, b) sys(n, a, b, 0, 0, 0, 0)
#define sys3(n, a, b, c) sys(n, a, b, c, 0, 0, 0)

enum {
    SYS_EXIT = 1, SYS_FORK = 2, SYS_READ = 3, SYS_WRITE = 4, SYS_OPEN = 5,
    SYS_CLOSE = 6, SYS_LSEEK = 19, SYS_MOUNT = 21, SYS_SYNC = 36,
    SYS_IOCTL = 54, SYS_REBOOT = 88, SYS_WAIT4 = 114, SYS_MPROTECT = 125,
    SYS_YIELD = 158, SYS_NANOSLEEP = 162, SYS_SIGACTION = 174, SYS_MMAP2 = 192,
    SYS_CLOCK_GETTIME = 260, SYS_PPOLL = 414
};

/* What GCC calls of itself, for an array that starts as something. */
void *memcpy(void *to, const void *from, unsigned long n)
{
    for (unsigned long i = 0u; i < n; i++) {
        ((unsigned char *)to)[i] = ((const unsigned char *)from)[i];
    }
    return to;
}

void *memset(void *to, int v, unsigned long n)
{
    for (unsigned long i = 0u; i < n; i++) {
        ((unsigned char *)to)[i] = (unsigned char)v;
    }
    return to;
}

/* ------------------------------------------------------------------ */
/* What is said                                                        */
/* ------------------------------------------------------------------ */

static void put_to(long fd, const char *s)
{
    long n = 0;

    while (s[n] != '\0') {
        n++;
    }
    (void)sys3(SYS_WRITE, fd, (long)s, n);
}

static void put(const char *s)
{
    put_to(1, s);
}

static void put_number(unsigned long v)
{
    char d[11];
    int i = 10;

    d[10] = '\0';
    do {
        d[--i] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    put(&d[i]);
}

static void put_hex(unsigned long v)
{
    char d[11] = "0x";

    for (int i = 0; i < 8; i++) {
        d[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15u];
    }
    d[10] = '\0';
    put(d);
}

static unsigned long g_checks, g_fails;

static void expect(const char *what, unsigned long got, unsigned long want)
{
    g_checks++;
    if (got == want) {
        return;
    }
    g_fails++;
    put("M68K-LINUX: FAIL ");
    put(what);
    put(": ");
    put_hex(got);
    put(", not ");
    put_hex(want);
    put("\n");
}

static void begin(const char *what)
{
    put("M68K-LINUX: ");
    put(what);
    put("\n");
}

/* The lines of a file that begin with `with`, or all of it. */
static void show(const char *path)
{
    static char buf[1024];
    const long fd = sys3(SYS_OPEN, (long)path, 0, 0);
    long n;

    expect(path, fd >= 0, 1u);
    if (fd >= 0) {
        while ((n = sys3(SYS_READ, fd, (long)buf, sizeof(buf))) > 0) {
            (void)sys3(SYS_WRITE, 1, (long)buf, n);
        }
        (void)sys1(SYS_CLOSE, fd);
    }
}

/* ------------------------------------------------------------------ */
/* Processes, and their memory                                         */
/* ------------------------------------------------------------------ */

static long map(unsigned long bytes, long prot, long flags, long fd)
{
    return sys(SYS_MMAP2, 0, (long)bytes, prot, flags, fd, 0);
}

#define ANONYMOUS 0x22 /* private, and of no file */
#define PAGE 4096u

/* Eight at once, each the sum of its own series, and each switched out again
 * and again with the FPU in the middle of it: by a yield, whose return the
 * registers are kept over, and by the clock. */
static void test_float(void)
{
    enum { MANY = 8 };
    long pid[MANY];

    begin("eight processes with the FPU");
    for (int i = 0; i < MANY; i++) {
        pid[i] = sys0(SYS_FORK);
        if (pid[i] == 0) {
            /* k + the sum of 2^-n: exact at every step, so that whatever comes
             * of another's registers is not */
            double sum = (double)(i + 1), term = 1.0;

            for (int turn = 0; turn < 40; turn++) {
                sum = (double)(i + 1);
                term = 1.0;
                for (int n = 0; n < 40; n++) {
                    term *= 0.5;
                    sum += term;
                    if ((n & 7) == i) {
                        (void)sys0(SYS_YIELD);
                    }
                }
                if (sum != (double)(i + 2) - term) {
                    (void)sys1(SYS_EXIT, 1);
                }
            }
            for (volatile int spin = 0; spin < 300000; spin++) {
                sum += 1.0;
            }
            (void)sys1(SYS_EXIT, (sum == (double)(i + 300002) - term) ? 40 + i : 2);
        }
    }
    for (int i = 0; i < MANY; i++) {
        int status = -1;

        expect("a child", pid[i] > 0, 1u);
        expect("which was waited for",
               (unsigned long)sys(SYS_WAIT4, pid[i], (long)&status, 0, 0, 0, 0),
               (unsigned long)pid[i]);
        expect("its status", (unsigned long)status, (unsigned long)(40 + i) << 8);
    }
}

/* Two megabytes that parent and child share until one of them writes. */
static void test_copy(void)
{
    enum { PAGES = 512 };
    unsigned long *const m =
        (unsigned long *)map(PAGES * PAGE, 3, ANONYMOUS, -1);
    unsigned long wrong = 0u;
    int status = -1;
    long pid;

    begin("a copy of what is written");
    expect("mmap", (unsigned long)m & (PAGE - 1u), 0u);
    for (unsigned long p = 0; p < PAGES; p++) {
        wrong += m[p * PAGE / 4u] != 0u;
        m[p * PAGE / 4u + 1u] = p;
    }
    expect("new pages with something in them", wrong, 0u);
    pid = sys0(SYS_FORK);
    if (pid == 0) {
        for (unsigned long p = 0; p < PAGES; p++) {
            m[p * PAGE / 4u + 1u] += 1000000u; /* read, then written */
            wrong += m[p * PAGE / 4u + 1u] != p + 1000000u;
        }
        (void)sys1(SYS_EXIT, (wrong == 0u) ? 7 : 1);
    }
    (void)sys(SYS_WAIT4, pid, (long)&status, 0, 0, 0, 0);
    expect("the child's pages", (unsigned long)status, 7u << 8);
    for (unsigned long p = 0; p < PAGES; p++) {
        wrong += m[p * PAGE / 4u + 1u] != p;
    }
    expect("pages of the parent's that the child wrote", wrong, 0u);
}

/* ------------------------------------------------------------------ */
/* An access that is refused, and made after all                       */
/* ------------------------------------------------------------------ */

static volatile unsigned long g_faults, g_at;
static unsigned char *g_kept; /* two pages, one of them out of reach */

/* siginfo's si_addr is its fourth long. */
static void on_segv(int sig, const unsigned long *info, void *uc)
{
    (void)sig;
    (void)uc;
    g_faults++;
    g_at = info[3];
    if (g_faults > 100u ||
        sys3(SYS_MPROTECT, (long)(g_kept + PAGE), PAGE, 3) != 0) {
        (void)sys1(SYS_EXIT, 3);
    }
}

static void refuse(void)
{
    (void)sys3(SYS_MPROTECT, (long)(g_kept + PAGE), PAGE, 0);
}

static void test_refused(void)
{
    /* struct sigaction of the system call: the handler, SA_SIGINFO, no
     * restorer, and 64 signals to keep out */
    unsigned long act[5] = {(unsigned long)on_segv, 4u, 0u, 0u, 0u};
    unsigned char *second;
    unsigned long got[8], v;

    begin("accesses refused, and made after all");
    g_kept = (unsigned char *)map(2u * PAGE, 3, ANONYMOUS, -1);
    second = g_kept + PAGE;
    expect("sigaction",
           (unsigned long)sys(SYS_SIGACTION, 11, (long)act, 0, 8, 0, 0), 0u);

    /* a read */
    *(unsigned long *)(second + 8) = 0x12345678u;
    refuse();
    v = *(volatile unsigned long *)(second + 8);
    expect("read", v, 0x12345678u);
    expect("faults", g_faults, 1u);
    expect("where", g_at, (unsigned long)second + 8u);

    /* a write with the address counted up, once */
    refuse();
    {
        unsigned long *p = (unsigned long *)(second + 16);

        __asm__ volatile("move.l %1, (%0)+" : "+a"(p) : "d"(0xCAFEBABEul) : "memory");
        expect("the pointer", (unsigned long)p, (unsigned long)second + 20u);
    }
    expect("written", *(unsigned long *)(second + 16), 0xCAFEBABEu);
    expect("faults", g_faults, 2u);
    expect("where", g_at, (unsigned long)second + 16u);

    /* read, changed and written back, once */
    refuse();
    __asm__ volatile("addq.l #1, %0" : "+m"(*(unsigned long *)(second + 16)) : : "cc");
    expect("changed", *(unsigned long *)(second + 16), 0xCAFEBABFu);
    expect("faults", g_faults, 3u);

    /* a long word with half of it on either page */
    refuse();
    __asm__ volatile("move.l %1, %0" : "=m"(*(unsigned long *)(second - 2)) : "d"(0x11223344ul));
    expect("across, below", *(unsigned short *)(second - 2), 0x1122u);
    expect("across, above", *(unsigned short *)second, 0x3344u);
    expect("faults", g_faults, 4u);

    /* sixteen registers over the same place, then back */
    for (unsigned long i = 0; i < 8u; i++) {
        got[i] = 0u;
    }
    refuse();
    __asm__ volatile("move.l #0x01010101, %%d0\n\tmove.l #0x02020202, %%d1\n\t"
                     "move.l #0x03030303, %%d2\n\tmove.l #0x04040404, %%d3\n\t"
                     "move.l #0x05050505, %%d4\n\tmove.l #0x06060606, %%d5\n\t"
                     "movem.l %%d0-%%d5, %0"
                     : "=m"(*(unsigned long(*)[6])(second - 12))
                     :
                     : "d0", "d1", "d2", "d3", "d4", "d5");
    expect("faults", g_faults, 5u);
    refuse();
    __asm__ volatile("movem.l %1, %%d0-%%d5\n\tmovem.l %%d0-%%d5, %0"
                     : "=m"(*(unsigned long(*)[6])got)
                     : "m"(*(unsigned long(*)[6])(second - 12))
                     : "d0", "d1", "d2", "d3", "d4", "d5");
    expect("faults", g_faults, 6u);
    for (unsigned long i = 0; i < 6u; i++) {
        expect("a register", got[i], (i + 1u) * 0x01010101u);
    }

    /* and a double from the FPU */
    refuse();
    {
        const double d = -1234.5;

        __asm__ volatile("fmove.d %1, %0" : "=m"(*(double *)(second + 24)) : "f"(d));
        expect("a double", *(double *)(second + 24) == d, 1u);
    }
    expect("faults", g_faults, 7u);
}

/* ------------------------------------------------------------------ */
/* What a 68040 has no hardware for                                    */
/* ------------------------------------------------------------------ */

static unsigned long high_of(double d)
{
    const union {
        double d;
        unsigned long l[2];
    } u = {d};

    return u.l[0];
}

static void test_package(void)
{
    double x = 0.5, y;

    begin("sines, by the kernel");
    /* the first 32 bits of each, from tables of the functions */
    __asm__ volatile("fsin.x %1, %0" : "=f"(y) : "f"(x));
    expect("sin 0.5", high_of(y), 0x3FDEAEE8u); /* 0.479425538604203 */
    __asm__ volatile("fetox.x %1, %0" : "=f"(y) : "f"(x));
    expect("e^0.5", high_of(y), 0x3FFA6129u); /* 1.648721270700128 */
    __asm__ volatile("flogn.x %1, %0" : "=f"(y) : "f"(x));
    expect("ln 0.5", high_of(y), 0xBFE62E42u); /* -0.693147180559945 */
    /* this one is the processor's own, between two that are not */
    __asm__ volatile("fsqrt.x %1, %0" : "=f"(y) : "f"(x));
    expect("sqrt 0.5", high_of(y), 0x3FE6A09Eu); /* 0.707106781186547 */
    __asm__ volatile("fatan.x %1, %0" : "=f"(y) : "f"(x));
    expect("atan 0.5", high_of(y), 0x3FDDAC67u); /* 0.463647609000806 */
}

/* ------------------------------------------------------------------ */
/* The clock, the disk                                                 */
/* ------------------------------------------------------------------ */

static unsigned long now_ms(void)
{
    long t[2] = {0, 0};

    (void)sys2(SYS_CLOCK_GETTIME, 1, (long)t);
    return (unsigned long)t[0] * 1000u + (unsigned long)t[1] / 1000000u;
}

static void test_clock(void)
{
    long half[2] = {0, 500000000};
    unsigned long t = now_ms();

    begin("half a second");
    expect("nanosleep", (unsigned long)sys2(SYS_NANOSLEEP, (long)half, 0), 0u);
    t = now_ms() - t;
    expect("no less", t >= 500u, 1u);
    expect("nor much more", t < 600u, 1u);
}

/* The partition the kernel came from, by the kernel's own driver. */
static void test_disk(void)
{
    static unsigned long block[128];
    const long fd = sys3(SYS_OPEN, (long)"/dev/sda1", 0, 0);

    begin("the hard disk");
    expect("/dev/sda1", fd >= 0, 1u);
    if (fd >= 0) {
        expect("a block", (unsigned long)sys3(SYS_READ, fd, (long)block, 512), 512u);
        expect("its mark", block[0], 0x4C4E5836u); /* LNX6 */
        expect("a second", (unsigned long)sys3(SYS_READ, fd, (long)block, 512), 512u);
        expect("an ELF", block[0], 0x7F454C46u);
        (void)sys1(SYS_CLOSE, fd);
    }
}

/* ------------------------------------------------------------------ */
/* The display                                                         */
/* ------------------------------------------------------------------ */

#define TYPE_WAIT_S 15

struct fix_info { /* struct fb_fix_screeninfo, whose longs are at even places */
    char name[16];
    unsigned long start, bytes, type, type_aux, visual;
    unsigned short pan[3];
    unsigned long row, regs, regs_bytes, accel;
    unsigned short capabilities, reserved[2];
};
_Static_assert(__builtin_offsetof(struct fix_info, row) == 42, "the kernel's");

/* A bit of a pixel's colour in each plane, the planes `next` bytes apart. */
static void bar(unsigned char *fb, unsigned long row, unsigned long next,
                unsigned planes, unsigned from, unsigned to, unsigned colour)
{
    for (unsigned y = 0; y < 32u; y++) {
        for (unsigned p = 0; p < planes; p++) {
            unsigned char *const line = fb + y * row + p * next;

            for (unsigned x = from / 8u; x < to / 8u; x++) {
                line[x] = (colour >> p & 1u) ? 0xFFu : 0u;
            }
        }
    }
}

static void test_display(void)
{
    static unsigned long var[40]; /* struct fb_var_screeninfo */
    static struct fix_info fix;
    static char line[64];
    const long fb = sys3(SYS_OPEN, (long)"/dev/fb0", 2, 0);
    long tty;

    if (fb < 0) {
        return;
    }
    expect("vscreeninfo", (unsigned long)sys3(SYS_IOCTL, fb, 0x4600, (long)var), 0u);
    expect("fscreeninfo", (unsigned long)sys3(SYS_IOCTL, fb, 0x4602, (long)&fix), 0u);
    begin("the display");
    put_number(var[0]);
    put(" by ");
    put_number(var[1]);
    put(", ");
    put_number(var[6]);
    put(" planes\n");

    tty = sys3(SYS_OPEN, (long)"/dev/tty1", 2, 0);
    expect("tty1", tty >= 0, 1u);
    if (tty >= 0) {
        struct {
            int fd;
            short events, revents;
        } p = {(int)tty, 1, 0};
        long long until[2] = {TYPE_WAIT_S, 0};
        long n;

        put_to(tty, "\nType a line here, or wait: ");
        if (sys(SYS_PPOLL, (long)&p, 1, (long)until, 0, 0, 0) > 0) {
            n = sys3(SYS_READ, tty, (long)line, (long)sizeof(line) - 1);
            line[(n > 0) ? n : 0] = '\0';
            put("M68K-LINUX: typed ");
            put(line);
        } else {
            put("M68K-LINUX: nothing typed\n");
        }
        /* KDSETMODE, KD_GRAPHICS: the terminal draws no more */
        expect("kd-graphics", (unsigned long)sys3(SYS_IOCTL, tty, 0x4B3A, 1), 0u);
    }
    {
        /* FB_TYPE_PLANES: each whole, as high as the memory is; the other,
         * FB_TYPE_INTERLEAVED_PLANES: a row of each in turn */
        const unsigned long next =
            (fix.type == 1u) ? fix.row * var[3] : fix.type_aux;
        const long m = map((fix.bytes + PAGE - 1u) & ~(PAGE - 1u), 3, 1, fb);
        const unsigned planes = (unsigned)var[6];

        expect("fb-mmap", (unsigned long)m & (PAGE - 1u), 0u);
        expect("planes", fix.type == 1u || fix.type == 2u, 1u);
        expect("which are all there", planes * next <= fix.bytes || fix.type == 2u, 1u);
        if (((unsigned long)m & (PAGE - 1u)) == 0u) {
            unsigned char *const at =
                (unsigned char *)m + (var[5] + var[1] - 32u) * fix.row;

            for (unsigned c = 0; c < 8u; c++) {
                bar(at, fix.row, next, planes, var[0] - 256u + 32u * c,
                    var[0] - 224u + 32u * c, c);
            }
            { /* some pictures of it */
                long tenth[2] = {0, 100000000};

                (void)sys2(SYS_NANOSLEEP, (long)tenth, 0);
            }
        }
    }
}

/* ------------------------------------------------------------------ */

void _start(void) __attribute__((noreturn));
void _start(void)
{
    put("\nM68K-LINUX: userspace is running\n");
    (void)sys(SYS_MOUNT, (long)"proc", (long)"/proc", (long)"proc", 0, 0, 0);
    show("/proc/cpuinfo");
    show("/proc/hardware");
    test_float();
    test_copy();
    test_refused();
    test_package();
    test_clock();
    test_disk();
    test_display();

    put("M68K-LINUX: ");
    put_number(g_checks);
    put(" checks, ");
    put_number(g_fails);
    put((g_fails == 0u) ? " failures -- PASS\n" : " failures -- FAIL\n");
    (void)sys0(SYS_SYNC);
    /* the last of it is on its way still, and the chip that sends it is reset:
     * TCSBRK with something but nought waits for it */
    (void)sys3(SYS_IOCTL, 1, 0x5409, 1);
    (void)sys(SYS_REBOOT, (long)0xFEE1DEADul, 672274793, 0x01234567, 0, 0, 0);
    for (;;) {
        (void)sys1(SYS_EXIT, 1);
    }
}
