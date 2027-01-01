/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_args.c - see emu_args.h. The command line, and the file it names.
 */

#include "emu_args.h"
#include "emu_console.h"

#include "emu/emu_cpu.h"
#include "emu/emu_dev.h"
#include "emu/emu_jit.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Defaults that only this file and main() need agree on. */
#define DEFAULT_RAM_SIZE (1u << 20) /* 1 MiB */

/*
 * The framebuffer mode the device starts in. 1024x768 is what the
 * guests in this tree ask for; --fb picks another from the device's
 * table. See emu_args_t::fb_width.
 */
#define DEFAULT_FB_WIDTH 1024u
#define DEFAULT_FB_HEIGHT 768u

/*
 * Whether `--jit` means anything in this build.
 *
 * The host half of the question, and now the only half: whether the
 * *frontend* has a second backend is `ops->select_backend != NULL`, a
 * property answered at run time rather than a macro naming the frontends
 * that exist.
 */
#define EMU_JIT_SELECTABLE EMU_HAVE_JIT

/*
 * For the options whose field is 64-bit.
 *
 * **--max-insn is the one that needed it.** Its field has always been
 * uint64_t and it was parsed through a uint32_t, so any budget above
 * 4,294,967,295 was rejected as a *usage error* -- which prints the
 * help and looks like a typo in the command line. That ceiling is
 * exactly where the interesting work is: a Linux kernel needs more than
 * 3G instructions to reach init, so the first budget anyone would want
 * to raise it to is the first one the parser refuses.
 */
static bool parse_u64(const char *s, uint64_t *out)
{
    char *end = NULL;
    errno = 0;
    const unsigned long long v = strtoull(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

static bool parse_u32(const char *s, uint32_t *out)
{
    char *end = NULL;
    errno = 0;
    const unsigned long long v = strtoull(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0' || v > 0xFFFFFFFFull) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

/*
 * --fb WxH[xBPP][@HZ]. One option because a mode is one decision: a run
 * that set the width and forgot the height would get a mode the device does
 * not have.
 */
static bool parse_fb(const char *v, emu_args_t *opt)
{
    char *end = NULL;
    unsigned long bpp = 8u;
    unsigned long hz = 0u;
    unsigned long w;
    unsigned long h;

    w = strtoul(v, &end, 10);
    if (end == v || *end != 'x') {
        return false;
    }
    v = end + 1;
    h = strtoul(v, &end, 10);
    if (end == v) {
        return false;
    }
    if (*end == 'x') {
        v = end + 1;
        bpp = strtoul(v, &end, 10);
        if (end == v) {
            return false;
        }
    }
    if (*end == '@') {
        v = end + 1;
        hz = strtoul(v, &end, 10);
        if (end == v || hz == 0u || hz > EMU_FB_REFRESH_MAX) {
            return false;
        }
    }
    if (*end != '\0') {
        return false;
    }
    opt->fb_format = (bpp == 32u) ? EMU_FB_FMT_XRGB8888 : EMU_FB_FMT_IDX8;
    if ((bpp != 8u && bpp != 32u) ||
        !emu_fb_has_mode((uint32_t)w, (uint32_t)h,
                         (emu_fb_format_t)opt->fb_format)) {
        /*
         * Named, not just refused. "800x600 is not a mode" leaves the
         * reader guessing which ones are, and the list is short.
         */
        emu_console_printf("emu: --fb %lux%lux%lu is not a mode this device "
                           "has\n",
                           w, h, bpp);
        emu_console_puts("emu: try 640x480, 800x600 or 1024x768, any of them "
                         "x32, or 320x200 or 640x400\n");
        return false;
    }
    opt->fb_width = (uint32_t)w;
    opt->fb_height = (uint32_t)h;
    opt->fb_refresh = (uint32_t)hz;
    return true;
}

void emu_args_list_frontends(void)
{
    for (const emu_cpu_ops_t *const *p = emu_frontends; *p != NULL; p++) {
        emu_console_printf("%s%s", (p == emu_frontends) ? "" : ", ",
                           (*p)->name);
    }
}

/*
 * **One call per line, because emu_console_printf truncates at 192
 * bytes.**
 *
 * It formats into a fixed buffer -- a target has no heap and no stdio --
 * and vsnprintf then silently drops the rest. This usage text was a
 * single call of about 1400 bytes, so everything after `--load` was
 * invisible: `--ram`, `--jit`, `--gdb`, `--dump` all existed, all
 * worked, and none of them was ever printed. The tell was in the visible
 * part, reading "else the frv32" -- the sentence cut mid-word and the
 * frontend list from the *next* call landing against it.
 *
 * A table makes that structurally impossible rather than merely fixed:
 * no line here is close to the limit, and adding one cannot push another
 * out. Anything needing a run-time value is formatted on its own line.
 */
void emu_args_usage(void)
{
    static const char *const k_head[] = {
        "usage: emu [options] <image>",
        "",
        "  <image>              flat binary (preferred) or static ELF32",
        "",
        "  --frontend NAME      guest ISA (default: from the ELF header,",
        "                       else the first compiled in).",
    };
    static const char *const k_tail[] = {
        "  --entry ADDR         reset pc (default: load address, or the",
        "                       ELF entry point)",
        "  --dtb FILE           flattened device tree, placed at the top of",
        "                       RAM with its address in a1 (RISC-V) -- what",
        "                       OpenSBI and Linux read the machine out of",
        "  --rate               show the performance trace even when stderr",
        "                       is not a terminal. It is shown anyway on a",
        "                       terminal; a whole-run average is printed at",
        "                       exit either way.",
        "  --disk FILE          a disk image on virtio-blk, read-write; for",
        "                       an Atari TT or Falcon, or an Amiga 600, 1200,",
        "                       3000 or 4000, its own hard disk.",
        "  --disk-ro FILE       the same, but the file is never written.",
        "  --floppy FILE|DIR    a disk, .ST, .STX or .MSA, in an Atari ST's",
        "                       drive A, or .ADF in an Amiga's drive 0.",
        "                       Given again, a disk to change it for: Page",
        "                       Down in the window is the next, Page Up the",
        "                       one before. A directory is all the disks in",
        "                       it, by name. A .ST and a .ADF are written;",
        "                       a .STX and a .MSA never are, but a copy.",
        "  --floppy-b FILE      the same, in drive B",
        "  --floppy-ro          none of them can be written",
        "  --machine OPTIONS    that machine's own, as key=value,key: see",
        "                       docs/frontend/atarist.md and amiga.md.",
        "                       monitor=mono is an Atari's high resolution",
        "  --part NAME          the microcontroller the core is in, for what",
        "                       is the part's: rp2350, whose attribution",
        "                       unit is beside an armv8m-tz's own",
        "  --warp               as fast as it goes, not at its own speed,",
        "                       without a window's keys or sound",
        "  --keys LIST          FRAME:WHAT,... done for it, for a test: a",
        "                       KEY typed, KEY+ held, KEY- let go, click,",
        "                       rclick, @XxY, the mouse moved by that, or",
        "                       quit, with that frame for --fb-dump",
        "  --audio-dump FILE    write its sound as a .WAV",
        "  --net BACKEND        a virtio network interface. 'loop' hands",
        "                       every frame back to the guest and needs no",
        "                       host setup; 'tap:NAME' attaches to a tap",
        "                       that already exists; 'link' is a second",
        "                       station on the emulator's own network,",
        "                       where that is Ethernet or USB.",
        "  --usb PORT[:full]    a virtio USB device's controller, for a",
        "                       guest that is the device: on this port of",
        "                       localhost by USB/IP ('usbip attach -r",
        "                       localhost -b 1-1'), at 480 Mb/s or 12.",
        "  --virtio-console     a virtio console beside the NS16550.",
        "  --virtio-input       present a virtio keyboard and mouse, for an",
        "                       OS driver to bind to. The simple polled",
        "                       devices stay; both see the same events.",
        "  --supervisor         the guest's OS runs in S-mode (Linux under",
        "                       OpenSBI). Routes external interrupts there",
        "                       instead of to M-mode; without it a driver",
        "                       waits for ever on a completed queue.",
        "  --9p [TAG:]DIR       share a host directory over virtio-9p; the",
        "                       guest mounts it with",
        "                         mount -t 9p -o trans=virtio,version=9p2000.L",
        "                                     TAG /mnt   (TAG defaults to host)",
        "  --max-insn N         stop after N instructions (0 = unlimited)",
        "  --nmi-at N           assert the NMI pin once N have retired",
        "  --timer-hz N         divide the guest's clock by N: 1, the",
        "                       default, is the wall clock; 6 suits DOOM",
        "  --quantum N          instructions per core per round;",
        "                       1 is instruction-interleaved lockstep",
        "  --cores N            N cores, where the frontend has them: RV32's",
        "                       harts and the Cortex-M's start with one",
        "  --serial             run a multicore guest's cores one after",
        "                       another on one thread: reproducible, where",
        "                       an SMP host otherwise runs them in parallel",
#if EMU_JIT_SELECTABLE
        "  --jit                use the JIT backend, not the interpreter",
        "  --jit-hot N          once the code buffer has compacted, translate",
        "                       a pc only after N misses; until then interpret",
        "  --jit-thrash N       interpret a pc once its block has been",
        "                       evicted N times; 0 never gives up",
#endif
        "  --gdb [port]         serve a gdb stub on localhost (default 1234)",
        "  --swo PORT|FILE      the part's trace pin, on a port of localhost or",
        "                       in a file (ARMv7-M; docs/trace.md)",
        "  --trace-port PORT|FILE  the same of its parallel trace port",
        "  --pins-udp HOST:PORT report what the guest's part puts on its",
        "                       pins, a datagram a change (docs/network.md)",
#if EMU_NET && EMU_NET_ETHER
        "  --tap NAME           the IP stack a board runs -- telnet, TFTP",
        "                       and gdb -- on this TAP device",
#elif EMU_NET
        "  --ppp[=DEV]          the IP stack a board runs -- telnet, TFTP",
        "                       and gdb -- over a new pty, or DEV",
#endif
        "  --quiet              suppress the exit summary",
        "  --dump               dump register state on exit",
    };

    for (unsigned i = 0; i < sizeof(k_head) / sizeof(k_head[0]); i++) {
        emu_console_printf("%s\n", k_head[i]);
    }
    emu_console_printf("                       This build has: ");
    emu_args_list_frontends();
    emu_console_printf("\n");

    emu_console_printf("  --load ADDR          load address for a flat "
                       "binary (default: the flash window,\n"
                       "                       0x%08x, or 0x08000000 for "
                       "a Cortex-M); one linked\n",
                       (unsigned)EMU_GUEST_ROM_BASE);
    emu_console_printf("                       for RAM wants 0x%08x "
                       "(0x20000000 for a Cortex-M)\n",
                       (unsigned)EMU_GUEST_RAM_BASE);
    emu_console_printf("  --ram BYTES          guest RAM size (default %u)\n",
                       (unsigned)DEFAULT_RAM_SIZE);
    emu_console_printf("  --ram-base ADDR      where it is, for a guest linked "
                       "elsewhere than the\n"
                       "                       frontend has it\n");
    emu_console_printf("  --fb WxH[x32][@HZ]   framebuffer mode at reset "
                       "(default %ux%u); one of\n",
                       (unsigned)DEFAULT_FB_WIDTH,
                       (unsigned)DEFAULT_FB_HEIGHT);
    emu_console_printf("                       320x200, 640x400, 640x480, "
                       "800x600, 1024x768,\n");
    emu_console_printf("                       the last three with 32 bits a "
                       "pixel too; @60 shows it\n");
    emu_console_printf("                       60 times a second, for a guest "
                       "that never asks\n");
    emu_console_printf("  --fb-dump FILE       write the last frame presented "
                       "as a PPM at exit\n");

    for (unsigned i = 0; i < sizeof(k_tail) / sizeof(k_tail[0]); i++) {
        emu_console_printf("%s\n", k_tail[i]);
    }
    emu_console_printf("  (--quantum default %u, or %u when an SMP host "
                       "runs the cores in parallel)\n",
                       (unsigned)EMU_DEFAULT_BUDGET,
                       (unsigned)EMU_PARALLEL_BUDGET);
}

bool emu_args_parse(int argc, char **argv, emu_args_t *opt, int *status)
{
    *status = 0;
    memset(opt, 0, sizeof(*opt));
    opt->load_addr = 0u; /* the frontend's image base: emu_session */
    opt->ram_size = DEFAULT_RAM_SIZE;
    opt->fb_width = DEFAULT_FB_WIDTH;
    opt->fb_height = DEFAULT_FB_HEIGHT;
    opt->timer_div = 1u;
    opt->trace_count = 64u;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            emu_args_usage();
            return false;
        }
        if (strcmp(a, "--quiet") == 0) {
            opt->quiet = true;
            continue;
        }
        if (strcmp(a, "--dump") == 0) {
            opt->dump = true;
            continue;
        }
        if (strcmp(a, "--serial") == 0) {
            opt->serial = true;
            continue;
        }
        if (strcmp(a, "--floppy-ro") == 0) {
            opt->floppy_ro = true;
            continue;
        }
        if (strcmp(a, "--warp") == 0) {
            opt->warp = true;
            continue;
        }

        if (i + 1 < argc) {
            if (strcmp(a, "--frontend") == 0) {
                opt->frontend = argv[++i];
                continue;
            }
            if (strcmp(a, "--load") == 0) {
                if (!parse_u32(argv[++i], &opt->load_addr)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--entry") == 0) {
                if (!parse_u32(argv[++i], &opt->entry)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--dtb") == 0) {
                if (argv[++i] == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                opt->dtb_path = argv[i];
                continue;
            }
            if (strcmp(a, "--rate") == 0) {
                opt->rate = true;
                continue;
            }
            if (strcmp(a, "--disk") == 0 || strcmp(a, "--disk-ro") == 0) {
                if (argv[++i] == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                opt->disk_path = argv[i];
                opt->disk_ro = (strcmp(a, "--disk-ro") == 0);
                continue;
            }
            if (strcmp(a, "--floppy") == 0) {
                if (opt->floppies == EMU_ARGS_DISKS) {
                    emu_console_printf("emu: %u disks are the most\n",
                                       EMU_ARGS_DISKS);
                    *status = 2;
                    return false;
                }
                opt->floppy[opt->floppies++] = argv[++i];
                continue;
            }
            if (strcmp(a, "--floppy-b") == 0) {
                opt->floppy_b = argv[++i];
                continue;
            }
            if (strcmp(a, "--keys") == 0) {
                opt->keys = argv[++i];
                continue;
            }
            if (strcmp(a, "--audio-dump") == 0) {
                opt->audio_dump = argv[++i];
                continue;
            }
            if (strcmp(a, "--machine") == 0) {
                opt->machine = argv[++i];
                continue;
            }
            if (strcmp(a, "--part") == 0) {
                opt->part = argv[++i];
                continue;
            }
            if (strcmp(a, "--net") == 0) {
                if (argv[++i] == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                opt->net_spec = argv[i];
                continue;
            }
            if (strcmp(a, "--usb") == 0) {
                if (argv[++i] == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                opt->usb_spec = argv[i];
                continue;
            }
            if (strcmp(a, "--virtio-console") == 0) {
                opt->virtio_console = true;
                continue;
            }
            if (strcmp(a, "--virtio-input") == 0) {
                opt->virtio_input = true;
                continue;
            }
            if (strcmp(a, "--supervisor") == 0) {
                opt->supervisor = true;
                continue;
            }
            if (strcmp(a, "--9p") == 0) {
                if (argv[++i] == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                /*
                 * `tag:dir`, or just `dir` with a default tag. The tag
                 * is what `mount -t 9p` names, so it has to be
                 * settable -- a device tree written elsewhere will have
                 * picked one.
                 */
                {
                    const char *const colon = strchr(argv[i], ':');

                    if (colon != NULL && colon != argv[i]) {
                        static char tagbuf[64];
                        const size_t n = (size_t)(colon - argv[i]);

                        if (n >= sizeof(tagbuf)) {
                            emu_args_usage();
                            *status = 2;
                            return false;
                        }
                        memcpy(tagbuf, argv[i], n);
                        tagbuf[n] = '\0';
                        opt->p9_tag = tagbuf;
                        opt->p9_root = colon + 1;
                    } else {
                        opt->p9_tag = "host";
                        opt->p9_root = argv[i];
                    }
                }
                continue;
            }
            if (strcmp(a, "--ram-base") == 0) {
                if (!parse_u32(argv[++i], &opt->ram_base)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--ram") == 0) {
                if (!parse_u32(argv[++i], &opt->ram_size)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--fb") == 0) {
                if (!parse_fb(argv[++i], opt)) {
                    emu_console_printf("emu: --fb is WxH, WxHx32, and either "
                                       "with @HZ, up to %u\n",
                                       EMU_FB_REFRESH_MAX);
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--fb-dump") == 0) {
                opt->fb_dump = argv[++i];
                if (opt->fb_dump == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--swo") == 0 || strcmp(a, "--trace-port") == 0) {
                opt->trace_port = a[2] == 't';
                opt->swo = argv[++i];
                if (opt->swo == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--pins-udp") == 0) {
                opt->pins_udp = argv[++i];
                if (opt->pins_udp == NULL) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--max-insn") == 0) {
                if (!parse_u64(argv[++i], &opt->max_insn)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--nmi-at") == 0) {
                if (!parse_u64(argv[++i], &opt->nmi_at) || opt->nmi_at == 0u) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
#if EMU_NET && EMU_NET_ETHER
            if (strcmp(a, "--tap") == 0) {
                opt->tap = argv[++i];
                continue;
            }
#elif EMU_NET
            if (strcmp(a, "--ppp") == 0 || strncmp(a, "--ppp=", 6) == 0) {
                /*
                 * The same IP stack the board runs, over a pty instead of
                 * a UART -- or over an existing device, for a caller that
                 * has already arranged one end, named as `--ppp=DEV`.
                 *
                 * Not as a separate argument, which is what it was: an
                 * optional operand cannot be told from the image, so the
                 * documented `emu-host --ppp <guest>` took the guest for
                 * a device and printed the usage.
                 */
                opt->ppp = true;
                if (a[5] == '=') {
                    opt->ppp_dev = a + 6;
                }
                continue;
            }
#endif
            /*
             * Not inside an RV32 block, for the same reason --jit is not:
             * the stub is in emucore, the register layout comes from
             * ops->gdb_target, and every frontend that has one gets it.
             * Guarded on RV32 this option was *rejected outright* by a
             * G4MH-only build, whose gdb target description existed and
             * was unreachable -- the identical defect --jit had, in the
             * same file, left behind when that one was fixed.
             *
             * A frontend with no description is caught where the stub is
             * started, by name, rather than by the option not existing.
             */
            if (strcmp(a, "--gdb") == 0) {
                /* Port only; the stub listens on loopback. Waits for a
                 * client before the first instruction, because the whole
                 * guest is over in milliseconds otherwise. */
                opt->gdb_port = 1234;
                if (i + 1 < argc && argv[i + 1][0] != '-') {
                    uint32_t v;
                    if (!parse_u32(argv[++i], &v)) {
                        emu_args_usage();
                        *status = 2;
                        return false;
                    }
                    opt->gdb_port = (int)v;
                }
                continue;
            }
            /*
             * Not inside the RV32 block: both frontends have an x86-64
             * backend, and while this option was guarded on RV32 a
             * G4MH-only build rejected it outright -- so the only reachable
             * backend was whichever one the frontend happened to prefer.
             */
            if (strcmp(a, "--jit") == 0) {
#if EMU_JIT_SELECTABLE
                /*
                 * The whole reason the x86-64 backends exist: with this,
                 * the architecture suite and riscv-tests run against
                 * *translated* code -- coverage the Thumb-2 backend can
                 * only get by flashing a board.
                 */
                opt->want_jit = true;
#else
                emu_console_printf("emu: no JIT backend for this host\n");
                *status = 2;
                return false;
#endif
                continue;
            }
#if EMU_ENABLE_TRACE
            if (strcmp(a, "--trace-skip") == 0) {
                uint32_t v;
                if (!parse_u32(argv[++i], &v)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                opt->trace_skip = v;
                continue;
            }
            if (strcmp(a, "--trace-count") == 0) {
                uint32_t v;
                if (!parse_u32(argv[++i], &v)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                opt->trace_count = v;
                continue;
            }
#endif
            if (strcmp(a, "--timer-hz") == 0) {
                if (!parse_u32(argv[++i], &opt->timer_div)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--cores") == 0) {
                if (!parse_u32(argv[++i], &opt->cores) || opt->cores == 0u) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--quantum") == 0) {
                if (!parse_u32(argv[++i], &opt->quantum) ||
                    opt->quantum == 0u) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
#if EMU_JIT_SELECTABLE
            if (strcmp(a, "--jit-hot") == 0) {
                if (!parse_u32(argv[++i], &opt->jit_hot) ||
                    opt->jit_hot == 0u) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                continue;
            }
            if (strcmp(a, "--jit-thrash") == 0) {
                if (!parse_u32(argv[++i], &opt->jit_thrash)) {
                    emu_args_usage();
                    *status = 2;
                    return false;
                }
                opt->jit_thrash_set = true;
                continue;
            }
#endif
        }

        if (a[0] == '-') {
            emu_console_printf("emu: unknown option %s\n", a);
            emu_args_usage();
            *status = 2;
            return false;
        }
        if (opt->path != NULL) {
            emu_console_printf("emu: more than one image given\n");
            *status = 2;
            return false;
        }
        opt->path = a;
    }

    /*
     * **No "an image is required" check here**, though the host needs
     * one. A board's image is linked in, so its equivalent command line
     * names none, and a parser shared with it cannot insist. The host
     * enforces it where it reads the file -- the one caller that cannot
     * proceed without a path.
     */
    return true;
}
