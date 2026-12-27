/* SPDX-License-Identifier: Apache-2.0 */
/*
 * host_machine.h - what this runner lends a frontend that is a whole
 * machine (emu/emu_machine.h), and the two paths its keys come by.
 */
#ifndef HOST_MACHINE_H
#define HOST_MACHINE_H

#include "emu_args.h"

#include "emu/emu_machine.h"

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

/* The disks, the clock, the keys and the sound the command line asks for.
 * False, having said why, if a disk cannot be had. */
bool host_machine_io(const emu_args_t *args, emu_machine_io_t *io);

/* Whether there is one: its window grabs the mouse. */
bool host_machine_running(void);

/* --keys, for any guest there is a picture of: false, having said why, if
 * that is not a list of them. */
bool host_keys_start(const char *keys);

/* What is to be typed by this frame: a machine's own count, or how many the
 * framebuffer has shown. */
void host_keys_frame(uint64_t frame);

/* Whether --keys has come to its `quit`. */
bool host_machine_enough(void);

/* board.c: what --fb-dump asks for, now; the end of the run adds nothing. */
void host_fb_dump(void);

/*
 * A key, by its evdev code, from the window or from --keys. Page Up and
 * Page Down are the runner's own when it has more than one disk, or one to
 * take out; the rest go to the guest's keyboards.
 */
void host_key(uint32_t code, bool down);

/* sdl_audio.c: 16-bit pairs at `hz`, and false if there is no sound. */
bool host_audio_open(uint32_t hz);
void host_audio_push(void *ctx, const int16_t *pairs, uint32_t n);
void host_audio_shutdown(void);

/* sdl_display.c: SDL is called with FreeRTOS's signals held off. */
void host_sdl_enter(sigset_t *old);
void host_sdl_leave(const sigset_t *old);

#endif /* HOST_MACHINE_H */
