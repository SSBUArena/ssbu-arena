/* ranked_rule.c - (0.2.78) SSBU_RANKED_RULE_FORCE (default 1; 0 = as 0.2.77): every ranked match of SSBU Arena plays ONE fixed rule,
 * whatever the rule sets of the two players' saves, and each game tells the lobby a hash of the rule it really played.
 * Contains nothing of the game: the image (ranked_rule.h) is SSBU Arena's choice of values; the addresses are the rule copies and
 * the match block the other files use already (competitive.c k_rules, debug_mode.c MELEE_INFO).
 *
 * Why (save_research/SAVE_FORMAT.txt 7.1): up to 0.2.77 the runtime forced only part of the rule (style, time, stocks, item
 * frequency, hazards, stage, FS meter, morph, pause); launch rate, the item list, team attack, the stage selection mode and the
 * fields not understood yet came from a save: in the game's own Online mode from the host's Quickplay preferred rules, in the
 * classic matchmaking (the fallback when the game server does not answer) from each player's OWN last rule set, so the two games
 * could even simulate different fights.
 *
 * What: while a ranked match is on (the Arena menu's Online Ranked tile: competitive.c comp_quick_begin for the classic path, the
 * game's own Online mode for the native one, and its match set-up debug_mode.c SSBU_ONLINE_RULES), the whole settings block
 * (+ 0x50 .. + 0x87) of the three rule copies holds RR_IMAGE: written at once, kept every 2 ms by competitive.c's thread (a copy
 * that differs is written again), once more right before the battle builder (comp_battle). + 0x40 .. + 0x4f are never touched
 * (+ 0x4b: the stage-select byte the Arena flow sets). The player's own blocks are saved at the first write and put back at the
 * main menu. Rooms and local / friendly fights are NOT forced (only the FS meter / item switch / hazards / morph / pause clears of
 * competitive.c apply there, as before). Both games of a match write the same image, so both simulate the same rule; a 0.2.77 and
 * a 0.2.78 game never meet (another game code: the lobby pairs only equal codes).
 * (0.2.84: see ranked_queue_enter at the end: the Quickplay preferred rules ARE now set at the queue entry.) Before: the Quickplay preferred rules (save 0x3c5e20, memory 0x7105305970) were NOT written: their bytes are not mapped yet (LOW) and they
 * only make the gathering's search key; rb_nex pairs two Arena games whatever the key, and the rule played is the image anyway.
 *
 * The hash: at the rollback match's start (rb_rollback.c, the base state, read only) ranked_rule_match_start reads the three copies
 * and the match block's rule header back, hashes them (ranked_rule.h rr_hash) and logs one line ("[ranked rule] match start: ...");
 * online_elo.c appends it to the RESULT it sends the lobby ("RH" block); arena-server rb_ranked.c compares it with the official one
 * and the other game's (ranked_rule_check = off | log | void). */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "ranked_rule.h"
#include "hle_set_select.h"                            /* (Ranked sets) ranked_sets_on, set_match; gpu_set.h: */
void set_search_on(int on), set_menu_up(void);

static uint64_t rr_copy(int i) { return i == 0 ? GA(0x710530454cull) : i == 1 ? GA(0x7105309924ull) : GA(0x710530f49cull); }      /* (competitive.c k_rules) */
#define RR_MB  GA(0x71052c41b0ull)          /* the match block (debug_mode.c MELEE_INFO) */
#define RR_HAZ_SWITCH GA(0x7105309985ull)   /* the hazards switch (debug_mode.c, competitive.c) */
#define RR_SEQ GA(0x71053040f0ull)          /* the current sequence (competitive.c CURRENT_SEQUENCE) */

int ranked_rule_force_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RANKED_RULE_FORCE"); v = !(e && e[0] == '0'); } return v; }

static volatile LONG g_rr_active;           /* 1 = a ranked match flow: the image is kept on the copies */
static volatile LONG g_rr_classic;          /* 1 = the classic matchmaking path (competitive.c g_quick) */
static uint8_t g_rr_img[RR_LEN];            /* the image written (RR_IMAGE, or with a test's kind / time) */
static uint8_t g_rr_base[RR_LEN];           /* (Ranked sets) the same without a set's stocks and time */
static uint8_t g_rr_saved[3][RR_LEN]; static volatile LONG g_rr_have;      /* the player's own blocks */
static volatile LONG g_rr_writes;           /* copies written again by the keeper (for the log) */
static SRWLOCK g_rr_lock = SRWLOCK_INIT;
static void rq_prefs_keep(void), rq_prefs_back(void);      /* (0.2.84 rules at queue, below) */

int ranked_rule_active(void) { return g_rr_active != 0; }
/* (TEST ONLY) SSBU_RANKED_RULE_TEST=1: every fight is taken as a ranked one (the image kept from the start, never ended; the hash taken at
 * every rollback match's start), so a plain test pair (direct host / join, no lobby) checks the forcing and the hash on both games */
static int rr_test(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RANKED_RULE_TEST"); v = e && e[0] == '1'; } return v; }
/* (Ranked sets, under g_rr_lock) while a set's game is on, its stocks and time are the ranked rule (a drawn game is played again with
 * other ones). Without the switch nothing changes */
static void rr_follow_set(void) {
    SetMatch s;
    if (!ranked_sets_on()) return;
    uint8_t img[RR_LEN]; memcpy(img, g_rr_base, RR_LEN);
    if (set_match(&s)) rr_set_block(img, s.stocks, s.seconds);
    if (!memcmp(img, g_rr_img, RR_LEN)) return;
    memcpy(g_rr_img, img, RR_LEN);
    printf("[ranked rule] the set's game: %u stocks, %u s\n", img[RR_STOCK], (unsigned)(img[RR_TIME] | img[RR_TIME + 1] << 8)); fflush(stdout);
}
/* the hash a ranked match must have: the official rule's, or while a set's game is on that game's */
static uint32_t rr_wanted_hash(void) {
    SetMatch s; RrPlayed p;
    if (!ranked_sets_on() || !set_match(&s)) return rr_official_hash();
    memset(&p, 0, sizeof p); rr_set(&p, s.stocks, s.seconds);
    return rr_hash(&p);
}
static void rr_write_all(void) {
    rr_follow_set();
    for (int i = 0; i < 3; i++) {
        volatile uint8_t *r = (volatile uint8_t *)(uintptr_t)(rr_copy(i) + RR_OFF);
        for (int k = 0; k < RR_LEN; k++) if (r[k] != g_rr_img[k]) { r[k] = g_rr_img[k]; }
    }
}
/* a ranked match flow starts (or its set-up runs again): the player's own blocks saved the first time, the image written now.
 * kind / time_s: a test's values (competitive.c SSBU_QUICK_RULE_KIND / _TIME), < 0 = the official ones */
void ranked_rule_begin(const char *why, int classic, int kind, int time_s) {
    if (!ranked_rule_force_on()) return;
    AcquireSRWLockExclusive(&g_rr_lock);
    int first = !g_rr_active;
    if (first) {
        rr_image(g_rr_img, kind, time_s); memcpy(g_rr_base, g_rr_img, RR_LEN);
        if (!g_rr_have) { for (int i = 0; i < 3; i++) memcpy(g_rr_saved[i], (const void *)(uintptr_t)(rr_copy(i) + RR_OFF), RR_LEN); InterlockedExchange(&g_rr_have, 1); }
        InterlockedExchange(&g_rr_classic, classic);
        InterlockedExchange(&g_rr_writes, 0);
        InterlockedExchange(&g_rr_active, 1);
    }
    rr_write_all();
    ReleaseSRWLockExclusive(&g_rr_lock);
    if (first) {
        char own[200], img[200]; rr_describe(g_rr_saved[1], own, sizeof own); rr_describe(g_rr_img, img, sizeof img);
        int d = rr_first_diff(g_rr_saved[1], g_rr_img);
        printf("[ranked rule] %s: the ranked rule on the three rule copies (SSBU_RANKED_RULE_FORCE): %s%s; the player's own (copy 1): %s (first difference at + 0x%x)\n",
               why, img, memcmp(g_rr_img, RR_IMAGE, RR_LEN) ? " (TEST: not the official image)" : "", own, d < 0 ? 0 : RR_OFF + d);
        fflush(stdout);
    }
}
/* the image kept (competitive.c's 2 ms thread, comp_battle): a copy that differs is written again */
void ranked_rule_keep(void) {
    if (!g_rr_active) return;
    AcquireSRWLockExclusive(&g_rr_lock);
    if (g_rr_active) rr_follow_set();
    if (g_rr_active)
        for (int i = 0; i < 3; i++)
            if (memcmp((const void *)(uintptr_t)(rr_copy(i) + RR_OFF), g_rr_img, RR_LEN)) {
                memcpy((void *)(uintptr_t)(rr_copy(i) + RR_OFF), g_rr_img, RR_LEN);
                if (InterlockedIncrement(&g_rr_writes) <= 8) { printf("[ranked rule] rule copy %d was changed (by the game or a ruleset): the ranked rule written again\n", i); fflush(stdout); }
            }
    if (g_rr_active) rq_prefs_keep();         /* (0.2.84 rules at queue) */
    ReleaseSRWLockExclusive(&g_rr_lock);
}
/* the player's own rule back (the main menu) */
void ranked_rule_end(const char *why) {
    if (!InterlockedExchange(&g_rr_active, 0)) return;
    AcquireSRWLockExclusive(&g_rr_lock);
    if (g_rr_have) for (int i = 0; i < 3; i++) memcpy((void *)(uintptr_t)(rr_copy(i) + RR_OFF), g_rr_saved[i], RR_LEN);
    InterlockedExchange(&g_rr_have, 0);
    rq_prefs_back();                          /* (0.2.84 rules at queue) the player's Quickplay preferred rules */
    ReleaseSRWLockExclusive(&g_rr_lock);
    printf("[ranked rule] %s: the player's own rule back on the three rule copies (%ld rewrites while the ranked rule was on)\n", why, (long)g_rr_writes);
    fflush(stdout);
}
/* competitive.c comp_keep, every 2 ms: the flow ends at the main menu (the native Online mode has no other end the runtime sees) */
void ranked_rule_tick(void) {
    if (rr_test()) { if (!g_rr_active) ranked_rule_begin("TEST (SSBU_RANKED_RULE_TEST): every fight", 0, -1, -1); else ranked_rule_keep(); return; }
    if (!g_rr_active) return;
    if ((*(volatile uint32_t *)(uintptr_t)RR_SEQ >> 24) == 0x01) { ranked_rule_end("back at the main menu"); if (ranked_sets_on()) { set_search_on(0); set_menu_up(); } return; }
    ranked_rule_keep();
}

/* ---- (0.2.84) the stage's own hazards flag: the stage block's + 0x10 (match block + 0x430), set to 0 in a ranked fight by
 * debug_mode.c hs_apply after the host's stage block (the game's Online match does not run the stage set-up 0x710178ab60, which
 * writes it in other flows). Read after that: in the hash (RR_VERSION 2) and in the prep check's rules group (rb_net.c). */
int ranked_rule_stage_hazards(void) { return *(volatile uint8_t *)(uintptr_t)(RR_MB + 0x430); }
/* the rule as the game holds it now (read only) */
static void rr_read(RrPlayed *p) {
    memset(p, 0, sizeof *p);
    for (int i = 0; i < 3; i++) memcpy(p->copy[i], (const void *)(uintptr_t)(rr_copy(i) + RR_OFF), RR_LEN);
    p->mb_kind = *(volatile uint8_t *)(uintptr_t)(RR_MB + 5);
    p->mb_time = *(volatile uint32_t *)(uintptr_t)(RR_MB + 0x48); p->mb_stock = *(volatile uint32_t *)(uintptr_t)(RR_MB + 0x4c); p->mb_items = *(volatile uint32_t *)(uintptr_t)(RR_MB + 0x54);
    p->hazards = *(volatile uint8_t *)(uintptr_t)RR_HAZ_SWITCH;
    p->stage_haz = *(volatile uint8_t *)(uintptr_t)(RR_MB + 0x430);
}
/* (0.2.84) rb_net.c prep check: the hash of the rule this game holds now; 1 = the official one */
int ranked_rule_now(uint32_t *hash) { RrPlayed p; rr_read(&p); *hash = rr_hash(&p); return *hash == rr_wanted_hash(); }

/* ---- the hash of the rule played (rb_rollback.c: the rollback match's base state, main thread, read only) */
static volatile LONG g_rr_hash_have; static volatile LONG g_rr_hash; static volatile LONG g_rr_hash_flags;
void ranked_rule_match_start(void) {
    int comp_quickplay(void), rbn_online_rb(void);
    InterlockedExchange(&g_rr_hash_have, 0);
    if (!comp_quickplay() && !rbn_online_rb() && !rr_test()) return;          /* (rooms and local fights: not ranked) */
    RrPlayed p; rr_read(&p);
    uint32_t h = rr_hash(&p), off = rr_wanted_hash();
    int forced = g_rr_active != 0, classic = comp_quickplay() != 0;
    InterlockedExchange(&g_rr_hash, (LONG)h); InterlockedExchange(&g_rr_hash_flags, (forced ? 1 : 0) | (classic ? 2 : 0)); InterlockedExchange(&g_rr_hash_have, 1);
    char t[220]; rr_describe(p.copy[1], t, sizeof t);
    int same01 = !memcmp(p.copy[0], p.copy[1], RR_LEN), same12 = !memcmp(p.copy[1], p.copy[2], RR_LEN), d = rr_first_diff(p.copy[1], RR_IMAGE);
    printf("[ranked rule] match start (%s): rule hash %08x, the official %08x: %s; ranked rule %s; copy 1: %s%s; match block: kind %u, time %u frames, %u stocks, items %u; hazards switch %u; the stage's hazards (match block + 0x430) %u\n",
           classic ? "classic matchmaking" : "the game's Online match", h, off, h == off ? "the official rule" : "NOT the official rule",
           forced ? "forced (SSBU_RANKED_RULE_FORCE)" : "NOT forced", t, same01 && same12 ? "" : " (the three copies differ)",
           p.mb_kind, p.mb_time, p.mb_stock, p.mb_items, p.hazards, p.stage_haz);
    if (h != off && d >= 0) printf("[ranked rule] match start: copy 1 differs from the official rule first at + 0x%x (%u, official %u)\n", RR_OFF + d, p.copy[1][d], RR_IMAGE[d]);
    fflush(stdout);
}
/* online_elo.c: the hash of this match's start for its RESULT; 0 = none (not taken) */
int ranked_rule_last(uint32_t *hash, uint8_t *flags) {
    if (!g_rr_hash_have) return 0;
    *hash = (uint32_t)g_rr_hash; *flags = (uint8_t)g_rr_hash_flags;
    return 1;
}

/* ---- (0.2.84, SSBU_RANKED_RULES_AT_QUEUE, default 1; 0 = as before) the rules aligned when the player ENTERS the ranked search, before
 * any matchmaking, and their hash told the lobby (net_relay.c RULES, arena-server rb_lobby.c ranked_rule_check).
 * Every source the game's Online mode builds a ranked match from, in memory only:
 *  - the three rule copies (settings block + 0x50 .. + 0x87, hazards switch + 0x61, morph + 0x63 included): ranked_rule_begin, done by
 *    the caller right before (competitive.c), kept every 2 ms by ranked_rule_keep;
 *  - the Quickplay preferred rules, memory 0x7105305970 (10 bytes, loaded from the save's 0x3c5e20 at the start): + 0 the "use my
 *    preferred rules" switch (mnu_anyone_rule_set_help_on / _off), + 1 .. + 6 small enums, + 8 u16 stage forms (& 0x31e). With + 0
 *    = 0 the game packs NO byte of them into the gathering's search key (0x7101696674: key 0x10000, the default) and the set-up reader
 *    0x710168aeb4 takes its fixed values: the host's gathering is the same for every Arena player, whatever save he brings (an
 *    OpenSmash save with "1 on 1, items on, hazards ..." preferences included). Written: the game's own default image (the base save's
 *    00 02 01 02 02 02 01 00 / 0x21e, also what the Quickplay rule screen 0x7101ca3cd4 builds for an empty entry). The enums' meaning
 *    is not mapped (save_research/SAVE_FORMAT.txt 3: LOW), so no "Arena" value of them is invented: the switch off makes them unused.
 * The player's own bytes are saved at the first write and put back with his rule copies (ranked_rule_end, the main menu). The game
 * copies the in-memory preferences into its save buffer when it writes its online section (0x71023717c8); if that happened during
 * the ranked flow, the buffer's copy (save offset 0x3c5e20) gets the player's bytes back too, and the next save the game commits writes
 * them to the disk again: his preferences are never kept changed. */
#define RR_PREFS GA(0x7105305970ull)
#define RR_PREFS_LEN 10
static const uint8_t RR_PREFS_IMG[RR_PREFS_LEN] = {0x00, 0x02, 0x01, 0x02, 0x02, 0x02, 0x01, 0x00, 0x1e, 0x02};
static uint8_t g_rq_saved[RR_PREFS_LEN]; static volatile LONG g_rq_have, g_rq_rewrites;
int ranked_rules_at_queue_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RANKED_RULES_AT_QUEUE"); v = !(e && e[0] == '0'); } return v; }
static int rr_mapped(uint64_t a, size_t n) {
    MEMORY_BASIC_INFORMATION mi;
    if (!a || !VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT || !(mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))) return 0;
    return a + n <= (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
}
static uint8_t *rr_save_prefs(void) {      /* the save buffer's copy: [[0x7105313508]] + 0x3c5e20 (SAVE_FORMAT.txt 1); NULL if not mapped */
    uint64_t a = GA(0x7105313508ull);
    if (!rr_mapped(a, 8)) return NULL;
    uint64_t p = *(volatile uint64_t *)(uintptr_t)a; if (!rr_mapped(p, 8)) return NULL;
    uint64_t b = *(volatile uint64_t *)(uintptr_t)p; if (!rr_mapped(b + 0x3c5e20, RR_PREFS_LEN)) return NULL;
    return (uint8_t *)(uintptr_t)(b + 0x3c5e20);
}
static void rr_hex(const uint8_t *b, char *out) { for (int k = 0; k < RR_PREFS_LEN; k++) sprintf(out + 3 * k, "%02x%s", b[k], k + 1 < RR_PREFS_LEN ? " " : ""); }
static void rq_prefs_keep(void) {          /* (ranked_rule_keep, under g_rr_lock) */
    if (!g_rq_have) return;
    volatile uint8_t *m = (volatile uint8_t *)(uintptr_t)RR_PREFS;
    for (int k = 0; k < RR_PREFS_LEN; k++) if (m[k] != RR_PREFS_IMG[k]) {
        /* the game wrote them: its Online scene loads the save's preferences AFTER the queue entry (run qa1: + 7 was still the
         * memory's 0xff at the entry). What it wrote is the player's own: kept for ranked_rule_end, then the image again. */
        uint8_t got[RR_PREFS_LEN]; for (int j = 0; j < RR_PREFS_LEN; j++) got[j] = m[j];
        memcpy(g_rq_saved, got, RR_PREFS_LEN);
        for (int j = 0; j < RR_PREFS_LEN; j++) m[j] = RR_PREFS_IMG[j];
        if (InterlockedIncrement(&g_rq_rewrites) <= 4) { char h[40]; rr_hex(got, h); printf("[ranked rule] the Quickplay preferred rules were changed by the game (%s, the save's: kept as the player's own): the ranked ones written again\n", h); fflush(stdout); }
        break;
    }
}
static void rq_prefs_back(void) {          /* (ranked_rule_end, under g_rr_lock) */
    if (!InterlockedExchange(&g_rq_have, 0)) return;
    memcpy((void *)(uintptr_t)RR_PREFS, g_rq_saved, RR_PREFS_LEN);
    uint8_t *s = rr_save_prefs(); int in_save = 0;
    if (s && !memcmp(s, RR_PREFS_IMG, RR_PREFS_LEN) && memcmp(g_rq_saved, RR_PREFS_IMG, RR_PREFS_LEN)) { memcpy(s, g_rq_saved, RR_PREFS_LEN); in_save = 1; }
    char h[40]; rr_hex(g_rq_saved, h);
    printf("[ranked rule] the player's own Quickplay preferred rules back in memory (%s)%s\n", h,
           in_save ? "; the game's save buffer had the ranked ones (it wrote its online section meanwhile): the player's put back there too" : s ? "" : " (save buffer not found)");
    fflush(stdout);
}
/* the queue hash: the rule this game WILL play as it stands at the queue entry: the three copies and the hazards switch as read back
 * now, the match block's rule header and the stage's hazards flag as the runtime writes them at the match's set-up (debug_mode.c
 * SSBU_ONLINE_RULES / SSBU_RANKED_HAZARDS: their official values while those are on; the values now if one is off), so a game that
 * plays the official rule sends RR_OFFICIAL_HASH (ed6b277e) here as in its RESULT. */
static uint32_t rq_hash(int *official) {
    RrPlayed p; rr_read(&p);
    const char *e = getenv("SSBU_ONLINE_RULES"); int rules = !(e && e[0] == '0');
    e = getenv("SSBU_RANKED_HAZARDS"); int haz = !(e && e[0] == '0');
    if (rules) { p.mb_kind = RR_MB_KIND; p.mb_time = RR_MB_TIME; p.mb_stock = RR_MB_STOCK; p.mb_items = RR_MB_ITEMS; }
    if (haz) p.stage_haz = RR_STAGE_HAZ;
    uint32_t h = rr_hash(&p);
    *official = h == rr_official_hash();
    return h;
}
/* competitive.c: the player enters the ranked search (path 1 the game's Online mode, 2 the classic matchmaking), right after
 * ranked_rule_begin. Returns 1 = go on, 0 = the lobby refused the rules (ranked_rule_check = void): the caller shows text and goes
 * back to the main menu. */
int ranked_queue_enter(int path, char *text, int tn) {
    int net_ranked_rules(uint32_t hash, int path, int version, int flags, int wait_ms, char *text, int tn);
    if (text && tn) text[0] = 0;
    if (!ranked_rules_at_queue_on()) return 1;
    volatile uint8_t *m = (volatile uint8_t *)(uintptr_t)RR_PREFS;
    uint8_t before[RR_PREFS_LEN]; for (int k = 0; k < RR_PREFS_LEN; k++) before[k] = m[k];
    uint8_t c1[RR_LEN]; memcpy(c1, (const void *)(uintptr_t)(rr_copy(1) + RR_OFF), RR_LEN);
    int wrote = 0;
    if (ranked_rule_force_on() && g_rr_active) {
        AcquireSRWLockExclusive(&g_rr_lock);
        if (!g_rq_have) { memcpy(g_rq_saved, before, RR_PREFS_LEN); InterlockedExchange(&g_rq_rewrites, 0); InterlockedExchange(&g_rq_have, 1); }
        for (int k = 0; k < RR_PREFS_LEN; k++) m[k] = RR_PREFS_IMG[k];
        rr_write_all();
        ReleaseSRWLockExclusive(&g_rr_lock);
        wrote = 1;
    }
    int official; uint32_t h = rq_hash(&official);
    {   const char *t = getenv("SSBU_TEST_RANKED_QUEUE_HASH");      /* (TEST ONLY) =<8 hex>: that hash is sent instead (the lobby's void check) */
        if (t && *t) { h = (uint32_t)strtoul(t, NULL, 16); official = h == rr_official_hash(); printf("[ranked rule] TEST: queue hash %08x sent instead (SSBU_TEST_RANKED_QUEUE_HASH)\n", h); } }
    char hb[40], ha[40], own[200], now[200];
    rr_hex(before, hb); rr_hex((const uint8_t *)m, ha);
    rr_describe(c1, own, sizeof own); rr_describe((const uint8_t *)(uintptr_t)(rr_copy(1) + RR_OFF), now, sizeof now);
    printf("[ranked rule] queue entry (%s): Quickplay preferred rules %s -> %s%s; rule copy 1 before: %s; now: %s; hazards switch %u, morph %u; queue rule hash %08x (official %08x): %s\n",
           path == 2 ? "classic matchmaking" : "the game's Online mode", hb, ha, wrote ? "" : " (NOT written: SSBU_RANKED_RULE_FORCE=0 or no keeper)", own, now,
           *(volatile uint8_t *)(uintptr_t)RR_HAZ_SWITCH, *(volatile uint8_t *)(uintptr_t)(rr_copy(1) + RR_OFF + RR_MORPH), h, rr_official_hash(),
           official ? "the official rule" : "NOT the official rule");
    fflush(stdout);
    const char *w = getenv("SSBU_RANKED_RULES_WAIT_MS"); int ms = w && atoi(w) > 0 ? atoi(w) : 1500;
    char t[100] = "";
    int v = net_ranked_rules(h, path, RR_VERSION, (wrote ? 1 : 0) | (official ? 2 : 0), ms, t, sizeof t);
    printf("[ranked rule] queue entry: the lobby %s\n", v == 0 ? "accepted the rules (official)" : v == 1 ? "noted rules that are not the official ones (ranked_rule_check = log / off): the search goes on" :
           v == 2 ? "REFUSED the rules (ranked_rule_check = void): back to the main menu" : v == -2 ? "is not connected: nothing sent" : "did not answer (an older lobby): the search goes on");
    if (t[0]) printf("[ranked rule] queue entry: the lobby says: %s\n", t);
    fflush(stdout);
    if (v == 2) { if (text && tn) snprintf(text, (size_t)tn, "%s", t[0] ? t : "Your game's ranked rules are not the official ones: restart SSBU Arena / update it."); return 0; }
    return 1;
}
