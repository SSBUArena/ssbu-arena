/* The other player went between two games of a set, too late for the results to end in the fighter select: the
 * game is on its way to the waiting stage, where the winner would stand alone for good. The game's own way out is pressed for
 * them, under the held picture: + (its menu, the cursor below "Leave Battle"), up, A, "Would you like to leave the game?", right
 * (Yes), A. Should the stage still be there WAY_AGAIN_MS later, B closes what is open and it is tried once more. The rule alone,
 * in ms since the waiting stage was first seen: gpu_set.c has the state, tests/test_set_way_out.py the test. */
#pragma once

enum { WAY_NONE, WAY_PLUS, WAY_UP, WAY_A, WAY_RIGHT, WAY_B };
enum { WAY_AGAIN_MS = 7000, WAY_TRIES = 2, WAY_HELD_MS = 100 };

/* The stage is decided. The match's set-up begins to load the fight and then waits for the other game: from there on there is no
 * way back, and a player whose opponent went just then stood in a fight against a CPU (2026-12-27). So it begins only once the
 * other game was heard READY_AFTER_MS or more after the stage was decided (it says so four times a second until its own set-up,
 * and in that all the time), or READY_MAX_MS later, as without this. ms: since the stage was decided; ago: since it was heard */
enum { READY_WAIT, READY_GO, READY_LEAVE };
enum { READY_AFTER_MS = 250, READY_MAX_MS = 20000 };
static inline int ready_to_fight(unsigned long long ms, double ago, int closed) {
    if (closed) return READY_LEAVE;
    return ms >= READY_MAX_MS || ago <= (double)ms - READY_AFTER_MS ? READY_GO : READY_WAIT;
}

static inline int way_press(unsigned long long ms) {
    static const struct { int at, key; } PRESS[] = {{100, WAY_B}, {600, WAY_B}, {1300, WAY_PLUS}, {2000, WAY_UP}, {2500, WAY_A}, {3500, WAY_RIGHT}, {4000, WAY_A}};
    unsigned long long n = ms / WAY_AGAIN_MS, t = ms % WAY_AGAIN_MS;
    if (n >= WAY_TRIES) return WAY_NONE;
    for (int i = 0; i < 7; i++)
        if (t >= (unsigned)PRESS[i].at && t < (unsigned)(PRESS[i].at + WAY_HELD_MS)) return n || PRESS[i].key != WAY_B ? PRESS[i].key : WAY_NONE;
    return WAY_NONE;
}
