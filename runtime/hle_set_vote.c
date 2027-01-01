/* A Ranked set's menu on + and the vote to cancel the set (set_vote.h). In a set's fight and on its stage page + opens the menu: Resume,
 * Vote to cancel, Forfeit. The other player's request is only said, on the plate over a fight and as a notice on the page: who doesn't
 * open the menu and agree has declined it; no answer in the lobby's 15 s is a no. A fight goes on behind the menu, and the game gets
 * none of this player's input while it is up: os_port.c os_pads takes it before the rollback has it, so both games play the same.
 * Nothing here reads or writes the game's memory. Everything is off without ranked_sets_on(). */
#include <stdio.h>
#include <string.h>
#include "os_port.h"
#include "gpu_set.h"
#include "net_set.h"
#include "ranked_set.h"
#include "set_vote.h"
#include "set_walk.h"
#include "set_menu_sound.h"
#include "hle_set_select.h"

enum { PAGE_MS = 250, VOTE_MS = 15000 };
enum { A = 1 << 0, B = 1 << 1, PLUS = 1 << 10, MINUS = 1 << 11, LEFT = 1 << 12, UP = 1 << 13, RIGHT = 1 << 14, DOWN = 1 << 15 };
u64 set_fighter_had(int *colour), set_fighter_theirs(int *colour);   /* hle_set_select.c: the fighters of the last game set up */
int set_fighter_number_of(u64 chara);
int set_in_fight(void);                /* gpu_set.c */
int rbn_rtt_ms(void), rbn_local_player(void);   /* rb_net.c */

static SRWLOCK lock = SRWLOCK_INIT;
static struct {
    unsigned id;                       /* whose set */
    int asked, answered;               /* this player asked (until the end of it is said); answered the other's request */
    unsigned held;                     /* the last poll's */
    int number[2], colour[2];          /* the fighters in play, for the plate */
    int menu, fight, row, confirm, yes, agrees, declined;   /* the menu is up; over a fight, not the page; set_vote.h's VoteMenu; its question is the other's; it was answered No */
    u64 gone;                          /* the buttons held as it went are not the game's, each until it is let go */
} v;
static volatile LONG64 page_at;        /* the page was shown last */

static int page_up(ULONGLONG now) { return page_at && now - (ULONGLONG)page_at < PAGE_MS; }
static int live(NetSet *s) { return net_set_rules_on() && net_set_get(s) && s->id && s->phase != RS_NONE && s->phase != RS_OVER && !s->quitting && s->heard_ms < 15000; }
int set_menu_on(void) { return net_set_rules_on(); }
int set_menu_popup(void) { return set_menu_on(); }
static int left_ms(const NetSet *s) {
    int still = s->phase == RS_PLAY && !set_in_fight();   /* (a lobby with --vote-waits stops the time while a fight loads: it isn't counted down here between two of its words then) */
    int ms = s->vote_left_s * 1000 - (still ? 0 : (int)s->heard_ms);
    return ms < 0 ? 0 : ms > VOTE_MS ? VOTE_MS : ms;
}
/* (locked) what the lobby said since the last look */
static void follow(const NetSet *s) {
    if (v.id != s->id) { memset(&v, 0, sizeof v); v.id = s->id; }
    if (s->vote == RS_VOTE_YOURS) v.asked = 1;
    else if (s->vote == RS_VOTE_THEIRS) v.asked = 0;
    if (s->vote != RS_VOTE_THEIRS) v.answered = v.declined = 0;
}
static int menu_vote(const NetSet *s) {
    return s->vote == RS_VOTE_THEIRS ? v.answered ? SET_MENU_CANT : SET_MENU_AGREE : s->vote == RS_VOTE_YOURS ? SET_MENU_ASKED : s->may_ask ? SET_MENU_CAN : SET_MENU_CANT;
}
static void menu_close(const char *why) {
    if (v.menu) os_log("[set] menu: closed: %s\n", why);
    v.menu = v.confirm = 0;
}
/* (locked) a poll with the menu on: page: the stage page is up; versus: set_versus_takes. 1: the menu has the pad */
static int menu_keys(const NetSet *s, unsigned pressed, int page, int versus) {
    int fight = !page && set_in_fight(), was = v.menu;
    if (versus == 2) menu_close("the versus screen");   /* (a vote goes on: the lobby has it) */
    if (v.menu && (page ? v.fight : !fight || !v.fight)) menu_close("another screen");
    if (!v.menu) {
        if (versus && pressed & PLUS) v.gone |= PLUS;   /* (nor is it the page's, which would shake its head) */
        if (versus || !(pressed & PLUS) || (!page && !fight)) return was;
        v.menu = 1; v.fight = fight; v.confirm = v.yes = 0;
        v.row = menu_vote(s) == SET_MENU_AGREE ? SET_MENU_VOTE : SET_MENU_RESUME;   /* (it is opened to answer; that asks No or Yes too) */
        set_menu_sound(MENU_SOUND_OPEN);
        os_log("[set] menu: open over the %s\n", fight ? "fight" : "stage page");
        return 1;
    }
    int vote = menu_vote(s);
    if (v.confirm == SET_MENU_VOTE && vote != (v.agrees ? SET_MENU_AGREE : SET_MENU_CAN)) v.confirm = 0;   /* (what was asked is no longer so) */
    if (pressed & PLUS) { set_menu_sound(MENU_SOUND_BACK); menu_close("+"); }
    else if (v.confirm) {
        int yes = v.yes;
        if (pressed & (LEFT | RIGHT)) v.yes = !v.yes;   /* (side by side, and round: as the game's) */
        if (pressed & (A | B)) set_menu_sound(pressed & B || !v.yes ? MENU_SOUND_BACK : MENU_SOUND_PICK);
        else if (v.yes != yes) set_menu_sound(MENU_SOUND_MOVE);
        if (pressed & B) v.confirm = v.yes = 0;
        else if (pressed & A) {
            int what = v.confirm;
            v.confirm = 0;
            if (what == SET_MENU_FORFEIT) { if (v.yes) { net_set_quit(); menu_close("the set is given up"); } }
            else if (v.agrees) { v.answered = net_set_cancel(v.yes); v.declined = !v.yes; menu_close(v.yes ? "agreed" : "declined"); }
            else if (v.yes) { net_set_cancel(1); menu_close("asked"); }
        }
    } else if (pressed & B) { set_menu_sound(MENU_SOUND_BACK); menu_close("B"); }
    else if (pressed & (UP | DOWN)) { v.row = (v.row + (pressed & DOWN ? 1 : SET_MENU_ROWS - 1)) % SET_MENU_ROWS; set_menu_sound(MENU_SOUND_MOVE); }
    else if (pressed & A) {
        int can = v.row == SET_MENU_RESUME || v.row == SET_MENU_FORFEIT || vote == SET_MENU_CAN || vote == SET_MENU_AGREE;
        set_menu_sound(can ? MENU_SOUND_PICK : MENU_SOUND_NO);
        if (v.row == SET_MENU_RESUME) menu_close("resumed");
        else if (can) { v.confirm = v.row; v.yes = 0; v.agrees = vote == SET_MENU_AGREE; }
    }
    return 1;
}
int set_menu_holds(uint32_t id) { return !id && v.menu; }
int set_vote_menu(VoteMenu *m) {
    NetSet s;
    if (!v.menu || !live(&s)) return 0;
    if (!m) return 1;
    memset(m, 0, sizeof *m);
    m->ping = rbn_rtt_ms();
    AcquireSRWLockShared(&lock);
    m->row = v.row; m->confirm = v.confirm; m->yes = v.yes; m->vote = menu_vote(&s);
    int up = v.menu;
    ReleaseSRWLockShared(&lock);
    if (s.vote != RS_VOTE_NONE) m->secs = (left_ms(&s) + 999) / 1000;
    m->wins = s.wins; m->losses = s.losses;
    snprintf(m->they, sizeof m->they, "%s", s.name[0] ? s.name : "Opponent");
    return up;
}
void set_vote_pad(uint32_t id, uint64_t *buttons, int32_t *lx, int32_t *ly) {
    NetSet s;
    if (id) return;   /* (an online player has the first place on this PC) */
    if (!net_sets_on() || !net_set_rules_on()) {   /* (the lobby is gone: a menu left up would keep the sticks) */
        AcquireSRWLockExclusive(&lock);
        v.gone = v.menu ? *buttons : v.gone & *buttons;
        menu_close("no lobby");
        *buttons &= ~v.gone;
        ReleaseSRWLockExclusive(&lock);
        return;
    }
    ULONGLONG now = GetTickCount64();
    int on = live(&s), page = page_up(now), versus = on ? set_versus_takes() : 0;
    u64 raw = *buttons;
    AcquireSRWLockExclusive(&lock);
    unsigned b = (unsigned)raw & (A | B | PLUS | MINUS | LEFT | UP | RIGHT | DOWN);
    if (*lx < -16384) b |= LEFT;
    if (*lx > 16384) b |= RIGHT;
    if (*ly < -16384) b |= DOWN;
    if (*ly > 16384) b |= UP;
    unsigned pressed = b & ~v.held;
    v.held = b;
    if (!on) { v.asked = 0; menu_close("no set"); }
    else {
        follow(&s);
        if (page) *buttons &= ~(u64)MINUS;
        else for (int i = 0; i < 2; i++) {
            u64 who = i ? set_fighter_theirs(&v.colour[i]) : set_fighter_had(&v.colour[i]);
            v.number[i] = who ? set_fighter_number_of(who) : -1;
        }
    }
    v.gone &= raw;
    if (on && menu_keys(&s, pressed, page, versus)) { v.gone |= raw; *lx = *ly = 0; }
    *buttons &= ~v.gone;
    ReleaseSRWLockExclusive(&lock);
}
/* The lobby ended the set in the middle of its fight, and this player gave it up or lost the connection (or it is void or canceled, and
 * this is player 1), or this player stood still too long and loses the game by the lobby's idle rule: the fight has to end too. Their pad takes the fighter off the stage until it does, SW_MOST_MS at most. It is
 * this game's own pad, sent like any other: both games play the same, also when a frame is run again. (OpenSmash ends such a fight at
 * once, "TIME!", by writing the stocks and the clock; that is not done here.) */
int set_given_up(int32_t *lx, uint64_t *buttons) {
    static u32 said;
    static int said_step, enough;
    static ULONGLONG from;
    NetSet s;
    if (!set_in_fight() || !net_set_get(&s) || !s.id) return 0;
    int idle = s.phase == RS_PLAY && s.idle == RS_IDLE_YOU;
    if (!idle && (s.phase != RS_OVER || (s.why != RS_WHY_YOU_LEFT && !((s.why == RS_WHY_VOID || s.why == RS_WHY_CANCELLED) && rbn_local_player() == 0)))) return 0;
    if (said != s.id || said_step != s.step) {
        said = s.id; said_step = s.step; from = GetTickCount64(); enough = 0;
        os_log("[set] %s: this player's fighter walks off the stage\n", idle ? "stood still too long" : "the set is over in its fight");
    }
    long long ms = (long long)(GetTickCount64() - from);
    if (ms >= SW_MOST_MS) {
        if (!enough) { enough = 1; os_log("[set] the fight did not end in %d s: the pad is the player's again\n", SW_MOST_MS / 1000); }
        return 0;
    }
    *lx = set_walk(ms, buttons);
    return 1;
}

static const char *their_name(const NetSet *s) { return s->name[0] ? s->name : "Opponent"; }
void set_vote_board(char *hint, unsigned size, int *hint_key, char *notice, unsigned notice_size, int *ask, int *sel, int *secs, int *open, int *share) {
    NetSet s;
    ULONGLONG now = GetTickCount64();
    (void)secs;   /* (the step's own seconds stay) */
    hint[0] = notice[0] = 0; *hint_key = *ask = *sel = *open = *share = 0;
    if (!live(&s)) return;
    InterlockedExchange64(&page_at, (LONG64)now);
    AcquireSRWLockExclusive(&lock);
    follow(&s);
    if (s.vote != RS_VOTE_NONE) *share = (left_ms(&s) + 999) / 1000 * 100000 / VOTE_MS;   /* (by the second: each step of it is a new picture) */
    if (s.vote == RS_VOTE_YOURS) snprintf(hint, size, "Voted to cancel...  %d", (left_ms(&s) + 999) / 1000);
    else {
        if (s.vote == RS_VOTE_THEIRS && !v.declined) {   /* (as set_vote_plate says it) */
            snprintf(notice, notice_size, "%s", v.answered ? "Agreed..." : "Vote to cancel");
            *open = v.answered ? 2 : 1;
        } else if (v.asked && s.vote_end == RS_VOTE_DECLINED) snprintf(notice, notice_size, "%s declined.", their_name(&s));
        else if (v.asked && s.vote_end == RS_VOTE_NO_ANSWER) snprintf(notice, notice_size, "No answer.");
        snprintf(hint, size, "Menu"); *hint_key = 3;
    }
    ReleaseSRWLockExclusive(&lock);
}
int set_vote_plate(SetVotePlate *p) {
    NetSet s;
    ULONGLONG now = GetTickCount64();
    memset(p, 0, sizeof *p);
    if (!net_set_rules_on() || !live(&s)) return 0;
    AcquireSRWLockShared(&lock);
    int mine = 1, share = left_ms(&s) * 100 / VOTE_MS;
    if (v.id != s.id || page_up(now)) { ReleaseSRWLockShared(&lock); return 0; }
    if (s.vote == RS_VOTE_THEIRS && v.answered && v.declined) { ReleaseSRWLockShared(&lock); return 0; }   /* (until the lobby has it) */
    if (s.vote == RS_VOTE_THEIRS) {
        mine = 0;
        p->kind = SET_VOTE_OPEN; p->hold = v.answered ? 0 : 2;
        snprintf(p->say, sizeof p->say, "%s", v.answered ? "Agreed..." : "Vote to cancel");
    } else if (s.vote == RS_VOTE_YOURS) { p->kind = SET_VOTE_OPEN; snprintf(p->say, sizeof p->say, "Voted to cancel..."); }
    else if (v.asked && s.vote_end == RS_VOTE_DECLINED) { p->kind = SET_VOTE_NO; snprintf(p->say, sizeof p->say, "%s declined.", their_name(&s)); }
    else if (v.asked && s.vote_end == RS_VOTE_NO_ANSWER) { p->kind = SET_VOTE_NO; snprintf(p->say, sizeof p->say, "No answer."); }
    p->share = share > 100 ? 100 : share;
    p->number = v.number[!mine]; p->colour = v.colour[!mine];
    ReleaseSRWLockShared(&lock);
    return p->kind != 0;
}
