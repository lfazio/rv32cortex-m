/* SPDX-License-Identifier: Apache-2.0 */
/*
 * autotest.c - a program in the AUTO folder of a floppy disk, which the
 * operating system runs before its desktop. What it asks is asked of the
 * whole machine through somebody else's drivers: that files come off the
 * disk and go back on it, that a format and a track read agree, that the
 * timers keep the time the video does, that the keyboard's processor
 * answers, and that every line of this came out of the serial port. With a
 * hard disk, its files too, some of them through an Atari TT's own RAM.
 *
 * boot-emutos.py makes the disk, checks the lines, and then the disk.
 */

#include "tos.h"

#define HZ_200 (*(volatile uint32_t *)0x4BAu)
#define FRAMES (*(volatile uint32_t *)0x466u)

static uint8_t g_buf[16384] __attribute__((aligned(4)));
static uint32_t g_fails;

/* An address in the data, which is right only if the loader moved it. */
static const char *const k_words[] = {"moved", "by", "the", "loader"};

/* A TT's second modem port, which the platform may be on instead. */
#define MODEM_2 7
static uint32_t g_tt;

static void out_char(char c)
{
    Bconout(1, c);
    if (g_tt != 0u) {
        Bconout(MODEM_2, c);
    }
}

static void out(const char *s)
{
    for (; *s != '\0'; s++) {
        if (*s == '\n') {
            out_char('\r');
        }
        out_char(*s);
    }
}

static void out_dec(uint32_t v)
{
    char b[11];
    char *p = &b[10];

    *p = '\0';
    do {
        *--p = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    out(p);
}

/* Which disk the files of a check are on, if it is not the floppy. */
static const char *g_on = "";

static void check(const char *what, int ok, uint32_t v)
{
    out(ok ? "  ok   " : "  FAIL ");
    out(g_on);
    out(what);
    out(" ");
    out_dec(v);
    out("\n");
    g_fails += ok ? 0u : 1u;
}

/* The bytes of DATA.BIN, which boot-emutos.py makes the same way. */
static uint32_t next(uint32_t *x)
{
    *x ^= *x << 13;
    *x ^= *x >> 17;
    *x ^= *x << 5;
    return *x;
}

/* `name` on that disk, whose letter it begins with. The system is given its
 * address as two words, by which the compiler does not see it read. The
 * names are static: GCC 16 makes one on the stack with long words at an odd
 * address, on a 68000 too. */
static const char *on(char drive, char *name)
{
    name[0] = drive;
    __asm__ volatile("" : : "a"(name) : "memory");
    return name;
}

static void test_read(char drive, uint8_t *buf)
{
    static char name[] = "A:\\DATA.BIN";
    const long h = Fopen(on(drive, name), 0);
    uint32_t x = 2463534242u;
    uint32_t total = 0u;
    uint32_t wrong = 0u;
    long n;

    if (h < 0) {
        check("open DATA.BIN", 0, (uint32_t)-h);
        return;
    }
    while ((n = Fread(h, sizeof(g_buf), buf)) > 0) {
        for (long i = 0; i < n; i++) {
            wrong += buf[i] != (uint8_t)next(&x);
        }
        total += (uint32_t)n;
    }
    Fclose(h);
    check("DATA.BIN bytes read", total == 100003u, total);
    check("DATA.BIN bytes wrong", wrong == 0u, wrong);
}

static void test_write(char drive, uint8_t *buf)
{
    static char name[] = "A:\\OUT.BIN";
    const long h = Fcreate(on(drive, name), 0);
    uint32_t x = 88172645u;
    uint32_t total = 0u;

    if (h < 0) {
        check("create OUT.BIN", 0, (uint32_t)-h);
        return;
    }
    for (uint32_t part = 0u; part < 3u; part++) {
        const uint32_t n = (part < 2u) ? sizeof(g_buf) : 5000u;
        long did;

        for (uint32_t i = 0u; i < n; i++) {
            buf[i] = (uint8_t)next(&x);
        }
        did = Fwrite(h, n, buf);
        total += (did > 0) ? (uint32_t)did : 0u;
    }
    Fclose(h);
    check("OUT.BIN bytes written", total == 37768u, total);
}

static void test_directory(char drive)
{
    static uint8_t dta[44];
    static char name[] = "A:\\*.*";
    uint32_t files = 0u;
    uint32_t bytes = 0u;

    Fsetdta(dta);
    for (long e = Fsfirst(on(drive, name), 0); e == 0; e = Fsnext()) {
        files++;
        bytes += *(const uint32_t *)(const void *)&dta[26];
    }
    check("files found", files == 2u, files);
    check("bytes in them", bytes == 137771u, bytes);
}

static void test_files(char drive, uint8_t *buf)
{
    test_read(drive, buf);
    test_write(drive, buf);
    test_directory(drive);
}

/* The last track, which no file has reached. */
static void test_tracks(void)
{
    uint32_t wrong = 0u;
    long e = Flopfmt(g_buf, 0, 9, 79, 1, 0xE5E5u);

    check("a track formatted", e == 0, (uint32_t)-e);
    for (uint32_t i = 0u; i < 9u * 512u; i++) {
        g_buf[i] = 0u;
    }
    e = Floprd(g_buf, 0, 1, 79, 1, 9);
    for (uint32_t i = 0u; i < 9u * 512u; i++) {
        wrong += g_buf[i] != 0xE5u;
    }
    check("and read back", e == 0 && wrong == 0u, wrong);

    for (uint32_t i = 0u; i < 1024u; i++) {
        g_buf[i] = (uint8_t)(i * 7u + (i >> 8));
    }
    e = Flopwr(g_buf, 0, 4, 79, 1, 2);
    check("two sectors written", e == 0, (uint32_t)-e);
    e = Floprd(g_buf, 0, 3, 79, 1, 4);
    wrong = e != 0;
    for (uint32_t i = 0u; i < 512u; i++) {
        wrong += g_buf[i] != 0xE5u;
        wrong += g_buf[512u + i] != (uint8_t)(i * 7u + (i >> 8));
        wrong +=
            g_buf[1024u + i] != (uint8_t)((512u + i) * 7u + ((512u + i) >> 8));
        wrong += g_buf[1536u + i] != 0xE5u;
    }
    check("between two that were not", wrong == 0u, wrong);
    e = Floprd(g_buf, 0, 10, 79, 1, 1);
    check("a tenth sector is not there", e == -8, (uint32_t)-e);
}

/* The machine as the ROM found it, in the jar of cookies it leaves. */
static uint32_t cookie(uint32_t name)
{
    const uint32_t *p = *(const uint32_t *const volatile *)0x5A0u;

    for (; p != 0 && p[0] != 0u; p += 2) {
        if (p[0] == name) {
            return p[1];
        }
    }
    return 0u;
}

static uint32_t machine(void)
{
    return cookie(0x5F4D4348u) >> 16; /* _MCH: 0 an ST, 1 an STE, 2 a TT,
                                          3 a Falcon */
}

static volatile uint32_t g_ticks;

static void __attribute__((interrupt_handler)) on_timer_a(void)
{
    g_ticks++;
    *(volatile uint8_t *)0xFFFFFA0Fu = 0xDFu;
}

/* The system's 200 Hz clock, a timer of our own and the frames, over the
 * same second or so: two crystals, and the video's lines counted down from
 * one of them. The ROM chose the rate: a frame of 501 lines of 224 cycles
 * of 8.021247 MHz, 313 of 512 or 263 of 508; and a TT's, of 32 MHz, 1000
 * of 448 or 525 of 1024 at 60.0 Hz and 71.6. A Falcon has what its half
 * lines say. */
static void test_time(void)
{
    const uint32_t half_lines =
        (machine() == 3u) ? *(volatile uint16_t *)0xFFFF82A2u : 0u;
    const int mono = (half_lines == 0u) ? Getrez() == 2 || Getrez() == 6
                                         : half_lines == 1001u;
    const int fifty = (half_lines == 0u)
                           ? (*(volatile uint8_t *)0xFFFF820Au & 2u) != 0u
                           : half_lines == 625u;
    const uint32_t due = mono ? 168u : fifty ? 240u : 200u;
    uint32_t hz;
    uint32_t ticks;

    Xbtimer(0, 7, 123, on_timer_a); /* 2457600 / 200 / 123: 99.9 Hz */
    Vsync();
    hz = HZ_200;
    ticks = g_ticks;
    for (uint32_t i = 0u; i < 60u; i++) {
        Vsync();
    }
    hz = HZ_200 - hz;
    ticks = g_ticks - ticks;
    Xbtimer(0, 0, 0, on_timer_a);
    check("200 Hz ticks in 60 frames", hz + 1u >= due && hz <= due + 1u, hz);
    check("timer A's, at half that",
          2u * ticks + 2u >= hz && 2u * ticks <= hz + 2u, ticks);
}

/* ------------------------------------------------------------------ */
/* A 68881 as a peripheral                                             */
/* ------------------------------------------------------------------ */

#define FP16(r) (*(volatile uint16_t *)(0xFFFFFA40u + (r)))
#define FP_OPERAND (*(volatile uint32_t *)0xFFFFFA50u)

static uint32_t g_polls;

/* A command, and the first answer that is not "wait". */
static uint32_t fp_command(uint32_t cmd)
{
    uint32_t r;

    FP16(0x0Au) = (uint16_t)cmd;
    do {
        r = FP16(0u);
    } while (r == 0x8900u);
    return r;
}

/* Until it is idle again. */
static void fp_wait(void)
{
    g_polls = 0u;
    while (FP16(0u) == 0x0900u) {
        g_polls++;
    }
}

static void fp_load(uint32_t cmd, const uint32_t *w, uint32_t n)
{
    (void)fp_command(cmd);
    while (n-- != 0u) {
        FP_OPERAND = *w++;
    }
    fp_wait();
}

/* FP0 as a double. */
static int fp0_is(uint32_t hi, uint32_t lo)
{
    const uint32_t r = fp_command(0x7400u);
    const uint32_t a = FP_OPERAND;
    const uint32_t b = FP_OPERAND;

    return (r & 0xDFFFu) == 0x9208u && a == hi && b == lo && FP16(0u) == 0x0802u;
}

static void test_fpu(void)
{
    static const uint32_t two[1] = {2u};
    static const uint32_t point1[3] = {0x40010001u, 0u, 0u}; /* 1E-1 */
    uint32_t w[3];
    uint32_t v;

    fp_load(0x4000u, two, 1u); /* FMOVE.L #2,FP0 */
    (void)fp_command(0x0004u); /* FSQRT FP0 */
    fp_wait();
    check("fpu: a square root", fp0_is(0x3FF6A09Eu, 0x667F3BCDu), 0u);
    fp_load(0x4000u, two, 1u);
    (void)fp_command(0x000Eu); /* FSIN: 391 periods of 16 MHz, 24 us */
    fp_wait();
    v = g_polls;
    check("fpu: a sine", fp0_is(0x3FED18F6u, 0xEAD1B446u), 0u);
    check("fpu: and the time it takes", v >= 2u && v <= 12u, v);
    fp_load(0x4C22u, point1, 3u); /* FADD.P #0.1,FP0 */
    check("fpu: a decimal", fp0_is(0x3FF02615u, 0x0F0273BDu), 0u);
    v = fp_command(0x6C04u); /* FMOVE.P FP0,<ea>{#4} */
    for (uint32_t i = 0u; i < 3u; i++) {
        w[i] = FP_OPERAND;
    }
    check("fpu: and back", v == 0xB20Cu && w[0] == 0x00000001u &&
                               w[1] == 0x00900000u && w[2] == 0u, w[1]);
    FP16(0x0Eu) = 0x12u; /* GT, of 1.009 */
    v = FP16(0u);
    check("fpu: a condition", v == 0x0801u, v);
}

#define SOUND(r) (*(volatile uint8_t *)(0xFFFF8900u + (r)))
#define WIRE_DATA (*(volatile uint16_t *)0xFFFF8922u)
#define WIRE_MASK (*(volatile uint16_t *)0xFFFF8924u)

static uint32_t sound_at(void)
{
    return (uint32_t)SOUND(0x9) << 16 | (uint32_t)SOUND(0xB) << 8 | SOUND(0xD);
}

/* An STE's sampled sound, whose rate is the processor's crystal's: 2503
 * words at 50066 Hz are 50 ms, and timer A counts the times it has been
 * played, against the system's clock, which is the other crystal's. A
 * Falcon's matrix plays it the same way, and has no volume behind a wire. */
static void test_sound(void)
{
    const uint32_t base = (uint32_t)g_buf;
    const uint32_t end = base + 2u * 2503u;
    uint32_t outside = 0u;
    uint32_t moved = 0u;
    uint32_t last = base;
    uint32_t turns = 0u;
    uint32_t hz;

    for (uint32_t i = 0u; i < 2u * 2503u; i++) {
        g_buf[i] = (uint8_t)((i / 2u % 100u) - 50u); /* 500 Hz */
    }
    for (uint32_t i = 0u; i < 3u; i++) {
        SOUND(0x3 + 2u * i) = (uint8_t)(base >> (16u - 8u * i));
        SOUND(0xF + 2u * i) = (uint8_t)(end >> (16u - 8u * i));
    }
    SOUND(0x21) = 3u;
    g_ticks = 0u;
    Xbtimer(0, 8, 10, on_timer_a);
    hz = HZ_200;
    SOUND(1) = 3u;
    while (g_ticks < 2u && HZ_200 - hz < 400u) {
        const uint32_t at = sound_at();

        /* read a byte at a time, it can move from one to the next */
        outside += at < base - 256u || at > end + 256u;
        moved += at != last;
        last = at;
    }
    hz = HZ_200 - hz;
    SOUND(1) = 0u;
    Xbtimer(0, 0, 0, on_timer_a);
    check("200 Hz ticks in 20 sounds of 50 ms", hz >= 198u && hz <= 201u, hz);
    check("its address seen elsewhere", outside == 0u && moved > 1000u,
          outside);
    check("and stopped, at the start", SOUND(1) == 0u && sound_at() == base,
          sound_at() - base);

    if (machine() == 3u) {
        return;
    }
    WIRE_MASK = 0x07FFu;
    WIRE_DATA = 0x04E8u; /* the volume, at its most */
    /* both turn with it, and the data is all out before its last bits, which
     * are 0, are: a 68030 sees that */
    while ((WIRE_DATA != 0u || WIRE_MASK != 0x07FFu) && turns < 1000u) {
        turns++;
    }
    check("the volume sent", turns < 1000u, turns);
}

/* The date goes to the keyboard and comes back: seven bytes each way. */
static void test_keyboard(void)
{
    /* 23 December 2026, 21:43:10 */
    const uint32_t t =
        ((46u << 9 | 12u << 5 | 23u) << 16) | 21u << 11 | 43u << 5 | 5u;
    uint32_t got;

    Settime(t);
    got = (uint32_t)Gettime();
    check("the keyboard's clock, 2 s", got - t <= 2u, got - t);
}

static void test_screen(void)
{
    const long base = Physbase();

    Setcolor(3, 0x0123);
    check("a colour kept", (Setcolor(3, -1) & 0x0777) == 0x0123,
          (uint32_t)Setcolor(3, -1));
    check("the screen on a page", (base & 0xFF) == 0 && base > 0x8000,
          (uint32_t)Getrez());
}

static uint32_t is_tt(void)
{
    return machine() == 2u;
}

int main(void)
{
    uint32_t moved = 0u;

    g_tt = (uint32_t)Supexec(is_tt);
    out("ATARI-ST-AUTOTEST\n");
    for (uint32_t i = 0u; i < 4u; i++) {
        moved += (uint32_t)k_words[i][0];
    }
    check("the loader's list", moved == 'm' + 'b' + 't' + 'l', moved);
    test_files('A', g_buf);
    test_tracks();
    if ((Drvmap() & 4) != 0) {
        g_on = "C: ";
        test_files('C', g_buf);
        g_on = "";
    }
    test_keyboard();
    test_screen();

    Super(0);
    test_time();
    if (machine() >= 1u && machine() <= 3u) {
        test_sound();
    }
    if ((cookie(0x5F465055u) >> 16 & 1u) != 0u) { /* _FPU: one at FFFA40 */
        test_fpu();
    }
    out_dec(g_fails);
    out(" failures\nATARI-ST-AUTOTEST-END\n");
    /* The serial port is an interrupt's, behind a buffer: a STOP that
     * masks it would keep what is left of this in there. */
    for (uint32_t i = 0u; i < 60u; i++) {
        Vsync();
    }
    park();
}
