/*
 * models.c - the 3D models (0x1AF7..0x25C2): the static and rotated model
 * drawers (0x1B0D, 0x2044 / 0x203D, 0x23A0), their deferred triangle list
 * (0x2376), the depth-bucket records that draw them (0x1AF7, 0x1CE8,
 * 0x1D0E, 0x25B7) and the lightning bolt record (0x1D3A, 0x1FEA).
 *
 * A model (constant data in DS, D890h..F32Fh, 43 models):
 *   +0 flags: bit 0 rotatable (uses the matrix DS:016E), bit 1 casts a shadow
 *   +2 vertex count, +4 face count, +6 offset of the faces from the model
 *   +8 vertices: int16 x, y, z (model space, y down)
 *   face (14 bytes): +0 normal (Q15, int16 x3), +6 three vertex pointers
 *        = DS:D690 + 8*index (the projected vertex buffer), +0Ch colour
 * Faces are triangles, filled flat (fill_triangle_s).  Shadows are the
 * faces projected straight down onto the terrain (each vertex dropped to
 * the ground height of its cell), filled black.
 *
 * Positions are view coordinates (see landscape.c): the camera does not
 * rotate, so projection is sx = proj(X, Z, A0h), sy = proj(Y, Z, 46h).
 */
#include <math.h>
#include <string.h>
#include "virus.h"
#include "render.h"
#include "sh4math.h"

#define W16(v) ((int16_t)(uint16_t)(v))

#define MODEL_SHIP  0xD940             /* the player's ship */
#define MVTX_DS     0xD690             /* g_model_vtx: sx, sy, shadow sx, shadow sy */
#define MVTX_N      64             /* D690..D88F; the models start at D890 */
#define DEFTRI_DS   0x01B8             /* g_deferred_tris: x0 y0 x1 y1 x2 y2 colour */
#define DEFTRI_N    50

#define M_FLAGS(m)  vd_u16(m)
#define M_NVTX(m)   vd_u16((uint16_t)((m) + 2))
#define M_NFACE(m)  vd_u16((uint16_t)((m) + 4))
#define M_FACES(m)  ((uint16_t)((m) + vd_u16((uint16_t)((m) + 6))))



/* The projected vertex at DS offset ds (a pointer of the vertex cursor
 * S(0x1A) or of a face).  PORT: models have at most 20 vertices; the clamp
 * only keeps a corrupt pointer inside the buffer. */
static MVtx *model_vtx(uint16_t ds) {
    uint16_t i = (uint16_t)(ds - MVTX_DS) >> 3;
    return &g_model_vtx[i < MVTX_N ? i : MVTX_N - 1];
}

/* PORT (hw renderer): the view-space point of each projected vertex and of
 * its shadow, next to the original's projected buffer DS:D690, and of each
 * entry of the deferred triangle list DS:01B8; the hw backend projects
 * these itself (poly_view). */
static V3 vview[MVTX_N][2];
static V3 dview[DEFTRI_N][3];
static int vview_index(const MVtx *o) { return (int)(o - g_model_vtx); }
static void set_vview(const MVtx *o, int shadow, int16_t x, int16_t y, int16_t z) {
    V3 *w = &vview[vview_index(o)][shadow];
    w->x = x; w->y = y; w->z = z;
}

/* PORT (enhanced mode, smooth model shading, render.h): a normal for each
 * corner of each face, in model space: the mean of the normals of the
 * model's faces at that vertex that lie within the crease angle of this
 * face (g_enh_crease degrees; 0: flat, each face its own normal).  Worked
 * out once per model.  Face normals come from the vertices, turned to
 * agree with the model's own (f+0..4, which the original culls with:
 * outwards).  Where the mean cancels out (thin two-sided parts), the face
 * keeps its own normal. */
#define SM_FACES 64
typedef struct {
    uint16_t m;
    int nf;                            /* 0: not smoothed (flat shading) */
    float n[SM_FACES][3][3];
} SmoothModel;

static SmoothModel smooth_tab[128];
static int n_smooth;
static float smooth_crease = -1;       /* the crease the table was made for */

static void vnorm(float *v) {
    float l2 = m_dot(v[0], v[1], v[2], v[0], v[1], v[2]);
    if (l2 > 1e-18f) { float inv = m_inv_sqrt(l2); v[0] *= inv; v[1] *= inv; v[2] *= inv; }
    else { v[0] = 0; v[1] = 0; v[2] = 0; }
}

static const SmoothModel *smooth_model(uint16_t m) {
    if (smooth_crease != g_enh_crease) { n_smooth = 0; smooth_crease = g_enh_crease; }
    for (int i = 0; i < n_smooth; i++)
        if (smooth_tab[i].m == m) return &smooth_tab[i];
    if (n_smooth == (int)(sizeof smooth_tab / sizeof smooth_tab[0])) n_smooth = 0;
    SmoothModel *s = &smooth_tab[n_smooth++];
    s->m = m;
    s->nf = 0;
    int nv = M_NVTX(m), nf = M_NFACE(m);
    if (g_enh_crease <= 0 || nf <= 0 || nf > SM_FACES || nv <= 0 || nv > MVTX_N) return s;
    float v[MVTX_N][3], fn[SM_FACES][3];
    int idx[SM_FACES][3];
    for (int k = 0; k < nv; k++)
        for (int c = 0; c < 3; c++) v[k][c] = (float)vd_s16((uint16_t)(m + 8 + 6 * k + 2 * c));
    uint16_t f = M_FACES(m);
    for (int i = 0; i < nf; i++, f = (uint16_t)(f + 14)) {
        for (int c = 0; c < 3; c++) {
            idx[i][c] = (uint16_t)(vd_u16((uint16_t)(f + 6 + 2 * c)) - MVTX_DS) >> 3;
            if (idx[i][c] >= nv) return s;            /* not a closed vertex list: flat */
        }
        const float *a = v[idx[i][0]], *b = v[idx[i][1]], *cc = v[idx[i][2]];
        float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { cc[0] - a[0], cc[1] - a[1], cc[2] - a[2] };
        float g[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
        float st[3] = { (float)vd_s16(f), (float)vd_s16((uint16_t)(f + 2)), (float)vd_s16((uint16_t)(f + 4)) };
        vnorm(g);
        vnorm(st);
        if (g[0] == 0 && g[1] == 0 && g[2] == 0) memcpy(g, st, sizeof g);
        else if (g[0] * st[0] + g[1] * st[1] + g[2] * st[2] < 0) { g[0] = -g[0]; g[1] = -g[1]; g[2] = -g[2]; }
        memcpy(fn[i], g, sizeof g);
    }
    float cosc = cosf(g_enh_crease * 3.14159265f / 180.0f);
    for (int i = 0; i < nf; i++)
        for (int c = 0; c < 3; c++) {
            float sum[3] = { 0, 0, 0 };
            for (int j = 0; j < nf; j++) {
                if (idx[j][0] != idx[i][c] && idx[j][1] != idx[i][c] && idx[j][2] != idx[i][c]) continue;
                if (j != i && fn[i][0] * fn[j][0] + fn[i][1] * fn[j][1] + fn[i][2] * fn[j][2] < cosc) continue;
                for (int k = 0; k < 3; k++) sum[k] += fn[j][k];
            }
            vnorm(sum);
            if (sum[0] * fn[i][0] + sum[1] * fn[i][1] + sum[2] * fn[i][2] < 0.2f) memcpy(sum, fn[i], sizeof sum);
            memcpy(s->n[i][c], sum, sizeof sum);
        }
    s->nf = nf;
    return s;
}

/* The model being drawn and whether DS:016E turns it, for face_normals. */
static uint16_t cur_model;
static int cur_rotated;

/* The corner normals of face f of the current model, in view space (its
 * axes are the world's), into out; 0 when not smooth-shaded. */
static int face_normals(uint16_t f, float out[3][3]) {
    if (!hw_enhanced || g_enh_crease <= 0 || !R2->poly3) return 0;
    const SmoothModel *s = smooth_model(cur_model);
    int i = (int)((uint16_t)(f - M_FACES(cur_model)) / 14);
    if (!s->nf || i >= s->nf) return 0;
    for (int c = 0; c < 3; c++) {
        const float *n = s->n[i][c];
        if (cur_rotated) {
            const int16_t *m = g_ship_matrix;          /* rows, Q15 */
            for (int r = 0; r < 3; r++)
                out[c][r] = ((float)m[3 * r] * n[0] + (float)m[3 * r + 1] * n[1] + (float)m[3 * r + 2] * n[2]) / 32768.0f;
            vnorm(out[c]);
        } else {
            memcpy(out[c], n, sizeof out[c]);
        }
    }
    return 1;
}

static float dnrm[DEFTRI_N][3][3];     /* the deferred faces' corner normals */
static uint8_t dnrm_ok[DEFTRI_N];

static int casts_shadow(uint16_t m) { return (M_FLAGS(m) & 2) && g_shadows_off == 0; }

/* `imul; shl dx,1` three times, summed in 16 bits: one row of a Q15
 * matrix (or the cull origin) times a vector. */
static int16_t dot3(const int16_t *a, int16_t x, int16_t y, int16_t z) {
    return W16(fmul(a[0], x) + fmul(a[1], y) + fmul(a[2], z));
}

/* S(6), S(8), S(0xA) = DS:016E matrix * (S(0), S(2), S(4)) */
static void rotate_s(void) {
    const int16_t *m = g_ship_matrix;
    int16_t x = S(0), y = S(2), z = S(4);
    S(6) = dot3(m, x, y, z);
    S(8) = dot3(m + 3, x, y, z);
    S(0xA) = dot3(m + 6, x, y, z);
}

/* The shadow of view point (X, ., Z): the ground height of its cell,
 * projected (0x1BA8.., 0x2176..).  Leaves S(0), S(2) as the original. */
static int16_t shadow_vertex(MVtx *o, int16_t X, int16_t Z) {
    int16_t g = land_height_at((uint16_t)(X + g_cam[0]), (uint16_t)(Z + g_cam[2] - 0xE00), NULL);
    g = W16(g - g_cam[1]);
    S(2) = g;
    set_vview(o, 1, X, g, Z);
    o->shx = proj(X, Z, 0xA0);
    o->shy = proj(g, Z, 0x46);
    S(0) = o->shx;
    S(2) = o->shy;
    return g;
}

/* The triangle of face f (its three vertex pointers at f+6) into
 * S(0..0xA): screen vertices, or their shadows. */
static void face_to_s(uint16_t f, int shadow) {
    V3 w[3];
    for (int k = 0; k < 3; k++) {
        const MVtx *v = model_vtx(vd_u16((uint16_t)(f + 6 + 2 * k)));
        S(4 * k) = shadow ? v->shx : v->sx;
        S(4 * k + 2) = shadow ? v->shy : v->sy;
        w[k] = vview[vview_index(v)][shadow];
    }
    poly_view(w, 3);
    float n[3][3];
    if (!shadow && face_normals(f, n)) poly_normals((const float (*)[3])n, 3);
}

static uint8_t face_colour(uint16_t f) { return (uint8_t)vd_u16((uint16_t)(f + 0xC)); }


/* 0x1B0D: model S(0x1C) at view position S(0..4), without rotation or
 * back-face culling: each face is drawn in model order, preceded by its
 * shadow (so a later shadow can cover an earlier face).  Also the fall-back
 * of draw_rotated_model for models without flag bit 0.
 * out (scratch): S(0x18) model, S(0x1A) end of the vertex buffer, S(0xE) 0,
 * S(0..0xA) the last triangle. */
void draw_static_model(void) {
    cur_model = (uint16_t)S(0x1C);                  /* port: smooth shading */
    cur_rotated = 0;
    g_model_origin[0] = S(0);
    g_model_origin[1] = S(2);
    g_model_origin[2] = S(4);
    uint16_t m = (uint16_t)S(0x1C);
    S(0x18) = W16(m);
    uint16_t n = M_NVTX(m);
    S(0xE) = W16(n);
    S(0x1A) = W16(MVTX_DS);
    uint16_t v = (uint16_t)(m + 8);
    do {                                            /* 0x1B38: vertices */
        int16_t X = W16(vd_s16(v) + g_model_origin[0]);
        int16_t Y = W16(vd_s16((uint16_t)(v + 2)) + g_model_origin[1]);
        int16_t Z = W16(vd_s16((uint16_t)(v + 4)) + g_model_origin[2]);
        v = (uint16_t)(v + 6);
        MVtx *o = model_vtx((uint16_t)S(0x1A));
        o->sx = proj(X, Z, 0xA0);
        o->sy = proj(Y, Z, 0x46);
        set_vview(o, 0, X, Y, Z);
        S(0) = X;                                   /* X and Z popped, S(2) = sy */
        S(2) = o->sy;
        S(4) = Z;
        if (casts_shadow(m)) shadow_vertex(o, X, Z);
        S(0x1A) = W16(S(0x1A) + 8);
        S(0xE) = W16(--n);
    } while (n != 0);

    n = M_NFACE(m);
    S(0xE) = W16(n);
    S(0x1C) = W16(m);
    uint16_t f = M_FACES(m);
    do {                                            /* 0x1C1D: faces */
        if (casts_shadow(m)) {
            face_to_s(f, 1);
            fill_triangle_s(0);
            S(0x18) = W16(m);
            S(0xE) = W16(n);
        }
        face_to_s(f, 0);
        fill_triangle_s(face_colour(f));
        S(0x18) = W16(m);                           /* popped */
        S(0xE) = W16(n);
        f = (uint16_t)(f + 14);
        S(0xE) = W16(--n);
    } while (n != 0);
}

/* 0x2049, the body of 0x2044 / 0x203D: model S(0x1C) rotated by the
 * matrix DS:016E at view position S(0..4).
 *  - vertices are rotated, translated and projected; with shadows, each is
 *    also dropped to the ground, and one that lies below the ground marks
 *    the model (DS:2B69; for the player's ship this is the crash test);
 *  - faces: the normal is rotated; the visibility test uses the object
 *    origin as the view vector (visible iff origin . n <= 0); faces whose
 *    rotated normal points down (n.y >= 0) cast their shadow, drawn at
 *    once, so all of the model's shadows come before any of its faces;
 *  - visible faces are appended to the list DS:01B8 (end S(0x1A)) and
 *    drawn by flush_deferred_triangles(), now or (DS:2B68 set) later. */
static void rotated_model(void) {
    uint16_t m = (uint16_t)S(0x1C);
    if (!(M_FLAGS(m) & 1)) {                        /* 0x2052 */
        draw_static_model();
        return;
    }
    for (int i = 0; i < 3; i++) g_model_origin[i] = g_cull_origin[i] = S(2 * i);
    g_below_ground = 0;
    cur_model = m;                                  /* port: smooth shading */
    cur_rotated = 1;
    S(0x18) = W16(m);
    uint16_t n = M_NVTX(m);
    S(0xE) = W16(n);
    S(0x1A) = W16(MVTX_DS);
    uint16_t v = (uint16_t)(m + 8);
    do {                                            /* 0x208E: vertices */
        S(0) = vd_s16(v);
        S(2) = vd_s16((uint16_t)(v + 2));
        S(4) = vd_s16((uint16_t)(v + 4));
        v = (uint16_t)(v + 6);
        rotate_s();
        int16_t X = W16(S(6) + g_model_origin[0]);
        int16_t Y = W16(S(8) + g_model_origin[1]);
        int16_t Z = W16(S(0xA) + g_model_origin[2]);
        S(0) = X;
        S(2) = Y;
        S(6) = Y;
        S(4) = Z;
        MVtx *o = model_vtx((uint16_t)S(0x1A));
        o->sx = proj(X, Z, 0xA0);
        o->sy = proj(Y, Z, 0x46);
        set_vview(o, 0, X, Y, Z);
        S(2) = o->sy;
        if (casts_shadow(m)) {
            int16_t g = shadow_vertex(o, X, Z);
            if (Y > g) g_below_ground = 0xFF;       /* signed: below the terrain */
        }
        S(0x1A) = W16(S(0x1A) + 8);
        S(0xE) = W16(--n);
    } while (n != 0);

    n = M_NFACE(m);
    S(0xE) = W16(n);
    S(0x1C) = W16(m);
    uint16_t f = M_FACES(m);
    S(0x1A) = W16(DEFTRI_DS);
    do {                                            /* 0x21FC: faces */
        S(0) = vd_s16(f);
        S(2) = vd_s16((uint16_t)(f + 2));
        S(4) = vd_s16((uint16_t)(f + 4));
        rotate_s();
        int16_t dot = dot3(g_cull_origin, S(6), S(8), S(0xA));
        S(0) = dot;
        if (S(8) >= 0 && casts_shadow(m)) {
            face_to_s(f, 1);
            fill_triangle_s(0);
            S(0x18) = W16(m);
            S(0xE) = W16(n);
            S(0) = dot;
        }
        if (S(0) <= 0) {                            /* facing the camera */
            /* PORT: no bound check in the original either; models have at
             * most 20 faces, the list room for 50 */
            uint16_t i = (uint16_t)((uint16_t)S(0x1A) - DEFTRI_DS) / 14;
            DefTri *t = &g_deferred_tris[i < DEFTRI_N ? i : DEFTRI_N - 1];
            const MVtx *a = model_vtx(vd_u16((uint16_t)(f + 6)));
            const MVtx *b = model_vtx(vd_u16((uint16_t)(f + 8)));
            const MVtx *c = model_vtx(vd_u16((uint16_t)(f + 10)));
            t->x0 = a->sx; t->y0 = a->sy;
            t->x1 = b->sx; t->y1 = b->sy;
            t->x2 = c->sx; t->y2 = c->sy;
            t->colour = vd_u16((uint16_t)(f + 0xC));
            V3 *dv = dview[t - g_deferred_tris];
            dv[0] = vview[vview_index(a)][0];
            dv[1] = vview[vview_index(b)][0];
            dv[2] = vview[vview_index(c)][0];
            dnrm_ok[t - g_deferred_tris] = (uint8_t)face_normals(f, dnrm[t - g_deferred_tris]);
            S(0x1A) = W16(S(0x1A) + 14);
        }
        S(0x18) = W16(m);                           /* popped */
        S(0xE) = W16(n);
        S(0) = dot;
        f = (uint16_t)(f + 14);
        S(0xE) = W16(--n);
    } while (n != 0);

    if ((uint16_t)S(0x18) == MODEL_SHIP) g_ship_terrain_hit |= g_below_ground;
    if (g_defer_faces) return;
    flush_deferred_triangles();                     /* falls through into 0x2376 */
}

/* 0x2044 */
void draw_rotated_model(void) {
    g_defer_faces = 0;
    rotated_model();
}

/* 0x203D: the faces are left in the list (end S(0x1A)) for a later
 * flush (record 25B7h) */
void draw_rotated_model_deferred(void) {
    g_defer_faces = 0xFF;
    rotated_model();
}


/* The data segment as f_2376 reads it.  PORT: the port keeps DS as named
 * globals, so the list is read from g_deferred_tris, and the scratch block
 * live; anything else (only reachable in the run-away case below) from a
 * copy of the data segment laid out by the registry, taken once per flush.
 * Past the image, DS:F7F0 is segment 3898h and DS:FEC0 the VIRUS.ART
 * buffer (3905h); the copy takes their tables from vd_gfx and g_art, but
 * not the rasteriser's edge buffer (3898:0008..), which the port does not
 * keep, nor the variables the registry does not dump. */
static uint8_t ds_copy[65536];
static int ds_copy_valid;

static void ds_copy_build(void) {
    memset(ds_copy, 0, sizeof ds_copy);
    memcpy(ds_copy, vd_ds, VD_DS_SIZE);
    memcpy(&ds_copy[0xF7F0], vd_gfx, VD_GFX_SIZE);              /* 3898:0000.. */
    memcpy(&ds_copy[0xFEC0], g_art, 0x10000 - 0xFEC0);           /* 3905:0000.. */
    vars_serialize(ds_copy);
    ds_copy_valid = 1;
}

static uint16_t ds_word(uint16_t off) {
    if (off >= DEFTRI_DS && off < DEFTRI_DS + DEFTRI_N * 14 && !(off & 1)) {
        uint16_t w = (uint16_t)(off - DEFTRI_DS) >> 1;
        const DefTri *t = &g_deferred_tris[w / 7];
        const int16_t f[7] = { t->x0, t->y0, t->x1, t->y1, t->x2, t->y2, (int16_t)t->colour };
        return (uint16_t)f[w % 7];
    }
    if (off < 0x46 && !(off & 1)) return (uint16_t)S(off);
    if (!ds_copy_valid) ds_copy_build();
    return (uint16_t)(ds_copy[off] | ds_copy[(uint16_t)(off + 1)] << 8);
}

/* 0x2376: draw the triangles of the list DS:01B8 up to S(0x1A), in order.
 * A do-while, as the original: an empty list (S(0x1A) = 01B8h, which no
 * closed model produces) is not caught, and the loop runs through the
 * whole data segment (32768 records) before it meets S(0x1A) again. */
void flush_deferred_triangles(void) {
    uint16_t si = DEFTRI_DS;
    ds_copy_valid = 0;
    do {
        for (int i = 0; i < 6; i++) S(2 * i) = W16(ds_word((uint16_t)(si + 2 * i)));
        uint16_t colour = ds_word((uint16_t)(si + 12));
        uint16_t i = (uint16_t)(si - DEFTRI_DS) / 14;
        if (si >= DEFTRI_DS && i < DEFTRI_N && (uint16_t)(si - DEFTRI_DS) % 14 == 0)
        {
            poly_view(dview[i], 3);                 /* port: for the hw backend */
            if (dnrm_ok[i]) poly_normals((const float (*)[3])dnrm[i], 3);
        }
        si = (uint16_t)(si + 14);
        fill_triangle_s((uint8_t)colour);
    } while (si != (uint16_t)S(0x1A));
}

/* 0x23A0: the title screen's ship: model S(0x1C) rotated by DS:016E at
 * S(0..4), no shadows, no deferral (and no check of the rotatable flag):
 * visible faces are drawn as they come. */
void draw_rotated_model_noshadow(void) {
    for (int i = 0; i < 3; i++) g_model_origin[i] = g_cull_origin[i] = S(2 * i);
    uint16_t m = (uint16_t)S(0x1C);
    cur_model = m;                                  /* port: smooth shading */
    cur_rotated = 1;
    S(0x18) = W16(m);
    uint16_t n = M_NVTX(m);
    S(0xE) = W16(n);
    S(0x1A) = W16(MVTX_DS);
    uint16_t v = (uint16_t)(m + 8);
    do {
        S(0) = vd_s16(v);
        S(2) = vd_s16((uint16_t)(v + 2));
        S(4) = vd_s16((uint16_t)(v + 4));
        v = (uint16_t)(v + 6);
        rotate_s();
        int16_t X = W16(S(6) + g_model_origin[0]);
        int16_t Y = W16(S(8) + g_model_origin[1]);
        int16_t Z = W16(S(0xA) + g_model_origin[2]);
        MVtx *o = model_vtx((uint16_t)S(0x1A));
        o->sx = proj(X, Z, 0xA0);
        o->sy = proj(Y, Z, 0x46);
        set_vview(o, 0, X, Y, Z);
        S(0) = X;
        S(2) = o->sy;
        S(4) = Z;
        S(0x1A) = W16(S(0x1A) + 8);
        S(0xE) = W16(--n);
    } while (n != 0);

    n = M_NFACE(m);
    S(0xE) = W16(n);
    S(0x1C) = W16(m);
    uint16_t f = M_FACES(m);
    do {
        S(0) = vd_s16(f);
        S(2) = vd_s16((uint16_t)(f + 2));
        S(4) = vd_s16((uint16_t)(f + 4));
        rotate_s();
        int16_t dot = dot3(g_cull_origin, S(6), S(8), S(0xA));
        S(0) = dot;
        if (dot <= 0) {
            face_to_s(f, 0);
            fill_triangle_s(face_colour(f));
        }
        S(0x18) = W16(m);                           /* popped */
        S(0xE) = W16(n);
        S(0) = dot;
        f = (uint16_t)(f + 14);
        S(0xE) = W16(--n);
    } while (n != 0);
}


/* ------------------------------------------------------ bucket records */

/* 0x1AF7: {model, X, Y, Z} */
const uint8_t *draw_static_model_record(const uint8_t *rec) {
    S(0x1C) = W16(rec_get(rec));
    S(0) = W16(rec_get(rec + 2));
    S(2) = W16(rec_get(rec + 4));
    S(4) = W16(rec_get(rec + 6));
    draw_static_model();
    return rec + 8;
}

/* {model, matrix[9], X, Y, Z}: the matrix goes to DS:016E */
static const uint8_t *load_rotated_record(const uint8_t *rec) {
    S(0x1C) = W16(rec_get(rec));
    for (int i = 0; i < 9; i++) g_ship_matrix[i] = W16(rec_get(rec + 2 + 2 * i));
    S(0) = W16(rec_get(rec + 20));
    S(2) = W16(rec_get(rec + 22));
    S(4) = W16(rec_get(rec + 24));
    return rec + 26;
}

/* 0x1CE8 */
const uint8_t *draw_rotated_model_record(const uint8_t *rec) {
    const uint8_t *end = load_rotated_record(rec);
    draw_rotated_model();
    return end;
}

/* 0x1D0E: the faces stay in the list; its end is kept in DS:0124 for the
 * flush record that follows (the spinning top of object type 0Bh, whose
 * mast is drawn in between) */
const uint8_t *draw_rotated_model_deferred_record(const uint8_t *rec) {
    const uint8_t *end = load_rotated_record(rec);
    draw_rotated_model_deferred();
    g_deferred_end = (uint16_t)S(0x1A);
    return end;
}

/* 0x25B7: {} */
const uint8_t *flush_deferred_record(const uint8_t *rec) {
    S(0x1A) = W16(g_deferred_end);
    flush_deferred_triangles();
    return rec;
}

/* 0x1D3A: the record 0x1CC2 that would follow here (a model with two
 * angles, its matrix built by f_25C3) is stored by nothing: dead code, not
 * decompiled. */

/* 0x1FEA: move the point p by random amounts, S(0) = shift (byte). */
static void bolt_jitter(int16_t *p) {
    uint16_t b, a = rng_step(&b);
    p[0] = W16(p[0] + sar16(W16(a), (uint8_t)S(0)));
    p[1] = W16(p[1] + sar16(W16(b), (uint8_t)S(0)));
    a = rng();
    p[2] = W16(p[2] + sar16(W16(a), (uint8_t)S(0)));
}

/* One 2-pixel-wide segment from a = (S(0), S(2)) to b = (S(8), S(0xA)),
 * with S(4..6) = a + (1, 0) and S(0xC..0xE) = b + (1, 0), as the two
 * triangles of 0x08C5.  b becomes the next segment's a. */
static void bolt_quad(int last) {
    int16_t bx = S(8), by = S(0xA), bx1 = S(0xC), by1 = S(0xE);
    fill_quad_as_triangles_s(0x0F);
    if (last) return;
    S(0) = bx;
    S(2) = by;
    S(4) = bx1;
    S(6) = by1;
}

/* the segment from the last point to view point p (no Z clipping) */
static void bolt_segment(const int16_t *p, int last) {
    S(8) = p[0];
    S(0xA) = p[1];
    S(0xC) = p[2];
    S(8) = proj(S(8), S(0xC), 0xA0);
    S(0xA) = proj(S(0xA), S(0xC), 0x46);
    S(0xC) = W16(S(8) + 1);
    S(0xE) = S(0xA);
    bolt_quad(last);
}

/* 0x1D3A: lightning from view point S to view point E, {S.x S.y S.z E.x
 * E.y E.z}: four white segments through the quarter points, the three
 * inner points jittered at random (DS:2B10 = S, P1, P2, P3, E). */
const uint8_t *draw_lightning_record(const uint8_t *rec) {
    int16_t *pt = g_bolt_pts;
    for (int i = 0; i < 6; i++) S(2 * i) = W16(rec_get(rec + 2 * i));
    pt[0] = S(0); pt[1] = S(2); pt[2] = S(4);
    pt[12] = S(6); pt[13] = S(8); pt[14] = S(0xA);
    for (int c = 0; c < 3; c++) {                   /* S(0..4) = P1, S(6..A) = step */
        int16_t d = sar16(W16(S(6 + 2 * c) - S(2 * c)), 2);
        S(2 * c) = W16(S(2 * c) + d);
        S(6 + 2 * c) = d;
    }
    for (int c = 0; c < 3; c++) {
        pt[3 + c] = S(2 * c);
        pt[6 + c] = W16(pt[3 + c] + S(6 + 2 * c));
        pt[9 + c] = W16(pt[6 + c] + S(6 + 2 * c));
    }
    S(0) = 8; bolt_jitter(&pt[3]);
    S(0) = 7; bolt_jitter(&pt[6]);
    S(0) = 8; bolt_jitter(&pt[9]);

    /* first segment S -> P1 (0x1DFE) */
    S(0) = pt[0]; S(2) = pt[1]; S(4) = pt[2];
    S(6) = pt[3]; S(8) = pt[4]; S(0xA) = pt[5];
    S(0) = proj(S(0), S(4), 0xA0);
    S(2) = proj(S(2), S(4), 0x46);
    S(6) = proj(S(6), S(0xA), 0xA0);
    S(8) = proj(S(8), S(0xA), 0x46);
    S(0xA) = S(8);
    S(8) = S(6);
    S(4) = W16(S(0) + 1);
    S(6) = S(2);
    S(0xC) = W16(S(8) + 1);
    S(0xE) = S(0xA);
    V3 P[5];                                        /* port: the view-space ends, for the hw backend */
    for (int k = 0; k < 5; k++) { P[k].x = pt[3 * k]; P[k].y = pt[3 * k + 1]; P[k].z = pt[3 * k + 2]; }
    poly_bolt(&P[0], &P[1]);
    bolt_quad(0);
    poly_bolt(&P[1], &P[2]);
    bolt_segment(&pt[6], 0);                        /* P1 -> P2 */
    poly_bolt(&P[2], &P[3]);
    bolt_segment(&pt[9], 0);                        /* P2 -> P3 */
    poly_bolt(&P[3], &P[4]);
    bolt_segment(&pt[12], 1);                       /* P3 -> E */
    return rec + 12;
}
