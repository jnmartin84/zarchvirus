/*
 * landscape.c - the landscape: map generation (0x0C2A land_generate_height,
 * 0x0E02 build_maps, 0x1146, 0x1196), the terrain query (0x11E7), the depth
 * bucket reset (0x118A) and the landscape renderer 0x126B with its object
 * queuer (0x17EC-0x1AF6) and its depth-bucket dispatcher (0x17CF), including
 * the particle dot records 0x38D3..0x3D44 that the dispatcher draws.
 *
 * World: x and z are uint16 and wrap (a 256x256-cell torus, cell = high
 * byte); y is int16 and grows downwards (launch pad 420h, sea 560h).  The
 * camera has a fixed orientation looking along +z: view coordinates are
 * X = x - cam_x, Y = y - cam_y, Z = z - cam_z + 0E00h, and the projection is
 * sx = 160 + X*256/Z, sy = 70 + Y*256/Z (proj()), viewport row sy = screen
 * row sy + 16.
 *
 * The two world maps (segments 0919h and 1919h) are indexed
 * (z & FF00h) | (x >> 8).
 */
#include <math.h>
#include <string.h>
#include "virus.h"
#include "render.h"
#include "sh4math.h"

uint8_t g_hmap[65536];                 /* 0919h:0000 height bytes: y = b*8 - 298h */
uint8_t g_omap[65536];                 /* 1919h:0000 object/feature bytes */

/* 16-bit wrap of an int expression (the original's add/sub on words) */
#define W16(v) ((int16_t)(uint16_t)(v))

#define CELL(x, z)   ((uint16_t)(((uint16_t)(z) & 0xFF00u) | ((uint16_t)(x) >> 8)))

/* Object map types (low 4 bits; bit 4 destroyed, bit 5 infected). */
#define OBJ_PAD_MARK  0x0A
#define OBJ_SPINNER   0x0B             /* spinning part on a mast (grid of 64) */
#define OBJ_SEA       0x0C             /* the one sea object */

/* Models the queuer names directly (DS offsets of the model data). */
#define MODEL_SPINNER_TOP  0xED90
#define MODEL_SPINNER_MAST 0xEE0A
#define MODEL_SEA_OBJECT   0xD9FC

/* Bucket record handlers (code addresses kept as record words). */
#define H_STATIC_MODEL   0x1AF7
#define H_ROTATED_MODEL  0x1CE8
#define H_ROTATED_DEFER  0x1D0E
#define H_LIGHTNING      0x1D3A
#define H_FLUSH_DEFERRED 0x25B7
#define H_SCORE_POPUP    0x568A


/* ------------------------------------------------------------- terrain */

/* DS:2C5A, the launch-pad colours, read with index 4*(z>>7) + (x>>8).  The
 * table has 76 bytes; the largest indices (4Ch in f_0C2A and f_11E7, 4Dh in
 * f_11E7 for the wider pad of levels 1/2) read on into DS:2CA6, the first
 * word of the projected landscape grid (whatever the last frame left there). */
static uint8_t pad_colour(uint16_t x, uint16_t z) {
    uint16_t i = (uint16_t)((uint16_t)(((uint16_t)(z << 3) & 0xFC00u) + x) >> 8);
    if (i < sizeof g_pad_colour) return g_pad_colour[i];
    i = (uint16_t)(i - sizeof g_pad_colour);
    uint16_t w = (uint16_t)g_land_vtx[i >> 1];
    return (uint8_t)((i & 1) ? w >> 8 : w);
}

/* sin_tab entry for a 16-bit angle (1024 per turn) */
static int16_t sinw(uint16_t a) { return g_sin_tab[a >> 6]; }

/* 0x0C2A (with the pad branch 0x0BEF): the procedural height of the world
 * point x = S(0xC), z = S(0xE).
 * out: S(2) height (y down), S(6) type: 7 shore, 8 sea (height clamped to
 * 560h), 9 land, or the pad colour.  S(4), S(8), S(0xA) serve as temporaries
 * in the original and are restored; S(6) is overwritten. */
static void land_generate_height(void) {
    uint16_t x = (uint16_t)S(0xC), z = (uint16_t)S(0xE);

    if (x < 0x900 && z < 0x900) {                       /* 0x0BEF: the launch pad */
        S(2) = 0x420;
        S(6) = pad_colour(x, z);
        return;
    }

    /* Sum of eight sines, accumulated in CX:BX with cdq/add/adc.  The
     * seventh term feeds the angle of the eighth (AX left over). */
    int16_t t7 = sar16(sinw((uint16_t)(11 * x - 7 * z)), 2);
    int32_t s = (int32_t)sinw((uint16_t)(x - 2 * z))
              + sinw((uint16_t)(3 * x + z))
              + sinw((uint16_t)(3 * z - 2 * x))
              + sar16(sinw((uint16_t)(4 * x - 5 * z)), 1)
              + sar16(sinw((uint16_t)(2 * z - 5 * x)), 1)
              + sar16(sinw((uint16_t)(6 * x + 5 * z)), 1)
              + t7
              + sar16(sinw((uint16_t)(11 * z + (uint16_t)t7)), 2);

    /* 0x0D8D: `shr cl,1; rcr bx,1` [2B74] times: a logical shift of the low
     * 24 bits of the sum (the loop counter is CH, so a count of 0 would
     * shift 256 times). */
    uint32_t u = (uint32_t)s & 0xFFFFFFu;
    uint8_t n = g_land_shift;
    do u >>= 1; while (--n != 0);
    uint16_t v = (uint16_t)u;

    if (g_land_negate) v = (uint16_t)-v;
    if (!(v & 0x8000) && g_land_fold) v = (uint16_t)-v;   /* 0x0DAD: v = -|v| */
    int16_t h = (int16_t)(uint16_t)(v + (uint16_t)g_land_base);

    S(2) = h;
    if (h > 0x510) {
        if (h > 0x560) { S(2) = 0x560; S(6) = 8; }        /* sea */
        else S(6) = 7;                                      /* shore (560h itself too) */
    } else {
        S(6) = 9;                                           /* land */
    }
}

/* 0x11E7: the terrain as the game sees it, a step function per cell. */
int16_t land_height_at(uint16_t x, uint16_t z, uint16_t *type) {
    int16_t h;
    uint16_t t;
    if (x < g_pad_x_limit && z < 0x900) {                 /* the launch pad */
        if (x < 0x900) h = 0x420;
        else h = (int16_t)(uint16_t)(g_hmap[CELL(x, z)] * 8u + 0xFD68u);  /* 0x124A: levels 1/2 */
        t = pad_colour(x, z);
    } else {
        uint8_t b = g_hmap[CELL(x, z)];
        h = (int16_t)(uint16_t)(b * 8u + 0xFD68u);            /* b*8 - 298h */
        if (h > 0x510) t = h < 0x560 ? 7 : 8;                 /* shore / sea */
        else t = (uint16_t)(9 + (b & 3));                     /* four land colours */
    }
    if (type) *type = t;
    return h;
}

/* 0x1146: one random cell; a sea cell gets the sea object (type 0Ch). */
static void place_sea_object(void) {
    uint16_t b;
    rng_step(&b);
    S(0xC) = W16((b & 0xFF) << 8);
    S(0xE) = W16(b & 0xFF00);
    land_generate_height();
    if (S(6) == 8) g_omap[b] = OBJ_SEA;
}

/* 0x118A */
void reset_depth_buckets(void) {
    for (int i = 0; i < 10; i++) g_buckets[i] = g_buckets_init[i];
}

/* 0x1196: S(0) attempts at putting an object of type S(2) on a random cell;
 * only land not higher than the shore line and not at pad height takes it
 * (bits 5-7 of the cell are kept).  out: S(0) = 0. */
static void scatter_objects(void) {
    do {
        uint16_t b;
        rng_step(&b);
        int16_t h = land_height_at((uint16_t)((b & 0xFF) << 8), (uint16_t)(b & 0xFF00), NULL);
        if (h <= 0x510 && h != 0x420)
            g_omap[b] = (uint8_t)((g_omap[b] & 0xE0) | (uint8_t)S(2));
        S(0) = W16(S(0) - 1);
    } while (S(0) != 0);
}

/* 0x0E02: build the maps for landscape S(0) (0..2).  The height map is only
 * regenerated when the landscape changes; the object map and the scanner
 * bitmap are rebuilt every time.  Scratch S(0) S(2) S(6) S(0xC) S(0xE) are
 * clobbered. */
void build_maps(void) {
    g_level = S(0);
    if (g_level != g_level_built) {
        if (g_level == 0) {
            g_land_shift = 7; g_land_negate = 0xFF; g_land_base = 0x520;
            g_pad_x_limit = 0x900; g_land_fold = 0;
        } else if (g_level == 1) {
            g_land_shift = 6; g_land_negate = 0; g_land_base = 0x700;
            g_pad_x_limit = 0xA00; g_land_fold = 0;
        } else {
            g_land_shift = 6; g_land_negate = 1; g_land_base = 0x600;
            g_pad_x_limit = 0xA00; g_land_fold = 1;
        }
        /* z outer, x inner, both 0..FF00h; the loops end on the carry */
        S(0xE) = 0;
        S(0xC) = 0;
        do {
            do {
                land_generate_height();
                /* (h + 29Fh) >> 3, low byte: heights round up to 8 when read back */
                g_hmap[CELL(S(0xC), S(0xE))] = (uint8_t)((uint16_t)(S(2) - 0xFD61) >> 3);
                S(0xC) = W16(S(0xC) + 0x100);
            } while (S(0xC) != 0);
            S(0xE) = W16(S(0xE) + 0x100);
        } while (S(0xE) != 0);
        g_level_built = g_level;
    }

    memset(g_omap, 0, sizeof g_omap);
    static const uint16_t scatter[9][2] = {
        { 0x120, 4 }, { 0x80, 1 }, { 0x100, 5 }, { 0x300, 6 }, { 0x180, 3 },
        { 0x100, 2 }, { 0x70, 7 }, { 0x60, 8 }, { 0x50, 9 },
    };
    for (int i = 0; i < 9; i++) {
        S(0) = (int16_t)scatter[i][0];
        S(2) = (int16_t)scatter[i][1];
        scatter_objects();
    }
    place_sea_object();

    /* fixed objects, written over whatever is there */
    g_omap[0x0107] = OBJ_PAD_MARK;
    g_omap[0x0307] = OBJ_PAD_MARK;
    for (uint16_t row = 0x0606; ; row = (uint16_t)(row + 0x2000)) {    /* z = 6, 26h, .. E6h */
        for (uint16_t c = 0; c < 0x100; c += 0x20)                       /* x = 6, 26h, .. E6h */
            g_omap[row + c] = OBJ_SPINNER;
        if (row >= 0xE000) break;
    }

    /* The scanner bitmap DS:1A58: 64x64, four planes of 8 bytes per row
     * (32 bytes a row), world origin at (32, 32), +z up.  One sample per
     * 4x4 cells; land is shaded by comparing with the previous sample (the
     * one to the west, or the last of the previous row). */
    S(0xE) = 0;
    S(0xC) = 0;
    do {
        do {
            uint16_t x = (uint16_t)S(0xC), z = (uint16_t)S(0xE), t;
            int16_t h = land_height_at(x, z, &t);
            S(2) = h;
            uint16_t px = (uint16_t)(x + 0x8000) >> 10;
            uint16_t py = (uint16_t)-(uint16_t)(z + 0x8000) >> 10;
            uint8_t mask = vd_gfx[0x660 + (px & 7)];       /* 80h >> (px & 7) */
            uint8_t *o = &g_scanner[py * 32 + (px >> 3)];
            uint8_t colour;
            int16_t k = (int16_t)(t - 9);
            if (t == 8) colour = 8;                                       /* sea */
            else if (t == 7 || (k >= 0 && k < 4))                         /* shore, land */
                colour = h >= g_minimap_prev_h ? 9 : 10;
            else colour = 6;                                              /* launch pad */
            for (int p = 0; p < 4; p++) {
                if (colour & (1 << p)) o[8 * p] |= mask;
                else o[8 * p] &= (uint8_t)~mask;
            }
            g_minimap_prev_h = S(2);
            S(0xC) = W16(S(0xC) + 0x400);
        } while (S(0xC) != 0);
        S(0xE) = W16(S(0xE) + 0x400);
    } while (S(0xE) != 0);

    g_scan_dots_end = 0x2258;                              /* no scanner dots */
}


/* ------------------------------------------------------- object queuer */

/* The inlined bucket insert of f_126B (0x1894.., 0x19A6.., 0x1A4F..,
 * 0x1AB2..) with its three ways of choosing the bucket from the view
 * depth Z. */
enum { INS_DROP, INS_CLAMP, INS_CLAMP_SAR };

static int enh_redirect;               /* port, enhanced mode: inserts go to its buckets */

static uint8_t *bucket_insert(int16_t z, uint16_t size, int how) {
    if (enh_redirect) return enh_reserve(enh_bucket_of(z), size);
    uint16_t off;
    if (how == INS_CLAMP_SAR) {                    /* 0x1906: sar, negative -> bucket 0 */
        off = (uint16_t)sar16(W16(z - 0x900), 6) & 0xFFFCu;
        if (off >= 0x28) off = (off & 0x8000) ? 0 : 0x24;
    } else {
        off = bucket_off(z);                       /* shr: never negative */
        if (off >= 0x28) {
            if (how == INS_DROP) return NULL;
            off = 0x24;                            /* too far: the farthest bucket */
        }
    }
    return bucket_reserve(off, size);
}

/* A model record with its rotation (handlers 1CE8h / 1D0Eh, 28 bytes):
 * the shared spin matrix DS:015C and the view position S(0..4). */
static void put_spin_model_record(uint8_t *p, uint16_t handler, uint16_t model) {
    if (!p) return;
    p = rec_put(p, handler);
    p = rec_put(p, model);
    for (int i = 0; i < 9; i++) p = rec_put(p, (uint16_t)g_mat_spin64[i]);
    p = rec_put(p, (uint16_t)S(0));
    p = rec_put(p, (uint16_t)S(2));
    rec_put(p, (uint16_t)S(4));
}

/* 0x17EC-0x1AF6, entered from pass 1 of f_126B for a vertex whose cell
 * holds an object.  in: S(0) X, S(2) Y, S(4) Z (view, of the cell corner),
 * S(6) object & 1Fh, S(0xA) row counter, S(0xC)/S(0xE) world x/z,
 * S(0x10) cell.  S(0..0xE) are saved and restored (0x18E3); S(0x1C) keeps
 * the last model, and f_3F78 changes S(0x10..0x18). */
static void queue_object(void) {
    int16_t saved[8];
    for (int i = 0; i < 8; i++) saved[i] = S(2 * i);
    int16_t X = saved[0], Y = saved[1], Z = saved[2];

    if (Y < -0xD00) {
        /* 0x1814: far above the camera: nothing */
    } else if (S(6) == OBJ_SPINNER) {                     /* 0x1999 */
        /* the spinning top (faces deferred), the mast, then the top's faces:
         * the top's shadow goes under the mast, its faces over it */
        S(2) = W16(Y - 0x150);
        S(0x1C) = (int16_t)MODEL_SPINNER_TOP;
        put_spin_model_record(bucket_insert(S(4), 0x1C, INS_CLAMP), H_ROTATED_DEFER, MODEL_SPINNER_TOP);
        S(0) = X; S(2) = Y; S(4) = Z;
        S(0x1C) = (int16_t)MODEL_SPINNER_MAST;
        uint8_t *p = bucket_insert(S(4), 10, INS_DROP);
        if (p) {
            p = rec_put(p, H_STATIC_MODEL);
            p = rec_put(p, MODEL_SPINNER_MAST);
            p = rec_put(p, (uint16_t)S(0));
            p = rec_put(p, (uint16_t)S(2));
            rec_put(p, (uint16_t)S(4));
        }
        S(0) = X; S(2) = Y; S(4) = Z;
        p = bucket_insert(S(4), 2, INS_CLAMP);
        if (p) rec_put(p, H_FLUSH_DEFERRED);
    } else if (S(6) == OBJ_SEA) {                         /* 0x1906 */
        put_spin_model_record(bucket_insert(S(4), 0x1C, INS_CLAMP_SAR), H_ROTATED_MODEL, MODEL_SEA_OBJECT);
    } else {                                              /* 0x182B: scattered objects */
        S(6) = (int16_t)(g_omap[(uint16_t)S(0x10)] & 0x3F);
        if (S(6) & 0x10) {
            /* destroyed: smoke from the ground, every 8th frame per row */
            S(2) = W16(S(2) - 0xB8 + g_cam[1]);
            S(0) = S(0xC);
            S(4) = S(0xE);
            if (((g_frame_count ^ (uint16_t)S(0xA)) & 7) == 0) spawn_ember();
            /* 0x186C reloads S(0..6) from the stack: S(6) becomes the
             * value saved on entry, object & 1Fh, so a destroyed object is
             * drawn with the model of its uninfected variant */
            S(0) = saved[0]; S(2) = saved[1]; S(4) = saved[2]; S(6) = saved[3];
        }
        S(0x1C) = (int16_t)g_model_tab[S(6)];
        uint8_t *p = bucket_insert(S(4), 10, INS_DROP);
        if (p) {
            p = rec_put(p, H_STATIC_MODEL);
            p = rec_put(p, (uint16_t)S(0x1C));
            p = rec_put(p, (uint16_t)S(0));
            p = rec_put(p, (uint16_t)S(2));
            rec_put(p, (uint16_t)S(4));
        }
    }

    for (int i = 0; i < 8; i++) S(2 * i) = saved[i];
}


/* -------------------------------------------------- depth-bucket records */

/* 0x38D3, 0x392A, 0x3993, .. 0x3D44 (one copy per colour): a particle dot,
 * record {sx, sy} (viewport).  Its width comes from the mask table S(0x16)
 * in segment 3898h (1, 2 or 3 pixels by bucket), its height is two rows in
 * the near buckets (DS:2B66 = 0) except for 0x38D3, the black particle
 * shadow, which is always one row. */
static const uint8_t *draw_dot_record(const uint8_t *rec, uint8_t colour, int may_be_tall) {
    uint16_t sx = rec_get(rec), sy = rec_get(rec + 2);
    if (sx >= 0x140 || sy >= 0xB7) return rec + 4;
    uint16_t mi = (uint16_t)((uint16_t)S(0x16) + (sx & 7));
    /* PORT: S(0x16) is always 660h/668h/670h here; the check only keeps a
     * corrupt value inside the table copy */
    uint8_t mask = mi < VD_GFX_SIZE ? vd_gfx[mi] : 0;
    uint16_t off = (uint16_t)(0x280 + (sx >> 3) + sy * 40u);
    R2->mask8(g_draw_page, off, mask, colour);
    if (may_be_tall && g_bucket_far == 0)
        R2->mask8(g_draw_page, (uint16_t)(off + 0x28), mask, colour);
    return rec + 4;
}

/* 0x17D0: `lodsw; call ax` - draw the record at rec, return the end of
 * it (NULL: an unknown handler). */
static const uint8_t *draw_record(const uint8_t *rec) {
    uint16_t handler = rec_get(rec);
    const uint8_t *r = rec + 2, *end;
    switch (handler) {
    case H_STATIC_MODEL:   end = draw_static_model_record(r); break;
    case H_ROTATED_MODEL:  end = draw_rotated_model_record(r); break;
    case H_ROTATED_DEFER:  end = draw_rotated_model_deferred_record(r); break;
    case H_LIGHTNING:      end = draw_lightning_record(r); break;
    case H_FLUSH_DEFERRED: end = flush_deferred_record(r); break;
    case H_SCORE_POPUP:    end = bucket_draw_score_popup(r); break;
    case 0x38D3: end = draw_dot_record(r, 0x0, 0); break;      /* particle shadow */
    case 0x392A: end = draw_dot_record(r, 0xF, 1); break;
    case 0x3993: end = draw_dot_record(r, 0x7, 1); break;
    case 0x39FC: end = draw_dot_record(r, 0xB, 1); break;
    case 0x3A65: end = draw_dot_record(r, 0x3, 1); break;
    case 0x3ACE: end = draw_dot_record(r, 0x5, 1); break;
    case 0x3B37: end = draw_dot_record(r, 0xC, 1); break;
    case 0x3BA0: end = draw_dot_record(r, 0x9, 1); break;
    case 0x3C09: end = draw_dot_record(r, 0x4, 1); break;
    case 0x3C72: end = draw_dot_record(r, 0xE, 1); break;
    case 0x3CDB: end = draw_dot_record(r, 0x6, 1); break;
    case 0x3D44: end = draw_dot_record(r, 0x1, 1); break;
    /* 0x1CC2 (a model record with two angles) is never stored by anything:
     * dead code, not decompiled. */
    default:
        return NULL;
    }
    return end;
}

/* the record at DS offset p; returns the offset after it */
static uint16_t draw_bucket_record(uint16_t p) {
    const uint8_t *rec = bucket_mem(p);
    const uint8_t *end = draw_record(rec);
    if (!end) {
        /* PORT: the original would call whatever address the word holds */
        sys_not_decompiled("depth-bucket record with an unknown handler");
        return (uint16_t)(p + 2);
    }
    return (uint16_t)(p + (uint16_t)(end - rec));
}

/* 0x179D-0x17D6: draw depth bucket b (records in insertion order) after
 * landscape strip b-1.  Sets the dot size for the particle records. */
static void draw_bucket(int16_t b) {
    if ((uint16_t)b >= 10) return;
    if (hw_enhanced) render_depth_fade((int16_t)(0x980 + b * 0x100));   /* port: the dots' distance fade */
    g_bucket_far = b > 4 ? 0xFF : 0;
    S(0x16) = (int16_t)g_bucket_dot_mask[b];
    uint16_t p = g_buckets_init[b].ptr, end = g_buckets[b].ptr;
    if (end <= p) return;
    do p = draw_bucket_record(p); while (end > p);
}


/* ----------------------------------------------------- landscape renderer */

/* The projected grid DS:2CA6 and its colours DS:2EB6: rows r = 10 (far)
 * .. -1 (near), columns j = 10 (right) .. 0 (left), stored far/right first. */
#define VTX(r, j) (22 * (10 - (r)) + 2 * (10 - (j)))   /* g_land_vtx index of sx (sy follows) */
#define COL(r, j) (11 * (10 - (r)) + (10 - (j)))       /* g_land_col index */

/* The vertex code of the five passes of f_126B (0x12F9-0x138A and its four
 * copies).  The pass state lives in the scratch block as in the original:
 * S(0) X and S(4) Z (view), S(0xC) x and S(0xE) z (world).  Ground height
 * and colour of the world point (infected cells: DS:2F3A by height), then
 * the projection of (X, ground - cam_y, Z) into V[r][j].  In pass 1 the
 * object of the cell is queued (before the projection); in passes 2/3 the
 * end vertices are projected at X = -/+480h (edge_x) instead of X. */
/* PORT (hw renderer): the view-space point of each grid vertex, next to
 * the original's projected grid DS:2CA6; the hw backend projects these
 * itself (poly_view). */
static V3 land_view[12 * 11];

/* PORT (enhanced mode, ground textures): the quad whose far right corner
 * is at world cell corner (cx, cz) (in cells): its corners in the order of
 * the quads (far right, far left, near left, near right) as cells, kept
 * small (the low two bits of the cell: the textures repeat every 1, 2 or
 * 4 cells), and a variant bit for the cell it covers. */
static void ground_quad(Ground *g, int cx, int cz) {
    float u = (float)(cx & 3), v = (float)(cz & 3);
    const float c[4][2] = { { u, v }, { u - 1, v }, { u - 1, v - 1 }, { u, v - 1 } };
    memcpy(g->uv, c, sizeof c);
    uint32_t h = (uint32_t)((cx - 1) & 255) * 73856093u ^ (uint32_t)((cz - 1) & 255) * 19349663u;
    g->variant = (uint8_t)((h >> 7) & 1);
}

/* PORT (enhanced mode, shading): the normal at grid vertex V[r][j] from
 * the heights of its neighbours, a cell apart in the world (the edge
 * vertices too, wherever they are drawn). */
static void land_normal(int r, int j, float *n) {
#define LY(r, j) ((float)land_view[11 * (10 - (r)) + (10 - (j))].y)
    int j0 = j > 0 ? j - 1 : j, j1 = j < 10 ? j + 1 : j;
    int r0 = r > -1 ? r - 1 : r, r1 = r < 10 ? r + 1 : r;
    float dx = g_enh_relief * (LY(r, j1) - LY(r, j0)) / (float)((j1 - j0) * 0x100);
    float dz = g_enh_relief * (LY(r1, j) - LY(r0, j)) / (float)((r1 - r0) * 0x100);
#undef LY
    float inv = m_inv_sqrt(dx * dx + 1.0f + dz * dz);
    n[0] = dx * inv;
    n[1] = -inv;
    n[2] = dz * inv;
}

static void grid_vertex(int r, int j, int16_t cam_y, int pass1, int16_t edge_x) {
    int16_t X = S(0), Z = S(4);
    uint16_t wx = (uint16_t)S(0xC), wz = (uint16_t)S(0xE), type;
    uint8_t *col = &g_land_col[COL(r, j)];

    int16_t h = land_height_at(wx, wz, &type);
    S(2) = h;
    S(6) = (int16_t)type;
    *col = (uint8_t)type;
    uint16_t cell = CELL(wx, wz);
    if (pass1) S(0x10) = (int16_t)cell;
    uint8_t obj = g_omap[cell];
    S(6) = obj;
    if (obj & 0x20) *col = g_infect_colour[((uint16_t)h >> 3) & 7];
    S(2) = W16(h - cam_y);
    if (pass1) {
        S(6) = obj & 0x1F;
        if (S(6)) queue_object();
    } else if (edge_x) {
        S(0) = edge_x;
    }
    V3 *w = &land_view[VTX(r, j) / 2];
    w->x = S(0); w->y = S(2); w->z = Z;
    int16_t sx = proj(S(0), Z, 0xA0), sy = proj(S(2), Z, 0x46);
    S(0) = sx;
    S(2) = sy;
    g_land_vtx[VTX(r, j)] = sx;
    g_land_vtx[VTX(r, j) + 1] = sy;
    S(4) = Z;                                       /* popped */
    S(0) = X;
}

static void s_add(int off, int16_t v) { S(off) = W16(S(off) + v); }

/* 0x126B: project the landscape grid around the camera (queuing the
 * objects of its cells into the depth buckets), draw the scanner and
 * gauges (f_52B1), then draw the landscape quads far to near, each strip
 * followed by the depth bucket of the objects standing on it.  The sky is
 * the black left by clear_view() (f_0BC8). */
void render_landscape(void) {
    interp_capture();                  /* port: the frame's display list, for in-between pictures */
    hw_picture_time = (float)fmod(sys_seconds(), 1000.0);
    /* port: in the large enhanced mode the game's own frame is not drawn -
     * the enhanced picture (interp.c) replaces it before it is shown */
    int mute = hw_enhanced && g_enh_playfield && render_is_hw() && !g_interp_active;
    if (mute) render_mute(1);
    /* 0x126B-0x1278: sequencer map mask = all planes, graphics mode = write
     * mode 2 / read mode 1, for the span fills: the backend's business. */
    S(0) = g_cam[0];
    S(2) = g_cam[1];
    S(4) = g_cam[2];
    /* the grid cell corner left of / behind the view window */
    uint16_t gx0 = (uint16_t)(S(0) - 0x380) & 0xFF00u;
    uint16_t gz0 = (uint16_t)(S(4) - 0x400) & 0xFF00u;
    S(0) = W16(gx0 - (uint16_t)S(0));                    /* -47Fh .. -380h */
    S(4) = W16(gz0 - (uint16_t)S(4) + 0xE00);            /* 901h .. A00h */
    S(0xC) = (int16_t)gx0;
    S(0xE) = (int16_t)gz0;
    g_land_relx0 = S(0);
    g_land_relz0 = S(4);
    g_land_gx0 = gx0;
    g_land_gz0 = gz0;
    S(0xA) = 10;
    int16_t cam_y = S(2), relx0 = S(0);

    /* pass 1 (0x12F3): rows r = 0..9, columns j = 1..9, with the objects */
    do {
        S(8) = 9;
        do {
            grid_vertex(10 - S(0xA), 10 - S(8), cam_y, 1, 0);
            s_add(0, 0x100);
            s_add(0xC, 0x100);
            S(8) = W16(S(8) - 1);
        } while (S(8) != 0);
        S(0) = relx0;
        S(0xC) = (int16_t)gx0;
        s_add(4, 0x100);
        s_add(0xE, 0x100);
        S(0xA) = W16(S(0xA) - 1);
    } while (S(0xA) != 0);

    /* passes 2 and 3 (0x13CC, 0x14B1): the near row r = -1 at Z = 900h and
     * the far row r = 10 at Z = 1300h, columns j = 0..10 */
    for (int pass = 2; pass <= 3; pass++) {
        int r = pass == 2 ? -1 : 10;
        S(0) = (int16_t)(g_land_relx0 - 0x100);
        S(4) = pass == 2 ? 0x900 : 0x1300;
        S(0xC) = W16(g_land_gx0 - 0x100);
        S(0xE) = W16(pass == 2 ? g_land_gz0 - 0x100 : g_land_gz0 + 0xA00);
        S(8) = 11;
        do {
            int16_t edge = S(8) == 11 ? -0x480 : S(8) == 1 ? 0x480 : 0;
            grid_vertex(r, 11 - S(8), cam_y, 0, edge);
            s_add(0, 0x100);
            s_add(0xC, 0x100);
            S(8) = W16(S(8) - 1);
        } while (S(8) != 0);
    }

    /* passes 4 and 5 (0x1596, 0x165F): the left column j = 0 at X = -480h
     * and the right column j = 10 at X = 480h, rows r = 0..9 */
    for (int pass = 4; pass <= 5; pass++) {
        int j = pass == 4 ? 0 : 10;
        S(0) = pass == 4 ? -0x480 : 0x480;
        S(4) = g_land_relz0;
        S(0xC) = W16(pass == 4 ? g_land_gx0 - 0x100 : g_land_gx0 + 0x900);
        S(0xE) = (int16_t)g_land_gz0;
        S(8) = 10;
        do {
            grid_vertex(10 - S(8), j, cam_y, 0, 0);
            s_add(4, 0x100);
            s_add(0xE, 0x100);
            S(8) = W16(S(8) - 1);
        } while (S(8) != 0);
    }

    hud_draw_scanner();                                         /* f_52B1 */

    /* 0x172F: strips k = 10 (far) .. 0, each right to left; the quad
     * V[k][j] V[k][j-1] V[k-1][j-1] V[k-1][j] takes the colour of its
     * far right corner.  The strip number is kept in S(0) and the column
     * counter in S(2) around the fills. */
    for (int16_t k = 10; k >= 0; k--) {
        for (int16_t j = 10; j >= 1; j--) {
            const int16_t *v = &g_land_vtx[VTX(k, j)];
            S(0) = v[0];  S(2) = v[1];                  /* V[k][j] */
            S(4) = v[2];  S(6) = v[3];                  /* V[k][j-1] */
            S(0xC) = v[22]; S(0xE) = v[23];             /* V[k-1][j] */
            S(8) = v[24]; S(0xA) = v[25];               /* V[k-1][j-1] */
            int vi = VTX(k, j) / 2;                     /* port: the view points, for the hw backend */
            V3 w[4] = { land_view[vi], land_view[vi + 1], land_view[vi + 12], land_view[vi + 11] };
            poly_view(w, 4);
            if (hw_enhanced) {                          /* port: smooth terrain shading, ground texture */
                float n[4][3];
                land_normal(k, j, n[0]);
                land_normal(k, j - 1, n[1]);
                land_normal(k - 1, j - 1, n[2]);
                land_normal(k - 1, j, n[3]);
                poly_normals((const float (*)[3])n, 4);
                Ground g;
                ground_quad(&g, (g_land_gx0 >> 8) + j - 1, (g_land_gz0 >> 8) + k);
                poly_ground(&g);
            }
            fill_quad_s(g_land_col[COL(k, j)]);
        }
        S(2) = -1;
        S(0) = k;
        draw_bucket((int16_t)(k + 1));      /* buckets 9..1; bucket 0 is never drawn */
        S(0) = (int16_t)(k - 1);
    }
    render_depth_fade(0);
    if (mute) render_mute(0);
    render_overlay_begin(g_draw_page);  /* port: what is drawn over the 3D until the flip */
}


/* ------------------------------------------- enhanced mode (port only) */

/* --enhanced (render.h): a landscape larger than the original's window,
 * drawn in place of it in the pictures the port shows (interp.c), never in
 * the game's own frame: the game's state is saved before and restored
 * after, as for the in-between pictures.
 *
 * It is the original's renderer (0x126B) with a larger grid: interior
 * rows and columns on the cell corners around the camera, the edge rows
 * and columns held at fixed view positions (near Z = ENH_Z_NEAR, far
 * Z = g_enh_z_far, X = -/+g_enh_x_half; the original's 900h, 1300h, 480h), the
 * height, colour and infection colour of each corner as grid_vertex, the
 * map's objects of the interior corners queued by queue_object (0x17EC),
 * the quads drawn strip by strip, far to near and right to left in the
 * colour of their far right corner, each strip followed by the depth
 * bucket of the objects just beyond it.  The buckets are the port's: one
 * per strip (the original's ten cover its window only), filled from the
 * frame's records (interp.c, with what the logic would have queued had
 * its windows been as large) and by queue_object.  Corners also get a
 * normal from the height map, for the shading (render_hw.c). */

int g_enh_z_far = 0x1800, g_enh_x_half = 0xF80;    /* enh_set_depth(24) */
int g_enh_playfield = 1;
float g_enh_relief = 4.0f;
float g_enh_crease = 180.0f;

/* N cells deep from the eye; the half-width covers the screen there and
 * is a whole number of cells and a half, as the original's 480h. */
void enh_set_depth(int cells) {
    if (cells < 16) cells = 16;
    if (cells > ENH_Z_FAR_MAX / 0x100) cells = ENH_Z_FAR_MAX / 0x100;
    g_enh_z_far = cells * 0x100;
    int half = (g_enh_z_far * 160 / 256 + 0xFF) / 0x100;    /* cells to fill the screen */
    g_enh_x_half = half * 0x100 + 0x80;
}

#define EROWS_MAX ((ENH_Z_FAR_MAX - ENH_Z_NEAR) / 0x100)
#define ECOLS_MAX (2 * ((ENH_Z_FAR_MAX * 160 / 256 + 0xFF) / 0x100) + 1)
#define EROWS ((g_enh_z_far - ENH_Z_NEAR) / 0x100)          /* interior rows (original: 10) */
#define ECOLS (2 * g_enh_x_half / 0x100)                     /* interior columns (original: 9) */
#define EB_MIN ((ENH_Z_NEAR - 0x900) / 0x100 + 1)         /* the bucket after the nearest strip */
#define EB_MAX (EB_MIN + EROWS)
#define EB_N (EB_MAX - EB_MIN + 1)
#define EB_N_MAX (EROWS_MAX + 1)
#define EB_CAP 8192

static struct { uint16_t n; uint8_t b[EB_CAP]; } ebucket[EB_N_MAX];

void enh_store_clear(void) {
    for (int i = 0; i < EB_N_MAX; i++) ebucket[i].n = 0;
}

/* The bucket of view depth z, numbered as the original's (0 = 900h..9FFh)
 * but unbounded. */
int enh_bucket_of(int16_t z) {
    int32_t d = (int32_t)z - 0x900;
    return (int)(d >= 0 ? d / 0x100 : -((-d + 0xFF) / 0x100));
}

/* Each record is kept after two bytes naming the scene record it was
 * queued from (enh_queue_rec, interp.c; -1: the landscape's own), for the
 * recording of the picture (render_geo_instance). */
int enh_queue_rec = -1;

uint8_t *enh_reserve(int b, uint16_t size) {
    if (b < EB_MIN || b > EB_MAX) return NULL;
    if (ebucket[b - EB_MIN].n + size + 2 > EB_CAP) return NULL;
    uint8_t *p = ebucket[b - EB_MIN].b + ebucket[b - EB_MIN].n;
    p[0] = (uint8_t)enh_queue_rec;
    p[1] = (uint8_t)(enh_queue_rec >> 8);
    ebucket[b - EB_MIN].n = (uint16_t)(ebucket[b - EB_MIN].n + size + 2);
    return p + 2;
}

static void draw_enh_bucket(int b) {
    if (b < EB_MIN || b > EB_MAX) return;
    int ob = b < 0 ? 0 : b > 9 ? 9 : b;                /* the dot size of the nearest original bucket */
    g_bucket_far = ob > 4 ? 0xFF : 0;
    S(0x16) = (int16_t)g_bucket_dot_mask[ob];
    render_depth_fade((int16_t)(0x980 + b * 0x100));   /* the dots: as far as the bucket */
    const uint8_t *p = ebucket[b - EB_MIN].b, *end = p + ebucket[b - EB_MIN].n;
    while (p + 2 < end) {
        render_geo_instance((int16_t)(p[0] | p[1] << 8));
        const uint8_t *q = draw_record(p + 2);
        if (!q) break;
        p = q;
    }
    render_geo_instance(-1);
}

/* What the view cannot show is not built (port): the grid is a rectangle,
 * the view a wedge, so most of its near rows lie off the screen's sides.
 * A polygon (or an object's ground point, with a margin for its size) is
 * dropped when all its points lie beyond one side of the view - the
 * screen's sides (|X| = 0.625 Z), its bottom (Y = 0.445 Z) or the 3D
 * view's top (Y = -0.273 Z) - by more than `m`: the in-between pictures
 * may show it when the camera moves (a game frame's motion is well under
 * the margins). */
static int beyond_view(const V3 *w, int n, float m) {
    int l = 0, r = 0, b = 0, t = 0;
    for (int i = 0; i < n; i++) {
        float x = w[i].x, y = w[i].y, z = w[i].z;
        l += x < -0.625f * z - m;
        r += x > 0.625f * z + m;
        b += y > 0.445f * z + m;
        t += y < -0.273f * z - m;
    }
    return l == n || r == n || b == n || t == n;
}

static V3 egrid[EROWS_MAX + 2][ECOLS_MAX + 2];       /* [0]: near edge row; [.][0]: left edge column */
static uint8_t ecolour[EROWS_MAX + 2][ECOLS_MAX + 2];
static float enormal[EROWS_MAX + 2][ECOLS_MAX + 2][3];

void render_landscape_enhanced(void) {
    int16_t cam_x = g_cam[0], cam_y = g_cam[1], cam_z = g_cam[2];
    hw_picture_time = (float)fmod(sys_seconds(), 1000.0);
    uint16_t gx0 = (uint16_t)(cam_x - g_enh_x_half + 0x100) & 0xFF00u;          /* original: cam_x - 380h */
    uint16_t gz0 = (uint16_t)(cam_z - 0xE00 + ENH_Z_NEAR + 0x100) & 0xFF00u;  /* original: cam_z - 400h */
    int16_t relx0 = W16(gx0 - (uint16_t)cam_x), relz0 = W16(gz0 - (uint16_t)cam_z + 0xE00);

    for (int ri = 0; ri < EROWS + 2; ri++) {
        uint16_t wz = (uint16_t)(gz0 + (ri - 1) * 0x100);
        /* the near edge row: as close to the eye as the hw backend's near
         * plane allows, so that the ground reaches the bottom of the view */
        int16_t Z = ri == 0 ? 0x20 : ri == EROWS + 1 ? g_enh_z_far : W16(relz0 + (ri - 1) * 0x100);
        for (int ci = 0; ci < ECOLS + 2; ci++) {
            uint16_t wx = (uint16_t)(gx0 + (ci - 1) * 0x100), type;
            int16_t X = ci == 0 ? -g_enh_x_half : ci == ECOLS + 1 ? g_enh_x_half : W16(relx0 + (ci - 1) * 0x100);
            int16_t h = land_height_at(wx, wz, &type);
            uint16_t cell = CELL(wx, wz);
            uint8_t obj = g_omap[cell], col = (uint8_t)type;
            if (obj & 0x20) col = g_infect_colour[((uint16_t)h >> 3) & 7];
            egrid[ri][ci].x = X;
            egrid[ri][ci].y = W16(h - cam_y);
            egrid[ri][ci].z = Z;
            ecolour[ri][ci] = col;
        }
    }
    /* normals: the height map's slope over the cells (the edge corners are
     * sampled a cell from their neighbours, wherever they are drawn) */
    for (int ri = 0; ri < EROWS + 2; ri++)
        for (int ci = 0; ci < ECOLS + 2; ci++) {
            int c0 = ci > 0 ? ci - 1 : ci, c1 = ci < ECOLS + 1 ? ci + 1 : ci;
            int r0 = ri > 0 ? ri - 1 : ri, r1 = ri < EROWS + 1 ? ri + 1 : ri;
            float dx = g_enh_relief * (float)(egrid[ri][c1].y - egrid[ri][c0].y) / (float)((c1 - c0) * 0x100);
            float dz = g_enh_relief * (float)(egrid[r1][ci].y - egrid[r0][ci].y) / (float)((r1 - r0) * 0x100);
            float inv = m_inv_sqrt(dx * dx + 1.0f + dz * dz);
            enormal[ri][ci][0] = dx * inv;
            enormal[ri][ci][1] = -inv;
            enormal[ri][ci][2] = dz * inv;
        }

    /* the map's objects, as pass 1 (rows near to far, columns left to right) */
    enh_redirect = 1;
    for (int ri = 1; ri <= EROWS; ri++)
        for (int ci = 1; ci <= ECOLS; ci++) {
            uint16_t wx = (uint16_t)(gx0 + (ci - 1) * 0x100), wz = (uint16_t)(gz0 + (ri - 1) * 0x100);
            uint16_t cell = CELL(wx, wz);
            if (!(g_omap[cell] & 0x1F)) continue;
            if (beyond_view(&egrid[ri][ci], 1, 0x500)) continue;   /* port: out of sight */
            S(0) = egrid[ri][ci].x;
            S(2) = egrid[ri][ci].y;
            S(4) = egrid[ri][ci].z;
            S(6) = g_omap[cell] & 0x1F;
            S(0xA) = (int16_t)(EROWS - (ri - 1));
            S(0xC) = (int16_t)wx;
            S(0xE) = (int16_t)wz;
            S(0x10) = (int16_t)cell;
            queue_object();
        }
    enh_redirect = 0;

    hud_draw_scanner();                                 /* f_52B1, as 0x172C */

    for (int k = EROWS; k >= 0; k--) {                  /* strip k: rows k+1 (far) and k */
        for (int ci = ECOLS + 1; ci >= 1; ci--) {
            V3 w[4] = { egrid[k + 1][ci], egrid[k + 1][ci - 1], egrid[k][ci - 1], egrid[k][ci] };
            if (beyond_view(w, 4, 0x180)) continue;     /* port: out of sight */
            float n[4][3];
            memcpy(n[0], enormal[k + 1][ci], sizeof n[0]);
            memcpy(n[1], enormal[k + 1][ci - 1], sizeof n[0]);
            memcpy(n[2], enormal[k][ci - 1], sizeof n[0]);
            memcpy(n[3], enormal[k][ci], sizeof n[0]);
            Ground g;
            ground_quad(&g, (gx0 >> 8) + ci - 1, (gz0 >> 8) + k);
            if (R2->poly3) R2->poly3(g_draw_page, w, (const float (*)[3])n, &g, 4, ecolour[k + 1][ci], 1);
        }
        draw_enh_bucket(EB_MIN + k);
    }
    render_depth_fade(0);
}
