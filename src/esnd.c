/*
 * esnd.c - enhanced sound (port addition; --enhanced, --enhanced-sound).
 *
 * The PC version's sound is one PC-speaker tone that its timer handler
 * changes 55 times a second (sound.c): three effects - gun, explosion,
 * fuel alarm - and no engine.  Enhanced sound plays effects made here, at
 * start-up, from a fixed seed (no sample files), on the same events: each
 * place where the original starts a sound also tells this module what
 * happened and where (esnd_event), and the thrust tells it the engine runs
 * (esnd_engine).  The original's sequencer keeps running (its state is the
 * game's), only its tone is not heard.
 *
 * Effects: the player's gun (a short falling laser), enemy shots (darker,
 * from where they are fired), hits and explosions (noise through a
 * falling low-pass, a low thump; three sizes), the fuel alarm (two soft
 * tones) and the engine (a seamless rumble loop, faded in and out with
 * the thrust).  Sounds are panned by where they happen relative to the
 * ship, and fade with distance.
 *
 * The voices are played by a backend: the software mixer of audio.c on
 * the desktop, AICA channels on the Dreamcast (dc/audio_dc.c).  Everything
 * runs in the game's thread.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "virus.h"
#include "esnd.h"

int g_esnd_on;

EsSample es_sample[ES_SAMPLES];
static const EsBackend *be;
static int ready;

/* ---------------------------------------------------------- synthesis */

static uint32_t seed = 0x2468ACE1u;
static float noise(void) {                     /* -1 .. 1 */
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (float)(int32_t)seed / 2147483648.0f;
}

static int16_t *alloc(uint32_t n) {
    int16_t *p = calloc(n ? n : 1, sizeof *p);
    if (!p) abort();
    return p;
}

/* float -> 16 bits, with a soft limit */
static int16_t s16(float v) {
    v = tanhf(v * 1.2f) / tanhf(1.2f);
    return (int16_t)(v * 30000.0f);
}

#define SR ((float)ES_RATE)

/* A laser: a pulse wave whose pitch falls from f0 to f1, a click of noise. */
static void make_laser(EsSample *s, float dur, float f0, float f1, float fall, float bright, float gain) {
    uint32_t n = (uint32_t)(dur * SR);
    s->pcm = alloc(n);
    s->len = n;
    s->loop = 0;
    float ph = 0, lp = 0;
    for (uint32_t i = 0; i < n; i++) {
        float t = (float)i / SR;
        float f = f1 + (f0 - f1) * expf(-t * fall);
        ph += f / SR;
        ph -= floorf(ph);
        float w = ph < 0.3f ? 1.0f : -0.43f;             /* pulse, 30% */
        w += 0.5f * sinf(6.2831853f * ph * 2.0f);
        lp += (w - lp) * bright;                          /* softens it */
        float env = (t < 0.002f ? t / 0.002f : 1.0f) * expf(-t * 3.2f / dur);
        float click = t < 0.006f ? noise() * (1.0f - t / 0.006f) * 0.6f : 0.0f;
        s->pcm[i] = s16((lp * env + click) * gain);
    }
}

/* An explosion: noise through a low-pass falling from c0 to c1 Hz, a
 * thump falling from 90 Hz, crackle; it decays with time constant tau. */
static void make_blast(EsSample *s, float dur, float c0, float c1, float tau, float thump, float crackle, float gain) {
    uint32_t n = (uint32_t)(dur * SR);
    s->pcm = alloc(n);
    s->len = n;
    s->loop = 0;
    float lp1 = 0, lp2 = 0, ph = 0;
    for (uint32_t i = 0; i < n; i++) {
        float t = (float)i / SR;
        float cut = c1 + (c0 - c1) * expf(-t / (tau * 0.6f));
        float a = 1.0f - expf(-6.2831853f * cut / SR);
        float w = noise();
        lp1 += (w - lp1) * a;
        lp2 += (lp1 - lp2) * a;                           /* 12 dB/octave */
        float f = 38.0f + 52.0f * expf(-t * 9.0f);
        ph += f / SR;
        float th = sinf(6.2831853f * ph) * thump * expf(-t / (tau * 0.5f));
        float cr = 0;
        if (crackle > 0 && (seed & 0x3FF) < (uint32_t)(40.0f * crackle * expf(-t / tau))) cr = noise() * 0.8f;
        float env = (t < 0.004f ? t / 0.004f : 1.0f) * expf(-t / tau);
        float tail = i > n - 2205 ? (float)(n - i) / 2205.0f : 1.0f;    /* the last 0.1 s to silence */
        s->pcm[i] = s16(((lp2 * 2.2f + cr) * env + th) * gain * tail);
    }
}

/* The fuel alarm: two soft tones. */
static void make_alarm(EsSample *s) {
    uint32_t n = (uint32_t)(0.13f * SR);
    s->pcm = alloc(n);
    s->len = n;
    s->loop = 0;
    float ph = 0, lp = 0;
    for (uint32_t i = 0; i < n; i++) {
        float t = (float)i / SR;
        float f = t < 0.065f ? 988.0f : 740.0f;
        ph += f / SR;
        ph -= floorf(ph);
        float w = ph < 0.5f ? 1.0f : -1.0f;
        lp += (w - lp) * 0.25f;
        float edge = fminf(1.0f, fminf(t, 0.13f - t) / 0.004f);
        float seam = fabsf(t - 0.065f) < 0.003f ? fabsf(t - 0.065f) / 0.003f : 1.0f;
        s->pcm[i] = s16(lp * 0.45f * edge * seam);
    }
}

/* The engine: one second of rumble (two low-passed noises, a hum at
 * 55/110 Hz, whole cycles in the second), its end cross-faded into its
 * start so that it loops without a seam. */
static void make_engine(EsSample *s) {
    uint32_t n = (uint32_t)SR, fade = n / 8;
    float *tmp = calloc(n + fade, sizeof *tmp);
    if (!tmp) abort();
    float a = 0, b = 0, b2 = 0;
    for (uint32_t i = 0; i < n + fade; i++) {
        float t = (float)i / SR;
        float w = noise();
        a += (w - a) * 0.05f;                             /* ~170 Hz */
        b += (w - b) * 0.012f;                            /* ~40 Hz */
        b2 += (b - b2) * 0.012f;
        float hum = 0.18f * sinf(6.2831853f * 55.0f * t) + 0.09f * sinf(6.2831853f * 110.0f * t);
        tmp[i] = a * 1.6f + b2 * 9.0f + hum;
    }
    s->pcm = alloc(n);
    s->len = n;
    s->loop = 1;
    for (uint32_t i = 0; i < n; i++) {
        float v = tmp[i];
        if (i < fade) {                                    /* the start takes over the end's tail */
            float k = (float)i / (float)fade;
            v = tmp[n + i] * (1.0f - k) + tmp[i] * k;
        }
        s->pcm[i] = s16(v * 0.5f);
    }
    free(tmp);
}

void esnd_init(const EsBackend *backend) {
    be = backend;
    if (ready) return;
    make_laser(&es_sample[ES_S_GUN], 0.10f, 2400.0f, 520.0f, 26.0f, 0.55f, 0.55f);
    make_laser(&es_sample[ES_S_GUN_ENEMY], 0.14f, 1100.0f, 260.0f, 18.0f, 0.3f, 0.6f);
    make_blast(&es_sample[ES_S_HIT], 0.45f, 5000.0f, 500.0f, 0.10f, 0.35f, 0.4f, 0.9f);
    make_blast(&es_sample[ES_S_EXPLODE], 1.6f, 3500.0f, 180.0f, 0.42f, 0.7f, 1.0f, 1.0f);
    make_blast(&es_sample[ES_S_BOMB], 0.9f, 4500.0f, 300.0f, 0.22f, 0.5f, 0.6f, 0.9f);
    make_alarm(&es_sample[ES_S_ALARM]);
    make_engine(&es_sample[ES_S_ENGINE]);
    ready = 1;
}

/* ------------------------------------------------------------- events */

/* Voices: 0 the engine, 1 the player's gun, 2 enemy shots, 3 the alarm,
 * 4.. explosions (the oldest gives way). */
#define V_ENGINE 0
#define V_GUN 1
#define V_ENEMY 2
#define V_ALARM 3
#define V_BLAST0 4

static int next_blast;
static double engine_seen;              /* when the thrust last ran (sys_seconds) */
static float engine_vol, engine_rate = 0.9f;
static int engine_playing;

/* Loudness and pan of a sound at world (x, y, z) heard from the ship. */
static void place(int has, int16_t x, int16_t y, int16_t z, float *vol, float *pan) {
    *vol = 1.0f;
    *pan = 0.0f;
    if (!has) return;
    float dx = (float)(int16_t)(uint16_t)((uint16_t)x - (uint16_t)g_ship_pos[0]);
    float dy = (float)(int16_t)(uint16_t)((uint16_t)y - (uint16_t)g_ship_pos[1]);
    float dz = (float)(int16_t)(uint16_t)((uint16_t)z - (uint16_t)g_ship_pos[2]);
    float d = sqrtf(dx * dx + dy * dy + dz * dz) / 4096.0f;
    *vol = 1.0f / (1.0f + d * d * 1.5f);
    float p = dx / (fabsf(dx) + fabsf(dz) + 1536.0f);
    *pan = p < -0.8f ? -0.8f : p > 0.8f ? 0.8f : p;
}

static void play(int voice, int sample, float vol, float pan, float rate) {
    if (be && vol > 0.01f) be->start(voice, sample, vol, pan, rate);
}

void esnd_event(int ev, int has_pos, int16_t x, int16_t y, int16_t z) {
    if (!g_esnd_on || !ready || g_interp_active || g_sound_off) return;
    float vol, pan;
    place(has_pos, x, y, z, &vol, &pan);
    float vary = 1.0f + 0.04f * noise();                  /* a little each time */
    switch (ev) {
    case ES_GUN:       play(V_GUN, ES_S_GUN, 0.55f, 0, vary); break;
    case ES_GUN_ENEMY: play(V_ENEMY, ES_S_GUN_ENEMY, 0.6f * vol, pan, vary); break;
    case ES_ALARM:     play(V_ALARM, ES_S_ALARM, 0.5f, 0, 1.0f); break;
    case ES_HIT: case ES_EXPLODE: case ES_BOMB: {
        int s = ev == ES_HIT ? ES_S_HIT : ev == ES_BOMB ? ES_S_BOMB : ES_S_EXPLODE;
        play(V_BLAST0 + next_blast, s, (ev == ES_HIT ? 0.7f : 1.0f) * vol, pan, vary);
        next_blast = (next_blast + 1) % (ES_VOICES - V_BLAST0);
        break;
    }
    }
}

void esnd_engine(void) {
    if (!g_interp_active) engine_seen = sys_seconds();
}

void esnd_stop_all(void) {
    if (!be) return;
    for (int v = 0; v < ES_VOICES; v++) be->stop(v);
    engine_playing = 0;
    engine_vol = 0;
}

/* Every timer tick (audio side): the engine follows the thrust - on while
 * the thrust ran in the last 0.15 s, faded in over ~60 ms and out over
 * ~250 ms, its pitch rising a little while it pushes. */
void esnd_tick(double seconds) {
    if (!g_esnd_on || !ready || !be) return;
    if (g_sound_off) {
        if (engine_playing || engine_vol > 0) esnd_stop_all();
        return;
    }
    int on = sys_seconds() - engine_seen < 0.15;
    float target = on ? 0.55f : 0.0f;
    float k = 1.0f - expf(-(float)seconds / (on ? 0.06f : 0.25f));
    engine_vol += (target - engine_vol) * k;
    engine_rate += ((on ? 1.08f : 0.9f) - engine_rate) * k;
    if (engine_vol < 0.005f && !on) {
        if (engine_playing) be->stop(V_ENGINE);
        engine_playing = 0;
        return;
    }
    if (!engine_playing) {
        be->start(V_ENGINE, ES_S_ENGINE, engine_vol, 0, engine_rate);
        engine_playing = 1;
    } else {
        be->update(V_ENGINE, engine_vol, 0, engine_rate);
    }
}
