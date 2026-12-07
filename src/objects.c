/*
 * objects.c - the per-frame object update loop f_78BE and its shared
 * tails (0x78BE-0x7A51).
 *
 * The object list (DS:2662, 18-byte records, g_objects / g_object_count /
 * g_objects_end) is kept packed: a deleted record is replaced by the last
 * one, which is then processed in the same pass.  Every record is
 * presented to its handler (enemies.c) through the scratch block, and the
 * handler ends in one of the tails here:
 *   0x792F  queue a 3D draw record (with the ship collision test), next
 *   0x79F4  next record
 *   0x7A05  award S(0x10) points, then 0x7A1B
 *   0x7A1B  explosion at S(0..4), delete the record
 * Projection and rasterisation of the queued models happen later in the
 * renderer (draw routine 0x1CE8 of the depth buckets); this range only
 * supplies the view-relative position, the model and a 3x3 orientation.
 */
#include "virus.h"
#include "render.h"


uint16_t object_run_handler(Object *o);   /* enemies.c: `lodsw; jmp ax`, returns the tail */

enum {
    TAIL_DRAW   = 0x792F,
    TAIL_NEXT   = 0x79F4,
    TAIL_KILL   = 0x7A05,
    TAIL_REMOVE = 0x7A1B,
};

#define DS_OBJECTS 0x2662u
#define OBJ_SIZE   0x12u

#define W(v) ((int16_t)(uint16_t)(v))

/* The 9-word matrix at a DS address (S(0x18)): the shared matrices. */
static const int16_t *matrix_at(uint16_t ds) {
    switch (ds) {
    case 0x0126: return g_mat_spin16;
    case 0x0138: return g_mat_wobble;
    case 0x014A: return g_mat_identity;
    case 0x015C: return g_mat_spin64;
    case 0x016E: return g_ship_matrix;
    }
    sys_not_decompiled("object matrix");
    return g_mat_identity;
}

/* 0x792F: if the object (S(0..4), world) lies in the view window
 * (x - view_x in [-580h, 580h), z - view_z in [-600h, 600h)), make S(0..4)
 * view-relative (z + 0E00h: the eye is 0E00h behind the view point), test
 * the collision box (+-0C0h on each axis) with the ship's view-relative
 * position of the previous frame (DS:010E..0112), which destroys both
 * craft, and queue the 1Ch-byte draw record {0x1CE8, model S(0x1A), the
 * nine matrix words at DS:S(0x18), x, y, z} in its depth bucket. */
/* PORT (enhanced mode, render.h): the record this would queue were its
 * window the enhanced landscape's, when the original's leaves the object
 * out (no collision test: that is the game's).  Changes nothing. */
static void queue_extra(void) {
    int16_t X = W(S(0) - g_view_org[0] - 0x580), Y = W(S(2) - g_view_org[1]), Z = W(S(4) - g_view_org[2] + 0x800);
    if ((uint16_t)(X + 0x580) < 0xB00 && (uint16_t)(Z - 0x800) < 0xC00) return;   /* the original's */
    if (X < -g_enh_x_half || X > g_enh_x_half || Z < ENH_Z_NEAR || Z > g_enh_z_far) return;
    uint8_t rec[0x1C], *p = rec;
    const int16_t *m = matrix_at((uint16_t)S(0x18));
    p = rec_put(p, 0x1CE8);
    p = rec_put(p, (uint16_t)S(0x1A));
    for (int i = 0; i < 9; i++) p = rec_put(p, (uint16_t)m[i]);
    p = rec_put(p, (uint16_t)X);
    p = rec_put(p, (uint16_t)Y);
    rec_put(p, (uint16_t)Z);
    interp_extra(rec, 0x1C, Z, NULL);
}

static void queue_for_drawing(Object *o) {
    if (interp_extras_wanted()) queue_extra();
    uint16_t ax = (uint16_t)(S(0) - g_view_org[0]);
    if (ax >= 0xB00) return;
    S(0) = W(ax - 0x580);
    ax = (uint16_t)(S(4) - g_view_org[2]);
    if (ax >= 0xC00) return;
    S(4) = W(ax + 0x800);
    S(2) = W(S(2) - g_view_org[1]);

    if (g_player_dead == 0 &&
        (uint16_t)(g_ship_rel[0] - S(0) + 0xC0) < 0x180 &&
        (uint16_t)(g_ship_rel[1] - S(2) + 0xC0) < 0x180 &&
        (uint16_t)(g_ship_rel[2] - S(4) + 0xC0) < 0x180) {
        o->state |= 0xA000;                            /* dies on its next update */
        g_player_hit = 0xFF;
    }

    /* bucket = (z - 900h) >> 8 (arithmetic), clamped to 0..9 */
    uint16_t off = (uint16_t)sar16(W(S(4) - 0x900), 6) & 0xFFFCu;
    if (off >= 0x28) off = (off & 0x8000u) ? 0 : 0x24;
    uint8_t *p = bucket_reserve(off, 0x1C);
    if (!p) return;                                    /* bucket full */
    const int16_t *m = matrix_at((uint16_t)S(0x18));
    p = rec_put(p, 0x1CE8);
    p = rec_put(p, (uint16_t)S(0x1A));
    for (int i = 0; i < 9; i++) p = rec_put(p, (uint16_t)m[i]);
    p = rec_put(p, (uint16_t)S(0));
    p = rec_put(p, (uint16_t)S(2));
    rec_put(p, (uint16_t)S(4));
}

/* 0x7A05: add the points S(0x10) to the score, with the floating number
 * at S(0..4). */
static void award_points(void) {
    uint16_t dx = (uint16_t)S(0x10);
    score_popup_spawn(0, dx);
    g_score += dx;
}

/* 0x7A1B: debris and explosion at S(0..4), then the last record is copied
 * over this one.  The missile target pointer [2B0Eh] is not fixed up. */
static void remove_object(Object *o) {
    explosion_object();
    g_objects_end = (uint16_t)(g_objects_end - OBJ_SIZE);
    g_object_count--;
    *o = g_objects[(uint16_t)(g_objects_end - DS_OBJECTS) / OBJ_SIZE % 64u];
    interp_object_moved((int)(o - g_objects), (int)((uint16_t)(g_objects_end - DS_OBJECTS) / OBJ_SIZE % 64u));   /* port */
}

/* 0x78BE: update every object once.  Called by the main loop (0x0229) and
 * by the ship's death sequence (0x36E5). */
void objects_update(void) {
    S(0x0E) = 0;
    if (g_object_count == 0) return;
    g_obj_phase = g_frame_count;
    unsigned rec = 0;                                  /* SI */
    /* the view window origin; the S(0x10..0x14) copies are dead stores */
    S(0x10) = g_view_org[0] = W(g_cam[0] - 0x580);
    S(0x12) = g_view_org[1] = g_cam[1];
    S(0x14) = g_view_org[2] = W(g_cam[2] - 0x600);

    for (;;) {
        g_obj_phase++;                                 /* frame + index + 1 */
        g_obj_index = (uint16_t)S(0x0E);
        Object *o = &g_objects[rec];
        uint16_t type;
        S(0) = o->x;
        S(2) = o->y;
        S(4) = o->z;
        S(0x0E) = land_height_at((uint16_t)o->x, (uint16_t)o->z, &type);
        S(6) = o->vx;
        S(8) = o->vy;
        S(0x0A) = o->vz;
        S(0x0C) = W(o->state);
        if (!(S(0x0E) > S(2)))                         /* at or below the ground */
            S(0x0C) = W((uint16_t)S(0x0C) | 0xA000u);

        interp_producer_object((int)(o - g_objects));      /* port: in-between pictures */
        uint16_t tail = object_run_handler(o);
        if (tail == TAIL_DRAW) {
            queue_for_drawing(o);
            tail = TAIL_NEXT;
        }
        if (tail == TAIL_NEXT) {                       /* 0x79F4 */
            S(0x0E) = W(g_obj_index + 1);
            if (S(0x0E) >= g_object_count) return;
            rec++;
        } else {
            if (tail == TAIL_KILL) award_points();
            remove_object(o);                          /* process the moved record next */
            S(0x0E) = W(g_obj_index);
            if (S(0x0E) >= g_object_count) return;
        }
    }
}
