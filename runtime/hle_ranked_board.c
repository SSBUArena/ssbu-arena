/* Ranked's leaderboard over the Quickplay fighter select (Ranked is played from there): - opens it, L and R, the stick or the +Control Pad
 * turn it, on and on while held; - or B closes it. Each server region has a list of its own: this lobby's comes first, Y opens the list of
 * them. While it is up the game gets no buttons, so the select is as it was when it goes. gpu_set_ranking.h draws it, net_board.c has the
 * rows. Only with ranked_sets_on(), and only once the lobby has answered that it has a leaderboard: without one there is no tag and - is
 * the game's.
 *
 * Whether that select is up is told by the tutorial's hook (hle_set_guide.c). A set that runs closes it. */
#include "os_port.h"
#include "gpu_set.h"
#include "net_board.h"
#include "net_set.h"
#include "ranked_board.h"
#include "ranked_set.h"

enum { UP_MS = 250, DEAF_MS = 150, HOLD_MS = 400, AGAIN_MS = 90 };   /* (held: the next page after HOLD_MS, then one each AGAIN_MS) */
enum { A = 1 << 0, B = 1 << 1, Y = 1 << 3, L = 1 << 6, R = 1 << 7, MINUS = 1 << 11, LEFT = 1 << 12, UP = 1 << 13, RIGHT = 1 << 14, DOWN = 1 << 15 };
enum { VIEW_COMES = 3, VIEW_GOES = 5 };                              /* (hle_set_guide.c's states of the view) */
enum { STICK = 16384 };
int set_fighter_number_of(u64 chara);   /* hle_set_select.c */

static const char *const NAMES[NET_BOARD_REGIONS] = {"Europe", "North America East", "South America"};   /* (net_region.h's rows) */
static SRWLOCK lock = SRWLOCK_INIT;
static struct {
    ULONGLONG up_at, since, turn_at;    /* the select's last frame; the page opened; a held button turns again */
    int way, here;                      /* where it is turned to: 1 on, -1 back; the page wanted is shown */
    int open, can, mute;                /* can: - opens it; mute: the buttons held as it went are not the game's until they are let go */
    unsigned held;
    u32 page, pages, asked;             /* asked: the page the lobby was asked for, from 1 */
    int region;                         /* whose list, from 1; 0: the lobby's own, not known yet */
} at;
static struct { int up, at, mute; unsigned held; } list;   /* (lock) the list of the regions, over the page: the line under the cursor, from 0 */

static int still(int x, int y) { return x > -STICK && x < STICK && y > -STICK && y < STICK; }

/* (locked) at each poll while the page is open or the list's last buttons are held. The region picked, from 1, or 0 */
static int list_pad(unsigned long long *buttons, int *lx, int *ly, int drawn) {
    int picked = 0;
    unsigned b = (unsigned)*buttons & (A | B | Y | UP | DOWN);
    if (*ly > STICK) b |= UP;
    if (*ly < -STICK) b |= DOWN;
    unsigned pressed = b & ~list.held;
    list.held = b;
    if (list.up && (drawn < 0 || pressed & (B | Y))) list.up = 0;
    else if (list.up && drawn > 0) {    /* (what can't be seen yet can't be picked) */
        if (pressed & A) { list.up = 0; picked = list.at + 1; }
        else if (pressed & (UP | DOWN)) list.at = (list.at + (pressed & DOWN ? 1 : NET_BOARD_REGIONS - 1)) % NET_BOARD_REGIONS;
    }
    if (list.mute) {
        if (!list.up && !*buttons && still(*lx, *ly)) list.mute = 0;
        *buttons = 0; *lx = *ly = 0;
    }
    return picked;
}

static SetRankingRow row(const NetBoardRow *r) {
    SetRankingRow o;
    memset(&o, 0, sizeof o);
    o.place = r->place; o.rating = r->rating; o.won = r->won; o.lost = r->lost; o.mine = r->mine;
    o.number = r->fighter ? set_fighter_number_of(r->fighter & 0xff0000ffffffffffull) : -1;   /* (without its place in the list) */
    snprintf(o.name, sizeof o.name, "%s", r->name);
    return o;
}
/* (locked) what the page says now; page: the one wanted */
static void page_of(SetRanking *n, const NetBoard *b) {
    static SetRanking last;             /* (the one before stays until the next one is here) */
    static u32 last_first;
    static int last_region;
    int listed = b->state == NET_BOARD_LISTED && b->first == at.page * SET_RANKING_ROWS && (!at.region || at.region == b->region);
    memset(n, 0, sizeof *n);
    if (listed) at.region = b->region;
    at.here = listed;
    if (listed) {
        at.pages = (b->players + SET_RANKING_ROWS - 1) / SET_RANKING_ROWS;
        if (at.page && at.page >= at.pages) at.page = at.pages ? at.pages - 1 : 0;   /* (it got shorter: asked for in the next frame) */
        n->page = (int)at.page + 1; n->pages = (int)at.pages;
        n->count = b->count < SET_RANKING_ROWS ? b->count : SET_RANKING_ROWS;
        int seen = 0;
        for (int i = 0; i < n->count; i++) { n->rows[i] = row(&b->rows[i]); seen |= n->rows[i].mine; }
        if (b->own.place && !seen) { n->own = row(&b->own); n->own.mine = 1; }
        if (!b->players) snprintf(n->say, sizeof n->say, "No Ranked sets played in this region yet");
        last = *n; last_first = b->first; last_region = at.region;
    } else if (b->state != NET_BOARD_NO_ANSWER && last.count && last_region == at.region && last_first != at.page * SET_RANKING_ROWS) *n = last;
    else snprintf(n->say, sizeof n->say, b->state == NET_BOARD_NO_ANSWER ? "The server didn't answer" : "Loading...");
    n->picks = NET_BOARD_REGIONS;
    for (int i = 0; i < NET_BOARD_REGIONS; i++) snprintf(n->pick[i], sizeof n->pick[i], "%s", NAMES[i]);
    if (at.region) { n->regions = 1; snprintf(n->region, sizeof n->region, "%s", NAMES[at.region - 1]); }
}

void ranked_board_frame(int state) {
    NetBoard b;
    NetSet s;
    SetRanking n;
    ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&lock);
    int came = !at.up_at || now - at.up_at >= UP_MS;
    if (came) { at.open = list.up = 0; at.page = at.asked = 0; at.region = 0; }   /* (just come up: the lobby's own list) */
    at.up_at = now;
    if (at.asked != at.page + 1) { net_board_page(at.region, at.page * SET_RANKING_ROWS); at.asked = at.page + 1; }
    ReleaseSRWLockExclusive(&lock);
    int there = net_board_get(&b) && b.answers;
    int set = net_set_get(&s) && s.id && s.phase != RS_NONE && s.phase != RS_OVER && s.phase != RS_SEARCH && s.heard_ms < 15000;
    int guide = set_guide_tag(), black = set_room_black();
    AcquireSRWLockExclusive(&lock);
    at.can = there && !set && !black && (state < 0 || (state > VIEW_COMES && state != VIEW_GOES));
    if (!at.can && at.open) { at.open = list.up = 0; at.mute = 1; }
    page_of(&n, &b);
    n.guide = guide;
    int open = at.open, can = at.can, pick = open && list.up ? list.at : -1;
    ReleaseSRWLockExclusive(&lock);
    if (can) set_ranking_show(&n, open, pick);
}

/* right and down go on, left and up go back */
static int way_of(u64 b, int x, int y) {
    int on = !!(b & (R | RIGHT | DOWN)), back = !!(b & (L | LEFT | UP));
    if (!on && !back && !still(x, y)) {
        if (abs(x) >= abs(y)) on = x > 0; else on = y < 0;   /* (the stick: y is positive upwards) */
        back = !on;
    }
    return on - back;
}

int ranked_board_pad(unsigned id, unsigned long long *buttons, int *lx, int *ly) {
    if (id) return 0;
    int there = set_ranking_there(), drawn = set_ranking_list(), guide = set_guide_up() == 2;
    ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&lock);
    int ours = at.mute || list.mute, picked = list_pad(buttons, lx, ly, drawn);
    unsigned b = (unsigned)*buttons & (B | Y | MINUS), pressed = b & ~at.held;
    int up = at.up_at && now - at.up_at < UP_MS;
    at.held = b;
    int way = way_of(*buttons, *lx, *ly), turned = way && way != at.way;
    if (turned) at.turn_at = now + HOLD_MS;
    else if (way && at.here && now >= at.turn_at) { turned = 1; at.turn_at = now + AGAIN_MS; }   /* (held: each page is seen) */
    at.way = way;
    if (at.open && !up) { at.open = list.up = 0; at.mute = 1; }
    if (up && at.can && !at.open && !guide && pressed & MINUS && there) {
        at.open = at.mute = ours = 1; at.since = now;
        os_log("[board] the leaderboard is opened\n");
    } else if (at.open && now - at.since >= DEAF_MS) {
        if (pressed & (B | MINUS)) { at.open = 0; os_log("[board] the leaderboard is closed\n"); }
        else if (pressed & Y && at.region) {
            if (drawn < 0) picked = at.region % NET_BOARD_REGIONS + 1;   /* (no list: the next one) */
            else { list.up = list.mute = 1; list.at = at.region - 1; list.held = ~0u; }   /* (what is held now is no press) */
        } else if (turned && way < 0 && at.page) at.page--;
        else if (turned && way > 0 && at.page + 1 < at.pages) at.page++;
    }
    if (picked && at.open && picked != at.region) {
        at.region = picked; at.page = at.pages = at.asked = 0; at.here = 0;
        os_log("[board] the list of %s\n", NAMES[picked - 1]);
    }
    if (at.mute) {
        if (!at.open && !*buttons && still(*lx, *ly)) at.mute = 0;
        *buttons = 0; *lx = *ly = 0;
    }
    ReleaseSRWLockExclusive(&lock);
    return ours;
}
