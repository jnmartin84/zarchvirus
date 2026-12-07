/*
 * platform.h - host services (SDL2).  The only interface between the
 * decompiled game and the machine it runs on.  It stands in for the PC
 * hardware the original talked to: a display showing a 320x200 page with a
 * 16-colour palette, a keyboard delivering XT (set 1) scancodes, a clock and
 * a sound output (the PC speaker).
 */
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdint.h>

void     plat_init(int scale);
void     plat_shutdown(void);
/* pixels: 320x200, one byte per pixel (palette index 0-15).
 * rgb: 16 colours, 0x00RRGGBB. */
void     plat_present(const uint8_t *pixels, uint32_t pitch, const uint32_t rgb[16]);
/* A w x h picture of 0xRRGGBB pixels (the hw backend's rasteriser). */
void     plat_present_rgb(const uint32_t *pixels, int w, int h);
/* An OpenGL window instead (2.1 compatibility context, so GL 1.x fixed
 * function works); 0 if it can't be had.  `hidden`: don't show the window,
 * and run as a background application (never taking the focus): tests
 * take screenshots from it. */
int      plat_gl_init(int scale, int hidden);
void     plat_gl_drawable(int *w, int *h);     /* size in pixels */
void     plat_gl_swap(void);                   /* show the frame, read input */
uint64_t plat_time_us(void);
void     plat_sleep_us(uint32_t us);
/* Next pending scancode (make, or break with bit 7 set); 0 if none. */
uint8_t  plat_next_scancode(void);
int      plat_quit_requested(void);
int      plat_save_screenshot(const char *path);
/* Mouse: motion since the last call (in 320x200 display pixels) and the
 * buttons (bit 0 left, bit 1 right).  0 when there is no window. */
int      plat_mouse(int *dx, int *dy, unsigned *buttons);
/* First game controller or joystick: two axes -32768..32767 and four
 * buttons (bits 0-3).  0 if none is connected. */
int      plat_joystick(int axes[2], unsigned *buttons);
/* Audio: signed 16-bit stereo at `rate` (a frame: left, right); frames are
 * queued for playback. */
int      plat_audio_open(int rate);
unsigned plat_audio_queued(void);              /* frames still queued */
void     plat_audio_queue(const int16_t *frames, unsigned count);

#endif
