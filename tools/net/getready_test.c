/* Unit test of runtime/online_getready.h (SSBU_ONLINE_GETREADY): cc -I runtime tools/net/getready_test.c && ./a.out
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "online_getready.h"
static int fails;
static void t(const char *what, long long got, long long want) { if (got != want) { fails++; printf("FAIL %s: %lld, wanted %lld\n", what, got, want); } }

/* one Get Ready at 60 frames per second for len ms; each time below is ms from its start, -1 = never. Returns when it left (-1: never) */
typedef struct { long long heard_until, busy_until, net_until, error_at, done_at; long long lobby_ago; } Run;
static long long g_said; static int g_nsaid;
static long long run(Run r, long long len, int quiet) {
    const long long S = 5000000; GrWatch w = {0}; g_said = -1; g_nsaid = 0;
    for (long long f = 0; f * 50 / 3 <= len; f++) {
        long long at = f * 50 / 3;
        GrIn in = {0};
        in.done = r.done_at >= 0 && at >= r.done_at;
        in.busy = r.busy_until < 0 || at < r.busy_until;
        in.net = r.net_until < 0 || at < r.net_until ? 2 : 0;
        in.errors = r.error_at >= 0 && at >= r.error_at && at < r.error_at + 17;      /* (one frame: the menu layer takes it) */
        in.heard = r.heard_until < 0 ? S + at : S + r.heard_until;
        in.lobby_ago = r.lobby_ago;
        int d = gr_step(&w, &in, S + at, quiet);
        if (d == GR_SAY) { g_nsaid++; if (g_said < 0) g_said = at; }
        if (d == GR_LEAVE) return at;
        if (in.done) return -1;                         /* the game's own step goes on */
    }
    return -1;
}
int main(void) {
    long long a;
    /* game-2026-12-23-d: found about 1000 s, the other game heard to 1040 s, the network closed then, stuck to the log's end at 1110 s */
    a = run((Run){40000, 40000, 40000, 40000, -1, 300}, 110000, 10);
    t("the stuck game: left 1 s after the network closed", a >= 41000 && a < 41050, 1); t("  no silence notice before it", g_nsaid, 0);
    t("the same, the error never seen in the queue", run((Run){40000, 40000, 40000, -1, -1, 300}, 110000, 10) / 100, 410);
    t("the same, the rollback pings still coming", run((Run){-1, 40000, 40000, 40000, -1, 300}, 110000, 10) / 100, 410);
    t("the same, this game's own lobby link gone", run((Run){40000, 40000, 40000, 40000, -1, -1}, 110000, 10) / 100, 410);
    /* normal pairings: never */
    t("agreed at once", run((Run){-1, -1, -1, -1, 300, 300}, 60000, 10), -1); t("  no notice", g_nsaid, 0);
    t("agreed after 45 s", run((Run){-1, -1, -1, -1, 45000, 300}, 60000, 10), -1); t("  no notice", g_nsaid, 0);
    t("agreed after 5 minutes with the other game heard", run((Run){-1, -1, -1, -1, 300000, 300}, 301000, 10), -1); t("  no notice", g_nsaid, 0);
    t("no job left, the other game's answer still to come", run((Run){-1, 2000, -1, -1, 45000, 300}, 60000, 10), -1);
    t("a job between two frames", run((Run){-1, 44500, 44500, -1, 45000, 300}, 60000, 10), -1);
    /* silent with the network open: said once, left to the game */
    t("silent, a job still running", run((Run){5000, -1, -1, -1, -1, 300}, 60000, 10), -1); t("  said once", g_nsaid, 1); t("  10 s after it was last heard", g_said / 100, 150);
    t("silent, nothing to do, no error", run((Run){5000, 6000, -1, -1, -1, 300}, 60000, 10), -1); t("  said once", g_nsaid, 1);
    t("silent, this game's own lobby link in doubt", run((Run){5000, -1, -1, -1, -1, 4000}, 60000, 10), -1); t("  not said", g_nsaid, 0);
    t("silent, not joined", run((Run){5000, -1, -1, -1, -1, -1}, 60000, 10), -1); t("  not said", g_nsaid, 0);
    /* an error with the network left open (a lost login) */
    t("an error, the other game silent", run((Run){20000, 21000, -1, 20000, -1, 300}, 60000, 10) / 100, 300);
    t("an error, the other game still heard", run((Run){-1, 21000, -1, 20000, -1, 300}, 60000, 10), -1);
    t("an error, a job still running", run((Run){20000, -1, -1, 20000, -1, 300}, 60000, 10), -1);
    /* silence counts from this Get Ready, not from the last opponent */
    t("never heard before", run((Run){-600000, -1, -1, -1, -1, 300}, 9900, 10), -1); t("  not said before 10 s", g_nsaid, 0);
    /* another Get Ready later starts from nothing */
    {   GrWatch w = {0}; GrIn in = {0, 0, 0, 1, 0, 300};
        t("two Get Readys: first frame", gr_step(&w, &in, 1000000, 10), GR_WAIT);
        t("two Get Readys: 100 s later", gr_step(&w, &in, 1100000, 10), GR_WAIT);
        in.done = 1; t("done wins over everything", gr_step(&w, &in, 1100900, 10), GR_WAIT); t("  and clears the watch", w.last, 0); }
    printf("%s (%d failed)\n", fails ? "GETREADY TEST FAILED" : "getready test: all passed", fails);
    return fails != 0;
}
