/* Ranked's tutorial: the rules of a set as seven pages to turn, over the Quickplay fighter select (Ranked is played from there), before a
 * search. It opens by itself the first time that select is up on this install, and with ZL at any time after (there ZL is what L is, the
 * costume before: L keeps that). Left and right, L and R or the stick turn a page, A goes on, B closes it. While it is up the game gets no
 * buttons. gpu_set_guide.h draws it. Only with ranked_sets_on(), and once the lobby is there and plays sets (net_sets_on).
 *
 * That it was seen is a line of this build's own config\graphics.ini, ranked_guide = seen (gfx_options.c; take it out and the tutorial
 * comes once more). Nothing is written to the game's save.
 *
 * SSBU_SET_GUIDE=2: with ZL alone, for runs that press by themselves: they would press into it.
 *
 * In the game (13.0.5; the addresses here are 13.0.4's):
 *   main+0x1831c70 (scene) = a fighter select's update. scene: + 0x128, + 0x129 its other kinds; [[+ 0xe8] + 0x80] its view
 *   the view: + 0x134 how deep its states are, + 0x138 the state it is in (3 comes in, 5 goes out), + 0x174 how it ends
 *   MODE = which fighter select: 0x070101xx is Quickplay's (a Battle Arena's, Share's and an offline one's differ) */
#include "os_port.h"
#include "gfx_options.h"
#include "gpu_set.h"
#include "net_set.h"
#include "ranked_board.h"
#include "ranked_set.h"
#include "set_menu_sound.h"
#include "hle_set_bottom.h"

#define MODE GA(0x71053040f0ull)
enum { MODE_QUICKPLAY = 0x07010100 };             /* (+ 1: with one player) */
enum { UP_MS = 250, DEAF_MS = 300, PADS = 8 };    /* (deaf: a press meant for the select just before it came is not the tutorial's) */
enum { A = 1 << 0, B = 1 << 1, L = 1 << 6, R = 1 << 7, ZL = 1 << 8, LEFT = 1 << 12, RIGHT = 1 << 14 };
enum { VIEW_COMES = 3, VIEW_GOES = 5 };
int cxxrt_readable(uint64_t p, size_t n);        /* nncxxrt.c */

static SRWLOCK lock = SRWLOCK_INIT;
static struct {
    ULONGLONG up_at, since;             /* the select's last frame; it opened */
    int open, page, can, seen, asked;   /* seen: it need not open by itself (asked: that was looked up) */
    int mute[PADS];                     /* what is held as it goes is not the game's until it is let go */
    unsigned held[PADS];
} at;

static int by_hand(void) { const char *e = getenv("SSBU_SET_GUIDE"); return e && !strcmp(e, "2"); }
int set_guide_tag(void) {               /* (not where ZL does nothing: the select comes in or goes out, a set goes on, the black after it) */
    AcquireSRWLockShared(&lock);
    int can = at.can && GetTickCount64() - at.up_at < UP_MS;
    ReleaseSRWLockShared(&lock);
    return can && os_sets_hooked() > 0 && set_guide_there() && !set_room_black();
}

static DWORD WINAPI seen_run(LPVOID unused) { (void)unused; gfx_ini_set("ranked_guide", "seen"); return 0; }
static void mark_seen(void) {           /* (not on the game's thread: a slow disk would hold it) */
    HANDLE t = CreateThread(NULL, 0, seen_run, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
static void opened(ULONGLONG now, const char *how) {   /* (locked) */
    at.open = 1; at.page = 0; at.since = now;
    for (int i = 0; i < PADS; i++) { at.mute[i] = 1; at.held[i] = ~0u; }
    set_menu_sound(MENU_SOUND_PICK);
    os_log("[guide] opened %s\n", how);
}

/* (the game's thread) every frame of Ranked's fighter select. state: its view's, -1 not known */
static void guide_frame(int state) {
    static int was = -2, told;
    if (state != was && told < 60) { told++; os_log("[guide] the select's state %d -> %d\n", was, state); }
    was = state;
    NetSet s;
    ULONGLONG now = GetTickCount64();
    int set = net_set_get(&s) && s.id && s.phase != RS_NONE && s.phase != RS_OVER && s.phase != RS_SEARCH && s.heard_ms < 15000;
    if (!at.asked) { at.asked = 1; at.seen = by_hand() || gfx_ranked_guide_seen(); }   /* (this thread's alone) */
    int there = set_guide_there();
    AcquireSRWLockExclusive(&lock);
    if (now - at.up_at >= UP_MS) at.open = 0;   /* (just come up) */
    at.up_at = now;
    at.can = !set && (state < 0 || (state > VIEW_COMES && state != VIEW_GOES));
    if (!at.can) at.open = 0;
    else if (!at.open && !at.seen && there && set_ranking_up() != 2) opened(now, "for the first time");
    int open = at.open, page = at.page, mark = open && !at.seen;
    if (mark) at.seen = 1;
    ReleaseSRWLockExclusive(&lock);
    if (mark) mark_seen();
    set_guide_show(page, open);
}

/* (os_port.c os_pads) 1: this pad is the tutorial's, and the game gets nothing of it */
int set_guide_pad(unsigned id, unsigned long long *buttons, int *lx, int *ly) {
    int pad = (int)(id & (PADS - 1)), there = set_guide_there(), board = set_ranking_up() == 2;
    ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&lock);
    int up = at.up_at && now - at.up_at < UP_MS;
    unsigned b = (unsigned)*buttons & (A | B | L | R | ZL | LEFT | RIGHT);
    if (*lx < -16384) b |= LEFT;
    if (*lx > 16384) b |= RIGHT;
    unsigned pressed = b & ~at.held[pad];
    at.held[pad] = b;
    if (!up) at.open = 0;
    if (at.open && now - at.since >= DEAF_MS) {
        int way = !!(pressed & (R | RIGHT | A)) - !!(pressed & (L | LEFT));
        if (pressed & B) {
            at.open = 0;
            set_menu_sound(MENU_SOUND_BACK);
            os_log("[guide] closed on page %d\n", at.page + 1);
        } else if (way && at.page + way >= 0 && at.page + way < SET_GUIDE_PAGES) {
            at.page += way;
            set_menu_sound(MENU_SOUND_MOVE);
            os_log("[guide] page %d\n", at.page + 1);
        }
    } else if (!at.open && up && at.can && there && !board) {
        if (pressed & ZL) opened(now, "with ZL");
        *buttons &= ~(unsigned long long)ZL;
    }
    int ours = at.mute[pad];
    if (ours) {
        if (!at.open && !*buttons && *lx > -16384 && *lx < 16384 && *ly > -16384 && *ly < 16384) at.mute[pad] = 0;
        *buttons = 0; *lx = *ly = 0;
    }
    ReleaseSRWLockExclusive(&lock);
    return ours;
}

/* The select's view, 0: not there yet, or not what is expected. Whether its memory can be read is asked when it is another one */
static u64 view_of(u64 scene) {
    static u64 of;
    u64 holder = ld8(scene + 0x128) | ld8(scene + 0x129) ? 0 : ld64(scene + 0xe8), view = 0;
    if (holder && cxxrt_readable(holder, 0x88)) view = ld64(holder + 0x80);
    if (!view || (view != of && !cxxrt_readable(view, 0x200))) return 0;
    if (ld32(view + 0x134) >= 0x13 || ld32(view + 0x138) >= 12 || ld32(view + 0x174) > 5) return 0;
    return of = view;
}
HLE_WRAP(7101831c70) {
    u64 scene = c->x[0];
    f_7101831c70_orig(c);
    int ranked = net_sets_on() && (ld32(MODE) & ~0xffu) == MODE_QUICKPLAY;
    os_pads_select(ranked);
    if (!ranked) return;
    Cpu after = *c;
    u64 view = view_of(scene);
    int state = view ? (int)ld32(view + 0x138) : -1;
    guide_frame(state);
    ranked_board_frame(state);   /* (the leaderboard is over the same select) */
    set_bottom_frame(view);
    *c = after;
}
