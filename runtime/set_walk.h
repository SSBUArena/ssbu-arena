/* A fighter that has to leave the stage by itself, so that a fight ends the game's own way (a Ranked set's: hle_set_vote.c, rb_rollback.c):
 * what its pad says ms after it began. A stick only held to a side stops at the ledge, walking on the spot (the first run, s3b: 60 s).
 * So: let go for a moment, then the side at once, which is a dash, and a jump each 2/3 s over the ledge; the other side should there be a
 * wall or the fighter come back. Longer sides after a while, for one that falls slowly. tests/test_set_walk.py. */
#pragma once
#include <stdint.h>
enum { SW_SIDE_MS = 5000, SW_LONG_FROM = 20000, SW_LONG_MS = 10000, SW_REST_MS = 50, SW_JUMP_MS = 667, SW_PRESS_MS = 50, SW_X = 1 << 2 };
enum { SW_MOST_MS = 90000 };   /* so long at most, three stocks in it; then the pad is the player's again */
static inline int set_walk(long long ms, uint64_t *buttons) {   /* the stick's x; the buttons replaced */
    *buttons = 0;
    if (ms < 0) return 0;
    long long at = ms < SW_LONG_FROM ? ms % SW_SIDE_MS : (ms - SW_LONG_FROM) % SW_LONG_MS;
    long long side = ms < SW_LONG_FROM ? ms / SW_SIDE_MS : (ms - SW_LONG_FROM) / SW_LONG_MS;
    if (at < SW_REST_MS) return 0;
    if (at % SW_JUMP_MS >= SW_JUMP_MS / 2 && at % SW_JUMP_MS < SW_JUMP_MS / 2 + SW_PRESS_MS) *buttons = SW_X;
    return side & 1 ? 32767 : -32767;
}
