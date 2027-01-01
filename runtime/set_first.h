/* SSBU_SET_FIRST_FIGHTER=1: the stage page of a set's first game has the other player's fighter too, in their colour, as games 2 and 3 have.
 * The game itself has it by then: once two players are found, the fighter select's panels are the match's, the same on both PCs
 * (hle_set_select.c PANEL). Both searched with that fighter, and it is locked: nothing between the page and the fight changes it.
 *
 * It is not shown before the lobby says that both games are at their page (SetSteps.waiting), and it says so to both at once. Until
 * then a player could still leave without a loss (a second set in the same room, nex/sets.py "trial"), and would do so having seen it.
 * This page stays black until then, and comes with both fighters; after FIRST_HOLD_MS (the other PC is slow, or gone) it comes with
 * the "?" and "Please wait", and the fighter once they are there. The time counts from when the page is drawn (half a second for a
 * large window) and is more than the lobby's second: its word that both are there may be the one it says again a second later (build
 * 43 waited 1000 ms from before the drawing, and had the "?" for 0.12 s at every start).
 * That late the fighter fades in and is heard (gpu_set_slices.h, SOUND_THERE). One who searched with Random has the "?" too, with
 * "Random" and a colour that is no fighter's own: who it will be is not known yet. */
#pragma once

enum { FIRST_HOLD_MS = 1500, FIRST_DRAWN_MS = 5000 /* it is not drawn by then: not waited for */,
       FIRST_SURE = 6 /* frames: the page comes once its picture has had the same fighters for so long */ };
enum { FIRST_WHOLE, FIRST_NOT_YET, FIRST_HIDDEN };
/* waiting: the other game is not at the page, or the set is over before it was; seen: it was shown in this set already; ms: since the page is drawn */
static inline int first_page(int waiting, int seen, unsigned long long ms) { return !waiting || seen ? FIRST_WHOLE : ms < FIRST_HOLD_MS ? FIRST_NOT_YET : FIRST_HIDDEN; }

/* The page is about to come: is its picture surely the one with these fighters? In build 43's recordings the other player's was seen for
 * one or two frames before the "?", though the board asked for had none. Once a frame until it is up; hidden: what is asked for;
 * drawn: set_board_there. 1: it can come */
typedef struct { int hidden, frames; } FirstSure;
static inline int first_sure(FirstSure *s, int hidden, int drawn) {
    if (!drawn || s->hidden != hidden) s->frames = 0; else if (s->frames < FIRST_SURE) s->frames++;
    s->hidden = hidden;
    return s->frames >= FIRST_SURE;
}

typedef struct { int player, station; } FirstPanel;   /* player: a player has it */
/* The other player's panel, -1: not known. own: this player's station; there: a bit for each station in the room */
static inline int first_other(const FirstPanel *p, int n, int own, unsigned long long there) {
    int at = -1;
    if (own < 0) return -1;
    for (int i = 0; i < n; i++) {
        if (!p[i].player || p[i].station == own || p[i].station < 0 || p[i].station > 15 || !(there >> p[i].station & 1)) continue;
        if (at >= 0) return -1;   /* (two others: no match of a set) */
        at = i;
    }
    return at;
}
/* Both have one fighter in one costume: the match gives the other player the next one (hle_rb_core.c set_fighter_other), on each PC */
static inline int first_costume(int same_fighter, int mine, int theirs) { return same_fighter && mine == theirs ? (mine + 1) & 7 : theirs; }
