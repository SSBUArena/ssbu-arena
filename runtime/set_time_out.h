/* SSBU_SET_TIMES_UP=1: a step's time has run out and the lobby has not chosen yet. It waits 3 s more (nex/sets.py GRACE), so that a
 * press sent in time still counts, then marks at random what is missing. The clock stood at a red 0 for those 3 s, as if the page
 * hung: now "Time's up" is in its place, on both pages, and the line at the bottom says what is chosen at random. This player's
 * presses do nothing more (they are sent as they are made, so one made in time was on its way before). The rule and the words alone:
 * hle_set_select.c shows them, tests/test_set_time_out.py the test. ranked_set.h and set_steps.h first. */
#pragma once

enum { OUT_THEIRS = 18 };   /* frames: what the other player did in time may still be on its way here */
typedef struct { unsigned id; int step, frames; } TimeOut;   /* all 0: a page begins */
/* Once a frame. 1: it is out */
static inline int time_out(TimeOut *t, const SetSteps *s) {
    int is = s->id && rs_marking(s->phase) && !s->waiting && s->secs == 0 && !(s->my_turn && s->confirmed);
    if (!is || t->id != s->id || t->step != s->step) *t = (TimeOut){s->id, s->step, 0};
    if (is && t->frames <= OUT_THEIRS) t->frames++;
    return t->frames > (s->my_turn ? 0 : OUT_THEIRS);
}
static inline void time_out_line(char *t, size_t size, const SetSteps *s) {
    char whose[48] = "";
    int more = s->to_mark - s->marked;
    if (!s->my_turn) snprintf(whose, sizeof whose, " for %s", s->they);
    if (more <= 0) snprintf(t, size, "Time's up!");   /* (all are marked: nothing is left to choose) */
    else if (s->phase == RS_PICK) snprintf(t, size, "Picking a random stage%s...", whose);
    else if (s->marked) snprintf(t, size, "%s %d more at random%s...", s->phase == RS_BAN ? "Banning" : "Striking", more, whose);
    else snprintf(t, size, "%s %d stage%s at random%s...", s->phase == RS_BAN ? "Banning" : "Striking", more, more == 1 ? "" : "s", whose);
}
