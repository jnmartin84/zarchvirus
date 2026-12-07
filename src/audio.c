/*
 * audio.c - the sound output: the PC speaker, or the enhanced sound's
 * voices (esnd.c), as 16-bit stereo at 44.1 kHz for the sound card
 * (platform.h) or a WAV file.
 *
 * The PC speaker.  The original makes its sounds by programming PIT
 * channel 2 (square wave, reload value N gives 1193182/N Hz) and gating it
 * onto the speaker through port 61h bits 0-1; the sound sequencer in its
 * timer handler (0x8B7E) does this about 55.5 times a second.
 * speaker_set() records what the hardware would be doing; audio_advance()
 * turns elapsed time into samples of that square wave.
 *
 * Enhanced sound (g_esnd_on): the speaker is not heard; a software mixer
 * plays esnd.c's voices instead (linear interpolation, gains ramped over
 * each timer period so that changes don't click).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "virus.h"
#include "platform.h"
#include "esnd.h"

#define RATE 44100
#define AMP  6000

static int dev_ok;
static FILE *wav;
static uint32_t wav_frames;
static uint16_t spk_reload;
static int spk_on;
static double phase;           /* 0..1 within the square wave's period */
static double frac;            /* fractional samples carried between calls */
/* one-pole low-pass, standing in for the speaker cone and keeping the
 * square wave from aliasing too harshly */
static double lp;

void speaker_set(uint16_t pit2_reload, int on) {
    spk_reload = pit2_reload;
    spk_on = on;
}

/* ------------------------------------------------------------- mixer */

typedef struct {
    int active, sample;
    double pos, step;            /* in samples of ES_RATE */
    float gl, gr;                /* the gains reached */
    float tl, tr;                /* the gains to reach by the end of the next block */
} Voice;

static Voice voice[ES_VOICES];

static void gains(float vol, float pan, float *l, float *r) {
    *l = vol * sqrtf(0.5f * (1.0f - pan));
    *r = vol * sqrtf(0.5f * (1.0f + pan));
}

static void m_start(int v, int sample, float vol, float pan, float rate) {
    Voice *o = &voice[v];
    o->active = 1;
    o->sample = sample;
    o->pos = 0;
    o->step = rate * (double)ES_RATE / RATE;
    gains(vol, pan, &o->tl, &o->tr);
    o->gl = o->tl;                /* a start is sudden */
    o->gr = o->tr;
}

static void m_update(int v, float vol, float pan, float rate) {
    Voice *o = &voice[v];
    o->step = rate * (double)ES_RATE / RATE;
    gains(vol, pan, &o->tl, &o->tr);
}

static void m_stop(int v) { voice[v].active = 0; }

static const EsBackend mixer = { m_start, m_update, m_stop };

static void mix(float *out, int n) {
    for (int v = 0; v < ES_VOICES; v++) {
        Voice *o = &voice[v];
        if (!o->active) continue;
        const EsSample *s = &es_sample[o->sample];
        float dl = (o->tl - o->gl) / (float)n, dr = (o->tr - o->gr) / (float)n;
        for (int i = 0; i < n; i++) {
            uint32_t k = (uint32_t)o->pos;
            if (k + 1 >= s->len) {
                if (!s->loop) { o->active = 0; break; }
                o->pos -= s->len;
                k = (uint32_t)o->pos;
            }
            float f = (float)(o->pos - k);
            uint32_t k1 = k + 1 < s->len ? k + 1 : 0;
            float x = ((float)s->pcm[k] + ((float)s->pcm[k1] - (float)s->pcm[k]) * f) / 32768.0f;
            o->gl += dl;
            o->gr += dr;
            out[2 * i] += x * o->gl;
            out[2 * i + 1] += x * o->gr;
            o->pos += o->step;
        }
        o->gl = o->tl;
        o->gr = o->tr;
    }
}

/* ------------------------------------------------------------ output */

static void wav_header(FILE *f, uint32_t frames) {
    uint32_t data = frames * 4;
    uint8_t h[44] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                      16, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 16, 0,
                      'd', 'a', 't', 'a', 0, 0, 0, 0 };
    uint32_t v[] = { 36 + data, RATE, RATE * 4, data };
    int at[] = { 4, 24, 28, 40 };
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) h[at[i] + k] = (uint8_t)(v[i] >> (8 * k));
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, 44, f);
}

void audio_init(int use_device, const char *wav_path) {
    if (g_esnd_on) esnd_init(&mixer);
    if (wav_path) {
        wav = fopen(wav_path, "wb");
        if (wav) wav_header(wav, 0);
    } else if (use_device) {
        dev_ok = plat_audio_open(RATE);
    }
}

void audio_advance(double seconds) {
    if (g_esnd_on) esnd_tick(seconds);
    if (!dev_ok && !wav) return;
    frac += seconds * RATE;
    int n = (int)frac;
    frac -= n;
    if (n <= 0) return;
    static int16_t buf[2 * 4096];
    static float acc[2 * 4096];
    if (n > 4096) n = 4096;
    if (g_esnd_on) {
        memset(acc, 0, (size_t)n * 2 * sizeof acc[0]);
        mix(acc, n);
        for (int i = 0; i < 2 * n; i++) {
            float x = tanhf(acc[i]);                 /* a soft limit: loud moments don't clip */
            buf[i] = (int16_t)(x * 32000.0f);
        }
    } else {
        double hz = spk_reload ? 1193182.0 / spk_reload : 1193182.0 / 65536.0;
        int on = spk_on && hz < RATE / 2;
        for (int i = 0; i < n; i++) {
            double target = 0;
            if (on) {
                phase += hz / RATE;
                phase -= floor(phase);
                target = phase < 0.5 ? AMP : -AMP;
            }
            lp += (target - lp) * 0.6;
            buf[2 * i] = buf[2 * i + 1] = (int16_t)lp;
        }
    }
    if (dev_ok) plat_audio_queue(buf, (unsigned)n);
    if (wav) {                         /* little-endian whatever the host */
        for (int i = 0; i < 2 * n; i++) { fputc(buf[i] & 0xFF, wav); fputc((buf[i] >> 8) & 0xFF, wav); }
        wav_frames += (uint32_t)n;
    }
}

void audio_shutdown(void) {
    if (wav) {
        wav_header(wav, wav_frames);
        fclose(wav);
        wav = NULL;
    }
}
