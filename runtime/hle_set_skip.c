/* Between two games of a Ranked set (only with ranked_sets_on(); hooks: os_port.c. Addresses: 13.0.4, through GA): the results never begin
 * and the waiting stage is left out, so the game goes from "GAME!" to the stage page. After the set's last game, or once the lobby has
 * ended the set, they are left out too, with No for "Rematch?": the stage page shows the end (gpu_set_end.h; black, for a set that
 * was called off) while the game goes to its fighter select. The room's owner waits under it until the other is out (hle_set_between.c).
 * Should the lobby not say the end in time, or it can't be shown: the game's own way.
 *
 * In the game (read off 13.0.5, and seen in runs of OpenSmash):
 *   main+0x150e5f0 = runs the results' step, once a frame, in the fight's scene, from "GAME!" on.
 *                  R = [[RESULTS] + 8], a table of parts at its start ({buckets, count, first node}; a node: + 0 the next,
 *                  + 0x10 the part's name (hash40), + 0x18 the part); + 0x2f0 the steps asked for (32 bits each), + 0x33c the
 *                  one that counts, + 0x340 the step that runs
 *   a part         [part] its table: + 0x20 start; + 8 it runs, + 0xa its answer (0: none yet)
 *   step 22        the end: once the curtain is down, the scene ends with the answer of "Rematch?". The game goes there by
 *                  itself when the other player's connection is gone, from whichever step
 *   main+0x2318d30 (sequence) = runs the match sequence's state, once a frame. Q = [sequence + 0xe8]: + 0x128 its states
 *                  (32 bits each, one on top of the other), + 0x174 the one that counts, + 0x178 the state that runs.
 *                  3 the waiting stage, 4 the match (the stage page first), 5 after the match, 12 the rules. After "Rematch?"
 *                  and Yes, 5 asks for 3; 3 ends by asking for 4 with 12 on top
 *   main+0x16ad190 (session) = the room's owner renews what the room says of itself, once a frame until it is done. It reads
 *                  [FIGHT], which only the waiting stage and the match have
 *
 * So the first step asks for the end, with the curtain started and Yes as the answer; 5 asks for what 3 would have; and the
 * room's words wait until the next match is there (seen in OpenSmash: the stage page of game 3 fell over them).
 *
 * In Arena the fight's RESULT comes first: online_elo.c says it at the first safe point after the fight's flag went off, and tells
 * set_flow.c how it ended. The first step waits for that (a frame or two), and is left alone should it not come.
 */
#include "os_port.h"
#include "net_set.h"
#include "gpu_set.h"
#include "ranked_set.h"
#include "hle_set_select.h"
#include "set_flow.h"

#define RESULTS       GA(0x71052c25d0ull)
#define FIGHT         GA(0x71052c2950ull)
#define PART_CURTAIN  0x148c4f3360ull
#define PART_REMATCH  0x12f0ece0c7ull
enum { STEP_FIRST = 1, STEP_END = 22, STEPS = 19, ANSWER_NO = 1, ANSWER_YES = 7 };
enum { STATE_WAIT = 3, STATE_MATCH = 4, STATE_AFTER = 5, STATE_RULES = 12, STATES = 19 };

#define END_WAIT_MS 4000         /* for the lobby's word that the set is over, at most */
#define OWNER_WAIT_MS 4000       /* the room's owner, for the other player to be out of it */
#define WAIT_FRAMES 60           /* for the RESULT, at most */
enum { GOES_ON = 1 };            /* what main+0x150e5f0 answers while the results run; 2: they are over */

static int goes_on(void) { return rb_set_fight() && set_flow_said() && !rb_set_ended() && !set_closed(); }
static int fight_flag(void) {    /* the fighter manager's: on from GO! to "GAME!"; the rollback is over once it is off */
    static u64 at;
    if (!at) at = rt_symbol("_ZN3lib9SingletonIN3app14FighterManagerEE9instance_E");
    u64 mgr = at ? ld64(at) : 0, impl = mgr ? ld64(mgr) : 0;
    return impl && ld8(impl + 0xd2);
}

static u64 part_of(u64 r, u64 name) {
    int n = 0;
    for (u64 k = ld64(r + 0x10); k && n < 200; k = ld64(k), n++)
        if ((ld64(k + 0x10) & 0xffffffffffull) == name) return ld64(k + 0x18);
    return 0;
}
int set_leave_wait(void);    /* (hle_set_select.c) 1: this game owns the room and the other player is still in it */
static struct { int stage; ULONGLONG at; } last;   /* the end of a set: 0 none, 1 the lobby's word is waited for, 2 the end is shown, 3 the results' own way */
static int last_waits(void) {   /* after the set's last game. 1: the step waits; 0: the results are to be left out, or (last.stage 3) not */
    ULONGLONG now = GetTickCount64();
    if (!last.stage) { last.stage = 1; last.at = now; }
    if (last.stage == 1) {
        int due = set_ending_due(), off = set_closed() && set_results_cover();   /* (off: called off, or void) */
        if (!off && !due && now - last.at < END_WAIT_MS) return 1;
        if (!off && (due <= 0 || !set_end_page())) {
            os_log("[set] results: after the last game NOT left out: %s\n", !due ? "the lobby has not said the end" : "the end has no page");
            last.stage = 3;
            return 0;
        }
        os_log("[set] results: the set's end is shown %llu ms after the fight's\n", (unsigned long long)(now - last.at));
        last.stage = 2; last.at = now;
    }
    if (last.stage != 2) return 0;
    int in = set_leave_wait();
    if (in && now - last.at < OWNER_WAIT_MS) return 1;
    os_log("[set] results: the other player is %s\n", in ? "still in the room" : "out of the room, or its owner");
    return 0;
}
static int leave_out_results(Cpu *c) {   /* 1: the step waits for the RESULT */
    static int waited;
    u64 a = ld64(RESULTS), r = a ? ld64(a + 8) : 0;
    if (!r || ld32(r + 0x340) != STEP_FIRST) { waited = 0; last.stage = 0; return 0; }
    u32 at = ld32(r + 0x33c);
    if (at >= STEPS || ld32(r + 0x2f0 + 4ull * at) == STEP_END || !rb_set_fight()) return 0;
    if (!set_flow_said()) {
        if (fight_flag() || waited > WAIT_FRAMES) return 0;
        if (++waited > WAIT_FRAMES) os_log("[set] results: NOT left out: nothing was said of the fight's end\n");
        return waited <= WAIT_FRAMES;
    }
    int on = goes_on();
    if (!on && (last.stage == 3 || !set_quick())) return 0;
    u64 curtain = part_of(r, PART_CURTAIN), rematch = part_of(r, PART_REMATCH);
    if (!curtain || !rematch) { os_log("[set] results: NOT left out: a part of them was not found\n"); return 0; }
    if (on) {
        set_between_note();
        if (!set_between_held()) return 0;
    } else {
        if (last_waits()) return 1;
        if (last.stage != 2) return 0;
    }
    Cpu saved = *c;
    c->x[0] = curtain;
    rt_call(c, ld64(ld64(curtain) + 0x20));
    *c = saved;
    st8(curtain + 8, 1);
    st8(rematch + 0xa, on ? ANSWER_YES : ANSWER_NO);
    st32(r + 0x2f0 + 4ull * at, STEP_END);
    if (on) set_between_read(); else set_results_cover_read();
    set_flow_left_out();
    os_log("[set] results: left out\n");
    return 0;
}
HLE_WRAP(710150e5f0) {
    if (leave_out_results(c)) { c->x[0] = GOES_ON; return; }
    f_710150e5f0_orig(c);
    set_flow_results(c);
}

/* The match's end asks main+0x15792f0 (its object: the header at + 0x10, the ranking at + 0x20) whether a sudden death follows: more
 * than one at the top, in the rules that have one. Not in a set: the lobby decides a tie by the damage, or has the game played again.
 * The ranking stays the tie it is. (Asked in a frame the rollback runs again too: the answer is the same, on both games) */
HLE_WRAP(71015792f0) {
    f_71015792f0_orig(c);
    if (!(c->x[0] & 1) || !rb_set_fight()) return;
    c->x[0] = 0;
    static u64 said;
    u64 now = rt_now_ns();
    if (now - said > 5000000000ull) { said = now; os_log("[set] a tie: no sudden death asked for\n"); }
}

/* The game's own misconduct check, main+0x16aced0 () = the kind of it, 1 to 9, or 0: too many self-destructs, too long without an input
 * (seen in the first runs). It is asked by the fight's netcode, which then ends the match for both, and by the results' first step.
 * Not in a set: there the lobby ends a game, by its idle rule (set_idle.h) and by what both players ask for. */
HLE_WRAP(71016aced0) {
    f_71016aced0_orig(c);
    if (!rb_set_conduct() || !(c->x[0] & 0xff)) return;
    static u64 said;
    u64 now = rt_now_ns();
    if (now - said > 5000000000ull) { said = now; os_log("[set] the game's own misconduct check says %d: not heard in a set\n", (int)(c->x[0] & 0xff)); }
    c->x[0] = 0;
}

HLE_WRAP(7102318d30) {
    u64 q = ld64(c->x[0] + 0xe8);
    f_7102318d30_orig(c);
    if (goes_on()) set_select_early();
    if (ld32(q + 0x178) != STATE_AFTER || !set_between_held() || !goes_on()) return;
    u32 at = ld32(q + 0x174);
    if (at >= STATES - 1 || ld32(q + 0x128 + 4ull * at) != STATE_WAIT) return;
    st32(q + 0x128 + 4ull * at, STATE_MATCH);
    st32(q + 0x128 + 4ull * (at + 1), STATE_RULES);
    st32(q + 0x174, at + 1);
    os_log("[set] waiting stage: left out\n");
}

HLE_WRAP(71016ad190) {
    if (ranked_sets_on() && !ld64(FIGHT)) return;   /* (asked for again next frame) */
    f_71016ad190_orig(c);
}
