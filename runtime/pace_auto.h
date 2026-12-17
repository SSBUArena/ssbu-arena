/* pace_auto.h - what vsync = auto does with the measured refresh rate, game-free (display.c includes it; the unit test
 * tests/test_pace_auto.c too). No game content.
 *
 * Display lock (display.c, Track V session 14) makes every k-th vblank the game's tick. On a 360 Hz panel with G-Sync on, in
 * a borderless window (2026-12-17): the lock measured 359.85 Hz at the start, then saw ~305-352 Hz in the fight and slept
 * through 547-569 vblanks; the game ran at 47-50 frames per second ("this PC could not keep full speed", 79 %), and the other
 * player's game slowed down with it. vsync = clock on the same PC: 60.0, no vblank slept through, 0.19 % of the fight's frames
 * on screen for other than their usual time. That the vblanks slowed because the panel's refresh followed our presents
 * (variable refresh) is an inference: the log cannot say whether VRR was on.
 *
 * So auto now:
 *   - locks only at 60 / 120 Hz (k = 1, 2), where our own clock would leave a frame on screen for twice its time now and then;
 *     at 180 Hz and up (k >= 3) a refresh missed by the clock is a few ms, and the clock does not depend on the vblanks;
 *   - leaves the lock for our own 60 Hz clock when a window of PACE_AUTO_WINDOW ticks averaged more than PACE_AUTO_SLOW_MS
 *     (59.17 frames per second; 119.88 Hz / 2 is 16.683 ms, so a 0.1 % slow panel stays locked).
 * vsync = display (SSBU_PACE=display) still locks at any k x 60 Hz and never leaves for the clock: the old auto. */
#ifndef PACE_AUTO_H
#define PACE_AUTO_H

#define PACE_AUTO_WINDOW 60
#define PACE_AUTO_SLOW_MS 16.9

/* refreshes per game frame when hz is k x 60 Hz within 1.1 % (k = 1..8), else 0 */
static int pace_lock_k(double hz) {
    int k = (int)(hz / 60.0 + 0.5);
    if (k < 1 || k > 8) return 0;
    double off = (hz / k - 60.0) / 60.0;
    return off > -0.011 && off < 0.011 ? k : 0;
}
/* vsync = auto locks at this k (60 / 120 Hz) */
static int pace_auto_may_lock(int k) { return k == 1 || k == 2; }
/* vsync = auto: the lock ran slow over a window of ticks, our own clock takes over */
static int pace_auto_slow(double elapsed_ms, int ticks) {
    return ticks >= PACE_AUTO_WINDOW && elapsed_ms / (double)ticks > PACE_AUTO_SLOW_MS;
}

#endif
