/*
 * text.c - the string printer (0x8AC7, 0x8ABF) and the glyph renderers
 * (0x7D80, 0x7EAF, 0x7FDE, 0x810D, 0x823C, 0x836B, 0x849A, 0x85C9, 0x86F8,
 * 0x8827).
 *
 * Strings live in the data segment: [int16 x, int16 y] (print_string only),
 * then bytes: 00h end, 01h-1Eh colour code (renderer DS:B890[code]), 1Fh
 * followed by a new int16 x, y, 20h and up a character.  The font is at
 * DS:F3B0: 10 bytes per character 20h..8Bh, nine rows (bit 7 = leftmost
 * pixel) and a signed advance.  The text cursor is the scratch pair
 * DS:0002 (x) / DS:0004 (y); DS:0000 holds the last character.
 */
#include "virus.h"
#include "render.h"
#include <stdint.h>

#define FONT_DS      0xF3B0u           /* glyph records, 20h..8Bh */
#define RENDERER_TBL 0xB890u           /* uint16 renderer address per colour code */


/* The colour each glyph renderer draws in (the immediate `mov al, C` that
 * distinguishes the ten copies of the routine). */
static uint8_t renderer_colour(uint16_t fn) {
    switch (fn) {
    case 0x7D80: return 0;
    case 0x8827: return 1;
    case 0x849A: return 2;
    case 0x836B: return 3;
    case 0x7FDE: return 4;
    case 0x823C: return 6;
    case 0x85C9: return 9;
    case 0x86F8: return 10;
    case 0x810D: return 14;
    case 0x7EAF: return 15;
    }
    return 15;                         /* not reached: codes 10h-1Eh are never used */
}

/* One glyph renderer: character DS:0000 at (DS:0002, DS:0004) on the draw
 * page, then DS:0002 += its advance (also when clipped: 0x7FC5).  Returns
 * the advance, which the routine leaves sign-extended in AX (`cbw`). */
static int8_t draw_glyph(uint8_t ch) {
    /* the original indexes the font with any byte >= 20h; the strings only
     * use 20h..8Bh, the 108 glyphs of the font */
    uint16_t rec = (uint16_t)(FONT_DS + (uint8_t)(ch - 0x20) * 10u);
    const uint8_t *g = rec + 10u <= VD_DS_SIZE ? &vd_ds[rec] : g_font;
    R2->glyph(g_draw_page, g, S(2), S(4), renderer_colour(g_glyph_fn));
    int8_t adv = (int8_t)g[9];
    S(2) = (int16_t)(S(2) + adv);
    return adv;
}

/* 0x8ADB..0x8B15, the string loop shared by both entries.  The word stored
 * at DS:0000 is AX: the character in AL, and in AH what the code left
 * there: 0Ah from `mov ax, 0A05h` at 0x8AE5 for the first character after
 * an entry, a colour code or a position code, otherwise the sign of the
 * previous glyph's advance (`cbw` at the end of the glyph routine). */
static const uint8_t *print_loop(const uint8_t *s) {
    uint8_t ah = 0x0A;
    for (;;) {
        uint8_t c = *s++;
        if (c == 0) return s;
        if (c == 0x1F) {                                   /* 0x8AF2 -> 0x8ACD */
            S(2) = (int16_t)(s[0] | s[1] << 8);
            S(4) = (int16_t)(s[2] | s[3] << 8);
            s += 4;
            ah = 0x0A;
        } else if (c < 0x1F) {                             /* 0x8B07 */
            g_glyph_fn = c < 16 ? g_glyph_fn_by_code[c] : vd_u16((uint16_t)(RENDERER_TBL + 2u * c));
            ah = 0x0A;
        } else {
            S(0) = (int16_t)(ah << 8 | c);                 /* 0x8AF7 */
            ah = draw_glyph(c) < 0 ? 0xFF : 0x00;
        }
    }
}

/* The strings of the data segment by DS offset (mutable copies where the
 * game patches them; everything else straight from the image, read only). */
uint8_t *TXT(uint16_t off) {
    if (off >= 0xAFA6 && off < 0xAFA6 + sizeof g_text) return &g_text[off - 0xAFA6];
    if (off >= 0xB55F && off < 0xB55F + sizeof g_text_names) return &g_text_names[off - 0xB55F];
    if (off >= 0x2F4C && off < 0x2F4C + sizeof g_popup_text) return &g_popup_text[off - 0x2F4C];
    return (uint8_t *)(uintptr_t)&vd_ds[off];   /* constant: never written through */
}

/* 0x8AC7: the string starts with its position. Returns the byte after the
 * terminator (the original leaves DI there). */
const uint8_t *print_string(const uint8_t *s) {
    g_glyph_fn = 0x7EAF;                                   /* colour 15 */
    S(2) = (int16_t)(s[0] | s[1] << 8);
    S(4) = (int16_t)(s[2] | s[3] << 8);
    return print_loop(s + 4);
}

/* 0x8ABF: the string is printed at the current cursor DS:0002/0004. */
const uint8_t *print_string_at_cursor(const uint8_t *s) {
    g_glyph_fn = 0x7EAF;
    return print_loop(s);
}
