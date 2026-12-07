/*
 * esnd.h - enhanced sound (port addition, esnd.c).
 */
#ifndef ESND_H
#define ESND_H
#include <stdint.h>

#define ES_RATE 22050                   /* the samples' rate */
#define ES_VOICES 10

enum { ES_S_GUN, ES_S_GUN_ENEMY, ES_S_HIT, ES_S_EXPLODE, ES_S_BOMB, ES_S_ALARM, ES_S_ENGINE, ES_SAMPLES };

/* 16-bit mono at ES_RATE; `loop`: the whole sample repeats */
typedef struct {
    int16_t *pcm;
    uint32_t len;
    int loop;
} EsSample;
extern EsSample es_sample[ES_SAMPLES];

/* Who plays the voices: vol 0..1, pan -1 (left) .. 1 (right), rate: the
 * playback speed (1 = ES_RATE).  start restarts the voice. */
typedef struct {
    void (*start)(int voice, int sample, float vol, float pan, float rate);
    void (*update)(int voice, float vol, float pan, float rate);
    void (*stop)(int voice);
} EsBackend;

/* Make the samples (once) and play them through `backend`. */
void esnd_init(const EsBackend *backend);
/* Every timer tick, after the tick's events (the engine's fades). */
void esnd_tick(double seconds);

#endif
