/* The steps of a Ranked set before a game, without any drawing (set_steps.h). Everything is what the lobby last said
 * (net_set_get) with this player's cursor and marks; the lobby decides.
 *
 * Tests: SSBU_SET_BOT=1 marks the first open stages and confirms by itself, with nothing drawn too, and keeps the fighter;
 * SSBU_SET_BOT_FIGHTER=<key>:<colour> with it takes that one (set_fighters.h's keys: fox:3). SSBU_SEQ gets the marks
 * set<game> (the steps are shown), set<game>turn<n> (this player's n-th turn in that game) and set<game>fighter (this player's
 * choice of a fighter). SSBU_SET_BOT_SKIP=<marks, with commas between>: the bot leaves those steps alone (set2fighter,set1turn1). */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include "os_types.h"
#include "gpu_set.h"
#include "net_set.h"
#include "ranked_set.h"
#include "set_fighters.h"
#include "set_steps.h"

int os_log(const char *fmt, ...);        /* (os_port.c) */
void input_mark(const char *what);       /* (nnhid.c) */
int ranked_rule_active(void);            /* (ranked_rule.c) */

#define SET_SHOWN_MS 1500       /* the decided stage is shown for this long */
/* After a draw, which the page says, its words stand still for SET_READ_MS (gpu_set.h) */
#define SET_VERSUS_MS 500       /* and it stays for so much longer under the versus screen, as without a draw: that begins 1000 ms into SET_SHOWN_MS */
#define SET_DRAWN_MS 3000       /* it is shown for this long where the page's pictures can't be drawn, or it is not that page, */
#define SET_DRAWN_MAX_MS 7000   /* and for this long at most (the fight's last picture is held for 2 s of it, at most) */
#define SET_TIMEUP_MS 1500      /* "Time's up!" for this long, where the page does not say it itself */
#define SET_TIMEUP_LEFT 400     /* a step that moves on with no more than this left ran out (its last word may be this old) */
#define SET_NONE_MS 10000       /* a set-up with no set of this player's for this long goes on without one */
#define SET_BETWEEN_MS 60000    /* with one, but no step or new stage in it: the lobby may wait 30 s for the last fight's other report */
#define SET_LEFT_MS 4000        /* back to the search after a step was shown: the other player left. Said for this long */
#define SET_GONE_MS 10000       /* the lobby gone once the steps ran: a dropped connection has lost the set by then */
#define SET_SILENT_MS 10000     /* nothing of the lobby's for this long: the same (it has long ended the set) */

static SRWLOCK steps_lock = SRWLOCK_INIT;
static volatile LONG steps_how, steps_up;         /* SET_STEPS_* of the one that shows them, 0 nobody; a step is shown (changed under steps_lock) */
/* (below: steps_lock) */
static struct {
    int state;
    const char *why;
    int game, turns, turn_step, pick_step;
    ULONGLONG turn_at, decided, good, left;       /* good: when there last was something to show; left: since when the other player is gone, 0 */
    int no_hold;                                  /* the scene's steps FAILED: this match is not held for them again */
    u32 id, seen, shown_id, taken_id;             /* the set shown; seen since the begin; the set and step of the stage that was shown to the end; */
    int shown_step, taken_step;                   /* of the one a match was set up with */
} run = {.turn_step = -1, .pick_step = -1};
static struct { u32 id; int step, at; u32 order; } cursor = {.step = -1};   /* the step it is in, its tile (RS_CONFIRM: the button), the marks in the order they were made, 4 bits each (the tile + 1), the last lowest */
static struct { u32 id; int step, listed, at, number, colour; } pick = {.step = -1};   /* at 0 Keep, 1 Change; listed: in the list, on `number` */

int set_steps_shown(void) { return steps_how; }
int set_steps_drawn(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_SET_SCREEN"); on = e && !strcmp(e, "drawn"); }
    return on;
}
static int set_shut(const NetSet *s) { return s->waiting; }   /* (the other game is not on the page yet: nothing is taken) */
/* The page says that a drawn game is played again. The lobby gives a game stocks of its own for that alone */
static int set_drawn(const NetSet *s) { return s->phase == RS_PLAY ? s->stocks : 0; }
static int set_shown_enough(const NetSet *s, ULONGLONG ms) {   /* ms: since the stage was decided */
    if (!set_drawn(s)) return ms >= SET_SHOWN_MS;
    return ms >= (steps_how != SET_STEPS_SCENE || set_board_state() < 0 ? SET_DRAWN_MS : SET_DRAWN_MAX_MS) ||
           set_board_read_ms() >= SET_READ_MS + (set_versus_on() ? SET_VERSUS_MS : 0);
}
static int set_my_step(const NetSet *s) { return rs_marking(s->phase) && s->my_turn && !s->confirmed && !set_shut(s); }

/* ---- the last loser's fighter ---- */
#define SET_ID 0xff0000ffffffffffull   /* (of an id: what names the fighter; the rest is its place in the game's list) */
static SRWLOCK fighters_lock = SRWLOCK_INIT;
static SetFighters fighters = {.mine = -1, .theirs = -1};   /* (fighters_lock) */

void set_screen_fighters(const SetFighters *f) {
    AcquireSRWLockExclusive(&fighters_lock);
    fighters = *f;
    ReleaseSRWLockExclusive(&fighters_lock);
}
static SetFighters set_fighters(void) {
    AcquireSRWLockShared(&fighters_lock);
    SetFighters f = fighters;
    ReleaseSRWLockShared(&fighters_lock);
    return f;
}
static u64 key_id(const char *key) {
    char name[64];
    if (!key) return 0;
    snprintf(name, sizeof name, "ui_chara_%s", key);
    u32 c = ~0u;
    u64 n = 0;
    for (; name[n]; n++) {   /* (hash40: the CRC-32, the length over it) */
        c ^= (u8)name[n];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return 0xC1ull << 56 | n << 32 | (u32)~c;
}
unsigned long long set_fighter_id(int number) { return key_id(discord_fighter_key(number)); }
static int set_fighter_number(u64 id) {   /* (a fighter's other parts' and forms' ids too) */
    const char *key;
    for (int i = 0; (key = discord_fighter_key_at(i)); i++) if (key_id(key) == (id & SET_ID)) return discord_fighter_of_key(key);
    return -1;
}
const char *set_fighter_name(int number) { const char *n = discord_fighter_name(number); return n ? n : "your fighter"; }

static int set_my_pick(const NetSet *s) { return s->phase == RS_FIGHTER && s->my_turn && !s->confirmed && !set_shut(s); }
static int set_can(const SetFighters *f, int i) {   /* (a Mii is one the player made: only the fighter select has them) */
    return i >= 0 && i < (int)sizeof f->can && f->can[i] && discord_fighter_key(i) && (i < 71 || i > 73);
}
static int set_list(const SetFighters *f, u8 *list) {   /* those to pick, in order */
    int n = 0;
    for (int i = 0; i < (int)sizeof f->can; i++) if (set_can(f, i)) list[n++] = (u8)i;
    return n;
}
int set_steps_list(unsigned char list[96]) { SetFighters f = set_fighters(); return set_list(&f, list); }

static struct { u32 id; int step, phase, open, left_ms; ULONGLONG up; int picked; } timeup = {.step = -1};   /* (steps_lock) the step seen last; up: when one ran out, 0 */
static void time_follow(const NetSet *s) {
    if (s->id != timeup.id) timeup.up = 0;
    else if (s->step != timeup.step && timeup.open && timeup.left_ms <= SET_TIMEUP_LEFT) {
        timeup.up = GetTickCount64(); timeup.picked = timeup.phase == RS_PICK;
        os_log("[set] step %d ran out\n", timeup.step);
    }
    timeup.id = s->id; timeup.step = s->step; timeup.phase = s->phase; timeup.left_ms = s->left_ms;
    timeup.open = rs_stepping(s->phase) && !s->waiting && !(s->my_turn && s->confirmed);
}
int set_steps_says_out(void) { return steps_how == SET_STEPS_SCENE; }
static int time_up(void) { return !set_steps_says_out() && timeup.up && GetTickCount64() - timeup.up < SET_TIMEUP_MS; }

static void new_step(const NetSet *s) {   /* the cursor at its first open stage, or at Keep */
    time_follow(s);
    if (s->id != cursor.id || s->step != cursor.step) {
        cursor.id = s->id; cursor.step = s->step; cursor.order = 0;
        cursor.at = rs_start(rs_allowed(s->yours, s->theirs, s->closed));
    }
    if (s->id != pick.id || s->step != pick.step) {
        pick.id = s->id; pick.step = s->step; pick.listed = pick.at = 0; pick.number = -1; pick.colour = 0;
    }
}

/* ---- what a player does ---- */
static int mark(const NetSet *s, int at) {
    unsigned marks = rs_toggle(s->mine, at, rs_allowed(s->yours, s->theirs, s->closed), s->to_mark);
    if (!set_my_step(s) || marks == s->mine || !net_set_mark(s->id, s->step, marks)) return 0;
    if (marks >> at & 1) {
        cursor.order = cursor.order << 4 | (unsigned)(at + 1);
        if (rs_count(marks) == s->to_mark) cursor.at = RS_CONFIRM;   /* (enough: A again confirms, B takes the last one back) */
    }
    return 1;
}
static int back(const NetSet *s) {
    if (!set_my_step(s) || !s->mine) return 0;
    while (cursor.order && !(s->mine >> ((cursor.order & 15) - 1) & 1)) cursor.order >>= 4;   /* (taken back already) */
    int last = cursor.order ? (int)(cursor.order & 15) - 1 : rs_start(s->mine);
    cursor.order >>= 4;
    if (!net_set_mark(s->id, s->step, s->mine & ~(1u << last))) return 0;
    cursor.at = last;
    return 1;
}
static int confirm(const NetSet *s) {
    return set_my_step(s) && rs_count(s->mine) == s->to_mark && net_set_confirm(s->id, s->step, s->mine);
}
static int take_id(const NetSet *s, const SetFighters *f, u64 id, int colour) {   /* 0: the one had is kept */
    if (!set_my_pick(s)) return 0;
    if (!id) return net_set_fighter(s->id, s->step, 0, 0);
    int number = set_fighter_number(id);
    int can = f->mine >= 0 ? set_can(f, number) : discord_fighter_key(number) && (number < 71 || number > 73);   /* (the one had not known: nor are those there) */
    return can && net_set_fighter(s->id, s->step, id & SET_ID, colour & 7);
}
static int take(const NetSet *s, const SetFighters *f, int number, int colour) {   /* (the one had, in its costume: kept) */
    int same = number == f->mine && (colour & 7) == (f->mine_colour & 7);
    return take_id(s, f, number < 0 || same ? 0 : set_fighter_id(number), colour);
}

static void pick_press(const NetSet *s, unsigned nav) {
    SetFighters f = set_fighters();
    u8 list[sizeof f.can];
    int n = set_list(&f, list), at = 0;
    if (!pick.listed) {
        if (nav & (SET_NAV_LEFT | SET_NAV_UP)) pick.at = 0;
        if (nav & (SET_NAV_RIGHT | SET_NAV_DOWN) && n) pick.at = 1;
        if (!(nav & SET_NAV_A)) return;
        if (!pick.at) { take(s, &f, -1, 0); return; }
        pick.listed = 1;
        pick.number = set_can(&f, f.mine) ? f.mine : list[0];
        pick.colour = pick.number == f.mine ? f.mine_colour & 7 : 0;
        return;
    }
    while (at < n && list[at] != pick.number) at++;
    if (at >= n) { pick.listed = pick.at = 0; return; }
    int to = at + (nav & SET_NAV_RIGHT ? 1 : 0) - (nav & SET_NAV_LEFT ? 1 : 0) + (nav & SET_NAV_DOWN ? SET_FACES_ACROSS : 0) - (nav & SET_NAV_UP ? SET_FACES_ACROSS : 0);
    if (to != at && to >= 0 && to < n) { pick.number = list[to]; pick.colour = pick.number == f.mine ? f.mine_colour & 7 : 0; }
    if (nav & SET_NAV_L) pick.colour = (pick.colour + 7) & 7;
    if (nav & SET_NAV_R) pick.colour = (pick.colour + 1) & 7;
    if (nav & SET_NAV_B) pick.listed = pick.at = 0;
    else if (nav & (SET_NAV_A | SET_NAV_PLUS)) take(s, &f, pick.number, pick.colour);
}
static void press(const NetSet *s, unsigned nav) {
    if (set_my_pick(s)) { pick_press(s, nav); return; }
    if (!set_my_step(s)) return;
    unsigned allowed = rs_allowed(s->yours, s->theirs, s->closed);
    int ready = rs_count(s->mine) == s->to_mark;
    if (nav & (SET_NAV_LEFT | SET_NAV_RIGHT)) cursor.at = rs_move(cursor.at, nav & SET_NAV_LEFT ? -1 : 1, 0, allowed, ready);
    if (nav & (SET_NAV_UP | SET_NAV_DOWN)) cursor.at = rs_move(cursor.at, 0, nav & SET_NAV_UP ? -1 : 1, allowed, ready);
    if ((nav & SET_NAV_PLUS) || ((nav & SET_NAV_A) && cursor.at == RS_CONFIRM)) confirm(s);
    else if (nav & SET_NAV_A) mark(s, cursor.at);
    else if (nav & SET_NAV_B) back(s);
}
/* One of those for the step under way now, for a caller of its own */
static int now_step(NetSet *s) {   /* 1: with steps_lock */
    if (!steps_up || !net_set_get(s)) return 0;
    AcquireSRWLockExclusive(&steps_lock);
    new_step(s);
    return 1;
}
static int done_step(int taken) { ReleaseSRWLockExclusive(&steps_lock); return taken; }
void set_steps_press(unsigned nav) { NetSet s; if (now_step(&s)) { press(&s, nav); done_step(1); } }
int set_steps_mark(int stage) { NetSet s; return now_step(&s) && done_step(mark(&s, stage)); }
int set_steps_back(void) { NetSet s; return now_step(&s) && done_step(back(&s)); }
int set_steps_confirm(void) { NetSet s; return now_step(&s) && done_step(confirm(&s)); }
int set_steps_fighter(unsigned long long id, int colour) {
    NetSet s;
    SetFighters f = set_fighters();
    return now_step(&s) && done_step(take_id(&s, &f, id, colour));
}
void set_steps_quit(void) { net_set_quit(); }

/* ---- their course ---- */
static int set_bot(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_SET_BOT"); on = e && *e == '1'; }
    return on;
}

static int bot_skips(const NetSet *s, int turn) {   /* SSBU_SET_BOT_SKIP names this step (turn 0: the choice of a fighter) */
    static u32 said_id;   /* (said once for each step) */
    static int said_step = -1;
    const char *e = getenv("SSBU_SET_BOT_SKIP");
    char mark[32];
    if (!e || !*e) return 0;
    if (turn) snprintf(mark, sizeof mark, "set%dturn%d", s->game, turn);
    else snprintf(mark, sizeof mark, "set%dfighter", s->game);
    size_t n = strlen(mark);
    for (; e; e = strchr(e, ',')) {
        if (*e == ',') e++;
        if (strncmp(e, mark, n) || (e[n] && e[n] != ',')) continue;
        if (said_id != s->id || said_step != s->step) { said_id = s->id; said_step = s->step; os_log("[set] SSBU_SET_BOT: leaves %s alone\n", mark); }
        return 1;
    }
    return 0;
}

static void set_mark(const NetSet *s, int turn) {   /* (SSBU_SEQ's marks) */
    char mark[32];
    int k = snprintf(mark, sizeof mark, "set%d", s->game);
    if (turn) snprintf(mark + k, sizeof mark - (size_t)k, "turn%d", turn);
    input_mark(mark);
    if (turn) return;
    static int screens;   /* (and "strikes:<n>", the n-th strike screen of the process: "set1" stays raised in the next set) */
    snprintf(mark, sizeof mark, "strikes:%d", ++screens);
    input_mark(mark);
}

static void pick_bot(const NetSet *s) {   /* SSBU_SET_BOT_FIGHTER, else Keep */
    const char *e = getenv("SSBU_SET_BOT_FIGHTER");
    char key[24] = "";
    int colour = 0;
    u64 id = 0;
    if (e && sscanf(e, "%23[^:]:%d", key, &colour) >= 1) {
        for (int i = 0; !id && discord_fighter_key(i); i++) if (!strcmp(discord_fighter_key(i), key)) id = set_fighter_id(i);
        if (!id || colour < 0 || colour > 7) { os_log("[set] SSBU_SET_BOT_FIGHTER=%s: no such fighter or costume: kept\n", e); id = 0; colour = 0; }
    }
    os_log("[set] SSBU_SET_BOT: fighter %s\n", id ? key : "kept");
    net_set_fighter(s->id, s->step, id, id ? colour : 0);
}

static void gone(void) {
    if (!steps_up) return;
    InterlockedExchange(&steps_up, 0);
    net_set_ready(0, 0);
    os_log("[set] the strike screen is gone\n");
}
static void step_on(const NetSet *s, ULONGLONG now) {
    if (!steps_up || run.id != s->id || run.game != s->game) {
        static const char *const HOW[] = {"", "(the game's stage select)", "(the match's set-up is held)"};
        os_log("[set] the strike screen is up %s: game %d of 3, %d-%d against \"%s\"\n", HOW[steps_how], s->game, s->wins, s->losses, s->name);
        run.id = s->id; run.game = s->game; run.turns = 0; run.turn_step = run.pick_step = -1; run.decided = 0;
        InterlockedExchange(&steps_up, 1);
        set_mark(s, 0);
    }
    if (s->phase == RS_FIGHTER && s->my_turn && run.pick_step != s->step) {
        char mark[32];
        run.pick_step = s->step; run.turn_at = now;
        os_log("[set] step %d: this player may change fighter\n", s->step);
        snprintf(mark, sizeof mark, "set%dfighter", s->game);
        input_mark(mark);
    }
    if (set_bot() && set_my_pick(s) && now - run.turn_at >= 2000 && !bot_skips(s, 0)) pick_bot(s);
    if (rs_marking(s->phase) && s->my_turn && run.turn_step != s->step) {
        run.turn_step = s->step; run.turn_at = now;
        os_log("[set] step %d: this player's turn %d\n", s->step, ++run.turns);
        set_mark(s, run.turns);
    }
    if (set_bot() && set_my_step(s) && now - run.turn_at >= 1000 && !bot_skips(s, run.turns)) {
        unsigned pick = rs_first(rs_allowed(s->yours, s->theirs, s->closed), s->to_mark);
        if (s->mine != pick) net_set_mark(s->id, s->step, pick);
        else if (now - run.turn_at >= 2000) { os_log("[set] SSBU_SET_BOT: marks %02x\n", pick); net_set_confirm(s->id, s->step, pick); }
    }
}
static int run_steps(const NetSet *s, ULONGLONG now) {   /* a moment of it: WAIT, ON or DONE */
    int step = rs_stepping(s->phase), play = s->phase == RS_PLAY;
    if (play && s->id == run.shown_id && s->step == run.shown_step) return SET_STEPS_DONE;
    if (!step && !play) return SET_STEPS_WAIT;
    step_on(s, now);
    if (step) { run.decided = 0; net_set_ready(s->id, s->step); }
    else if (!run.decided) { run.decided = now; os_log("[set] the stage is decided: %s\n", RANKED_STAGES[s->stage].name); }
    else if (set_shown_enough(s, now - run.decided)) { run.shown_id = s->id; run.shown_step = s->step; return SET_STEPS_DONE; }
    return SET_STEPS_ON;
}
static void course(NetSet *s, int on) {
    ULONGLONG now = GetTickCount64();
    if (run.state == SET_STEPS_FAILED) return;
    int taken = s->phase == RS_PLAY && s->id == run.taken_id && s->step == run.taken_step;   /* (the last match's: the next one is to come) */
    run.state = !on || taken ? SET_STEPS_WAIT : run_steps(s, now);
    if (run.state != SET_STEPS_ON) gone();
    if (run.state != SET_STEPS_WAIT) { run.good = now; run.seen = s->id; }
    if (run.state == SET_STEPS_DONE) return;
    if (!on || s->phase != RS_SEARCH || s->id != run.seen) run.left = 0;
    else if (!run.left) { run.left = now; os_log("[set] %s left before the match\n", s->name[0] ? s->name : "the other player"); }
    int lost = run.seen && (!on || s->phase == RS_NONE);   /* (the lobby's connection) */
    if (run.state == SET_STEPS_ON && s->heard_ms > SET_SILENT_MS) run.why = "the lobby is silent";
    else if (on && s->phase == RS_OVER && s->id == run.seen) run.why = "the set is over";   /* (another: the last one's word, the new one's to come) */
    else if (run.left && now - run.left >= SET_LEFT_MS) run.why = "the other player left";
    else if (run.state == SET_STEPS_WAIT && lost && now - run.good >= SET_GONE_MS) run.why = "the lobby is gone";
    else if (run.state == SET_STEPS_WAIT && now - run.good >= (s->phase == RS_PLAY || s->phase == RS_SEARCH ? SET_BETWEEN_MS : SET_NONE_MS))
        run.why = on ? "the lobby has no game of a set for this match" : "the lobby is gone";
    else return;
    run.state = SET_STEPS_FAILED;
    run.no_hold = steps_how == SET_STEPS_SCENE;
    gone();
}

/* What there is to show, and to say */
static void tell(const NetSet *s, SetSteps *o) {
    static const char *const DO[] = {"", "Strike", "Ban", "Pick"}, *const DOING[] = {"", "striking", "banning", "picking"};
    const char *you = net_player_name();
    int step = rs_marking(s->phase);
    memset(o, 0, sizeof *o);
    o->state = run.state; o->why = run.state == SET_STEPS_FAILED ? run.why : NULL;
    o->id = s->id; o->step = s->step; o->phase = s->phase; o->game = s->game; o->wins = s->wins; o->losses = s->losses;
    o->stage = !step && s->stage >= 0 && s->stage < RS_STAGES ? s->stage : -1;
    o->again = o->stage >= 0 ? set_drawn(s) : 0;
    o->secs = -1; o->cursor = cursor.at; o->number = -1;
    o->yours = s->yours; o->theirs = s->theirs; o->closed = s->closed; o->allowed = rs_allowed(s->yours, s->theirs, s->closed);
    snprintf(o->you, sizeof o->you, "%.*s", (int)sizeof o->you - 1, you && *you ? you : "You");
    snprintf(o->they, sizeof o->they, "%s", s->name[0] ? s->name : "The other player");
    if (!s->id) return;
    snprintf(o->rule, sizeof o->rule, "Ranked   Game %d of 3   %d - %d", s->game, s->wins, s->losses);
    if (s->phase == RS_PLAY) {
        snprintf(o->turn, sizeof o->turn, "%s", time_up() ? timeup.picked ? "Time's up! Random stage" : "Time's up!" : "Get ready");
        snprintf(o->say, sizeof o->say, "Game %d is played here!", s->game);
        return;
    }
    if (s->phase == RS_SEARCH && run.left) snprintf(o->say, sizeof o->say, "%s left", o->they);
    if (!rs_stepping(s->phase)) return;
    o->my_turn = s->my_turn; o->waiting = s->waiting; o->confirmed = s->confirmed;
    o->can_act = set_my_step(s) || set_my_pick(s);
    if (!s->waiting) o->secs = s->left_ms > 0 ? (s->left_ms + 999) / 1000 : 0;
    snprintf(o->turn, sizeof o->turn, "%s", s->waiting ? "Waiting for opponent" : s->my_turn ? "Your turn" : o->they);
    if (time_up()) { snprintf(o->turn, sizeof o->turn, "Time's up!"); o->secs = -1; }
    if (step) {
        o->to_mark = s->to_mark; o->marks = s->my_turn ? s->mine : s->marks; o->marked = rs_count(o->marks);
        o->ready = set_my_step(s) && o->marked == s->to_mark;
        const char *many = s->to_mark == 1 ? "" : "s";
        if (s->my_turn && s->confirmed) snprintf(o->say, sizeof o->say, "OK!");
        else if (s->my_turn) snprintf(o->say, sizeof o->say, "%s %d stage%s", DO[s->phase], s->to_mark, many);
        else snprintf(o->say, sizeof o->say, "%s is %s %d stage%s", o->they, DOING[s->phase], s->to_mark, many);
        return;
    }
    SetFighters f = set_fighters();
    o->number = f.mine; o->colour = f.mine >= 0 ? f.mine_colour & 7 : 0;
    if (s->my_turn && s->confirmed && s->fighter) { o->number = set_fighter_number(s->fighter); o->colour = s->colour & 7; }
    if (set_my_pick(s)) {
        o->listed = pick.listed; o->change = pick.at;
        if (pick.listed) { o->number = pick.number; o->colour = pick.colour; }
        snprintf(o->say, sizeof o->say, "%s", pick.listed ? "Choose a fighter" : "Keep or change your fighter");
    } else if (s->my_turn) snprintf(o->say, sizeof o->say, "OK!");
    else snprintf(o->say, sizeof o->say, "%s may change fighter", o->they);
}

int set_steps_begin(int how) {
    if (!net_sets_on() || !ranked_rule_active()) return 0;
    AcquireSRWLockExclusive(&steps_lock);
    int ok = !steps_how;
    if (how == SET_STEPS_HELD && run.no_hold) ok = 0;
    run.no_hold = 0;
    if (ok) {
        InterlockedExchange(&steps_how, how);
        run.state = SET_STEPS_WAIT; run.why = NULL; run.seen = 0; run.left = 0; run.good = GetTickCount64();
    }
    ReleaseSRWLockExclusive(&steps_lock);
    return ok;
}
void set_steps_end(void) {
    AcquireSRWLockExclusive(&steps_lock);
    gone();
    InterlockedExchange(&steps_how, 0);
    ReleaseSRWLockExclusive(&steps_lock);
}
void set_steps_frame(unsigned pressed, SetSteps *out) {
    NetSet s;
    if (pressed) set_steps_press(pressed);
    int on = net_set_get(&s);
    AcquireSRWLockExclusive(&steps_lock);
    if (steps_how) { new_step(&s); course(&s, on); }
    tell(&s, out);
    if (!steps_how) out->state = SET_STEPS_WAIT;
    ReleaseSRWLockExclusive(&steps_lock);
}
void set_steps_look(SetSteps *out) {
    NetSet s;
    net_set_get(&s);
    AcquireSRWLockExclusive(&steps_lock);
    new_step(&s);
    tell(&s, out);
    ReleaseSRWLockExclusive(&steps_lock);
}
void set_steps_taken(unsigned id, int step) {
    AcquireSRWLockExclusive(&steps_lock);
    run.taken_id = id; run.taken_step = step;
    ReleaseSRWLockExclusive(&steps_lock);
}
int set_steps_up(void) { return steps_up != 0; }
