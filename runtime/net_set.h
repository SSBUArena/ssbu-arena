/* What this game knows of the player's Ranked set, and what it says of it to the lobby (net_set.c; net_relay.c carries it) */
#pragma once
#include "os_types.h"

/* Ranked as best-of-3 sets with stage strikes (ranked_set.h; ranked_sets.h's switch, and a lobby whose WELCOME says that it
 * plays them): what the lobby last said of this player's set, and this game's own marks. The lobby decides everything; nothing
 * is asked or sent without both. The other player's name is text with no control characters. */
typedef struct NetSet {
    u32 id;                        /* 0: no set */
    int step, phase;               /* ranked_set.h RS_NONE .. RS_FIGHTER */
    int game, wins, losses;        /* 1..3; games won by this player, and by the other */
    int my_turn, to_mark, stage;   /* stage: the last one decided, -1 none. In RS_PLAY my_turn says whose `fighter` is */
    u32 yours, theirs, closed;     /* stage bits: struck or banned by this player, by the other; not allowed otherwise */
    u32 marks;                     /* the other player's marks so far in this step */
    int left_ms;                   /* of this step, counted on since the lobby said it */
    int waiting;                   /* 1: this game's steps wait until both players' screens are up: no time runs yet */
    int why;                       /* RS_WHY_*, in phase RS_OVER */
    int void_why;                  /* RS_VOID_*, with RS_WHY_VOID */
    int how_left;                  /* RS_HOW_*, with RS_WHY_THEY_LEFT and RS_WHY_YOU_LEFT */
    u32 mmr_was, mmr;
    char name[33];
    u64 fighter;                   /* RS_FIGHTER: what this player chose, RS_PLAY: what the last loser did for this game: a ui_chara id, 0 kept */
    int colour;
    u32 mine;                      /* this game's marks in this step, */
    int confirmed;                 /* 1: confirmed (said to the lobby until the step moves on) */
    int quitting;                  /* 1: this player gave the set up; the lobby has not said so yet */
    u32 heard_ms;                  /* since the lobby's last word on it */
    /* (a lobby with those rules; else all 0) */
    int vote, vote_left_s;         /* RS_VOTE_*: whose request to cancel the set is open, and the seconds left to answer it */
    int vote_end;                  /* RS_VOTE_END_*: how the last request ended, for some 5 s after it (and in RS_OVER) */
    int may_ask;                   /* 1: this player may ask to cancel the set now */
    int stocks, seconds;           /* this game's own rules (a drawn game played again): 0 the set's */
    int silent;                    /* 1: the lobby (its --say-silent) doesn't hear the other player's game now */
    int idle;                      /* RS_IDLE_*, in RS_PLAY: a player stands still in the fight (the lobby's idle rule) */
    int unrated;                   /* 1: this set changes no MMR (the two have played their rated sets of the day) */
    u32 theirs_mmr;                /* the other player's MMR before the set; 0: not known */
    u32 theirs_new;                /* and after it, in RS_OVER; 0: not known, or it does not change */
} NetSet;
int net_set_rules_on(void);        /* 1 with ranked_sets_on: the lobby's further rules are understood */
int net_set_cancel(int yes);       /* 1: asks to cancel the set, or agrees to the other's request; 0: declines it. 0: not taken */
int net_sets_on(void);             /* 1: Ranked is played in sets here */
int net_set_end2(void);            /* 1 with ranked_sets_on: the set's end is always said with its reason and the rating, once, and stays (gpu_set.c) */
int net_sets_need_rollback(void);  /* 1: the lobby plays Ranked in sets, and this game can't: its Online matches have no rollback */
void net_sets_rollback(int on);    /* 0: this game's Online matches have no rollback, so no sets; until that is said they have it */
void net_sets_wait(void);          /* that is not known yet, until net_sets_rollback (os_port.c: the hooks) */
int net_sets_play(void);           /* what JOIN says: 1 this game plays sets, 0 not, -1 not known yet: join later */
int net_set_get(NetSet *out);      /* 0: not on. out->phase RS_NONE: no set */
int net_set_mark(u32 id, int step, u32 marks);      /* 0: not taken (not this step any more, not this player's turn, a closed stage) */
int net_set_confirm(u32 id, int step, u32 marks);
int net_set_fighter(u32 id, int step, u64 fighter, int colour);   /* RS_FIGHTER's answer, given once: a ui_chara id and its costume 0..7, or 0, 0 to keep; 0: not taken */
void net_closing(void);            /* the game ends now: the lobby is told (LEAVE) */
void net_set_seen(u32 id);         /* the end of that set was on the screen: the lobby is told */
void net_set_quit(void);           /* the set given up: lost */
void net_set_ready(u32 id, int step);   /* the strike screen is up for this step (0, 0: gone): said while the lobby waits for it */
void net_set_not_applied(int on);  /* 1: a fight began without the lobby's stage and rules: said a few times in each step from the strikes to the lobby's phase 4; 2: the match never began (not agreed with the other game in time): said in this step alone; 0: it is over */
void net_set_idle(int mine, int theirs);   /* seconds without an input in the fight under way (set_idle.h); -1, -1: no fight */
const char *net_player_name(void); /* this player's name as the lobby has it; "" before the lobby was joined */

/* net_relay.c's side, all on its client thread, and none of it called without ranked_sets_on. In JOIN this game says it plays
 * sets, in WELCOME the lobby does: the same block of 4 bytes at the end of each, 'S' 'T' + version u16 (NET_SET_VERSION). */
#define NET_SET_VERSION 1
enum { NET_SET_ACTION = 28, NET_SET_STATE = 29, NET_SET_RATINGS = 31 };   /* the messages' types */
typedef void NetSetSend(const u8 *body, int n);    /* sends a SET_ACTION: n bytes after its header and cookie */
void net_set_lobby(int version, int again, const char *name, NetSetSend *send);   /* WELCOME: its block's version, 0 without one; again: it is the same stay in the lobby */
void net_set_lobby_gone(void);     /* no lobby any more */
void net_set_tick(u64 t);          /* joined, some 20 times a second; t: GetTickCount64 */
void net_set_state(const u8 *p, int n);   /* a SET_STATE, without its header */
void net_name_read(char *out, const u8 *p);   /* a name of 32 bytes in a message -> text that can be shown, 33 bytes at most */
int net_set_ping_ms(void);         /* how often the lobby is to get a PING */
