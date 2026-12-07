/*
 * input_dev.c - the port's stand-ins for the PC services the original reads
 * its mouse and joystick controls from: a Microsoft-compatible mouse driver
 * (INT 33h functions 0, 3, 4, 7, 8) and the game port (201h).
 */
#include "virus.h"
#include "platform.h"
#include "sh4math.h"

/* ------------------------------------------------------------- mouse */

static int16_t mx, my, xlo, xhi = 639, ylo, yhi = 199;
/* The default driver ratios: 8 mickeys per 8 cursor pixels horizontally,
 * 16 per 8 vertically.  The port counts 2 mickeys per pixel of mouse motion
 * over the 320x200 display. */
static int mick_y;                       /* vertical mickeys not yet a full pixel */

static int16_t clamp(int v, int16_t lo, int16_t hi) { return (int16_t)(v < lo ? lo : v > hi ? hi : v); }

int mouse_reset(void) {
    int dx, dy;
    unsigned b;
    if (!plat_mouse(&dx, &dy, &b)) return 0;          /* headless: no driver */
    xlo = 0; xhi = 639; ylo = 0; yhi = 199;
    mx = 320; my = 100;
    mick_y = 0;
    return 1;
}

void mouse_set_range(int axis, int16_t lo, int16_t hi) {
    if (axis == 0) { xlo = lo; xhi = hi; mx = clamp(mx, lo, hi); }
    else { ylo = lo; yhi = hi; my = clamp(my, lo, hi); }
}

void mouse_set_pos(int16_t x, int16_t y) { mx = clamp(x, xlo, xhi); my = clamp(y, ylo, yhi); }

void mouse_read(int16_t *x, int16_t *y, uint16_t *buttons) {
    int dx = 0, dy = 0;
    unsigned b = 0;
    if (plat_mouse(&dx, &dy, &b)) {
        mx = clamp(mx + dx * 2, xlo, xhi);            /* 1 pixel per mickey */
        mick_y += dy * 2;
        my = clamp(my + mick_y / 2, ylo, yhi);        /* 1 pixel per 2 mickeys */
        mick_y %= 2;
    }
    *x = mx;
    *y = my;
    *buttons = (uint16_t)b;
}

/* --------------------------------------------------------- game port */

/* Count of polling loops for the axes in axis_bits: a joystick at rest gives
 * JOY_CENTRE, full deflection 0..2*JOY_CENTRE.  Joystick A is the first
 * controller; there is no joystick B. */
/* PORT: the stick of a game pad, shaped.  The original makes the stick's
 * position the ship's attitude (stick_to_polar, input.c): its direction the
 * heading, its distance the tilt - full tilt (upside down) at half
 * deflection.  That suited a PC joystick's long throw; on a pad's short
 * thumbstick the tilts of normal flying (0..45 degrees) lay in the first
 * few millimetres.  So the distance r beyond a radial dead zone (r = 1 at
 * STICK_FULL of the axes' range, which a pad reaches all round) goes
 * through an expo curve, (1 - e) r + e r^3, scaled so that full tilt comes
 * at full deflection (STICK_TILT: a little past the original's half, so
 * that it is reached).  The pause menu picks its items by the stick's
 * height over the whole lower half: there the position is passed as it
 * is (g_stick_raw, main.c). */
#define STICK_FULL 0.9f
#define STICK_TILT 0.53f
float g_stick_dead = 0.10f, g_stick_expo = 0.7f;
int g_stick_raw;

static void stick_shape(const int axes[2], float out[2]) {
    float x = (float)axes[0] / 32768.0f, y = (float)axes[1] / 32768.0f;
    if (g_stick_raw) { out[0] = x; out[1] = y; return; }
    float m2 = x * x + y * y, d = g_stick_dead;
    if (m2 <= d * d || m2 <= 0) { out[0] = out[1] = 0; return; }
    float inv = m_inv_sqrt(m2), m = m2 * inv;
    float r = d < STICK_FULL ? (m - d) / (STICK_FULL - d) : 1.0f;
    if (r > 1) r = 1;
    float e = g_stick_expo < 0 ? 0 : g_stick_expo > 1 ? 1 : g_stick_expo;
    float k = STICK_TILT * ((1.0f - e) * r + e * r * r * r) * inv;
    out[0] = x * k;
    out[1] = y * k;
}

/* The count: centre plus 4 per step of the position the game reads
 * (joy_axis: count / 4), rounded alike both ways from the centre. */
uint16_t joy_port_count(uint8_t axis_bits) {
    int axes[2];
    unsigned b;
    if (!(axis_bits & 3) || !plat_joystick(axes, &b)) return 0;
    float s[2];
    stick_shape(axes, s);
    float a = (axis_bits & 1) ? s[0] : s[1];
    if (a < -1) a = -1;
    if (a > 1) a = 1;
    long step = lroundf(a * (float)(JOY_CENTRE / 4));
    return (uint16_t)(JOY_CENTRE + 4 * step);
}

/* in al, 201h: buttons active low in bits 4-7 (A1, A2, B1, B2); the axis
 * one-shots (bits 0-3) read as expired. */
uint8_t joy_port_read(void) {
    int axes[2];
    unsigned b = 0;
    if (!plat_joystick(axes, &b)) return 0xF0;
    return (uint8_t)(0xF0 & ~((b & 3u) << 4));
}
