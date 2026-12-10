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
    printf("%s (%d failed)\n", fails ? "QUITNOTE TEST FAILED" : "quitnote test: all passed", fails);
    return fails != 0;
}
