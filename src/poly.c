/*
 * poly.c - the polygon routines of the 3D view, front end (0x072E
 * fill_triangle, 0x0921 fill_quad, 0x08C5): the decisions the original
 * makes about what is drawn, and its side effects on the scratch block.
 * The filling itself is the backend's (render.h).
 *
 * Vertices are viewport coordinates (x 0..319, y 0..183 visible; row y is
 * screen row y+16), already projected by the callers.  For the hw backend
 * the 3D callers also give the view-space points those were projected from
 * (poly_view, poly_bolt), so that it can project them itself, in floating
 * point and at its own resolution.
 */
#include <string.h>
#include "virus.h"
#include "render.h"

static V3 view_buf[4];
static int view_n;                     /* the next polygon's view-space points, if set */
static float nrm_buf[4][3];
static int nrm_n;                      /* and their normals (enhanced mode), if set */
static Ground ground_buf;
static int ground_set;                 /* and it is ground (enhanced mode) */
static V3 bolt_a, bolt_b;
static int bolt_set;
static int mute;                       /* inside a bolt segment: the triangles are not drawn */

void poly_view(const V3 *w, int n) {
    memcpy(view_buf, w, (size_t)n * sizeof *w);
    view_n = n;
}

void poly_normals(const float (*n)[3], int count) {
    memcpy(nrm_buf, n, (size_t)count * sizeof nrm_buf[0]);
    nrm_n = count;
}

void poly_ground(const Ground *g) {
    ground_buf = *g;
    ground_set = 1;
}

void poly_bolt(const V3 *a, const V3 *b) {
    bolt_a = *a;
    bolt_b = *b;
    bolt_set = 1;
}

/* 0x0715 / 0x08FC: a vertex is inside when (u16)x < 320 and (u16)y < 184. */
static int inside(Pt2 p) { return (uint16_t)p.x < 0x140 && (uint16_t)p.y < 0xB8; }

/* 0x072E: in S(0..0xA) = v0, v1, v2.  Drawn only if at least one vertex is
 * inside the viewport (a triangle covering the viewport with all three
 * corners outside is not drawn).  The vertices are sorted by y (signed;
 * swaps v0/v1, v0/v2, v1/v2 in that order) and written back to S(0..0xA). */
void fill_triangle_s(uint8_t colour) {
    int nv = view_n, nn = nrm_n;
    view_n = nrm_n = ground_set = 0;
    Pt2 v[3] = { { S(0), S(2) }, { S(4), S(6) }, { S(8), S(0xA) } }, t;
    int drawn = inside(v[0]) || inside(v[1]) || inside(v[2]);
    if (drawn) {
        if (v[0].y > v[1].y) { t = v[0]; v[0] = v[1]; v[1] = t; }
        if (v[0].y > v[2].y) { t = v[0]; v[0] = v[2]; v[2] = t; }
        if (v[1].y > v[2].y) { t = v[1]; v[1] = v[2]; v[2] = t; }
        S(0) = v[0].x; S(2) = v[0].y; S(4) = v[1].x; S(6) = v[1].y; S(8) = v[2].x; S(0xA) = v[2].y;
    }
    if (mute) return;
    if (R2->poly3 && nv == 3) R2->poly3(g_draw_page, view_buf, nn == 3 ? (const float (*)[3])nrm_buf : NULL, NULL, 3, colour, drawn);
    else if (drawn) R2->tri(g_draw_page, v, colour);
}

/* 0x0921: in S(0..0xE) = v0..v3.  Drawn only if at least one vertex is
 * inside.  The vertices are rotated so that the first one with the
 * smallest y (signed; ties keep the earlier one) comes first, into
 * DS:0036..0045.  A quad whose second and fourth vertices are both lower
 * than the third is not y-monotone and is not drawn (0x0A70).  S(0xA)
 * becomes the bottom y. */
void fill_quad_s(uint8_t colour) {
    int nv = view_n, nn = nrm_n, ng = ground_set;
    view_n = nrm_n = ground_set = 0;
    Pt2 in[4] = { { S(0), S(2) }, { S(4), S(6) }, { S(8), S(0xA) }, { S(0xC), S(0xE) } };
    Pt2 r[4];
    int drawn = 0;
    if (inside(in[0]) || inside(in[1]) || inside(in[2]) || inside(in[3])) {
        int top = 0;
        int16_t ymin = in[0].y;
        for (int i = 1; i < 4; i++)
            if (ymin > in[i].y) { ymin = in[i].y; top = i; }
        for (int i = 0; i < 4; i++) {
            r[i] = in[(top + i) & 3];
            S(0x36 + 4 * i) = r[i].x;
            S(0x38 + 4 * i) = r[i].y;
        }
        if (!(r[1].y > r[2].y && r[3].y > r[2].y)) {           /* else 0x0A70: not drawn */
            drawn = 1;
            if (r[1].y <= r[2].y && r[3].y <= r[2].y) S(0xA) = r[2].y;   /* 0x09FA */
            else if (r[1].y <= r[2].y) S(0xA) = r[3].y;                  /* 0x0A4C */
            else S(0xA) = r[1].y;                                         /* 0x0A9B */
        }
    }
    if (R2->poly3 && nv == 4)
        R2->poly3(g_draw_page, view_buf, nn == 4 ? (const float (*)[3])nrm_buf : NULL, ng ? &ground_buf : NULL, 4, colour, drawn);
    else if (drawn) R2->quad(g_draw_page, r, colour);
}

/* 0x08C5: the quad v0 v1 v2 v3 in S(0..0xE) as the triangles (v0, v1, v2)
 * and (v0, v3, v2).  v0 and v2 are restored between the two (0x072E sorts
 * them in place), v1 is replaced by v3.  The lightning bolt (0x1D3A) is its
 * only caller: a segment one pixel wide, which the hw backend draws from
 * the segment's view-space ends (poly_bolt). */
void fill_quad_as_triangles_s(uint8_t colour) {
    int bolt = bolt_set && R2->bolt3;
    bolt_set = 0;
    mute = bolt;
    int16_t x0 = S(0), y0 = S(2), x2 = S(8), y2 = S(0xA);
    fill_triangle_s(colour);
    S(0) = x0; S(2) = y0; S(8) = x2; S(0xA) = y2;
    S(4) = S(0xC); S(6) = S(0xE);
    fill_triangle_s(colour);
    mute = 0;
    if (bolt) R2->bolt3(g_draw_page, &bolt_a, &bolt_b, colour);
}

/* 0x896A on the draw page (write mode 2 set up by the caller). */
void draw_hspan(uint16_t row_off, int16_t x, int16_t w, uint8_t colour) {
    R2->span(g_draw_page, row_off, x, w, colour);
}
