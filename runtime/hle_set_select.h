/* A Ranked set's strikes, ban and pick in the game's own stage select (hle_set_select.c), and the match they decide. Any file
 * can take this one: it needs nothing. Without ranked_sets_on() every answer here is 0. */
#pragma once
#include <stdint.h>
int ranked_sets_on(void);  /* (ranked_sets.h) the switch */
int os_sets_hooked(void);  /* (os_port.c) 1: a set's hooks are in; 0: not (yet), -1: not at all */

int set_song_heard(void);  /* (any thread) the page is seen, and its own song plays */
int set_select_up(void);   /* 1: our stage select is asked for or running */
void set_select_early(void);   /* (the game's thread, every frame between two games) the page is made ready, and shown, before its scene */
void set_slices_pad(uint32_t id, uint64_t *buttons, int32_t *lx, int32_t *ly);   /* (os_port.c os_pads) left and right on the page */

/* The match the page decided: from the frame its sequence goes on to the set-up, until the lobby goes on to the next step.
 * competitive.c and debug_mode.c put these on; with 0 the match is not a set's, or not on what the lobby decided. */
typedef struct { int on, stage, game, stocks, seconds; unsigned id; } SetMatch;   /* stage: RANKED_STAGES' number; the rules: the set's, or the lobby's for this game alone */
int set_match(SetMatch *m);            /* (any thread) m may be NULL */
const char *set_match_stage(void);     /* its stage's key (ui_stage_<key>), NULL: none */
int set_end_page(void);                /* (the game's thread) the set is over: its end on the stage page begins (gpu_set.h set_ending_begin), with its last fighters; 0: it did not */
void set_match_applied(void);          /* (the game's thread) the match is set up with it: the page waits for the lobby's next step */
void set_match_fighter(int theirs, unsigned long long chara, int colour);   /* (the same) who plays: the page of the next game shows them */
