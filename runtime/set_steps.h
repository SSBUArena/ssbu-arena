/* The steps of a Ranked set before a game: the strikes, and the last loser's fighter (net_set_steps.c; ranked_set.h's rules,
 * net_set.h's messages). No drawing. Whoever shows them runs this once a frame: the game's own stage select
 * (hle_set_select.c), or the drawn screen (gpu_set.c). It says to the lobby that this player's screen is up, counts the time,
 * says what there is to say, and is the test switches' player (SSBU_SET_BOT). Any thread, but only one shows them at a time.
 *
 *     if (set_steps_begin(SET_STEPS_SCENE))
 *         each frame: SetSteps s; set_steps_frame(keys pressed, &s);   until s.state is SET_STEPS_DONE or SET_STEPS_FAILED
 *     set_steps_end();
 *
 * After SET_STEPS_DONE the stage is not used up: set_screen_hold, at the match's set-up, then returns it at once. After the
 * scene's SET_STEPS_FAILED the next SET_STEPS_HELD is refused, once: that match is not held. */
#pragma once

enum { SET_STEPS_SCENE = 1,     /* the game's own scene shows them */
       SET_STEPS_HELD };        /* the drawn screen, the game's thread waiting at the match's set-up */
enum { SET_STEPS_WAIT,          /* no step yet (the lobby waits for the last fight's reports): show nothing to do */
       SET_STEPS_ON,            /* a step runs, or its result is shown */
       SET_STEPS_DONE,          /* `stage` is decided and was shown long enough: go to the match */
       SET_STEPS_FAILED };      /* no set, it is over, or the lobby is gone: `why`; the match is not a set's */

typedef struct {
    int state;
    const char *why;            /* SET_STEPS_FAILED: for the log */
    unsigned id;                /* of the set; 0: none */
    int step, phase;            /* phase: ranked_set.h's RS_STRIKE, RS_BAN, RS_PICK, RS_FIGHTER, RS_PLAY (decided) */
    int game, wins, losses;     /* 1..3; games won by this player, and by the other */
    int my_turn;                /* this player's step, confirmed or not */
    int can_act;                /* 1: keys and set_steps_mark do something now: this player's step, not confirmed */
    int waiting;                /* 1: the other player's screen is not up yet: no time runs */
    int secs;                   /* left in this step; -1: none to show */
    int to_mark, marked;        /* how many stages this step takes, and how many are marked */
    int ready;                  /* 1: Confirm can be pressed */
    int confirmed;
    /* stages: bits, ranked_set.h's order (RANKED_STAGES[i].key is the game's name) */
    unsigned yours, theirs;     /* struck or banned already by this player, by the other */
    unsigned closed;            /* not allowed for another reason */
    unsigned allowed;           /* open still */
    unsigned marks;             /* marked in this step, not final yet, by whoever's turn it is */
    int stage;                  /* the decided one; -1: none yet */
    int again;                  /* with it: the game was a draw and is played again there, with so many stocks; 0: not */
    int cursor;                 /* where the keys are: a stage, or RS_CONFIRM (a screen with a cursor of its own: ignore it) */
    char you[33], they[33];     /* names; never empty */
    char rule[48];              /* "Ranked   Game 2 of 3   0 - 1" */
    char turn[48];              /* "Your turn", the other's name, "Please wait", "Get ready" */
    char say[96];               /* "Strike 2 stages", "Bravo is striking 2 stages", "Game 2 is played here!" */
    /* RS_FIGHTER: numbers of set_fighters.h's list (set_fighter_id: their ui_chara id), costumes 0..7 */
    int listed;                 /* 1: in the list; 0: at Keep or Change */
    int change;                 /* 1: at Change */
    int number, colour;         /* the fighter shown: the one under the cursor, the chosen, or the one had; -1: not known */
} SetSteps;

int set_steps_begin(int how);   /* 0: Ranked is not picked, or not played in sets, somebody shows them already, or see above */
void set_steps_frame(unsigned pressed, SetSteps *out);   /* pressed: SET_NAV_* (gpu_set.h) pressed since the last frame; 0 for a scene that calls the next ones */
void set_steps_look(SetSteps *out);                      /* the same, with nothing moved on (state as of the last frame) */
void set_steps_press(unsigned pressed);                  /* keys alone, on another thread than the frames' */
void set_steps_end(void);       /* tells the lobby that the screen is gone */
int set_steps_shown(void);      /* the `how` of the one that shows them now; 0: nobody */
int set_steps_up(void);         /* 1: a step is shown (SET_STEPS_ON) */
int set_steps_says_out(void);   /* 1: the page (the game's scene) says itself that the time is out, while it waits for the lobby */

/* What a player does. 0: not taken (not this player's step, a closed stage, too many) */
int set_steps_mark(int stage);  /* marks it, or takes its mark back; with one to mark, it takes the other mark's place */
int set_steps_back(void);       /* takes the last mark back */
int set_steps_confirm(void);
int set_steps_fighter(unsigned long long id, int colour);   /* RS_FIGHTER, final at once: a ui_chara id, a form's too; 0: keeps the one had */
int set_steps_list(unsigned char list[96]);      /* the numbers of those to pick from, in order; how many (set_screen_fighters says them, before the begin) */
const char *set_fighter_name(int number);
const char *set_stage_name(int stage);   /* (hle_set_select.c) as the preview has it */
void set_steps_quit(void);      /* gives the set up: lost */

void set_steps_taken(unsigned id, int step);     /* the match is set up with this decision: the next begin waits for the next one */
int set_steps_drawn(void);      /* SSBU_SET_SCREEN=drawn: the drawn screen, not the game's own scene */
