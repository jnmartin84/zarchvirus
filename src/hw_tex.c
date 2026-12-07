/*
 * hw_tex.c - the enhanced mode's ground textures (port addition): made
 * here from a fixed seed, no image files.
 *
 * Each kind of ground gets a seamless 128x128 grey texture with its
 * mipmaps.  A texture is detail only - grain, crop rows, furrows, ripples,
 * panel seams - multiplied with the cell's own palette colour (and its
 * shading), so the ground keeps the original's colours; its mean darkening
 * is made up for by the brightness (hw_tex_gain), so that from afar a
 * cell looks its plain colour.  The material is chosen by the cell's
 * colour in the game's palette (DS:2BB6): sea 8, shore 7, land 9..12
 * (dark green, light green, yellow, brown), the pad's greys and white,
 * the infection's reds.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "virus.h"
#include "render.h"
#include "render_hw.h"

float g_enh_texture = 0.45f;

#define TS 128                          /* texels a side */

static uint8_t *level[HW_MATERIALS][8];
static float gain[HW_MATERIALS];
static float made_for = -1;             /* the strength the textures were made for */
static uint32_t serial;

/* cells one texture repeat covers, and whether a cell may turn it (rows) */
static const float period[HW_MATERIALS] = { 2, 2, 2, 1, 1, 2, 1, 2 };
static const uint8_t turns[HW_MATERIALS] = { 0, 0, 0, 1, 1, 0, 0, 0 };

int hw_material_of(uint8_t colour) {
    switch (colour & 15) {
    case 8: return MAT_WATER;
    case 7: return MAT_SAND;
    case 9: case 2: return MAT_GRASS_DARK;
    case 10: return MAT_GRASS;
    case 11: return MAT_FIELD;
    case 12: return MAT_SOIL;
    case 4: case 6: case 14: case 15: return MAT_CONCRETE;
    case 0: return -1;
    default: return MAT_BLOTCH;
    }
}

float hw_material_period(int m) { return period[m]; }
int hw_material_turns(int m) { return turns[m]; }

/* ---------------------------------------------------------- noise */

static uint32_t hash3(uint32_t x, uint32_t y, uint32_t s) {
    uint32_t h = x * 374761393u + y * 668265263u + s * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

static float rnd(uint32_t x, uint32_t y, uint32_t s) { return (float)(hash3(x, y, s) & 0xFFFF) / 65535.0f; }

static float smooth(float t) { return t * t * (3 - 2 * t); }

/* value noise with `cells` lattice cells across the texture (tiles) */
static float vnoise(float x, float y, int cells, uint32_t seed) {
    float fx = x * (float)cells / TS, fy = y * (float)cells / TS;
    int ix = (int)floorf(fx), iy = (int)floorf(fy);
    float tx = smooth(fx - (float)ix), ty = smooth(fy - (float)iy);
    uint32_t x0 = (uint32_t)(ix % cells + cells) % (uint32_t)cells, y0 = (uint32_t)(iy % cells + cells) % (uint32_t)cells;
    uint32_t x1 = (x0 + 1) % (uint32_t)cells, y1 = (y0 + 1) % (uint32_t)cells;
    float a = rnd(x0, y0, seed), b = rnd(x1, y0, seed), c = rnd(x0, y1, seed), d = rnd(x1, y1, seed);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
}

static float fbm(float x, float y, int c0, int octaves, uint32_t seed) {
    float sum = 0, amp = 1, norm = 0;
    for (int o = 0, c = c0; o < octaves && c <= TS; o++, c *= 2) {
        sum += amp * vnoise(x, y, c, seed + (uint32_t)o * 101u);
        norm += amp;
        amp *= 0.55f;
    }
    return sum / norm;
}

/* one random value per texel, softened with its neighbours */
static float speckle(int x, int y, uint32_t seed) {
    float s = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            s += rnd((uint32_t)((x + dx + TS) % TS), (uint32_t)((y + dy + TS) % TS), seed) * (dx || dy ? 0.0625f : 0.5f);
    return s;
}

static const float PI2 = 6.28318531f;

/* the darkening at texel (x, y), before normalising */
static float detail(int m, int x, int y) {
    float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
    switch (m) {
    case MAT_GRASS:
        return 0.55f * fbm(fx, fy, 8, 4, 11) + 0.45f * speckle(x, y, 12);
    case MAT_GRASS_DARK:
        return 0.65f * fbm(fx, fy, 4, 4, 21) + 0.35f * speckle(x, y, 22);
    case MAT_FIELD: {                   /* crop rows, 8 a cell */
        float w = 0.8f * (fbm(fx, fy, 4, 2, 31) - 0.5f);
        float r = 0.5f + 0.5f * cosf(PI2 * (8.0f * fy / TS + w * 0.15f));
        return 0.55f * r * r + 0.25f * fbm(fx, fy, 8, 3, 32) + 0.2f * speckle(x, y, 33);
    }
    case MAT_SOIL: {                    /* furrows, 6 a cell */
        float w = fbm(fx, fy, 4, 2, 41) - 0.5f;
        float r = 0.5f + 0.5f * cosf(PI2 * (6.0f * fy / TS + w * 0.2f));
        return 0.6f * r * r * r + 0.25f * fbm(fx, fy, 8, 3, 42) + 0.15f * speckle(x, y, 43);
    }
    case MAT_SAND: {                    /* grain and wind ripples */
        float w = fbm(fx, fy, 4, 2, 51) - 0.5f;
        float r = 0.5f + 0.5f * sinf(PI2 * (5.0f * (fx + fy) / TS + w * 0.6f));
        return 0.3f * fbm(fx, fy, 16, 2, 52) + 0.4f * speckle(x, y, 53) + 0.3f * r * r;
    }
    case MAT_WATER: {                   /* ripples in two directions */
        float w = fbm(fx, fy, 4, 2, 61) - 0.5f;
        float a = 0.5f + 0.5f * sinf(PI2 * (3.0f * fx / TS + 1.0f * fy / TS + w * 0.5f));
        float b = 0.5f + 0.5f * sinf(PI2 * (-1.0f * fx / TS + 4.0f * fy / TS - w * 0.5f));
        return 0.35f * a * a + 0.35f * b * b + 0.3f * fbm(fx, fy, 8, 3, 62);
    }
    case MAT_CONCRETE: {                /* a slab a cell: seams at its edges, stains */
        int e = x < y ? x : y, e2 = (TS - 1 - x) < (TS - 1 - y) ? TS - 1 - x : TS - 1 - y;
        if (e2 < e) e = e2;
        float seam = e < 2 ? 1.0f : e < 3 ? 0.5f : 0.0f;
        /* faint stains: little mean darkening, which white cannot make up
         * for (it would close the gap between the white and grey slabs) */
        float base = 0.3f * fbm(fx, fy, 4, 3, 71) + 0.15f * speckle(x, y, 72);
        return seam > base ? seam : base;
    }
    default: {                          /* MAT_BLOTCH: organic blotches */
        float b = fbm(fx, fy, 4, 4, 81);
        b = smooth(b < 0.35f ? 0 : b > 0.75f ? 1 : (b - 0.35f) / 0.4f);
        return 0.7f * b + 0.3f * speckle(x, y, 82);
    }
    }
}

static void make(float strength) {
    static float d[TS * TS];
    for (int m = 0; m < HW_MATERIALS; m++) {
        float lo = 1e9f, hi = -1e9f;
        for (int y = 0; y < TS; y++)
            for (int x = 0; x < TS; x++) {
                float v = detail(m, x, y);
                d[y * TS + x] = v;
                if (v < lo) lo = v;
                if (v > hi) hi = v;
            }
        if (!level[m][0])
            for (int l = 0, s = TS; s >= 1; l++, s /= 2) level[m][l] = malloc((size_t)s * s);
        double sum = 0;
        for (int i = 0; i < TS * TS; i++) {
            float n = hi > lo ? (d[i] - lo) / (hi - lo) : 0;
            float t = 1.0f - strength * n;
            level[m][0][i] = (uint8_t)(t * 255.0f + 0.5f);
            sum += t;
        }
        gain[m] = (float)(TS * TS / sum);
        for (int l = 1, s = TS / 2; s >= 1; l++, s /= 2) {       /* mipmaps: 2x2 means */
            const uint8_t *src = level[m][l - 1];
            for (int y = 0; y < s; y++)
                for (int x = 0; x < s; x++) {
                    int w = s * 2;
                    level[m][l][y * s + x] = (uint8_t)((src[(2 * y) * w + 2 * x] + src[(2 * y) * w + 2 * x + 1] +
                                                        src[(2 * y + 1) * w + 2 * x] + src[(2 * y + 1) * w + 2 * x + 1] + 2) / 4);
                }
        }
    }
    made_for = strength;
    serial++;
}

static void ensure(void) {
    if (made_for != g_enh_texture) make(g_enh_texture);
}

const uint8_t *hw_tex_level(int m, int l, int *size, uint32_t *ser) {
    ensure();
    if (m < 0 || m >= HW_MATERIALS || l < 0 || (TS >> l) < 1) return NULL;
    *size = TS >> l;
    if (ser) *ser = serial;
    return level[m][l];
}

float hw_tex_gain(int m) {
    ensure();
    return m >= 0 && m < HW_MATERIALS ? gain[m] : 1.0f;
}

int hw_tex_levels(void) {
    int n = 0;
    for (int s = TS; s >= 1; s /= 2) n++;
    return n;
}
