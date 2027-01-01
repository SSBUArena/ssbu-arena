/* R3 (TEST ONLY, default OFF): the GAME SIDE of online rollback (plan\phases\R3_online_rollback.md). Included by
 * r1_state.c after r1_ring.c: it drives R2's snapshot ring (r1_ring_capture / r1_ring_load) and its re-run passes
 * (g_ra_phase 2, the input sequence held, nothing presented) from rb_net.c's input queues instead of the SSBU_RB_SIM
 * schedule. Cut point: both games run the match as a LOCAL versus match (same start: same match settings and seeds), the
 * game's own Local Wireless netcode is not used in the match; only the pads of ports 1 and 2 are exchanged:
 *  - nnhid.c fill_pad, ports 1 / 2, while the match is on: the local player's pad of a real pass is handed to the input
 *    queue (kept for frame + delay, sent); the game gets rb_net's pad of each player for the frame of the pass (a remote
 *    pad not received yet = the last one received, repeated);
 *  - the safe point after each pass (the kick after the submission 0x7103749b24, the same as run-ahead / SSBU_RB_SIM):
 *    received messages are applied; a wrong guess at frame m -> the ring state of frame m - 1 is loaded and the passes
 *    m .. now are run again with the corrected pads (re-run passes but the last skip presentation work: SSBU_RB_SIM_SKIP /
 *    SSBU_RB_SIM_LITE, default 1 / 0 here since 2026-10-27: see r1_state.c); then the next real pass waits for its 60 Hz tick (SSBU_RB_NET_PACE=0: no
 *    wait), and for the other player when it is more than SSBU_RB_NET_AHEAD frames behind.
 * Frames: the ring's base capture (the first safe point of the fight) is frame 0; real pass n is frame n.
 * No game content in this file. SPDX-License-Identifier: GPL-3.0-or-later */
#include "rb.h"
#include "ranked_sets.h"                                /* the switch; gpu_set.h: */
void set_fight_on(int on), set_versus_end(const char *why), set_other_left(void), os_fight_waits(long long silent_ms, int stands), rbn_quit_set_left(int left); int os_fight_left(void);
#include "set_walk.h"
int rb_set_conduct(void);                               /* (Ranked sets, set_flow.h) the match set up last is a set's, however it ended */
int rbn_on(void); void rbn_init(void); void rbn_start(long long f0); int rbn_started(void); int rbn_local_player(void); int rbn_ahead(void);
void rbn_local_pad(long long f, RbPad now); RbPad rbn_pad(int player, long long f);
void rbn_drain(long long cur); int rbn_take_mismatch(void); long long rbn_confirmed(void); int rbn_peer_gone(void);
static double g_rbg_go_sched = -1;                    /* (0.2.38) when this tick was due on the match clock (now_ms; the present queue) */
void rbn_pass_hash(long long f); void rbn_finalize(long long cur); double rbn_pace_extra(long long f); void rbn_report(FILE *o, long long frames);
int rbn_delay(void); int rbn_rtt_ms(void); double rbn_offset_ms(void); void rbn_resend(void); void rbn_status(char *out, size_t n); void rbn_hello(void); int rbn_peer_started(void); void rbn_choose_delay(void);

int rbn_match_cancelled(void); void rbn_match_reset(void); int rbn_match_number(void);      /* (hs12) */
int rbn_online_rb(void);                                /* (online-mm A3) the game's Online match played with rollback: its own result screen */
void rbn_set_lockstep(int on); int rbn_loop(void);      /* (hs13) */
/* (hs13) a match WITHOUT the ring (r1_ring.c g_rg_nomem: not enough memory for the snapshot ring, e.g. a PC short of commit
 * memory: tw1j crashed there): the pads are still exchanged, but every real pass waits until the other player's pad of
 * its frame has arrived (delay-based; the input delay is chosen for that: rb_net.c lockstep), so no frame ever runs on a
 * guess and the two games stay identical; the other game may still roll back. SSBU_RB_NET_TEST_NOMEM forces it (test). */
static int g_rbg_noring; static long long g_rbg_noring_matches;
static int rbg_noring_now(void) { return g_rbg_noring; }
int r1_ring_rebase(long long frame, Ctx *c);            /* r1_ring.c (hs12) */
void r1_ring_match_end(void);                          /* r1_ring.c (round 10, SSBU_RB_SHCOW: the shadow given back) */
void input_mark(const char *what);                      /* nnhid.c: the input sequence can wait for it (@match1on, @match1over, ...) */
/* (hs12) matches in one session: 0 = between matches, 1 = an online match runs (its base state made), 2 = a match that was
 * not agreed (handshake failed / given up) runs locally (Final Destination, one stock): no ring, and rbg_pad walks player 1 off the stage */
static int g_rbg_in_match, g_rbg_rebase; static double g_rbg_quit_t0;
/* (M121.3, SSBU_GO_HOLD_BASE) the match's base was made at the entrance hold and is kept in the ring until GO! (g_rbg_holdsig: what the
 * modules / guest threads were then). rbg_holdbase_on: r1_ring.c rgs_step keeps the learned set's protection on while it is kept. */
static int g_rbg_holdbase; static uint64_t g_rbg_holdsig; static uint32_t g_rbg_held_mid;
static int rbg_holdbase_on(void) { return g_rbg_holdbase; }
static void rbg_holdbase_drop(const char *why) {        /* the match did not start: the kept base let go (else the fiber deleter stays stopped: ~1 GB/min) */
    if (!g_rbg_holdbase) return;
    r1_ring_let_go(); if (g_rg_ready) r1_ring_release(); r1_ring_match_end(); ls_fight_off(); g_rbg_rebase = 1; g_rbg_holdbase = 0;
    LOG("r1: RB NET: the base kept from the entrance hold dropped: %s\n", why);
}
/* (R3 net3, runs pe3 / pe4: DESYNC from frame 2) the base state is the first capture of the fight; when it cannot be made at the
 * first safe point with the fight on ("RA: first save: no quiet moment within 200 ms: not now"), it was made one pass later, and
 * that game called fight frame 218 "frame 0" while the other called 217 so: every frame one apart. Now the frames are counted
 * from the first safe point with the fight on (g_rbg_ff_first) on both games: a base made `late` passes later is frame `late`,
 * and the passes before it get no pad (as frames 1..delay on the other game). SSBU_RB_NET_BASEFIX=0: the old way (test). */
static long long g_rbg_ff_first = -1; static int g_rbg_basefix = -1;
static int g_rbg = -1;
static int rbg_on(void) { if (g_rbg < 0) g_rbg = rbn_on() > 0; return g_rbg; }
/* (0.2.72) r1_ring.c fo_ring_idle: no rollback match runs, so no ring load can come (loads happen only with g_rbg_in_match 1: rbg_rollback,
 * the test reload); a waiting-stage / room fight with the game's own netcode (3), a match not agreed (2) or no fight (0) */
static int rbg_no_loads(void) { return g_rbg_in_match != 1; }
static long long g_rbg_rb, g_rbg_k[RG_MAXSLOT + 2], g_rbg_rerun, g_rbg_miss, g_rbg_stalls, g_rbg_capfail, g_rbg_capskip, g_rbg_lastlocal, g_rbg_real, g_rbg_gone;
static double g_rbg_stall_ms, g_rbg_load_ms, g_rbg_tick0, g_rbg_next, g_rbg_last_go;
static volatile LONG g_rbg_last_k, g_rbg_max_k;
#define RBG_NT 200000
static float *g_rbg_work, *g_rbg_gap, *g_rbg_wcyc, *g_rbg_wnet; static double g_rbg_net0;      /* wnet: of a tick's work, what a load waited for a network thread (r1_state.c g_hr_net_ms) */
 static ULONG64 g_rbg_cyc_go; static unsigned char *g_rbg_wk, *g_rbg_wab; static int g_rbg_nw, g_rbg_ng, g_rbg_pace = -1, g_rbg_tick_k;
static HANDLE g_rbg_timer;
/* (hs10) the task workers at the safe point H2: r1_state.c holds them from the kick H1 to H2, so at H2 the kick's jobs are
 * queued and their (host-side) wake-up event is signaled and not consumed; a ring load relies on that, since the nn::os
 * objects are not part of the ring. The 200 ms watchdog of that hold let them go while this file waited at H2 (a stall for
 * the other player, the start barrier): they consumed the event and ran the jobs, and a rollback loaded right after left the
 * game's job counters waiting for jobs no worker would ever be woken for: the main thread spun in the job wait f_710354a120
 * forever (rnh2 / rnh3 / hs7). Now the watchdog is paused while this file runs at H2 (SSBU_RB_NET_WDFIX=0: the old way). */
static int g_rbg_wdfix = -1; static long long g_rbg_wd_before, g_rbg_rb_unheld;
static int g_rbg_detail = -1;
static long long g_rbg_test_f = -2; static int g_rbg_test_ms, g_rbg_test_k;    /* SSBU_RB_NET_TEST=<frame>,<ms>[,<k>]: a stall of ms at frame's H2, then a rollback of k */
static void rbg_tw_move(int out);                     /* (round 14, below) */
/* (hs11) frame time of rollback ticks. SSBU_RB_NET_RECAP: which re-run passes capture their state: 0 = every one from the
 * newest frame with both pads known on (the old way), 1 = only that frame (the oldest any later rollback can need) and the
 * last one, 2 = every other one from that frame, and the last; 3 = the last one only; 4 = (hs16, option) that frame
 * only, NOT the last one (unless it is that frame): the last state (frame i) is loaded only by a later wrong guess at exactly
 * frame i + 1 with no other rollback in between; that one then loads frame cf and runs i - cf frames more (loop,4 bot 7: 18 of
 * 161 rollbacks became k 5; one capture of the two saved per rollback; median a little lower, p90 / p99 higher: not default).
 * 5 = (R3 net3, DEFAULT) 4 for a rollback of exactly 3 frames, 1 for the others: the 3-frame rollback ticks (just over the frame
 * time; 4 or more are over it anyway and doing the same there made the later rollbacks longer: fz5 k 4 -> 7) save a capture; a
 * later wrong guess at exactly the next frame then runs at most as many frames as this one.
 * A later rollback whose state was not captured loads
 * the newest older one and runs a frame or two more. SSBU_RB_NET_KEEP: before a load, 1 = a capture with the threads kept
 * held (the old way), 2 = the threads held without a capture (default; the capture was thrown away by the load), 0 = neither. */
/* (29/12) 8 = 7, and in a rollback of SSBU_RB_NET_RECAP_MIN frames or more (default 4) also the state of the newest frame with both pads
 * known: with 7 a second wrong guess soon after such a rollback finds no state between the one just loaded and the newest, and goes back
 * to the first: 6 frames late became 9 to 12 frames again in half of the rollbacks. The default since 29/12. */
static int g_rbg_recap = -1, g_rbg_recap_min = 4, g_rbg_keep = -1, g_rbg_cur_k; static long long g_rbg_recap_first, g_rbg_ldrop_n;
static double g_rbg_t_pre, g_rbg_t_load, g_rbg_t_rerun, g_rbg_t_recap, g_rbg_t_pass0; static long long g_rbg_n_rerun, g_rbg_n_recap;

/* (hs14) every capture of the match tells the ring the oldest frame a rollback may still need (r1_ring.c g_rg_need): the
 * newest frame with both players' pads known (a wrong guess can only be at a later frame, and loads the state before it) */
static long long g_rbg_short_waits;
/* (R3 pub1) a load refused at a wrong guess at frame g_rbg_pend (r1_ring_load -1): the state before it must stay in the ring
 * until the rollback is made next tick; g_rbg_refused_tick: no second try in the same tick (each try may hold for 500 ms) */
static int g_rbg_pend, g_rbg_refused_tick, g_rbg_reloaded;
/* (rb-8ms 2026-11-11, option) SSBU_RB_NET_RECAP=7: the last re-run pass's state (frame i) is NOT captured at once: the capture is made
 * in the pacing wait of the same tick (it starts SSBU_RB_NET_DEFCAP_MS, default 1.8, before the next go; at once when there is no time
 * left), when nothing has written guest memory since but the threads let go before the wait (the preparation jobs: the state captured then
 * has them done, as the first re-run pass after a load of it will find). The state is the same one RECAP=3 keeps (no k + 2 rollbacks as
 * with RECAP=6); the work is the same, done in the wait: it is NOT counted in the rollback tick any more (g_rbg_dc_ms / n: the report
 * gives it, to be added for the real cost). A rollback in the wait before it drops it (that rollback captures its own). */
static long long g_rbg_defcap = -1, g_rbg_dc_n, g_rbg_dc_late, g_rbg_dc_drop; static double g_rbg_dc_ms, g_rbg_dc_lead = -1; static double g_rbg_drain_ms; static long long g_rbg_drains;
/* (rb-lowdelay 2026-12-03) SSBU_RB_NET_DCFIT=<mode>: THE DEFERRED CAPTURE ONLY WHEN IT FITS IN THE WAIT. Online at a low input delay
 * (80 ms with delay 2, 150 ms with delay 4) most wrong guesses are found INSIDE the pacing wait (WAITRB): the rollback runs there and its
 * last re-run pass ends a few ms before the next tick. RECAP=7 then deferred that pass's capture to SSBU_RB_NET_DEFCAP_MS before the
 * tick, but by then the threads let go after the re-run passes (render, workers) are busy and the capture's hold waits for them: the
 * capture took 3-12 ms (mean 2.9-3.6, "started late" in half of them) and the tick started 8-15 ms late. In the head-to-head pairs
 * (80/10 at delay 2, run h2h_p80d2 and base_p80d2_gl with SSBU_RB_GAPLOG) 123 of the 127 gaps over 25 ms in steady state had such a
 * capture in the wait: the hitches at low delay were this, not the time sync. Now the capture is deferred only when at least
 * SSBU_RB_NET_DCFIT_MS (default 6) are left before the next tick (the bench's case: a rollback at the real safe point); else
 * mode 1: made at once, at the end of the re-run pass (RECAP=3's place, the threads still held); mode 2: not made (the next real
 * pass's capture takes the pages written since the load, as after a skipped capture; a wrong guess before that loads the state
 * before the rollback; the next real pass then captures even where SSBU_RB_CAPSKIP would skip it: without that the bench, whose
 * pads are known ahead, skipped up to 8 captures and its next rollbacks went 4+ frames deep, 7.72 -> 8.55 ms). 0 = the old way (always deferred). Default 2: mode 1 still paid the hold (capture at once 10-13 ms in some
 * rollback ticks, SLOWTICK "hold quiet"); one pair each (gaps > 25 ms per minute A / B, steady state):
 *   80/10 delay 2:  old 17.1 / 16.7 (h2h), 15.0 / 39.4 (again) | mode 1  0.9 / 1.3 | mode 2  0.9 / 3.9
 *   150/10 delay 4: old  9.9 / 25.3 (h2h)                       | mode 1  3.9 / 7.7 | mode 2  2.1 / 3.9
 *   80/10 Auto (3): old  0.0 / 0.0 (h2h)                                            | mode 2  0.0 / 0.0; all IDENTICAL. */
static int g_rbg_dcfit = -1; static double g_rbg_dcfit_ms = 6.0, g_rbg_dcfit_left; static long long g_rbg_dcfit_now, g_rbg_dcfit_drop;
static int g_rbg_dcfit_all;        /* SSBU_RB_NET_DCFIT_ALL=1: also a rollback made at the real pass's safe point (the bench's kind); default 0: only one made
                                   * INSIDE the pacing wait or at the go check (online, the pads arriving in the wait). With it on the bench lost
                                   * 0.43-0.55 ms (8.12 -> 8.55 / 8.67, its rollbacks 4+ frames deep 106-115 times instead of 3): only those kinds now. */
static int g_rbg_dcfit_force;      /* (mode 2) the next real pass captures (no CAPSKIP): else the next rollback loads an older state (bench: k 4+) */
static int rbg_dcfit_mode(void) {
    if (g_rbg_dcfit < 0) { const char *e = getenv("SSBU_RB_NET_DCFIT"); g_rbg_dcfit = e && *e ? atoi(e) : 2; if (g_rbg_dcfit < 0 || g_rbg_dcfit > 2) g_rbg_dcfit = 2;
        e = getenv("SSBU_RB_NET_DCFIT_MS"); if (e && *e) g_rbg_dcfit_ms = atof(e); e = getenv("SSBU_RB_NET_DCFIT_ALL"); g_rbg_dcfit_all = e && e[0] == '1'; }
    return g_rbg_dcfit;
}
/* (Arena perf) GO CHECK: the other player's pads are read once more right after the pacing wait; a wrong guess found there is
 * rolled back at once (load, re-run passes up to the newest frame), and the real pass of this tick follows them in the same
 * tick (g_rbg_gorb: no second pacing wait). Without it the wrong guess was found at the next safe point, after a real pass the
 * rollback then threw away (one more re-run pass, ~4-5 ms; in pairs ~15-20% of the rollbacks). The workers were let go before
 * the wait (EARLY_GO) and may still run the preparation jobs: every thread is held first, briefly (0.5 ms per thread, 1 ms in
 * all); not held -> the wrong guess waits for the next safe point as before (rbtick v1 loaded anyway: 40 ms waits + refusals;
 * v2 checked the workers' imports and never fired: a worker always shows SwitchToFiber). The load takes the held threads and
 * wakes the workers again (r1_ring_load). SSBU_RB_NET_GOCHECK=0: the old way; bit 32 of the A/B test.
 * SSBU_RB_NET_TEST_GOLATE=<percent> (loop test only): that share of the bot's pads arrives during the wait (one frame early),
 * as on a network, where a pad arrives at any moment of the tick. */
static int g_rbg_gocheck = -1, g_rbg_gorb, g_rbg_golate = -1, g_rbg_gotry; static long long g_rbg_n_gorb, g_rbg_n_gobusy;
static int g_rbg_waitrb = -1; static long long g_rbg_n_wrb, g_rbg_n_wbusy; static double g_rbg_wrb_ms, g_rbg_wrb_late_ms; static long long g_rbg_wrb_late;
static double g_rbg_wpad_at; static long long g_rbg_wpad_frame = -1;     /* loop test: when the next frame's bot pads arrive inside the wait */
static double g_rbg_sched, *g_rbg_late; static int g_rbg_nlate, g_rbg_wrb_pend;      /* time to the real pass's end from its scheduled tick */
/* (pace telemetry, local only: rb_pace.c) SSBU_RB_PACE=0: off. Each normal tick is timed from the go before to this go (the paced
 * frame period); a tick with a rollback, a stall for the other player or a time sync extra since the go before is not counted. A
 * "net pace" line every 600 real frames and a verdict in the match's report. SSBU_RB_TEST_FRAME_COST_US=<us>: this game spins that
 * long at every tick's start (test: a PC too slow for the game). */
static RbPace g_pace; static double g_pace_prev_extra; static int g_pace_skip, g_pace_on = -1, g_pace_behind; static double g_pace_t0, g_pace_cost_us = -1, g_pace_win_t;
static long long g_pace_snap = -1, g_pace_timed, g_pace_late, g_pace_behind_n, g_pace_still0, g_pace_w_timed, g_pace_w_late, g_pace_w_behind, g_pace_w_real, g_pace_w_rb, g_pace_w_rerun, g_pace_w_stalls;
static double g_pace_sum_ms, g_pace_w_sum, g_pace_w_rr_ms, g_pace_rr0;
static void rbg_pace_reset(void) {
    if (g_pace_on < 0) { const char *e = getenv("SSBU_RB_PACE"); g_pace_on = !(e && e[0] == '0'); }
    rb_pace_reset(&g_pace); g_pace_behind = 0; g_pace_snap = -1; g_pace_skip = 0; g_pace_prev_extra = 0; g_pace_t0 = now_ms(); g_pace_win_t = g_pace_t0;
    g_pace_timed = g_pace_late = g_pace_behind_n = 0; g_pace_sum_ms = 0;
    g_pace_w_timed = g_pace_w_late = g_pace_w_behind = g_pace_w_real = g_pace_w_rb = g_pace_w_rerun = g_pace_w_stalls = 0; g_pace_w_sum = g_pace_w_rr_ms = 0;
    g_pace_rr0 = g_pace_w_rr_ms = g_rbg_t_rerun + g_rbg_t_load;
}
static void rbg_pace_spin(void) {
    if (g_pace_cost_us < 0) { const char *e = getenv("SSBU_RB_TEST_FRAME_COST_US"); g_pace_cost_us = e && *e ? atof(e) : 0; if (g_pace_cost_us < 0) g_pace_cost_us = 0;
        if (g_pace_cost_us > 0) LOG("r1: RB NET pace test: %.0f us spun at every tick (SSBU_RB_TEST_FRAME_COST_US)\n", g_pace_cost_us); }
    if (g_pace_cost_us <= 0) return;
    double t = now_ms(); while (now_ms() - t < g_pace_cost_us / 1000) {}
}
/* (the go of a normal tick: gap = time since the go before) */
static void rbg_pace_go(double gap, double extra, long long real) {
    if (g_pace_on <= 0) return;
    long long snap = g_rbg_rb + g_rbg_stalls + g_rbg_n_gorb;       /* (rollbacks anywhere in the tick, stalls) */
    int timed = 0, clean = (snap == g_pace_snap && extra <= 0);
    /* (after an excluded tick the ticks that follow run short to catch up, up to 3 periods' worth: a short gap is not counted until a
     * full-length one comes) */
    if (g_pace_snap >= 0 && clean && gap > 0 && !(g_pace_skip && gap < 15.0)) timed = 1;
    if (!clean) g_pace_skip = 1; else if (gap >= 15.0) g_pace_skip = 0;
    if (timed) {
        g_pace_timed++; g_pace_sum_ms += gap < RB_PACE_CLAMP_MS ? gap : RB_PACE_CLAMP_MS; { int l = rb_pace_frame(&g_pace, gap); g_pace_late += l; g_pace_w_late += l; }
        g_pace_w_timed++; g_pace_w_sum += gap < RB_PACE_CLAMP_MS ? gap : RB_PACE_CLAMP_MS;
    }
    g_pace_snap = snap;
    g_pace_behind = rb_pace_behind(&g_pace); if (timed && g_pace_behind) { g_pace_behind_n++; g_pace_w_behind++; }
    if (real > 0 && real % 600 == 0) {
        double t = now_ms(), sec = (t - g_pace_win_t) / 1000, rr = g_rbg_t_rerun + g_rbg_t_load;
        if (sec > 0) LOG("r1: RB NET pace, real frame %lld, the last %.1f s: %.1f logic frames/s; %lld ticks timed, mean %.2f ms, late %lld (%.0f%%), behind (60-tick mean over the limit) at %lld of %lld timed ticks%s; %lld rollbacks (%.0f%% of the time in re-run passes and loads), %lld stalls\n",
            real, sec, (real - g_pace_w_real) / sec, g_pace_w_timed, g_pace_w_timed ? g_pace_w_sum / g_pace_w_timed : 0.0, g_pace_w_late, g_pace_w_timed ? 100.0 * g_pace_w_late / g_pace_w_timed : 0.0,
            g_pace_w_behind, g_pace_w_timed, g_pace_behind ? " (behind now)" : "", g_rbg_rb - g_pace_w_rb, 100.0 * (rr - g_pace_w_rr_ms) / (sec * 1000), g_rbg_stalls - g_pace_w_stalls);
        g_pace_win_t = t; g_pace_w_timed = g_pace_w_late = g_pace_w_behind = 0; g_pace_w_sum = 0; g_pace_w_real = real; g_pace_w_rb = g_rbg_rb; g_pace_w_stalls = g_rbg_stalls; g_pace_w_rr_ms = rr;
    }
}
static void rbg_pace_verdict(void) {
    if (g_pace_on <= 0 || g_pace_t0 <= 0 || g_rbg_last_go <= g_pace_t0 || !g_rbg_real) return;
    double sec = (g_rbg_last_go - g_pace_t0) / 1000, speed = (double)g_rbg_real / (sec * 60);
    double own = g_pace_timed ? (double)g_pace_behind_n / g_pace_timed : 0, catch_share = (g_rbg_t_rerun + g_rbg_t_load - g_pace_rr0) / (sec * 1000);
    int v = rb_pace_verdict(own, speed, catch_share);
    static const char *txt[] = { "this PC kept full speed", "this PC could not keep full speed", "this PC was not behind, yet the fight ran slow (waiting for the other player, or the connection, or the other PC)",
        "this PC was not behind, yet the fight ran slow, and a large share of its time went to re-run passes after rollbacks" };
    LOG("r1: RB NET pace verdict (this PC only; the other PC's side is in its own log): %s. Behind at %.0f%% of its timed ticks (a tick counts as behind while the mean of the last 60 timed ticks is over the limit); separately %lld of %lld timed ticks were late (a single tick over its limit), mean %.2f ms a tick; %.0f%% of its time in re-run passes and loads after rollbacks; "
        "%.1f logic frames/s (%.0f%% speed) over %.1f s\n", txt[v], 100 * own, g_pace_late, g_pace_timed, g_pace_timed ? g_pace_sum_ms / g_pace_timed : 0.0, 100 * catch_share, speed * 60, 100 * speed, sec);
}
static double g_gl_work, g_gl_wrb, g_gl_dc, g_gl_gc, g_gl_stall, g_gl_extra; static int g_gl_k;      /* (SSBU_RB_GAPLOG, test) this tick's parts */
/* (round 13, measure) THE ONLINE-LIKE ROLLBACK COST: the main thread's work in the frame period that holds a rollback, by where the
 * rollback started: 1 at the real pass's safe point (the bench's case: real pass + pre + load + re-run passes in one tick), 2 at the go
 * check (load + re-runs + the real pass, one tick), 3 inside the pacing wait (WAITRB: the rollback started there, its re-run passes,
 * then the next real tick), 4 = 3 and a second rollback at that tick's safe point. Online the other player's pad often arrives in the
 * wait: the frame of that tick is not run yet, so that rollback re-runs one frame less than the bench's. Measure only (a few stores
 * per tick, no behaviour change); SSBU_RB_OLSTAT=0: off. Report lines and the bench's "BENCH <n> ONLINE" line. */
static float *g_rbg_olv; static unsigned char *g_rbg_olkind, *g_rbg_olk; static int g_rbg_nol, g_rbg_ol_have, g_rbg_ol_pk, g_rbg_tick_go, g_rbg_olon = -1; static double g_rbg_ol_part, g_rbg_wrb_t0;
static long long g_rbg_tpart_n;      /* (round 13, TEST) SSBU_RB_TEST_PART injections made */
static long long g_rbg_n_wmis, g_rbg_n_wpeek; static double g_rbg_wm_t0, g_rbg_wm_hold_ms; static long long g_rbg_wm_frame = -1;     /* (v2) */
HANDLE rbn_rx_event(void); int rbn_hint_on(void); void rbn_hint_look(double left, int final);
static void rbg_sleep_until_i(double t, HANDLE ev);
static void rbg_sleep_until(double t, HANDLE ev) {      /* (SSBU_PMCMARK: the pacing wait as part 7) */
    if (g_pmk_on <= 1) { rbg_sleep_until_i(t, ev); return; }
    int sg = g_rgp_seg; pmk_mark(7); rbg_sleep_until_i(t, ev); pmk_mark(sg);
}
/* (round 13) THE PACING WAIT'S SPIN. The high-resolution timer of this PC wakes in steps of 0.5 ms: a timer due in d ms returns
 * 0.2-0.75 ms late (median ~0.5, p99 ~1.0; neon93\r13\timerlat.py). rbg_wait_until_i (default) therefore asks the timer for
 * left - 1.0 ms, then Sleep(0) down to 0.3 ms left, then spins: ~0.3-0.8 ms of a core per wait. SSBU_RB_PACE_TIMER (default 0 =
 * as before): 1 = the timer for left - margin, margin = the p90 of this PC's last 64 timer latenesses + 0.05 ms (0.15-1.0 ms;
 * 1.0 until 16 are known), then a plain spin (no Sleep(0)); 2 = the timer only, no spin (the tick starts as late as the timer
 * wakes: ~0.5 ms; the present queue counts from the scheduled tick, not from the late start). Wait statistics (SSBU_PACESTAT=1 or
 * SSBU_RB_PACE_WSTAT=1, measure only): a "PACEWAIT" line every 300 ticks. */
static int g_pw_mode = -1, g_pw_stat = -1, g_pw_nl, g_pw_li, g_pw_nlat; static float g_pw_lat[64]; static double g_pw_margin = 1.0;
static long long g_pw_waits, g_pw_tw, g_pw_s0, g_pw_late01, g_pw_ticks, g_pw_last_i = -1; static double g_pw_spin_ms, g_pw_s0_ms, g_pw_sched_late, g_pw_sched_max, g_pw_tlat_sum;
static ULONG64 g_pw_cyc_wait, g_pw_cyc_tick0; static double g_pw_t0;
static void pw_opts(void) {
    if (g_pw_mode >= 0) return;
    const char *e = getenv("SSBU_RB_PACE_TIMER"); g_pw_mode = e && e[0] ? atoi(e) : 1; if (g_pw_mode < 0 || g_pw_mode > 2) g_pw_mode = 0;
    e = getenv("SSBU_RB_PACE_WSTAT"); g_pw_stat = e ? atoi(e) != 0 : (getenv("SSBU_PACESTAT") && atoi(getenv("SSBU_PACESTAT")) != 0);
    if (g_pw_mode) LOG("r1: RB NET pacing wait: SSBU_RB_PACE_TIMER=%d (%s)\n", g_pw_mode, g_pw_mode == 1 ? "timer up to an adaptive margin, then a spin" : "timer only, no spin");
}
static void pw_note_lat(double lat) {      /* one timer lateness (woke - asked), ms */
    g_pw_tw++; g_pw_tlat_sum += lat; g_pw_lat[g_pw_li] = (float)lat; g_pw_li = (g_pw_li + 1) & 63; if (g_pw_nlat < 64) g_pw_nlat++;
    if (g_pw_mode == 1 && g_pw_nlat >= 16 && (g_pw_tw & 15) == 0) {
        float s[64]; int n = g_pw_nlat; memcpy(s, g_pw_lat, sizeof(float) * (size_t)n);
        for (int a = 1; a < n; a++) { float v = s[a]; int b = a - 1; while (b >= 0 && s[b] > v) { s[b + 1] = s[b]; b--; } s[b + 1] = v; }
        double m = s[(n * 9) / 10] + 0.05; g_pw_margin = m < 0.15 ? 0.15 : m > 1.0 ? 1.0 : m;
    }
}
static void pw_timer(double left_ms, HANDLE ev) {      /* the timer for left_ms (and the receive event); notes the lateness when the timer woke it */
    double t0 = now_ms(); LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(left_ms * 10000.0); SetWaitableTimer(g_rbg_timer, &due, 0, NULL, NULL, FALSE);
    HANDLE hs[2] = { g_rbg_timer, ev }; DWORD r = WaitForMultipleObjects(ev ? 2 : 1, hs, FALSE, 100);
    if (r == WAIT_OBJECT_0) pw_note_lat(now_ms() - t0 - left_ms);
}
/* (round 13) at each go: the tick's place against its schedule; a PACEWAIT line every 300 ticks */
static void pw_go(long long i, double go, double sched) {
    if (g_pw_stat <= 0) return;
    ULONG64 cy = 0; QueryThreadCycleTime(GetCurrentThread(), &cy);
    if (sched > 0) { double l = go - sched; g_pw_sched_late += l; if (l > g_pw_sched_max) g_pw_sched_max = l; if (l > 0.1) g_pw_late01++; }
    if (g_pw_ticks == 0) { g_pw_cyc_tick0 = cy; g_pw_t0 = go; g_pw_last_i = i; }
    if (++g_pw_ticks > 300) {
        long long n = g_pw_ticks - 1; float s[64]; int k = g_pw_nlat; memcpy(s, g_pw_lat, sizeof(float) * (size_t)k);
        for (int a = 1; a < k; a++) { float v = s[a]; int b = a - 1; while (b >= 0 && s[b] > v) { s[b + 1] = s[b]; b--; } s[b + 1] = v; }
        if (g_pw_nl++ < 4000) LOG("r1: RB PACEWAIT frame %lld (from %lld): %lld ticks in %.1f ms: main %.3f Mcyc/tick, of them in the pacing wait %.3f; spin %.3f ms/tick (Sleep(0) part %.3f), waits %lld, timer wakes %lld (lateness mean %.3f, last 64: med %.3f p90 %.3f max %.3f ms), margin %.2f; tick start vs schedule mean %.3f max %.3f ms, %lld over 0.1 ms; mode %d\n",
            i, g_pw_last_i, n, go - g_pw_t0, (double)(cy - g_pw_cyc_tick0) / 1e6 / n, (double)g_pw_cyc_wait / 1e6 / n, g_pw_spin_ms / n, g_pw_s0_ms / n, g_pw_waits, g_pw_tw,
            g_pw_tw ? g_pw_tlat_sum / g_pw_tw : 0.0, k ? s[k / 2] : 0.0f, k ? s[(k * 9) / 10] : 0.0f, k ? s[k - 1] : 0.0f, g_pw_margin, g_pw_sched_late / n, g_pw_sched_max, g_pw_late01, g_pw_mode);
        g_pw_ticks = 1; g_pw_cyc_tick0 = cy; g_pw_t0 = go; g_pw_last_i = i; g_pw_cyc_wait = 0; g_pw_spin_ms = g_pw_s0_ms = 0; g_pw_waits = g_pw_tw = g_pw_late01 = 0; g_pw_tlat_sum = g_pw_sched_late = g_pw_sched_max = 0;
    }
}
static void rbg_sleep_until_i(double t, HANDLE ev) {      /* (phase 3 v2) sleep on the timer (and the receive event), no spin */
    pw_opts();
    double left = t - now_ms();
    if (left <= 0.05) return;
    if (!g_rbg_timer) { Sleep(0); return; }
    if (g_pw_stat > 0 || g_pw_mode) { ULONG64 c0 = 0, c1 = 0; if (g_pw_stat > 0) QueryThreadCycleTime(GetCurrentThread(), &c0);
        pw_timer(left, ev); if (g_pw_stat > 0) { QueryThreadCycleTime(GetCurrentThread(), &c1); g_pw_cyc_wait += c1 - c0; } return; }
    LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(left * 10000.0); SetWaitableTimer(g_rbg_timer, &due, 0, NULL, NULL, FALSE);
    HANDLE hs[2] = { g_rbg_timer, ev }; WaitForMultipleObjects(ev ? 2 : 1, hs, FALSE, 100);
}
static int rbg_peek_idle(void) {                        /* (phase 3 v2) no other guest thread shows guest code now (no suspend; racy, a filter only) */
    Ctx *tc; const char *nm; HANDLE h; DWORD me = GetCurrentThreadId();
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) {
        if (!h || GetThreadId(h) == me || !tc || (nm && ra_free(nm))) continue;
        if (!waiting_import(tc->in_import)) return 0;
    }
    return 1;
}
void rbn_put_mismatch(int m);
/* (8 ms phase, idea: OpenSmash #55) SSBU_RB_CAPSKIP (default 1): a real pass's state (frame i) is not captured when the other
 * player's pads of frame i + 1 are already here: frame i + 1 then runs on known pads, so no wrong guess can be at i + 1, and a
 * wrong guess at a later frame m loads the state of m - 1 or older, captured at the first real pass that ended without the next
 * frame's pads (that one always captures). The marks keep the pages written since the last capture: the next capture takes
 * them all. Not with the ring short of memory (a capture must succeed first) nor with a refused load pending. 0 = every one.
 * Default 8: a capture anyway after 8 skipped in a row (loop bench with ping spikes: with no limit the capture after a long run
 * took every page written since, and the rollback ticks p99 15.3 -> 21 ms; with 8, 14.6 ms; frames without a rollback 5.2 -> 3.6). */
static int g_rbg_capskip_on = -1, g_rbg_capskip_run; static long long g_rbg_capskip_real;
static int rbg_real_skip(long long i) {      /* SSBU_RB_CAPSKIP=<n> (n >= 2): a capture anyway after n skipped in a row (the pages written pile up) */
    if (g_rbg_capskip_on < 0) { const char *e = getenv("SSBU_RB_CAPSKIP"); g_rbg_capskip_on = e && *e ? atoi(e) : 8; }
    if (g_rbg_dcfit_force) { g_rbg_dcfit_force = 0; g_rbg_capskip_run = 0; return 0; }      /* (SSBU_RB_NET_DCFIT=2) a re-run capture was dropped */
    int skip = g_rbg_capskip_on && g_rg_ready && !g_rg_short && g_rbg_pend <= 0 && g_rg_count > 0 && rbn_confirmed() > i
            && (g_rbg_capskip_on < 2 || g_rbg_capskip_run < g_rbg_capskip_on);
    /* (29/12, option) SSBU_RB_CAPEVERY=<n>: a real pass's state kept only every n frames (as OpenSmash, 2): less to save, a rollback up to n - 1 frames longer */
    static int every = -1; if (every < 0) { const char *e = getenv("SSBU_RB_CAPEVERY"); every = e ? atoi(e) : 1; }
    if (!skip && every > 1 && g_rg_ready && !g_rg_short && g_rbg_pend <= 0 && g_rg_count > 0 && g_rbg_capskip_run < every - 1) skip = 1;
    g_rbg_capskip_run = skip ? g_rbg_capskip_run + 1 : 0;
    return skip;
}
/* (rb-8ms) SSBU_RB_RPAUSE=<mask> (nvn_gl.c render pause): 1 = from a rollback's hold to the end of its re-run passes, 2 = also during the
 * capture of a real pass. Default 1 (rb-8ms: n3 BF 8.59 -> 8.46, TaC 10.24 -> 10.10, FD 9.03 -> 8.80, pairs IDENTICAL); =0 off. */
static int g_rbg_rp = -1;
static void rbg_rpause(int bit, int on) { if (g_rbg_rp < 0) { const char *e = getenv("SSBU_RB_RPAUSE"); g_rbg_rp = e ? atoi(e) : 1; } if (!(g_rbg_rp & bit) && on) return; void nvn_r1_render_pause(int); nvn_r1_render_pause(on); }
static int rbg_capture(long long i, Ctx *c) { g_rg_need = rbn_confirmed(); if (g_rbg_pend > 0 && g_rbg_pend - 1 < g_rg_need) g_rg_need = g_rbg_pend - 1;
    int ok = r1_ring_capture(i, c);
    { static int said; if (g_rgv_target > 100 && said++ < 12) LOG("r1: RB VERIFY capture %lld (target %lld, ok %d)\n", i, g_rgv_target, ok); }
    if (g_rgv_target >= 0 && i == g_rgv_target) { if (ok) rgv_after(); else g_rgv_target = -1; }      /* (rb-8ms, TEST) SSBU_RB_SIM_VERIFY in online / loop rollbacks too (same pads: SSBU_RB_NET_TEST_SCHED) */
    return ok; }
void rbn_stats(int *delay, int *last, int *maxk) { *delay = rbn_delay(); *last = (int)g_rbg_last_k; *maxk = (int)g_rbg_max_k; }   /* net_relay.c net_stats_get (F2) */

static void rbg_wait_until_i(double t);
static void rbg_wait_until(double t) {                  /* (SSBU_PMCMARK: the pacing wait as part 7) */
    if (g_pmk_on <= 1) { rbg_wait_until_i(t); return; }
    int sg = g_rgp_seg; pmk_mark(7); rbg_wait_until_i(t); pmk_mark(sg);
}
static void rbg_wait_until_i(double t) {                  /* a high-resolution timer for the long part, a spin for the last 0.3 ms */
    pw_opts();
    if (g_pw_stat > 0 || g_pw_mode) {                      /* (round 13) the same wait, measured; or SSBU_RB_PACE_TIMER 1 / 2 */
        ULONG64 c0 = 0, c1 = 0; if (g_pw_stat > 0) QueryThreadCycleTime(GetCurrentThread(), &c0);
        double s0 = -1, sp = -1; g_pw_waits++;
        for (;;) {
            double now = now_ms(), left = t - now;
            if (left <= 0) break;
            if (g_pw_mode == 0) {
                if (left > 1.3 && g_rbg_timer) { pw_timer(left - 1.0, NULL); continue; }
                if (left > 0.3) { if (s0 < 0) s0 = now; Sleep(0); continue; }
                if (sp < 0) sp = now; YieldProcessor(); continue;
            }
            double m = g_pw_mode == 2 ? 0.0 : g_pw_margin;
            if (g_rbg_timer && left > m + 0.05) { pw_timer(left - m, NULL); if (g_pw_mode == 2) break; continue; }
            if (g_pw_mode == 2) break;
            if (sp < 0) sp = now; YieldProcessor();
        }
        double end = now_ms();
        if (s0 >= 0) { g_pw_s0_ms += (sp >= 0 ? sp : end) - s0; g_pw_spin_ms += end - s0; } else if (sp >= 0) g_pw_spin_ms += end - sp;
        if (g_pw_stat > 0) { QueryThreadCycleTime(GetCurrentThread(), &c1); g_pw_cyc_wait += c1 - c0; }
        return;
    }
    for (;;) {
        double now = now_ms(), left = t - now;
        if (left <= 0) return;
        if (left > 1.3 && g_rbg_timer) { LARGE_INTEGER due; due.QuadPart = -(LONGLONG)((left - 1.0) * 10000.0); SetWaitableTimer(g_rbg_timer, &due, 0, NULL, NULL, FALSE); WaitForSingleObject(g_rbg_timer, 100); }
        else if (left > 0.3) Sleep(0);
        else YieldProcessor();
    }
}
static void rbg_fd_note(const char *where, long long i);
static void rbg_herolog(const char *why, long long i);
static long long g_rbg_hl_force;                        /* (diagnosis, SSBU_RB_HEROLOG=2) see rbg_herolog */
#define RBG_HIST 24
static struct { long long at; int wrong, k; } g_rbg_hist[RBG_HIST]; static long long g_rbg_hist_n;      /* this match's last rollbacks (rbg_desync_facts) */
static int rbg_rollback(Ctx *c, long long i, int m) {
    long long target = m - 1, best = -1;
    for (int s = 0; s < g_rg_count; s++) { long long f = rg_slot(s)->frame; if (f <= target && f > best) best = f; }
    if (best < 0) {
        g_rbg_miss++; g_rbg_pend = 0;
        if (g_rbg_miss <= 10) LOG("r1: RB NET: wrong guess at frame %lld but no state at or before frame %lld in the ring (oldest %lld): NOT rolled back (desync)\n", (long long)m, target, r1_ring_oldest());
        return 0;
    }
    double t0 = now_ms();
    g_rbab_side = (int)(((g_rbg_rb + 1) >> 3) & 1);      /* (TEST, SSBU_RB_AB) this rollback's group */
    if (!g_ra_wh_on && !g_rbg_gotry) { g_rbg_rb_unheld++; if (g_rbg_rb_unheld <= 10) LOG("r1: RB NET: rollback at frame %lld while the task workers are NOT held (watchdog releases so far %lld): the load may leave the job system waiting\n", i, g_ra_wd_fired); }
    if (g_rbg_refused_tick) { rbn_put_mismatch(m); return 0; }      /* (R3 pub1) refused once this tick: next tick */
    {   static int sk = -1; if (sk < 0) { const char *e = getenv("SSBU_RB_SNDKEEP"); sk = !(e && e[0] == '0'); }
        g_snd_keep = rb_feat(8, sk); }                  /* (Arena perf) the sound threads held through the re-run passes (r1_state.c unpark) */
    {   /* (rb-8ms, TEST ONLY) SSBU_RB_TEST_DRAIN=1: the render thread's queue (the replay of the real pass just thrown away) run to its end
             * before the load: are the load and the first re-run pass slowed by that replay running beside them? */
        static int td = -1; if (td < 0) { const char *e = getenv("SSBU_RB_TEST_DRAIN"); td = e && atoi(e) > 0; }
        if (td) { void nvn_r1_drain(void); double t = now_ms(); nvn_r1_drain(); g_rbg_drain_ms += now_ms() - t; g_rbg_drains++; t0 = now_ms(); } }
    rbg_fd_note("load", i);
    int lr = r1_ring_load(best, c);
    rbg_fd_note("after the load", i);
    if (lr <= 0) snd_let_go();
    if (lr < 0) {                                       /* (R3 pub1) refused (a thread running): the wrong guess stays pending */
        if (g_rg_fib_alt >= 0 && g_rg_fib_alt + 1 < m) m = (int)(g_rg_fib_alt + 1);      /* (0.2.78, SSBU_RB_FIBRUN_FORCE) refused for its fibers: an older state can be put back whole: the next tick goes back to it */
        g_rg_fib_alt = -1;
        g_rbg_refused_tick = 1; g_rbg_pend = m; rbn_put_mismatch(m); return 0; }
    if (!lr) { g_rbg_miss++; return 0; }
    g_rbg_pend = 0;
    if (g_rbg_defcap >= 0) { g_rbg_defcap = -1; g_rbg_dc_drop++; }      /* (rb-8ms, RECAP=7) a deferred capture not made: dropped */
    rbg_tw_move(1);                                     /* (round 14, option SSBU_RB_TWMOVE) */
    g_rbg_load_ms += now_ms() - t0; g_rbg_t_load += now_ms() - t0; g_rbg_recap_first = -1; g_rbg_t_pass0 = now_ms();
    int k = (int)(i - best);
    g_rgs_left = k; g_rgs_next = best + 1; g_ra_phase = 2; g_rbg_cur_k = k; g_rgs_firstp = 1;
    g_rbg_rb++; g_rbg_k[k < RG_MAXSLOT + 1 ? k : RG_MAXSLOT + 1]++; g_rbg_rerun += k; g_rbg_tick_k += k;
    InterlockedExchange(&g_rbg_last_k, k); if (k > g_rbg_max_k) InterlockedExchange(&g_rbg_max_k, k);
    if (g_rbg_rb <= 20 || g_rbg_rb % 200 == 0 || g_rbg_detail > 0) LOG("r1: RB NET: rollback %lld at frame %lld: wrong guess at %d, state of frame %lld loaded in %.3f ms, %d frames again\n", g_rbg_rb, i, m, best, now_ms() - t0, k);
    rbg_herolog("L", best);
    {   int h = (int)(g_rbg_hist_n++ % RBG_HIST); g_rbg_hist[h].at = i; g_rbg_hist[h].wrong = m; g_rbg_hist[h].k = k; }
    return 1;
}
/* (29/12) for the entry of a match's first DESYNC (rb_net.c desync_entry): what this process had been through, and its last rollbacks. The
 * other game's row alone could not say whether this side had just gone back (a room's twentieth match in one start, 29/12) */
void rbg_desync_facts(FILE *o) {
    int os_guest_threads_made(void);
    struct { DWORD cb, PageFaultCount; SIZE_T w[9]; } pm; BOOL WINAPI K32GetProcessMemoryInfo(HANDLE, void *, DWORD);      /* (w: 1 working set, 8 private) */
    memset(&pm, 0, sizeof pm); pm.cb = sizeof pm; K32GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm);
    fprintf(o, "process up %.0f s; guest threads made so far %d; memory %.0f MB private, %.0f MB working set; fight frame %lld; rollbacks so far %lld (deepest %d), stalls %lld, captures failed %lld, no state for a wrong guess %lld\n",
            tt_up_s(), os_guest_threads_made(), pm.w[8] / 1048576.0, pm.w[1] / 1048576.0, (long long)g_ff, g_rbg_rb, (int)g_rbg_max_k, g_rbg_stalls, g_rbg_capfail, g_rbg_miss);
    long long n = g_rbg_hist_n < RBG_HIST ? g_rbg_hist_n : RBG_HIST;
    for (long long j = g_rbg_hist_n - n; j < g_rbg_hist_n; j++) { int h = (int)(j % RBG_HIST);
        fprintf(o, "rollback %lld: at frame %lld, wrong guess at %d, %d frames again\n", j + 1, g_rbg_hist[h].at, g_rbg_hist[h].wrong, g_rbg_hist[h].k); }
}
/* (hs15, TEST ONLY) SSBU_RB_NET_TEST_SCHED=<frame>:<state>,... : at the real safe point of that frame, a rollback that loads
 * that state (same pads), taken like a wrong guess: replays a pair's rollback schedule in one loop game */
static int rbg_sched(long long i, int m) {
    static int sn = -1; static long long sf[64], sl[64];
    if (sn < 0) { sn = 0; const char *e = getenv("SSBU_RB_NET_TEST_SCHED"); while (e && *e && sn < 64) { long long a, b; if (sscanf(e, "%lld:%lld", &a, &b) != 2) break; sf[sn] = a; sl[sn] = b; sn++; e = strchr(e, ','); if (e) e++; } }
    for (int q = 0; q < sn; q++) if (sf[q] == i) { sf[q] = -1; LOG("r1: RB NET TEST_SCHED: rollback at frame %lld to the state of frame %lld\n", i, sl[q]); if (m <= 0 || m > sl[q] + 1) m = (int)(sl[q] + 1); }
    if (g_rbg_hl_force > 0 && i >= g_rbg_hl_force) {   /* (diagnosis, SSBU_RB_HEROLOG=2) once: back to before Hero's command table was made */
        long long st = g_rbg_hl_force - 6; g_rbg_hl_force = -1;
        LOG("r1: HEROLOG FORCED rollback at frame %lld to a state at or before frame %lld (the command table was made in a real pass just before)\n", i, st);
        if (st > 0 && (m <= 0 || m > st + 1)) m = (int)(st + 1);
    }
    return m;
}
#include "rb_bench.c"                                   /* (rb-8ms round 12, TEST ONLY) SSBU_BENCH: the standard bench (one process, the six stages) */
/* (rollback 8 ms) THE LUA GARBAGE COLLECTOR OF THE MAIN LOOP. At 0x7103747ad8 the game runs luaC_step in a loop for up to 1 ms, and
 * only when more than 5 ms are left in its frame (the time is read from the clock at 0x7103747830: the amount of collector work is
 * wall-clock dependent, it differs between two games by design and has no part in the simulation). It was ~0.85 ms of every pass
 * (a sixth of a re-run pass, stack samples 2026-11-01). Now, in a rollback match:
 *  - re-run passes do not run it (SSBU_RB_GC_RERUN=0: they do): the game's own path for a late frame;
 *  - real passes do not run it at their place; the same work is done at the safe point after the rollback decision, while the
 *    pacing wait has at least 5 ms left, with the game's own limit of 1 ms (SSBU_RB_GC_IDLE=0: at its place). The workers are
 *    still held there, as they are quiet at the game's own place. A tick that ran late gets no collector work, as in the game.
 * The hook returns with x20 = 0: the loop's limit, so the loop ends at its next time check. Other callers of 0x71038fe690 (the
 * collector's own allocation check) run as always. Bits 128 / 256 of the A/B test. */
static ImportFn g_rbg_gc_orig; static uint64_t g_rbg_gc_L; static long long g_rbg_gc_frame = -1, g_rbg_gc_rerun, g_rbg_gc_real, g_rbg_gc_idle, g_rbg_gc_steps, g_rbg_gc_noidle; static double g_rbg_gc_ms;
static int g_rbg_gc_r = -1, g_rbg_gc_i = -1;
static void rbg_gc_hook(Ctx *c, void *user) {
    (void)user;
    if (c->x[30] == GA(0x7103747b10ull) && g_rbg_in_match == 1 && g_rg_ready && !g_rbg_noring) {
        if (g_rbg_gc_r < 0) { const char *e = getenv("SSBU_RB_GC_RERUN"); g_rbg_gc_r = e ? atoi(e) : 1; e = getenv("SSBU_RB_GC_IDLE"); g_rbg_gc_i = !(e && e[0] == '0'); }
        if (g_ra_phase == 2) { if (rb_feat(128, g_rbg_gc_r)) { g_rbg_gc_rerun++; if (g_rbg_gc_r == 2) g_rbg_gc_orig(c); c->x[20] = 0; return; } }      /* (crash phase) =2: one collector step per re-run pass, then the loop ends */
        else if (g_rbg_pace > 0 && rb_feat(256, g_rbg_gc_i)) { g_rbg_gc_L = c->x[0]; g_rbg_gc_real++; c->x[20] = 0; return; }
    }
    { double _t = now_ms(); g_rbg_gc_orig(c); g_tt[19] += now_ms() - _t; g_ttn[19]++; }
}
/* (crash phase, 2026-11-02) WHERE the idle collector runs. At H2 (0bde20e) it ran right after the submission, with the jobs kicked at H1 / H2 not run yet (the
 * workers are held from H1 to H2, let go after it): it could free a text object whose glyph request the HUD's font job (TaskWorker, f_7103761230 ->
 * f_710007f870) had not taken yet; that job then walked a freed node (crash at ~frame 600 of the Battlefield loop bench, at a KO; 1 run in ~5; 0 in 15
 * with the collector back at its place, 0 in 12 on v0.2.26). In the game the collector runs BEFORE the kick of those jobs. Now it runs at the end of the
 * pacing wait: the jobs of this tick are done (checked: every task worker at its wait, no job fiber running; otherwise skipped this tick), the next
 * kick comes after it, as in the game. SSBU_RB_GC_LATE=0: at H2 (test). */
static int g_rbg_gc_late = -1; static long long g_rbg_gc_want = -1, g_rbg_gc_busy;
/* (rb-8ms, option) SSBU_RB_GC_LEAD=<ms>: how long before the next go the late collector runs (default 0.9 as before); its jobs-done check
 * and the time it may take (to 0.25 ms before the go) are the same. Earlier: its work does not come right before the real pass. */
static double rbg_gc_lead(void) { static double v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_GC_LEAD"); v = e ? atof(e) : 0.9; if (v < 0.3) v = 0.3; } return v; }
/* (crash phase, TEST) SSBU_RB_FONTDIAG=1 */
static ImportFn g_fd_orig; static volatile LONG g_fd_in; static uint64_t g_fd_obj; static long long g_fd_runs, g_fd_bad, g_fd_atload, g_fd_atgc, g_fd_atcap; static int g_fd_on = -1;
static void rbg_fd_hook(Ctx *c, void *user) {
    (void)user; g_fd_obj = c->x[0]; InterlockedIncrement(&g_fd_in); InterlockedIncrement(&g_font_job_in); g_fd_runs++;
    g_fd_orig(c);
    InterlockedDecrement(&g_fd_in); InterlockedDecrement(&g_font_job_in);
}
static int rbg_fd_check(const char *where, long long i) {
    uint64_t o = g_fd_obj; if (!o) return 1;
    uint64_t head = o + 80, n = rd64(head + 8); int k = 0;
    uint64_t w1 = (uint64_t)(uintptr_t)g_win1;
    for (uint64_t p = head, q; k < 2000; k++) {
        q = rd64(p + 8);
        if (q == head) return 1;
        if (!(q >= w1 && q < w1 + g_wn1) || rd64(q) != p) {
            if (g_fd_bad++ < 20) LOG("r1: FONTDIAG: request list of %llx BROKEN %s at frame %lld (phase %d left %d): node %llx -> %llx (back %llx), %d nodes walked\n",
                (unsigned long long)o, where, i, g_ra_phase, g_rgs_left, (unsigned long long)p, (unsigned long long)q, (unsigned long long)((q >= w1 && q < w1 + g_wn1) ? rd64(q) : 0), k);
            return 0;
        }
        p = q;
    }
    (void)n; return 1;
}
static void rbg_fd_note(const char *where, long long i) {
    if (g_fd_on < 0) { const char *e = getenv("SSBU_RB_FONTDIAG"); g_fd_on = e && e[0] == '1'; }
    if (g_fd_on <= 0) return;
    if (g_fd_in) {
        if (!strcmp(where, "load")) g_fd_atload++; else if (!strcmp(where, "gc")) g_fd_atgc++; else g_fd_atcap++;
        if (g_fd_atload + g_fd_atgc + g_fd_atcap <= 40) LOG("r1: FONTDIAG: the font job is IN PROGRESS at %s, frame %lld (phase %d left %d)\n", where, i, g_ra_phase, g_rgs_left);
    }
    rbg_fd_check(where, i);
}
static int rbg_gc_quiet(void) {
    Ctx *tc; const char *nm; HANDLE h;
    for (int k = 0; guest_thread_info(k, &tc, &nm, &h); k++)
        if (nm && strstr(nm, "TaskWorker") && tc && !waiting_import(tc->in_import)) return 0;
    return ra_fibers_quiet();
}
static void rbg_gc_idle(Ctx *c, long long i) {
    uint64_t L = g_rbg_gc_L;
    if (!L || g_rbg_gc_frame == i || g_rbg_next <= 0) return;
    g_rbg_gc_frame = i;
    double t0 = now_ms();
    static double ms = -1, ms_set = -1; static int st = -1;      /* (round 9, SSBU_SYSTRIM=0 off: the variable read once; it was read again each frame after a cut) */
    if (st < 0) { const char *e = getenv("SSBU_SYSTRIM"); st = !(e && e[0] == '0'); }
    if (ms_set < 0 || !st) { const char *e = getenv("SSBU_RB_GC_MS"); ms_set = e ? atof(e) : 0.15; if (ms_set < 0) ms_set = 0; }
    if (ms < 0) ms = ms_set;
    if (ms <= 0) return;
    if (g_rbg_gc_late > 0) { double left = g_rbg_next - t0 - 0.25; if (left < 0.05) { g_rbg_gc_noidle++; return; } if (left < ms) ms = left; }
    else if (g_rbg_next - t0 < 5.0) { g_rbg_gc_noidle++; return; }
    void r1_wrote(uint64_t a, uint64_t n);
    rbg_fd_note("gc", i);
    Ctx t = *c; g_rbg_gc_idle++;
    uint64_t sp = (c->x[31] - 0x4000) & ~15ull, g = rd64(L + 24);
    do {                                                /* as the game's loop: 0x7103747ad8 .. 0x7103747b30 */
        uint64_t tot = rd64(g + 16) + rd64(g + 24); int64_t debt = (int64_t)(tot + 0x8000000000000001ull); if (debt < -2400) debt = -2400;
        uint8_t was = rd8(g + 87);
        r1_wrote(g + 16, 16); *(uint64_t *)(uintptr_t)(g + 16) = tot - (uint64_t)debt; *(int64_t *)(uintptr_t)(g + 24) = debt;
        r1_wrote(g + 87, 1); *(volatile uint8_t *)(uintptr_t)(g + 87) = 1;
        t.x[0] = L; t.x[31] = sp; t.x[30] = GA(0x7103747b10ull);
        { double _t = now_ms(); g_rbg_gc_orig(&t); double _d = now_ms() - _t; if (_d > g_tt[18]) g_tt[18] = _d; g_ttn[18]++; } g_rbg_gc_steps++;
        *(volatile uint8_t *)(uintptr_t)(g + 87) = was;
    } while (rd8(g + 85) != 8 && now_ms() - t0 < ms);
    g_rbg_gc_ms += now_ms() - t0; g_tt[17] += now_ms() - t0; g_ttn[17]++;
    if (g_rbg_gc_late > 0) ms = -1;                     /* (the limit is read again: it was cut to the time left) */
}
static void rbg_gc_late_run(Ctx *c, long long i) {      /* at the end of the pacing wait */
    if (g_rbg_gc_want != i) return;
    g_rbg_gc_want = -1;
    if (!rbg_gc_quiet()) { g_rbg_gc_busy++; return; }
    rbg_gc_idle(c, i);
}
/* (rollback 8 ms) SSBU_RB_SKIPF=<hex guest addresses>: functions that do nothing in re-run passes (each entry is one decision, removable at will);
 * SSBU_RB_SKIPF_LAST=0: they run in the last re-run pass. Default list: g_rbg_skipf_def. */
typedef struct { uint64_t a; ImportFn orig; long long n; int nonlast; } RbgSkipF;      /* (rb-8ms) nonlast: an entry written "~<addr>" runs in the last re-run pass */
static RbgSkipF g_rbg_skf[32]; static int g_rbg_nskf, g_rbg_skf_last = 1;
static void rbg_skipf_hook(Ctx *c, void *user) {
    RbgSkipF *s = user;
    if (g_ra_phase == 2 && (g_rgs_left > 1 || (g_rbg_skf_last && !s->nonlast))) { s->n++; return; }
    s->orig(c);
}
static const char *g_rbg_skipf_def = "71022df110,71022dc3d0,710375ea70";      /* (2026-11-02: the first three, -0.35 ms, pair IDENTICAL;
 * rb-ms 2026-11-11: three of the six "branches" of the 1/11 desync, each IDENTICAL alone and together, loop bench BF -0.40 ms (re-run cycles -13%);
 * the other three and 71036676e0 desync: see ROLLBACK_STATO.md. SSBU_RB_SKIPF=71022df110,71022dec30,71022dc3d0: the list before; SSBU_RB_SKIPF= (empty) for none.
 * 0.2.59 (OpenSmash PR 514): 71022dec30 and 7101357e20 are no longer skipped: a re-run pass does need them. Skipping 71022dec30 left a stale
 * picture after a rollback (a stutter, OpenSmash #508); skipping 7101357e20 made the name tag above the fighter bounce. Cost ~+0.14 ms per
 * rollback tick (fast bench). SSBU_RB_SKIPF=71022df110,71022dec30,71022dc3d0,7101357e20,7101358ef0,710375ea70: the 0.2.58 list.
 * 0.2.85 (fix/rb-fighter-desync-0285): 7101358ef0 is no longer skipped: a re-run pass needs it with Ice Climbers. Skipped, the re-run of a
 * frame after a rollback moved the script random generators one frame later than the game that did not roll back (fighters' lines equal,
 * generators not): DESYNC at the first rollback after an input change, frames 5-25 (field: 35 of 37 ranked Ice Climbers matches; its 11/11
 * check was a pair without Ice Climbers). Pairs ice_climber vs mario: skipped -> DESYNC at frame 5 / 12 / 25, kept -> IDENTICAL.
 * SSBU_RB_SKIPF=71022df110,71022dc3d0,7101358ef0,710375ea70: the 0.2.84 list) */
/* (13.0.5) the same list as numbers, so that tools/port/ga_sigs.py and verify_13_0_5.py see them: GA() at hook_install; they are in
 * g_code_13_0_5 (found on a 13.0.5 dump, same code at the same address). Before, GA() stopped a 13.0.5 game when the online rollback started. */
static const uint64_t g_rbg_skipf_def_a[] = {0x71022df110ull, 0x71022dc3d0ull, 0x710375ea70ull};      /* (the same entries, in the same order, as g_rbg_skipf_def) */
/* (rb-8ms 13/11) THE LOST-RENDER-JOBS FREEZE (ROLLBACK_STATO 5.2): a render dispatch job (loop 0x7103816180) takes a command buffer object
 * of the frame's pool and begins its recording (f_71037f5160); the begin REFUSES (0xf0044009) when the object's byte + 0xa0 still says
 * "recording" (it is cleared only when main's submission f_71037f0590 ends that object's recording), and the job then ends WITHOUT its
 * done (0x710381643c): main waits in f_710384f460 for good ("submitted 4, done 2": one job per render dispatch thread). In the game a
 * pool object comes back only after its recording was ended; a recording begun in frames that a rollback threw away (or a pool index
 * and a flag from two different moments) leaves such an object behind. SSBU_RB_CBGUARD (default 1, 0 = off): in a rollback match, a
 * render dispatch thread's begin on an object still marked as recording first ends that stale recording (the byte cleared: the host
 * buffer is reset by the begin anyway), counted and logged; the job then records and reports done as in the game. A submission that
 * meets such an object later finds it not recording and leaves it out (as the game does for any object not recording). */
static ImportFn g_rbg_cbg_orig, g_rbg_cbg_porig; static long long g_rbg_cbg_n, g_rbg_cbg_dup;
/* (diagnosis) the pool f_71038514f0(out, pool, size) took the object from, per thread: when the guard fires, where that object is in the
 * pool's vector (+0x30 data, +0x38 size, +0x248 next index): a pool holding the same object twice gives it to two jobs of one frame */
static __declspec(thread) uint64_t t_cbg_pool;
static void rbg_cbg_phook(Ctx *c, void *user) { (void)user; t_cbg_pool = c->x[1]; g_rbg_cbg_porig(c); }
static void rbg_cbg_hook(Ctx *c, void *user) {
    (void)user; uint64_t o = c->x[1];
    if (g_rbg_in_match == 1 && g_rg_ready && o && *(volatile uint8_t *)(uintptr_t)(o + 0xa0)) {
        const char *guest_thread_name_of(DWORD tid); const char *nm = guest_thread_name_of(GetCurrentThreadId());
        if (nm && strstr(nm, "render dispatch")) {
            void r1_wrote(uint64_t a, uint64_t n); r1_wrote(o + 0xa0, 1); *(volatile uint8_t *)(uintptr_t)(o + 0xa0) = 0;
            g_rbg_cbg_n++;
            {   uint64_t p = t_cbg_pool, d = p ? rd64(p + 0x30) : 0, n = p ? rd64(p + 0x38) : 0, ix = p ? rd64(p + 0x248) : 0; char pos[160]; int at = 0, k = 0; pos[0] = 0;
                for (uint64_t i = 0; d && i < n && i < 512; i++) if (rd64(d + 8 * i) == o) { k++; if (at < 140) at += snprintf(pos + at, sizeof pos - at, " %llu", (unsigned long long)i); }
                if (k > 1) g_rbg_cbg_dup++;
                if (g_rbg_cbg_n <= 20) LOG("r1: RB NET: CBGUARD pool %llx: size %llu, next index %llu, the object at index%s (%d times)\n", (unsigned long long)p, (unsigned long long)n, (unsigned long long)ix, pos, k); }
            if (g_rbg_cbg_n <= 20 || g_rbg_cbg_n % 100 == 0) LOG("r1: RB NET: CBGUARD: a render dispatch job's command buffer object %llx was still marked as recording at frame %lld (pass %d, left %d): its stale recording ended, the job goes on (%lld so far)\n",
                (unsigned long long)o, g_ff, g_ra_phase, g_rgs_left, g_rbg_cbg_n);
        }
    }
    g_rbg_cbg_orig(c);
}
static void rbg_cbg_init(void) {
    const char *e = getenv("SSBU_RB_CBGUARD"); if (e && e[0] == '0') return;
    const char *hook_error(void);                       /* (29/12) the guard itself needs the first hook only; the second is for the diagnosis: each told apart, with the reason */
    int a = hook_install(GA(0x71037f5160ull), rbg_cbg_hook, NULL, &g_rbg_cbg_orig);
    LOG("r1: RB NET: render dispatch command buffer guard (SSBU_RB_CBGUARD): %s%s\n", a ? "on" : "hook FAILED: ", a ? "" : hook_error());
    if (a && !hook_install(GA(0x71038514f0ull), rbg_cbg_phook, NULL, &g_rbg_cbg_porig)) LOG("r1: RB NET: SSBU_RB_CBGUARD: its diagnosis hook FAILED: %s\n", hook_error());
}
/* (rb-8ms 2026-11-13, the owner's decision) SSBU_RB_LIGHTVILL: Smashville's villagers. The stage's villager manager (made at
 * 71026abe48: + 0x30 = the time-of-day group of stage + 0x870, from the hour / minute / day of week the stage set-up read: 4-7, 8-15,
 * 16-18, 19-22 and Saturday 19:30-24, 23-3) is filled by f_71026b3980(manager, sub): sub = stage + 0x9b, the stage variation byte the
 * set-up drew (match block stage area, the host's in a rollback match); row group * 5 + sub of a table of 8 villager ids picks which
 * villagers walk the town (f_71026b4b30, one per slot). The walking ones (update 71026b0410 -> skeleton animation 71026b1500) are
 * the heavy part of Smashville's re-run passes (~1 ms of the rollback tick). In a rollback match (rbn_rb_agreed: agreed online /
 * room match, or the loop test) the sub passed here is replaced by a light one; the stage's own byte, every draw of every generator
 * and the stage set-up are untouched (only the argument of this call changes). Value: unset / 1 = LV_DEFAULT, 0 = off, s<k> = sub k
 * (test). SSBU_RB_LIGHTVILL_LOG=1: the row's ids at every call. */
#define LV_DEFAULT 0
static ImportFn g_rbg_lv_orig; static int g_rbg_lv = -2;
static void rbg_lv_hook(Ctx *c, void *user) {
    (void)user;
    uint64_t m = c->x[0]; int sub = (int)(int8_t)c->x[1], grp = (int)(int8_t)rd8(m + 0x30), to = sub;
    int rbn_rb_agreed(void);
    if (g_rbg_lv >= 0 && rbn_rb_agreed()) to = g_rbg_lv;
    {   uint64_t t = rd64(m + 0x10), tb = t ? rd64(t + 0xb8) : 0, te = t ? rd64(t + 0xc0) : 0; long long rows = tb && te > tb ? (long long)((te - tb) / 32) : 0;
        char ids[2][96]; for (int k = 0; k < 2; k++) { int r = grp * 5 + (k ? to : sub), at = 0; ids[k][0] = 0;
            for (int s = 0; s < 8 && r >= 0 && r < rows; s++) at += snprintf(ids[k] + at, sizeof ids[k] - at, " %d", (int)rd32(tb + (uint64_t)r * 32 + (uint64_t)s * 4)); }
        LOG("r1: LIGHTVILL: Smashville villagers: time group %d, stage variation %d%s (ids%s)%s%s%s\n", grp, sub, to != sub ? " -> forced" : "", ids[0],
            to != sub ? " -> " : "", to != sub ? "" : "", to != sub ? ids[1] : ""); }
    c->x[1] = (uint64_t)(int64_t)to;
    g_rbg_lv_orig(c);
}
static void rbg_lv_init(void) {
    const char *e = getenv("SSBU_RB_LIGHTVILL");
    g_rbg_lv = !e || !e[0] || !strcmp(e, "1") ? LV_DEFAULT : (e[0] == 's' && e[1] >= '0' && e[1] <= '4') ? e[1] - '0' : -1;
    LOG("r1: RB NET: Smashville light villagers in rollback matches (SSBU_RB_LIGHTVILL): %s, hook %s\n", g_rbg_lv >= 0 ? "on" : "off", hook_install(GA(0x71026b3980ull), rbg_lv_hook, NULL, &g_rbg_lv_orig) ? "on" : "FAILED");
}
/* (rb-8ms 2026-11-13, test) SSBU_RB_GENLOG=<n>: the game's global generators (0x71052381b0 .. + 0x20) at the safe point of every
 * n-th frame, real and re-run passes (the last line of a frame is its final value): forced / not forced runs compared */
static int g_rbg_genlog = -1;
static void rbg_genlog(long long i) {
    if (g_rbg_genlog < 0) { const char *e = getenv("SSBU_RB_GENLOG"); g_rbg_genlog = e ? atoi(e) : 0; }
    if (g_rbg_genlog <= 0 || i % g_rbg_genlog) return;
    uint64_t g = GA(0x71052381b0ull);
    LOG("r1: GENLOG frame %lld %s: %08x %08x %08x %08x | %08x %08x %08x %08x\n", i, g_ra_phase == 2 ? "rerun" : "real", rd32(g), rd32(g + 4), rd32(g + 8), rd32(g + 12), rd32(g + 16), rd32(g + 20), rd32(g + 24), rd32(g + 28));
}
/* (diagnosis, HERO_CRASH_0812) SSBU_RB_HEROLOG=1: Hero's (lua2cpp_brave at 0x7201c00000) static local of f_7201c34900: guard
 * 0x7201ed9448 and lib::L2CValue 0x7201ed9408 (type, pointer) and the first 0x48 bytes of the table it points to, at every safe point
 * (real and re-run passes) when any of it changed, and after every ring load. The crash family f_7103734590 copies an element of that
 * table. SSBU_RB_HEROLOG_AT=<guard hex>,<value hex>: other addresses (the module loaded elsewhere). Off by default. */
static int g_rbg_hl = -1; static uint64_t g_rbg_hl_g = 0x7201ed9448ull, g_rbg_hl_v = 0x7201ed9408ull; static uint8_t g_rbg_hl_last[16 + 8 + 0x48 + 32];
static int rbg_hl_ok(uint64_t a, size_t n) {
    MEMORY_BASIC_INFORMATION m;
    if (a < 0x10000 || a > 0x7fffffff0000ull || !VirtualQuery((void *)(uintptr_t)a, &m, sizeof m)) return 0;
    if (m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !m.Protect) return 0;
    return a + n <= (uint64_t)(uintptr_t)m.BaseAddress + m.RegionSize;
}
static void rbg_herolog(const char *why, long long i) {
    if (g_rbg_hl < 0) { const char *e = getenv("SSBU_RB_HEROLOG"); g_rbg_hl = e ? atoi(e) : 0;
        e = getenv("SSBU_RB_HEROLOG_AT"); if (e) { g_rbg_hl_g = strtoull(e, NULL, 16); e = strchr(e, ','); if (e) g_rbg_hl_v = strtoull(e + 1, NULL, 16); } }
    if (!g_rbg_hl || !rbg_hl_ok(g_rbg_hl_g, 8) || !rbg_hl_ok(g_rbg_hl_v, 16)) return;
    uint8_t cur[sizeof g_rbg_hl_last]; memset(cur, 0, sizeof cur);
    memcpy(cur, (void *)(uintptr_t)g_rbg_hl_v, 16); memcpy(cur + 16, (void *)(uintptr_t)g_rbg_hl_g, 8);
    uint64_t p = *(uint64_t *)(cur + 8); int tok = p && rbg_hl_ok(p, 0x48);
    if (tok) memcpy(cur + 24, (void *)(uintptr_t)p, 0x48);
    uint64_t vb = tok ? *(uint64_t *)(cur + 24 + 8) : 0; int vok = vb && rbg_hl_ok(vb, 32);      /* (+8: the table's array part, if it is a vector) */
    if (vok) memcpy(cur + 24 + 0x48, (void *)(uintptr_t)vb, 32);
    if (why[0] != 'L' && !memcmp(cur, g_rbg_hl_last, sizeof cur)) return;
    if (g_rbg_hl >= 2 && why[0] == 'S' && g_ra_phase != 2 && !g_rbg_hl_force && !g_rbg_hl_last[16] && cur[16]) g_rbg_hl_force = i;
    memcpy(g_rbg_hl_last, cur, sizeof cur);
    char t[512]; int at = 0; const uint64_t *q = (const uint64_t *)(cur + 24);
    for (int k = 0; k < 9 && tok; k++) at += snprintf(t + at, sizeof t - at, " %llx", (unsigned long long)q[k]);
    if (vok) { const uint64_t *w = (const uint64_t *)(cur + 24 + 0x48); at += snprintf(t + at, sizeof t - at, " | [+8][0..1] %llx %llx %llx %llx", (unsigned long long)w[0], (unsigned long long)w[1], (unsigned long long)w[2], (unsigned long long)w[3]); }
    {   uint64_t o = g_rbg_hl_v - 0x7100000000ull; int pm = pm2 && *pm2 ? (*pm2)[o >> 12] : -1, ph = g_m2h ? g_m2h[o >> 12] : -1, lv = -1, lg = -1;
        if (g_bm2) { lv = g_bm2[o >> 12] >> (o >> 8 & 15) & 1; o = g_rbg_hl_g - 0x7100000000ull; lg = g_bm2[o >> 12] >> (o >> 8 & 15) & 1; }
        at += snprintf(t + at, sizeof t - at, " | marks: page dll %d other %d, block of the value %d, guard %d (loads by blocks %d)", pm, ph, lv, lg, g_lines); }
    LOG("r1: HEROLOG %s frame %lld pass %s left %d: guard %016llx value type %llx ptr %llx table%s%s\n", why, i,
        g_ra_phase == 2 ? "rerun" : "real", g_ra_phase == 2 ? g_rgs_left : 0, (unsigned long long)*(uint64_t *)(cur + 16),
        (unsigned long long)*(uint64_t *)cur, (unsigned long long)p, tok ? ":" : " (not readable)", t);
}
static void rbg_skipf_init(void) {
    rbg_cbg_init();
    rbg_lv_init();
    const char *e = getenv("SSBU_RB_SKIPF"); if (!e) e = g_rbg_skipf_def;
    { const char *l = getenv("SSBU_RB_SKIPF_LAST"); if (l && l[0] == '0') g_rbg_skf_last = 0; }
    int def = e == g_rbg_skipf_def, di = 0;
    while (e && *e && g_rbg_nskf < 32) {
        int nl = !def && *e == '~'; if (nl) e++;
        uint64_t a = def ? (di < (int)(sizeof g_rbg_skipf_def_a / sizeof *g_rbg_skipf_def_a) ? g_rbg_skipf_def_a[di++] : 0) : strtoull(e, NULL, 16); if (!a) break;
        RbgSkipF *s = &g_rbg_skf[g_rbg_nskf]; s->a = a; s->nonlast = nl;
        if (hook_install(GA(a), rbg_skipf_hook, s, &s->orig)) g_rbg_nskf++;
        LOG("r1: RB NET: skipped in re-run passes%s: %llx\n", nl ? " but the last" : "", (unsigned long long)a);
        e = strchr(e, ','); if (e) e++;
    }
}
/* (rollback 8 ms) THREAD PLACEMENT. Windows moves the main thread between cores and CCXs; each move loses its caches. In a rollback match: main alone on one physical core (its SMT
 * sibling left free), the page copy helpers and the task workers on the other cores of the same L3, everything else of the game on the rest. Measured on the Ryzen 5 3600: main's CPU -10 % in real passes, -6 % in
 * re-run passes, rollback tick -0.7 ms, normal tick -0.35 ms (alternated). Off with fewer than 4 cores, or SSBU_RB_PIN=0; given back at the end of the match.
 * SSBU_RB_PIN=main,copy,workers,dispatch,other: hex masks (test). */
static int g_rbg_pinned; static unsigned long long g_rbg_pm[5]; static unsigned long long g_rbg_main_core;
/* (round 16) SSBU_RB_PIN_SOFT (default 0 = as before: main hard-pinned to ONE logical CPU). With that hard mask any other program's thread of
 * main's priority or higher that runs on the same CPU (an encoder, another game, the second game of a pair on one PC: round 15) takes main's
 * time and Windows may not move main elsewhere. The other threads keep today's masks in every mode.
 *   =1 main's hard mask is its whole physical core (both logical CPUs on SMT);
 *   =2 main has no hard mask (the process mask): the same CPU is its IDEAL processor (Windows keeps it there while it is free, moves it when not);
 *   =3 main on a CPU set of that one CPU (SetThreadSelectedCpuSets) instead of a hard mask;
 *   =4 as 2 but main's hard mask is its L3 (its core + the copy helpers' cores): it may move, but not off its caches' CCX;
 *   =5 as 1 for main, and NO hard mask for any other thread (copy helpers, task workers, render dispatch, the rest: the process mask; the
 *      copy helpers' L3 switch SSBU_RB_COPYCCX and the task workers' move SSBU_RB_TWMOVE off). Round 16: under a load on every CPU the hard
 *      masks of those threads made the rollback tick 20-24 ms, with no placement at all 8.8.
 * With a mode on, a line every 600 safe points says on which CPUs main ran.
 * Round 16 (Ryzen 5 3600, BF bench, rollback tick ms / rollback-segment frames > 17.5 ms; neon93\r16): no load: hard 6.67 / 6.54, =1 6.56 / 6.68,
 * =2 8.48 (main wanders over all CPUs), =3 6.55, =5 8.65. One busy thread at main's priority on main's CPU: hard 7.48 / 351 frames (normal match
 * tick 3.7 -> 7.4), =1 7.05 / 31 (main moves to its SMT sibling), =2 8.17 / 34, =3 7.32 / 322 (a CPU set is as hard as the mask), =5 7.40.
 * Ten busy threads (all CPUs): hard 21.9, =1 24.6, =3 23.0, =4 20.0, =5 8.7 (SSBU_RB_PIN=0: 8.8). Candidate for the default: =1. */
static int g_rbg_soft = -1; static unsigned long long g_rbg_l3; static long long g_rbg_cpu_n[64]; static DWORD g_rbg_ideal_old = (DWORD)-1;
static int rbg_adapt_on(void);                          /* (round 17, SSBU_RB_PIN_ADAPT, below rbg_pin) */
static int rbg_soft_mode(void) { if (g_rbg_soft < 0) { const char *e = getenv("SSBU_RB_PIN_SOFT"); g_rbg_soft = e ? atoi(e) : rbg_adapt_on() ? 1 : 0; if (g_rbg_soft < 0 || g_rbg_soft > 5) g_rbg_soft = 0; } return g_rbg_soft; }
static void rbg_pin_apply(unsigned long long mm, unsigned long long mc, unsigned long long mw, unsigned long long md, unsigned long long mo);
#ifdef _WIN32
static void rbg_soft_main(unsigned long long mm) {      /* main's placement for SSBU_RB_PIN_SOFT 1-5 (after rbg_pin_apply gave it the hard one-CPU mask) */
    int cpu = 0; while (cpu < 63 && !(mm >> cpu & 1)) cpu++;
    DWORD_PTR pa = 0, sa = 0; GetProcessAffinityMask(GetCurrentProcess(), &pa, &sa);
    HANDLE me = GetCurrentThread(); int md = g_rbg_soft; unsigned long long hm = pa;
    if (md == 1 || md == 5) hm = g_rbg_main_core && (g_rbg_main_core & mm) ? g_rbg_main_core : mm;
    if (md == 5) { g_rg_copy_ccx = 0; g_rbg_pm[1] = g_rbg_pm[2] = g_rbg_pm[3] = g_rbg_pm[4] = pa; rbg_pin_apply(0, pa, pa, pa, pa); }      /* the others: no hard mask */
    else if (md == 4) hm = g_rbg_l3 && (g_rbg_l3 & mm) ? g_rbg_l3 : pa;
    SetThreadAffinityMask(me, (DWORD_PTR)hm);
    if (md == 2 || md == 4) { PROCESSOR_NUMBER pn = {0}; pn.Group = 0; pn.Number = (BYTE)cpu; PROCESSOR_NUMBER old = {0}; if (SetThreadIdealProcessorEx(me, &pn, &old)) g_rbg_ideal_old = old.Number; }
    if (md == 3) {
        ULONG len = 0, id = 0; int found = 0; GetSystemCpuSetInformation(NULL, 0, &len, GetCurrentProcess(), 0);
        uint8_t *buf = len ? malloc(len) : NULL;
        if (buf && GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)buf, len, &len, GetCurrentProcess(), 0))
            for (ULONG at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= len; ) { PSYSTEM_CPU_SET_INFORMATION s = (PSYSTEM_CPU_SET_INFORMATION)(buf + at); if (!s->Size) break;
                if (s->Type == CpuSetInformation && s->CpuSet.Group == 0 && s->CpuSet.LogicalProcessorIndex == cpu) { id = s->CpuSet.Id; found = 1; } at += s->Size; }
        free(buf);
        if (!found || !SetThreadSelectedCpuSets(me, &id, 1)) { SetThreadAffinityMask(me, (DWORD_PTR)mm); hm = mm; LOG("r1: RB NET: SSBU_RB_PIN_SOFT=3: no CPU set for CPU %d, main hard-pinned as by default\n", cpu); }
    }
    memset(g_rbg_cpu_n, 0, sizeof g_rbg_cpu_n);
    LOG("r1: RB NET: SSBU_RB_PIN_SOFT=%d: main's hard mask %llx%s, CPU %d %s\n", md, hm, md == 3 ? " + CPU set" : "", cpu,
        md == 1 ? "(its whole core)" : md == 5 ? "(its whole core; no other thread placed)" : md == 3 ? "(its only CPU set)" : "(its ideal processor)");
}
void rbg_soft_report(int every) {                      /* main's CPUs at the safe points since the last report (every <every> of them; 0 = now), then counted again */
    long long t = 0; for (int k = 0; k < 64; k++) t += g_rbg_cpu_n[k];
    if (!t || (every && t < every)) return;
    char b[512]; int at = 0; for (int k = 0; k < 64 && at < 480; k++) if (g_rbg_cpu_n[k]) at += snprintf(b + at, sizeof b - at, " cpu%d %.1f%%", k, 100.0 * g_rbg_cpu_n[k] / t);
    LOG("r1: RB NET: SSBU_RB_PIN_SOFT=%d: main's ticks by CPU (%lld):%s\n", g_rbg_soft, t, b); memset(g_rbg_cpu_n, 0, sizeof g_rbg_cpu_n);
}
static void rbg_soft_unpin(void) {                      /* the match is over: main's CPUs, and its ideal processor / CPU set given back */
    rbg_soft_report(0);
    if (g_rbg_soft == 3) SetThreadSelectedCpuSets(GetCurrentThread(), NULL, 0);
    if (g_rbg_ideal_old != (DWORD)-1) { PROCESSOR_NUMBER pn = {0}; pn.Number = (BYTE)g_rbg_ideal_old; SetThreadIdealProcessorEx(GetCurrentThread(), &pn, NULL); g_rbg_ideal_old = (DWORD)-1; }
}
#else                                                      /* (a Windows thing: processor sets, ideal processors) */
static void rbg_soft_main(unsigned long long mm) { (void)mm; }
void rbg_soft_report(int every) { (void)every; }
static void rbg_soft_unpin(void) {}
#endif
#ifndef _WIN32                                             /* macOS places threads by their QoS class, not by core; Linux: left to the system, until placing them is measured there */
static int rbg_pin_topology(unsigned long long m[5]) { (void)m; return 0; }
#else
static int rbg_pin_topology(unsigned long long m[5]) {
    DWORD len = 0; GetLogicalProcessorInformationEx(RelationAll, NULL, &len);
    uint8_t *buf = malloc(len); if (!buf || !GetLogicalProcessorInformationEx(RelationAll, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) { free(buf); return 0; }
    unsigned long long core[64], l3 = 0; int nc = 0;
    for (uint8_t *p = buf; p < buf + len; p += ((PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)p)->Size) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX x = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)p;
        if (x->Relationship == RelationProcessorCore && nc < 64 && x->Processor.GroupMask[0].Group == 0) core[nc++] = x->Processor.GroupMask[0].Mask;
        else if (x->Relationship == RelationCache && x->Cache.Level == 3 && !l3 && x->Cache.GroupMask.Group == 0) l3 = x->Cache.GroupMask.Mask;
    }
    free(buf);
    if (nc < 4) return 0;
    if (!l3) for (int i = 0; i < nc; i++) l3 |= core[i];
    g_rbg_l3 = l3;                                      /* (round 16, SSBU_RB_PIN_SOFT=4) */
    int in = 0, lastc = -1; unsigned long long all = 0, rest = 0;
    for (int i = 0; i < nc; i++) { all |= core[i]; if ((core[i] & l3) == core[i]) { in++; lastc = i; } }
    if (in < 3) return 0;
    unsigned long long same = 0; for (int i = 0; i < nc; i++) if ((core[i] & l3) == core[i] && i != lastc) same |= core[i];
    rest = all & ~core[lastc]; if (all & ~l3) rest = all & ~l3;
    m[0] = core[lastc] & (~core[lastc] + 1); m[1] = same; m[2] = same; m[3] = rest; m[4] = rest;
    g_rbg_main_core = core[lastc];                         /* (feat/rb-start, SSBU_RB_LAZY_AVOID) main's whole core (both logical CPUs) */
    /* (rb-8ms 2026-11-11) SSBU_RB_COPYCCX (default on, =0 off): with a second L3 (all & ~l3), the page copy helpers do the LOADS there (captures stay on main's L3) and main copies
     * nothing in a load (rg_cpmain, r1_ring.c rg_helpers_on): a load's 14 MB passing through the helpers' L2 on main's L3 (and main's own share) made the first re-run pass
     * after it ~0.3 ms slower (test SSBU_RB_TEST_PERTURB=8: a 14 MB copy on the helpers between two re-run passes cost the second +0.7 ms
     * on main's L3, +0.15 on the other one). */
    {   static int cc = -1; if (cc < 0) { const char *e = getenv("SSBU_RB_COPYCCX"); cc = !(e && e[0] == '0'); }
        if (cc && (all & ~l3)) { g_rg_cm_same = same; g_rg_cm_other = all & ~l3; g_rg_cm_cur = 0; g_rg_copy_ccx = 1; } }
    {   const char *e = getenv("SSBU_RB_CAPMASK"); unsigned long long cm = e ? strtoull(e, NULL, 16) : 0;      /* (rb-8ms, test) the copy helpers' mask for captures */
        if (cm && g_rg_copy_ccx) { g_rg_cm_same = cm; m[1] = cm; } }
    return 1;
}
#endif
static void rbg_pin_apply(unsigned long long mm, unsigned long long mc, unsigned long long mw, unsigned long long md, unsigned long long mo) {
    if (mm) SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)mm);
    for (int k = 0; mc && k < g_ncp; k++) if (g_cp_h[k]) SetThreadAffinityMask(g_cp_h[k], (DWORD_PTR)mc);
    Ctx *tc; const char *nm; HANDLE h; DWORD me = GetCurrentThreadId();
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) {
        if (!h || GetThreadId(h) == me || !nm) continue;
        unsigned long long m = strstr(nm, "TaskWorker") ? mw : (strstr(nm, "render dispatch") || strstr(nm, "GraphicsDevice")) ? md : mo;
        if (m) SetThreadAffinityMask(h, (DWORD_PTR)m);
    }
    /* (rb-8ms 2026-11-11) the HOST render thread (nvn_gl.c: it replays the submitted command lists, ~3-4 ms of the real pass just thrown
     * away while the rollback runs) was not placed: Windows could put it beside main (main's SMT sibling, left free on purpose) or on
     * the copy helpers' cores. With its queue drained before the load (test SSBU_RB_TEST_DRAIN=1) the re-run passes ran 0.6 ms and the
     * recapture 0.2 ms faster. It goes with the render dispatch thread. SSBU_RB_PINRENDER=0: not placed. */
    {   static int pr = -1; if (pr < 0) { const char *e = getenv("SSBU_RB_PINRENDER"); pr = !(e && e[0] == '0'); }
        unsigned long nvn_render_tid(void); DWORD rt = (DWORD)nvn_render_tid();
        if (pr && rt && md) { HANDLE rh = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, rt); if (rh) { SetThreadAffinityMask(rh, (DWORD_PTR)md); CloseHandle(rh); } } }
}
/* (round 14) SSBU_RB_TWMOVE (DEFAULT 1 = the copy helpers' load mask; =<hex mask> that mask; =0 off): the task workers on the other L3 (the copy helpers' load mask) from a
 * rollback's load to the end of its last re-run pass, back on their own mask for the real passes. Bench r14m2: workers on fc0 all the time
 * (SSBU_RB_PIN_TW=fc0, b14t2) made the re-run passes faster (rr 2.31 -> 2.15 BF, 2.73 -> 2.59 TaC) but the real pass slower (+0.15..0.2 M
 * cycles: the render preparation jobs of its start read main's data) and the hold before the load slower (+0.07). Moved only for the
 * rollback (chain182, r14m3, alternated n2): six-stage mean 7.064 -> 6.878 (-0.19, every stage better: rr -0.14..-0.30), real pass as before */
static int g_rbg_twm = -1; static unsigned long long g_rbg_twm_mask; static int g_rbg_tw_moved; static long long g_rbg_twm_n;
static void rbg_tw_mask(unsigned long long mk) {
    Ctx *tc; const char *nm; HANDLE h;
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) if (h && nm && strstr(nm, "TaskWorker")) SetThreadAffinityMask(h, (DWORD_PTR)mk);
}
static void rbg_tw_move(int out) {
    if (g_rbg_twm < 0) { const char *e = getenv("SSBU_RB_TWMOVE"); g_rbg_twm = 1;      /* (default on from round 14) */
        if (e && *e) { unsigned long long v = strtoull(e, NULL, 16); g_rbg_twm = v != 0; g_rbg_twm_mask = v > 1 ? v : 0; } }
    if (!g_rbg_twm || !g_rbg_pinned || !g_rbg_pm[2] || g_rbg_soft == 5) return;      /* (round 16) SSBU_RB_PIN_SOFT=5: the workers not moved */
    unsigned long long other = g_rbg_twm_mask ? g_rbg_twm_mask : g_rg_cm_other;
    if (!other) return;
    if (out && !g_rbg_tw_moved) { rbg_tw_mask(other); g_rbg_tw_moved = 1; g_rbg_twm_n++; }
    else if (!out && g_rbg_tw_moved) { rbg_tw_mask(g_rbg_pm[2]); g_rbg_tw_moved = 0; }
}
static void rbg_pin(int on) {
    if (on) {
        const char *e = getenv("SSBU_RB_PIN"); if (e && e[0] == '0' && !e[1]) return;
        unsigned long long *m = g_rbg_pm;
        if (e) { if (sscanf(e, "%llx,%llx,%llx,%llx,%llx", &m[0], &m[1], &m[2], &m[3], &m[4]) != 5) return; }
        else if (!rbg_pin_topology(m)) return;
        /* (round 14, TEST) SSBU_RB_PIN_TW=<hex mask>: the task workers' mask only (the rest, COPYCCX included, from the topology as by default).
         * PMC r14_pmc_bf1: in the start of a real pass main runs ~58% of the render preparation jobs (71035c3fd0), TaskWorker1 / TaskWorker2
         * the rest, on the copy helpers' 4 logical CPUs (2 cores) */
        {   const char *t = getenv("SSBU_RB_PIN_TW"); if (t && *t) { unsigned long long tw = strtoull(t, NULL, 16); if (tw) m[2] = tw; } }
        rbg_pin_apply(m[0], m[1], m[2], m[3], m[4]); g_rbg_pinned = 1;
        if (rbg_soft_mode() && m[0]) rbg_soft_main(m[0]);      /* (round 16) SSBU_RB_PIN_SOFT */
        if (g_lb_avoid_on) g_lb_avoid = g_rbg_main_core ? g_rbg_main_core : m[0];      /* (feat/rb-start) the lazy base's copy threads keep off main's core */
        LOG("r1: RB NET: threads placed: main %llx, copy helpers %llx, task workers %llx, render dispatch %llx, others %llx\n", m[0], m[1], m[2], m[3], m[4]);
    } else if (g_rbg_pinned) {
        g_rg_copy_ccx = 0; g_rbg_tw_moved = 0; g_lb_avoid = 0;
        if (g_rbg_soft > 0) rbg_soft_unpin();          /* (round 16) */
        DWORD_PTR pa = 0, sa = 0; GetProcessAffinityMask(GetCurrentProcess(), &pa, &sa); g_rbg_pinned = 0;
        rbg_pin_apply(pa, pa, pa, pa, pa);
    }
}
/* (round 17) SSBU_RB_PIN_ADAPT (default 0 = off, placement as rbg_pin decides for the whole match). =1: while the PC is calm the placement of
 * SSBU_RB_PIN_SOFT=1 (main on its whole core, the other threads as by default; an explicit SSBU_RB_PIN_SOFT still wins); every 250 ms, at
 * the safe point, the CPU time OTHER programs used (GetSystemTimes minus this process's GetProcessTimes, as a share of all logical CPUs).
 * Two samples in a row at or over HI (default 25 %: 3 CPUs of 12), or one at or over twice HI: every hard mask is dropped (rbg_pin(0): all
 * threads on the process mask, as SSBU_RB_PIN=0). Back to the placement only after CALM s (default 4) with every sample under LO (default
 * 12 %); a drop again within 30 s of coming back doubles the calm time needed (at most 64 s), 30 s placed without a drop sets it back.
 * Quick to drop, slow to come back: under a load on every CPU any placement made the rollback tick 20-24 ms and no placement 8.8 (round 16),
 * while a wrong drop on a calm PC only costs the placement's gain; a load that comes and goes every few seconds keeps it dropped. Only where threads run changes, never what they compute (the copy helpers' L3 switch and
 * main's copy share follow g_rg_copy_ccx as with SSBU_RB_PIN=0). Tuning (test): SSBU_RB_PIN_ADAPT_HI / _LO (percent), _CALM (s).
 * Measured on the Ryzen 5 3600: OPTIMIZZAZIONE_GIOCO_1912.md round 17. */
static int g_rbg_adapt = -1, g_rbg_ad_active, g_rbg_ad_drop, g_rbg_ad_hot, g_rbg_ad_ncpu;
static double g_rbg_ad_hi = 0.25, g_rbg_ad_lo = 0.12, g_rbg_ad_calm_s = 4.0, g_rbg_ad_calm_k = 1, g_rbg_ad_t_back, g_rbg_ad_t, g_rbg_ad_t_drop, g_rbg_ad_calm_t, g_rbg_ad_drop_ms, g_rbg_ad_max, g_rbg_ad_sum;
static unsigned long long g_rbg_ad_sys, g_rbg_ad_proc; static long long g_rbg_ad_n, g_rbg_ad_ndrop, g_rbg_ad_nback;
static int rbg_adapt_on(void) {
    if (g_rbg_adapt < 0) { const char *e = getenv("SSBU_RB_PIN_ADAPT"); g_rbg_adapt = e && e[0] ? atoi(e) : 2; if (g_rbg_adapt < 0) g_rbg_adapt = 0;
        if (g_rbg_adapt == 2) g_rbg_ad_hi = 0.40;       /* (round 18) =2: 40 % (2 busy threads or a BELOW_NORMAL encoder on 4 still gain from the placement) */
        if ((e = getenv("SSBU_RB_PIN_ADAPT_HI")) && atof(e) > 0) g_rbg_ad_hi = atof(e) / 100.0;
        if ((e = getenv("SSBU_RB_PIN_ADAPT_LO")) && atof(e) > 0) g_rbg_ad_lo = atof(e) / 100.0;
        if ((e = getenv("SSBU_RB_PIN_ADAPT_CALM")) && atof(e) > 0) g_rbg_ad_calm_s = atof(e); }
    return g_rbg_adapt;
}
static unsigned long long rbg_ft(FILETIME f) { return (unsigned long long)f.dwHighDateTime << 32 | f.dwLowDateTime; }
static int g_rbg_ad_log = -1; static unsigned long long g_rbg_ad_su, g_rbg_ad_pu;      /* (round 18) user times (=2), SSBU_RB_PIN_ADAPT_LOG (test) */
static int rbg_adapt_sample(double *frac) {             /* other programs' share of all logical CPUs since the last sample; 0 = no number yet */
    FILETIME si, sk, su, pc, pe, pk, pu;
    if (!GetSystemTimes(&si, &sk, &su) || !GetProcessTimes(GetCurrentProcess(), &pc, &pe, &pk, &pu)) return 0;
    unsigned long long sys = rbg_ft(sk) + rbg_ft(su) - rbg_ft(si), pr = rbg_ft(pk) + rbg_ft(pu); double t = now_ms();      /* (kernel time includes idle) */
    int ok = g_rbg_ad_t > 0 && t > g_rbg_ad_t + 1.0;
    if (ok) { double o = ((double)(long long)(sys - g_rbg_ad_sys) - (double)(long long)(pr - g_rbg_ad_proc)) / 1e4 / (t - g_rbg_ad_t) / g_rbg_ad_ncpu;
        if (g_rbg_adapt == 2)                           /* (round 18) =2: other programs' USER time only (their kernel share was the noisy part) */
            o = ((double)(long long)(rbg_ft(su) - g_rbg_ad_su) - (double)(long long)(rbg_ft(pu) - g_rbg_ad_pu)) / 1e4 / (t - g_rbg_ad_t) / g_rbg_ad_ncpu;
        *frac = o < 0 ? 0 : o > 1 ? 1 : o;
        if (g_rbg_ad_log > 0) {                         /* (round 18, TEST) SSBU_RB_PIN_ADAPT_LOG=1: every sample, other programs' user / kernel share and our own */
            unsigned long long su2 = rbg_ft(su), pu2 = rbg_ft(pu); double w = 1e4 * (t - g_rbg_ad_t) * g_rbg_ad_ncpu;
            double oa = ((double)(long long)(sys - g_rbg_ad_sys) - (double)(long long)(pr - g_rbg_ad_proc)) / w, ou = ((double)(long long)(su2 - g_rbg_ad_su) - (double)(long long)(pu2 - g_rbg_ad_pu)) / w;
            LOG("r1: RB NET: SSBU_RB_PIN_ADAPT sample: other %.1f%% (user %.1f%%, kernel %.1f%%), this game %.1f%% of the %d CPUs, %.0f ms\n", 100 * oa,
                100 * ou, 100 * (oa - ou), 100 * (double)(long long)(pr - g_rbg_ad_proc) / w, g_rbg_ad_ncpu, t - g_rbg_ad_t); }
    }
    if (g_rbg_ad_log < 0) { const char *e = getenv("SSBU_RB_PIN_ADAPT_LOG"); g_rbg_ad_log = e && atoi(e) > 0; }
    g_rbg_ad_su = rbg_ft(su); g_rbg_ad_pu = rbg_ft(pu);
    g_rbg_ad_sys = sys; g_rbg_ad_proc = pr; g_rbg_ad_t = t; return ok;
}
static void rbg_adapt_ncpu(void) {                      /* the CPUs the share is counted on */
#ifdef _WIN32
    g_rbg_ad_ncpu = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
    SYSTEM_INFO si; GetSystemInfo(&si); g_rbg_ad_ncpu = (int)si.dwNumberOfProcessors;
#endif
    if (g_rbg_ad_ncpu < 1) g_rbg_ad_ncpu = 1;
}
/* (round 18) SSBU_RB_PIN_ADAPT=2: the same samples, decided on their means. Round 18 logs (SSBU_RB_PIN_ADAPT_LOG): one 250 ms sample is
 * noisy (no load: median 1.6 %, p90 14 %, up to 49 %; 2 busy threads, ~17 %: 42 of 182 samples >= 25 %, up to 55 %), so =1 dropped the
 * placement under 2 threads, where it still gains ~2 ms of rollback tick. =2: dropped when the mean of the last 4 samples (1 s) is at or
 * over HI (default 40 % with =2), or the mean of the last 2 (0.5 s) at or over twice HI; the calm time counts while the 1 s mean stays
 * under LO. And =2 counts other programs' USER time only: their kernel time (p90 14 % under a load, up to 63 % in one sample) was most
 * of the noise, their user time is steady (no load ~1 %, 2 threads ~17 %, the encoder ~32 %). Bench (rollback tick, hard placement against none): 2 busy threads 6.62 / 8.92 ms, 4 BELOW_NORMAL threads (~35 %) 7.10 / 8.85,
 * 5 busy threads (~45 %) 8.70 with 32 frames > 20 ms / 8.55 with 4, 10 threads 22 / 8.7. */
static double g_rbg_ad_w[4]; static int g_rbg_ad_wn, g_rbg_ad_wi;
static void rbg_ad_push(double f) { g_rbg_ad_w[g_rbg_ad_wi] = f; g_rbg_ad_wi = (g_rbg_ad_wi + 1) & 3; if (g_rbg_ad_wn < 4) g_rbg_ad_wn++; }
static double rbg_ad_mean(int k) { if (g_rbg_ad_wn < k) return -1; double m = 0; for (int j = 1; j <= k; j++) m += g_rbg_ad_w[(g_rbg_ad_wi - j) & 3]; return m / k; }
static int rbg_ad_busy(double f) {                       /* drop now? (=1: g_rbg_ad_hot already counts this sample) */
    if (g_rbg_adapt == 2) return rbg_ad_mean(4) >= g_rbg_ad_hi || rbg_ad_mean(2) >= 2 * g_rbg_ad_hi;
    return g_rbg_ad_hot >= 2 || f >= 2 * g_rbg_ad_hi;
}
static int rbg_ad_calm(double f) { if (g_rbg_adapt == 2 && g_rbg_ad_wn >= 4) return rbg_ad_mean(4) < g_rbg_ad_lo; return f < g_rbg_ad_lo; }
/* (round 18) SSBU_RB_PIN_ADAPT_PRE (default on with SSBU_RB_PIN_ADAPT; =0 as round 17): the same 250 ms samples already at the safe points
 * before the match's base (the entrance, rbg_entrance), so a match that starts on a busy PC starts without the placement: at the base, the
 * last sample (if under 1 s old) counts as the first of the match (two at or over HI in a row, or one at or over twice HI: dropped at
 * once). Round 17: the first ~0.5 s of a match under a load stayed placed (frames over 33 ms). */
static int g_rbg_ad_pre = -1, g_rbg_ad_pre_hot; static double g_rbg_ad_pre_t, g_rbg_ad_pre_f; static long long g_rbg_ad_pre_n;
static void rbg_adapt_pre(void) {
    if (g_rbg_in_match || g_rbg_ad_active || !rbg_adapt_on()) return;
    if (g_rbg_ad_pre < 0) { const char *e = getenv("SSBU_RB_PIN_ADAPT_PRE"); g_rbg_ad_pre = !(e && e[0] == '0'); }
    double t = now_ms(), f = 0;
    if (!g_rbg_ad_pre || (g_rbg_ad_t > 0 && t - g_rbg_ad_t < 250.0)) return;
    if (!g_rbg_ad_ncpu) rbg_adapt_ncpu();
    if (g_rbg_ad_t > 0 && t - g_rbg_ad_t > 2000.0) { g_rbg_ad_t = 0; g_rbg_ad_pre_hot = 0; g_rbg_ad_wn = 0; }      /* (no safe point for a while, e.g. loading: a new baseline) */
    if (!rbg_adapt_sample(&f)) return;
    g_rbg_ad_pre_hot = f >= g_rbg_ad_hi ? g_rbg_ad_pre_hot + 1 : 0; g_rbg_ad_pre_f = f; g_rbg_ad_pre_t = t; g_rbg_ad_pre_n++; rbg_ad_push(f);
}
static void rbg_adapt_begin(void) {                     /* the match's placement was just made (rbg_pin(1)) */
    g_rbg_ad_active = 0;
    if (!rbg_adapt_on() || !g_rbg_pinned) return;
    rbg_adapt_ncpu();
    int pre = g_rbg_ad_pre > 0 && g_rbg_ad_pre_n > 0 && g_rbg_ad_t > 0 && now_ms() - g_rbg_ad_pre_t <= 1000.0, hot = pre ? g_rbg_ad_pre_hot : 0;
    g_rbg_ad_active = 1; g_rbg_ad_drop = 0; g_rbg_ad_hot = hot; g_rbg_ad_calm_k = 1; g_rbg_ad_t_back = 0; g_rbg_ad_calm_t = 0; g_rbg_ad_drop_ms = 0; g_rbg_ad_max = 0; g_rbg_ad_sum = 0;
    g_rbg_ad_n = g_rbg_ad_ndrop = g_rbg_ad_nback = 0;
    if (!pre) { double f; g_rbg_ad_t = 0; g_rbg_ad_wn = 0; rbg_adapt_sample(&f); }      /* (with a fresh pre-match sample its time is the baseline) */
    LOG("r1: RB NET: SSBU_RB_PIN_ADAPT=%d: placement dropped when other programs use >= %.0f%% of the %d CPUs (%s; %s >= %.0f%%), back after %.1f s under %.0f%% (doubled after a quick drop)\n",
        g_rbg_adapt, g_rbg_ad_hi * 100, g_rbg_ad_ncpu, g_rbg_adapt == 2 ? "mean of 4 samples of 250 ms" : "2 samples of 250 ms", g_rbg_adapt == 2 ? "mean of 2" : "one",
        g_rbg_ad_hi * 200, g_rbg_ad_calm_s, g_rbg_ad_lo * 100);
    if (g_rbg_ad_pre > 0) LOG("r1: RB NET: SSBU_RB_PIN_ADAPT_PRE: %lld samples before the match, the last %s: other programs %.0f%%, %d hot in a row\n",
        g_rbg_ad_pre_n, pre ? "used" : "too old (not used)", g_rbg_ad_pre_f * 100, g_rbg_ad_pre_hot);
    g_rbg_ad_pre_n = 0; g_rbg_ad_pre_hot = 0;
    if (pre && rbg_ad_busy(g_rbg_ad_pre_f)) {
        g_rbg_ad_n = 1; g_rbg_ad_sum = g_rbg_ad_max = g_rbg_ad_pre_f;
        rbg_pin(0); g_rbg_ad_drop = 1; g_rbg_ad_t_drop = now_ms(); g_rbg_ad_calm_t = 0; g_rbg_ad_ndrop++;
        LOG("r1: RB NET: SSBU_RB_PIN_ADAPT: other programs use %.0f%% of the CPUs before the match: it starts without thread placement (back after %.0f s calm)\n", g_rbg_ad_pre_f * 100, g_rbg_ad_calm_s);
    }
}
static void rbg_adapt_step(void) {                      /* at every safe point of the match (rbg_step_body) */
    double t = now_ms(), f = 0;
    if (t - g_rbg_ad_t < 250.0 || !rbg_adapt_sample(&f)) return;
    g_rbg_ad_n++; g_rbg_ad_sum += f; if (f > g_rbg_ad_max) g_rbg_ad_max = f; rbg_ad_push(f);
    if (!g_rbg_ad_drop) {
        g_rbg_ad_hot = f >= g_rbg_ad_hi ? g_rbg_ad_hot + 1 : 0;
        if (g_rbg_ad_t_back && t - g_rbg_ad_t_back >= 30000.0) { g_rbg_ad_calm_k = 1; g_rbg_ad_t_back = 0; }      /* placed 30 s without a drop: the base calm time again */
        if (rbg_ad_busy(f)) {
            if (g_rbg_ad_t_back && g_rbg_ad_calm_k < 16) g_rbg_ad_calm_k *= 2;      /* dropped again soon after coming back: wait longer next time */
            rbg_pin(0); g_rbg_ad_drop = 1; g_rbg_ad_t_drop = t; g_rbg_ad_calm_t = 0; g_rbg_ad_ndrop++;
            LOG("r1: RB NET: SSBU_RB_PIN_ADAPT: other programs use %.0f%% of the CPUs: thread placement dropped (%lld; back after %.0f s calm)\n", f * 100, g_rbg_ad_ndrop, g_rbg_ad_calm_s * g_rbg_ad_calm_k); }
    } else {
        if (!rbg_ad_calm(f)) g_rbg_ad_calm_t = 0;
        else if (!g_rbg_ad_calm_t) g_rbg_ad_calm_t = t;
        else if (t - g_rbg_ad_calm_t >= g_rbg_ad_calm_s * g_rbg_ad_calm_k * 1000.0) {
            g_rbg_ad_drop = 0; g_rbg_ad_hot = 0; g_rbg_ad_drop_ms += t - g_rbg_ad_t_drop; g_rbg_ad_nback++; g_rbg_ad_t_back = t; rbg_pin(1);
            LOG("r1: RB NET: SSBU_RB_PIN_ADAPT: other programs at %.0f%% for %.1f s: threads placed again (%lld)\n", f * 100, (t - g_rbg_ad_calm_t) / 1000.0, g_rbg_ad_nback);
            if (!g_rbg_pinned) g_rbg_ad_active = 0;     /* (placement refused now: nothing more to adapt) */
        }
    }
}
static void rbg_adapt_end(void) {                       /* the match is over (before rbg_pin(0)) */
    if (!g_rbg_ad_active) return;
    if (g_rbg_ad_drop) g_rbg_ad_drop_ms += now_ms() - g_rbg_ad_t_drop;
    LOG("r1: RB NET report: SSBU_RB_PIN_ADAPT: %lld samples, other programs mean %.1f%% max %.1f%% of the CPUs; placement dropped %lld times, placed again %lld, %.1f s without placement\n",
        g_rbg_ad_n, g_rbg_ad_n ? 100.0 * g_rbg_ad_sum / g_rbg_ad_n : 0.0, 100.0 * g_rbg_ad_max, g_rbg_ad_ndrop, g_rbg_ad_nback, g_rbg_ad_drop_ms / 1000.0);
    g_rbg_ad_active = 0; g_rbg_ad_drop = 0;
}
/* (Battle Arena) a Squad Strike (Tag Team) match: when a fighter is KO'd the game loads the next fighter of the squad (files on
 * ResLoadingThread / ResInflateThread, its module on L2CDynamicModuleManager, jobs on the task workers). Its fighter entry's loading state
 * machine (0x71006556b0, entry + 0x5920 / + 0x591c, debug_mode.c) takes ONE step per frame when the request of the step before is done,
 * and a request done in time is seen only at the next frame (run t15): so the frames it takes depend on how fast the loader is, and
 * the two games of a room let the fighter in at different frames (pairs sq1 .. sq9a). Here, at the safe point of every pass of a squad
 * match (between frames, real and re-run passes alike), the game waits until every guest thread is back at its wait (the loads asked
 * for in the frame and their jobs done): each step then sees its request done at the next frame on both games. The loader threads are
 * not kept suspended in such a match (r1_state.c ra_keepable): kept, they made no progress during this wait (pair sq4a). Costs nothing
 * while the threads are quiet; a change of fighter holds the game a few hundred ms in all (both games alike).
 * SSBU_SQ_SETTLE=0: off (test); =<ms>: the longest wait per frame (default 4000). */
static long long g_sq_n_waits; static double g_sq_w_sum;
/* ... and from the KO to the new fighter's entry no frame runs on a guess (every frame waits for the other player's pad, as with the ring
 * short): a rollback across a load in progress lost its request (pair sq14a: the loading stuck at sub-state 2 on the game that rolled
 * back). The window comes from the simulated state (the squad object: + 0xd00 set at the KO, + 0xd70 the change of fighter; any fighter
 * entry loading, + 0x5920 == 3: the other player's changes, sq15a) and lasts 90 frames more. SSBU_SQ_LOCK=0: off (test). */
static int g_sq_lock; static long long g_sq_lock_frames; static long long g_sq_ld_busy = -1;      /* (the last frame whose settle waited for the file loader) */
static void rbg_squad_lock(long long i) {
    extern uint64_t g_sq_obj; static int on = -1; if (on < 0) { const char *e = getenv("SSBU_SQ_LOCK"); on = !(e && e[0] == '0'); }
    int was = g_sq_lock;
    int dm_squad_entry_loading(void); static long long last = -1000000;
    int act = on && rbg_squad_active();
    static int st = -1; if (st < 0) { const char *e = getenv("SSBU_SYSTRIM"); st = !(e && e[0] == '0'); }
    int busy = act || !st ? dm_squad_entry_loading() : 0;      /* (round 9, SSBU_SYSTRIM=0 off: read only in a squad match: ReadProcessMemory x5 per pass otherwise; busy is used only with act) */
    if (act && g_sq_obj) for (int k = 0; k < 3; k++) { uint64_t part = g_sq_obj + (k == 0 ? 0x5b0 : k == 1 ? 0x950 : 0xd10);      /* (each side's part: state at + 0x60; debug_mode.c sq_gate; the word at - 0x10 is not a KO flag on every part: pair sq20b ran all in lockstep) */
        if (*(volatile uint32_t *)(uintptr_t)(part + 0x60) >= 2) busy = 1; }      /* (states 2..4; the first step comes 20 frames into state 2) */
    {   /* (Battle Arena, the game's own Squad Strike in a room, SSBU_BA_SQUAD_CSS=1; SSBU_SQ_LDLOCK=0 off) that match loads files at its
         * start (frames ~30 and ~90, ResLoadingThread / ResInflateThread): a rollback across those loads gave a DESYNC some frames later
         * (runs cssm12n27 frame 90, cssn5 frame 151, NETSIM=27). No guesses in the first 40 frames, and from a frame whose settle had to
         * wait for the file loader (then the 90 frames below). */
        static int nat = -1; if (nat < 0) { const char *e = getenv("SSBU_BA_SQUAD_CSS"), *k = getenv("SSBU_SQ_LDLOCK"); (void)e; int dm_bacss_on(void); nat = dm_bacss_on() && !(k && k[0] == '0'); }
        int dm_bacss_native(void);
        if (act && nat && dm_bacss_native() && (i < 40 || (g_sq_ld_busy >= 0 && i >= g_sq_ld_busy && i - g_sq_ld_busy < 2))) busy = 1; }
    if (act && busy) last = i;
    g_sq_lock = act && i - last < 90;                  /* (and 90 frames after: a rollback just after the load zeroed pages the loader had freed and taken again, pair sq15a) */
    if (g_sq_lock) g_sq_lock_frames++;
    if (g_sq_lock != was) LOG("r1: SQUAD: frame %lld: %s (a change of fighter; %lld frames without guesses so far)\n", i, g_sq_lock ? "every frame waits for the other player's pad" : "guesses again", g_sq_lock_frames);
}
int rbg_squad_active(void) { int dm_squad_made(void), rbn_squad_agreed(void); return g_rbg_in_match == 1 && dm_squad_made() && rbn_squad_agreed(); }
static void rbg_squad_settle(long long i) {
    static int lim = -1;
    if (lim < 0) { const char *e = getenv("SSBU_SQ_SETTLE"); lim = e && *e ? atoi(e) : 4000; }
    if (lim <= 0 || !rbg_squad_active()) return;
    double t0 = now_ms(), fq_t0 = -1; int ok = 0, tries = 0, stable = 0;
    while (now_ms() - t0 < lim) {                     /* the loader threads at a waiting import (3 looks 1 ms apart, no thread held), then the job fibers quiet (at most 1.5 s) */
        int busy = 0; Ctx *tc; const char *nm; HANDLE h;
        for (int k = 0; guest_thread_info(k, &tc, &nm, &h); k++) {
            if (!tc || !nm || !(strstr(nm, "ResLoadingThread") || strstr(nm, "ResInflateThread") || strstr(nm, "ResUpdateThread") || strstr(nm, "L2CDynamicModuleManager") || strstr(nm, "TaskWorker"))) continue;
            if (!waiting_import(tc->in_import)) { busy = 1; g_ra_busy = nm; if (strstr(nm, "ResLoadingThread") || strstr(nm, "ResInflateThread")) g_sq_ld_busy = i; break; }
        }
        if (busy) { stable = 0; fq_t0 = -1; tries++; Sleep(1); continue; }
        if (fq_t0 < 0) fq_t0 = now_ms();
        if (!ra_fibers_quiet() && now_ms() - fq_t0 < 1500) { g_ra_busy = "a job fiber (task worker)"; tries++; Sleep(1); continue; }
        if (++stable >= 3) { ok = 1; break; }
        Sleep(1);
    }
    double w = now_ms() - t0;
    if (tries > 1) { g_sq_n_waits++; g_sq_w_sum += w; if (g_sq_n_waits <= 40 || !ok) LOG("r1: SQUAD: frame %lld (phase %d): waited %.1f ms for the game's threads (%s) before the next frame (%s; %lld waits, %.0f ms in all)\n", i, g_ra_phase, w, g_ra_busy ? g_ra_busy : "?", ok ? "quiet" : "LIMIT: not quiet", g_sq_n_waits, g_sq_w_sum); }
}
/* (25/11) SSBU_ONLINE_PEER_GONE_S (default 15 s; 0 = as 0.2.73): a RANKED match of the game's own Online mode (nnonline.c SSBU_ONLINE_RB,
 * rb_net.c rbn_online_rb) whose other game sent no PADS for that long. Before, this game went on alone on guesses (rbn_peer_gone, 5 s)
 * up to the 7-minute time limit. Now: the RESULT "the other game went silent" (end 3, this game the winner: online_elo.c
 * online_elo_peer_gone) goes to the lobby at once, and the fight is ended the game's own way: the other player's fighter (driven by
 * this game from now on) is left one stock and walks off the stage (left, then right every 12 s in case of a wall), so the game ends
 * the fight as after a last stock lost (GAME!, the results, the game's own Online flow after it). Until the fight's end this game
 * keeps sending its own PADS every frame (the lobby's silence rule: the silent one loses when the other kept sending them); a wrong
 * guess found after that (the other game back) is not rolled back any more: this match is decided. */
static int g_rbg_pg; static double g_rbg_pg_t0;
static int rbg_take_mm(void) { int m = rbn_take_mismatch(); return g_rbg_pg ? 0 : m; }
static int rbg_peer_gone_s(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_ONLINE_PEER_GONE_S"); v = e && *e ? atoi(e) : 15; if (v < 0) v = 0; } return v; }
static void rbg_peer_gone_check(long long i) {
    if (g_rbg_pg || g_rbg_in_match != 1 || !rbg_peer_gone_s()) return;
    int online_rb_on(void); long long rbn_peer_pads_silent_ms(void);
    if (!rbn_online_rb() || !online_rb_on()) return;
    long long ms = rbn_peer_pads_silent_ms(), most = (long long)rbg_peer_gone_s() * 1000;
    if (most > 1000 && ms >= 1000 && ranked_sets_on() && os_fight_left()) most = 1000;      /* (Ranked sets) known to be gone: a second of silence is enough */
    if (ms < most) return;
    g_rbg_pg = 1; g_rbg_pg_t0 = now_ms();
    LOG("r1: RB NET: no pads from the other game for %.1f s at frame %lld (real frames %lld): the match is over for it (SSBU_ONLINE_PEER_GONE_S %d): RESULT \"the other game went silent\", its fighter leaves the stage\n",
        ms / 1000.0, i, g_rbg_real, rbg_peer_gone_s());
    { int online_elo_peer_gone(long long real_frames); online_elo_peer_gone(g_rbg_real); }
    if (ranked_sets_on()) { set_other_left(); rbn_quit_set_left(1); }
}
/* (Ranked sets) the plate and the window over a fight whose other player is silent; stands: called from the wait for their pads */
static void rbg_set_waits(int stands) {
    long long rbn_peer_pads_silent_ms(void);
    if (ranked_sets_on() && g_rbg_in_match == 1 && g_ra_phase != 2) os_fight_waits(g_rbg_pg ? -1 : rbn_peer_pads_silent_ms(), stands);
}
/* (0.2.83, rb_net.c RBH_PREP_OFF) the prep check of the game's Online match (A3) failed: this match is NOT played. No rollback and no
 * pads from here (the lobby never sees it start: it voids it, no strike; the RESULT "PM" block says why), the ring's base let go at the
 * fight's end as after a match. The fight is ended the game's own way, the same on both games: player 1 is left one stock and walks
 * off the stage (rbg_pad, as a match that was not agreed), then the game's Online flow goes on (results, the next search). */
static int g_rbg_prep_abort; static double g_rbg_prep_sent;
int rbn_prep_active(void), rbn_prep_check(double waited_ms, uint32_t *diff, char *why, size_t n), rbn_prep_gate(void), rbn_prep_peer_left(void);
void rbn_prep_done(int ok, uint32_t diff, const char *why), rbn_prep_send(void);
static void rbg_prep_abort(long long i, const char *why) {
    g_rbg_prep_abort = 1; g_rbg_prep_sent = now_ms();
    g_rbg_in_match = 2; g_rbg_quit_t0 = now_ms();
    { void online_elo_prep_void(long long real_frames); online_elo_prep_void(g_rbg_real); }
    LOG("r1: RB NET: PREP CHECK FAILED at frame %lld (%s): this match is NOT played (no rollback, no pads sent: the lobby voids it); player 1 is left one stock and walks off the stage\n", i, why);
}
/* at the safe point (H2) of every pass while the fight runs (r1_ring.c rgs_step) */
static void rbg_pad_missed(long long i);
static void rbg_step_body(Ctx *c) {
    long long i = g_rgs_next;
    rbg_genlog(i);
    rbg_herolog("S", i);
    rbg_fd_note(g_ra_phase == 2 ? "safe point after a re-run pass" : "safe point after a real pass", i);
    g_rbg_refused_tick = 0;
    if (g_rbg_soft > 0 && g_rbg_pinned) { void rbg_soft_report(int every); g_rbg_cpu_n[GetCurrentProcessorNumber() & 63]++; rbg_soft_report(600); }      /* (round 16, SSBU_RB_PIN_SOFT) main's CPU at each safe point */
    if (g_rbg_ad_active) rbg_adapt_step();               /* (round 17, SSBU_RB_PIN_ADAPT) */
    if (g_rbg_defcap >= 0 && g_rbg_defcap != i) { g_rbg_defcap = -1; g_rbg_dc_drop++; }      /* (rb-8ms, RECAP=7) never made (no wait came): dropped */
    if (g_rbg_wdfix < 0) { const char *e = getenv("SSBU_RB_NET_WDFIX"); g_rbg_wdfix = !e || atoi(e) != 0; e = getenv("SSBU_RB_NET_DETAIL"); g_rbg_detail = e && atoi(e) > 0;
        e = getenv("SSBU_RB_NET_RECAP"); g_rbg_recap = e ? atoi(e) : 8;      /* (29/12: 8, also the newest confirmed frame; 7: only the last re-run pass, captured in the wait; =3 at once as before) */ { const char *m = getenv("SSBU_RB_NET_RECAP_MIN"); if (m && *m) g_rbg_recap_min = atoi(m); } e = getenv("SSBU_RB_NET_KEEP"); g_rbg_keep = e ? atoi(e) : 2; }
    if (g_rbg_wdfix) g_ra_wd_pause = 1;                 /* (until H2 lets the workers go: r1_state.c ra_kick2) */
    if (g_rbg_wd_before != g_ra_wd_fired) { if (g_rg_ready) LOG("r1: RB NET: the task-worker watchdog let them go before the safe point of frame %lld (%lld times so far)\n", i, g_ra_wd_fired); g_rbg_wd_before = g_ra_wd_fired; }
    if (g_rbg_in_match == 3) return;                    /* (R3 lwr, run lwr2: both games crashed here) a room fight already running stays one until its fight-off:
                                                         * the room's match is set up (handshake, rbn_match_cancelled() 0 again) while the waiting-stage fight still runs */
    if (rbn_match_cancelled() == 2) {                   /* (R3 pub2) a Local Wireless room fight: the game's own netcode, no ring, pads untouched */
        if (!g_rbg_in_match) {
            rbg_holdbase_drop("a Local Wireless room fight"); g_rbg_in_match = 3; LOG("r1: RB NET: a Local Wireless room fight: no rollback (the game's own netcode)\n");
            /* (0.2.11) the ring's first full save (the long one: about 2 GB, shadow and marks) made now, at the room's waiting-stage
             * fight, instead of at the first frame of the room's match: that match's base is then a rebase (only the pages that
             * changed since). SSBU_RB_PREWARM=0: the old way. */
            static int pw = -1; if (pw < 0) { const char *e = getenv("SSBU_RB_PREWARM"); pw = !(e && e[0] == '0'); }
            int rbn_local_fight(void);
            if (pw && !g_rg_ready && !g_rg_nomem && !g_rbg_rebase && !rbn_local_fight()) {      /* (0.2.11: a local fight against friends or CPUs is not a room: nothing to prepare) */
                double t0 = now_ms();
                r1_ring_capture(0, c);
                if (g_rg_ready) { g_rbg_rebase = 1; LOG("r1: RB NET: the ring's first full save made at the room's waiting stage (%.1f ms): the match's base will be a rebase\n", now_ms() - t0);
                    /* (0.2.72, field crash 24/11 417eae60) that base state is never loaded (the match's base is a rebase, which empties the
                     * ring first), but kept in the ring it stopped the out-of-session fiber deleter (r1_ring.c fo_out: g_rg_count != 0) for
                     * the rest of the run when no rollback match followed (rooms on the game's own netcode, local fights): ~1 GB of commit a
                     * minute in fights. The ring emptied now, as at the end of a rollback match (the newest values, the shadow and the marks
                     * stay: the rebase works as from the second match on). SSBU_RB_PREWARM_DROP=0: kept, as before. */
                    static int pd = -1; if (pd < 0) { const char *e = getenv("SSBU_RB_PREWARM_DROP"); pd = !(e && e[0] == '0'); }
                    if (pd) { r1_ring_let_go(); r1_ring_release(); r1_ring_match_end(); LOG("r1: RB NET: the waiting stage's base state dropped from the ring (SSBU_RB_PREWARM_DROP): the ring is ready, empty until the match's rebase\n"); } }
                else LOG("r1: RB NET: the ring's first full save at the waiting stage was not made (%s): it will be made at the match\n", g_rg_nomem ? "not enough memory" : "not now");
                if (g_rbg_wdfix) g_ra_wd_pause = 1;
            }
        }
        return;
    }
    if (rbn_match_cancelled()) {                        /* (hs12) not agreed with the other game: no rollback; rbg_pad leaves this match */
        if (g_rbg_prep_abort && now_ms() - g_rbg_prep_sent >= 100 && now_ms() - g_rbg_quit_t0 < 5000) { g_rbg_prep_sent = now_ms(); rbn_prep_send(); }      /* (0.2.83) */
        if (!g_rbg_in_match) { rbg_holdbase_drop("the match was cancelled"); g_rbg_in_match = 2; g_rbg_quit_t0 = now_ms(); LOG("r1: RB NET: this match was not agreed with the other game: no rollback, leaving it (player 1 walks off the stage)\n"); }
        return;
    }
    if (!g_rbg_in_match) {                              /* the base state: r1's full save (one hitch); (hs12) from the second match on: the ring's base made again */
        { void go_trace_mark(int kind); go_trace_mark(3); }      /* (M121, SSBU_GO_TRACE) the GO! frame */
        { void dm_online_fight_start(Ctx *c); dm_online_fight_start(c); }      /* (online-mm A3, SSBU_ONLINE_RB_BIND=1 test) */
        if (g_rbg_basefix < 0) { const char *e = getenv("SSBU_RB_NET_BASEFIX"); g_rbg_basefix = !(e && e[0] == '0'); }
        if (g_rbg_ff_first < 0) g_rbg_ff_first = g_ff;
        {   static int tl = -1; if (tl < 0) { const char *e = getenv("SSBU_RB_NET_TEST_LATEBASE"); tl = e ? atoi(e) : 0; }     /* (net3, TEST ONLY) the base made n passes late */
            if (tl > 0 && g_ff - g_rbg_ff_first < tl) { LOG("r1: RB NET TEST_LATEBASE: no base state at fight frame %lld\n", g_ff); return; } }
        if (g_rbg_basefix) g_rgs_next = i = g_ff - g_rbg_ff_first;      /* (net3) the base's frame number: 0, or the passes it came late */
        { void rbn_gh_passed(void); rbn_gh_passed(); }      /* (M124) reached GO! without an entrance hold of this match: the other game must not wait for one */
        int hb_ok = 0;
        if (g_rbg_holdbase) {                           /* (M121.3) the base was made at the entrance hold: GO! is one capture, the older slot dropped */
            int hbgo = g_rg_ready && !g_rg_nomem; const char *why = ""; char wbuf[400];
            uint64_t r1_ring_holdsig_now(void); void r1_ring_holdsig_why(char *b, size_t n); int r1_ring_holdbase_go(long long frame, Ctx *c);
            g_rbg_holdbase = 0;
            if (!g_rbg_basefix) g_rgs_next = i = 0;
            if (hbgo && r1_ring_holdsig_now() != g_rbg_holdsig) {      /* (M124.3) which part changed, logged */
                hbgo = 0; int o = snprintf(wbuf, sizeof wbuf, "changed since the hold: "); r1_ring_holdsig_why(wbuf + o, sizeof wbuf - (size_t)o); why = wbuf; }
            else if (hbgo && !r1_ring_holdbase_go(i, c)) { hbgo = 0; why = "the capture was not made now"; }
            else if (!hbgo) why = "the ring is not usable";
            hb_ok = hbgo;
            if (!hb_ok) LOG("r1: RB NET: the base kept from the entrance hold not used (%s): the rebase at GO! as before\n", why);
        }
        if (hb_ok) { if (g_rbg_wdfix) g_ra_wd_pause = 1; }
        else if (g_rbg_rebase) { if (!g_rbg_basefix) g_rgs_next = i = 0; if (!r1_ring_rebase(i, c) && !g_rg_nomem) return; }
        else { r1_ring_capture(i, c); if (g_rbg_wdfix) g_ra_wd_pause = 1; if (!g_rg_ready && !g_rg_nomem) return;   /* (the full save sets the pause back to 0) */
               { static int tr = -1; if (tr < 0) { const char *e = getenv("SSBU_RB_TEST_REBASE"); tr = e ? atoi(e) : 0; }      /* (0.2.11, TEST ONLY) the base made again at once: a rebase measured in one game */
                 for (int k = 0; k < tr && g_rg_ready; k++) r1_ring_rebase(i, c); } }
        g_rbg_noring = g_rg_nomem != 0;
        { void r1_pool_nosim_all(void); if (g_rg_ready) r1_pool_nosim_all(); }      /* (rb-8ms, option) SSBU_RB_NOPOOL */
        rbn_set_lockstep(g_rbg_noring);
        if (g_rbg_noring) {
            ls_fight_off();
            g_rbg_noring_matches++;
            LOG("r1: RB NET: ROLLBACK OFF FOR THIS MATCH: not enough memory for the snapshot ring (%s); the match goes on delay-based: every frame waits for the other player's pad\n",
                g_rg_nomem == 1 ? "the base state needs about one copy of the game's memory in free commit" : "the ring broke on the way: off for the rest of this session");
            printf("[rbnet] rollback OFF for this match (not enough memory): delay-based, the game waits for the other player's input every frame\n"); fflush(stdout);
            {   /* (rb-mem) said on screen too: the match plays with input delay 7 and stops for every late input, and the player
                 * could not tell why (2026-12-17: two matches like that, found only in game.log) */
                void menu_popup_ms(const char *title, const char *text, int ms);
                menu_popup_ms("Rollback is off for this match", g_rg_nomem == 1
                    ? "Not enough free memory for rollback's snapshot (game.log: FULL SAVE NOT MADE). This match uses input delay 7 and waits for every late input. Close other programs, or set Shader loading to For each match."
                    : "Rollback stopped working earlier in this session. This match uses input delay 7 and waits for every late input. Restart the game to get rollback back.", 12000);
            }
        }
        if (g_rbg_wdfix) g_ra_wd_pause = 1;
        g_rbg_in_match = 1;
        if (ranked_sets_on()) { set_fight_on(1); rbn_quit_set_left(0); }
        { void ranked_rule_match_start(void); ranked_rule_match_start(); }      /* (0.2.78, ranked_rule.c) a ranked match: the hash of the rule played (read only) */
        {   int rbg_squad_active(void); uint8_t mm = rd8(GA(0x71052c41b0ULL));      /* (rb-8ms 13/11, OpenSmash survey 2 N2) the match block's melee mode at the base state: 0 = local versus (rollback's way) */
            LOG("r1: RB NET: base state: melee mode (match block + 0) %u%s%s\n", mm, rbg_squad_active() ? " (a squad match)" : "", mm ? " - NOT the local versus mode the rollback expects" : ""); }
        if (i > 0) LOG("r1: RB NET: the base state was made %lld passes after the first safe point with the fight on (fight frame %lld): it is frame %lld, as on the other game (net3)\n", i, g_rbg_ff_first, i);
        rbg_pin(1);
        rbg_adapt_begin();                              /* (round 17, SSBU_RB_PIN_ADAPT) */
        rbn_start(i);
        rbn_pass_hash(0);                               /* (hs12) the checksum of frame 1 starts here (run tw8: frame-line lines from before the base, a different number on the two games, made frame 1 of match 2 differ) */
        { char mk[24]; snprintf(mk, sizeof mk, "match%don", rbn_match_number()); input_mark(mk); }
        if (g_rbg_wdfix) g_ra_wd_base = 2;              /* from now on the hold watchdog has the long limit (H2 sets it back to this) */
        g_rbg_wd_before = g_ra_wd_fired;                /* (releases before the match, e.g. at its slow first passes, are harmless: no state in the ring yet) */
        g_rgs_next = i + 1;
        if (g_rbg_pace < 0) { const char *e = getenv("SSBU_RB_NET_PACE"); g_rbg_pace = !e || atoi(e) != 0; }
        { const char *e = getenv("SSBU_RB_NET_LASTLITE"); g_rgs_lastlite = !e || atoi(e) != 0; }      /* default on here: proven exact (rl4L, rl4K); =0 runs the last re-run pass fully */
        if (!g_rbg_timer) g_rbg_timer = CreateWaitableTimerExW(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (!g_rbg_timer) g_rbg_timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
        if (!g_rbg_wab) g_rbg_wab = calloc(RBG_NT, 1);
        if (!g_rbg_work) { g_rbg_work = calloc(RBG_NT, sizeof *g_rbg_work); g_rbg_gap = calloc(RBG_NT, sizeof *g_rbg_gap); g_rbg_wcyc = calloc(RBG_NT, sizeof *g_rbg_wcyc); g_rbg_wnet = calloc(RBG_NT, sizeof *g_rbg_wnet); g_rbg_wk = calloc(RBG_NT, 1); }
        LOG("r1: RB NET: match start, base state = frame %lld (fight frame %lld); pacing %s; re-run skip mask %d, lite mask %d%s, lite min %d (SSBU_RB_LITE_MIN)\n", i, g_ff, g_rbg_pace ? "60 Hz" : "off", g_rgs_skip, g_rgs_lite, g_rgs_lastlite ? " (the last re-run pass too)" : "", rgs_litemin());
        {   /* start barrier: both games begin frame 1 together (the one that finished loading first waits here, at frame 0,
             * instead of stalling seconds at frame 8 with states it might have to roll back to: rnh2 / rnh3 hung after that) */
            double tb = now_ms(), lastx = 0;
            int rbn_gh_skip(int ring, uint32_t *diff, char *why, size_t n); void rbn_gh_pass_tick(void); uint32_t ghd = 0; char ghw[160];
            if (rbn_gh_skip(!g_rbg_noring, &ghd, ghw, sizeof ghw)) {      /* (M121) both games met at the entrance hold: nothing to wait for here */
                /* (M124) no wait here: rbn_gh_skip gave rbn_choose_delay the other game's ring mode from the hold (both rings on) */
                rbn_hello(); rbn_choose_delay();
                LOG("r1: RB NET: start barrier and prep check: passed at the entrance hold (%.1f ms here, no wait)\n", now_ms() - tb);
                rbn_prep_done(1, ghd, ghw);
            } else {
            { void rbn_gh_barrier(void); rbn_gh_barrier(); }      /* (M124.1) flag 8: this game goes to the start barrier: the other game must not skip it */
            /* (0.2.23) not 120 s of a still picture: the other game may be slower to load, but it is given up when it is silent (it crashed) */
            while (!rbn_peer_started() && now_ms() - tb < 45000 && !rbn_peer_gone()) {
                if (now_ms() - lastx >= 50) { lastx = now_ms(); rbn_hello(); }
                rbn_gh_pass_tick();
                rbn_drain(i);
                rbg_wait_until(now_ms() + 1.0);
            }
            rbn_hello(); rbn_choose_delay();
            if (i > rbn_delay()) LOG("r1: RB NET: WARNING: the base state is frame %lld, later than the input delay (%d): the other player's first pads may differ (desync risk)\n", i, rbn_delay());
            LOG("r1: RB NET: start barrier: the other game %s after %.0f ms\n", rbn_peer_started() ? "is in the match" : "DID NOT ANSWER (going on)", now_ms() - tb);
            if (rbn_prep_active()) {                    /* (0.2.83) the prep check: the same match on both games, or not played */
                double tp = now_ms(), lastp = 0; uint32_t d = 0; char why[160]; int r;
                while ((r = rbn_prep_check(now_ms() - tp, &d, why, sizeof why)) == 0 && !rbn_peer_gone()) {
                    if (now_ms() - lastp >= 100) { lastp = now_ms(); rbn_prep_send(); rbn_hello(); }
                    rbn_drain(i);
                    rbg_wait_until(now_ms() + 1.0);
                }
                if (r == 0) { r = -1; d = 0x200; snprintf(why, sizeof why, "the other game went silent before its prep check came"); }
                rbn_prep_done(r > 0, d, why);
                LOG("r1: RB NET: prep check after %.0f ms: %s\n", now_ms() - tp, r > 0 ? (d ? why : "the same match on both games") : why);
                if (r < 0 && rbn_prep_gate()) { rbg_prep_abort(i, why); return; }
            }
            }
        }
        if (g_rbg_noring && rbn_loop()) {               /* (hs13) loop test: the bot's pads start at frame 1 (on a network frames 1..delay are empty on both sides) */
            double tw = now_ms(); while (rbn_confirmed() < 1 && now_ms() - tw < 5000) { rbn_drain(i); rbg_wait_until(now_ms() + 0.5); }
        }
        g_rbg_tick0 = now_ms(); g_rbg_net0 = g_hr_net_ms; g_rbg_next = 0; g_rbg_cyc_go = rgs_cyc_now(); rbg_pace_reset(); g_pw_ticks = 0;
        return;
    }
    if (g_rbg_in_match == 1 && g_ra_phase != 2 && g_rgs_left <= 0 && rbn_prep_peer_left() && g_rbg_real < 600) {      /* (0.2.83) the other game's prep check failed after this one's passed */
        const char *w = "the other game left the match (its prep check failed)";
        rbn_prep_done(0, 0x100, w);
        if (rbn_prep_gate()) { rbg_prep_abort(i, w); return; }
    }
    if (g_ra_phase != 2) rbg_pad_missed(i);
    rbn_pass_hash(i);
    rbg_squad_settle(i);                                /* (Battle Arena) */
    rbg_squad_lock(i);
    { extern volatile long long g_unwind_trace_frame; g_unwind_trace_frame = i + 1; }      /* (hs15) the frame the next pass simulates, for SSBU_UNWIND_TRACE */
    { static int tr = -1; if (tr < 0) tr = getenv("SSBU_RB_NET_TRACE") ? atoi(getenv("SSBU_RB_NET_TRACE")) : 0;
      if (tr > 0 && i <= tr) LOG("r1: RB NET trace: safe point after pass %lld, phase %d, left %d, remote pads up to %lld, %.3f ms\n", i, g_ra_phase, g_rgs_left, rbn_confirmed(), now_ms()); }
    if (g_ra_phase == 2) {                              /* a re-run pass ended: its state is needed only from the newest frame with every pad known on */
        long long cf = rbn_confirmed(); int want;
        if (g_rbg_recap_first < 0 && i >= cf) g_rbg_recap_first = i;          /* the first re-run frame a later rollback may load */
        g_rbg_t_rerun += now_ms() - g_rbg_t_pass0; g_rbg_n_rerun++;
        {   /* (rb-8ms, TEST ONLY) SSBU_RB_TEST_RELOAD=1: after the first re-run pass of a rollback of 2 or more frames the same state is
             * loaded again and the re-run passes start over (same pads: the timeline must not change); r1_ring.c times the pass after
             * that second load apart ("first after a test reload"): is the first re-run pass slow because of the load or of what came before? */
            static int trl = -1; if (trl < 0) { const char *e = getenv("SSBU_RB_TEST_RELOAD"); trl = e && atoi(e) > 0; }
            if (trl && g_rbg_cur_k >= 2 && g_rgs_left == g_rbg_cur_k && !g_rbg_reloaded) {
                r1_ring_hold();
                if (r1_ring_load(i - 1, c) > 0) { g_rbg_reloaded = 1; g_rgs_left = g_rbg_cur_k; g_rgs_next = i; g_rgs_firstp = 2; g_rbg_t_pass0 = now_ms(); return; }
                r1_ring_let_go();
            }
            static int tpb = -1; if (tpb < 0) { const char *e = getenv("SSBU_RB_TEST_PERTURB"); tpb = e ? atoi(e) : 0; }
            if (tpb && g_rbg_cur_k >= 2 && g_rgs_left == g_rbg_cur_k) { rg_test_perturb(tpb); g_rgs_firstp = 2; }      /* (the next pass: its own place) */
            static int tpt = -1; if (tpt < 0) { const char *e = getenv("SSBU_RB_TEST_PART"); tpt = e ? (int)strtol(e, NULL, 0) : 0; }      /* (round 13, TEST ONLY) r1_ring.c rg_test_part */
            if (tpt && g_rbg_cur_k >= 2 && g_rgs_left == g_rbg_cur_k && r1_ring_hold()) { rg_test_part(tpt); g_rbg_tpart_n++; r1_ring_let_go(); }
            if (g_rgs_left <= 1) g_rbg_reloaded = 0;
        }
        int r4 = g_rbg_recap == 4 || (g_rbg_recap == 5 && g_rbg_cur_k == 3);
        static int r1k = -1; if (r1k < 0) { const char *e = getenv("SSBU_RB_NET_RECAP1"); r1k = e ? atoi(e) != 0 : 0; }
        if (g_rgs_left <= 1 && r1k && g_rbg_cur_k == 1) want = 0;     /* (0.2.40 test, SSBU_RB_NET_RECAP1=1) a 1-frame rollback: its one re-run pass not captured (a wrong guess at the next frame loads the state before it and runs 2) */
        else if (g_rgs_left <= 1) want = !r4 || g_rbg_recap_first < 0 || g_rbg_recap_first == i;     /* (4: not the last, see above) */
        else if (i < cf) want = 0;
        else if (g_rbg_recap == 0) want = 1;
        else if (g_rbg_recap == 2) want = ((i - g_rbg_recap_first) & 1) == 0;
        else if (g_rbg_recap == 8) want = i == g_rbg_recap_first && g_rbg_cur_k >= g_rbg_recap_min;
        else if (g_rbg_recap == 3 || g_rbg_recap == 7) want = 0;           /* (3: the last one only; a later rollback may load the state this one loaded; 7: the last one, in the wait) */
        else if (r4) want = i == g_rbg_recap_first;
        else want = i == g_rbg_recap_first;
        /* (29/12) SSBU_RB_NET_LASTDROP=<k>: a rollback of k frames or more does not keep its last frame's state: it serves only a wrong
         * guess at the very next frame, and the next real pass's save, made in any case, takes the same pages. 0 = kept.
         * Default 4 with SSBU_RB_NET_RECAP=8 (that state in the middle must be there); on Linux 0 until it is measured there */
#ifdef __linux__
        enum { LDROP_DEF = 0 };
#else
        enum { LDROP_DEF = 4 };
#endif
        static int ldrop = -1; if (ldrop < 0) { const char *e = getenv("SSBU_RB_NET_LASTDROP"); ldrop = e ? atoi(e) : g_rbg_recap == 8 ? LDROP_DEF : 0; }
        if (want && ldrop > 0 && g_rgs_left <= 1 && g_rbg_cur_k >= ldrop && !g_rg_short && g_rbg_recap_first >= 0 && g_rbg_recap_first != i) { want = 0; g_rbg_dcfit_force = 1; g_rbg_ldrop_n++; }
        if (want && g_rbg_recap >= 7 && g_rgs_left <= 1 && g_rbg_pace) {      /* (rb-8ms, RECAP=7) made in the wait */
            int fit = rbg_dcfit_mode(); double left = g_rbg_next > 0 ? g_rbg_next - now_ms() : 1e9;
            if (fit && left < g_rbg_dcfit_ms && (g_rbg_wrb_pend || g_rbg_gorb || g_rbg_dcfit_all)) {      /* (rb-lowdelay, SSBU_RB_NET_DCFIT) too little of the wait left: not deferred */
                if (fit == 2) { want = 0; g_rbg_dcfit_drop++; g_rbg_dcfit_force = 1; }      /* dropped: the next real pass's capture takes these pages too */
                else g_rbg_dcfit_now++;                  /* at once (the threads still held by the re-run pass) */
                g_rbg_dcfit_left += left;
            } else { g_rbg_defcap = i; want = 0; } }
        if (g_rgv_target >= 0 && i == g_rgv_target) { want = 1; if (g_rbg_defcap == i) g_rbg_defcap = -1; }      /* (TEST, SSBU_RB_SIM_VERIFY) the re-run pass the check waits for is captured */
        if (want) { double tc = now_ms(); if (!rbg_capture(i, c)) g_rbg_capfail++; g_rbg_t_recap += now_ms() - tc; g_rbg_n_recap++; } else g_rbg_capskip++;
        g_rgs_next = i + 1;
        if (--g_rgs_left > 0) { g_rbg_t_pass0 = now_ms(); return; }
        g_ra_phase = 0; g_ra_after_quiet = 1; g_rgs_left = 0;
        rbg_rpause(1, 0);                               /* (rb-8ms) the render thread goes on */
        snd_let_go();                                   /* (Arena perf) the sound threads go on (held since the load) */
        rbg_tw_move(0);                                 /* (round 14, option SSBU_RB_TWMOVE) the task workers back on their mask */
    } else if (g_rbg_noring) {                          /* (hs13) a real pass ended, no ring: nothing to capture, nothing ran on a guess */
        g_rgs_next = i + 1; g_rbg_real++;
        rbn_drain(i);
        int m = rbg_take_mm();
        if (m > 0 && m <= i) { g_rbg_miss++; if (g_rbg_miss <= 10) LOG("r1: RB NET: wrong guess at frame %d WITHOUT the ring (frame %lld): cannot be rolled back (desync)\n", m, i); }
    } else {                                            /* a real pass ended */
        g_rgs_next = i + 1; g_rbg_real++;
        rbn_drain(i);
        int m = rbg_bench_sched(i, rbg_sched(i, rbg_take_mm()));
        if (m > 0 && m <= i) {
            /* captured anyway, with the threads kept held for the load that follows (R2 round 2: load hold 3.5 -> 0.2 ms);
             * SSBU_RB_NET_KEEP=0: no capture, the load holds the threads itself */
            double tp = now_ms(); rbg_rpause(1, 1);
            if (g_rbg_keep == 1) { g_rg_keep = 1; if (!rbg_capture(i, c)) g_rbg_capfail++; g_rg_keep = 0; }
            else if (g_rbg_keep == 2) { g_hp_pre = 1; r1_ring_hold(); g_hp_pre = 0; }      /* (round 15: HOLD PROF rows of their own) */
            g_rbg_t_pre += now_ms() - tp;
            if (rbg_rollback(c, i, m)) return;
            rbg_rpause(1, 0);
            r1_ring_let_go();
            if (g_rbg_keep != 1 && !rbg_capture(i, c)) g_rbg_capfail++;
        } else if (rbg_real_skip(i)) g_rbg_capskip_real++;
        else {
            /* (rb-8ms, option) SSBU_RB_CAPDEFER=1: the real pass's capture made in the pacing wait (as RECAP=7 does for the last re-run
             * pass): the state it keeps has the preparation jobs done (the first re-run pass after a load of it does not wait for them,
             * 0.17-0.24 ms); the capture's time leaves the normal tick (same work per period, done in the wait) */
            static int cd = -1; if (cd < 0) { const char *e = getenv("SSBU_RB_CAPDEFER"); cd = e && atoi(e) > 0; }
            if (cd && g_rbg_pace) g_rbg_defcap = i;
            else { rbg_rpause(2, 1); if (!rbg_capture(i, c)) g_rbg_capfail++; rbg_rpause(2, 0); }
        }
        if (g_rbg_test_f == -2) { const char *e = getenv("SSBU_RB_NET_TEST"); g_rbg_test_f = -1; if (e && *e) { long long tf = -1; int ms = 0, k = 0; sscanf(e, "%lld,%d,%d", &tf, &ms, &k); g_rbg_test_f = tf; g_rbg_test_ms = ms; g_rbg_test_k = k; } }
        if (g_rbg_test_f > 0 && i >= g_rbg_test_f && !g_rbg_noring) {    /* (the first real pass from that frame on without a rollback of its own) */
            g_rbg_test_f = -1;                        /* test: a long stall at this safe point, then a rollback (same pads: the timeline must not change) */
            double ts = now_ms(); rbg_wait_until(ts + g_rbg_test_ms);
            LOG("r1: RB NET TEST: stalled %.0f ms at frame %lld (watchdog releases so far %lld, workers held %d); rollback of %d frames\n", now_ms() - ts, i, g_ra_wd_fired, (int)g_ra_wh_on, g_rbg_test_k);
            if (g_rbg_test_k > 0 && rbg_rollback(c, i, (int)(i - g_rbg_test_k + 1))) return;
        }
        {   /* (hs15, TEST ONLY) SSBU_RB_NET_TEST_EH=<k>[,<from frame>]: after a real pass in which a C++ throw or the entry of a
             * catch frame happened (lua2cpp coroutines: nnunwind.c), a rollback of k frames (k 0: 1..6 in turn) with the same pads:
             * the throw / entry runs again in the re-run passes (pp3h crashed at such a throw); the timeline must not change */
            static int eh_k = -2; static long long eh_from; static long eh_last; static int eh_turn; static long long eh_n;
            long nnunwind_events(void);
            if (eh_k == -2) { const char *e = getenv("SSBU_RB_NET_TEST_EH"); eh_k = -1; if (e && *e) { eh_from = 8; sscanf(e, "%d,%lld", &eh_k, &eh_from); } eh_last = nnunwind_events(); }
            if (eh_k >= 0 && !g_rbg_noring) {
                long ev = nnunwind_events();
                if (ev != eh_last && i >= eh_from) {
                    int k = eh_k > 0 ? eh_k : 1 + (eh_turn++ % 6);
                    if (k > i - 1) k = (int)(i - 1);
                    eh_last = ev; eh_n++;
                    if (eh_n <= 20 || eh_n % 100 == 0) LOG("r1: RB NET TEST_EH: %lld: throws / catch entries at frame %lld: rollback of %d frames\n", eh_n, i, k);
                    if (k > 0 && rbg_rollback(c, i, (int)(i - k + 1))) return;
                }
                eh_last = ev;
            }
        }
    }
    /* the next pass is a real one (frame i + 1): pending wrong guesses first, then the other player, then the tick */
    double tw = now_ms(); int gorb = g_rbg_gorb;        /* (Arena perf) the re-run passes of a rollback made after the pacing wait: same tick */
    if (g_rbg_wrb_pend) g_gl_wrb += tw - g_rbg_wrb_t0; else if (!gorb && g_rbg_tick0 > 0) { g_gl_work = tw - g_rbg_tick0; g_gl_k = g_rbg_tick_k; }      /* (SSBU_RB_GAPLOG) */
    if (!gorb && !g_rbg_wrb_pend && g_rbg_sched > 0) {      /* (phase 3) a real pass ended: its time from its scheduled tick (deadline 16.67 ms) */
        if (!g_rbg_late) g_rbg_late = calloc(RBG_NT, sizeof *g_rbg_late);
        if (g_rbg_late && g_rbg_nlate < RBG_NT) g_rbg_late[g_rbg_nlate++] = tw - g_rbg_sched; }
    if (g_rbg_olon < 0) { const char *e = getenv("SSBU_RB_OLSTAT"); g_rbg_olon = !(e && e[0] == '0');
        if (g_rbg_olon) { g_rbg_olv = calloc(RBG_NT, sizeof *g_rbg_olv); g_rbg_olkind = calloc(RBG_NT, 1); g_rbg_olk = calloc(RBG_NT, 1); if (!g_rbg_olv || !g_rbg_olkind || !g_rbg_olk) g_rbg_olon = 0; } }
    if (g_rbg_olon > 0) {                               /* (round 13, measure) the online-like cost (above) */
        if (g_rbg_wrb_pend) { g_rbg_ol_part += tw - g_rbg_wrb_t0; g_rbg_ol_pk += g_rbg_cur_k; g_rbg_ol_have = 1; }      /* the re-run passes of a rollback started in the wait ended */
        else if (!gorb && g_rbg_tick0 > 0) {            /* a real tick ended */
            int kind = 0; double v = tw - g_rbg_tick0; int kk = g_rbg_tick_k;
            if (g_rbg_ol_have) { kind = g_rbg_tick_k ? 4 : 3; v += g_rbg_ol_part; kk += g_rbg_ol_pk; }
            else if (g_rbg_tick_k) kind = g_rbg_tick_go ? 2 : 1;
            if (kind && g_rbg_nol < RBG_NT) { g_rbg_olv[g_rbg_nol] = (float)v; g_rbg_olkind[g_rbg_nol] = (unsigned char)kind; g_rbg_olk[g_rbg_nol] = (unsigned char)(kk > 255 ? 255 : kk); g_rbg_nol++; }
            g_rbg_ol_have = 0; g_rbg_ol_part = 0; g_rbg_ol_pk = 0;
        }
    }
    g_rbg_wrb_pend = 0;
    if (!gorb && g_rbg_tick0 > 0 && g_rbg_nw < RBG_NT) { g_rbg_work[g_rbg_nw] = (float)(tw - g_rbg_tick0); if (g_rbg_wnet) g_rbg_wnet[g_rbg_nw] = (float)(g_hr_net_ms - g_rbg_net0); g_rbg_wcyc[g_rbg_nw] = (float)((rgs_cyc_now() - g_rbg_cyc_go) / 1e6); g_rbg_wk[g_rbg_nw] = (unsigned char)(g_rbg_tick_k > 255 ? 255 : g_rbg_tick_k); if (g_rbg_wab) g_rbg_wab[g_rbg_nw] = (unsigned char)g_rbab_side; g_rbg_nw++; }
    if (g_bn_on) rbg_bench_tick(i);                     /* (round 12, TEST) SSBU_BENCH (g_bn_on: -1 until read, 0 off) */
    if (!gorb && g_rbg_tick0 > 0) {      /* (stability phase) a slow tick: its parts; and the max per window of 1200 real frames */
        static int thr = -1; if (thr < 0) { const char *e = getenv("SSBU_RB_SLOWTICK"); thr = e ? atoi(e) : 25; }
        static double wmax; static long long wmax_f, slow_n, slow_match = -1; double wk = tw - g_rbg_tick0;
        if (wk > wmax) { wmax = wk; wmax_f = i; }
        if (g_rbg_real % 1200 == 0) { if (thr > 0) LOG("r1: SLOWTICK window to frame %lld: max %.2f ms at frame %lld (process up %.0f s)\n", i, wmax, wmax_f, tt_up_s()); wmax = 0; }
        if (slow_match != rbn_match_number()) { slow_match = rbn_match_number(); slow_n = 0; }
        if (thr > 0 && wk > thr && slow_n++ < 200) {
            char b[1400]; int at = snprintf(b, sizeof b, "r1: SLOWTICK frame %lld: %.2f ms (k %d, process up %.0f s):", i, wk, g_rbg_tick_k, tt_up_s());
            double ours = 0; for (int k = 0; k < (int)(sizeof g_tt / sizeof g_tt[0]); k++) if (g_ttn[k]) { at += snprintf(b + at, sizeof b - at > 0 ? sizeof b - at : 0, " %s %.2f(%lld)", g_tt_name[k], g_tt[k], g_ttn[k]); }
            LOG("%s\n", b);
        }
    }
    memset(g_tt, 0, sizeof g_tt); memset(g_ttn, 0, sizeof g_ttn);
    if (!gorb) g_rbg_tick0 = 0;
    int stalled = 0; double ts = 0;
    /* SSBU_RB_FIRST_LOG=<n> (TEST ONLY, default off): the match's first n frames, one line each: when (the PC's own clock, the same for two games on
     * one PC), what this game has sent and what it has of the other's, how long it waited */
    static int fl = -1; static long long fl_done = -1; static double fl_t0, fl_t1; if (fl < 0) { const char *e = getenv("SSBU_RB_FIRST_LOG"); fl = e ? atoi(e) : 0; }
    double fl_in = fl > 0 ? now_ms() : 0; if (i < fl_done) fl_done = -1;
    for (;;) {
        rbn_drain(i);
        int m = rbg_take_mm();
        if (m > 0 && m <= i) { if (g_rbg_noring) { g_rbg_miss++; if (g_rbg_miss <= 10) LOG("r1: RB NET: wrong guess at frame %d WITHOUT the ring: cannot be rolled back (desync)\n", m); }
                               else { if (stalled) { g_rbg_stall_ms += now_ms() - ts; } if (rbg_rollback(c, i, m)) return; } }
        /* (hs14) the ring short of pool memory (its last capture given up): no frame on a guess until a capture succeeds */
        if (g_rgs_next - rbn_confirmed() <= (g_rbg_noring || g_rg_short || g_sq_lock ? 0 : rbn_ahead())) break;
        if (!g_rbg_noring && g_rg_short && g_rgs_next - rbn_confirmed() <= rbn_ahead() && !stalled) g_rbg_short_waits++;
        rbg_peer_gone_check(i);                         /* (SSBU_ONLINE_PEER_GONE_S) also while waiting here (its pings may go on without pads) */
        if (g_rbg_pg) break;                            /* (SSBU_ONLINE_PEER_GONE_S) decided: no wait for the other game any more */
        if (rbn_peer_gone()) { if (!g_rbg_gone++) LOG("r1: RB NET: no message from the other player for 5 s at frame %lld: going on alone (guesses)\n", i); break; }
        {   int rbn_peer_over(void), ov = rbn_peer_over();
            if (ov) {                                   /* (29/12) a room: its fight is over, or it stands still: not for ever */
                if (!g_rbg_gone++) { int nnldn_text_it(void); void menu_popup(const char *title, const char *text); int it = nnldn_text_it();
                    LOG("r1: RB NET: no pads from the other player for %s at frame %lld, its pings go on (%s): going on alone (guesses)\n", ov == 1 ? "SSBU_ROOM_PEER_OVER_S" : "SSBU_ROOM_PEER_STILL_S", i, ov == 1 ? "its match is over" : "it stands still");
                    menu_popup(it ? "Partita non pi\xc3\xb9 in comune" : "No longer the same match", it ? "L'altro giocatore non \xc3\xa8 pi\xc3\xb9 in questa partita. Qui va avanti da sola." : "The other player is no longer in this match. It goes on alone here."); }
                break; } }
        if (!stalled) { stalled = 1; ts = now_ms(); g_rbg_stalls++; r1_ring_let_go(); }
        rbg_set_waits(1);
        {   /* while waiting: our newest pads again every 50 ms (a lost datagram must not leave both games waiting), a line every 2 s */
            static double last_tx, last_log; double now = now_ms();
            if (now - last_tx >= 50) { last_tx = now; rbn_resend(); }
            if (now - ts >= 2000 && now - last_log >= 2000) { last_log = now; char st[200]; rbn_status(st, sizeof st);
                LOG("r1: RB NET: waiting for the other player at frame %lld for %.0f ms: %s\n", i, now - ts, st); }
        }
        /* (round 15) with SSBU_RB_PACE_TIMER=1 the 0.5 ms wait above was a plain spin (no Sleep(0)): with both games' main threads placed
         * on the same logical CPU (rbg_pin, two games on one PC) and this one at a higher dynamic priority (12 against 10-11), the other
         * game's main stayed READY with no CPU for 15 s and its pads never came (neon93\r15: pairsnap r15_m3a). Here the wait sleeps on
         * the timer or the receive event: no CPU while the other game is awaited. */
        if (g_pw_mode == 1 && g_rbg_timer) rbg_sleep_until(now_ms() + 0.5, rbn_rx_event());
        else rbg_wait_until(now_ms() + 0.5);
    }
    if (stalled) { g_rbg_stall_ms += now_ms() - ts; g_gl_stall += now_ms() - ts; }
    if (fl > 0 && i <= fl && i > fl_done) {
        char st[200]; rbn_status(st, sizeof st); double t = now_ms(); if (fl_done < 0) fl_t0 = fl_t1 = fl_in; fl_done = i;
        LOG("r1: RB NET FIRST: frame %lld: reached at %.1f ms (clock %.1f), %.1f ms after the frame before was let go, waited %.1f ms: %s\n", i, fl_in - fl_t0, fl_in, fl_in - fl_t1, t - fl_in, st);
        fl_t1 = t;
    }
    r1_ring_let_go();
    rbg_peer_gone_check(i);                             /* (SSBU_ONLINE_PEER_GONE_S) a ranked match whose other game went silent */
    rbg_set_waits(0);
    rbn_finalize(g_rbg_pend > 0 && g_rbg_pend - 1 < i ? g_rbg_pend - 1 : i);      /* (R3 pub1) a refused load: its frames are not final yet */
    if (ranked_sets_on() && g_rbg_in_match == 1) { void rbn_set_idle(long long cur); rbn_set_idle(i); }
    {   void online_elo_sample(long long real_frames); online_elo_sample(g_rbg_real); }      /* (0.2.53) the fighters' stocks, read only: the ranked result */
    {   void room_mastery_sample(long long real_frames); room_mastery_sample(g_rbg_real); }      /* (0.2.58) the same, a room's match: its mastery RESULT (room_mastery.c) */
    if (g_rbg_gc_late < 0) { const char *e = getenv("SSBU_RB_GC_LATE"); g_rbg_gc_late = !(e && e[0] == '0'); }
    if (!gorb) { if (g_rbg_gc_late > 0) g_rbg_gc_want = i; else rbg_gc_idle(c, i); }      /* (rollback 8 ms) the Lua collector's work of this frame, in the idle part of the tick (crash phase: at the end of the wait) */
    {   /* (Arena perf) the task workers let go here, before the pacing wait (no load or capture follows in this tick): the
         * kick's preparation jobs run during the wait instead of after it. SSBU_RB_NET_EARLY_GO=0: at H2 as before */
        static int eg = -1; if (eg < 0) { const char *e = getenv("SSBU_RB_NET_EARLY_GO"); eg = !e || atoi(e) != 0; }
        if (g_ra_nkd && g_ra_phase == 0) ra_kd_flush(c, 1);      /* (round 11, SSBU_RB_KICKDEFER) the real pass's list A / B kicks, after its capture */
        if (eg && g_ra_wh_on) { ra_workers_release(); SetEvent(g_ra_wd_ev); } }
    if (gorb && g_rbg_defcap == i) { double tc = now_ms(); if (!rbg_capture(i, c)) g_rbg_capfail++; g_rbg_t_recap += now_ms() - tc; g_rbg_n_recap++; g_rbg_defcap = -1; }      /* (rb-8ms, RECAP=7) no wait in this tick: now */
    if (gorb) { g_rbg_gorb = 0; return; }              /* (Arena perf) this tick's real pass now: its safe point counts the whole tick */
    if (g_rbg_pace) {
        double extra = rbn_pace_extra(g_rgs_next), period = (1000.0 / 60.0 + extra) / (g_bn_on > 0 ? rbg_bench_speed() : 1.0), now = now_ms();
        if (g_rbg_next <= 0 || now - g_rbg_next > 3 * period) g_rbg_next = now;      /* (far behind: no catching up in a burst) */
        /* (0.2.40 test, after Rsoto95 841ae28) SSBU_RB_NET_TSWAIT=1: the time sync's extra wait is waited also when this game is
         * a little behind its own schedule (there the extra only shortened the catching up and the lead stayed) */
        { static int tw = -1; if (tw < 0) { const char *e = getenv("SSBU_RB_NET_TSWAIT"); tw = e && atoi(e) != 0; }
          if (tw && extra > 0 && g_rbg_next < now + extra) g_rbg_next = now + extra; }
        if (g_rbg_waitrb < 0) { const char *e = getenv("SSBU_RB_NET_WAITRB"); g_rbg_waitrb = !e || atoi(e) != 0; }
        if (g_rbg_gocheck < 0) { const char *e = getenv("SSBU_RB_NET_GOCHECK"); g_rbg_gocheck = !e || atoi(e) != 0; e = getenv("SSBU_RB_NET_TEST_GOLATE"); g_rbg_golate = e ? atoi(e) : 0; }
        if (g_rbg_golate > 0 && rbn_loop() && g_rbg_wpad_frame != i + 1) {      /* loop test: this tick's early pads arrive at a random point of the wait */
            static unsigned gs = 777; gs = gs * 1103515245u + 12345u; g_rbg_wpad_frame = i + 1;
            g_rbg_wpad_at = (int)((gs >> 16) % 100) < g_rbg_golate ? now + (g_rbg_next - now) * (double)((gs >> 8) % 100) / 100.0 : -1; }
        if (g_rbg_waitrb && rb_feat(64, 1) && !g_rbg_noring && g_rg_ready) {
            /* (Arena, phase 3) the wait in slices of <= 1 ms; a wrong guess found in it is rolled back now (as the go check
             * does after the wait), the rest of the wait follows when the re-run passes are done (this code runs again) */
            HANDLE ev = rbn_rx_event();
            for (;;) {
                double t = now_ms();
                if (g_rbg_dc_lead < 0) { const char *e = getenv("SSBU_RB_NET_DEFCAP_MS"); g_rbg_dc_lead = e ? atof(e) : 1.8; }
                if (t >= g_rbg_next - 0.3 - (g_rbg_gc_want == i ? rbg_gc_lead() - 0.3 : 0.0) - (g_rbg_defcap == i ? g_rbg_dc_lead : 0.0)) break;
                if (g_rbg_wpad_at > 0 && t >= g_rbg_wpad_at && g_rbg_wpad_frame == i + 1) { rbn_drain(i + 1); g_rbg_wpad_at = -1; }
                rbn_drain(i);
                int m = rbg_take_mm();
                double wake = g_rbg_next - 0.3 - (g_rbg_gc_want == i ? rbg_gc_lead() - 0.3 : 0.0) - (g_rbg_defcap == i ? g_rbg_dc_lead : 0.0);
                if (g_rbg_wpad_at > 0 && g_rbg_wpad_frame == i + 1 && g_rbg_wpad_at < wake) wake = g_rbg_wpad_at;
                if (rbn_hint_on()) {
                    /* (rb_net.c THE HINT) the controller looked at every ms of this wait; the last look 1.9 ms before the frame, none in its last
                     * 1.1 ms: the frame's own poll reads the devices again only when the last reading is 1 ms old (nnpad_sdl.c nnpad_poll) */
                    static double look; double last = g_rbg_next - 1.9 < wake - 0.2 ? g_rbg_next - 1.9 : wake - 0.2;
                    if (look > t) look = 0;
                    if (t <= g_rbg_next - 1.1 && (t - look >= 0.9 || t >= last)) { rbn_hint_look(g_rbg_next - t, t >= last); look = t; }
                    if (t < last) { double w = look + 1.0 < last ? look + 1.0 : last; if (w < wake) wake = w; }
                }
                if (m > 0 && m <= i) {
                    if (g_rbg_wm_frame != i) { g_rbg_wm_frame = i; g_rbg_n_wmis++; g_rbg_wm_t0 = t; }      /* a wrong guess known inside this wait */
                    int held = 0;
                    if (rbg_peek_idle()) { double pk = g_ra_park_ms; g_ra_park_ms = 0.3; held = ra_hold_quiet(0.3); g_ra_park_ms = pk; g_rbg_n_wpeek++; }
                    if (!held) { g_rbg_n_wbusy++; rbn_put_mismatch(m); if (t + 0.5 < wake) wake = t + 0.5; }      /* threads busy (preparation jobs): again in 0.5 ms */
                    else {
                        g_rg_kept = 1; double t0 = now_ms();
                        g_rbg_gotry = 1; int r = rbg_rollback(c, i, m); g_rbg_gotry = 0;
                        if (r) { g_rbg_wrb_t0 = t; g_rbg_n_wrb++; g_rbg_wrb_ms += g_rbg_next - t0; g_rbg_wm_hold_ms += t0 - g_rbg_wm_t0; g_rbg_wrb_pend = 1; return; }      /* re-run passes now; then back here for the rest of the wait */
                        r1_ring_let_go();
                    }
                }
                rbg_sleep_until(wake, ev);
            }
        }
        if (now_ms() > g_rbg_next + 0.5) { g_rbg_wrb_late++; g_rbg_wrb_late_ms += now_ms() - g_rbg_next; }      /* the tick already passed (a rollback in the wait ran past it) */
        if (g_rbg_defcap == i) {                         /* (rb-8ms, RECAP=7) the deferred capture of the last re-run pass's state */
            if (g_rbg_dc_lead < 0) { const char *e = getenv("SSBU_RB_NET_DEFCAP_MS"); g_rbg_dc_lead = e ? atof(e) : 1.8; }
            rbg_wait_until(g_rbg_next - g_rbg_dc_lead); if (now_ms() > g_rbg_next - g_rbg_dc_lead + 0.5) g_rbg_dc_late++;
            static int dcfar = -1; if (dcfar < 0) { const char *e = getenv("SSBU_RB_DCFAR"); dcfar = e && atoi(e) > 0; }      /* (rb-8ms, option: r1_ring.c g_rg_cap_far) */
            g_rg_cap_far = dcfar; g_rg_capkind = 1;
            double tc = now_ms(); if (!rbg_capture(i, c)) g_rbg_capfail++; g_rbg_dc_ms += now_ms() - tc; g_gl_dc += now_ms() - tc; g_rbg_dc_n++; g_rbg_defcap = -1;
            g_rg_cap_far = 0; g_rg_capkind = 0;
        }
        if (g_rbg_gc_want == i) { rbg_wait_until(g_rbg_next - rbg_gc_lead()); double tg = now_ms(); rbg_gc_late_run(c, i); g_gl_gc += now_ms() - tg; }
        g_gl_extra = extra;
        rbg_wait_until(g_rbg_next);
        g_rbg_sched = g_rbg_next;
        g_rbg_next += period;
    }
    double go = now_ms();
    /* (pace telemetry: the time sync extra computed at tick N lengthens the gap N -> N+1, so the gap ending at tick N
     * is excluded when this wait's extra or the previous wait's extra was above 0; read before the log below clears it) */
    double pace_extra = g_gl_extra > g_pace_prev_extra ? g_gl_extra : g_pace_prev_extra;
    g_pace_prev_extra = g_gl_extra;
    {   /* (0.2.80 feat/rb-smooth, TEST ONLY) SSBU_RB_GAPLOG=<ms>: a line for every tick that began more than <ms> after the one before:
         * where the time went (the tick before's work and rollback length, the wait's parts, how late against the match clock) */
        static double thr = -1; static int nl; if (thr < 0) { const char *e = getenv("SSBU_RB_GAPLOG"); thr = e ? atof(e) : 0; }
        static DWORD pf_last; DWORD pf_now = 0;      /* (feat/rb-start) the process's page faults since the tick before (soft + hard), and the PC's free RAM */
        if (thr > 0) { struct { DWORD cb, PageFaultCount; SIZE_T w[9]; } pm; BOOL WINAPI K32GetProcessMemoryInfo(HANDLE, void *, DWORD);
            memset(&pm, 0, sizeof pm); pm.cb = sizeof pm; if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm)) pf_now = pm.PageFaultCount; }
        if (thr > 0 && g_rbg_last_go > 0 && go - g_rbg_last_go > thr && nl++ < 400) {
            MEMORYSTATUSEX ms; ms.dwLength = sizeof ms; double avail = GlobalMemoryStatusEx(&ms) ? ms.ullAvailPhys / 1048576.0 : -1;
            LOG("r1: GAPLOG frame %lld: gap %.2f ms: tick before work %.2f (k %d) | in the wait: re-run passes of a rollback %.2f, deferred capture %.2f, lua gc %.2f, stall %.2f, time sync extra %.2f | late against the clock %.2f (planned %.2f after the tick before) | lazy base pass running %d | page faults %lu, free RAM %.0f MB\n",
                i, go - g_rbg_last_go, g_gl_work, g_gl_k, g_gl_wrb, g_gl_dc, g_gl_gc, g_gl_stall, g_gl_extra, g_rbg_pace && g_rbg_sched > 0 ? go - g_rbg_sched : -1.0, g_rbg_pace && g_rbg_sched > 0 ? g_rbg_sched - g_rbg_last_go : -1.0, (int)g_lb_active,
                pf_last ? (unsigned long)(pf_now - pf_last) : 0ul, avail); }
        pf_last = pf_now;
        g_gl_wrb = g_gl_dc = g_gl_gc = g_gl_stall = g_gl_extra = 0; }
    g_rbg_go_sched = g_rbg_pace && g_rbg_sched > 0 ? g_rbg_sched : go;      /* (0.2.38) the present queue counts from the tick's place on the match clock */
    if (g_rbg_last_go > 0 && g_rbg_ng < RBG_NT) g_rbg_gap[g_rbg_ng++] = (float)(go - g_rbg_last_go);
    rbg_pace_go(g_rbg_last_go > 0 ? go - g_rbg_last_go : 0, pace_extra, g_rbg_real);
    pw_opts(); pw_go(i, go, g_rbg_pace && g_rbg_sched > 0 ? g_rbg_sched : -1.0);      /* (round 13) PACEWAIT lines (SSBU_PACESTAT / SSBU_RB_PACE_WSTAT) */
    g_rbg_last_go = go; g_rbg_tick0 = go; g_rbg_net0 = g_hr_net_ms; g_rbg_tick_k = 0; g_rbg_tick_go = 0; g_rbg_cyc_go = rgs_cyc_now();
    rbg_pace_spin();
    if (g_rbg_gocheck < 0) { const char *e = getenv("SSBU_RB_NET_GOCHECK"); g_rbg_gocheck = !e || atoi(e) != 0; e = getenv("SSBU_RB_NET_TEST_GOLATE"); g_rbg_golate = e ? atoi(e) : 0; }
    if (!g_rbg_noring && g_rg_ready) {                  /* (Arena perf) GO CHECK (above) */
        if (g_rbg_golate > 0 && rbn_loop() && g_rbg_pace) { if (g_rbg_wpad_frame == i + 1 && g_rbg_wpad_at > 0) { rbn_drain(i + 1); g_rbg_wpad_at = -1; } }      /* (v2) arrived in the wait, seen now */
        else if (g_rbg_golate > 0 && rbn_loop()) { static unsigned gs = 12345; gs = gs * 1103515245u + 12345u; if ((int)((gs >> 16) % 100) < g_rbg_golate) rbn_drain(i + 1); }
        if (g_rbg_gocheck && rb_feat(32, 1)) {
            rbn_drain(i);
            int m = rbg_take_mm();
            if (m > 0 && m <= i) {
                double pk = g_ra_park_ms; g_ra_park_ms = 0.5; int held = ra_hold_quiet(1.0); g_ra_park_ms = pk;
                if (!held) { g_rbg_n_gobusy++; rbn_put_mismatch(m); }      /* a thread still running: at the next safe point, as before */
                else {
                    g_rg_kept = 1;                          /* the load takes the threads held here */
                    g_rbg_gotry = 1; int r = rbg_rollback(c, i, m); g_rbg_gotry = 0;
                    if (r) { g_rbg_gorb = 1; g_rbg_n_gorb++; g_rbg_tick_go = 1; return; }
                    r1_ring_let_go();                       /* (not loaded: the threads go on) */
                }
            }
        }
    }
    if (g_rbg_real % 600 == 0) {      /* (memory phase, diagnosis) */
        static int md = -1; if (md < 0) { const char *e = getenv("SSBU_RB_MEMDIAG"); md = e && e[0] == '1'; }      /* (test) SSBU_RB_MEMDIAG=1: on (it walks every page entry: ~10 ms) */
        if (md) { extern long long g_fib_made[4];
            size_t ent = 0, fp = 0, cb = 0, nent = 0; for (int k = 0; k < g_rg_cap; k++) { ent += g_rg[k].entcom; fp += g_rg[k].fpool_com; cb += g_rg[k].cbd_com; nent += g_rg[k].nent; }
            size_t idx_pool = 0; for (size_t k = 0; k < (size_t)g_rg_n1 + g_rg_n2 + g_rg_nx; k++) if (g_rg_idx[k] >= 2) idx_pool++;
            struct { DWORD cb, PageFaultCount; SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage; } pm;
            BOOL WINAPI K32GetProcessMemoryInfo(HANDLE, void *, DWORD); memset(&pm, 0, sizeof pm); pm.cb = sizeof pm; K32GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm);
            LOG("r1: MEMDIAG frame %lld: private %.0f MB, working set %.0f MB | pool made %u (%.0f MB) committed %u free %u, pages whose newest copy is in the pool %zu (%.0f MB) | slots: entries %zu (committed %.0f MB), fiber pools %.0f MB, command buffers %.0f MB | lazy base active %d | host fibers made: fib_init %lld (replacing %lld), restore %lld (replacing %lld); listed %d, deleted %lld\n",
                (long long)g_rbg_real, pm.PrivateUsage / 1048576.0, pm.WorkingSetSize / 1048576.0, g_rg_bump, g_rg_bump * (double)PG / 1048576.0, g_rg_pcom, g_rg_nfree,
                idx_pool, idx_pool * (double)PG / 1048576.0, nent, ent / 1048576.0, fp / 1048576.0, cb / 1048576.0, (int)g_lb_active, g_fib_made[0], g_fib_made[1], g_fib_made[2], g_fib_made[3], g_fr_n, g_fr_deleted);
        }
    }
    if (g_rbg_real % 600 == 0) LOG("r1: RB NET: frame %lld: %lld rollbacks (%lld frames again), %lld stalls (%.0f ms), round trip %d ms, delay %d, remote pads up to %lld, clock ahead of the other game by %.1f ms\n",
                                   i, g_rbg_rb, g_rbg_rerun, g_rbg_stalls, g_rbg_stall_ms, rbn_rtt_ms(), rbn_delay(), rbn_confirmed(), rbn_offset_ms());
}
/* (hs11, TEST ONLY) SSBU_RB_NET_TEST_STK=1: the hs13 crash on purpose. Everything this file does at H2 runs on a host stack
 * of 1 MB placed at a fixed free address inside window 2 (0x7180000000 or above; in hs13 it was main's own Windows stack at
 * 0x72659f4000), set up before the first save (TEB stack limits switched with it); at every H2 the page under the stack
 * pointer is marked as written (what an instrumented write through a pointer to a host local did in hs13). Normally that
 * stack is left out of the state (r1_host_stack_note); with SSBU_R1_HOST_STACKS=0 a load copies an old page of it back
 * while H2 waits for the copy threads (hs13: c0000005 at rip 0). */
static int g_rbt = -1; static uint8_t *g_rbt_stk; static Ctx *g_rbt_c; static long long g_rbt_marks;
static void rbt_body(void) {
    volatile uint8_t probe[64]; probe[0] = 1;
    void r1_wrote(uint64_t a, uint64_t n);
    r1_wrote((uint64_t)(uintptr_t)probe & ~0xfffull, 0x1000); g_rbt_marks++;
    rbg_step_body(g_rbt_c);
}
static void rbg_step(Ctx *c) {
    { void log_flush_tick(void); if (g_rbg_in_match == 1 || g_rbg_in_match == 3) log_flush_tick(); }
    if (!g_rbg_in_match) { int rbn_fight_pending(void); void rbn_gh_announce(void); if (rbn_fight_pending() && !rbn_match_cancelled()) rbn_gh_announce(); }      /* (M124.3) the hold messages keep going after a hold without a stop, also in fight passes before GO! (rb_net.c: nothing once the match started) */
#ifndef _WIN32
    g_rbt = 0;                                             /* (that test is written for the Windows thread block) */
#endif
    if (g_rbt < 0) {
        const char *e = getenv("SSBU_RB_NET_TEST_STK"); g_rbt = e && atoi(e) > 0;
        for (uint64_t a = 0x7180000000ull; g_rbt && !g_rbt_stk && a < 0x7300000000ull; a += 0x10000000ull)
            g_rbt_stk = VirtualAlloc((void *)(uintptr_t)a, 1u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (g_rbt && !g_rbt_stk) g_rbt = 0;
        if (g_rbt) { r1_host_stack_note((uint64_t)(uintptr_t)g_rbt_stk, (uint64_t)(uintptr_t)g_rbt_stk + (1u << 20));
            LOG("r1: RB NET TEST_STK: H2 runs on a host stack at %p..%p (inside window 2)\n", (void *)g_rbt_stk, (void *)(g_rbt_stk + (1u << 20))); }
    }
    if (!g_rbt) { rbg_step_body(c); return; }
#ifdef _WIN32
    g_rbt_c = c;
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb(); void *ob = tib->StackBase, *ol = tib->StackLimit;
    uint8_t *top = g_rbt_stk + (1u << 20) - 256;
    tib->StackBase = g_rbt_stk + (1u << 20); tib->StackLimit = g_rbt_stk;
    __asm__ volatile("movq %%rsp, %%rbx\n\t"
                     "movq %0, %%rsp\n\t"
                     "subq $32, %%rsp\n\t"
                     "callq *%1\n\t"
                     "movq %%rbx, %%rsp\n\t"
                     : : "r"(top), "r"(rbt_body)
                     : "rbx", "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "cc", "memory");
    tib->StackBase = ob; tib->StackLimit = ol;
#endif
}
/* nnhid.c (through r1_pad / r1_pad_id): the pad of port id (0 / 1) in the pass now running */
static void rbg_pad(int id, uint64_t *b, int *lx, int *ly, int *rx, int *ry) {
    if (g_rbg_in_match == 2 && (id == 0 || id == 1)) {  /* (hs12) a match that was not agreed: this PC's player 1 pauses, then holds L + R + A (the game's own way out of a match), again every 4 s */
        /* (debug_mode.c makes it Final Destination with one stock) player 1 walks off the left edge for 20 s, which ends the
         * match the game's own way (results, then the stage select and the character select: run hw2 showed that pause +
         * L + R + A did NOT end it); after that the pause / L + R + A cycle as a last resort */
        uint64_t bb = 0; int stick = 0; double el = now_ms() - g_rbg_quit_t0;
        /* (R3 pub1, testers 2026-10-20: "controls spazzing, moving by itself, can't press anything", then "fighting myself") the
         * player is told on screen for the whole time that this game is leaving the match by itself, and after 60 s the pad is
         * HIS again (the notice says how to quit: + then L + R + A) instead of being driven for ever. SSBU_RB_NET_LEAVE_MS: the
         * 60 s (test). */
        {   static double next_note, seen_t0; static int given_back; static double leave_ms = -1; extern void menu_notice(const char *text); const char *rbn_hs_why(void);
            if (leave_ms < 0) { const char *e = getenv("SSBU_RB_NET_LEAVE_MS"); leave_ms = e && atof(e) > 0 ? atof(e) : 60000.0; }
            if (seen_t0 != g_rbg_quit_t0) { seen_t0 = g_rbg_quit_t0; next_note = 0; given_back = 0; }
            if (rb_set_conduct()) {                    /* (Ranked sets) dash and jump off the stage, pause + L + R + A for the last 10 s of the 60; set_walk.h */
                if (el >= leave_ms) {
                    if (!given_back) { given_back = 1; LOG("r1: RB NET: the set's match that was not agreed did not end by itself in %.0f s: the controls are the player's again\n", leave_ms / 1000.0);
                        menu_notice("The set goes on: this game is played again.\nIt did not end by itself: go off the stage to end it."); }
                    return;
                }
                if (el >= 20000 && el >= next_note) {   /* (until then rb_net.c set_not_begun's window says it; Arena's own words here, "does not count", would be of a match alone) */
                    next_note = el + 500;
                    menu_notice("The set goes on: this game is played again.\nLeaving this one: player 1 goes off the stage by itself."); }
                if (el < leave_ms - 10000) { if (id == 0) stick = set_walk((long long)el, &bb); }
                else if (id == 0) { long long t = (long long)(el - (leave_ms - 10000)) % 4000; if (t >= 300 && t < 450) bb = 1ull << 10; else if (t >= 1200 && t < 3600) bb = (1ull << 6) | (1ull << 7) | 1ull; }
                *b = bb; *lx = stick; *ly = *rx = *ry = 0; return;
            }
            if (el >= leave_ms) {
                if (!given_back) { given_back = 1; LOG("r1: RB NET: the match that was not agreed did not end by itself in %.0f s: the controls are the player's again\n", leave_ms / 1000.0);
                    char t[400]; snprintf(t, sizeof t, "No online match (%s).\nThis game could not leave the match by itself: the controls are yours again.\nTo quit: press + (pause), then hold L + R + A.", rbn_hs_why()); menu_notice(t); }
                return;                                   /* the player's own pad from now on */
            }
            if (el >= next_note) { next_note = el + 500;
                char t[400]; snprintf(t, sizeof t, "No online match (%s).\nLeaving this match automatically (%.0f s): your fighter walks off the stage by itself,\nthen the game goes back to the character select. Your controls come back there.", rbn_hs_why(), el / 1000.0);
                if (g_rbg_prep_abort) snprintf(t, sizeof t, "This match is not played: %s.\nIt does not count: no rating change, no strike.\nLeaving it automatically (%.0f s): player 1 walks off the stage, then the game goes on.", rbn_hs_why(), el / 1000.0);      /* (0.2.83) */
                menu_notice(t); }
        }
        if (id == 0 && el < 20000) stick = -32767;
        else if (id == 0) { long long t = (long long)(el - 20000) % 4000; if (t >= 300 && t < 450) bb = 1ull << 10; else if (t >= 1200 && t < 3600) bb = (1ull << 6) | (1ull << 7) | 1ull; }
        *b = bb; *lx = stick; *ly = *rx = *ry = 0; return;
    }
    if (!g_rbg_in_match && g_rbg_ff_first >= 0 && g_rbg_basefix > 0 && (id == 0 || id == 1)) { *b = 0; *lx = *ly = *rx = *ry = 0; return; }   /* (net3) a pass before a late base: no pad */
    {   int rbn_fight_pending(void);                    /* (Arena) the agreed match's entry and countdown, before its base state: no pad on either game */
        if (!g_rbg_in_match && (id == 0 || id == 1) && rbn_fight_pending() && !rbn_match_cancelled() && !rbn_started()) {
            static long long said = -1; if (said != rbn_match_number()) { said = rbn_match_number(); LOG("r1: RB NET: the agreed match's pads held at none until its base state (fight frame %lld)\n", g_ff); }
            *b = 0; *lx = *ly = *rx = *ry = 0; return; } }
    if ((!g_rg_ready && !g_rbg_noring) || g_ra_off || !rbn_started() || id < 0 || id > 1) return;
    long long f = g_rgs_next;
    if (f < 1) return;
    if (id == 0 && g_ra_phase != 2 && f > g_rbg_lastlocal) {          /* a real pass: this game's own pad (port 1's devices / input sequence) */
        RbPad now; now.buttons = *b & 0xffffull; now.lx = (int16_t)*lx; now.ly = (int16_t)*ly; now.rx = (int16_t)*rx; now.ry = (int16_t)*ry;
        rbn_local_pad(f, now); g_rbg_lastlocal = f;
    }
    RbPad p = rbn_pad(id, f);
    *b = p.buttons; *lx = p.lx; *ly = p.ly; *rx = p.rx; *ry = p.ry;
    if (g_rbg_pg && id == 1 - (rbn_local_player() & 1)) {      /* (SSBU_ONLINE_PEER_GONE_S) the silent game's fighter walks off the stage */
        long long t = (long long)(now_ms() - g_rbg_pg_t0) / 12000;
        *b = 0; *lx = t & 1 ? 32767 : -32767; *ly = *rx = *ry = 0;
        if (rb_set_conduct()) *lx = set_walk((long long)(now_ms() - g_rbg_pg_t0), b);
    }
}
/* (0.2.96) a real pass ended and the game never read port 1 in it: this frame has no pad of this game's player (nnhid.c port1_is_player
 * is why it should not happen). A short gap (at most 30 frames, after a first pad) is sent as nothing pressed at once: the other game does not wait
 * for it. A longer one, or a match where port 1 was never read, is NOT filled: this game plays without the pads, so the two
 * would no longer be the same match, and a match that never started must stay one (the lobby voids it, nobody loses). It is said
 * in the log and, once a match, on the screen. A player who stands still is read like any other. */
static long long g_rbg_padmiss, g_rbg_padmiss_sent; static int g_rbg_padmiss_run, g_rbg_padmiss_said;
static void rbg_pad_missed(long long i) {
    if (i < 1 || g_rbg_in_match != 1) return;
    if (i <= g_rbg_lastlocal) { g_rbg_padmiss_run = 0; return; }
    g_rbg_padmiss++; g_rbg_padmiss_run++;
    if (g_rbg_padmiss <= 5) LOG("r1: RB NET: port 1 was not read in frame %lld: no pad of this game's player%s\n", i, g_rbg_lastlocal > 0 ? "" : " yet");
    if (g_rbg_lastlocal > 0 && g_rbg_padmiss_run <= 30) { RbPad none; memset(&none, 0, sizeof none); rbn_local_pad(i, none); g_rbg_lastlocal = i; g_rbg_padmiss_sent++; }
    if (g_rbg_padmiss_run >= 30 && !g_rbg_padmiss_said) {
        void menu_popup_ms(const char *title, const char *text, int ms);
        g_rbg_padmiss_said = 1;
        LOG("r1: RB NET: port 1 NOT READ for %d frames (frame %lld, %s): this game's player cannot play this match\n", g_rbg_padmiss_run, i, g_rbg_lastlocal > 0 ? "it was read before" : "never read in it");
        printf("[rbnet] port 1 not read for %d frames at frame %lld: no input of this game's player\n", g_rbg_padmiss_run, i); fflush(stdout);
        menu_popup_ms("Your controller is not read", "Set it as Player 1 in the launcher, then start the game again.", 12000);
    }
}
static void rbg_report(void);
static void rbg_telemetry(void);                       /* (10/12, rb-delay-telemetry) below */
/* (hs12) r1_ring.c rgs_step, every safe point while no fight is on: the end of a match (once): its report, the ring
 * emptied, the session reset for the next match (whose first safe point makes the ring's base again: r1_ring_rebase) */
static void dfr_flush(void);                            /* (0.2.77) r1_state.c SSBU_RB_DCDEFER */
static DWORD WINAPI rbg_quit_later(LPVOID a) { Sleep((DWORD)(INT_PTR)a); TerminateProcess(GetCurrentProcess(), 0); return 0; }      /* (TEST: SSBU_TEST_QUIT_AT_END=<ms>) */
static void rbg_fight_off(void) {
    if (g_rbg_in_match && g_rbg_in_match != 1) rbg_holdbase_drop("the match was not agreed / is no rollback match");      /* (M121.3; in_match 0 = the entrance: rbg_entrance) */
    if (!g_rbg_in_match) return;
    if (g_rbg_in_match == 1) { const char *q = getenv("SSBU_TEST_QUIT_AT_END");      /* (10/12, TEST only, default off) this game closes at the fight's normal end, before its RESULT (the opponent-quit case of SSBU_QUIT_NOTICE / SSBU_QUIT_NOERR) */
        int ms = q && *q ? atoi(q) : 0;                 /* 1 (or 0): now, before the RESULT; more: that many ms later (after it) */
        if (q && *q && ms <= 1) { printf("[rbnet] TEST: this game ends itself at the fight's end, before its RESULT (SSBU_TEST_QUIT_AT_END)\n"); { void log_drain(void); log_drain(); } TerminateProcess(GetCurrentProcess(), 0); }
        if (ms > 1) { static int once; if (!once++) { HANDLE h = CreateThread(NULL, 0, rbg_quit_later, (LPVOID)(INT_PTR)ms, 0, NULL); if (h) CloseHandle(h);
            printf("[rbnet] TEST: this game ends itself %d ms after the fight's end (SSBU_TEST_QUIT_AT_END)\n", ms); fflush(stdout); } } }
    if (g_rbg_in_match == 1) { void online_elo_fight_end(long long real_frames); online_elo_fight_end(g_rbg_real); }      /* (0.2.53) the ranked RESULT, before the session forgets the match */
    if (g_rbg_in_match == 1) { void room_mastery_fight_end(long long real_frames); room_mastery_fight_end(g_rbg_real); }      /* (0.2.58) a room match's RESULT (mastery points, room_mastery.c) */
    if (g_rbg_in_match == 1 && !g_rbg_pg) { void rbn_quit_notice_arm(void); rbn_quit_notice_arm(); }      /* (10/12, SSBU_QUIT_NOTICE / SSBU_QUIT_NOERR, rb_net.c) the other game gone after this end: a notice, no game error */
    if (g_rbg_in_match == 1) { rbg_report(); r1_ring_lists(); rbg_telemetry(); r1_ring_let_go(); if (g_rg_ready) r1_ring_release(); r1_ring_match_end(); g_rbg_rebase = 1; }
    else if (g_rbg_in_match == 2 && g_rbg_prep_abort) {      /* (0.2.83) the match the prep check stopped: its base let go, the Online records back */
        r1_ring_let_go(); if (g_rg_ready) r1_ring_release(); r1_ring_match_end(); g_rbg_rebase = 1;
        { void nnhid_vib_match_end(void); nnhid_vib_match_end(); }
        { void dm_room_restore(void); dm_room_restore(); }
        LOG("r1: RB NET: the match the prep check stopped is over after %.1f s (player 1 walked off; not played, not counted)\n", (now_ms() - g_rbg_quit_t0) / 1000.0);
    }
    else if (g_rbg_in_match == 3) LOG("r1: RB NET: the Local Wireless room fight is over\n");
    else LOG("r1: RB NET: the match that was not agreed is over after %.1f s (player 1 walked off)\n", (now_ms() - g_rbg_quit_t0) / 1000.0);
    if (g_rbg_in_match == 1) { void nnhid_vib_match_end(void); nnhid_vib_match_end(); }      /* (room fixes) the match's rumble mapping over (nnhid.c vib_port) */
    if (g_rbg_in_match == 1 && rbn_room_rollback() && !rbn_online_rb()) { void nnhid_room_after(int on); nnhid_room_after(1); }      /* (0.2.17) the result screen's second player (nnhid.c) */
    if (g_rbg_in_match == 1 && rbn_online_rb()) { void nnhid_online_after(int on); nnhid_online_after(1); }      /* the result screen of an Online match: every local controller still (nnhid.c) */
    if (g_rbg_in_match == 1) { void dm_room_restore(void); dm_room_restore(); }      /* (0.2.17) a room's match: the room's mode and panel states back (debug_mode.c); not at the end of the waiting-stage fight, which comes after the match's set-up (0.2.16 gave them back before the match) */
    if (g_rg_nomem == 1) g_rg_nomem = 0;                /* (hs13) nothing was kept: the next match tries the ring again */
    g_rbg_noring = 0;
    rbg_adapt_end();                                    /* (round 17) */
    rbg_pin(0);
    LOG("r1: RB NET: match %d over: ring emptied, session reset for the next match\n", rbn_match_number());
    { char mk[24]; snprintf(mk, sizeof mk, "match%dover", g_rbg_in_match == 1 ? rbn_match_number() : 0); if (g_rbg_in_match == 1) input_mark(mk); else input_mark("localmatchover"); }
    LOG("r1: RB NET report: render dispatch begins on a command buffer still marked as recording, ended first (SSBU_RB_CBGUARD) %lld (the object twice in its pool: %lld)\n", g_rbg_cbg_n, g_rbg_cbg_dup);
    if (g_hold_more_n || g_hold_more_fail) LOG("r1: RB NET report: guest threads started while the others were being held (SSBU_RB_HOLDMORE) %lld; holds given up for one still starting %lld\n", g_hold_more_n, g_hold_more_fail);
    LOG("r1: RB NET report: holds refused while the font job runs (SSBU_RB_FONTHOLD) %lld, H1 over an H1 not let go (SSBU_RB_WHGUARD) %lld, main stuck in yields with threads held (SSBU_RB_UNSTICK) %lld (threads resumed %lld)\n", g_fonthold_n, g_ra_wh_double, g_unstick_n, g_unstick_res);
    LOG("r1: RB NET report: holds that waited for the font job %lld, count reset %lld; H1 waits for it %lld (%.3f ms each)\n", g_fontwait_n, g_fontwait_reset, g_fontwait_h1, g_fontwait_h1 ? g_fontwait_h1_ms / (double)g_fontwait_h1 : 0.0);
    if (g_fd_on > 0) LOG("r1: FONTDIAG: font job runs %lld, in progress at loads %lld, at the idle collector %lld, at other safe points %lld; list broken %lld times\n", g_fd_runs, g_fd_atload, g_fd_atgc, g_fd_atcap, g_fd_bad);
    g_rbg_gc_L = 0; g_rbg_gc_frame = -1;
    if (ranked_sets_on()) { void net_set_idle(int mine, int theirs); set_fight_on(0); net_set_idle(-1, -1); }
    { int was = g_rbg_in_match; g_rbg_in_match = 0; g_rbg_ff_first = -1;
      if (was == 1 || was == 2) g_rbg_held_mid = 0;
      if (was == 1) dfr_flush(); }      /* (0.2.77, SSBU_RB_DCDEFER, r1_state.c) the pages the game gave back in the match: decommitted now */
    g_rbg_hist_n = 0; g_rbg_rb = 0; memset(g_rbg_k, 0, sizeof g_rbg_k); g_rbg_rerun = g_rbg_miss = g_rbg_stalls = g_rbg_capfail = g_rbg_capskip = g_rbg_capskip_real = g_rbg_lastlocal = g_rbg_real = g_rbg_gone = 0; g_rbg_padmiss = g_rbg_padmiss_sent = 0; g_rbg_padmiss_run = g_rbg_padmiss_said = 0;
    g_rbg_stall_ms = g_rbg_load_ms = g_rbg_tick0 = g_rbg_next = g_rbg_last_go = 0;
    g_rbg_last_k = 0; g_rbg_max_k = 0; g_rbg_short_waits = 0; g_rg_short = 0; g_rg_need = -1; g_rbg_nw = g_rbg_ng = g_rbg_tick_k = 0; g_rbg_nol = 0; g_rbg_ol_have = 0; g_rbg_ol_part = 0; g_rbg_ol_pk = 0; g_rbg_rb_unheld = 0; g_rbg_recap_first = 0;
    g_rbg_t_pre = g_rbg_t_load = g_rbg_t_rerun = g_rbg_t_recap = g_rbg_t_pass0 = 0; g_rbg_n_rerun = g_rbg_n_recap = 0;
    g_rbg_wd_before = g_ra_wd_fired;
    g_rbg_pend = 0; g_rbg_gorb = 0; g_rbg_n_gorb = g_rbg_n_gobusy = 0;
    if (g_rbg_pg) LOG("r1: RB NET: the match whose other game went silent ended %.1f s after that (SSBU_ONLINE_PEER_GONE_S)\n", (now_ms() - g_rbg_pg_t0) / 1000.0);
    g_rbg_pg = 0; g_rbg_prep_abort = 0;
    rbn_match_reset();
}
/* (M121) r1_ring.c rgs_step, every safe point while no fight is on: the ENTRANCE HOLD (rb_net.c rbn_gh_*). The fight's GO! frame
 * (the base state) held the ring's rebase (~100 ms), the start barrier (the other game's rebase + a trip) and the prep check (a trip,
 * resent every 100 ms): one frame of ~150-300 ms at every GO!. At the entrance's first frame (the fighters' first frame line of the
 * agreed match, fighter_host.c g_fh_first_seed) the game stops one moment, before the entrance and the 3-2-1 play: the rebase's work
 * that does not need the GO! frame (r1_ring_prebase), then both games meet (their hashes and rings, rbn_gh_hold / rbn_gh_poll). The
 * game's own fight netcode keeps them in step from there; at GO! only the rebase's rest runs (rbn_gh_skip: no barrier, no prep wait).
 * The ring's first full save of a process (when no waiting-stage fight made it before) is made here too: the base at GO! is then a
 * rebase (SSBU_GO_HOLD_FIRST=0: at GO!, as before). SSBU_GO_HOLD=0: none of this (as 0.2.86). */
extern volatile uint64_t g_fh_first_seed;
/* (M124.5, log only) a frame over SSBU_GO_PREGAP_MS (default 300; 0 = off) between the entrance hold's end and GO!: its time
 * from the safe point before, how far after the hold, the main thread's CPU cycles in it (busy, or waiting on something) and our
 * own safe-point parts in it (g_tt). M124.4 laptop match 1 had one 2552 ms countdown frame at G-64 that no log explained. */
static int g_pg_arm, g_pg_n, g_pg_logged; static double g_pg_t, g_pg_t_hold, g_pg_tt[20]; static long long g_pg_ttn[20]; static ULONG64 g_pg_cy;
static void rbg_pregap_arm(double t_hold) {
    g_pg_arm = 1; g_pg_n = 0; g_pg_logged = 0; g_pg_t_hold = t_hold; g_pg_t = now_ms(); g_pg_cy = rgs_cyc_now();
    memcpy(g_pg_tt, g_tt, sizeof g_pg_tt); memcpy(g_pg_ttn, g_ttn, sizeof g_pg_ttn);
}
static void rbg_pregap(void) {
    int rbn_fight_pending(void);
    if (!g_pg_arm) return;
    if (g_rbg_in_match || rbn_started() || rbn_match_cancelled() || !rbn_fight_pending()) { g_pg_arm = 0; return; }
    static int thr = -1; if (thr < 0) { const char *e = getenv("SSBU_GO_PREGAP_MS"); thr = e ? atoi(e) : 300; }
    double now = now_ms(), gap = now - g_pg_t; ULONG64 cy = rgs_cyc_now(); g_pg_n++;
    if (thr > 0 && gap > thr && g_pg_logged < 20) {
        g_pg_logged++;
        char b[1400]; int at = snprintf(b, sizeof b, "r1: RB NET: long frame before GO!: %.0f ms, %d frames and %.0f ms after the hold's end (main thread CPU %.0f M cycles in it; our safe-point parts:",
                                        gap, g_pg_n, now - g_pg_t_hold, (double)(cy - g_pg_cy) / 1e6);
        int any = 0;
        for (int k = 0; k < 20; k++) if (g_ttn[k] != g_pg_ttn[k] && at < (int)sizeof b - 48) { at += snprintf(b + at, sizeof b - at, " %s %.1f(%lld)", g_tt_name[k], g_tt[k] - g_pg_tt[k], g_ttn[k] - g_pg_ttn[k]); any = 1; }
        LOG("%s%s)\n", b, any ? "" : " none");
    }
    g_pg_t = now; g_pg_cy = cy; memcpy(g_pg_tt, g_tt, sizeof g_pg_tt); memcpy(g_pg_ttn, g_ttn, sizeof g_pg_ttn);
}
static void rbg_entrance(Ctx *c) {
    rbg_pregap();
    rbg_adapt_pre();                                    /* (round 18, SSBU_RB_PIN_ADAPT_PRE) */
    int rbn_gh_on(void); void rbn_gh_announce(void); int rbn_gh_hold(int ring); int rbn_gh_poll(void); long long rbn_gh_peer_silent_ms(void); int rbn_gh_peer_passed(void); int rbn_gh_peer_at(void);
    uint64_t rbn_match_seed(void); uint32_t rbn_match_id(void); int rbn_fight_pending(void); int r1_ring_prebase(Ctx *c); void go_trace_mark(int kind);
    if (g_rbg_holdbase && !g_rbg_in_match && !rbn_started() && (!rbn_fight_pending() || rbn_match_cancelled())) rbg_holdbase_drop("the fight did not start");      /* (M121.3) */
    if (g_rbg_in_match || rbn_started() || !rbn_fight_pending() || rbn_match_cancelled() || !rbn_gh_on()) return;
    rbn_gh_announce();
    uint32_t mid = rbn_match_id(); uint64_t seed = rbn_match_seed();
    if (ranked_sets_on() && mid && seed && g_fh_first_seed == seed) {      /* (its versus screen goes once the entrances run and the game's own card, which is under it, is gone; after 300 frames in any case) */
        int set_card_there(void);
        static uint32_t m; static int n;
        if (m != mid) { m = mid; n = 0; }
        if (n >= 0 && ++n >= 4 && (!set_card_there() || n >= 300)) { if (n >= 300) printf("[set] versus: the game's card is still there after 300 frames\n"); set_versus_end("the entrances run"); n = -1; } }
    if (!mid || mid == g_rbg_held_mid || !seed || g_fh_first_seed != seed) return;
    g_rbg_held_mid = mid;
    go_trace_mark(1);
    double t0 = now_ms(); const char *first = ""; char fbuf[200];
    uint64_t r1_ring_holdsig(void);
    {   static int fo = -1, hb = -1; if (fo < 0) { const char *e = getenv("SSBU_GO_HOLD_FIRST"); fo = !(e && e[0] == '0'); e = getenv("SSBU_GO_HOLD_BASE"); hb = !(e && e[0] == '0'); }
        if (g_rbg_holdbase) rbg_holdbase_drop("an earlier match that never started");
        if (fo && !g_rg_ready && !g_rg_nomem && !g_rbg_rebase) {
            int wp = g_ra_wd_pause;
            r1_ring_capture(0, c);
            if (g_rg_ready) {
                g_rbg_rebase = 1;
                if (hb) { g_rbg_holdbase = 1; g_rbg_holdsig = r1_ring_holdsig(); snprintf(fbuf, sizeof fbuf, ", the ring's first full save made here and KEPT as the match's base (%.0f ms; GO! = one capture)", now_ms() - t0); first = fbuf; }
                else { r1_ring_let_go(); r1_ring_release(); first = ", the ring's first full save made here (the base at GO! is a rebase)"; }
            }
            else first = g_rg_nomem ? ", the ring's first full save NOT made (not enough memory)" : ", the ring's first full save not made now (GO! makes it)";
            g_ra_wd_pause = wp;
        }
        else if (hb && g_rg_ready && !g_rg_nomem && g_rbg_rebase) {
            if (r1_ring_rebase(0, c)) { g_rbg_holdbase = 1; g_rbg_holdsig = r1_ring_holdsig(); snprintf(fbuf, sizeof fbuf, ", the ring's base made here by a rebase and KEPT (%.0f ms; GO! = one capture)", now_ms() - t0); first = fbuf; }
            else first = ", the rebase at the hold was not made now (GO! makes the base)";
        } }
    int ring = g_rg_ready && !g_rg_nomem && g_rbg_rebase, pre = 0;
    if (ring && !g_rbg_holdbase) pre = r1_ring_prebase(c);
    double t1 = now_ms();
    int both = rbn_gh_hold(ring), met = 0, passed = 0;
    /* (M124.3) no stop here by default: the base is made (the short hitch above) and the game goes on; the games' hold messages keep
     * going both ways (rbn_gh_announce at every safe point until GO!) and rbn_gh_skip decides at GO! from what came. The wait for a
     * slower game is then the game's own (its loading screen keeps moving), not one frozen frame of up to ~2.5 s (M124.2, PC).
     * SSBU_GO_HOLD_WAIT=1: the stop and wait here as in M124.2. */
    static int hw = -1; if (hw < 0) { const char *e = getenv("SSBU_GO_HOLD_WAIT"); hw = e && e[0] == '1'; }
    int bg = both && !hw; if (bg) { met = rbn_gh_poll(); both = 0; }
    if (both) {
        static int wcap = -1; if (wcap < 0) { const char *e = getenv("SSBU_GO_HOLD_WAIT_MS"); wcap = e && atoi(e) > 0 ? atoi(e) : 15000; }      /* (M124) the other game announced but has not held yet */
        for (;;) {
            if (rbn_gh_poll()) { met = 1; break; }
            if (rbn_gh_peer_passed()) { passed = 1; LOG("r1: RB NET: the other game passed its hold or goes to the start barrier (flag 8): not waiting\n"); break; }
            long long sil = rbn_gh_peer_silent_ms();
            if (rbn_match_cancelled() || now_ms() - t1 > (rbn_gh_peer_at() ? 45000 : wcap) || sil > 5000) break;
            Sleep(1);
        }
    }
    double t2 = now_ms();
    go_trace_mark(2);
    rbg_pregap_arm(t2);
    LOG("r1: RB NET: entrance hold (match id %08x): %.0f ms: %s %.0f ms%s; %s %.0f ms\n", mid, t2 - t0, pre ? "prebase" : g_rbg_holdbase ? "base kept" : "no prebase", t1 - t0, first,
        !both ? (!bg ? "the other game does not hold (no wait)" : met ? "not waiting here (SSBU_GO_HOLD_WAIT=0): the other game already at its hold" : "not waiting here (SSBU_GO_HOLD_WAIT=0): the games agree before GO! in the background") : met ? "both games at the hold after" : passed ? "the other game passed its hold or goes to the start barrier (going on) after" : "the other game did NOT come to its hold (going on) after", t2 - t1);
}
static int cmp_f(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
/* (OpenSmash phase, from Rsoto95 ec9e39e) os_threads.c: may a network thread go on after a sleep? Only once no load can go back before
 * the frame now on: in a rollback match, the next real pass's frame has both players' pads. 1 = yes. */
/* (OpenSmash phase) nnhid.c: ports 1 and 2 get the same pad on both games (an online rollback match is on: rbg_pad gives them) */
int rbg_pad_synced(int id) { return (id == 0 || id == 1) && g_rbg > 0 && g_rbg_in_match == 1; }
int rbg_net_thread_may_run(void) {
    if (g_rbg_in_match != 1 || !g_rg_ready || g_rbg_noring || g_rgs_next < 1) return 1;
    return rbn_confirmed() >= g_rgs_next;
}
static void rbg_dist(const char *what, const float *v, int n, const unsigned char *kk, int want) {
    if (g_rep_win > 0 && n > g_rep_win) { v += n - g_rep_win; if (kk) kk += n - g_rep_win; n = g_rep_win; }      /* (stability phase) periodic report: the newest samples */
    float *w = malloc((size_t)(n ? n : 1) * sizeof *w); int m = 0; double s = 0, over = 0;
    for (int j = 0; j < n; j++) if (!kk || want < 0 || (want == 0 ? kk[j] == 0 : kk[j] > 0)) { w[m++] = v[j]; s += v[j]; over += v[j] > 1000.0 / 60.0; }
    if (m) { qsort(w, (size_t)m, sizeof *w, cmp_f);
        LOG("r1: RB NET TIMING %s: %d, mean %.2f median %.2f p90 %.2f p99 %.2f max %.2f ms; over 16.67 ms: %.0f (%.2f%%)\n", what, m, s / m, w[m / 2], w[m * 9 / 10], w[m * 99 / 100], w[m - 1], over, 100.0 * over / m); }
    free(w);
}
#include "rb_tel.h"
void rbn_tel_write(RbTelRb *r);                        /* rb_net.c */
void rbn_less_note(long long frames, long long again);
void rbn_cost_note(double p99_ms, long long n_ticks);  /* rb_net.c (12/12, Auto v5) */
/* (10/12, rb-delay-telemetry) the match's rollbacks, their depth, the stalls and the stutters (time between real passes) for its
 * telemetry line (rb_net.c rbn_tel_write, rb_tel.h); before the counters are reset. Nothing measured anew: the report's numbers. */
static void rbg_telemetry(void) {
    if (g_rbg <= 0 || !g_rbg_real) return;
    RbTelRb r; memset(&r, 0, sizeof r);
    r.real_frames = g_rbg_real; r.rollbacks = g_rbg_rb; r.frames_again = g_rbg_rerun; r.impossible = g_rbg_miss; r.stalls = g_rbg_stalls; r.stall_ms = g_rbg_stall_ms;
    for (int k = 1; k <= 7; k++) r.depth[k] = g_rbg_k[k];
    for (int k = 8; k <= RG_MAXSLOT + 1; k++) r.depth[8] += g_rbg_k[k];      /* 8 frames and more */
    r.gap_p50 = r.gap_p99 = r.gap_max = r.work_rb_p50 = r.work_rb_p99 = -1;
    if (g_rbg_gap && g_rbg_ng > 0) {
        float *v = malloc((size_t)g_rbg_ng * sizeof *v);
        if (v) { long long n = g_rbg_ng;
            for (long long j = 0; j < n; j++) { v[j] = g_rbg_gap[j]; r.gaps_over_25 += v[j] > 25.0f; r.gaps_over_50 += v[j] > 50.0f; }
            qsort(v, (size_t)n, sizeof *v, rbt_cmpf); r.gaps_n = n; r.gap_p50 = rbt_fq(v, n, 0.5); r.gap_p99 = rbt_fq(v, n, 0.99); r.gap_max = v[n - 1]; free(v); }
    }
    if (g_rbg_work && g_rbg_wk && g_rbg_nw > 0) {
        float *v = malloc((size_t)g_rbg_nw * sizeof *v); long long n = 0, over = 0;
        if (v) { for (int j = 0; j < g_rbg_nw; j++) if (g_rbg_wk[j]) { v[n++] = g_rbg_work[j]; over += g_rbg_work[j] > 1000.0f / 60.0f; }
            if (n) { qsort(v, (size_t)n, sizeof *v, rbt_cmpf); r.work_rb_p50 = rbt_fq(v, n, 0.5); r.work_rb_p99 = rbt_fq(v, n, 0.99); r.work_rb_over_pct = 100.0 * over / n; }
            r.work_rb_n = n; free(v); }
    }
    /* (29/12) Auto learns what a rollback costs this PC: not what a load waited for a thread of the network (it says nothing about the
     * PC, and one such wait in a hundred ticks gave the next match 2 frames more). SSBU_RB_COST_NETWAIT=1: with it, as before. The
     * telemetry's numbers above keep it. */
    double cost = r.work_rb_p99, nw = 0;
    const char *cn = getenv("SSBU_RB_COST_NETWAIT");
    if (!(cn && cn[0] == '1') && g_rbg_work && g_rbg_wk && g_rbg_wnet && r.work_rb_n > 0) {
        float *v = malloc((size_t)r.work_rb_n * sizeof *v); long long n = 0;
        if (v) { for (int j = 0; j < g_rbg_nw && n < r.work_rb_n; j++) if (g_rbg_wk[j]) { float w = g_rbg_work[j] - g_rbg_wnet[j]; v[n++] = w > 0 ? w : 0; nw += g_rbg_wnet[j]; }
            if (n) { qsort(v, (size_t)n, sizeof *v, rbt_cmpf); cost = rbt_fq(v, n, 0.99); }
            free(v); }
        if (nw >= 1) LOG("r1: RB NET report: loads waited %.1f ms for a network thread inside %lld ticks with a rollback: not in the cost Auto learns, p99 %.1f -> %.1f ms (SSBU_RB_COST_NETWAIT)\n", nw, n, r.work_rb_p99, cost);
    }
    rbn_cost_note(cost, r.work_rb_n);                   /* (12/12) Auto v5: this PC's rollback cost for the next matches */
    rbn_less_note(r.real_frames, r.frames_again);       /* (28/12) Auto: was this match's delay a frame more than needed */
    rbn_tel_write(&r);
}
static void rbg_report(void) {
    if (g_rbg_padmiss) LOG("r1: RB NET: port 1 was not read in %lld frames of this match (%lld sent as nothing pressed)\n", g_rbg_padmiss, g_rbg_padmiss_sent);
    if (g_rbg <= 0 || (!g_rg_ready && !g_rbg_noring) || !g_rbg_real) return;
    rbg_pace_verdict();
    { long long log_flush_count(void); LOG("r1: RB NET report: game log written to the disk while online fights ran (SSBU_LOG_FLUSH) %lld times so far\n", log_flush_count()); }
    if (g_rbg_noring) LOG("r1: RB NET report: this match ran WITHOUT rollback (not enough memory for the ring: %s); matches without the ring so far %lld\n", g_rg_nomem == 2 ? "broken for the session" : "base not made", g_rbg_noring_matches);
    LOG("r1: RB NET report: %lld real frames, %lld rollbacks, %lld frames run again (k: 1 %lld, 2 %lld, 3 %lld, 4 %lld, 5 %lld, 6 %lld, 7 %lld, more %lld); rollbacks impossible (state not in the ring) %lld\n",
        g_rbg_real, g_rbg_rb, g_rbg_rerun, g_rbg_k[1], g_rbg_k[2], g_rbg_k[3], g_rbg_k[4], g_rbg_k[5], g_rbg_k[6], g_rbg_k[7], g_rbg_k[RG_MAXSLOT + 1] + g_rbg_k[8], g_rbg_miss);
    LOG("r1: RB NET report: stalls for the other player %lld (%.1f ms in all; %lld of them because the ring was short of memory); captures failed %lld, re-run captures not needed %lld; load mean %.3f ms; peer silent %lld\n",
        g_rbg_stalls, g_rbg_stall_ms, g_rbg_short_waits, g_rbg_capfail, g_rbg_capskip, g_rbg_rb ? g_rbg_load_ms / g_rbg_rb : 0.0, g_rbg_gone);
    LOG("r1: RB NET report: real-pass captures not needed (next frame's pads already here, SSBU_RB_CAPSKIP %d) %lld of %lld real frames\n", g_rbg_capskip_on, g_rbg_capskip_real, g_rbg_real);
    if (g_rbg_twm > 0) LOG("r1: RB NET report: SSBU_RB_TWMOVE: the task workers moved for %lld rollbacks\n", g_rbg_twm_n);
    if (g_rbg_ldrop_n) LOG("r1: RB NET report: last re-run frames whose state was not kept (SSBU_RB_NET_LASTDROP) %lld\n", g_rbg_ldrop_n);
    LOG("r1: RB NET report: deferred recaptures (SSBU_RB_NET_RECAP=7) %lld, mean %.3f ms (made in the wait: not in the rollback tick), started late %lld, dropped by a rollback in the wait %lld\n", g_rbg_dc_n, g_rbg_dc_n ? g_rbg_dc_ms / g_rbg_dc_n : 0.0, g_rbg_dc_late, g_rbg_dc_drop);
    LOG("r1: RB NET report: deferred recaptures that did not fit (SSBU_RB_NET_DCFIT %d, under %.1f ms left): made at once %lld, not made %lld (%.2f ms left mean)\n",
        g_rbg_dcfit, g_rbg_dcfit_ms, g_rbg_dcfit_now, g_rbg_dcfit_drop, g_rbg_dcfit_now + g_rbg_dcfit_drop ? g_rbg_dcfit_left / (double)(g_rbg_dcfit_now + g_rbg_dcfit_drop) : 0.0);
    LOG("r1: RB NET report: ring memory (hs14, fix %s): captures given up %lld, old states freed early %lld, captures skipped to keep the oldest needed state %lld\n",
        g_rg_poolfix ? "on" : "OFF", g_rg_short_n, g_rg_freed_slots, g_rg_skip_full);
    LOG("r1: RB NET report: task-worker watchdog releases %lld (since the process start), rollbacks with the workers not held %lld (watchdog paused at H2: %s)\n", g_ra_wd_fired, g_rbg_rb_unheld, g_rbg_wdfix ? "yes" : "NO");
    LOG("r1: RB NET report: loads that took the sound thread at another wait after 5 ms %lld; threads not at their wait after 500 ms %d (last load); loads refused, a thread still running (pub1) or a fiber not restorable %lld (fibers, SSBU_RB_FIBREFUSE: %lld; loaded anyway after 3 refusals: %lld); of them SSBU_RB_FIBRUN: running now but not then %lld + never run then %lld, ran since and back at the same wait %lld\n", g_th_audio_other, g_th_mismatch, g_rg_refused, g_rg_fibrefused, g_rg_fibforced, g_fibrun_new, g_fibrun_never, g_fibrun_regs);
    LOG("r1: RB NET report: refusals in a row (0.2.85): longest %d, runs that ended 1: %lld, 2: %lld, 3-4: %lld, 5+: %lld, open now %d; loads refused at the socket thread's short limit (SSBU_RB_SOCK_WAIT %d ms, RUN_WAIT %d ms) %lld; capture hold limit (SSBU_RB_PARK_MS) %.1f ms; loads forced after %d refusals in a row (SSBU_RB_REFUSE_MAX) %lld, of them with a thread still running %lld\n",
        g_rg_refuse_run_max, g_rg_refuse_hist[0], g_rg_refuse_hist[1], g_rg_refuse_hist[2], g_rg_refuse_hist[3], g_rg_refuse_run, g_rb_sock_wait, g_rb_run_wait, g_sockwait_short, g_rg_park_ms, rg_refuse_max(), g_rg_forced_n, g_rg_forced_running);
    LOG("r1: RB NET report: fibers not restorable (0.2.78, SSBU_RB_FIBRUN_FORCE %s): older state found to go back to %lld, loaded anyway after %d refusals in a row %lld; test refusals (SSBU_RB_TEST_FIBREFUSE) %lld\n",
        fibrun_new() ? "0: older state / more refusals" : "1 or FIBRUN off: as 0.2.77", g_fibrun_alt, fibrun_tries(), g_fibrun_final, g_frt_eps);
    LOG("r1: RB NET report: fiber host stacks in use at a load (not copied back) %lld, seen %lld; fibers found running by their thread (TEB) at a capture %lld; catch table at loads: entries dropped %lld, live entries put back %lld, loads changed %lld (hs13)\n", g_fib_live_skip, g_fib_live_seen, g_fib_teb_running, g_rgc_dropped, g_rgc_kept, g_rgc_loads_changed);
    LOG("r1: RB NET report: SSBU_RB_FIBRUN_WORKERS %s (0.2.79): fibers checked as running at a load because their thread's TEB names them (run tid none) %lld; fibers of them that could not be put back (load refused or older state) %lld\n", fibrun_workers_on() ? "on" : "off (as 0.2.78)", g_fibrun_wk_teb, g_fibrun_wk_bad);
    { void nnunwind_catch_stats(long long *, long long *, long long *, long long *, long long *); long nnunwind_recovered(void); long long l, d, cr, fu, mp; nnunwind_catch_stats(&l, &d, &cr, &fu, &mp);
      LOG("r1: RB NET report: catch table (hs15): %lld live records, %lld removed slots, %lld puts found no free slot in their window, %lld table full, longest probe %lld; dead records dropped at loads %lld (host fiber stacks known %zu); records missing at a handler, recovered from the host stack (A3u) %ld\n", l, d, cr, fu, mp, g_rgc_dead, g_nbf, nnunwind_recovered()); }
    LOG("r1: RB NET report: host stack pages inside the guest windows left out of the state %lld (%lld ranges, %lld from fibers made later)\n", g_hs_pages, g_hs_ranges, g_hs_fibers_later);
    LOG("r1: RB NET report: Lua collector: re-run passes without it %lld; real passes without it %lld, idle runs %lld (%lld steps, %.3f ms each run), no time left %lld, workers busy %lld; heap %.1f MB\n", g_rbg_gc_rerun, g_rbg_gc_real, g_rbg_gc_idle, g_rbg_gc_steps, g_rbg_gc_idle ? g_rbg_gc_ms / (double)g_rbg_gc_idle : 0.0, g_rbg_gc_noidle, g_rbg_gc_busy, g_rbg_gc_L ? (double)(rd64(rd64(g_rbg_gc_L + 24) + 16) + rd64(rd64(g_rbg_gc_L + 24) + 24)) / 1048576.0 : 0.0);
    if (g_rbg_rb) LOG("r1: RB NET report: rollback parts (ms per rollback): before the load %.3f (keep mode %d), load %.3f, re-run passes %.3f (%.2f per rollback, %.3f each), re-run captures %.3f (%.2f per rollback, recap mode %d)\n",
        g_rbg_t_pre / g_rbg_rb, g_rbg_keep, g_rbg_t_load / g_rbg_rb, g_rbg_t_rerun / g_rbg_rb, (double)g_rbg_n_rerun / g_rbg_rb, g_rbg_n_rerun ? g_rbg_t_rerun / g_rbg_n_rerun : 0.0, g_rbg_t_recap / g_rbg_rb, (double)g_rbg_n_recap / g_rbg_rb, g_rbg_recap);
    LOG("r1: RB NET report: rollbacks made right after the pacing wait (go check) %lld of %lld, not made (a thread still running) %lld (go check %s, loop test early pads %d%%)\n", g_rbg_n_gorb, g_rbg_rb, g_rbg_n_gobusy, g_rbg_gocheck ? "on" : "OFF", g_rbg_golate > 0 ? g_rbg_golate : 0);
    LOG("r1: RB NET report: rollbacks made INSIDE the pacing wait %lld of %lld (time left in the wait at their start %.2f ms mean), not made there (a thread running) %lld, ticks that started late after one %lld (%.2f ms mean) (waitrb %s)\n",
        g_rbg_n_wrb, g_rbg_rb, g_rbg_n_wrb ? g_rbg_wrb_ms / g_rbg_n_wrb : 0.0, g_rbg_n_wbusy, g_rbg_wrb_late, g_rbg_wrb_late ? g_rbg_wrb_late_ms / g_rbg_wrb_late : 0.0, g_rbg_waitrb > 0 ? "on" : "OFF");
    LOG("r1: RB NET report: (waitrb v2) waits with a wrong guess known inside %lld, rolled back there %lld (after %.2f ms mean of waiting for the threads), holds tried %lld\n",
        g_rbg_n_wmis, g_rbg_n_wrb, g_rbg_n_wrb ? g_rbg_wm_hold_ms / g_rbg_n_wrb : 0.0, g_rbg_n_wpeek);
    if (g_rbg_nlate) { static double v[RBG_NT]; int n = g_rbg_nlate, o1 = 0, o2 = 0; for (int k = 0; k < n; k++) { v[k] = g_rbg_late[k]; o1 += v[k] > 1000.0 / 60.0; o2 += v[k] > 20.0; }
        LOG("r1: RB NET TIMING real pass end after its scheduled tick (%d): median %.2f p90 %.2f p99 %.2f ms; past the 16.67 ms deadline %d (%.1f%%), past 20 ms %d (%.1f%%)\n", n, rg_pct(v, n, 50), rg_pct(v, n, 90), rg_pct(v, n, 99), o1, 100.0 * o1 / n, o2, 100.0 * o2 / n); }
    r1_hold_prof_report(); rg_meta_prof_report();
    LOG("r1: RB NET report: live host stack check (hs16): thread contexts taken from the hold %lld, asked again %lld (SSBU_R1_LIVECACHE %s)\n", g_live_cached, g_live_asked, g_live_cache ? "on" : "OFF");
    { extern long long g_net_gate_n, g_net_gate_us, g_net_gate_to; if (g_net_gate_n) LOG("r1: RB NET report: network threads held after a sleep until the frame was final: %lld times, %.2f ms each on average, %lld at the 100 ms limit\n", g_net_gate_n, g_net_gate_us / 1000.0 / (double)g_net_gate_n, g_net_gate_to); }
    hold_wait_report();
    { const char *e = getenv("SSBU_RB_SOCKWAIT"); LOG("r1: RB NET report: socket waits (SSBU_RB_SOCKWAIT %s): threads held blocked in a socket call %lld, loads refused for one not back at its place %lld\n", e && e[0] == '0' ? "OFF" : "on", g_sockwait_holds, g_sockwait_refused); }
    rbg_dist("work per tick (real pass + its rollback, without waits)", g_rbg_work, g_rbg_nw, g_rbg_wk, -1);
    rbg_dist("work per tick without rollback", g_rbg_work, g_rbg_nw, g_rbg_wk, 0);
    rbg_dist("work per tick with rollback", g_rbg_work, g_rbg_nw, g_rbg_wk, 1);
    if (g_rbg_tpart_n) LOG("r1: RB NET report: TEST_PART injections between the first and the second re-run pass: %lld\n", g_rbg_tpart_n);
    if (g_rbg_olon > 0 && g_rbg_nol) {                  /* (round 13, measure) the online-like cost by where the rollback started */
        static const char *kn[5] = {"", "at the real safe point", "at the go check", "inside the wait (+ the next real tick)", "inside the wait + one more at the safe point"};
        static unsigned char kv[RBG_NT];
        rbg_dist("ONLINE-LIKE work per frame period with a rollback (any start)", g_rbg_olv, g_rbg_nol, NULL, -1);
        for (int q = 1; q <= 4; q++) { int n = 0; double ks = 0; for (int j = 0; j < g_rbg_nol; j++) { kv[j] = g_rbg_olkind[j] == q; if (kv[j]) { n++; ks += g_rbg_olk[j]; } }
            if (n) { char w[160]; snprintf(w, sizeof w, "ONLINE-LIKE, rollback started %s (frames again %.2f mean)", kn[q], ks / n); rbg_dist(w, g_rbg_olv, g_rbg_nol, kv, 1); } }
    }
    if (g_rbab > 0 && g_rbg_wab) for (int sd = 0; sd < 2; sd++) {      /* (TEST, SSBU_RB_AB) the two groups */
        unsigned char *kk = malloc((size_t)g_rbg_nw + 1); if (!kk) break;
        for (int j = 0; j < g_rbg_nw; j++) kk[j] = g_rbg_wk[j] && g_rbg_wab[j] == sd;
        char what[96]; snprintf(what, sizeof what, "AB %d side %s: work per tick with rollback", g_rbab, sd ? "ON" : "off");
        rbg_dist(what, g_rbg_work, g_rbg_nw, kk, 1); free(kk); }
    rbg_dist("time between real passes (tick to tick)", g_rbg_gap, g_rbg_ng, NULL, -1);
    {   const char *e = getenv("SSBU_RB_NET_TICKS"); FILE *tf;      /* (Arena, test) one line per tick: work ms, frames rolled back, gap to the previous tick */
        if (e && *e && (tf = fopen(e, "w"))) { for (int j = 0; j < g_rbg_nw; j++) fprintf(tf, "%d %.2f %d %.2f\n", j, g_rbg_work[j], g_rbg_wk[j], j > 0 && j - 1 < g_rbg_ng ? g_rbg_gap[j - 1] : 0.0f); fclose(tf); } }
    rbg_dist("main-thread CPU per tick with rollback (million cycles, shown as ms)", g_rbg_wcyc, g_rbg_nw, g_rbg_wk, 1);
    rbg_dist("main-thread CPU per tick without rollback (million cycles, shown as ms)", g_rbg_wcyc, g_rbg_nw, g_rbg_wk, 0);
    rbn_report(g_log, g_rbg_real);
}
/* (Arena perf) nvn_gl.c: in a rollback match this file paces the ticks (60 Hz), so the submission does not also wait for
 * the display's refresh: with two 60 Hz clocks every tick over budget waited for the next refresh too (~6.5 ms of a
 * real pass, lwr_c1_vps_auto). The picture is still presented. SSBU_RB_NET_VSYNC=1: the refresh wait as before. */
/* (Arena perf) nvn_gl.c sync_wait: the main thread in a re-run pass of a paced rollback match */
int r1_rb_paced(void);
int r1_rb_rerun_main(void) { return g_ra_phase == 2 && g_rgp_main && GetCurrentThreadId() == g_rgp_main && r1_rb_paced(); }
/* (0.2.38) THE 1-FRAME PRESENT QUEUE of a rollback match: a tick's picture goes to the screen (1 + n) frames of refreshes after the refresh the tick began at
 * (display.c display_present_plan holds it for that refresh), not as soon as it is ready: a tick of up to ~2 refreshes (a long rollback)
 * no longer shows as a hitch, at the cost of one frame of picture latency. A picture ready after that refresh goes out at once.
 * SSBU_RB_PRESENTQ=<n> refreshes of queue (0 = as soon as ready, the old way). Default (2026-11-24, measured with SSBU_LAT_TRACE): 1 on a
 * display under 89 Hz, 0 at 89 Hz and above (or 1 when the refresh is not measured). On a 165 Hz display the queue cost 25.7 ms of
 * picture age (pad read -> vkQueuePresentKHR, bench rollback segment median 31.35 -> 5.75 ms) and smoothed nothing there (bench frame
 * times as good or better without it); replayed on a 60 Hz vblank grid the same presents lose 5.9 % of the pictures without the queue
 * (0.75 % with it), on 90+ Hz grids fewer than with it (0.28 % at 90, 0.03 % at 144, against 0.6 %). */
int r1_rb_present_queue(double *sched_ms) {        /* the queue in frames (0: off), and when this tick was due (QPC ms) */
    static int q = -1;
    if (!q || g_rbg_go_sched < 0 || !r1_rb_paced()) return 0;
    if (q < 0) {      /* decided at the first paced tick (the refresh is measured by then; display_present_depth asks at every present) */
        const char *e = getenv("SSBU_RB_PRESENTQ"); double hz = 0; int lk = 0;
        void display_refresh_info(double *hz, int *lock_k); display_refresh_info(&hz, &lk);
        q = e && *e ? atoi(e) : hz >= 89.0 ? 0 : 1; if (q < 0) q = 0; if (q > 3) q = 3;
        printf("[rbnet] present queue %d frame(s) (%s; display %.1f Hz)\n", q, e && *e ? "SSBU_RB_PRESENTQ" : "default: 0 at 89 Hz and above, else 1", hz);
        if (!q) return 0;
    }
    if (sched_ms) *sched_ms = g_rbg_go_sched; return q;
}
int r1_rb_paced(void) {
    static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_NET_VSYNC"); v = e && atoi(e) != 0; }
    return !v && g_rbg_in_match == 1 && g_rbg_pace > 0 && !g_rbg_noring;
}
