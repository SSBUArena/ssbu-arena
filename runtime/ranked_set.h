/* Ranked as best-of-3 sets (ranked_sets.h, and a lobby that plays them): the stages, which of them may be marked in a step,
 * how the strike screen's cursor goes, and what a SET_STATE of the lobby may say. No drawing, no network: gpu_set.c is the
 * screen, net_set.c the messages (SET_ACTION, SET_STATE), debug_mode.c puts the stage and the rules on. Only the lobby
 * decides: what is refused here just is not offered. tests/test_ranked_set.py builds it alone.
 * Game 1: the five starters; one player strikes 1, the other 2, and the first picks one of the last two (RS_PICK; a lobby may
 * have a third strike there instead). Games 2 and 3: all six, the last winner bans 2, the loser picks. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { RS_STAGES = 6, RS_STARTERS = 5, RS_CONFIRM = RS_STAGES, RS_ALL = 0x3F };
enum { RS_NONE, RS_STRIKE, RS_BAN, RS_PICK, RS_PLAY, RS_SEARCH, RS_OVER, RS_FIGHTER };  /* SET_STATE's phase */
enum { RS_WHY_WON = 1, RS_WHY_LOST, RS_WHY_THEY_LEFT, RS_WHY_YOU_LEFT, RS_WHY_VOID };   /* its why */
/* why a set is void, in SET_STATE's stage byte in phase RS_OVER (a lobby that says none has 255 there) */
enum { RS_VOID_UNSAID, RS_VOID_NO_WINNER, RS_VOID_QUIT, RS_VOID_BOTH_LEFT, RS_VOID_NOT_MET, RS_VOIDS };
/* how the player left, there too with RS_WHY_THEY_LEFT and RS_WHY_YOU_LEFT (the lobby's --say-how-left; else 255) */
enum { RS_HOW_UNSAID, RS_HOW_WENT, RS_HOW_DROPPED, RS_HOW_FORFEITED, RS_HOWS };
enum { RS_ACT_HELLO, RS_ACT_MARKS, RS_ACT_CONFIRM, RS_ACT_QUIT, RS_ACT_READY, RS_ACT_NOT_APPLIED, RS_ACT_FIGHTER };   /* SET_ACTION's kind */
enum { RS_STOCKS_MAX = 3 };
/* A lobby's further rules (a lobby that has them on sends RS_EXTRA bytes more; else none of this is read). The vote to
 * cancel a set: one player asks, and only if the other agrees it is over, no rating changed. */
enum { RS_WHY_CANCELLED = 6 };                       /* why: both agreed to cancel the set */
enum { RS_ACT_SEEN = 9 };                           /* SET_ACTION: this set's end was on the screen (1 in the hello's marks: this game says so) */
enum { RS_ACT_CANCEL_YES = 7, RS_ACT_CANCEL_NO };    /* SET_ACTION: asks to cancel, or agrees to the other's request; declines it */
enum { RS_ACT_IDLE = 10 };                          /* SET_ACTION, in a fight: seconds without an input, this player's in marks' low byte, the other's in the high one */
enum { RS_IDLE_SAYS = 10 };                         /* from so many on, once a second */
enum { RS_IDLE_NONE, RS_IDLE_WARN, RS_IDLE_YOU, RS_IDLE_THEY };                   /* what the lobby says of it: move, or the game is lost; this player lost it so; the other did */
enum { RS_VOTE_NONE, RS_VOTE_YOURS, RS_VOTE_THEIRS };                             /* SET_STATE's vote: whose request is open */
enum { RS_VOTE_END_NONE, RS_VOTE_AGREED, RS_VOTE_DECLINED, RS_VOTE_NO_ANSWER };   /* how the last request ended */
enum { RS_EXTRA = 12, RS_EXTRA_NEW = 16 /* (with the other player's new rating; an older lobby has none) */, RS_FLAG_NOT_RATED = 1, RS_FLAG_SILENT = 2, RS_FLAG_IDLE_YOU = 4, RS_FLAG_IDLE_THEY = 8, RS_FLAG_IDLE_WARN = 16 };        /* the bytes after SET_STATE's colour; their flags */
/* The stocks and seconds of one game the lobby may give (a drawn game played again): 0, or out of range, is the set's own. */
static inline int rs_game_stocks(int stocks) { return stocks >= 1 && stocks <= RS_STOCKS_MAX ? stocks : 0; }
static inline int rs_game_seconds(int seconds) { return seconds >= 60 && seconds <= 7 * 60 ? seconds : 0; }
/* What a game counted when the time ran out, as RESULT says it: stocks 0..99, damage in whole percent, 0..999. */
static inline int rs_clock_damage(float damage) { return damage <= 0 ? 0 : damage >= 999 ? 999 : (int)damage; }

/* A stage's bit is its place here: the lobby's numbers. key: the game's name for it (ui_stage_<key>) */
typedef struct { const char *name, *key; } RankedStage;
static const RankedStage RANKED_STAGES[RS_STAGES] = {
    {"Battlefield", "battle_field"}, {"Small Battlefield", "battle_field_s"}, {"Pokemon Stadium 2", "poke_stadium2"},
    {"Smashville", "animal_village"}, {"Town & City", "animal_city"},
    {"Final Destination", "end"}};

/* A step the lobby waits for a player in: the strikes, and the last loser's choice of a fighter once the stage is decided. */
static inline int rs_marking(int phase) { return phase >= RS_STRIKE && phase <= RS_PICK; }
static inline int rs_stepping(int phase) { return rs_marking(phase) || phase == RS_FIGHTER; }
/* What a fighter is said as: its ui_chara id, 0 for the one they have. */
static inline int rs_fighter_ok(uint64_t fighter, int colour) { return !fighter ? !colour : fighter >> 56 == 0xC1 && colour >= 0 && colour < 8; }

/* 1: a test's environment variable is "1" (what a set does has one switch only, ranked_sets.h) */
static inline int rs_switch(const char *name) { const char *e = getenv(name); return e && *e == '1' && !e[1]; }

/* The rules of every game of a set. */
enum { RS_STOCKS = 3, RS_TIME = 7 * 60 };
/* The time limit in seconds. A test may shorten it (SSBU_SET_TEST_TIME, the same on both games); anything else is 7:00. */
static inline int rs_time(const char *test) {
    int n = 0;
    for (; test && *test >= '0' && *test <= '9' && n <= RS_TIME; test++) n = n * 10 + (*test - '0');
    return test && !*test && n >= 1 && n < RS_TIME ? n : RS_TIME;
}

static inline int rs_count(unsigned marks) {
    int n = 0;
    for (; marks; marks &= marks - 1) n++;
    return n;
}

/* What a SET_STATE says, as it came (stage 255: none). NULL when it can be; else what is wrong with it. */
typedef struct {
    unsigned id;
    int phase, game, best_of, wins, losses, turn, to_mark, stage, why;
    unsigned yours, theirs, closed, marks;
    uint64_t fighter;
    int colour;
} RankedState;
static inline const char *rs_state_wrong(const RankedState *s) {
    if (s->phase < RS_NONE || s->phase > RS_FIGHTER) return "phase";
    if (s->phase == RS_NONE) return NULL;   /* (the rest says nothing) */
    if (!s->id) return "set id";
    if (s->best_of != 3) return "best of";
    if (s->game < 1 || s->game > 3) return "game";
    if (s->wins < 0 || s->losses < 0 || s->wins > 2 || s->losses > 2 || s->wins + s->losses > 3) return "score";
    if ((s->yours | s->theirs | s->closed | s->marks) & ~(unsigned)RS_ALL) return "stages";
    if (s->phase == RS_FIGHTER) {
        if (s->turn != 1 && s->turn != 2) return "turn";
        if (s->to_mark) return "stages to mark";
    }
    if (s->phase == RS_PLAY && (!rs_fighter_ok(s->fighter, s->colour) || (s->fighter && s->turn != 1 && s->turn != 2))) return "fighter";
    if (rs_marking(s->phase)) {
        int left = rs_count(RS_ALL & ~(s->yours | s->theirs | s->closed));
        if (s->turn != 1 && s->turn != 2) return "turn";
        if (s->to_mark < 1 || s->to_mark > left || (s->phase == RS_PICK && s->to_mark != 1)) return "stages to mark";
    }
    if ((s->phase == RS_PLAY || s->phase == RS_FIGHTER) && (s->stage < 0 || s->stage >= RS_STAGES)) return "stage";
    if (s->phase == RS_SEARCH && s->stage != 255 && (s->stage < 0 || s->stage >= RS_STAGES)) return "stage";
    if (s->phase == RS_OVER && (s->why < RS_WHY_WON || s->why > RS_WHY_VOID)) return "why";
    return NULL;
}
static inline int rs_void_why(const RankedState *s) {
    return s->phase == RS_OVER && s->why == RS_WHY_VOID && s->stage > 0 && s->stage < RS_VOIDS ? s->stage : RS_VOID_UNSAID;
}
static inline int rs_how_left(const RankedState *s) {
    return s->phase == RS_OVER && (s->why == RS_WHY_THEY_LEFT || s->why == RS_WHY_YOU_LEFT) && s->stage > 0 && s->stage < RS_HOWS ? s->stage : RS_HOW_UNSAID;
}
static inline const char *rs_void_text(int void_why) {   /* (short: it is a row of the plate) */
    static const char *const TEXT[RS_VOIDS] = {"", "No winner", "Opponent was gone", "Both players left", "Could not connect"};
    return void_why > 0 && void_why < RS_VOIDS ? TEXT[void_why] : "";
}
/* 1: the end of a set that this game was told the end of already, and has left for another or for none */
static inline int rs_over_late(int phase, unsigned id, unsigned over_id, unsigned now_id) { return phase == RS_OVER && id == over_id && id != now_id; }
/* 1: a SET_STATE of the same set with this step is not older than the one there is (the steps are 16 bits) */
static inline int rs_step_newer(int step, int was) { return (int16_t)(uint16_t)(step - was) >= 0; }

static inline unsigned rs_allowed(unsigned yours, unsigned theirs, unsigned closed) { return RS_ALL & ~(yours | theirs | closed); }

/* A on stage `at`: the marks after it. With one to mark a second choice replaces the first; else one too many is not taken. */
static inline unsigned rs_toggle(unsigned marks, int at, unsigned allowed, int to_mark) {
    if (at < 0 || at >= RS_STAGES || !(allowed >> at & 1)) return marks;
    unsigned bit = 1u << at;
    if (marks & bit) return marks & ~bit;
    if (to_mark == 1) return bit;
    return rs_count(marks) < to_mark ? marks | bit : marks;
}

/* The test switch SSBU_SET_BOT=1's choice, and where the cursor starts: the first allowed ones. */
static inline unsigned rs_first(unsigned allowed, int n) {
    unsigned marks = 0;
    for (int i = 0; i < RS_STAGES && n > 0; i++) if (allowed >> i & 1) { marks |= 1u << i; n--; }
    return marks;
}
static inline int rs_start(unsigned allowed) {
    for (int i = 0; i < RS_STAGES; i++) if (allowed >> i & 1) return i;
    return RS_CONFIRM;
}

/* The tiles, as hle_set_layout.c lays the game's own out: the five starters, the other one under their middle; the button
 * Confirm under that. */
enum { RS_ROWS = 2 };
static inline int rs_row(int at) { return at >= RS_STAGES ? RS_ROWS : at >= RS_STARTERS; }
static inline int rs_column(int at) { return at >= RS_STAGES ? 2 : at >= RS_STARTERS ? 2 : at; }
static inline int rs_nearest(int row, int column, unsigned allowed) {   /* (-1: none open in that row) */
    int best = -1, away = 99;
    for (int i = 0; i < RS_STAGES; i++) {
        int d = rs_column(i) > column ? rs_column(i) - column : column - rs_column(i);
        if (rs_row(i) == row && (allowed >> i & 1) && d < away) { best = i; away = d; }
    }
    return best;
}
/* One push of the stick from `at`: dx -1 left, 1 right; dy -1 up, 1 down. Closed tiles are passed over; ready: enough are
 * marked, so Confirm can be gone to. Nothing that way: it stays. */
static inline int rs_move(int at, int dx, int dy, unsigned allowed, int ready) {
    int row = rs_row(at);
    if (dx && at != RS_CONFIRM)
        for (int i = at + dx; i >= 0 && i < RS_STAGES && rs_row(i) == row; i += dx) if (allowed >> i & 1) return i;
    if (dy)
        for (int r = row + dy; r >= 0 && r <= RS_ROWS; r += dy) {
            int i = r == RS_ROWS ? (ready ? RS_CONFIRM : -1) : rs_nearest(r, rs_column(at), allowed);
            if (i >= 0) return i;
        }
    return at;
}
