/*
 * render_soft.c - the soft backend: the original's rasterisers on the
 * byte-per-pixel EGA memory (video.c).
 *
 * The original draws with EGA write mode 2 and the bit-mask register: a
 * dummy read loads the latches, then a write of colour C sets every pixel
 * whose mask bit is 1 to C (map mask 0Fh).  On one byte per pixel that is a
 * plain store per masked pixel, so the spans and glyphs below give exactly
 * the original's pixels.
 */
#include <string.h>
#include "virus.h"
#include "render.h"


static uint8_t *page_px(uint16_t page) { return VPIX(VSEG_TO_OFF(page)); }

/* 0x896A draw_hspan, 0x89F0 draw_hspan_dither.  Clipping (0x896A-0x8977,
 * tails 0x8956-0x8966): a span starting left of 0 or ending right of 319 is
 * cut; nothing is drawn if nothing is left.  The dithered pattern byte is
 * 55h or AAh by bit 3 of the row offset (row parity when row_off = 40*y):
 * pixel x gets C ^ 8 where the pattern bit for x is set, i.e.
 * ((x + y) & 1) ? C ^ 8 : C. */
static void soft_span(uint16_t page, uint16_t row_off, int16_t x, int16_t w, uint8_t colour) {
    int bx = x, cx = w;
    if (bx < 0) {                                  /* 0x8956 */
        cx += bx;
        if (cx <= 0) return;
        bx = 0;
    }
    int dx = 320 - bx - cx;                        /* 0x896E */
    if (dx < 0) {                                  /* 0x8960 */
        cx += dx;
        if (cx <= 0) return;
    }
    /* CX = 0 is not rejected by the original: the single-byte path then
     * paints from x to the end of its byte (mask FFh >> (x & 7)). */
    if (cx == 0) cx = 8 - (bx & 7);
    uint8_t *p = page_px(page) + (uint32_t)row_off * 8u + (uint32_t)bx;
    if (colour < 0x10) {
        memset(p, colour, (size_t)cx);
        return;
    }
    uint8_t c = colour & 0x0F;
    uint8_t pat = (row_off & 8) ? 0xAA : 0x55;     /* 0x89F5; kept at 3898:0652 */
    for (int i = 0; i < cx; i++) {
        int px = bx + i;
        p[i] = (pat & (0x80 >> (px & 7))) ? (uint8_t)(c ^ 8) : c;
    }
}

/* The glyph renderers 0x7D80 .. 0x8827 (byte-identical except for the colour).
 * The original writes whole bytes through the bit mask; as 320 is a
 * multiple of 8 and a page is linear, that is pixel (x+i, y+r) = colour for
 * each set bit, where x up to 313 lets column x+7 reach pixel 320 (= pixel 0
 * of the next row) and y up to 192 lets rows 200-201 land in the page's
 * off-screen bytes 1F40h-1F8Fh. */
static void soft_glyph(uint16_t page, const uint8_t rows[9], int16_t x, int16_t y, uint8_t colour) {
    if ((uint16_t)x >= 0x13A || (uint16_t)y >= 0xC1) return;
    uint8_t *p = page_px(page) + (uint32_t)y * 320u + (uint32_t)x;
    for (int r = 0; r < 9; r++, p += 320)
        for (int i = 0; i < 8; i++)
            if (rows[r] & (0x80 >> i)) p[i] = colour;
}

/* ------------------------------------------------- polygons (0x072E, 0x0921) */

/* The edge tables at 3898:0008 (side A) and 3898:000A (side B), 4 bytes per
 * row, interleaved.  The original has no bound on them (about 400 rows fit
 * before they run into the span masks at 3898:0660); the port's tables are
 * larger and stop writing at their end. */
#define EDGE_ROWS 4096
static int16_t edge[2][EDGE_ROWS];

static void edge_put(int16_t *tab, int p, int16_t x) { if (p >= 0 && p < EDGE_ROWS) tab[p] = x; }

/* 0x083B edge_walk: x for each row of the edge (xs,ys)-(xe,ye), ye >= ys,
 * starting at entry p; returns the last entry written.  A steep edge
 * (dy >= |dx|) writes dy+2 entries (one past ye), a shallow one dy+1, so a
 * chained edge after a steep one starts a row late: reproduced exactly. */
static int edge_walk(int16_t *tab, int p, int16_t xs, int16_t ys, int16_t xe, int16_t ye) {
    edge_put(tab, p, xs);
    uint16_t dy = (uint16_t)(ye - ys);
    int16_t dx = (int16_t)(xe - xs);
    int step = 1;
    if (dx < 0) { dx = (int16_t)-dx; step = -1; }             /* 0x0884: mirror image */
    uint16_t adx = (uint16_t)dx;
    if (dy >= adx) {                                           /* steep: 0x0868 / 0x08A9 */
        uint16_t n = (uint16_t)(dy + 1);
        int16_t err = (int16_t)(dy - 2 * adx);
        do {
            if (err < 0) { err = (int16_t)(err + 2 * dy); xs = (int16_t)(xs + step); }
            err = (int16_t)(err - 2 * adx);
            p++;
            edge_put(tab, p, xs);
        } while (--n);
    } else {                                                   /* shallow: 0x084B / 0x088A */
        uint16_t n = adx;
        int16_t err = (int16_t)(adx - 2 * dy);
        do {
            if (err < 0) { err = (int16_t)(err + 2 * adx); p++; edge_put(tab, p, xs); }
            err = (int16_t)(err - 2 * dy);
            xs = (int16_t)(xs + step);
        } while (--n);
    }
    return p;
}

/* 0x07CE / 0x0AE8: the rows from ytop to ybottom.  Row offsets are the
 * original's 16-bit DI = y*40 + 280h; only rows 0..183 of the viewport are
 * drawn; each row is the span between the two tables' x (either order). */
static void fill_rows(uint16_t page, int16_t ytop, int16_t ybot, uint8_t colour) {
    uint16_t di = (uint16_t)((uint16_t)ytop * 40u + 0x280u);
    uint16_t rows = (uint16_t)(ybot - ytop + 1);
    for (int k = 0; ; k++) {
        int16_t a = k < EDGE_ROWS ? edge[0][k] : 0, b = k < EDGE_ROWS ? edge[1][k] : 0;
        if (a >= b) { int16_t t = a; a = b; b = t; }
        if ((uint16_t)(di - 0x280u) < 0x1CC0u) soft_span(page, di, a, (int16_t)(b - a + 1), colour);
        di = (uint16_t)(di + 40);
        if (--rows == 0) break;
    }
}

static void soft_tri(uint16_t page, const Pt2 v[3], uint8_t colour) {
    edge_walk(edge[0], 0, v[0].x, v[0].y, v[2].x, v[2].y);
    int p = edge_walk(edge[1], 0, v[0].x, v[0].y, v[1].x, v[1].y);
    edge_walk(edge[1], p, v[1].x, v[1].y, v[2].x, v[2].y);
    fill_rows(page, v[0].y, v[2].y, colour);
}

/* 0x0982: which vertex is the bottom decides how the two sides chain. */
static void soft_quad(uint16_t page, const Pt2 r[4], uint8_t colour) {
    int16_t *A = edge[0], *B = edge[1];
    int16_t ybot;
    int p;
    if (r[1].y <= r[2].y && r[3].y <= r[2].y) {               /* 0x099A: bottom r2 */
        p = edge_walk(A, 0, r[0].x, r[0].y, r[1].x, r[1].y);
        edge_walk(A, p, r[1].x, r[1].y, r[2].x, r[2].y);
        p = edge_walk(B, 0, r[0].x, r[0].y, r[3].x, r[3].y);
        ybot = r[2].y;
        edge_walk(B, p, r[3].x, r[3].y, r[2].x, r[2].y);
    } else if (r[1].y <= r[2].y) {                            /* 0x0A05: bottom r3 */
        p = edge_walk(A, 0, r[0].x, r[0].y, r[1].x, r[1].y);
        p = edge_walk(A, p, r[1].x, r[1].y, r[2].x, r[2].y);
        ybot = r[3].y;
        edge_walk(A, p, r[2].x, r[2].y, r[3].x, r[3].y);
        edge_walk(B, 0, r[0].x, r[0].y, r[3].x, r[3].y);
    } else {                                                   /* 0x0A80: bottom r1 */
        ybot = r[1].y;
        edge_walk(A, 0, r[0].x, r[0].y, r[1].x, r[1].y);
        p = edge_walk(B, 0, r[0].x, r[0].y, r[3].x, r[3].y);
        p = edge_walk(B, p, r[3].x, r[3].y, r[2].x, r[2].y);
        edge_walk(B, p, r[2].x, r[2].y, r[1].x, r[1].y);
    }
    fill_rows(page, r[0].y, ybot, colour);
}

static void soft_mask8(uint16_t page, uint16_t off, uint8_t mask, uint8_t colour) {
    uint8_t *p = page_px(page) + (uint32_t)off * 8u;
    for (int i = 0; i < 8; i++)
        if (mask & (0x80 >> i)) p[i] = colour;
}

static uint8_t soft_colour0_bits(uint16_t page, uint16_t off) {
    const uint8_t *p = page_px(page) + (uint32_t)off * 8u;
    uint8_t bits = 0;
    for (int i = 0; i < 8; i++)
        if ((p[i] & 15) == 0) bits |= (uint8_t)(0x80 >> i);
    return bits;
}

static void soft_blit_planar(uint16_t page, uint16_t off, const uint8_t *src, int rows, int bytes,
                             int src_pitch, int plane_stride) {
    for (int r = 0; r < rows; r++)
        for (int b = 0; b < bytes; b++) {
            uint8_t *p = page_px(page) + ((uint32_t)(uint16_t)(off + r * 40 + b)) * 8u;
            for (int k = 0; k < 8; k++) {
                uint8_t v = 0;
                for (int pl = 0; pl < 4; pl++)
                    v |= (uint8_t)(((src[r * src_pitch + pl * plane_stride + b] >> (7 - k)) & 1) << pl);
                p[k] = v;
            }
        }
}

static void soft_clear(uint16_t page, uint16_t off, uint16_t bytes) {
    memset(page_px(page) + (uint32_t)off * 8u, 0, (size_t)bytes * 8u);
}

static void soft_copy_page(uint16_t src, uint16_t dst) {
    memmove(page_px(dst), page_px(src), 8000u * 8u);
}

/* 0x06CE: map mask 1, 2, 4, 8 in turn, `rep movsw` 8000 bytes from 3905:0000
 * onwards (write mode 0, bit mask FFh, replace): plane p of every pixel comes
 * from the p-th 8000-byte block. */
static void soft_picture(uint16_t page, const uint8_t *planes) {
    uint8_t *p = page_px(page);
    for (uint32_t i = 0; i < 8000; i++, p += 8) {
        uint8_t b0 = planes[i], b1 = planes[8000 + i], b2 = planes[16000 + i], b3 = planes[24000 + i];
        for (int k = 0; k < 8; k++) {
            int s = 7 - k;
            p[k] = (uint8_t)(((b0 >> s) & 1) | (((b1 >> s) & 1) << 1) | (((b2 >> s) & 1) << 2) |
                             (((b3 >> s) & 1) << 3));
        }
    }
}

const Render2D render_soft2d = {
    .tri = soft_tri,
    .quad = soft_quad,
    .poly3 = NULL,                     /* the soft backend fills the original's projected points */
    .bolt3 = NULL,
    .span = soft_span,
    .glyph = soft_glyph,
    .mask8 = soft_mask8,
    .colour0_bits = soft_colour0_bits,
    .blit_planar = soft_blit_planar,
    .clear = soft_clear,
    .copy_page = soft_copy_page,
    .picture = soft_picture,
};
