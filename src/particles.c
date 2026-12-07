/*
 * particles.c - the particle system: the spawn core (0x3DAD/0x3DB3/0x3DBF),
 * the spawn presets (0x3EAF..0x4317), the infection helpers that spawn
 * (0x416C, 0x46A0, 0x47CD), the explosions (0x4DE4) and the per-frame
 * particle loop (0x4EB6) with every particle handler and its shared tails
 * (0x431C..0x4DE3, 0x4F15..0x5177), and blast_alert_objects (0x5178).
 *
 * A particle is a 16-byte record of the list DS:0474 (g_particles, packed;
 * g_particles_end is the DS address one past the last one).  Its handler
 * field keeps the original's code address; particles_update dispatches on
 * it.  Handlers never change it: a particle keeps its type until deleted.
 *
 * The original passes nearly everything through the scratch block (S()):
 * the spawners take their position in S(0..4), base velocity in
 * S(0x10..0x14) and parameters in S(6), S(8), S(0x16), S(0x18), and add the
 * random jitter to S(0..4) and S(0x10..0x14) in place, so that bursts of
 * spawns without re-initialisation random-walk.  The particle loop keeps its
 * index in S(0xE) and the view window in S(0x10..0x14); the handlers save
 * those around the spawners.  All of that is kept, since the scratch block
 * is compared with the original.
 *
 * Projection: particles are projected here (0x4F15, 0x4FA2: perspective
 * divide, eye 0E00h behind the view point, centre (160, 70)) and handed to
 * the depth buckets as 6-byte dot records {routine, sx, sy} (the routines
 * 0x38D3.. are drawn by the landscape module); model particles go to the
 * buckets as 0x1CE8 model records (projected by models.c).
 */
#include "virus.h"
#include "render.h"


#define PARTICLES_DS 0x0474u

/* particle handler addresses (Particle.handler) */
enum {
    PH_EXHAUST = 0x431C, PH_BOMB = 0x435B, PH_SPORE = 0x43FF, PH_EMBER = 0x4457,
    PH_DROPLET = 0x4492, PH_PLAYER_SHOT = 0x44EC, PH_ENEMY_SHOT = 0x498F, PH_SPARK = 0x4AA5,
    PH_WAKE_R = 0x4B0F, PH_WAKE_L = 0x4B92, PH_SCORE_POPUP = 0x4C12, PH_DEBRIS = 0x4C66,
    PH_HULL_CHUNK = 0x4CD2,
};

/* bucket draw routines (landscape module) */
#define DOT_SHADOW  0x38D3u           /* colour 0 */
#define DOT_WHITE   0x392Au           /* colour 15 */
#define DOT_CYAN    0x3A65u           /* colour 3 */
#define DRAW_POPUP  0x568Au           /* bucket_draw_score_popup */
#define DRAW_MODEL  0x1CE8u

#define SPORE_VY    ((int16_t)-0x2A)  /* FFD6h: every spore burst sets S(0x12) to it */

static Particle *particle_at(uint16_t ds) { return &g_particles[(uint16_t)(ds - PARTICLES_DS) >> 4]; }

/* `cmp a, b` followed by js/jns: the sign of the 16-bit difference (not a
 * signed comparison). */
static int16_t diff16(int16_t a, int16_t b) { return (int16_t)(uint16_t)((uint16_t)a - (uint16_t)b); }
static int16_t neg16(int16_t v) { return (int16_t)(uint16_t)(0u - (uint16_t)v); }

/* |a - b| as the original computes it (`sub; jns; neg`, 8000h stays). */
static uint16_t absdiff(int16_t a, int16_t b) {
    uint16_t d = (uint16_t)((uint16_t)a - (uint16_t)b);
    return (int16_t)d < 0 ? (uint16_t)(0u - d) : d;
}

/* `add dx, ax; jo`: 1 on signed overflow. */
static int add_overflows(uint16_t *acc, uint16_t v) {
    int32_t s = (int32_t)(int16_t)*acc + (int16_t)v;
    *acc = (uint16_t)(*acc + v);
    return s < -0x8000 || s > 0x7FFF;
}

/* The inline Manhattan distance to the ship (0x411E, 0x4394, 0x4641, 0x475D,
 * 0x4866), 7FFFh when a sum overflows; compared unsigned by every user. */
static uint16_t dist_to_ship(void) {
    uint16_t d = absdiff(S(0), g_ship_pos[0]);
    if (add_overflows(&d, absdiff(S(2), g_ship_pos[1]))) return 0x7FFF;
    if (add_overflows(&d, absdiff(S(4), g_ship_pos[2]))) return 0x7FFF;
    return d;
}

/* The object-map cell of (x, z) rounded to the nearest cell (0x458A, 0x4A4E). */
static uint16_t map_cell(int16_t x, int16_t z) {
    return (uint16_t)(((uint16_t)(z + 0x80) & 0xFF00u) | ((uint16_t)(x + 0x80) >> 8));
}

/* A hit on the ship by a bomb or an enemy shot (0x43C7, 0x49FC): fuel - 333h;
 * when it borrows, the player is killed and the fuel is 0. */
static void ship_hit(void) {
    uint16_t f = (uint16_t)g_fuel;
    if (f < 0x333) {
        g_player_hit = 0xFF;
        f = 0;
    } else {
        f = (uint16_t)(f - 0x333);
    }
    g_fuel = (int16_t)f;
}

/* `mov word [0Ah], n; l: call fn; dec word [0Ah]; jnz l`: the explosion
 * loops count in S(0xA), which the spawners leave alone. */
static void repeat(int16_t n, void (*fn)(void)) {
    S(0xA) = n;
    do fn(); while (--S(0xA) != 0);
}

/* 0x467A, 0x4704, 0x47A7, 0x48AA: n spores (or direct infections when far
 * from the ship) around S(0..4), each starting with vy = -2Ah. */
static void spore_burst(int16_t n) {
    S(0xA) = n;
    do {
        S(0x12) = SPORE_VY;
        spawn_spore();
    } while (--S(0xA) != 0);
}

/* ================================================================ spawning */

/* 0x3DAD: no base velocity. */
void spawn_particle_still(void) {
    S(0x12) = 0;
    spawn_particle_vy();
}

/* 0x3DB3: base velocity (0, S(0x12), 0). */
void spawn_particle_vy(void) {
    S(0x10) = 0;
    S(0x14) = 0;
    spawn_particle();
}

/* 0x3DBF: the spawn core.  Per axis j = rng() >> S(6) (arithmetic; a shift
 * of 10h gives 0 or -1) is added to the base velocity and to the position;
 * with a life shift S(8) != 0, life += (rng() & FFh) >> S(8).  The random
 * numbers are drawn and the scratch words changed even when the list is
 * full (350). */
void spawn_particle(void) {
    unsigned sh = (uint8_t)S(6);
    int16_t j;
    j = sar16((int16_t)rng(), sh);
    S(0x10) = (int16_t)(S(0x10) + j);
    S(0) = (int16_t)(S(0) + j);
    j = sar16((int16_t)rng(), sh);
    S(0x12) = (int16_t)(S(0x12) + j);
    S(2) = (int16_t)(S(2) + j);
    j = sar16((int16_t)rng(), sh);
    S(0x14) = (int16_t)(S(0x14) + j);
    S(4) = (int16_t)(S(4) + j);
    unsigned ls = (uint8_t)S(8);
    if (ls != 0) {
        uint8_t r = (uint8_t)rng();                         /* shr al, cl; cbw */
        S(0x16) = (int16_t)(S(0x16) + (int8_t)(ls < 8 ? r >> ls : 0));
    }
    if (g_particle_count >= 0x15E) return;
    g_particle_count++;
    Particle *p = particle_at(g_particles_end);
    interp_particle_new((int)(p - g_particles));           /* port: in-between pictures */
    p->x = S(0);
    p->y = S(2);
    p->z = S(4);
    p->vx = S(0x10);
    p->vy = S(0x12);
    p->vz = S(0x14);
    p->life = S(0x16);
    p->handler = (uint16_t)S(0x18);
    g_particles_end = (uint16_t)(g_particles_end + 16);
}

/* 0x3EAF (from new_game) */
void particles_reset(void) {
    g_particle_count = 0;
    g_particles_end = PARTICLES_DS;
}

/* Spawn parameters: S(6) velocity jitter shift, S(0x16) life, S(8) life
 * jitter shift, S(0x18) handler. */
static void preset(int16_t vshift, int16_t life, int16_t lshift, uint16_t handler) {
    S(6) = vshift;
    S(0x16) = life;
    S(8) = lshift;
    S(0x18) = (int16_t)handler;
}

/* 0x3EBC: exhaust puff (ship thrust, `jmp` from 0x3579). */
void spawn_exhaust(void) {
    preset(0x10, 0x1E, 4, PH_EXHAUST);
    spawn_particle_still();
}

/* 0x3ED7: spark with the caller's base velocity S(0x10..0x14). */
void spawn_spark_vel(void) {
    preset(0xB, 6, 6, PH_SPARK);
    spawn_particle();
}

/* 0x3EF2: water droplet (the splashes set S(2) = 558h first). */
void spawn_droplet(void) {
    preset(0xB, 0x28, 0, PH_DROPLET);
    S(0x12) = -5;
    spawn_particle_vy();
}

/* 0x3F13: spark at rest. */
void spawn_spark(void) {
    preset(8, 6, 6, PH_SPARK);
    spawn_particle_still();
}

/* 0x3F2E: debris; the short-lived kind when more than 132h particles live. */
void spawn_debris(void) {
    if (g_particle_count > 0x132) {
        spawn_debris_short();
        return;
    }
    preset(0xA, 0xF, 2, PH_DEBRIS);
    S(0x12) = -10;
    spawn_particle_vy();
}

/* 0x3F57 */
void spawn_debris_short(void) {
    preset(0xA, 0xC, 4, PH_DEBRIS);
    S(0x12) = -10;
    spawn_particle_vy();
}

/* 0x3F78: explosion ember; the fewer live particles, the longer the random
 * part of its life. */
void spawn_ember(void) {
    int16_t ls = g_particle_count <= 0xAF ? 1 : g_particle_count <= 0x106 ? 2
               : g_particle_count <= 0x132 ? 3 : 4;
    preset(0xD, 0xA, ls, PH_EMBER);
    S(0x12) = -8;
    spawn_particle_vy();
}

/* 0x40B8: water spray to the right (ship over water, `jmp` from 0x3635). */
void spawn_wake_r(void) {
    S(2) = 0x558;
    preset(0xB, 0x64, 2, PH_WAKE_R);
    S(0x10) = 0x3C;
    S(0x12) = -0x14;
    S(0x14) = 0;
    spawn_particle();
}

/* 0x40EB: water spray to the left (`jmp` from 0x3638). */
void spawn_wake_l(void) {
    S(2) = 0x558;
    preset(0xB, 0x64, 2, PH_WAKE_L);
    S(0x10) = -0x3C;
    S(0x12) = -0x14;
    S(0x14) = 0;
    spawn_particle();
}

/* 0x411E: a virus spore at S(0..4) with base vy S(0x12); further than 2300h
 * from the ship the spot is infected directly instead (0x416C). */
void spawn_spore(void) {
    if (dist_to_ship() > 0x2300) {
        infect_random_near();
        return;
    }
    preset(0xA, 0x80, 0, PH_SPORE);
    spawn_particle_vy();
}

/* 0x416C: move S(0), S(4) by rng() >> 4 each (+-800h; the offsets stay, so
 * repeated calls random-walk) and infect that cell. */
void infect_random_near(void) {
    int16_t r1 = (int16_t)rng();
    int16_t r2 = (int16_t)rng();
    S(0) = (int16_t)(S(0) + sar16(r1, 4));
    S(4) = (int16_t)(S(4) + sar16(r2, 4));
    infect_cell();                     /* the original pushes/pops S(0), S(4): unchanged by it */
}

/* 0x41D6: tumbling hull chunk (a model particle). */
void spawn_hull_chunk(void) {
    preset(0xA, 0x1E, 3, PH_HULL_CHUNK);
    S(0x12) = -10;
    spawn_particle_vy();
}

/* 0x41F7: an enemy's bomb (a model particle). */
void spawn_bomb(void) {
    preset(0xD, 0xFA, 0, PH_BOMB);
    S(0x12) = 0x30;
    spawn_particle_vy();
}

/* 0x42E6: the player's shot, with the caller's velocity. */
void spawn_player_shot(void) {
    preset(0xE, 0x16, 0, PH_PLAYER_SHOT);
    spawn_particle();
}

/* 0x4301: an enemy shot, with the caller's velocity. */
void spawn_enemy_shot(void) {
    preset(0xE, 0x16, 0, PH_ENEMY_SHOT);
    spawn_particle();
}

/* =================================================== explosions, infection */

/* 0x46A0: the ship touched an infected feature (from 0x336F).  The feature
 * type is taken from S(0xE), which its caller does not set (it has the type
 * in AL): whatever the previous routines left there (quirk kept).  Types
 * 0..3: +40 points, a popup, 47h spores, objects alerted. */
void ship_hits_infected_feature(void) {
    S(0xE) &= 0xF;
    if (S(0xE) >= 4) return;
    int16_t save[15];
    for (int i = 0; i < 15; i++) save[i] = S(2 * i);    /* S(0..0x1C) */
    score_popup_spawn(0, 0x28);
    g_score += 0x28;
    spore_burst(0x47);
    blast_alert_objects();
    for (int i = 0; i < 15; i++) S(2 * i) = save[i];
}

/* 0x47CD: infect 21 spots random-walking from S(0), S(4) (an object's
 * dying act, from 0x6A91).  S(0..0x1A) are preserved. */
void infect_scatter(void) {
    int16_t save[14];
    for (int i = 0; i < 14; i++) save[i] = S(2 * i);    /* S(0..0x1A) */
    S(0xA) = 0x15;
    do {
        S(0x12) = SPORE_VY;            /* set, but unused by 0x416C */
        infect_random_near();
    } while (--S(0xA) != 0);
    for (int i = 0; i < 14; i++) S(2 * i) = save[i];
}

/* 0x4DC8: three droplets at S(0), S(4) on the water surface (the ship's
 * spray, `jmp` from 0x362D).  Nothing is saved. */
void splash3(void) {
    for (int i = 0; i < 3; i++) {
        S(2) = 0x558;
        spawn_droplet();
    }
}

/* 0x4DE4: an exploding ship or object at S(0..4): two hull chunks, embers,
 * debris and sparks, and the explosion sound.  The debris random-walks the
 * centre; it is reset to the saved one before the short-lived debris.  All
 * of S(0..0x1C) is preserved. */
void explosion_object(void) {
    int16_t save[15];
    for (int i = 0; i < 15; i++) save[i] = S(2 * i);
    spawn_hull_chunk();
    spawn_hull_chunk();
    repeat(0x1F, spawn_ember);
    repeat(0x29, spawn_debris);
    S(0xA) = 0x11;
    S(0) = save[0];
    S(2) = save[1];
    S(4) = save[2];
    do spawn_debris_short(); while (--S(0xA) != 0);
    repeat(0x15, spawn_spark);
    sfx_explosion();
    esnd_event(ES_EXPLODE, 1, save[0], save[1], save[2]);   /* port: enhanced sound */
    for (int i = 0; i < 15; i++) S(2 * i) = save[i];
}

/* 0x5178: objects flagged blast-sensitive (state bit 14) within 800h of the
 * blast at S(0..4) on every axis lose the flag and switch to the handler
 * 0x657C.  Counts in S(0xE). */
void blast_alert_objects(void) {
    uint16_t n = (uint16_t)g_object_count;
    if (n == 0) return;
    S(0xE) = (int16_t)n;
    Object *o = g_objects;
    do {
        if ((o->state & 0x4000)
            && (uint16_t)(o->x - S(0) + 0x800) < 0x1000
            && (uint16_t)(o->y - S(2) + 0x800) < 0x1000
            && (uint16_t)(o->z - S(4) + 0x800) < 0x1000) {
            o->state &= 0xBFFF;
            o->handler = 0x657C;
        }
        o++;
    } while (--S(0xE) != 0);
}

/* ============================================================ particle loop */

/* How a handler ends: the shared tail it jumps to. */
typedef enum {
    T_POINT,                           /* 0x4F15 */
    T_SHADOW,                          /* 0x4FA2 */
    T_MODEL,                           /* 0x506E */
    T_DELETE,                          /* 0x5110 */
} Tail;

/* What the tails that spawn push around the spawners: the loop index and
 * the view window (and SI, the record). */
typedef struct { int16_t e, v0, v1, v2; } LoopSave;
static LoopSave loop_save(void) { LoopSave s = { S(0xE), S(0x10), S(0x12), S(0x14) }; return s; }
static void loop_restore(LoopSave s) { S(0xE) = s.e; S(0x10) = s.v0; S(0x12) = s.v1; S(0x14) = s.v2; }

/* "store all": the record takes the new position, the velocity (vy given)
 * and the decremented life. */
static void store_all(Particle *p, int16_t vy) {
    p->x = S(0);
    p->y = S(2);
    p->z = S(4);
    p->vx = S(6);
    p->vy = vy;
    p->vz = S(0xA);
    p->life = S(0xC);
}

/* The bounce of sparks, debris and hull chunks (0x4AFD, 0x4CC0, 0x4D1E):
 * back on the ground, vy reversed, every component halved. */
static void bounce(Particle *p, int16_t ground) {
    p->y = ground;
    p->vy = neg16(p->vy);
    p->vz = sar16(p->vz, 1);
    p->vy = sar16(p->vy, 1);
    p->vx = sar16(p->vx, 1);
}

static int16_t gravity_vy(void) { return (int16_t)(S(8) + g_gravity); }

/* ---------------------------------------------------- tails that spawn */

/* 0x4D4E: three droplets on the water, then delete. */
static Tail tail_splash3(void) {
    LoopSave s = loop_save();
    for (int i = 0; i < 3; i++) {
        S(2) = 0x558;
        spawn_droplet();
    }
    loop_restore(s);
    return T_DELETE;
}

/* 0x4D8E: sixteen droplets on the water, then delete. */
static Tail tail_splash16(void) {
    LoopSave s = loop_save();
    S(0xA) = 0x10;
    do {
        S(2) = 0x558;
        spawn_droplet();
    } while (--S(0xA) != 0);
    loop_restore(s);
    return T_DELETE;
}

/* 0x45DC: a small explosion at S(0..4), then delete. */
static Tail tail_explode_small(void) {
    LoopSave s = loop_save();
    spawn_ember();
    spawn_debris_short();
    spawn_debris_short();
    spawn_debris_short();
    spawn_debris_short();
    spawn_spark();
    spawn_spark();
    loop_restore(s);
    return T_DELETE;
}

/* 0x492B: a big explosion at S(0..4) with sound, then delete. */
static Tail tail_explode_big(void) {
    esnd_event(ES_EXPLODE, 1, S(0), S(2), S(4));          /* port: enhanced sound (with 0x492B's) */
    LoopSave s = loop_save();
    repeat(0xB, spawn_ember);
    repeat(0xD, spawn_debris);
    repeat(0xD, spawn_debris_short);
    repeat(0x11, spawn_spark);
    sfx_explosion();
    loop_restore(s);
    return T_DELETE;
}

/* 0x4855: a bomb going off at S(0..4): 33h spores (1Fh when near the ship
 * and more than AFh particles live; the explosion is heard only near the
 * ship), then delete. */
static Tail tail_bomb_explode(void) {
    LoopSave s = loop_save();
    int16_t n = 0x33;
    if (dist_to_ship() <= 0x2300) {
        sfx_explosion();
        esnd_event(ES_BOMB, 1, S(0), S(2), S(4));         /* port: enhanced sound */
        if (g_particle_count > 0xAF) n = 0x1F;
    }
    spore_burst(n);
    loop_restore(s);
    return T_DELETE;
}

/* 0x4674: the end of an infected feature hit: 47h spores, the objects
 * near alerted; restores what its entry (0x461F, 0x48ED) saved. */
static Tail infected_blast(LoopSave s) {
    spore_burst(0x47);
    blast_alert_objects();
    loop_restore(s);
    return T_DELETE;
}

/* 0x48D5: a shot destroyed an intact feature of type t (map cell `cell`,
 * destroyed bit already set).  Type 0Bh blacks out its scanner block,
 * type 0Ch (the sea object) is removed for 1000 points and an infected
 * blast; everything else (and 0Bh) explodes.
 *
 * by_enemy: reached from ph_enemy_shot, which has the segment registers
 * swapped (DX = the old ES, BP = 1919h, where ph_player_shot has DX = 1919h,
 * BP = the old ES): the `and es:[bx], 0E0h` of type 0Ch then clears bits of
 * DS:cell instead of the map byte and leaves ES = 1919h for the rest of the
 * frame.  PORT: the map byte is left alone as in the original (it keeps
 * type 0Ch and the destroyed bit); the stray write into the data segment
 * and the wrong ES (with which the original goes on to store the positions
 * of the remaining particles of the frame into map cells 0..5 and the
 * model records into the map) are not reproduced. */
static Tail feature_hit(uint8_t t, uint16_t cell, int by_enemy) {
    t &= 0xF;
    if (t == 0xB) {
        scanner_blank_block();
        return tail_explode_big();
    }
    if (t != 0xC) return tail_explode_big();
    if (!by_enemy) g_omap[cell] &= 0xE0;
    LoopSave s = loop_save();
    g_score += 1000;
    score_popup_spawn(0, 1000);
    sfx_explosion();
    esnd_event(ES_EXPLODE, 1, S(0), S(2), S(4));          /* port: enhanced sound */
    return infected_blast(s);
}

/* ------------------------------------------------------------- handlers
 * Entered with S(0..4) = new position (old + velocity), S(6..0xA) = the
 * velocity, S(0xC) = the decremented life; the record still holds the old
 * values.  Each returns the tail it jumps to. */

/* 0x431C: exhaust puff; no gravity, no ground test. */
static Tail ph_exhaust(Particle *p) {
    store_all(p, S(8));
    S(8) = (int16_t)g_pcol_exhaust[sar16(p->life, 4) & 15];
    return T_POINT;
}

/* 0x435B: bomb (model EB2Eh with the wobbling spin matrix).  More than 80h
 * above the ground it falls on, unless it is within 400h of the ship: then
 * the ship is hit and the bomb explodes, as it does near the ground.  (No
 * test of g_player_dead, unlike the enemy shot.) */
static Tail ph_bomb(Particle *p) {
    store_all(p, S(8));
    uint16_t type;
    int16_t ground = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    if (diff16(ground, p->y) > 0x80) {
        if (dist_to_ship() > 0x400) {
            S(0x18) = 0x138;           /* g_mat_wobble */
            S(0x1A) = (int16_t)0xEB2E;
            return T_MODEL;
        }
        ship_hit();
    }
    S(0) = p->x;
    S(2) = p->y;
    S(4) = p->z;
    return tail_bomb_explode();
}

/* 0x43FF: virus spore (colour 3, with shadow).  Landing in the sea it
 * splashes; on land it infects the cell (S(2) = ground there). */
static Tail ph_spore(Particle *p) {
    p->x = S(0);
    p->vz = S(0xA);
    p->y = S(2);
    S(0xA) = S(2);
    p->z = S(4);
    p->vx = S(6);
    p->vy = gravity_vy();
    p->life = S(0xC);
    S(8) = (int16_t)DOT_CYAN;
    uint16_t type;
    S(2) = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    if (diff16(S(2), S(0xA)) >= 0) return T_SHADOW;
    if (type == 8) return tail_splash3();
    infect_cell();
    return T_DELETE;
}

/* 0x4457: explosion ember; no gravity. */
static Tail ph_ember(Particle *p) {
    store_all(p, S(8));
    S(8) = (int16_t)g_pcol_ember[(p->life >> 2) & 3];
    return T_POINT;
}

/* 0x4492: water droplet; gone when it falls below the ground. */
static Tail ph_droplet(Particle *p) {
    S(8) = gravity_vy();
    store_all(p, S(8));
    S(0xA) = S(2);
    uint16_t type;
    S(2) = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    if (diff16(S(2), S(0xA)) < 0) return T_DELETE;
    S(8) = (int16_t)g_pcol_droplet[((uint16_t)S(8) >> 2) & 3];
    return T_SHADOW;
}

/* 0x4754: an enemy shot destroyed an infected feature of type t: types
 * 0..3 make 29h spores and alert the objects (no points). */
static Tail enemy_shot_infected(uint8_t t, uint16_t cell) {
    if ((t & 0xF) >= 4) return feature_hit(t, cell, 1);
    /* the distance to the ship computed here (vs 3200h) is unused */
    LoopSave s = loop_save();
    spore_burst(0x29);
    blast_alert_objects();
    loop_restore(s);
    return T_DELETE;
}

/* 0x44EC: the player's shot.  It hits the first object within A0h on every
 * axis (state bit 15).  At feature height above an intact feature it
 * destroys it: infected features of types 0..3 give 40 points and an
 * infected blast, the others go to feature_hit. */
static Tail ph_player_shot(Particle *p) {
    S(8) = gravity_vy();
    store_all(p, S(8));
    S(0xA) = S(2);
    uint16_t type;
    S(2) = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    S(6) = (int16_t)type;
    uint16_t n = (uint16_t)g_object_count;
    for (uint16_t i = 0; i < n && i < 64; i++) {
        Object *o = &g_objects[i];
        if ((uint16_t)(o->x - S(0) + 0xA0) < 0x140
            && (uint16_t)(o->z - S(4) + 0xA0) < 0x140
            && (uint16_t)(o->y - p->y + 0xA0) < 0x140) {
            o->state |= 0x8000;
            return T_DELETE;
        }
    }
    S(8) = (int16_t)DOT_WHITE;
    int16_t d = diff16(S(2), S(0xA));
    if (d >= 0x170) return T_SHADOW;
    if (d < 0) {                                           /* 0x45CC: below the ground */
        if (S(6) == 8) return tail_splash16();
        S(2) = S(0xA);
        return tail_explode_small();
    }
    uint16_t cell = map_cell(S(0), S(4));
    uint8_t t = g_omap[cell] & 0x1F;
    if (t == 0) return T_SHADOW;
    if (t & 0x10) return tail_explode_small();             /* already destroyed: at ground height */
    S(2) = S(0xA);
    g_omap[cell] |= 0x10;
    if (!(g_omap[cell] & 0x20)) return feature_hit(t, cell, 0);
    if ((t & 0xF) >= 4) return feature_hit(t, cell, 0);   /* 0x4616 */
    LoopSave s = loop_save();                              /* 0x461F */
    g_score += 0x28;
    score_popup_spawn(0, 0x28);
    /* the distance to the ship computed here (vs 3C00h) is unused */
    return infected_blast(s);
}

/* 0x498F: an enemy shot.  It hits the ship (unless dead) within 60h on
 * every axis; otherwise as the player's shot, without the object test. */
static Tail ph_enemy_shot(Particle *p) {
    S(8) = gravity_vy();
    store_all(p, S(8));
    /* (S(0xE) and S(0x10) are pushed and popped around the next lines,
     * unchanged) */
    if (g_player_dead == 0
        && (uint16_t)(g_ship_pos[0] - S(0) + 0x60) < 0xC0
        && (uint16_t)(g_ship_pos[1] - S(2) + 0x60) < 0xC0
        && (uint16_t)(g_ship_pos[2] - S(4) + 0x60) < 0xC0) {
        ship_hit();
        return T_DELETE;
    }
    uint16_t type;
    S(2) = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    S(0xA) = p->y;
    S(8) = (int16_t)DOT_WHITE;
    int16_t d = diff16(S(2), S(0xA));
    if (d >= 0x170) return T_SHADOW;
    if (d < 0) {                                           /* 0x4A94 */
        if (type == 8) return tail_splash16();
        S(2) = S(0xA);
        return tail_explode_small();
    }
    uint16_t cell = map_cell(S(0), S(4));
    uint8_t t = g_omap[cell] & 0x1F;
    if (t == 0) return T_SHADOW;
    if (t & 0x10) return tail_explode_small();
    g_omap[cell] |= 0x10;
    S(2) = S(0xA);
    if (g_omap[cell] & 0x20) return enemy_shot_infected(t, cell);
    return feature_hit(t, cell, 1);
}

/* 0x4AA5: spark (colour by life); bounces off the land, splashes in the sea. */
static Tail ph_spark(Particle *p) {
    store_all(p, gravity_vy());
    S(0xA) = S(2);
    S(8) = (int16_t)g_pcol_spark[(p->life >> 1) & 7];
    uint16_t type;
    S(2) = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    if (diff16(S(2), S(0xA)) >= 0) return T_SHADOW;
    if (type == 8) return tail_splash3();
    bounce(p, S(2));
    return T_POINT;                    /* drawn at the ground, no shadow */
}

/* 0x4B0F / 0x4B92: the ship's water spray (two-frame animated models with
 * the 16-frame spin matrix).  Over land it stops on the ground; the left
 * one (0x4B92) is drawn at its unclamped y that frame (quirk kept). */
static Tail ph_wake(Particle *p, int clamp_draw_y, uint16_t model_odd, uint16_t model_even) {
    store_all(p, gravity_vy());
    S(0xA) = S(2);
    uint16_t type;
    S(2) = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    if (diff16(S(2), S(0xA)) < 0) {
        if (type == 8) return tail_splash16();
        p->y = S(2);
        if (clamp_draw_y) S(0xA) = S(2);
        p->vy = 0;
        p->vz = 0;
        p->vx = 0;
    }
    S(2) = S(0xA);
    S(0x18) = 0x126;                   /* g_mat_spin16 */
    S(0x1A) = (int16_t)((g_frame_count & 1) ? model_odd : model_even);
    return T_MODEL;
}

/* 0x4C12: floating score number (the text DS:2F4C, shared by all popups).
 * Popups younger than 9 frames are removed while a new one has started. */
static Tail ph_score_popup(Particle *p) {
    store_all(p, S(8));
    if (S(0xC) < 9 && g_popup_new != 0) return T_DELETE;
    g_popup_new = 0;
    g_popup_text[4] = g_fade_codes[S(0xC)];               /* life <= 9: it starts at 10 */
    S(8) = (int16_t)DRAW_POPUP;
    return T_POINT;
}

/* 0x4C66: debris (colour by vy); bounces like a spark. */
static Tail ph_debris(Particle *p) {
    int16_t vy = gravity_vy();
    store_all(p, vy);
    S(0xA) = S(2);
    S(8) = (int16_t)g_pcol_debris[((uint16_t)vy >> 2) & 7];
    uint16_t type;
    S(2) = land_height_at((uint16_t)S(0), (uint16_t)S(4), &type);
    if (diff16(S(2), S(0xA)) >= 0) return T_SHADOW;
    if (type == 8) return tail_splash3();
    bounce(p, S(2));
    return T_POINT;
}

/* 0x4CD2: hull chunk (model D890h with the 16-frame spin matrix), bouncing
 * 10h above the ground. */
static Tail ph_hull_chunk(Particle *p) {
    store_all(p, gravity_vy());
    S(0xA) = S(2);
    uint16_t type;
    S(2) = (int16_t)(land_height_at((uint16_t)S(0), (uint16_t)S(4), &type) - 0x10);
    if (diff16(S(2), S(0xA)) < 0) {
        if (type == 8) return tail_splash16();
        bounce(p, S(2));
    }
    S(0) = p->x;                       /* 0x4D2D */
    S(2) = p->y;
    S(4) = p->z;
    S(0x18) = 0x126;
    S(0x1A) = (int16_t)0xD890;
    return T_MODEL;
}

static Tail run_handler(Particle *p) {
    switch (p->handler) {
    case PH_EXHAUST:     return ph_exhaust(p);
    case PH_BOMB:        return ph_bomb(p);
    case PH_SPORE:       return ph_spore(p);
    case PH_EMBER:       return ph_ember(p);
    case PH_DROPLET:     return ph_droplet(p);
    case PH_PLAYER_SHOT: return ph_player_shot(p);
    case PH_ENEMY_SHOT:  return ph_enemy_shot(p);
    case PH_SPARK:       return ph_spark(p);
    case PH_WAKE_R:      return ph_wake(p, 1, 0xF1D8, 0xF22E);
    case PH_WAKE_L:      return ph_wake(p, 0, 0xF284, 0xF2DA);
    case PH_SCORE_POPUP: return ph_score_popup(p);
    case PH_DEBRIS:      return ph_debris(p);
    case PH_HULL_CHUNK:  return ph_hull_chunk(p);
    }
    return T_DELETE;                   /* PORT: not reachable (the original would jump anywhere) */
}

/* ------------------------------------------------------- drawing tails */

/* A 6-byte dot record {routine, sx, sy} into the bucket at byte offset off. */
static void put_dot(uint16_t off, uint16_t routine, int16_t sx, int16_t sy) {
    uint8_t *r = bucket_reserve(off, 6);
    if (!r) return;
    r = rec_put(r, routine);
    r = rec_put(r, (uint16_t)sx);
    rec_put(r, (uint16_t)sy);
}

/* 0x4F15: the point S(0..4) with the draw routine S(8), if inside the view
 * window S(0x10..0x14) (900h wide, A00h deep).  Projection: depth =
 * z - view_z + E00h (>= 900h), focal 256, centre (A0h, 46h); the bucket
 * follows the depth. */
/* PORT (enhanced mode, render.h): a dot the original's view window (900h
 * wide, A00h deep) leaves out but the enhanced landscape's holds, as the
 * record it would be.  Changes nothing. */
static int enh_window(int16_t x, int16_t z) {
    return x >= -g_enh_x_half && x < g_enh_x_half && z >= ENH_Z_NEAR && z < g_enh_z_far;
}

static void extra_dot(uint16_t routine, int16_t x, int16_t y, int16_t z) {
    uint8_t rec[6], *p = rec;
    int16_t v[3] = { x, y, z };
    p = rec_put(p, routine);
    p = rec_put(p, (uint16_t)proj(x, z, 0xA0));
    rec_put(p, (uint16_t)proj(y, z, 0x46));
    interp_extra(rec, 6, z, v);
}

static int outside_window(uint16_t wx, uint16_t wz) { return wx >= 0x900 || wz >= 0xA00; }

static void pt_emit_point(void) {
    if (interp_extras_wanted()) {
        uint16_t wx = (uint16_t)(S(0) - S(0x10)), wz = (uint16_t)(S(4) - S(0x14));
        int16_t x = (int16_t)(wx - 0x480), z = (int16_t)(wz + 0x900);
        if (outside_window(wx, wz) && enh_window(x, z)) extra_dot((uint16_t)S(8), x, (int16_t)(S(2) - S(0x12)), z);
    }
    uint16_t wx = (uint16_t)(S(0) - S(0x10));
    if (wx >= 0x900) return;
    uint16_t wz = (uint16_t)(S(4) - S(0x14));
    if (wz >= 0xA00) return;
    int16_t yrel = (int16_t)(S(2) - S(0x12));
    int16_t xrel = (int16_t)(wx - 0x480);
    int16_t depth = (int16_t)(wz + 0x900);
    uint16_t off = (uint16_t)((wz >> 6) & 0xFC);
    int16_t sx = proj(xrel, depth, 0xA0);
    int16_t sy = proj(yrel, depth, 0x46);
    interp_dot_view(xrel, yrel, depth);                    /* port: in-between pictures */
    put_dot(off, (uint16_t)S(8), sx, sy);
}

/* 0x4FA2: as 0x4F15 for the particle at height S(0xA) (made view-relative
 * here), with a colour-0 shadow dot at the ground height S(2) first unless
 * shadows are off. */
static void pt_emit_point_shadow(void) {
    if (interp_extras_wanted()) {
        uint16_t wx = (uint16_t)(S(0) - S(0x10)), wz = (uint16_t)(S(4) - S(0x14));
        int16_t x = (int16_t)(wx - 0x480), z = (int16_t)(wz + 0x900);
        if (outside_window(wx, wz) && enh_window(x, z)) {
            if (g_shadows_off == 0) extra_dot(DOT_SHADOW, x, (int16_t)(S(2) - S(0x12)), z);
            extra_dot((uint16_t)S(8), x, (int16_t)(S(0xA) - S(0x12)), z);
        }
    }
    uint16_t wx = (uint16_t)(S(0) - S(0x10));
    if (wx >= 0x900) return;
    uint16_t wz = (uint16_t)(S(4) - S(0x14));
    if (wz >= 0xA00) return;
    int16_t yrel = (int16_t)(S(2) - S(0x12));
    S(0xA) = (int16_t)(S(0xA) - S(0x12));
    int16_t xrel = (int16_t)(wx - 0x480);
    int16_t depth = (int16_t)(wz + 0x900);
    uint16_t off = (uint16_t)((wz >> 6) & 0xFC);
    int16_t sx = proj(xrel, depth, 0xA0);
    if (g_shadows_off == 0) {
        interp_dot_view(xrel, yrel, depth);                /* port: in-between pictures */
        put_dot(off, DOT_SHADOW, sx, proj(yrel, depth, 0x46));
    }
    interp_dot_view(xrel, S(0xA), depth);
    put_dot(off, (uint16_t)S(8), sx, proj(S(0xA), depth, 0x46));
}

/* The 3x3 matrices the model particles use (S(0x18) holds the DS address). */
static const int16_t *ds_matrix(uint16_t off) {
    switch (off) {
    case 0x126: return g_mat_spin16;
    case 0x138: return g_mat_wobble;
    }
    return g_mat_identity;             /* PORT: not reachable (only 126h and 138h are used) */
}

/* 0x506E: the model S(0x1A) with the matrix at DS:S(0x18) at S(0..4), as a
 * 28-byte 0x1CE8 record {0x1CE8, model, m[9], x, y, depth} (view
 * coordinates; projected when drawn).
 * Original bug (0x5091 `mov [4], ax`): the depth is computed from the x
 * window offset instead of the z one, so it is x - view_x + D80h and the
 * bucket follows x (compare 0x33A8, 0x7944).  Reproduced. */
static void pt_emit_model(void) {
    if (interp_extras_wanted()) {                          /* port: enhanced mode, as above */
        uint16_t wx = (uint16_t)(S(0) - S(0x10)), wz = (uint16_t)(S(4) - S(0x14));
        int16_t x = (int16_t)(wx - 0x480);
        if (outside_window(wx, wz) && enh_window(x, (int16_t)(wz + 0x900))) {
            int16_t zbug = (int16_t)(wx + 0x900);         /* the original's depth (its bug, below) */
            uint8_t rec[0x1C], *p = rec;
            const int16_t *m = ds_matrix((uint16_t)S(0x18));
            p = rec_put(p, DRAW_MODEL);
            p = rec_put(p, (uint16_t)S(0x1A));
            for (int i = 0; i < 9; i++) p = rec_put(p, (uint16_t)m[i]);
            p = rec_put(p, (uint16_t)x);
            p = rec_put(p, (uint16_t)(int16_t)(S(2) - S(0x12)));
            rec_put(p, (uint16_t)zbug);
            interp_extra(rec, 0x1C, zbug, NULL);
        }
    }
    uint16_t wx = (uint16_t)(S(0) - S(0x10));
    if (wx >= 0x900) return;
    S(0) = (int16_t)wx;
    uint16_t wz = (uint16_t)(S(4) - S(0x14));
    if (wz >= 0xA00) return;
    S(4) = (int16_t)wx;                                    /* the bug: should be wz */
    S(2) = (int16_t)(S(2) - S(0x12));
    S(0) = (int16_t)(S(0) - 0x480);
    S(4) = (int16_t)(S(4) + 0x900);
    uint16_t off = (uint16_t)sar16((int16_t)(S(4) - 0x900), 6) & 0xFFFCu;
    if (off >= 0x28) off = (int16_t)off < 0 ? 0 : 0x24;
    uint8_t *r = bucket_reserve(off, 0x1C);
    if (!r) return;
    r = rec_put(r, DRAW_MODEL);
    r = rec_put(r, (uint16_t)S(0x1A));
    const int16_t *m = ds_matrix((uint16_t)S(0x18));
    for (int i = 0; i < 9; i++) r = rec_put(r, (uint16_t)m[i]);
    r = rec_put(r, (uint16_t)S(0));
    r = rec_put(r, (uint16_t)S(2));
    rec_put(r, (uint16_t)S(4));
}

/* 0x5110 / 0x5113: delete the particle at p: the last record moves into its
 * place (and into S(0..0xC), as the loop loads a record).  Returns whether
 * the loop goes on with that record (0x4EFC). */
static int particle_delete(Particle *p) {
    g_particles_end = (uint16_t)(g_particles_end - 16);
    g_particle_count--;
    const Particle *last = particle_at(g_particles_end);
    S(0) = last->x;
    S(2) = last->y;
    S(4) = last->z;
    S(6) = last->vx;
    S(8) = last->vy;
    S(0xA) = last->vz;
    S(0xC) = last->life;
    *p = *last;
    interp_particle_moved((int)(p - g_particles), (int)(last - g_particles));   /* port */
    return S(0xE) < g_particle_count;
}

/* 0x4EB6: one frame of every particle (from the main loop, after the
 * objects).  Particles spawned by the handlers are appended and run in the
 * same frame. */
void particles_update(void) {
    S(0xE) = 0;
    if (S(0xE) == g_particle_count) return;
    uint16_t rec = PARTICLES_DS;                           /* SI */
    S(0x10) = (int16_t)(g_cam[0] - 0x480);
    S(0x12) = g_cam[1];
    S(0x14) = (int16_t)(g_cam[2] - 0x500);
    for (;;) {
        Particle *p = particle_at(rec);                    /* 0x4EE0 */
        S(0) = p->x;
        S(2) = p->y;
        S(4) = p->z;
        S(6) = p->vx;
        S(8) = p->vy;
        S(0xA) = p->vz;
        S(0xC) = p->life;
        for (;;) {                                         /* 0x4EFC */
            Tail t;
            if (--S(0xC) < 0) {
                t = T_DELETE;                              /* 0x5113 */
            } else {
                S(0) = (int16_t)(S(0) + S(6));
                S(2) = (int16_t)(S(2) + S(8));
                S(4) = (int16_t)(S(4) + S(0xA));
                t = run_handler(p);
            }
            if (t == T_DELETE) {
                if (!particle_delete(p)) return;
                continue;
            }
            interp_producer_particle((int)(p - g_particles));   /* port: in-between pictures */
            switch (t) {
            case T_POINT:  pt_emit_point(); break;
            case T_SHADOW: pt_emit_point_shadow(); break;
            default:       pt_emit_model(); break;
            }
            break;
        }
        if (++S(0xE) >= g_particle_count) return;          /* 0x4F91 */
        rec = (uint16_t)(rec + 16);
    }
}
