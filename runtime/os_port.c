/* os_port.c - what the Ranked-set sources ask of the runtime (os_port.h), and their hooks */
#include <stdarg.h>
#include "os_port.h"
#include "gfx_options.h"
#include "net_set.h"
#include "set_vote.h"
#include "gpu_set.h"
#include "gpu_set_port.h"
#include "ranked_set.h"
#include "set_way_out.h"
#include "hle_set_select.h"
#include "ranked_board.h"
int hook_install(uint64_t addr, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);   /* fighter_sdk\hook_host.c */
int hook_remove(int id);
const char *hook_error(void);
int rbn_peer_heard_ago_ms(void), rbn_handshake_wanted(void);   /* rb_net.c */
int online_rb_on(void);                                  /* nnonline.c */

int os_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int n = vprintf(fmt, a);
    va_end(a);
    fflush(stdout);
    return n;
}
u64 rt_now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (u64)(t.QuadPart / f.QuadPart) * 1000000000ull + (u64)(t.QuadPart % f.QuadPart) * 1000000000ull / (u64)f.QuadPart;
}
u64 os_game_tick(void) {   /* (the import's own handler, so a fixed clock of a test counts here too; it reads the caller, x30: none) */
    static ImportFn tick;
    Ctx c;
    if (!tick) tick = import_lookup("_ZN2nn2os13GetSystemTickEv");
    if (!tick) return (u64)((double)rt_now_ns() * 0.0192);
    memset(&c, 0, sizeof c);
    tick(&c);
    return c.x[0];
}
double rb_other_heard_ago(void) {
    int ms = rbn_peer_heard_ago_ms();
    return ms < 0 ? 1e12 : ms;
}
u64 os_hash40(const char *s) {
    u32 c = ~0u;
    u64 n = 0;
    for (; s[n]; n++) {
        c ^= (u8)s[n];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return n << 32 | (u32)~c;
}

/* ---- hooks ---- */
static void tramp(Ctx *c, void *user) { ((GuestFn *)user)(c); }
static void orig_tramp(Ctx *c, void *user) { (*(ImportFn *)user)(c); }

u64 rt_hook_function(u64 target, u64 replace) {
    ImportFn *orig = calloc(1, sizeof *orig);            /* (kept: the hook table writes it) */
    char name[48];
    if (!orig || !replace) { free(orig); return 0; }
    if (!hook_install(target, tramp, (void *)(uintptr_t)replace, orig)) {
        os_log("[set] hook at %llx: %s\n", (unsigned long long)target, hook_error());
        free(orig);
        return 0;
    }
    snprintf(name, sizeof name, "os_orig_%llx", (unsigned long long)target);
    return hostfn_closure(name, orig_tramp, orig);
}

/* what ga_check.py reads: each address written out */
#define WRAPS(W) \
    W(GA(0x71023108b0ull), 71023108b0)   /* the match's sequence, just before its set-up */ \
    W(GA(0x7103270ee0ull), 7103270ee0)   /* the stages of a stage select */ \
    W(GA(0x710184f6f0ull), 710184f6f0)   /* its update */ \
    W(GA(0x71015637a0ull), 71015637a0)   /* the waiting stage's clock */ \
    W(GA(0x71033750a0ull), 71033750a0)   /* a script's globals */ \
    W(GA(0x7101b344f0ull), 7101b344f0)   /* the select's big picture */ \
    W(GA(0x7101b33650ull), 7101b33650)   /* its hand */ \
    W(GA(0x71033136a0ull), 71033136a0)   /* the menus' song */ \
    W(GA(0x71033137f0ull), 71033137f0)   /* a song's end */ \
    W(GA(0x7100049ee0ull), 7100049ee0)   /* a layout is built (hle_set_layout.c) */ \
    W(GA(0x7101b2a1f0ull), 7101b2a1f0)   /* the select's own set-up (hle_set_layout.c) */ \
    W(GA(0x71016b9e70ull), 71016b9e70)   /* the session's stage goes to the match (debug_mode.c) */ \
    W(GA(0x7101790100ull), 7101790100)   /* the waiting stage is set up (hle_set_room.c) */ \
    W(GA(0x71006b7ae0ull), 71006b7ae0)   /* a CPU's thinking (hle_set_room.c) */ \
    W(GA(0x7101bc83a0ull), 7101bc83a0)   /* a choice in that stage's menu (hle_set_room.c) */ \
    W(GA(0x71013cdd00ull), 71013cdd00)   /* that menu is made (hle_set_room.c) */ \
    W(GA(0x7100058700ull), 7100058700)   /* a layout is placed (hle_set_panels.c) */ \
    W(GA(0x71032e5e10ull), 71032e5e10)   /* the versus card is made (hle_set_between.c) */ \
    W(GA(0x7103313970ull), 7103313970)   /* may a menu sound be played (hle_set_between.c) */ \
    W(GA(0x7103290ba0ull), 7103290ba0)   /* the popups' table (hle_set_between.c) */ \
    W(GA(0x710147f960ull), 710147f960)   /* "Rematch?" (hle_set_between.c) */ \
    W(GA(0x710147f480ull), 710147f480)   /* its answer (hle_set_between.c) */ \
    W(GA(0x710150e5f0ull), 710150e5f0)   /* the results' step (hle_set_skip.c) */ \
    W(GA(0x71015792f0ull), 71015792f0)   /* does a sudden death follow (hle_set_skip.c) */ \
    W(GA(0x71016aced0ull), 71016aced0)   /* the game's own misconduct check (hle_set_skip.c) */ \
    W(GA(0x7102318d30ull), 7102318d30)   /* the match's sequence, each frame (hle_set_skip.c) */ \
    W(GA(0x71016ad190ull), 71016ad190)   /* the room's words are renewed (hle_set_skip.c) */ \
    \
    /* ---- the tutorial (hle_set_guide.c) ---- */ \
    W(GA(0x7101831c70ull), 7101831c70)   /* a fighter select's update */ \
    \
    /* ---- versus, names, the search's end ---- */ \
    W(GA(0x71037a3ea0ull), 71037a3ea0)   /* a label's text: the fighter select's title ends a search (hle_set_room.c) */ \
    \
    /* ---- the bottom of Ranked's fighter select (hle_set_bottom.c), and its fighter kept after a set (hle_set_keep.c) ---- */ \
    W(GA(0x7101833020ull), 7101833020)   /* a fighter select's end */ \
    W(GA(0x710178c150ull), 710178c150)   /* a select is set up anew: its panels are emptied */ \
    W(GA(0x7102316c00ull), 7102316c00)   /* a match's room is left */ \
    W(GA(0x7101846880ull), 7101846880)   /* a fighter select starts */
#define DECLARED(at, a) GuestFn hle_wrap_##a; extern ImportFn f_##a##_orig;
WRAPS(DECLARED)
#undef DECLARED
#define ONE(at, a) + 1
enum { WRAPS_N = 0 WRAPS(ONE) };
#undef ONE

/* The pages, and the time limits between two games, run from the Vulkan pass alone (nvn_vk_ovl.c). Why they would not: then no sets, or a
 * player could stand there without pads. NULL: they do. (nvn_gl.c's own rule for the back end, also where the game began again with OpenGL) */
static const char *no_pages(void) {
#ifdef _WIN32
    const char *e = getenv("SSBU_RENDERER");
    if (e && e[0] ? strcmp(e, "vk") : gfx_options()->renderer) return "the OpenGL renderer draws no pages";
#endif
    const char *t = getenv("SSBU_SET_PAGE_TEST");
    return t && !strcmp(t, "1") ? "SSBU_SET_PAGE_TEST=1 draws its own page in place of theirs" : NULL;
}

static volatile LONG hooked;
int os_sets_hooked(void) { return (int)hooked; }
static DWORD WINAPI wraps_in(LPVOID arg) {   /* (as competitive.c's comp_wait: the game's build is known once main.elf is read, the hook table answers a little later) */
    static struct { u64 at; GuestFn *body; ImportFn *orig; int id; } w[WRAPS_N];
    int n = 0, in = 0;
    (void)arg;
    for (int i = 0; i < 6000 && g_game_build < 0; i++) Sleep(10);
    if (g_game_build < 0) { os_log("[set] main.elf was not read in time: no Ranked sets\n"); goto none; }
    if (!ranked_sets_on()) return 0;
    if (g_game_build != GAME_13_0_5) { os_log("[set] Ranked sets are for version 13.0.5 of the game: none here\n"); goto none; }   /* (the offsets in its objects were read there) */
    if (!online_rb_on() || !rbn_handshake_wanted()) { os_log("[set] online rollback is off: no Ranked sets\n"); goto none; }
    if (no_pages()) { os_log("[set] %s: no Ranked sets\n", no_pages()); goto none; }
#define LISTED(address, a) w[n].at = address; w[n].body = hle_wrap_##a; w[n].orig = &f_##a##_orig; n++;
    WRAPS(LISTED)
#undef LISTED
    for (int i = 0; i < n; i++)   /* (a fingerprint that says another function is there: none of it. -1, no fingerprint yet, is let through) */
        if (ga_code_check(w[i].at) == 0) { os_log("[set] the code at %llx is not what a hook expects: no Ranked sets\n", (unsigned long long)w[i].at); goto none; }
    for (int i = 0; i < 3000 && !(w[0].id = hook_install(w[0].at, tramp, (void *)w[0].body, w[0].orig)); i++) Sleep(10);
    for (in = w[0].id != 0; in && in < n; in++)
        if (!(w[in].id = hook_install(w[in].at, tramp, (void *)w[in].body, w[in].orig))) break;
    if (in == n) {
        InterlockedExchange(&hooked, 1);
        net_sets_rollback(1);
        os_log("[set] Ranked sets: ON, %d hooks\n", n);
        return 0;
    }
    os_log("[set] hook %d of %d, at %llx, is not in (%s): all are taken out, no Ranked sets\n", in + 1, n, (unsigned long long)w[in].at, hook_error());
    while (in-- > 0) hook_remove(w[in].id);
none:
    if (ranked_sets_on()) { InterlockedExchange(&hooked, -1); net_sets_rollback(0); }   /* (the lobby is not told that this game plays sets) */
    return 0;
}
__attribute__((constructor)) static void wraps_start(void) {
    net_sets_wait();   /* (with the switch on, the lobby is joined once it is known whether this game can play sets) */
    HANDLE h = CreateThread(NULL, 0, wraps_in, NULL, 0, NULL);
    if (h) CloseHandle(h);
    else { InterlockedExchange(&hooked, -1); net_sets_rollback(0); }
}

/* ---- a set's fight whose other player isn't heard ---- */
enum { WAITS_MS = 1000, SHOWN_MS = 16 };
int nnhid_look(uint64_t *b, int st[4]);                  /* nnhid.c: what this player holds now, without a poll */
void os_fight_waits(long long silent_ms, int stands) {
    static int said;
    static u64 shown;
    if (os_sets_hooked() <= 0) return;
    int waits = silent_ms >= WAITS_MS;
    set_fight_waits(waits);
    if (waits != said) os_log(waits ? "[set] the fight waits for the other player: no pads for %lld ms\n" : "[set] the wait for the other player is over\n", silent_ms);
    said = waits;
    if (!waits || !stands || rt_now_ns() - shown < SHOWN_MS * 1000000ull) return;
    shown = rt_now_ns();
    uint64_t b;
    int st[4];
    if (set_tell_up() && nnhid_look(&b, st)) set_tell_pad(0, (unsigned long long *)&b, &st[0], &st[1]);   /* (0: scripts or XInput, not to be had without a poll: OK is taken once the fight goes on by itself) */
    gfx_present_again();
}
int os_fight_left(void) {   /* the player was told that the connection is gone, and pressed OK; or the lobby ended the set because they left it */
    NetSet s;
    return os_sets_hooked() > 0 && (set_tell_leaves() || (net_set_get(&s) && s.id && s.phase == RS_OVER && s.why == RS_WHY_THEY_LEFT));
}

/* ---- pads ---- */
/* Ranked's fighter select has one player, whose hand is port 1's for good. So from there on, through the whole search and its sets, port 1 is
 * built of every controller here, as in an online match (nnhid.c pad_any_merge): whichever is used. Over with another fighter select, or
 * with the online modes. */
static volatile LONG pads_any;
void os_pads_select(int ranked) {
    if (InterlockedExchange(&pads_any, ranked) != ranked) os_log("[set] pads: %s\n", ranked ? "Ranked's fighter select: any controller is this player's" : "another fighter select: the controllers are the players they were");
}
int os_pads_any(void) { return pads_any && os_sets_hooked() > 0 && ld32(GA(0x71053040f0ull)) >> 24 == 7; }
void os_pads(u32 id, u64 *buttons, int *lx, int *ly, int *rx, int *ry, unsigned *lt, unsigned *rt) {
    enum { B_A, B_B, B_PLUS = 10 };
    int away;
    static u64 kept;   /* what was held as the strikes' own screen went: not the game's until it is let go */
    if (id || os_sets_hooked() <= 0) return;
#define STILL (*lx = *ly = *rx = *ry = 0, *lt = *rt = 0)
    set_screen_pad(*buttons, *lx, *ly);
    if (set_screen_up()) { kept = *buttons; *buttons = 0; STILL; return; }   /* (nothing of it reaches the game, so nothing the rollback sends or a replay keeps) */
    kept &= *buttons;
    *buttons &= ~kept;
    if (set_tell_pad(id, (unsigned long long *)buttons, lx, ly)) STILL;
    set_vote_pad(id, buttons, lx, ly);
    if (set_menu_holds(id)) STILL;
    if (set_given_up(&away, buttons)) { STILL; *lx = away; return; }
    set_slices_pad(id, buttons, lx, ly);
    set_banner_pad(id, (unsigned long long *)buttons);
    if (set_between_held()) { *buttons = 0; STILL; }
    if (set_cover_presses()) *buttons |= 1ull << B_A;   /* (black over the results of a set that was called off) */

    /* ---- the tutorial over Ranked's fighter select (hle_set_guide.c) ---- */
    if (set_guide_pad(id, (unsigned long long *)buttons, lx, ly)) STILL;

    /* ---- the leaderboard over the same select (hle_ranked_board.c) ---- */
    if (ranked_board_pad(id, (unsigned long long *)buttons, lx, ly)) STILL;

#undef STILL
    switch (set_way_press()) {
        case WAY_PLUS: *buttons = 1ull << B_PLUS; break;
        case WAY_A: *buttons = 1ull << B_A; break;
        case WAY_B: *buttons = 1ull << B_B; break;
        case WAY_UP: *ly = 32767; break;
        case WAY_RIGHT: *lx = 32767; break;
    }
}
