/*
 * hud.c - the status strip (0x05A0..0x06CD), the title picture (0x06CE)
 * and the screen clears (0x0B55, 0x0B7B, 0x0BC8).
 *
 * The strip is rows 0..15: grey (colour 4) right of the scanner, which
 * occupies x 0..63 of the top rows, with the labels, the missile and
 * spare-life icons, wave and best score.
 */
#include "virus.h"
#include "render.h"

/* 0x05C7 (x0 = 0) / 0x05CB (x0 = 40h): rows 0..15 from x0 to 319 in
 * colour 4 (write mode 2 spans; the original unrolls the 16 calls). */
void hud_fill_strip(int16_t x0) {
    for (uint16_t row = 0; row < 16; row++) draw_hspan((uint16_t)(row * 40), x0, (int16_t)(0x140 - x0), 4);
}

/* 0x0636: up to 8 missile icons and up to 7 spare-life icons (the x word of
 * each icon string is patched before printing), then the wave number and
 * the best score in 7-character fields. */
static void hud_draw_counters(void) {
    uint16_t n = (uint16_t)g_missiles;
    if (n) {
        if (n >= 8) n = 8;
        S(0xE) = (int16_t)n;
        for (S(0xC) = 0; S(0xC) != S(0xE); S(0xC)++) {
            uint16_t x = (uint16_t)-(int16_t)((uint16_t)S(0xC) * 8u - 0xD6u);
            TXT(0xB0EA)[0] = (uint8_t)x;
            TXT(0xB0EA)[1] = (uint8_t)(x >> 8);
            print_string(TXT(0xB0EA));
        }
    }
    int16_t l = (int16_t)(g_lives - 1);
    if (l > 0) {
        if ((uint16_t)l >= 7) l = 7;
        S(0xE) = l;
        for (S(0xC) = 0; S(0xC) != S(0xE); S(0xC)++) {
            uint16_t x = (uint16_t)-(int16_t)((uint16_t)S(0xC) * 8u - 0xACu);
            TXT(0xB0DF)[0] = (uint8_t)x;
            TXT(0xB0DF)[1] = (uint8_t)(x >> 8);
            print_string(TXT(0xB0DF));
        }
    }
    print_number_right7(0xCD, 8, 0, (uint16_t)(g_wave + 1));
    print_number_right7(0x106, 8, (uint16_t)(g_best_score >> 16), (uint16_t)g_best_score);
}

/* 0x05A0: the strip on the draw page, then on the other page, then the
 * score (0x5588, which redraws it on both pages). */
void hud_redraw_all(void) {
    hud_fill_strip(0x40);
    hud_draw_counters();
    print_string(TXT(0xB0F9));                 /* score / wave best / VIRUS */
    g_draw_page ^= 0x200;
    hud_fill_strip(0x40);
    hud_draw_counters();
    print_string(TXT(0xB0F9));
    g_draw_page ^= 0x200;
    score_redraw_force();
}

/* 0x06CE: VIRUS.ART to the draw page (four planes), then a page flip. */
void show_title_picture(void) {
    R2->picture(g_draw_page, g_art);
    video_flip_page();
}

/* 0x0B55: the whole page (rows 0..199). */
void clear_page(void) { R2->clear(g_draw_page, 0, 8000); }

/* 0x0B7B: rows 32..143 (the title's spinning-ship area). */
void clear_rows_32_143(void) { R2->clear(g_draw_page, 0x500, 0x1180); }

/* 0x0BC8: the 3D view, rows 16..199; the sky is this black. */
void clear_view(void) { R2->clear(g_draw_page, 0x280, 0x1CC0); }
