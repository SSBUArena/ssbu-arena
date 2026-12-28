/* online_getready.h - (SSBU_ONLINE_GETREADY) the decisions of online_getready.c alone, so that tools/net/getready_test.c checks
 * them without the game: when "Get Ready" of an Online waiting stage can no longer end by itself. Times in ms (GetTickCount64).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ONLINE_GETREADY_H
#define ONLINE_GETREADY_H
#include <string.h>

#define GR_IDLE_MS 1000                 /* the matchmaking manager without any work this long: nobody is left to end the wait */
#define GR_GAP_MS  1000                 /* the step runs every frame: after a longer gap it is another Get Ready */

enum { GR_WAIT = 0, GR_SAY = 1, GR_LEAVE = 2 };

typedef struct {                        /* what the step sees this frame */
    int done;                           /* the byte the step waits for: the players agreed, or one left in time */
    int busy;                           /* the matchmaking manager has a job running or waiting, or a network call open */
    int net;                            /* its network: 0 closed */
    int errors;                         /* records in the game's network error queue */
    long long heard;                    /* the other game last heard, its own traffic or its rollback messages, the later; 0 never */
    long long lobby_ago;                /* ms since this game's lobby last answered, -1 not joined */
} GrIn;
typedef struct { long long start, last, idle; int err, said; } GrWatch;       /* one Get Ready; all 0 at first */

/* One frame of the step. GR_LEAVE: the wait cannot end: the byte is not set, the manager had nothing to do for GR_IDLE_MS, and
 * either its network is closed or an error came during this wait and the other game has been silent for quiet_s. GR_SAY (once per
 * wait): silent for quiet_s with this game's own lobby link alive, but the game may still end the wait (if it does not, no
 * GR_LEAVE follows while the network is open and no error came). Time spent waiting alone decides nothing: a normal pairing
 * takes up to 45 s. */
static inline int gr_step(GrWatch *w, const GrIn *in, long long now, int quiet_s) {
    if (!w->last || now - w->last > GR_GAP_MS) { memset(w, 0, sizeof *w); w->start = now; }
    w->last = now;
    if (in->done) { memset(w, 0, sizeof *w); return GR_WAIT; }        /* the game's own step goes on this frame */
    if (in->errors) w->err = 1;
    if (in->busy) w->idle = 0; else if (!w->idle) w->idle = now;
    long long from = in->heard > w->start ? in->heard : w->start;
    int silent = now - from >= (long long)quiet_s * 1000;
    if (w->idle && now - w->idle >= GR_IDLE_MS && (!in->net || (w->err && silent))) return GR_LEAVE;
    if (silent && !w->said && in->lobby_ago >= 0 && in->lobby_ago <= 2500) { w->said = 1; return GR_SAY; }
    return GR_WAIT;
}
#endif
