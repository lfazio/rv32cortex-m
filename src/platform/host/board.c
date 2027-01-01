/* SPDX-License-Identifier: Apache-2.0 */
/*
 * board.c - a pty, a clock and two counters: the host's whole "board".
 *
 * See board.h for why this exists. Everything here is the smallest thing
 * that satisfies what src/net/ asks for, and nothing more.
 */

/*
 * _DEFAULT_SOURCE, not _XOPEN_SOURCE: cfmakeraw and CRTSCTS are BSD
 * extensions that the strict XOPEN feature set hides, and the failure is
 * an implicit declaration rather than a missing header -- which under
 * -Werror is a build error and without it is a call through a guessed
 * prototype. posix_openpt and ptsname need _XOPEN_SOURCE, so both.
 */
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

/* This platform: its own header, and the contract it implements. */
#include "host_perf.h"
#include "host_pins.h"
#include "emu/emu_jit.h"
#include "board.h"

/* The shared runner pieces this file talks to. */
#include "emu_args.h"
#include "emu_board.h"
#include "emu_console.h"
#include "emu_run.h"
#include "emu_session.h"

/* emucore. */
#include "emu/emu_cpu.h"
#include "emu/emu_cycles.h"
#include "emu/emu_gdb.h"
#include "emu/emu_machine.h"
#include "host_machine.h"
#include "emu/emu_memmap.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#include <immintrin.h>
#endif

static int g_fd = -1;

/*
 * The guest's keyboard when there is no pty or device to be one: a ring
 * the run loop fills from stdin. See console_pump.
 */
static uint8_t g_in[256];
static unsigned g_in_head;
static unsigned g_in_tail;

static struct termios g_tty_saved;
static bool g_tty_raw;
static char g_name[64];

/*
 * A nominal core clock, so board_cycles() and board_clock_hz() have the
 * ratio sys_now() needs. The value is arbitrary and only its consistency
 * with board_cycles matters; 1 MHz makes a "cycle" a microsecond, which
 * is exactly what clock_gettime gives and avoids a multiply that could
 * overflow the 32 bits the counter is declared as.
 */
#define HOST_CLOCK_HZ 1000000u

bool board_console_open(const char *dev, char *slave_out, unsigned n)
{
    int fd;

    if (dev != NULL) {
        fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd < 0) {
            fprintf(stderr, "emu: %s: %s\n", dev, strerror(errno));
            return false;
        }
        snprintf(g_name, sizeof(g_name), "%s", dev);
    } else {
        /*
         * A pty pair. pppd opens the slave; this end holds the master,
         * and the two are a serial line in every way that matters to
         * either -- including that closing one end makes the other
         * report EIO, which is how a dropped link presents.
         */
        fd = posix_openpt(O_RDWR | O_NOCTTY);
        if (fd < 0 || grantpt(fd) != 0 || unlockpt(fd) != 0) {
            fprintf(stderr, "emu: could not allocate a pty: %s\n",
                    strerror(errno));
            if (fd >= 0) {
                close(fd);
            }
            return false;
        }

        const char *const slave = ptsname(fd);

        if (slave == NULL) {
            close(fd);
            return false;
        }
        snprintf(g_name, sizeof(g_name), "%s", slave);
        (void)fcntl(fd, F_SETFL, O_NONBLOCK);
    }

    /*
     * Raw, and every transformation off.
     *
     * This is not tidiness. CLAUDE.md records a full day lost to
     * slattach leaving the line at **cs5** -- five data bits against the
     * board's eight -- because it cleared CSIZE without setting it, and
     * `stty raw` does not touch CSIZE either. A framing byte that is
     * silently mangled makes every frame fail its checksum and the link
     * simply never comes up, with nothing anywhere saying why. cfmakeraw
     * sets CS8 explicitly, and the whole of that failure mode is
     * unavailable here.
     */
    struct termios tio;

    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        tio.c_cflag |= (CLOCAL | CREAD);
        tio.c_cflag &= (unsigned)~CRTSCTS;
        tio.c_cc[VMIN] = 0;
        tio.c_cc[VTIME] = 0;
        (void)tcsetattr(fd, TCSANOW, &tio);
    }

    g_fd = fd;
    if (slave_out != NULL && n != 0u) {
        snprintf(slave_out, n, "%s", g_name);
    }
    return true;
}

/*
 * The core this runs on, for the banner -- the counterpart of the boards'
 * "Cortex-M7". board_api.h asks every platform for it and this one did
 * not have it, because the only reader was in stm32/board.c.
 */
const char *const board_core_name = "x86-64";

static uint8_t *g_dtb;
static uint32_t g_dtb_size;

uint8_t *host_read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        emu_console_printf("emu: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        emu_console_printf("emu: %s: not seekable\n", path);
        fclose(f);
        return NULL;
    }
    const long n = ftell(f);
    if (n < 0) {
        emu_console_printf("emu: %s: %s\n", path, strerror(errno));
        fclose(f);
        return NULL;
    }
    rewind(f);

    uint8_t *buf = malloc((size_t)n ? (size_t)n : 1u);
    if (buf == NULL) {
        fclose(f);
        emu_console_printf("emu: out of memory\n");
        return NULL;
    }
    if (fread(buf, 1u, (size_t)n, f) != (size_t)n) {
        emu_console_printf("emu: %s: short read\n", path);
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)n;
    return buf;
}

/*
 * **Not the core name**, despite what board_api.h's comment for it used
 * to say. On this platform it is the wire: the pty the link runs over, or
 * the device --ppp was pointed at, which is what a person needs printed
 * in order to attach pppd to it. The boards have one name for both
 * because their wire is not something you choose.
 */
const char *board_name(void)
{
    return g_name;
}

/*
 * Nothing to do, and the reason is specific rather than "a host does not
 * need this".
 *
 * x86-64 keeps its instruction cache coherent with data writes in
 * hardware, so a block written into the JIT's buffer is fetchable
 * immediately -- which is exactly the assumption that was wrong once the
 * same `.sync` macro started serving Thumb-2 as well, and it is written
 * here so the next reader knows which half of that sentence is doing the
 * work.
 *
 * This is where a real implementation would go if the runner were ever
 * built for an ARM host, and it would look like
 * src/platform/mcu/cache.c's. Defined rather than left out because the
 * contract asks every board for it -- see board_api.h.
 */
void board_sync_icache(const void *addr, uint32_t len)
{
    (void)addr;
    (void)len;
}

/*
 * The console wire.
 *
 * Two devices on this platform where a board has one: stdout, and the pty
 * that carries PPP once --ppp has opened it. net_sio.c moves link bytes
 * through here, so with a pty open this *is* the link -- and the
 * console's own output goes to the telnet ring instead, exactly as it
 * does on a board after the handover. Without one, stdout.
 *
 * Falling through to stdout rather than returning matters: a board with
 * no UART yet drops the byte, and a runner that dropped its output would
 * simply print nothing and look like a hang.
 */
void board_console_putc(uint8_t c)
{
    if (g_fd < 0) {
        fputc((int)c, stdout);
        fflush(stdout); /* survive a guest that faults next */
        return;
    }

    /*
     * Retry a short write rather than dropping the byte. pppos_output
     * takes a partial write as a dropped frame, and a pty master's
     * buffer is finite -- so a burst larger than it, which is any IP
     * packet of consequence, would lose its tail and the link would
     * appear to work for small frames only.
     */
    for (;;) {
        const ssize_t w = write(g_fd, &c, 1);

        if (w == 1) {
            return;
        }
        if (w < 0 && (errno == EAGAIN || errno == EINTR)) {
            continue;
        }
        return; /* the other end is gone */
    }
}

/*
 * A byte in, from the link. Never stdin: this is a batch runner and a
 * guest blocking on input it will never get is a hang, not a prompt.
 */
bool board_console_rx_ready(void)
{
    if (g_fd < 0) {
        return g_in_tail != g_in_head;
    }

    struct pollfd p = {g_fd, POLLIN, 0};

    return poll(&p, 1, 0) > 0 && (p.revents & POLLIN) != 0;
}

int board_console_getc(void)
{
    uint8_t c;

    if (g_fd < 0) {
        /* Whatever the run loop pumped in from stdin; see console_pump. */
        if (g_in_tail == g_in_head) {
            return -1;
        }
        c = g_in[g_in_tail];
        g_in_tail = (g_in_tail + 1u) % sizeof(g_in);
        return (int)c;
    }

    const ssize_t r = read(g_fd, &c, 1);

    return (r == 1) ? (int)c : -1;
}

void board_console_rx_irq_enable(void)
{
    /* Nothing to arm: the kernel already buffers this line. */
}

uint32_t board_console_rx_overruns(void)
{
    return 0u;
}

uint32_t board_cycles(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * HOST_CLOCK_HZ +
                      (uint64_t)ts.tv_nsec / 1000u);
}

uint32_t board_clock_hz(void)
{
    return HOST_CLOCK_HZ;
}

static uint32_t g_led[2];

void board_led_toggle(board_led_t led)
{
    g_led[(led == BOARD_LED_TX) ? 1u : 0u]++;
}

uint32_t board_led_count(board_led_t led)
{
    return g_led[(led == BOARD_LED_TX) ? 1u : 0u];
}

static int g_gdb_port;

void board_gdb_configure(int port)
{
    g_gdb_port = port;
}

/* ------------------------------------------------------------------ */
/* The rest of the board contract -- see board_api.h                   */
/* ------------------------------------------------------------------ */

/*
 * Here rather than in runner.c, which is the file that *calls* the
 * contract. One file doing both gives a reader no way to tell which half
 * they are reading.
 */

/*
 * Under --gdb only. A runner's guest is over in milliseconds, so a stub
 * nobody asked for would be a socket nobody connects to; a board's is
 * always worth having because its guest is still going.
 */
bool board_gdb_wanted(void)
{
    /*
     * This platform's *own* transport, which is the loopback socket
     * behind --gdb. Serving the stub over --ppp is the network transport
     * and belongs to emu_debug.c, which takes precedence when the link is
     * up -- a person who asked for a network debugging session asked for
     * the stub with it, and a socket beside it would be a second way in
     * to one stub.
     */
    return g_gdb_port != 0;
}
bool board_gdb_start(emu_core_t *core, const emu_gdb_target_t *target,
                     const emu_gdb_flash_ops_t **flash)
{
    /*
     * No flash ops either way: this platform's image is a malloc'd buffer
     * the ELF loader writes into directly, so gdb's `load` has nothing to
     * program. A board's writes to its arena.
     */
    *flash = NULL;

    return host_gdb_start(core, target, g_gdb_port);
}

const char *board_gdb_where(void)
{
    static char buf[32];

    (void)snprintf(buf, sizeof(buf), "localhost:%d", g_gdb_port);
    return buf;
}

/*
 * Wait, and this is the platform that must.
 *
 * The whole guest is over in milliseconds, so a debugger that connects
 * "immediately" still arrives after the run finished: without this,
 * --gdb attaches to a guest that has already stopped and every breakpoint
 * is behind it.
 */
void board_gdb_wait(void)
{
    host_gdb_wait();
}

void board_gdb_poll(void)
{
    host_gdb_poll();
}

bool board_gdb_attached(void)
{
    return g_gdb_port != 0 && host_gdb_attached();
}

uint32_t board_gdb_run(uint32_t budget, uint32_t *retired)
{
    return host_gdb_run(budget, retired);
}

/* ------------------------------------------------------------------ */
/* Console input                                                       */
/* ------------------------------------------------------------------ */

/*
 * The guest's keyboard, when there is no pty or device to be one.
 *
 * **Output had a fallback and input did not.** board_console_putc drops
 * through to stdout when g_fd is unset, so a plain run prints; getc
 * returned -1 unconditionally, so a plain run could not be typed at.
 * Every bare-metal guest here only ever prints, which is why nothing
 * noticed -- and then a Linux distribution booted to a login prompt
 * that could not be answered.
 *
 * Pumped from the run loop into a ring rather than read where the guest
 * asks. A guest polling LSR does so far more often than it retires an
 * instruction, and a poll(2) per LSR read would put a syscall on the
 * hottest path a device has. Once per slice is enough: the kernel is
 * already buffering the line.
 */
static void tty_restore(void)
{
    if (g_tty_raw) {
        (void)tcsetattr(STDIN_FILENO, TCSANOW, &g_tty_saved);
        g_tty_raw = false;
    }
}

/*
 * Raw, so the guest sees each keystroke and its own echo rather than
 * the line the terminal would otherwise assemble.
 *
 * **ISIG is deliberately left on**, so Ctrl-C still kills the emulator.
 * That costs a guest shell its interrupt key, which is a real
 * limitation; an emulator a person cannot escape from is a worse one.
 * The alternative is an escape sequence -- Ctrl-A X, as QEMU does --
 * and that is a state machine rather than a flag.
 *
 * Restored through atexit, because leaving a terminal with echo off is
 * a mess the user has to type `reset` blind to undo.
 */
static void tty_raw(void)
{
    if (g_tty_raw || isatty(STDIN_FILENO) != 1) {
        return;
    }
    if (tcgetattr(STDIN_FILENO, &g_tty_saved) != 0) {
        return;
    }

    struct termios t = g_tty_saved;

    t.c_lflag &= (unsigned)~(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &t) != 0) {
        return;
    }
    g_tty_raw = true;
    (void)atexit(tty_restore);
}

static void console_pump(void)
{
    if (g_fd >= 0) {
        return; /* a pty or device is the console; stdin is not */
    }
    tty_raw();

    /*
     * poll rather than O_NONBLOCK on stdin: the flag lives on the file
     * *description*, which is shared with the shell that started this,
     * so setting it can leave that shell non-blocking after exit.
     */
    struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};

    while (poll(&p, 1, 0) > 0 && (p.revents & POLLIN) != 0) {
        const unsigned next = (g_in_head + 1u) % sizeof(g_in);

        if (next == g_in_tail) {
            break; /* ring full; the guest has not kept up */
        }

        uint8_t c;

        if (read(STDIN_FILENO, &c, 1) != 1) {
            break;
        }
        g_in[g_in_head] = c;
        g_in_head = next;
    }
}

/*
 * Nothing else of this platform's own between slices. Driving the IP
 * stack is emu_board_poll's, on every platform that has one -- it was
 * here and in the board's copy behind an #if, which made a build option
 * look like a property of the machine.
 */
void host_display_poll(void);
static void refresh_picture(void);

void board_poll(void)
{
    console_pump();
    host_display_poll(); /* the window's events, between frames too */
    refresh_picture();
}

/* ------------------------------------------------------------------ */
/* The image store, the clocks, and the two ends of a run             */
/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* Guest memory                                                        */
/* ------------------------------------------------------------------ */

#define DEFAULT_RAM_SIZE (1u << 20) /* 1 MiB */

/*
 * The host has no ARM peripherals to pass through to, so the peripheral
 * window is backed by plain memory. Guest drivers still run; they just talk
 * to nothing. This keeps guest images identical across host and target.
 *
 * Sized to reach 0x40024000, the end of the STM32F446's APB1/APB2/AHB1
 * block, because that is where RCC lives at 0x40023800. A driver's first
 * act is to ungate its own peripheral's clock, so a window that stops short
 * of RCC faults on the first store every real guest driver makes -- which
 * is exactly what a 64 KiB window did.
 */
#define PERIPH_SIM_SIZE 0x24000u

static uint8_t *g_ram;
static uint8_t *g_periph;

/*
 * The machine: a frontend, its cores, and a bus each.
 *
 * One bus per core rather than one shared: a core-relative window like the
 * RH850 INTC1 SELF alias means the same guest address resolves to
 * different memory depending on who is executing, and giving each core its
 * own region table expresses that with no cost on the access path. It also
 * means each core gets its own fast-path caches, which one shared bus
 * would have them thrashing on every switch.
 *
 * `g_core` is core 0, kept as a name because the syscall and trace hooks
 * only ever need the bus, and every core's bus maps the shared regions
 * identically.
 */

/* ------------------------------------------------------------------ */
/* Console transport                                                   */

/*
 * A byte of *guest* output, for the shared syscall handler.
 *
 * Deliberately not the firmware's emu_console_putchar, which expands LF to
 * CRLF: that is a property of a terminal on a serial line, not of a
 * console. Doing it here would put a \r into every line of every guest's
 * output on stdout, which two test suites compare and one figure script
 * parses.
 *
 * The same byte as host_tx, which is the guest's virtual UART -- one
 * console, so a guest that writes through the UART and one that writes
 * through the syscall interleave in the order they happened.
 */

/*
 * No real interrupt lines to bridge: a host has no peripherals, so
 * nothing raises one and nothing needs unmasking. The hooks exist because
 * a board's do, and answering them with nothing is how a platform says
 * it has none.
 */
void board_irqs_init(void) {}

void board_irq_unmask(void *ctx, uint32_t source)
{
    (void)ctx;
    (void)source;
}

/* ------------------------------------------------------------------ */
/* The guest-image arena, in RAM                                       */
/* ------------------------------------------------------------------ */

/*
 * The same contract the boards satisfy with a flash sector, satisfied
 * here with a buffer -- which is the whole difference, and the point.
 *
 * Everything built on it is one implementation rather than two: the TFTP
 * server's begin/data/end, gdb's vFlashErase/vFlashWrite/vFlashDone, the
 * commit-on-success rule, and the erase-and-retry that makes a client's
 * retry work when the arena fills. Before this the host had its own
 * realloc-as-you-go copy of the first of those and none of the rest, so
 * `load` over the runner's gdb stub did nothing and the upload paths
 * could -- and did -- diverge.
 *
 * **Fixed size, deliberately, and it is the fidelity that matters.**
 * Growing on demand would be the natural thing for a host and would
 * remove the one behaviour worth reproducing: TFTP carries no length, so
 * running out of arena is *how the end of a transfer is discovered*, and
 * the recovery is to erase and let the client retry. A host that never
 * runs out cannot exercise that path, and CLAUDE.md records what happens
 * when it is wrong -- the recovery was wired to one of two symmetric
 * cases for a long time, and the board needed a power cycle to take
 * another image. 512 KiB is comfortably more than any guest here and
 * small enough that a suite run reaches the end of it.
 *
 * Erase writes 0xFF rather than freeing, because that is what a NOR
 * sector does and because a guest image read out of a partly-written
 * arena should look the same on both.
 */
#define HOST_ARENA_BYTES (512u * 1024u)

static uint8_t *g_arena; /* lazily allocated: most runs never upload */
static uint32_t g_arena_used;
static bool g_arena_erased;

static bool arena_alloc(void)
{
    if (g_arena == NULL) {
        g_arena = malloc(HOST_ARENA_BYTES);
        if (g_arena == NULL) {
            return false;
        }
        g_arena_erased = false;
    }
    return true;
}

uintptr_t board_flash_arena_base(void)
{
    return arena_alloc() ? (uintptr_t)g_arena : 0u;
}

uint32_t board_flash_arena_size(void)
{
    return HOST_ARENA_BYTES;
}

bool board_flash_arena_reset(void)
{
    if (!arena_alloc()) {
        return false;
    }
    memset(g_arena, 0xFF, HOST_ARENA_BYTES);
    g_arena_used = 0u;
    g_arena_erased = true;
    return true;
}

uintptr_t board_flash_arena_begin(void)
{
    if (!arena_alloc()) {
        return 0u;
    }
    if (!g_arena_erased && !board_flash_arena_reset()) {
        return 0u;
    }
    return (uintptr_t)(g_arena + g_arena_used);
}

void board_flash_arena_commit(uint32_t len)
{
    /* Word-align the next image, as a flash arena's programming
     * granularity does for free. */
    g_arena_used += (len + 3u) & ~3u;
}

bool board_flash_write(uintptr_t addr, const void *data, uint32_t len)
{
    if (g_arena == NULL) {
        return false;
    }

    const uintptr_t base = (uintptr_t)g_arena;

    if (addr < base || addr - base > HOST_ARENA_BYTES ||
        (addr - base) + len > HOST_ARENA_BYTES) {
        return false; /* full: how a transfer's end is found */
    }
    memcpy(g_arena + (addr - base), data, len);
    return true;
}

uint32_t board_flash_last_error(void)
{
    return 0u; /* no programming hardware to complain */
}

/* ------------------------------------------------------------------ */
/* Entry                                                               */
/* ------------------------------------------------------------------ */

/*
 * What --timer-hz divides the guest's clock by. The clock itself is the
 * host's monotonic one; see board_time_now below for why it stopped
 * being a count of retired instructions.
 */
static uint32_t g_timer_div = 1u;

/*
 * Guest time, from the host's monotonic clock.
 *
 * **It used to advance by instructions retired, and that is wrong for
 * anything that measures time.** A guest was told a second had passed
 * every `--timer-hz` instructions, so its clock and its progress were
 * two unrelated quantities: a Linux kernel booted with dmesg timestamps
 * past 1500 seconds during driver init and its watchdogs fired on a
 * machine running perfectly -- `BUG: workqueue lockup ... stuck for
 * 56s`, RCU stalls -- while raising the device tree's
 * timebase-frequency to compensate only moved the problem, because then
 * a timer interrupt the kernel programmed for one jiffy needed a
 * hundred times more instructions to arrive.
 *
 * The board platform has answered this correctly since it existed: it
 * reads a real cycle counter, because its guest drives real peripherals
 * and a timer interrupt has to bear some relation to the wall clock.
 * The comment beside it said the host "answers the opposite way, and
 * both are right for what they are". Only one of them is: a guest that
 * cannot tell how long anything took is broken on both.
 *
 * So this is the board's arrangement, with clock_gettime where the M7
 * has DWT. board_cycles() is already CLOCK_MONOTONIC in microseconds,
 * which makes the divisor exact and the epoch the first slice, so a
 * guest's clock starts near zero rather than at the host's uptime.
 *
 * --timer-hz still divides, which is how a guest is deliberately given
 * a slower clock than the host's.
 */
/*
 * The display.
 *
 * Indexed, at whatever --fb asked for and 1024x768 by default, which is
 * what the guests here ask for. A guest that wants something else sets
 * it -- the mode registers are the point of the device -- and every
 * mode in its table fits the buffer, which is sized by
 * emu_fb_max_bytes() rather than by this geometry.
 *
 * It was 320x200, Doom's mode and the cheapest thing to draw: every
 * pixel is a guest store the emulator has to execute, so a frame is now
 * 768 KiB against 64. That cost is paid by the guest, in emulated
 * instructions, rather than by the host.
 *
 * `present` is host_display_present, which draws into an SDL3 window
 * when the build has one and does nothing when it does not. The device
 * is deliberately usable either way -- the frame counter still advances,
 * so a guest can measure its own rate and a test can prove the whole
 * path without a window. See emu_dev.h.
 */
void host_display_present(void *ctx, const emu_fb_frame_t *frame);
void host_display_shutdown(void);

static emu_fb_t g_fb;
static uint8_t *g_fb_pixels;
static bool g_fb_ready;

/*
 * --fb-dump: the last frame presented, written as a PPM when the process
 * exits. At exit rather than per
 * frame, because a game presents tens of frames a second and the file
 * wanted is the one that shows where it got to.
 */
static emu_fb_frame_t g_last_frame;
static uint64_t g_frames;
static bool g_keep_frame;

/*
 * The pixels are the device's, and it may be drawing the next frame in them
 * by the time this one is asked for: a TT clears them first, and every eighth
 * picture of one was black. So with --fb-dump each is copied.
 */
static void keep_frame(const emu_fb_frame_t *frame)
{
    static uint8_t *pixels;
    static uint32_t palette[EMU_FB_PALETTE_ENTRIES];
    static size_t room;
    const size_t bytes = (size_t)frame->stride * frame->height;

    if (bytes > room) {
        uint8_t *const more = realloc(pixels, bytes);

        if (more == NULL) {
            return;
        }
        pixels = more;
        room = bytes;
    }
    memcpy(pixels, frame->pixels, bytes);
    g_last_frame.pixels = pixels;
    if (frame->palette != NULL) {
        memcpy(palette, frame->palette, sizeof(palette));
        g_last_frame.palette = palette;
    }
}

static void host_present(void *ctx, const emu_fb_frame_t *frame)
{
    g_last_frame = *frame;
    if (g_keep_frame) {
        keep_frame(frame);
    }
    g_frames++;
    host_display_present(ctx, frame);
    if (!host_machine_running()) {
        host_keys_frame(g_frames); /* a machine counts its own */
    }
}

emu_fb_t *board_fb(void)
{
    return g_fb_ready ? &g_fb : NULL;
}

/* The clock is read only for a framebuffer that shows itself. */
static void refresh_picture(void)
{
    if (g_fb.refresh != 0u) {
        (void)emu_fb_poll(&g_fb, board_cycles());
    }
}

/*
 * Keyboard and mouse.
 *
 * Present unconditionally, like the framebuffer and for the same reason:
 * a guest probing for input should not get a different answer depending
 * on whether a window happens to be open. Without SDL nothing posts to
 * them and a guest reads an empty ring, which is exactly what a board
 * with no input does.
 */
static emu_input_t g_kbd;
static emu_input_t g_mouse;

emu_input_t *board_keyboard(void)
{
    return &g_kbd;
}

emu_input_t *board_mouse(void)
{
    return &g_mouse;
}

/*
 * Accumulated, not subtracted from an epoch. board_cycles() is 32 bits
 * of microseconds and wraps every 71.6 minutes; taken as a difference
 * from the start, a guest's clock went back to zero at that moment --
 * an evening of a booted Linux, or of DOOM. The firmware had the same
 * defect at 19.9 seconds, which is how it was found; see emu_cycles.h.
 * The run loop reads this every slice, so two readings are never a wrap
 * apart.
 */
static emu_cycles_t g_time;

uint64_t board_time_now(void)
{
    const uint32_t div = (g_timer_div != 0u) ? g_timer_div : 1u;

    return emu_cycles_read(&g_time, board_cycles()) / div;
}

/*
 * The entropy source: the CPU's own where it has one, the kernel's
 * otherwise.
 *
 * RDSEED (x86, CPUID.7.EBX bit 18) returns bits from the hardware's
 * conditioned entropy source -- seed-grade, the closest thing a host has
 * to what Zkr's `seed` describes -- and fails, carry clear, when the
 * source has none ready: that is Zkr's WAIT, and the guest asks again.
 * Elsewhere, or with EMU_HOST_RDSEED=0 (which is how this host tests the
 * other path), getrandom(2) without blocking: the kernel's CSPRNG,
 * seeded from its own sources; EAGAIN before the pool is ready is WAIT
 * too. Both are safe from two cores at once.
 */
#if defined(__x86_64__) || defined(__i386__)
__attribute__((target("rdseed"))) static emu_entropy_t
host_entropy_rdseed(uint16_t *out)
{
    unsigned short v;

    if (_rdseed16_step(&v) == 0) {
        return EMU_ENTROPY_WAIT;
    }
    *out = (uint16_t)v;
    return EMU_ENTROPY_OK;
}

static bool host_has_rdseed(void)
{
    unsigned a, b, c, d;
    const char *const env = getenv("EMU_HOST_RDSEED");

    if (env != NULL && strcmp(env, "0") == 0) {
        return false;
    }
    if (__get_cpuid_count(7u, 0u, &a, &b, &c, &d) == 0) {
        return false;
    }
    return ((b >> 18) & 1u) != 0u;
}
#endif

static emu_entropy_t host_entropy_getrandom(uint16_t *out)
{
    uint16_t v;
    const ssize_t n = getrandom(&v, sizeof(v), GRND_NONBLOCK);

    if (n == (ssize_t)sizeof(v)) {
        *out = v;
        return EMU_ENTROPY_OK;
    }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        return EMU_ENTROPY_WAIT;
    }
    return EMU_ENTROPY_DEAD;
}

emu_entropy_fn board_entropy_source(void)
{
#if defined(__x86_64__) || defined(__i386__)
    if (host_has_rdseed()) {
        return host_entropy_rdseed;
    }
#endif
    return host_entropy_getrandom;
}

/*
 * How fast the guest is going, on one line that rewrites itself.
 *
 * **\r and never \n**, so a long run leaves one line rather than a
 * screenful -- and on *stderr*, so a guest's own output on stdout stays
 * clean and a redirected run is unaffected.
 *
 * Only when stderr is a terminal. A pipe or a file has no cursor to
 * return to, so the carriage returns would accumulate as one enormous
 * line; and a build log full of progress meters is the thing nobody
 * reads. --quiet turns it off explicitly, on the same reasoning that
 * already suppresses the exit summary.
 *
 * The rate is measured over the interval rather than since the start:
 * what a reader wants to know is whether it is going faster or slower
 * *now* -- a JIT warming up, a guest entering a different phase -- and
 * a running average hides exactly that.
 */
static bool g_rate_on;
static bool g_rate_printed;
static uint64_t g_rate_last_us;
static uint64_t g_rate_last_retired;
static host_perf_sample_t g_rate_prev;

/* The line is left open, so something has to close it before anything
 * else prints -- otherwise the exit summary lands on top of it. */
/*
 * The whole run, once, at the end.
 *
 * The live line samples an interval and says nothing about a guest that
 * finishes inside one -- CoreMark and Dhrystone retire their whole
 * workload in well under half a second, so every short guest reported
 * nothing at all. This is the average over everything, which is also
 * the figure worth quoting: an interval sample catches whatever phase
 * the guest happened to be in.
 */
static uint64_t g_rate_start_us;
static uint64_t g_rate_total;
static host_perf_sample_t g_rate_first;

static void rate_finish(void)
{
    if (g_rate_printed) {
        (void)fputc('\n', stderr);
        g_rate_printed = false;
    }

    if (g_rate_on && g_rate_total > 0u) {
        const uint64_t dt = board_time_now() - g_rate_start_us;
        host_perf_sample_t now;
        double mips;

        if (dt == 0u) {
            return;
        }

        host_perf_read(&now);
        mips = (double)g_rate_total / (double)dt;

        (void)fprintf(stderr, "  run total: %.1f M/s guest", mips);
        if (host_perf_have_insns()) {
            const double h =
                (double)(now.insns - g_rate_first.insns) / (double)dt;

            (void)fprintf(stderr, ", %.1f M/s host, ratio %.2f", h,
                          (mips > 0.0) ? h / mips : 0.0);
        }
        (void)fprintf(stderr, "  (%llu instructions in %.2f s)\n",
                      (unsigned long long)g_rate_total,
                      (double)dt / 1000000.0);
    }
}

void host_rate_init(bool quiet, bool force)
{
    /*
     * A terminal gets it automatically; --rate asks for it anyway.
     * Without the flag a redirected run gets no trace at all, which
     * meant measuring anything needed a pty -- and needing a trick to
     * see your own numbers is the same as not having them.
     *
     * --quiet still wins: it is the switch that means "no commentary".
     */
    g_rate_on = !quiet && (force || isatty(fileno(stderr)) != 0);
    g_rate_last_us = board_time_now();
    g_rate_last_retired = 0u;
    /*
     * Only when the line will be shown. Opening the counters otherwise
     * costs two file descriptors and, on a machine that denies them,
     * prints an explanation of a feature nobody asked for -- which on a
     * redirected run is noise in someone's log.
     */
    g_rate_start_us = g_rate_last_us;
    g_rate_total = 0u;
    if (g_rate_on) {
        host_perf_init();
        host_perf_read(&g_rate_prev);
        g_rate_first = g_rate_prev;
    }
    if (g_rate_on) {
        (void)atexit(rate_finish);
    }
}

/*
 * A count with thousands separators. Written out rather than left to
 * the locale, because a run under LC_ALL=C would silently lose them and
 * a nine-digit number without grouping is unreadable at a glance --
 * which is the whole reason this line exists.
 */
static const char *grouped(uint64_t v, char *buf, size_t n)
{
    char raw[24];
    int len;
    size_t out = 0u;
    int i;

    len = snprintf(raw, sizeof(raw), "%llu", (unsigned long long)v);
    if (len < 0) {
        return "?";
    }

    for (i = 0; i < len; i++) {
        if (i > 0 && ((len - i) % 3) == 0 && out + 1u < n) {
            buf[out++] = ',';
        }
        if (out + 1u < n) {
            buf[out++] = raw[i];
        }
    }
    buf[out] = '\0';
    return buf;
}

static void rate_report(uint64_t retired_total, uint64_t now_us)
{
    /*
     * Twice a second. Often enough to watch, rare enough that the
     * printing itself is not part of what is being measured -- this is
     * called once per run slice, which is thousands of times a second.
     */
    const uint64_t interval_us = 500000u;
    uint64_t dt;
    uint64_t dn;
    double mips;


    /*
     * Before the interval test, so the end-of-run average counts every
     * slice rather than only the sampled ones -- which for a guest that
     * finishes inside one interval is all of them.
     */
    g_rate_total = retired_total;

    dt = now_us - g_rate_last_us;
    if (dt < interval_us) {
        return;
    }

    dn = retired_total - g_rate_last_retired;
    g_rate_last_us = now_us;
    g_rate_last_retired = retired_total;

    /* instructions per microsecond is already millions per second. */
    mips = (double)dn / (double)dt;

    {
        host_perf_sample_t now;
        double host_mips;
        double cyc_mps;
        double br_mps;
        double miss_mps;
        emu_jit_stats_t js;
        char hbuf[16];
        char rbuf[16];
        char cbuf[16];
        char cgbuf[16];
        char bbuf[16];
        char mbuf[16];
        char gbuf[32];

        host_perf_read(&now);

        host_mips = (double)(now.insns - g_rate_prev.insns) / (double)dt;
        cyc_mps = (double)(now.cycles - g_rate_prev.cycles) / (double)dt;
        br_mps = (double)(now.branches - g_rate_prev.branches) / (double)dt;
        miss_mps =
            (double)(now.branch_misses - g_rate_prev.branch_misses) /
            (double)dt;
        g_rate_prev = now;

        /*
         * A dash for anything whose counter is absent, and for anything
         * derived from one.
         *
         * Zero is a measurement. "The host executed no instructions" and
         * "no branch was taken" are readings that cannot be true, so
         * printing them would be the instrument lying rather than
         * declining -- and a *ratio* computed from an absent counter is
         * worse still, because it looks like the answer to the question
         * the line exists to ask.
         */
        if (host_perf_have_insns()) {
            (void)snprintf(hbuf, sizeof(hbuf), "%6.1f", host_mips);
            (void)snprintf(rbuf, sizeof(rbuf), "%5.2f",
                           (mips > 0.0) ? host_mips / mips : 0.0);
        } else {
            (void)snprintf(hbuf, sizeof(hbuf), "%6s", "-");
            (void)snprintf(rbuf, sizeof(rbuf), "%5s", "-");
        }

        /*
         * Cycles are shown again now that there is something to divide
         * them by, and the `t` still marks the time-stamp fallback --
         * which ticks at a fixed rate, so cycles-per-guest computed
         * from it is really microseconds per guest instruction wearing
         * a different name.
         */
        if (host_perf_have_cycles()) {
            (void)snprintf(cbuf, sizeof(cbuf), "%6.1f%s", cyc_mps,
                           host_perf_cycles_are_tsc() ? "t" : "");
            (void)snprintf(cgbuf, sizeof(cgbuf), "%5.2f",
                           (mips > 0.0) ? cyc_mps / mips : 0.0);
        } else {
            (void)snprintf(cbuf, sizeof(cbuf), "%6s", "-");
            (void)snprintf(cgbuf, sizeof(cgbuf), "%5s", "-");
        }

        if (host_perf_have_branches()) {
            (void)snprintf(bbuf, sizeof(bbuf), "%6.1f", br_mps);
            (void)snprintf(mbuf, sizeof(mbuf), "%5.2f", miss_mps);
        } else {
            (void)snprintf(bbuf, sizeof(bbuf), "%6s", "-");
            (void)snprintf(mbuf, sizeof(mbuf), "%5s", "-");
        }

        emu_jit_get_stats(&js);

        /*
         * Rates first, then what they divide into, then the JIT's own
         * bookkeeping. `ratio` and `c/g` are the two derived numbers and
         * they answer different questions: ratio is how many host
         * instructions a guest instruction costs -- the translation's
         * quality -- while c/g is how many cycles, which is the same
         * thing plus whatever the host is stalling on.
         */
        if (!g_rate_on) {
            return;
        }

        (void)fprintf(stderr,
                      "\r  guest %6.1f  host %s  ratio %s  cyc %s  c/g %s  "
                      "br %s  miss %s M/s | jit %4u blk %4u built %5u KiB "
                      "%s exec ",
                      mips, hbuf, rbuf, cbuf, cgbuf, bbuf, mbuf, js.blocks,
                      js.translations, (unsigned)(js.code_used / 1024u),
                      grouped(js.block_entries, gbuf, sizeof(gbuf)));
        (void)fflush(stderr);
        g_rate_printed = true;
    }
}

static void advance_guest_time(emu_system_t *sys, uint64_t retired_total,
                               uint32_t did)
{
    const uint64_t now = board_time_now();

    (void)did;

    rate_report(retired_total, now);

    if (sys->ops->set_time != NULL) {
        sys->ops->set_time(sys->core[0].cpu, now);
    }
}

/*
 * What this platform adds to a guest's address space beyond the four
 * every platform has -- see emu_board.h.
 *
 * A board's is its passthrough windows onto real peripherals. A host has
 * no peripherals, so this is plain RAM standing in for them: a guest
 * driver written against the STM32 reference manual runs here and reads
 * back what it wrote, which is enough to exercise everything except the
 * hardware itself.
 */

/*
 * One window, and it is the other kind: memory the emulator owns, where a
 * board's entries are passthrough onto real hardware. A host has no
 * peripherals to identity-map, so a guest driver poking at the window
 * reads and writes a buffer -- which is enough to exercise the driver's
 * code paths and is exactly not enough to be a peripheral.
 *
 * Not const, because g_periph is allocated in board_init.
 */
static board_region_t g_regions[1];

const board_region_t *board_regions(unsigned *count)
{
    g_regions[0] = (board_region_t){
        .name = "periph-sim",
        .base = EMU_GUEST_PERIPH_BASE,
        .size = PERIPH_SIM_SIZE,
        .perm = EMU_PERM_RW,
        .host = g_periph,
    };
    *count = 1u;
    return g_regions;
}

/*
 * The image and RAM extents the shared builder reads. Mutable here for
 * the same reason as on a board: an image arriving over TFTP replaces
 * them and the address space is rebuilt around the new numbers.
 */
const uint8_t *board_img = NULL;
uint32_t board_img_size = 0u;
uint8_t *board_ram = NULL;
uint32_t board_ram_size = 0u;

/* ------------------------------------------------------------------ */
/* The two ends of a run -- see emu_board.h                            */
/* ------------------------------------------------------------------ */

/*
 * A runner's "hardware": the command line, the file it names, and RAM
 * from malloc.
 *
 * That is the whole of what makes this a different platform rather than a
 * different program. A board brings up clocks and a UART and has its
 * image linked in; this brings up a heap and a pty and is told where to
 * find one. Everything after is the same sequence, in emu_main.c.
 */
static emu_args_t g_opt;

bool board_machine_io(emu_machine_io_t *io)
{
    g_fb.bytes = EMU_MACHINE_PICTURE; /* what there is, for a display of its own */
    g_fb.refresh = 0u; /* which the machine shows */
    return host_machine_io(&g_opt, io);
}

void host_fb_dump(void)
{
    const emu_fb_frame_t *const f = &g_last_frame;
    static bool done;
    FILE *out;

    if (g_opt.fb_dump == NULL || done) {
        return;
    }
    done = true;
    if (g_fb.refresh != 0u) {
        emu_fb_show(&g_fb); /* as it is now, and not as at the last one */
    }
    if (g_frames == 0u || f->pixels == NULL) {
        fprintf(stderr, "emu: --fb-dump: the guest presented no frame\n");
        return;
    }
    out = fopen(g_opt.fb_dump, "wb");
    if (out == NULL) {
        fprintf(stderr, "emu: --fb-dump: cannot write %s\n", g_opt.fb_dump);
        return;
    }
    fprintf(out, "P6\n%u %u\n255\n", (unsigned)f->width, (unsigned)f->height);
    for (uint32_t y = 0u; y < f->height; y++) {
        const uint8_t *const row = (const uint8_t *)f->pixels + y * f->stride;

        for (uint32_t x = 0u; x < f->width; x++) {
            uint32_t rgb;
            uint8_t px[3];

            if (f->format == EMU_FB_FMT_IDX8) {
                rgb = (f->palette != NULL) ? f->palette[row[x]] : 0u;
            } else {
                memcpy(&rgb, row + 4u * x, 4u); /* XRGB8888, host order */
            }
            px[0] = (uint8_t)(rgb >> 16);
            px[1] = (uint8_t)(rgb >> 8);
            px[2] = (uint8_t)rgb;
            (void)fwrite(px, 1u, 3u, out);
        }
    }
    (void)fclose(out);
    fprintf(stderr, "emu: --fb-dump: %llu frames presented; the last, %ux%u, "
                    "in %s\n",
            (unsigned long long)g_frames, (unsigned)f->width,
            (unsigned)f->height, g_opt.fb_dump);
}

/*
 * The real command line, which is what a hosted platform has.
 * emu_main.c parses it and hands the result back through board_init.
 */
char *const *board_argv(int *argc)
{
    (void)argc;
    return NULL;
}

/*
 * Bring this "board" up: a heap, an image read from the file the command
 * line names, and a pty if a link was asked for.
 *
 * The rest of what used to be here is emu_main's now -- the frontend,
 * which is chosen the same way from any image; the banner; the handover.
 * Choosing the frontend in particular had drifted: this file had the full
 * three-way choice and a board had emu_frontend_default(), so a board
 * could not honour a --frontend its own board_argv named.
 */
bool board_init(const emu_args_t *args, emu_session_cfg_t *cfg,
                emu_run_env_t *env)
{
    g_opt = *args;
    /*
     * --timer-hz. The shared parser stores it in emu_args_t; from 4d69448
     * until this line nothing read it there, and the divisor stayed 1.
     */
    g_timer_div = (g_opt.timer_div != 0u) ? g_opt.timer_div : 1u;

    /*
     * **Where "an image is required" is enforced**, rather than in the
     * parser: a board's is linked in and its equivalent command line
     * names none, so a shared parser cannot insist. This is the one
     * caller that cannot proceed without a path.
     */
    if (g_opt.path == NULL) {
        emu_args_usage();
        return false;
    }
    if (!host_keys_start(g_opt.keys)) {
        return false;
    }

    size_t len = 0;
    uint8_t *const image = host_read_file(g_opt.path, &len);

    if (image == NULL) {
        return false;
    }

    /*
     * The device tree, if one was named. Read here beside the image
     * because both are files this platform knows how to open and the
     * session takes them as bytes -- src/emu/ has no filesystem.
     */
    if (g_opt.dtb_path != NULL) {
        size_t dlen = 0;
        uint8_t *const dtb = host_read_file(g_opt.dtb_path, &dlen);

        if (dtb == NULL) {
            free(image);
            return false;
        }
        g_dtb = dtb;
        g_dtb_size = (uint32_t)dlen;
    }

    g_ram = calloc(g_opt.ram_size, 1u);
    g_periph = calloc(PERIPH_SIM_SIZE, 1u);

    /*
     * The framebuffer is allocated whether or not a guest uses one, and
     * at the size the *largest* offered mode needs rather than the size
     * of the starting one. A guest that sets a bigger mode gets it; a
     * platform that allocated only for 320x200 would enumerate modes it
     * then refuses, which is a worse answer than not offering them.
     *
     * 5 MB on a host, for a machine's own display, which is nothing, and unconditional for the same
     * reason as before: a guest probing for a display should not get a
     * different answer depending on a flag nobody passed.
     */
    emu_input_init(&g_kbd, EMU_INPUT_ID_KEYBOARD);
    emu_input_init(&g_mouse, EMU_INPUT_ID_MOUSE);

    const uint32_t fb_bytes = emu_fb_max_bytes();

    g_fb_pixels = calloc(
        (fb_bytes > EMU_MACHINE_PICTURE) ? fb_bytes : EMU_MACHINE_PICTURE, 1u);
    if (g_fb_pixels != NULL) {
        /*
         * The geometry the run asked for, which defaults to the same
         * 1024x768 this file used to hardwire. The buffer above is
         * sized for the largest mode either way, so changing the
         * starting mode costs nothing and cannot make a later MODE_SET
         * fail.
         */
        g_fb_ready = emu_fb_init(&g_fb, g_opt.fb_width, g_opt.fb_height,
                                 (emu_fb_format_t)g_opt.fb_format, 0u,
                                 g_fb_pixels, EMU_GUEST_FB_PIXELS, fb_bytes,
                                 host_present, NULL);
        g_fb.refresh = g_opt.fb_refresh;
        g_fb.shown_at = board_cycles();
        g_keep_frame = g_opt.fb_dump != NULL;
        if (g_fb_ready && g_opt.fb_dump != NULL) {
            (void)atexit(host_fb_dump);
        }
    }

    if (g_ram == NULL || g_periph == NULL) {
        emu_console_printf("emu: cannot allocate guest memory\n");
        free(image);
        return false;
    }

    board_ram = g_ram;
    board_ram_size = g_opt.ram_size;
    emu_cycles_start(&g_time, board_cycles());

    /* Found, not installed -- emu_main calls emu_image_set. */
    cfg->image = image;
    cfg->image_size = (uint32_t)len;
    cfg->dtb = g_dtb;
    cfg->dtb_size = g_dtb_size;

    board_gdb_configure(g_opt.gdb_port);
    if (g_opt.pins_udp != NULL && !host_pins_open(g_opt.pins_udp)) {
        emu_console_printf("emu: --pins-udp %s: nowhere to send\n",
                           g_opt.pins_udp);
        free(image);
        return false;
    }
    cfg->ram_host = NULL;
    env->advance_time = advance_guest_time;
    env->enough = host_machine_enough;

    /*
     * The wire, before emu_main hands it to the IP stack. Opening it is
     * this platform's -- a pty, or a device named on the command line --
     * and the handover itself is not, so emu_board_link_start() is called
     * one layer up for both platforms.
     *
     * Not fatal if it fails: a runner that cannot get a pty is still a
     * runner, and saying so beats refusing to run the guest.
     */
#if EMU_NET && EMU_NET_ETHER
    host_ether_set_tap(g_opt.tap);
#endif
    if (g_opt.ppp) {
        char slave[64] = "";

        if (!board_console_open(g_opt.ppp_dev, slave, sizeof(slave))) {
            emu_console_printf("emu: --ppp: no serial device; continuing "
                               "without a network\n");
        } else {
            /* The line a script reads the device from, either link. */
#if defined(EMU_NET_LINK_PPP) && EMU_NET_LINK_PPP
            fprintf(stderr,
                    "emu: ppp on %s\n"
                    "emu:   scripts/ppp-host.sh %s\n",
                    slave, slave);
#else
            fprintf(stderr,
                    "emu: slip on %s\n"
                    "emu:   scripts/slip-tun.py %s --iface <tun>\n",
                    slave, slave);
#endif
        }
    }
    return true;
}

/* A process has no clocks to bring up. */
void board_early_init(void) {}

/*
 * A runner can simply stop: there is a shell to report to, and the
 * message has already gone to stderr. The board's version never returns.
 */
void board_fatal(int *status)
{
    *status = 1;
}

/*
 * No cycle counter worth quoting for the *ratio*.
 *
 * Returning 0 suppresses it rather than deriving one from a clock that
 * means something else -- board_cycles() here is wall time for lwIP, and
 * reporting that as "host cycles per guest instruction" gave 2.01 for a
 * board that spends 429.
 */
uint64_t board_perf_cycles(void)
{
    return 0u;
}

/*
 * A runner has a shell to return an exit status to, so it does not park
 * -- unless a link is up, in which case there may still be a client that
 * wants the report or means to push another image.
 *
 * The loop is emu_board_after_run's; this is the one bit the two
 * platforms disagreed about.
 */
bool board_parks_after_run(void)
{
    return false;
}

/*
 * A millisecond, inside the park loop.
 *
 * The board spins there because it has nothing else to do with the
 * cycles; a process on a shared machine does. lwIP's finest timeout is
 * coarser than this by orders of magnitude, and sleeping any longer would
 * slow the stack's clock the way __WFI did on the board.
 */
void board_idle(void)
{
    struct timespec ts = {0, 1000000L};

    (void)nanosleep(&ts, NULL);
}
