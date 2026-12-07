/*
 * render.h - the rendering interface.
 *
 * Everything the game draws goes through here, to one of two backends.
 * Exactly one is active; nothing of the other runs.  The game code
 * (decompiled logic) never touches pixels: it hands primitives to the
 * backend.
 *
 *   soft  The original's EGA video memory, one byte per pixel (g_vram):
 *         exactly what the original's rasterisers produce (render_soft.c).
 *
 *   hw    Hardware rendering (render_hw.c).  No pixels are kept: each video
 *         page is a list of drawing operations, 2D ones in the original's
 *         pixel coordinates and 3D polygons projected in floating point
 *         from the view-space points the original projected.  A display
 *         draws the shown page's list: render_gl.c with OpenGL 1.x at the
 *         window's resolution, or the backend's own rasteriser (headless
 *         screenshots, and windows without GL).
 *
 * Pages are named by the segment the original uses (A000h, A200h; A400h
 * is the port's page for in-between pictures, interp.c); rows are y*40
 * byte offsets as in the original.
 *
 * 3D: view space is the original's: x right, y down, z the depth from the
 * eye (which looks along +z; the camera never rotates).  The projection is
 * screen x = 160 + 256 x / z, screen row = 16 + 70 + 256 y / z: the view
 * port is screen rows 16..199 (viewport y 0..183).
 */
#ifndef RENDER_H
#define RENDER_H
#include <stdint.h>

typedef struct { int16_t x, y; } Pt2;
typedef struct { int16_t x, y, z; } V3;
/* Enhanced mode: a ground polygon's corners in world cells (continuous
 * across the polygons, any whole offset), and its cell's variant bit (a
 * field's rows run the other way). */
typedef struct { float uv[4][2]; uint8_t variant; } Ground;

typedef struct Render2D {
    /* The original's polygon fillers (0x072E, 0x0921), in viewport
     * coordinates: x 0..319, y 0..183 visible, viewport row y = screen row
     * y+16.  colour < 10h solid, >= 10h dithered as for `span`.  The front
     * end (poly.c) has made the original's decisions (trivial accept,
     * vertex order); the backend only fills.  Used by the soft backend.
     *   tri:  v[0..2] sorted by y (v[0] top, v[2] bottom).
     *   quad: r[0..3] cyclic, r[0] the top vertex; y-monotone (the original
     *         skips the other quads). */
    void (*tri)(uint16_t page, const Pt2 v[3], uint8_t colour);
    void (*quad)(uint16_t page, const Pt2 r[4], uint8_t colour);
    /* hw: the same polygons from their view-space points (n = 3 or 4, in
     * the caller's cyclic order), whether or not the original's filler
     * would have drawn them (`orig`: it would; the hw backend draws the
     * others too unless asked for the original's look).  `nrm`: the
     * points' normals for the enhanced mode's shading (NULL: the
     * polygon's own).  `g`: it is ground, to be textured (enhanced mode;
     * NULL otherwise).  NULL in the soft backend. */
    void (*poly3)(uint16_t page, const V3 *w, const float (*nrm)[3], const Ground *g, int n, uint8_t colour,
                  int orig);
    /* hw: a segment of the lightning bolt (0x1D3A), which the original
     * draws as two triangles making a parallelogram one pixel wide from a
     * to b (0x08C5).  NULL in the soft backend. */
    void (*bolt3)(uint16_t page, const V3 *a, const V3 *b, uint8_t colour);
    /* 0x896A / 0x89F0: one horizontal run on the row at byte offset `row_off`
     * of the page: `w` pixels from x (signed, clipped to 0..319).  colour
     * < 10h: solid; >= 10h: checkerboard of C = colour & 0Fh and C ^ 8. */
    void (*span)(uint16_t page, uint16_t row_off, int16_t x, int16_t w, uint8_t colour);
    /* The glyph renderers 0x7D80.. (one per colour): an 8x9 one-bit bitmap,
     * transparent background, top-left at (x, y); nothing is drawn when
     * (uint16)x >= 314 or (uint16)y >= 193. */
    void (*glyph)(uint16_t page, const uint8_t rows[9], int16_t x, int16_t y, uint8_t colour);
    /* Write mode 2 on one byte: the pixels of byte `off` of the page whose
     * `mask` bit is set (bit 7 = leftmost) take `colour` (the particle dots
     * 0x38D3.., the scanner dots 0x56A3..). */
    void (*mask8)(uint16_t page, uint16_t off, uint8_t mask, uint8_t colour);
    /* Read mode 1 with colour compare 0, don't care 0Fh: bit i set where
     * pixel i of byte `off` has colour 0 (the scanner dots' test). */
    uint8_t (*colour0_bits)(uint16_t page, uint16_t off);
    /* Write mode 0, one plane at a time: `rows` rows of `bytes` bytes to the
     * page from byte offset `off` (40 per row); plane p of row r comes from
     * src[r * src_pitch + p * plane_stride] (the scanner blit 0x52B1). */
    void (*blit_planar)(uint16_t page, uint16_t off, const uint8_t *src, int rows, int bytes,
                        int src_pitch, int plane_stride);
    /* `rep stosw` of zero over `bytes` EGA bytes of the page from byte offset
     * `off`, all planes (0x0B55, 0x0B7B, 0x0BC8, 0x05C7..). */
    void (*clear)(uint16_t page, uint16_t off, uint16_t bytes);
    /* Port: the whole of page src (8000 EGA bytes) to page dst (the
     * in-between pictures, interp.c). */
    void (*copy_page)(uint16_t src, uint16_t dst);
    /* 0x06CE: the four 8000-byte planes of a picture (VIRUS.ART) to a page. */
    void (*picture)(uint16_t page, const uint8_t *planes);
} Render2D;

extern const Render2D render_soft2d;
extern const Render2D render_hw2d;
extern const Render2D *R2;             /* the active backend */

/* poly.c, for the 3D callers (landscape.c, models.c): the view-space
 * points of the next polygon (n = 3 or 4, in the order of its scratch
 * vertices), and the ends of the next lightning segment (0x08C5).  Only
 * the hw backend uses them. */
void poly_view(const V3 *w, int n);
void poly_bolt(const V3 *a, const V3 *b);
/* Enhanced mode: the next polygon's per-point normals (view space, whose
 * axes are the world's: the camera never turns). */
void poly_normals(const float (*n)[3], int count);
/* Enhanced mode: the next polygon is ground (render.h Ground). */
void poly_ground(const Ground *g);

/* 2D drawn into a frame's page after its 3D (the death sequence's GAME
 * OVER): logged, so that a redraw of the page's 3D view (in-between and
 * enhanced pictures, interp.c) can draw it again.  begin: the 3D of `page`
 * is done (end of 0x126B); end: the page was flipped. */
void render_overlay_begin(uint16_t page);
void render_overlay_end(void);
void render_overlay_replay(uint16_t page);

/* ---------------------------------------------------------- the display */

/* --renderer soft|gl|hw: chosen before the display is opened.  gl: the hw
 * backend drawn with OpenGL (the default with a window); hw: the hw
 * backend drawn by its own rasteriser (headless: its screenshots); soft:
 * the original's pages (the default headless). */
void render_choose(const char *name);
void render_open(int headless, int scale, int hidden);
int  render_is_hw(void);
/* One display refresh: the page the CRTC start points at (or the
 * in-between picture shown instead). */
void render_present(void);
/* The shown picture to a PNG (hw: drawn by its rasteriser at --hw-scale,
 * and the operations to FILE.ops). */
int  render_save_display(const char *path);
/* A screenshot of the GL window at the next present. */
void render_request_shot(const char *path);
/* --movie-raw FILE: every display refresh from `from`
 * seconds on, as raw RGB24 frames of 320N x 200N (N = --hw-scale; the
 * hw backend's rasteriser, or the soft pages scaled), to FILE (a pipe to
 * ffmpeg). */
void render_movie_open(const char *path, double from);
void render_movie_frames(int count, double now_seconds);

/* Enhanced mode (--enhanced; port addition, hw backend only): a landscape
 * much larger than the original's window, with what stands and moves on
 * it, shaded by a sun and fading into the sky with distance
 * (landscape.c, interp.c, render_hw.c).  The game's logic is untouched. */
extern int hw_enhanced;
/* The time of the picture being drawn (seconds mod 1000; the sea's
 * ripples), set once a picture by the landscape renderers. */
extern float hw_picture_time;
/* Enhanced mode's in-between pictures, by replay (render_hw.c): while a
 * game frame's picture is drawn into its page, its 3D is recorded - each
 * polygon's view-space points, normals and texture positions, tagged with
 * the scene record it belongs to (render_geo_instance; -1 the world) - and
 * an in-between picture is that page's operations again, in their order,
 * the recorded ones moved: the world by the camera's shift, a record's
 * by its own interpolated position and rotation (shadows slide), its dots
 * and text by their projected shift.  No game code runs. */
typedef struct {
    uint8_t moving;                    /* 0: as the world */
    float ob[3], ok[3];                /* its origin in view space: in the frame, in the picture */
    float r[9];                        /* its rotation from the frame to the picture (rows) */
} RenderXform;
void render_geo_begin(uint16_t page);
void render_geo_end(void);
void render_geo_instance(int rec);
/* The in-between picture into page `to` from the recorded page `from`;
 * cam_shift: the frame's camera minus the picture's.  0: nothing recorded. */
int  render_geo_replay(uint16_t from, uint16_t to, const RenderXform *xf, int nxf, const float cam_shift[3]);

/* Drawing goes nowhere while on (the game's own frame in the large
 * enhanced mode: the enhanced picture replaces it; render.c). */
void render_mute(int on);
/* Its landscape (view space): rows from ENH_Z_NEAR to g_enh_z_far deep
 * (--enhanced-depth N: N cells from the eye, 16..124, default 24; the
 * original's reaches 19), and
 * g_enh_x_half to each side, enough to fill the screen at that depth
 * (160 * Z / 256).  The original's: 900h, 1300h, 480h. */
#define ENH_Z_NEAR 0x100
#define ENH_Z_FAR_MAX 0x7C00
extern int g_enh_z_far, g_enh_x_half;
void enh_set_depth(int cells);
/* 0 (--enhanced-depth original): the original's view - its grid, its
 * windows, its polygon count - only shaded; no fade (1: the larger one). */
extern int g_enh_playfield;
/* --enhanced-relief F: the terrain's slopes count F times steeper for the
 * shading (its gentle hills barely shade otherwise); the shape is not
 * changed. */
extern float g_enh_relief;
/* --enhanced-smooth DEG: models smooth-shaded, faces meeting at less than
 * DEG degrees blending into each other (0: flat, a brightness per face). */
extern float g_enh_crease;
/* --enhanced-texture S: ground textures (hw_tex.c), S = how strongly their
 * detail darkens (0: none, 1: down to black; default 0.45). */
extern float g_enh_texture;
/* --enhanced-fade S: how strongly things fade into the sky with distance
 * (0..1, default 1; render_hw.c). */
extern float g_enh_fade;
/* hw: dots and fills drawn from now on fade with the distance of view
 * depth z, as the enhanced landscape does (z <= 0: no fade). */
void render_depth_fade(int16_t z);

/* hw options */
extern int hw_orig_holes;              /* --hw-holes 1: skip what the original's fillers skip */
extern int hw_dither;                  /* --hw-dither 0: dithered colours as their average */
extern int hw_scale;                   /* --hw-scale N: the rasteriser's resolution (320N x 200N) */

#endif
