/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_disk.c - files as disks (host_disk.h).
 *
 * The machine writes in memory (emu_media_t), so a file is mapped, and
 * what is written on it is in it without anything having to put it there,
 * whatever ends the run. A disk whose file is kept as it is starts as a
 * copy of it in memory, and has another file mapped over that copy, at the
 * same address, the first time the machine writes on it.
 */

#include "host_disk.h"

#include "host_msa.h"

#include "emu_console.h"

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
#include <unistd.h>

static const uint8_t k_pasti[4] = {'R', 'S', 'Y', '\0'};
static const uint8_t k_msa[2] = {0x0Eu, 0x0Fu};

static bool cannot(const char *what, const char *path, const char *why)
{
    fprintf(stderr, "emu: cannot %s %s: %s\n", what, path, why);
    return false;
}

const char *host_disk_name(const host_disk_t *d)
{
    const char *const slash = strrchr(d->path, '/');

    return (slash != NULL) ? slash + 1 : d->path;
}

/* The disk packed in the file's `n` bytes takes their place. */
static bool unpack(const char *path, emu_media_t *m)
{
    const char *why = NULL;
    const uint32_t size = host_msa_size(m->data, m->size, &why);
    uint8_t *p = NULL;

    if (size != 0u) {
        p = mmap(NULL, size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        why = (p == MAP_FAILED) ? strerror(errno)
                                : host_msa_unpack(m->data, m->size, p);
    }
    (void)munmap(m->data, m->size);
    m->data = p;
    m->size = size;
    return (why == NULL) || cannot("unpack", path, why);
}

/* The file `fd` is, where the disk is in memory: which stays where it was,
 * the machine having its address. */
static bool map_over(const host_disk_t *d, int fd)
{
    return mmap(d->media.data, d->media.size, PROT_READ | PROT_WRITE,
                MAP_FIXED | (d->media.read_only ? MAP_PRIVATE : MAP_SHARED), fd,
                0) != MAP_FAILED;
}

static void say(const host_disk_t *d, const char *what)
{
    emu_console_puts("emu: ");
    emu_console_puts(host_disk_name(d));
    emu_console_puts(what);
}

/* The disk as an earlier run left it, if one did. */
static bool as_left(host_disk_t *d)
{
    struct stat st;
    const int fd = open(d->beside, d->media.read_only ? O_RDONLY : O_RDWR);
    bool ok;

    if (fd < 0) {
        return errno == ENOENT || cannot("use", d->beside, strerror(errno));
    }
    if (fstat(fd, &st) != 0 || st.st_size != (off_t)d->media.size) {
        (void)close(fd);
        return cannot("use", d->beside, "it is not that disk, changed");
    }
    ok = map_over(d, fd) || cannot("map", d->beside, strerror(errno));
    (void)close(fd);
    if (ok) {
        d->kept = true;
        say(d, ", as it was left: .changed, beside it\n");
    }
    return ok;
}

static bool disk_open(const char *path, bool hard, bool read_only, host_disk_t *d)
{
    struct stat st;
    uint8_t magic[4] = {0u};
    bool packed;
    bool kept_apart;
    void *p;
    int fd = open(path, O_RDONLY);

    memset(d, 0, sizeof(*d));
    if (fd < 0) {
        return cannot("use", path, strerror(errno));
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > 0x7FFFFFFF || read(fd, magic, sizeof(magic)) < 0) {
        (void)close(fd);
        return cannot("use", path, "not a size a disk has");
    }
    packed = !hard && memcmp(magic, k_msa, sizeof(k_msa)) == 0;
    kept_apart =
        packed || (!hard && memcmp(magic, k_pasti, sizeof(k_pasti)) == 0);
    if (!kept_apart && !read_only) {
        (void)close(fd);
        fd = open(path, O_RDWR);
        if (fd < 0) {
            fprintf(stderr, "emu: cannot write %s: %s (%s reads it)\n", path,
                    strerror(errno), hard ? "--disk-ro" : "--floppy-ro");
            return false;
        }
    }
    p = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE,
             (kept_apart || read_only) ? MAP_PRIVATE : MAP_SHARED, fd, 0);
    (void)close(fd);
    if (p == MAP_FAILED) {
        return cannot("map", path, strerror(errno));
    }
    d->media.data = p;
    d->media.size = (uint32_t)st.st_size;
    d->media.read_only = read_only;
    d->path = strdup(path);
    if (d->path == NULL || (packed && !unpack(path, &d->media))) {
        return false;
    }
    if (kept_apart) {
        const size_t len = strlen(path) + sizeof(".changed");

        d->beside = malloc(len);
        if (d->beside == NULL) {
            return false;
        }
        (void)snprintf(d->beside, len, "%s.changed", path);
        return as_left(d);
    }
    return true;
}

bool host_disk_open(const char *path, bool read_only, host_disk_t *d)
{
    return disk_open(path, false, read_only, d);
}

bool host_disk_open_hard(const char *path, bool read_only, host_disk_t *d)
{
    return disk_open(path, true, read_only, d);
}

void host_disk_written(host_disk_t *d)
{
    uint32_t done = 0u;
    int fd;

    if (d->beside == NULL || d->kept) {
        return;
    }
    d->kept = true;
    fd = open(d->beside, O_RDWR | O_CREAT | O_EXCL, 0666);
    while (fd >= 0 && done < d->media.size) {
        const ssize_t n = write(fd, d->media.data + done, d->media.size - done);

        if (n <= 0 && errno != EINTR) {
            break;
        }
        done += (n > 0) ? (uint32_t)n : 0u;
    }
    if (fd < 0 || done != d->media.size || !map_over(d, fd)) {
        (void)cannot("keep what is written in", d->beside, strerror(errno));
        if (fd >= 0) {
            (void)unlink(d->beside);
        }
    } else {
        say(d, " is written on: kept in .changed, beside it\n");
    }
    if (fd >= 0) {
        (void)close(fd);
    }
}

/* ------------------------------------------------------------------ */
/* A directory of them                                                 */
/* ------------------------------------------------------------------ */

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
    return (*p != *q) ? (int)*p - (int)*q : strcmp((*a)->d_name, (*b)->d_name);
}

static int is_disk(const struct dirent *d)
{
    const char *const dot = strrchr(d->d_name, '.');

    return d->d_name[0] != '.' && dot != NULL &&
           (strcasecmp(dot, ".st") == 0 || strcasecmp(dot, ".stx") == 0 ||
            strcasecmp(dot, ".msa") == 0 || strcasecmp(dot, ".adf") == 0);
}

bool host_disk_each(const char *path, bool (*each)(const char *path))
{
    struct dirent **list = NULL;
    struct stat st;
    bool ok = true;
    int n;

    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return each(path);
    }
    n = scandir(path, &list, is_disk, by_number);
    if (n <= 0) {
        fprintf(stderr, "emu: no .st, .stx, .msa or .adf in %s\n", path);
        free(list);
        return false;
    }
    for (int i = 0; i < n; i++) {
        const size_t len = strlen(path) + strlen(list[i]->d_name) + 2u;
        char *const file = ok ? malloc(len) : NULL;

        ok = file != NULL;
        if (ok) {
            (void)snprintf(file, len, "%s/%s", path, list[i]->d_name);
            ok = each(file);
        }
        free(file);
        free(list[i]);
    }
    free(list);
    return ok;
}
