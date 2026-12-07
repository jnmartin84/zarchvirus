/*
 * render_hw.h - the hw backend's pages, for its displays (render_gl.c, its
 * own rasteriser) and its test dump.
 *
 * A video page is the list of drawing operations drawn into it since its
 * parts were last cleared, over colour 0.  Coordinates are the page's
 * 320x200 pixels as floats (pixel (x, y) covers x..x+1, y..y+1).
 */
#ifndef RENDER_HW_H
#define RENDER_HW_H
#include <stdint.h>
#include "render.h"

/* A point in page pixels, with its brightness (1 = the palette colour;
 * enhanced mode: shading, interpolated across the polygon). */
typedef struct { float x, y, l, u, v, q; } HwPt;   /* u, v: texture repeats; q: 1/z (perspective) */

enum HwKind {
    HW_FILL,          /* rectangle x..x1, y..y1 (inclusive pixels) */
    HW_GLYPH,         /* font glyph `code` (0..107 = characters 20h..8Bh), 8x9 at (x, y), transparent */
    HW_IMAGE,         /* image `code` (hw_image) at (x, y), opaque */
    HW_POLY,          /* 3D polygon of n points from `first`, clipped to the 3D view */
};

enum {
    HWF_DITHER = 1,   /* colour C and C^8 in a checkerboard: C^8 where (x + y) is odd */
    HWF_SKIPPED = 2,  /* a polygon the original's filler does not draw (--hw-holes 1 drops it) */
    HWF_SHADED = 4,   /* its points' brightness l applies (enhanced mode) */
    HWF_HIDDEN = 8,   /* not drawn: off the view in this picture, recorded for the in-between ones */
    HWF_BOLT = 16,    /* a lightning segment (recorded as its two ends) */
};

typedef struct {
    uint8_t kind, colour, flags, n;
    uint8_t shade;        /* fills, glyphs: brightness, 255 = the palette colour (enhanced mode's fade) */
    uint8_t tex;          /* polygons: ground texture material + 1 (0: none) */
    int16_t box[4];       /* the pixels it can cover (inclusive), for pruning and look-ups */
    int16_t x, y, x1, y1;
    uint16_t code;        /* glyph, image; recorded polygons: their number of recorded points */
    uint32_t first;       /* HW_POLY: its points */
    int16_t inst;         /* recorded (render_geo_*): the scene record drawn (-1 the world, -2 not recorded) */
    uint32_t geo;         /* recorded polygons: their first recorded point (NO_GEO: none) */
} HwOp;
#define NO_GEO 0xFFFFFFFFu

/* What a display draws for one refresh: the shown page's operations. */
typedef struct {
    const HwOp *op;
    uint32_t n;
    const HwPt *pt;
} HwView;

void hw_view(HwView *v);

/* Images (the title picture, the scanner): w x h colour indices.
 * `serial` changes whenever the id is given to other pixels. */
const uint8_t *hw_image(int id, int *w, int *h, uint32_t *serial);
#define HW_MAX_IMAGES 16

/* The font: glyph g's nine rows (bit 7 = left). */
const uint8_t *hw_glyph_rows(int g);

/* The colour of a dithered or plain op at pixel (x, y). */
static inline uint8_t hw_colour_at_px(const HwOp *o, int x, int y) {
    if (!(o->flags & HWF_DITHER)) return o->colour;
    return ((x + y) & 1) ? (uint8_t)(o->colour ^ 8) : o->colour;
}

/* The backend's own rasteriser: the view at `scale` (320s x 200s) into
 * 0xRRGGBB pixels, colour i being rgb[i]. */
void hw_rasterise(const HwView *v, int scale, const uint32_t rgb[16], uint32_t *out);

/* Ground textures (hw_tex.c): grey, detail only, multiplied with the
 * colour; mipmap level l of material m is size x size texels. */
enum { MAT_GRASS, MAT_GRASS_DARK, MAT_SAND, MAT_FIELD, MAT_SOIL, MAT_WATER, MAT_CONCRETE, MAT_BLOTCH, HW_MATERIALS };
int hw_material_of(uint8_t colour);     /* -1: untextured */
float hw_material_period(int m);        /* cells one repeat covers */
int hw_material_turns(int m);           /* a cell's variant turns it 90 degrees */
const uint8_t *hw_tex_level(int m, int l, int *size, uint32_t *serial);
int hw_tex_levels(void);
float hw_tex_gain(int m);               /* brightness making up for its mean darkening */

/* The OpenGL display (render_gl.c). */
int  gl_display_init(void);
void gl_present(void);
void gl_request_shot(const char *path);

#endif
