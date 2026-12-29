/* Unit test of the rollback netcode's game-free parts (rb.h): a scripted peer sends its pads over a lossy, late,
 * reordering link with a fixed seed (each message repeats every pad not yet confirmed); this side predicts them, finds
 * its mispredictions and "rolls back" (recomputes a toy simulation from the mismatch frame). The toy state must end
 * equal to a run with every pad known at once. Also: the wire round trip, malformed messages, the stick clamp, time sync numbers.
 *   clang -O1 -I<runtime> tests/rb_test.c <runtime>/rb_input.c <runtime>/rb_wire.c <runtime>/rb_timesync.c <runtime>/rb_pace.c -o rb_test.exe
 *   (<runtime> = the folder with rb.h: runtime in the public tree; exit 0 = all passed)
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rb.h"
#include "rb_stick.h"
#include "rb_norb.h"                                   /* (0.2.89) a ranked Online match whose rollback does not start */

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

/* the "game": a state that depends on every pad of every frame, in order */
static uint64_t step(uint64_t s, const RbPad *a, const RbPad *b) {
    s = s * 6364136223846793005ull + a->buttons * 31 + (uint64_t)(a->lx + 40000) * 7 + b->buttons * 131 + (uint64_t)(b->ly + 40000) * 3;
    return s ^ (s >> 29);
}
static RbPad human(int player, int frame) {      /* a pad that changes now and then, like a real player */
    RbPad p = {0, 0, 0, 0, 0};
    int phase = (frame / (7 + player * 5)) % 4;
    p.buttons = phase == 1 ? 1 : phase == 3 ? 2 | 8 : 0;
    p.lx = (int16_t)(phase == 2 ? 30000 : phase == 3 ? -20000 : 900);      /* 900: noise at rest, clamped to 0 */
    return p;
}

/* a link: packets with a delivery time, some dropped */
typedef struct { uint8_t b[2048]; size_t n; int at; } Pkt;
#define LQ 4096
typedef struct { Pkt q[LQ]; int n; } Link;
static void link_send(Link *l, const uint8_t *b, size_t n, int now) {
    if (rnd() % 100 < 15) return;                 /* 15 % lost */
    if (l->n >= LQ) return;
    Pkt *p = &l->q[l->n++];
    memcpy(p->b, b, n); p->n = n; p->at = now + 2 + (int)(rnd() % 6);      /* 2..7 frames late, so also reordered */
}
static int link_recv(Link *l, int now, uint8_t *b, size_t *n) {
    for (int i = 0; i < l->n; i++) if (l->q[i].at <= now) { memcpy(b, l->q[i].b, l->q[i].n); *n = l->q[i].n; l->q[i] = l->q[--l->n]; return 1; }
    return 0;
}

static void wire_tests(void) {
    RbMsg m, r;
    uint8_t buf[2048];
    memset(&m, 0, sizeof m);
    m.type = RB_MSG_PADS; m.player = 1; m.count = 3; m.newest = 100; m.ack = 97; m.check_frame = 90; m.check = 0xdeadbeef;
    for (int i = 0; i < 3; i++) { m.pads[i].buttons = 0x123456789abcull + (uint64_t)i; m.pads[i].lx = (int16_t)(-32767 + i); m.pads[i].ry = (int16_t)(32767 - i); }
    size_t n = rb_msg_build(buf, sizeof buf, &m);
    CHECK(n == RB_PADS_HEAD + 3 * RB_PAD_WIRE, "pads size %zu", n);
    CHECK(rb_msg_parse(buf, n, &r) == 1, "pads parse");
    CHECK(r.player == 1 && r.count == 3 && r.newest == 100 && r.ack == 97 && r.check_frame == 90 && r.check == 0xdeadbeef, "pads header");
    for (int i = 0; i < 3; i++) CHECK(rb_pad_equal(&m.pads[i], &r.pads[i]), "pad %d round trip", i);
    CHECK(rb_msg_parse(buf, n - 1, &r) == 0, "short pads refused");
    CHECK(rb_msg_parse(buf, n + 1, &r) == 0, "long pads refused");
    buf[1] = 200; CHECK(rb_msg_parse(buf, n, &r) == 0, "bad player refused");
    memset(&m, 0, sizeof m); m.type = RB_MSG_PONG; m.frame = 7; m.time_us = 111; m.echo_us = 222;
    n = rb_msg_build(buf, sizeof buf, &m);
    CHECK(rb_msg_parse(buf, n, &r) == 1 && r.frame == 7 && r.time_us == 111 && r.echo_us == 222, "pong round trip");
    CHECK(rb_msg_parse((const uint8_t *)"\x09", 1, &r) == 0, "unknown type refused");
    memset(&m, 0, sizeof m); m.type = RB_MSG_HINT; m.player = 1; m.count = 65535; m.newest = 1234; m.pads[0].buttons = 0x8001; m.pads[0].lx = -32767; m.pads[0].ry = 77;
    n = rb_msg_build(buf, sizeof buf, &m);
    CHECK(n == RB_HINT_LEN && rb_msg_parse(buf, n, &r) == 1 && r.player == 1 && r.count == 65535 && r.newest == 1234 && rb_pad_equal(&r.pads[0], &m.pads[0]), "hint round trip");
    CHECK(!rb_msg_parse(buf, n - 1, &r) && !rb_msg_parse(buf, n + 1, &r), "hint of another length refused");
    memset(buf + 4, 0, 4); CHECK(!rb_msg_parse(buf, n, &r), "hint about frame 0 refused");
    RbPad p = {5, 1600, -1600, 1601, -1601};
    p = rb_pad_rest(p);
    CHECK(p.lx == 0 && p.ly == 0 && p.rx == 1601 && p.ry == -1601, "stick clamp");
}

static void ts_tests(void) {
    rb_ts_reset(16683);
    for (int i = 0; i < 30; i++) rb_ts_sample(i < 5 ? 900000 : 12000);      /* 5 outliers must not count */
    RbSyncAction a = rb_ts_decide(60);
    CHECK(rb_ts_offset() == 12000 && a.speed < 1.0 && !a.skip, "ahead: offset %d speed %.3f", rb_ts_offset(), a.speed);
    rb_ts_reset(16683);
    for (int i = 0; i < 30; i++) rb_ts_sample(-40000);
    a = rb_ts_decide(300);
    CHECK(a.speed > 1.0 && a.advance == 2, "behind: speed %.3f advance %d", a.speed, a.advance);
    a = rb_ts_decide(301);
    CHECK(a.speed == 1.0 && !a.advance, "decides only every 30 frames");
}

#define SIDE_FRAMES 3000
typedef struct {
    int me;
    uint64_t state[SIDE_FRAMES + 2];               /* toy state after each frame (index = frame) */
    int frame;                                     /* last frame simulated */
    int rollbacks, rolled_frames, max_back;
} Side;

static void sim_from(Side *s, int from, int to) {  /* recompute frames from..to with the pads known or guessed now */
    for (int f = from; f <= to; f++) {
        int pr;
        RbPad a = rb_input_get(0, f, &pr), b = rb_input_get(1, f, &pr);
        s->state[f] = step(s->state[f - 1], &a, &b);
    }
}

static Side s;
/* a single process can hold one rb_input instance: run side 0 against a scripted remote that delivers player 1's
 * true pads late and lossy (with redundancy), then check the state equals the perfect-input state.
 * hints: 0 none; 1 each new pad of the remote also as a hint a frame before its message (over the same link: lost, late, overtaken);
 * 2 the same with wrong ones (a random pad), doubled ones and ones about frames of nonsense. */
static void play(int hints) {
    rng = 12345;
    rb_input_reset(2, 0, 2);
    memset(&s, 0, sizeof s);
    static Link to_me;
    memset(&to_me, 0, sizeof to_me);
    int peer_ack_of_theirs = 0;                    /* newest of THEIR pads we have confirmed (they resend everything after it) */
    for (int f = 1; f <= SIDE_FRAMES; f++) {
        /* the remote: sends its pads from (our ack + 1) to (f + delay), newest first, at most 64 */
        {
            RbMsg m; memset(&m, 0, sizeof m);
            m.type = RB_MSG_PADS; m.player = 1;
            int newest = f + 2, oldest = peer_ack_of_theirs + 1;
            if (newest - oldest + 1 > RB_MAX_PADS_PER_MSG) oldest = newest - RB_MAX_PADS_PER_MSG + 1;
            m.newest = newest; m.count = newest - oldest + 1;
            for (int i = 0; i < m.count; i++) m.pads[i] = rb_pad_rest(human(1, newest - i <= 2 ? 0 : newest - i - 2));
            uint8_t b[2048]; size_t n = rb_msg_build(b, sizeof b, &m);
            link_send(&to_me, b, n, f);
            RbPad next = rb_pad_rest(human(1, f + 1)), was = rb_pad_rest(human(1, f));
            if (hints && (hints == 2 || !rb_pad_equal(&next, &was))) {
                memset(&m, 0, sizeof m); m.type = RB_MSG_HINT; m.player = 1; m.count = (f * 2) & 0xffff; m.newest = f + 3; m.pads[0] = next;
                if (hints == 2) {
                    static int k; k++;
                    if (k % 3 == 0) { m.pads[0].buttons = 1ull << (k % 16); m.pads[0].lx = (int16_t)(k * 977); }
                    if (k % 50 == 0) m.newest = k % 100 ? 1 : f + 100000;
                    n = rb_msg_build(b, sizeof b, &m); link_send(&to_me, b, n, f); link_send(&to_me, b, n, f + 3);
                    m.count++; if (k % 7 == 0) m.pads[0].ry = 32767;
                }
                n = rb_msg_build(b, sizeof b, &m); link_send(&to_me, b, n, f);
            }
        }
        /* we receive what has arrived */
        uint8_t b[2048]; size_t n;
        while (link_recv(&to_me, f, b, &n)) {
            RbMsg m;
            if (!rb_msg_parse(b, n, &m)) continue;
            if (m.type == RB_MSG_HINT) { rb_input_remote_hint(m.player, m.newest, m.count, m.pads[0]); continue; }
            if (m.type != RB_MSG_PADS) continue;
            for (int i = 0; i < m.count; i++) rb_input_remote_put(m.player, m.newest - i, m.pads[i]);
        }
        peer_ack_of_theirs = rb_input_remote_latest(1);
        /* our own pad for this frame */
        rb_input_local(f, human(0, f));
        /* a misprediction since the last frame: roll back to it and simulate again up to the frame before */
        int mis = rb_input_take_mismatch();
        if (mis && mis < f) {
            CHECK(f - mis <= 64, "rollback too deep: %d", f - mis);
            if (f - mis > s.max_back) s.max_back = f - mis;
            s.rollbacks++; s.rolled_frames += f - mis;
            sim_from(&s, mis, f - 1);
        }
        sim_from(&s, f, f);
    }
    /* let the late packets arrive, then roll back over the end */
    for (int f = SIDE_FRAMES + 1; f <= SIDE_FRAMES + 20; f++) {
        uint8_t b[2048]; size_t n;
        while (link_recv(&to_me, f, b, &n)) {
            RbMsg m;
            if (!rb_msg_parse(b, n, &m) || m.type != RB_MSG_PADS) continue;
            for (int i = 0; i < m.count; i++) rb_input_remote_put(m.player, m.newest - i, m.pads[i]);
        }
    }
    int mis = rb_input_take_mismatch();
    if (mis) sim_from(&s, mis, SIDE_FRAMES);
    /* the reference: every pad known at once (the remote's pad of frame f is human(1, f - 2), ours human(0, f - 2)) */
    uint64_t ref = 0;
    for (int f = 1; f <= SIDE_FRAMES; f++) {
        RbPad a = f <= 2 ? (RbPad){0} : rb_pad_rest(human(0, f - 2)), bb = f <= 2 ? (RbPad){0} : rb_pad_rest(human(1, f - 2));
        ref = step(ref, &a, &bb);
    }
    CHECK(rb_input_remote_latest(1) >= SIDE_FRAMES, "remote pads all received: %d", rb_input_remote_latest(1));
    CHECK(s.state[SIDE_FRAMES] == ref, "final state %016llx != perfect-input state %016llx", (unsigned long long)s.state[SIDE_FRAMES], (unsigned long long)ref);
    RbHintStat hs; rb_input_hint_stat(&hs);
    CHECK(hints ? hs.got > 0 && hs.saved > 0 : !hs.got && !hs.other, "hints %d: counters", hints);
    printf("rb_test: hints %s: %d rollbacks, %d frames simulated again, deepest %d; hints received %lld (%lld late), guesses changed %lld: right %lld, wrong %lld\n",
           hints == 0 ? "off" : hints == 1 ? "true" : "true and wrong", s.rollbacks, s.rolled_frames, s.max_back, hs.got, hs.late, hs.other, hs.saved, hs.harmed);
}
/* the choice of the looks worth a message (rb_stick.h rbst_hint) */
static void hint_tests(void) {
    RbHinter h; memset(&h, 0, sizeof h);
    RbPad a = {0}, b = {1, 0, 0, 0, 0}, c = {1, 20000, 0, 0, 0}, d = {0, 9000, 0, 0, 0}, e = {0, 32767, 0, 0, 0};
    CHECK(!rbst_hint(&h, 10, &a, &a, 0) && rbst_hint(&h, 10, &a, &b, 0) && !rbst_hint(&h, 10, &a, &b, 0), "hint: a press at once, and once");
    CHECK(!rbst_hint(&h, 10, &a, &c, 0) && rbst_hint(&h, 10, &a, &c, 0), "hint: a stick when it has arrived");
    CHECK(rbst_hint(&h, 10, &a, &a, 1) && !rbst_hint(&h, 10, &a, &b, 1), "hint: let go again; at most three");
    CHECK(!rbst_hint(&h, 11, &a, &d, 0) && !rbst_hint(&h, 11, &a, &e, 0) && rbst_hint(&h, 11, &a, &e, 1), "hint: a stick in flight waits; the last look goes");
    CHECK(!rbst_hint(&h, 12, &e, &e, 1), "hint: nothing new, nothing sent");
}

int main(void) {
    wire_tests();
    ts_tests();
    hint_tests();
    play(1); play(2); play(0);
    {   /* pace telemetry (rb_pace.c) */
        RbPace p; rb_pace_reset(&p);
        for (int k = 0; k < RB_PACE_SPAN / 2 - 1; k++) rb_pace_frame(&p, 40);
        CHECK(!rb_pace_behind(&p), "pace: behind before half a span");
        rb_pace_frame(&p, 40); CHECK(rb_pace_behind(&p), "pace: not behind with every tick late");
        for (int k = 0; k < RB_PACE_SPAN; k++) rb_pace_frame(&p, k % 2 ? 19 : 14.5);
        CHECK(!rb_pace_behind(&p), "pace: behind on the period (mean 16.75)");
        for (int k = 0; k < RB_PACE_SPAN; k++) rb_pace_frame(&p, k == 7 ? 900 : 15);
        CHECK(!rb_pace_behind(&p), "pace: behind after one stall (clamped)");
        for (int k = 0; k < RB_PACE_SPAN; k++) rb_pace_frame(&p, 19.0);
        CHECK(rb_pace_behind(&p), "pace: not behind at 19 ms");
        CHECK(rb_pace_verdict(0.9, 0.6, 0) == RB_PACE_OURS && rb_pace_verdict(0.05, 0.5, 0.1) == RB_PACE_LINK &&
              rb_pace_verdict(0.05, 0.5, 0.4) == RB_PACE_CATCH && rb_pace_verdict(0.17, 0.87, 0.02) == RB_PACE_OURS && rb_pace_verdict(0.9, 0.99, 0.4) == RB_PACE_FULL, "pace verdicts");
    }
    {   /* (0.2.89, rb_norb.h) the ranked Online match's wait for the other game's rollback session, and its cancel */
        CHECK(rbn_norb_heard(0x0a0d0003u, 120) && !rbn_norb_heard(0, 120) && !rbn_norb_heard(0x0a0d0003u, -1) && !rbn_norb_heard(0x0a0d0003u, 3000) && rbn_norb_heard(0x0a0d0003u, 2999), "norb: heard");
        CHECK(rbn_norb_wait_step(0x0a0d0003u, 50, 0, 8000) == 1, "norb: heard at once: agree");
        CHECK(rbn_norb_wait_step(0, -1, 7999, 8000) == 0 && rbn_norb_wait_step(0, -1, 8000, 8000) == -1, "norb: wait 8 s, then give up");
        CHECK(rbn_norb_wait_step(0x0a0d0003u, 4000, 100, 8000) == 0 && rbn_norb_wait_step(0x0a0d0003u, 200, 5000, 8000) == 1, "norb: heard late within the wait");
        CHECK(rbn_norb_wait_step(0, -1, 0, 0) == -1, "norb: no wait: give up at once (0.2.88)");
        CHECK(rbn_norb_cancel(1, 0) && !rbn_norb_cancel(1, 1) && !rbn_norb_cancel(0, 0), "norb: only a ranked match is cancelled; SSBU_ONLINE_RB_FALLBACK=1 never");
        CHECK(rbn_norb_wait_ms(1, 0, 8000) == 8000 && rbn_norb_wait_ms(1, 1, 8000) == 0 && rbn_norb_wait_ms(0, 0, 8000) == 0 && rbn_norb_wait_ms(1, 0, 0) == 0, "norb: wait only in ranked, not with the fallback");
    }
    printf("rb_test: %d rollbacks, %d frames simulated again, deepest %d frames; %s\n", s.rollbacks, s.rolled_frames, s.max_back, fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
