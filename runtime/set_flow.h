/* A Ranked set's fight, from the match's set-up to the next one: whose it is, and how it ended (set_flow.c). Everything on the
 * game's thread; without ranked_sets_on() nothing is ever noted and every answer is 0. */
#pragma once
#include "runtime.h"
/* debug_mode.c, at a match's set-up */
void set_flow_begin(void);             /* it has the lobby's stage and rules */
void set_flow_none(const char *why);   /* another set-up, or the match wasn't agreed with the other game: no fight of a set's */
/* online_elo.c, once its RESULT is on the way */
void set_flow_end(int won, int left);  /* won: 1 this player, 0 the other, -1 nobody; left: the other player is gone */
/* hle_set_between.c, hle_set_skip.c */
int rb_set_fight(void);                /* the last match set up is a set's */
int rb_set_conduct(void);              /* the last match set up is a set's, however it ended, also one not agreed on: the game's own misconduct
                                        * check has no say in it (hle_set_skip.c). The same all through the fight, so a frame run again agrees */
void set_flow_setup(void);             /* debug_mode.c: another match is set up now, whatever it is */
int rb_set_stage_on(void);             /* the same, and it isn't over */
int set_flow_said(void);               /* its end was said to the lobby */
int rb_set_ended(void);                /* and it was the set's last, or the lobby had ended the set by then */
void set_between_note(void);           /* the last picture is held */
void set_flow_left_out(void);          /* its results never come */
void set_flow_results(Ctx *c);  /* every frame from "GAME!" on, after the results' step */
void set_flow_results_over(void);      /* the fight's scene is cleaned up */
