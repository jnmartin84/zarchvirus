/*
 * interp.c - in-between pictures for the paced game loop.  Port only: the
 * original has nothing like it.
 *
 * The game logic runs at the paced rate (--frame-pace refreshes per game
 * frame, sys.c); the display refreshes at 70 Hz.  For the refreshes between
 * two game frames the port draws pictures of the scene interpolated between
 * the last two frames, with the original's own renderer:
 *
 *  - The depth buckets are already a display list.  Every record the game
 *    logic queues (objects, particles, the ship, the tractor beam) is tagged
 *    when it is inserted (bucket_reserve) with its producer (a stable id per
 *    object / particle slot, kept through the original's swap-with-last
 *    deletions), the camera at that moment and, for the screen-space dots,
 *    their view-space position.  At the start of render_landscape the
 *    tagged records of the frame are captured.
 *  - An in-between picture interpolates the camera and, for each record of
 *    the newer frame with a match in the older one, the world position
 *    (view + camera) and the rotation matrix, rebuilds the buckets from
 *    them, and runs render_landscape (which re-projects the landscape from
 *    the interpolated camera and adds the landscape objects) into a spare
 *    EGA page.
 *  - The whole game state is saved before and restored after (vars_save /
 *    vars_load), so drawing an in-between picture changes nothing: the
 *    game's state and its random numbers stay exactly the original's.
 *    Sound starts and test hooks are ignored while it draws.
 *  - Enhanced mode (--enhanced, render.h): every picture shown of a game
 *    frame - the frame itself too, redrawn into its own page before it is
 *    shown - is drawn this way with the enhanced landscape
 *    (render_landscape_enhanced) and its buckets.  Its scenes also hold
 *    the "extras": what the logic would have queued had its view windows
 *    been the enhanced landscape's (interp_extra, from the places where the
 *    original's windows leave things out: 0x792F, 0x4F15, 0x4FA2, 0x506E,
 *    0x6FD7).
 *  - The 2D drawn over a frame's 3D before its flip (GAME OVER) is drawn
 *    again over each picture (render_overlay_replay).
 */
#include <math.h>
#include <string.h>
#include "virus.h"
#include "render.h"

int g_interp_active;                   /* drawing an in-between picture */
static int enabled = 1;

void interp_enable(int on) { enabled = on; }

/* ------------------------------------------------------- producer ids */

#define UID_OBJ   0x10000000u
#define UID_PART  0x20000000u
#define UID_SHIP  0x30000000u
static uint32_t next_uid = 1;
static uint32_t part_uid[350], obj_uid[64];
static uint32_t cur_uid;                /* producer of the records being queued */

void interp_particle_new(int i) { if (i >= 0 && i < 350) part_uid[i] = next_uid++; }
void interp_particle_moved(int dst, int src) {
    if (dst >= 0 && dst < 350 && src >= 0 && src < 350) part_uid[dst] = part_uid[src];
}
void interp_object_new(int i) { if (i >= 0 && i < 64) obj_uid[i] = next_uid++; }
void interp_object_moved(int dst, int src) {
    if (dst >= 0 && dst < 64 && src >= 0 && src < 64) obj_uid[dst] = obj_uid[src];
}
void interp_producer_particle(int i) { cur_uid = UID_PART | (i >= 0 && i < 350 ? part_uid[i] : 0); }
void interp_producer_object(int i) { cur_uid = UID_OBJ | (i >= 0 && i < 64 ? obj_uid[i] : 0); }
void interp_producer_ship(void) { cur_uid = UID_SHIP; }
void interp_producer_none(void) { cur_uid = 0; }

/* -------------------------------------------- tags of inserted records */

typedef struct {
    uint16_t ds;                        /* DS offset of the record */
    uint32_t uid;
    uint8_t seq;                        /* n-th record of this producer this frame */
    uint8_t has_view;
    int16_t cam[3];                     /* the camera when it was queued */
    int16_t view[3];                    /* dots: view-space position */
    uint8_t extra, size;                /* an extra (enhanced mode): its record here */
    int8_t bucket;
    uint8_t bytes[28];
} Tag;

#define MAX_TAGS 2048
static Tag tags[MAX_TAGS];
static int ntags;
static int16_t pending_view[3];
static int pending_has_view;

/* The view-space position (X, Y, Z = depth) of the dot about to be queued. */
void interp_dot_view(int16_t x, int16_t y, int16_t z) {
    pending_view[0] = x; pending_view[1] = y; pending_view[2] = z;
    pending_has_view = 1;
}

/* The frame's tags by DS offset and producers by uid (open addressing over
 * 4096 slots; ntags <= 2048): scanning the tags for each was quadratic. */
static int16_t ds_index[4096];          /* -> tags[], -1 empty */
static struct { uint32_t uid; uint8_t seq; } uid_seq[4096];   /* uid 0: empty */

static int tags_ready;

static void tags_reset(void) {
    tags_ready = 1;
    ntags = 0;
    memset(ds_index, 0xFF, sizeof ds_index);
    memset(uid_seq, 0, sizeof uid_seq);
}

static uint8_t next_seq(uint32_t uid) {
    uint32_t h = (uid * 2654435761u) >> 20;
    while (uid_seq[h].uid && uid_seq[h].uid != uid) h = (h + 1) & 4095u;
    if (!uid_seq[h].uid) {
        uid_seq[h].uid = uid;
        uid_seq[h].seq = 0;
        return 0;
    }
    if (uid_seq[h].seq < 255) uid_seq[h].seq++;
    return uid_seq[h].seq;
}

static Tag *new_tag(void) {
    if (!tags_ready) tags_reset();
    Tag *t = &tags[ntags++];
    memset(t, 0, sizeof *t);
    t->uid = cur_uid;
    t->seq = next_seq(cur_uid);
    memcpy(t->cam, g_cam, sizeof t->cam);
    return t;
}

void interp_tag_record(uint16_t ds) {
    if (g_interp_active) return;
    if (ntags < MAX_TAGS && cur_uid) {
        Tag *t = new_tag();
        t->ds = ds;
        uint32_t h = ((uint32_t)ds * 2654435761u) >> 20;
        while (ds_index[h] >= 0) h = (h + 1) & 4095u;
        ds_index[h] = (int16_t)(t - tags);
        t->has_view = (uint8_t)pending_has_view;
        memcpy(t->view, pending_view, sizeof t->view);
    }
    pending_has_view = 0;
}

int interp_extras_wanted(void) { return hw_enhanced && g_enh_playfield && !g_interp_active && render_is_hw(); }

void interp_extra(const uint8_t *rec, int size, int16_t z, const int16_t *dot_view) {
    if (!interp_extras_wanted() || ntags >= MAX_TAGS || !cur_uid || size > 28) return;
    Tag *t = new_tag();
    t->extra = 1;
    t->size = (uint8_t)size;
    int b = enh_bucket_of(z);
    t->bucket = (int8_t)(b < -128 ? -128 : b > 127 ? 127 : b);
    memcpy(t->bytes, rec, (size_t)size);
    if (dot_view) {
        t->has_view = 1;
        memcpy(t->view, dot_view, sizeof t->view);
    }
}

/* --------------------------------------------------------- the scenes */

typedef struct {
    uint32_t uid;
    uint8_t seq, has_view;
    int8_t bucket;
    uint8_t size;
    int16_t cam[3], view[3];
    uint8_t bytes[28];
} Rec;

typedef struct {
    int n, valid;
    int16_t cam[3];
    int16_t spin16[9], wobble[9], spin64[9];
    Rec r[2048];
    int16_t index[4096];                /* (uid, seq) -> r[], open addressing; -1 empty */
} Scene;

static Scene scenes[2];
static void index_scene(Scene *s);
static int cur;                         /* scenes[cur]: newest; scenes[cur ^ 1]: the one before */
static int fresh;                       /* a frame was captured since the last flip */

int interp_take_fresh(void) {
    int f = fresh;
    fresh = 0;
    return f;
}

static const Tag *find_tag(uint16_t ds) {
    if (!tags_ready) tags_reset();
    const Tag *found = NULL;            /* the latest with that offset */
    for (uint32_t h = ((uint32_t)ds * 2654435761u) >> 20;; h = (h + 1) & 4095u) {
        int i = ds_index[h];
        if (i < 0) return found;
        if (tags[i].ds == ds && !tags[i].extra && (!found || &tags[i] > found)) found = &tags[i];
    }
}

static int record_size(uint16_t handler) {
    switch (handler) {
    case 0x1CE8: case 0x1D0E: return 0x1C;
    case 0x1AF7: return 0x0A;
    case 0x25B7: return 2;
    case 0x1D3A: return 0x0E;
    }
    return 6;                           /* the dots and the score popup */
}

/* 0x126B's entry: capture the frame's tagged records (the logic's, queued
 * before the landscape adds its own). */
void interp_capture(void) {
    if (g_interp_active) return;
    cur ^= 1;
    Scene *s = &scenes[cur];
    s->n = 0;
    s->valid = 1;
    memcpy(s->cam, g_cam, sizeof s->cam);
    memcpy(s->spin16, g_mat_spin16, sizeof s->spin16);
    memcpy(s->wobble, g_mat_wobble, sizeof s->wobble);
    memcpy(s->spin64, g_mat_spin64, sizeof s->spin64);
    for (int b = 0; b < 10; b++) {
        uint16_t p = g_buckets_init[b].ptr;
        while (p < g_buckets[b].ptr) {
            const uint8_t *rec = bucket_mem(p);
            int size = record_size(rec_get(rec));
            const Tag *t = find_tag(p);
            if (t && s->n < (int)(sizeof s->r / sizeof s->r[0])) {
                Rec *r = &s->r[s->n++];
                r->uid = t->uid;
                r->seq = t->seq;
                r->has_view = t->has_view;
                r->bucket = (uint8_t)b;
                r->size = (uint8_t)size;
                memcpy(r->cam, t->cam, sizeof r->cam);
                memcpy(r->view, t->view, sizeof r->view);
                memcpy(r->bytes, rec, (size_t)size);
            }
            p = (uint16_t)(p + size);
        }
    }
    for (int i = 0; i < ntags; i++) {   /* the extras (enhanced mode) */
        const Tag *t = &tags[i];
        if (!t->extra || s->n >= (int)(sizeof s->r / sizeof s->r[0])) continue;
        Rec *r = &s->r[s->n++];
        r->uid = t->uid;
        r->seq = t->seq;
        r->has_view = t->has_view;
        r->bucket = t->bucket;
        r->size = t->size;
        memcpy(r->cam, t->cam, sizeof r->cam);
        memcpy(r->view, t->view, sizeof r->view);
        memcpy(r->bytes, t->bytes, t->size);
    }
    index_scene(s);
    tags_reset();
    cur_uid = 0;                        /* the landscape's own records are not tagged */
    fresh = 1;
}

/* Forget the scenes (new life, the title ...): no interpolation across. */
void interp_reset(void) { scenes[0].valid = scenes[1].valid = 0; tags_reset(); }

/* ------------------------------------------------ in-between pictures */

static int16_t lerp16(int16_t a, int16_t b, int k, int n) {
    return (int16_t)(uint16_t)((uint16_t)a + (uint16_t)(int16_t)(((int32_t)(int16_t)(uint16_t)((uint16_t)b - (uint16_t)a) * k) / n));
}

static int far_apart(int16_t a, int16_t b) {
    int16_t d = (int16_t)(uint16_t)((uint16_t)b - (uint16_t)a);
    return d > 0x1000 || d < -0x1000;
}

/* view -> world: x = X + cam_x, y = Y + cam_y, z = Z + cam_z - E00h */
static void to_world(const int16_t v[3], const int16_t cam[3], int16_t w[3]) {
    w[0] = (int16_t)(uint16_t)((uint16_t)v[0] + (uint16_t)cam[0]);
    w[1] = (int16_t)(uint16_t)((uint16_t)v[1] + (uint16_t)cam[1]);
    w[2] = (int16_t)(uint16_t)((uint16_t)v[2] + (uint16_t)cam[2] - 0xE00u);
}
static void to_view(const int16_t w[3], const int16_t cam[3], int16_t v[3]) {
    v[0] = (int16_t)(uint16_t)((uint16_t)w[0] - (uint16_t)cam[0]);
    v[1] = (int16_t)(uint16_t)((uint16_t)w[1] - (uint16_t)cam[1]);
    v[2] = (int16_t)(uint16_t)((uint16_t)w[2] - (uint16_t)cam[2] + 0xE00u);
}

/* The point at view position v of record a (older) and b (newer) at k/n,
 * seen from the camera cam. */
static void lerp_point(const int16_t va[3], const int16_t ca[3], const int16_t vb[3], const int16_t cb[3],
                       int k, int n, const int16_t cam[3], int16_t out[3]) {
    int16_t wa[3], wb[3], w[3];
    to_world(va, ca, wa);
    to_world(vb, cb, wb);
    for (int i = 0; i < 3; i++) w[i] = far_apart(wa[i], wb[i]) ? wb[i] : lerp16(wa[i], wb[i], k, n);
    to_view(w, cam, out);
}

static uint32_t key_hash(uint32_t uid, uint8_t seq) {
    uint32_t h = (uid ^ ((uint32_t)seq << 24)) * 2654435761u;
    return h >> 20;                     /* 12 bits */
}

/* The scene's records by producer and sequence, for match (a linear
 * search per record was quadratic: most of an in-between picture's time
 * with hundreds of particles). */
static void index_scene(Scene *s) {
    memset(s->index, 0xFF, sizeof s->index);
    for (int i = 0; i < s->n; i++) {
        uint32_t h = key_hash(s->r[i].uid, s->r[i].seq);
        while (s->index[h] >= 0) h = (h + 1) & 4095u;
        s->index[h] = (int16_t)i;
    }
}

static const Rec *match(const Scene *s, uint32_t uid, uint8_t seq) {
    for (uint32_t h = key_hash(uid, seq);; h = (h + 1) & 4095u) {
        int i = s->index[h];
        if (i < 0) return NULL;
        if (s->r[i].uid == uid && s->r[i].seq == seq) return &s->r[i];
    }
}

static uint16_t clamp_off(int16_t z) {
    int16_t b = sar16((int16_t)(uint16_t)((uint16_t)z - 0x900u), 8);
    if (b < 0) b = 0;
    if (b > 9) b = 9;
    return (uint16_t)(b * 4);
}

static void queue(const Rec *rb, const Rec *ra, int k, int n, const int16_t cam[3], int enh, int rec_index) {
    uint8_t bytes[28];
    memcpy(bytes, rb->bytes, rb->size);
    uint16_t handler = rec_get(bytes);
    uint16_t off = (uint16_t)((rb->bucket < 0 ? 0 : rb->bucket > 9 ? 9 : rb->bucket) * 4);
    int eb = rb->bucket;                /* the enhanced mode's bucket */
    if (handler == 0x1CE8 && rb->size == 0x1C) {
        int16_t va[3], vb[3], v[3];
        for (int i = 0; i < 3; i++) vb[i] = (int16_t)rec_get(bytes + 0x16 + 2 * i);
        if (ra) {
            for (int i = 0; i < 3; i++) va[i] = (int16_t)rec_get(ra->bytes + 0x16 + 2 * i);
            lerp_point(va, ra->cam, vb, rb->cam, k, n, cam, v);
            for (int i = 0; i < 9; i++) {
                int16_t ma = (int16_t)rec_get(ra->bytes + 4 + 2 * i), mb = (int16_t)rec_get(bytes + 4 + 2 * i);
                rec_put(bytes + 4 + 2 * i, (uint16_t)(int16_t)(ma + ((int32_t)(mb - ma) * k) / n));
            }
        } else {
            lerp_point(vb, rb->cam, vb, rb->cam, k, n, cam, v);
        }
        for (int i = 0; i < 3; i++) rec_put(bytes + 0x16 + 2 * i, (uint16_t)v[i]);
        off = clamp_off(v[2]);
        eb = enh_bucket_of(v[2]);
    } else if (handler == 0x1D3A && rb->size == 0x0E) {
        for (int e = 0; e < 2; e++) {
            int16_t va[3], vb[3], v[3];
            for (int i = 0; i < 3; i++) vb[i] = (int16_t)rec_get(bytes + 2 + 6 * e + 2 * i);
            if (ra) for (int i = 0; i < 3; i++) va[i] = (int16_t)rec_get(ra->bytes + 2 + 6 * e + 2 * i);
            lerp_point(ra ? va : vb, ra ? ra->cam : rb->cam, vb, rb->cam, k, n, cam, v);
            for (int i = 0; i < 3; i++) rec_put(bytes + 2 + 6 * e + 2 * i, (uint16_t)v[i]);
            if (e == 0) { off = clamp_off(v[2]); eb = enh_bucket_of(v[2]); }
        }
    } else if (rb->size == 6 && rb->has_view) {
        int16_t v[3];
        lerp_point(ra && ra->has_view ? ra->view : rb->view, ra && ra->has_view ? ra->cam : rb->cam,
                   rb->view, rb->cam, k, n, cam, v);
        if (enh) {                                   /* the enhanced view window */
            if (v[0] < -g_enh_x_half || v[0] >= g_enh_x_half || v[2] < ENH_Z_NEAR || v[2] >= g_enh_z_far) return;
        } else if ((uint16_t)(v[0] + 0x480) >= 0x900 || v[2] < 0x900 || v[2] >= 0x1300) {
            return;                                  /* the view window */
        }
        rec_put(bytes + 2, (uint16_t)proj(v[0], v[2], 0xA0));
        rec_put(bytes + 4, (uint16_t)proj(v[1], v[2], 0x46));
        off = clamp_off(v[2]);
        eb = enh_bucket_of(v[2]);
    }
    enh_queue_rec = rec_index;
    uint8_t *p = enh ? enh_reserve(eb, rb->size) : bucket_reserve(off, rb->size);
    enh_queue_rec = -1;
    if (p) memcpy(p, bytes, rb->size);
}

static void lerp_matrix(int16_t *m, const int16_t *a, const int16_t *b, int k, int n) {
    for (int i = 0; i < 9; i++) m[i] = (int16_t)(a[i] + ((int32_t)(b[i] - a[i]) * k) / n);
}

static uint8_t saved[0x18000];

static int enh_on(void) { return hw_enhanced && g_enh_playfield && render_is_hw(); }

/* Draw the picture k/n of the way from the previous frame to the newest
 * into the page at segment `page` (a copy of the newest frame's page
 * `from` first, for the status strip; the same page for the enhanced
 * picture of the frame itself).  Returns 0 when there is nothing to draw. */
/* The motion of scene record rb from the frame (k = n) to picture k/n:
 * its origin in view space then and now, and the rotation between. */
static void motion(const Rec *rb, const Rec *ra, int k, int n, const int16_t camb[3], const int16_t camk[3],
                   RenderXform *x) {
    memset(x, 0, sizeof *x);
    x->r[0] = x->r[4] = x->r[8] = 1.0f;
    uint16_t handler = rec_get(rb->bytes);
    int16_t va[3], vb[3], ob[3], ok[3];
    const int16_t *ca = ra ? ra->cam : rb->cam;
    if (handler == 0x1CE8 && rb->size == 0x1C) {
        for (int i = 0; i < 3; i++) vb[i] = (int16_t)rec_get(rb->bytes + 0x16 + 2 * i);
        for (int i = 0; i < 3; i++) va[i] = ra ? (int16_t)rec_get(ra->bytes + 0x16 + 2 * i) : vb[i];
        if (ra) {                                    /* R = Mk Mb^T, Mk as queue() blends it */
            float mb[9], mk[9];
            for (int i = 0; i < 9; i++) {
                int16_t ma = (int16_t)rec_get(ra->bytes + 4 + 2 * i), m2 = (int16_t)rec_get(rb->bytes + 4 + 2 * i);
                mb[i] = (float)m2 / 32768.0f;
                mk[i] = (float)(int16_t)(ma + ((int32_t)(m2 - ma) * k) / n) / 32768.0f;
            }
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++)
                    x->r[3 * r + c] = mk[3 * r] * mb[3 * c] + mk[3 * r + 1] * mb[3 * c + 1] + mk[3 * r + 2] * mb[3 * c + 2];
        }
    } else if (handler == 0x1D3A && rb->size == 0x0E) {
        for (int i = 0; i < 3; i++) vb[i] = (int16_t)rec_get(rb->bytes + 2 + 2 * i);
        for (int i = 0; i < 3; i++) va[i] = ra ? (int16_t)rec_get(ra->bytes + 2 + 2 * i) : vb[i];
    } else if (rb->has_view) {
        memcpy(vb, rb->view, sizeof vb);
        if (ra && ra->has_view) memcpy(va, ra->view, sizeof va);
        else { memcpy(va, vb, sizeof va); ca = rb->cam; }
    } else {
        return;                                      /* as the world */
    }
    lerp_point(vb, rb->cam, vb, rb->cam, n, n, camb, ob);
    lerp_point(va, ca, vb, rb->cam, k, n, camk, ok);
    for (int i = 0; i < 3; i++) { x->ob[i] = ob[i]; x->ok[i] = ok[i]; }
    x->moving = 1;
}

static int draw_picture(int k, int n, uint16_t from, uint16_t page, int enh) {
    const Scene *a = &scenes[cur ^ 1], *b = &scenes[cur];
    if (!b->valid) return 0;
    int apart = !a->valid;
    for (int i = 0; i < 3 && !apart; i++)
        if (far_apart(a->cam[i], b->cam[i])) apart = 1;   /* a jump (new life ...) */
    if (apart) {
        if (k != n) return 0;
        a = b;                                       /* the newest frame alone */
    }
    if (enh && k != n) {                             /* the frame's recorded picture, moved */
        static RenderXform xf[sizeof b->r / sizeof b->r[0]];
        int16_t camk[3];
        for (int i = 0; i < 3; i++) camk[i] = lerp16(a->cam[i], b->cam[i], k, n);
        for (int i = 0; i < b->n; i++) motion(&b->r[i], match(a, b->r[i].uid, b->r[i].seq), k, n, b->cam, camk, &xf[i]);
        float cs[3];
        for (int i = 0; i < 3; i++) cs[i] = (float)(int16_t)(uint16_t)((uint16_t)b->cam[i] - (uint16_t)camk[i]);
        hw_picture_time = (float)fmod(sys_seconds(), 1000.0);
        if (render_geo_replay(from, page, xf, b->n, cs)) return 1;
    }
    if (vars_size() > sizeof saved) return 0;
    vars_save(saved);
    g_interp_active = 1;

    int16_t cam[3];
    for (int i = 0; i < 3; i++) cam[i] = lerp16(a->cam[i], b->cam[i], k, n);
    memcpy(g_cam, cam, sizeof cam);
    lerp_matrix(g_mat_spin16, a->spin16, b->spin16, k, n);
    lerp_matrix(g_mat_wobble, a->wobble, b->wobble, k, n);
    lerp_matrix(g_mat_spin64, a->spin64, b->spin64, k, n);
    memcpy(g_buckets, g_buckets_init, sizeof g_buckets);
    if (enh) enh_store_clear();
    for (int i = 0; i < b->n; i++) queue(&b->r[i], match(a, b->r[i].uid, b->r[i].seq), k, n, cam, enh, i);
    g_scan_dots_end = g_scan_dots_last_end;
    R2->copy_page(from, page);
    g_draw_page = page;
    clear_view();
    if (enh) {
        render_geo_begin(page);          /* recorded, for the in-between pictures */
        render_landscape_enhanced();
        render_geo_end();
    } else {
        render_landscape();
    }
    render_overlay_replay(page);

    g_interp_active = 0;
    vars_load(saved);
    return 1;
}

int interp_draw(int k, int n, uint16_t from, uint16_t page) {
    if (!enabled) return 0;
    return draw_picture(k, n, from, page, enh_on());
}

int interp_draw_enhanced(uint16_t page) {
    if (!enh_on()) return 0;
    return draw_picture(1, 1, page, page, 1);
}
