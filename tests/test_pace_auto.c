/* tests/test_pace_auto.c - runtime/pace_auto.h alone: what vsync = auto locks to, and when it leaves display lock.
 * Build and run (any C compiler):  clang -O1 -Wall -o test_pace_auto.exe tests/test_pace_auto.c && test_pace_auto.exe
 * Checks: k x 60 Hz within 1.1 % (59.94, 119.88, the 359.85 Hz panel of 2026-12-17), rates that are not (75, 144, 165),
 * auto locks at 60 / 120 Hz only, and a window of locked ticks is slow above 16.9 ms a tick (the 47-50 frames per second
 * of that panel are, a 119.88 Hz lock is not). Exit 0 = all passed. */
#include <stdio.h>
#include "../runtime/pace_auto.h"

static int fails;
static void eq(const char *what, double arg, long got, long want) {
    if (got != want) { printf("FAIL %s(%.3f): %ld, want %ld\n", what, arg, got, want); fails++; }
}

int main(void) {
    static const struct { double hz; int k; } lock[] = {
        {60.0, 1}, {59.94, 1}, {60.5, 1}, {119.88, 2}, {120.0, 2}, {240.0, 4}, {239.76, 4}, {359.85, 6}, {360.16, 6},
        {75.0, 0}, {100.0, 0}, {144.0, 0}, {165.0, 0}, {58.0, 0}, {0.0, 0}, {600.0, 0} };
    for (unsigned i = 0; i < sizeof lock / sizeof lock[0]; i++) eq("pace_lock_k", lock[i].hz, pace_lock_k(lock[i].hz), lock[i].k);

    for (int k = 1; k <= 8; k++) eq("pace_auto_may_lock", k, pace_auto_may_lock(k), k <= 2);

    /* 60 ticks: 60.000 Hz, 119.88 / 2 = 59.94 Hz, the 59.17 edge, 6 refreshes at 305 Hz (19.7 ms), 47 frames per second */
    eq("pace_auto_slow", 1000.0, pace_auto_slow(1000.0, 60), 0);
    eq("pace_auto_slow", 1001.0, pace_auto_slow(1001.0, 60), 0);
    eq("pace_auto_slow", 1013.9, pace_auto_slow(1013.9, 60), 0);
    eq("pace_auto_slow", 1014.1, pace_auto_slow(1014.1, 60), 1);
    eq("pace_auto_slow", 1180.3, pace_auto_slow(1180.3, 60), 1);
    eq("pace_auto_slow", 1276.6, pace_auto_slow(1276.6, 60), 1);
    eq("pace_auto_slow", 1180.3, pace_auto_slow(1180.3, 59), 0);      /* the window is not full yet */
    eq("pace_auto_slow", 1300.0, pace_auto_slow(1300.0, 62), 1);      /* slept-through ticks count: a window can end past 60 */

    if (!fails) printf("test_pace_auto: all passed\n");
    return fails != 0;
}
