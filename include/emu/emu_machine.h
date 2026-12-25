/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_machine.h - what a platform lends a frontend that is a whole machine.
 *
 * Most guests here are programs for a board this project made up, whose
 * display and keyboard are its own devices, mapped by the platform where
 * its memory map says (emu_dev.h). An Atari ST is not: its screen is a
 * shifter reading the machine's own RAM, its keyboard a processor behind a
 * serial port, its disks behind a controller of 1985. Those devices are
 * the frontend's, as an interrupt controller is; what they need from
 * outside is what is listed here -- somewhere to show a picture, the keys
 * that were pressed, the bytes of a disk -- through
 * emu_cpu_ops_t::attach().
 *
 * Every member may be absent (NULL, or no bytes), and the machine then
 * runs without it, as it would with nothing plugged in.
 */
#ifndef EMU_MACHINE_H
#define EMU_MACHINE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct emu_fb;
struct emu_input;

/* A disk image, in memory, for as long as the machine runs. The machine
 * writes it in place; where those bytes go is the platform's business (the
 * host maps the file). */
typedef struct emu_media {
    uint8_t *data; /* NULL: nothing in the drive */
    uint32_t size;
    bool read_only;
} emu_media_t;

#define EMU_MACHINE_FLOPPIES 2u

/* The largest picture of any of them, in bytes: an Atari TT's 1280 by 960. */
#define EMU_MACHINE_PICTURE (1280u * 960u * 4u)

typedef struct emu_machine_io {
    /* A picture is drawn in `pixels` and shown by `present`; the rest of
     * the device -- its modes and its registers -- is not used. */
    struct emu_fb *display;
    uint32_t show_every; /* one frame in so many; 0 is 1 */
    struct emu_input *keyboard;
    struct emu_input *mouse;

    emu_media_t floppy[EMU_MACHINE_FLOPPIES];
    emu_media_t disk; /* its hard disk, which stays */

    /*
     * Once a frame, with the number of it: whether a disk is being put in
     * a drive, and which in which. No bytes is a drive emptied. It is also
     * the platform's turn, on a run with no clock but the machine's own.
     */
    bool (*new_disk)(void *ctx, uint64_t frame, unsigned *drive, emu_media_t *disk);
    /* The machine is about to write on this disk, for the first time since
     * it was put in: the platform may have a place to make for it. */
    void (*disk_written)(void *ctx, const emu_media_t *disk);
    void *disk_ctx;

    /* Sound as it is made: `n` pairs of samples, left and right, at
     * audio_hz. */
    void (*audio)(void *ctx, const int16_t *pairs, uint32_t n);
    void *audio_ctx;
    uint32_t audio_hz;

    /* The machine's serial port. rx returns -1 when nothing arrived. */
    void (*serial_tx)(void *ctx, uint8_t byte);
    int (*serial_rx)(void *ctx);
    void *serial_ctx;

    /*
     * Do nothing for this long. A machine with a clock of its own keeps to
     * the wall's by calling it when it is ahead; without it, it runs as
     * fast as it can, which is what a test wants.
     */
    void (*sleep_us)(uint32_t us);

    /* Seconds since 1970, local time, for the machine's calendar; 0 if the
     * platform has none. */
    uint64_t wall_time;

    /* The run's --machine text, "key=value,key", or NULL. */
    const char *options;
} emu_machine_io_t;

/*
 * Whether `options` has `key`, and its value -- up to the comma, copied
 * into `value`, empty for a key alone. For attach().
 */
bool emu_machine_option(const char *options, const char *key, char *value,
                        uint32_t size);

#ifdef __cplusplus
}
#endif

#endif /* EMU_MACHINE_H */
