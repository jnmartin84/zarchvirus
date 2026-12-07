/*
 * enemies.c - the object handlers (0x5C21-0x73B4) and the craft steering
 * helpers (0x73B5-0x78BD) of the r4 range.
 *
 * The object update loop (objects.c, f_78BE) presents each record to its
 * handler through the scratch block, the way the original does:
 *   S(0..4)    x, y, z         S(6..0xA)  vx, vy, vz
 *   S(0xC)     state, with A000h OR-ed in when the object is at or below
 *              the ground
 *   S(0xE)     ground height h(x, z) (y grows downwards: the object is
 *              above ground while y < h; sea level is 560h)
 * and g_obj_phase (DS:018A) = frame + index + 1, which handlers test with
 * &1/3/7/0Fh/1Fh to spread work over frames.  A handler works on these
 * copies, writes back what it keeps, sets S(0x1A) = model, S(0x18) = 3x3
 * matrix and adds its scanner dot, then ends in one of the loop's shared
 * tails; it returns that tail's address (TAIL_*), and S(0x10) holds the
 * points for TAIL_KILL.  A handler installs its successor by writing the
 * record's handler word, as the original stores [si-2].
 *
 * State bits: 8000h hit, 2000h fatal hit (ground, ship, missile: always with
 * 8000h), 4000h drone that can mutate, 1000h last turn was yaw-, 0800h dive
 * (engine off), 0400h above the ceiling; the low byte or word is a per-type
 * counter.  Objects that have not arrived yet count their delay down in
 * the whole state word and sit at y = F100h, undrawn.
 *
 * The craft matrix is DS:016E (g_ship_matrix, which the ship and the
 * craft share as a scratch matrix): column 0 (words 0, 3, 6) is forward,
 * column 1 (1, 4, 7) the body up-axis, column 2 (2, 5, 8) the side; the
 * code also reads the high bytes of these words as signed 8-bit vectors.
 * The craft's angle word (S(0x1E), record aux) holds the pitch in its low
 * byte and the yaw in its high byte.
 */
#include "virus.h"
#include "render.h"


/* The shared tails of f_78BE a handler jumps to (objects.c). */
enum {
    TAIL_DRAW   = 0x792F,   /* queue for drawing, ship collision test, next */
    TAIL_NEXT   = 0x79F4,   /* next record */
    TAIL_KILL   = 0x7A05,   /* award S(0x10) points, explode, delete */
    TAIL_REMOVE = 0x7A1B,   /* explode, delete */
};

uint16_t object_run_handler(Object *o);   /* used by objects.c */

/* The record as presented to the handler (scratch copies). */
#define s_x      S(0x00)
#define s_y      S(0x02)
#define s_z      S(0x04)
#define s_vx     S(0x06)
#define s_vy     S(0x08)
#define s_vz     S(0x0A)
#define s_state  S(0x0C)
#define s_ground S(0x0E)   /* ground height; handlers turn it into the altitude h - y */
#define s_points S(0x10)
#define s_matrix S(0x18)   /* DS address of the 3x3 matrix to draw with */
#define s_shape  S(0x1A)   /* DS address of the model */
#define s_angles S(0x1E)   /* lo = pitch, hi = yaw */

/* the shared matrices (DS addresses) */
#define MAT_SPIN16   0x0126u
#define MAT_IDENTITY 0x014Au
#define MAT_SPIN64   0x015Cu
#define MAT_CRAFT    0x016Eu

/* DS addresses of steering / homing targets */
#define DS_SHIP_POS   0x0102u
#define DS_TARGET_Q   0x2AEAu
#define DS_OBJECTS    0x2662u
#define OBJ_SIZE      0x12u

/* ------------------------------------------------------------ small helpers */

#define W(v) ((int16_t)(uint16_t)(v))        /* wrap to 16 bits */

static inline uint8_t lo8(int16_t w) { return (uint8_t)((uint16_t)w & 0xFF); }
static inline int16_t set_lo8(int16_t w, uint8_t b) { return W(((uint16_t)w & 0xFF00u) | b); }
static inline void st_or(uint16_t m) { s_state = W((uint16_t)s_state | m); }
static inline void st_and(uint16_t m) { s_state = W((uint16_t)s_state & m); }
static inline int hit(void) { return ((uint16_t)s_state & 0x8000u) != 0; }
static inline int16_t neg16(int16_t v) { return W(-(int32_t)v); }       /* neg: 8000h stays */
static inline int16_t abs16(int16_t v) { return v < 0 ? neg16(v) : v; } /* sub; jns; neg */
static inline int16_t clamp(int16_t v, int16_t lim) { return v > lim ? lim : v < -lim ? (int16_t)-lim : v; }

/* The high byte of word i of the matrix at DS:016E as a signed byte
 * (`mov al, [016Fh + 2i]; cbw`). */
static inline int16_t mhi(int i) { return (int16_t)(int8_t)(uint8_t)((uint16_t)g_ship_matrix[i] >> 8); }

/* The Manhattan distance inlined all over the range (e.g. 0x5D88): from
 * S(0..4) to (tx, ty, tz), |dx| + |dy| + |dz| with 16-bit adds, 7FFFh if
 * either add overflows (jo).  Callers compare it signed or unsigned as the
 * original does; it can exceed 7FFFh when a difference is 8000h. */
static uint16_t dist_to(int16_t tx, int16_t ty, int16_t tz) {
    int32_t d = (int32_t)abs16(W(s_x - tx)) + abs16(W(s_y - ty));
    if (d < -0x8000 || d > 0x7FFF) return 0x7FFF;
    d += abs16(W(s_z - tz));
    if (d < -0x8000 || d > 0x7FFF) return 0x7FFF;
    return (uint16_t)d;
}
static uint16_t ship_dist(void) { return dist_to(g_ship_pos[0], g_ship_pos[1], g_ship_pos[2]); }

static void load_pos(const Object *o) { s_x = o->x; s_y = o->y; s_z = o->z; }
static void store_pos(Object *o) { o->x = s_x; o->y = s_y; o->z = s_z; }
static void store_pos_vel(Object *o) { store_pos(o); o->vx = s_vx; o->vy = s_vy; o->vz = s_vz; }
static void store_all(Object *o) { store_pos_vel(o); o->state = (uint16_t)s_state; }

static void move3(void) { s_x = W(s_x + s_vx); s_y = W(s_y + s_vy); s_z = W(s_z + s_vz); }
static void drag3(unsigned n) {
    s_vx = W(s_vx - sar16(s_vx, n));
    s_vy = W(s_vy - sar16(s_vy, n));
    s_vz = W(s_vz - sar16(s_vz, n));
}

/* The flight model of drones, mutants and fighters: move, gravity, drag 1/32. */
static void craft_move(void) {
    move3();
    s_vy = W(s_vy + g_gravity);
    drag3(5);
}

/* `*[265Ah]++ = {x, z, colour}`: a scanner dot at S(0), S(4). */
static void scanner_dot(uint16_t colour) {
    uint16_t i = (uint16_t)((uint16_t)(g_scan_dots_end - 0x2258u) / 6u);
    /* PORT: the original has no bound check (beyond 170 dots it would write
     * over DS:2658..); at most 64 objects add one dot each per frame. */
    if (i < 170) {
        g_scan_dots[i].x = s_x;
        g_scan_dots[i].z = s_z;
        g_scan_dots[i].colour = colour;
    }
    g_scan_dots_end = (uint16_t)(g_scan_dots_end + 6);
}

/* The dot colour of the flashing types: odd frames `odd`, even frames `even`. */
static uint16_t flash(uint16_t odd, uint16_t even) { return (g_frame_count & 1) ? odd : even; }

/* An object record addressed by its DS address (the missile target
 * [2B0Eh]).  PORT: the index is reduced into the list; the pointer always
 * comes from f_2CA1, which returns record addresses. */
static Object *object_at(uint16_t ds) {
    return &g_objects[((uint16_t)(ds - DS_OBJECTS) / OBJ_SIZE) % 64u];
}

/* {x, y, z} at a DS address: the steering and homing targets. */
static void target_xyz(uint16_t ds, int16_t t[3]) {
    if (ds == DS_SHIP_POS) {
        t[0] = g_ship_pos[0]; t[1] = g_ship_pos[1]; t[2] = g_ship_pos[2];
    } else if (ds >= DS_TARGET_Q && ds <= DS_TARGET_Q + 18u && !(ds & 1)) {
        const int16_t *q = &g_target_queue[(ds - DS_TARGET_Q) >> 1];
        t[0] = q[0]; t[1] = q[1]; t[2] = q[2];
    } else if (ds == 0x2B04u) {                       /* demo autopilot aim point */
        t[0] = g_demo_aim[0]; t[1] = g_demo_aim[1]; t[2] = g_demo_aim[2];
    } else {
        const Object *r = object_at(ds);
        t[0] = r->x; t[1] = r->y; t[2] = r->z;
    }
}

/* The model / matrix of the draw record and the scanner dot, then 0x792F. */
static uint16_t draw(uint16_t shape, uint16_t matrix, uint16_t colour) {
    s_shape = W(shape);
    s_matrix = W(matrix);
    scanner_dot(colour);
    return TAIL_DRAW;
}

/* --------------------------------------------------------------- helpers */

/* 0x73B9..0x73F1 / 0x74C1..0x74F9: rebuild DS:016E from the current angles
 * (pitch = lo << 8, yaw = the whole angle word: the pitch byte adds a
 * little to the yaw), then S(0..4) = (pos - target) / 2 and S(0xE) =
 * h - y. */
static void steer_setup(const int16_t pos[3], uint16_t target) {
    S(0x2C) = s_angles;
    S(0x2A) = W(lo8(s_angles) << 8);
    make_rot_matrix(g_ship_matrix);
    int16_t t[3];
    target_xyz(target, t);
    s_x = sar16(W(pos[0] - t[0]), 1);
    s_ground = W(s_ground - pos[1]);
    s_y = sar16(W(pos[1] - t[1]), 1);
    s_z = sar16(W(pos[2] - t[2]), 1);
}

/* Σ hi16(a_i * S(2i)) * 2, summed in 16 bits (imul; shl dx,1; add cx,dx). */
static int16_t dot3(int16_t a, int16_t b, int16_t c) {
    return W(fmul(a, s_x) + fmul(b, s_y) + fmul(c, s_z));
}

/* The pitch test of 0x73F4 / 0x74FC: only when at least 200h above ground,
 * "target below" when the halved up-axis (kept in S(6..0xA)) points away
 * from it. */
static int steer_wants_dive(void) {
    if (s_ground < 0x200) return 0;
    s_vx = sar16(g_ship_matrix[1], 1);
    s_vy = sar16(g_ship_matrix[4], 1);
    s_vz = sar16(g_ship_matrix[7], 1);
    return dot3(s_vx, s_vy, s_vz) < 0;
}

/* The yaw test: the side axis (halved) against S(0..4). */
static int steer_turn_minus(void) {
    return dot3(sar16(g_ship_matrix[2], 1), sar16(g_ship_matrix[5], 1), sar16(g_ship_matrix[8], 1)) < 0;
}

/* 0x73B5: steer the craft at pos towards the {x, y, z} at DS:target, one
 * step: pitch +-2 (0..3Fh; dive sets 800h), yaw -+700h (1000h records a
 * yaw-), 0C00h when above the ceiling (y < -3700h).  In/out: S(0x1E)
 * angles, S(0xC) state; S(0xE) (ground height) is preserved; DS:016E is
 * built from the old angles; S(0..0xA), S(0x2A..0x34) clobbered. */
static void steer_towards(const int16_t pos[3], uint16_t target) {
    int16_t saved_ground = s_ground;                  /* push [0Eh] */
    steer_setup(pos, target);
    uint8_t p = lo8(s_angles);
    if (steer_wants_dive()) {
        st_or(0x0800);
        p = (uint8_t)(p + 2);
        if ((int8_t)p > 0x3F) p = 0x3F;               /* signed byte compare */
    } else {
        st_and(0xF7FF);
        p = p < 2 ? 0 : (uint8_t)(p - 2);
    }
    s_angles = set_lo8(s_angles, p);
    if (steer_turn_minus()) {
        st_or(0x1000);
        s_angles = W(s_angles - 0x700);
    } else {
        st_and(0xEFFF);
        s_angles = W(s_angles + 0x700);
    }
    st_and(0xFBFF);
    if (pos[1] < (int16_t)0xC900) st_or(0x0C00);       /* y < -3700h: climb no more */
    s_ground = saved_ground;
}

/* 0x73B5, exported: the craft's position is at SI - 12h (a record, or
 * DS:0102 when the demo autopilot (0x2BB9) passes SI = 0114h). */
void ai_steer_towards(uint16_t self_pos, uint16_t target) {
    int16_t pos[3];
    target_xyz(self_pos, pos);
    steer_towards(pos, target);
}

/* 0x74BD: the missile's steering: pitch +-4 without clamping (the byte
 * wraps, so it can loop), yaw -+0E00h, no ceiling test. */
static void missile_steer_towards(const int16_t pos[3], uint16_t target) {
    int16_t saved_ground = s_ground;
    steer_setup(pos, target);
    uint8_t p = lo8(s_angles);
    if (steer_wants_dive()) {
        st_or(0x0800);
        p = (uint8_t)(p + 4);
    } else {
        st_and(0xF7FF);
        p = (uint8_t)(p - 4);
    }
    s_angles = set_lo8(s_angles, p);
    if (steer_turn_minus()) {
        st_or(0x1000);
        s_angles = W(s_angles - 0xE00);
    } else {
        st_and(0xEFFF);
        s_angles = W(s_angles + 0xE00);
    }
    st_and(0xFBFF);
    s_ground = saved_ground;
}

/* 0x75A5: on the frames without a steering decision, rebuild DS:016E and
 * repeat the last one. */
static void steer_continue(void) {
    S(0x2C) = s_angles;
    S(0x2A) = W(lo8(s_angles) << 8);
    make_rot_matrix(g_ship_matrix);
    uint8_t p = lo8(s_angles);
    if ((uint16_t)s_state & 0x0800) {
        p = (uint8_t)(p + 2);
        if ((int8_t)p > 0x3F) p = 0x3F;
    } else {
        p = p < 2 ? 0 : (uint8_t)(p - 2);
    }
    s_angles = set_lo8(s_angles, p);
    if ((uint16_t)s_state & 0x1000) {
        s_angles = W(s_angles - 0x700);
    } else {
        st_and(0xEFFF);
        s_angles = W(s_angles + 0x700);
    }
}

/* 0x75FE (BX = 016Eh): one frame of engine: the record's velocity loses
 * up/16 + up/32 + forward/32 (high bytes of the matrix columns), i.e. lift
 * along -up.  Out: record and S(6..0xA) velocity, S(0..4) = position; near
 * the ship (distance < 1700h) two exhaust sparks.  S(0xC), S(0xE), S(0x10)
 * are kept; S(0x12), S(0x14) are not. */
static void thrust(Object *o) {
    int16_t u;
    s_vx = o->vx; s_vy = o->vy; s_vz = o->vz;
    u = sar16(mhi(1), 4); s_vx = W(s_vx - u); u = sar16(u, 1); s_vx = W(s_vx - u);
    u = sar16(mhi(4), 4); s_vy = W(s_vy - u); u = sar16(u, 1); s_vy = W(s_vy - u);
    u = sar16(mhi(7), 4); s_vz = W(s_vz - u); u = sar16(u, 1); s_vz = W(s_vz - u);
    s_vx = W(s_vx - sar16(mhi(0), 5));
    s_vy = W(s_vy - sar16(mhi(3), 5));
    s_vz = W(s_vz - sar16(mhi(6), 5));
    o->vx = s_vx; o->vy = s_vy; o->vz = s_vz;
    load_pos(o);
    if (ship_dist() >= 0x1700) return;

    int16_t saved_state = s_state, saved_ground = s_ground, saved_10 = S(0x10);
    s_x = W(s_x - o->vx); S(0x10) = o->vx;
    s_y = W(s_y - o->vy); S(0x12) = o->vy;
    s_z = W(s_z - o->vz); S(0x14) = o->vz;
    S(0x10) = W(S(0x10) + mhi(1));
    S(0x12) = W(S(0x12) + mhi(4));
    S(0x14) = W(S(0x14) + mhi(7));
    int16_t k[6] = { s_x, s_y, s_z, S(0x10), S(0x12), S(0x14) };
    spawn_spark_vel();
    s_x = k[0]; s_y = k[1]; s_z = k[2]; S(0x10) = k[3]; S(0x12) = k[4]; S(0x14) = k[5];
    spawn_spark_vel();
    S(0x10) = saved_10;
    s_ground = saved_ground;
    s_state = saved_state;
}

/* 0x776B (BX = 016Eh): fire a bullet along the forward axis (word >> 7,
 * +-FFh), with the record's velocity added, and the firing sound when the
 * shot starts within 3700h of the ship.  Not while the ship is dying.
 * S(0..0x1C) are kept. */
static void fire(const Object *o) {
    if (g_player_dead) return;
    int16_t saved[15];
    for (int i = 0; i < 15; i++) saved[i] = S(2 * i);
    S(0x10) = o->vx; S(0x12) = o->vy; S(0x14) = o->vz;
    s_x = sar16(g_ship_matrix[0], 7); S(0x10) = W(S(0x10) + s_x);
    s_y = sar16(g_ship_matrix[3], 7); S(0x12) = W(S(0x12) + s_y);
    s_z = sar16(g_ship_matrix[6], 7); S(0x14) = W(S(0x14) + s_z);
    s_x = W(s_x + o->x); s_y = W(s_y + o->y); s_z = W(s_z + o->z);
    spawn_enemy_shot();
    if (ship_dist() <= 0x3700) {
        sfx_gun();
        esnd_event(ES_GUN_ENEMY, 1, o->x, o->y, o->z);   /* port: enhanced sound */
    }
    for (int i = 0; i < 15; i++) S(2 * i) = saved[i];
}

/* 0x7896: v += (t - S(0..4)) >> S(8) (arithmetic, low byte of S(8) as the
 * count).  v is the record's velocity, or the ship's (the attractor calls
 * it with SI = 0114h). */
static void accelerate_towards(const int16_t t[3], int16_t *vx, int16_t *vy, int16_t *vz) {
    unsigned cl = lo8(S(8));
    *vx = W(*vx + sar16(W(t[0] - s_x), cl));
    *vy = W(*vy + sar16(W(t[1] - s_y), cl));
    *vz = W(*vz + sar16(W(t[2] - s_z), cl));
}

/* The wait prologue of every type (0x5C21, 0x5E07, ...): the delay counts
 * down in the whole state word (hit bits masked off), stored each frame;
 * returns 1 when it went negative (`dec; js`). */
static int arrived(Object *o, uint16_t mask) {
    st_and(mask);
    s_state = W(s_state - 1);
    o->state = (uint16_t)s_state;
    return s_state < 0;
}

/* ------------------------------------------------------------------ pests */

/* 0x5C41: the homing pest: hold 100h above ground, accelerate towards the
 * ship ((ship - pos) / 128, drag 1/64, at most 80h per axis), reverse every
 * 512 frames; an ember trail on even frames near the ship. */
static uint16_t pest_active(Object *o) {
    if (hit()) {                                      /* 0x5DFB */
        sfx_explosion();
        esnd_event(ES_HIT, 1, o->x, o->y, o->z);       /* port: enhanced sound */
        s_points = 400;
        return TAIL_KILL;
    }
    s_state = W(s_state - 1);
    if (s_state < 0) {
        s_vx = neg16(s_vx); s_vy = neg16(s_vy); s_vz = neg16(s_vz);
        s_state = 0x1FF;
    }
    move3();
    int16_t t = W(s_ground - s_y - 0x100);
    if (t < 0) s_vy = W(s_vy + t);
    s_vx = W(s_vx + sar16(W(g_ship_pos[0] - s_x), 7));
    s_vy = W(s_vy + sar16(W(g_ship_pos[1] - s_y), 7));
    s_vz = W(s_vz + sar16(W(g_ship_pos[2] - s_z), 7));
    drag3(6);
    s_vx = clamp(s_vx, 0x80); s_vy = clamp(s_vy, 0x80); s_vz = clamp(s_vz, 0x80);
    store_all(o);
    if ((g_obj_phase & 1) == 0) {
        uint16_t d = ship_dist();
        if (d <= 0x3C00 && (int16_t)d <= 0x2300) {
            spawn_ember();
            load_pos(o);
        }
    }
    return draw(0xE586, MAT_SPIN16, 0x0D);
}

/* 0x5C21: waiting pests keep a long delay: they are the wave's time limit
 * (f_5A65 ignores only them). */
static uint16_t pest_wait(Object *o) {
    if (!arrived(o, 0x7FFF)) return TAIL_NEXT;
    o->handler = 0x5C41;
    s_state = 0x1FF;
    return pest_active(o);
}

/* 0x7201: the mini-pest launched by the mothership: the pest with a
 * reverse period of A9h, at most 70h per axis, the trail every 4th frame,
 * 150 points. */
static uint16_t minipest(Object *o) {
    if (hit()) {                                      /* 0x71F8 */
        s_points = 150;
        return TAIL_KILL;
    }
    s_state = W(s_state - 1);
    if (s_state < 0) {
        s_vx = neg16(s_vx); s_vy = neg16(s_vy); s_vz = neg16(s_vz);
        s_state = 0xA9;
    }
    move3();
    int16_t t = W(s_ground - s_y - 0x100);
    if (t < 0) s_vy = W(s_vy + t);
    s_vx = W(s_vx + sar16(W(g_ship_pos[0] - s_x), 7));
    s_vy = W(s_vy + sar16(W(g_ship_pos[1] - s_y), 7));
    s_vz = W(s_vz + sar16(W(g_ship_pos[2] - s_z), 7));
    drag3(6);
    s_vx = clamp(s_vx, 0x70); s_vy = clamp(s_vy, 0x70); s_vz = clamp(s_vz, 0x70);
    store_all(o);
    if ((g_obj_phase & 3) == 0) {
        uint16_t d = ship_dist();
        if (d <= 0x3C00 && (int16_t)d <= 0x2300) {
            spawn_ember();
            load_pos(o);
        }
    }
    return draw(0xD8C6, MAT_SPIN16, 3);
}

/* ---------------------------------------------------------------- seeders */

/* 0x61D3 */
static uint16_t seeder_dies(void) {
    sfx_explosion();
    esnd_event(ES_EXPLODE, 1, s_x, s_y, s_z);         /* port: enhanced sound */
    return TAIL_KILL;
}

/* The "distance" every 4th frame whose only comparison jumps to the next
 * instruction (0x5F3C, 0x6076, 0x61CE): only the reload of S(0..4)
 * remains. */
static void seeder_dead_distance(const Object *o) {
    if ((g_obj_phase & 3) == 0) {
        load_pos(o);
        (void)ship_dist();
    }
}

/* 0x5E27: cruise 280h above ground, spraying spores (or infecting
 * directly when far from the ship) over land; after the cruise counter
 * runs out, land on the first high ground (h <= 320h). */
static uint16_t seeder_cruise(Object *o) {
    s_points = 100;
    if (hit()) return seeder_dies();
    move3();
    if (s_state != 0) s_state = W(s_state - 1);
    else if (s_ground <= 0x320) o->handler = 0x5F79;
    store_pos(o);
    int16_t a = sar16(W(s_y - s_ground + 0x280), 5);
    int16_t b = W(s_vy - a);
    s_vy = clamp(W(b - sar16(b, 4)), 0x60);
    s_shape = W(0xE7E2);
    s_matrix = W(MAT_SPIN64);
    o->vx = s_vx; o->vy = s_vy; o->vz = s_vz; o->state = (uint16_t)s_state;
    scanner_dot(5);
    seeder_dead_distance(o);
    if (s_ground == 0x560) return TAIL_DRAW;          /* over the sea */
    int16_t m = s_matrix, sh = s_shape;
    S(0x12) = 0;
    spawn_spore();
    s_shape = sh;
    s_matrix = m;
    load_pos(o);
    return TAIL_DRAW;
}

/* 0x5E07 */
static uint16_t seeder_wait(Object *o) {
    if (!arrived(o, 0x7FFF)) return TAIL_NEXT;
    o->handler = 0x5E27;
    s_state = 0;
    return seeder_cruise(o);
}

/* 0x5F79: descend at altitude/32, braking horizontally; at 86h above the
 * ground snap onto it and land. */
static uint16_t seeder_descend(Object *o) {
    s_points = 100;
    if (hit()) return seeder_dies();
    move3();
    s_vx = W(s_vx - sar16(s_vx, 4));
    s_vz = W(s_vz - sar16(s_vz, 4));
    s_vy = W(s_ground - s_y);
    if (s_vy <= 0x86) {
        uint16_t type;
        o->handler = 0x607B;
        s_y = W(land_height_at((uint16_t)s_x, (uint16_t)s_z, &type) - 0x86);
        s_state = 0x200;
    }
    s_vy = sar16(s_vy, 5);
    s_shape = W(0xE906);
    s_matrix = W(MAT_SPIN64);
    store_all(o);
    scanner_dot(5);
    seeder_dead_distance(o);
    return TAIL_DRAW;
}

/* 0x607B: landed: spray spores upwards every frame for 200h frames, then
 * take off. */
static uint16_t seeder_landed(Object *o) {
    s_points = 50;
    if (hit()) return seeder_dies();
    s_state = W(s_state - 1);
    if (s_state < 0) {
        s_state = 0x64;
        s_vy = -0x10;
        o->handler = 0x60FB;
    }
    store_all(o);
    s_y = W(s_y - 0x5C);
    S(0x12) = -0x40;
    spawn_spore();
    load_pos(o);
    return draw(0xE906, MAT_IDENTITY, 5);
}

/* 0x60FB: rise vertically until 1C0h above the ground, then cruise in a
 * random direction (the state, 64h, is the cruise counter). */
static uint16_t seeder_takeoff(Object *o) {
    s_points = 100;
    if (hit()) return seeder_dies();
    s_y = W(s_y + s_vy);
    if (W(s_ground - s_y) >= 0x1C0) {
        uint16_t b;
        uint16_t a = rng_step(&b);
        s_vx = sar16((int16_t)(int8_t)(uint8_t)a, 1);   /* sar al,1; cbw */
        s_vz = sar16((int16_t)(int8_t)(uint8_t)b, 1);
        o->handler = 0x5E27;
    }
    s_shape = W(0xE906);
    s_matrix = W(MAT_SPIN64);
    store_all(o);
    scanner_dot(5);
    seeder_dead_distance(o);
    return TAIL_DRAW;
}

/* ----------------------------------------------------------------- drones */

static uint16_t drone_attack(Object *o);

/* 0x6203: the cheap phase: drift horizontally at least 400h above the
 * ground, not drawn (no ship collision either).  Attack when the ship
 * comes within 2800h; after the counter, seek (40h frames). */
static uint16_t drone_cruise(Object *o) {
    s_points = 300;
    if (hit()) return TAIL_KILL;
    if ((int16_t)ship_dist() <= 0x2800) {
        o->handler = 0x6410;
        return drone_attack(o);
    }
    s_state = set_lo8(s_state, (uint8_t)(lo8(s_state) - 1));
    if (lo8(s_state) == 0) {
        s_state = set_lo8(s_state, 0x40);
        o->handler = 0x62AE;
    }
    o->state = (uint16_t)s_state;
    s_x = W(s_x + s_vx);
    s_z = W(s_z + s_vz);
    s_ground = W(s_ground - 0x400);
    if (!(s_ground > s_y)) s_y = s_ground;
    store_pos(o);
    scanner_dot(0x0B);
    return TAIL_NEXT;
}

/* 0x61D9: arrival: state 4040h (can mutate, counter 40h). */
static uint16_t drone_wait(Object *o) {
    if (!arrived(o, 0x7FFF)) return TAIL_NEXT;
    o->handler = 0x6203;
    s_state = 0x4040;
    o->state = 0;
    o->aux = 0;
    return drone_cruise(o);
}

/* 0x62AE: fly to the head of the infection target queue (DS:2AEA) and
 * shoot at it from within A00h; back to cruising after 40h frames (5 then). */
static uint16_t drone_seek(Object *o) {
    s_points = 300;
    if (hit()) return TAIL_KILL;
    s_angles = W(o->aux);
    s_state = set_lo8(s_state, (uint8_t)(lo8(s_state) - 1));
    if (lo8(s_state) == 0) {
        s_state = set_lo8(s_state, 5);
        o->handler = 0x6203;
    }
    craft_move();
    store_pos_vel(o);
    if ((g_obj_phase & 3) == 0) {
        int16_t pos[3] = { o->x, o->y, o->z };
        steer_towards(pos, DS_TARGET_Q);
        o->state = (uint16_t)s_state;
        load_pos(o);
        if ((int16_t)dist_to(g_target_queue[0], g_target_queue[1], g_target_queue[2]) <= 0xA00)
            fire(o);
    } else {
        steer_continue();
    }
    if (!((uint16_t)s_state & 0x0800)) thrust(o);
    load_pos(o);
    s_ground = W(s_ground - s_y);
    if (s_ground <= 0x300) {
        thrust(o);
        load_pos(o);
    }
    o->state = (uint16_t)s_state;
    o->aux = (uint16_t)s_angles;
    return draw(0xE622, MAT_CRAFT, 0x0B);
}

/* 0x6410: chase the ship, firing every 4th frame within 900h; give up
 * beyond 2300h (back to cruising for 5 frames). */
static uint16_t drone_attack(Object *o) {
    s_points = 300;
    if (hit()) return TAIL_KILL;
    s_angles = W(o->aux);
    craft_move();
    store_pos_vel(o);
    if ((g_obj_phase & 3) == 0) {
        int16_t pos[3] = { o->x, o->y, o->z };
        steer_towards(pos, DS_SHIP_POS);
        o->state = (uint16_t)s_state;
    } else {
        steer_continue();
    }
    if (!((uint16_t)s_state & 0x0800)) thrust(o);
    load_pos(o);
    s_ground = W(s_ground - s_y);
    if (s_ground <= 0x280) thrust(o);
    load_pos(o);
    uint16_t d = ship_dist();
    if ((int16_t)d > 0x2300) {
        s_state = set_lo8(s_state, 5);
        o->handler = 0x6203;
    } else if ((int16_t)d <= 0x900) {
        if ((g_obj_phase & 3) == 0) fire(o);
        load_pos(o);
    }
    o->state = (uint16_t)s_state;
    o->aux = (uint16_t)s_angles;
    return draw(0xE622, MAT_CRAFT, 0x0B);
}

/* 0x657C: the mutant (installed by f_5178 on a drone caught in a virus
 * burst): steers at the ship every frame, accelerates towards it
 * ((ship - pos) >> 9 within 1900h, >> 0Dh beyond) and fires on even
 * frames within 900h. */
static uint16_t mutant(Object *o) {
    s_points = 500;
    if (hit()) return TAIL_KILL;
    s_angles = W(o->aux);
    craft_move();
    store_pos_vel(o);
    int16_t pos[3] = { o->x, o->y, o->z };
    steer_towards(pos, DS_SHIP_POS);
    if (!((uint16_t)s_state & 0x0800)) thrust(o);
    s_x = o->x;
    s_y = o->y;
    s_ground = W(s_ground - s_y);
    s_z = o->z;
    if (s_ground <= 0x280) {
        thrust(o);
        thrust(o);
    }
    load_pos(o);
    uint16_t d = ship_dist();
    S(8) = 0x0D;
    if (d <= 0x1900) S(8) = 9;
    accelerate_towards(g_ship_pos, &o->vx, &o->vy, &o->vz);
    if (d <= 0x900) {
        if ((g_obj_phase & 1) == 0) fire(o);
        load_pos(o);
    }
    o->aux = (uint16_t)s_angles;
    o->state = (uint16_t)s_state;
    return draw(0xE702, MAT_CRAFT, flash(0x0B, 3));
}

/* ---------------------------------------------------------------- missile */

/* 0x66E6: the player's homing missile (created by f_5BC9 with state 0: the
 * low byte counts a life of 255 frames).  The target is the record address
 * f_37DE stored in [2B0Eh] at launch; deletions move records, so it may
 * have come to point at another object (or this missile): kept as is.
 * Reaching it (within 240h) marks it hit and fatal (A000h). */
static uint16_t missile(Object *o) {
    if (hit()) return TAIL_REMOVE;
    s_angles = W(o->aux);
    s_state = set_lo8(s_state, (uint8_t)(lo8(s_state) - 1));
    if (lo8(s_state) == 0) return TAIL_REMOVE;        /* expired */
    move3();
    store_pos_vel(o);
    int16_t pos[3] = { o->x, o->y, o->z };
    missile_steer_towards(pos, g_missile_target);
    s_x = sar16(mhi(0), 2);                           /* forward, +-1Fh */
    s_y = sar16(mhi(3), 2);
    s_z = sar16(mhi(6), 2);
    s_vx = W(o->vx + s_x);
    s_vy = W(o->vy + s_y);
    s_vz = W(o->vz + s_z);
    drag3(4);
    s_vx = clamp(s_vx, 0xA0); s_vy = clamp(s_vy, 0xA0); s_vz = clamp(s_vz, 0xA0);
    o->vx = s_vx; o->vy = s_vy; o->vz = s_vz;
    o->state = (uint16_t)s_state;
    o->aux = (uint16_t)s_angles;
    load_pos(o);
    Object *t = object_at(g_missile_target);
    if (dist_to(t->x, t->y, t->z) <= 0x240) {
        t->state |= 0xA000;
        return TAIL_REMOVE;
    }
    uint16_t d = ship_dist();
    if (d <= 0x3200 && d <= 0x2300) {
        spawn_ember();
        load_pos(o);
    }
    return draw(0xEF84, MAT_CRAFT, 0x0F);
}

/* ---------------------------------------------------------------- bombers */

/* 0x6919: straight and level at a constant heading (the low byte of the
 * state, chosen at random on arrival), 700h above the ground.  Near the
 * ship (2D00h) it drops bombs (every 8th frame within A00h, every 16th
 * frame over land); far away it infects the land directly every 16th
 * frame. */
static uint16_t bomber(Object *o) {
    if (hit()) {                                      /* 0x68D3 */
        s_points = 800;
        return TAIL_KILL;
    }
    S(0x2C) = W(lo8(s_state) << 8);
    S(0x2A) = 0;
    make_rot_matrix(g_ship_matrix);
    load_pos(o);
    s_vx = o->vx;
    s_vy = o->vy;
    s_vx = mhi(0);
    s_x = W(s_x + s_vx);
    s_vz = mhi(6);
    s_z = W(s_z + s_vz);
    s_y = W(s_y + s_vy);
    store_pos(o);
    int16_t a = sar16(W(s_y - s_ground + 0x700), 5);
    s_vy = W(s_vy - a);
    s_vy = W(s_vy - sar16(s_vy, 4));
    s_vy = clamp(s_vy, 0x60);
    o->vx = s_vx; o->vy = s_vy; o->vz = s_vz; o->state = (uint16_t)s_state;
    scanner_dot(flash(5, 0));
    s_y = o->y;
    uint16_t d = ship_dist();
    if (d <= 0x2D00) {
        if ((g_obj_phase & 7) == 0 &&
            ((int16_t)d <= 0xA00 || ((g_obj_phase & 0x0F) == 0 && s_ground != 0x560)))
            spawn_bomb();
    } else if ((g_obj_phase & 0x0F) == 0 && s_ground != 0x560) {
        infect_scatter();
    }
    load_pos(o);
    s_shape = W(0xEA92);
    s_matrix = W(MAT_CRAFT);
    return TAIL_DRAW;
}

/* 0x68DC */
static uint16_t bomber_wait(Object *o) {
    if (!arrived(o, 0x7FFF)) return TAIL_NEXT;
    o->handler = 0x6919;
    s_state = W(rng() & 0xFF);                        /* heading */
    return bomber(o);
}

/* --------------------------------------------------------------- fighters */

static uint16_t fighter_damaged(Object *o);

/* 0x6C99: the first hit: a crash or a missile (2000h) kills it at once for
 * 900; a bullet scores 200 and sends it into its second phase with five
 * ballistic frames.  The angle word stored here is the scratch S(0x1E) as
 * left by whatever ran before: 0x6AC0 jumps here before loading it. */
static uint16_t fighter_hit1(Object *o) {
    s_points = 900;
    if ((uint16_t)s_state & 0x2000) return TAIL_KILL;
    score_popup_spawn(0, 200);
    g_score += 200;
    sfx_explosion();
    esnd_event(ES_HIT, 1, o->x, o->y, o->z);           /* port: enhanced sound */
    st_and(0x7FFF);
    s_state = set_lo8(s_state, 5);
    o->handler = 0x6CDE;
    o->state = (uint16_t)s_state;
    o->aux = (uint16_t)s_angles;
    return fighter_damaged(o);
}

/* 0x6AC0: pursue the ship like the mutant, keeping 380h above the
 * ground, and fire every frame within 900h. */
static uint16_t fighter(Object *o) {
    if (hit()) return fighter_hit1(o);
    s_angles = W(o->aux);
    craft_move();
    store_pos_vel(o);
    int16_t pos[3] = { o->x, o->y, o->z };
    steer_towards(pos, DS_SHIP_POS);
    if (!((uint16_t)s_state & 0x0800)) thrust(o);
    load_pos(o);
    s_ground = W(s_ground - s_y);
    if (s_ground <= 0x380) {
        thrust(o);
        thrust(o);
    }
    load_pos(o);
    uint16_t d = ship_dist();
    S(8) = 0x0D;
    if (d <= 0x1900) S(8) = 9;
    accelerate_towards(g_ship_pos, &o->vx, &o->vy, &o->vz);
    if ((int16_t)d <= 0x900) {
        fire(o);
        load_pos(o);
    }
    o->aux = (uint16_t)s_angles;
    o->state = (uint16_t)s_state;
    return draw(0xEBD0, MAT_CRAFT, flash(7, 0));
}

/* 0x6A96 */
static uint16_t fighter_wait(Object *o) {
    if (!arrived(o, 0x5FFF)) return TAIL_NEXT;
    o->handler = 0x6AC0;
    s_state = 0;
    o->state = 0;
    o->aux = 0;
    return fighter(o);
}

/* 0x6CDE: the damaged fighter: while the stored counter (low byte) is not
 * zero it flies ballistic and hits are ignored (0x6C1F); then the pursuit
 * of 0x6AC0 with 300h altitude, weaker homing (>> 0Ah near) and half the
 * rate of fire.  A hit with the counter at zero kills it for 700. */
static uint16_t fighter_damaged(Object *o) {
    s_points = 700;
    if (hit()) {                                      /* 0x6C1F */
        s_angles = W(o->aux);
        s_state = W(o->state);
        if (lo8(s_state) == 0) return TAIL_KILL;
    }
    /* 0x6CEF */
    s_angles = W(o->aux);
    uint16_t st = (uint16_t)(o->state & 0x7FFF);
    uint8_t n = (uint8_t)((st & 0xFF) - 1);
    s_state = W((st & 0xFF00u) | n);
    if ((int8_t)n >= 0) {                             /* 0x6C35: knock-back */
        craft_move();
        store_pos_vel(o);
    } else {                                          /* 0x6D05 */
        s_state = set_lo8(s_state, 0);
        craft_move();
        store_pos_vel(o);
        int16_t pos[3] = { o->x, o->y, o->z };
        steer_towards(pos, DS_SHIP_POS);
        if (!((uint16_t)s_state & 0x0800)) thrust(o);
        load_pos(o);
        s_ground = W(s_ground - s_y);
        if (s_ground <= 0x300) {
            thrust(o);
            thrust(o);
        }
        load_pos(o);
        uint16_t d = ship_dist();
        S(8) = 0x0D;
        if (d <= 0x1900) S(8) = 0x0A;
        accelerate_towards(g_ship_pos, &o->vx, &o->vy, &o->vz);
        if ((int16_t)d <= 0x900) {
            if ((g_obj_phase & 1) == 0) fire(o);
            load_pos(o);
        }
    }
    /* 0x6E26 */
    o->state = (uint16_t)s_state;
    o->aux = (uint16_t)s_angles;
    return draw(0xECB0, MAT_CRAFT, flash(7, 0));
}

/* -------------------------------------------------------------- attractor */

/* 0x6FD7..0x7095: the tractor beam, a 3D line from the attractor (S(0..4))
 * to the ship (S(6..0xA)), both made view-relative as in 0x792F (only the
 * attractor's end is range-checked), into the depth bucket of the
 * attractor's end (no clamping: dropped when out of range).  The room test
 * asks for 10h bytes while the record takes 0Eh (draw routine 0x1D3A). */
static void tractor_beam_record(void) {
    if (interp_extras_wanted()) {          /* port (enhanced mode): the beam the window leaves out */
        int16_t X = W(s_x - g_view_org[0] - 0x580), Y = W(s_y - g_view_org[1]), Z = W(s_z - g_view_org[2] + 0x800);
        int orig = (uint16_t)(X + 0x580) < 0xB00 && (uint16_t)(Z - 0x800) < 0xC00 && bucket_off(Z) < 0x28;
        if (!orig && X >= -g_enh_x_half && X <= g_enh_x_half && Z >= ENH_Z_NEAR && Z < g_enh_z_far) {
            uint8_t rec[0x0E], *p = rec;
            p = rec_put(p, 0x1D3A);
            p = rec_put(p, (uint16_t)X);
            p = rec_put(p, (uint16_t)Y);
            p = rec_put(p, (uint16_t)Z);
            p = rec_put(p, (uint16_t)W(s_vx - 0x580 - g_view_org[0]));
            p = rec_put(p, (uint16_t)W(s_vy - g_view_org[1]));
            rec_put(p, (uint16_t)W(s_vz + 0x800 - g_view_org[2]));
            interp_extra(rec, 0x0E, Z, NULL);
        }
    }
    uint16_t ax = (uint16_t)(s_x - g_view_org[0]);
    if (ax >= 0xB00) return;
    s_x = W(ax - 0x580);
    ax = (uint16_t)(s_z - g_view_org[2]);
    if (ax >= 0xC00) return;
    s_z = W(ax + 0x800);
    s_y = W(s_y - g_view_org[1]);
    s_vx = W(s_vx - 0x580 - g_view_org[0]);
    s_vz = W(s_vz + 0x800 - g_view_org[2]);
    s_vy = W(s_vy - g_view_org[1]);
    uint16_t off = bucket_off(s_z);
    if (off >= 0x28) return;
    Bucket *b = &g_buckets[off >> 2];
    if ((uint16_t)(b->end - 0x10) < b->ptr) return;
    uint8_t *p = bucket_mem(b->ptr);
    p = rec_put(p, 0x1D3A);
    p = rec_put(p, (uint16_t)s_x);
    p = rec_put(p, (uint16_t)s_y);
    p = rec_put(p, (uint16_t)s_z);
    p = rec_put(p, (uint16_t)s_vx);
    p = rec_put(p, (uint16_t)s_vy);
    rec_put(p, (uint16_t)s_vz);
    interp_tag_record(b->ptr);                             /* port: in-between pictures */
    b->ptr = (uint16_t)(b->ptr + 0x0E);
}

/* 0x6EBA: drift with a constant horizontal velocity 280h above the ground;
 * within B00h pull the ship towards it ((attractor - ship) >> 6 added to
 * the ship's velocity); within 700h (ship alive) draw the beam and drain
 * 19h fuel a frame.  An emptied tank writes 0 to [2B72h], which does not
 * kill the ship (the bullets and bombs write FFh). */
static uint16_t attractor(Object *o) {
    if (hit()) {                                      /* 0x6E7B */
        s_points = 1000;
        if ((uint16_t)s_state & 0x2000) goto dies;
        s_state = set_lo8(s_state, (uint8_t)(lo8(s_state) - 1));
        if (lo8(s_state) == 0) goto dies;
        sfx_explosion();
        esnd_event(ES_HIT, 1, o->x, o->y, o->z);       /* port: enhanced sound */
        st_and(0x7FFF);
    }
    /* 0x6EC2 */
    move3();
    store_pos(o);
    int16_t a = sar16(W(s_y - s_ground + 0x280), 5);
    s_vy = W(s_vy - a);
    s_vy = W(s_vy - sar16(s_vy, 4));
    s_vy = clamp(s_vy, 0x60);
    o->vx = s_vx; o->vy = s_vy; o->vz = s_vz; o->state = (uint16_t)s_state;
    load_pos(o);
    uint16_t d = ship_dist();
    if (d <= 0xB00) {
        S(8) = 6;
        s_x = g_ship_pos[0]; s_y = g_ship_pos[1]; s_z = g_ship_pos[2];
        int16_t me[3] = { o->x, o->y, o->z };
        accelerate_towards(me, &g_ship_vel[0], &g_ship_vel[1], &g_ship_vel[2]);
        if (d <= 0x700 && !g_player_dead) {
            load_pos(o);
            s_vx = g_ship_pos[0]; s_vy = g_ship_pos[1]; s_vz = g_ship_pos[2];
            tractor_beam_record();
            g_fuel = W(g_fuel - 0x19);
            if (g_fuel < 0) {
                g_fuel = 0;
                g_player_hit = 0;
            }
        }
    }
    /* (dead `cmp dx, 2800h` at 0x70A9) */
    load_pos(o);
    return draw(0xEE82, MAT_SPIN64, flash(3, 0));
dies:                                                 /* 0x6E60 */
    load_pos(o);
    s_points = 1000;
    return TAIL_KILL;
}

/* 0x6E9A: arrival: 5 hit points. */
static uint16_t attractor_wait(Object *o) {
    if (!arrived(o, 0x5FFF)) return TAIL_NEXT;
    o->handler = 0x6EBA;
    s_state = 5;
    return attractor(o);
}

/* ------------------------------------------------------------- mothership */

/* 0x7134: drift at y = -0EFFh; while the ship is within B00h launch a
 * mini-pest every 32 frames as long as the counter (hit points, 30) is at
 * least 10.  The launch decrements only the scratch copy (the record was
 * stored before), so launching costs nothing; bullet hits do count. */
static uint16_t mothership(Object *o) {
    if (hit()) {                                      /* 0x70F8 */
        if ((uint16_t)s_state & 0x2000) goto dies;
        s_state = set_lo8(s_state, (uint8_t)(lo8(s_state) - 1));
        if (lo8(s_state) == 0) goto dies;
        st_and(0x7FFF);
    }
    /* 0x713C */
    s_x = W(s_x + s_vx);
    s_z = W(s_z + s_vz);
    store_all(o);
    uint16_t d = ship_dist();
    if (d <= 0xB00 && (g_obj_phase & 0x1F) == 0 && s_state >= 0x0A) {
        s_state = set_lo8(s_state, (uint8_t)(lo8(s_state) - 1));
        S(0x10) = 0;
        S(0x14) = 0;
        S(0x12) = 0x80;
        S(0x16) = 0x1FF;
        S(0x18) = W(0x7201);
        object_spawn();
    }
    /* (dead `cmp dx, 2800h` at 0x71C4) */
    return draw(0xF09E, MAT_IDENTITY, flash(6, 0));
dies:                                                 /* 0x70EF */
    s_points = 2000;
    return TAIL_KILL;
}

/* 0x710E: arrival: 30 hit points, parked at y = F101h (not F100h, so that
 * the missile target selector f_2CA1 does not skip it). */
static uint16_t mothership_wait(Object *o) {
    if (!arrived(o, 0x5FFF)) return TAIL_NEXT;
    o->handler = 0x7134;
    s_state = 0x1E;
    s_y = W(0xF101);
    return mothership(o);
}

/* ----------------------------------------------------------------- dispatch */

/* `lodsw; jmp ax` at 0x792D: run the record's handler; returns the tail
 * of f_78BE it ends in. */
uint16_t object_run_handler(Object *o) {
    switch (o->handler) {
    case 0x5C21: return pest_wait(o);
    case 0x5C41: return pest_active(o);
    case 0x5E07: return seeder_wait(o);
    case 0x5E27: return seeder_cruise(o);
    case 0x5F79: return seeder_descend(o);
    case 0x607B: return seeder_landed(o);
    case 0x60FB: return seeder_takeoff(o);
    case 0x61D9: return drone_wait(o);
    case 0x6203: return drone_cruise(o);
    case 0x62AE: return drone_seek(o);
    case 0x6410: return drone_attack(o);
    case 0x657C: return mutant(o);
    case 0x66E6: return missile(o);
    case 0x68DC: return bomber_wait(o);
    case 0x6919: return bomber(o);
    case 0x6A96: return fighter_wait(o);
    case 0x6AC0: return fighter(o);
    case 0x6CDE: return fighter_damaged(o);
    case 0x6E9A: return attractor_wait(o);
    case 0x6EBA: return attractor(o);
    case 0x710E: return mothership_wait(o);
    case 0x7134: return mothership(o);
    case 0x7201: return minipest(o);
    }
    sys_not_decompiled("object handler");             /* the original jumps anywhere */
    return TAIL_NEXT;
}
