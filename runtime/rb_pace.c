/* Pace telemetry (port of OpenSmash-Ultimate PR #347, local only): which PC could not keep full speed.
 * The pure part: the window of timed frames and the verdict. The timing itself is in rb_rollback.c (rbg_pace_*).
 * Plain C, no game: tests\rb_test.c checks it alone.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <string.h>
#include "rb.h"

void rb_pace_reset(RbPace *p) { memset(p, 0, sizeof *p); }
int rb_pace_frame(RbPace *p, double ms) {
    int late = ms > RB_PACE_LATE_MS;
    if (p->n == RB_PACE_SPAN) p->nlate -= p->late[p->next]; else p->n++;
    p->late[p->next] = (uint8_t)late;
    p->ms[p->next] = ms < RB_PACE_CLAMP_MS ? ms : RB_PACE_CLAMP_MS;
    p->nlate += late;
    p->next = (p->next + 1) % RB_PACE_SPAN;
    return late;
}
double rb_pace_mean(const RbPace *p) {
    double s = 0; for (int k = 0; k < p->n; k++) s += p->ms[k];
    return p->n ? s / p->n : 0;
}
int rb_pace_behind(const RbPace *p) { return p->n * 2 >= RB_PACE_SPAN && rb_pace_mean(p) > RB_PACE_BEHIND_MS; }
int rb_pace_verdict(double own_behind, double speed, double catch_share) {
    if (speed >= RB_PACE_SPEED) return RB_PACE_FULL;
    if (own_behind >= RB_PACE_BEHIND_SHARE) return RB_PACE_OURS;
    return catch_share >= RB_PACE_CATCH_SHARE ? RB_PACE_CATCH : RB_PACE_LINK;
}
