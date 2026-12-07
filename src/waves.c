/*
 * waves.c - attack waves and the object list (0x5923..0x5C20): spawning a
 * wave from its table, the wave-complete screen with the bonus, the key
 * waits, the infection target queue and the object spawners.
 *
 * Objects are 18-byte records of the list DS:2662 (g_objects, at most 64;
 * g_objects_end is the DS address one past the last one), run by
 * objects_update (0x78BE) through their handler address (Object.handler).
 */
#include "virus.h"

#define OBJECTS_DS   0x2662u
#define GROUPS_DS    0xB650u           /* g_wave_groups */
#define H_WAITING    0x5C21u           /* object handler: not arrived yet (timer running) */
#define H_MISSILE    0x66E6u

static Object *object_at(uint16_t ds) { return &g_objects[(uint16_t)(ds - OBJECTS_DS) / 18u]; }

/* A word of the wave tables, by DS address. */
static uint16_t group_word(uint16_t ds) { return g_wave_groups[(uint16_t)(ds - GROUPS_DS) >> 1]; }

/* 0x5BF5: append the object {S(0..4) position, S(0x10..0x14) velocity,
 * S(0x16) state (timer), aux 0, S(0x18) handler}, unless 64 exist. */
void object_spawn(void) {
    if (g_object_count >= 0x40) return;
    g_object_count++;
    Object *o = object_at(g_objects_end);
    interp_object_new((int)(o - g_objects));               /* port: in-between pictures */
    o->x = S(0);
    o->y = S(2);
    o->z = S(4);
    o->vx = S(0x10);
    o->vy = S(0x12);
    o->vz = S(0x14);
    o->state = (uint16_t)S(0x16);
    o->aux = 0;
    o->handler = (uint16_t)S(0x18);
    g_objects_end = (uint16_t)(g_objects_end + 18);
}

/* 0x5BC9: the player's missile (from 0x38AB): as 0x5BF5 with state 0,
 * aux S(0x16) and the missile handler 0x66E6. */
void object_spawn_missile(void) {
    if (g_object_count >= 0x40) return;
    g_object_count++;
    Object *o = object_at(g_objects_end);
    interp_object_new((int)(o - g_objects));               /* port: in-between pictures */
    o->x = S(0);
    o->y = S(2);
    o->z = S(4);
    o->vx = S(0x10);
    o->vy = S(0x12);
    o->vz = S(0x14);
    o->state = 0;
    o->aux = (uint16_t)S(0x16);
    o->handler = H_MISSILE;
    g_objects_end = (uint16_t)(g_objects_end + 18);
}

/* 0x5923: the objects of wave S(0) (table DS:B86A[wave & 15]: groups of
 * {count, timer0, timer step, velocity shift, handler}, ended by 0).  Each
 * object gets the velocity (rng() >> shift, 0, rng() >> shift), a random
 * x and z, y = F100h and the group's next timer as its state.  The
 * counters live in S(8) (count), S(0xA) (timer), S(0xC) (step), S(0xE)
 * (shift).  Then the gravity of the wave (3 for waves 0-1, 4, 5, 6 from
 * wave 6), and waves 4 and 9 switch to landscape 1 and 2 (S(0) is left 1
 * or 2 then, the wave otherwise). */
void wave_spawn(void) {
    int16_t wave = S(0);
    g_object_count = 0;
    g_objects_end = OBJECTS_DS;
    uint16_t si = g_wave_tables[S(0) & 0xF];
    for (;;) {
        uint16_t count = group_word(si);
        si = (uint16_t)(si + 2);
        if (count == 0) break;
        S(8) = (int16_t)count;
        S(0xA) = (int16_t)group_word(si);
        S(0xC) = (int16_t)group_word((uint16_t)(si + 2));
        S(0xE) = (int16_t)group_word((uint16_t)(si + 4));
        S(0x18) = (int16_t)group_word((uint16_t)(si + 6));
        si = (uint16_t)(si + 8);
        do {
            S(0x10) = sar16((int16_t)rng(), (uint8_t)S(0xE));
            S(0x14) = sar16((int16_t)rng(), (uint8_t)S(0xE));
            S(0x12) = 0;
            S(0) = (int16_t)rng();
            S(4) = (int16_t)rng();
            S(2) = (int16_t)0xF100;
            S(0x16) = S(0xA);
            S(0xA) = (int16_t)(S(0xA) + S(0xC));
            object_spawn();
        } while (--S(8) != 0);
    }
    S(0) = wave;                                           /* 0x5A15 */
    uint16_t w = (uint16_t)S(0);
    g_gravity = 3;
    if (w >= 2) g_gravity = 4;
    if (w >= 4) {
        g_gravity = 5;
        if (w == 4) {
            S(0) = 1;
            build_maps();
        }
    }
    if (w >= 6) g_gravity = 6;
    if (w == 9) {
        S(0) = 2;
        build_maps();
    }
}

/* `repne scasb` for a 00h (key held) in the key states DS:007A..00F9:
 * the count left, 0 when no key is held -- or when the only one is the
 * last, scancode 7Fh, which is found as CX reaches 0 (so it is not seen). */
static uint16_t key_scan(void) {
    uint16_t cx = 0x80;
    for (uint16_t i = 0; cx != 0; i++) {
        cx--;
        if (g_key_state[i] == 0) return cx;
    }
    return 0;
}

/* 0x5B6A: until a key is held or S(0xE) timer ticks (55.5 Hz) have passed.
 * Returns 1 on the timeout (the original's sign flag). */
int wait_key_or_timeout(void) {
    g_timer_ticks = 0;
    for (;;) {
        if (key_scan() != 0) return 0;
        if ((int16_t)(uint16_t)((uint16_t)S(0xE) - g_timer_ticks) < 0) return 1;
        sys_idle();
    }
}

/* 0x5B50: until every key is released, then "<Press SPACE to continue>"
 * and a wait of up to 1000 ticks (18 s) for a key. */
int wait_release_then_prompt(void) {
    while (key_scan() != 0) sys_idle();
    print_string(TXT(0xB04B));
    S(0xE) = 1000;
    return wait_key_or_timeout();
}

/* 0x5A65: (main loop, every frame) the wave is complete when no object is
 * left but those still waiting to arrive (handler 0x5C21).  Then, on the
 * displayed page: the wave-complete screen with the wave number, the
 * infected and uninfected land (map cells) and the bonus, which is counted
 * into the score 8 at a time; the next wave is spawned and, after a key,
 * play goes on with the next life setup (`jmp 0x01A0`, dropping the
 * return address). */
Flow wave_check_complete(void) {
    if (g_player_hit || g_player_dead) return FLOW_CONTINUE;
    for (uint16_t di = g_objects_end; di != OBJECTS_DS; ) {
        di = (uint16_t)(di - 18);
        if (object_at(di)->handler != H_WAITING) return FLOW_CONTINUE;
    }

    g_draw_page ^= 0x200;
    print_string(TXT(0xB069));         /* Attack Wave / Completed, Area infected, ... */
    g_wave++;
    print_number_right7(0x7E, 0x50, 0, (uint16_t)g_wave);

    uint16_t inf = 0;
    for (uint32_t i = 0; i < 0x10000u; i++)
        if (g_omap[i] & 0x20) inf++;
    print_number_right7(0xD8, 0x68, 0, inf);

    uint16_t land = 0x9000;            /* land cells of landscapes 0, 1, 2 */
    if (g_level == 1) land = 0x64BA;
    if (g_level == 2) land = 0xCB89;
    uint16_t un = land >= inf ? (uint16_t)(land - inf) : 0;
    print_number_right7(0xD8, 0x78, 0, un);

    /* the bonus: a quarter of the clean land, halved for each wave below 5.
     * The count is a byte (4 - wave), taken mod 32 by the shift as on the
     * 80286 and later (the reference), which matters only from wave 85h. */
    uint16_t bonus = (uint16_t)(un >> 2);
    uint8_t c = (uint8_t)(4 - (uint8_t)g_wave);
    if (!(c & 0x80)) {
        c &= 31;
        bonus = c < 16 ? (uint16_t)(bonus >> c) : 0;
    }
    print_number_right7(0xD8, 0x90, 0, bonus);
    do {
        g_score += 8;
        score_update();
        bonus = (uint16_t)(bonus - 8);
    } while (!(bonus & 0x8000));

    S(0) = g_wave;
    wave_spawn();
    if (g_ctrl_mode != 0) kbd_install();
    wait_release_then_prompt();
    g_draw_page ^= 0x200;
    if (g_ctrl_mode != 0) kbd_restore();
    return FLOW_START_LIFE;
}

/* 0x5B89: (main loop, every frame) when the oldest infection target's cell
 * (rounded to the nearest) no longer holds an intact feature, the queue
 * moves up one slot (slot 3 stays). */
void target_queue_update(void) {
    int16_t *q = g_target_queue;
    uint16_t cell = (uint16_t)(((uint16_t)(q[2] + 0x80) & 0xFF00u) | ((uint16_t)(q[0] + 0x80) >> 8));
    uint8_t t = g_omap[cell] & 0x1F;
    if (t != 0 && !(t & 0x10)) return;
    for (int i = 0; i < 9; i++) q[i] = q[i + 3];
}
