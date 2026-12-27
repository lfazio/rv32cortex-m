/* SPDX-License-Identifier: Apache-2.0 */
/*
 * sdl_display.c - the host's window, behind the framebuffer's `present`.
 *
 * **All the SDL in this tree is in this file**, but for the sound, which
 * is sdl_audio.c's. The device that a guest
 * talks to is portable C in src/emu/emu_fb.c and knows nothing about
 * windows; what a platform supplies is a pixel buffer and a function
 * that shows it. That is the console UART's arrangement -- the device
 * owns the register semantics, the platform owns the wire -- and it is
 * what keeps src/emu/ buildable for a board that has no display and no
 * SDL to link against.
 *
 * The whole file is behind EMU_SDL. Without it the host builds exactly
 * as before, `board_fb()` still returns a framebuffer, and a guest still
 * draws and counts frames into memory nobody looks at. That is not a
 * degraded mode: it is what the board does, and it is how the device is
 * tested in CI.
 *
 * Indexed pixels are handed over as they are. SDL3 takes an INDEX8
 * texture with a palette attached, so the conversion the guest's format
 * would otherwise need does not happen -- which was the reason for
 * passing the format and palette to `present` rather than resolving them
 * in the device. Checked before relying on it: creating an INDEX8
 * streaming texture succeeds, and SDL_SetTexturePalette is the API that
 * feeds it.
 */

#include "board.h"
#include "board_api.h"

#include "emu/emu_dev.h"
#include "emu/emu_virtio.h"
#include "emu_console.h"
#include "host_machine.h"

#if EMU_SDL

#include <SDL3/SDL.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

/*
 * **SDL runs with the FreeRTOS port's signals blocked.** The host's
 * scheduler is signal-driven -- the upstream POSIX port sends the running
 * task's thread SIGALRM every tick, the multicore one SIGUSR2 to yield --
 * and that thread is the one calling SDL. Under Wayland that was fatal:
 * "Wayland display connection closed by server", the window gone before
 * the first frame, on GNOME; X11 was unaffected. A ten-line SDL program
 * given a 1 kHz SIGALRM fails the same way, with SA_RESTART or without,
 * and draws all its frames with the signal blocked around its SDL calls.
 * So each entry into SDL holds them off and lets them in after: a tick
 * waits for one present at most. Threads SDL and Mesa start inherit the
 * mask and never take one.
 *
 * **And SDL leaves the emulator's own signals alone.** It takes SIGINT and
 * SIGTERM for itself unless told not to, and makes them the window's close
 * button: a guest under a window could not be stopped by Ctrl-C, which
 * board.c says it always can.
 */
void host_sdl_enter(sigset_t *old)
{
    static bool told;
    sigset_t s;

    if (!told) {
        told = true;
        (void)SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    }
    sigemptyset(&s);
    sigaddset(&s, SIGALRM);
    sigaddset(&s, SIGUSR1);
    sigaddset(&s, SIGUSR2);
    (void)pthread_sigmask(SIG_BLOCK, &s, old);
}

void host_sdl_leave(const sigset_t *old)
{
    (void)pthread_sigmask(SIG_SETMASK, old, NULL);
}

static struct {
    /*
     * Which mouse buttons are down. Kept here because virtio carries
     * the *current state* with every motion event rather than a press
     * and a release, so something has to remember it between events --
     * and SDL reports the transitions, not the state.
     */
    unsigned buttons;

    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    SDL_Palette *palette;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    /* What the palette was last set from, so a frame that did not change
     * it does not pay for 256 colour conversions. */
    uint32_t cached[EMU_FB_PALETTE_ENTRIES];
    bool cached_valid;
    bool failed;
    /* The mouse is the guest's; and what it moved by of a pixel. */
    bool grabbed;
    float rest_x;
    float rest_y;
    SDL_Gamepad *pad;
    uint8_t stick; /* which way it leans: up 1, down 2, left 4, right 8 */
    uint64_t pumped_ns; /* SDL_GetTicksNS at the last drain of the queue */
    /* A light for each drive, and for how many more frames. */
    uint8_t lit[EMU_FB_DRIVES];
    uint8_t lit_for[EMU_FB_DRIVES];
} g_disp;

/*
 * Give up on the display, permanently, and say so once.
 *
 * A window that cannot be created is not a reason to stop emulating --
 * the guest is still running and its output is still on the console --
 * so this reports and disables rather than exiting. Reporting *once*
 * matters: a present that failed will fail again next frame, and sixty
 * lines a second of the same message would bury the run.
 */
static void disable(const char *what)
{
    if (!g_disp.failed) {
        emu_console_printf("emu: display: %s: %s\n", what, SDL_GetError());
        emu_console_printf("emu: continuing without a window\n");
    }
    g_disp.failed = true;
}

static uint32_t sdl_format_for(uint32_t fb_format)
{
    switch ((emu_fb_format_t)fb_format) {
    case EMU_FB_FMT_IDX8:
        return SDL_PIXELFORMAT_INDEX8;
    case EMU_FB_FMT_XRGB8888:
        return SDL_PIXELFORMAT_XRGB8888;
    default:
        return SDL_PIXELFORMAT_UNKNOWN;
    }
}

/*
 * Build the window and texture on the first frame rather than at
 * start-up.
 *
 * The geometry comes from the frame, which is the only thing that knows
 * it: the device is told its mode by the platform, but a *later* guest
 * could be given a different one, and a window sized from a compile-time
 * constant would be wrong exactly then. It also means a run whose guest
 * never draws opens no window at all, which is what the test suite
 * wants.
 */
static bool ensure_window(const emu_fb_frame_t *f)
{
    const uint32_t want = sdl_format_for(f->format);

    if (want == SDL_PIXELFORMAT_UNKNOWN) {
        emu_console_printf("emu: display: no SDL format for fb format %u\n",
                           (unsigned)f->format);
        g_disp.failed = true;
        return false;
    }

    if (g_disp.texture != NULL && g_disp.width == f->width &&
        g_disp.height == f->height && g_disp.format == f->format) {
        return true;
    }

    /* A mode change tears down what was there: a texture is bound to its
     * dimensions and its format, and neither can be altered in place. */
    if (g_disp.texture != NULL) {
        SDL_DestroyTexture(g_disp.texture);
        g_disp.texture = NULL;
    }

    if (g_disp.window == NULL) {
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            disable("SDL_Init");
            return false;
        }
        if (host_machine_running()) {
            (void)SDL_InitSubSystem(SDL_INIT_GAMEPAD); /* or without one */
        }
        /*
         * Opened at a multiple of the guest's mode, and **the multiple
         * depends on the mode**: 320x200 on a modern display is a
         * postage stamp -- unreadable rather than merely small -- while
         * 1024x768 tripled is 3072x2304 and fits on nothing. So the
         * scale is whatever keeps the window inside a conventional
         * screen, and EMU_SDL_SCALE overrides it either way.
         *
         * The logical presentation below means the guest draws its own
         * geometry regardless and SDL does the scaling.
         */
        int scale = 3;

        while (scale > 1 &&
               ((int)f->width * scale > 1600 ||
                (int)f->height * scale > 1000)) {
            scale--;
        }
        const char *const env = SDL_getenv("EMU_SDL_SCALE");

        if (env != NULL && SDL_atoi(env) > 0) {
            scale = SDL_atoi(env);
        }

        if (!SDL_CreateWindowAndRenderer("rv32cortex-m",
                                         (int)f->width * scale,
                                         (int)f->height * scale,
                                         SDL_WINDOW_RESIZABLE,
                                         &g_disp.window, &g_disp.renderer)) {
            disable("SDL_CreateWindowAndRenderer");
            return false;
        }
    }
    /*
     * And it grows when a mode comes that it has not the pixels for: an Atari
     * TT starts as an ST does and goes on at 1280x960, of whose lines a
     * window of 1280x800 left one in six out.
     */
    const float dense = SDL_GetWindowPixelDensity(g_disp.window);
    int wide;
    int high;

    if (dense > 0.0f && SDL_GetWindowSize(g_disp.window, &wide, &high) &&
        (SDL_GetWindowFlags(g_disp.window) & SDL_WINDOW_FULLSCREEN) == 0u) {
        const int least_wide = (int)SDL_ceilf((float)f->width / dense);
        const int least_high = (int)SDL_ceilf((float)f->height / dense);

        if (wide < least_wide || high < least_high) {
            (void)SDL_SetWindowSize(g_disp.window, SDL_max(wide, least_wide),
                                    SDL_max(high, least_high));
        }
    }
    /*
     * Let SDL letterbox a resized window rather than doing the
     * arithmetic here. A guest's 320x200 is not the shape of any
     * modern screen, and stretching it to fit is the wrong answer. Nor is
     * the mode before this one's shape.
     */
    SDL_SetRenderLogicalPresentation(g_disp.renderer, (int)f->width,
                                     (int)f->height,
                                     SDL_LOGICAL_PRESENTATION_LETTERBOX);

    g_disp.texture =
        SDL_CreateTexture(g_disp.renderer, want, SDL_TEXTUREACCESS_STREAMING,
                          (int)f->width, (int)f->height);
    if (g_disp.texture == NULL) {
        disable("SDL_CreateTexture");
        return false;
    }

    /*
     * Nearest-neighbour, which is what a 320x200 guest wants: this is a
     * framebuffer with hard pixel edges, and smoothing it is not
     * faithfulness, it is blur.
     */
    SDL_SetTextureScaleMode(g_disp.texture, SDL_SCALEMODE_NEAREST);

    if (f->format == (uint32_t)EMU_FB_FMT_IDX8 && g_disp.palette == NULL) {
        g_disp.palette = SDL_CreatePalette(EMU_FB_PALETTE_ENTRIES);
        if (g_disp.palette == NULL) {
            disable("SDL_CreatePalette");
            return false;
        }
    }

    g_disp.width = f->width;
    g_disp.height = f->height;
    g_disp.format = f->format;
    g_disp.cached_valid = false;
    return true;
}

/* Push the guest's palette into SDL's, when it has changed. */
static void sync_palette(const emu_fb_frame_t *f)
{
    SDL_Color colours[EMU_FB_PALETTE_ENTRIES];

    if (f->palette == NULL || g_disp.palette == NULL) {
        return;
    }
    if (g_disp.cached_valid &&
        memcmp(g_disp.cached, f->palette, sizeof(g_disp.cached)) == 0) {
        return;
    }

    for (uint32_t i = 0; i < EMU_FB_PALETTE_ENTRIES; i++) {
        const uint32_t c = f->palette[i];

        colours[i].r = (uint8_t)(c >> 16);
        colours[i].g = (uint8_t)(c >> 8);
        colours[i].b = (uint8_t)c;
        colours[i].a = 0xFFu;
    }
    SDL_SetPaletteColors(g_disp.palette, colours, 0, EMU_FB_PALETTE_ENTRIES);
    SDL_SetTexturePalette(g_disp.texture, g_disp.palette);

    memcpy(g_disp.cached, f->palette, sizeof(g_disp.cached));
    g_disp.cached_valid = true;
}

/*
 * SDL scancodes to evdev codes.
 *
 * **A table, not arithmetic.** The two numberings agree over stretches
 * and then diverge -- evdev's alphabet starts at 30 in QWERTY order
 * where SDL's starts at 4 in alphabetical order, and the modifiers,
 * arrows and function keys are each their own arrangement. Deriving one
 * from the other works for exactly as long as the test presses letters.
 *
 * Only what a game needs is mapped. An unmapped key posts nothing rather
 * than posting a wrong code, because a guest acting on a code it did not
 * expect is worse than one that never hears the key.
 */
static uint32_t evdev_for(SDL_Scancode sc)
{
    static const struct {
        uint16_t sdl;
        uint16_t ev;
    } k_map[] = {
        {SDL_SCANCODE_ESCAPE, 1},    {SDL_SCANCODE_1, 2},
        {SDL_SCANCODE_2, 3},         {SDL_SCANCODE_3, 4},
        {SDL_SCANCODE_4, 5},         {SDL_SCANCODE_5, 6},
        {SDL_SCANCODE_6, 7},         {SDL_SCANCODE_7, 8},
        {SDL_SCANCODE_8, 9},         {SDL_SCANCODE_9, 10},
        {SDL_SCANCODE_0, 11},        {SDL_SCANCODE_MINUS, 12},
        {SDL_SCANCODE_EQUALS, 13},   {SDL_SCANCODE_BACKSPACE, 14},
        {SDL_SCANCODE_TAB, 15},      {SDL_SCANCODE_Q, 16},
        {SDL_SCANCODE_W, 17},        {SDL_SCANCODE_E, 18},
        {SDL_SCANCODE_R, 19},        {SDL_SCANCODE_T, 20},
        {SDL_SCANCODE_Y, 21},        {SDL_SCANCODE_U, 22},
        {SDL_SCANCODE_I, 23},        {SDL_SCANCODE_O, 24},
        {SDL_SCANCODE_P, 25},        {SDL_SCANCODE_RETURN, 28},
        {SDL_SCANCODE_LCTRL, 29},    {SDL_SCANCODE_A, 30},
        {SDL_SCANCODE_S, 31},        {SDL_SCANCODE_D, 32},
        {SDL_SCANCODE_F, 33},        {SDL_SCANCODE_G, 34},
        {SDL_SCANCODE_H, 35},        {SDL_SCANCODE_J, 36},
        {SDL_SCANCODE_K, 37},        {SDL_SCANCODE_L, 38},
        {SDL_SCANCODE_LSHIFT, 42},   {SDL_SCANCODE_Z, 44},
        {SDL_SCANCODE_X, 45},        {SDL_SCANCODE_C, 46},
        {SDL_SCANCODE_V, 47},        {SDL_SCANCODE_B, 48},
        {SDL_SCANCODE_N, 49},        {SDL_SCANCODE_M, 50},
        {SDL_SCANCODE_COMMA, 51},    {SDL_SCANCODE_PERIOD, 52},
        {SDL_SCANCODE_SLASH, 53},    {SDL_SCANCODE_RSHIFT, 54},
        {SDL_SCANCODE_LALT, 56},     {SDL_SCANCODE_SPACE, 57},
        {SDL_SCANCODE_F1, 59},       {SDL_SCANCODE_F2, 60},
        {SDL_SCANCODE_F3, 61},       {SDL_SCANCODE_F4, 62},
        {SDL_SCANCODE_F5, 63},       {SDL_SCANCODE_F6, 64},
        {SDL_SCANCODE_F7, 65},       {SDL_SCANCODE_F8, 66},
        {SDL_SCANCODE_F9, 67},       {SDL_SCANCODE_F10, 68},
        {SDL_SCANCODE_UP, 103},      {SDL_SCANCODE_LEFT, 105},
        {SDL_SCANCODE_RIGHT, 106},   {SDL_SCANCODE_DOWN, 108},
        {SDL_SCANCODE_RCTRL, 97},    {SDL_SCANCODE_RALT, 100},
        {SDL_SCANCODE_LEFTBRACKET, 26},  {SDL_SCANCODE_RIGHTBRACKET, 27},
        {SDL_SCANCODE_SEMICOLON, 39},    {SDL_SCANCODE_APOSTROPHE, 40},
        {SDL_SCANCODE_GRAVE, 41},        {SDL_SCANCODE_BACKSLASH, 43},
        {SDL_SCANCODE_NONUSHASH, 43},    {SDL_SCANCODE_NONUSBACKSLASH, 86},
        {SDL_SCANCODE_CAPSLOCK, 58},     {SDL_SCANCODE_F11, 87},
        {SDL_SCANCODE_F12, 88},          {SDL_SCANCODE_HOME, 102},
        {SDL_SCANCODE_PAGEUP, 104},      {SDL_SCANCODE_PAGEDOWN, 109},
        {SDL_SCANCODE_INSERT, 110},      {SDL_SCANCODE_DELETE, 111},
        {SDL_SCANCODE_NUMLOCKCLEAR, 69}, {SDL_SCANCODE_SCROLLLOCK, 70},
        {SDL_SCANCODE_KP_7, 71},         {SDL_SCANCODE_KP_8, 72},
        {SDL_SCANCODE_KP_9, 73},         {SDL_SCANCODE_KP_MINUS, 74},
        {SDL_SCANCODE_KP_4, 75},         {SDL_SCANCODE_KP_5, 76},
        {SDL_SCANCODE_KP_6, 77},         {SDL_SCANCODE_KP_PLUS, 78},
        {SDL_SCANCODE_KP_1, 79},         {SDL_SCANCODE_KP_2, 80},
        {SDL_SCANCODE_KP_3, 81},         {SDL_SCANCODE_KP_0, 82},
        {SDL_SCANCODE_KP_PERIOD, 83},    {SDL_SCANCODE_KP_ENTER, 96},
        {SDL_SCANCODE_KP_DIVIDE, 98},    {SDL_SCANCODE_KP_MULTIPLY, 55},
        {SDL_SCANCODE_LGUI, 125},        {SDL_SCANCODE_RGUI, 126},
        {SDL_SCANCODE_APPLICATION, 127},
    };

    for (size_t i = 0; i < sizeof(k_map) / sizeof(k_map[0]); i++) {
        if (k_map[i].sdl == (uint16_t)sc) {
            return k_map[i].ev;
        }
    }
    return 0u;
}

/*
 * A machine's own pointer is moved by a mouse that has no edges, so a
 * click in its window takes the host's mouse, and the middle button or
 * another window gives it back.
 */
static void grab(bool on)
{
    if (!host_machine_running() || g_disp.grabbed == on) {
        return;
    }
    g_disp.grabbed = on;
    (void)SDL_SetWindowRelativeMouseMode(g_disp.window, on);
}

static void mouse_motion(emu_input_t *mouse, const SDL_MouseMotionEvent *m)
{
    float x = 0.0f;
    float y = 0.0f;
    float scale = 1.0f;

    if (mouse == NULL) {
        return;
    }
    if (g_disp.grabbed) {
        SDL_FRect r;
        int32_t dx;
        int32_t dy;

        if (SDL_GetRenderLogicalPresentationRect(g_disp.renderer, &r) && r.w > 0.0f) {
            scale = (float)g_disp.width / r.w;
        }
        /* Only how far: where from is where it was, and past an edge the
         * coordinates go round, the difference being the same. */
        g_disp.rest_x += m->xrel * scale;
        g_disp.rest_y += m->yrel * scale;
        dx = (int32_t)g_disp.rest_x;
        dy = (int32_t)g_disp.rest_y;
        g_disp.rest_x -= (float)dx;
        g_disp.rest_y -= (float)dy;
        emu_input_motion(mouse, mouse->abs_x + (uint32_t)dx, mouse->abs_y + (uint32_t)dy);
        return;
    }
    if (host_machine_running()) {
        return; /* the host's pointer is the host's */
    } else if (!SDL_RenderCoordinatesFromWindow(g_disp.renderer, m->x, m->y, &x, &y)) {
        return;
    }
    emu_input_motion(mouse, (x > 0.0f) ? (uint32_t)x : 0u, (y > 0.0f) ? (uint32_t)y : 0u);
}

/* A joystick, as evdev has a gamepad's cross and its lowest button. */
static void pad_event(const SDL_Event *e)
{
    uint32_t code = 0u;

    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (g_disp.pad == NULL) {
            g_disp.pad = SDL_OpenGamepad(e->gdevice.which);
        }
        return;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (g_disp.pad != NULL && SDL_GetGamepadID(g_disp.pad) == e->gdevice.which) {
            SDL_CloseGamepad(g_disp.pad);
            g_disp.pad = NULL;
        }
        return;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        const bool across = e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
        const uint8_t both = across ? 12u : 3u;
        uint8_t now = g_disp.stick & (uint8_t)~both;

        if (!across && e->gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY) {
            return;
        }
        if (e->gaxis.value < -12000) {
            now |= across ? 4u : 1u;
        } else if (e->gaxis.value > 12000) {
            now |= across ? 8u : 2u;
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            if (((now ^ g_disp.stick) >> i & 1u) != 0u) {
                host_key(0x220u + i, (now >> i & 1u) != 0u);
            }
        }
        g_disp.stick = now;
        return;
    }
    default:
        break;
    }
    switch (e->gbutton.button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
        code = 0x220u;
        break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        code = 0x221u;
        break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
        code = 0x222u;
        break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
        code = 0x223u;
        break;
    case SDL_GAMEPAD_BUTTON_SOUTH:
        code = 0x130u;
        break;
    case SDL_GAMEPAD_BUTTON_EAST:
        code = 0x131u;
        break;
    case SDL_GAMEPAD_BUTTON_WEST:
        code = 0x134u;
        break;
    case SDL_GAMEPAD_BUTTON_BACK:
        code = 0x13Au;
        break;
    case SDL_GAMEPAD_BUTTON_START:
        code = 0x13Bu;
        break;
    default:
        return;
    }
    host_key(code, e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
}

/*
 * Drain the event queue, posting what the guest's devices care about.
 *
 * Not optional: an SDL window that never polls is one the desktop marks
 * unresponsive, and it cannot be closed. Closing it stops the *display*
 * and leaves the guest running, which is the same decision as the
 * failure path above -- the emulator's job is not over because a window
 * went away. **A machine's is**: an Atari ST has no other way to be
 * reached, and one that went on without its window had to be killed.
 *
 * **The window is closed by the close button alone, not by Escape.**
 * Escape is a key a game wants -- it is Doom's menu -- and swallowing it
 * here would make the emulator's convenience beat the guest's function.
 */
static void pump_events(void)
{
    emu_input_t *const kbd = board_keyboard();
    emu_input_t *const mouse = board_mouse();
    SDL_Event e;

    g_disp.pumped_ns = SDL_GetTicksNS();
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_QUIT:
            if (host_machine_running()) {
                emu_console_printf("emu: window closed\n");
                exit(EXIT_SUCCESS);
            }
            emu_console_printf("emu: display closed; the guest continues\n");
            g_disp.failed = true;
            return;

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            /*
             * Auto-repeat is dropped. It is the *desktop's* idea of a
             * held key, generated by a timer a guest knows nothing
             * about, and a game that tracks its own key state would see
             * a stream of downs with no ups between them.
             */
            if (kbd == NULL || e.key.repeat) {
                break;
            }
            /* Alt and Enter fill the screen, and give it back. */
            if (e.key.scancode == SDL_SCANCODE_RETURN && (e.key.mod & SDL_KMOD_ALT) != 0) {
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    (void)SDL_SetWindowFullscreen(
                        g_disp.window,
                        (SDL_GetWindowFlags(g_disp.window) & SDL_WINDOW_FULLSCREEN) == 0u);
                }
                break;
            }
            const uint32_t code = evdev_for(e.key.scancode);

            if (code != 0u) {
                host_key(code, e.type == SDL_EVENT_KEY_DOWN);
            }
            break;
        }

        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            pad_event(&e);
            break;

        case SDL_EVENT_WINDOW_FOCUS_LOST:
            grab(false);
            break;

        case SDL_EVENT_MOUSE_MOTION:
            mouse_motion(mouse, &e.motion);
            /*
             * **Relative for virtio, absolute for the simple device**,
             * from the same SDL event, because the two devices are
             * genuinely different shapes: a virtio mouse reports motion
             * and a guest integrates it, while the polled device
             * reports a position so a guest that missed an event still
             * knows where the pointer is.
             *
             * SDL carries both, so neither is derived from the other
             * and the deltas cannot drift from the position.
             */
            emu_virtio_mouse_event((int)e.motion.xrel, (int)e.motion.yrel, 0,
                                   g_disp.buttons);
            break;

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (mouse == NULL) {
                break;
            }
            if (host_machine_running()) {
                if (e.button.button == SDL_BUTTON_MIDDLE) {
                    grab(false);
                    break;
                }
                if (!g_disp.grabbed) { /* this click was for the window */
                    grab(e.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
                    break;
                }
            }
            uint32_t code = 0u;

            switch (e.button.button) {
            case SDL_BUTTON_LEFT:
                code = EMU_INPUT_BTN_LEFT;
                break;
            case SDL_BUTTON_RIGHT:
                code = EMU_INPUT_BTN_RIGHT;
                break;
            case SDL_BUTTON_MIDDLE:
                code = EMU_INPUT_BTN_MIDDLE;
                break;
            default:
                break;
            }
            if (code != 0u) {
                const bool down = (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN);

                emu_input_post(mouse, code, down ? 1u : 0u);

                /*
                 * virtio carries the *current button state* with each
                 * motion event rather than a press and a release, so
                 * the state has to be kept here. Sent with zero motion
                 * so a click without movement still reaches the guest.
                 */
                {
                    const unsigned bit =
                        1u << (code - EMU_INPUT_BTN_LEFT);

                    if (down) {
                        g_disp.buttons |= bit;
                    } else {
                        g_disp.buttons &= ~bit;
                    }
                    emu_virtio_mouse_event(0, 0, 0, g_disp.buttons);
                }
            }
            break;
        }

        case SDL_EVENT_MOUSE_WHEEL:
            /*
             * virtio only. The simple polled device has no wheel: it
             * reports a position and a button mask, and adding one
             * would be inventing a register a guest does not know to
             * read.
             */
            emu_virtio_mouse_event(0, 0, (int)e.wheel.y, g_disp.buttons);
            break;

        default:
            break;
        }
    }
}

/*
 * The drives' lights, over the lower right corner: a machine's own were on its
 * case, and it could be heard. Dark green is a motor that turns, green is a
 * drive that reads or steps, red is one that writes on the file. A sector goes
 * by within a frame, which nobody sees, so each stays for LIT frames.
 *
 * In the frame's own pixels, which SDL scales: a hundredth of its height, and
 * three times as wide.
 */
#define LIT 5u

static void draw_lights(const emu_fb_frame_t *f)
{
    static const uint8_t k_colour[4][3] = {
        [EMU_FB_DRIVE_TURNS] = {0x18u, 0x60u, 0x18u},
        [EMU_FB_DRIVE_READS] = {0x30u, 0xFFu, 0x30u},
        [EMU_FB_DRIVE_WRITES] = {0xFFu, 0x30u, 0x20u},
    };
    const float h = (float)((f->height >= 200u) ? f->height / 100u : 2u);
    const float w = 3.0f * h;

    for (uint32_t i = 0u; i < EMU_FB_DRIVES; i++) {
        SDL_FRect r = {(float)f->width - (float)(EMU_FB_DRIVES - i) * (w + h),
                       (float)f->height - 2.0f * h, w, h};
        const SDL_FRect edge = {r.x - 1.0f, r.y - 1.0f, w + 2.0f, h + 2.0f};
        const uint8_t *c;

        if (f->drive[i] >= g_disp.lit[i] || --g_disp.lit_for[i] == 0u) {
            g_disp.lit[i] = f->drive[i];
            g_disp.lit_for[i] = LIT;
        }
        if (g_disp.lit[i] == EMU_FB_DRIVE_IDLE) {
            continue;
        }
        c = k_colour[g_disp.lit[i] & 3u];
        SDL_SetRenderDrawColor(g_disp.renderer, 0u, 0u, 0u, 0xFFu);
        SDL_RenderFillRect(g_disp.renderer, &edge);
        SDL_SetRenderDrawColor(g_disp.renderer, c[0], c[1], c[2], 0xFFu);
        SDL_RenderFillRect(g_disp.renderer, &r);
    }
    /* which is what SDL_RenderClear fills the window's edges with */
    SDL_SetRenderDrawColor(g_disp.renderer, 0u, 0u, 0u, 0xFFu);
}

static void present(const emu_fb_frame_t *f)
{
    if (!ensure_window(f)) {
        return;
    }

    pump_events();
    if (g_disp.failed) {
        return;
    }

    sync_palette(f);

    if (!SDL_UpdateTexture(g_disp.texture, NULL, f->pixels, (int)f->stride)) {
        disable("SDL_UpdateTexture");
        return;
    }
    SDL_RenderClear(g_disp.renderer);
    SDL_RenderTexture(g_disp.renderer, g_disp.texture, NULL, NULL);
    draw_lights(f);
    SDL_RenderPresent(g_disp.renderer);
}

void host_display_present(void *ctx, const emu_fb_frame_t *f)
{
    sigset_t old;

    (void)ctx;
    if (g_disp.failed) {
        return;
    }
    host_sdl_enter(&old);
    present(f);
    host_sdl_leave(&old);
}

/*
 * Between slices, from board_poll: the queue drained every 10 ms whether
 * or not the guest presents. Draining it at presents alone left it
 * unread for as long as a guest went without a frame -- Quake loading a
 * level takes seconds -- and a Wayland compositor closes a client whose
 * events it cannot deliver: "Wayland display connection closed by
 * server", fatal, in the middle of a run.
 */
void host_display_poll(void)
{
    sigset_t old;

    if (g_disp.window == NULL || g_disp.failed ||
        SDL_GetTicksNS() - g_disp.pumped_ns < 10000000u) {
        return;
    }
    host_sdl_enter(&old);
    pump_events();
    host_sdl_leave(&old);
}

void host_display_shutdown(void)
{
    sigset_t old;

    host_sdl_enter(&old);
    if (g_disp.texture != NULL) {
        SDL_DestroyTexture(g_disp.texture);
    }
    if (g_disp.palette != NULL) {
        SDL_DestroyPalette(g_disp.palette);
    }
    if (g_disp.renderer != NULL) {
        SDL_DestroyRenderer(g_disp.renderer);
    }
    if (g_disp.window != NULL) {
        SDL_DestroyWindow(g_disp.window);
        SDL_Quit();
    }
    memset(&g_disp, 0, sizeof(g_disp));
    host_sdl_leave(&old);
}

#else /* !EMU_SDL */

/*
 * No SDL. The framebuffer still exists and a guest still draws into it;
 * nothing is shown. Present rather than absent, so the host's board.c
 * does not need an #if of its own -- this is the same shape as the
 * board's `present`, which is NULL for the same reason.
 */
void host_display_present(void *ctx, const emu_fb_frame_t *f)
{
    (void)ctx;
    (void)f;
}

void host_display_poll(void)
{
}

void host_display_shutdown(void)
{
}

#endif /* EMU_SDL */
