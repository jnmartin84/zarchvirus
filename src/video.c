/*
 * video.c - the EGA display: video memory (one byte per pixel), the CRTC
 * start address, the attribute-controller palette (and, on the VGA path,
 * the DAC), and showing the CRTC page in the window.
 */
#include <string.h>
#include "virus.h"
#include "platform.h"

uint8_t  g_vram[VRAM_EGA_BYTES * 8];
uint16_t g_crtc_start;
uint8_t  g_attr[16];
uint8_t  g_dac[16][3];
int32_t  g_display_override = -1;     /* an in-between picture is shown (interp.c) */

/* The 16 RGBI colours of a 200-line mode: attribute bits 0-2 are B, G, R and
 * bit 4 is intensity (the palettes at DS:2BB6.. use exactly these bits), as a
 * VGA BIOS loads its DAC for mode 0Dh and as an EGA on a CGA-type monitor
 * shows them (brown fix for colour 6). */
static const uint32_t rgbi[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

/* 6-bit DAC level to 8 bits. */
static uint32_t dac8(uint8_t v) { v &= 63; return (uint32_t)((v << 2) | (v >> 4)); }

/* INT 10h AX=000Dh: 320x200x16, video memory cleared, default palette. */
void video_mode_0d(void) {
    memset(g_vram, 0, sizeof g_vram);
    g_crtc_start = 0;
    for (int i = 0; i < 8; i++) { g_attr[i] = (uint8_t)i; g_attr[i + 8] = (uint8_t)(0x10 + i); }
}

void video_palette_rgb(uint32_t rgb[16]) {
    for (int i = 0; i < 16; i++) {
        if (g_vga_dac) {
            /* the attribute registers hold 0..15 (DS:2C49), so colour i is DAC i */
            uint8_t d = g_attr[i] & 15;
            rgb[i] = dac8(g_dac[d][0]) << 16 | dac8(g_dac[d][1]) << 8 | dac8(g_dac[d][2]);
        } else {
            uint8_t a = g_attr[i];
            rgb[i] = rgbi[(a & 7) | ((a & 0x10) ? 8 : 0)];
        }
    }
}

/* The page the CRTC start address points at (or the in-between picture
 * shown instead), as 320x200 colour indices. */
void video_scanout(uint8_t *out) {
    uint16_t start = g_display_override >= 0 ? (uint16_t)g_display_override : g_crtc_start;
    for (uint32_t i = 0; i < 8000; i++)
        memcpy(out + i * 8, VPIX((uint16_t)(start + i)), 8);
}

void video_present(void) {
    static uint8_t pix[320 * 200];
    uint32_t rgb[16];
    video_scanout(pix);
    video_palette_rgb(rgb);
    plat_present(pix, 320, rgb);
}

int png_write(const char *path, const uint32_t *rgb, int w, int h, int scale);

int video_save_png(const char *path) {
    static uint8_t pix[320 * 200];
    static uint32_t img[320 * 200];
    uint32_t rgb[16];
    video_scanout(pix);
    video_palette_rgb(rgb);
    for (int i = 0; i < 320 * 200; i++) img[i] = rgb[pix[i] & 15];
    return png_write(path, img, 320, 200, 1);
}

/* 0x7D02: leave any retrace in progress, show the page just drawn (CRTC
 * start high = 00h or 20h), make the other page the draw page, then wait
 * for the start of the next vertical retrace. */
void video_flip_page(void) {
    uint16_t old = g_draw_page;
    g_draw_page ^= 0x200;
    sys_wait_flip(VSEG_TO_OFF(old));
}

/* 0x7D2D: wait for the start of a vertical retrace, then load the 16
 * attribute-controller palette registers from DS:ac; with DS:0048 = 1 (the
 * VGA path) load DAC entries 0-15 from the 48 bytes at DS:ac-30h instead. */
void video_set_palette(uint16_t ac) {
    sys_wait_vretrace_start();
    if (g_vga_dac) {
        for (int i = 0; i < 16; i++)
            for (int k = 0; k < 3; k++) g_dac[i][k] = vd_u8((uint16_t)(ac - 0x30 + i * 3 + k));
    } else {
        for (int i = 0; i < 16; i++) g_attr[i] = vd_u8((uint16_t)(ac + i));
    }
}
