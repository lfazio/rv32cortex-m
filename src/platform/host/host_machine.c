/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_machine.c - the disks, the keys, the clock and the sound of a
 * frontend that is a whole machine.
 */

#include "host_machine.h"

#include "board.h"
#include "emu_board.h"
#include "emu_console.h"

#include "emu/emu_dev.h"
#include "emu/emu_virtio.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define AUDIO_HZ 48000u
#define KEY_PAGE_UP 104u
#define KEY_PAGE_DOWN 109u

static const emu_args_t *g_args;

/* ------------------------------------------------------------------ */
/* Disks                                                               */
/* ------------------------------------------------------------------ */

/* What drive A can be given, in turn: a directory may have more than there
 * are options for. */
#define DISKS 32u

static emu_media_t g_disk[DISKS];
static char *g_name[DISKS];
static unsigned g_disks;
static unsigned g_in; /* the one in the drive */
static bool g_change;

/* Pages of a file, so that what the machine writes on a disk is in the
 * file without anything having to put it there. Or of a copy of it, for a
 * disk that is not to be written -- and for a .STX, which is a record of
 * how a disk somebody owns was read, and is kept as it is. */
static bool map_disk(const char *path, bool read_only, emu_media_t *m)
{
    static const char k_pasti[4] = {'R', 'S', 'Y', '\0'};
    struct stat st;
    char magic[4] = {0};
    void *p;
    bool copy = read_only;
    int fd = open(path, O_RDONLY);

    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0 ||
        st.st_size > 0x7FFFFFFF || read(fd, magic, sizeof(magic)) < 0) {
        fprintf(stderr, "emu: cannot use %s as a disk: %s\n", path,
                (fd < 0) ? strerror(errno) : "not a size a disk has");
        if (fd >= 0) {
            (void)close(fd);
        }
        return false;
    }
    if (memcmp(magic, k_pasti, sizeof(magic)) == 0) {
        copy = true;
    }
    if (!copy) {
        (void)close(fd);
        fd = open(path, O_RDWR);
        if (fd < 0) {
            fprintf(stderr, "emu: cannot write %s: %s (--floppy-ro reads it)\n",
                    path, strerror(errno));
            return false;
        }
    }
    p = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE,
             copy ? MAP_PRIVATE : MAP_SHARED, fd, 0);
    (void)close(fd);
    if (p == MAP_FAILED) {
        fprintf(stderr, "emu: cannot map %s: %s\n", path, strerror(errno));
        return false;
    }
    m->data = p;
    m->size = (uint32_t)st.st_size;
    m->read_only = read_only;
    return true;
}

static void say_disk(unsigned i)
{
    const char *const name = strrchr(g_name[i], '/');

    emu_console_printf("emu: drive A: disk %u of %u, ", i + 1u, g_disks);
    emu_console_puts((name != NULL) ? name + 1 : g_name[i]);
    emu_console_puts("\n");
}

static void change_disk(int by)
{
    if (g_args == NULL || g_disks < 2u) {
        return;
    }
    g_in = (g_in + g_disks + (unsigned)by) % g_disks;
    g_change = true;
    say_disk(g_in);
}

static bool add_disk(const char *path, bool read_only)
{
    if (g_disks == DISKS) {
        fprintf(stderr, "emu: %u disks are the most; %s is one more\n", DISKS,
                path);
        return false;
    }
    if (!map_disk(path, read_only, &g_disk[g_disks])) {
        return false;
    }
    g_name[g_disks] = strdup(path);
    return g_name[g_disks] != NULL && ++g_disks != 0u;
}

/* As a person counts: "Disk 2" is before "Disk 10", whatever the case. */
static int by_number(const struct dirent **a, const struct dirent **b)
{
    const unsigned char *p = (const unsigned char *)(*a)->d_name;
    const unsigned char *q = (const unsigned char *)(*b)->d_name;

    while (*p != 0u && *q != 0u) {
        if (isdigit(*p) && isdigit(*q)) {
            char *pe;
            char *qe;
            const unsigned long long x = strtoull((const char *)p, &pe, 10);
            const unsigned long long y = strtoull((const char *)q, &qe, 10);

            if (x != y) {
                return (x < y) ? -1 : 1;
            }
            p = (const unsigned char *)pe;
            q = (const unsigned char *)qe;
        } else if (tolower(*p) != tolower(*q)) {
            return tolower(*p) - tolower(*q);
        } else {
            p++;
            q++;
        }
    }
    return (*p != *q) ? (int)*p - (int)*q
                      : strcmp((*a)->d_name, (*b)->d_name);
}

static int is_disk(const struct dirent *d)
{
    const char *const dot = strrchr(d->d_name, '.');

    return d->d_name[0] != '.' && dot != NULL &&
           (strcasecmp(dot, ".st") == 0 || strcasecmp(dot, ".stx") == 0);
}

/* A disk, or a directory: every disk in it, in the order of their names. */
static bool add_disks(const char *path, bool read_only)
{
    struct dirent **list = NULL;
    struct stat st;
    bool ok = true;
    int n;

    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return add_disk(path, read_only);
    }
    n = scandir(path, &list, is_disk, by_number);
    if (n <= 0) {
        fprintf(stderr, "emu: no .st or .stx in %s\n", path);
        free(list);
        return false;
    }
    for (int i = 0; i < n; i++) {
        const size_t len = strlen(path) + strlen(list[i]->d_name) + 2u;
        char *const file = ok ? malloc(len) : NULL;

        ok = file != NULL;
        if (ok) {
            (void)snprintf(file, len, "%s/%s", path, list[i]->d_name);
            ok = add_disk(file, read_only);
        }
        free(file);
        free(list[i]);
    }
    free(list);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Keys                                                                */
/* ------------------------------------------------------------------ */

void host_key(uint32_t code, bool down)
{
    if (g_args != NULL && (code == KEY_PAGE_UP || code == KEY_PAGE_DOWN)) {
        if (down) {
            change_disk((code == KEY_PAGE_DOWN) ? 1 : -1);
        }
        return;
    }
    emu_input_post(board_keyboard(), code, down ? 1u : 0u);
    /*
     * And the virtio keyboard, from the *same* converted code. One
     * conversion feeds both, so the two device families cannot disagree
     * about what a key is -- which they would the moment someone fixed a
     * mapping in one of two tables. A no-op when the device was not asked
     * for.
     */
    if (code < 256u) {
        emu_virtio_key_event(down, (uint16_t)code);
    }
}

/* A key's name in --keys: a letter, a digit, or one of these. */
static uint32_t key_named(const char *s, size_t n)
{
    static const char k_rows[] = "\0\0"
                                 "1234567890-=\0\0"
                                 "qwertyuiop[]\0\0"
                                 "asdfghjkl;'`\0\\"
                                 "zxcvbnm,./";
    static const struct {
        const char *name;
        uint16_t code;
    } k_names[] = {
        {"esc", 1u},
        {"backspace", 14u},
        {"tab", 15u},
        {"enter", 28u},
        {"ctrl", 29u},
        {"shift", 42u},
        {"alt", 56u},
        {"space", 57u},
        {"f1", 59u},
        {"f2", 60u},
        {"f3", 61u},
        {"f4", 62u},
        {"f5", 63u},
        {"f6", 64u},
        {"f7", 65u},
        {"f8", 66u},
        {"f9", 67u},
        {"f10", 68u},
        {"fire", 97u},
        {"up", 103u},
        {"pgup", 104u},
        {"left", 105u},
        {"right", 106u},
        {"down", 108u},
        {"pgdn", 109u},
        {"insert", 110u},
        {"delete", 111u},
        {"click", EMU_INPUT_BTN_LEFT},
        {"rclick", EMU_INPUT_BTN_RIGHT},
    };

    if (n == 1u) {
        for (uint32_t i = 2u; i < sizeof(k_rows) - 1u; i++) {
            if (k_rows[i] == s[0]) {
                return i;
            }
        }
    }
    for (size_t i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (strlen(k_names[i].name) == n &&
            memcmp(k_names[i].name, s, n) == 0) {
            return k_names[i].code;
        }
    }
    return 0u;
}

/*
 * --keys FRAME:WHAT,...: in order. A key alone, or a click, is held for
 * five frames, long enough for a game that looks at every other; KEY+ and
 * KEY- are its two halves; @XxY is the mouse moved by so many of the
 * window's pixels.
 */
typedef struct {
    uint64_t frame;
    uint32_t code; /* 0: the mouse moves */
    char how; /* '+', '-', or neither */
    int dx, dy;
} typed_t;

/* The next of them, and what follows it; NULL if that is not one. */
static const char *next_typed(const char *k, typed_t *t)
{
    char *end;
    size_t n;

    memset(t, 0, sizeof(*t));
    t->frame = strtoull(k, &end, 10);
    if (end == k || *end != ':') {
        return NULL;
    }
    k = end + 1;
    n = strcspn(k, ",");
    if (*k == '@') {
        int used = 0;

        if (sscanf(k, "@%dx%d%n", &t->dx, &t->dy, &used) != 2 ||
            (size_t)used != n) {
            return NULL;
        }
    } else {
        const size_t name =
            (n > 1u && (k[n - 1u] == '+' || k[n - 1u] == '-')) ? n - 1u : n;

        t->how = (name != n) ? k[name] : '\0';
        t->code = key_named(k, name);
        if (t->code == 0u) {
            return NULL;
        }
    }
    return k + n + ((k[n] == ',') ? 1u : 0u);
}

static const char *g_keys;
static uint32_t g_held;
static uint64_t g_release;

static bool keys_ok(const char *k)
{
    typed_t t;

    while (k != NULL && *k != '\0') {
        k = next_typed(k, &t);
    }
    return k != NULL;
}

static void press(uint32_t code, bool down)
{
    if (code == EMU_INPUT_BTN_LEFT || code == EMU_INPUT_BTN_RIGHT) {
        emu_input_post(board_mouse(), code, down ? 1u : 0u);
    } else {
        host_key(code, down);
    }
}

static void type_keys(uint64_t frame)
{
    if (g_held != 0u && frame >= g_release) {
        press(g_held, false);
        g_held = 0u;
    }
    while (g_keys != NULL && *g_keys != '\0' && g_held == 0u) {
        typed_t t;
        const char *const rest = next_typed(g_keys, &t);

        if (frame < t.frame) {
            return;
        }
        g_keys = rest;
        if (t.code == 0u) {
            emu_input_t *const m = board_mouse();

            /* past an edge it goes round, and is still so much travel */
            emu_input_motion(m, m->abs_x + (uint32_t)t.dx,
                             m->abs_y + (uint32_t)t.dy);
            continue;
        }
        press(t.code, t.how != '-');
        if (t.how == '\0') {
            g_held = t.code;
            g_release = frame + 5u;
        }
    }
}

/* Once a frame of the machine's. */
static bool new_disk(void *ctx, uint64_t frame, unsigned *drive,
                     emu_media_t *disk)
{
    (void)ctx;
    type_keys(frame);
    if (!g_change) {
        return false;
    }
    g_change = false;
    *drive = 0u;
    *disk = g_disk[g_in];
    return true;
}

/* ------------------------------------------------------------------ */
/* Sound                                                               */
/* ------------------------------------------------------------------ */

static FILE *g_wav;
static uint32_t g_wav_bytes;
static bool g_heard;

static void put_le(uint8_t *p, uint32_t v, unsigned n)
{
    for (unsigned i = 0u; i < n; i++) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}

static void wav_header(void)
{
    uint8_t h[44] = "RIFF....WAVEfmt ";

    put_le(&h[4], 36u + g_wav_bytes, 4u);
    put_le(&h[16], 16u, 4u);
    put_le(&h[20], 1u, 2u); /* PCM, two channels of 16 bits */
    put_le(&h[22], 2u, 2u);
    put_le(&h[24], AUDIO_HZ, 4u);
    put_le(&h[28], AUDIO_HZ * 4u, 4u);
    put_le(&h[32], 4u, 2u);
    put_le(&h[34], 16u, 2u);
    memcpy(&h[36], "data", 4u);
    put_le(&h[40], g_wav_bytes, 4u);
    (void)fwrite(h, 1u, sizeof(h), g_wav);
}

static void wav_close(void)
{
    if (g_wav != NULL) {
        rewind(g_wav);
        wav_header();
        (void)fclose(g_wav);
        g_wav = NULL;
    }
}

static void audio(void *ctx, const int16_t *pairs, uint32_t n)
{
    if (g_wav != NULL) {
        for (uint32_t i = 0u; i < 2u * n; i++) {
            uint8_t b[2];

            put_le(b, (uint16_t)pairs[i], 2u);
            (void)fwrite(b, 1u, 2u, g_wav);
        }
        g_wav_bytes += 4u * n;
    }
    if (g_heard) {
        host_audio_push(ctx, pairs, n);
    }
}

/* ------------------------------------------------------------------ */

/* To an hour, not for a while: FreeRTOS's tick is a signal a millisecond,
 * and each ends the wait it finds. */
static void machine_sleep(uint32_t us)
{
    struct timespec until;

    (void)clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += (time_t)(us / 1000000u);
    until.tv_nsec += (long)(us % 1000000u) * 1000L;
    if (until.tv_nsec >= 1000000000L) {
        until.tv_nsec -= 1000000000L;
        until.tv_sec++;
    }
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) ==
           EINTR) {
    }
}

bool host_machine_running(void)
{
    return g_args != NULL;
}

bool host_machine_io(const emu_args_t *args, emu_machine_io_t *io)
{
    const time_t now = time(NULL);
    struct tm tm;

    for (unsigned i = 0u; i < args->floppies; i++) {
        if (!add_disks(args->floppy[i], args->floppy_ro)) {
            return false;
        }
    }
    for (unsigned i = 0u; g_disks > 1u && i < g_disks; i++) {
        say_disk(i);
    }
    io->floppy[0] = g_disk[0];
    if (args->floppy_b != NULL &&
        !map_disk(args->floppy_b, args->floppy_ro, &io->floppy[1])) {
        return false;
    }
    if (args->keys != NULL && !keys_ok(args->keys)) {
        fprintf(stderr, "emu: --keys is FRAME:WHAT,... where WHAT is KEY, "
                        "KEY+, KEY-, click, "
                        "rclick or @XxY\n");
        return false;
    }
    g_keys = args->keys;
    g_args = args;
    io->new_disk = new_disk;

    if (args->audio_dump != NULL) {
        g_wav = fopen(args->audio_dump, "wb");
        if (g_wav == NULL) {
            fprintf(stderr, "emu: cannot write %s: %s\n", args->audio_dump,
                    strerror(errno));
            return false;
        }
        wav_header();
        (void)atexit(wav_close);
    }
    if (args->warp) {
        /* As fast as it goes, and so the same every time: no clock, and
         * fewer pictures, which cost a third of an idle desktop. */
        io->show_every = 8u;
    } else {
        io->sleep_us = machine_sleep;
        if (localtime_r(&now, &tm) != NULL) {
            io->wall_time = (uint64_t)((int64_t)now + tm.tm_gmtoff);
        }
        g_heard = host_audio_open(AUDIO_HZ);
        if (g_heard) {
            (void)atexit(host_audio_shutdown);
        }
    }
    if (g_wav != NULL || g_heard) {
        io->audio = audio;
        io->audio_hz = AUDIO_HZ;
    }
    return true;
}
