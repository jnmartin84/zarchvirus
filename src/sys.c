/*
 * sys.c - glue between the decompiled game and the platform.
 *
 * The original is driven by interrupts: its timer handler (INT 08h, 0x8B7E,
 * the sound sequencer) and its keyboard handler (INT 09h, 0x2728) run
 * asynchronously, and the display shows whatever page the CRTC points at,
 * 70 times a second.  The game busy-waits for the state those handlers
 * change (the vertical retrace in the page flip, key presses).  In the port
 * those waits call sys_idle(), which runs the decompiled handlers for every
 * timer period and scancode that has come due, and refreshes the window.
 *
 * Options:
 *   --data DIR          directory with VIRUS.ART (default ".")
 *   --vga               the original's VGA colours: VIRUSEGA run with any
 *                       command-line argument loads the VGA DAC with its
 *                       own 18-bit palettes (0x0068, 0x7D61)
 *   --headless          no window
 *   --virtual-time      time only advances while the game waits (deterministic)
 *   --seconds N         exit after N seconds
 *   --shot T:FILE.png   screenshot at time T
 *   --key T:NAME        press key NAME at time T for 0.15 s
 *   --keydown T:NAME / --keyup T:NAME
 *   --wav FILE          write the sound to FILE instead of the sound card
 *   --no-audio          no sound output
 *   --scale N           window size (default 3)
 *   --renderer NAME     gl: the hw backend drawn with OpenGL 1.x at the
 *                       window's resolution (the default with a window);
 *                       soft: the original's 320x200 pages (the default
 *                       headless); hw: the hw backend drawn by its own
 *                       rasteriser at --hw-scale (headless: screenshots)
 *   --hidden            don't show the window (screenshots still work)
 *   --movie-raw FILE    every refresh as raw RGB24 frames
 *   --movie-from T      ... from T seconds on
 *   --hw-scale N        hw rasteriser resolution, 320N x 200N (default 3)
 *   --hw-holes 0|1      hw: leave out the polygons the original's fillers
 *                       skip (default 0: draw them)
 *   --hw-dither 0|1     hw: dithered colours as a checkerboard (default 1)
 *                       or their average
 *   --clock HH:MM:SS.CC the DOS time of day the game seeds its random
 *                       generator from (default: the host clock)
 *   --frame-pace N      in the game loop, a frame is shown at least N display
 *                       refreshes (70 Hz) after the previous one (see
 *                       sys_wait_flip; default FRAME_PACE_DEFAULT with a
 *                       window, 1 headless)
 *   --interpolate 0|1   paced: draw in-between pictures (default 1)
 *   --enhanced          a larger landscape, shaded, and synthesized sound
 *                       effects (hw backend; port addition)
 *   --enhanced-sound 0|1 the synthesized effects (default: with --enhanced),
 *                       0 for the original's PC speaker
 *   --enhanced-depth N  its depth in cells from the eye (16..124, default 24;
 *                       the original's: 19);
 *                       "original" (or 0): the original's view, shaded only
 *   --enhanced-relief F slopes count F times steeper for the shading (default 4)
 *   --enhanced-smooth D models smooth-shaded across edges under D degrees
 *                       (default 180: all; 0: flat)
 *   --enhanced-texture S ground textures' strength (default 0.45; 0: none)
 *   --enhanced-fade S   distance fade into the sky (0..1, default 1)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "virus.h"
#include "platform.h"
#include "render.h"

static const char *data_dir = ".";
static int headless, virtual_time, vga, scale = 3, hidden;
static const char *movie_path;
static double movie_from;
static double run_seconds;
static double vclock_us;                 /* virtual clock */
static double next_tick_us, next_refresh_us;
static unsigned refresh_count;
static int started;
static const char *wav_path;
static int no_audio;
static long fixed_clock = -1;            /* --clock, 1/100 s since midnight */
#define FRAME_PACE_DEFAULT 4
static int frame_pace = -1;              /* --frame-pace; -1: by mode */
static int pace_scope;
static unsigned last_flip_refresh;

#define REFRESH_US (1e6 / 70.0)

typedef struct { double t; int kind; uint8_t sc; char path[200]; int done; } Event;  /* 0 down 1 up 2 shot */
static Event events[2048];
static int nevents;

const char *sys_data_dir(void) { return data_dir; }
int sys_vga_colours(void) { return vga; }

static double now_us(void) {
    return virtual_time ? vclock_us : (double)plat_time_us();
}

static double tick_us(void) {
    uint16_t r = timer_pit_reload();
    return (r ? r : 65536u) * 1e6 / 1193182.0;
}

static int key_by_name(const char *n) {
    static const struct { const char *name; uint8_t sc; } names[] = {
        { "esc", 0x01 }, { "enter", 0x1C }, { "space", 0x39 }, { "up", 0x48 }, { "down", 0x50 },
        { "left", 0x4B }, { "right", 0x4D }, { "ctrl", 0x1D }, { "alt", 0x38 }, { "lshift", 0x2A },
        { "rshift", 0x36 }, { "tab", 0x0F }, { "bksp", 0x0E },
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(names[i].name, n)) return names[i].sc;
    if (n[0] == '0' && n[1] == 'x') return (int)strtol(n, NULL, 16);
    if (n[0] && !n[1]) {
        static const char row1[] = "1234567890", qrow[] = "qwertyuiop", arow[] = "asdfghjkl", zrow[] = "zxcvbnm";
        const char *p;
        if ((p = strchr(row1, n[0]))) return 0x02 + (int)(p - row1);
        if ((p = strchr(qrow, n[0]))) return 0x10 + (int)(p - qrow);
        if ((p = strchr(arow, n[0]))) return 0x1E + (int)(p - arow);
        if ((p = strchr(zrow, n[0]))) return 0x2C + (int)(p - zrow);
    }
    return -1;
}

static void add_event(double t, int kind, int sc, const char *path) {
    if (nevents >= (int)(sizeof events / sizeof events[0])) { fprintf(stderr, "too many events\n"); exit(2); }
    Event *e = &events[nevents++];
    e->t = t; e->kind = kind; e->sc = (uint8_t)sc;
    snprintf(e->path, sizeof e->path, "%s", path ? path : "");
}

void sys_init(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--data") && i + 1 < argc) data_dir = argv[++i];
        else if (!strcmp(a, "--headless")) headless = 1;
        else if (!strcmp(a, "--virtual-time")) virtual_time = 1;
        else if (!strcmp(a, "--vga")) vga = 1;
        else if (!strcmp(a, "--scale") && i + 1 < argc) scale = atoi(argv[++i]);
        else if (!strcmp(a, "--renderer") && i + 1 < argc) render_choose(argv[++i]);
        else if (!strcmp(a, "--hidden")) hidden = 1;
        else if (!strcmp(a, "--movie-raw") && i + 1 < argc) movie_path = argv[++i];
        else if (!strcmp(a, "--movie-from") && i + 1 < argc) movie_from = atof(argv[++i]);
        else if (!strcmp(a, "--enhanced")) hw_enhanced = g_esnd_on = 1;
        else if (!strcmp(a, "--enhanced-sound") && i + 1 < argc) g_esnd_on = atoi(argv[++i]);
        else if (!strcmp(a, "--enhanced-relief") && i + 1 < argc) g_enh_relief = (float)atof(argv[++i]);
        else if (!strcmp(a, "--enhanced-smooth") && i + 1 < argc) g_enh_crease = (float)atof(argv[++i]);
        else if (!strcmp(a, "--enhanced-texture") && i + 1 < argc) g_enh_texture = (float)atof(argv[++i]);
        else if (!strcmp(a, "--enhanced-fade") && i + 1 < argc) g_enh_fade = (float)atof(argv[++i]);
        else if (!strcmp(a, "--stick-dead") && i + 1 < argc) g_stick_dead = (float)atof(argv[++i]);
        else if (!strcmp(a, "--stick-expo") && i + 1 < argc) g_stick_expo = (float)atof(argv[++i]);
        else if (!strcmp(a, "--enhanced-depth") && i + 1 < argc) {
            const char *v = argv[++i];
            g_enh_playfield = strcmp(v, "original") != 0 && atoi(v) != 0;
            if (g_enh_playfield) enh_set_depth(atoi(v));
        }
        else if (!strcmp(a, "--hw-scale") && i + 1 < argc) hw_scale = atoi(argv[++i]);
        else if (!strcmp(a, "--hw-holes") && i + 1 < argc) hw_orig_holes = atoi(argv[++i]);
        else if (!strcmp(a, "--hw-dither") && i + 1 < argc) hw_dither = atoi(argv[++i]);
        else if (!strcmp(a, "--frame-pace") && i + 1 < argc) frame_pace = atoi(argv[++i]);
        else if (!strcmp(a, "--interpolate") && i + 1 < argc) interp_enable(atoi(argv[++i]));
        else if (!strcmp(a, "--seconds") && i + 1 < argc) run_seconds = atof(argv[++i]);
        else if (!strcmp(a, "--wav") && i + 1 < argc) wav_path = argv[++i];
        else if (!strcmp(a, "--no-audio")) no_audio = 1;
        else if (!strcmp(a, "--clock") && i + 1 < argc) {
            int h = 0, m = 0, sec = 0, cc = 0;
            sscanf(argv[++i], "%d:%d:%d.%d", &h, &m, &sec, &cc);
            fixed_clock = ((h * 60L + m) * 60 + sec) * 100 + cc;
        }
        else if ((!strcmp(a, "--shot") || !strcmp(a, "--key") || !strcmp(a, "--keydown") ||
                  !strcmp(a, "--keyup")) && i + 1 < argc) {
            const char *v = argv[++i], *c = strchr(v, ':');
            if (!c) { fprintf(stderr, "bad %s %s\n", a, v); exit(2); }
            double t = atof(v) * 1e6;
            if (!strcmp(a, "--shot")) { add_event(t, 2, 0, c + 1); continue; }
            int sc = key_by_name(c + 1);
            if (sc < 0) { fprintf(stderr, "unknown key %s\n", c + 1); exit(2); }
            if (!strcmp(a, "--key")) { add_event(t, 0, sc, NULL); add_event(t + 150000, 1, sc, NULL); }
            else add_event(t, !strcmp(a, "--keyup"), sc, NULL);
        } else {
            fprintf(stderr, "unknown option %s\n", a);
            exit(2);
        }
    }
    render_open(headless, scale, hidden);
    if (movie_path) render_movie_open(movie_path, movie_from);
    audio_init(!headless && !no_audio, wav_path);
}

static void deliver_scancode(uint8_t sc) {
    if (g_kbd_hooked) keyboard_irq(sc);
    else bios_keyboard_irq(sc);
}

static void run_events(double now) {
    for (int i = 0; i < nevents; i++) {
        Event *e = &events[i];
        if (e->done || now < e->t) continue;
        e->done = 1;
        if (e->kind == 2) {
            if (render_save_display(e->path)) fprintf(stderr, "screenshot %s at t=%.2f\n", e->path, now / 1e6);
        } else deliver_scancode(e->kind == 0 ? e->sc : (uint8_t)(e->sc | 0x80));
    }
}

void sys_pump(void) {
    double now = now_us();
    if (!started) { started = 1; next_tick_us = now; next_refresh_us = now; }
    int n = 0;
    while (now >= next_tick_us) {
        timer_tick();
        audio_advance(tick_us() / 1e6);
        next_tick_us += tick_us();
        if (++n > 256) { next_tick_us = now + tick_us(); break; }   /* host stalled */
    }
    if (!headless) {
        uint8_t sc;
        while ((sc = plat_next_scancode())) deliver_scancode(sc);
        if (plat_quit_requested()) sys_exit(0);
    }
    if (now >= next_refresh_us) {
        int k = 0;
        for (; now >= next_refresh_us && k < 8; k++) {
            refresh_count++;
            next_refresh_us += REFRESH_US;
        }
        render_movie_frames(k, now / 1e6);
        if (next_refresh_us < now) next_refresh_us = now + REFRESH_US;
        if (!headless) render_present();
    }
    run_events(now);
    if (run_seconds > 0 && now >= run_seconds * 1e6) sys_exit(0);
}

/* Wait for interrupt-driven state: let the next timer period or display
 * refresh come due, then run it. */
/* the port's clock (virtual with --virtual-time), for test logs */
double sys_seconds(void) { return now_us() / 1e6; }

uint64_t g_prof_us[PROF_N];

void sys_idle(void) {
    sys_pump();
    double next = next_tick_us < next_refresh_us ? next_tick_us : next_refresh_us;
    if (virtual_time) {
        if (next > vclock_us) vclock_us = next;
    } else {
        double wait = next - now_us();
        if (wait > 1500) {
            uint64_t t0 = plat_time_us();
            plat_sleep_us((uint32_t)(wait - 500));
            g_prof_us[PROF_IDLE] += plat_time_us() - t0;
        }
    }
    sys_pump();
}

/* Port 3DAh bit 3 going from 0 to 1: the start of the next vertical retrace. */
void sys_wait_vretrace_start(void) {
    unsigned c = refresh_count;
    while (refresh_count == c) sys_idle();
}

/* The game loop's pacing.  The original shows a frame at the first vertical
 * retrace after drawing it (0x7D02), so it ran as fast as the PC could
 * draw: its physics advance per frame, and the game had no other clock.
 * The port draws instantly, so in the game loop (sys_pace_game) a frame is
 * shown no earlier than `frame_pace` refreshes after the previous one.
 * Everywhere else (the title's spinning ship, the menus) the original's
 * one-refresh minimum stays.  Headless runs default to 1. */
void sys_pace_game(int on) { pace_scope += on ? 1 : -1; }

static void wait_refresh(void) {
    unsigned c = refresh_count;
    while (refresh_count == c) sys_idle();
}

/* The page flip (0x7D02): the page at EGA offset new_start is shown.
 * Unpaced (the original's behaviour): it takes effect at the next retrace,
 * which this waits for.  Paced: the previous frame stays on screen for
 * `frame_pace` refreshes in all; the refreshes in between show pictures
 * interpolated between the two frames (interp.c, drawn in the spare page
 * at EGA offset 4000h), unless --interpolate 0. */
void sys_wait_flip(uint16_t new_start) {
    if (frame_pace < 0) frame_pace = headless ? 1 : FRAME_PACE_DEFAULT;
    unsigned need = pace_scope > 0 && frame_pace > 1 ? (unsigned)frame_pace : 1u;
    uint16_t new_seg = (uint16_t)(0xA000u + (new_start >> 4));
    render_overlay_end();
    int fresh = interp_take_fresh();         /* the page holds a game frame (0x126B) */
    uint64_t p0 = plat_time_us();
    if (fresh) interp_draw_enhanced(new_seg);   /* enhanced mode: that frame, redrawn in place */
    g_prof_us[PROF_ENHANCED] += plat_time_us() - p0;
    if (need <= 1) {
        g_display_override = -1;
        g_crtc_start = new_start;
        wait_refresh();
        last_flip_refresh = refresh_count;
        return;
    }
    /* The last frame is shown at refresh last_flip_refresh + 1; in-between
     * picture k is meant for refresh last_flip_refresh + 1 + k, and is
     * drawn just before it.  Refreshes are counted by time: when the display
     * can't show each one (vsync at 60 Hz), some pictures are skipped, and
     * the game keeps its rate. */
    while (refresh_count == last_flip_refresh) sys_idle();
    unsigned drawn = 0;
    for (;;) {
        unsigned k = refresh_count - last_flip_refresh;
        if (k >= need) break;
        uint64_t q0 = plat_time_us();
        if (fresh && k != drawn && interp_draw((int)k, (int)need, new_seg, 0xA400))
            g_display_override = 0x4000;
        g_prof_us[PROF_BETWEEN] += plat_time_us() - q0;
        drawn = k;
        wait_refresh();
    }
    g_display_override = -1;
    g_crtc_start = new_start;
    unsigned target = last_flip_refresh + need;
    last_flip_refresh = refresh_count - target > need ? refresh_count : target;   /* far behind: start over */
}

void sys_exit(int code) {
    audio_shutdown();
    if (!headless) plat_shutdown();
    exit(code);
}

/* Reached the end of what has been decompiled so far. */
void sys_not_decompiled(const char *what) {
    fprintf(stderr, "stopping: %s has not been decompiled yet\n", what);
    for (int i = 0; i < 140; i++) sys_idle();       /* keep the last screen visible for 2 s */
    sys_exit(0);
}

/* INT 21h AH=2Ch: hours, minutes, seconds, hundredths. */
void sys_dos_time(int *h, int *m, int *s, int *cs) {
    if (fixed_clock >= 0) {
        *h = (int)(fixed_clock / 360000); *m = (int)(fixed_clock / 6000 % 60);
        *s = (int)(fixed_clock / 100 % 60); *cs = (int)(fixed_clock % 100);
        return;
    }
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    *h = tm->tm_hour; *m = tm->tm_min; *s = tm->tm_sec;
    *cs = (int)(plat_time_us() / 10000 % 100);
}
