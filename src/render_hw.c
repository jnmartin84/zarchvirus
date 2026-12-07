/*
 * render_hw.c - the hw backend (render.h): video pages as lists of drawing
 * operations, for hardware displays (render_gl.c) and the backend's own
 * rasteriser (screenshots, windows without OpenGL).
 *
 * No pixels are kept.  Each page of video memory (8 KB slots: A000h,
 * A200h, and A400h, the port's page for in-between pictures) holds the
 * operations drawn into it, over colour 0:
 *   - 2D, in the original's 320x200 pixels: fills (spans, clears, the dots
 *     of the particles and the scanner), glyphs of the font, images (the
 *     title picture, the scanner bitmap);
 *   - 3D: the polygons of the landscape, the models and their shadows and
 *     the lightning, projected here in floating point from the view-space
 *     points the original projected (render.h), and clipped to the 3D view
 *     (screen rows 16..199).  Polygons the original's fillers skip (all
 *     corners outside the view, or a quad that is not y-monotone: twisted
 *     by steep ground) are drawn too unless hw_orig_holes.
 * Draw order is the original's: the landscape strips far to near, each
 * followed by the objects on it, shadows before faces.  No depth buffer is
 * needed, as in the original.
 * What the original does with pixels it reads back - the scanner's dots
 * skip colour-0 pixels (0x56A3) - is answered from the operations.
 * Opaque operations remove the ones they cover completely, so a page's
 * list stays as long as what is visible (the status strip stays from frame
 * to frame, as its pixels do).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "virus.h"
#include "render.h"
#include "render_hw.h"
#include "sh4math.h"

int hw_orig_holes;
int hw_enhanced;
float hw_picture_time;                 /* seconds (mod 1000) of the picture being drawn */
int hw_dither = 1;
int hw_scale = 3;

#define NPAGES 3

/* A recorded point (render_geo_*): view space, normal, texture position. */
typedef struct { float x, y, z, nx, ny, nz, u, v; } GeoVert;

typedef struct {
    HwOp *op;
    uint32_t n, cap;
    HwPt *pt;
    uint32_t npt, cpt;
    GeoVert *gv;                       /* the recorded points of its last recorded picture */
    uint32_t ngv, cgv;
    int recorded;
} Page;

static Page pages[NPAGES];

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t size) {
    if (need <= *cap) return p;
    uint32_t c = *cap ? *cap : 64;
    while (c < need) c *= 2;
    p = realloc(p, (size_t)c * size);
    if (!p) { fprintf(stderr, "render_hw: out of memory\n"); exit(1); }
    *cap = c;
    return p;
}

static Page *page_of(uint16_t seg) { return &pages[(VSEG_TO_OFF(seg) >> 13) % NPAGES]; }

static uint8_t shade_2d = 255;         /* render_depth_fade */
static Page *rec_page;                 /* being recorded (render_geo_begin) */
static int rec_inst = -1;              /* the scene record being drawn */

static HwOp *append(Page *p) {
    p->op = grow(p->op, &p->cap, p->n + 1, sizeof(HwOp));
    HwOp *o = &p->op[p->n++];
    memset(o, 0, sizeof *o);
    o->shade = shade_2d;
    o->inst = (int16_t)(p == rec_page ? rec_inst : -2);
    o->geo = NO_GEO;
    return o;
}

static int box_inside(const int16_t *a, const int16_t *b) {
    return a[0] >= b[0] && a[1] >= b[1] && a[2] <= b[2] && a[3] <= b[3];
}

/* Unused points are dropped when they pile up. */
static void compact(Page *p) {
    if (p->npt < 4096 || p->npt < 2 * p->n) return;    /* few points to win back: not worth a pass */
    uint32_t live = 0;
    for (uint32_t i = 0; i < p->n; i++) if (p->op[i].kind == HW_POLY) live += p->op[i].n;
    if (p->npt < 4096 || p->npt < 2 * live) return;
    HwPt *np = malloc((live ? live : 1) * sizeof(HwPt));
    if (!np) return;
    uint32_t k = 0;
    for (uint32_t i = 0; i < p->n; i++) {
        HwOp *o = &p->op[i];
        if (o->kind != HW_POLY) continue;
        memcpy(np + k, p->pt + o->first, o->n * sizeof(HwPt));
        o->first = k;
        k += o->n;
    }
    free(p->pt);
    p->pt = np;
    p->npt = k;
    p->cpt = live ? live : 1;
}

/* An opaque rectangle covers these operations completely: drop them. */
static void prune(Page *p, const int16_t *r) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < p->n; i++)
        if (!box_inside(p->op[i].box, r)) p->op[w++] = p->op[i];
    p->n = w;
    compact(p);
}

/* Small fills (the particle dots, a few pixels) don't prune - they all but
 * never cover anything, and a list of hundreds of operations scanned for
 * each of hundreds of dots was most of the backend's time.  What they
 * would have left behind is removed when the list grows long: each opaque
 * operation (fill, image), latest first, removes the earlier ones it
 * covers. */
#define SMALL_FILL 32                  /* pixels */
#define GC_AT 2048                     /* operations */

static int opaque(const HwOp *o) { return o->kind == HW_FILL || o->kind == HW_IMAGE; }

static void collect(Page *p) {
    for (uint32_t j = p->n; j-- > 1;) {
        if (!opaque(&p->op[j])) continue;
        const int16_t *r = p->op[j].box;
        uint32_t w = 0;
        for (uint32_t i = 0; i < j; i++)
            if (!box_inside(p->op[i].box, r)) p->op[w++] = p->op[i];
        uint32_t removed = j - w;
        if (!removed) continue;
        memmove(&p->op[w], &p->op[j], (p->n - j) * sizeof(HwOp));
        p->n -= removed;
        j -= removed;
    }
    compact(p);
}

static void box_set(int16_t *b, int x0, int y0, int x1, int y1) {
    b[0] = (int16_t)x0; b[1] = (int16_t)y0; b[2] = (int16_t)x1; b[3] = (int16_t)y1;
}

static void add_fill(Page *p, int x0, int y0, int x1, int y1, uint8_t colour) {
    if (x0 > x1 || y0 > y1) return;
    /* The original fills rectangles a row at a time (the status strip, the
     * menu box, the score field): a row right below the last fill, with the
     * same extent and colour, makes it taller (exact: the dither pattern is
     * by pixel), so that it covers - and prunes - what lies under it. */
    uint8_t flags = colour >= 0x10 ? HWF_DITHER : 0;
    if (p->n) {
        HwOp *l = &p->op[p->n - 1];
        if (l->kind == HW_FILL && l->x == x0 && l->x1 == x1 && l->y1 + 1 == y0 && l->colour == (colour & 15) &&
            l->flags == flags && l->shade == shade_2d) {
            int16_t r[4];
            box_set(r, x0, l->y, x1, y1);
            p->n--;
            HwOp keep = *l;
            if ((x1 - x0 + 1) * (y1 - l->y + 1) > SMALL_FILL) prune(p, r);   /* tall dots: no */
            l = append(p);
            *l = keep;
            l->y1 = (int16_t)y1;
            memcpy(l->box, r, sizeof r);
            return;
        }
    }
    int16_t r[4];
    box_set(r, x0, y0, x1, y1);
    if ((x1 - x0 + 1) * (y1 - y0 + 1) > SMALL_FILL) prune(p, r);
    else if (p->n >= GC_AT) collect(p);
    HwOp *o = append(p);
    o->kind = HW_FILL;
    o->colour = colour & 15;
    o->flags = colour >= 0x10 ? HWF_DITHER : 0;
    o->x = (int16_t)x0; o->y = (int16_t)y0; o->x1 = (int16_t)x1; o->y1 = (int16_t)y1;
    memcpy(o->box, r, sizeof r);
}

/* ------------------------------------------------------------- images */

typedef struct {
    uint8_t *px;
    int w, h;
    uint32_t hash, serial, used;
} Image;

static Image images[HW_MAX_IMAGES];
static uint32_t image_serials, image_clock;

const uint8_t *hw_image(int id, int *w, int *h, uint32_t *serial) {
    if (id < 0 || id >= HW_MAX_IMAGES || !images[id].px) return NULL;
    *w = images[id].w;
    *h = images[id].h;
    *serial = images[id].serial;
    return images[id].px;
}

static uint32_t fnv(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}

/* The image with these pixels: an existing one, or a new one in the least
 * recently used slot (one that no page refers to any more, hopefully: 16
 * slots for two pictures that change a few times a game). */
static int image_get(const uint8_t *px, int w, int h) {
    uint32_t hh = fnv(px, (size_t)w * h) ^ (uint32_t)(w * 31 + h);
    image_clock++;
    for (int i = 0; i < HW_MAX_IMAGES; i++)
        if (images[i].px && images[i].hash == hh && images[i].w == w && images[i].h == h &&
            !memcmp(images[i].px, px, (size_t)w * h)) {
            images[i].used = image_clock;
            return i;
        }
    int best = 0;
    for (int i = 0; i < HW_MAX_IMAGES; i++) {
        if (!images[i].px) { best = i; break; }
        if (images[i].used < images[best].used) best = i;
    }
    Image *im = &images[best];
    free(im->px);
    im->px = malloc((size_t)w * h);
    if (!im->px) { fprintf(stderr, "render_hw: out of memory\n"); exit(1); }
    memcpy(im->px, px, (size_t)w * h);
    im->w = w;
    im->h = h;
    im->hash = hh;
    im->serial = ++image_serials;
    im->used = image_clock;
    return best;
}

static void add_image_id(Page *p, int x, int y, int id, int w, int h) {
    int16_t r[4];
    box_set(r, x, y, x + w - 1, y + h - 1);
    prune(p, r);
    images[id].used = ++image_clock;
    HwOp *o = append(p);
    o->kind = HW_IMAGE;
    o->code = (uint16_t)id;
    o->x = (int16_t)x; o->y = (int16_t)y; o->x1 = (int16_t)(x + w - 1); o->y1 = (int16_t)(y + h - 1);
    memcpy(o->box, r, sizeof r);
}

static int add_image(Page *p, int x, int y, const uint8_t *px, int w, int h) {
    int id = image_get(px, w, h);
    add_image_id(p, x, y, id, w, h);
    return id;
}


/* ------------------------------------------------------------------ 2D */

static void hw_span(uint16_t page, uint16_t row_off, int16_t x, int16_t w, uint8_t colour) {
    /* 0x896A's clipping: cut at 0 and 319; a width of 0 paints to the end
     * of its byte (as the original) */
    int bx = x, cx = w;
    if (bx < 0) { cx += bx; if (cx <= 0) return; bx = 0; }
    if (320 - bx - cx < 0) { cx = 320 - bx; if (cx <= 0) return; }
    if (cx == 0) cx = 8 - (bx & 7);
    int y = row_off / 40, xo = row_off % 40 * 8;    /* rows are 40 bytes */
    add_fill(page_of(page), xo + bx, y, xo + bx + cx - 1, y, colour);
}

const uint8_t *hw_glyph_rows(int g) { return &g_font[(g < 0 || g > 107 ? 0 : g) * 10]; }

static void hw_glyph(uint16_t page, const uint8_t rows[9], int16_t x, int16_t y, uint8_t colour) {
    if ((uint16_t)x >= 0x13A || (uint16_t)y >= 0xC1) return;
    int g;
    if (rows >= &vd_ds[0xF3B0] && rows < &vd_ds[0xF3B0] + 1080) g = (int)(rows - &vd_ds[0xF3B0]) / 10;
    else if (rows >= g_font && rows < g_font + 1080) g = (int)(rows - g_font) / 10;
    else return;
    /* its box: the ink's (a blank glyph covers nothing), so that the fills
     * that clear text fields remove it */
    int c0 = 8, c1 = -1, r0 = 9, r1 = -1;
    for (int r = 0; r < 9; r++)
        for (int c = 0; c < 8; c++)
            if (rows[r] & (0x80 >> c)) {
                if (c < c0) c0 = c;
                if (c > c1) c1 = c;
                if (r < r0) r0 = r;
                if (r > r1) r1 = r;
            }
    if (c1 < 0) return;
    Page *p = page_of(page);
    HwOp *o = append(p);
    o->kind = HW_GLYPH;
    o->colour = colour & 15;
    o->code = (uint16_t)g;
    o->x = x; o->y = y;
    box_set(o->box, x + c0, y + r0, x + c1, y + r1);
}

/* A byte of write mode 2: its runs of set mask bits as fills of one row. */
static void hw_mask8(uint16_t page, uint16_t off, uint8_t mask, uint8_t colour) {
    int y = off / 40, x0 = off % 40 * 8;
    for (int i = 0; i < 8;) {
        if (!(mask & (0x80 >> i))) { i++; continue; }
        int j = i;
        while (j + 1 < 8 && (mask & (0x80 >> (j + 1)))) j++;
        add_fill(page_of(page), x0 + i, y, x0 + j, y, colour);
        i = j + 1;
    }
}

static int poly_contains(const HwPt *pt, int n, float x, float y);

/* What the page shows at pixel (x, y), from its operations. */
static uint8_t colour_at(const Page *p, int x, int y) {
    for (uint32_t i = p->n; i-- > 0;) {
        const HwOp *o = &p->op[i];
        if (x < o->box[0] || x > o->box[2] || y < o->box[1] || y > o->box[3]) continue;
        switch (o->kind) {
        case HW_FILL:
            return hw_colour_at_px(o, x, y);
        case HW_GLYPH: {
            const uint8_t *rows = hw_glyph_rows(o->code);
            int r = y - o->y, c = x - o->x;
            if (r >= 0 && r < 9 && c >= 0 && c < 8 && (rows[r] & (0x80 >> c))) return o->colour;
            break;
        }
        case HW_IMAGE: {
            int w, h;
            uint32_t s;
            const uint8_t *px = hw_image(o->code, &w, &h, &s);
            if (px) return px[(y - o->y) * w + (x - o->x)];
            break;
        }
        case HW_POLY:
            if (!(o->flags & HWF_HIDDEN) && (!hw_orig_holes || !(o->flags & HWF_SKIPPED)) &&
                poly_contains(p->pt + o->first, o->n, (float)x + 0.5f, (float)y + 0.5f))
                return hw_colour_at_px(o, x, y);
            break;
        }
    }
    return 0;
}

static uint8_t hw_colour0_bits(uint16_t page, uint16_t off) {
    const Page *p = page_of(page);
    int y = off / 40, x0 = off % 40 * 8;
    uint8_t bits = 0;
    for (int i = 0; i < 8; i++)
        if ((colour_at(p, x0 + i, y) & 15) == 0) bits |= (uint8_t)(0x80 >> i);
    return bits;
}

/* The scanner (0x52B1): rows x bytes of 4 planes, as an image. */
static void hw_blit_planar(uint16_t page, uint16_t off, const uint8_t *src, int rows, int bytes,
                           int src_pitch, int plane_stride) {
    static uint8_t px[200 * 320];
    int w = bytes * 8;
    if (rows > 200 || w > 320) return;
    /* the scanner is drawn again for every picture of a game frame (the
     * redraws, interp.c) with the same bits: then the same image */
    static uint8_t last[4 * 64 * 8];
    static int last_rows, last_bytes, last_id = -1;
    int span = (rows - 1) * src_pitch + 3 * plane_stride + bytes;
    if (span > 0 && (size_t)span <= sizeof last) {
        if (last_id >= 0 && rows == last_rows && bytes == last_bytes && !memcmp(last, src, (size_t)span) &&
            images[last_id].px && images[last_id].w == w && images[last_id].h == rows) {
            add_image_id(page_of(page), off % 40 * 8, off / 40, last_id, w, rows);
            return;
        }
        memcpy(last, src, (size_t)span);
        last_rows = rows;
        last_bytes = bytes;
    }
    for (int r = 0; r < rows; r++)
        for (int x = 0; x < w; x++) {
            int b = x >> 3, s = 7 - (x & 7);
            uint8_t v = 0;
            for (int pl = 0; pl < 4; pl++) v |= (uint8_t)(((src[r * src_pitch + pl * plane_stride + b] >> s) & 1) << pl);
            px[r * w + x] = v;
        }
    last_id = add_image(page_of(page), off % 40 * 8, off / 40, px, w, rows);
}

static void hw_clear(uint16_t page, uint16_t off, uint16_t bytes) {
    int y0 = off / 40, y1 = (off + bytes - 1) / 40;
    if (off % 40 == 0 && bytes % 40 == 0) {
        add_fill(page_of(page), 0, y0, 319, y1, 0);
        return;
    }
    for (int y = y0; y <= y1; y++) {                  /* not row-aligned (not used by the game) */
        int a = y == y0 ? off % 40 : 0, b = y == y1 ? (off + bytes - 1) % 40 : 39;
        add_fill(page_of(page), a * 8, y, b * 8 + 7, y, 0);
    }
}

static void hw_copy_page(uint16_t src, uint16_t dst) {
    Page *s = page_of(src), *d = page_of(dst);
    if (s == d) return;
    d->op = grow(d->op, &d->cap, s->n, sizeof(HwOp));
    d->pt = grow(d->pt, &d->cpt, s->npt, sizeof(HwPt));
    if (s->n) memcpy(d->op, s->op, s->n * sizeof(HwOp));
    if (s->npt) memcpy(d->pt, s->pt, s->npt * sizeof(HwPt));
    d->n = s->n;
    d->npt = s->npt;
}

static void hw_picture(uint16_t page, const uint8_t *planes) {
    static uint8_t px[320 * 200];
    for (int i = 0; i < 8000; i++)
        for (int k = 0; k < 8; k++) {
            int s = 7 - k;
            px[i * 8 + k] = (uint8_t)(((planes[i] >> s) & 1) | (((planes[8000 + i] >> s) & 1) << 1) |
                                      (((planes[16000 + i] >> s) & 1) << 2) | (((planes[24000 + i] >> s) & 1) << 3));
        }
    add_image(page_of(page), 0, 0, px, 320, 200);
}

/* ------------------------------------------------------------------ 3D */

/* view space -> page pixels (row 16 is the view's top) */
static int project(const V3 *v, HwPt *o) {
    if (v->z <= 0) return 0;
    float z = (float)v->z;
    o->x = 160.0f + 256.0f * (float)v->x / z;
    o->y = 16.0f + 70.0f + 256.0f * (float)v->y / z;
    o->l = 1.0f;
    o->u = o->v = 0;
    o->q = 1.0f / z;
    return 1;
}

static int poly_tex;                   /* add_poly: the texture of the next polygon (material + 1) */

static HwOp *add_poly(Page *p, const HwPt *pt, int n, uint8_t colour, int flags) {
    int tex = poly_tex;
    poly_tex = 0;
    if (n < 3) return NULL;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; i++) {
        x0 = fminf(x0, pt[i].x); x1 = fmaxf(x1, pt[i].x);
        y0 = fminf(y0, pt[i].y); y1 = fmaxf(y1, pt[i].y);
    }
    if (x1 < 0 || x0 > 320 || y1 < 16 || y0 > 200) return NULL;      /* off the 3D view */
    p->pt = grow(p->pt, &p->cpt, p->npt + (uint32_t)n, sizeof(HwPt));
    HwOp *o = append(p);
    o->kind = HW_POLY;
    o->tex = (uint8_t)tex;
    o->shade = 255;                                 /* polygons: their points' brightness */
    o->colour = colour & 15;
    o->flags = (uint8_t)(flags | (colour >= 0x10 ? HWF_DITHER : 0));
    o->n = (uint8_t)n;
    o->first = p->npt;
    memcpy(p->pt + p->npt, pt, (size_t)n * sizeof(HwPt));
    p->npt += (uint32_t)n;
    box_set(o->box, (int)fmaxf(0, floorf(x0)), (int)fmaxf(16, floorf(y0)),
            (int)fminf(319, ceilf(x1)), (int)fminf(199, ceilf(y1)));
    return o;
}

/* A recorded polygon that this picture does not show (off the view,
 * behind the eye): kept for the in-between pictures, drawn by none.  Its
 * box is a point of the 3D view, so that the view's clear removes it. */
static void add_hidden(Page *p, uint8_t colour, int flags, int mat, uint32_t geo, int npts) {
    HwOp *o = append(p);
    o->kind = HW_POLY;
    o->tex = (uint8_t)(mat + 1);
    o->colour = colour & 15;
    o->flags = (uint8_t)(flags | HWF_HIDDEN | (colour >= 0x10 ? HWF_DITHER : 0));
    o->n = 0;
    o->code = (uint16_t)npts;
    o->geo = geo;
    box_set(o->box, 0, 16, 0, 16);
}

/* ---- enhanced mode: the sun and the distance.  View space has the
 * world's axes (y down), so the sun's direction is fixed.  It stands high
 * (the game's shadows fall straight down), a little to the left and behind
 * the viewer.  Flat ground keeps the palette colour; slopes facing the sun
 * get brighter, the others darker.
 * The distance: from just past the ship (Z = 1000h; the ship is at E00h)
 * everything fades towards the black sky - fog to black: the colour times
 * a factor falling with depth, quickly at first (t(2 - t) of the way,
 * g_enh_fade = 1).  The large playfield fades out completely
 * just before its far edge (whatever g_enh_fade says: that edge must not
 * show); the original's ends at about a third at its far edge (Z = 1300h),
 * so that what appears there comes in dimmed. */
#define SUN_X (-0.42f)
#define SUN_Y (-0.86f)
#define SUN_Z (-0.30f)
#define AMBIENT 0.40f
#define LIGHT_MAX 1.25f
#define FADE_NEAR 4096.0f                       /* 1000h */

float g_enh_fade = 1.0f;

/* The fade's constants, for the current options (worked out once a
 * polygon, not a point). */
static float fade_inv, fade_amount;
static int fade_edge;

static void fade_setup(void) {
    static int pf = -1, zf = -1;
    static float ff = -2.0f;
    if (pf == g_enh_playfield && zf == g_enh_z_far && ff == g_enh_fade) return;
    pf = g_enh_playfield;
    zf = g_enh_z_far;
    ff = g_enh_fade;
    float end = g_enh_playfield ? (float)g_enh_z_far - 384.0f : 5120.0f;   /* large: its edge; original: 1400h */
    fade_inv = 1.0f / (end - FADE_NEAR);
    fade_amount = (g_enh_playfield ? 1.0f : 0.75f) * (g_enh_fade < 0 ? 0 : g_enh_fade > 1 ? 1 : g_enh_fade);
    fade_edge = g_enh_playfield;
}

static float fade_at(float z) {
    float t = (z - FADE_NEAR) * fade_inv;
    if (t <= 0) return 1;
    if (t > 1) t = 1;
    float l = 1.0f - fade_amount * t * (2.0f - t);   /* 0 .. 1, quick at first: fog to black */
    if (fade_edge && t > 0.85f) {                     /* the large playfield's edge: always gone */
        float e = (t - 0.85f) * (1.0f / 0.15f);
        l *= 1.0f - e * e * (3.0f - 2.0f * e);
    }
    return l;
}

static float fade(float z) {
    fade_setup();
    return fade_at(z);
}

void render_depth_fade(int16_t z) {
    if (!hw_enhanced || z <= 0) { shade_2d = 255; return; }
    float l = fade((float)z);
    shade_2d = (uint8_t)(l * 255.0f + 0.5f);
}

static float sun[3], sun_gain;

static void sun_init(void) {
    if (sun_gain > 0) return;
    float len = sqrtf(SUN_X * SUN_X + SUN_Y * SUN_Y + SUN_Z * SUN_Z);
    sun[0] = SUN_X / len; sun[1] = SUN_Y / len; sun[2] = SUN_Z / len;
    sun_gain = (1.0f - AMBIENT) / -sun[1];      /* flat ground (0, -1, 0): exactly 1 */
}

static float brightness(const float *n, float z) {      /* after fade_setup() */
    float d = m_dot(n[0], n[1], n[2], sun[0], sun[1], sun[2]);
    float l = AMBIENT + sun_gain * (d > 0 ? d : 0);
    if (l > LIGHT_MAX) l = LIGHT_MAX;
    return l * fade_at(z);
}

/* A view-space point with its brightness and texture position, for the
 * near-plane clip. */
typedef struct { float x, y, z, l, u, v; } CV;

#define Z_CLIP 16.0f

static int clip_near(const CV *in, int n, CV *out) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        CV a = in[i], b = in[(i + 1) % n];
        int ai = a.z >= Z_CLIP, bi = b.z >= Z_CLIP;
        if (ai) out[m++] = a;
        if (ai != bi) {
            float t = (Z_CLIP - a.z) / (b.z - a.z);
            CV c = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, Z_CLIP, a.l + (b.l - a.l) * t,
                     a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t };
            out[m++] = c;
        }
    }
    return m;
}

/* Brightness of points with normals (fn: one for all), the ground
 * texture's gain, the sea's drift. */
static void light(CV *v, int n, const float (*nrm)[3], const float *fn, int mat) {
    fade_setup();
    if (!nrm && !fn) {                              /* black (shadows): nothing to light */
        for (int i = 0; i < n; i++) v[i].l = 1.0f;
        return;
    }
    for (int i = 0; i < n; i++) v[i].l = brightness(nrm ? nrm[i] : fn, v[i].z);
    if (mat >= 0) {
        float g = hw_tex_gain(mat);
        for (int i = 0; i < n; i++) v[i].l *= g;
        if (mat == MAT_WATER)                         /* the sea's ripples drift */
            for (int i = 0; i < n; i++) { v[i].u += hw_picture_time * 0.05f; v[i].v += hw_picture_time * 0.03f; }
    }
}

/* Near clip, projection, the operation (or, recorded and not shown, a
 * hidden one). */
static void emit(Page *p, const CV *v, int n, int mat, uint8_t colour, int flags, uint32_t geo) {
    CV c[8];
    const CV *src = v;
    int m = n;
    for (int i = 0; i < n; i++)
        if (v[i].z < Z_CLIP) { m = clip_near(v, n, c); src = c; break; }
    HwOp *o = NULL;
    if (m >= 3) {
        HwPt pt[8];
        for (int i = 0; i < m; i++) {
            float iz = m_rcp(src[i].z);                /* z >= Z_CLIP > 0 */
            pt[i].x = 160.0f + 256.0f * src[i].x * iz;
            pt[i].y = 86.0f + 256.0f * src[i].y * iz;
            pt[i].l = src[i].l;
            pt[i].u = src[i].u;
            pt[i].v = src[i].v;
            pt[i].q = iz;
        }
        poly_tex = mat + 1;
        o = add_poly(p, pt, m, colour, flags);
    }
    if (geo == NO_GEO) return;
    if (o) { o->geo = geo; o->code = (uint16_t)n; }
    else add_hidden(p, colour, flags, mat, geo, n);
}

static uint32_t record(Page *p, const CV *v, int n, const float (*nrm)[3], const float *fn) {
    p->gv = grow(p->gv, &p->cgv, p->ngv + (uint32_t)n, sizeof(GeoVert));
    uint32_t g = p->ngv;
    for (int i = 0; i < n; i++) {
        const float *nn = nrm ? nrm[i] : fn;
        GeoVert *gv = &p->gv[g + i];
        gv->x = v[i].x; gv->y = v[i].y; gv->z = v[i].z;
        gv->nx = nn[0]; gv->ny = nn[1]; gv->nz = nn[2];
        gv->u = v[i].u; gv->v = v[i].v;
    }
    p->ngv += (uint32_t)n;
    return g;
}

static void hw_poly3(uint16_t page, const V3 *w, const float (*nrm)[3], const Ground *g, int n, uint8_t colour,
                     int orig) {
    CV v[4];
    for (int i = 0; i < n; i++) { v[i].x = w[i].x; v[i].y = w[i].y; v[i].z = w[i].z; v[i].l = 1.0f; v[i].u = v[i].v = 0; }
    int flags = orig ? 0 : HWF_SKIPPED;
    int mat = g && hw_enhanced && g_enh_texture > 0 && n <= 4 ? hw_material_of(colour) : -1;
    if (mat >= 0) {                                  /* ground texture: repeats over the world */
        float per = 1.0f / hw_material_period(mat);
        int swap = hw_material_turns(mat) && (g->variant & 1);
        for (int i = 0; i < n; i++) {
            float a = g->uv[i][0] * per, b = g->uv[i][1] * per;
            v[i].u = swap ? b : a;
            v[i].v = swap ? a : b;
        }
    }
    if (!hw_enhanced) {                              /* the original's look: as before */
        CV c[8];
        for (int i = 0; i < n; i++)
            if (v[i].z < Z_CLIP) {
                int m = clip_near(v, n, c);
                if (m >= 3) emit(page_of(page), c, m, -1, colour, flags, NO_GEO);
                return;
            }
        HwPt pt[4];
        for (int i = 0; i < n; i++)
            if (!project(&w[i], &pt[i])) return;
        add_poly(page_of(page), pt, n, colour, flags);
        return;
    }
    sun_init();
    float fn[3] = { 0, -1, 0 };
    int black = (colour & 15) == 0 && colour < 0x10;
    if (!nrm && !black) {                            /* the polygon's normal (Newell), towards the eye */
        fn[0] = fn[1] = fn[2] = 0;
        float cx = 0, cy = 0, cz = 0;
        for (int i = 0; i < n; i++) {
            const CV *a = &v[i], *b = &v[(i + 1) % n];
            fn[0] += (a->y - b->y) * (a->z + b->z);
            fn[1] += (a->z - b->z) * (a->x + b->x);
            fn[2] += (a->x - b->x) * (a->y + b->y);
            cx += a->x; cy += a->y; cz += a->z;
        }
        float l2 = m_dot(fn[0], fn[1], fn[2], fn[0], fn[1], fn[2]);
        if (l2 < 1e-12f) { fn[0] = 0; fn[1] = -1; fn[2] = 0; }
        else {
            float inv = m_inv_sqrt(l2);
            if (m_dot(fn[0], fn[1], fn[2], cx, cy, cz) > 0) inv = -inv;
            fn[0] *= inv; fn[1] *= inv; fn[2] *= inv;
        }
    }
    Page *p = page_of(page);
    uint32_t geo = p == rec_page ? record(p, v, n, nrm, fn) : NO_GEO;
    light(v, n, black ? NULL : nrm, black ? NULL : fn, mat);
    emit(p, v, n, mat, colour, flags | HWF_SHADED, geo);
}

static float cross(HwPt o, HwPt a, HwPt b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

/* 0x08C5 from the lightning: the original fills the parallelogram a,
 * a + (1, 0), b + (1, 0), b with its inclusive spans, which covers the
 * pixels of a 2x1 brush swept from a to b.  Here: that footprint, the
 * convex hull of the segment's ends with the brush's corners (so a flat
 * segment still shows, one pixel tall, as in the original). */
static HwOp *bolt_hull(Page *page, HwPt pa, HwPt pb, uint8_t colour) {
    HwPt p[8], h[9];
    for (int i = 0; i < 4; i++) {
        float dx = (float)(i & 1) * 2.0f, dy = (float)(i >> 1);
        p[i] = pa; p[i].x = pa.x + dx; p[i].y = pa.y + dy;
        p[4 + i] = pb; p[4 + i].x = pb.x + dx; p[4 + i].y = pb.y + dy;
    }
    for (int i = 1; i < 8; i++)                     /* sort by x, then y */
        for (int j = i; j > 0 && (p[j - 1].x > p[j].x || (p[j - 1].x == p[j].x && p[j - 1].y > p[j].y)); j--) {
            HwPt t = p[j]; p[j] = p[j - 1]; p[j - 1] = t;
        }
    int k = 0;                                      /* monotone chain */
    for (int i = 0; i < 8; i++) {
        while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0) k--;
        h[k++] = p[i];
    }
    for (int i = 6, lo = k + 1; i >= 0; i--) {
        while (k >= lo && cross(h[k - 2], h[k - 1], p[i]) <= 0) k--;
        h[k++] = p[i];
    }
    return add_poly(page, h, k - 1, colour, 0);
}

static int project_f(float x, float y, float z, HwPt *o) {
    if (z < Z_CLIP) return 0;
    float iz = m_rcp(z);
    o->x = 160.0f + 256.0f * x * iz;
    o->y = 86.0f + 256.0f * y * iz;
    o->l = 1.0f;
    o->u = o->v = 0;
    o->q = iz;
    return 1;
}

static void hw_bolt3(uint16_t page, const V3 *a, const V3 *b, uint8_t colour) {
    Page *p = page_of(page);
    uint32_t geo = NO_GEO;
    if (p == rec_page) {                            /* recorded as its two ends */
        CV e[2] = { { a->x, a->y, a->z, 1, 0, 0 }, { b->x, b->y, b->z, 1, 0, 0 } };
        static const float up[3] = { 0, -1, 0 };
        geo = record(p, e, 2, NULL, up);
    }
    HwPt pa, pb;
    HwOp *o = NULL;
    if (project_f(a->x, a->y, a->z, &pa) && project_f(b->x, b->y, b->z, &pb)) o = bolt_hull(p, pa, pb, colour);
    if (geo == NO_GEO) return;
    if (o) { o->geo = geo; o->code = 2; o->flags |= HWF_BOLT; }
    else add_hidden(p, colour, HWF_BOLT, -1, geo, 2);
}

/* ------------------------------------------------ recording and replay */

void render_geo_begin(uint16_t page) {
    if (!hw_enhanced) return;
    rec_page = page_of(page);
    rec_page->ngv = 0;
    rec_page->recorded = 1;
    rec_inst = -1;
}

void render_geo_end(void) {
    rec_page = NULL;
    rec_inst = -1;
}

void render_geo_instance(int rec) { rec_inst = rec; }

static void project_point(const float *v, float *sx, float *sy) {
    float iz = m_rcp(v[2] < Z_CLIP ? Z_CLIP : v[2]);
    *sx = 160.0f + 256.0f * v[0] * iz;
    *sy = 86.0f + 256.0f * v[1] * iz;
}

int render_geo_replay(uint16_t from, uint16_t to, const RenderXform *xf, int nxf, const float cs[3]) {
    Page *s = page_of(from), *d = page_of(to);
    if (s == d || !s->recorded) return 0;
    d->n = d->npt = 0;
    sun_init();
    static const float ident[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    long loaded = -0x7FFFFFFF;                 /* which transform XMTRX holds: inst * 2 (+1: a shadow's) */
    for (uint32_t i = 0; i < s->n; i++) {
        const HwOp *o = &s->op[i];
        const RenderXform *x = o->inst >= 0 && o->inst < nxf && xf[o->inst].moving ? &xf[o->inst] : NULL;
        if (o->kind == HW_POLY && o->geo != NO_GEO) {
            const GeoVert *g = s->gv + o->geo;
            int n = o->code > 4 ? 4 : o->code;
            CV v[4];
            float nr[4][3];
            /* one transform for each run of an instance's polygons (they come
             * together): the world - the camera's shift; a shadow - slid on
             * the ground; an object - turned about its origin and moved
             * (p' = R (p - ob) + ok) */
            int shadow = x && (o->colour & 15) == 0 && !(o->flags & HWF_BOLT);
            long key = !x ? -1 : (long)o->inst * 2 + shadow;
            if (key != loaded) {
                float t[3];
                if (!x) {
                    m_xform_load(ident, cs);
                } else if (shadow) {
                    t[0] = x->ok[0] - x->ob[0]; t[1] = cs[1]; t[2] = x->ok[2] - x->ob[2];
                    m_xform_load(ident, t);
                } else {
                    for (int r = 0; r < 3; r++)
                        t[r] = x->ok[r] - (x->r[3 * r] * x->ob[0] + x->r[3 * r + 1] * x->ob[1] + x->r[3 * r + 2] * x->ob[2]);
                    m_xform_load(x->r, t);
                }
                loaded = key;
            }
            int turn = x && !shadow;
            for (int k = 0; k < n; k++) {
                float px, py, pz;
                m_xform(g[k].x, g[k].y, g[k].z, px, py, pz);
                v[k].x = px; v[k].y = py; v[k].z = pz; v[k].l = 1; v[k].u = g[k].u; v[k].v = g[k].v;
                if (turn) {
                    nr[k][0] = m_dot(x->r[0], x->r[1], x->r[2], g[k].nx, g[k].ny, g[k].nz);
                    nr[k][1] = m_dot(x->r[3], x->r[4], x->r[5], g[k].nx, g[k].ny, g[k].nz);
                    nr[k][2] = m_dot(x->r[6], x->r[7], x->r[8], g[k].nx, g[k].ny, g[k].nz);
                } else {
                    nr[k][0] = g[k].nx; nr[k][1] = g[k].ny; nr[k][2] = g[k].nz;
                }
            }
            uint8_t colour = (uint8_t)(o->colour | ((o->flags & HWF_DITHER) ? 0x10 : 0));
            if (o->flags & HWF_BOLT) {
                HwPt pa, pb;
                if (n == 2 && project_f(v[0].x, v[0].y, v[0].z, &pa) && project_f(v[1].x, v[1].y, v[1].z, &pb))
                    bolt_hull(d, pa, pb, colour);
                continue;
            }
            int mat = o->tex ? o->tex - 1 : -1;
            int black = (o->colour & 15) == 0 && !(o->flags & HWF_DITHER);
            light(v, n, black ? NULL : (const float (*)[3])nr, NULL, mat);
            emit(d, v, n, mat, colour, (o->flags & (HWF_SKIPPED | HWF_SHADED)), NO_GEO);
            continue;
        }
        if (o->flags & HWF_HIDDEN) continue;
        HwOp *c = append(d);
        *c = *o;
        if (o->kind == HW_POLY) {                               /* not recorded: as it was */
            d->pt = grow(d->pt, &d->cpt, d->npt + o->n, sizeof(HwPt));
            memcpy(d->pt + d->npt, s->pt + o->first, o->n * sizeof(HwPt));
            c->first = d->npt;
            d->npt += o->n;
        } else if (x) {                                         /* a dot, a score: where it now projects */
            float ax, ay, bx, by;
            project_point(x->ob, &ax, &ay);
            project_point(x->ok, &bx, &by);
            int16_t dx = (int16_t)lroundf(bx - ax), dy = (int16_t)lroundf(by - ay);
            c->x = (int16_t)(c->x + dx); c->x1 = (int16_t)(c->x1 + dx);
            c->y = (int16_t)(c->y + dy); c->y1 = (int16_t)(c->y1 + dy);
            c->box[0] = (int16_t)(c->box[0] + dx); c->box[2] = (int16_t)(c->box[2] + dx);
            c->box[1] = (int16_t)(c->box[1] + dy); c->box[3] = (int16_t)(c->box[3] + dy);
        }
    }
    return 1;
}

/* Polygons without view-space points (only the run-away deferred list of
 * 0x2376 could give one): the original's projected viewport points. */
static void hw_tri(uint16_t page, const Pt2 v[3], uint8_t colour) {
    HwPt pt[3];
    memset(pt, 0, sizeof pt);
    for (int i = 0; i < 3; i++) { pt[i].x = v[i].x + 0.5f; pt[i].y = v[i].y + 16.5f; pt[i].l = 1; pt[i].q = 1; }
    add_poly(page_of(page), pt, 3, colour, 0);
}

static void hw_quad(uint16_t page, const Pt2 r[4], uint8_t colour) {
    HwPt pt[4];
    memset(pt, 0, sizeof pt);
    for (int i = 0; i < 4; i++) { pt[i].x = r[i].x + 0.5f; pt[i].y = r[i].y + 16.5f; pt[i].l = 1; pt[i].q = 1; }
    add_poly(page_of(page), pt, 4, colour, 0);
}

const Render2D render_hw2d = {
    .tri = hw_tri,
    .quad = hw_quad,
    .poly3 = hw_poly3,
    .bolt3 = hw_bolt3,
    .span = hw_span,
    .glyph = hw_glyph,
    .mask8 = hw_mask8,
    .colour0_bits = hw_colour0_bits,
    .blit_planar = hw_blit_planar,
    .clear = hw_clear,
    .copy_page = hw_copy_page,
    .picture = hw_picture,
};

/* --------------------------------------------------------- the display */

void hw_view(HwView *v) {
    uint16_t start = g_display_override >= 0 ? (uint16_t)g_display_override : g_crtc_start;
    const Page *p = &pages[(start >> 13) % NPAGES];
    v->op = p->op;
    v->n = p->n;
    v->pt = p->pt;
}

/* ---------------------------------------------------------- rasteriser */

/* (x, y) inside the polygon's fan of triangles (as it is drawn) */
static int tri_contains(HwPt a, HwPt b, HwPt c, float x, float y) {
    float d1 = (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
    float d2 = (c.x - b.x) * (y - b.y) - (c.y - b.y) * (x - b.x);
    float d3 = (a.x - c.x) * (y - c.y) - (a.y - c.y) * (x - c.x);
    return (d1 >= 0 && d2 >= 0 && d3 >= 0) || (d1 <= 0 && d2 <= 0 && d3 <= 0);
}

static int poly_contains(const HwPt *pt, int n, float x, float y) {
    for (int i = 1; i + 1 < n; i++)
        if (tri_contains(pt[0], pt[i], pt[i + 1], x, y)) return 1;
    return 0;
}

static uint32_t scale_rgb(uint32_t c, float l) {
    if (l >= 0.999f && l <= 1.001f) return c;
    float r = (float)((c >> 16) & 255) * l, g = (float)((c >> 8) & 255) * l, b = (float)(c & 255) * l;
    uint32_t R = r >= 255 ? 255 : r <= 0 ? 0 : (uint32_t)(r + 0.5f);
    uint32_t G = g >= 255 ? 255 : g <= 0 ? 0 : (uint32_t)(g + 0.5f);
    uint32_t B = b >= 255 ? 255 : b <= 0 ? 0 : (uint32_t)(b + 0.5f);
    return R << 16 | G << 8 | B;
}

static uint32_t avg_rgb(uint32_t a, uint32_t b) {
    return ((((a >> 16) & 255) + ((b >> 16) & 255)) / 2) << 16 | ((((a >> 8) & 255) + ((b >> 8) & 255)) / 2) << 8 |
           (((a & 255) + (b & 255)) / 2);
}

/* Bilinear sample of ground texture m at (u, v) in repeats, from the
 * mipmap level for `rho` texels of level 0 per pixel (as GL's
 * LINEAR_MIPMAP_NEAREST). */
static float tex_sample(int m, float u, float v, float rho) {
    int lv = 0, size;
    while (rho > 1.5f && lv + 1 < hw_tex_levels()) { rho *= 0.5f; lv++; }
    const uint8_t *t = hw_tex_level(m, lv, &size, NULL);
    float x = (u - floorf(u)) * (float)size - 0.5f, y = (v - floorf(v)) * (float)size - 0.5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - (float)x0, fy = y - (float)y0;
    int xa = (x0 % size + size) % size, xb = (xa + 1) % size, ya = (y0 % size + size) % size, yb = (ya + 1) % size;
    float a = t[ya * size + xa], b = t[ya * size + xb], c = t[yb * size + xa], d = t[yb * size + xb];
    return ((a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy) / 255.0f;
}

/* A triangle at `scale`, sampled at pixel centres, clipped to the 3D
 * view; op o gives its colour, and its points' brightness (shaded ops,
 * interpolated) and ground texture (perspective-correct). */
static void raster_tri(const HwOp *o, HwPt a, HwPt b, HwPt c, int s, const uint32_t rgb[16], uint32_t *out) {
    int W = 320 * s;
    const HwPt t[3] = { a, b, c };
    int shaded = (o->flags & HWF_SHADED) != 0;
    float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (shaded && fabsf(area) < 1e-9f) return;
    float y0 = fminf(a.y, fminf(b.y, c.y)), y1 = fmaxf(a.y, fmaxf(b.y, c.y));
    int ylo = (int)fmaxf(16.0f * s, floorf(y0 * (float)s)), yhi = (int)fminf(200.0f * s - 1, ceilf(y1 * (float)s));
    for (int y = ylo; y <= yhi; y++) {
        float fy = ((float)y + 0.5f) / (float)s, xs[3];
        int k = 0;
        for (int i = 0, j = 2; i < 3; j = i++)
            if ((t[i].y > fy) != (t[j].y > fy)) xs[k++] = (t[j].x - t[i].x) * (fy - t[i].y) / (t[j].y - t[i].y) + t[i].x;
        if (k < 2) continue;
        float l = fminf(xs[0], xs[1]), r = fmaxf(xs[0], xs[1]);
        int xa = (int)ceilf(l * (float)s - 0.5f), xb = (int)ceilf(r * (float)s - 0.5f) - 1;
        if (xa < 0) xa = 0;
        if (xb > W - 1) xb = W - 1;
        for (int x = xa; x <= xb; x++) {
            uint32_t col = rgb[hw_colour_at_px(o, x / s, y / s) & 15];
            if (o->tex && (o->flags & HWF_DITHER)) col = avg_rgb(rgb[o->colour & 15], rgb[(o->colour ^ 8) & 15]);
            if (shaded) {
                float fx = ((float)x + 0.5f) / (float)s;
                float wb = ((fx - a.x) * (c.y - a.y) - (fy - a.y) * (c.x - a.x)) / area;
                float wc = ((b.x - a.x) * (fy - a.y) - (b.y - a.y) * (fx - a.x)) / area;
                float lum = a.l + (b.l - a.l) * wb + (c.l - a.l) * wc;
                if (o->tex) {                            /* u/z, v/z, 1/z are linear on the screen */
                    float uv[3][2];
                    for (int e = 0; e < 3; e++) {
                        float px = fx + (e == 1 ? 1.0f / (float)s : 0), py = fy + (e == 2 ? 1.0f / (float)s : 0);
                        float b1 = ((px - a.x) * (c.y - a.y) - (py - a.y) * (c.x - a.x)) / area;
                        float b2 = ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x)) / area, b0 = 1 - b1 - b2;
                        float q = a.q * b0 + b.q * b1 + c.q * b2;
                        uv[e][0] = (a.u * a.q * b0 + b.u * b.q * b1 + c.u * c.q * b2) / q;
                        uv[e][1] = (a.v * a.q * b0 + b.v * b.q * b1 + c.v * c.q * b2) / q;
                    }
                    float d1 = hypotf(uv[1][0] - uv[0][0], uv[1][1] - uv[0][1]);
                    float d2 = hypotf(uv[2][0] - uv[0][0], uv[2][1] - uv[0][1]);
                    lum *= tex_sample(o->tex - 1, uv[0][0], uv[0][1], (d1 > d2 ? d1 : d2) * 128.0f);
                }
                col = scale_rgb(col, lum);
            }
            out[(size_t)y * W + x] = col;
        }
    }
}

/* A polygon as the GL display draws it: a fan of triangles from its first
 * point (the same for convex ones; a twisted landscape quad is split along
 * that diagonal in both). */
static void raster_poly(const HwOp *o, const HwPt *pts, int s, const uint32_t rgb[16], uint32_t *out) {
    const HwPt *p = pts + o->first;
    for (int i = 1; i + 1 < o->n; i++) raster_tri(o, p[0], p[i], p[i + 1], s, rgb, out);
}

void hw_rasterise(const HwView *v, int s, const uint32_t rgb[16], uint32_t *out) {
    int W = 320 * s;
    for (size_t i = 0; i < (size_t)W * 200 * s; i++) out[i] = rgb[0];
    for (uint32_t i = 0; i < v->n; i++) {
        const HwOp *o = &v->op[i];
        switch (o->kind) {
        case HW_FILL:
            for (int y = o->y * s; y < (o->y1 + 1) * s && y < 200 * s; y++)
                for (int x = o->x * s; x < (o->x1 + 1) * s && x < W; x++)
                    if (y >= 0 && x >= 0) out[(size_t)y * W + x] = scale_rgb(rgb[hw_colour_at_px(o, x / s, y / s) & 15], o->shade / 255.0f);
            break;
        case HW_GLYPH: {
            const uint8_t *rows = hw_glyph_rows(o->code);
            for (int r = 0; r < 9; r++)
                for (int c = 0; c < 8; c++) {
                    if (!(rows[r] & (0x80 >> c))) continue;
                    int px = o->x + c, py = o->y + r;
                    if (px >= 320) { px -= 320; py++; }       /* as the original's linear page */
                    if (py >= 200) continue;
                    for (int yy = 0; yy < s; yy++)
                        for (int xx = 0; xx < s; xx++) out[(size_t)(py * s + yy) * W + px * s + xx] = scale_rgb(rgb[o->colour & 15], o->shade / 255.0f);
                }
            break;
        }
        case HW_IMAGE: {
            int w, h;
            uint32_t ser;
            const uint8_t *px = hw_image(o->code, &w, &h, &ser);
            if (!px) break;
            for (int y = 0; y < h * s; y++)
                for (int x = 0; x < w * s; x++) {
                    int X = o->x * s + x, Y = o->y * s + y;
                    if (X < W && Y < 200 * s) out[(size_t)Y * W + X] = rgb[px[(y / s) * w + x / s] & 15];
                }
            break;
        }
        case HW_POLY:
            if ((o->flags & HWF_HIDDEN) || (hw_orig_holes && (o->flags & HWF_SKIPPED))) break;
            raster_poly(o, v->pt, s, rgb, out);
            break;
        }
    }
}
