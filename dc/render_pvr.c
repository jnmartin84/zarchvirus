/*
 * render_pvr.c - the hw backend's Dreamcast display: the shown page's
 * operations (src/render_hw.h) drawn by the PowerVR at 640x480, the 320x200
 * page filling the 4:3 screen (as in the Alpha Waves port: KOS's pvr_*
 * calls, no GL layer, no pvr_prim).
 *
 * Lists.  The opaque list is sent as it is written, by direct rendering
 * (pvr_dr_target / pvr_dr_commit); the glyphs, textured with transparent
 * texels, go to the punch-through list through a vertex buffer that KOS
 * sends by DMA when the scene ends.
 *
 * Order.  Every polygon passes the depth test (ALWAYS), so within the
 * opaque list the last one drawn over a pixel wins: the original's
 * painter's order, as the operations come.  The vertices' z is then free to
 * be 1/z for the ground textures, which the PowerVR maps
 * perspective-correctly from it; untextured polygons get one z (their
 * colours and the dither pattern are interpolated on the screen, as on the
 * desktop).  The punch-through list is drawn after the opaque one: text is
 * always on top (in this game it is drawn last anyway).
 *
 * Clipping.  The PowerVR clips to the screen; the 3D is clipped here only
 * against the top of the 3D view (row 16, under the status strip), and
 * only when a polygon crosses it (attributes interpolated in perspective).
 *
 * Textures, made once: the font as an atlas (ARGB1555, white, the ink
 * opaque), the dither patterns (8x8, colour C and C^8 in a checkerboard,
 * one texel a page pixel), the ground textures of the enhanced mode
 * (src/hw_tex.c, grey RGB565, mipmapped, bilinear), and the pictures loaded into video
 * memory (the title picture, the scanner) as 4-bit textures on palette 0,
 * which follows the game's palette each frame.
 */
#include <kos.h>
#include <math.h>
#include <string.h>
#include "../src/virus.h"
#include "../src/render.h"
#include "../src/render_hw.h"
#include "dc.h"

#define SX (640.0f / 320.0f)
#define SY (480.0f / 200.0f)

#define PT_BUF_SIZE (128 * 1024)       /* two halves: KOS double-buffers it */
static uint8_t __attribute__((aligned(32))) pt_buf[PT_BUF_SIZE];

static pvr_poly_hdr_t hdr_col, hdr_font, hdr_dither[16], hdr_ground[HW_MATERIALS], hdr_image[HW_MAX_IMAGES];
/* A 128x128 16-bit texture with its mipmaps: 6 bytes, then 1x1 .. 128x128
 * (2 (1 + 4 + ... + 128^2) bytes), rounded up for the store queues. */
#define GROUND_SIZE 128
#define GROUND_BYTES ((6 + 2 * (GROUND_SIZE * GROUND_SIZE * 4 - 1) / 3 + 31) & ~31)

static pvr_ptr_t tex_font, tex_dither[16], tex_ground[HW_MATERIALS], tex_image[HW_MAX_IMAGES];
static int image_tw[HW_MAX_IMAGES], image_th[HW_MAX_IMAGES];
static uint32_t image_serial[HW_MAX_IMAGES], dither_palette, ground_serial;
static int font_ok;

static void compile_txr(pvr_poly_hdr_t *h, int list, int fmt, int w, int ht, pvr_ptr_t t, int filter, int env) {
    pvr_poly_cxt_t c;
    pvr_poly_cxt_txr(&c, list, fmt, w, ht, t, filter);
    c.gen.culling = PVR_CULLING_NONE;
    c.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    c.txr.env = env;
    pvr_poly_compile(h, &c);
}

int pvr_display_init(void) {
    pvr_init_params_t params = {
        /* opaque, opaque modifiers, translucent, translucent modifiers, punch-through */
        { PVR_BINSIZE_16, PVR_BINSIZE_0, PVR_BINSIZE_0, PVR_BINSIZE_0, PVR_BINSIZE_16 },
        512 * 1024,                    /* the TA's vertex buffer in video memory */
        1,                             /* vertex DMA: the punch-through list's buffer */
        0, 0, 2, 0, 0,
    };
    vid_set_mode(DM_640x480, PM_RGB565);
    if (pvr_init(&params) < 0) return 0;
    pvr_set_vertbuf(PVR_LIST_PT_POLY, pt_buf, PT_BUF_SIZE);
    pvr_set_bg_color(0.0f, 0.0f, 0.0f);
    pvr_set_zclip(0.0f);
    *(volatile uint32_t *)0xA05F811C = 0x80;   /* punch-through: alpha >= 128 is drawn */
    pvr_set_pal_format(PVR_PAL_ARGB8888);

    pvr_poly_cxt_t c;
    pvr_poly_cxt_col(&c, PVR_LIST_OP_POLY);
    c.gen.culling = PVR_CULLING_NONE;
    c.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    pvr_poly_compile(&hdr_col, &c);

    tex_font = pvr_mem_malloc(128 * 64 * 2);
    for (int i = 0; i < 16; i++) tex_dither[i] = pvr_mem_malloc(8 * 8 * 2);
    for (int m = 0; m < HW_MATERIALS; m++) tex_ground[m] = pvr_mem_malloc(GROUND_BYTES);
    return 1;
}

/* ---------------------------------------------------------- textures */

static uint16_t rgb565(uint32_t c) {
    return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
}

/* The font atlas: glyph g at column g % 16, row g / 16, 8x9 cells. */
static void make_font(void) {
    static uint16_t buf[128 * 64];
    memset(buf, 0, sizeof buf);
    for (int g = 0; g < 108; g++) {
        const uint8_t *rows = hw_glyph_rows(g);
        for (int r = 0; r < 9; r++)
            for (int x = 0; x < 8; x++)
                if (rows[r] & (0x80 >> x)) buf[((g / 16) * 9 + r) * 128 + (g % 16) * 8 + x] = 0xFFFF;
    }
    pvr_txr_load(buf, tex_font, sizeof buf);
    compile_txr(&hdr_font, PVR_LIST_PT_POLY, PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_NONTWIDDLED, 128, 64, tex_font,
                PVR_FILTER_NONE, PVR_TXRENV_MODULATE);
    font_ok = 1;
}

static uint32_t palette_hash(const uint32_t rgb[16]) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 16; i++) h = (h ^ rgb[i]) * 16777619u;
    return h;
}

/* The checkerboards: texel (x + y) even colour C, odd C ^ 8. */
static void update_dither(const uint32_t rgb[16]) {
    uint32_t ph = palette_hash(rgb);
    if (ph == dither_palette) return;
    dither_palette = ph;
    for (int c = 0; c < 16; c++) {
        static uint16_t buf[64];
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) buf[y * 8 + x] = rgb565(rgb[((x + y) & 1) ? (c ^ 8) : c]);
        pvr_txr_load_ex(buf, tex_dither[c], 8, 8, PVR_TXRLOAD_16BPP);
        compile_txr(&hdr_dither[c], PVR_LIST_OP_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_TWIDDLED, 8, 8, tex_dither[c],
                    PVR_FILTER_NONE, PVR_TXRENV_MODULATE);
    }
}

/* The ground textures with all their mipmap levels (hw_tex.c's, 128x128
 * down to 1x1), as the PowerVR keeps them: twiddled, smallest first, the
 * 1x1 at byte 6 (16-bit texels), the largest last; the header points at
 * the start and the PowerVR picks the level per pixel.  Without them the
 * far ground, many texels to a pixel, shimmered. */
static uint32_t twiddle_bits(uint32_t v) {     /* bits 0..6 to the even bits */
    v = (v | (v << 4)) & 0x0F0Fu;
    v = (v | (v << 2)) & 0x3333u;
    v = (v | (v << 1)) & 0x5555u;
    return v;
}

static void update_ground(void) {
    uint32_t ser;
    int size;
    if (!hw_tex_level(0, 0, &size, &ser) || ser == ground_serial || size > GROUND_SIZE) return;
    ground_serial = ser;
    static uint16_t buf[GROUND_BYTES / 2] __attribute__((aligned(32)));
    int levels = hw_tex_levels();
    for (int m = 0; m < HW_MATERIALS; m++) {
        memset(buf, 0, 6);
        uint32_t off = 6 / 2;                          /* in texels */
        for (int l = levels - 1; l >= 0; l--) {
            int s;
            const uint8_t *px = hw_tex_level(m, l, &s, NULL);
            uint16_t *d = buf + off;
            for (int y = 0; y < s; y++)
                for (int x = 0; x < s; x++)
                    d[twiddle_bits((uint32_t)y) | twiddle_bits((uint32_t)x) << 1] = rgb565(0x010101u * px[y * s + x]);
            off += (uint32_t)(s * s);
        }
        pvr_txr_load(buf, tex_ground[m], (off * 2 + 31) & ~31u);
        pvr_poly_cxt_t c;
        pvr_poly_cxt_txr(&c, PVR_LIST_OP_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_TWIDDLED, size, size, tex_ground[m],
                         PVR_FILTER_BILINEAR);
        c.gen.culling = PVR_CULLING_NONE;
        c.depth.comparison = PVR_DEPTHCMP_ALWAYS;
        c.txr.env = PVR_TXRENV_MODULATE;
        c.txr.mipmap = PVR_MIPMAP_ENABLE;
        c.txr.mipmap_bias = PVR_MIPBIAS_NORMAL;
        pvr_poly_compile(&hdr_ground[m], &c);
    }
}

static int pow2(int v) { int p = 8; while (p < v) p <<= 1; return p; }

/* An image as a twiddled 4-bit texture on palette 0, made again when its
 * pixels change (the scanner, every frame). */
static int image_texture(int id, float *u1, float *v1) {
    int w, h;
    uint32_t serial;
    const uint8_t *px = hw_image(id, &w, &h, &serial);
    if (!px) return 0;
    int tw = pow2(w), th = pow2(h);
    if (image_serial[id] != serial || !tex_image[id]) {
        if (!tex_image[id] || image_tw[id] < tw || image_th[id] < th) {
            if (tex_image[id]) pvr_mem_free(tex_image[id]);
            tex_image[id] = pvr_mem_malloc((size_t)tw * th / 2);
            image_tw[id] = tw;
            image_th[id] = th;
        }
        tw = image_tw[id];
        th = image_th[id];
        static uint8_t packed[512 * 256 / 2];
        if ((size_t)tw * th / 2 > sizeof packed) return 0;
        memset(packed, 0, (size_t)tw * th / 2);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                uint8_t v = px[y * w + x] & 15;
                int i = y * tw + x;
                packed[i / 2] |= (uint8_t)((i & 1) ? v << 4 : v);
            }
        pvr_txr_load_ex(packed, tex_image[id], tw, th, PVR_TXRLOAD_4BPP);
        compile_txr(&hdr_image[id], PVR_LIST_OP_POLY, PVR_TXRFMT_PAL4BPP | PVR_TXRFMT_4BPP_PAL(0), tw, th,
                    tex_image[id], PVR_FILTER_NONE, PVR_TXRENV_REPLACE);
        image_serial[id] = serial;
    }
    *u1 = (float)w / (float)image_tw[id];
    *v1 = (float)h / (float)image_th[id];
    return 1;
}

/* -------------------------------------------------------- submission */

static pvr_dr_state_t dr;
static const pvr_poly_hdr_t *op_hdr_cur, *pt_hdr_cur;
static uint8_t *pt_tail;
static size_t pt_bytes;

/* A vertex: page coordinates, q (1/z; the depth the PowerVR maps textures
 * with), texture coordinates and brightness. */
typedef struct { float x, y, q, u, v, l; } Vert;

static void op_header(const pvr_poly_hdr_t *h) {
    if (h == op_hdr_cur) return;
    uint32_t *d = (uint32_t *)pvr_dr_target(dr);      /* store queues: 32-bit writes */
    const uint32_t *src = (const uint32_t *)h;
    for (int i = 0; i < 8; i++) d[i] = src[i];
    pvr_dr_commit(d);
    op_hdr_cur = h;
}

static void pt_header(const pvr_poly_hdr_t *h) {
    if (h == pt_hdr_cur || pt_bytes + 32 > PT_BUF_SIZE / 2 - 64) return;
    memcpy(pt_tail + pt_bytes, h, 32);
    pt_bytes += 32;
    pt_hdr_cur = h;
}

static uint32_t argb_scaled(uint32_t c, float l) {
    if (l == 1.0f) return 0xFF000000u | c;
    float r = (float)((c >> 16) & 255) * l, g = (float)((c >> 8) & 255) * l, b = (float)(c & 255) * l;
    return 0xFF000000u | (uint32_t)(r > 255 ? 255 : r < 0 ? 0 : r) << 16 | (uint32_t)(g > 255 ? 255 : g < 0 ? 0 : g) << 8 |
           (uint32_t)(b > 255 ? 255 : b < 0 ? 0 : b);
}

/* A convex polygon as a triangle strip (0, 1, n-1, 2, n-2, ...), into the
 * opaque list or the punch-through buffer; colour c times each vertex's
 * brightness. */
static void strip(const Vert *v, int n, uint32_t c, int pt) {
    if (n < 3) return;
    if (pt && pt_bytes + (size_t)n * 32 > PT_BUF_SIZE / 2 - 64) return;
    int lo = 1, hi = n - 1;
    for (int k = 0; k < n; k++) {
        int i = k == 0 ? 0 : (k & 1) ? lo++ : hi--;
        pvr_vertex_t *t;
        if (pt) {
            t = (pvr_vertex_t *)(pt_tail + pt_bytes);
            pt_bytes += 32;
        } else {
            t = pvr_dr_target(dr);
        }
        t->flags = k == n - 1 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        t->x = v[i].x * SX;
        t->y = v[i].y * SY;
        t->z = v[i].q;
        t->u = v[i].u;
        t->v = v[i].v;
        t->argb = argb_scaled(c, v[i].l);
        t->oargb = 0;
        if (!pt) pvr_dr_commit(t);
    }
}

/* Sutherland-Hodgman against one edge; in perspective: q, u*q, v*q are
 * linear on the screen (u and v are kept as u*q and v*q while clipping). */
static int clip_edge(const Vert *in, int n, Vert *out, int axis, float bound, int upper) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const Vert *a = &in[i], *b = &in[(i + 1) % n];
        float av = axis ? a->y : a->x, bv = axis ? b->y : b->x;
        int ain = upper ? av <= bound : av >= bound;
        int bin = upper ? bv <= bound : bv >= bound;
        if (ain) out[m++] = *a;
        if (ain != bin) {
            float t = (bound - av) / (bv - av);
            Vert c;
            c.x = a->x + (b->x - a->x) * t;
            c.y = a->y + (b->y - a->y) * t;
            c.q = a->q + (b->q - a->q) * t;
            c.u = a->u + (b->u - a->u) * t;
            c.v = a->v + (b->v - a->v) * t;
            c.l = a->l + (b->l - a->l) * t;
            if (axis) c.y = bound;
            else c.x = bound;
            out[m++] = c;
        }
    }
    return m;
}

/* The 3D view's top, row y0 (the status strip is above it): the only edge
 * clipped here - the others are the screen's, which the PowerVR clips -
 * and only for the polygons that cross it. */
#define GUARD 1024.0f                  /* page pixels around the page the PowerVR is given at most */

static int clip_view(Vert *v, int n, float y0) {
    static Vert tmp[40];
    if (n > 16) return 0;
    int above = 0, far = 0;
    for (int i = 0; i < n; i++) {
        above += v[i].y < y0;
        far |= v[i].x < -GUARD || v[i].x > 320.0f + GUARD || v[i].y > 200.0f + GUARD;
    }
    if (above == n) return 0;
    if (!above && !far) return n;           /* nearly all of them */
    for (int i = 0; i < n; i++) { v[i].u *= v[i].q; v[i].v *= v[i].q; }
    int m = n;
    if (far) {                              /* reaching far off the screen (the near ground): a guard band */
        m = clip_edge(v, m, tmp, 0, -GUARD, 0);
        m = clip_edge(tmp, m, v, 0, 320.0f + GUARD, 1);
        m = clip_edge(v, m, tmp, 1, 200.0f + GUARD, 1);
        for (int i = 0; i < m; i++) v[i] = tmp[i];
    }
    if (above) {
        m = clip_edge(v, m, tmp, 1, y0, 0);
        for (int i = 0; i < m; i++) v[i] = tmp[i];
    }
    for (int i = 0; i < m; i++) { v[i].u /= v[i].q; v[i].v /= v[i].q; }
    return m;
}

/* An axis-aligned rectangle (page pixels, x1/y1 exclusive). */
static void rect(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c,
                 const pvr_poly_hdr_t *h, int pt) {
    Vert v[4] = {
        { x0, y0, 1, u0, v0, 1 }, { x1, y0, 1, u1, v0, 1 }, { x1, y1, 1, u1, v1, 1 }, { x0, y1, 1, u0, v1, 1 },
    };
    if (pt) pt_header(h);
    else op_header(h);
    strip(v, 4, c, pt);
}

static uint32_t avg(uint32_t a, uint32_t b) {
    return ((((a >> 16) & 255) + ((b >> 16) & 255)) / 2) << 16 | ((((a >> 8) & 255) + ((b >> 8) & 255)) / 2) << 8 |
           (((a & 255) + (b & 255)) / 2);
}

static void draw_op(const HwOp *o, const HwPt *pts, const uint32_t rgb[16]) {
    uint32_t c = rgb[o->colour & 15];
    float shade = (float)o->shade / 255.0f;
    switch (o->kind) {
    case HW_FILL: {
        float x0 = o->x, y0 = o->y, x1 = (float)o->x1 + 1, y1 = (float)o->y1 + 1;
        if (o->flags & HWF_DITHER)
            rect(x0, y0, x1, y1, x0 / 8, y0 / 8, x1 / 8, y1 / 8, argb_scaled(0xFFFFFF, shade),
                 &hdr_dither[o->colour & 15], 0);
        else
            rect(x0, y0, x1, y1, 0, 0, 0, 0, argb_scaled(c, shade), &hdr_col, 0);
        break;
    }
    case HW_GLYPH: {
        float u0 = (float)((o->code % 16) * 8) / 128.0f, v0 = (float)((o->code / 16) * 9) / 64.0f;
        rect(o->x, o->y, (float)o->x + 8, (float)o->y + 9, u0, v0, u0 + 8.0f / 128.0f, v0 + 9.0f / 64.0f,
             argb_scaled(c, shade), &hdr_font, 1);
        break;
    }
    case HW_IMAGE: {
        float u1, v1;
        if (image_texture(o->code, &u1, &v1))
            rect(o->x, o->y, (float)o->x1 + 1, (float)o->y1 + 1, 0, 0, u1, v1, 0xFFFFFFFFu, &hdr_image[o->code], 0);
        break;
    }
    case HW_POLY: {
        if ((o->flags & HWF_HIDDEN) || (hw_orig_holes && (o->flags & HWF_SKIPPED))) break;
        static Vert v[64];
        int n = o->n > 16 ? 16 : o->n;
        int ground = o->tex && o->tex <= HW_MATERIALS;
        int shaded = (o->flags & HWF_SHADED) != 0;
        for (int i = 0; i < n; i++) {
            const HwPt *p = &pts[o->first + i];
            v[i].x = p->x;
            v[i].y = p->y;
            v[i].q = ground ? p->q : 1.0f;
            v[i].u = p->u;
            v[i].v = p->v;
            v[i].l = shaded ? p->l : 1.0f;
        }
        n = clip_view(v, n, 16.0f);
        if (n < 3) break;
        if (ground) {
            if (o->flags & HWF_DITHER) c = avg(c, rgb[(o->colour ^ 8) & 15]);
            op_header(&hdr_ground[o->tex - 1]);
            strip(v, n, c, 0);
        } else if (o->flags & HWF_DITHER) {
            for (int i = 0; i < n; i++) { v[i].u = v[i].x / 8; v[i].v = v[i].y / 8; }   /* the pattern on the screen */
            op_header(&hdr_dither[o->colour & 15]);
            strip(v, n, 0xFFFFFF, 0);
        } else {
            op_header(&hdr_col);
            strip(v, n, c, 0);
        }
        break;
    }
    }
}

/* ------------------------------------------------------------ a frame */

void pvr_present(void) {
    HwView v;
    uint32_t rgb[16];
    hw_view(&v);
    video_palette_rgb(rgb);
    if (!font_ok) make_font();
    update_dither(rgb);
    if (hw_enhanced && g_enh_texture > 0) update_ground();
    for (int i = 0; i < 16; i++) pvr_set_pal_entry((uint32_t)i, 0xFF000000u | rgb[i]);

    static unsigned frames;
    static uint64_t t_last, busy, window, present_us;
    uint64_t t0 = timer_us_gettime64();
    if (!t_last) t_last = t0;
    pvr_wait_ready();
    uint64_t t1 = timer_us_gettime64();
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_OP_POLY);
    pvr_dr_init(&dr);
    op_hdr_cur = pt_hdr_cur = NULL;
    pt_tail = pvr_vertbuf_tail(PVR_LIST_PT_POLY);
    pt_bytes = 0;

    rect(0, 0, 320, 200, 0, 0, 0, 0, 0xFF000000u | rgb[0], &hdr_col, 0);
    for (uint32_t i = 0; i < v.n; i++) draw_op(&v.op[i], v.pt, rgb);

    pvr_list_finish();
    pvr_vertbuf_written(PVR_LIST_PT_POLY, pt_bytes);
    pvr_scene_finish();

    /* the debug console, every 300 pictures: how busy the CPU was (all but
     * the waits for the PowerVR) */
    frames++;
    uint64_t t2 = timer_us_gettime64();
    busy += (t0 - t_last) + (t2 - t1);
    window += t2 - t_last;
    if (frames % 300 == 0) {
        printf("pvr: %u pictures, %u ops, %.1f pictures/s, cpu %.0f%%: game %.0f%%, enhanced %.0f%%, "
               "in-between %.0f%%, display %.0f%%\n",
               frames, (unsigned)v.n, 300.0 * 1e6 / (double)window,
               100.0 * (double)(busy > g_prof_us[PROF_IDLE] ? busy - g_prof_us[PROF_IDLE] : 0) / (double)window,
               100.0 * (double)g_prof_us[PROF_GAME] / (double)window,
               100.0 * (double)g_prof_us[PROF_ENHANCED] / (double)window,
               100.0 * (double)g_prof_us[PROF_BETWEEN] / (double)window, 100.0 * (double)present_us / (double)window);
        busy = window = present_us = 0;
        for (int i = 0; i < PROF_N; i++) g_prof_us[i] = 0;
    }
    present_us += t2 - t1;
    t_last = t2;
}
