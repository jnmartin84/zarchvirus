/*
 * virus.h - Virus (Firebird 1988; D. J. Braben, PC conversion C. W. Sawyer),
 * native C port of the DOS EGA build, VIRUSEGA.EXE.
 *
 * Decompiled from the original 8086 code.  Every function and global names
 * the address it was decompiled from: code addresses are offsets in the
 * original code segment (CS = load segment), data addresses are offsets in
 * the original data segment (DS = 2919h); other segments are named where they
 * occur (0919h height map, 1919h feature map, 3898h graphics tables, 3905h
 * the VIRUS.ART picture buffer, A000h/A200h the two EGA pages).
 */
#ifndef VIRUS_H
#define VIRUS_H

#include <stddef.h>
#include <stdint.h>
#include "vdata.h"
#include "vars.h"      /* the data-segment globals (tools/vars/, tools/gen_vars.py) */

/* ------------------------------------------------------------ scratch */

/* DS:0000-003F: the block of scratch words the original uses like extra
 * registers to pass values between routines (the style of Braben's ARM
 * original).  S(off) is the word at DS:off.  Where a routine's inputs and
 * outputs are plain values the port passes them as C arguments instead;
 * S() remains where the original's data flow really goes through the block
 * (e.g. the text cursor DS:0002/0004). */
#define S(off) g_scr[(off) >> 1]      /* g_scr: DS:0000-0045 */

/* ------------------------------------------------------------- system */

/* sys.c: glue between the decompiled game and the platform.  The original
 * is driven by interrupts (its INT 08h timer handler and INT 09h keyboard
 * handler) and busy-waits for what they change; in the port those waits
 * call sys_idle(), which runs the handlers for every timer period and
 * scancode that has come due and refreshes the display. */
void sys_init(int argc, char **argv);
void sys_pump(void);                 /* run whatever has come due */
void sys_idle(void);                 /* wait for the next due event, then run it */
void sys_wait_vretrace_start(void);  /* until the next vertical retrace begins */
void sys_wait_flip(uint16_t new_start);
uint64_t plat_time_us(void);
double sys_seconds(void);               /* the port's clock (test logs) */
/* Time spent (microseconds) drawing the enhanced pictures of game frames
 * and the in-between pictures (sys_wait_flip), and the game frames
 * themselves (main.c); the Dreamcast display prints and clears them. */
enum { PROF_ENHANCED, PROF_BETWEEN, PROF_GAME, PROF_IDLE, PROF_N };
extern uint64_t g_prof_us[PROF_N];  /* the page flip: show new_start (paced, --frame-pace) */
void sys_pace_game(int on);          /* entering (1) / leaving (0) the game loop */

/* interp.c: in-between pictures of the paced game loop (port only) */
extern int g_interp_active;          /* drawing one: no sounds, no test hooks */
void interp_enable(int on);
void interp_capture(void);           /* 0x126B's entry: the frame's display list */
int  interp_draw(int k, int n, uint16_t from_page, uint16_t page);
void interp_tag_record(uint16_t ds); /* a record was queued at DS offset ds */
void interp_dot_view(int16_t x, int16_t y, int16_t z);   /* the next dot's view position */
void interp_particle_new(int i);
void interp_particle_moved(int dst, int src);
void interp_object_new(int i);
void interp_object_moved(int dst, int src);
void interp_producer_particle(int i);
void interp_producer_object(int i);
void interp_producer_ship(void);
void interp_producer_none(void);
/* What the logic would have queued for drawing had its view windows been
 * the enhanced mode's (render.h): a record of `size` bytes whose view
 * depth is z (dots: also their view position). */
void interp_extra(const uint8_t *rec, int size, int16_t z, const int16_t *dot_view);
int  interp_extras_wanted(void);
/* sys_wait_flip: a frame was drawn (0x126B) since the last flip; consumed */
int  interp_take_fresh(void);
/* the enhanced picture of the newest frame, into its own page */
int  interp_draw_enhanced(uint16_t page);

/* landscape.c, enhanced mode (port only) */
void render_landscape_enhanced(void);
void enh_store_clear(void);
int  enh_bucket_of(int16_t z);
uint8_t *enh_reserve(int b, uint16_t size);
extern int enh_queue_rec;              /* the scene record the next enh_reserve is for (-1: none) */
const char *sys_data_dir(void);
int  sys_vga_colours(void);          /* --vga: the original's VGA (DAC) palette path */
void sys_dos_time(int *h, int *m, int *s, int *cs);   /* INT 21h AH=2Ch (--clock) */
void sys_exit(int code);
void sys_not_decompiled(const char *what);

/* timer: INT 08h.  Before the game installs its handler the BIOS one runs
 * at 18.2 Hz; afterwards the game's (0x8B7E) at PIT reload 53FCh. */
uint16_t timer_pit_reload(void);
void     timer_tick(void);            /* one PIT channel 0 period */

/* keyboard: INT 09h */
extern int g_kbd_hooked;             /* the game's handler (0x2728) is installed */
void keyboard_irq(uint8_t scancode);
void bios_keyboard_irq(uint8_t scancode);  /* bios_kbd.c */
int  bios_key_waiting(void);          /* INT 21h AH=0Bh */
uint8_t bios_read_char(void);         /* INT 21h AH=07h (waits) */

/* sound.c: the game's INT 08h handler (0x8B7E) and sequencer */
void timer_install(void);             /* 0x8B20 */
void timer_remove(void);              /* 0x8D4F */
void sfx_explosion(void);             /* 0x8DBC */
void sfx_gun(void);                   /* 0x8D7F */
void sfx_fuel_alarm(void);            /* 0x8E35 */
void sound_stop_all(void);            /* 0x8E72 */

/* sound output: the PC speaker (PIT channel 2 + port 61h gate) */
void speaker_set(uint16_t pit2_reload, int on);
/* esnd.c, enhanced sound (port addition): what happened and where (world
 * position, if has_pos), next to each sound the original starts; the
 * engine ran this frame; everything stops (the pause menu, the demo's end). */
enum { ES_GUN, ES_GUN_ENEMY, ES_HIT, ES_EXPLODE, ES_BOMB, ES_ALARM };
extern int g_esnd_on;
void esnd_event(int ev, int has_pos, int16_t x, int16_t y, int16_t z);
void esnd_engine(void);
void esnd_stop_all(void);
void audio_init(int use_device, const char *wav_path);
void audio_advance(double seconds);
void audio_shutdown(void);

/* -------------------------------------------------------------- video */

/*
 * Video memory (soft renderer).  The original draws into EGA planar memory
 * in mode 0Dh (320x200, 16 colours, 4 planes x 64 KB).  The port keeps one
 * byte per pixel instead, laid out so that pixel n is EGA byte n/8, bit
 * 7-(n%8), with the four plane bits in bits 0-3.  The two pages are the
 * segments A000h (EGA offset 0000h) and A200h (2000h); DS:0046 holds the one
 * being drawn.
 */
#define VRAM_EGA_BYTES 0x10000u
extern uint8_t g_vram[VRAM_EGA_BYTES * 8];
#define VSEG_TO_OFF(seg) ((uint16_t)(((seg) - 0xA000u) << 4))
#define VPIX(ega_off) (&g_vram[(uint32_t)(uint16_t)(ega_off) * 8u])

extern uint16_t g_crtc_start;         /* CRTC 0Ch/0Dh: EGA offset shown */
extern uint8_t  g_attr[16];           /* attribute controller palette */
extern uint8_t  g_dac[16][3];         /* VGA DAC 0-15 (6-bit), VGA path only */
void video_mode_0d(void);             /* INT 10h AX=000Dh */
void video_flip_page(void);           /* 0x7D02 */
extern int32_t g_display_override;    /* port: EGA offset shown instead of the CRTC page, or -1 */
void video_set_palette(uint16_t ac);  /* 0x7D2D: AC table at DS:ac, DAC table at DS:ac-30h */
void video_palette_rgb(uint32_t rgb[16]);
void video_scanout(uint8_t *out320x200);
void video_present(void);             /* show the CRTC page in the window */
int  video_save_png(const char *path);


/* ============================================================ contract
 * Cross-module interface.  Every function names the original address it
 * was decompiled from.  Many original routines take and return values in
 * the scratch block (S(off), DS:0000-0045) and the port keeps that where
 * the data flow between routines really goes through it; such routines are
 * `void f(void)` here and their comment lists the scratch inputs (in:) and
 * outputs (out:).  Pointers into the data segment that the original keeps
 * (object records, bucket pointers, ...) stay DS offsets (uint16_t).
 */

/* ------------------------------------------------------ shared helpers */

/* The random generator inlined all over the original (DS:01B0..01B6):
 * X' = X + Y, Y' = X with its 16-bit halves swapped; returns the old
 * DS:01B0, and the old DS:01B2 in *old_b when asked for. */
static inline uint16_t rng_step(uint16_t *old_b) {
    uint16_t a = g_rng[0], b = g_rng[1];
    uint32_t lo = (uint32_t)g_rng[1] + g_rng[3];
    g_rng[1] = (uint16_t)lo;
    g_rng[0] = (uint16_t)(g_rng[0] + g_rng[2] + (uint16_t)(lo >> 16));
    g_rng[2] = b;
    g_rng[3] = a;
    if (old_b) *old_b = b;
    return a;
}
static inline uint16_t rng(void) { return rng_step(NULL); }

/* `imul; shl dx,1`: the high word of the product doubled, bit 0 always 0
 * (not (a*b)>>15). */
static inline int16_t fmul(int16_t a, int16_t b) {
    return (int16_t)(uint16_t)((uint16_t)((uint32_t)((int32_t)a * b) >> 16) << 1);
}

/* `sar` on 16-bit values, independent of how the host compiler shifts
 * negative numbers; a count of 16 or more gives 0 or -1, as the 8086 does. */
static inline int16_t sar16(int16_t v, unsigned n) {
    if (n > 15) n = 15;
    uint16_t u = (uint16_t)v;
    return (int16_t)(v < 0 ? (uint16_t)~(uint16_t)((uint16_t)~u >> n) : (uint16_t)(u >> n));
}

/* The perspective divide inlined ~20 times (cdq / X*256 / idiv Z / add C):
 * sx = proj(X, Z, 0xA0), sy = proj(Y, Z, 0x46), viewport coordinates.  The
 * original has no divide-error handler: Z = 0 or a quotient outside int16
 * would have crashed it; the port returns the truncated quotient. */
static inline int16_t proj(int16_t v, int16_t z, int16_t centre) {
    if (z == 0) return centre;
    return (int16_t)((uint16_t)(int32_t)(((int32_t)v * 256) / z) + (uint16_t)centre);
}

/* Where control goes after a routine that, in the original, never returns
 * to its caller but jumps to a label of game_main (dropping its return
 * address): the value is the label's address. */
typedef enum {
    FLOW_CONTINUE   = 0,
    FLOW_TITLE      = 0x0149,   /* restart_from_title */
    FLOW_NEW_GAME   = 0x016D,   /* new_game */
    FLOW_START_LIFE = 0x01A0,   /* start_life */
} Flow;

/* The world maps (not in the data segment). */
extern uint8_t g_hmap[65536];         /* segment 0919h: height byte, index (z & FF00h) | (x >> 8) */
extern uint8_t g_omap[65536];         /* segment 1919h: object/feature byte, same index */
extern uint8_t g_art[0x7D00];         /* segment 3905h: VIRUS.ART, four 8000-byte planes */

/* The strings of the data segment (mutable copies, text.c): DS offset ->
 * bytes; constant data elsewhere in DS comes from vd_ds. */
uint8_t *TXT(uint16_t off);

/* --------------------------------------------- depth buckets (buckets.c)
 * DS:AF56: ten {write pointer, end} pairs over DS:2F5C..AF53, reset each
 * frame from DS:AF7E (f_118A).  A record is little-endian words, the first
 * the address of the routine that draws it (0x1AF7, 0x1CE8, 0x1D0E,
 * 0x25B7, 0x1D3A, 0x38D3.., 0x568A); bucket b is drawn after landscape
 * strip b-1 (landscape.c). */
uint16_t bucket_off(int16_t view_z);  /* ((u16)(Z - 900h) >> 6) & ~3 = 4 * bucket */
/* Room for `size` bytes in the bucket at byte offset `off` (0..24h), as the
 * inlined inserts check it ((u16)(end - size) < ptr: dropped, NULL). */
uint8_t *bucket_reserve(uint16_t off, uint16_t size);
static inline uint8_t *rec_put(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); return p + 2; }
static inline uint16_t rec_get(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint8_t *bucket_mem(uint16_t ds_off); /* DS offset inside DS:2F5C..AF53 -> bytes */

/* ------------------------------------------------ main.c, hud.c, poly.c */
void game_main(void);                 /* 0x0000 */
void hud_redraw_all(void);            /* 0x05A0 (ends in score_redraw_force) */
void hud_fill_strip(int16_t x0);      /* 0x05C7 (x0 = 0) / 0x05CB (x0 = 40h): rows 0..15 colour 4 */
void show_title_picture(void);        /* 0x06CE (ends with a page flip) */
void clear_page(void);                /* 0x0B55 */
void clear_rows_32_143(void);         /* 0x0B7B */
void clear_view(void);                /* 0x0BC8 */
/* 0x072E / 0x0921 / 0x08C5: in: S(0..0xA) / S(0..0xE) = vertices (x, y)
 * pairs; out: the original's side effects on scratch (sorted vertices). */
void fill_triangle_s(uint8_t colour);
void fill_quad_s(uint8_t colour);
void fill_quad_as_triangles_s(uint8_t colour);
/* 0x896A on the draw page: row at byte offset row_off (= 40*y). */
void draw_hspan(uint16_t row_off, int16_t x, int16_t w, uint8_t colour);

/* --------------------------------- input devices (input_dev.c, port side)
 * Stand-ins for the services the original reads its controls from. */
int  mouse_reset(void);               /* INT 33h AX=0: 0 = no driver */
void mouse_set_range(int axis, int16_t lo, int16_t hi);   /* AX=7 (x) / AX=8 (y) */
void mouse_set_pos(int16_t x, int16_t y);                 /* AX=4 */
void mouse_read(int16_t *x, int16_t *y, uint16_t *buttons);   /* AX=3 */
/* Port 201h: how many polling loops the one-shots of the axes selected by
 * `axis_bits` (01h/02h joystick A x/y, 04h/08h B) stay high, as the
 * original counts them with `loopne`; 0 = no joystick.  Centre = JOY_CENTRE. */
#define JOY_CENTRE 0x100
uint16_t joy_port_count(uint8_t axis_bits);
/* PORT: a game pad's stick shaped for flying (input_dev.c): radial dead
 * zone and expo, both 0..1; g_stick_raw: unshaped (the pause menu). */
extern float g_stick_dead, g_stick_expo;
extern int g_stick_raw;
uint8_t  joy_port_read(void);         /* in al, 201h: buttons are active low (bits 4-7) */

/* ---------------------------------------------- landscape.c, models.c (r1) */
void build_maps(void);                /* 0x0E02  in: S(0) = level 0..2 */
/* 0x11E7: ground height (y down) at world (x, z) and the surface type
 * (7 shore, 8 sea, 9..12 land, else launch-pad colour). */
int16_t land_height_at(uint16_t x, uint16_t z, uint16_t *type);
void reset_depth_buckets(void);       /* 0x118A */
void render_landscape(void);          /* 0x126B: grid, landscape objects, scanner HUD, quads and buckets */
void draw_static_model(void);         /* 0x1B0D  in: S(0x1C) model, S(0..4) origin (view) */
void draw_rotated_model(void);        /* 0x2044  in: S(0x1C), S(0..4), g_ship_matrix */
void draw_rotated_model_deferred(void);   /* 0x203D */
void draw_rotated_model_noshadow(void);   /* 0x23A0 (title) */
void flush_deferred_triangles(void);  /* 0x2376  in: S(0x1A) = list end */
/* depth-bucket record routines: rec points after the handler word; each
 * returns the address past its record */
const uint8_t *draw_static_model_record(const uint8_t *rec);           /* 0x1AF7 */
const uint8_t *draw_rotated_model_record(const uint8_t *rec);          /* 0x1CE8 */
const uint8_t *draw_rotated_model_deferred_record(const uint8_t *rec); /* 0x1D0E */
const uint8_t *draw_lightning_record(const uint8_t *rec);              /* 0x1D3A */
const uint8_t *flush_deferred_record(const uint8_t *rec);              /* 0x25B7 */

/* --------------------------------------- player.c, input.c, title.c (r2) */
void make_rot_matrix(int16_t m[9]);   /* 0x25C3  in: S(0x2A) A, S(0x2C) B; out: S(0x2E..0x34) cos/sin */
void update_spin_matrices(void);      /* 0x2679 */
extern int g_kbd_hooked;              /* the game's INT 9 handler is installed */
void kbd_install(void);               /* 0x26DE */
void kbd_restore(void);               /* 0x2715 */
void keyboard_irq(uint8_t scancode);  /* 0x2728: the INT 9 handler */
void define_controls(void);           /* 0x275F */
void title_sequence(void);            /* 0x29CC */
/* 0x2CA1: nearest object to the ship; returns its DS address (2662h if
 * none), *dist its distance (7FFFh if none); out: S(0..4) = ship position. */
uint16_t find_nearest_object(int16_t *dist);
Flow player_update(void);             /* 0x2F84 (death: next life or game over) */
/* 0x2E43  out: S(0), S(2), S(4) as the control readers, g_joy_y; returns
 * AX as the original leaves it (the table magnitude; no caller uses it). */
uint16_t joystick_read(void);
void read_controls(void);             /* 0x2F70: keyboard / joystick / mouse by g_ctrl_mode */

/* ------------------------------- particles.c, scanner.c, score.c, waves.c (r3)
 * Particle spawning: in: S(0..4) position, S(0x10..0x14) base velocity,
 * S(6) velocity jitter shift, S(8) life jitter shift, S(0x16) life, S(0x18)
 * handler; the jitter is added to S(0..4) and S(0x10..0x14) in place. */
void spawn_particle_still(void);      /* 0x3DAD: velocity 0 */
void spawn_particle_vy(void);         /* 0x3DB3: keep vy only */
void spawn_particle(void);            /* 0x3DBF: keep the velocity */
void particles_reset(void);           /* 0x3EAF */
void spawn_exhaust(void);             /* 0x3EBC */
void spawn_spark_vel(void);           /* 0x3ED7 */
void spawn_droplet(void);             /* 0x3EF2 */
void spawn_spark(void);               /* 0x3F13 */
void spawn_debris(void);              /* 0x3F2E */
void spawn_debris_short(void);        /* 0x3F57 */
void spawn_ember(void);               /* 0x3F78 */
void score_popup_spawn(uint16_t hi, uint16_t lo);  /* 0x401D  the value in CX:DX; in: S(0..4) position */
void spawn_wake_r(void);              /* 0x40B8 */
void spawn_wake_l(void);              /* 0x40EB */
void spawn_spore(void);               /* 0x411E */
void infect_random_near(void);        /* 0x416C */
void spawn_hull_chunk(void);          /* 0x41D6 */
void spawn_bomb(void);                /* 0x41F7 */
void infect_cell(void);               /* 0x4218 */
void spawn_player_shot(void);         /* 0x42E6 */
void spawn_enemy_shot(void);          /* 0x4301 */
void ship_hits_infected_feature(void);/* 0x46A0 */
void infect_scatter(void);            /* 0x47CD */
void splash3(void);                   /* 0x4DC8 (sea spray tail of player_update) */
void explosion_object(void);          /* 0x4DE4 */
void particles_update(void);          /* 0x4EB6 */
void blast_alert_objects(void);       /* 0x5178 */
void scanner_blank_block(void);       /* 0x51CC  in: S(0) x, S(4) z */
void hud_draw_scanner(void);          /* 0x52B1 (from render_landscape) */
const uint8_t *bucket_draw_score_popup(const uint8_t *rec);  /* 0x568A: rec after the handler word; returns past it */
/* 0x5474: the 32-bit number hi:lo right-aligned in a 7-character field at (x, y) */
void print_number_right7(int16_t x, int16_t y, uint16_t hi, uint16_t lo);
void score_update(void);              /* 0x5592 */
void score_redraw_force(void);        /* 0x5588 */
void wave_spawn(void);                /* 0x5923  in: S(0) = wave */
Flow wave_check_complete(void);       /* 0x5A65 */
int  wait_release_then_prompt(void);  /* 0x5B50: 1 when it timed out (SF = 1) */
int  wait_key_or_timeout(void);       /* 0x5B6A  in: S(0xE) ticks; 1 on timeout */
void target_queue_update(void);       /* 0x5B89 */
void object_spawn(void);              /* 0x5BF5 */
void object_spawn_missile(void);      /* 0x5BC9 */

/* ------------------------------------ objects.c, enemies.c, gameover.c (r4) */
void objects_update(void);            /* 0x78BE */
/* 0x73B5: steer the craft whose position {x, y, z} is at DS address self_pos
 * (the original's SI - 12h: a record, or 0102h for the demo autopilot)
 * towards the {x, y, z} at DS address target (BX); in/out: S(0x1E) angles,
 * S(0xC) state, S(0xE) ground height. */
void ai_steer_towards(uint16_t self_pos, uint16_t target);
Flow game_over_high_scores(void);     /* 0x7A52 */

/* --------------------------------------------------------------- text */

const uint8_t *print_string(const uint8_t *s);            /* 0x8AC7 */
const uint8_t *print_string_at_cursor(const uint8_t *s);  /* 0x8ABF */
#define DSPTR(off) (&vd_ds[(uint16_t)(off)])              /* constant data in DS */

#endif
