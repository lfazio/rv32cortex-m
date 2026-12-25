/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_disk.h - a file as a disk a machine can write on.
 *
 * What is written on a .ST is in the file, there being nothing else in it.
 * A .MSA is packed, and a .STX is a record of how a disk somebody owns was
 * read: those are kept as they are, and the disk as the machine left it is
 * a file beside, NAME.changed, made when it is first written on and used
 * from then on. Removing it is having the disk as it was.
 */
#ifndef HOST_DISK_H
#define HOST_DISK_H

#include "emu/emu_machine.h"

#include <stdbool.h>

typedef struct {
    emu_media_t media;
    char *path;
    char *beside; /* where what is written goes, if not in the file */
    bool kept; /* it is there, or could not be: nothing more to do */
} host_disk_t;

/* False, having said why, if that is not a disk that can be used so. */
bool host_disk_open(const char *path, bool read_only, host_disk_t *d);
/* A hard disk: its blocks and nothing else, whatever they begin with. */
bool host_disk_open_hard(const char *path, bool read_only, host_disk_t *d);

/* Its name, without the directories. */
const char *host_disk_name(const host_disk_t *d);

/* The machine is about to write on it. */
void host_disk_written(host_disk_t *d);

/* Each disk of a directory, in the order a person would put them, or the
 * one file `path` is; false as soon as `each` says so, or if there is
 * none. */
bool host_disk_each(const char *path, bool (*each)(const char *path));

#endif /* HOST_DISK_H */
