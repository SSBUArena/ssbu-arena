/* A Ranked set's strikes, ban and pick in the game's own stage select, opened between Quickplay's waiting stage and the
 * match's set-up. net_set_steps.c says what there is to do and talks to the lobby, hle_set_layout.c has the places, and puts
 * the texts on them, gpu_set_pictures.c draws the players, the button and the marks over them (SetBoard); here are the scene, the cursor, and what is said.
 * Nothing here runs without ranked_sets_on(): the wraps go in as the game starts (os_port.c), or not at all.
 *
 * In the game (13.0.5, read off the binary; the addresses in the code are 13.0.4's through GA(), as everywhere in this runtime):
 *   main+0x23108b0 (S) = a step of the online melee's sequence, just before the match's set-up: S + 0x17c its counter,
 *                  S + 0x188 its scene's node. The scene is asked for here, and the counter held until it is over
 *   main+0x3271490 (x0 = a vector of stage ids) = the stages a stage select shows; the call that returns to main+0x184d720
 *                  is the scene's
 *   main+0x184f6f0 = the scene's update
 *   main+0x3375650 (state, name, format, value) = a global of a Lua script set. The scene's script is run by its globals;
 *                  exit_code_ (1: a stage was taken) ends it
 *   main+0x1b33650 (ui) = get_hand_position_x, the script's: asked once a frame, just before anything looks at a press
 *   ui: + 0x10 its views (the first is the screen), + 0x60 the hand (+ 0x165: the player moves it), + 0x168 the tiles
 *                  (24 bytes each: the stage's id, the rectangle the hand points in)
 *   main+0x1b32fe0 (ui) -> the tile under the hand, or -1
 *   main+0x1b344f0 (ui, 0, tile) = the big picture shows that tile's stage, and the scene's choice is it (-1: none)
 *   ui: + 0xf0 that picture (+ 8 its stage's id)
 *   main+0x1b33350 (ui, tile) = the hand goes to that tile
 *   a view's input: + 0x198 + 4 * button, bit 1: just pressed (4 A, 5 B, 6 +, 7 X, 8 Y)
 *   a view: [+ 0] + 0x600 its input, + 8 its layout's handle (+ 8 of a handle its object, + 8 of that the layout, + 0x18 of
 *                  that the root pane)
 *   main+0x3776640 / 0x3776910 (x8 = a handle, a layout's handle, name) = a part of a layout, a pane of it
 *   main+0x37a2270 (text pane, UTF-16, -1, 0) = its text
 *   main+0x33145d0 ([SONG_AT], 0xd9ffff << 40 | hash40 of a ui_bgm id, 1) = that song plays, from its start; [[SONG_AT] + 8] = the player:
 *                  + 0 what it plays. main+0x3313c50 (the player) = the menus' song, main+0x3313da0 (the player, frames) = out within so many
 *   main+0x17acc20 () = the melee mode that the MODE there is now gives the match (14 Quickplay, 20 a Battle Arena) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os_port.h"
#include "gpu_set.h"
#include "set_first.h"
#include "hle_set_layout.h"
#include "hle_set_select.h"
#include "net_set.h"
#include "set_vote.h"
#include "ranked_set.h"
#include "set_way_out.h"
#include "set_steps.h"
#include "set_song.h"
#include "set_sounds.h"
#include "set_menu_sound.h"
#include "set_time_out.h"

#define LUA_GLOBAL    GA(0x71033750a0ull)
#define TILE_AT_HAND  GA(0x7101b32fe0ull)
#define PICTURE_TILE  GA(0x7101b344f0ull)
#define HAND_TILE     GA(0x7101b33350ull)
#define LAYOUT_PARTS  GA(0x7103776090ull)
#define LAYOUT_PANE   GA(0x7103776360ull)
#define TEXT_SET      GA(0x71037a1cc0ull)
#define ANIM_FRAME    GA(0x7103778080ull)
#define GUEST_FREE    GA(0x710392e590ull)
/* A menu sound, as the game's own scripts play one (UiSoundManager:play_se_label, main+0x336eac0): [SOUND_AT] + 8 = the menus'
 * sounds, + 0x191 of it: off; SOUND_ASK (it, the name's hash40, 4) = may it be played; SOUND_PLAY (a handle, the hash40). The
 * handle holds a count at [+ 0x10] + 0x38, given back at once, while SOUND_POOL is 1 and its number (+ 4) is the handle's + 0x18 */
#define SOUND_AT      GA(0x710532e8d0ull)
#define SOUND_ASK     GA(0x7103313970ull)
#define SOUND_PLAY    GA(0x7102407280ull)
#define SOUND_POOL    GA(0x7106dd43a8ull)
#define SONG_AT       GA(0x710532e8d0ull)
#define SONG_PLAY     GA(0x7103314020ull)
#define SONG_END      GA(0x71033137f0ull)
#define MODE          GA(0x71053040f0ull)
#define MODE_MELEE    GA(0x71017acc60ull)
#define QUICKPLAY     14
#define CHOICE        GA(0x71053098d8ull)
/* The fighter select's 8 panels: - 0x28 the station (a byte) of who has it, + 8 its kind (0 a player, 3 nobody), + 0x10 the
 * fighter, + 0x18 the one that plays, + 0x20 the costume. Once two players are found they are in the match's order: the first
 * one is player 1's on both PCs */
#define PANEL(i)      (GA(0x7105307798ull) + 0x1c8ull * (u64)(i))
#define MATCH         GA(0x71052c41b0ull)   /* a byte: the melee mode of what was set up last (13: a search's waiting stage) */
#define WAITING_STAGE 13
#define PLAYER_1      (MATCH + 0x580)   /* its first player, in the waiting stage this one: the fighter, + 0x19 the costume */
#define SESSION       GA(0x71052c3c58ull)   /* [[+ 8] + 0x88] the net: + 0x9ff8 this player's id, + 0xa018 the stations' ids, 0x78 each */

#define TWO_GAMES     GA(0x710532e7f0ull)   /* [[[] + 8] + 8]: the screen over the match's sequence once there are two games, */
#define TWO_GAMES_END GA(0x71032eb8d0ull)   /* (that screen): it goes */

enum { KEY_A = 4, KEY_B, KEY_PLUS, KEY_X, KEY_Y };
enum { LOOK_OPEN, LOOK_CLOSED, LOOK_MARKED };

static int up;                /* our stage select is asked for or running */
static u64 up_s;              /* whose step asked for it */
static ULONGLONG up_ms;       /* when that step last ran, */
static u64 up_frame;          /* and at which picture */
static u64 lua;               /* the script's state, */
static u64 lua_int;           /* and how it writes the format of a whole number (USE_STAGE_NUM is one) */
static u32 ticks, ui_tick;    /* the sequence's frames, and the last one in which the script's select ran */
static int ui_known;          /* ui_layout has looked at this scene's */
static u64 ui_seen;           /* the scene's ui; 0: the script has not come to its select yet */
static u32 done_tick;         /* the script was told to end */
static int shown_stage;       /* the decided stage is in the big picture */
static int hand_step, marks_shown;   /* the step the hand was put on a tile for; the other player's marks the picture followed */
static int look[RS_STAGES];   /* what the tiles show (LOOK_*) */
static u16 texts[3][128];     /* what the panes show */
static u32 text_tick;
static u32 fighter_tick;       /* the lobby went on to the fighter step (ticks) */
static int point_to;          /* games 2 and 3: who won the game before (SetBoard.point), for as long as the page is up */
static int point_early;       /* the page is being made, and not seen yet: it begins with the point */
static int late;              /* the step before this one ran out: its phase, for so many frames (late_for) */
static int late_for, tile_hand; /* tile_hand: the stage under the hand, -1 */
static SetSteps now;
static TimeOut out_step;      /* (set_time_out.h) */
static int out;               /* 1: the time is out and the lobby is about to choose: nothing is taken */
static volatile LONG slices_dir, slices_tap;   /* (set_slices_pad) left or right held now, -1 or 1; pressed since the last frame */
static volatile LONG64 slices_at;              /* the third look's page was up last (ms) */
static u32 dark_from, dark_ready;   /* (the third look) since when the picture is black (ticks), and since when the script's select runs; 0: not yet */
static int dark_not;          /* this scene comes from the held picture: never black */
static volatile LONG song;       /* (set_song.h) SONG_OFF, SONG_ON, SONG_OVER; the game's thread alone sets it */
static int page_seen;           /* the page was shown */
static ULONGLONG first_from, first_at;   /* (set_first.h) since when game 1's page could be there, and since when it is drawn, 0: not yet; */
static FirstSure first_same;
static unsigned first_seen;     /* the set whose other fighter was shown; */
static int first_late, first_came;   /* the page came without them; and they came now: heard */
static ULONGLONG held_at;       /* since when the page is made under the held picture, its board not drawn yet. On the clock: the game runs at some 300 frames a second while a picture is held */

int set_select_up(void) { return up; }

static void over(void) {
    set_steps_end();
    set_board_end(1);
    set_board_dark(0);
    set_layout_on(0);
    up = 0;
    ui_seen = lua = 0;
    song = SONG_OFF;
}
/* The step that asked for our select runs every frame. When the game went on without it for this long, its match was torn down.
 * By time and by pictures: while the whole game stands still (a slow disk, a PC that slept) no pictures come either */
static int stale(void) { return GetTickCount64() - up_ms > 3000 && present_frames() - up_frame > 180; }
/* The set ended on this page: the room's owner goes last. When the owner went first, the other game stood on a black picture for
 * 9 s before it was out of the room; an owner left alone goes at once. So the owner waits until the other is out, LEAVE_HOLD_MS at
 * most. The session's net: + 0x9ff0 the owner's id, + 0x9ff8 this player's (main+0x1566640 compares their stations so), + 0xa000 a
 * bit for each station that is there */
#define LEAVE_HOLD_MS 2500
static u64 leave_s; static ULONGLONG leave_ms, leave_frame;   /* (the game's thread) the sequence held; 0: none */
static u64 ready_s; static ULONGLONG ready_ms, ready_frame;   /* (the game's thread) the match's set-up held (set_way_out.h); 0: none */
int set_leave_wait(void) {   /* 1: this game owns the room and the other is still in it */
    u64 top = ld64(SESSION), session = top ? ld64(top + 8) : 0, net = session ? ld64(session + 0x88) : 0;
    if (!net) return 0;
    u64 owner = ld64(net + 0x9ff0), me = ld64(net + 0x9ff8);
    return me && owner == me && __builtin_popcountll(ld64(net + 0xa000)) >= 2;
}
/* Instead of the match's set-up: out of the gathering and of the sequence, as when the session is lost. No scene of ours may
 * be up any more: the sequence ends without looking for one */
static void set_leave_room(Cpu *c, u64 S) {
    u32 top = ld32(S + 0x174), doing = top < 0x13 ? ld32(S + 0x128 + 4 * (u64)top) : ~0u;
    u64 net = ld64(SESSION) ? ld64(ld64(SESSION) + 8) : 0;
    net = net ? ld64(net + 0x88) : 0;
    os_log("[set] out of the room: doing %u at %u, online %u, session %u, %u\n", doing, top, ld8(S + 0x198), net ? ld32(net + 0x70) : ~0u, net ? ld32(net + 0x74) : ~0u);
    if (doing != 4) { os_log("[set] out of the room: NOT at the match's set-up: left alone\n"); return; }
    if (ld8(S + 0x198)) {
        u64 a = ld64(TWO_GAMES), screen = a ? ld64(a + 8) : 0;
        screen = screen ? ld64(screen + 8) : 0;
        if (screen) {
            Cpu saved = *c;
            c->x[0] = screen;
            rt_call(c, TWO_GAMES_END);
            *c = saved;
        }
    }
    st8(S + 0x199, 1);
    st64(S + 8, 0); st64(S + 0x10, 0);
    for (u64 o = 0x128; o < 0x174; o += 4) st32(S + o, 0);
    st32(S + 0x174, 0);
    st32(S + 0x178, 0xffffffffu); st32(S + 0x17c, 0); st32(S + 0x180, 0xffffffffu);
    st8(S + 0x184, 0);
    st32(S + 0x128, 8);
}
static void leave_now(Cpu *c, u64 S) {
    if (leave_s) os_log("[set] stage select: the other player %s after %llu ms\n", set_leave_wait() ? "is still in the room" : "is out of the room", (unsigned long long)(GetTickCount64() - leave_ms));
    leave_s = 0;
    set_leave_room(c, S);
}
static void set_leave_last(Cpu *c, u64 S) {   /* set_leave_room, once the other player is out if this game owns the room */
    leave_s = 0;
    if (!set_leave_wait()) { leave_now(c, S); return; }
    leave_s = S; leave_ms = GetTickCount64(); leave_frame = present_frames();
    os_log("[set] stage select: this game owns the room: the other goes first\n");
}

/* ---- the match that was decided here (hle_set_select.h): competitive.c and debug_mode.c put its stage and rules on ---- */
static SRWLOCK match_lock = SRWLOCK_INIT;
static SetMatch match;                /* .on: the sequence went on to the match's set-up with it */
static int match_step;                /* the lobby's step it was decided in */
static struct { unsigned id; u64 chara[2]; int colour[2]; } who;   /* the fighters of the set's last game: this player's, the other's */

static void match_take(void) {
    NetSet s;
    SetMatch m = {.on = 1, .stage = now.stage, .game = now.game, .id = now.id, .stocks = RS_STOCKS, .seconds = rs_time(getenv("SSBU_SET_TEST_TIME"))};
    if (now.stage < 0 || now.stage >= RS_STAGES || !now.id) return;
    if (net_set_get(&s) && s.id == now.id && rs_game_stocks(s.stocks) && rs_game_seconds(s.seconds)) {   /* (the lobby's for this game alone: a draw played again) */
        m.stocks = s.stocks;
        if (m.seconds == RS_TIME) m.seconds = s.seconds;
    }
    AcquireSRWLockExclusive(&match_lock);
    match = m; match_step = now.step;
    ReleaseSRWLockExclusive(&match_lock);
    os_log("[set] stage select: game %d of set %u goes on %s, %d stock%s, %d:%02d\n", m.game, m.id, RANKED_STAGES[m.stage].name, m.stocks, m.stocks == 1 ? "" : "s", m.seconds / 60, m.seconds % 60);
}
static void match_drop(void) {
    AcquireSRWLockExclusive(&match_lock);
    match.on = 0;
    ReleaseSRWLockExclusive(&match_lock);
}
int set_match(SetMatch *m) {
    SetMatch is;
    NetSet s;
    if (os_sets_hooked() <= 0) return 0;
    AcquireSRWLockShared(&match_lock);
    is = match;
    ReleaseSRWLockShared(&match_lock);
    if (!is.on || !net_set_get(&s) || s.id != is.id || s.phase != RS_PLAY || s.game != is.game || s.stage != is.stage) return 0;   /* (the lobby has gone on: that match is over) */
    if (m) *m = is;
    return 1;
}
const char *set_match_stage(void) {
    SetMatch m;
    return set_match(&m) ? RANKED_STAGES[m.stage].key : NULL;
}
void set_keep_take(int first), set_keep_match(void);   /* hle_set_keep.c */
void set_match_applied(void) {
    AcquireSRWLockShared(&match_lock);
    unsigned id = match.on ? match.id : 0;
    int step = match_step;
    ReleaseSRWLockShared(&match_lock);
    if (id) { set_steps_taken(id, step); set_keep_match(); }
}
void set_match_fighter(int theirs, unsigned long long chara, int colour) {
    AcquireSRWLockExclusive(&match_lock);
    if (who.id != match.id) { memset(&who, 0, sizeof who); who.id = match.id; }
    who.chara[!!theirs] = chara; who.colour[!!theirs] = colour;
    ReleaseSRWLockExclusive(&match_lock);
}
static u64 fighter_before(int theirs, int *colour) {   /* 0: not known */
    NetSet s;
    if (!net_set_get(&s)) return 0;
    AcquireSRWLockShared(&match_lock);
    u64 chara = who.id && who.id == s.id ? who.chara[theirs] : 0;
    *colour = chara ? who.colour[theirs] : 0;
    ReleaseSRWLockShared(&match_lock);
    return chara;
}
u64 set_fighter_had(int *colour) { return fighter_before(0, colour); }
u64 set_fighter_theirs(int *colour) { return fighter_before(1, colour); }
int set_fighter_number_of(u64 chara) {   /* the lists' number of a ui_chara id, -1: not one of them */
    for (int i = 0; chara && i < 96; i++) if (!((set_fighter_id(i) ^ chara) & 0xffffffffffull) && set_fighter_id(i)) return i;
    return -1;
}

/* Our select is up. Its match can be torn down with it open, and then only this tells */
static int ours(void) {
    if (up && stale()) { os_log("[set] stage select: its match ended under it\n"); over(); }
    return up;
}

typedef struct { u32 hash, len; char s[64]; } SceneName;
static void scene_name(SceneName *n, const char *s) {
    memset(n, 0, sizeof *n);
    if (!s || !*s) return;
    n->hash = 0x811c9dc5u;
    for (; *s && n->len < 63; s++) {
        n->s[n->len++] = *s;
        n->hash = n->hash * 0x89u ^ (unsigned char)*s;
    }
}

static int stage_of(u64 id) {   /* RANKED_STAGES' number of a ui_stage id, or -1 */
    static u64 ids[RS_STAGES];
    if (!ids[0])
        for (int k = RS_STAGES - 1; k >= 0; k--) {
            char s[64];
            snprintf(s, sizeof s, "ui_stage_%s", RANKED_STAGES[k].key);
            ids[k] = fight_hash40(s);
        }
    for (int k = 0; k < RS_STAGES; k++)
        if ((id & 0xffffffffffull) == ids[k]) return k;
    return -1;
}
static int tile_count(u64 ui) { return (int)((ld64(ui + 0x170) - ld64(ui + 0x168)) / 24); }
static int tile_stage(u64 ui, int i) { return i < 0 || i >= tile_count(ui) ? -1 : stage_of(ld64(ld64(ui + 0x168) + 24ull * (u64)i)); }
static int stage_tile(u64 ui, int stage) {
    for (int i = 0; i < tile_count(ui); i++)
        if (tile_stage(ui, i) == stage) return i;
    return -1;
}
/* (as the game's own code gets there, main+0x1b325e0: the views' list, the first, its holder, what it holds) */
static u64 ui_view(u64 ui) { return ld64(ld64(ld64(ld64(ui + 0x10)))); }

static int readable(u64 a, u64 n) {
    uintptr_t p = (uintptr_t)G2H(a), end = p + n;
    if (a < 0x10000 || end < p) return 0;
    while (p < end) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)p, &m, sizeof m) || m.State != MEM_COMMIT || m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
        p = (uintptr_t)m.BaseAddress + m.RegionSize;
    }
    return 1;
}
static int in_main(u64 a) { return a >> 27 == 0x7100000000ull >> 27; }

/* The screen's layout, its handle; 0: not what is expected there (said once, and then nothing of ours is shown). Looked at
 * thoroughly once for each ui, as VirtualQuery is slow */
static u64 ui_layout(u64 ui) {
    static u64 of, layout;
    if (of == ui && ui_known) return layout;
    of = ui; ui_known = 1; layout = 0;
    u64 at = ui + 0x10, step[8] = {0};
    int n = 0;
    for (; n < 4 && readable(at, 8); n++) at = step[n] = ld64(at);
    if (n == 4 && readable(at, 0x18)) {
        step[4] = ld64(at + 0x10);                                             /* the handle's object */
        if (readable(step[4], 0x20)) step[5] = ld64(step[4] + 8);              /* the layout */
        if (step[5] && readable(step[5], 0x20)) step[6] = ld64(step[5] + 0x18);   /* its root pane */
        if (step[6] && readable(step[6], 0xc8)) step[7] = ld64(step[6]);
        if (in_main(step[7]) && in_main(ld64(step[7] + 0x60))) layout = at + 8;
    }
    os_log("[set] stage select: view %llx, handle's object %llx, layout %llx, root pane %llx \"%.24s\", its class %llx%s\n",
            (unsigned long long)step[3], (unsigned long long)step[4], (unsigned long long)step[5], (unsigned long long)step[6],
            layout ? P(const char, step[6] + 0xb0) : "", (unsigned long long)step[7], layout ? "" : ": NOT a layout, no texts and looks");
    return layout;
}

/* ---- texts and tiles (registers are the caller's to keep; sp is kept here) ---------------------- */

/* find (LAYOUT_PARTS or LAYOUT_PANE) in the layout whose handle is at `layout`: a handle at `out`; its object, or 0. A name
 * that is not there: an object all the same, with zeros (a part's: + 8, its layout). */
static u64 find(Cpu *c, u64 how, u64 out, u64 layout, const char *name) {
    st64(out, 0);
    st64(out + 8, 0);
    c->x[8] = out;
    c->x[0] = layout;
    c->x[1] = H2G(name);
    rt_call(c, how);
    return ld64(out + 8);
}
static void not_there(const char *what, const char *in) {
    static int said;
    if (said++ < 12) os_log("[set] stage select: no %s in %s\n", what, in);
}
static void let_go(Cpu *c, u64 object, int parts) {
    if (!object) return;
    u64 name = parts ? ld64(object + 0x18) : 0;
    if (name) { st64(object + 0x18, 0); c->x[0] = name; rt_call(c, GUEST_FREE); }
    c->x[0] = object;
    rt_call(c, GUEST_FREE);
}
static void say(Cpu *c, u64 ui, int i, const char *parts, const char *pane, const char *utf8) {
    u16 text[128];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, (wchar_t *)text, 128);
    if (n <= 0) return;
    u64 layout = ui_layout(ui);
    if (!layout) return;
    if (ticks - text_tick && !memcmp(text, texts[i], (size_t)n * 2)) return;
    memcpy(texts[i], text, (size_t)n * 2);   /* (the pane takes a copy) */
    u64 sp = CPU_SP(c), at = (sp - 32) & ~15ull;
    CPU_SP(c) = at;
    u64 part = find(c, LAYOUT_PARTS, at, layout, parts);
    if (part && !ld64(part + 8)) {
        not_there(parts, "the layout");
        let_go(c, part, 1);
    } else if (part) {
        u64 object = find(c, LAYOUT_PANE, at + 16, at, pane), box = object ? ld64(object + 0x10) : 0;
        if (box) {
            c->x[0] = box;
            c->x[1] = H2G(texts[i]);
            c->x[2] = 0xffffffffu;
            c->x[3] = 0;
            rt_call(c, TEXT_SET);
        } else not_there(pane, parts);
        let_go(c, object, 0);
        let_go(c, part, 1);
    }
    CPU_SP(c) = sp;
}
static void tile_frame(Cpu *c, u64 ui, int tile, const char *anim, float frame) {
    char name[32];
    u64 layout = ui_layout(ui);
    if (!layout) return;
    snprintf(name, sizeof name, "set_parts_n_stage_%03d", tile);
    u64 sp = CPU_SP(c), at = (sp - 64) & ~15ull;
    os_wrote(at + 16, sizeof name);
    memcpy(G2H(at + 16), name, sizeof name);
    CPU_SP(c) = at;
    u64 part = find(c, LAYOUT_PARTS, at, layout, G2H(at + 16));
    if (part) {
        if (ld64(part + 8)) {
            c->x[0] = part;
            c->x[1] = H2G(anim);
            c->v[0].d[0] = c->v[0].d[1] = 0;
            memcpy(&c->v[0], &frame, 4);
            rt_call(c, ANIM_FRAME);
        } else not_there(name, "the layout");
        let_go(c, part, 1);
    }
    CPU_SP(c) = sp;
}
/* This player's station, as main+0x179f5b0 has it; -1: none */
static int own_station(void) {
    u64 top = ld64(SESSION), session = top ? ld64(top + 8) : 0, net = session ? ld64(session + 0x88) : 0, id = net ? ld64(net + 0x9ff8) : 0;
    for (int i = 0; id && i < 16; i++) if (ld64(net + 0xa018 + 0x78ull * (u64)i) == id) return i;
    return -1;
}
/* This player's fighter before the first game, 0: not known. The waiting stage was played with it, and its set-up is still
 * there; else the panel with this player's station. A random one is drawn anew for the match: then what the panel says. */
static u64 first_fighter(int *colour) {
    static u64 said[3];
    int own = own_station(), mine = -1, waited = ld8(MATCH) == WAITING_STAGE;
    for (int i = 7; own >= 0 && i >= 0; i--) if (ld32(PANEL(i) + 8) == 0 && ld8(PANEL(i) - 0x28) == own) mine = i;
    u64 panel = mine < 0 ? 0 : ld64(PANEL(mine) + 0x10), stage = waited ? ld64(PLAYER_1) : 0;
    if (said[0] != panel || said[1] != stage || said[2] != (u64)(mine + 1)) {
        said[0] = panel; said[1] = stage; said[2] = (u64)(mine + 1);
        os_log("[set] stage select: before game 1: station %d, panel %d (%016llx); the waiting stage had %016llx; the panels: %016llx of station %d, %016llx of station %d\n",
                own, mine, (unsigned long long)panel, (unsigned long long)stage, (unsigned long long)ld64(PANEL(0) + 0x10), ld8(PANEL(0) - 0x28),
                (unsigned long long)ld64(PANEL(1) + 0x10), ld8(PANEL(1) - 0x28));
    }
    if (stage && !(panel && set_fighter_number_of(panel) < 0)) { *colour = ld8(PLAYER_1 + 0x19); return stage; }
    if (panel) *colour = ld8(PANEL(mine) + 0x20);
    return panel;
}
/* The other player's before the first game (set_first.h), 0: not known, or a random one; mine, colour: this player's, then theirs */
static int first_on(void) { return set_page_slices(); }
static int fighter_random(u64 chara) { return chara && !((chara ^ fight_hash40("ui_chara_random")) & 0xffffffffffull); }
static u64 first_theirs(u64 mine, int *colour, int *random) {
    static u64 said;
    u64 top = ld64(SESSION), session = top ? ld64(top + 8) : 0, net = session ? ld64(session + 0x88) : 0;
    FirstPanel p[8];
    for (int i = 0; i < 8; i++) p[i] = (FirstPanel){ld32(PANEL(i) + 8) == 0, ld8(PANEL(i) - 0x28)};
    int at = first_other(p, 8, own_station(), net ? ld64(net + 0xa000) : 0), had = at < 0 ? 0 : ld8(PANEL(at) + 0x20) & 7;
    u64 chara = at < 0 ? 0 : ld64(PANEL(at) + 0x10);
    int plays = chara && set_fighter_number_of(chara) >= 0, wears = first_costume(chara == mine, *colour & 7, had);
    if (said != (chara ^ (u64)(at + 1) ^ (u64)had << 8)) {
        said = chara ^ (u64)(at + 1) ^ (u64)had << 8;
        os_log("[set] stage select: before game 1 the other player has %016llx, costume %d (panel %d)%s\n", (unsigned long long)chara, had, at,
                at < 0 ? ": not known" : fighter_random(chara) ? ": a random one" : !plays ? ": none to show" : wears != had ? ", shown in the next one" : "");
    }
    *colour = plays ? wears : 0;
    *random = fighter_random(chara);
    return plays ? chara : 0;
}
/* A step ended by the time, not by its player: said for a second and a half (D2); or as soon as the time is out, and then not again */
static void note_late(void) {
    static SetSteps was;
    if (set_steps_says_out()) { out = time_out(&out_step, &now); return; }
    if (late_for) late_for--;
    if (now.id == was.id && now.step != was.step && rs_marking(was.phase) && !was.waiting && (now.phase == RS_PLAY || rs_stepping(now.phase))
        && (was.my_turn ? !was.confirmed && was.secs <= 1 : was.secs == 0)) { late = was.phase; late_for = 90; }   /* (a press and the next step may come in one frame: not confirmed, with time left) */
    was = now;
}
static void board_ratings(int rating[2]) {   /* (the lobby says this player's before the set with the set, and the other's) */
    NetSet s;
    int have = net_set_get(&s);
    rating[0] = have ? (int)(s.mmr_was ? s.mmr_was : s.mmr) : 0;
    rating[1] = have ? (int)s.theirs_mmr : 0;
}
/* The same in our layout (hle_set_layout.c), with the board over it (gpu_set.h SetBoard) */
static void board_changed(SetBoard *b) {   /* the last loser's new fighter, while the stage is said */
    NetSet s;
    if (!net_set_get(&s) || s.phase != RS_PLAY || !s.fighter) return;
    int number = set_fighter_number_of(s.fighter);
    if (number >= 0) { b->number[!s.my_turn] = number; b->colour[!s.my_turn] = s.colour & 7; }
}
static int fighter_number(int i, u64 chara, int colour) {
    static u64 of[2];
    static int number[2], in[2];
    if (of[i] != chara || in[i] != colour) {
        of[i] = chara; in[i] = colour; number[i] = set_fighter_number_of(chara);
        os_log("[set] stage select: %s fighter %016llx, number %d, colour %d\n", i ? "the other player's" : "this player's", (unsigned long long)chara, number[i], colour);
    }
    return number[i];
}
static const char *tile_name(int k) {   /* as the preview has it */
    const char *key = RANKED_STAGES[k].key;
    return !set_page_second() ? RANKED_STAGES[k].name : !strcmp(key, "poke_stadium2") ? "Pok\xC3\xA9mon Stadium 2" : !strcmp(key, "animal_city") ? "Town and City" : RANKED_STAGES[k].name;
}
const char *set_stage_name(int i) { return i < 0 || i >= RS_STAGES ? "" : tile_name(i); }
/* The header of the second look: what is done now, and by whom */
static void head_line(char *t, size_t size, const SetSteps *n) {
    static const char *const DO[] = {[RS_STRIKE] = "Strike", [RS_BAN] = "Ban"}, *const DOING[] = {[RS_STRIKE] = "striking", [RS_BAN] = "banning"};
    const char *many = n->to_mark == 1 ? "" : "s";
    int step = rs_marking(n->phase);
    if (out && step) time_out_line(t, size, n);
    else if (late_for && step) snprintf(t, size, "Time's up!");
    else if (late_for) snprintf(t, size, late == RS_PICK ? "Time's up! Random stage" : "Time's up!");
    else if (n->phase == RS_PLAY && n->stage >= 0 && n->again) snprintf(t, size, "Game %d again on the same stage!", n->game);
    else if (n->phase == RS_PLAY && n->stage >= 0) snprintf(t, size, "Game %d will be played here!", n->game);
    else if (n->phase == RS_SEARCH) snprintf(t, size, "%s", n->say);
    else if (n->waiting) snprintf(t, size, "Please wait");
    else if (n->phase == RS_FIGHTER) { if (n->my_turn) snprintf(t, size, "%s", n->say); else snprintf(t, size, "%s is choosing a fighter", n->they); }
    else if (step && n->my_turn && n->confirmed) snprintf(t, size, "OK!");
    else if (n->phase == RS_PICK && n->my_turn) snprintf(t, size, "Pick a stage");
    else if (n->phase == RS_PICK) snprintf(t, size, "%s is picking a stage", n->they);
    else if (step && n->my_turn) snprintf(t, size, "%s %d stage%s", DO[n->phase], n->to_mark, many);
    else if (step && n->marked && n->marked < n->to_mark) snprintf(t, size, "%s is %s %d more", n->they, DOING[n->phase], n->to_mark - n->marked);
    else if (step) snprintf(t, size, "%s is %s %d stage%s", n->they, DOING[n->phase], n->to_mark, many);
    else snprintf(t, size, "%s", n->say);
}
/* (set_one_press) the button is in a capsule of its own in the header, in line with the words (SetBoard key, does) */
static void head_key(SetBoard *b, const SetSteps *n) {
    if (!b->keys || late_for) return;
    if (!b->check && n->marked >= n->to_mark) { snprintf(b->say, sizeof b->say, "OK!"); return; }   /* (all are marked, and about to be sent) */
    b->key = b->check ? 2 : 1;
    snprintf(b->does, sizeof b->does, "%s", b->check ? "Pick" : b->unmark ? "Undo" : n->phase == RS_BAN ? "Ban" : "Strike");
    if (!b->check && n->marked) snprintf(b->say, sizeof b->say, "%s %d more", n->phase == RS_BAN ? "Ban" : "Strike", n->to_mark - n->marked);
}
/* A picture made while the other game is waited for has no "Please wait": at a normal start it would be seen until the line is drawn again */
static void first_quiet(SetBoard *b) { if (first_on() && b->game == 1) memset(b->say, 0, sizeof b->say); }
static void board_of(SetBoard *b, const SetSteps *n) {
    static const char *const WORD[] = {[RS_STRIKE] = "STRIKE", [RS_BAN] = "BAN", [RS_PICK] = "PICK"};
    int step = rs_marking(n->phase), fighter = n->phase == RS_FIGHTER, go = n->stage >= 0 && n->phase == RS_PLAY, colour = 0, random = 0;
    memset(b, 0, sizeof *b);
    snprintf(b->name[0], sizeof b->name[0], "%s", n->you);
    snprintf(b->name[1], sizeof b->name[1], "%s", n->they);
    snprintf(b->word, sizeof b->word, "%s", step ? WORD[n->phase] : fighter ? "FIGHTER" : "");
    b->wins[0] = n->wins; b->wins[1] = n->losses;
    b->game = n->game ? n->game : 1;
    b->turn = !(step || fighter) || n->waiting ? 0 : n->my_turn ? 1 : 2;
    b->decided = go; b->again = go ? n->again : 0; b->locked = b->game == 1;
    b->mine = n->my_turn && !n->waiting && !out;
    if (step) { b->keys = n->can_act && !out; b->ready = n->ready && !out; b->to_mark = n->to_mark; b->marked = n->marked; b->check = n->phase == RS_PICK; }
    /* this player's fighter: the last game's, or the one they searched with before the first; the other's is not shown before
     * the first game, as the waiting stage doesn't say it either, but on the third look (set_first.h) */
    u64 mine = b->game > 1 ? set_fighter_had(&colour) : 0, theirs = 0;
    if (!mine) mine = first_fighter(&colour);
    b->number[0] = mine ? fighter_number(0, mine, colour) : SET_NO_FIGHTER; b->colour[0] = colour & 7;
    if (b->game == 1 && first_on() && fighter_random(mine)) b->number[0] = SET_RANDOM_FIGHTER;
    if (b->game > 1) { colour = 0; theirs = set_fighter_theirs(&colour); }
    else if (first_on()) theirs = first_theirs(mine, &colour, &random);
    else colour = 0;
    b->number[1] = theirs ? fighter_number(1, theirs, colour) : random ? SET_RANDOM_FIGHTER : SET_HIDDEN_FIGHTER; b->colour[1] = colour & 7;
    if (!set_page_second()) return;
    b->look = set_page_slices() ? 3 : 2;
    b->hand = tile_hand;
    if (fighter) b->word[0] = 0;   /* (the winner has nothing to press) */
    if (go) board_changed(b);
    b->secs = b->decided || n->waiting ? -1 : out ? SET_TIME_OUT : n->secs;
    b->unmark = b->keys && tile_hand >= 0 && n->marks >> tile_hand & 1;
    if (set_one_press()) { b->one = 1; b->ready = 0; }
    board_ratings(b->rating);
    head_line(b->say, sizeof b->say, n);
    if (b->one) head_key(b, n);
    if ((step || fighter || go) && !out && !late_for && !n->waiting && set_conn_line(b->say, sizeof b->say, n->they)) { b->key = 0; memset(b->does, 0, sizeof b->does); }   /* (the time runs on: the lobby's does) */
    if (!set_quick() || b->game < 2) return;
    if (!point_to && (n->phase == RS_BAN || n->phase == RS_PICK)) point_to = (n->phase == RS_BAN) == !!n->my_turn ? 1 : 2;   /* (the last winner bans, the loser picks) */
    b->point = point_to;
    if (!point_to || (!set_board_point() && !point_early)) return;   /* (none: a drawn game is played again) */
    snprintf(b->say, sizeof b->say, "%s won Game %d!", point_to == 1 ? n->you : n->they, b->game - 1);   /* (the point is on its way: then the bans) */
    b->turn = point_to; b->word[0] = 0; b->keys = b->ready = b->key = 0; memset(b->does, 0, sizeof b->does);
}
int set_end_page(void) {
    static SetBoard b;
    SetSteps n;
    int colour = 0;
    set_steps_look(&n);
    memset(&b, 0, sizeof b);
    snprintf(b.name[0], sizeof b.name[0], "%s", n.you[0] ? n.you : "You");
    snprintf(b.name[1], sizeof b.name[1], "%s", n.they[0] ? n.they : "Opponent");
    u64 mine = set_fighter_had(&colour);
    b.number[0] = mine ? fighter_number(0, mine, colour) : SET_NO_FIGHTER; b.colour[0] = colour & 7;
    u64 theirs = set_fighter_theirs(&colour);
    b.number[1] = theirs ? fighter_number(1, theirs, colour) : SET_HIDDEN_FIGHTER; b.colour[1] = colour & 7;
    board_ratings(b.rating);
    return set_ending_begin(&b);
}
/* (set_page_enter) the page needs nothing of the game's own select but its hand, so it is made as soon as the lobby has said the next
 * step (that is during "GAME!") and comes once the held picture is dark, while the game still loads. 1: it did so */
static int page_early(const SetSteps *n) {
    static unsigned id;
    static int game, shown;
    SetBetween held;
    if (!set_page_enter() || !set_quick() || set_board_state() < 0) return 0;
    if (!n->id || !n->you[0] || n->game < 2 || n->stage >= 0 || (n->phase != RS_BAN && n->phase != RS_PICK)) {
        if (shown && !up) set_board_end(0);   /* (the set ended meanwhile) */
        shown = 0;
        return 0;
    }
    if (id != n->id || game != n->game) { id = n->id; game = n->game; point_to = shown = 0; tile_hand = -1; }
    int seen = set_between_shown(&held) && (set_enter_black() ? set_between_black() : held.ms >= ENTER_HELD_MS);
    SetBoard b;
    SetMark mark[SET_MARKS] = {0};
    point_early = !shown;
    board_of(&b, n);
    point_early = 0;
    for (int k = 0; k < RS_STAGES; k++) if (n->closed >> k & 1) {   /* (as show_placed has them) */
        mark[k].kind = SET_MARK_SHUT;
        b.shut = (n->phase == RS_PICK ? n->my_turn : !n->my_turn) ? 1 : 2;
    }
    if (!seen && !shown) {
        set_board_ready(&b);
        if (held.up && set_board_there()) set_between_next();
        return 1;
    }
    set_board_enter(set_page_enter());
    set_board_show(&b, mark);
    page_seen = 1;
    if (!shown) os_log("[set] the stage page begins %d ms after the last picture, before its scene\n", held.ms);
    shown = 1;
    return 1;
}
void set_select_early(void) {   /* (every frame of the match's sequence between two games) */
    if (up || !set_page_enter()) return;
    SetSteps s;
    set_steps_look(&s);
    page_early(&s);
}
static void show_placed(Cpu *c, u64 ui) {
    char s[128], they_won[56] = "They won here";
    int step = rs_marking(now.phase), decided = now.stage >= 0, plain = set_board_state() < 0, second = set_page_second() && !plain;
    SetMark mark[SET_MARKS] = {0};
    int slices = set_page_slices(), shut = 0;   /* (its marks are by the stages' order, and it says itself why one is closed) */
    if (now.phase == RS_SEARCH) snprintf(s, sizeof s, "%s", now.say);   /* ("<name> left") */
    else if (now.secs >= 0) snprintf(s, sizeof s, "%s  %d", now.turn, now.secs);
    else snprintf(s, sizeof s, "%s", now.turn);
    set_layout_turn(s);
    if (second) snprintf(they_won, sizeof they_won, "%s won here", now.they);
    int picker = now.phase == RS_PICK ? now.my_turn : !now.my_turn;   /* (it is their last win that is closed after game 1) */
    for (int i = 0; i < tile_count(ui); i++) {
        int k = tile_stage(ui, i), want = LOOK_OPEN, kind = SET_MARK_NONE, open = 0, by = 0;
        float x, y, w, h;
        if (k < 0) continue;
        const char *note = "";
        if (decided && k == now.stage) kind = SET_MARK_CHECK;
        else if ((step || decided) && (now.yours | now.theirs) >> k & 1) { kind = SET_MARK_CROSS; want = LOOK_CLOSED; by = now.yours >> k & 1 ? 1 : 2; }
        else if (decided) want = LOOK_CLOSED;
        else if (!step) want = LOOK_OPEN;
        else if (now.closed >> k & 1) {
            want = LOOK_CLOSED; note = now.game == 1 ? "" : picker ? "You won here" : they_won;
            if (slices && now.game > 1) { kind = SET_MARK_SHUT; shut = picker ? 1 : 2; }
        }
        else if (now.marks >> k & 1) { kind = now.phase == RS_PICK ? SET_MARK_CHECK : SET_MARK_CROSS; open = !now.confirmed; }
        if (second && step && now.game == 1 && kind == SET_MARK_NONE && now.closed >> k & 1) kind = SET_MARK_LOCK;
        if (second && open && kind == SET_MARK_CROSS && !now.my_turn) kind = SET_MARK_THEIRS;
        int marked = second && open && (kind == SET_MARK_CROSS || kind == SET_MARK_THEIRS);   /* (dark as soon as it is marked, by either; darker once it is struck) */
        if (marked) want = LOOK_CLOSED;
        set_layout_tile_dark(i, !second ? SET_TILE_AS_IT_IS : marked ? SET_TILE_MARKED : want == LOOK_CLOSED ? SET_TILE_CLOSED : SET_TILE_OPEN);
        if (plain && kind) note = kind == SET_MARK_CHECK ? decided ? "This one" : "Picked" : open ? "Marked" : now.game == 1 ? "Struck" : "Banned";
        set_layout_tile_say(i, note, tile_name(k));
        if (slices) mark[k] = (SetMark){.kind = kind, .open = open, .by = by};
        else if (i < SET_MARKS && set_layout_tile(i, &x, &y, &w, &h)) mark[i] = (SetMark){kind, open, 960 + x, 540 - y - 15, second ? by : 0};   /* (above its name) */
        if (want == look[k]) continue;
        tile_frame(c, ui, i, "Check", want == LOOK_CLOSED ? 1.0f : 0.0f);   /* (its picture goes dark) */
        look[k] = want;
    }
    if (done_tick || !now.id) return;   /* (no step told yet since the scene began: the board would show game 1's) */
    SetBoard b;
    point_early = set_enter_black() && set_between_held() && set_board_there() < 2;   /* (it is still made ready: as page_early has it) */
    board_of(&b, &now);
    point_early = 0;
    b.shut = shut;
    if (first_on() && b.game == 1) {
        ULONGLONG t = GetTickCount64();
        if (!first_from) first_from = t;
        int waits = !page_seen && set_board_state() >= 0 && t - first_from < FIRST_DRAWN_MS;   /* (black meanwhile) */
        if (!first_at && (!waits || set_board_there())) first_at = t;
        int here = !now.waiting && (rs_stepping(now.phase) || now.phase == RS_PLAY), how = first_page(!here, first_seen == now.id, first_at ? t - first_at : 0);
        if (how == FIRST_HIDDEN) { b.number[1] = SET_HIDDEN_FIGHTER; b.colour[1] = 0; }
        if (waits) {   /* (made, and not seen: with both fighters, unless the "?" is due) */
            if (how == FIRST_NOT_YET) first_quiet(&b);
            set_board_ready(&b);
            if (!first_sure(&first_same, how == FIRST_HIDDEN, set_board_there()) || how == FIRST_NOT_YET) { dark_ready = ticks; return; }
        }
        if (how == FIRST_HIDDEN) first_late = 1;
        else { first_seen = now.id; first_came = first_late; first_late = 0; }
    }
    if (set_between_held()) {   /* (the board is made under the held picture. The third look covers all: it comes up over it, and the game's own page is never seen; the others are drawn over that page) */
        int whole = set_page_slices();
        if (!held_at) held_at = GetTickCount64();
        if (set_board_state() >= 0 && set_board_there() < (whole ? 2 : 1) && GetTickCount64() - held_at < (whole ? 2000 : 1000)) {
            if (whole && set_enter_black() && !set_between_black() && set_board_there() < 2) { set_board_ready(&b); if (set_board_there()) set_between_next(); }
            else if (whole) { set_board_enter(set_page_enter()); set_board_show(&b, mark); page_seen = 1; } else set_board_ready(&b);
            return;
        }
        set_between_end("the stage page is up");
    }
    if (second) set_vote_board(b.hint, sizeof b.hint, &b.hint_key, b.notice, sizeof b.notice, &b.ask, &b.sel, &b.secs, &b.vote, &b.vote_share);   /* (not while the scene loads: a window nobody sees would take the buttons) */
    if (set_page_slices() && set_menu_on() && b.hint[0] && !b.hint_key) {   /* (this player's own request: where the other's is said, and the menu's hint stays) */
        snprintf(b.notice, sizeof b.notice, "%s", b.hint);
        snprintf(b.hint, sizeof b.hint, "Menu");
        b.hint_key = 3; b.vote = 3;
    }
    set_board_show(&b, mark);
    page_seen = 1;
}
static void show(Cpu *c, u64 ui) {
    char s[128];
    if (set_layout_shown()) { show_placed(c, ui); return; }
    page_seen = 1;
    if (ticks - text_tick >= 30) text_tick = ticks;   /* (set again now and then: the script has texts of its own for them) */
    say(c, ui, 0, "set_parts_rule", "set_txt_00", now.rule);
    if (now.secs >= 0) snprintf(s, sizeof s, "%s  %d", now.turn, now.secs);
    else snprintf(s, sizeof s, "%s", now.turn);
    say(c, ui, 1, "set_parts_btn_normal", "set_txt_normal", s);
    snprintf(s, sizeof s, "%s  %d - %d  %s   %s", now.you, now.wins, now.losses, now.they, now.say);
    say(c, ui, 2, "set_parts_txt_head_00", "set_txt_scene", s);
    unsigned gone = now.yours | now.theirs | now.closed;
    for (int i = 0; i < tile_count(ui) && i < RS_STAGES; i++) {
        int k = tile_stage(ui, i);
        if (k < 0) continue;
        int want = now.marks >> k & 1 ? LOOK_MARKED : gone >> k & 1 ? LOOK_CLOSED : LOOK_OPEN;
        if (want == look[k]) continue;
        if (want == LOOK_MARKED || look[k] == LOOK_MARKED) tile_frame(c, ui, i, "Check", want == LOOK_MARKED ? 1.0f : 0.0f);
        if (want == LOOK_CLOSED || look[k] == LOOK_CLOSED) tile_frame(c, ui, i, "Disable", want == LOOK_CLOSED ? 1.0f : 0.0f);
        look[k] = want;
    }
}

/* ---- the player ----------------------------------------------------------------------------------- */

/* The presses of this frame, taken: neither the script nor the game's buttons see them. Bits 1 << KEY_* */
static unsigned take_presses(u64 ui) {
    if (!ui_layout(ui)) return 0;   /* (not the view expected: hands off its input too) */
    u64 input = ld64(ld64(ui_view(ui)) + 0x600);
    unsigned got = 0;
    if (!input) return 0;
    for (int k = KEY_A; k <= KEY_Y; k++) {
        u32 b = ld32(input + 0x198 + 4ull * (u64)k);
        if (!(b & 2)) continue;
        got |= 1u << k;
        st32(input + 0x198 + 4ull * (u64)k, b & ~2u);
    }
    return got;
}
/* (set_one_press) X strikes or bans the stage under the hand at once, X on one marked already in this step takes it back,
 * A picks at once; the last one the step takes ends it. Nothing is taken as a turn begins (a press meant for what was there
 * before, a button still held), nor the same stage again right after (a double press would take it back) */
enum { TURN_DEAF = 24, AGAIN_DEAF = 18 };   /* frames */
static int sound_no;            /* a press of this frame was not taken */
static void refused(int what) { set_board_no(what); sound_no = 1; }
static struct { unsigned id; int step, on, at, stage, stage_at; } turn;
static void turn_frame(void) {   /* once a frame, before the presses */
    int on = now.can_act && rs_marking(now.phase) && !out;
    if (on && (!turn.on || turn.id != now.id || turn.step != now.step)) { turn.id = now.id; turn.step = now.step; turn.at = ticks; turn.stage = -1; }
    turn.on = on;
}
static void play_one(u64 ui, unsigned pressed, int tile) {
    const unsigned x = 1u << KEY_X, a = 1u << KEY_A;
    int stage = tile_stage(ui, tile), took = 0;
    if (!(pressed & (x | a | 1u << KEY_B))) return;
    if (!turn.on) { if (pressed & (x | a) && now.stage < 0 && ticks - turn.stage_at >= TURN_DEAF) refused(SET_NO_TURN); return; }
    if (ticks - turn.at < TURN_DEAF) { os_log("[set] stage select: pressed %02x as the turn began: not taken\n", pressed); return; }
    if (pressed & (now.phase == RS_PICK ? a : x) && stage >= 0) {
        if (stage == turn.stage && ticks - turn.stage_at < AGAIN_DEAF) return;
        took = now.ready && now.marks >> stage & 1 ? 1 : set_steps_mark(stage);
        set_steps_look(&now);
        if (took && now.ready && now.marks >> stage & 1) took = set_steps_confirm();
        if (took) { turn.stage = stage; turn.stage_at = ticks; }
        else refused(set_page_slices() ? stage : tile);
    } else if (pressed & (x | a)) refused(SET_NO_BUTTON);   /* (the other button, or no stage under the hand) */
    else took = set_steps_back();
    set_steps_look(&now);
    os_log("[set] stage select: pressed %02x on %s: %s, marks %02x%s\n", pressed, stage < 0 ? "no stage" : RANKED_STAGES[stage].name,
            took ? "taken" : "not taken", now.marks, now.confirmed ? ", done" : "");
}
static void play(u64 ui, unsigned pressed, int tile) {
    if (set_one_press()) { play_one(ui, pressed, tile); return; }
    if (!now.can_act || out || !rs_marking(now.phase)) {   /* (the header says whose turn it is, or that the time is up) */
        if (set_page_second() && pressed & (1u << KEY_A | 1u << KEY_PLUS) && now.stage < 0) set_board_no(SET_NO_TURN);
        return;
    }
    int stage = tile_stage(ui, tile), took = -1;
    if (pressed & 1u << KEY_B) took = set_steps_back();
    else if (pressed & 1u << KEY_A && stage >= 0) {
        took = set_steps_mark(stage);
        set_steps_look(&now);
    }
    if (pressed & 1u << KEY_PLUS || (took == 1 && pressed & 1u << KEY_A && now.ready && now.marks >> stage & 1)) took = set_steps_confirm();
    if (took < 0) return;
    if (!took && set_page_second() && pressed & (1u << KEY_A | 1u << KEY_PLUS)) set_board_no(pressed & 1u << KEY_A ? tile : SET_NO_BUTTON);
    set_steps_look(&now);
    os_log("[set] stage select: pressed %02x on %s: %s, marks %02x\n", pressed, stage < 0 ? "no stage" : RANKED_STAGES[stage].name,
            took ? "taken" : "not taken", now.marks);
}

/* (set_page_slices) left and right go from stage to stage that is still open, over the others, by this code and not the game's
 * hand: held down it goes on, and stops at the end; a new press at the end goes round */
enum { SLICE_WAIT = 15, SLICE_NEXT = 6 };   /* frames */
static struct { int stage, dir; u32 at; } slice;
static int slice_near(int from, unsigned open) {   /* the open stage nearest to this one, or -1 */
    for (int d = 0; d < RS_STAGES; d++) {
        if (from - d >= 0 && open >> (from - d) & 1) return from - d;
        if (from + d < RS_STAGES && open >> (from + d) & 1) return from + d;
    }
    return -1;
}
static int slice_next(int from, int dir, unsigned open, int round) {
    for (int k = from + dir; k >= 0 && k < RS_STAGES; k += dir) if (open >> k & 1) return k;
    if (round) for (int k = dir > 0 ? 0 : RS_STAGES - 1; k != from && k >= 0 && k < RS_STAGES; k += dir) if (open >> k & 1) return k;
    return from;
}
static int slice_frame(int dir, int tap, unsigned open) {   /* once a frame; 1: it is on another stage now */
    int was = slice.stage, close = slice_near(slice.stage < 0 ? 0 : slice.stage, open);
    if (slice.stage < 0 || !(open >> slice.stage & 1)) slice.stage = close;
    if (close >= 0 && tap) { slice.stage = slice_next(slice.stage, tap, open, 1); slice.dir = tap; slice.at = ticks + SLICE_WAIT; }
    else if (close >= 0 && dir && dir == slice.dir && (int)(ticks - slice.at) >= 0) { slice.stage = slice_next(slice.stage, dir, open, 0); slice.at = ticks + SLICE_NEXT; }
    if (!dir) slice.dir = 0;
    return slice.stage != was;
}

static void picture(Cpu *c, u64 ui, int tile) {
    Cpu saved = *c;
    c->x[0] = ui; c->x[1] = 0; c->x[2] = (u64)(u32)tile;
    rt_call(c, PICTURE_TILE);
    *c = saved;
}
static SetSounds sounds;
static int point_heard;
static void sound_play(Cpu *c, const char *name) {
    static u64 handle[16];
    u64 menus = ld64(SOUND_AT) ? ld64(ld64(SOUND_AT) + 8) : 0, hash = fight_hash40(name);
    if (!menus || ld8(menus + 0x191)) return;
    Cpu saved = *c;
    c->x[0] = menus; c->x[1] = hash; c->x[2] = 4;
    rt_call(c, SOUND_ASK);
    if (c->x[0] & 1) {
        memset(handle, 0, sizeof handle);
        c->x[0] = H2G(handle); c->x[1] = hash;
        rt_call(c, SOUND_PLAY);
        if (handle[2] && ld8(SOUND_POOL) == 1 && (u32)handle[3] == ld32(SOUND_POOL + 4)) { os_wrote(handle[2] + 0x38, 4); InterlockedDecrement(P(volatile LONG, handle[2] + 0x38)); }
    }
    *c = saved;
}
static void sound_said(Cpu *c, int what) {
    if (what == SOUND_THEIRS && set_theirs_sound()) { os_log("[set] stage select: sound: the other player's thud\n"); return; }
    sound_play(c, SOUND_NAME[what]);
    os_log("[set] stage select: sound %s\n", SOUND_NAME[what]);
}
static void sounds_frame(Cpu *c) {   /* once a frame, after the presses */
    int no = sound_no, what = set_sound(&sounds, &now);
    sound_no = 0;
    if (!set_page_slices()) return;
    int point = set_point_sound(&point_heard, set_board_point_heard());
    if (point) sound_said(c, point);
    if (first_came) { first_came = 0; sound_said(c, SOUND_THERE); }
    if (!what && no) what = SOUND_NO;
    if (!what) return;
    sound_said(c, what);
}

static int has_picture(u64 ui) { return (ld64(ui + 0xf8) & 0xffffffffffull) != 0; }
static int open_tile(u64 ui, unsigned of) {   /* the first tile whose stage is in `of`, or -1 */
    for (int i = 0; i < tile_count(ui); i++) {
        int k = tile_stage(ui, i);
        if (k >= 0 && of >> k & 1) return i;
    }
    return -1;
}
/* (os_port.c os_pads, after the vote's) the first player's left and right while the page is up: its own, the game's hand gets none */
void set_slices_pad(u32 id, u64 *buttons, i32 *lx, i32 *ly) {
    enum { LEFT = 1 << 12, UP = 1 << 13, RIGHT = 1 << 14, DOWN = 1 << 15 };
    static int last;
    if (id || !set_page_slices()) return;
    int dir = (*buttons & RIGHT || *lx > 16384) - (*buttons & LEFT || *lx < -16384), fresh = dir && dir != last;
    last = dir;
    if (GetTickCount64() - (ULONGLONG)InterlockedCompareExchange64(&slices_at, 0, 0) >= 250) { InterlockedExchange(&slices_dir, 0); return; }
    InterlockedExchange(&slices_dir, dir);
    if (fresh) InterlockedExchange(&slices_tap, dir);
    *buttons &= ~(u64)(LEFT | UP | RIGHT | DOWN);
    *lx = *ly = 0;
}
static int hand_put;            /* the last stage it went to was not a press: it was put there while the point, or the picture before the page, was up */
int set_hand_put(void) { return up && hand_put; }
static int slices_frame(Cpu *c, u64 ui) {   /* the tile of the stage it is on, -1 */
    int dir = (int)slices_dir, tap = (int)InterlockedExchange(&slices_tap, 0);
    int quiet = set_board_point() || set_between_held();
    if (quiet) dir = tap = 0;   /* (the point for the game before has the page, and its sounds, to itself: what is held goes on with a new press) */
    InterlockedExchange64(&slices_at, (LONG64)GetTickCount64());
    if (now.can_act && !out && rs_marking(now.phase) && slice_frame(dir, tap, now.allowed)) {
        hand_put = quiet;      /* (the game has a sound for it, a moment later: hle_set_between.c leaves it out) */
        int tile = stage_tile(ui, slice.stage);
        if (tile >= 0) {   /* (the game's hand and big picture go with it, unseen) */
            Cpu saved = *c;
            c->x[0] = ui; c->x[1] = (u64)(u32)tile;
            rt_call(c, HAND_TILE);
            *c = saved;
            picture(c, ui, tile);
        }
    }
    return stage_tile(ui, slice.stage);
}
/* The hand is on an open tile when this player's step begins, and the big picture is never empty: it follows what the other
 * player marks, else it keeps the last one (the wrap below), else it is the first open one. tile: under the hand */
static void lead(Cpu *c, u64 ui, int tile) {
    int step = rs_marking(now.phase), stage = tile_stage(ui, tile);
    if (step && now.can_act && hand_step != now.step && !set_page_slices()) {
        hand_step = now.step;
        int to = stage >= 0 && now.allowed >> stage & 1 ? -1 : open_tile(ui, now.allowed);
        if (to >= 0) {
            Cpu saved = *c;
            c->x[0] = ui; c->x[1] = (u64)(u32)to;
            rt_call(c, HAND_TILE);
            *c = saved;
            picture(c, ui, to);
        } else if (stage >= 0 && now.allowed >> stage & 1) picture(c, ui, tile);   /* (the big picture still shows what the other player marked) */
    }
    if (step && !now.my_turn && (int)now.marks != marks_shown) {
        int fresh = open_tile(ui, now.marks & ~(unsigned)marks_shown);
        marks_shown = (int)now.marks;
        if (fresh >= 0) picture(c, ui, fresh);
    }
    if (!has_picture(ui)) {
        int to = open_tile(ui, step ? now.allowed : ~0u);
        if (to >= 0) picture(c, ui, to);
    }
}
/* (ui, medal, tile): the script empties the picture when the hand leaves a tile: ours stays */
HLE_WRAP(7101b344f0) {
    if (ours() && (u32)c->x[2] == 0xffffffffu && has_picture(c->x[0])) return;
    f_7101b344f0_orig(c);
}

/* (ui) -> the hand's x. Once a frame of the script's select, before the presses are looked at */
HLE_WRAP(7101b33650) {
    u64 ui = c->x[0];
    if (!ours()) { f_7101b33650_orig(c); return; }
    Cpu saved = *c;
    if (ui_seen != ui) {
        ui_seen = ui;
        os_log("[set] stage select: ready, %d stages\n", tile_count(ui));
    }
    ui_tick = ticks;
    unsigned pressed = take_presses(ui);
    c->x[0] = ui;
    rt_call(c, TILE_AT_HAND);
    int tile = set_page_slices() ? slices_frame(c, ui) : (int)(u32)c->x[0];
    tile_hand = tile_stage(ui, tile);
    turn_frame();
    if (pressed && !set_board_point()) play(ui, pressed, tile);
    sounds_frame(c);
    lead(c, ui, tile);
    show(c, ui);
    st8(ld64(ui + 0x60) + 0x165, now.can_act && rs_marking(now.phase) && !set_page_slices() ? 1 : 0);
    *c = saved;
    f_7101b33650_orig(c);
}

/* ---- the scene ------------------------------------------------------------------------------------ */

/* (state, name, format, value): a global of a script. The scene's: no way back, no other forms, music or stages made */
HLE_WRAP(71033750a0) {
    if (ours() && c->x[1]) {
        const char *name = P(const char, c->x[1]);
        if (!strcmp(name, "USE_STAGE_NUM")) { lua = c->x[0]; lua_int = c->x[2]; }
        else if (!strcmp(name, "IS_INVISIBLE_CANCEL")) c->x[3] = 1;
        else if (!strcmp(name, "ENABLE_STAGE_FORM_TYPE") || !strcmp(name, "ENABLE_SELECT_BGM") || !strcmp(name, "USABLE_SUB_STAGE")) c->x[3] = 0;
    }
    f_71033750a0_orig(c);
}

/* The third look has nothing in common with the game's own page, so that one is never seen under it: black from the scene's script
 * on, which is before its first picture, until the board is there. Should the board not come, the game's page does */
enum { DARK_LOADS = 600, DARK_WAITS = 90 };   /* frames: until the select runs, and from then on */
static void dark_frame(void) {
    if (!set_page_slices()) return;
    if (set_between_held()) dark_not = 1;
    if (lua && !dark_from) dark_from = ticks;
    if (ui_seen && !dark_ready) dark_ready = ticks;
    set_board_dark(dark_from && !dark_not && !done_tick && set_board_state() >= 0 && (dark_ready ? ticks - dark_ready < DARK_WAITS : ticks - dark_from < DARK_LOADS));
}

/* a frame of the sequence while the scene is there: the steps go on, and end it */
static void steps_frame(Cpu *c) {
    ticks++;
    int alive = ui_seen && ticks - ui_tick <= 2;
    if (!ui_seen) {   /* (the board is drawn while the scene loads) */
        SetSteps s;
        SetBoard b;
        set_steps_look(&s);
        if (!(set_between_held() && page_early(&s)) && s.id && s.you[0]) { board_of(&b, &s); if (s.waiting) first_quiet(&b); set_board_ready(&b); }
    }
    if (!ui_seen && ticks < 600) return;   /* (this player's screen is up for the lobby once the select runs; or it never does) */
    if (now.state != SET_STEPS_DONE && now.state != SET_STEPS_FAILED) {
        set_steps_frame(0, &now);
        note_late();
        if (now.state == SET_STEPS_DONE) os_log("[set] stage select: decided, %s\n", now.stage < 0 ? "no stage" : RANKED_STAGES[now.stage].name);
        if (now.state == SET_STEPS_FAILED) os_log("[set] stage select: given up: %s\n", now.why ? now.why : "");
        if (now.phase == RS_FIGHTER && now.stage >= 0 && !fighter_tick) {   /* (the stage is decided; this scene has no fighters to show) */
            fighter_tick = ticks;
            os_log("[set] stage select: decided, %s; the lobby asks for a fighter: kept\n", RANKED_STAGES[now.stage].name);
        }
    }
    if (!alive) return;
    if (now.stage >= 0 && shown_stage != now.stage && (now.phase == RS_PLAY || now.phase == RS_FIGHTER || now.state == SET_STEPS_DONE)) {
        int tile = stage_tile(ui_seen, now.stage);
        shown_stage = now.stage;
        if (tile >= 0) picture(c, ui_seen, tile);
    }
    /* The fighters are locked for the set. A lobby that asks for one all the same is told: the one had */
    if (now.phase == RS_FIGHTER && now.can_act) set_steps_fighter(0, 0);
    if ((now.state != SET_STEPS_DONE && now.state != SET_STEPS_FAILED) || !lua) return;
    if (done_tick && ticks - done_tick < 60) return;
    if (now.state == SET_STEPS_FAILED && !done_tick) picture(c, ui_seen, 0);   /* (the scene reads a choice at its end) */
    done_tick = ticks;
    set_board_end(0);
    Cpu saved = *c;
    c->x[0] = lua; c->x[1] = H2G("exit_code_"); c->x[2] = lua_int; c->x[3] = 1;
    rt_call(c, LUA_GLOBAL);
    *c = saved;
}

/* ---- the page's song (set_song.h) ------------------------------------------------------------------ */

int set_song_heard(void) { return song == SONG_ON; }
static u64 song_player(void) { u64 at = ld64(SONG_AT); return at ? ld64(at + 8) : 0; }
static void song_step(Cpu *c) {   /* a frame of the sequence while the scene is there */
    static int other;
    u64 player = song_player();
    if (!player) return;
    int is = (int)song, what = song_frame(&is, page_seen, done_tick != 0);
    InterlockedExchange(&song, is);   /* (first: the wraps below let through what is asked for here) */
    if (what) {
        Cpu saved = *c;
        c->x[0] = what == SONG_START ? ld64(SONG_AT) : player;
        c->x[1] = what == SONG_START ? SONG_ID : SONG_FADE;
        c->x[2] = 1;
        rt_call(c, what == SONG_START ? SONG_PLAY : SONG_END);
        *c = saved;
        other = 0;
        if (what == SONG_START) os_log("[set] stage select: its song starts%s\n", (ld64(player) ^ SONG_ID) & 0xffffffffffull ? ": NOT taken by the game" : "");
        else os_log("[set] stage select: its song fades out\n");
    } else if (is == SONG_ON && !other && (ld64(player) ^ SONG_ID) & 0xffffffffffull) {
        other = 1;
        os_log("[set] stage select: ANOTHER song came over the page's: %016llx\n", (unsigned long long)ld64(player));
    }
}
/* (the player): the menus' song */
HLE_WRAP(71033136a0) {
    if (up && c->x[0] == song_player() && song_keeps_menus_out((int)song, present_frames() - up_frame)) { os_log("[set] stage select: the menus' song is asked for: not now\n"); return; }
    f_71033136a0_orig(c);
}
/* (the player, frames): what plays ends */
HLE_WRAP(71033137f0) {
    if (up && c->x[0] == song_player() && song_keeps_playing((int)song, present_frames() - up_frame)) { os_log("[set] stage select: no music is asked for: not now\n"); return; }
    f_71033137f0_orig(c);
}

/* The match about to be set up is a Quickplay one (Ranked's is): a Battle Arena's comes through the same step */
static int quickplay(Cpu *c) {
    if ((ld32(MODE) & 0x7f000000u) != 0x07000000u) return 0;
    Cpu saved = *c;
    rt_call(c, MODE_MELEE);
    int melee = (int)(u32)c->x[0];
    *c = saved;
    return melee == QUICKPLAY;
}
int set_quickplay(Cpu *c) { return quickplay(c); }   /* (hle_set_room.c) */
static u64 went_s, went_frame;   /* the sequence that was let go with a decided stage, and at which picture */
extern ImportFn f_71023108b0_orig;
static void go_on(Cpu *c, u64 S) {
    match_take();
    went_s = S; went_frame = present_frames();
    c->x[0] = S;
    f_71023108b0_orig(c);
}
static int scene_there(u64 node) {
    u64 R = ld64(node + 0x28);
    return ld64(R + 0x60) || ld64(R + 0x30) != ld64(R + 0x38) || ld64(ld64(node + 0x20) + 0x10);
}
HLE_WRAP(71023108b0) {
    static _Alignas(16) u64 list[4], param[2];
    static _Alignas(16) SceneName name, parent;
    u64 S = c->x[0], node = ld64(S + 0x188);
    if (up && (up_s != S || (stale() && !scene_there(node)))) { os_log("[set] stage select: its match is gone\n"); over(); }   /* (the next match's S can be at the same address) */
    if (up) { up_ms = GetTickCount64(); up_frame = present_frames(); }
    if (leave_s && (leave_s != S || present_frames() - leave_frame > 60)) leave_s = 0;   /* (its match is gone) */
    if (ld32(S + 0x17c)) { f_71023108b0_orig(c); return; }
    if (leave_s) {
        leave_frame = present_frames();
        if (!set_leave_wait() || GetTickCount64() - leave_ms >= LEAVE_HOLD_MS) leave_now(c, S);
        st32(S + 0x17c, 0xffffffffu);
        return;
    }
    if (ready_s && (ready_s != S || present_frames() - ready_frame > 60)) ready_s = 0;   /* (its match is gone) */
    if (ready_s) {
        ULONGLONG ms = GetTickCount64() - ready_ms;
        int go = ready_to_fight(ms, rb_other_heard_ago(), set_closed());
        ready_frame = present_frames();
        if (go != READY_WAIT) {
            os_log("[set] stage select: %s after %llu ms\n", go == READY_LEAVE ? "the set ended before the match's set-up: out of the room" :
                    ms < READY_MAX_MS ? "the other game is there, the match is set up" : "the other game was NOT heard, the match is set up all the same", ms);
            ready_s = 0;
            if (go == READY_GO) { go_on(c, S); return; }
            set_leave_last(c, S);
        }
        st32(S + 0x17c, 0xffffffffu);
        return;
    }
    if (!up) {
        if (!quickplay(c) || !set_steps_begin(SET_STEPS_SCENE)) {
            if (went_s != S || present_frames() - went_frame > 60) match_drop();   /* (a match of its own; not the frames after ours was let go) */
            f_71023108b0_orig(c);
            return;
        }
        match_drop();
        up = 1; up_s = S; up_ms = GetTickCount64(); up_frame = present_frames();
        ticks = ui_tick = done_tick = text_tick = fighter_tick = 0;
        shown_stage = -1;
        hand_step = marks_shown = late = late_for = out = 0;
        tile_hand = -1; held_at = first_at = first_from = 0; point_to = dark_not = 0;
        dark_from = dark_ready = 0;
        song = SONG_OFF; page_seen = 0;
        memset(&turn, 0, sizeof turn);
        memset(&sounds, 0, sizeof sounds);
        sound_no = point_heard = first_late = first_came = 0;
        memset(&first_same, 0, sizeof first_same);
        memset(&out_step, 0, sizeof out_step);
        slice.stage = -1; slice.dir = hand_put = 0;
        InterlockedExchange(&slices_tap, 0);
        memset(look, 0, sizeof look);
        memset(texts, 0, sizeof texts);
        memset(&now, 0, sizeof now);
        now.stage = -1;
        ui_known = 0;
        set_layout_on(1);
        Cpu saved = *c;
        u64 above = ld64(node + 0x38);
        list[0] = H2G("StageSelectScene"); list[1] = GA(0x71050b6478ull);
        c->x[0] = node; c->x[1] = H2G(list);
        rt_call(c, GA(0x71037234e0ull));
        scene_name(&name, "StageSelectScene");
        scene_name(&parent, above ? (const char *)G2H(above + 0x10) : NULL);
        param[0] = GA(0x71050a1af0ull); param[1] = 0;
        c->x[0] = ld64(node + 0x20); c->x[1] = H2G(&name);
        c->x[2] = H2G(&parent); c->x[3] = H2G(param);
        rt_call(c, GA(0x7103726120ull));
        *c = saved;
        st32(node + 0x30, 1);
        os_log("[set] stage select asked for, mode %08x, parent \"%s\"\n", ld32(MODE), parent.s);
        st32(S + 0x17c, 0xffffffffu);   /* (+1 after: stays 0) */
        return;
    }
    if (scene_there(node)) {
        steps_frame(c);
        dark_frame();
        song_step(c);
        st32(S + 0x17c, 0xffffffffu);
        return;
    }
    os_log("[set] stage select over: code %u, choice %016llx, steps %d\n", ld32(node + 0x40), (unsigned long long)ld64(CHOICE), now.state);
    /* (without a decided stage there is no match, whatever ended the steps: this game's connection lost, or no set for a match found
     * as Ranked; not while the set goes on to the fight: the scene ends there too) */
    int goes_on = now.state != SET_STEPS_FAILED && (now.phase == RS_FIGHTER || now.phase == RS_PLAY);   /* (FAILED: this game's connection lost meanwhile) */
    int ended = now.state != SET_STEPS_DONE && (now.phase == RS_OVER || now.phase == RS_SEARCH || !goes_on);
    over();
    if (ended) {   /* the set ended during the steps (someone gave up or left, or it is void): no match that doesn't count */
        os_log("[set] stage select: the set ended here: out of the room\n");
        set_leave_last(c, S);
        st32(S + 0x17c, 0xffffffffu);
        return;
    }
    if (now.phase == RS_PLAY && now.state != SET_STEPS_FAILED && rb_other_heard_ago() < 5000) {   /* (never heard: no rollback there) */
        ready_s = S; ready_ms = GetTickCount64(); ready_frame = present_frames();
        st32(S + 0x17c, 0xffffffffu);
        return;
    }
    go_on(c, S);
}

/* the stages: Ranked's, in its order */
HLE_WRAP(7103270ee0) {
    u64 out = c->x[0], lr = c->x[30];
    f_7103270ee0_orig(c);
    if (!ours() || lr != GA(0x710184d720ull)) return;
    u64 b = ld64(out), e = ld64(out + 8), w = b, ids[RS_STAGES] = {0};
    for (u64 p = b; p < e; p += 8) {
        int k = stage_of(ld64(p));
        if (k >= 0) ids[k] = ld64(p);
    }
    for (int k = 0; k < RS_STAGES; k++)
        if (ids[k]) { st64(w, ids[k]); w += 8; }
    os_log("[set] stage list: %d of %d\n", (int)((w - b) / 8), (int)((e - b) / 8));
    if (w > b) st64(out + 8, w);
}

HLE_WRAP(710184f6f0) {
    f_710184f6f0_orig(c);
    if (ours()) set_layout_frame(c);
}

#define CLOCK_FROM GA(0x71074460e8ull)   /* the tick the game's own time counts from */
/* ---- the waiting stage's clock ---------------------------------------------------------------------
 * main+0x15637a0 (stage, at once) -> 1: the time is up. It does its work every 60th call. + 0x188 the start, ns; + 0x190 the
 * time already counted, ns; + 0x198 stopped; + 0x1a1 up. The limit: the session + 0x26a40, ms (20000). Each game counts for
 * itself, but only the host's end counts: it asks that all are ready (main+0x16a2da0 (session, 7, 0)), then tells the
 * others. So once both are ready in a set, the time already counted is put forward and the game's own way ends it.
 * SSBU_SET_WAIT_MS (tests): what is left then (300; 0: the game's own time). */
HLE_WRAP(71015637a0) {
    static int wait = -1;
    u64 obj = c->x[0];
    f_71015637a0_orig(c);
    set_way_stage();
    set_keep_take(0);
    set_corner_stage();
    if (set_corner_heard()) sound_play(c, "se_online_popup");
    if (wait < 0) {
        const char *e = getenv("SSBU_SET_WAIT_MS");
        wait = e && *e ? atoi(e) : 300;
        if (wait < 0) wait = 0;
    }
    if (!wait) return;
    NetSet set;
    if (!set_screen_due() || !net_set_get(&set) || !set.id || set.phase == RS_NONE || set.phase == RS_OVER) return;
    if (ld8(obj + 0x1a1) || ld8(obj + 0x198) || !ld8(obj + 0x1a0)) return;
    u64 top = ld64(SESSION), session = top ? ld64(top + 8) : 0, net = session ? ld64(session + 0x88) : 0;
    if (!net) return;
    Cpu saved = *c;
    u64 mask = ld64(net + 0xa000);
    c->x[0] = net; c->x[1] = 7; c->x[2] = 0;
    rt_call(c, GA(0x71016a2f40ull));
    int ready = (int)(c->x[0] & 1);
    i64 t = (i64)((os_game_tick() - ld64(CLOCK_FROM)) * 10000 / 192) / 1000 * 1000;   /* (ns, as main+0x39c0c80 has it; whole microseconds) */
    *c = saved;
    i64 left = (i64)ld32(net + 0x26a40) - (t - (i64)ld64(obj + 0x188) + (i64)ld64(obj + 0x190)) / 1000000;
    int two = __builtin_popcountll(mask) >= 2;
    if (!two || !ready || left <= wait || left > 600000) return;
    st64(obj + 0x190, ld64(obj + 0x190) + (u64)(left - wait) * 1000000ull);
    os_log("[set] waiting stage: both ready, %lld ms left put to %d\n", (long long)left, wait);
}
