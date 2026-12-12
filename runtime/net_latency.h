/* Max opponent ping (the latency limit): the most ping to the Arena server this player accepts of an opponent the server
 * picks for them (Online Ranked and Find an opponent, 1 against 1; never rooms, which players choose). The player's own
 * ping is not counted. Off by default. The game only tells the lobby the limit and shows what the lobby says back; the
 * pairing is the lobby server's (tools/net/ssbu_lobby.py is the reference). The same setting and wire block as
 * OpenSmash-Ultimate's "Max ping" (its runtime/net_latency.h). Plain C, header only (menu.cpp includes it too);
 * tests/test_net_latency.py checks this file alone.
 *
 * graphics.ini max_ping (the in-game menu's two rows write it; SSBU_MAX_PING wins), one value:
 *   off                                  (the default)
 *   <ms> strict [<step> <seconds>]       never matched above <ms> (step and seconds: flexible's, kept)
 *   <ms> flexible [<step> [<seconds>]]   <step> ms more every <seconds> of searching (30 and 60), then no limit;
 *                                        each search starts at <ms> again
 *
 * ON THE WIRE (net_relay.c):
 *   PING (every second) ends, after its u16 own round trip at +21, with 'L' 'L', u16 length 8, u8 mode (1 strict,
 *   2 flexible), u8 0, u16 limit ms, u16 step ms, u16 seconds (all big-endian). Not sent with the limit off, so the lobby
 *   always knows the current setting (a change in the menu counts from the next PING) and each player's own ping (+21).
 *   An older lobby reads only the first 23 bytes.
 *   Type 31 LIMIT, lobby to game: u16 limit ms now (0: none any more), u8 kind (1: nobody within it yet, once, after 45 s
 *   of a strict search; 2: a flexible search widened to it).
 * What the lobby is asked to do: pair two players only when each one's own ping is within the other's limit as it stands
 * then (a player without a limit has none, and is held to the other's). */
#ifndef NET_LATENCY_H
#define NET_LATENCY_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NET_LATENCY_KEY "max_ping"
#define NET_LATENCY_MIN 20
#define NET_LATENCY_MAX 200
#define NET_LATENCY_STEP_MS 10   /* the menu's steps */
enum { NET_LATENCY_OFF, NET_LATENCY_STRICT, NET_LATENCY_FLEXIBLE };
enum { NET_LATENCY_NOBODY = 1, NET_LATENCY_WIDENED = 2 };
#define NET_LATENCY_BLOCK 12     /* the PING's block, bytes */
#define NET_LATENCY_T_LIMIT 31   /* the lobby's notice */

typedef struct NetLatency { int mode, ms, step, seconds; } NetLatency;

static inline int net_latency_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* A value of the setting; anything not understood is off. */
static inline NetLatency net_latency_parse(const char *line) {
    NetLatency l = { NET_LATENCY_OFF, 60, 30, 60 };   /* (what the menu starts from) */
    int ms = 0, step = 30, seconds = 60;
    char mode[16] = "";
    int n = line ? sscanf(line, "%d %15s %d %d", &ms, mode, &step, &seconds) : 0;
    if (n < 1 || ms <= 0) return l;
    l.mode = !strcmp(mode, "strict") ? NET_LATENCY_STRICT : NET_LATENCY_FLEXIBLE;
    l.ms = net_latency_clamp(ms, NET_LATENCY_MIN, NET_LATENCY_MAX);
    l.step = net_latency_clamp(step, 5, 200);
    l.seconds = net_latency_clamp(seconds, 15, 600);
    return l;
}

static inline void net_latency_format(NetLatency l, char *out, size_t n) {
    if (l.mode == NET_LATENCY_OFF) snprintf(out, n, "off");
    else if (l.mode == NET_LATENCY_STRICT && l.step == 30 && l.seconds == 60) snprintf(out, n, "%d strict", l.ms);
    else if (l.mode == NET_LATENCY_STRICT) snprintf(out, n, "%d strict %d %d", l.ms, l.step, l.seconds);
    else snprintf(out, n, "%d flexible %d %d", l.ms, l.step, l.seconds);
}

/* The menu's step: off, 20, 30 .. 200, round. */
static inline NetLatency net_latency_cycle(NetLatency l, int dir) {
    int count = (NET_LATENCY_MAX - NET_LATENCY_MIN) / NET_LATENCY_STEP_MS + 2;   /* (with off) */
    int i = l.mode == NET_LATENCY_OFF ? 0 : (l.ms - NET_LATENCY_MIN + NET_LATENCY_STEP_MS / 2) / NET_LATENCY_STEP_MS + 1;
    i = ((i + (dir < 0 ? -1 : 1)) % count + count) % count;
    if (!i) l.mode = NET_LATENCY_OFF;
    else {
        if (l.mode == NET_LATENCY_OFF) l.mode = NET_LATENCY_FLEXIBLE;
        l.ms = NET_LATENCY_MIN + (i - 1) * NET_LATENCY_STEP_MS;
    }
    return l;
}

/* The PING's block into out (NET_LATENCY_BLOCK bytes); its length, 0 with the limit off. */
static inline int net_latency_block(NetLatency l, unsigned char *out) {
    if (l.mode == NET_LATENCY_OFF) return 0;
    const int v[3] = { l.ms, l.step, l.seconds };
    out[0] = 'L'; out[1] = 'L'; out[2] = 0; out[3] = 8;
    out[4] = (unsigned char)l.mode; out[5] = 0;
    for (int i = 0; i < 3; i++) { out[6 + 2 * i] = (unsigned char)(v[i] >> 8); out[7 + 2 * i] = (unsigned char)v[i]; }
    return NET_LATENCY_BLOCK;
}

/* A LIMIT body (u16 ms, u8 kind) as the line the game shows; 0 when it is not one. */
static inline int net_latency_notice(const unsigned char *b, int n, int mode, char *out, size_t on) {
    if (n < 3) return 0;
    int ms = b[0] << 8 | b[1], kind = b[2];
    if (kind == NET_LATENCY_NOBODY) snprintf(out, on, "No opponent within %d ms yet: still searching.%s", ms,
                                             mode == NET_LATENCY_STRICT ? " Flexible (menu) widens the limit while you wait." : "");
    else if (kind == NET_LATENCY_WIDENED && ms) snprintf(out, on, "Now searching up to %d ms.", ms);
    else if (kind == NET_LATENCY_WIDENED) snprintf(out, on, "Now searching with no ping limit.");
    else return 0;
    return 1;
}
#endif
