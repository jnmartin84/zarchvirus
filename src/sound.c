/*
 * sound.c - the timer interrupt and the PC-speaker sound sequencer
 * (0x8B20-0x8E8A).
 *
 * The game reprograms PIT channel 0 to 53FCh (1193182 / 21500 = 55.497 Hz)
 * and hooks INT 08h (0x8B7E).  Each tick counts DS:B8C0 and, unless sound is
 * off, steps three sound channels; the first channel (in the order 0, 1, 2)
 * with a non-zero divisor drives the speaker for the whole tick.
 *
 * A sound is a list of 10-byte entries in a channel's 400-byte buffer
 * (DS:B8C8, DS:BA58, DS:BBE8), ended by FFFFh:
 *   +0 FFFFh end; 0 tone; other values noise (divisor -= rng & 0FFFh);
 *   +2 start divisor; +4 added on even counts; +6 on odd counts;
 *   +8 duration: the entry lasts duration-1 ticks.
 * There are three sounds, built by the start routines below.
 */
#include "virus.h"

typedef struct { uint16_t kind, start, add_even, add_odd, dur; } SndEntry;

#define SND_IDLE 0xFFFFu

/* DS:B8C8 / BA58 / BBE8: 40 entries each.  The original keeps a DS pointer
 * per channel (DS:BD78/BD7A/BD7C, 0 = idle); here the entry index. */
static SndEntry snd_buf[3][40];
static uint16_t snd_pos[3] = { SND_IDLE, SND_IDLE, SND_IDLE };
static uint16_t snd_count[3];          /* DS:B8C2, B8C4, B8C6 */
static uint16_t snd_div[3];            /* DS:BD7E, BD80, BD82 */
static uint16_t snd_last_div = 0xFFFF; /* DS:BD84 */
static uint16_t snd_rng;               /* DS:BD86 */
static uint8_t  speaker_on;            /* DS:BD88 */
static uint8_t  port61;                /* bits 0-1: PIT ch2 gate, speaker data */
static int      installed;
static uint16_t pit_reload;            /* PIT channel 0 (0 = 65536) */

uint16_t timer_pit_reload(void) { return pit_reload; }

static void speaker_update(void) { speaker_set(snd_last_div, (port61 & 3) == 3); }

/* 0x8B20 */
void timer_install(void) {
    for (int c = 0; c < 3; c++) snd_pos[c] = SND_IDLE;
    speaker_on = 0;
    pit_reload = 0x53FC;
    installed = 1;
}

/* 0x8D4F: the old INT 08h vector back, and PIT channel 0 count FFFFh. */
void timer_remove(void) {
    installed = 0;
    pit_reload = 0xFFFF;
}

/* 0x8BB9 / 0x8C13 / 0x8C6D: one channel's tick. */
static void channel_tick(int c) {
    if (snd_pos[c] == SND_IDLE) { snd_div[c] = 0; return; }
    for (;;) {
        const SndEntry *e = &snd_buf[c][snd_pos[c]];
        if (e->kind == 0xFFFF) { snd_div[c] = 0; return; }   /* stays on the terminator */
        snd_count[c]++;
        if (snd_count[c] >= e->dur) {                        /* next entry starts this tick */
            snd_div[c] = 0;
            snd_pos[c]++;
            snd_count[c] = 0;
            continue;
        }
        if (snd_div[c] == 0) snd_div[c] = e->start;
        snd_div[c] = (uint16_t)(snd_div[c] + ((snd_count[c] & 1) ? e->add_odd : e->add_even));
        return;
    }
}

/* 0x8B7E: INT 08h.  (Every third tick it chains to the BIOS handler, which
 * only keeps the time of day; the game never reads it while installed.) */
void timer_tick(void) {
    if (!installed) return;
    g_timer_ticks++;
    if (g_sound_off) return;
    /* x' = (254x + 253) mod 65537, computed with 16-bit carries (0x8B99) */
    snd_rng = (uint16_t)((254u * (uint32_t)snd_rng + 253u) % 65537u);
    uint16_t rng = snd_rng;
    for (int c = 0; c < 3; c++) channel_tick(c);
    int c = snd_div[0] ? 0 : snd_div[1] ? 1 : snd_div[2] ? 2 : -1;
    if (c < 0) {
        port61 &= (uint8_t)~1;                               /* gate off */
        speaker_on = 0;
    } else {
        uint16_t div = snd_div[c];
        if (snd_buf[c][snd_pos[c]].kind != 0) div = (uint16_t)(div - (rng & 0x0FFF));
        if (div != snd_last_div) snd_last_div = div;          /* PIT channel 2, mode 3 */
        if (!speaker_on) { speaker_on = 1; port61 |= 3; }
    }
    speaker_update();
}

static void start(int c, const SndEntry *entries, int n) {
    if (g_interp_active) return;       /* port: an in-between picture is being drawn */
    snd_pos[c] = SND_IDLE;
    for (int i = 0; i < n; i++) snd_buf[c][i] = entries[i];
    snd_buf[c][n].kind = 0xFFFF;
    snd_count[c] = 0;
    snd_div[c] = 0;
    snd_pos[c] = 0;
}

/* 0x8DBC: explosion, channel 0 (72 ticks of noise). */
void sfx_explosion(void) {
    static const SndEntry e[] = {
        { 1, 0x2328, 0, 0, 5 },
        { 1, 0x4650, 0, 0, 0x1E },
        { 1, 0x7530, 0x01F4, 0x0258, 0x28 },
    };
    start(0, e, 3);
}

/* 0x8D7F: the gun, channel 1: one noisy tick, restarted every frame the
 * gun fires (0x31EF) and by 0x7856 (an object close to the ship). */
void sfx_gun(void) {
    static const SndEntry e[] = { { 1, 0x7530, 0x01F4, 0x0258, 2 } };
    start(1, e, 1);
}

/* 0x8E35: low-fuel alarm, channel 2 (17 ticks alternating 373 / 746 Hz). */
void sfx_fuel_alarm(void) {
    static const SndEntry e[] = { { 0, 0x0640, 0xF9C0, 0x0640, 0x12 } };
    start(2, e, 1);
}

/* 0x8E72: all channels idle and the PIT channel 2 gate off.  DS:BD88 stays
 * as it is: a sound started before the next tick may stay silent until all
 * channels have been quiet for a tick (the original's behaviour). */
void sound_stop_all(void) {
    esnd_stop_all();                   /* port: enhanced sound */
    for (int c = 0; c < 3; c++) snd_pos[c] = SND_IDLE;
    port61 &= (uint8_t)~1;
    speaker_update();
}
