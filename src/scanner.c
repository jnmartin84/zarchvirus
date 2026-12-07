/*
 * scanner.c - the scanner (the 64x64 map at the top left of the screen)
 * and the bars below it: infect_cell (0x4218), scanner_blank_block
 * (0x51CC), hud_draw_scanner (0x52B1) with the scanner dot routines
 * (0x56A3..0x5922).
 *
 * The scanner bitmap DS:1A58 (g_scanner) is 64 rows of 32 bytes: 8 bytes
 * of plane 0, then planes 1, 2, 3 (bit 7 = leftmost pixel).  It is built
 * with the maps (f_0E02) and changed by the infection and by destroyed
 * type-0Bh features.  World (x, z) -> scanner pixel: col = (x + 8000h) >> 10,
 * row = -(z + 8000h) >> 10 (16-bit, unsigned shifts; +z is up).
 */
#include "virus.h"
#include "render.h"

#define MASK1_GFX 0x660u               /* 3898:0660: 80h >> (col & 7) */
#define MASK2_GFX 0x668u               /* 3898:0668: two pixels, col-1 and col (col, col+1 at col & 7 == 0) */
#define DOTS_DS   0x2258u              /* g_scan_dots */
#define DOTS_MAX  (sizeof g_scan_dots / sizeof g_scan_dots[0])

static uint16_t scan_col(int16_t x) { return (uint16_t)((uint16_t)(x + 0x8000) >> 10); }
static uint16_t scan_row(int16_t z) { return (uint16_t)((uint16_t)(0u - (uint16_t)(z + 0x8000)) >> 10); }

/* The plane-0 byte of scanner pixel (col, row); the other planes are at +8,
 * +16, +24. */
static uint8_t *scan_byte(uint16_t col, uint16_t row) { return &g_scanner[row * 32u + (col >> 3)]; }

/* 0x4218: a virus spore or scatter infects the land at S(0) = x, S(4) = z
 * (S(2) = y).  Nothing happens over the sea and the shore (the
 * cell east and north of it is tested: (x>>8)+1, (z>>8)+1, wrapping) or on
 * the launch pad (height 420h).  The scanner pixel turns colour 12 unless
 * it is colour 0 (a blacked-out block); the map cell (rounded to the
 * nearest) gets the infected bit; an intact feature of type 1..3 there
 * lowers S(2) by B8h and becomes the newest infection target (slot 3). */
void infect_cell(void) {
    uint16_t type;
    uint16_t cx = (uint16_t)(((((uint16_t)S(0) >> 8) + 1u) & 0xFFu) << 8);
    uint16_t dx = (uint16_t)(((((uint16_t)S(4) >> 8) + 1u) & 0xFFu) << 8);
    int16_t h = land_height_at(cx, dx, &type);
    if (h > 0x510 || h == 0x420) return;
    uint16_t col = scan_col(S(0)), row = scan_row(S(4));
    uint8_t mask = vd_gfx[MASK1_GFX + (col & 7)];
    uint8_t *b = scan_byte(col, row);
    if ((b[0] | b[8] | b[16] | b[24]) & mask) {
        b[0] &= (uint8_t)~mask;
        b[8] &= (uint8_t)~mask;
        b[16] |= mask;
        b[24] |= mask;
    }
    uint16_t cell = (uint16_t)(((uint16_t)(S(4) + 0x80) & 0xFF00u) | ((uint16_t)(S(0) + 0x80) >> 8));
    g_omap[cell] |= 0x20;
    uint8_t t = g_omap[cell] & 0x1F;
    if (t == 0 || t >= 4) return;
    S(2) = (int16_t)(S(2) - 0xB8);
    g_target_queue[9] = S(0);
    g_target_queue[10] = S(2);
    g_target_queue[11] = S(4);
}

/* 0x51CC: a feature of type 0Bh (the spinning objects on masts) was
 * destroyed or touched: the 8x8 scanner pixels of the 2000h x 2000h block
 * of the world around S(0) = x, S(4) = z turn colour 0, which also stops
 * dots and the infection colour there.
 * S(0), S(4) step through the block and S(0xE), S(0xC) count (S(0xC) is
 * left 0; the others are restored).  (The caller at 0x3354 saves BX, the map
 * cell, around the call; the routine does not use it.) */
void scanner_blank_block(void) {
    int16_t s0 = S(0), s4 = S(4), se = S(0xE);
    uint16_t cx = (uint16_t)(((uint16_t)(S(0) + 0x1000) & 0xE000u) - 0x1000u);
    uint16_t dx = (uint16_t)(((uint16_t)(S(4) + 0x1000) & 0xE000u) - 0x0A00u);
    S(0xE) = 8;
    do {
        S(0xC) = 8;
        do {
            S(0) = (int16_t)cx;
            S(4) = (int16_t)dx;
            uint16_t col = scan_col(S(0)), row = scan_row(S(4));
            uint8_t keep = (uint8_t)~vd_gfx[MASK1_GFX + (col & 7)];
            uint8_t *b = scan_byte(col, row);
            b[0] &= keep;
            b[8] &= keep;
            b[16] &= keep;
            b[24] &= keep;
            cx = (uint16_t)((uint16_t)S(0) + 0x400);
            dx = (uint16_t)S(4);
        } while (--S(0xC) != 0);
        cx = (uint16_t)(cx - 0x2000);
        dx = (uint16_t)(dx + 0x400);
    } while (--S(0xE) != 0);
    S(0) = s0;
    S(4) = s4;
    S(0xE) = se;
}

/* The scanner dot routines 0x56A3, 0x56F3, 0x5743, 0x5793, 0x57E3, 0x5833,
 * 0x5883, 0x58D3: eight copies differing only in the colour they write. */
static int plot_colour(uint16_t fn) {
    switch (fn) {
    case 0x56A3: return 0;
    case 0x56F3: return 2;
    case 0x5743: return 3;
    case 0x5793: return 5;
    case 0x57E3: return 7;
    case 0x5833: return 11;
    case 0x5883: return 13;
    case 0x58D3: return 15;
    }
    return -1;
}

/* One dot routine: a 2x1 dot at scanner pixel (col, row) of the draw page,
 * skipped where either pixel is colour 0 (the scanner's blacked-out parts;
 * read mode 1, colour compare 0), drawn with write mode 2 through the
 * two-pixel mask. */
static void scanner_plot(uint16_t col, uint16_t row, uint8_t colour) {
    if (col >= 0x140 || row >= 0xB8) return;              /* never, for 0..63 */
    uint8_t mask = vd_gfx[MASK2_GFX + (col & 7)];
    uint16_t off = (uint16_t)(row * 40u + (col >> 3));
    if (R2->colour0_bits(g_draw_page, off) & mask) return;
    R2->mask8(g_draw_page, off, mask, colour);
}

/* Two rows of a bar under the scanner, from x = 64 (0x896A twice). */
static void bar(uint16_t row_off, int16_t w, uint8_t colour) {
    draw_hspan(row_off, 0x40, w, colour);
    draw_hspan((uint16_t)(row_off + 40), 0x40, w, colour);
}

/* 0x52B1: (from render_landscape, every frame) the scanner bitmap to the
 * top left of the draw page, the dots of the frame (objects, then the ship
 * in white) and the bars: fuel (rows 17-18, colour 11; blinking and
 * beeping when low in flight), altitude (rows 20-21, colour 2) and, in
 * cheat mode, the particle count (rows 23-24, colour 3), which also refills
 * fuel, missiles and lives. */
void hud_draw_scanner(void) {
    /* write mode 0, one plane at a time: 64 rows of 8 bytes */
    R2->blit_planar(g_draw_page, 0, g_scanner, 64, 8, 32, 8);

    /* 0x5309: the ship's dot ends the list */
    uint16_t n = (uint16_t)((g_scan_dots_end - DOTS_DS) / 6);
    if (n < DOTS_MAX) {                /* PORT: the original has no bound (64 objects never fill it) */
        g_scan_dots[n].x = g_cam[0];
        g_scan_dots[n].z = g_cam[2];
        g_scan_dots[n].colour = 0xF;
    }
    g_scan_dots_end = (uint16_t)(g_scan_dots_end + 6);
    uint16_t si = DOTS_DS;
    do {
        uint16_t i = (uint16_t)((si - DOTS_DS) / 6);
        si = (uint16_t)(si + 6);
        if (i >= DOTS_MAX) break;      /* PORT: see above */
        const ScanDot *d = &g_scan_dots[i];
        uint16_t c = d->colour;
        /* PORT: colours >= 16 (never used) would index past the table */
        int colour = plot_colour(c < 16 ? g_scanner_plot[c] : 0);
        if (colour >= 0) scanner_plot(scan_col(d->x), scan_row(d->z), (uint8_t)colour);
    } while (si != g_scan_dots_end);
    g_scan_dots_last_end = g_scan_dots_end;
    g_scan_dots_end = DOTS_DS;

    /* 0x5376: fuel */
    int16_t f = g_fuel;
    if (f != 0) {
        int show = 1;
        if (g_ship_airborne && f <= 0x2AA) {
            if (f < 0x155) {                               /* 0x53D2 */
                if (g_fuel_critical == 0) g_fuel_critical = 0xFF;
                if ((g_frame_count & 3) == 0) { sfx_fuel_alarm(); esnd_event(ES_ALARM, 0, 0, 0, 0); }
                if (g_frame_count & 2) show = 0;
            } else {
                if ((g_frame_count & 7) == 0) { sfx_fuel_alarm(); esnd_event(ES_ALARM, 0, 0, 0, 0); }
                if (g_frame_count & 4) show = 0;
            }
        }
        if (show) {
            int16_t w = sar16(f, 4);
            if (w >= 1) bar(0x2A8, w, 11);
        }
    }
    /* 0x53F1: altitude above sea level */
    int16_t a = sar16((int16_t)(0x560 - g_ship_pos[1]), 7);
    if (a >= 1) bar(0x320, a, 2);
    /* 0x542A */
    if (g_cheat) {
        bar(0x398, (int16_t)((uint16_t)g_particle_count >> 1), 3);
        g_fuel = 0xFFF;
        g_missiles = 5;
        if (g_lives < 3) g_lives = 3;
    }
}
