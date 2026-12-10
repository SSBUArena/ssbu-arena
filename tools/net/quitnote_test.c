/* Unit test of runtime/rb_quitnote.h (SSBU_QUIT_NOTICE): cc -I runtime tools/net/quitnote_test.c && ./a.out
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "rb_quitnote.h"
static int fails;
static void t(const char *what, int got, int want) { if (got != want) { fails++; printf("FAIL %s: %d, wanted %d\n", what, got, want); } }
int main(void) {
    const long long E = 1000000;                        /* the match's end */
    t("not armed", rbn_qn_decide(E, 0, E, 100, 3), -1);
    t("pings still coming", rbn_qn_decide(E + 5000, E, E + 4950, 300, 3), 0);
    t("closed at the last KO", rbn_qn_decide(E + 3000, E, E - 50, 300, 3), 1);
    t("closed 2 s into the results", rbn_qn_decide(E + 5100, E, E + 2000, 300, 3), 1);
    t("silent 2.9 s: not yet", rbn_qn_decide(E + 2900, E, E, 300, 3), 0);
    t("already silent before the end (15 s rule)", rbn_qn_decide(E + 3000, E, E - 15000, 300, 3), -1);
    t("never heard", rbn_qn_decide(E + 3000, E, 0, 300, 3), -1);
    t("left 25 s after the end (after the results)", rbn_qn_decide(E + 29000, E, E + 25000, 300, 3), -1);
    t("own lobby link silent: wait", rbn_qn_decide(E + 4000, E, E, 4000, 3), 0);
    t("own lobby not joined: wait", rbn_qn_decide(E + 4000, E, E, -1, 3), 0);
    t("past 60 s: give up", rbn_qn_decide(E + 61000, E, E, 300, 3), -1);
    t("SSBU_QUIT_NOTICE_S 5", rbn_qn_decide(E + 4000, E, E, 300, 5), 0);
    /* SSBU_QUIT_NOERR: the game's connection error after the end */
    const long long G = E;                              /* notice shown for the match that ended at E */
    t("drop: fight end's -0x3e1 after the notice", rbn_qn_drop_error(E + 15000, G, -0x3e1, 1), 1);
    t("drop: fight end's -0x3de after the notice", rbn_qn_drop_error(E + 15000, G, -0x3de, 1), 1);
    t("keep: no notice (normal match / own link down)", rbn_qn_drop_error(E + 15000, 0, -0x3e1, 1), 0);
    t("keep: from elsewhere", rbn_qn_drop_error(E + 15000, G, -0x3e1, 0), 0);
    t("drop: station handler's -0x3dd after the notice", rbn_qn_drop_error(E + 15000, G, -0x3dd, 1), 1);
    t("keep: another code", rbn_qn_drop_error(E + 15000, G, -0x3e0, 1), 0);
    t("keep: past 120 s", rbn_qn_drop_error(E + 121000, G, -0x3e1, 1), 0);
    t("own lobby link 2.6 s silent: wait", rbn_qn_decide(E + 4000, E, E, 2600, 3), 0);
    /* (10/12 night) the hold. THE ORDER: the other game closed 0.4 s after the end, the station handler's -989 at 0.45 s,
     * the notice decided at 3.4 s: the error is held at 0.45 s, dropped at the decision, never queued */
    {   long long gone = E + 400, err = E + 450; int dropped = 0, queued = 0;
        t("order: not decided when the error comes", rbn_qn_decide(err, E, gone, 300, 3), 0);
        t("order: the old rule alone let it through", rbn_qn_drop_error(err, 0, -0x3dd, 1), 0);
        t("order: held", rbn_qn_hold(err, E, 0, -0x3dd, 1, 300), 1);
        for (long long now = err; now < err + 8000 && !dropped && !queued; now += 16) {
            int d = rbn_qn_decide(now, E, gone, 300, 3), h = rbn_qn_held(now, err, gone, d > 0 ? 1 : d < 0 ? -1 : 0, 3);
            if (h == 2) queued = 1;
            if (h == 1) { dropped = 1; t("order: dropped at the decision (3 s after the last heard)", now >= gone + 3000 && now < gone + 3100, 1); }
        }
        t("order: dropped, never queued", dropped * 10 + queued, 10);
    }
    {   long long err = E + 450; int queued = 0;            /* the other game still up (this game queued -989 as the other closed its session) */
        for (long long now = err; now < err + 8000 && !queued; now += 16) {
            int d = rbn_qn_decide(now, E, now - 50, 300, 3), h = rbn_qn_held(now, err, now - 50, d > 0 ? 1 : d < 0 ? -1 : 0, 3);
            t("still up: never dropped", h == 1, 0);
            if (h == 2) { queued = 1; t("still up: queued within 0.6 s", now <= err + 600, 1); }
        }
        t("still up: queued", queued, 1);
    }
    {   long long gone = E + 400, err = E + 450; int queued = 0;   /* own lobby link lost after the hold: queued after quiet + 3 s */
        for (long long now = err; now < err + 8000 && !queued; now += 16) {
            int d = rbn_qn_decide(now, E, gone, 9000, 3), h = rbn_qn_held(now, err, gone, d > 0 ? 1 : d < 0 ? -1 : 0, 3);
            t("own link lost: never dropped", h == 1, 0);
            if (h == 2) { queued = 1; t("own link lost: queued after 6 s", now > err + 6000, 1); }
        }
        t("own link lost: queued", queued, 1);
    }
    t("hold: own link in doubt at the error", rbn_qn_hold(E + 450, E, 0, -0x3dd, 1, 2600), 0);
    t("hold: own lobby not joined", rbn_qn_hold(E + 450, E, 0, -0x3dd, 1, -1), 0);
    t("hold: another code", rbn_qn_hold(E + 450, E, 0, -0x3e0, 1, 300), 0);
    t("hold: from elsewhere", rbn_qn_hold(E + 450, E, 0, -0x3dd, 0, 300), 0);
    t("hold: decided already", rbn_qn_hold(E + 450, E, 1, -0x3dd, 1, 300), 0);
    t("hold: not armed (mid-match quit)", rbn_qn_hold(E + 450, 0, 0, -0x3dd, 1, 300), 0);
    t("hold: before the end", rbn_qn_hold(E - 100, E, 0, -0x3dd, 1, 300), 0);
    t("hold: past 20 s", rbn_qn_hold(E + 20100, E, 0, -0x3dd, 1, 300), 0);
    t("hold: -0x3e1 at 19 s", rbn_qn_hold(E + 19000, E, 0, -0x3e1, 1, 300), 1);
    t("held: given up -> queued", rbn_qn_held(E + 1000, E + 450, E + 400, -1, 3), 2);
    t("held: shown -> dropped", rbn_qn_held(E + 1000, E + 450, E + 400, 1, 3), 1);
    t("held: waiting", rbn_qn_held(E + 1000, E + 450, E + 400, 0, 3), 0);
    printf("%s (%d failed)\n", fails ? "QUITNOTE TEST FAILED" : "quitnote test: all passed", fails);
    return fails != 0;
}
