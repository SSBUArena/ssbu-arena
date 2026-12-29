/* rb_stick.h - the stick values this game sends in an online rollback match (rb_net.c rbn_local_pad).
 *
 * How the game reads a stick (13.0.5: 0x71017521f0 and 0x7101751a70; its settings stick_clamp_min / max): each axis alone,
 * v / 32767, nothing inside the dead zone (0.075; GameCube controller: none), full from 0.98, and in between 127 whole steps,
 * truncated. Two values of one step are the same stick for the match, but not for the other game's guess (rb_input.c: a guess is
 * right only when every bit is), so a stick held at the rim, trembling inside a step, made rollbacks for nothing.
 * Here every value is replaced by one value of its step (the middle), which gives the game the same step, and the same answer to
 * its other test of the raw stick (at least half way: the digital direction bits).
 *
 * rbst_send: the threshold of before (a value is kept until the stick moves more than h from it: 600 by default), then the step.
 * New with it: when the pad changes anyway (a button, or either stick past its threshold) every axis takes its true value. That
 * costs no wrong guess more, and the frame on which an attack, a special or a jump starts has the stick where the player holds it. */
#ifndef RB_STICK_H
#define RB_STICK_H
#include <stdint.h>
#include <string.h>
#include "rb.h"

/* the step the game makes of one axis, -127..127, computed as the game does (single precision, fcvtzs = truncation) */
static int rbst_step(int v, int gc) {
    float mn = gc ? 0.0f : 0.075f, mx = 0.98f, x = (float)v / 32767.0f, r;
    if (x < 0) { r = (mn + x) / (mx - mn); if (r > 0.0f) r = 0.0f; if (r < -1.0f) r = -1.0f; }
    else { r = (x - mn) / (mx - mn); if (r < 0.0f) r = 0.0f; if (r > 1.0f) r = 1.0f; }
    return (int)(127.0f * r);
}
/* the one value sent for v: 0 and +-32767 for the first and the last step, else the middle of its step's values on v's side of half way */
static int16_t rbst_canon(int v, int gc) {
    static int16_t mid[2][256]; static int made;
    if (!made) {
        for (int g = 0; g < 2; g++) {
            int lo[256], hi[256]; for (int k = 0; k < 256; k++) lo[k] = hi[k] = -1;
            for (int a = 0; a <= 32767; a++) { int k = rbst_step(a, g) * 2 + (a > 16383); if (lo[k] < 0) lo[k] = a; hi[k] = a; }
            for (int k = 0; k < 256; k++) mid[g][k] = (int16_t)(k < 2 ? 0 : k >= 254 ? 32767 : lo[k] < 0 ? 0 : (lo[k] + hi[k]) / 2);
        }
        made = 1;
    }
    int a = v < 0 ? -v : v; if (a > 32767) a = 32767;
    int m = mid[gc != 0][rbst_step(a, gc != 0) * 2 + (a > 16383)];
    return (int16_t)(v < 0 ? -m : m);
}

typedef struct { int16_t held[4]; uint64_t buttons; } RbStick;      /* the true values last taken, and the buttons with them */

static RbPad rbst_send(RbStick *s, RbPad p, int gc, int h) {
    int16_t *ax[4] = {&p.lx, &p.ly, &p.rx, &p.ry}; int moved = p.buttons != s->buttons;
    gc = gc != 0;
    for (int k = 0; k < 4; k++) {
        int v = *ax[k], was = rbst_canon(s->held[k], gc), is;
        if (v >= -RB_STICK_REST && v <= RB_STICK_REST) v = 0;
        if (v < -32767) v = -32767;
        *ax[k] = (int16_t)v; is = rbst_canon(v, gc);
        if (is == was) continue;
        int d = v - s->held[k]; if (d < 0) d = -d;
        if (is == 0 || v == 32767 || v == -32767 || d > h) moved = 1;
    }
    if (moved) { for (int k = 0; k < 4; k++) s->held[k] = *ax[k]; s->buttons = p.buttons; }
    for (int k = 0; k < 4; k++) *ax[k] = rbst_canon(s->held[k], gc);
    return p;
}

/* THE HINT (rb_net.c rbn_hint_look): which of the looks at the controller between two frames is worth a message to the other game.
 * frame: the frame whose pad comes next; last: that pad as sent or hinted last; a new press goes at once, a stick only when two looks in
 * a row agree (it has arrived: one in flight would be a wrong guess) or at the last look before the frame. At most 3 a frame. */
typedef struct { long long frame; int n; RbPad last, seen; } RbHinter;
static int rbst_hint(RbHinter *h, long long frame, const RbPad *sent, const RbPad *p, int final) {
    if (h->frame != frame) { h->frame = frame; h->n = 0; h->last = h->seen = *sent; }
    int settled = rb_pad_equal(&h->seen, p); h->seen = *p;
    if (h->n >= 3 || rb_pad_equal(&h->last, p) || (p->buttons == h->last.buttons && !settled && !final)) return 0;
    h->last = *p; h->n++;
    return 1;
}
#endif
