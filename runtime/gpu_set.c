/* The strike screen of a Ranked best-of-3 set (gpu_set.h), with ranked_sets.h's switch on and a lobby that plays them. Without
 * either nothing here is ever shown, and the hold returns at once.
 *
 * Pad: the stick or d-pad moves over the open stages, A marks or takes a mark back, + or A on Confirm confirms, B takes
 * the last mark back. Keyboard: the arrows, Enter as A, Backspace as B, Tab as +; Esc is the settings menu's, as always.
 * The last loser's fighter: A on Keep is all there is to do; on Change it opens the list: the stick moves, L and R (Page Up and
 * Page Down) change the costume, A takes the fighter, B goes back to Keep.
 * The steps themselves: net_set_steps.c. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu_set_port.h"
#include "gpu_overlay.h"
#include "gpu_set.h"
#include "set_link.h"
#include "set_way_out.h"
#include "set_between_black.h"
#include "set_vote.h"
#include "set_menu_sound.h"
#include "net_set.h"
#include "ranked_set.h"
#include "set_steps.h"
#include "ui_utf8.h"

_Static_assert((int)RS_STAGES == (int)SET_MARKS, "gpu_set.h's arrays are for ranked_set.h's stages");

/* What the pages look like and what is said: the approved ones, all with sets */
int set_page_second(void) { return ranked_sets_on(); }
int set_one_press(void) { return ranked_sets_on(); }
int set_page_slices(void) { return ranked_sets_on(); }
int set_page_enter(void) { return ranked_sets_on() ? 2 : 0; }
int set_enter_black(void) { return ranked_sets_on(); }
int set_versus_on(void) { return ranked_sets_on(); }
int set_versus_due(void) { NetSet s; return net_set_get(&s) && s.id && s.phase == RS_PLAY; }
static int set_banner_on(void) { return ranked_sets_on(); }
const char *set_rating_word(void) { return "Rating"; }

static unsigned set_held;                         /* (the thread that presents) */
static ULONGLONG set_next;

static volatile LONG set_pad_nav;                 /* SET_NAV_* held on the pad now (set_screen_pad) */
int set_screen_up(void) { return set_steps_up() && set_steps_shown() != SET_STEPS_SCENE; }   /* (the game's own scene has the pads itself) */
void set_screen_press(unsigned nav) { if (set_screen_up()) set_steps_press(nav); }

/* ---- the messages between the games of a set ---------------------------------------------- */
static volatile LONG set_mmr_said;   /* the MMR a set's end was said with, + 1 */
int set_screen_said_mmr(unsigned mmr) { return set_mmr_said == (LONG)(mmr + 1); }

/* A plate at the top of the picture. Both players stay together after a fight and the next steps come by themselves, so the winner
 * screen, the results and the waiting stage have nothing on them. It is there only when something matters:
 *   the other player left (in the fight too; the lobby waits 60 s for them, then the set is over);
 *   this game waits in the search for longer than SET_WAIT_MS: for whom, and the time they have;
 *   this game is at its fighter select or the Online panel (it answered No to "Rematch?", or left): it has to search again, in
 *   the time shown; red in the last minute;
 *   the set is over: how, and the MMR, until the results page shows that. */
#define SET_BACK_MS 60000   /* (the lobby's 60 s end with this much of the search's 120 s left) */
#define SET_HURRY 60        /* (seconds left: the plate is red until the search is on) */
#define SET_WAIT_MS 5000
#define SET_NOTICE_MS 10000
static volatile LONG set_searching;  /* this game's search is on */
static volatile LONG set_at_select;  /* since the last fight: the fighter select or the Online panel was shown */
static volatile LONG set_title_up;   /* the fighter select or the Online panel is shown now, with its title: the line is beside it */
static volatile LONG set_fighting;   /* a fight runs (or a tie's sudden death is to come) */
static volatile LONG set_stalled;    /* the fight waits for the other player's pads */
static volatile LONG set_left;       /* the other player went in the last fight */
static volatile LONG set_left_due;   /* they went after it: to be said once */
static volatile LONG set_mmr_paged;  /* the results page has shown the MMR of the set just over */
static volatile LONG set_results_at; /* the frame of the last fight's results, from 1 on; 0: they haven't come; -1: they are over */
static volatile LONG set_paged_since; /* since the last fight one of the set's own pages was up: no results come any more */
static volatile LONG64 set_fight_end; /* when it was over, GetTickCount64 */
static volatile LONG set_line_up;
static volatile LONG tell_up, tell_ok, tell_left;   /* (below) a window with OK is on; OK was pressed; it was in a fight, which is over for this player */
static struct { char big[64], low[64]; int secs, urgent; SetPlate plate; } set_line;   /* (the thread that presents, from here on) secs -1: no time */
static struct { char big[64], low[64]; ULONGLONG made, drawn; int on, end, across, begun, late, tell; unsigned id; SetPlate plate, before; SetBanner banner; } set_notice;   /* shown for SET_NOTICE_MS from its first frame; across: as the band (banner), for SET_BANNER_MS once it has begun; before: what the plate says until then; id: a set's end not yet told to the lobby as shown; late: set_end_shown; tell: and in a window */

/* A set called off in a fight has no winner, but the game shows its winner's scene all the same: black over it, under
 * the plate, from the results' start until the fighter select is up (or SET_COVER_MS, should that not come). */
#define SET_COVER_MS 20000
#define SET_COVER_IN 200
static volatile LONG64 set_covered;   /* (since when, GetTickCount64; 0: not) */
static volatile LONG set_covered_read;
static volatile LONG between_read;    /* (below) the results under the held picture are being left */
int set_results_cover(void) {
    NetSet s;
    if (!net_set_end2() || !net_set_get(&s) || !s.id || s.phase != RS_OVER || (s.why != RS_WHY_CANCELLED && s.why != RS_WHY_VOID)) return 0;
    InterlockedExchange64(&set_covered, (LONG64)GetTickCount64());
    InterlockedExchange(&set_covered_read, 0);
    os_log("[set] the winner's scene is covered: the set was called off\n");
    return 1;
}
/* The scene under it, 5 s that nothing in the game cuts short, runs at up to three times the
 * speed until the results count as read. What comes then, the room's end with it, has the usual speed. */
#define SET_COVER_FAST_MS 8000
void set_results_cover_read(void) {
    LONG64 at = set_covered;
    if (at && !InterlockedExchange(&set_covered_read, 1)) os_log("[set] the covered results are read after %llu ms\n", GetTickCount64() - (ULONGLONG)at);
}
static volatile LONG way_out_on;      /* (below) the set ended under it, and the waiting stage is left for the player */
static volatile LONG ending_on, ending_select;   /* (gpu_set_end.h) */
static volatile LONG64 ending_lights;   /* (the same) since when what is under it comes up out of black; 0: not */
static volatile LONG64 between_at;    /* (below) since when the picture between two games is held; 0: not */
int set_cover_fast(void) {
    LONG64 at = set_covered;
    if (ending_on && ending_select) return 0;
    if (between_at) return way_out_on ? 0 : 5;   /* (the way out is pressed at the usual speed) */   /* (the winner's scene, that nothing cuts short, and the waiting stage) */
    if (!at || set_covered_read) return 0;
    ULONGLONG t = GetTickCount64() - (ULONGLONG)at;
    return t >= SET_COVER_IN && t < SET_COVER_FAST_MS ? 2 : 0;
}
/* Nobody sees what is asked under it: A every half second until the results are over ("Rematch?" is left out, hle_set_between.c) */
int set_cover_presses(void) {
    LONG64 at = set_covered;
    ULONGLONG t = at ? GetTickCount64() - (ULONGLONG)at : 0;
    return at && !set_covered_read && t >= 1000 && t < SET_COVER_MS && t % 500 < 60;
}
static void set_uncover(void) { if (InterlockedExchange64(&set_covered, 0)) os_log("[set] the cover is off\n"); }
int set_cover_on(void) {
    LONG64 at = set_covered;
    return at && GetTickCount64() - (ULONGLONG)at < SET_COVER_MS;
}

/* Should the next page never come, the game is shown again after BETWEEN_MAX_MS, or BETWEEN_APART_MS after the
 * lobby said that the two have to find each other again. between_follow sees to that, with each picture that is drawn; whoever asks
 * whether it is held (the pads at each poll, the sound) ends it after BETWEEN_HELD_MS, should no picture be drawn at all. */
enum { BETWEEN_WAY_MS = 25000, BETWEEN_MAX_MS = 40000, BETWEEN_HELD_MS = 45000, BETWEEN_APART_MS = 6000, BETWEEN_DARK_MS = 400, BETWEEN_DARK = 120 };
static volatile LONG between_won, between_score;   /* score: mine, theirs, the game, 4 bits each */
static volatile LONG64 between_next;  /* since when the next page only waits for the black; 0: not yet */
static ULONGLONG between_now(void) {  /* (as gpu_set_pictures.c's board_now: the picture goes darker by it) */
    static LARGE_INTEGER per;
    LARGE_INTEGER at;
    if (!per.QuadPart) QueryPerformanceFrequency(&per);
    QueryPerformanceCounter(&at);
    return (ULONGLONG)(at.QuadPart / per.QuadPart * 1000 + at.QuadPart % per.QuadPart * 1000 / per.QuadPart);
}
static int between_waits(LONG64 at) { LONG64 next = between_next; return !next ? -1 : next > at ? (int)(next - at) : 0; }
void set_between_next(void) { if (between_at && set_enter_black()) InterlockedCompareExchange64(&between_next, (LONG64)between_now(), 0); }
int set_between_black(void) {
    LONG64 at = between_at;
    return at && black_stood((int)(between_now() - (ULONGLONG)at), between_waits(at));
}
int set_quick(void) {
    static int on = -1;
    if (on < 0) on = ranked_sets_on();
    return on;
}
void set_between_begin(int won, int mine, int theirs, int game) {
    if (!set_quick() || set_closed()) return;   /* (closed: called off in that fight, or it was the last draw) */
    if (between_at && between_read && between_score == (mine | theirs << 4 | game << 8)) return;   /* (hle_set_skip.c has begun it) */
    InterlockedExchange(&between_read, 0);
    InterlockedExchange(&way_out_on, 0);
    InterlockedExchange(&between_won, won);
    InterlockedExchange(&between_score, mine | theirs << 4 | game << 8);
    InterlockedExchange64(&between_next, 0);
    InterlockedExchange64(&between_at, (LONG64)between_now());
    os_log("[set] between: the last picture of game %d is held (%d-%d)\n", game, mine, theirs);
}
void set_between_end(const char *why) {
    InterlockedExchange(&way_out_on, 0);
    LONG64 at = InterlockedExchange64(&between_at, 0);
    if (at) os_log("[set] between: over after %llu ms: %s\n", between_now() - (ULONGLONG)at, why);
}
void set_between_read(void) {
    LONG64 at = between_at;
    if (at && !InterlockedExchange(&between_read, 1)) os_log("[set] between: the results are left after %llu ms\n", between_now() - (ULONGLONG)at);
}
int set_between_held(void) {
    LONG64 at = between_at;
    if (!at) return 0;
    if (between_now() - (ULONGLONG)at <= BETWEEN_HELD_MS) return 1;
    if (InterlockedCompareExchange64(&between_at, 0, at) == at) {   /* (else it was ended, or begun again, just now) */
        InterlockedExchange(&way_out_on, 0);
        os_log("[set] between: over after %d ms: nothing was drawn that would have ended it\n", BETWEEN_HELD_MS);
    }
    return between_at != 0;
}
int set_between_drawn(void) { return between_at != 0 && set_page_enter(); }
int set_between_shown(SetBetween *b) {
    LONG64 at = between_at;
    if (!b) return at != 0;
    memset(b, 0, sizeof *b);
    if (!at) return 0;
    NetSet s;
    LONG score = between_score;
    b->up = 1; b->ms = (int)(between_now() - (ULONGLONG)at);
    b->won = between_won; b->mine = score & 15; b->theirs = score >> 4 & 15; b->game = score >> 8 & 15;
    snprintf(b->name[0], sizeof b->name[0], "%s", net_player_name() && *net_player_name() ? net_player_name() : "You");
    snprintf(b->name[1], sizeof b->name[1], "%s", net_set_get(&s) && s.name[0] ? s.name : "Opponent");
    return 1;
}
/* (set_way_out.h) the set ended with its results left already: the waiting stage comes, or is there */
static volatile LONG64 way_stage;     /* when the waiting stage was first seen since; 0: not yet */
void set_way_stage(void) { if (way_out_on) InterlockedCompareExchange64(&way_stage, (LONG64)GetTickCount64(), 0); }
int set_way_press(void) {
    LONG64 at = way_stage;
    return way_out_on && at ? way_press(GetTickCount64() - (ULONGLONG)at) : WAY_NONE;
}
static void between_follow(const NetSet *s) {   /* (the thread that presents, every frame; s NULL: no set) */
    static ULONGLONG apart;
    ULONGLONG now = between_now();
    LONG64 at = between_at;
    if (!at || ending_on) { apart = 0; return; }   /* (a set's end sees to it itself) */
    if (!s || s->phase != RS_SEARCH || !between_read) apart = 0;
    else if (!apart) apart = now;
    if (s && s->phase == RS_OVER && between_read && !way_out_on) {
        InterlockedExchange64(&way_stage, 0);
        InterlockedExchange64(&between_at, (LONG64)now - BETWEEN_DARK_MS);
        InterlockedExchange(&way_out_on, 1);
        os_log("[set] between: the set ended meanwhile: the waiting stage is left for the player\n");
    } else if (way_out_on) { if (now - (ULONGLONG)at > BETWEEN_WAY_MS) set_between_end("the waiting stage was NOT left"); }
    else if (!s || s->phase == RS_OVER) set_between_end("no set any more");
    else if (apart && now - apart > BETWEEN_APART_MS) set_between_end("the two have to find each other again");
    else if (now - (ULONGLONG)at > BETWEEN_MAX_MS) set_between_end("NO next page came");
}

int set_in_fight(void) { return set_fighting != 0; }
static int corner_up(void);
int set_line_shown(void) { SetVotePlate p; return tell_up || ending_lights || set_versus_up() || corner_up() || set_vote_menu(NULL) || set_hud_leaving() || set_line_up != 0 || set_cover_on() || set_between_shown(NULL) || set_board_up() || set_board_darkens() || set_guide_up() || set_ranking_up() || set_vote_plate(&p); }
void set_other_left(void) { InterlockedExchange(&set_left, 1); }
void set_fight_waits(int on) { InterlockedExchange(&set_stalled, on != 0); }
int set_closed(void) {
    NetSet s;
    return net_set_get(&s) && s.id && s.phase == RS_OVER && s.heard_ms < 15000;
}
void set_results_said_mmr(void) { InterlockedExchange(&set_mmr_paged, 1); }
void set_results_frame(int n) { InterlockedExchange(&set_results_at, n); }
static volatile LONG set_at_menu;    /* the main menu is up */
void set_menu_up(void) { InterlockedExchange(&set_at_menu, 1); }
void set_fight_on(int on) {
    InterlockedExchange(&set_at_menu, 0);
    if (on) { InterlockedExchange(&set_results_at, 0); InterlockedExchange(&set_paged_since, 0); }
    else if (set_fighting) InterlockedExchange64(&set_fight_end, (LONG64)GetTickCount64());
    if (on) set_versus_end("a fight begins");
    InterlockedExchange(&tell_left, 0);
    if (on) { set_uncover(); InterlockedExchange(&ending_on, 0); set_between_end("a fight begins"); InterlockedExchange(&set_title_up, 0); InterlockedExchange(&set_left, 0); InterlockedExchange(&set_left_due, 0); InterlockedExchange(&set_mmr_paged, 0); }
    InterlockedExchange(&set_fighting, on != 0);
    InterlockedExchange(&set_stalled, 0);
}
void set_search_on(int on) {
    set_fight_on(0);
    set_uncover();
    set_versus_end("no fight: the search, or the fighter select");
    if (!on) { InterlockedExchange(&set_at_select, 1); if (ending_on) InterlockedExchange(&ending_select, 1); else set_between_end("the fighter select or the Online panel is shown"); }
    InterlockedExchange(&set_title_up, !on);
    if (InterlockedExchange(&set_searching, on != 0) != (on != 0) && set_screen_due())
        os_log("[set] this game's search is %s\n", on ? "on" : "not on (its fighter select or the Online panel is shown)");
}
int set_left_said(void) {
    NetSet s;
    if (!set_screen_due() || !net_set_get(&s) || !s.id) return 0;
    InterlockedExchange(&set_left_due, 1);
    return 1;
}

static void set_plate_row(SetPlate *p, const char *label, const char *value) {
    if (p->rows >= SET_PLATE_ROWS) return;
    snprintf(p->label[p->rows], sizeof p->label[0], "%s", label);
    snprintf(p->value[p->rows++], sizeof p->value[0], "%s", value);
}
static const char *set_their_name(const NetSet *s) { return s->name[0] && ui_text_columns(s->name) <= 16 ? s->name : "Opponent"; }
static void set_name_left(char *to, size_t n, const NetSet *s) {
    snprintf(to, n, "%s left", set_their_name(s));
}
/* How a player left, where the lobby says it (rs_how_left), and this player's own lost connection */
static int set_lost_words(void) { return ranked_sets_on(); }
static void set_left_text(char *to, size_t n, const NetSet *s) {   /* (the set is over with one of them gone) */
    int you = s->why == RS_WHY_YOU_LEFT, how = set_lost_words() ? s->how_left : RS_HOW_UNSAID;
    if (you && how == RS_HOW_DROPPED) snprintf(to, n, "Connection lost");
    else snprintf(to, n, "%s %s", you ? "You" : set_their_name(s), how == RS_HOW_DROPPED ? "disconnected" : how == RS_HOW_FORFEITED ? "forfeited" : "left");
}
static void set_left_row(SetPlate *p, const NetSet *s) {
    int you = s->why == RS_WHY_YOU_LEFT, how = set_lost_words() ? s->how_left : RS_HOW_UNSAID;
    if (you && how == RS_HOW_DROPPED) set_plate_row(p, "Connection lost", "Set lost");
    else set_plate_row(p, how == RS_HOW_DROPPED ? "Disconnected" : how == RS_HOW_FORFEITED ? "Forfeited the set" : "Left the set", you ? "You" : set_their_name(s));
}
static int set_link_lost(ULONGLONG now) {   /* every frame of a set: LINK_* */
    static LinkWatch link;
    return set_lost_words() ? link_watch(&link, net_link_heard_ms(), now) : LINK_THERE;
}
/* A lost connection is said where it can't be missed (docs/TECHNICAL.md). A window with OK: in the fight, once it is out for
 * too long (then the fight is left), and on the fighter select or the Online panel, with the rating, for a set whose end this player
 * did not see or lost by it. All of `tell` is the presenting thread's; the pad has the two flags. */
enum { TELL_NONE, TELL_LOST, TELL_END };
enum { TELL_DEAF_MS = 500, TELL_SEEN_MS = 500 };
static struct { int kind; u32 id; SetTell say; } tell;    /* id: whose end it is */
static u32 tell_lost;                                     /* the set whose lost connection was told */
static volatile LONG64 tell_from, tell_drawn;             /* the window with these words was first drawn, and last */
static volatile LONG set_link_is;                         /* LINK_* */
static int set_seen_on(void);
int set_tell_on(void) { return ranked_sets_on(); }
int set_tell_leaves(void) { return tell_left != 0; }
int set_tell_up(void) { return tell_up != 0; }
static void tell_show(int kind, u32 id, const char *line, const char *low) {
    memset(&tell, 0, sizeof tell);
    tell.kind = kind; tell.id = id;
    snprintf(tell.say.line, sizeof tell.say.line, "%s", line);
    snprintf(tell.say.low, sizeof tell.say.low, "%s", low);
    InterlockedExchange64(&tell_from, 0); InterlockedExchange64(&tell_drawn, 0);
    InterlockedExchange(&tell_ok, 0); InterlockedExchange(&tell_up, 1);
    os_log("[set] told in a window: %s %s\n", line, low);
}
static void tell_end(const char *why) {
    if (tell.kind) os_log("[set] the window goes: %s\n", why);
    tell.kind = TELL_NONE;
    InterlockedExchange(&tell_up, 0); InterlockedExchange64(&tell_drawn, 0);
}
int set_tell_pad(unsigned id, unsigned long long *buttons, int *lx, int *ly) {
    static unsigned long long held, gone;                 /* a button held as it came or went is not the game's until it is let go */
    if (id) return 0;   /* (an online player has the first place on this PC) */
    unsigned long long raw = *buttons;
    ULONGLONG now = GetTickCount64(), from = (ULONGLONG)tell_from;
    int up = tell_up && !tell_ok && from && now - (ULONGLONG)tell_drawn < TELL_SEEN_MS;
    if (up) {
        if (raw & ~held & 3 && now - from >= TELL_DEAF_MS) { set_menu_sound(MENU_SOUND_PICK); InterlockedExchange(&tell_ok, 1); }   /* (A or B) */
        gone |= raw;
        *lx = *ly = 0;
    }
    gone &= raw;
    held = raw;
    *buttons &= ~gone;
    return up;
}
int set_conn_line(char *to, unsigned size, const char *they) {
    NetSet s;
    if (!set_tell_on()) return 0;
    if (set_link_is != LINK_THERE) { snprintf(to, size, "Connection lost. Reconnecting\342\200\246"); return 1; }
    if (!net_set_get(&s)) return 0;
    int ended = s.phase == RS_OVER && s.why == RS_WHY_THEY_LEFT && s.how_left == RS_HOW_DROPPED;   /* (the words stay while the page goes) */
    if (!ended && (!s.silent || s.heard_ms > 2500)) return 0;   /* (it is said again every second) */
    snprintf(to, size, "%s disconnected. Waiting\342\200\246", they);
    return 2;
}
static void tell_the_end(const NetSet *s) {
    char line[96], low[64], how[48] = "", score[16] = "";
    int you = s->why == RS_WHY_YOU_LEFT, moved = (int)s->mmr - (int)s->mmr_was;
    int won = s->why == RS_WHY_WON || s->why == RS_WHY_THEY_LEFT;
    if (s->wins || s->losses) snprintf(score, sizeof score, " %d-%d", s->wins, s->losses);
    if (you) snprintf(how, sizeof how, "%s", s->how_left == RS_HOW_DROPPED ? "the connection was lost" : s->how_left == RS_HOW_FORFEITED ? "you forfeited" : "you left");
    else if (s->why == RS_WHY_THEY_LEFT) snprintf(how, sizeof how, "%s %s", set_their_name(s), s->how_left == RS_HOW_DROPPED ? "disconnected" : s->how_left == RS_HOW_FORFEITED ? "forfeited" : "left");
    if (s->why == RS_WHY_CANCELLED) snprintf(line, sizeof line, "Your last set was canceled: both players agreed.");
    else if (s->why == RS_WHY_VOID) snprintf(line, sizeof line, "Your last set doesn't count.");
    else snprintf(line, sizeof line, "Your last set was %s%s%s%s.", won ? "won" : "lost", how[0] ? "" : score, how[0] ? ": " : "", how);
    if (moved) snprintf(low, sizeof low, "Rating %u (%+d)", (unsigned)s->mmr, moved);
    else snprintf(low, sizeof low, "Rating %u, no change", (unsigned)s->mmr);
    tell_show(TELL_END, s->id, line, low);
}
/* Every frame; s NULL: no set */
static void tell_follow(const NetSet *s) {
    if (!set_tell_on()) return;
    if (tell.kind && tell_ok) {
        if (tell.kind == TELL_END) net_set_seen(tell.id);
        else if (set_fighting && set_link_is == LINK_LONG) InterlockedExchange(&tell_left, 1);
        tell_end("OK");
    }
    if (!s || s->phase == RS_OVER || s->phase == RS_NONE) return;
    if (tell_lost == s->id && set_link_is == LINK_THERE && s->heard_ms < 1500) {   /* (the lobby has the set still: it goes on) */
        tell_lost = 0;
        InterlockedExchange(&tell_left, 0);
        if (tell.kind == TELL_LOST) tell_end("the connection is back in time");
    }
    if (set_link_is != LINK_LONG || tell_lost == s->id || set_board_up() || !((set_fighting && set_stalled) || set_title_up || (set_paged_since && !set_between_shown(NULL)))) return;   /* (the stage page given up: the game goes to its main menu) */
    tell_lost = s->id;
    tell_show(TELL_LOST, s->id, "The connection was lost.", "The set may count as a loss.");   /* (not sure: both may be out, or the lobby itself) */
}
/* A set's end once on the screen is told to the lobby (its --result-once), which then says it no more. The end of a set
 * that this game never was in (it was started again after a crash) waits for the fighter select or the Online panel. */
static int set_seen_on(void) { return ranked_sets_on(); }
#define SET_SEEN_MS 1000
static u32 set_lived;   /* the last set this game was in before its end */
static void set_end_shown(const NetSet *s) {   /* the notice is s's end */
    if (!set_seen_on()) return;
    set_notice.id = s->id;
    set_notice.late = s->id != set_lived;
    if (set_tell_on() && (set_notice.late || tell_lost == s->id || (s->why == RS_WHY_YOU_LEFT && s->how_left == RS_HOW_DROPPED))) { set_notice.late = 1; set_notice.tell = 1; }
    if (set_notice.late) { set_notice.across = 0; os_log("[set] the end of a set %s: said at the fighter select\n", s->id != set_lived ? "before this game was started" : "whose connection was lost here"); }
}
static int set_notice_waits(ULONGLONG now, const NetSet *s) {
    if (!set_notice.on || !set_notice.late || set_notice.drawn) return 0;
    set_notice.made = now;
    if (set_title_up && set_notice.tell && s) { set_notice.on = 0; tell_the_end(s); return 1; }
    return !set_title_up;
}
static void set_notice_seen(ULONGLONG now) {
    if (!set_notice.on || !set_notice.id || set_notice.tell || !(set_mmr_paged || (set_notice.drawn && now - set_notice.drawn >= SET_SEEN_MS))) return;
    net_set_seen(set_notice.id);
    set_notice.id = 0;
}
static void set_notice_show(const char *big, const char *low, int end, const SetPlate *p) {
    memset(&set_notice, 0, sizeof set_notice);
    snprintf(set_notice.big, sizeof set_notice.big, "%s", big);
    snprintf(set_notice.low, sizeof set_notice.low, "%s", low);
    set_notice.made = GetTickCount64(); set_notice.on = 1; set_notice.end = end;
    set_notice.plate = *p;
}
static void set_line_say(const char *big, const char *low, int secs, int urgent, const SetPlate *p) {   /* big NULL: nothing; p: the same as bars */
    if (!big) { InterlockedExchange(&set_line_up, 0); set_line.big[0] = 0; return; }
    int news = strcmp(big, set_line.big) || strcmp(low, set_line.low);
    if (news) {
        char a[64], b[64];   /* (either may be set_line's own) */
        snprintf(a, sizeof a, "%s", big); snprintf(b, sizeof b, "%s", low);
        memcpy(set_line.big, a, sizeof a); memcpy(set_line.low, b, sizeof b);
        os_log("[set] said: %s%s%s", a, b[0] ? ", " : "", b);
        if (secs >= 0) os_log(" (%d s)\n", secs);
        else os_log("\n");
    }
    set_line.secs = secs; set_line.urgent = urgent;
    set_line.plate = *p;
    InterlockedExchange(&set_line_up, 1);
}

/* The band is for the results. The set ended with none to come (on the stage page, under the held picture), or they went before its
 * turn: the plate, which stays up over whatever comes next. */
static int banner_paged(void) { return set_tell_on() && set_paged_since; }   /* (it comes once that page is gone, over the black before the fighter select, which may be there before all of it was seen) */
static int banner_alone(ULONGLONG now) {
    if (set_fighting || banner_paged()) return 0;
    return set_paged_since || set_results_at < 0 || (!set_results_at && now - (ULONGLONG)set_fight_end >= SET_BANNER_ALONE_MS);
}
/* The band's turn: over the results, not over the fight's "GAME!" */
static int banner_due(ULONGLONG now) {
    ULONGLONG over = (ULONGLONG)set_fight_end;
    int left = set_notice.before.rows > 0;
    if (banner_paged()) return !set_fighting && !set_board_up();
    return !set_fighting && set_results_at > 0 && (set_results_at >= (left ? SET_BANNER_AFTER_LEFT : SET_BANNER_AFTER) || now - over > 20000);
}
/* A on the band (set_banner_press): the press is the band's, the game under it doesn't get it for as long as it is held */
static volatile LONG banner_seen, banner_a;
void set_banner_pad(unsigned id, unsigned long long *buttons) {
    static int held, ours;
    if (id) return;   /* (an online player has the first place on this PC) */
    int a = (int)(*buttons & 1);
    if (a && !held && (ours = banner_seen != 0)) InterlockedExchange(&banner_a, 1);
    held = a;
    if (a && ours) *buttons &= ~1ull;
}
static void banner_follow(ULONGLONG now) {   /* once a frame, on the thread that draws it */
    if (ending_on) return;   /* (it is the page's) */
    int up = set_notice.on && set_notice.begun, ms = up ? (int)(now - set_notice.drawn) : 0;
    InterlockedExchange(&banner_seen, up && ms < SET_BANNER_GOES_MS);
    if (up && ms < SET_BANNER_IN_MS) return;   /* (a press while it comes in counts once it is there) */
    if (!InterlockedExchange(&banner_a, 0) || !up) return;
    int to = set_banner_press(ms);
    if (to == ms) return;
    set_notice.drawn = now - (ULONGLONG)to;
    os_log("[set] A on the band %d ms in: %s\n", ms, to == SET_BANNER_DONE_MS ? "the count is done" : "it goes");
}
/* A set called off in its fight: the fighter still walks off the stage (some 14 s, the lobby's limit is 20 s) before the results, and the
 * black over them, come. The plate stays for all of it, until the fighter select is up, or for SET_NOTICE_OFF_MS at the most. */
#define SET_NOTICE_OFF_MS 60000
static int set_notice_stays(ULONGLONG now, const NetSet *s, u32 fought) {
    if (!set_notice.end || set_title_up || now - set_notice.made >= SET_NOTICE_OFF_MS) return 0;
    return s && s->id == fought && s->phase == RS_OVER && (s->why == RS_WHY_CANCELLED || s->why == RS_WHY_VOID);
}
static void set_line_follow(const NetSet *s) {   /* s NULL: no set */
    static ULONGLONG wait_from;
    static u32 fought;   /* the set a fight ran in */
    static int fought_game;   /* and which of its games */
    ULONGLONG now = GetTickCount64();
    char t[64];
    if (set_notice.across && !set_notice.begun && (set_title_up || banner_alone(now))) set_notice.across = 0;   /* (not over the fighter select, when it is there first) */
    if (set_notice.begun && set_title_up && now - set_notice.drawn < SET_BANNER_GOES_MS && !(banner_paged() && now - set_notice.drawn < SET_BANNER_READ_MS)) set_notice.drawn = now - SET_BANNER_GOES_MS;   /* (nor on it: it goes) */
    banner_follow(now);
    set_notice_seen(now);
    if (set_notice_waits(now, s)) { set_line_say(NULL, "", -1, 0, NULL); return; }
    if (set_notice.on && set_notice.across && !set_notice.begun) { if (now - set_notice.made > 6 * SET_NOTICE_MS) set_notice.on = 0; }   /* (it waits for its turn, whatever the results page says) */
    else if (set_notice.on && set_notice.begun) { if (now - set_notice.drawn >= SET_BANNER_MS) set_notice.on = 0; }
    else if (set_notice.on && !(set_notice.end && set_cover_on()) && !set_notice_stays(now, s, fought) && (now - set_notice.made > 3 * SET_NOTICE_MS || (set_notice.drawn && now - set_notice.drawn > SET_NOTICE_MS)
                          || (set_notice.end && set_mmr_paged))) set_notice.on = 0;
    if (s && set_fighting) { fought = s->id; fought_game = s->game; }
    int next = s && rs_stepping(s->phase) && fought == s->id && !set_steps_shown();   /* (its steps wait for both to come out of the last fight) */
    /* the fight is over here and the lobby hasn't the other's report: it takes this one's alone after a minute */
    int unsaid = s && net_set_end2() && s->phase == RS_PLAY && fought == s->id && fought_game == s->game;
    int waits = s && set_searching && !set_fighting && (s->phase == RS_SEARCH || next || unsaid);
    if (!waits) wait_from = 0;
    else if (!wait_from) wait_from = now;
    int lost = s && s->phase != RS_OVER ? set_link_lost(now) : LINK_THERE;
    InterlockedExchange(&set_link_is, lost);
    if (set_notice.on) { set_line_say(set_notice.big, set_notice.low, -1, 0, &set_notice.plate); return; }
    if (!s || s->heard_ms > 15000) { set_line_say(NULL, "", -1, 0, NULL); return; }
    SetPlate p;
    memset(&p, 0, sizeof p);
    int secs = s->phase == RS_SEARCH && s->left_ms > 0 ? (s->left_ms + 999) / 1000 : -1;
    char clock[16] = "";
    if (secs >= 0) snprintf(clock, sizeof clock, "%d:%02d", secs / 60, secs % 60);
    if (lost && (set_stalled || (set_left && s->phase == RS_PLAY) || (waits && now - wait_from >= SET_WAIT_MS))) {   /* (who is waited for doesn't matter then) */
        int told = lost == LINK_LONG && set_tell_on() && set_fighting;
        if (told && tell.kind && tell_drawn) { set_line_say(NULL, "", -1, 0, NULL); return; }   /* (the window says it) */
        const char *does = told && !tell.kind && tell_lost == s->id ? "Leaving\342\200\246" : lost == LINK_LOST || set_tell_on() ? "Reconnecting\342\200\246" : "No answer";
        set_plate_row(&p, "Connection lost", does);
        set_line_say("Connection lost", does, -1, 0, &p);
    } else if (set_stalled && !set_left) {
        snprintf(t, sizeof t, "Waiting for %s", set_their_name(s));
        set_plate_row(&p, "Waiting for", set_their_name(s));
        set_line_say(t, "", -1, 0, &p);
    } else if (set_left && (s->phase == RS_PLAY || ((s->phase == RS_SEARCH || next) && (s->left_ms <= 0 || s->left_ms > SET_BACK_MS)))) {
        set_name_left(t, sizeof t, s);
        set_plate_row(&p, "Left the set", set_their_name(s));
        set_line_say(t, "", -1, 0, &p);
    } else if (s->idle && set_fighting) {   /* (the lobby's idle rule: said until the fight is over) */
        int they = s->idle == RS_IDLE_THEY;
        if (they) snprintf(t, sizeof t, "%s stood still", set_their_name(s));
        set_plate_row(&p, s->idle == RS_IDLE_WARN ? "Standing still" : "Stood still", they ? set_their_name(s) : s->idle == RS_IDLE_WARN ? "Move, or lose" : "Game lost");
        set_line_say(they ? t : s->idle == RS_IDLE_WARN ? "Move, or you lose this game" : "You stood still", they ? "This game is yours" : s->idle == RS_IDLE_WARN ? "" : "This game is lost", -1, 0, &p);
    } else if (s->phase == RS_SEARCH && set_at_select && !set_searching && !set_fighting) {
        set_plate_row(&p, secs >= 0 ? "Search again" : "Set", secs >= 0 ? clock : "Search again");
        p.clock = secs >= 0; p.urgent = secs >= 0 && secs <= SET_HURRY;
        set_line_say("Search again", "", secs, p.urgent, &p);
    } else if (waits && now - wait_from >= SET_WAIT_MS) {
        snprintf(t, sizeof t, "Waiting for %s", s->name[0] ? s->name : "opponent");
        set_plate_row(&p, "Waiting for", set_their_name(s));
        if (secs >= 0) { set_plate_row(&p, "Time left", clock); p.clock = 2; }
        set_line_say(t, "", secs, 0, &p);
    } else set_line_say(NULL, "", -1, 0, NULL);
}

/* The set's end with its reason and always the rating, "0-0" left out. The reason is on the first bar when no
 * game was scored. */
static int set_canceled_say(const NetSet *s) {   /* the vote's own plate, as its question was (set_vote.h); the rating is as it was */
    SetPlate p;
    if (s->why != RS_WHY_CANCELLED || !set_page_second()) return 0;
    memset(&p, 0, sizeof p);
    set_plate_row(&p, "Set canceled.", "");
    p.vote = SET_VOTE_DONE; p.number = -1;
    InterlockedExchange(&set_mmr_said, (LONG)(s->mmr + 1));
    set_notice_show("Set canceled", "Both players agreed", 1, &p);
    return 1;
}
static void set_end_say(const NetSet *s) {
    SetPlate p;
    if (set_canceled_say(s)) return;
    char big[64], low[64], score[16], t[32];
    int won = s->why == RS_WHY_WON || s->why == RS_WHY_THEY_LEFT, scored = s->wins || s->losses, moved = (int)s->mmr - (int)s->mmr_was;
    const char *what = s->why == RS_WHY_CANCELLED ? "Set canceled" : s->why == RS_WHY_VOID ? "No contest" : won ? "Set won" : "Set lost";
    char why[48] = "";
    memset(&p, 0, sizeof p);
    if (s->why == RS_WHY_CANCELLED) snprintf(why, sizeof why, "Both players agreed");
    else if (s->why == RS_WHY_VOID) snprintf(why, sizeof why, "%s", rs_void_text(s->void_why));
    else if (s->why == RS_WHY_THEY_LEFT || s->why == RS_WHY_YOU_LEFT) set_left_text(why, sizeof why, s);
    snprintf(score, sizeof score, "%d-%d", s->wins, s->losses);
    int how = set_lost_words() && s->why == RS_WHY_THEY_LEFT && s->how_left > RS_HOW_WENT ? s->how_left : 0;   /* (a name and "disconnected" are too long for a bar here) */
    int left = !scored && why[0] && (s->why == RS_WHY_THEY_LEFT || s->why == RS_WHY_YOU_LEFT);
    if (left) set_plate_row(&p, how ? how == RS_HOW_DROPPED ? "Disconnected" : "Forfeited" : why, what);   /* (how in the bar's wide part: in the other it was cut, side by side) */
    else set_plate_row(&p, what, scored ? score : why[0] ? why : "-");
    if (scored && how) set_plate_row(&p, how == RS_HOW_DROPPED ? "Disconnected" : "Forfeited", set_their_name(s));
    else if (scored && why[0]) set_plate_row(&p, "Reason", why);
    snprintf(t, sizeof t, "%u", (unsigned)s->mmr);
    set_plate_row(&p, "Rating", t);
    if (moved) { snprintf(p.more, sizeof p.more, "%+d", moved); p.up = moved > 0; }
    snprintf(big, sizeof big, "%s%s%s", what, scored ? "  " : "", scored ? score : "");
    if (moved) snprintf(low, sizeof low, "%s%sRating %u  %+d", why, why[0] ? "   " : "", (unsigned)s->mmr, moved);
    else snprintf(low, sizeof low, "%s%sRating %u, no change", why, why[0] ? "   " : "", (unsigned)s->mmr);
    InterlockedExchange(&set_mmr_said, (LONG)(s->mmr + 1));
    set_notice_show(big, low, 1, &p);
    if (set_banner_on() && (won || s->why == RS_WHY_LOST || s->why == RS_WHY_YOU_LEFT) && s->mmr <= SET_BANNER_MOST && s->mmr_was <= SET_BANNER_MOST) {
        set_notice.banner.won = won; set_notice.banner.was = (unsigned)s->mmr_was; set_notice.banner.now = (unsigned)s->mmr;
        if (why[0]) set_left_row(&set_notice.before, s);
        set_notice.across = 1;
    }
}

#include "gpu_set_end.h"

static void set_follow(void) {
    static NetSet was;
    NetSet s;
    int left = InterlockedExchange(&set_left_due, 0);
    if (set_board_up() || (between_at && between_read)) InterlockedExchange(&set_paged_since, 1);
    if (set_versus_up() && !set_versus_due()) set_versus_end("the set goes on without it");
    if (!net_set_get(&s) || !s.id) { between_follow(NULL); tell_follow(NULL); set_line_follow(NULL); return; }
    between_follow(&s);
    int news = was.id != s.id || was.phase != s.phase || was.step != s.step;
    if (s.phase != RS_OVER && s.id != set_lived && set_seen_on()) InterlockedExchange(&set_mmr_paged, 0);   /* (that was the last set's) */
    if (s.phase != RS_OVER) { set_lived = s.id; if (set_notice.late) set_notice.on = set_notice.late = 0; }
    if (s.phase == RS_PLAY) InterlockedExchange(&set_at_select, 0);
    was = s;
    char big[64], low[64] = "", t[16];
    SetPlate p;
    memset(&p, 0, sizeof p);
    if (net_set_end2() && s.phase == RS_OVER) {   /* (nothing after it: who leaves then changes nothing) */
        if (news && !ending_on) set_end_say(&s);
    } else if (news && s.phase == RS_OVER && !set_canceled_say(&s)) {
        int won = s.why == RS_WHY_WON || s.why == RS_WHY_THEY_LEFT, k = 0;
        snprintf(t, sizeof t, "%d-%d", s.wins, s.losses);
        if (s.why == RS_WHY_CANCELLED) { snprintf(big, sizeof big, "Set canceled"); set_plate_row(&p, big, t); k = snprintf(low, sizeof low, "Both players agreed"); }
        else if (s.why == RS_WHY_VOID) { snprintf(big, sizeof big, "No contest"); set_plate_row(&p, big, t); }
        else { snprintf(big, sizeof big, "Set %s  %s", won ? "won" : "lost", t); set_plate_row(&p, won ? "Set won" : "Set lost", t); }
        if (s.why == RS_WHY_THEY_LEFT || s.why == RS_WHY_YOU_LEFT) { set_left_row(&p, &s); set_left_text(low, sizeof low, &s); k = (int)strlen(low); }
        if (s.mmr != s.mmr_was) {
            snprintf(low + k, sizeof low - (size_t)k, "%s%s %u  %+d", k ? "   " : "", set_rating_word(), (unsigned)s.mmr, (int)s.mmr - (int)s.mmr_was);
            InterlockedExchange(&set_mmr_said, (LONG)(s.mmr + 1));
            snprintf(t, sizeof t, "%u", (unsigned)s.mmr);
            set_plate_row(&p, set_rating_word(), t);
            snprintf(p.more, sizeof p.more, "%+d", (int)s.mmr - (int)s.mmr_was);
            p.up = s.mmr > s.mmr_was;
        }
        set_notice_show(big, low, 1, &p);
    } else if (left && !set_notice.on) {
        set_name_left(big, sizeof big, &s);
        set_plate_row(&p, "Left the set", set_their_name(&s));
        set_notice_show(big, "", 0, &p);
    }
    if (news && s.phase == RS_OVER && !ending_on) set_end_shown(&s);
    set_line_follow(&s);
    tell_follow(&s);
}

int set_screen_due(void) {
    return net_sets_on();   /* (one queue, Ranked: set_search_on is said for it alone) */
}
static unsigned set_nav_of(u64 b, i32 lx, i32 ly) {
    return (b >> 13 & 1 || ly > 16384 ? SET_NAV_UP : 0) | (b >> 15 & 1 || ly < -16384 ? SET_NAV_DOWN : 0)
           | (b >> 12 & 1 || lx < -16384 ? SET_NAV_LEFT : 0) | (b >> 14 & 1 || lx > 16384 ? SET_NAV_RIGHT : 0)
           | (b & 1 ? SET_NAV_A : 0) | (b >> 1 & 1 ? SET_NAV_B : 0) | (b >> 10 & 1 ? SET_NAV_PLUS : 0)
           | (b >> 6 & 1 ? SET_NAV_L : 0) | (b >> 7 & 1 ? SET_NAV_R : 0);
}
void set_screen_pad(unsigned long long buttons, int lx, int ly) { InterlockedExchange(&set_pad_nav, (LONG)set_nav_of(buttons, lx, ly)); }
static void set_stars_frame(void);
static void corner_frame(void);
void set_screen_frame(unsigned nav) {
    if (set_screen_due()) {   /* (while the search goes on, and between two games: there before the first strike) */
        NetSet n;
        set_pictures_start();
        if (set_screen_up() || (net_set_get(&n) && (n.phase == RS_SEARCH || rs_stepping(n.phase) || (set_banner_on() && n.phase == RS_PLAY)) && !set_fighting) || set_searching) set_page_warm();
    }
    set_follow();
    ending_follow();
    corner_frame();
    set_stars_frame();
    if (set_fighting && set_menu_on() && set_screen_due()) set_page_warm();   /* (its menu opens at once) */
    nav |= (unsigned)set_pad_nav;
    static int was_up;
    int up = set_screen_up();
    if (up && !was_up) set_held = nav;   /* (what was held as it came up is not a press in it) */
    was_up = up;
    if (!up) return;
    const unsigned DIRS = SET_NAV_UP | SET_NAV_DOWN | SET_NAV_LEFT | SET_NAV_RIGHT;
    ULONGLONG now = GetTickCount64();
    unsigned pressed = nav & ~set_held, dirs = nav & DIRS;
    if (pressed & DIRS) set_next = now + 400;   /* (held: again after 0.4 s, then every 80 ms, as in the settings menu) */
    else if (dirs && now >= set_next) { pressed |= dirs; set_next = now + 80; }
    set_held = nav;
    if (pressed) set_screen_press(pressed);
}

/* ---- the hold -----------------------------------------------------------------------------------
 * The screen is up in a hold of the game's thread at the match's set-up. The steps are net_set_steps.c's. */
int set_screen_decided(int *game, unsigned *id) {
    NetSet s;
    if (!net_set_get(&s) || s.phase != RS_PLAY) return -1;
    *game = s.game; *id = s.id;
    return s.stage;
}

int set_screen_hold(void (*pump)(void), int *game, unsigned *id) {
    ULONGLONG start = GetTickCount64();
    SetSteps s;
    InterlockedExchange(&set_searching, 0);   /* (found: the next one is another) */
    InterlockedExchange(&set_at_select, 0);
    InterlockedExchange(&set_title_up, 0);
    InterlockedExchange(&set_left, 0);
    set_fight_on(0);
    if (!set_steps_begin(SET_STEPS_HELD)) return -1;
    set_pictures_start();
    os_log("[set] the match is set up: held for the lobby's stage\n");
    for (;;) {
        if (pump) pump();
        set_steps_frame(0, &s);
        if (s.state == SET_STEPS_DONE || s.state == SET_STEPS_FAILED) break;   /* (decided in the game's own scene: at once) */
        gfx_present_again();   /* (0 where a frame can't be shown again: the steps then run out, and the lobby chooses) */
        Sleep(16);
    }
    set_steps_end();
    double held = (double)(GetTickCount64() - start) / 1000.0;
    if (s.state == SET_STEPS_FAILED) {
        os_log("[set] held for %.1f s: %s: the match is played as the game set it up\n", held, s.why);
        return -1;
    }
    set_steps_taken(s.id, s.step);
    *game = s.game; *id = s.id;
    os_log("[set] held for %.1f s\n", held);
    return s.stage;
}

/* ---- drawing ----------------------------------------------------------------------------------
 * As the game's own stage select and fighter select (set_page_draw); where their files can't be read, plainly, in the settings
 * menu's look (gpu_menu.c). */
#define SET_PICTURES_VERSION 0x5E700001u   /* (of the overlay's one picture: the news posts' count up from 1) */
#define S_PAGE OVL_RGBA(239, 240, 245, 255)
#define S_INK OVL_RGBA(36, 46, 56, 255)
#define S_TEXT OVL_RGBA(28, 30, 40, 255)
#define S_SOFT OVL_RGBA(98, 102, 118, 255)
#define S_FIELD OVL_RGBA(221, 226, 234, 255)
#define S_CLOSED OVL_RGBA(200, 203, 212, 255)
#define S_FAINT OVL_RGBA(140, 144, 158, 255)
#define S_YOU OVL_RGBA(126, 52, 214, 255)
#define S_THEY OVL_RGBA(205, 30, 45, 255)
#define S_YELLOW OVL_RGBA(250, 204, 52, 255)
#define S_BLACK OVL_RGBA(0, 0, 0, 255)
#define S_WHITE OVL_RGBA(255, 255, 255, 255)

static float set_text_w(const char *t, float size) { return (float)ui_text_columns(t) * size / 2; }

/* t in at most `room`: smaller letters first, down to two thirds, then cut. align: 0 from x, 1 its middle at x, 2 to x. */
static void set_text(float x, float y, float size, float room, int align, int shaded, unsigned color, const char *t) {
    char cut[204];
    float full = set_text_w(t, size), fit = size;
    if (full > room) fit = size * (room / full > 2.0f / 3 ? room / full : 2.0f / 3);
    snprintf(cut, 200, "%s", t);
    if (set_text_w(cut, fit) > room + 0.5f) {
        size_t n = ui_prefix_bytes(cut, (int)(room / (fit / 2)) - 3);
        memcpy(cut + n, "...", 4);
    }
    float w = set_text_w(cut, fit);
    x -= align == 1 ? w / 2 : align == 2 ? w : 0;
    (shaded ? ovl_text : ovl_text_flat)(x, y + (size - fit) / 2, fit, color, cut);
}

static void set_cross(float x, float y, float w, float h, float t, unsigned color) {
    const float a[8] = {x, y, x + t, y, x + w, y + h, x + w - t, y + h}, b[8] = {x + w - t, y, x + w, y, x + t, y + h, x, y + h};
    ovl_quad_soft(a, color);
    ovl_quad_soft(b, color);
}

/* A band t wide around the inside of x, y, w x h: what is in it stays seen. */
static void set_border(float x, float y, float w, float h, float t, unsigned color) {
    ovl_rect(x, y, w, t, color);
    ovl_rect(x, y + h - t, w, t, color);
    ovl_rect(x, y + t, t, h - 2 * t, color);
    ovl_rect(x + w - t, y + t, t, h - 2 * t, color);
}
static void set_frame(float x, float y, float w, float h, float s) {   /* (as gpu_menu.c's cursor_frame, open: a picture is under it) */
    float k = 0.5f - 0.5f * cosf(6.2831853f * (float)(GetTickCount64() % 1200) / 1200.0f);
    set_border(x - 9 * s, y - 9 * s, w + 18 * s, h + 18 * s, 4 * s, OVL_RGBA(250, (unsigned)(204 - 58 * k), (unsigned)(52 - 22 * k), 255));
    set_border(x - 5 * s, y - 5 * s, w + 10 * s, h + 10 * s, 5 * s, S_BLACK);
}

/* The line at the top, sliding in: the game's own bars (set_plate). In the middle; on the fighter select beside its title, on its top
 * edge, where it covers no fighter. Where the game's files can't be read: slanted, near-black with a gold edge, in the menu's font. */
static void set_slant(float x, float y, float w, float h, float lean, unsigned color) {   /* (its lower left corner at x, its upper right one at x + w) */
    const float p[8] = {x + lean, y, x + w, y, x + w - lean, y + h, x, y + h};
    ovl_quad_soft(p, color);
}
static void set_line_plain(float w, float s, float slide) {
    enum { BIG, CLOCK, SMALL, TEXTS, EDGE_GOLD = 0x00C9FF, EDGE_RED = 0x3C46FF };
    unsigned edge = set_line.urgent ? EDGE_RED : EDGE_GOLD;
    char clock[16] = "";
    if (set_line.secs >= 0) snprintf(clock, sizeof clock, "%d:%02d", set_line.secs / 60, set_line.secs % 60);
    const char *text[TEXTS] = {set_line.big, clock, set_line.low};
    const float size[TEXTS] = {33.6f * s, 33.6f * s, 24 * s};
    const unsigned color[TEXTS] = {0xFFFFFF, edge, EDGE_GOLD};
    float wide[TEXTS];
    for (int i = 0; i < TEXTS; i++) wide[i] = set_text_w(text[i], size[i]);
    int two = set_line.low[0] != 0;
    float high = (two ? 122.0f : 78.0f) * s, lean = high * 0.28f, gap = clock[0] ? 36 * s : 0;
    float first = wide[BIG] + gap + wide[CLOCK], in = first > wide[SMALL] ? first : wide[SMALL], bw = in + 2 * lean + 72 * s;
    if (bw < 380 * s) bw = 380 * s;
    float x = (w - bw) / 2, y = 28 * s - slide * (high + 40 * s), e = 4 * s;
    set_slant(x + 6 * s, y + 7 * s, bw, high, lean, OVL_RGBA(0, 0, 0, 90));
    set_slant(x, y, bw, high, lean, edge | 0xFF000000u);
    set_slant(x + e * 1.2f, y + e, bw - e * 2.4f, high - 2 * e, lean * (high - 2 * e) / high, OVL_RGBA(17, 17, 17, 255));
    const float at[TEXTS][2] = {{w / 2 - first / 2, y + 39 * s + (two ? 2 * s : 0)}, {w / 2 - first / 2 + wide[BIG] + gap, y + 39 * s + (two ? 2 * s : 0)},
                                {w / 2 - wide[SMALL] / 2, y + 89 * s}};
    for (int i = 0; i < TEXTS; i++) if (text[i][0]) ovl_text_flat(at[i][0], at[i][1] - size[i] / 2, size[i], color[i] | 0xFF000000u, text[i]);
}
/* The menu of a Ranked set (set_vote.h's VoteMenu), drawn plainly, where the game's files can't be read (else gpu_set_hud.h): a panel in the middle */
static void set_menu_text(float mid, float y, float size, unsigned colour, const char *t) { ovl_text_flat(mid - set_text_w(t, size) / 2, y - size / 2, size, colour | 0xFF000000u, t); }
static void set_menu_draw(const VoteMenu *m, float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, wide = 620 * s, high = 392 * s, x = (w - wide) / 2, y = (h - high) / 2, mid = w / 2;
    char t[96];
    ovl_rect(x, y, wide, high, OVL_RGBA(12, 12, 14, 225));
    set_border(x, y, wide, high, 4 * s, OVL_RGBA(255, 201, 0, 255));
    if (m->confirm) {
        int vote = m->confirm == SET_MENU_VOTE, agree = vote && m->vote == SET_MENU_AGREE;
        set_menu_text(mid, y + 90 * s, 38 * s, 0xFFFFFF, !vote ? "Forfeit this set?" : agree ? "Agree to cancel this set?" : "Vote to cancel this set?");
        if (agree) snprintf(t, sizeof t, "Ratings won't change.  %d", m->secs);
        else snprintf(t, sizeof t, "%s", vote ? "Your opponent must agree. Ratings won't change." : "It counts as a loss, whatever the score is.");
        set_menu_text(mid, y + 150 * s, 24 * s, 0xC0C0C0, t);
        for (int i = 0; i < 2; i++) {
            float bx = mid + (i ? 20 : -240) * s, by = y + 240 * s;
            ovl_rect(bx, by, 220 * s, 80 * s, i == m->yes ? OVL_RGBA(208, 32, 36, 255) : OVL_RGBA(60, 60, 64, 255));
            set_menu_text(bx + 110 * s, by + 40 * s, 36 * s, 0xFFFFFF, i ? "Yes" : "No");
        }
        return;
    }
    if (m->ping >= 0) snprintf(t, sizeof t, "Set %d - %d     Ping %d ms", m->wins, m->losses, m->ping);
    else snprintf(t, sizeof t, "Set %d - %d", m->wins, m->losses);
    set_menu_text(mid, y + 44 * s, 26 * s, 0xC0C0C0, t);
    for (int i = 0; i < SET_MENU_ROWS; i++) {
        float by = y + (84 + 96 * (float)i) * s;
        int dim = i == SET_MENU_VOTE && (m->vote == SET_MENU_CANT || m->vote == SET_MENU_ASKED);
        snprintf(t, sizeof t, "%s", i == SET_MENU_RESUME ? "Resume" : i == SET_MENU_FORFEIT ? "Forfeit" : "Vote to cancel");
        if (i == SET_MENU_VOTE && m->vote == SET_MENU_AGREE) snprintf(t, sizeof t, "Agree to cancel  %d", m->secs);
        if (i == SET_MENU_VOTE && m->vote == SET_MENU_ASKED) snprintf(t, sizeof t, "Voted to cancel...  %d", m->secs);
        ovl_rect(x + 40 * s, by, wide - 80 * s, 80 * s, i == m->row ? OVL_RGBA(208, 32, 36, 255) : OVL_RGBA(60, 60, 64, 255));
        set_menu_text(mid, by + 40 * s, 36 * s, dim ? 0x909090 : 0xFFFFFF, t);
    }
}
static void set_line_under(float w, float h);
static void set_tell_plain(float w, float h) {   /* the window with OK, where the game's files can't be read */
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, wide = 1240 * s, high = 340 * s, x = (w - wide) / 2, y = (h - high) / 2;
    ovl_rect(x, y, wide, high, OVL_RGBA(12, 12, 14, 240));
    set_border(x, y, wide, high, 4 * s, OVL_RGBA(255, 201, 0, 255));
    set_menu_text(w / 2, y + 80 * s, 38 * s, 0xFFFFFF, tell.say.line);
    set_menu_text(w / 2, y + 140 * s, 34 * s, 0xFFFFFF, tell.say.low);
    ovl_rect(w / 2 - 130 * s, y + 210 * s, 260 * s, 80 * s, OVL_RGBA(208, 32, 36, 255));
    set_menu_text(w / 2, y + 250 * s, 36 * s, 0xFFFFFF, "OK");
}

/* The stars of the games won on the fight's damage panels: from its GO! on, as the score was then, and gone with the
 * panels, or while its last picture goes darker. All on the thread that presents. */
static struct { int on, wins[2]; float seen; ULONGLONG last; SetHudPlace place; } stars;
enum { STARS_IN_MS = 200, STARS_OUT_MS = 250 };
int set_stars_on(void) {
    static int on = -1;
    if (on < 0) on = ranked_sets_on();
    return on;
}
int set_stars_shown(void) { return stars.seen > 0; }
static void set_stars_frame(void) {
    if (!set_stars_on()) return;
    ULONGLONG now = GetTickCount64();
    float ms = now - stars.last < 100 ? (float)(now - stars.last) : 0;
    stars.last = now;
    NetSet n;
    if (!set_fighting) stars.on = 0;
    else if (!stars.on && game_fight_on() && set_screen_due() && net_set_get(&n) && n.id && n.phase != RS_NONE && n.phase != RS_OVER) {
        stars.on = 1; stars.wins[0] = n.wins; stars.wins[1] = n.losses;
        os_log("[set] stars: %d and %d over game %d's panels\n", n.wins, n.losses, n.game);
    }
    SetHudPlace p;
    int there = stars.on || stars.seen > 0 ? set_panels_look(&p) : 0, up = stars.on && there > 0 && !set_between_shown(NULL);
    static int was;
    if (up) stars.place = p;
    if (up != was) os_log("[set] stars: %s, panels at %.0f %.0f and %.0f %.0f\n", up ? "up" : "going", (double)stars.place.x[0], (double)stars.place.y[0], (double)stars.place.x[1], (double)stars.place.y[1]);
    was = up;
    stars.seen += up ? ms / STARS_IN_MS : -ms / STARS_OUT_MS;
    stars.seen = there < 0 || stars.seen < 0 ? 0 : stars.seen > 1 ? 1 : stars.seen;
}
static void set_vote_as_plate(SetPlate *q, const SetVotePlate *vote) {
    q->vote = vote->kind; q->share = vote->share; q->hold = vote->hold; q->number = vote->number; q->colour = vote->colour;
    memcpy(q->label[0], vote->say, sizeof q->label[0]);
}
/* ---- the search's tag (gpu_set.h SetCorner) ---- */
/* The stage's clock stops when the time is up, but the stage is seen for some 2 s more, until the game goes to black. So the tag stays
 * until that black begins, and goes with it (measured in the game: 9 frames). Where the black was never seen to be off, the clock counts. */
enum { CORNER_STAGE_MS = 400, CORNER_GOES_MS = 200, CORNER_BLACK_MS = 150 };   /* no frame of the clock for so long: it has stopped */
static volatile LONG64 corner_stage;                      /* its last frame */
static volatile LONG corner_sound;
static struct { int on, state, light, black; ULONGLONG from, search, found, went; } tag;   /* (the thread that presents) light: the black was off meanwhile; black: the tag went with it, and it is still on */
static u32 tag_told;                                      /* the set whose opponent was said: once each */
enum { TAG_NONE, TAG_SEARCH, TAG_FOUND };                 /* NONE: between two games of a set */
static void corner_found(const NetSet *s, ULONGLONG now) {
    tag.state = TAG_FOUND; tag.found = now; tag_told = s->id;
    InterlockedExchange(&corner_sound, 1);
    os_log("[set] the search's tag: opponent found after %llu ms\n", now - tag.search);
}
void set_corner_stage(void) { InterlockedExchange64(&corner_stage, (LONG64)GetTickCount64()); }
int set_corner_heard(void) { return InterlockedExchange(&corner_sound, 0) != 0; }
static void corner_frame(void) {
    ULONGLONG now = GetTickCount64();
    NetSet s;
    int room = corner_stage && set_room_quiet() && set_screen_due() && !set_fighting, black = set_room_black();
    int runs = room && now - (ULONGLONG)corner_stage < CORNER_STAGE_MS, stage = runs || (room && tag.on && tag.light && set_searching);
    int with = net_set_get(&s) && s.id && s.phase != RS_NONE && s.phase != RS_OVER && s.heard_ms < 15000;
    int fresh = with && s.id != tag_told && s.game <= 1 && !s.wins && !s.losses;   /* (the two may be paired before the stage is there, or before its tag is) */
    if (!black) { tag.black = 0; if (tag.on) tag.light = 1; }
    if (!stage || (black && tag.light)) {
        if (tag.on) {
            if (tag.state != TAG_NONE)
                os_log("[set] the search's tag goes %s, %llu ms after the stage's clock\n", black && tag.light ? "with the black" : "without the black", now - (ULONGLONG)corner_stage);
            tag.black = black && tag.light; tag.on = tag.light = 0; tag.went = now; InterlockedExchange(&corner_sound, 0);
        }
        return;
    }
    if (!tag.on) {
        if (tag.black) return;   /* (the stage may run on under it) */
        tag.on = 1; tag.state = with ? TAG_NONE : TAG_SEARCH; tag.from = tag.search = now;
        if (fresh) corner_found(&s, now);
        return;
    }
    if (tag.state == TAG_SEARCH && with) corner_found(&s, now);
    else if (tag.state == TAG_NONE && fresh && runs) { tag.from = tag.search = now; corner_found(&s, now); }   /* (that set is over, and the next one is there at once) */
    else if (tag.state != TAG_SEARCH && !with && runs) {   /* (that set is over already, and the search goes on) */
        if (tag.state == TAG_NONE) tag.from = now;
        tag.state = TAG_SEARCH; tag.search = now;
    }
}
static int corner_look(SetCorner *c) {                    /* 1: the tag is seen, and as what */
    ULONGLONG now = GetTickCount64(), goes = tag.black ? CORNER_BLACK_MS : CORNER_GOES_MS;
    if (tag.state == TAG_NONE || !tag.from || (!tag.on && now - tag.went >= goes)) return 0;
    if (!c) return 1;
    ULONGLONG at = tag.on ? now : tag.went;
    c->ms = (int)(now - tag.from);
    c->secs = (int)((at - tag.search) / 1000);
    c->found_ms = tag.state == TAG_FOUND ? (int)(now - tag.found) : -1;
    c->players = -1;   /* (this lobby says no number) */
    c->shown = tag.on ? 1 : 1 - (float)(now - tag.went) / goes;
    return 1;
}
static int corner_up(void) { return corner_look(NULL); }
static void corner_plain(const SetCorner *c, float w, float s) {   /* where the game's files can't be read, or another picture is up */
    unsigned a = (unsigned)(255 * c->shown + 0.5f);
    float x = w - 540 * s, y = 22 * s, high = 84 * s, size = 38 * s;
    int found = c->found_ms >= 0;
    char t[48];
    set_slant(x, y, 560 * s, high, 22 * s, found ? OVL_RGBA(255, 184, 11, a) : OVL_RGBA(15, 16, 19, a));
    ovl_text_flat(x + 60 * s, y + (high - size) / 2, size, found ? OVL_RGBA(15, 16, 19, a) : OVL_RGBA(240, 242, 245, a), found ? "Opponent found" : "Searching");
    if (found) return;
    snprintf(t, sizeof t, "%d:%02d", c->secs / 60, c->secs % 60);
    ovl_text_flat(w - 26 * s - set_text_w(t, size), y + (high - size) / 2, size, OVL_RGBA(255, 184, 11, a), t);
    if (c->players < 0) return;
    snprintf(t, sizeof t, c->players == 1 ? "%d player in sets" : "%d players in sets", c->players);
    ovl_rect(x + 210 * s, y + high, 330 * s, 40 * s, OVL_RGBA(52, 55, 61, a));
    ovl_text_flat(w - 26 * s - set_text_w(t, 25 * s), y + high + 7 * s, 25 * s, OVL_RGBA(235, 237, 240, a), t);
}
static void corner_put(float w, float h, float s, int alone) {     /* alone: no other picture is wanted this frame */
    SetCorner c;
    if (!corner_look(&c)) return;
    int there = set_corner(s);
    if (there > 0 && alone) set_corner_draw(&c, w, h);
    else if (there) corner_plain(&c, w, s);                        /* (0: its pieces are being drawn, a moment) */
}

static void set_line_all(float w, float h);
void set_line_draw(float w, float h) { set_line_all(w, h); ending_light(w, h); }
static void set_line_all(float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920;
    VoteMenu m;
    SetVotePlate vote;
    SetHud n;
    SetHudPlace at = stars.place;
    int menu = set_vote_menu(&m), busy = set_cover_on() || set_between_shown(NULL) || set_board_up() || set_board_darkens() || set_ranking_up() == 2 || set_guide_up() == 2;
    memset(&n, 0, sizeof n);
    if (menu) {
        n.menu.up = 1; n.menu.page = set_board_up(); n.menu.game = m.wins + m.losses + 1; n.menu.popup = set_menu_popup(); n.menu.vote = m;
        memset(n.menu.vote.they, 0, sizeof n.menu.vote.they);
    }
    int black = set_cover_on() && !(set_between_shown(NULL) || set_board_up() || set_board_darkens() || set_ranking_up() == 2 || set_guide_up() == 2);
    if (tell_up && (!busy || black) && !set_versus_up()) {   /* (over everything but a set's own pages; what else was up waits) */
        if (black) ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, 255));
        n.menu.up = 0; n.tell = tell.say;
        if (stars.seen > 0) { n.stars = 1; memcpy(n.wins, stars.wins, sizeof n.wins); for (int i = 0; i < 2; i++) at.a[i] *= stars.seen; }
        int there = set_hud(&n, s);
        if (there > 0) set_hud_draw(&n, &at, w, h);
        else if (there < 0) set_tell_plain(w, h);
        if (!there) {   /* (it is being drawn: what was there stays) */
            if (set_line_up) set_line_under(w, h);
            set_hud_draw(&n, &at, w, h);
            return;
        }
        LONG64 t = (LONG64)GetTickCount64();
        InterlockedCompareExchange64(&tell_from, t, 0); InterlockedExchange64(&tell_drawn, t);
        return;
    }
    if (set_versus_draw(w, h)) return;   /* (one picture a frame; a menu that was open goes at the pad's next poll) */
    if (stars.seen > 0) { n.stars = 1; memcpy(n.wins, stars.wins, sizeof n.wins); for (int i = 0; i < 2; i++) at.a[i] *= stars.seen; }
    if (!busy) corner_put(w, h, s, !menu && !n.stars && !set_hud_leaving() && !set_line_up && !set_vote_plate(&vote) && !set_ranking_up());
    if (busy) {   /* (the page has the menu in its own picture; the stars go with the held one, under its black, until the page is there) */
        int page = set_board_menu(menu ? &n.menu : NULL);
        set_line_under(w, h);
        if (menu && !page) set_menu_draw(&m, w, h);
        n.menu.up = 0;
        if (n.stars && set_hud(&n, s) > 0) set_hud_draw(&n, &at, w, h);   /* (dropped when this frame has a picture) */
        return;
    }
    if (menu || n.stars || set_hud_leaving()) {
        if (!menu && !set_line_up && set_vote_plate(&vote)) set_vote_as_plate(&n.plate, &vote);
        int there = set_hud(&n, s);
        if (there >= 0) {
            if (set_line_up && !menu) set_line_under(w, h);
            if (there) set_hud_draw(&n, &at, w, h);
            if (set_line_up && menu) set_line_plain(w, s, 0);
            return;
        }
    }
    set_line_under(w, h);
    if (menu) set_menu_draw(&m, w, h);
}
static void set_line_under(float w, float h) {
    static ULONGLONG up_at, last;
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, wide = 0, high = 0;
    SetVotePlate vote;
    if (set_cover_on()) {
        ULONGLONG t = GetTickCount64() - (ULONGLONG)set_covered;
        ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, t < SET_COVER_IN ? (unsigned)(255 * t / SET_COVER_IN) : 255));
    }
    unsigned dims = 0;   /* (the page lays it, if it is drawn) */
    SetBetween between;
    if (set_between_shown(&between)) {   /* (the held picture goes darker; a shape would be over the stages' pictures too: overlay_image's order) */
        unsigned black = between.ms < BETWEEN_DARK_MS ? (unsigned)(BETWEEN_DARK * between.ms / BETWEEN_DARK_MS) : BETWEEN_DARK;
        if (set_enter_black()) black = black_of(between.ms, between_waits(between_at));
        if (set_board_dims(black)) dims = black;
        else ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, black));
    }
    if (set_guide_draw(w, h)) return;
    if (set_ranking_up() == 2 && set_ranking_draw(w, h)) return;
    int voting = !set_line_up && set_vote_plate(&vote);
    if (!(voting && set_board_select()) && (set_board_up() || set_board_darkens()) && set_board_draw(w, h)) return;   /* (one picture a frame; the scene's own tab says who left; over the fighter select the vote comes first) */
    if (dims) ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, dims));   /* (it has just gone: not the fight's last picture for a frame) */
    if (set_versus_draw(w, h)) return;   /* (the page went, on the game's thread, since it was asked for in this frame) */
    if (voting) {   /* (the vote to cancel, at the right edge, under the fight's clock) */
        SetPlate q;
        memset(&q, 0, sizeof q);
        set_vote_as_plate(&q, &vote);
        if (set_plate(&q, s, &wide, &high) > 0) set_plate_put(w - wide, 102 * s);
        return;
    }
    if (!set_line_up) { if (!set_ranking_draw(w, h) && set_guide_tag() && !corner_up()) set_guide_tag_draw(w, h); return; }
    if (set_notice.on && set_notice.across) {
        int drawn = set_banner(&set_notice.banner, s);
        ULONGLONG t = GetTickCount64();
        int due = set_notice.begun || banner_due(t);
        if (!drawn && due) return;
        if (drawn >= 0 && !due) {   /* (made ready, it waits; who left is said meanwhile) */
            set_notice.before.own = set_tell_on();
            if (set_notice.before.rows && set_plate(&set_notice.before, s, &wide, &high) > 0) set_plate_put((w - wide) / 2, 24 * s);
            return;
        }
        if (drawn > 0) {
            if (!set_notice.begun) {
                set_notice.begun = 1; set_notice.drawn = t;
                os_log("[set] the band for the set's end is up: %s, rating %u to %u, %llu ms after it was said, frame %d of the results\n", set_notice.banner.won ? "won" : "lost", set_notice.banner.was, set_notice.banner.now, t - set_notice.made, (int)set_results_at);
            }
            ending_count_sounds(set_notice.banner.was, set_notice.banner.now, (int)(t - set_notice.drawn));
            set_banner_draw((int)(t - set_notice.drawn), w, h);
            return;
        }
        if (!set_notice.begun) set_notice.across = 0;   /* (it can't be drawn: the plate) */
    }
    SetPlate p = set_line.plate;
    p.own = set_tell_on();
    p.across = set_title_up != 0 && !p.vote;   /* (not set_at_select: the lobby may still say the last game is played) */
    int there = set_plate(&p, s, &wide, &high);
    if (!there) return;   /* (being drawn: a few frames) */
    ULONGLONG now = GetTickCount64();
    if (now - last > 300) up_at = now;
    last = now;
    if (set_notice.on && !set_notice.drawn) set_notice.drawn = now;
    float u = now - up_at < 160 ? 1 - (float)(now - up_at) / 160 : 0;
    if (there < 0) { set_line_plain(w, s, u * u); return; }
    float x = p.across ? (w - 1920 * s) / 2 + 1450 * s - wide / 2 : (w - wide) / 2, y = p.across ? 42 * s - high / 2 : 24 * s;
    if (p.across && set_at_menu) { x = (w - wide) / 2; y = 88 * s; }   /* (the main menu: under its help line, over the tiles' empty tops) */
    if (p.vote) set_plate_put(w - wide + u * u * wide, 102 * s);
    else set_plate_put(x, y - u * u * (high + 60 * s));
}

/* The tiles: where stage i's is. */
#define TILE_W 256
#define TILE_H 142
#define TILE_NAME 38   /* (the name's strip, at its bottom) */
static float tile_x(float x0, int i, float s) { return x0 + (280 + (float)rs_column(i) * 276) * s; }
static float tile_y(int i, float s) { return (350 + (float)rs_row(i) * 152) * s; }

/* The page, but for the tiles that have a picture: a picture is drawn under all shapes (gpu_overlay.h). */
static void set_ground(float w, float h, float x0, float s, unsigned pictures) {
    float y = 0;
    for (int row = 0; row < RS_ROWS; row++) {
        float top = (350 + (float)row * 152) * s, x = 0;
        ovl_rect(0, y, w, top - y, S_PAGE);
        y = top + TILE_H * s;
        for (int i = 0; i < RS_STAGES; i++) {
            if (rs_row(i) != row || !(pictures >> i & 1)) continue;
            ovl_rect(x, top, tile_x(x0, i, s) - x, y - top, S_PAGE);
            x = tile_x(x0, i, s) + TILE_W * s;
        }
        ovl_rect(x, top, w - x, y - top, S_PAGE);
    }
    ovl_rect(0, y, w, h - y, S_PAGE);
}

/* The steps of this game, the one under way in its player's colour. */
static void set_steps(const NetSet *n, float mid, float y, float s) {
    char part[4][64];
    int who[4] = {0}, count, now;
    if (n->phase == RS_PLAY) return;
    if (n->phase == RS_STRIKE || n->game == 1) {   /* (game 1 ends with a pick, or with a third strike: the lobby's --no-pick-last-two) */
        int struck = rs_count(n->yours | n->theirs);
        now = struck == 0 ? 0 : struck < 3 ? 1 : 2;
        int you_first = now == 1 ? !n->my_turn : n->my_turn;   /* (the first to strike has the first and the last step) */
        for (int i = 0; i < 3; i++) {
            who[i] = (i != 1) == you_first ? 1 : 2;
            snprintf(part[i], sizeof part[i], "%s %s %d", who[i] == 1 ? "You" : "They", i == 2 && n->phase == RS_PICK ? "pick" : "strike", i == 1 ? 2 : 1);
        }
        snprintf(part[3], sizeof part[3], "the stage left is played");
        count = n->phase == RS_PICK ? 3 : 4;
    } else {
        int you_ban = n->phase == RS_BAN ? n->my_turn : !n->my_turn;
        now = n->phase == RS_BAN ? 0 : 1;
        snprintf(part[0], sizeof part[0], "%s", you_ban ? "You ban 2" : "They ban 2");
        snprintf(part[1], sizeof part[1], "%s", you_ban ? "They pick 1" : "You pick 1");
        snprintf(part[2], sizeof part[2], "%s", you_ban ? "They may change fighter" : "You may change fighter");
        who[0] = you_ban ? 1 : 2; who[1] = who[2] = you_ban ? 2 : 1;
        count = 3;
    }
    float size = 28 * s, gap = 72 * s, w = 0;
    for (int i = 0; i < count; i++) w += set_text_w(part[i], size) + (i ? gap : 0);
    float x = mid - w / 2;
    for (int i = 0; i < count; i++) {
        if (i) { ovl_text_flat(x + gap / 2 - size / 4, y, size, S_FAINT, ">"); x += gap; }
        float pw = set_text_w(part[i], size);
        if (i == now) {
            ovl_rect(x - 14 * s, y - 8 * s, pw + 28 * s, size + 16 * s, who[i] == 2 ? S_THEY : S_YOU);
            ovl_text(x, y, size, S_WHITE, part[i]);
        } else ovl_text_flat(x, y, size, i < now ? S_FAINT : S_TEXT, part[i]);
        x += pw;
    }
}

static float set_hint(float x, float y, float s, const char *keys, const char *does) {   /* (as gpu_menu.c's key_hint) */
    float ks = 22 * s, kw = set_text_w(keys, ks) + 20 * s;
    ovl_rect(x, y, kw, 34 * s, OVL_RGBA(232, 234, 240, 255));
    ovl_text_flat(x + 10 * s, y + 6 * s, ks, S_TEXT, keys);
    ovl_text(x + kw + 10 * s, y + 5 * s, 24 * s, OVL_RGBA(200, 204, 216, 255), does);
    return x + kw + 10 * s + set_text_w(does, 24 * s) + 34 * s;
}

/* What the game's own screens show of the set. 0: they can't be drawn. */
static int set_page_shown(const SetSteps *n, float w, float h) {
    SetPage p;
    int step = rs_marking(n->phase), play = n->phase == RS_PLAY && n->stage >= 0, at = -1, coin = 0;
    if (!n->id || (!step && !play && n->phase != RS_FIGHTER)) return 0;
    memset(&p, 0, sizeof p);
    snprintf(p.rule, sizeof p.rule, "%s", n->rule);
    snprintf(p.tab, sizeof p.tab, "%s", n->turn);
    snprintf(p.note, sizeof p.note, "%s", n->listed ? "" : n->say);
    p.secs = n->secs; p.urgent = n->secs >= 0 && n->secs <= 10; p.stage = n->stage; p.number = p.colour = -1;
    if (n->phase == RS_FIGHTER) {
        p.kind = SET_PAGE_FIGHTERS;
        p.count = set_steps_list(p.list);
        p.number = n->number; p.colour = n->number >= 0 ? n->colour : -1;
        snprintf(p.player, sizeof p.player, "%s", n->you);
        if (n->listed) {
            for (int i = 0; i < p.count; i++) if (p.list[i] == n->number) at = i;
        } else if (n->can_act) {
            snprintf(p.bar[0], sizeof p.bar[0], "Keep %s", set_fighter_name(n->number));
            snprintf(p.bar[1], sizeof p.bar[1], "Change fighter");
            p.bar_state[0] = n->change ? 1 : 2; p.bar_state[1] = !p.count ? 0 : n->change ? 2 : 1;
            at = SET_PAGE_BAR + (n->change != 0);
        }
        return set_page_draw(&p, at, 0, w, h) != 0;
    }
    p.kind = SET_PAGE_STAGES;
    for (int i = 0; i < RS_STAGES; i++) {
        p.dark[i] = play ? i != n->stage : !(n->allowed >> i & 1);
        p.coin[i] = play ? i == n->stage : (n->allowed & n->marks) >> i & 1;
        if ((n->yours | n->theirs) >> i & 1 && p.dark[i]) snprintf(p.say[i], sizeof p.say[i], n->game == 1 ? "Struck" : "Banned");
    }
    if (n->can_act) {
        snprintf(p.bar[0], sizeof p.bar[0], "Confirm");
        p.bar_state[0] = !n->ready ? 0 : n->cursor == RS_CONFIRM ? 2 : 1;
        at = n->cursor; coin = !n->ready;
        if (at < RS_STAGES) p.stage = at;
        else if (n->marks) p.stage = rs_start(n->marks);
    } else if (step) {   /* (what the other player marks; else the first open one) */
        int first = rs_start(n->marks ? n->marks : n->allowed);
        p.stage = first < RS_STAGES ? first : -1;
    }
    return set_page_draw(&p, at, coin, w, h) != 0;
}

/* The last loser's fighter, plainly: Keep beside Change, or the list of those there are, by name */
static void set_pick_plain(const SetSteps *n, float x0, float s) {
    u8 list[96];
    int count = set_steps_list(list), mine = n->can_act;
    char t[200];
    snprintf(t, sizeof t, "%s   %d", n->my_turn ? n->confirmed ? "Confirmed" : "Keep or change your fighter" : "Please wait", n->secs < 0 ? 30 : n->secs);
    set_text(x0 + 960 * s, 190 * s, 44 * s, 1700 * s, 1, 0, n->my_turn ? S_YOU : S_THEY, t);
    if (n->stage >= 0) {
        snprintf(t, sizeof t, "The stage: %s", RANKED_STAGES[n->stage].name);
        set_text(x0 + 960 * s, 260 * s, 32 * s, 1700 * s, 1, 0, S_TEXT, t);
    }
    if (n->listed) {
        for (int i = 0; i < count; i++) {
            float x = x0 + (60 + (float)(i % SET_FACES_ACROSS) * 150) * s, y = (330 + (float)(i / SET_FACES_ACROSS) * 66) * s;
            int at = list[i] == n->number;
            ovl_rect(x, y, 144 * s, 58 * s, at ? S_YELLOW : S_INK);
            set_text(x + 72 * s, y + 18 * s, 22 * s, 138 * s, 1, 0, at ? S_TEXT : S_WHITE, set_fighter_name(list[i]));
        }
        snprintf(t, sizeof t, "%s, costume %d of 8", set_fighter_name(n->number), n->colour + 1);
        set_text(x0 + 960 * s, 900 * s, 36 * s, 1700 * s, 1, 0, S_TEXT, t);
        return;
    }
    if (!n->my_turn) {
        snprintf(t, sizeof t, "%s", n->say);
        set_text(x0 + 960 * s, 520 * s, 40 * s, 1700 * s, 1, 0, S_TEXT, t);
    }
    for (int i = 0; mine && i < 2; i++) {
        float x = x0 + (i ? 990 : 330) * s, y = 500 * s;
        if (i) snprintf(t, sizeof t, "Change fighter");
        else snprintf(t, sizeof t, "Keep %s", set_fighter_name(n->number));
        if (i == (n->change != 0)) set_frame(x, y, 600 * s, 110 * s, s);
        ovl_rect(x, y, 600 * s, 110 * s, i && !count ? S_CLOSED : S_YELLOW);
        set_text(x + 300 * s, y + 36 * s, 38 * s, 570 * s, 1, 0, i && !count ? S_FAINT : S_TEXT, t);
    }
}

void set_screen_draw(float w, float h) {
    NetSet n;
    float s = h / 1080.0f;
    if (w < 1920 * s) s = w / 1920.0f;   /* (a picture narrower than 16:9: all of it stays in) */
    float x0 = (w - 1920 * s) / 2, mid = w / 2;
    char t[200];
    SetSteps c;
    net_set_get(&n);
    set_steps_look(&c);
    if (set_page_shown(&c, w, h)) return;
    int step = rs_marking(n.phase);
    unsigned pictures = 0;
    const unsigned char *all = step || n.phase == RS_PLAY ? set_pictures(&pictures) : NULL;
    set_ground(w, h, x0, s, pictures);
    {
        const float band[8] = {0, 0, w, 0, w, 78 * s, 0, 168 * s}, black[8] = {0, 0, x0 + 800 * s, 0, x0 + 726 * s, 100 * s, 0, 150 * s};
        ovl_quad_soft(band, S_YOU);
        ovl_quad_soft(black, S_BLACK);
    }
    if (n.id) snprintf(t, sizeof t, "Ranked: game %d of 3", n.game);
    else snprintf(t, sizeof t, "Ranked");
    ovl_text(x0 + 52 * s, 32 * s, 48 * s, S_WHITE, t);
    ovl_rect(0, h - 72 * s, w, 72 * s, S_BLACK);
    if (n.phase == RS_FIGHTER) { set_pick_plain(&c, x0, s); return; }
    if (!step && n.phase != RS_PLAY) {
        set_text(mid, 500 * s, 44 * s, 1700 * s, 1, 0, S_TEXT, "Waiting for the lobby...");
        return;
    }
    /* the score between the names */
    float sy = 178 * s;
    ovl_rect(mid - 130 * s, sy, 260 * s, 84 * s, S_INK);
    snprintf(t, sizeof t, "%d - %d", n.wins, n.losses);
    set_text(mid, sy + 14 * s, 56 * s, 240 * s, 1, 1, S_WHITE, t);
    const char *you = net_player_name();
    set_text(mid - 160 * s, sy + 6 * s, 44 * s, 660 * s, 2, 0, S_YOU, you && *you ? you : "You");
    set_text(mid + 160 * s, sy + 6 * s, 44 * s, 660 * s, 0, 0, S_THEY, n.name[0] ? n.name : "(no name)");
    set_text(mid - 160 * s, sy + 54 * s, 24 * s, 660 * s, 2, 0, S_SOFT, "you");
    set_text(mid + 160 * s, sy + 54 * s, 24 * s, 660 * s, 0, 0, S_SOFT, "the other player");
    /* whose turn, and the seconds left */
    static const char *const DO[] = {"", "strike", "ban", "pick"};
    int marked = rs_count(n.mine);
    if (n.phase == RS_PLAY) snprintf(t, sizeof t, "The stage: %s", RANKED_STAGES[n.stage].name);
    else if (n.my_turn && n.confirmed) snprintf(t, sizeof t, "Confirmed");
    else if (n.my_turn) snprintf(t, sizeof t, "Your turn: %s %d stage%s  (%d of %d)", DO[n.phase], n.to_mark, n.to_mark == 1 ? "" : "s", marked, n.to_mark);
    else snprintf(t, sizeof t, "Their turn: they %s %d stage%s", DO[n.phase], n.to_mark, n.to_mark == 1 ? "" : "s");
    set_text(mid, 290 * s, 40 * s, 1440 * s, 1, 0, n.phase == RS_PLAY ? S_TEXT : n.my_turn ? S_YOU : S_THEY, t);
    if (step && n.waiting) {   /* (no time runs yet) */
        ovl_rect(x0 + 1461 * s, 280 * s, 372 * s, 56 * s, S_BLACK);
        set_text(x0 + 1647 * s, 296 * s, 24 * s, 352 * s, 1, 1, S_WHITE, "waiting for the other player");
    } else if (step) {
        int secs = (n.left_ms + 999) / 1000;
        ovl_rect(x0 + 1706 * s, 274 * s, 127 * s, 70 * s, S_BLACK);
        snprintf(t, sizeof t, "%d", secs);
        set_text(x0 + 1769 * s, 283 * s, 52 * s, 120 * s, 1, 1, secs <= 3 ? OVL_RGBA(255, 64, 64, 255) : secs <= 10 ? S_YELLOW : S_WHITE, t);
    }
    /* the stages */
    const float tw = TILE_W * s, th = TILE_H * s, name = TILE_NAME * s;
    unsigned allowed = rs_allowed(n.yours, n.theirs, n.closed);
    int mine = c.can_act, you_pick = n.phase == RS_PICK ? n.my_turn : !n.my_turn;   /* (the picker's last win is what is closed) */
    for (int i = 0; i < RS_STAGES; i++) {
        float x = tile_x(x0, i, s), y = tile_y(i, s);
        int by_you = n.yours >> i & 1, by_them = n.theirs >> i & 1, open = allowed >> i & 1, chosen = n.phase == RS_PLAY && n.stage == i;
        int my_mark = open && step && n.my_turn && (n.mine >> i & 1), their_mark = open && step && !n.my_turn && (n.marks >> i & 1);
        int out = !chosen && (by_you || by_them || !open), picture = pictures >> i & 1;
        const char *note = "";
        unsigned plate = S_INK, ink = S_WHITE, edge = S_BLACK;   /* (the note's; the tile's edge) */
        if (chosen) { plate = edge = S_YELLOW; ink = S_TEXT; note = "this one is played"; }
        else if (my_mark || their_mark) {
            plate = edge = my_mark ? S_YOU : S_THEY;
            snprintf(t, sizeof t, "%s %s", my_mark ? "your" : "their", DO[n.phase]);
            note = t;
        } else if (by_you || by_them) {
            plate = by_you ? S_YOU : S_THEY;
            snprintf(t, sizeof t, "%s %s", by_you ? "you" : "they", n.game == 1 ? "struck" : "banned");
            note = t;
        } else if (!open) note = n.game == 1 ? "From game 2" : !step ? "" : you_pick ? "You won here" : "They won here";
        if (picture) {   /* (its middle, as wide as the tile is) */
            const float sw = SET_PICTURE_H * tw / th;
            ovl_image(all, SET_PICTURE_W * SET_PICTURES_ACROSS, SET_PICTURE_H * ((RS_STAGES + SET_PICTURES_ACROSS - 1) / SET_PICTURES_ACROSS), SET_PICTURES_VERSION,
                      (float)(i % SET_PICTURES_ACROSS * SET_PICTURE_W) + (SET_PICTURE_W - sw) / 2, (float)(i / SET_PICTURES_ACROSS * SET_PICTURE_H), sw,
                      SET_PICTURE_H, x, y, tw, th);
            if (out) ovl_rect(x, y, tw, th, OVL_RGBA(0, 0, 0, 165));
            else if (!step && !chosen) ovl_rect(x, y, tw, th, OVL_RGBA(0, 0, 0, 130));
        } else ovl_rect(x, y, tw, th, out ? S_CLOSED : S_FIELD);
        if (!chosen && (by_you || by_them)) set_cross(x + 70 * s, y + 6 * s, tw - 140 * s, 56 * s, 12 * s, by_you ? S_YOU : S_THEY);
        ovl_rect(x, y + th - name, tw, name, OVL_RGBA(12, 14, 20, picture ? 205 : 255));
        set_text(x + tw / 2, y + th - name + 6 * s, 26 * s, tw - 24 * s, 1, 0, out ? OVL_RGBA(168, 172, 184, 255) : S_WHITE, RANKED_STAGES[i].name);
        if (note[0]) {   /* (on a plate of its own, under the cross) */
            float nw = set_text_w(note, 24 * s) + 28 * s;
            ovl_rect(x + (tw - nw) / 2, y + 68 * s, nw, 32 * s, plate);
            set_text(x + tw / 2, y + 72 * s, 24 * s, nw, 1, 0, ink, note);
        }
        set_border(x, y, tw, th, (edge == S_BLACK ? 3 : 8) * s, edge);
        if (mine && c.cursor == i) set_frame(x, y, tw, th, s);
    }
    if (mine) {
        int ready = marked == n.to_mark;
        float bw = 360 * s, bh = 66 * s, bx = mid - bw / 2, by = 812 * s;
        if (c.cursor == RS_CONFIRM) set_frame(bx, by, bw, bh, s);
        ovl_rect(bx, by, bw, bh, S_BLACK);
        ovl_rect(bx + 3 * s, by + 3 * s, bw - 6 * s, bh - 6 * s, ready ? S_YELLOW : S_CLOSED);
        set_text(mid, by + 16 * s, 34 * s, bw, 1, 0, ready ? S_TEXT : S_FAINT, "Confirm");
    }
    set_steps(&n, mid, 920 * s, s);
    float hx = x0 + 52 * s, hy = h - 53 * s;
    if (mine) {
        hx = set_hint(hx, hy, s, "Stick / arrows", "move");
        hx = set_hint(hx, hy, s, "A / Enter", "mark or unmark");
        hx = set_hint(hx, hy, s, "B / Backspace", "take back");
        hx = set_hint(hx, hy, s, "+ / Tab", "confirm");
    }
    set_hint(hx, hy, s, "Esc", "settings");
}
