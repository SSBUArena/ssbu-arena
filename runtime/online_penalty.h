/* runtime/online_penalty.h - the parts of online_penalty.c that need no game: the switches and the game's list of penalty
 * records (tests/test_online_penalty.c runs them alone). Nothing of the game's code here: offsets and sizes only.
 *
 * The list (13.0.4 and 13.0.5 alike, read off both main.elf): the online manager's penalty object P (online_penalty.c)
 * holds 100 records of 16 bytes from P + 0xd30, each {i64 network time, u8 kind}; the newest first. A record the game drops
 * (expired) is written as time 0, kind 0, which is what pen_list_clear writes too. */
#ifndef ONLINE_PENALTY_H
#define ONLINE_PENALTY_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define PEN_LIST 0xd30u          /* (P + : the first record) */
#define PEN_RECORDS 100
#define PEN_RECORD_SIZE 16

/* SSBU_NET_PENALTY: "game" = the game's own online penalty and its temporary bans, as the game has them (nothing hooked);
 * anything else, or unset = off (the default): no ban, the records dropped */
static inline int pen_mode_game(const char *env) { return env && !strcmp(env, "game"); }
/* SSBU_NET_PENALTY_LOG=0: no "[net] penalty:" lines */
static inline int pen_log_on(const char *env) { return !(env && env[0] == '0'); }

/* SSBU_NET_PENALTY_TEST=<n>[,<frames>[,<kind>]] (tests): n records (at most 100) of that kind (1-9, default 6: a match left
 * "disconnected") added once with the game's own call, <frames> (default 1800) steps of the scene manager after the online
 * manager is there. n 0 = no test. */
typedef struct { int n; long frames; unsigned kind; } PenTest;
static inline PenTest pen_test_parse(const char *e) {
    PenTest t = {0, 1800, 6};
    if (!e || !*e) return t;
    t.n = atoi(e);
    if (t.n < 0) t.n = 0;
    if (t.n > PEN_RECORDS) t.n = PEN_RECORDS;
    const char *k = strchr(e, ','), *k2 = k ? strchr(k + 1, ',') : NULL;
    if (k) { long f = atol(k + 1); t.frames = f < 0 ? 0 : f; }
    if (k2) { int v = atoi(k2 + 1); if (v >= 1 && v <= 9) t.kind = (unsigned)v; }
    return t;
}

/* the records in the list (time and kind both set) */
static inline int pen_list_count(const volatile uint8_t *list) {
    int n = 0;
    for (int i = 0; i < PEN_RECORDS; i++) {
        const volatile uint8_t *r = list + PEN_RECORD_SIZE * i;
        uint64_t t; memcpy(&t, (const void *)r, 8);
        n += t && r[8];
    }
    return n;
}
/* the list emptied, as the game drops an expired record (time 0, kind 0); returns the records there were, by kind in by[16] */
static inline int pen_list_clear(volatile uint8_t *list, int by[16]) {
    int n = 0;
    for (int i = 0; i < 16; i++) by[i] = 0;
    for (int i = 0; i < PEN_RECORDS; i++) {
        volatile uint8_t *r = list + PEN_RECORD_SIZE * i;
        uint64_t t; memcpy(&t, (const void *)r, 8);
        uint8_t k = r[8];
        if (!t && !k) continue;
        if (t && k) { n++; by[k & 15]++; }
        for (int j = 0; j < 8; j++) r[j] = 0;
        r[8] = 0;
    }
    return n;
}
/* " kind 6 x2 kind 7 x1" */
static inline void pen_kinds_text(char *s, size_t cap, const int by[16]) {
    size_t m = 0;
    if (!cap) return;
    s[0] = 0;
    for (int i = 0; i < 16 && m < cap; i++)
        if (by[i]) { int w = snprintf(s + m, cap - m, " kind %d x%d", i, by[i]); if (w < 0) break; m += (size_t)w; }
}

#endif
