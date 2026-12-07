/*
 * sh4math.h - the SH-4's fast float paths (Dreamcast), with plain C
 * elsewhere.
 *
 *   m_inv_sqrt(x)   1 / sqrt(x): fsrra, one instruction (approximate)
 *   m_rcp(x)        1 / x for x > 0: fsrra(x * x) - no fdiv, which takes
 *                   ~12 cycles and holds up the FPU
 *   m_dot(...)      x1 x2 + y1 y2 + z1 z2: fipr
 *   m_xform_load / m_xform: a 3x4 transform (rotation rows r, translation
 *                   t) loaded into XMTRX once, then one ftrv a point
 */
#ifndef SH4MATH_H
#define SH4MATH_H
#include <math.h>

#if defined(__SH4__) || defined(__SH4_SINGLE__) || defined(__SH4_SINGLE_ONLY__)
#include <dc/matrix.h>

__attribute__((always_inline)) static inline float m_inv_sqrt(float x) {
    __asm__("fsrra %0" : "+f"(x));
    return x;
}

__attribute__((always_inline)) static inline float m_rcp(float x) { return m_inv_sqrt(x * x); }

__attribute__((always_inline)) static inline float m_dot(float x1, float y1, float z1, float x2, float y2, float z2) {
    register float rx1 __asm__("fr8") = x1;
    register float ry1 __asm__("fr9") = y1;
    register float rz1 __asm__("fr10") = z1;
    register float rw1 __asm__("fr11") = 0.0f;
    register float rx2 __asm__("fr12") = x2;
    register float ry2 __asm__("fr13") = y2;
    register float rz2 __asm__("fr14") = z2;
    register float rw2 __asm__("fr15") = 0.0f;
    __asm__("fipr fv8, fv12" : "+f"(rw2) : "f"(rx1), "f"(ry1), "f"(rz1), "f"(rw1), "f"(rx2), "f"(ry2), "f"(rz2));
    return rw2;
}

/* KOS's matrix_t is column-major: m[col][row] (mat_trans: out = M v). */
static inline void m_xform_load(const float r[9], const float t[3]) {
    static matrix_t m __attribute__((aligned(32)));
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) m[col][row] = r[3 * row + col];
        m[3][row] = t[row];
    }
    m[0][3] = m[1][3] = m[2][3] = 0.0f;
    m[3][3] = 1.0f;
    mat_load(&m);
}

#define m_xform(x, y, z, ox, oy, oz) mat_trans_single3_nodiv_nomod(x, y, z, ox, oy, oz)

#else

static inline float m_inv_sqrt(float x) { return 1.0f / sqrtf(x); }
static inline float m_rcp(float x) { return 1.0f / x; }
static inline float m_dot(float x1, float y1, float z1, float x2, float y2, float z2) {
    return x1 * x2 + y1 * y2 + z1 * z2;
}

static float m_xr[9], m_xt[3];
static inline void m_xform_load(const float r[9], const float t[3]) {
    for (int i = 0; i < 9; i++) m_xr[i] = r[i];
    for (int i = 0; i < 3; i++) m_xt[i] = t[i];
}
#define m_xform(x, y, z, ox, oy, oz) do { \
        float _x = (x), _y = (y), _z = (z); \
        (ox) = m_xr[0] * _x + m_xr[1] * _y + m_xr[2] * _z + m_xt[0]; \
        (oy) = m_xr[3] * _x + m_xr[4] * _y + m_xr[5] * _z + m_xt[1]; \
        (oz) = m_xr[6] * _x + m_xr[7] * _y + m_xr[8] * _z + m_xt[2]; \
    } while (0)

#endif
#endif
