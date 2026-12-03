/* The game's online penalty is off: no temporary ban ("unsporting behaviour or disconnected ... temporarily banned"), whatever
 * happened in an Online match (port of OpenSmash f2762c4 / 86f10e7, its #709 #686 #640).
 *
 * THE GAME'S PENALTY (13.0.4 addresses; 13.0.5 in hostrt.c g_code_13_0_5, all three at -0x1a0, checked on both main.elf files):
 *   - the online manager, GA(0x71052c3c58ull) -> +8 (13.0.5: main+0x52c4c58, data one page later); its penalty object P = manager
 *     + 0xa8 (online_penalty.h: 100 records {i64 network time, u8 kind} from P + 0xd30, the newest first);
 *   - the record writer, 13.0.4 main+0x1705310 (13.0.5 main+0x1705170) (P, kind, replace the newest): drops the expired records,
 *     writes the new one, sorts the list. Every Online match adds a provisional kind 6 ("disconnected") at its start; the result
 *     phase (main+0x16acd80) replaces it with the match's verdict (0 = clean, no record) - when a match ends otherwise (a player
 *     who left, a disconnection, a match cut short) the record stays;
 *   - the ban check, main+0x1705d80 (13.0.5 main+0x1705be0, OpenSmash's signature 16 words sha256 48d077dac9b83857)
 *     (manager + 0xa0) -> 1 banned: the records counted by kind against the game's limits (its online parameters 0x835..),
 *     then "now" against the ban's end; six callers, all in the online menus (Quickplay, Battle Arenas);
 *   - the ban's end, main+0x1705f00 (13.0.5 main+0x1705d60, signature bceb56e125fe8cf1): the newest record's time plus the
 *     minutes its kinds weigh; the ban message's popup shows it minus now.
 * Arena plays the game's own Online Quickplay (nnonline.c, since 0.2.51) with the PC's real clock, so the ban runs out after
 * its minutes - but one match that did not end cleanly can ban a player for 30 minutes and more.
 *
 * WHAT THIS FILE DOES (default): three hooks, installed once at start (boot.c, after the game's constructors; hook_host.c):
 *   - the ban check answers 0, "not banned", and empties the list;
 *   - the ban's end answers 0 (what an empty list gives);
 *   - the record writer runs as the game has it (its result, and whatever it does with the list, unchanged), then the list is
 *     emptied: a record never stays - the one of a match's start, the verdict at its end, any other.
 *   A record dropped is logged: "[net] penalty: 1 record dropped (a new record): kind 6 x1 - the online ban is off, no ban".
 * No cost per frame: only the game's own calls of these three functions (match start / end, the online menus) reach the hooks.
 * Rollback: the list is not part of the rollback's checksum (rb_net.c: fighter lines and pads); a fight frame that wrote a record
 * (the game's own code) has it dropped in the same call, in each pass alike, and the snapshot ring saves the emptied list as any
 * other written memory.
 * SSBU_NET_PENALTY=game: the game's own penalty, nothing hooked (as 0.2.81 and older). SSBU_NET_PENALTY_LOG=0: no log lines.
 * SSBU_NET_PENALTY_TEST=<n>[,<frames>[,<kind>]] (tests only): n records added with the game's own writer once <frames> steps of
 * the scene manager have run with the online manager there, then the game's own check and ban's end (its code) and the ones the
 * game's callers reach are asked and logged ("[net] penalty test: ...").
 * 13.0.2: its table entries were not checked on a 13.0.2 dump; each hooked function's fingerprint is checked first
 * (hostrt.c ga_code_check) and on any difference nothing is hooked (the game's own penalty, said in the log). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "hostrt.h"
#include "online_penalty.h"

int hook_install(uint64_t addr, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);      /* fighter_sdk\hook_host.c */
const char *hook_error(void);

static ImportFn g_pen_add_orig, g_pen_check_orig, g_pen_end_orig, g_pen_scene_orig;
static int g_pen_off;                   /* 1: the hooks are on (the ban off) */
static int g_pen_log = 1;
static PenTest g_pen_test;

static uint64_t pen_r64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static uint64_t pen_mgr(void) {         /* the online manager's object (+0xa0 the penalty's, +0xa8 P), 0 before it is made */
    uint64_t g = pen_r64(GA(0x71052c3c58ull));
    return g ? pen_r64(g + 8) : 0;
}
static int pen_drop(uint64_t p, const char *where) {
    if (!p) return 0;
    int by[16];
    int n = pen_list_clear((volatile uint8_t *)(uintptr_t)(p + PEN_LIST), by);
    if (n && g_pen_log) {
        char s[200]; pen_kinds_text(s, sizeof s, by);
        printf("[net] penalty: %d record%s dropped (%s):%s - the online ban is off, no ban\n", n, n == 1 ? "" : "s", where, s); fflush(stdout);
    }
    return n;
}

/* the record writer (P, kind, replace): the game's own, then the list emptied; x0 (its answer) kept */
static void pen_add_hook(Ctx *c, void *user) {
    (void)user;
    uint64_t p = c->x[0];
    g_pen_add_orig(c);
    pen_drop(p, "a new record");
}
/* the ban check (manager + 0xa0) -> 0: not banned; the list emptied as well (a record from before the hooks, if any) */
static void pen_check_hook(Ctx *c, void *user) {
    (void)user;
    uint64_t x0 = c->x[0], p = x0 ? pen_r64(x0 + 8) : 0;
    pen_drop(p, "the game's ban check");
    static long asked;
    if (++asked <= 3 && g_pen_log) { printf("[net] penalty: the game asked whether this player is banned: no (the online ban is off; %ld so far)\n", asked); fflush(stdout); }
    c->x[0] = 0;
}
/* the ban's end -> 0 */
static void pen_end_hook(Ctx *c, void *user) { (void)user; c->x[0] = 0; }

/* (SSBU_NET_PENALTY_TEST) at a step of the scene manager, on the game's main thread */
static void pen_call(Ctx *c, ImportFn orig, uint64_t addr) { if (orig) orig(c); else call_guest(c, addr); }
static void pen_test_run(Ctx *c) {
    static long steps;
    uint64_t x = pen_mgr(), p = x ? pen_r64(x + 0xa8) : 0;
    if (!x || !p || ++steps < g_pen_test.frames) return;
    int want = g_pen_test.n, added = 0;
    g_pen_test.n = 0;   /* (once) */
    volatile uint8_t *list = (volatile uint8_t *)(uintptr_t)(p + PEN_LIST);
    Ctx keep = *c;
    for (int i = 0; i < want; i++) {     /* the game's own writer (its original: the records stay for the checks below) */
        c->x[0] = p; c->x[1] = g_pen_test.kind; c->x[2] = 0;
        pen_call(c, g_pen_add_orig, GA(0x7101705310ull));
        added += (int)(c->x[0] & 1);
        *c = keep;
    }
    int in_list = pen_list_count(list);
    uint64_t t0 = pen_r64(p + PEN_LIST);
    c->x[0] = x + 0xa0; pen_call(c, g_pen_check_orig, GA(0x7101705d80ull)); unsigned game_banned = (unsigned)(c->x[0] & 1); *c = keep;
    c->x[0] = x + 0xa0; pen_call(c, g_pen_end_orig, GA(0x7101705f00ull)); long long game_end = (long long)c->x[0]; *c = keep;
    printf("[net] penalty test: %d kind %u records added (%d said done) at scene step %ld, %d in the list; the game's own check (its code): %s, "
           "ban's end %lld (%lld minutes after the newest record, at %llu)\n", want, g_pen_test.kind, added, steps, in_list, game_banned ? "BANNED" : "not banned",
           game_end, t0 ? (game_end - (long long)t0) / 60 : 0, (unsigned long long)t0);
    fflush(stdout);
    c->x[0] = x + 0xa0; call_guest(c, GA(0x7101705d80ull)); unsigned banned = (unsigned)(c->x[0] & 1); *c = keep;      /* (as the game's callers reach them) */
    c->x[0] = x + 0xa0; call_guest(c, GA(0x7101705f00ull)); long long end = (long long)c->x[0]; *c = keep;
    printf("[net] penalty test: Arena's check (%s): %s, ban's end %lld, %d records left in the list\n",
           g_pen_off ? "the ban off" : "SSBU_NET_PENALTY=game", banned ? "BANNED" : "not banned", end, pen_list_count(list));
    fflush(stdout);
}
static void pen_scene_hook(Ctx *c, void *user) {
    (void)user;
    if (g_pen_test.n > 0) pen_test_run(c);
    g_pen_scene_orig(c);
}

void online_penalty_init(void) {                        /* boot.c, after the game's static constructors */
    g_pen_log = pen_log_on(getenv("SSBU_NET_PENALTY_LOG"));
    g_pen_test = pen_test_parse(getenv("SSBU_NET_PENALTY_TEST"));
    const char *mode = getenv("SSBU_NET_PENALTY");
    if (pen_mode_game(mode)) {
        printf("[net] penalty: the game's own online penalty and its temporary bans (SSBU_NET_PENALTY=game)\n");
    } else {
        int k1 = ga_code_check(GA(0x7101705d80ull)), k2 = ga_code_check(GA(0x7101705f00ull)), k3 = ga_code_check(GA(0x7101705310ull));
        if (k1 != 1 || k2 != 1 || k3 != 1) {
            printf("[net] penalty: the game's penalty code is not the one this build knows on %s (code checks %d %d %d): the game's own penalty "
                   "is left as it is\n", game_build_name(), k1, k2, k3);
        } else {
            int a = hook_install(GA(0x7101705d80ull), pen_check_hook, NULL, &g_pen_check_orig);
            int b = a ? hook_install(GA(0x7101705f00ull), pen_end_hook, NULL, &g_pen_end_orig) : 0;
            int w = b ? hook_install(GA(0x7101705310ull), pen_add_hook, NULL, &g_pen_add_orig) : 0;
            g_pen_off = a && b && w;
            if (g_pen_off) printf("[net] penalty: the game's online ban is off: no player is ever banned, its records are dropped "
                                  "(SSBU_NET_PENALTY=game: the game's own; hooks %d %d %d, %s)\n", a, b, w, game_build_name());
            else printf("[net] penalty: hook FAILED (%d %d %d: %s): the game's own penalty for what was not hooked\n", a, b, w, hook_error());
        }
    }
    if (g_pen_test.n > 0) {
        int s = hook_install(GA(0x710235cbf0ull), pen_scene_hook, NULL, &g_pen_scene_orig);
        printf("[net] penalty test (SSBU_NET_PENALTY_TEST): %d kind %u records after %ld scene steps: hook %d\n", g_pen_test.n, g_pen_test.kind, g_pen_test.frames, s);
    }
    fflush(stdout);
}
