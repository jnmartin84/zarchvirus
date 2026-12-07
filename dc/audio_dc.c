/*
 * audio_dc.c - sound on the Dreamcast, on the AICA (the channels are
 * programmed through their registers, as in the Alpha Waves port; KOS's
 * sound driver is loaded and the channels used are reserved from it).
 *
 * Enhanced sound (src/esnd.c, the Dreamcast build's default): its effects
 * are made at start-up and copied into sound memory once (16-bit); each
 * voice is an AICA channel, started, retuned and stopped by esnd.c.
 *
 * Otherwise the PC speaker: one channel looping one period of a square
 * wave, its pitch set to the speaker's frequency and keyed on and off as
 * the original's sequencer drives it (55 times a second).
 *
 * Everything runs in the game's thread (sys_pump: the timer tick, then
 * audio_advance).
 */
#include <kos.h>
#include <dc/g2bus.h>
#include <dc/spu.h>
#include <dc/sound/sound.h>
#include <dc/sound/sfxmgr.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../src/virus.h"
#include "../src/esnd.h"

#define AICA_REGS 0xA0700000u          /* channel n's registers at + 0x80 n */
#define SQUARE_LEN 32                  /* the speaker's square wave: samples a period */

static int ready;
static uint32_t sample_addr[ES_SAMPLES];
static int channel[ES_VOICES];
static int spk_channel = -1;
static uint32_t spk_addr;
static uint16_t spk_reload;
static int spk_on, spk_playing;
static uint16_t spk_last_reload;

static void reg_write(int ch, unsigned reg, uint32_t value) {
    g2_write_32(AICA_REGS + 0x80u * (unsigned)ch + reg, value);
}

static uint32_t reg_read(int ch, unsigned reg) {
    return g2_read_32(AICA_REGS + 0x80u * (unsigned)ch + reg);
}

/* 44100 * 2^oct * (1 + fns / 1024) */
static uint32_t pitch_reg(float rate) {
    int oct = (int)floorf(log2f(rate / 44100.0f));
    if (oct < -8) oct = -8;
    if (oct > 7) oct = 7;
    int fns = (int)lrintf((rate / (44100.0f * exp2f((float)oct)) - 1) * 1024);
    if (fns < 0) fns = 0;
    if (fns > 1023) fns = 1023;
    return (uint32_t)((oct & 15) << 11 | fns);
}

/* gain -> total level, 0.375 dB steps */
static uint32_t level_reg(float gain) {
    if (gain <= 1e-5f) return 255;
    int tl = (int)lrintf(-20.0f * log10f(gain) / 0.375f);
    if (tl < 0) tl = 0;
    if (tl > 255) tl = 255;
    return (uint32_t)tl;
}

/* direct send level 15 and pan: 0 centre, 1..15 to the right, 11h..1Fh to
 * the left */
static uint32_t pan_reg(float pan) {
    int p = (int)lrintf(fabsf(pan) * 15.0f);
    if (p > 15) p = 15;
    return 0x0F00u | (uint32_t)(pan < 0 ? 0x10 | p : p);
}

static void key_off(int ch) {
    reg_write(ch, 0x00, (reg_read(ch, 0x00) & ~0x4000u) | 0x8000u);
}

/* A 16-bit sample at sound memory `addr`, `len` samples, looping or not. */
static void key_on(int ch, uint32_t addr, uint32_t len, int loop, float rate, float vol, float pan) {
    key_off(ch);
    reg_write(ch, 0x04, addr & 0xFFFF);
    reg_write(ch, 0x08, 0);                          /* loop start */
    reg_write(ch, 0x0C, len > 0xFFFF ? 0xFFFF : len);   /* loop end */
    reg_write(ch, 0x10, 0x1F);                       /* no envelope */
    reg_write(ch, 0x14, 0x1F);
    reg_write(ch, 0x18, pitch_reg(rate));
    reg_write(ch, 0x1C, 0);                          /* no LFO */
    reg_write(ch, 0x20, 0);                          /* no DSP send */
    reg_write(ch, 0x24, pan_reg(pan));
    reg_write(ch, 0x28, level_reg(vol) << 8 | 0x24);    /* filter off */
    /* 16-bit (PCMS 0), loop or not, KYONB + KYONEX */
    reg_write(ch, 0x00, 0x4000u | (loop ? 0x0200u : 0) | (addr >> 16));
    reg_write(ch, 0x00, reg_read(ch, 0x00) | 0x8000u);
}

/* ------------------------------------------------- enhanced sound */

static void es_start(int v, int sample, float vol, float pan, float rate) {
    if (v < 0 || v >= ES_VOICES || channel[v] < 0) return;
    const EsSample *s = &es_sample[sample];
    key_on(channel[v], sample_addr[sample], s->len, s->loop, rate * ES_RATE, vol * 0.9f, pan);
}

static void es_update(int v, float vol, float pan, float rate) {
    if (v < 0 || v >= ES_VOICES || channel[v] < 0) return;
    reg_write(channel[v], 0x18, pitch_reg(rate * ES_RATE));
    reg_write(channel[v], 0x24, pan_reg(pan));
    reg_write(channel[v], 0x28, level_reg(vol * 0.9f) << 8 | 0x24);
}

static void es_stop(int v) {
    if (v >= 0 && v < ES_VOICES && channel[v] >= 0) key_off(channel[v]);
}

static const EsBackend aica = { es_start, es_update, es_stop };

/* --------------------------------------------------------- the speaker */

void speaker_set(uint16_t pit2_reload, int on) {
    spk_reload = pit2_reload;
    spk_on = on;
}

static void speaker_tick(void) {
    if (spk_channel < 0) return;
    float hz = (float)(1193182.0 / (spk_reload ? spk_reload : 65536));
    int on = spk_on && hz < 20000.0f;
    if (!on) {
        if (spk_playing) key_off(spk_channel);
        spk_playing = 0;
        return;
    }
    if (!spk_playing) {
        key_on(spk_channel, spk_addr, SQUARE_LEN, 1, hz * SQUARE_LEN, 0.25f, 0);
        spk_playing = 1;
    } else if (spk_reload != spk_last_reload) {
        reg_write(spk_channel, 0x18, pitch_reg(hz * SQUARE_LEN));
    }
    spk_last_reload = spk_reload;
}

/* --------------------------------------------------------------- setup */

static uint32_t upload(const int16_t *pcm, uint32_t samples) {
    uint32_t bytes = (samples * 2 + 3) & ~3u;
    uint32_t addr = snd_mem_malloc(bytes);
    if (!addr) return 0;
    spu_memload(addr, (void *)pcm, bytes);
    return addr;
}

void audio_init(int use_device, const char *wav_path) {
    (void)wav_path;
    if (!use_device) return;
    snd_init();
    for (int v = 0; v < ES_VOICES; v++) channel[v] = -1;
    if (g_esnd_on) {
        esnd_init(&aica);
        uint32_t total = 0;
        for (int i = 0; i < ES_SAMPLES; i++) {
            sample_addr[i] = upload(es_sample[i].pcm, es_sample[i].len);
            if (!sample_addr[i]) {
                printf("audio: sound memory full\n");
                return;
            }
            total += es_sample[i].len * 2;
        }
        for (int v = 0; v < ES_VOICES; v++) channel[v] = snd_sfx_chn_alloc();
        printf("audio: enhanced sound, %u KB of effects\n", (unsigned)(total / 1024));
    } else {
        static int16_t square[SQUARE_LEN];
        for (int i = 0; i < SQUARE_LEN; i++) square[i] = i < SQUARE_LEN / 2 ? 12000 : -12000;
        spk_addr = upload(square, SQUARE_LEN);
        spk_channel = spk_addr ? snd_sfx_chn_alloc() : -1;
        printf("audio: PC speaker\n");
    }
    ready = 1;
}

/* One timer period has passed (after its interrupt ran). */
void audio_advance(double seconds) {
    if (!ready) return;
    if (g_esnd_on) esnd_tick(seconds);
    else speaker_tick();
}

void audio_shutdown(void) {
    if (!ready) return;
    for (int v = 0; v < ES_VOICES; v++)
        if (channel[v] >= 0) key_off(channel[v]);
    if (spk_channel >= 0) key_off(spk_channel);
}
