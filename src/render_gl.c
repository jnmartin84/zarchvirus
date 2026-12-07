/*
 * render_gl.c - the hw backend's desktop display: OpenGL 1.x, fixed
 * function (GL 1.1 calls only: vertex arrays, textures, scissor, alpha
 * test).
 *
 * Each refresh draws the shown page's operations (render_hw.h) in order at
 * the window's resolution, the 320x200 page at 4:3:
 *   - fills as quads;
 *   - glyphs from an atlas made once from the game's font (white with the
 *     ink as alpha, coloured by the vertex colour, alpha-tested);
 *   - images (the title picture, the scanner) as textures, made again when
 *     the picture or the palette changes;
 *   - 3D polygons as triangle fans, scissored to the 3D view (rows
 *     16..199);
 *   - the original's dithered colours (C and C^8 in a checkerboard) with a
 *     2x2 texture repeated in screen space, one texel per original pixel
 *     (--hw-dither 0: their average colour instead).
 */
#define GL_SILENCE_DEPRECATION
#include <SDL_opengl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "virus.h"
#include "render.h"
#include "render_hw.h"
#include "platform.h"

int png_write(const char *path, const uint32_t *rgb, int w, int h, int scale);

#define ATLAS_W 128
#define ATLAS_H 64                     /* 16 x 7 cells of 8x9 */

static GLuint tex_font, tex_image[HW_MAX_IMAGES], tex_dither[16], tex_ground[HW_MATERIALS];
static uint32_t ground_serial;
static uint32_t image_serial[HW_MAX_IMAGES], image_palette[HW_MAX_IMAGES], dither_palette;
static int image_tw[HW_MAX_IMAGES], image_th[HW_MAX_IMAGES];
static int font_ok;
static char *shot_path;
static int vx, vy, vw, vh;             /* the 4:3 picture in the window */

int gl_display_init(void) {
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glGenTextures(1, &tex_font);
    glGenTextures(HW_MAX_IMAGES, tex_image);
    glGenTextures(16, tex_dither);
    glGenTextures(HW_MATERIALS, tex_ground);
    return glGetError() == GL_NO_ERROR;
}

void gl_request_shot(const char *path) {
    free(shot_path);
    shot_path = strdup(path);
}

static void texture_params(GLint wrap) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
}

/* The font atlas: glyph g at column g % 16, row g / 16, 8x9 cells; white,
 * the ink opaque. */
static void make_font(void) {
    static uint8_t buf[ATLAS_W * ATLAS_H * 4];
    memset(buf, 0, sizeof buf);
    for (int g = 0; g < 108; g++) {
        const uint8_t *rows = hw_glyph_rows(g);
        for (int r = 0; r < 9; r++)
            for (int x = 0; x < 8; x++) {
                uint8_t *o = &buf[(((g / 16) * 9 + r) * ATLAS_W + (g % 16) * 8 + x) * 4];
                o[0] = o[1] = o[2] = 255;
                o[3] = (rows[r] & (0x80 >> x)) ? 255 : 0;
            }
    }
    glBindTexture(GL_TEXTURE_2D, tex_font);
    texture_params(GL_CLAMP);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ATLAS_W, ATLAS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    font_ok = 1;
}

static uint32_t palette_hash(const uint32_t rgb[16]) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 16; i++) h = (h ^ rgb[i]) * 16777619u;
    return h;
}

static int pow2(int v) { int p = 1; while (p < v) p <<= 1; return p; }

/* An image's texture, made again when it or the palette changed. */
static GLuint image_texture(int id, const uint32_t rgb[16], float *u1, float *v1) {
    int w, h;
    uint32_t serial;
    const uint8_t *px = hw_image(id, &w, &h, &serial);
    if (!px) return 0;
    uint32_t ph = palette_hash(rgb);
    int tw = pow2(w), th = pow2(h);
    glBindTexture(GL_TEXTURE_2D, tex_image[id]);
    if (image_serial[id] != serial || image_palette[id] != ph) {
        uint8_t *buf = malloc((size_t)w * h * 4);
        if (!buf) return 0;
        for (int i = 0; i < w * h; i++) {
            uint32_t c = rgb[px[i] & 15];
            buf[i * 4] = (uint8_t)(c >> 16);
            buf[i * 4 + 1] = (uint8_t)(c >> 8);
            buf[i * 4 + 2] = (uint8_t)c;
            buf[i * 4 + 3] = 255;
        }
        texture_params(GL_CLAMP);
        if (image_tw[id] != tw || image_th[id] != th) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            image_tw[id] = tw;
            image_th[id] = th;
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        free(buf);
        image_serial[id] = serial;
        image_palette[id] = ph;
    }
    *u1 = (float)w / (float)tw;
    *v1 = (float)h / (float)th;
    return tex_image[id];
}

/* The checkerboard of colour C: texel (x + y) even C, odd C ^ 8. */
static void update_dither(const uint32_t rgb[16]) {
    uint32_t ph = palette_hash(rgb);
    if (ph == dither_palette) return;
    dither_palette = ph;
    for (int c = 0; c < 16; c++) {
        uint8_t buf[16];
        for (int t = 0; t < 4; t++) {
            uint32_t v = rgb[((t & 1) ^ (t >> 1)) ? (c ^ 8) : c];
            buf[t * 4] = (uint8_t)(v >> 16);
            buf[t * 4 + 1] = (uint8_t)(v >> 8);
            buf[t * 4 + 2] = (uint8_t)v;
            buf[t * 4 + 3] = 255;
        }
        glBindTexture(GL_TEXTURE_2D, tex_dither[c]);
        texture_params(GL_REPEAT);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    }
}

/* The ground textures with their mipmaps (GL_LUMINANCE), made again when
 * hw_tex.c makes them again (another strength). */
static void update_ground(void) {
    uint32_t ser;
    int size;
    if (!hw_tex_level(0, 0, &size, &ser) || ser == ground_serial) return;
    ground_serial = ser;
    for (int m = 0; m < HW_MATERIALS; m++) {
        glBindTexture(GL_TEXTURE_2D, tex_ground[m]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int l = 0; l < hw_tex_levels(); l++) {
            const uint8_t *px = hw_tex_level(m, l, &size, NULL);
            glTexImage2D(GL_TEXTURE_2D, l, GL_LUMINANCE, size, size, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, px);
        }
    }
}

/* A textured ground polygon: the texture (grey detail) times its points'
 * colour and brightness; (u/z, v/z, 0, 1/z) as texture coordinates, so
 * that GL divides per pixel: perspective-correct with 2D vertices. */
static void draw_ground(const HwOp *o, const HwPt *pts, const uint32_t rgb[16]) {
    float v[2 * 16], t[4 * 16];
    GLubyte col[4 * 16];
    int n = o->n > 16 ? 16 : o->n;
    uint32_t c = rgb[o->colour & 15];
    if (o->flags & HWF_DITHER) {                       /* the checkerboard's average */
        uint32_t w = rgb[(o->colour ^ 8) & 15];
        c = ((((c >> 16) & 255) + ((w >> 16) & 255)) / 2) << 16 | ((((c >> 8) & 255) + ((w >> 8) & 255)) / 2) << 8 |
            (((c & 255) + (w & 255)) / 2);
    }
    for (int i = 0; i < n; i++) {
        const HwPt *p = &pts[o->first + i];
        v[2 * i] = p->x;
        v[2 * i + 1] = p->y;
        t[4 * i] = p->u * p->q;
        t[4 * i + 1] = p->v * p->q;
        t[4 * i + 2] = 0;
        t[4 * i + 3] = p->q;
        float r = (float)((c >> 16) & 255) * p->l, g = (float)((c >> 8) & 255) * p->l, b = (float)(c & 255) * p->l;
        col[4 * i] = (GLubyte)(r >= 255 ? 255 : r <= 0 ? 0 : (int)(r + 0.5f));
        col[4 * i + 1] = (GLubyte)(g >= 255 ? 255 : g <= 0 ? 0 : (int)(g + 0.5f));
        col[4 * i + 2] = (GLubyte)(b >= 255 ? 255 : b <= 0 ? 0 : (int)(b + 0.5f));
        col[4 * i + 3] = 255;
    }
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex_ground[o->tex - 1]);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glTexCoordPointer(4, GL_FLOAT, 0, t);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glVertexPointer(2, GL_FLOAT, 0, v);
    glDrawArrays(GL_TRIANGLE_FAN, 0, n);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisable(GL_TEXTURE_2D);
}

/* ------------------------------------------------------------ drawing */

/* A clip rectangle in page pixels (inclusive) as the scissor box. */
static void scissor(int x0, int y0, int x1, int y1) {
    float sx = (float)vw / 320.0f, sy = (float)vh / 200.0f;
    int gx0 = vx + (int)lroundf((float)x0 * sx), gx1 = vx + (int)lroundf((float)(x1 + 1) * sx);
    int gy0 = vy + vh - (int)lroundf((float)(y1 + 1) * sy), gy1 = vy + vh - (int)lroundf((float)y0 * sy);
    glScissor(gx0, gy0, gx1 - gx0, gy1 - gy0);
}

static void set_colour(const uint32_t rgb[16], const HwOp *o) {
    uint32_t v = rgb[o->colour & 15];
    if ((o->flags & HWF_DITHER) && !hw_dither) {     /* the checkerboard's average */
        uint32_t w = rgb[(o->colour ^ 8) & 15];
        v = ((((v >> 16) & 255) + ((w >> 16) & 255)) / 2) << 16 | ((((v >> 8) & 255) + ((w >> 8) & 255)) / 2) << 8 |
            (((v & 255) + (w & 255)) / 2);
    }
    unsigned sh = o->shade;
    glColor4ub((GLubyte)(((v >> 16) & 255) * sh / 255), (GLubyte)(((v >> 8) & 255) * sh / 255), (GLubyte)((v & 255) * sh / 255), 255);
}

static GLubyte chan(uint32_t v, int sh, float l) {
    float c = (float)((v >> sh) & 255) * l;
    return (GLubyte)(c >= 255 ? 255 : c <= 0 ? 0 : (int)(c + 0.5f));
}

/* Vertices in page pixels; a dithered op is textured with its checkerboard
 * at one texel per pixel.  `l`: the points' brightness (shaded ops), as
 * vertex colours (multiplying the checkerboard). */
static void draw_array(GLenum mode, const float *v, const float *l, int n, const HwOp *o, const uint32_t rgb[16]) {
    int dither = (o->flags & HWF_DITHER) && hw_dither;
    float t[2 * 16];
    GLubyte col[4 * 16];
    if (dither) {
        for (int i = 0; i < n; i++) { t[2 * i] = v[2 * i] / 2.0f; t[2 * i + 1] = v[2 * i + 1] / 2.0f; }
        glColor4ub(o->shade, o->shade, o->shade, 255);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, tex_dither[o->colour & 15]);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, 0, t);
    } else {
        set_colour(rgb, o);
    }
    if (l) {
        uint32_t c = dither ? 0xFFFFFFu : rgb[o->colour & 15];
        if (!dither && (o->flags & HWF_DITHER)) {     /* --hw-dither 0: the average */
            uint32_t w = rgb[(o->colour ^ 8) & 15];
            c = ((((c >> 16) & 255) + ((w >> 16) & 255)) / 2) << 16 | ((((c >> 8) & 255) + ((w >> 8) & 255)) / 2) << 8 |
                (((c & 255) + (w & 255)) / 2);
        }
        for (int i = 0; i < n; i++) {
            col[4 * i] = chan(c, 16, l[i]);
            col[4 * i + 1] = chan(c, 8, l[i]);
            col[4 * i + 2] = chan(c, 0, l[i]);
            col[4 * i + 3] = 255;
        }
        glEnableClientState(GL_COLOR_ARRAY);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    }
    glVertexPointer(2, GL_FLOAT, 0, v);
    glDrawArrays(mode, 0, n);
    if (l) glDisableClientState(GL_COLOR_ARRAY);
    if (dither) {
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisable(GL_TEXTURE_2D);
    }
}

static void textured(GLuint tex, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
    const float v[8] = { x0, y0, x1, y0, x1, y1, x0, y1 };
    const float t[8] = { u0, v0, u1, v0, u1, v1, u0, v1 };
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, v);
    glTexCoordPointer(2, GL_FLOAT, 0, t);
    glDrawArrays(GL_QUADS, 0, 4);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisable(GL_TEXTURE_2D);
}

static void draw_op(const HwOp *o, const HwPt *pts, const uint32_t rgb[16]) {
    switch (o->kind) {
    case HW_FILL: {
        scissor(0, 0, 319, 199);
        float x0 = o->x, y0 = o->y, x1 = (float)o->x1 + 1, y1 = (float)o->y1 + 1;
        const float v[8] = { x0, y0, x1, y0, x1, y1, x0, y1 };
        draw_array(GL_QUADS, v, NULL, 4, o, rgb);
        break;
    }
    case HW_GLYPH: {
        scissor(0, 0, 319, 199);
        float u0 = (float)((o->code % 16) * 8) / ATLAS_W, v0 = (float)((o->code / 16) * 9) / ATLAS_H;
        set_colour(rgb, o);
        glEnable(GL_ALPHA_TEST);
        textured(tex_font, o->x, o->y, (float)o->x + 8, (float)o->y + 9, u0, v0, u0 + 8.0f / ATLAS_W, v0 + 9.0f / ATLAS_H);
        glDisable(GL_ALPHA_TEST);
        break;
    }
    case HW_IMAGE: {
        float u1, v1;
        GLuint t = image_texture(o->code, rgb, &u1, &v1);
        if (!t) break;
        scissor(0, 0, 319, 199);
        glColor4ub(255, 255, 255, 255);
        textured(t, o->x, o->y, (float)o->x1 + 1, (float)o->y1 + 1, 0, 0, u1, v1);
        break;
    }
    case HW_POLY: {
        if ((o->flags & HWF_HIDDEN) || (hw_orig_holes && (o->flags & HWF_SKIPPED))) break;
        scissor(0, 16, 319, 199);
        if (o->tex && o->tex <= HW_MATERIALS) { draw_ground(o, pts, rgb); break; }
        float v[2 * 16], l[16];
        int n = o->n > 16 ? 16 : o->n;
        for (int i = 0; i < n; i++) {
            v[2 * i] = pts[o->first + i].x;
            v[2 * i + 1] = pts[o->first + i].y;
            l[i] = pts[o->first + i].l;
        }
        draw_array(GL_TRIANGLE_FAN, v, (o->flags & HWF_SHADED) ? l : NULL, n, o, rgb);
        break;
    }
    }
}

static void save_shot(int w, int h) {
    uint8_t *buf = malloc((size_t)w * h * 4);
    uint32_t *img = malloc((size_t)w * h * 4);
    if (buf && img) {
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const uint8_t *s = &buf[((size_t)(h - 1 - y) * w + x) * 4];
                img[(size_t)y * w + x] = (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
            }
        if (png_write(shot_path, img, w, h, 1)) fprintf(stderr, "GL screenshot %s (%dx%d)\n", shot_path, w, h);
    }
    free(buf);
    free(img);
    free(shot_path);
    shot_path = NULL;
}

void gl_present(void) {
    HwView v;
    uint32_t rgb[16];
    hw_view(&v);
    video_palette_rgb(rgb);
    if (!font_ok) make_font();
    update_dither(rgb);
    if (hw_enhanced && g_enh_texture > 0) update_ground();

    int w, h;
    plat_gl_drawable(&w, &h);
    vw = w;
    vh = w * 3 / 4;                                    /* 320x200 shown at 4:3 */
    if (vh > h) { vh = h; vw = h * 4 / 3; }
    vx = (w - vw) / 2;
    vy = (h - vh) / 2;
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(vx, vy, vw, vh);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 320, 200, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glAlphaFunc(GL_GREATER, 0.5f);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnable(GL_SCISSOR_TEST);

    scissor(0, 0, 319, 199);                           /* the page's background, colour 0 */
    const HwOp bg = { .kind = HW_FILL, .colour = 0, .shade = 255, .x = 0, .y = 0, .x1 = 319, .y1 = 199 };
    draw_op(&bg, NULL, rgb);
    for (uint32_t i = 0; i < v.n; i++) draw_op(&v.op[i], v.pt, rgb);

    glDisable(GL_SCISSOR_TEST);
    glDisableClientState(GL_VERTEX_ARRAY);
    if (shot_path) save_shot(w, h);
    plat_gl_swap();
}
