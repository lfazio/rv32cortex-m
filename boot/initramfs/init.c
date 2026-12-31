/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The smallest userspace that proves Linux reached it.
 *
 * There is no rv32 libc in the cross toolchain this repo uses -- the
 * riscv64-linux-gnu compiler can *generate* rv32 code but ships no rv32
 * runtime to link against -- so this is -nostdlib with the syscalls
 * written out. That is a feature for a first boot rather than a
 * limitation: a static binary with no interpreter and no relocations
 * removes every failure mode between "the kernel mounted the initramfs"
 * and "userspace ran", so if this prints, the kernel got the whole way.
 *
 * The RISC-V Linux syscall convention: a7 is the number, a0-a5 the
 * arguments, `ecall` the trap, a0 the result. rv32 uses the generic
 * numbering, so write is 64, exit_group 94 and reboot 142 -- and clone
 * 220, execve 221, waitid 95 and faccessat 48 for the benchmarks, ioctl
 * 29, read 63 and ppoll_time64 414 for the display, and what the
 * processors' part names beside each.
 */

static long sys(long n, long a, long b, long c)
{
    register long a7 __asm__("a7") = n;
    register long a0 __asm__("a0") = a;
    register long a1 __asm__("a1") = b;
    register long a2 __asm__("a2") = c;

    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2) : "memory");
    return a0;
}

/* The five-argument form, for mount and openat. */
static long sys5(long n, long a, long b, long c, long d, long e)
{
    register long a7 __asm__("a7") = n;
    register long a0 __asm__("a0") = a;
    register long a1 __asm__("a1") = b;
    register long a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d;
    register long a4 __asm__("a4") = e;

    __asm__ volatile("ecall"
                     : "+r"(a0)
                     : "r"(a7), "r"(a1), "r"(a2), "r"(a3), "r"(a4)
                     : "memory");
    return a0;
}

static void put(const char *s)
{
    long n = 0;

    while (s[n] != '\0') {
        n++;
    }
    (void)sys(64, 1, (long)s, n); /* write(1, s, n) */
}

/*
 * Give ourselves a console.
 *
 * The kernel opens /dev/console as fd 0, 1 and 2 for init when it can,
 * and it could not: an initramfs holding one file has no /dev, so the
 * boot said "Warning: unable to open an initial console" and every
 * write(1, ...) below went to a closed descriptor. Userspace *ran* --
 * the exit_group at the end reached the kernel and panicked it with the
 * right exit code -- and produced not one visible byte, which is the
 * shape of failure this tree keeps recording: a run that cannot report
 * itself reads exactly like a run that did not happen.
 *
 * devtmpfs, because the kernel has already populated it with the console
 * node by the time init runs; mounting it is cheaper than persuading
 * gen_init_cpio to carry a device node.
 */
static void console_init(void)
{
    /* mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) */
    (void)sys5(40, (long)"devtmpfs", (long)"/dev", (long)"devtmpfs", 0, 0);

    /* openat(AT_FDCWD, "/dev/console", O_RDWR) */
    const long fd = sys5(56, -100, (long)"/dev/console", 2, 0, 0);

    if (fd >= 0) {
        (void)sys5(24, fd, 0, 0, 0, 0); /* dup3(fd, 0, 0) */
        (void)sys5(24, fd, 1, 0, 0, 0);
        (void)sys5(24, fd, 2, 0, 0, 0);
    }
}

/* ------------------------------------------------------------------ */
/* What the device tree promises, asked from user mode                 */
/* ------------------------------------------------------------------ */

/*
 * boot/rv32-emu.dts names a dozen extensions, and a kernel that boots
 * with them named has shown only that it did not die of them. These are
 * the ones a user program can reach, executed here: under a real kernel,
 * in U-mode, behind its page tables and its interrupt handling -- none
 * of which the bare-metal self-test has.
 *
 * Each is assembled with `.option arch`, because this file is built
 * -march=rv32ima and has to keep running on a kernel told less.
 *
 * A failure here is rarely a wrong value. It is a signal: an instruction
 * the emulator refuses kills init, and the kernel's panic names the
 * signal in `exitcode` -- 4 for SIGILL, 0xb for SIGSEGV.
 */
#define WITH_EXT(ext, body)                                                    \
    ".option push\n.option arch, +" ext "\n" body "\n.option pop\n"

static int g_ext_checks;
static int g_ext_fails;

static void put_hex(unsigned long v)
{
    char b[11];

    b[0] = '0';
    b[1] = 'x';
    for (int i = 0; i < 8; i++) {
        const unsigned d = (unsigned)(v >> (28 - 4 * i)) & 0xFu;

        b[2 + i] = (char)((d < 10u) ? ('0' + d) : ('a' + d - 10u));
    }
    b[10] = '\0';
    put(b);
}

static void expect(const char *name, unsigned long got, unsigned long want)
{
    g_ext_checks++;
    if (got != want) {
        g_ext_fails++;
        put("RV32-LINUX-EXT: FAIL ");
        put(name);
        put(" got ");
        put_hex(got);
        put(" want ");
        put_hex(want);
        put("\n");
    }
}

static long sys6(long n, long a, long b, long c, long d, long e, long f)
{
    register long a7 __asm__("a7") = n;
    register long a0 __asm__("a0") = a;
    register long a1 __asm__("a1") = b;
    register long a2 __asm__("a2") = c;
    register long a3 __asm__("a3") = d;
    register long a4 __asm__("a4") = e;
    register long a5 __asm__("a5") = f;

    __asm__ volatile("ecall"
                     : "+r"(a0)
                     : "r"(a7), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5)
                     : "memory");
    return a0;
}

static unsigned char g_block[128] __attribute__((aligned(64)));
static volatile unsigned long g_word;

static void test_extensions(void)
{
    volatile unsigned long one = 1, zero = 0, val = 0x12345678ul;
    unsigned long r;

    /*
     * A line as each group is reached, before it runs: when one of these
     * kills the process there is no later line to say which, and the
     * panic that follows names only the signal.
     */
    put("RV32-LINUX-EXT: zicond\n");
    __asm__ volatile(WITH_EXT("zicond", "czero.eqz %0, %1, %2")
                     : "=&r"(r)
                     : "r"((unsigned long)val), "r"((unsigned long)zero));
    expect("czero.eqz-0", r, 0ul);
    __asm__ volatile(WITH_EXT("zicond", "czero.nez %0, %1, %2")
                     : "=&r"(r)
                     : "r"((unsigned long)val), "r"((unsigned long)zero));
    expect("czero.nez-0", r, 0x12345678ul);
    __asm__ volatile(WITH_EXT("zicond", "czero.eqz %0, %1, %2")
                     : "=&r"(r)
                     : "r"((unsigned long)val), "r"((unsigned long)one));
    expect("czero.eqz-1", r, 0x12345678ul);

    /*
     * The hints, and the one that matters under an operating system: a
     * prefetch of address zero. Nothing is mapped there in any process,
     * so an emulator that "performs" the prefetch takes a page fault the
     * kernel turns into SIGSEGV.
     */
    put("RV32-LINUX-EXT: hints\n");
    __asm__ volatile(WITH_EXT("zihintpause, +zihintntl, +zicbop",
                              "pause\n"
                              "ntl.all\n"
                              "prefetch.r 0(%0)\n"
                              "prefetch.w 32(%0)") ::"r"(0ul));
    expect("hints-survived", 1ul, 1ul);

    /* Zalasr and Zacas, on ordinary process memory. */
    put("RV32-LINUX-EXT: zalasr, zacas\n");
    g_word = 0xCAFEF00Dul;
    __asm__ volatile(WITH_EXT("zalasr", "lw.aq %0, (%1)")
                     : "=&r"(r)
                     : "r"(&g_word)
                     : "memory");
    expect("lw.aq", r, 0xCAFEF00Dul);
    __asm__ volatile(WITH_EXT("zalasr", "sw.rl %0, (%1)") ::"r"(0x0BADF00Dul),
                     "r"(&g_word)
                     : "memory");
    expect("sw.rl", g_word, 0x0BADF00Dul);

    r = 0x0BADF00Dul;
    __asm__ volatile(WITH_EXT("zacas", "amocas.w %0, %2, (%1)")
                     : "+r"(r)
                     : "r"(&g_word), "r"(0x600DCAFEul)
                     : "memory");
    expect("amocas.w-old", r, 0x0BADF00Dul);
    expect("amocas.w-new", g_word, 0x600DCAFEul);

    /*
     * Zawrs. With nothing reserved it returns at once; with a
     * reservation it waits for an interrupt, and under a kernel there is
     * always one coming -- the timer tick -- so it returns then. What
     * would make this hang or die is the firmware having left
     * mstatus.TW set, which makes the wait an illegal instruction below
     * M-mode.
     */
    put("RV32-LINUX-EXT: zawrs\n");
    __asm__ volatile(WITH_EXT("zawrs", "wrs.sto\n"
                                       "wrs.nto\n"
                                       "lr.w t0, (%0)\n"
                                       "wrs.nto") ::"r"(&g_word)
                     : "t0", "memory");
    expect("wrs-returned", 1ul, 1ul);

    /*
     * Zicboz, **from user mode**, which needs two things the bare-metal
     * tests cannot arrange: the firmware granting it to the supervisor
     * in menvcfg, and the supervisor granting it to its processes in
     * senvcfg. Either one missing is SIGILL. The second half of the
     * buffer says the block really is 64 bytes, as the device tree
     * tells the kernel.
     */
    put("RV32-LINUX-EXT: zicboz\n");
    for (unsigned i = 0; i < sizeof(g_block); i++) {
        g_block[i] = 0xFFu;
    }
    __asm__ volatile(WITH_EXT("zicboz", "cbo.zero (%0)") ::"r"(g_block)
                     : "memory");
    {
        unsigned long lo = 0, hi = 0;

        for (unsigned i = 0; i < 64u; i++) {
            lo |= g_block[i];
            hi += (g_block[64u + i] == 0xFFu) ? 1u : 0u;
        }
        expect("cbo.zero-zeroed", lo, 0ul);
        expect("cbo.zero-one-block", hi, 64ul);
    }

    /*
     * A misaligned store across a page boundary, into a page the kernel
     * has not yet given us.
     *
     * Two anonymous pages, of which only the first has been touched. The
     * store's last two bytes fall in the second: the emulator has to
     * fault *naming the second page* so the kernel maps it, and then the
     * retried store has to put two bytes in each. It used to translate
     * the first byte only and write four physically contiguous bytes --
     * no fault, and half the store in whatever frame followed the first
     * page's. Read back through the mapping, those two bytes were simply
     * not there.
     */
    put("RV32-LINUX-EXT: split access\n");
    {
        /* mmap2(NULL, 8192, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) */
        unsigned char *const p =
            (unsigned char *)sys6(222, 0, 8192, 3, 0x22, -1, 0);

        expect("mmap", ((unsigned long)p & 0xFFFul), 0ul);
        if (((unsigned long)p & 0xFFFul) == 0ul && p != (unsigned char *)0) {
            p[0] = 1; /* the first page exists; the second does not yet */
            __asm__ volatile("sw %0, 0(%1)" ::"r"(0xA1B2C3D4ul),
                             "r"(p + 4094)
                             : "memory");
            expect("split-store-b0", p[4094], 0xD4ul);
            expect("split-store-b1", p[4095], 0xC3ul);
            expect("split-store-b2", p[4096], 0xB2ul);
            expect("split-store-b3", p[4097], 0xA1ul);

            __asm__ volatile("lw %0, 0(%1)"
                             : "=&r"(r)
                             : "r"(p + 4095)
                             : "memory");
            expect("split-load", r, 0x00A1B2C3ul);
        }
    }

}

/* What the checks came to. */
static void report(void)
{
    put("RV32-LINUX-EXT: ");
    put_hex((unsigned long)g_ext_checks);
    put(" checks, ");
    put_hex((unsigned long)g_ext_fails);
    put((g_ext_fails == 0) ? " failures -- PASS\n" : " failures -- FAIL\n");
}

/*
 * More than one processor, if the device tree has them (LINUX_CPUS=N): what
 * a kernel does with several that a program can see, a thread held to each.
 *
 *   where it runs     sched_setaffinity, and getcpu's answer
 *   one word for all  added to by AMO and by LR/SC, every turn counted
 *   a token           passed round by futex, each waking the next from its
 *                     sleep on another processor: an IPI a turn
 *   a page replaced   under readers who have its old translation: mmap over
 *                     it, whose return says that none is left anywhere
 *   code replaced     and riscv_flush_icache, which says the same of what
 *                     every processor has fetched
 *   a word each       in processes that share nothing, at one address
 *
 * The page and the code are read inside a sequence: odd while the writer is
 * at it, and only what was read between two equal even numbers has to be
 * what that number says. A file has the two pages, so that the old one is
 * still there to be read by whoever is wrong.
 *
 * With one processor none of this happens and nothing is counted.
 */
#define CPUS_MAX 8u
#define SMP_ADDS 20000u
#define SMP_TURNS 400u
#define SMP_SWAPS 60u

static volatile unsigned g_started;
static volatile unsigned g_sum;
static volatile unsigned g_sum_sc;
static volatile unsigned g_turn;
static volatile unsigned g_seq[2];
static volatile unsigned g_over;
static volatile unsigned g_on[CPUS_MAX];
static volatile unsigned g_stale[2][CPUS_MAX];
static volatile unsigned g_seen[2][CPUS_MAX];
static volatile unsigned g_mine;
static unsigned g_cpus;
static volatile unsigned *g_page;
static unsigned *g_code;
static unsigned char g_stack[CPUS_MAX][4096] __attribute__((aligned(16)));

/* A thread: this address space, a stack of its own, SIGCHLD when it ends. */
static long thread(void (*fn)(unsigned), unsigned arg)
{
    register long a7 __asm__("a7") = 220;
    register long a0 __asm__("a0") = 0x100 /* CLONE_VM */ | 17 /* SIGCHLD */;
    register long a1 __asm__("a1") = (long)(g_stack[arg] + sizeof(g_stack[0]));
    register long a2 __asm__("a2") = 0;
    register long a3 __asm__("a3") = 0;
    register long a4 __asm__("a4") = 0;
    register long t1 __asm__("s2") = (long)fn;
    register long t2 __asm__("s3") = (long)arg;

    __asm__ volatile("ecall\n"
                     "bnez a0, 1f\n"
                     "mv a0, s3\n"
                     "jalr s2\n"
                     "li a0, 0\n"
                     "li a7, 93\n" /* exit */
                     "ecall\n"
                     "1:"
                     : "+r"(a0)
                     : "r"(a7), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(t1),
                       "r"(t2)
                     : "memory");
    return a0;
}

static void wait_for(long pid)
{
    unsigned int info[32];

    (void)sys5(95, 1 /* P_PID */, pid, (long)info,
               4 /* WEXITED */ | 0x40000000 /* __WALL */, 0);
}

static unsigned pin(unsigned k)
{
    unsigned long mask = 1ul << k;
    unsigned cpu = 0xFFu;

    (void)sys(122, 0, sizeof(mask), (long)&mask); /* sched_setaffinity */
    (void)sys(168, (long)&cpu, 0, 0);             /* getcpu */
    return cpu;
}

/* What the page or the code has to say between two equal even numbers. */
static void watch(unsigned what, unsigned k)
{
    const unsigned s = __atomic_load_n(&g_seq[what], __ATOMIC_ACQUIRE);
    unsigned v;

    if ((s & 1u) != 0u) {
        return;
    }
    if (what == 0u) {
        v = *g_page;
    } else {
        v = ((unsigned (*)(void))(void *)g_code)();
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_seq[what], __ATOMIC_RELAXED) == s) {
        g_seen[what][k]++;
        if (v != ((s >> 1) & 1u) + 1u) {
            g_stale[what][k]++;
        }
    }
}

static void on_processor(unsigned k)
{
    g_on[k] = pin(k);
    __atomic_fetch_add(&g_started, 1u, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&g_started, __ATOMIC_ACQUIRE) < g_cpus) {
    }

    for (unsigned i = 0; i < SMP_ADDS; i++) {
        unsigned t;
        unsigned no;

        __atomic_fetch_add(&g_sum, 1u, __ATOMIC_RELAXED);
        do {
            __asm__ volatile("lr.w %0, (%2)\n"
                             "addi %0, %0, 1\n"
                             "sc.w %1, %0, (%2)"
                             : "=&r"(t), "=&r"(no)
                             : "r"(&g_sum_sc)
                             : "memory");
        } while (no != 0u);
    }

    for (unsigned i = 0; i < SMP_TURNS; i++) {
        const unsigned want = i * g_cpus + k;
        unsigned t;

        while ((t = __atomic_load_n(&g_turn, __ATOMIC_ACQUIRE)) != want) {
            /* futex_time64, FUTEX_WAIT while it is still t */
            (void)sys5(422, (long)&g_turn, 0, (long)t, 0, 0);
        }
        __atomic_store_n(&g_turn, want + 1u, __ATOMIC_RELEASE);
        (void)sys(422, (long)&g_turn, 1 /* FUTEX_WAKE */, (long)g_cpus);
    }

    /* The first processor is the writer's from here on. */
    while (k != 0u && __atomic_load_n(&g_over, __ATOMIC_ACQUIRE) == 0u) {
        watch(0u, k);
        watch(1u, k);
    }
}

static void test_processors(void)
{
    unsigned long mask = 0;
    static const unsigned zero[1024];
    long pid[CPUS_MAX];
    unsigned stale[2] = {0, 0};
    unsigned unseen = 0;
    unsigned elsewhere = 0;
    long fd;

    (void)sys(123, 0, sizeof(mask), (long)&mask); /* sched_getaffinity */
    while (g_cpus < CPUS_MAX && ((mask >> g_cpus) & 1u) != 0u) {
        g_cpus++;
    }
    if (g_cpus < 2u) {
        return;
    }
    put("RV32-LINUX-SMP: ");
    put_hex(g_cpus);
    put(" processors\n");

    /* Two pages in a file, 1 in the first and 2 in the second. */
    fd = sys(279, (long)"two", 0, 0); /* memfd_create */
    for (unsigned i = 0; i < 2u; i++) {
        const unsigned v = i + 1u;

        (void)sys(64, fd, (long)&v, 4);
        (void)sys(64, fd, (long)zero, 4092);
    }
    /* mmap2: read, shared; then read, write and execute, private and
     * anonymous. */
    g_page = (volatile unsigned *)sys6(222, 0, 4096, 1, 1, fd, 0);
    g_code = (unsigned *)sys6(222, 0, 4096, 7, 0x22, -1, 0);
    g_code[0] = 0x00100513u; /* li a0, 1 */
    g_code[1] = 0x00008067u; /* ret */
    (void)sys(259, (long)g_code, (long)(g_code + 2), 0);

    for (unsigned k = 0; k < g_cpus; k++) {
        pid[k] = thread(on_processor, k);
    }
    /* The first ends when it has had its last turn, and leaves this its
     * processor. */
    wait_for(pid[0]);
    elsewhere = (pin(0) != 0u) ? 1u : 0u;
    for (unsigned i = 1; i <= SMP_SWAPS; i++) {
        __atomic_store_n(&g_seq[0], 2u * i - 1u, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        (void)sys6(222, (long)g_page, 4096, 1, 0x11 /* SHARED | FIXED */, fd,
                   (long)(i & 1u));
        __atomic_store_n(&g_seq[0], 2u * i, __ATOMIC_RELEASE);

        __atomic_store_n(&g_seq[1], 2u * i - 1u, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        g_code[0] = ((i & 1u) != 0u) ? 0x00200513u : 0x00100513u;
        (void)sys(259, (long)g_code, (long)(g_code + 1), 0);
        __atomic_store_n(&g_seq[1], 2u * i, __ATOMIC_RELEASE);
        /* Long enough for a reader to have been there. */
        for (volatile unsigned w = 0; w < 2000u; w++) {
        }
    }
    __atomic_store_n(&g_over, 1u, __ATOMIC_RELEASE);
    for (unsigned k = 1; k < g_cpus; k++) {
        wait_for(pid[k]);
    }

    for (unsigned k = 0; k < g_cpus; k++) {
        elsewhere += (g_on[k] != k) ? 1u : 0u;
        for (unsigned what = 0; what < 2u && k != 0u; what++) {
            stale[what] += g_stale[what][k];
            unseen += (g_seen[what][k] == 0u) ? 1u : 0u;
        }
    }
    expect("a thread on another processor", elsewhere, 0);
    expect("amoadd by all", g_sum, SMP_ADDS * g_cpus);
    expect("lr/sc by all", g_sum_sc, SMP_ADDS * g_cpus);
    expect("the token", g_turn, SMP_TURNS * g_cpus);
    expect("a page replaced", stale[0], 0);
    expect("code replaced", stale[1], 0);
    expect("a reader that read nothing", unseen, 0);

    /* Processes, and the word each has at the same address. */
    g_page = (volatile unsigned *)sys6(222, 0, 4096, 3, 0x21, -1, 0);
    for (unsigned k = 0; k < g_cpus; k++) {
        pid[k] = sys5(220, 17, 0, 0, 0, 0);
        if (pid[k] == 0) {
            unsigned wrong = (pin(k) != k) ? 1u : 0u;

            for (unsigned i = 0; i < 200u; i++) {
                g_mine = (k << 16) + i;
                (void)sys(124, 0, 0, 0);
                wrong += (g_mine != (k << 16) + i) ? 1u : 0u;
            }
            __atomic_fetch_add(&g_page[0], wrong, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_page[1], 1u, __ATOMIC_RELAXED);
            (void)sys(94, 0, 0, 0);
        }
    }
    for (unsigned k = 0; k < g_cpus; k++) {
        wait_for(pid[k]);
    }
    expect("processes that ended", g_page[1], g_cpus);
    expect("a word each", g_page[0], 0);
    expect("the parent's", g_mine, 0);

    put("RV32-LINUX-SMP: read between two swaps by the second: ");
    put_hex(g_seen[0][1]);
    put(" the page, ");
    put_hex(g_seen[1][1]);
    put(" the code\n");
}

/*
 * The display, if the device tree has one (LINUX_DISPLAY=1): a boot whose
 * console is the window's as well as the serial line's.
 *
 * What is asked, in this order, because each needs the one before. A line
 * typed at the window comes back through the virtio keyboard, the kernel's
 * terminal and its line discipline; whoever is not there to type it is waited
 * for, not for ever. Then /dev/fb0 says it is what the tree says, and takes
 * pixels from a process: a block of colours in the lower right corner, after
 * the terminal has been told to draw no more, which is what keeps the kernel's
 * own lines above it for --fb-dump to show.
 *
 * Without a display there is no /dev/fb0 and none of this happens.
 */
#define DISPLAY_WAIT_S 15

static void put_to(long fd, const char *s)
{
    long n = 0;

    while (s[n] != '\0') {
        n++;
    }
    (void)sys(64, fd, (long)s, n);
}

static void test_display(void)
{
    static unsigned int var[40]; /* struct fb_var_screeninfo */
    static unsigned int fix[17]; /* struct fb_fix_screeninfo */
    static char line[64];
    const long fb = sys5(56, -100, (long)"/dev/fb0", 2 /* O_RDWR */, 0, 0);
    long tty, n;
    unsigned int *px;

    if (fb < 0) {
        return;
    }
    put("RV32-LINUX-FB: /dev/fb0\n");
    expect("vscreeninfo", (unsigned long)sys(29, fb, 0x4600, (long)var), 0ul);
    expect("xres", var[0], 1024ul);
    expect("yres", var[1], 768ul);
    expect("bits", var[6], 32ul);
    expect("red-at", var[8], 16ul);
    expect("blue-at", var[14], 0ul);
    expect("fscreeninfo", (unsigned long)sys(29, fb, 0x4602, (long)fix), 0ul);
    expect("line_length", fix[11], 4096ul);

    tty = sys5(56, -100, (long)"/dev/tty1", 2, 0, 0);
    expect("tty1", (tty >= 0) ? 1ul : 0ul, 1ul);
    if (tty >= 0) {
        /* ppoll(&{tty, POLLIN}, 1, &{seconds, nanoseconds}, NULL, 0) */
        struct {
            int fd;
            short events, revents;
        } p = {(int)tty, 1, 0};
        long long until[2] = {DISPLAY_WAIT_S, 0};

        put_to(tty, "\nType a line here, or wait: ");
        if (sys5(414, (long)&p, 1, (long)until, 0, 0) > 0) {
            n = sys(63, tty, (long)line, (long)sizeof(line) - 1);
            line[(n > 0) ? n : 0] = '\0';
            put("RV32-LINUX-FB: typed ");
            put(line);
        } else {
            put("RV32-LINUX-FB: nothing typed\n");
        }
        /* ioctl(tty, KDSETMODE, KD_GRAPHICS) */
        expect("kd-graphics", (unsigned long)sys(29, tty, 0x4B3A, 1), 0ul);
    }

    /* mmap2(NULL, the frame, PROT_READ|PROT_WRITE, MAP_SHARED, fb, 0) */
    px = (unsigned int *)sys6(222, 0, 1024l * 768 * 4, 3, 1, fb, 0);
    expect("fb-mmap", (unsigned long)px & 0xFFFul, 0ul);
    if (((unsigned long)px & 0xFFFul) == 0ul) {
        for (unsigned y = 0; y < 96u; y++) {
            for (unsigned x = 0; x < 192u; x++) {
                px[(768u - 96u + y) * 1024u + (1024u - 192u + x)] =
                    0xFFu << (8u * (2u - x / 64u)); /* red, green, blue */
            }
        }
    }
}

/*
 * A benchmark, if the initramfs carries it (scripts/run-linux.sh with
 * LINUX_BENCH): an ordinary process -- forked, exec'd and waited for --
 * so it runs in U-mode, under Sv32, with the kernel's tick and its
 * scheduler, which is what "under Linux" has to mean. Absent, nothing
 * at all happens: the default boot does not pay for a fork.
 *
 * clone with only SIGCHLD in its flags is fork, and the child is a copy
 * of this process, so it can call execve from here. rv32 has no wait4
 * -- its rusage carries a time -- so it is waitid, whose siginfo has
 * the status 20 bytes in.
 */
static void run_bench(const char *path)
{
    const char *argv[2];
    const char *envp[1];
    unsigned int info[32]; /* siginfo_t */
    long pid;

    if (sys5(48, -100 /* AT_FDCWD */, (long)path, 1 /* X_OK */, 0, 0) != 0) {
        return;
    }
    argv[0] = path;
    argv[1] = 0;
    envp[0] = 0;
    put("RV32-LINUX-INIT: running ");
    put(path);
    put("\n");
    pid = sys5(220, 17 /* SIGCHLD */, 0, 0, 0, 0);
    if (pid == 0) {
        (void)sys(221, (long)path, (long)argv, (long)envp);
        (void)sys(94, 127, 0, 0);
    }
    if (pid < 0) {
        put("RV32-LINUX-INIT: clone failed\n");
        g_ext_fails++;
        return;
    }
    info[5] = 0xFFFFFFFFu;
    (void)sys5(95, 1 /* P_PID */, pid, (long)info, 4 /* WEXITED */, 0);
    put("RV32-LINUX-INIT: ");
    put(path);
    put(" exited ");
    put_hex(info[5]);
    put("\n");
    if (info[5] != 0u) {
        g_ext_fails++;
    }
}

void _start(void)
{
    /*
     * The global pointer, which is the one thing a C runtime does before
     * main that this file cannot do without.
     *
     * The linker relaxes accesses to small writable data into offsets
     * from gp, on the assumption that start-up code pointed it at
     * `__global_pointer$`. Nothing here did, and nothing needed to while
     * this program had no writable globals: gp was zero, and the first
     * one it gained was addressed at 0xFFFFF840 and killed init with
     * SIGSEGV -- on a plain byte store, two lines above the instruction
     * the test was actually about. `norelax`, or the linker turns this
     * very `la` into a move from gp.
     */
    __asm__ volatile(".option push\n"
                     ".option norelax\n"
                     "la gp, __global_pointer$\n"
                     ".option pop");

    console_init();

    put("\n");
    put("RV32-LINUX-INIT: userspace is running\n");
    test_extensions();
    test_processors();
    report();
    test_display();
    run_bench("/bench/coremark");
    put("RV32-LINUX-INIT: done\n");

    /*
     * reboot(2): power off when every check passed, restart when one
     * failed -- so the run ends at once either way and says which. The
     * kernel asks OpenSBI, OpenSBI writes the device tree's syscon, and
     * the emulator stops: `exit=0 exited=1` for the power-off, `system
     * reset by test finisher` for the restart. Before, init exited and
     * the kernel panicked, and the run went on to its instruction cap
     * before it printed anything.
     *
     * Something only a completed boot prints is still above: a pass
     * condition of "the machine powered off" would also be met by a
     * kernel that powered off without running init.
     */
    (void)sys5(142, (long)0xfee1dead, 672274793, /* LINUX_REBOOT_MAGIC1, 2 */
               (g_ext_fails == 0) ? (long)0x4321fedc  /* CMD_POWER_OFF */
                                  : (long)0x01234567, /* CMD_RESTART */
               0, 0);

    /*
     * Still here: the reboot was refused or there was nothing to power
     * off through. exit_group, which panics the kernel -- the old ending,
     * and still an ending.
     */
    put("RV32-LINUX-INIT: reboot returned; exiting\n");
    (void)sys(94, 0, 0, 0);
    for (;;) {
    }
}
