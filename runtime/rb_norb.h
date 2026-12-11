/* rb_norb.h - (0.2.89) the decisions of a ranked Online match whose rollback does not start (rb_net.c rbn_handshake), alone so that
 * tests/rb_test.c checks them without the game.
 *
 * Up to 0.2.88 the set-up of the game's Online match (melee mode 14) looked ONCE at the other game's rollback session (heard within
 * 3 s) and, when it was not heard or the handshake did not end in 10 s, let the game's own online netcode play the match: no ping,
 * hazards on, no RESULT, no rating (94 such gatherings of ~10.000 from 03/12 to 11/12, RANKED_NO_ROLLBACK_1112.md). Now, in a ranked
 * match (ranked_rule_active), the set-up waits up to SSBU_ONLINE_RB_WAIT_MS (default 8000) for the other game's rollback session, and
 * when it is still not heard, or the handshake fails, the match is cancelled (rb_net.c norb_cancel): nothing is played with the game's
 * own netcode. SSBU_ONLINE_RB_FALLBACK=1: the 0.2.88 way exactly (no wait, no cancel). */
#ifndef RB_NORB_H
#define RB_NORB_H
#include <stdint.h>

#define RBN_NORB_HEARD_MS 3000                          /* the other game's rollback session counts as heard within this (as 0.2.88) */
#define RBN_NORB_WAIT_MS  8000                          /* the default wait for it at the set-up */

/* the other game's rollback session can be agreed with: a station of the gathering is known and its rollback messages came lately */
static inline int rbn_norb_heard(uint32_t peer, int heard_ms) { return peer != 0 && heard_ms >= 0 && heard_ms < RBN_NORB_HEARD_MS; }

/* one step of the wait at the set-up: 1 = heard (agree now), 0 = wait on, -1 = given up (waited_ms reached wait_ms) */
static inline int rbn_norb_wait_step(uint32_t peer, int heard_ms, unsigned long long waited_ms, int wait_ms) {
    if (rbn_norb_heard(peer, heard_ms)) return 1;
    return waited_ms >= (unsigned long long)(wait_ms > 0 ? wait_ms : 0) ? -1 : 0;
}

/* the match the rollback could not start: 1 = cancelled (a ranked match, the switch not set), 0 = the game's own netcode plays it (0.2.88) */
static inline int rbn_norb_cancel(int ranked, int fallback) { return ranked && !fallback; }

/* how long the set-up waits: 0 = no wait (fallback or not ranked: the 0.2.88 instant check), else wait_ms */
static inline int rbn_norb_wait_ms(int ranked, int fallback, int wait_ms) { return rbn_norb_cancel(ranked, fallback) && wait_ms > 0 ? wait_ms : 0; }
#endif
