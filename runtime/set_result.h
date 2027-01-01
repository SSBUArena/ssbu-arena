/* set_result.h - (Ranked sets) what a set's game says to the lobby at its end. Pure logic (no game memory, no locks): online_elo.c,
 * rb_net.c and net_relay.c use it, tests/test_set_result.c runs it alone.
 *  - the results that wait for a verdict: a set's next fight can end before the lobby answered the one before (a slow answer, lost
 *    packets), so there is room for SR_WAIT of them. Without sets the room is 1: a new result takes the place of the old one;
 *  - both players' damage at the time limit, from the fighters' frame lines that go into the match's checksums: read-only, and the
 *    same on both games. */
#ifndef SET_RESULT_H
#define SET_RESULT_H
#include <stdint.h>
#include <string.h>

#define SR_WAIT 4
#define SR_BODY 192
typedef struct { uint8_t body[SR_BODY]; int len; uint64_t gid, t0, tx; } SrResult;      /* t0: when it was first due (0: not yet), tx: last sent */
typedef struct { SrResult r[SR_WAIT]; int n; } SrQueue;                                 /* oldest first */

static inline void sr_drop(SrQueue *q, int i) {
    if (i < 0 || i >= q->n) return;
    memmove(q->r + i, q->r + i + 1, sizeof q->r[0] * (size_t)(q->n - i - 1));
    q->n--;
}
static inline int sr_find(const SrQueue *q, uint64_t gid) {
    for (int i = 0; i < q->n; i++) if (q->r[i].gid == gid) return i;
    return -1;
}
/* a result to send; the same match's again takes its own place. room: how many may wait (1 .. SR_WAIT). Returns how many were given up for it */
static inline int sr_put(SrQueue *q, int room, const uint8_t *body, int n, uint64_t gid) {
    int lost = 0, i;
    if (n < 1 || n > SR_BODY) return 0;
    if (room < 1) room = 1;
    if (room > SR_WAIT) room = SR_WAIT;
    if ((i = sr_find(q, gid)) < 0) {
        while (q->n >= room) { sr_drop(q, 0); lost++; }
        i = q->n++;
    }
    SrResult *r = &q->r[i];
    memcpy(r->body, body, (size_t)n); r->len = n; r->gid = gid; r->t0 = r->tx = 0;
    return lost;
}

/* lines: one per fighter of one frame, as fighter_host.c gives them to rbn_hash_add: the player s32 at 0, the damage float at 28.
 * 1: d has both players' whole percent. 0: not known. A player with several fighters (Pokemon Trainer, the Ice Climbers) is known
 * only while they all say the same: which of them counts is not told by the line. */
static inline int sr_damage(const uint8_t (*lines)[40], int n, int d[2]) {
    int got[2] = {0, 0};
    for (int i = 0; i < n; i++) {
        int32_t who; float f;
        memcpy(&who, lines[i], 4); memcpy(&f, lines[i] + 28, 4);
        if (who < 0 || who > 1) continue;
        int v = !(f > 0) ? 0 : f >= 999 ? 999 : (int)f;
        if (got[who] && d[who] != v) return 0;
        d[who] = v; got[who] = 1;
    }
    return got[0] && got[1];
}
#endif
