/*
 * platform_dc.c - the Dreamcast platform layer (src/platform.h).
 *
 * The game is played in the original's joystick mode: the
 * analog stick is the PC joystick (input_dev.c turns it into the game
 * port's timings), whose position the game reads as an absolute stick -
 * push direction = heading, push distance = tilt.  The D-pad pushes the
 * stick fully, for pads without one.
 *
 *   A       joystick button 1: thrust; also SPACE (starts a game, ends
 *           the demo; ignored in play)
 *   B       joystick button 2: fire
 *   X       M: missile (read as a character in joystick mode)
 *   Start   Esc: pause menu
 *   Y       Enter (ends a high-score name)
 *   A+B+X+Y+Start   back to the loader
 *
 * The original's DEFINE CONTROLS screen is answered at start-up: J
 * (joystick), then SPACE ("press spacebar"), which calibrates the centre
 * with the stick at rest.  A Dreamcast keyboard works as the PC keyboard
 * (US layout).
 */
#include <kos.h>
#include <dc/vblank.h>
#include <kos/genwait.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../src/virus.h"
#include "../src/platform.h"

KOS_INIT_FLAGS(INIT_DEFAULT);

/* ---------------------------------------------------------------- time */

uint64_t plat_time_us(void) {
    return timer_us_gettime64();
}

/* Waiting: the game thread sleeps until the next vertical blank (the
 * display's own 60 Hz refresh), woken by its interrupt - no spinning.  On
 * waking, sys_pump runs the timer ticks and counts the refreshes that fell
 * due by the clock, then a picture is drawn.  (KOS's thd_sleep only wakes
 * on its 10 ms scheduler tick.) */
static volatile uint32_t vbl_count;
static int vbl_hooked;

static void on_vblank(uint32_t code, void *data) {
    (void)code;
    (void)data;
    vbl_count++;
    genwait_wake_all((void *)&vbl_count);
}

void plat_sleep_us(uint32_t us) {
    if (!vbl_hooked) {
        vblank_handler_add(on_vblank, NULL);
        vbl_hooked = 1;
    }
    if (us < 1000) return;
    uint32_t c = vbl_count;
    int old = irq_disable();            /* no vblank between the test and the wait */
    if (vbl_count == c) genwait_wait((void *)&vbl_count, "vblank", 40, NULL);
    irq_restore(old);
}

/* ------------------------------------------------- unused on the DC */

void plat_init(int scale) { (void)scale; }
void plat_shutdown(void) {}
void plat_present(const uint8_t *pixels, uint32_t pitch, const uint32_t rgb[16]) { (void)pixels; (void)pitch; (void)rgb; }
void plat_present_rgb(const uint32_t *pixels, int w, int h) { (void)pixels; (void)w; (void)h; }
int plat_gl_init(int scale, int hidden) { (void)scale; (void)hidden; return 0; }
void plat_gl_drawable(int *w, int *h) { *w = 640; *h = 480; }
void plat_gl_swap(void) {}
int plat_save_screenshot(const char *path) { (void)path; return 0; }
int plat_mouse(int *dx, int *dy, unsigned *buttons) { (void)dx; (void)dy; (void)buttons; return 0; }
int plat_audio_open(int rate) { (void)rate; return 0; }
unsigned plat_audio_queued(void) { return 0; }
void plat_audio_queue(const int16_t *frames, unsigned count) { (void)frames; (void)count; }

/* -------------------------------------------------------- scancodes */

static uint8_t queue[64];
static unsigned q_head, q_tail;

static void push(uint8_t sc) {
    unsigned next = (q_tail + 1) % sizeof queue;
    if (next != q_head) {
        queue[q_tail] = sc;
        q_tail = next;
    }
}

/* Each key is held by the controller, the keyboard, or both: it goes down
 * when the first one presses it and up when the last one lets go. */
enum { SRC_PAD = 1, SRC_KBD = 2 };
static uint8_t held[128];

static void hold(uint8_t sc, int src, int down) {
    uint8_t was = held[sc];
    held[sc] = (uint8_t)(down ? was | src : was & ~src);
    if (!was && held[sc]) push(sc);
    else if (was && !held[sc]) push((uint8_t)(sc | 0x80));
}

static void tap(uint8_t sc) {
    push(sc);
    push((uint8_t)(sc | 0x80));
}

/* USB HID usage (the Dreamcast keyboard) -> PC scancode set 1, US layout. */
static const uint8_t hid_to_pc[0x53] = {
    [0x04] = 0x1E, [0x05] = 0x30, [0x06] = 0x2E, [0x07] = 0x20, [0x08] = 0x12, [0x09] = 0x21,
    [0x0A] = 0x22, [0x0B] = 0x23, [0x0C] = 0x17, [0x0D] = 0x24, [0x0E] = 0x25, [0x0F] = 0x26,
    [0x10] = 0x32, [0x11] = 0x31, [0x12] = 0x18, [0x13] = 0x19, [0x14] = 0x10, [0x15] = 0x13,
    [0x16] = 0x1F, [0x17] = 0x14, [0x18] = 0x16, [0x19] = 0x2F, [0x1A] = 0x11, [0x1B] = 0x2D,
    [0x1C] = 0x15, [0x1D] = 0x2C,
    [0x1E] = 0x02, [0x1F] = 0x03, [0x20] = 0x04, [0x21] = 0x05, [0x22] = 0x06, [0x23] = 0x07,
    [0x24] = 0x08, [0x25] = 0x09, [0x26] = 0x0A, [0x27] = 0x0B,
    [0x28] = 0x1C, [0x29] = 0x01, [0x2A] = 0x0E, [0x2B] = 0x0F, [0x2C] = 0x39, [0x2D] = 0x0C,
    [0x2E] = 0x0D, [0x2F] = 0x1A, [0x30] = 0x1B, [0x31] = 0x2B, [0x33] = 0x27, [0x34] = 0x28,
    [0x35] = 0x29, [0x36] = 0x33, [0x37] = 0x34, [0x38] = 0x35, [0x39] = 0x3A,
    [0x3A] = 0x3B, [0x3B] = 0x3C, [0x3C] = 0x3D, [0x3D] = 0x3E, [0x3E] = 0x3F, [0x3F] = 0x40,
    [0x40] = 0x41, [0x41] = 0x42, [0x42] = 0x43, [0x43] = 0x44, [0x44] = 0x57, [0x45] = 0x58,
    [0x47] = 0x46, [0x49] = 0x52, [0x4A] = 0x47, [0x4B] = 0x49, [0x4C] = 0x53, [0x4D] = 0x4F,
    [0x4E] = 0x51, [0x4F] = 0x4D, [0x50] = 0x4B, [0x51] = 0x50, [0x52] = 0x48,
};

static void poll_keyboard(void) {
    maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_KEYBOARD);
    if (!dev) return;
    kbd_state_t *st = (kbd_state_t *)maple_dev_status(dev);
    if (!st) return;
    for (int k = 0; k < 0x53; k++)
        if (hid_to_pc[k]) hold(hid_to_pc[k], SRC_KBD, st->key_states[k].is_down);
    uint8_t mods = st->cond.modifiers.raw;
    hold(0x1D, SRC_KBD, (mods & (KBD_MOD_LCTRL | KBD_MOD_RCTRL)) != 0);
    hold(0x2A, SRC_KBD, (mods & KBD_MOD_LSHIFT) != 0);
    hold(0x36, SRC_KBD, (mods & KBD_MOD_RSHIFT) != 0);
    hold(0x38, SRC_KBD, (mods & (KBD_MOD_LALT | KBD_MOD_RALT)) != 0);
}

/* ---------------------------------------------------------- the pads */

static int quit;
static int pad_present;
static int stick_x, stick_y;           /* -128..127 as read (input_dev.c shapes them) */
static int pad_rtrig;
static uint32_t pad_buttons;

/* All pads act as one. */
static void poll_pads(void) {
    uint32_t b = 0;
    int jx = 0, jy = 0, any = 0, lt = 0, rt = 0;
    for (int i = 0;; i++) {
        maple_device_t *dev = maple_enum_type(i, MAPLE_FUNC_CONTROLLER);
        if (!dev) break;
        cont_state_t *st = (cont_state_t *)maple_dev_status(dev);
        if (!st) continue;
        any = 1;
        b |= st->buttons;
        if (abs(st->joyx) > abs(jx)) jx = st->joyx;
        if (abs(st->joyy) > abs(jy)) jy = st->joyy;
        if (st->ltrig > lt) lt = st->ltrig;
        if (st->rtrig > rt) rt = st->rtrig;
    }
    pad_present = any;
    pad_rtrig = rt;
    /* L held: the D-pad tunes the stick (up/down expo, right/left dead
     * zone), printed to the console; otherwise it is a stick of its own */
    static uint32_t prev;
    uint32_t press = b & ~prev;
    prev = b;
    if (lt > 0x80) {
        uint32_t dpad = CONT_DPAD_UP | CONT_DPAD_DOWN | CONT_DPAD_LEFT | CONT_DPAD_RIGHT;
        if (press & CONT_DPAD_UP) g_stick_expo = fminf(1.0f, g_stick_expo + 0.1f);
        if (press & CONT_DPAD_DOWN) g_stick_expo = fmaxf(0.0f, g_stick_expo - 0.1f);
        if (press & CONT_DPAD_RIGHT) g_stick_dead = fminf(0.3f, g_stick_dead + 0.02f);
        if (press & CONT_DPAD_LEFT) g_stick_dead = fmaxf(0.0f, g_stick_dead - 0.02f);
        if (press & dpad) printf("stick: expo %.1f, dead zone %.2f\n", (double)g_stick_expo, (double)g_stick_dead);
    } else {
        if (b & CONT_DPAD_LEFT) jx = -128;
        if (b & CONT_DPAD_RIGHT) jx = 127;
        if (b & CONT_DPAD_UP) jy = -128;
        if (b & CONT_DPAD_DOWN) jy = 127;
    }
    stick_x = jx < -128 ? -128 : jx > 127 ? 127 : jx;
    stick_y = jy < -128 ? -128 : jy > 127 ? 127 : jy;
    pad_buttons = b;

    if ((b & (CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START)) == (CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START))
        quit = 1;
    hold(0x39, SRC_PAD, (b & CONT_A) != 0);        /* SPACE */
    hold(0x32, SRC_PAD, (b & CONT_X) != 0);        /* M */
    hold(0x01, SRC_PAD, (b & CONT_START) != 0);    /* Esc */
    hold(0x1C, SRC_PAD, (b & CONT_Y) != 0);        /* Enter */
}

/* The PC joystick: the stick, and buttons 1 (A or the right trigger:
 * thrust) and 2 (B: fire). */
int plat_joystick(int axes[2], unsigned *buttons) {
    if (!pad_present) return 0;
    axes[0] = stick_x * 256;
    axes[1] = stick_y * 256;
    *buttons = ((pad_buttons & CONT_A) || pad_rtrig > 0x40 ? 1u : 0u) | ((pad_buttons & CONT_B) ? 2u : 0u);
    return 1;
}

/* sys_pump() asks for scancodes until 0; the devices are read every 4 ms
 * (the maple bus updates them 60 times a second). */
uint8_t plat_next_scancode(void) {
    static uint64_t next_poll;
    static int answered;
    uint64_t now = timer_us_gettime64();
    if (q_head == q_tail && now >= next_poll) {
        next_poll = now + 4000;
        poll_pads();
        poll_keyboard();
        if (!answered && pad_present) {            /* DEFINE CONTROLS: joystick, then "press spacebar" */
            answered = 1;
            tap(0x24);                             /* J */
            tap(0x39);                             /* SPACE */
        }
    }
    if (q_head == q_tail) return 0;
    uint8_t sc = queue[q_head];
    q_head = (q_head + 1) % sizeof queue;
    return sc;
}

int plat_quit_requested(void) { return quit; }
