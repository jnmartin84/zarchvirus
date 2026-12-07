/*
 * player.c - the player's ship: attitude matrices, the per-frame update
 * (controls, physics, weapons, landing and crashes, camera, the ship's
 * depth-bucket record, star dots and sea spray), the death sequence, the
 * demo autopilot and the missile launch (r2: 0x25C3-0x26DD, 0x2B1E-0x2D08,
 * 0x2F84-0x38D2).
 *
 * World axes: x and z across the map (256 x 256 cells of 100h), y DOWN
 * (gravity DS:00FA is added to vy, thrust subtracts).  The ship's attitude
 * is two binary angles, A = tilt DS:0114 (nose down positive) and B =
 * heading DS:0116; make_rot_matrix builds M = Ry(B) Rz(A) (Q15, row-major)
 * at DS:016E, whose column 0 is the nose (gun) direction and column 1 the
 * ship's "down" axis (thrust pushes along -column 1).
 *
 * The routines pass values in the scratch block as the original does where
 * other modules read them (particle spawns: S(0..4) position, S(10h..14h)
 * velocity; the stale S(0Eh) read by ship_hits_infected_feature; ...).
 */
#include "virus.h"

void read_controls(void);          /* 0x2F70, input.c (r2, not in virus.h) */

#define SU(off) ((uint16_t)S(off))      /* a scratch word read unsigned */

#define OBJECTS_DS   0x2662u            /* object records, 12h bytes each */
#define MODEL_SHIP   0xD940u            /* the player ship's model */
#define REC_MODEL    0x1CE8u            /* bucket handler: rotated model */
#define H_MISSILE    0x66E6u            /* object handler of the player's missiles */
#define TXT_GAMEOVER 0xB11D             /* "GAME OVER" (x 80h, y 60h, colour code at B121) */

enum { KEY_NOSE_DOWN, KEY_NOSE_UP, KEY_LEFT, KEY_RIGHT, KEY_THRUST, KEY_FIRE, KEY_MISSILE, KEY_PAUSE };

/* `mov bx, [binding]; cmp byte ptr [bx], 0`: the bound key is held. */
static int key_held(int k) {
    return g_key_state[(uint16_t)(g_key_bind[k] - 0x7A) & 0x7F] == 0;
}

/* sin_tab[a >> 6] (`shr bx, 5; and bx, 0FFFEh`), Q15. */
static int16_t isin(uint16_t a) { return g_sin_tab[a >> 6]; }

/* `neg` on a 16-bit value (8000h stays 8000h). */
static int16_t neg16(int16_t v) { return (int16_t)(uint16_t)(0u - (uint16_t)v); }

/* `shl` on a 16-bit value (also negative ones). */
static uint16_t shl16(int16_t v, unsigned n) { return (uint16_t)((uint16_t)v << n); }

/* `sub a, b; jns; neg`: |a - b| on 16 bits (8000h stays 8000h). */
static int16_t absdiff(int16_t a, int16_t b) {
    int16_t d = (int16_t)(uint16_t)((uint16_t)a - (uint16_t)b);
    return d < 0 ? neg16(d) : d;
}

/* `add acc, v` and the overflow flag. */
static int add_ov(int16_t *acc, int16_t v) {
    int32_t s = (int32_t)*acc + v;
    *acc = (int16_t)(uint16_t)s;
    return s < -32768 || s > 32767;
}

/* The Manhattan distance |a - b| summed over x, y, z with signed 16-bit
 * adds; 7FFFh if either add overflows (`jo`). */
static int16_t manhattan(const int16_t a[3], const int16_t b[3]) {
    int16_t d = absdiff(a[0], b[0]);
    if (add_ov(&d, absdiff(a[1], b[1]))) return 0x7FFF;
    if (add_ov(&d, absdiff(a[2], b[2]))) return 0x7FFF;
    return d;
}

/* The high byte of a matrix entry, sign-extended (`mov al, [..+1]; cbw`):
 * the direction vectors of the ship at about +-127. */
static int16_t hi8(int16_t w) { return (int8_t)(uint8_t)((uint16_t)w >> 8); }

/* An object record by its DS address (records are 12h bytes from DS:2662).
 * PORT: `% 64` only keeps a stray address inside the table; the original's
 * pointers always name a record. */
static const Object *object_at(uint16_t ds) {
    return &g_objects[(uint16_t)(ds - OBJECTS_DS) / 18u % 64u];
}

/* ------------------------------------------------------------ matrices */

/* 0x25C3: M = Ry(B) Rz(A) from A = S(2Ah), B = S(2Ch):
 *   | cA*cB  -sA*cB  sB |
 *   |  sA      cA     0 |
 *   | -cA*sB  sA*sB  cB |
 * Products by fmul (bit 0 always 0).  Leaves cos A, cos B, sin A, sin B in
 * S(2Eh), S(30h), S(32h), S(34h). */
void make_rot_matrix(int16_t m[9]) {
    int16_t cA = isin((uint16_t)(SU(0x2A) + 0x4000));
    int16_t cB = isin((uint16_t)(SU(0x2C) + 0x4000));
    int16_t sA = isin(SU(0x2A));
    int16_t sB = isin(SU(0x2C));
    S(0x2E) = cA;
    S(0x30) = cB;
    S(0x32) = sA;
    S(0x34) = sB;
    m[7] = fmul(sB, sA);
    m[0] = fmul(cB, cA);
    m[6] = neg16(fmul(sB, cA));
    m[1] = neg16(fmul(cB, sA));
    m[3] = sA;
    m[2] = sB;
    m[4] = cA;
    m[8] = cB;
    m[5] = 0;
}

/* 0x2679: the shared animation matrices, from the low byte f of the frame
 * counter: DS:015C yaw f*400h (a turn per 64 frames), DS:0126 yaw f*1000h
 * (16 frames), DS:0138 yaw f*200h with the tilt wobbling sin(f*800h)/4.
 * Leaves S(0) = f*800h. */
void update_spin_matrices(void) {
    uint16_t f8 = (uint16_t)((g_frame_count & 0xFF) << 8);   /* f << 8 */
    S(0x2A) = 0;
    S(0x2C) = (int16_t)(uint16_t)(f8 << 2);
    make_rot_matrix(g_mat_spin64);
    S(0) = (int16_t)(uint16_t)(f8 << 3);
    S(0x2C) = (int16_t)(uint16_t)(f8 << 4);
    make_rot_matrix(g_mat_spin16);
    S(0x2C) = (int16_t)(uint16_t)(f8 << 1);
    S(0x2A) = sar16(isin((uint16_t)(f8 << 3)), 2);
    make_rot_matrix(g_mat_wobble);
}

/* ---------------------------------------------------- targets, autopilot */

/* 0x2CA1: the object nearest to the ship (Manhattan distance), skipping
 * objects that have not arrived yet (y = F100h) and the player's own
 * missiles; ties go to the later record.  Returns its DS address (2662h if
 * none) and the distance in *dist (7FFFh if none); S(0..4) = ship position. */
uint16_t find_nearest_object(int16_t *dist) {
    uint16_t best_rec = OBJECTS_DS;
    int16_t best = 0x7FFF;
    S(0) = g_ship_pos[0];
    S(2) = g_ship_pos[1];
    S(4) = g_ship_pos[2];
    const int16_t ship[3] = { S(0), S(2), S(4) };
    uint16_t n = (uint16_t)g_object_count;
    for (uint16_t i = 0; i < n && i < 64; i++) {      /* PORT: i < 64, count never exceeds 40h */
        const Object *o = &g_objects[i];
        const int16_t pos[3] = { o->x, o->y, o->z };
        int16_t d = manhattan(ship, pos);
        if (best < d) continue;                        /* jl */
        if ((uint16_t)o->y == 0xF100) continue;
        if (o->handler == H_MISSILE) continue;
        best = d;
        best_rec = (uint16_t)(OBJECTS_DS + 18u * i);
    }
    if (dist) *dist = best;
    return best_rec;
}

/* 0x2B35: the demo's control reader (when DS:2B6C is set), same outputs as
 * the readers in input.c.  The first 5 frames of a life thrust straight up
 * (0x2B1E).  Then every 8th frame it picks the nearest object; it aims at
 * where that object will be 4 frames ahead relative to the ship, steers
 * with the enemies' routine f_73B5 (whose packed attitude: low byte tilt
 * / 100h, high byte heading) and decides thrust and fire from the distance
 * and the height above the ground. */
static void demo_autopilot(void) {
    if (g_demo_launch) {                               /* 0x2B1E */
        g_demo_launch--;
        S(4) = 2;
        S(0) = 0;
        S(2) = 0;
        return;
    }
    if ((g_frame_count & 7) == 0) g_demo_target = find_nearest_object(NULL);
    const Object *r = object_at(g_demo_target);
    S(0) = (int16_t)(uint16_t)(shl16(r->vx, 2) + (uint16_t)r->x - shl16(g_ship_vel[0], 2));
    g_demo_aim[0] = S(0);
    S(2) = (int16_t)(uint16_t)(shl16(r->vy, 2) + (uint16_t)r->y - shl16(g_ship_vel[1], 2));
    g_demo_aim[1] = S(2);
    S(4) = (int16_t)(uint16_t)(shl16(r->vz, 2) + (uint16_t)r->z - shl16(g_ship_vel[2], 2));
    g_demo_aim[2] = S(4);
    uint16_t type;
    S(0xE) = land_height_at((uint16_t)g_ship_pos[0], (uint16_t)g_ship_pos[2], &type);
    S(0xC) = (int16_t)g_demo_flags;
    S(0x1E) = (int16_t)g_demo_attitude;
    /* BX = 2B04h; SI = 0114h, so the steering craft's position [SI-12h..] is
     * the ship's (DS:0102), which is what ai_steer_towards uses */
    ai_steer_towards(0x0102, 0x2B04);
    S(6) = neg16((int16_t)(uint16_t)((uint16_t)g_ship_pos[1] - SU(0xE)));   /* height above ground */
    S(0) = g_ship_pos[0];
    S(2) = g_ship_pos[1];
    S(4) = g_ship_pos[2];
    const int16_t ship[3] = { S(0), S(2), S(4) };
    uint16_t d = (uint16_t)manhattan(ship, g_demo_aim);   /* compared unsigned below */
    S(4) = 2;                                          /* thrust */
    if (d >= 0x3200 && SU(6) >= 0x600) S(4) &= ~2;
    S(2) = S(0x1E);
    S(0) = (int16_t)(uint16_t)((SU(0x1E) & 0xFF) << 8);
    if (SU(0xC) & 0x800) S(4) &= ~2;                   /* f_73B5: diving */
    if (d < 0x900) S(4) |= 1;                          /* close: fire */
    if (d >= 0x2800) S(0) = 0x2000;
    if (d >= 0x5A00) { S(0) = 0x3500; S(4) |= 2; }
    if (SU(6) >= 0xC400 && d >= 0xC00) S(0) = 0x1000;
    S(6) = (int16_t)(uint16_t)(SU(6) - shl16(g_ship_vel[1], 2));
    if (S(6) <= 0x400) { S(4) |= 2; S(0) = 0x400; }    /* about to hit the ground */
    g_demo_flags = SU(0xC);
    g_demo_attitude = SU(0x1E);
}

/* ------------------------------------------------------------- weapons */

/* 0x37DE: launch a missile (the caller has taken it from DS:00FE) at the
 * object nearest to the ship.  It starts at the ship + 2 * nose, with the
 * nose vector plus the ship's velocity of the previous frame, and the ship's
 * attitude packed (high byte heading, low byte tilt).  S(0Ch..1Ch) are
 * kept (pushed around both calls); S(0..4) is left at the launch point. */
static void fire_missile(void) {
    int16_t keep[9];
    for (int i = 0; i < 9; i++) keep[i] = S(0xC + 2 * i);
    hud_redraw_all();                                  /* the missile count */
    g_missile_target = find_nearest_object(NULL);
    for (int i = 0; i < 9; i++) S(0xC + 2 * i) = keep[i];
    S(0x10) = hi8(g_ship_matrix[0]);
    S(0) = (int16_t)(uint16_t)((uint16_t)g_ship_pos[0] + shl16(S(0x10), 1));
    S(0x12) = hi8(g_ship_matrix[3]);
    S(2) = (int16_t)(uint16_t)((uint16_t)g_ship_pos[1] + shl16(S(0x12), 1));
    S(0x14) = hi8(g_ship_matrix[6]);
    S(4) = (int16_t)(uint16_t)((uint16_t)g_ship_pos[2] + shl16(S(0x14), 1));
    S(0x10) = (int16_t)(uint16_t)(SU(0x10) + (uint16_t)g_ship_vel[0]);
    S(0x12) = (int16_t)(uint16_t)(SU(0x12) + (uint16_t)g_ship_vel[1]);
    S(0x14) = (int16_t)(uint16_t)(SU(0x14) + (uint16_t)g_ship_vel[2]);
    S(0x16) = (int16_t)(uint16_t)((g_ship_heading & 0xFF00) | (g_ship_tilt >> 8));
    object_spawn_missile();
    for (int i = 0; i < 9; i++) S(0xC + 2 * i) = keep[i];
}

/* ------------------------------------------------- stars and sea spray */

/* 0x34D2: one star dot in front of the ship, flying high: S(0..4) (ship
 * position) + 8 * S(6..0Ah) (ship velocity) + rng() sar 4 per axis, then the
 * still-particle preset 0x3EBC (life 1Eh + 0..15, handler 0x431C).  Seven
 * rng() calls per dot with the spawner's. */
static void spawn_star_dot(void) {
    uint16_t ax = (uint16_t)(SU(6) << 3), bx = (uint16_t)(SU(8) << 3), cx = (uint16_t)(SU(0xA) << 3);
    S(0) = (int16_t)(uint16_t)(SU(0) + ax);
    S(2) = (int16_t)(uint16_t)(SU(2) + bx);
    S(4) = (int16_t)(uint16_t)(SU(4) + cx);
    S(0) = (int16_t)(uint16_t)(SU(0) + (uint16_t)sar16((int16_t)rng(), 4));
    S(2) = (int16_t)(uint16_t)(SU(2) + (uint16_t)sar16((int16_t)rng(), 4));
    S(4) = (int16_t)(uint16_t)(SU(4) + (uint16_t)sar16((int16_t)rng(), 4));
    spawn_exhaust();                                   /* jmp 0x3EBC */
}

/* 0x3421: S(0) = x, S(4) = z, S(6..0Ah) = velocity, S(2) = y, before each dot. */
static void star_dot_inputs(void) {
    S(0) = g_ship_pos[0];
    S(4) = g_ship_pos[2];
    S(6) = g_ship_vel[0];
    S(8) = g_ship_vel[1];
    S(0xA) = g_ship_vel[2];
    S(2) = g_ship_pos[1];
}

/* 0x3421-0x363A, the tail of player_update.  High up (y < -D00h): 2 star
 * dots, a 3rd below y = -1800h, a 4th below -2600h.  Otherwise, every
 * other frame, a point 8 frames ahead of the ship (+-400h of noise) over
 * deep water (surface type 8) throws up spray: 3 droplets (0x4DC8) or a
 * wave particle to the right or left (0x40B8 / 0x40EB). */
static void stars_or_spray(void) {
    star_dot_inputs();
    if (g_ship_pos[1] < (int16_t)0xF300) {
        spawn_star_dot();
        star_dot_inputs();
        spawn_star_dot();
        star_dot_inputs();
        if (g_ship_pos[1] >= (int16_t)0xE800) return;
        spawn_star_dot();
        star_dot_inputs();
        if (g_ship_pos[1] >= (int16_t)0xDA00) return;
        spawn_star_dot();                              /* fallen into at 0x34CD */
        return;
    }
    /* 0x357D */
    if (g_frame_count & 1) return;
    uint16_t r1 = rng(), r2 = rng();
    uint16_t cx = (uint16_t)((uint16_t)(SU(6) << 3) + SU(0));
    uint16_t dx = (uint16_t)((uint16_t)(SU(0xA) << 3) + SU(4));
    cx = (uint16_t)(cx + (uint16_t)sar16((int16_t)r1, 5));
    dx = (uint16_t)(dx + (uint16_t)sar16((int16_t)r2, 5));
    uint16_t type;
    (void)land_height_at(cx, dx, &type);
    if (type != 8) return;
    S(0) = (int16_t)cx;
    S(4) = (int16_t)dx;
    uint16_t r3 = rng();
    if (r3 >= 0xC00) splash3();                        /* jmp 0x4DC8 */
    else if (r3 & 4) spawn_wake_r();                   /* jmp 0x40B8 */
    else spawn_wake_l();                               /* jmp 0x40EB */
}

/* --------------------------------------------------------------- death */

/* 0x369A (0x3695 first lowers y by 56h for the crashes): the ship explodes
 * and the main loop is suspended for 51 frames in which objects, particles
 * and the landscape go on (the ship is gone, the camera stays); on the
 * last life "GAME OVER" fades in from frame 10h.  Holding the pause key
 * (keyboard mode) skips the animation.  Then the next life (`jmp 0x01A0`)
 * or the game over: a new landscape and wave behind the high-score screen
 * (`jmp 0x7A52`).  The original drops player_update's return address. */
static Flow ship_destroyed(void) {
    g_player_hit = 0;
    g_ship_airborne = 0xFF;
    g_ship_terrain_hit = 0;
    g_player_dead = 0xFF;
    g_fuel = 0;
    S(0) = g_ship_pos[0];
    S(2) = g_ship_pos[1];
    S(4) = g_ship_pos[2];
    explosion_object();
    g_death_frame = 0;
    do {
        if (g_ctrl_mode == 0 && key_held(KEY_PAUSE)) break;   /* 0x36D2 */
        update_spin_matrices();
        objects_update();
        particles_update();
        clear_view();
        render_landscape();
        reset_depth_buckets();
        score_update();
        int flip = 1;
        if (g_lives == 1) {
            uint16_t n = g_death_frame;
            if (n == 0x32) flip = 0;                   /* the last frame is not shown */
            else if ((int16_t)n >= 0x10) {
                if (n < 0x14) TXT(0xB121)[0] = g_fade_codes[n - 0x10];   /* colour code 04, 0E, 06, 0F */
                print_string(TXT(TXT_GAMEOVER));
            }
        }
        if (flip) video_flip_page();
        g_frame_count++;
        g_death_frame++;
    } while ((int16_t)g_death_frame <= 0x32);
    g_lives--;
    hud_redraw_all();
    kbd_install();
    if (g_lives != 0) {
        if (g_ctrl_mode != 0) kbd_restore();
        return FLOW_START_LIFE;
    }
    print_string(TXT(TXT_GAMEOVER));
    S(0) = 0;
    build_maps();
    S(0) = 0;
    g_wave = 0;
    wave_spawn();
    g_draw_page ^= 0x200;
    (void)wait_release_then_prompt();
    g_draw_page ^= 0x200;
    return game_over_high_scores();
}

/* 0x3695: crashes (the ground, too fast a landing, an object) count from the
 * ship's bottom: y -= 56h first. */
static Flow ship_crashed(void) {
    g_ship_pos[1] = (int16_t)(uint16_t)((uint16_t)g_ship_pos[1] - 0x56);
    return ship_destroyed();
}

/* ---------------------------------------------------------- the frame */

/* 0x363B: on the pad with the engine off.  A control target away from zero
 * (by 19h or more) resets the keyboard tilt (and recentres the mouse); fuel
 * +19h per frame while it stays <= 1000h; the ship is held at y = 3CAh with
 * vy = -gravity and its attitude frozen. */
static void landed(void) {
    S(0) = (int16_t)(uint16_t)(SU(0) + 0x19);
    int recentre = SU(0) >= 0x32;
    if (!recentre) {
        S(2) = (int16_t)(uint16_t)(SU(2) + 0x19);
        recentre = SU(2) >= 0x32;
    }
    if (recentre) {
        g_kbd_tilt = 0;
        if (g_ctrl_mode == 2) mouse_set_pos(0x3F, 0x3F);
    }
    int16_t f = (int16_t)(g_fuel + 0x19);
    if (f <= 0x1000) g_fuel = f;
    g_ship_pos[1] = 0x3CA;
    g_ship_vel[1] = neg16(g_gravity);
    S(0x2A) = (int16_t)g_ship_tilt;
    S(0x2C) = (int16_t)g_ship_heading;
}

/* 0x2FB4: flying: each angle closes half its distance to the control target
 * per frame (B the short way round).  The step is limited to 1400h only
 * when the angle is above its target: the clamp for the other direction
 * (0x2FD5 / 0x2FF6) is dead code (`jae` on a negative difference). */
static uint16_t steer_angle(uint16_t angle, uint16_t target) {
    int16_t d = (int16_t)(uint16_t)(angle - target);
    if (d >= 0 && (uint16_t)d >= 0x2800) d = 0x2800;
    return (uint16_t)(angle - (uint16_t)sar16(d, 1));
}

static void steer_attitude(void) {
    S(8) = (int16_t)g_ship_heading;
    S(6) = (int16_t)steer_angle(g_ship_tilt, SU(0));
    S(8) = (int16_t)steer_angle(SU(8), SU(2));
    g_ship_tilt = SU(6);
    S(0x2A) = S(6);
    g_ship_heading = SU(8);
    S(0x2C) = S(8);
}

/* 0x305E: the engine: fuel -3 (none left: no thrust), v' -= column 1 / 8,
 * and five exhaust particles from the ship + v'/2 moving along column 1
 * + v'/2 (preset 0x3ED7: +-16 noise, life 6..9, handler 0x4AA5).  S(0..4)
 * and S(10h..14h) are restored around the first four spawns only. */
static void thrust(void) {
    int16_t f = (int16_t)(uint16_t)((uint16_t)g_fuel - 3);
    if (f < 0) { g_fuel = 0; return; }
    g_fuel = f;
    esnd_engine();                                     /* port: enhanced sound */
    S(0x10) = hi8(g_ship_matrix[1]);
    S(6) = (int16_t)(uint16_t)(SU(6) - (uint16_t)sar16(S(0x10), 3));
    S(0x12) = hi8(g_ship_matrix[4]);
    S(8) = (int16_t)(uint16_t)(SU(8) - (uint16_t)sar16(S(0x12), 3));
    S(0x14) = hi8(g_ship_matrix[7]);
    S(0xA) = (int16_t)(uint16_t)(SU(0xA) - (uint16_t)sar16(S(0x14), 3));
    S(0) = g_ship_pos[0];
    S(2) = g_ship_pos[1];
    S(4) = g_ship_pos[2];
    int16_t v6 = S(6), v8 = S(8), vA = S(0xA);        /* the presets overwrite S(6), S(8) */
    uint16_t bx = (uint16_t)sar16(S(6), 1), cx = (uint16_t)sar16(S(8), 1), dx = (uint16_t)sar16(S(0xA), 1);
    S(0x10) = (int16_t)(uint16_t)(SU(0x10) + bx);
    S(0x12) = (int16_t)(uint16_t)(SU(0x12) + cx);
    S(0x14) = (int16_t)(uint16_t)(SU(0x14) + dx);
    S(0) = (int16_t)(uint16_t)(SU(0) + bx);
    S(2) = (int16_t)(uint16_t)(SU(2) + cx);
    S(4) = (int16_t)(uint16_t)(SU(4) + dx);
    for (int i = 0; i < 4; i++) {
        int16_t p0 = S(0), p2 = S(2), p4 = S(4), q0 = S(0x10), q2 = S(0x12), q4 = S(0x14);
        spawn_spark_vel();
        S(0x14) = q4; S(0x12) = q2; S(0x10) = q0; S(4) = p4; S(2) = p2; S(0) = p0;
    }
    spawn_spark_vel();
    S(0xA) = vA; S(8) = v8; S(6) = v6;
}

/* 0x31D3: the gun, every frame while held: fuel -1 (none left: no shot),
 * the gun sound, score -1, one bullet from the ship + nose moving at
 * nose + v' (preset f_42E6). */
static void fire_gun(void) {
    int16_t f = (int16_t)(uint16_t)((uint16_t)g_fuel - 1);
    if (f < 0) { g_fuel = 0; return; }
    g_fuel = f;
    sfx_gun();                                      /* 0x8D7F */
    esnd_event(ES_GUN, 0, 0, 0, 0);                 /* port: enhanced sound */
    g_score--;
    int16_t v6 = S(6), v8 = S(8), vA = S(0xA);
    S(0x10) = hi8(g_ship_matrix[0]);
    S(0x12) = hi8(g_ship_matrix[3]);
    S(0x14) = hi8(g_ship_matrix[6]);
    S(0) = (int16_t)(uint16_t)((uint16_t)g_ship_pos[0] + SU(0x10));
    S(2) = (int16_t)(uint16_t)((uint16_t)g_ship_pos[1] + SU(0x12));
    S(4) = (int16_t)(uint16_t)((uint16_t)g_ship_pos[2] + SU(0x14));
    S(0x10) = (int16_t)(uint16_t)(SU(0x10) + SU(6));
    S(0x12) = (int16_t)(uint16_t)(SU(0x12) + SU(8));
    S(0x14) = (int16_t)(uint16_t)(SU(0x14) + SU(0xA));
    spawn_player_shot();
    S(0xA) = vA; S(8) = v8; S(6) = v6;
}

/* 0x325F: the missile.  Keyboard: on the press of the key (latch DS:2B6F;
 * pressing it with no missile left clears the latch).  Mouse / joystick:
 * whenever the main loop has read an 'M' or 'm' (no latch). */
static void missile_control(void) {
    if (g_ctrl_mode != 0) {
        if (g_dos_key != 'M' && g_dos_key != 'm') return;
    } else {
        if (!key_held(KEY_MISSILE)) { g_missile_latch = 0; return; }
        if (g_missile_latch) return;
    }
    if (g_missiles == 0) { g_missile_latch = 0; return; }   /* 0x32B0 */
    g_missiles--;
    int16_t v6 = S(6), v8 = S(8), vA = S(0xA);
    fire_missile();
    S(0xA) = vA; S(8) = v8; S(6) = v6;
    g_missile_latch = 0xFF;
}

/* 0x3780: the ship's bottom is at or below the ground, falling at most 28h:
 * a landing if |vx| + |vz| + vy <= 28h (signed sum) on the pad proper
 * (x, z < 800h unsigned; the pad's surface reaches 900h); 0 = crash.  Leaves
 * S(0Ch) = |vx|, S(0Ah) = |vz|. */
static int touch_down(void) {
    S(0xC) = g_ship_vel[0] < 0 ? neg16(g_ship_vel[0]) : g_ship_vel[0];
    S(0xA) = g_ship_vel[2] < 0 ? neg16(g_ship_vel[2]) : g_ship_vel[2];
    int16_t s = (int16_t)(uint16_t)(SU(0xA) + SU(8) + SU(0xC));
    if (s > 0x28) return 0;
    if ((uint16_t)g_ship_pos[0] >= 0x800) return 0;
    if ((uint16_t)g_ship_pos[2] >= 0x800) return 0;
    g_ship_pos[1] = 0x3CA;
    g_ship_vel[0] = 0;
    g_ship_vel[1] = 0;
    g_ship_vel[2] = 0;
    g_ship_airborne = 0;
    return 1;
}

/* 0x3382: the camera follows the ship 0E00h behind it along z, at y + 100h
 * but never below y = 200h; S(0..4) and DS:010E = the ship relative to it
 * (from S(0..4), which the landing leaves unpinned).  The ship's 28-byte
 * record {1CE8h, model D940h, M, position} goes into its depth bucket
 * (always bucket 5) if there is room. */
static void place_camera_and_ship(void) {
    int16_t cx = g_ship_pos[0];
    int16_t cy = g_ship_pos[1] < 0x100 ? (int16_t)(g_ship_pos[1] + 0x100) : 0x200;
    int16_t cz = g_ship_pos[2];
    g_cam[0] = cx;
    g_cam[1] = cy;
    g_cam[2] = cz;
    S(0) = (int16_t)(uint16_t)(SU(0) - (uint16_t)cx);
    S(2) = (int16_t)(uint16_t)(SU(2) - (uint16_t)cy);
    S(4) = (int16_t)(uint16_t)(SU(4) - (uint16_t)cz);
    S(4) = (int16_t)(uint16_t)(SU(4) + 0xE00);
    g_ship_rel[0] = S(0);
    g_ship_rel[1] = S(2);
    g_ship_rel[2] = S(4);
    /* bucket = ((z - 900h) sar 6) & ~3, out of range: 0 if negative, else 24h */
    int16_t b = (int16_t)(uint16_t)((uint16_t)sar16((int16_t)(uint16_t)(SU(4) - 0x900), 6) & 0xFFFC);
    if ((uint16_t)b >= 0x28) b = b < 0 ? 0 : 0x24;
    interp_producer_ship();                                /* port: in-between pictures */
    uint8_t *p = bucket_reserve((uint16_t)b, 0x1C);
    if (!p) return;
    p = rec_put(p, REC_MODEL);
    p = rec_put(p, MODEL_SHIP);
    for (int i = 0; i < 9; i++) p = rec_put(p, (uint16_t)g_ship_matrix[i]);
    p = rec_put(p, SU(0));
    p = rec_put(p, SU(2));
    (void)rec_put(p, SU(4));
}

/* 0x2F84: the player's frame, between particles_update and the drawing.
 * Returns FLOW_CONTINUE, or where the death sequence leads (the next life
 * or the game over). */
Flow player_update(void) {
    if (g_demo_mode) demo_autopilot();
    else read_controls();
    if (g_ship_pos[1] < (int16_t)0xC900) S(4) &= ~2;  /* the ceiling: no thrust above y = -3700h */
    g_ship_buttons = (uint8_t)S(4);
    if (!(g_ship_buttons & 2) && g_ship_airborne == 0) {
        landed();                                      /* 0x363B, back at 0x3016 */
    } else {
        g_ship_airborne = 0xFF;
        steer_attitude();
    }
    make_rot_matrix(g_ship_matrix);                    /* 0x3016 */

    /* 0x301C: drag, v' = v - v sar 6, in S(6..0Ah) */
    S(6) = (int16_t)(uint16_t)((uint16_t)g_ship_vel[0] - (uint16_t)sar16(g_ship_vel[0], 6));
    S(8) = (int16_t)(uint16_t)((uint16_t)g_ship_vel[1] - (uint16_t)sar16(g_ship_vel[1], 6));
    S(0xA) = (int16_t)(uint16_t)((uint16_t)g_ship_vel[2] - (uint16_t)sar16(g_ship_vel[2], 6));
    if (g_ship_buttons & 2) thrust();
    if (g_ship_buttons & 1) fire_gun();
    missile_control();

    /* 0x32B5: move by v' (before gravity), then v = v' + gravity */
    g_ship_pos[0] = (int16_t)(uint16_t)((uint16_t)g_ship_pos[0] + SU(6));
    S(0) = g_ship_pos[0];
    g_ship_pos[1] = (int16_t)(uint16_t)((uint16_t)g_ship_pos[1] + SU(8));
    S(2) = g_ship_pos[1];
    g_ship_pos[2] = (int16_t)(uint16_t)((uint16_t)g_ship_pos[2] + SU(0xA));
    S(4) = g_ship_pos[2];
    S(8) = (int16_t)(uint16_t)(SU(8) + (uint16_t)g_gravity);
    g_ship_vel[0] = S(6);
    g_ship_vel[1] = S(8);
    g_ship_vel[2] = S(0xA);

    /* 0x32F5: collisions */
    uint16_t type;
    int16_t h = land_height_at(SU(0), SU(4), &type);
    if (g_player_hit) return ship_destroyed();        /* hit by an object or shot (DS:2B72) */
    if (g_ship_terrain_hit) return ship_crashed();    /* a vertex under the terrain when drawn */
    int16_t d = (int16_t)(uint16_t)((uint16_t)h - 0x56 - (uint16_t)g_ship_pos[1]);
    if (d < 0) {                                       /* the ship's bottom at or below the ground */
        if (S(8) > 0x28) return ship_crashed();
        if (!touch_down()) return ship_crashed();
    } else if (d <= 0x170) {
        /* 0x3328: low over a map cell (rounded to the nearest grid vertex)
         * holding an object not yet hit: fatal; it is marked hit (bit 4). */
        uint16_t cell = (uint16_t)(((uint16_t)(SU(4) + 0x80) & 0xFF00) | ((uint16_t)(SU(0) + 0x80) >> 8));
        uint8_t o = g_omap[cell];
        if ((o & 0x1F) && !(o & 0x10)) {
            if ((o & 0x0F) == 0x0B) scanner_blank_block();
            S(2) = g_ship_pos[1];
            g_omap[cell] |= 0x10;
            if (g_omap[cell] & 0x20) {
                /* reads S(0Eh), which nothing here sets: whatever the
                 * particle loop or the autopilot left there */
                ship_hits_infected_feature();
                return ship_destroyed();
            }
            return ship_crashed();
        }
    }
    place_camera_and_ship();
    stars_or_spray();
    return FLOW_CONTINUE;
}
