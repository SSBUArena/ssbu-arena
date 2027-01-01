/* set_menu_sound.h's. A .nus3audio holds its sounds by name, each here an IDSP: a header, then blocks of 8 bytes, a scale and
 * 14 steps of 4 bits (Nintendo's ADPCM), one or two channels at 48 kHz (or close to it: money_plus_loop says 47,820; played as it is). The .nus3bank has each sound's own level, in dB. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "os_types.h"
#include "ranked_sets.h"
#include "set_menu_sound.h"
int os_log(const char *fmt, ...);      /* os_port.c */
int r1_ra_phase(void);                 /* r1_state.c: not 0: a pass that is run again, or ahead */

#define GAME_DB (-18.3f)                /* what the game itself takes off its menu sounds (measured in recordings of its sound) */
/* The first is the pause menu's in the game's own code; the others are the menus' usual ones for what is done */
static const char *const NAME[MENU_SOUNDS] = {"se_system_pause", "se_system_cursor", "se_system_fixed", "se_system_cancel", "se_system_beep",
    "se_system_drop",
    "se_system_allbattle_countup", "se_system_allbattle_reach", "se_system_money_plus_loop", "se_system_money_plus_stop", "se_system_favorite_off",
    "se_matchup_mark_fast", "se_matchup_display"};   /* (the game's own versus card's, which are left out there: hle_set_between.c) */   /* (the other player's strike: a thud, picked by ear from four over the stage page and its song; the game plays it too low for that) */
/* The game stops, and its music with it, as its own menu comes; here both go on, and at the game's levels opening and moving were lost
 * under them. With these, dB, the first five are about as loud as each other and some 10 dB over a fight's music (for the ear: A-weighted, 50 ms) */
static const float MORE_DB[MENU_SOUNDS] = {11, 11, 2, 8, 8, 8.2f, 3, 0, 2, 4, 8, 3, 3};   /* (a set's end has no music: about as loud as the page's own sounds) */
static struct { i16 *px; unsigned n, at; float gain; volatile LONG due; } tone[MENU_SOUNDS];   /* at: the output's thread alone; n: silent there */
static volatile LONG ready;            /* set last: from then on tone[] is only read, but for at and due */

int set_mixed_sounds_on(void) { return ranked_sets_on(); }
static u32 le32(const u8 *b) { return b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24; }
static u32 be32(const u8 *b) { return b[3] | (u32)b[2] << 8 | (u32)b[1] << 16 | (u32)b[0] << 24; }

/* px: its samples, each for left and right. Two channels take turns, `turn` bytes each; one alone is heard on both sides */
static i16 *idsp(const u8 *b, u64 n, unsigned *count) {
    if (n < 0xA0 || memcmp(b, "IDSP", 4) || be32(b + 12) < 47520 || be32(b + 12) > 48480) return NULL;
    u32 channels = be32(b + 8), samples = be32(b + 16), turn = be32(b + 0x1C), start = be32(b + 0x28);
    u64 bytes = (u64)(samples + 13) / 14 * 8;
    if (channels == 1) turn = 8;
    if (channels < 1 || channels > 2 || (channels == 2 && n < 0x100) || !samples || samples > 48000 * 6 || !turn || turn & 7 || turn > 0x10000 || start > n) return NULL;
    u64 last = bytes / 8 - 1;      /* (the last block of the last channel has to be there) */
    if ((last * 8 / turn * channels + channels - 1) * turn + last * 8 % turn + 8 > n - start) return NULL;
    i16 *px = malloc((size_t)samples * 2 * sizeof *px);
    for (u32 ch = 0; px && ch < channels; ch++) {
        const u8 *of = b + 0x5C + 0x60 * ch;
        int h1 = 0, h2 = 0;
        for (u32 i = 0; i < samples; i++) {
            u32 at = i / 14 * 8;
            const u8 *q = b + start + (size_t)(at / turn * channels + ch) * turn + at % turn, *co = of + (q[0] >> 4 & 7) * 4;
            int c1 = (i16)(co[0] << 8 | co[1]), c2 = (i16)(co[2] << 8 | co[3]), d = q[1 + i % 14 / 2];
            d = i % 14 & 1 ? d & 15 : d >> 4;
            if (d > 7) d -= 16;
            long long v = ((long long)d * (1 << (q[0] & 15)) * 2048 + 1024 + (long long)c1 * h1 + (long long)c2 * h2) >> 11;
            h2 = h1; h1 = v < -32768 ? -32768 : v > 32767 ? 32767 : (int)v;
            px[i * 2 + ch] = (i16)h1;
            if (channels == 1) px[i * 2 + 1] = (i16)h1;
        }
    }
    *count = samples;
    return px;
}
static float level(const u8 *b, u64 n, const char *name) {   /* its own, dB */
    u64 len = strlen(name) + 1;
    for (u64 i = 0; i + len + 24 <= n; i++) {
        if (b[i] != (u8)*name || memcmp(b + i, name, len)) continue;
        u64 at = ((i + len + 3) & ~3ull) + 16;
        u32 v = le32(b + at);
        float f;
        memcpy(&f, &v, 4);
        return f > -60 && f < 12 ? f : -6;
    }
    return -6;
}
int set_menu_sounds_read(const u8 *a, u64 n, const u8 *bank, u64 bank_n) {
    const u8 *where = NULL, *names = NULL;
    u32 count = 0, named = 0, there = 0;
    if (ready || !a || n < 12 || memcmp(a, "NUS3", 4)) return 0;
    for (u64 at = 12; at + 8 <= n; at += 8 + (u64)le32(a + at + 4)) {
        u32 size = le32(a + at + 4);
        if (size > n - at - 8) break;
        if (!memcmp(a + at, "ADOF", 4)) { where = a + at + 8; count = size / 8; }
        if (!memcmp(a + at, "NMOF", 4)) { names = a + at + 8; named = size / 4; }
    }
    if (named < count) count = named;
    for (u32 i = 0; where && names && i < count; i++) {
        u32 at = le32(names + 4 * i), from = le32(where + 8 * i), size = le32(where + 8 * i + 4);
        for (int j = 0; j < MENU_SOUNDS; j++) {
            size_t len = strlen(NAME[j]) + 1;
            if (tone[j].px || at > n || n - at < len || memcmp(a + at, NAME[j], len) || from > n || size > n - from) continue;
            if (!(tone[j].px = idsp(a + from, size, &tone[j].n))) continue;
            tone[j].at = tone[j].n;
            tone[j].gain = powf(10, ((bank ? level(bank, bank_n, NAME[j]) : -6) + GAME_DB + MORE_DB[j]) / 20);
            there++;
        }
    }
    for (int j = 0; j < MENU_SOUNDS; j++) if (!tone[j].px) os_log("[set] the menu's sounds: %s is not there, or not as it should be: silent\n", NAME[j]);
    InterlockedExchange(&ready, 1);
    return (int)there;
}
void set_menu_sound(int which) {
    if (!ranked_sets_on() || !ready || r1_ra_phase() || which < 0 || which >= MENU_SOUND_THEIRS || !tone[which].px) return;
    InterlockedExchange(&tone[which].due, 1);
    static const char *const SAID[MENU_SOUND_THEIRS] = {"open", "move", "pick", "back", "no"};
    os_log("[set] menu: sound: %s\n", SAID[which]);
}
void set_end_sound(int which) {
    if (!ranked_sets_on() || !ready || which < END_SOUND_POINT || which >= MENU_SOUNDS || !tone[which].px) return;
    InterlockedExchange(&tone[which].due, 1);
    static const char *const SAID[] = {"the point", "it lands", NULL, "the rating went up", "the rating went down"};
    if (which >= VERSUS_SOUND) { os_log("[set] versus: %s\n", which == VERSUS_HIT ? "the hit" : "the whoosh"); return; }
    if (SAID[which - END_SOUND_POINT]) os_log("[set] the end: sound: %s\n", SAID[which - END_SOUND_POINT]);
}
int set_theirs_sound(void) {
    if (!ranked_sets_on() || !ready || !tone[MENU_SOUND_THEIRS].px) return 0;
    if (r1_ra_phase()) return 1;       /* (it was heard) */
    InterlockedExchange(&tone[MENU_SOUND_THEIRS].due, 1);
    return 1;
}
void set_menu_sound_mix(i16 *out, unsigned frames, float volume) {
    if (!ready) return;
    for (int j = 0; j < MENU_SOUNDS; j++) {
        if (tone[j].due && InterlockedExchange(&tone[j].due, 0)) tone[j].at = 0;   /* (again from its start) */
        for (unsigned i = 0; i < frames && tone[j].at < tone[j].n; i++) {
            const i16 *px = tone[j].px + 2 * tone[j].at++;
            for (int k = 0; k < 2; k++) {
                float s = (float)out[i * 2 + k] + (float)px[k] * tone[j].gain * volume;
                out[i * 2 + k] = (i16)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
            }
        }
    }
}
