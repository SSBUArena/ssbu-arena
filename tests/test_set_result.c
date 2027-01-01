/* tests/test_set_result.c - (Ranked sets) runtime/set_result.h, ranked_rule.h's rule of a set's game and online_elo_panel.h's number held back.
 * Build and run (any C compiler):  clang -O1 -Wall -o test_set_result.exe tests/test_set_result.c && test_set_result.exe */
#include <stdio.h>
#include "../runtime/set_result.h"
#include "../runtime/ranked_rule.h"
#include "../runtime/online_elo_panel.h"

static int fails;
static void eq(const char *what, long long got, long long want) { if (got != want) { printf("FAIL %s: %lld, want %lld\n", what, got, want); fails++; } }
static void line(uint8_t *l, int32_t who, float damage) { memset(l, 0xee, 40); memcpy(l, &who, 4); memcpy(l + 28, &damage, 4); }

int main(void) {
    /* the results that wait */
    SrQueue q; memset(&q, 0, sizeof q); uint8_t b[SR_BODY + 1] = {1};
    for (int g = 1; g <= 3; g++) { b[0] = (uint8_t)g; eq("put", sr_put(&q, SR_WAIT, b, 61, 100 + g), 0); }
    eq("three wait", q.n, 3); eq("the first is still there", q.r[0].body[0], 1);
    q.r[1].t0 = 5; b[0] = 22; sr_put(&q, SR_WAIT, b, 75, 102);
    eq("the same match again: its own place", q.n, 3); eq("its body", q.r[1].body[0], 22); eq("its length", q.r[1].len, 75); eq("its time", (long long)q.r[1].t0, 0);
    sr_drop(&q, sr_find(&q, 101)); eq("a verdict takes its own", q.n, 2); eq("the next one is first", (long long)q.r[0].gid, 102);
    eq("no such match", sr_find(&q, 101), -1); sr_drop(&q, -1); eq("nothing dropped", q.n, 2);
    sr_put(&q, SR_WAIT, b, 61, 104); sr_put(&q, SR_WAIT, b, 61, 105); eq("a fifth gives up the oldest", sr_put(&q, SR_WAIT, b, 61, 106), 1);
    eq("four wait", q.n, 4); eq("the oldest is gone", sr_find(&q, 102), -1);
    eq("too long", (sr_put(&q, SR_WAIT, b, SR_BODY + 1, 107), sr_find(&q, 107)), -1);
    memset(&q, 0, sizeof q); sr_put(&q, 1, b, 61, 1); sr_put(&q, 1, b, 61, 2);      /* (without sets: as before) */
    eq("room for one", q.n, 1); eq("the new one", (long long)q.r[0].gid, 2);

    /* the damage */
    uint8_t l[4][40]; int d[2] = {-1, -1};
    line(l[0], 1, 87.96f); line(l[1], 0, 12.0f);
    eq("both", sr_damage((const uint8_t (*)[40])l, 2, d), 1); eq("player 1", d[0], 12); eq("player 2", d[1], 87);
    eq("one only", sr_damage((const uint8_t (*)[40])l, 1, d), 0); eq("none", sr_damage((const uint8_t (*)[40])l, 0, d), 0);
    line(l[2], 1, 87.2f); eq("two fighters of the same whole percent", sr_damage((const uint8_t (*)[40])l, 3, d), 1);
    line(l[2], 1, 3.0f); eq("two fighters that differ: not known", sr_damage((const uint8_t (*)[40])l, 3, d), 0);
    line(l[0], 1, 1200.0f); line(l[1], 0, -1.0f); sr_damage((const uint8_t (*)[40])l, 2, d); eq("at most", d[1], 999); eq("at least", d[0], 0);

    /* the rule of a set's game, as the lobby computes it (its 3-stock rule is Arena's own) */
    RrPlayed p; memset(&p, 0, sizeof p);
    rr_set(&p, 3, 420); eq("3 stocks, 7:00", rr_hash(&p), RR_OFFICIAL_HASH);
    rr_set(&p, 1, 180); eq("1 stock, 3:00", rr_hash(&p), 0x03edd9e7u);

    /* the panel's number before the verdict: the game's own change is not shown, for a set's rating moves at its end only */
    OePanel o; memset(&o, 0, sizeof o);
    oep_game(&o, 1, 1000, 1020); oep_game(&o, 1, 1016, 996);
    eq("without a set", oep_shown(&o, 1020), 1020);
    o.held = 1; eq("held", oep_shown(&o, 1020), 1000); eq("held, the other", oep_shown(&o, 996), 1016); eq("held, before", oep_shown(&o, 1000), 1000);
    { int n[2] = {1000, 1016}; oep_db(&o, 1, n, n); } eq("a game in the middle", oep_shown(&o, 1020), 1000);
    oep_game(&o, 2, 1020, 1039); oep_game(&o, 2, 996, 977); eq("the last game, held", oep_shown(&o, 1039), 1000);
    { int n[2] = {1000, 1016}, a[2] = {1024, 992}; oep_db(&o, 2, n, a); } eq("the last game's verdict", oep_shown(&o, 1039), 1024); eq("and before it", oep_shown(&o, 1020), 1000);

    printf(fails ? "test_set_result: %d FAILED\n" : "test_set_result: ok\n", fails);
    return fails != 0;
}
