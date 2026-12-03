/* rb_autodelay.h - (0.2.80) the Auto input delay rule of online rollback matches, game-free (rb_net.c includes it; the unit
 * test tests/test_auto_delay.c too). No game content.
 *
 * 0.2.81 rule = v3 less one frame (SSBU_RB_AUTO_DELAY_LESS1, default 1; 0 = the 0.2.80 v3 below exactly):
 *   delay = ceil((RTT_p90 / 2 + 3 ms) / 16.667 ms) - 1, at least 2, at most 8 (SSBU_RB_NET_DELAY_MAX overrides the most, 1..9);
 *   1 when RTT_p90 is under 15 ms (unchanged). Examples: 80 ms (p90 ~86) -> 2 (0.2.80: 3); 150 ms (p90 ~156) -> 4 (0.2.80: 5);
 *   30 ms -> 2 (as 0.2.80). The same delays as OpenSmash on a real link.
 *   Why: since 0.2.81 a rollback found inside the pacing wait no longer defers a capture that does not fit before the next tick
 *   (rb_rollback.c SSBU_RB_NET_DCFIT): the hitches that a frame less of delay used to bring (the many rollbacks at 80 ms / delay 2)
 *   went from 15-39 to 3-9 gaps over 25 ms per minute (HANDOFF_RB_LOWDELAY 03/12), so the extra frame of v3 is given back as
 *   responsiveness; the price is more rollbacks (~260-320 per minute per game at 80 ms / delay 2 instead of 2-36).
 *   Mixed versions: both games still play ONE delay, the larger of the two wishes (rb_net.c hs_delay_agree), so a 0.2.80 game
 *   against a 0.2.81 one plays the 0.2.80 delay (one frame more): nothing breaks.
 * v3 (0.2.80, SSBU_RB_AUTO_DELAY_V3, default 1; 0 = the 0.2.68 rule "v2" of rb_net.c auto_ping_frames, unchanged):
 *   delay = ceil((RTT_p90 / 2 + 3 ms) / 16.667 ms), at least 2, at most 8; 1 when RTT_p90 is under 15 ms (a home network / the
 *   same PC: half of it plus 3 ms is inside one frame even at the 90th percentile, so a second frame would only add lag; v2 gave
 *   1 there too, from the median).
 *   RTT_p90 = the 90th percentile (nearest rank) of the round trips measured before the match (rb_net.c: the newest
 *   RBAD_V3_WINDOW pings, one every 100 ms, at least RBAD_V3_MIN of them).
 * Why v3: v2 took the median and a frame off (ceil(rtt * 0.03 + 0.25) - 1): 2 frames up to ~91 ms, 4 at 150 ms, so 1-2 frames of
 * the one-way trip were left to rollback, and jitter on top of that (late pads) gave rollbacks deep enough to miss the frame.
 * v3 covers the one-way trip of the slow 10 % of the pings plus 3 ms (the send and the frame's own phase).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RB_AUTODELAY_H
#define RB_AUTODELAY_H

#define RBAD_V3_MIN 10                                  /* round trips needed before the rule decides (about 1 s of pings) */
#define RBAD_V3_WINDOW 20                               /* the newest round trips it looks at (about 2 s of pings) */
#define RBAD_V3_MAX 8                                   /* the most frames by default (SSBU_RB_NET_DELAY_MAX overrides) */
#define RBAD_V3_LAN_US 15000                            /* RTT_p90 under this: 1 frame */
#define RBAD_V3_MARGIN_US 3000                          /* added to the one-way trip */

/* the 90th percentile (nearest rank: the ceil(0.9 n)-th smallest) of n round trips in microseconds; v is not changed; -1 if n < 1 */
static long rbad_p90_us(const long *v, int n) {
    if (n < 1) return -1;
    long s[64]; if (n > 64) { v += n - 64; n = 64; }
    for (int i = 0; i < n; i++) s[i] = v[i];
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && s[j] < s[j - 1]; j--) { long t = s[j]; s[j] = s[j - 1]; s[j - 1] = t; }
    int r = (9 * n + 9) / 10;                           /* ceil(0.9 n), 1..n */
    return s[r - 1];
}
/* the 0.2.80 v3 delay in frames for a 90th-percentile round trip in microseconds; mx = the most (>= 1). In integers: no float edge. */
static int rbad_v3_0280_frames(long p90_us, int mx) {
    if (mx < 1) mx = 1;
    if (p90_us < RBAD_V3_LAN_US) return 1;
    long long need2 = (long long)p90_us + 2 * RBAD_V3_MARGIN_US;     /* twice the microseconds the delay has to cover */
    int d = (int)((need2 * 30 + 999999) / 1000000);   /* ceil((need2 / 2) / 16666.67 us), exact */
    if (d < 2) d = 2;
    return d > mx ? mx : d;
}
/* (0.2.81) the Auto delay: v3 less one frame, at least 2 (1 under 15 ms as v3), at most mx */
static int rbad_v3_frames(long p90_us, int mx) {
    if (mx < 1) mx = 1;
    if (p90_us < RBAD_V3_LAN_US) return 1;
    int d = rbad_v3_0280_frames(p90_us, 1000) - 1;
    if (d < 2) d = 2;
    return d > mx ? mx : d;
}
#endif
