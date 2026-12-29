/* Rollback netcode: the input queues (rb.h). SPDX-License-Identifier: GPL-3.0-or-later */
#include <string.h>
#include "rb.h"

#define M (RB_RING - 1)
static int g_np, g_local, g_delay, g_mismatch;
static RbPad g_lpad[RB_RING];
static int g_lframe[RB_RING], g_llatest;
static struct {
    RbPad pad[RB_RING]; int frame[RB_RING];       /* real pads received */
    RbPad pred[RB_RING]; int pframe[RB_RING];     /* what was used for frames not received yet */
    int latest;                                   /* newest frame with every earlier one received */
    RbPad hint[RB_RING]; int hframe[RB_RING], hseq[RB_RING];      /* hints received */
    RbPad old[RB_RING]; uint8_t hinted[RB_RING];  /* a guess a hint changed: what it would have been */
} g_r[RB_MAX_PLAYERS];
static RbHintStat g_hs;

void rb_input_reset(int nplayers, int local, int delay) {
    memset(g_lpad, 0, sizeof g_lpad); memset(g_lframe, 0, sizeof g_lframe); memset(g_r, 0, sizeof g_r);
    g_np = nplayers < 1 ? 1 : nplayers > RB_MAX_PLAYERS ? RB_MAX_PLAYERS : nplayers;
    g_local = local;
    g_delay = delay < 0 ? 0 : delay > 15 ? 15 : delay;
    g_llatest = g_mismatch = 0; memset(&g_hs, 0, sizeof g_hs);
}
int rb_input_delay(void) { return g_delay; }
/* the local delay n frames longer from the next pad on, in a match, at most `most` in all: the frames between hold the last pad. The other
 * game reads every pad by its frame, so nobody has to agree. Returns the delay now. */
int rb_input_delay_more(int n, int most) {
    for (; n > 0 && g_delay < most && g_delay < 15 && g_llatest; n--, g_delay++) { int f = g_llatest + 1; g_lpad[f & M] = g_lpad[g_llatest & M]; g_lframe[f & M] = f; g_llatest = f; }
    return g_delay;
}

static int16_t rest1(int16_t v) { return (v >= -RB_STICK_REST && v <= RB_STICK_REST) ? 0 : v; }
RbPad rb_pad_rest(RbPad p) { p.lx = rest1(p.lx); p.ly = rest1(p.ly); p.rx = rest1(p.rx); p.ry = rest1(p.ry); return p; }
int rb_pad_equal(const RbPad *a, const RbPad *b) {
    return a->buttons == b->buttons && a->lx == b->lx && a->ly == b->ly && a->rx == b->rx && a->ry == b->ry;
}

RbPad rb_input_local(int frame, RbPad now) {
    static const RbPad zero;
    int f = frame + g_delay;
    for (int g = g_llatest + 1; g < f; g++) { g_lpad[g & M] = zero; g_lframe[g & M] = g; }     /* the first frames: nothing pressed */
    if (f > g_llatest) { g_lpad[f & M] = rb_pad_rest(now); g_lframe[f & M] = f; g_llatest = f; }
    return g_lframe[frame & M] == frame ? g_lpad[frame & M] : zero;
}
int rb_input_local_latest(void) { return g_llatest; }
int rb_input_local_get(int frame, RbPad *out) {
    if (frame < 1 || frame > g_llatest || g_lframe[frame & M] != frame) return 0;
    *out = g_lpad[frame & M];
    return 1;
}

void rb_input_remote_put(int p, int frame, RbPad pad) {
    if (p < 0 || p >= g_np || p == g_local || frame < 1) return;
    if (frame <= g_r[p].latest - RB_RING + 1) return;              /* older than the ring */
    if (g_r[p].frame[frame & M] == frame) return;                  /* a redundant copy */
    pad = rb_pad_rest(pad);
    g_r[p].pad[frame & M] = pad; g_r[p].frame[frame & M] = frame;
    while (g_r[p].frame[(g_r[p].latest + 1) & M] == g_r[p].latest + 1) g_r[p].latest++;
    if (g_r[p].pframe[frame & M] == frame) {                       /* this frame ran on a guess: was it right? */
        int right = rb_pad_equal(&g_r[p].pred[frame & M], &pad);
        if (!right && (!g_mismatch || frame < g_mismatch)) g_mismatch = frame;
        g_r[p].pframe[frame & M] = 0;
        g_hs.frames++;
        if (g_r[p].hinted[frame & M]) { int was = rb_pad_equal(&g_r[p].old[frame & M], &pad); g_hs.other++; if (right && !was) g_hs.saved++; if (was && !right) g_hs.harmed++; }
    }
}
void rb_input_remote_hint(int p, int frame, int seq, RbPad pad) {
    if (p < 0 || p >= g_np || p == g_local || frame < 1) return;
    g_hs.got++;
    if (frame <= g_r[p].latest || g_r[p].frame[frame & M] == frame) { g_hs.late++; return; }      /* the real pad is here */
    if (frame > g_r[p].latest + RB_RING / 2) return;               /* no hint can be that far ahead */
    if (g_r[p].hframe[frame & M] == frame && (int16_t)(seq - g_r[p].hseq[frame & M]) <= 0) return;      /* doubled or overtaken */
    g_r[p].hint[frame & M] = rb_pad_rest(pad); g_r[p].hframe[frame & M] = frame; g_r[p].hseq[frame & M] = seq;
}
void rb_input_hint_stat(RbHintStat *o) { *o = g_hs; }
int rb_input_remote_latest(int p) { return p >= 0 && p < g_np ? g_r[p].latest : 0; }

RbPad rb_input_get(int p, int frame, int *predicted) {
    static const RbPad zero;
    if (predicted) *predicted = 0;
    if (p < 0 || p >= g_np) return zero;
    if (p == g_local) { RbPad out = zero; rb_input_local_get(frame, &out); return out; }
    if (g_r[p].frame[frame & M] == frame) return g_r[p].pad[frame & M];
    /* not received: the newest real pad before it, repeated; or the newest hint, when it is about a frame after that pad */
    RbPad guess = zero, hint = zero; int hinted = 0;
    for (int f = frame; f >= 1 && f > frame - RB_RING; f--) {
        if (g_r[p].frame[f & M] == f) { guess = g_r[p].pad[f & M]; break; }
        if (!hinted && g_r[p].hframe[f & M] == f) { hint = g_r[p].hint[f & M]; hinted = 1; }
    }
    if (hinted && rb_pad_equal(&hint, &guess)) hinted = 0;
    g_r[p].old[frame & M] = guess; g_r[p].hinted[frame & M] = (uint8_t)hinted;
    if (hinted) guess = hint;
    g_r[p].pred[frame & M] = guess; g_r[p].pframe[frame & M] = frame;
    if (predicted) *predicted = 1;
    return guess;
}

int rb_input_take_mismatch(void) { int m = g_mismatch; g_mismatch = 0; return m; }
void rb_input_put_mismatch(int m) { if (m > 0 && (!g_mismatch || m < g_mismatch)) g_mismatch = m; }      /* (R3 pub1) a load refused: taken again next tick */

int rb_input_finalized(void) {
    int fin = g_llatest;
    for (int p = 0; p < g_np; p++) if (p != g_local && g_r[p].latest < fin) fin = g_r[p].latest;
    return fin;
}
