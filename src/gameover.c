/*
 * gameover.c - game over: the high-score table and the name entry
 * (0x7A52-0x7D01), entered by `jmp 0x7A52` from the ship's death sequence
 * (0x377D) after the last life.
 *
 * The table (DS:B447) holds ten {u32 score, char name[24]} entries, best
 * first; '_' pads the names.  A new entry is typed on the table page:
 * characters 20h..7Ah, up to 23, Backspace / Del erase, Enter ends; after
 * 3000 timer ticks (~54 s) without a key the name is what was typed, or
 * "Mr Lazy".  The attract demo enters "Virus/Chris Sawyer".
 */
#include <string.h>
#include "virus.h"

#define HS_NAME_LEN 24
#define HS_DS       0xB447u
#define HS_SIZE     0x1Cu

/* Advance width of a character: byte 9 of its font record (DS:F3B0, 10
 * bytes per character from 20h), read unsigned (`xor ah, ah`). */
static uint16_t advance(uint8_t c) { return g_font[(uint8_t)(c - 0x20) * 10u + 9u]; }

static uint16_t hs_hi(int i) { return (uint16_t)(g_hiscores[i].score >> 16); }
static uint16_t hs_lo(int i) { return (uint16_t)g_hiscores[i].score; }

/* 0x7A52.  Returns where the original jumps: 0x016D (new game: a key was
 * pressed at "Press SPACE") or 0x0149 (title, after two timeouts). */
Flow game_over_high_scores(void) {
    /* BX on entry, used by the slot search below: what f_5B50 (0x3774)
     * leaves, the font record of the last glyph of its prompt ('>') + 9. */
    uint16_t bx = 0xF4E5;
    uint16_t hi = (uint16_t)(g_score >> 16);
    int slot = 0;
    int16_t row_y = 0;

    /* DS:2B70 (the score popup flag) is reused as "new entry". */
    g_popup_new = 0;
    int qualifies;
    if ((int16_t)hi < (int16_t)hs_hi(9)) qualifies = 0;
    else if (hi != hs_hi(9)) qualifies = 1;
    else {
        bx = (uint16_t)g_score;
        qualifies = bx > hs_lo(9);
    }
    if (qualifies) {
        g_popup_new = 0xFF;
        /* From entry 8 up, stop below the first entry the score does not
         * beat.  When the high words are equal the low words are compared,
         * but the score's low word is in BX only if it was loaded above
         * (high word equal to entry 9's); otherwise BX still holds the
         * value from f_5B50.  The original's last pass compares with the
         * four bytes before the table (DS:B42B); its result is ignored. */
        for (int k = 8; k >= 0; k--) {
            if ((int16_t)hi < (int16_t)hs_hi(k) || (hi == hs_hi(k) && bx < hs_lo(k))) {
                slot = k + 1;
                break;
            }
        }
        row_y = (int16_t)(slot * 9 + 0x50);
        for (int k = 9; k > slot; k--) g_hiscores[k] = g_hiscores[k - 1];
        g_hiscores[slot].score = g_score;
        memcpy(g_hiscores[slot].name, TXT(0xB5A7), HS_NAME_LEN);   /* "_" x 23 */
    }

    /* 0x7AC3: the table */
    clear_page();
    print_string(TXT(0xB35D));          /* "Scores which I have deigned to take note of, so far:" */
    for (int i = 0; i < 10; i++) {
        int16_t y = (int16_t)(0x50 + 9 * i);
        print_number_right7(0x3C, y, hs_hi(i), hs_lo(i));
        S(2) = 0x87;
        S(4) = y;
        print_string_at_cursor(g_hiscores[i].name);
    }
    bx = 0x50 + 9 * 10;                 /* the row y the loop leaves in BX: AAh */
    video_flip_page();
    g_draw_page ^= 0x200;               /* keep drawing on the page shown */

    /* 0x7B15: the best score of the session, outside the demo.  BUG
     * (reproduced): with a larger high word the low word stored is BX = AAh;
     * with equal high words the score's high word is compared (unsigned)
     * with the best's low word. */
    if (!g_demo_mode) {
        uint16_t best_hi = (uint16_t)(g_best_score >> 16), best_lo = (uint16_t)g_best_score;
        int store = 0;
        if ((int16_t)hi > (int16_t)best_hi) store = 1;
        else if (hi == best_hi) {
            bx = (uint16_t)g_score;
            store = !(hi < best_lo);
        }
        if (store) g_best_score = (uint32_t)hi << 16 | bx;
    }

    if (g_popup_new) {
        uint8_t *name = g_hiscores[slot].name;
        if (g_demo_mode) {                                      /* 0x7C8A */
            memcpy(name, TXT(0xB58F), HS_NAME_LEN);              /* "Virus/Chris Sawyer" */
            g_popup_new = 0;
            S(0x0E) = 0x32;
            wait_key_or_timeout();
            S(4) = row_y;
            S(2) = 0x87;
            print_string_at_cursor(TXT(0xB58F));
        } else {
            kbd_restore();                                      /* keys through DOS */
            print_string(TXT(0xB396));                          /* "PLEASE TYPE YOUR NAME (ABOVE)" */
            S(0x1C) = (int16_t)(uint16_t)(HS_DS + HS_SIZE * (unsigned)slot + 4u);
            uint16_t x = 0x87;
            S(0x0C) = 0;                                        /* characters typed */
            g_timer_ticks = 0;
            for (;;) {                                          /* 0x7B6E */
                uint16_t n = (uint16_t)S(0x0C);
                if (g_timer_ticks >= 0xBB8) {                   /* 0x7CB6: idle timeout */
                    if (n != 0) {
                        name[n] = 0;                            /* 0x7C35 */
                        break;
                    }
                    kbd_install();
                    memcpy(name, TXT(0xB577), HS_NAME_LEN);      /* "Mr Lazy" */
                    g_popup_new = 0;
                    S(2) = (int16_t)x;
                    S(4) = row_y;
                    print_string_at_cursor(TXT(0xB577));
                    break;
                }
                if (!bios_key_waiting()) {                      /* INT 21h AH=0Bh */
                    sys_idle();
                    continue;
                }
                uint8_t c = bios_read_char();                   /* INT 21h AH=07h */
                g_timer_ticks = 0;
                if (c == 0x7F || c == 0x08) {                   /* 0x7BE5: erase */
                    if (n == 0) continue;
                    n--;
                    S(0x0C) = (int16_t)n;
                    uint8_t d = name[n];
                    x = (uint16_t)(x - advance(d));
                    S(2) = (int16_t)x;
                    S(4) = row_y;
                    TXT(0xB5BF)[1] = d;                         /* {05h, c, 0Fh, 0}: c in black */
                    print_string_at_cursor(TXT(0xB5BF));
                    continue;
                }
                if (c == 0x0D) {                                /* 0x7C28: Enter */
                    kbd_install();
                    if (n == 0) {                               /* 0x7CE5 */
                        memcpy(name, TXT(0xB55F), HS_NAME_LEN);  /* "Mr Return" */
                        S(2) = (int16_t)x;
                        S(4) = row_y;
                        print_string_at_cursor(TXT(0xB55F));
                    } else {
                        name[n] = 0;
                    }
                    break;
                }
                if (c < 0x20 || c > 0x7A || n >= 0x17) continue;
                name[n] = c;
                uint8_t *echo = TXT(0xB5D0);                    /* {x, y, c, 0} */
                echo[4] = c;
                rec_put(echo, x);
                rec_put(echo + 2, (uint16_t)row_y);
                print_string(echo);
                x = (uint16_t)(x + advance(echo[4]));
                S(0x0C) = (int16_t)(n + 1);
            }
        }
    }

    /* 0x7C43 (after Enter, or an idle timeout with nothing typed, the
     * handler is installed already: the original installs it again) */
    kbd_install();
    if (wait_release_then_prompt()) {
        g_draw_page ^= 0x200;
        show_title_picture();
        g_draw_page ^= 0x200;
        if (wait_release_then_prompt()) {
            g_draw_page ^= 0x200;
            if (g_ctrl_mode) kbd_restore();
            return FLOW_TITLE;
        }
    }
    /* 0x7C4B */
    g_demo_mode = 0;
    g_draw_page ^= 0x200;
    if (g_ctrl_mode) kbd_restore();
    return FLOW_NEW_GAME;
}
