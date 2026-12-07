/*
 * title.c - the title sequence (r2: 0x29CC-0x2B1D): the player's ship
 * spinning in front of the title text, then the game or the demo.
 *
 * The ship comes in from distance 3C00h at 80h a frame to 4A0h and spins
 * (tilt +500h, heading +400h a frame).  SPACE starts a game, R redefines
 * the controls; after 300h frames without either the demo starts.  Either
 * way the ship then recedes 100h a frame until it is past 3200h.
 *
 * The state lives in the scratch block like the original's: S(0) tilt,
 * S(2) heading, S(4) distance, S(6) frames left, saved and restored around
 * the drawing of each frame (which uses S(0..4) as the model's origin).
 */
#include "virus.h"

#define PAL_GAME  0x2BB6               /* palettes for video_set_palette (f_7D2D) */
#define PAL_DIM   0x2BF7
#define PAL_BLACK 0x2C38
#define TXT_TITLE 0xAFA6               /* "VIRUS", (C), "Press R ...", demo notice */
#define MODEL_SHIP 0xD940u

/* 0x2A19-0x2AC7: the spinning ship until the user or the timeout lets it
 * go and it has receded.  Returns 0 when the user pressed R (the controls
 * have been redefined and the title starts over: `jmp 0x29CC`). */
static int title_spin(void) {
    S(0) = 0x4000;
    S(2) = 0x0800;
    S(4) = 0x3C00;
    g_title_leaving = 0;
    for (;;) {
        S(6) = 0x300;
        do {
            S(4) = (int16_t)(S(4) - 0x80);
            if (g_title_leaving) {
                S(4) = (int16_t)(S(4) + 0x180);
                if (S(4) > 0x3200) return 1;
            }
            if (S(4) <= 0x4A0) S(4) = 0x4A0;
            S(0) = (int16_t)(uint16_t)((uint16_t)S(0) + 0x500);
            S(2) = (int16_t)(uint16_t)((uint16_t)S(2) + 0x400);
            int16_t s0 = S(0), s2 = S(2), s4 = S(4), s6 = S(6);   /* push [0], [2], [4], [6] */
            S(0x2A) = S(0);
            S(0x2C) = S(2);
            make_rot_matrix(g_ship_matrix);
            S(4) = s4;                                 /* the model at (0, 0, distance) */
            S(0x1C) = (int16_t)MODEL_SHIP;
            S(0) = 0;
            S(2) = 0;
            clear_rows_32_143();
            draw_rotated_model_noshadow();
            video_flip_page();
            if (bios_key_waiting()) {
                uint8_t c = bios_read_char();
                if (c == ' ') {
                    g_demo_mode = 0;
                    g_title_leaving = 0xFF;
                } else if (c == 'r' || c == 'R') {
                    S(6) = s6; S(4) = s4; S(2) = s2; S(0) = s0;
                    kbd_install();
                    define_controls();
                    return 0;
                }
            }
            S(6) = s6; S(4) = s4; S(2) = s2; S(0) = s0;
            S(6) = (int16_t)(S(6) - 1);
        } while (S(6) != 0);
        g_demo_mode = 0xFF;                            /* timed out: the demo */
        g_title_leaving = 0xFF;
    }
}

/* 0x29CC.  With the BIOS keyboard handler and the sound timer off; the text
 * goes to both pages.  On leaving, the game's keyboard handler is installed
 * (and removed again in the joystick and mouse modes), the screen faded to
 * black and the sound timer restarted. */
void title_sequence(void) {
    for (;;) {
        kbd_restore();
        timer_remove();
        for (int i = 0; i < 2; i++) {
            g_draw_page ^= 0x200;
            clear_page();
            hud_fill_strip(0);
            print_string(TXT(TXT_TITLE));
        }
        video_set_palette(PAL_DIM);
        video_set_palette(PAL_GAME);
        if (title_spin()) break;
    }
    kbd_install();                                     /* 0x2ACA */
    video_set_palette(PAL_DIM);
    video_set_palette(PAL_BLACK);
    if (g_ctrl_mode != 0) kbd_restore();
    timer_install();
}
