/*
 * render.c - the active backend (render.h) and the display.
 *
 * One backend draws; the other is not called.
 *   soft: the original's video memory (render_soft.c), shown through the
 *         SDL window at 320x200 or, headless, only in screenshots.
 *   hw:   operation lists (render_hw.c), shown with OpenGL at the window's
 *         resolution (render_gl.c) or, without GL, drawn by the backend's
 *         own rasteriser at --hw-scale into the SDL window; headless, in
 *         screenshots (also its operations as text, FILE.ops).
 * The Dreamcast build (VIRUS_DC) has the hw backend drawn by the PowerVR
 * (dc/render_pvr.c) and nothing else.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "virus.h"
#include "render.h"
#include "render_hw.h"
#include "platform.h"
#ifdef VIRUS_DC
#include "../dc/dc.h"
#endif

int png_write(const char *path, const uint32_t *rgb, int w, int h, int scale);

const Render2D *R2 = &render_soft2d;
static const Render2D *base = &render_soft2d;   /* the active backend, under the overlay log */
static int hw;                         /* the hw backend is active */
static int display;                    /* 0 none, 1 SDL window (pixels), 2 OpenGL */
static int want = -1;                  /* --renderer: 0 soft, 1 gl, 2 hw, -1 default */

void render_choose(const char *name) {
    if (!strcmp(name, "soft")) want = 0;
    else if (!strcmp(name, "gl")) want = 1;
    else if (!strcmp(name, "hw")) want = 2;
    else { fprintf(stderr, "unknown renderer %s (soft, gl, hw)\n", name); exit(2); }
}

static void use_hw(void) {
    hw = 1;
    R2 = base = &render_hw2d;
}

/* Before anything is drawn (sys_init). */
void render_open(int headless, int scale, int hidden) {
#ifdef VIRUS_DC
    (void)headless; (void)scale; (void)hidden;
    use_hw();
    if (pvr_display_init()) display = 3;
#else
    if (headless) {
        if (want == 1 || want == 2 || (hw_enhanced && want != 0)) use_hw();
        if (hw_enhanced && !hw) fprintf(stderr, "--enhanced needs the hw backend: ignored\n");
        return;
    }
    if (want != 0 && want != 2 && plat_gl_init(scale, hidden) && gl_display_init()) {
        use_hw();
        display = 2;
        return;
    }
    if (want == 1) fprintf(stderr, "OpenGL not available: the hw backend's own rasteriser draws\n");
    if (want == 1 || want == 2 || (hw_enhanced && want != 0)) use_hw();
    if (hw_enhanced && !hw) fprintf(stderr, "--enhanced needs the hw backend: ignored\n");
    plat_init(scale);
    display = 1;
#endif
}

int render_is_hw(void) { return hw; }

static uint32_t *raster_buf(int s) {
    static uint32_t *buf;
    static int bs;
    if (bs != s) {
        free(buf);
        buf = malloc((size_t)320 * s * 200 * s * 4);
        bs = buf ? s : 0;
    }
    return buf;
}

void render_present(void) {
#ifdef VIRUS_DC
    if (display == 3) pvr_present();
#else
    if (display == 2) { gl_present(); return; }
    if (display != 1) return;
    uint32_t rgb[16];
    video_palette_rgb(rgb);
    if (hw) {
        HwView v;
        int s = hw_scale < 1 ? 1 : hw_scale > 6 ? 6 : hw_scale;
        uint32_t *px = raster_buf(s);
        if (!px) return;
        hw_view(&v);
        hw_rasterise(&v, s, rgb, px);
        plat_present_rgb(px, 320 * s, 200 * s);
    } else {
        static uint8_t px[320 * 200];
        video_scanout(px);
        plat_present(px, 320, rgb);
    }
#endif
}

int render_save_display(const char *path) {
    if (!hw) return video_save_png(path);
    int s = hw_scale < 1 ? 1 : hw_scale > 6 ? 6 : hw_scale;
    uint32_t *px = raster_buf(s);
    if (!px) return 0;
    HwView v;
    uint32_t rgb[16];
    hw_view(&v);
    video_palette_rgb(rgb);
    hw_rasterise(&v, s, rgb, px);
    int ok = png_write(path, px, 320 * s, 200 * s, 1);
#ifndef VIRUS_DC
    if (display == 2) {
        char p[300];
        snprintf(p, sizeof p, "%s.gl.png", path);
        gl_request_shot(p);
    }
#endif
    return ok;
}

void render_request_shot(const char *path) {
#ifndef VIRUS_DC
    if (display == 2) gl_request_shot(path);
#else
    (void)path;
#endif
}

/* ------------------------------------------------------------- movie */

static FILE *movie;
static double movie_from;

void render_movie_open(const char *path, double from) {
    movie = fopen(path, "wb");
    if (!movie) { fprintf(stderr, "movie: cannot open %s\n", path); exit(1); }
    movie_from = from;
    int s = hw_scale < 1 ? 1 : hw_scale > 6 ? 6 : hw_scale;
    fprintf(stderr, "movie: %dx%d rgb24, 70 Hz\n", 320 * s, 200 * s);
}

void render_movie_frames(int count, double now_seconds) {
    if (!movie || count <= 0 || now_seconds < movie_from) return;
    int s = hw_scale < 1 ? 1 : hw_scale > 6 ? 6 : hw_scale, W = 320 * s, H = 200 * s;
    static uint8_t *rgb24;
    static int size;
    if (size != W * H * 3) {
        free(rgb24);
        rgb24 = malloc((size_t)W * H * 3);
        size = rgb24 ? W * H * 3 : 0;
        if (!rgb24) return;
    }
    uint32_t pal[16];
    video_palette_rgb(pal);
    if (hw) {
        uint32_t *px = raster_buf(s);
        if (!px) return;
        HwView v;
        hw_view(&v);
        hw_rasterise(&v, s, pal, px);
        for (int i = 0; i < W * H; i++) {
            rgb24[3 * i] = (uint8_t)(px[i] >> 16);
            rgb24[3 * i + 1] = (uint8_t)(px[i] >> 8);
            rgb24[3 * i + 2] = (uint8_t)px[i];
        }
    } else {
        static uint8_t idx[320 * 200];
        video_scanout(idx);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint32_t c = pal[idx[(y / s) * 320 + x / s] & 15];
                uint8_t *o = &rgb24[3 * (y * W + x)];
                o[0] = (uint8_t)(c >> 16); o[1] = (uint8_t)(c >> 8); o[2] = (uint8_t)c;
            }
    }
    for (int k = 0; k < count; k++) fwrite(rgb24, 1, (size_t)W * H * 3, movie);
}

/* ------------------------------------------------------- overlay log */

/* While a frame's page is between the end of its 3D and its flip, the 2D
 * drawn into it (text, spans, dots, clears) is logged by this wrapper
 * around the backend, and replayed after a redraw of the page's 3D view. */
typedef struct {
    uint8_t kind;                      /* 0 glyph, 1 span, 2 mask8, 3 clear */
    uint8_t colour, mask;
    int16_t x, y, w;
    uint16_t off;
    const uint8_t *rows;
} LogOp;

#define MAX_LOG 4096
static LogOp oplog[MAX_LOG];
static int nlog, logging;
static uint16_t log_page;

static int logs(uint16_t page) { return logging && page == log_page && !g_interp_active && nlog < MAX_LOG; }

static void l_tri(uint16_t page, const Pt2 v[3], uint8_t c) { base->tri(page, v, c); }
static void l_quad(uint16_t page, const Pt2 r[4], uint8_t c) { base->quad(page, r, c); }
static void l_poly3(uint16_t page, const V3 *w, const float (*n)[3], const Ground *g, int k, uint8_t c, int o) {
    base->poly3(page, w, n, g, k, c, o);
}
static void l_bolt3(uint16_t page, const V3 *a, const V3 *b, uint8_t c) { base->bolt3(page, a, b, c); }
static void l_span(uint16_t page, uint16_t row_off, int16_t x, int16_t w, uint8_t c) {
    if (logs(page)) oplog[nlog++] = (LogOp){ .kind = 1, .colour = c, .x = x, .w = w, .off = row_off };
    base->span(page, row_off, x, w, c);
}
static void l_glyph(uint16_t page, const uint8_t rows[9], int16_t x, int16_t y, uint8_t c) {
    if (logs(page)) oplog[nlog++] = (LogOp){ .kind = 0, .colour = c, .x = x, .y = y, .rows = rows };
    base->glyph(page, rows, x, y, c);
}
static void l_mask8(uint16_t page, uint16_t off, uint8_t mask, uint8_t c) {
    if (logs(page)) oplog[nlog++] = (LogOp){ .kind = 2, .colour = c, .mask = mask, .off = off };
    base->mask8(page, off, mask, c);
}
static uint8_t l_colour0_bits(uint16_t page, uint16_t off) { return base->colour0_bits(page, off); }
static void l_blit_planar(uint16_t page, uint16_t off, const uint8_t *src, int rows, int bytes, int pitch, int stride) {
    base->blit_planar(page, off, src, rows, bytes, pitch, stride);
}
static void l_clear(uint16_t page, uint16_t off, uint16_t bytes) {
    if (logs(page)) oplog[nlog++] = (LogOp){ .kind = 3, .off = off, .w = (int16_t)bytes };
    base->clear(page, off, bytes);
}
static void l_copy_page(uint16_t src, uint16_t dst) { base->copy_page(src, dst); }
static void l_picture(uint16_t page, const uint8_t *planes) { base->picture(page, planes); }

static Render2D logger;

/* render_mute: a backend that draws nothing (reads still answer). */
static void n_tri(uint16_t p, const Pt2 v[3], uint8_t c) { (void)p; (void)v; (void)c; }
static void n_quad(uint16_t p, const Pt2 r[4], uint8_t c) { (void)p; (void)r; (void)c; }
static void n_poly3(uint16_t p, const V3 *w, const float (*n)[3], const Ground *g, int k, uint8_t c, int o) {
    (void)p; (void)w; (void)n; (void)g; (void)k; (void)c; (void)o;
}
static void n_bolt3(uint16_t p, const V3 *a, const V3 *b, uint8_t c) { (void)p; (void)a; (void)b; (void)c; }
static void n_span(uint16_t p, uint16_t r, int16_t x, int16_t w, uint8_t c) { (void)p; (void)r; (void)x; (void)w; (void)c; }
static void n_glyph(uint16_t p, const uint8_t rows[9], int16_t x, int16_t y, uint8_t c) {
    (void)p; (void)rows; (void)x; (void)y; (void)c;
}
static void n_mask8(uint16_t p, uint16_t off, uint8_t m, uint8_t c) { (void)p; (void)off; (void)m; (void)c; }
static void n_blit(uint16_t p, uint16_t off, const uint8_t *s, int r, int b, int pitch, int stride) {
    (void)p; (void)off; (void)s; (void)r; (void)b; (void)pitch; (void)stride;
}
static void n_clear(uint16_t p, uint16_t off, uint16_t b) { (void)p; (void)off; (void)b; }
static void n_copy(uint16_t s, uint16_t d) { (void)s; (void)d; }
static void n_picture(uint16_t p, const uint8_t *pl) { (void)p; (void)pl; }
static Render2D muted;
static const Render2D *before_mute;

void render_mute(int on) {
    if (on && R2 != &muted) {
        muted = (Render2D){ n_tri, n_quad, base->poly3 ? n_poly3 : NULL, base->bolt3 ? n_bolt3 : NULL, n_span,
                            n_glyph, n_mask8, base->colour0_bits, n_blit, n_clear, n_copy, n_picture };
        before_mute = R2;
        R2 = &muted;
    } else if (!on && R2 == &muted) {
        R2 = before_mute;
    }
}

void render_overlay_begin(uint16_t page) {
    if (g_interp_active) return;
    logger = (Render2D){ l_tri, l_quad, base->poly3 ? l_poly3 : NULL, base->bolt3 ? l_bolt3 : NULL, l_span, l_glyph,
                         l_mask8, l_colour0_bits, l_blit_planar, l_clear, l_copy_page, l_picture };
    nlog = 0;
    log_page = page;
    logging = 1;
    R2 = &logger;
}

void render_overlay_end(void) {
    logging = 0;
    R2 = base;
}

void render_overlay_replay(uint16_t page) {
    for (int i = 0; i < nlog; i++) {
        const LogOp *o = &oplog[i];
        switch (o->kind) {
        case 0: base->glyph(page, o->rows, o->x, o->y, o->colour); break;
        case 1: base->span(page, o->off, o->x, o->w, o->colour); break;
        case 2: base->mask8(page, o->off, o->mask, o->colour); break;
        case 3: base->clear(page, o->off, (uint16_t)o->w); break;
        }
    }
}
