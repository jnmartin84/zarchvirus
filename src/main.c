/*
 * main.c - f_0000 game_main: start-up, the game loop and the pause menu.
 *
 * The original enters the game at three labels from elsewhere (routines
 * that drop their return address and jump): 0x0149 back to the title,
 * 0x016D a new game, 0x01A0 the start of a life.  Here those routines return
 * a Flow and game_main dispatches on it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "virus.h"
#include "render.h"

uint8_t g_art[0x7D00];                 /* segment 3905h: VIRUS.ART */

/* palettes passed to f_7D2D (attribute part; the DAC part is 30h before) */
#define PAL_GAME     0x2BB6
#define PAL_DIM      0x2BF7
#define PAL_BLACK    0x2C38
#define PAL_IDENTITY 0x2C49

/* the control bindings DS:006A..0078 hold DS addresses 7Ah + scancode */
enum { KEY_NOSE_DOWN, KEY_NOSE_UP, KEY_LEFT, KEY_RIGHT, KEY_THRUST, KEY_FIRE, KEY_MISSILE, KEY_PAUSE };
static int key_held(int k) { return g_key_state[(uint16_t)(g_key_bind[k] - 0x7A) & 0x7F] == 0; }

/* `repne scasb` for a 00h byte over the 128-byte key table, then `jcxz`:
 * a key is reported down only if found before the last entry (scancode
 * 7Fh leaves CX = 0 and counts as no key). */
static int any_key_down(void) {
    for (int i = 0; i < 0x7F; i++)
        if (g_key_state[i] == 0) return 1;
    return 0;
}

/* 0x001E-0x0053: open "VIRUS.ART" (then "A:VIRUS.ART") and read 7CE5h
 * bytes into segment 3905h; the rest of the buffer keeps what the load
 * image holds there. */
static void load_art(void) {
    static const char *names[] = { "VIRUS.ART", "Virus.art", "virus.art", "Virus.ART" };
    FILE *f = NULL;
    char path[1100];
    for (size_t i = 0; i < sizeof names / sizeof names[0] && !f; i++) {
        snprintf(path, sizeof path, "%s/%s", sys_data_dir(), names[i]);
        f = fopen(path, "rb");
    }
    if (!f) {
        fputs("Can't find VIRUS.ART: Program terminated.\n", stdout);     /* DS:B5D6 */
        sys_exit(1);
    }
    memcpy(g_art + 0x7CE5, vd_art_tail, sizeof vd_art_tail);
    size_t n = fread(g_art, 1, 0x7CE5, f);   /* short reads are not checked by the original */
    (void)n;
    fclose(f);
}

/* 0x0093: seed the random generator, then step it n times, n = (1/100 s
 * xor seconds xor minutes) of the DOS time (n = 0 means 256). */
static void seed_rng(void) {
    int h, m, s, cs;
    sys_dos_time(&h, &m, &s, &cs);
    g_rng[0] = 0x1234; g_rng[1] = 0xDFAB; g_rng[2] = 0x5678; g_rng[3] = 0xF2E7;
    uint8_t n = (uint8_t)(cs ^ s ^ m);
    do (void)rng(); while (--n);
}

/* 0x0149 restart_from_title */
static void restart_from_title(void) {
    S(0) = 0;
    build_maps();
    g_wave = 0;
    S(0) = 0;
    wave_spawn();
    title_sequence();
    clear_page();
    video_set_palette(PAL_GAME);
}

/* 0x016D new_game */
static void new_game(void) {
    g_score = 0;
    g_score_shown = (g_score_shown & 0xFFFF0000u) | 0x1E61u;   /* only the low word is set */
    g_next_bonus = 5000;
    g_frame_count = 0;
    particles_reset();
    g_lives = 3;
    g_missiles = 3;
}

/* 0x01A0 start_life */
static void start_life(void) {
    g_fuel = 0x0E00;
    g_player_hit = 0;
    g_player_dead = 0;
    g_demo_flags = 0;
    g_demo_attitude = 0;
    g_demo_target = 0x2662;
    g_ship_airborne = 0;
    g_missile_latch = 0xFF;
    g_ship_tilt = 0;
    g_ship_heading = 0;
    g_kbd_tilt = 0;
    g_kbd_heading = 0;
    g_demo_launch = 5;
    g_ship_pos[0] = 0x400; g_ship_pos[1] = 0x3CA; g_ship_pos[2] = 0x400;
    g_ship_vel[0] = 0; g_ship_vel[1] = 0; g_ship_vel[2] = 0;
    g_cam[0] = 0x400; g_cam[1] = 0x200; g_cam[2] = 0x400;
    hud_redraw_all();
}

/* The pause menu's items: the colour code byte inside each item's string
 * (0Fh white = selected, 0Eh grey). */
static const uint16_t item_colour_bytes[6][2] = {
    { 0xB3BE, 0 }, { 0xB3CF, 0 }, { 0xB3E6, 0 }, { 0xB3F8, 0xB406 }, { 0xB415, 0xB425 }, { 0xB436, 0 },
};

/* 0x02CA-0x059D: the pause / options menu.  Drawn on the page being shown
 * (the draw page is toggled around the drawing), over the frozen game
 * picture.  Returns FLOW_CONTINUE to resume the game loop. */
static Flow pause_menu(void) {
menu:
    S(0x28) = 1;                                       /* box to be drawn */
    sound_stop_all();
    if (g_ctrl_mode == 2) mouse_set_pos(0x3F, 0x50);   /* item 0 */
    video_set_palette(PAL_DIM);
    uint8_t dl = 0;                                    /* selected item */
    int8_t dh = 0;                                     /* cheat sequence state */
    for (;;) {
        /* 0x02ED: wait until the selecting controls are released */
        for (;;) {
            if (g_ctrl_mode == 2) {
                int16_t mx, my;
                uint16_t mb;
                mouse_read(&mx, &my, &mb);
                if (!(mb & 1)) break;
            } else if (g_ctrl_mode == 1) {
                joystick_read();
                if (!(S(4) & 2)) break;
            } else if (!key_held(KEY_NOSE_DOWN) && !key_held(KEY_NOSE_UP) && !key_held(KEY_THRUST) &&
                       !key_held(KEY_FIRE)) {
                break;
            }
            sys_idle();
        }
        /* 0x033D: highlight the selected item */
        for (int i = 0; i < 6; i++)
            for (int k = 0; k < 2; k++)
                if (item_colour_bytes[i][k]) *TXT(item_colour_bytes[i][k]) = i == dl ? 0x0F : 0x0E;
        g_draw_page ^= 0x200;
        if (S(0x28)) {                                 /* 0x03B8: box x 96..223, y 78..141, colour 3 */
            uint16_t di = 0x0C30;
            for (int r = 0; r < 0x40; r++, di += 0x28) draw_hspan(di, 0x60, 0x80, 3);
            S(0x28) = 0;
        }
        print_string(TXT(0xB3BA));                     /* Resume / Redefine / Abandon */
        print_string(TXT(g_sound_off ? 0xB402 : 0xB3F4));
        print_string(TXT(g_shadows_off ? 0xB421 : 0xB411));
        print_string(TXT(0xB432));                     /* Return to MSDOS */
        g_draw_page ^= 0x200;

        /* input until something changes */
        int select = 0;
        for (;;) {
            sys_idle();
            if (g_ctrl_mode == 1) {                    /* 0x0574 joystick */
                g_stick_raw = 1;                       /* port: the menu reads the stick unshaped */
                joystick_read();
                g_stick_raw = 0;
                int16_t item = (int16_t)((g_joy_y >> 3) - 10);
                if (item < 0) item = 0;
                if ((uint8_t)item != dl) { dl = (uint8_t)item; break; }
                if (S(4) & 2) { select = 1; break; }
                continue;
            }
            if (g_ctrl_mode == 2) {                    /* 0x054A mouse */
                int16_t mx, my;
                uint16_t mb;
                mouse_read(&mx, &my, &mb);
                int16_t item = (int16_t)(((uint16_t)my >> 3) - 10);
                if (item < 0) item = 0;
                if ((uint8_t)item != dl) { dl = (uint8_t)item; break; }
                if (mb & 1) { select = 1; break; }
                continue;
            }
            /* 0x043D keyboard */
            if (key_held(KEY_NOSE_DOWN) && dl != 0) { dl--; break; }
            if (key_held(KEY_NOSE_UP) && dl != 5) { dl++; break; }
            if (key_held(KEY_LEFT)) {                  /* 0x04F8: the cheat sequence */
                if (dh == 0 && dl == 3) { dh = 1; continue; }
                if (dh == 1 && dl != 3) {
                    if (dl == 1) { dh = 2; continue; }
                    dh = (int8_t)-dh;
                }
                if (dh == 2 && dl != 1) {
                    if (dl == 2) { dh = 3; continue; }
                    dh--;
                }
                if (dh == 3 && dl != 2) {
                    if (dl == 0) g_cheat ^= 0xFF;      /* 0x0540 */
                    dh = (int8_t)-dh;
                }
                continue;
            }
            if (key_held(KEY_THRUST) || key_held(KEY_FIRE)) { select = 1; break; }
        }
        if (!select) continue;

        /* 0x0482: select */
        switch (dl) {
        case 0:                                        /* Resume Game */
            video_set_palette(PAL_GAME);
            if (g_ctrl_mode == 2) mouse_set_pos(0x3F, 0x3F);
            kbd_install();
            if (g_ctrl_mode != 0) kbd_restore();
            return FLOW_CONTINUE;
        case 1:                                        /* Redefine Controls */
            define_controls();
            clear_page();
            hud_redraw_all();
            goto menu;
        case 2:                                        /* Abandon Game */
            return FLOW_TITLE;
        case 3:                                        /* Sound On / Off */
            g_sound_off = (uint8_t)~g_sound_off;
            dl = 3;
            S(0x28)++;
            break;
        case 4:                                        /* Shadows On / Off */
            g_shadows_off = (uint8_t)~g_shadows_off;
            dl = 4;
            S(0x28)++;
            break;
        default:                                       /* Return to MSDOS */
            timer_remove();
            kbd_restore();
            sys_exit(0);
        }
    }
}

/* 0x0222-0x02C7: one displayed frame per iteration. */
static Flow game_loop(void) {
    for (;;) {
        uint64_t prof0 = plat_time_us();        /* port: timing (Dreamcast console) */
        g_frame_count++;
        update_spin_matrices();
        objects_update();
        particles_update();
        Flow f = player_update();
        if (f) return f;
        clear_view();
        render_landscape();
        g_prof_us[PROF_GAME] += plat_time_us() - prof0;
        video_flip_page();
        reset_depth_buckets();
        f = wave_check_complete();
        if (f) return f;
        score_update();
        target_queue_update();

        if (g_demo_mode && !g_cheat) {                 /* 0x0247: any key ends the demo */
            if (g_ctrl_mode == 0) {
                if (!any_key_down()) continue;
            } else {
                if (!bios_key_waiting()) continue;
                bios_read_char();
            }
            sound_stop_all();
            return FLOW_TITLE;
        }
        if (g_ctrl_mode != 0) {                        /* 0x0289: Esc pauses; the key is kept */
            g_dos_key = 0;
            if (!bios_key_waiting()) continue;
            g_dos_key = bios_read_char();
            if (g_dos_key != 0x1B) continue;
        } else {
            if (!key_held(KEY_PAUSE)) continue;
            if (g_cheat && key_held(KEY_THRUST)) {     /* cheat: pause + thrust toggles the demo */
                g_demo_mode ^= 0xFF;
                continue;
            }
        }
        f = pause_menu();
        if (f) return f;
    }
}

/* 0x0000 */
void game_main(void) {
    load_art();
    g_orig_video_mode = 3;                             /* INT 10h AH=0Fh */
    video_mode_0d();
    g_vga_dac = 0;
    if (sys_vga_colours()) {                           /* any command-line argument (0x006D) */
        video_set_palette(PAL_IDENTITY);
        g_vga_dac = 1;
    }
    kbd_install();
    timer_install();
    video_set_palette(PAL_GAME);
    g_level_built = -1;                                /* no height map yet */
    seed_rng();
    g_best_score = 0;
    g_cheat = 0;
    S(0x2A) = 0;
    S(0x2C) = 0;
    make_rot_matrix(g_mat_identity);
    define_controls();
    video_set_palette(PAL_DIM);
    video_set_palette(PAL_BLACK);
    show_title_picture();
    video_set_palette(PAL_DIM);
    video_set_palette(PAL_GAME);
    S(0) = 0;
    build_maps();
    g_wave = 0;
    S(0) = 0;
    wave_spawn();
    video_set_palette(PAL_DIM);
    video_set_palette(PAL_BLACK);
    title_sequence();
    clear_page();
    video_set_palette(PAL_GAME);

    Flow f = FLOW_NEW_GAME;
    for (;;) {
        if (f == FLOW_TITLE) restart_from_title();
        if (f == FLOW_TITLE || f == FLOW_NEW_GAME) new_game();
        start_life();
        sys_pace_game(1);
        f = game_loop();
        sys_pace_game(0);
    }
}

int main(int argc, char **argv) {
    sys_init(argc, argv);
    game_main();
    return 0;
}
