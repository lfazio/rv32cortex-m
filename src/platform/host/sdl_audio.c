/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sdl_audio.c - the host's loudspeaker, for a machine that makes sound.
 *
 * Two clocks meet here: the machine keeps to the wall's, a frame at a
 * time, and the sound card has a crystal of its own. Left alone, one
 * creeps ahead of the other until there is a gap or a growing delay. So
 * what waits to be played is kept near TARGET_MS by playing it up to half
 * a percent faster or slower, which is under a tenth of a semitone.
 */

#include "host_machine.h"

#include "emu_console.h"

#if EMU_SDL

#include <SDL3/SDL.h>

#define TARGET_MS 50
#define MOST_MS 250 /* a machine that ran ahead: drop, and start again */

static SDL_AudioStream *g_stream;
static uint32_t g_hz;
static uint32_t g_starts; /* the first, and one for each time it ran dry */

bool host_audio_open(uint32_t hz)
{
    const SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, (int)hz};
    sigset_t old;

    host_sdl_enter(&old);
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                             &spec, NULL, NULL);
    }
    if (g_stream == NULL) {
        emu_console_printf("emu: no sound: %s\n", SDL_GetError());
    } else {
        g_hz = hz;
        (void)SDL_ResumeAudioStreamDevice(g_stream);
    }
    host_sdl_leave(&old);
    return g_stream != NULL;
}

void host_audio_push(void *ctx, const int16_t *pairs, uint32_t n)
{
    static const int16_t k_silence[2 * 480];
    sigset_t old;
    int ms;

    (void)ctx;
    if (g_stream == NULL) {
        return;
    }
    host_sdl_enter(&old);
    ms = (int)((int64_t)SDL_GetAudioStreamQueued(g_stream) * 1000 /
               (4 * (int64_t)g_hz));
    if (ms > MOST_MS) {
        (void)SDL_ClearAudioStream(g_stream);
        ms = 0;
    }
    if (ms == 0) {
        /* the first, or it ran dry: something to be ahead by */
        for (int i = 0; i < TARGET_MS / 10; i++) {
            (void)SDL_PutAudioStreamData(g_stream, k_silence,
                                         (int)sizeof(k_silence));
        }
        ms = TARGET_MS;
        g_starts++;
    }
    {
        const float off = (float)(ms - TARGET_MS) / (float)TARGET_MS;

        (void)SDL_SetAudioStreamFrequencyRatio(
            g_stream, 1.0f + 0.005f * SDL_clamp(off, -1.0f, 1.0f));
    }
    (void)SDL_PutAudioStreamData(g_stream, pairs, (int)(n * 4u));
    host_sdl_leave(&old);
}

void host_audio_shutdown(void)
{
    sigset_t old;

    if (g_stream != NULL) {
        host_sdl_enter(&old);
        SDL_DestroyAudioStream(g_stream);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        host_sdl_leave(&old);
        g_stream = NULL;
        if (g_starts > 1u) {
            emu_console_printf("emu: the sound was cut %u times\n",
                               (unsigned)(g_starts - 1u));
        }
    }
}

#else /* !EMU_SDL */

bool host_audio_open(uint32_t hz)
{
    (void)hz;
    return false;
}

void host_audio_push(void *ctx, const int16_t *pairs, uint32_t n)
{
    (void)ctx;
    (void)pairs;
    (void)n;
}

void host_audio_shutdown(void) {}

#endif /* EMU_SDL */
