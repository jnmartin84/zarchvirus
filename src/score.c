/*
 * score.c - numbers and the score (0x401D, 0x5474..0x5689): the decimal
 * formatter, the right-aligned number field, the score display in the
 * status strip with its 5000-point bonus, and the floating score popups
 * (their spawner 0x401D and their bucket routine 0x568A).
 *
 * Numbers are printed through text records in the data segment, patched in
 * place: DS:B5C3 {x, y, 0Fh, digits} for the status strip and the
 * wave-complete screen, DS:2F4C {x, y, colour code, digits} for the popup
 * (one buffer shared by every popup).
 */
#include "virus.h"

#define NUMBER_TEXT 0xB5C3u            /* x, y, 0Fh (colour code), digits from B5C8 */
#define POPUP_TEXT  0x2F4Cu            /* x, y, colour code (DS:2F50), digits from 2F51 */


/* 0x54A9: the signed 32-bit number hi:lo in decimal at out, NUL-terminated;
 * returns the terminator (the original's DI).  Negative numbers get a
 * '-'; magnitudes of 1 000 000 and more print "-huge-" (after that '-').
 * The digits come from repeated subtraction of 100000, 10000 (32-bit),
 * 1000, 100, 10 (16-bit), starting at the largest power not above the
 * number (no leading zeros). */
static uint8_t *format_decimal(uint8_t *out, uint16_t hi, uint16_t lo) {
    uint32_t v = (uint32_t)hi << 16 | lo;
    if (hi & 0x8000) {
        v = 0u - v;
        *out++ = '-';
    }
    if (v >= 1000000u) {                                   /* CX > 0Fh, or 0Fh and DX >= 4240h */
        static const char huge[] = "-huge-";
        for (int i = 0; i < 7; i++) out[i] = (uint8_t)huge[i];
        return out + 6;
    }
    static const uint32_t pw[] = { 100000u, 10000u, 1000u, 100u, 10u };
    int started = 0;
    for (int k = 0; k < 5; k++) {
        if (!started && v < pw[k]) continue;
        started = 1;
        uint8_t digit = 0;
        while (v >= pw[k]) { v -= pw[k]; digit++; }
        *out++ = (uint8_t)('0' + digit);
    }
    *out++ = (uint8_t)('0' + v);
    *out = 0;
    return out;
}

/* 0x549F: number_text = {x, y, 0Fh, digits of hi:lo}; returns the number
 * of characters (DI - B5C8h). */
static uint16_t number_text_set(uint16_t x, uint16_t y, uint16_t hi, uint16_t lo) {
    uint8_t *t = TXT(NUMBER_TEXT);
    rec_put(t, x);
    rec_put(t + 2, y);
    return (uint16_t)(format_decimal(t + 5, hi, lo) - (t + 5));
}

/* 0x5474: hi:lo right-aligned in a field of 7 characters (8 pixels each)
 * starting at (x, y). */
void print_number_right7(int16_t x, int16_t y, uint16_t hi, uint16_t lo) {
    uint16_t len = number_text_set((uint16_t)x, (uint16_t)y, hi, lo);
    uint8_t *t = TXT(NUMBER_TEXT);
    uint16_t ax = rec_get(t);
    uint16_t sub = ax & 7;
    ax = (uint16_t)((uint16_t)((ax >> 3) + 7 - len) << 3);
    rec_put(t, (uint16_t)(ax + sub));
    print_string(t);
}

/* 0x5618: the score field, rows 8..15 x 64..119 of the draw page, in the
 * strip colour 4.  PORT: the original saves DI/BX/CX around the span calls
 * in [0], [2], [4] while DS = 3898h, i.e. in 3898:0000..0005 (not the
 * scratch block); nothing reads them back there and the port's 3898h data
 * is read-only, so that is not reproduced. */
static void score_clear_area(void) {
    for (uint16_t i = 0; i < 8; i++) draw_hspan((uint16_t)(0x140 + 40 * i), 0x40, 0x38, 4);
}

/* 0x5588: (entered by `jmp` at the end of hud_redraw_all) draw the score on
 * both pages, right-aligned to x = 112, after the extra-life bonus: at each
 * multiple of 5000 (next_bonus, a signed 32-bit compare) one life and one
 * missile more and the whole strip redrawn (hud_redraw_all, which comes
 * back here). */
void score_redraw_force(void) {
    g_score_shown = g_score;
    if ((int32_t)g_score >= (int32_t)g_next_bonus) {
        g_next_bonus += 5000;
        g_lives++;
        g_missiles++;
        hud_redraw_all();
    }
    /* x gets whatever AX holds and is replaced at once */
    uint16_t len = number_text_set(0, 8, (uint16_t)(g_score >> 16), (uint16_t)g_score);
    rec_put(TXT(NUMBER_TEXT), (uint16_t)((uint16_t)(0xE - len) << 3));
    g_draw_page ^= 0x200;
    score_clear_area();
    print_string(TXT(NUMBER_TEXT));
    g_draw_page ^= 0x200;
    score_clear_area();
    print_string(TXT(NUMBER_TEXT));
}

/* 0x5592: (main loop, every frame) redraw the score if it changed. */
void score_update(void) {
    if (g_score == g_score_shown) return;
    score_redraw_force();
}

/* 0x401D: a floating score popup showing hi:lo at S(0..4): the digits go
 * to the shared popup text, then a particle (handler 0x4C12, life 10, no
 * velocity) is spawned.  S(0..0xE) and S(0x12..0x1C) are preserved; S(0x10)
 * is left with the spawn's velocity jitter. */
void score_popup_spawn(uint16_t hi, uint16_t lo) {
    g_popup_new = 0xFF;
    int16_t save[15];
    for (int i = 0; i < 15; i++) save[i] = S(2 * i);
    format_decimal(TXT(POPUP_TEXT + 5), hi, lo);
    S(6) = 0x10;
    S(0x16) = 0xA;
    S(8) = 0;
    S(0x18) = 0x4C12;
    spawn_particle_still();
    for (int i = 0; i < 15; i++)
        if (i != 8) S(2 * i) = save[i];                     /* all but S(0x10) */
}

/* 0x568A: the bucket routine of a score popup: rec = {sx, sy} (after the
 * routine word).  The popup text is printed with its top left at (sx, sy)
 * (no 16-row offset, unlike the dots), unless sy < 10h, which would reach
 * into the status strip. */
const uint8_t *bucket_draw_score_popup(const uint8_t *rec) {
    uint16_t x = rec_get(rec);
    uint16_t y = rec_get(rec + 2);
    if ((int16_t)y >= 0x10) {
        uint8_t *t = TXT(POPUP_TEXT);
        rec_put(t, x);
        rec_put(t + 2, y);
        print_string(t);
    }
    return rec + 4;
}
