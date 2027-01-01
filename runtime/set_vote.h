/* The vote to cancel a Ranked set (net_set.h's): its buttons and what is said of it (hle_set_vote.c) */
#pragma once
#include <stdint.h>
/* (hle_hid.c, at each poll of a pad of this PC, before the game or the input tape has it) buttons: the pad's, in the game's own
 * order. Over the stage page the vote's buttons, and all of them while its window is up, are taken out; in a fight none are. */
void set_vote_pad(uint32_t id, uint64_t *buttons, int32_t *lx, int32_t *ly);
/* (hle_set_select.c, the game's thread) what the stage page's second look says of it, for a board that is about to be shown (gpu_set.h SetBoard; open, share: its vote and vote_share) */
void set_vote_board(char *hint, unsigned size, int *hint_key, char *notice, unsigned notice_size, int *ask, int *sel, int *secs, int *open, int *share);
/* (gpu_set.c, the thread that presents) the plate everywhere else. 0: none */
typedef struct { int kind, share, hold, number, colour; char say[48]; } SetVotePlate;   /* (gpu_set.h's SetPlate) */
int set_vote_plate(SetVotePlate *p);
/* + opens a menu in a set's fight and on its stage page, and the vote is asked and agreed to
 * there (not by - nor by holding +). The fight goes on behind it; the game gets none of this player's input while it is up. */
enum { SET_MENU_RESUME, SET_MENU_VOTE, SET_MENU_FORFEIT, SET_MENU_ROWS };
enum { SET_MENU_CANT, SET_MENU_CAN, SET_MENU_AGREE, SET_MENU_ASKED };   /* its vote row: not now; asks; the other asked (secs: to answer); this player did (secs) */
typedef struct {
    int row, vote, secs;
    int confirm, yes;                  /* the question for this row (SET_MENU_VOTE, SET_MENU_FORFEIT; 0 none) and its cursor: 0 No, 1 Yes */
    int wins, losses, ping;            /* ping: ms, -1 not known */
    char they[40];
} VoteMenu;
int set_vote_menu(VoteMenu *m);         /* (any thread) 1: it is up; m may be NULL */
int set_menu_on(void);
/* The menu's questions as the game's own pause menu asks "End the game?": in a message window of
 * its own over the menu, which stays as it is behind it; No and Yes side by side, left and right alone move and go round. */
int set_menu_popup(void);
int set_menu_holds(uint32_t id);       /* (hle_hid.c, after set_vote_pad) 1: this pad's sticks and triggers are not the game's */
/* (os_port.c os_pads) 1: the set, or this game, is over in the middle of its fight, and this player's fighter has to leave the stage (set_walk.h): *lx the stick, *buttons, all else let go */
int set_given_up(int32_t *lx, uint64_t *buttons);
