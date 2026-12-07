/*
 * platform_sdl.c - SDL2 implementation of platform.h (from the Alpha Waves port).
 */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform.h"

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static int tex_w = 320, tex_h = 200;
static uint32_t *big_frame;
static SDL_GLContext glctx;
static uint32_t frame[320 * 200];
static uint8_t queue[256];
static unsigned qhead, qtail;
static int quit;
static int mouse_dx, mouse_dy;
static unsigned mouse_buttons;
static SDL_GameController *pad;
static SDL_Joystick *stick;

static void push_scancode(uint8_t sc) {
    unsigned n = (qtail + 1) & 255;
    if (n != qhead) { queue[qtail] = sc; qtail = n; }
}

/* SDL key -> IBM PC/XT keyboard scancode set 1 (what port 60h delivered). */
static uint8_t xt_scancode(SDL_Scancode s) {
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) {
        static const uint8_t az[26] = { 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C };
        return az[s - SDL_SCANCODE_A];
    }
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return (uint8_t)(0x02 + (s - SDL_SCANCODE_1));
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F10) return (uint8_t)(0x3B + (s - SDL_SCANCODE_F1));
    switch (s) {
    case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x1C;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x1D;
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x37;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x38;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_HOME: case SDL_SCANCODE_KP_7: return 0x47;
    case SDL_SCANCODE_UP: case SDL_SCANCODE_KP_8: return 0x48;
    case SDL_SCANCODE_PAGEUP: case SDL_SCANCODE_KP_9: return 0x49;
    case SDL_SCANCODE_KP_MINUS: return 0x4A;
    case SDL_SCANCODE_LEFT: case SDL_SCANCODE_KP_4: return 0x4B;
    case SDL_SCANCODE_KP_5: return 0x4C;
    case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_KP_6: return 0x4D;
    case SDL_SCANCODE_KP_PLUS: return 0x4E;
    case SDL_SCANCODE_END: case SDL_SCANCODE_KP_1: return 0x4F;
    case SDL_SCANCODE_DOWN: case SDL_SCANCODE_KP_2: return 0x50;
    case SDL_SCANCODE_PAGEDOWN: case SDL_SCANCODE_KP_3: return 0x51;
    case SDL_SCANCODE_INSERT: case SDL_SCANCODE_KP_0: return 0x52;
    case SDL_SCANCODE_DELETE: case SDL_SCANCODE_KP_PERIOD: return 0x53;
    default: return 0;
    }
}

static void pump_events(void) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) quit = 1;
        if (ev.type == SDL_MOUSEMOTION) { mouse_dx += ev.motion.xrel; mouse_dy += ev.motion.yrel; }
        if (ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_MOUSEBUTTONUP) {
            unsigned bit = ev.button.button == SDL_BUTTON_LEFT ? 1u : ev.button.button == SDL_BUTTON_RIGHT ? 2u : 0u;
            if (ev.type == SDL_MOUSEBUTTONDOWN) mouse_buttons |= bit; else mouse_buttons &= ~bit;
        }
        if ((ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) && !ev.key.repeat) {
            uint8_t sc = xt_scancode(ev.key.keysym.scancode);
            if (sc) push_scancode(ev.type == SDL_KEYDOWN ? sc : (uint8_t)(sc | 0x80));
        }
    }
}

void plat_init(int scale) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        exit(1);
    }
    if (scale < 1) scale = 3;
    win = SDL_CreateWindow("Virus", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           320 * scale, 240 * scale, SDL_WINDOW_RESIZABLE);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, 320, 240);   /* 320x200 shown at 4:3 */
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 320, 200);
}

int plat_gl_init(int scale, int hidden) {
    if (hidden) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        exit(1);
    }
    if (scale < 1) scale = 3;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    win = SDL_CreateWindow("Virus", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 320 * scale, 240 * scale,
                           SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                           (hidden ? SDL_WINDOW_HIDDEN : 0));
    if (!win) return 0;
    glctx = SDL_GL_CreateContext(win);
    if (!glctx) {
        fprintf(stderr, "OpenGL: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        win = NULL;
        return 0;
    }
    SDL_GL_SetSwapInterval(hidden ? 0 : 1);
    return 1;
}

void plat_gl_drawable(int *w, int *h) { SDL_GL_GetDrawableSize(win, w, h); }

void plat_gl_swap(void) {
    SDL_GL_SwapWindow(win);
    pump_events();
}

void plat_present_rgb(const uint32_t *pixels, int w, int h) {
    if (w != tex_w || h != tex_h || !big_frame) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        free(big_frame);
        big_frame = malloc((size_t)w * h * 4);
        tex_w = w;
        tex_h = h;
        if (!big_frame) return;
    }
    for (int i = 0; i < w * h; i++) big_frame[i] = 0xFF000000u | pixels[i];
    SDL_UpdateTexture(tex, NULL, big_frame, w * 4);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, tex, NULL, NULL);
    SDL_RenderPresent(ren);
    pump_events();
}

void plat_shutdown(void) { SDL_Quit(); }

void plat_present(const uint8_t *pixels, uint32_t pitch, const uint32_t rgb[16]) {
    if (tex_w != 320 || tex_h != 200) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 320, 200);
        tex_w = 320;
        tex_h = 200;
    }
    for (int y = 0; y < 200; y++)
        for (int x = 0; x < 320; x++)
            frame[y * 320 + x] = 0xFF000000u | rgb[pixels[(uint32_t)y * pitch + (uint32_t)x] & 15];
    SDL_UpdateTexture(tex, NULL, frame, 320 * 4);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, tex, NULL, NULL);
    SDL_RenderPresent(ren);
    pump_events();
}

uint64_t plat_time_us(void) {
    static uint64_t freq, start;
    if (!freq) { freq = SDL_GetPerformanceFrequency(); start = SDL_GetPerformanceCounter(); }
    return (SDL_GetPerformanceCounter() - start) * 1000000u / freq;
}

void plat_sleep_us(uint32_t us) { SDL_Delay(us / 1000u); }

uint8_t plat_next_scancode(void) {
    if (qhead == qtail) pump_events();
    if (qhead == qtail) return 0;
    uint8_t sc = queue[qhead];
    qhead = (qhead + 1) & 255;
    return sc;
}

int plat_quit_requested(void) { return quit; }

static SDL_AudioDeviceID audio_dev;
static int audio_rate;

int plat_audio_open(int rate) {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return 0;
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!audio_dev) return 0;
    audio_rate = rate;
    SDL_PauseAudioDevice(audio_dev, 0);
    return 1;
}

unsigned plat_audio_queued(void) {
    return audio_dev ? SDL_GetQueuedAudioSize(audio_dev) / 4u : 0;
}

void plat_audio_queue(const int16_t *frames, unsigned count) {
    if (!audio_dev) return;
    /* keep latency bounded if the game ran ahead (e.g. after a stall) */
    if (SDL_GetQueuedAudioSize(audio_dev) > (Uint32)(audio_rate / 4) * 4u) return;
    SDL_QueueAudio(audio_dev, frames, count * 4u);
}

int png_write(const char *path, const uint32_t *rgb, int w, int h, int scale);

int plat_save_screenshot(const char *path) { return png_write(path, frame, 320, 200, 1); }

int plat_mouse(int *dx, int *dy, unsigned *buttons) {
    if (!win) return 0;
    pump_events();
    *dx = mouse_dx; *dy = mouse_dy; *buttons = mouse_buttons;
    mouse_dx = mouse_dy = 0;
    return 1;
}

int plat_joystick(int axes[2], unsigned *buttons) {
    if (!win) return 0;
    if (!pad && !stick) {
        if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER)) SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK);
        for (int i = 0; i < SDL_NumJoysticks() && !pad && !stick; i++) {
            if (SDL_IsGameController(i)) pad = SDL_GameControllerOpen(i);
            else stick = SDL_JoystickOpen(i);
        }
        if (!pad && !stick) return 0;
    }
    SDL_GameControllerUpdate();
    if (pad) {
        axes[0] = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX);
        axes[1] = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY);
        *buttons = (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_A) ? 1u : 0u) |
                   (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_B) ? 2u : 0u) |
                   (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_X) ? 4u : 0u) |
                   (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_Y) ? 8u : 0u);
    } else {
        axes[0] = SDL_JoystickGetAxis(stick, 0);
        axes[1] = SDL_JoystickGetAxis(stick, 1);
        *buttons = 0;
        for (int b = 0; b < 4 && b < SDL_JoystickNumButtons(stick); b++)
            if (SDL_JoystickGetButton(stick, b)) *buttons |= 1u << b;
    }
    return 1;
}
