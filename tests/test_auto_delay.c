/* tests/test_auto_delay.c - (0.2.80, 0.2.81) runtime/rb_autodelay.h alone: the Auto input delay rule of online rollback matches
 * (0.2.81: v3 less one frame, at least 2, rbad_v3_frames; 0.2.80: v3, rbad_v3_0280_frames).
 * Build and run (any C compiler):  clang -O1 -Wall -o test_auto_delay.exe tests/test_auto_delay.c && test_auto_delay.exe
 * Checks: the 90th percentile (nearest rank), the rule's edges (1 under 15 ms, at least 2, at most 8 / SSBU_RB_NET_DELAY_MAX),
 * its bands, the 0.2.81 rule = the 0.2.80 v3 less one (at least 2), the 0.2.80 v3 >= v2 (the 0.2.68 rule as documented in
 * rb_net.c), and the table of pings 20..200 ms with jitter 5 ms ("cable")
 * and 15 ms ("Wi-Fi"): 20 round trips = ping + jitter x the 20 quantiles of a normal distribution (jitter = its standard
 * deviation), so RTT_p90 = ping + 1.15 x jitter. Exit 0 = all passed; the table is printed.
 * (0.2.85) also the v4 rule (rbad_v4_frames / rbad_v4_eff_us / rbad_p50_us): edges, bands, never under 0.2.81, and the table of
 * pings 20..200 ms x jitter 3 / 10 / 20 ms printed for HANDOFF_0285_DELAY_OVERLAY.md. */
#include <stdio.h>
#include <string.h>
#include "../runtime/rb_autodelay.h"

static int fails;
static void eq(const char *what, long got, long want) { if (got != want) { printf("FAIL %s: %ld, want %ld\n", what, got, want); fails++; } }

/* the 0.2.68 rule (v2) as rb_net.c auto_ping_frames computes it with SSBU_RB_AUTO_DELAY_V2=1: ceil(ms * 0.03 + 0.25) - 1, at least 2,
 * at most mx (7), 1 under 15 ms; ms = the median of the last 5 pings */
static int v2_frames(int ms, int mx) {
    if (ms < 15) return 1;
    int d = (ms * 3 + 25 + 99) / 100 - 1;
    if (d < 2) d = 2;
    return d > mx ? mx : d;
}
/* the quantiles of the standard normal distribution at (i + 0.5) / 20, i = 0..19 */
static const double Z20[20] = {-1.9600, -1.4395, -1.1503, -0.9346, -0.7554, -0.5978, -0.4538, -0.3186, -0.1891, -0.0627,
                                0.0627, 0.1891, 0.3186, 0.4538, 0.5978, 0.7554, 0.9346, 1.1503, 1.4395, 1.9600};

/* (0.2.85) 20 round trips = ping + jitter x Z20 (at least 0.5 ms): their median and p90 */
static void v4_window(int ping, int jit, long *p50, long *p90) {
    long v[20]; for (int k = 0; k < 20; k++) { double x = ping + jit * Z20[k]; v[k] = (long)((x < 0.5 ? 0.5 : x) * 1000 + 0.5); }
    *p50 = rbad_p50_us(v, 20); *p90 = rbad_p90_us(v, 20);
}
static int v4_at(int ping, int jit) { long a, b; v4_window(ping, jit, &a, &b); return rbad_v4_frames(rbad_v4_eff_us(a, b), RBAD_V4_MAX); }

int main(void) {
    /* the 90th percentile, nearest rank */
    { long v[1] = {42000}; eq("p90 of one", rbad_p90_us(v, 1), 42000); }
    { long v[10] = {10, 90, 20, 80, 30, 70, 40, 60, 50, 100}; eq("p90 of 10 = the 9th smallest", rbad_p90_us(v, 10), 90); }
    { long v[20]; for (int i = 0; i < 20; i++) v[i] = (19 - i) * 1000; eq("p90 of 20 = the 18th smallest", rbad_p90_us(v, 20), 17000); }
    { long v[11]; for (int i = 0; i < 11; i++) v[i] = i; eq("p90 of 11 = the 10th smallest (ceil 9.9)", rbad_p90_us(v, 11), 9); }
    { long v[3] = {5, 1, 9}; rbad_p90_us(v, 3); eq("input not changed", v[0] * 100 + v[1] * 10 + v[2], 519); }
    eq("p90 of none", rbad_p90_us(NULL, 0), -1);
    { long v[10] = {50000, 50000, 50000, 50000, 50000, 50000, 50000, 50000, 50000, 400000}; eq("one spike in 10 is left out", rbad_p90_us(v, 10), 50000); }
    { long v[10] = {50000, 50000, 50000, 50000, 50000, 50000, 50000, 50000, 400000, 400000}; eq("two spikes in 10 are not", rbad_p90_us(v, 10), 400000); }

    /* edges of the 0.2.81 rule (v3 less one frame, at least 2) */
    eq("0 ms", rbad_v3_frames(0, 8), 1);
    eq("14.999 ms (home network)", rbad_v3_frames(14999, 8), 1);
    eq("15 ms: at least 2", rbad_v3_frames(15000, 8), 2);
    eq("30 ms: 2 (as 0.2.80)", rbad_v3_frames(30000, 8), 2);
    eq("60.668 ms", rbad_v3_frames(60668, 8), 2);
    eq("80 ms (p90 86): 2, 0.2.80 3", rbad_v3_frames(86000, 8), 2);
    eq("94 ms", rbad_v3_frames(94000, 8), 2);
    eq("94.001 ms", rbad_v3_frames(94001, 8), 3);
    eq("127.333 ms", rbad_v3_frames(127333, 8), 3);
    eq("127.334 ms", rbad_v3_frames(127334, 8), 4);
    eq("150 ms (p90 156): 4, 0.2.80 5", rbad_v3_frames(156000, 8), 4);
    eq("160.666 ms", rbad_v3_frames(160666, 8), 4);
    eq("160.668 ms", rbad_v3_frames(160668, 8), 5);
    eq("194 ms", rbad_v3_frames(194000, 8), 5);
    eq("194.001 ms", rbad_v3_frames(194001, 8), 6);
    eq("227.333 ms", rbad_v3_frames(227333, 8), 6);
    eq("227.334 ms", rbad_v3_frames(227334, 8), 7);
    eq("260.666 ms", rbad_v3_frames(260666, 8), 7);
    eq("260.668 ms", rbad_v3_frames(260668, 8), 8);
    eq("400 ms: at most 8", rbad_v3_frames(400000, 8), 8);
    eq("400 ms, SSBU_RB_NET_DELAY_MAX 9", rbad_v3_frames(400000, 9), 9);
    eq("150 ms, SSBU_RB_NET_DELAY_MAX 3", rbad_v3_frames(150000, 3), 3);
    eq("50 ms, SSBU_RB_NET_DELAY_MAX 1", rbad_v3_frames(50000, 1), 1);
    eq("10 ms, max 0 read as 1", rbad_v3_frames(10000, 0), 1);
    /* edges of the 0.2.80 v3 (SSBU_RB_AUTO_DELAY_LESS1=0) */
    eq("0.2.80: 0 ms", rbad_v3_0280_frames(0, 8), 1);
    eq("0.2.80: 14.999 ms (home network)", rbad_v3_0280_frames(14999, 8), 1);
    eq("0.2.80: 15 ms: at least 2", rbad_v3_0280_frames(15000, 8), 2);
    eq("0.2.80: 60.666 ms", rbad_v3_0280_frames(60666, 8), 2);      /* 30.333 + 3 = 33.333 ms = 2 frames exactly */
    eq("0.2.80: 60.668 ms", rbad_v3_0280_frames(60668, 8), 3);
    eq("0.2.80: 94 ms", rbad_v3_0280_frames(94000, 8), 3);
    eq("0.2.80: 94.001 ms", rbad_v3_0280_frames(94001, 8), 4);
    eq("0.2.80: 127.334 ms", rbad_v3_0280_frames(127334, 8), 5);
    eq("0.2.80: 160.668 ms", rbad_v3_0280_frames(160668, 8), 6);
    eq("0.2.80: 227.334 ms", rbad_v3_0280_frames(227334, 8), 8);
    eq("0.2.80: 400 ms: at most 8", rbad_v3_0280_frames(400000, 8), 8);
    eq("0.2.80: 150 ms, SSBU_RB_NET_DELAY_MAX 4", rbad_v3_0280_frames(150000, 4), 4);
    eq("0.2.80: 10 ms, max 0 read as 1", rbad_v3_0280_frames(10000, 0), 1);
    /* monotonic; 0.2.81 = max(2, 0.2.80 - 1) from 15 ms (1 below); 0.2.80 never under v2 (same round trip, no jitter), 15..400 ms.
     * A 0.2.80 game against a 0.2.81 one plays the larger wish (rb_net.c hs_delay_agree): the 0.2.80 one, never less. */
    {   int last = 0, under = 0, notless1 = 0, above = 0;
        for (long us = 0; us <= 400000; us += 250) { int d = rbad_v3_frames(us, RBAD_V3_MAX), o = rbad_v3_0280_frames(us, RBAD_V3_MAX);
            if (d < last) { eq("monotonic at us", us, -1); break; } last = d;
            int ou = rbad_v3_0280_frames(us, 1000), want = us < 15000 ? 1 : (ou - 1 < 2 ? 2 : ou - 1 > RBAD_V3_MAX ? RBAD_V3_MAX : ou - 1); if (d != want) notless1++;      /* (the most stays 8) */
            if (d > o) above++;
            if (us >= 15000 && o < v2_frames((int)(us / 1000), 7)) under++; }
        eq("0.2.81 = 0.2.80 less one, at least 2, at most 8 (0..400 ms)", notless1, 0);
        eq("0.2.81 never above 0.2.80", above, 0);
        eq("0.2.80 v3 under v2 (15..400 ms)", under, 0); }

    /* the table: ping x jitter -> the 0.2.81 rule (0.2.80 v3 in brackets: cable 2/2/3/3/4/5/7, Wi-Fi 2/2/3/4/4/6/7) */
    static const int ping[7] = {20, 40, 60, 80, 100, 150, 200};
    static const int want_cable[7] = {2, 2, 2, 2, 3, 4, 6}, want_wifi[7] = {2, 2, 2, 3, 3, 5, 6};      /* 0.2.81 (see the printout) */
    static const int expect_cable[7] = {2, 2, 3, 3, 4, 5, 7}, expect_wifi[7] = {2, 2, 3, 4, 4, 6, 7};  /* 0.2.80 v3 */
    printf("ping  | jitter 5 (cable): p90 0.2.81 v2 | jitter 15 (Wi-Fi): p90 0.2.81 v2\n");
    for (int i = 0; i < 7; i++) {
        long v5[20], v15[20];
        for (int k = 0; k < 20; k++) { v5[k] = (long)((ping[i] + 5 * Z20[k]) * 1000 + 0.5); v15[k] = (long)((ping[i] + 15 * Z20[k]) * 1000 + 0.5); }
        long p5 = rbad_p90_us(v5, 20), p15 = rbad_p90_us(v15, 20);
        int d5 = rbad_v3_frames(p5, RBAD_V3_MAX), d15 = rbad_v3_frames(p15, RBAD_V3_MAX);
        char n5[32] = "", n15[32] = "";
        if (d5 != expect_cable[i]) snprintf(n5, sizeof n5, " (0.2.80: %d)", expect_cable[i]);
        if (d15 != expect_wifi[i]) snprintf(n15, sizeof n15, " (0.2.80: %d)", expect_wifi[i]);
        { char w[64]; snprintf(w, sizeof w, "0.2.80 cable %d ms", ping[i]); eq(w, rbad_v3_0280_frames(p5, RBAD_V3_MAX), expect_cable[i]);
          snprintf(w, sizeof w, "0.2.80 Wi-Fi %d ms", ping[i]); eq(w, rbad_v3_0280_frames(p15, RBAD_V3_MAX), expect_wifi[i]); }
        printf("%3d ms |              %6.1f  %d   %d%s |               %6.1f  %d   %d%s\n", ping[i], p5 / 1000.0, d5, v2_frames(ping[i], 7), n5,
               p15 / 1000.0, d15, v2_frames(ping[i], 7), n15);
        char w[64]; snprintf(w, sizeof w, "cable %d ms", ping[i]); eq(w, d5, want_cable[i]);
        snprintf(w, sizeof w, "Wi-Fi %d ms", ping[i]); eq(w, d15, want_wifi[i]);
    }
    /* (0.2.85) the v4 rule: round((eff / 2 + 3 ms) / 16.667 ms + 2), eff = p90 + (p90 - p50) / 2, at least 2, at most 7 */
    eq("v4 eff: no median", rbad_v4_eff_us(-1, 80000), 80000);
    eq("v4 eff: median above p90", rbad_v4_eff_us(90000, 80000), 80000);
    eq("v4 eff: half the spread", rbad_v4_eff_us(100000, 120000), 130000);
    eq("v4 eff: none", rbad_v4_eff_us(-1, -1), -1);
    { long v[5] = {50, 10, 40, 20, 30}; eq("p50 of 5", rbad_p50_us(v, 5), 30); }
    { long v[4] = {40, 10, 30, 20}; eq("p50 of 4 = the 2nd smallest", rbad_p50_us(v, 4), 20); }
    eq("v4: 0 ms (same PC): 2", rbad_v4_frames(0, 7), 2);
    eq("v4: 10.666 ms", rbad_v4_frames(10666, 7), 2);
    eq("v4: 10.667 ms", rbad_v4_frames(10667, 7), 3);
    eq("v4: 43.999 ms", rbad_v4_frames(43999, 7), 3);
    eq("v4: 44 ms", rbad_v4_frames(44000, 7), 4);
    eq("v4: 46 ms (Piaka11: fixed 4 smooth)", rbad_v4_frames(46000, 7), 4);
    eq("v4: 60 ms", rbad_v4_frames(60000, 7), 4);
    eq("v4: 77.333 ms", rbad_v4_frames(77333, 7), 4);
    eq("v4: 77.334 ms", rbad_v4_frames(77334, 7), 5);
    eq("v4: 87 ms", rbad_v4_frames(87000, 7), 5);
    eq("v4: 110 ms", rbad_v4_frames(110000, 7), 5);
    eq("v4: 110.667 ms", rbad_v4_frames(110667, 7), 6);
    eq("v4: 132 ms (Piaka11: fixed 5 smooth)", rbad_v4_frames(132000, 7), 6);
    eq("v4: 143.999 ms", rbad_v4_frames(143999, 7), 6);
    eq("v4: 144 ms", rbad_v4_frames(144000, 7), 7);
    eq("v4: 400 ms: at most 7", rbad_v4_frames(400000, 7), 7);
    eq("v4: 150 ms, SSBU_RB_NET_DELAY_MAX 3", rbad_v4_frames(150000, 3), 3);
    eq("v4: max 0 read as 1", rbad_v4_frames(50000, 0), 1);
    {   int last = 0, below = 0;
        for (long us = 0; us <= 400000; us += 250) { int d = rbad_v4_frames(us, 7);
            if (d < last) { eq("v4 monotonic at us", us, -1); break; } last = d;
            if (us >= 15000 && d < rbad_v3_frames(us, 7)) below++; }
        eq("v4 never under the 0.2.81 rule (15..400 ms)", below, 0); }
    /* (0.2.85) the table for the handoff: ping (the median) x jitter -> 0.2.81 (v3 less one) and v4; the same 20 normal quantiles */
    {   static const int pg[] = {20, 30, 46, 55, 60, 70, 80, 87, 100, 110, 115, 120, 132, 150, 180, 200};
        static const int jt[] = {3, 10, 20};
        printf("\nv4 table: ping (median) | jitter 3 ms: p90 eff old new | jitter 10 ms: p90 eff old new | jitter 20 ms: p90 eff old new\n");
        for (int i = 0; i < (int)(sizeof pg / sizeof pg[0]); i++) {
            printf("%4d ms", pg[i]);
            for (int j = 0; j < 3; j++) {
                long p90, p50; v4_window(pg[i], jt[j], &p50, &p90);
                long eff = rbad_v4_eff_us(p50, p90);
                printf(" | %6.1f %6.1f  %d  %d", p90 / 1000.0, eff / 1000.0, rbad_v3_frames(p90, RBAD_V3_MAX), rbad_v4_frames(eff, RBAD_V4_MAX));
            }
            printf("\n");
        }
        /* the owner's checks: 46..60 steady -> 4, 110..132 -> 5..6, a jumping ping is pushed up */
        eq("v4 table: 46 ms steady -> 4", v4_at(46, 3), 4);
        eq("v4 table: 60 ms steady -> 4", v4_at(60, 3), 4);
        { int d = v4_at(110, 3); eq("v4 table: 110 ms steady -> 5..6", d >= 5 && d <= 6, 1); }
        { int d = v4_at(132, 3); eq("v4 table: 132 ms steady -> 5..6", d >= 5 && d <= 6, 1); }
        { int a = v4_at(100, 3), b = v4_at(100, 15); eq("v4 table: 100 ms jumping (15 ms) above steady", b > a, 1); }
        eq("v4 table: 113 ms jumping (15 ms) -> 6 or 7 (fixed 4 stuttered there)", v4_at(113, 15) >= 6, 1);
    }
    /* (12/12) v5 = v4 + this PC's rollback cost (rb_autodelay.h rbad_v5_*) */
    {
        eq("v5 cost: unknown adds 0", rbad_v5_cost_frames(-1), 0);
        eq("v5 cost: 39.9 ms adds 0", rbad_v5_cost_frames(39.9), 0);
        eq("v5 cost: 40 ms adds 1", rbad_v5_cost_frames(40.0), 1);
        eq("v5 cost: 59.9 ms adds 1", rbad_v5_cost_frames(59.9), 1);
        eq("v5 cost: 60 ms adds 2", rbad_v5_cost_frames(60.0), 2);
        eq("v5 cost: 200 ms adds 2", rbad_v5_cost_frames(200.0), 2);
        /* no cost known: exactly v4, for every covered round trip 0..400 ms */
        int same = 1;
        for (long us = 0; us <= 400000; us += 500) {
            if (rbad_v5_frames(us, -1, RBAD_V4_MAX) != rbad_v4_frames(us, RBAD_V4_MAX)) same = 0;
            if (rbad_v5_frames(us, 25.0, RBAD_V4_MAX) != rbad_v4_frames(us, RBAD_V4_MAX)) same = 0;
            int b1 = rbad_v5_frames(us, 45.0, RBAD_V4_MAX), b2 = rbad_v5_frames(us, 80.0, RBAD_V4_MAX), v4 = rbad_v4_frames(us, RBAD_V4_MAX);
            int w1 = v4 + 1 > RBAD_V4_MAX ? RBAD_V4_MAX : v4 + 1, w2 = v4 + 2 > RBAD_V4_MAX ? RBAD_V4_MAX : v4 + 2;
            if (b1 != w1 || b2 != w2) { printf("FAIL v5 at %ld us: %d %d (v4 %d)\n", us, b1, b2, v4); fails++; }
        }
        eq("v5 with a cheap or unknown cost = v4 everywhere", same, 1);
        eq("v5: 46 ms steady, slow PC (45 ms) -> 5", rbad_v5_frames(rbad_v4_eff_us(47000, 48000), 45.0, RBAD_V4_MAX), 5);
        eq("v5: 62 ms steady, very slow PC (63 ms) -> 6", rbad_v5_frames(rbad_v4_eff_us(62000, 64000), 63.0, RBAD_V4_MAX), 6);
        eq("v5: 160 ms, slow PC -> still 7 (cap)", rbad_v5_frames(rbad_v4_eff_us(160000, 165000), 90.0, RBAD_V4_MAX), 7);
        eq("v5: LAN 5 ms, slow PC -> 2 + 2", rbad_v5_frames(rbad_v4_eff_us(4000, 5000), 70.0, RBAD_V4_MAX), 4);
        eq("v5: mx 3 lowers it", rbad_v5_frames(rbad_v4_eff_us(62000, 64000), 63.0, 3), 3);
        /* the remembered cost */
        double c = -1; int age = 0;
        rbad_v5_cost_update(&c, &age, 30.0, 5);   eq("cost: too few ticks: still none", c < 0, 1);
        rbad_v5_cost_update(&c, &age, 80.0, 50);  eq("cost: first measure taken", (long)c, 80);
        rbad_v5_cost_update(&c, &age, 100.0, 50); eq("cost: higher taken", (long)c, 100);
        rbad_v5_cost_update(&c, &age, 45.0, 50);  eq("cost: lower taken as it is (14/12: newest measure)", (long)c, 45);
        eq("cost: 45 ms -> +1", rbad_v5_cost_frames(c), 1);
        rbad_v5_cost_update(&c, &age, 20.0, 50);  eq("cost: one good measured match drops the bump", rbad_v5_cost_frames(c), 0);
        rbad_v5_cost_update(&c, &age, 30.0, 19);  eq("cost: 19 ticks is no measure", (long)c, 20);
        eq("cost keep is 2 matches (14/12)", RBAD_V5_COST_KEEP, 2);
        c = 70; age = 0;
        for (int i = 0; i < RBAD_V5_COST_KEEP - 1; i++) rbad_v5_cost_update(&c, &age, -1, 0);
        eq("cost: kept while not refreshed", (long)c, 70);
        eq("cost: still +2 the match after one without a measure", rbad_v5_cost_frames(c), 2);
        rbad_v5_cost_update(&c, &age, 12.0, 3);   eq("cost: forgotten after RBAD_V5_COST_KEEP matches without a measure", c < 0, 1);
        eq("cost: forgotten adds 0", rbad_v5_cost_frames(c), 0);
        printf("v5 table (frames), covered RTT x this PC's rollback p99:\n   RTT   none  30ms  45ms  70ms\n");
        for (int rtt = 20; rtt <= 200; rtt += 20)
            printf("  %4d %5d %5d %5d %5d\n", rtt, rbad_v5_frames(rtt * 1000L, -1, 7), rbad_v5_frames(rtt * 1000L, 30, 7), rbad_v5_frames(rtt * 1000L, 45, 7), rbad_v5_frames(rtt * 1000L, 70, 7));
    }
    /* (28/12) one frame less (rb_autodelay.h rbad_less_*) */
    {
        RbadLess h; memset(&h, 0, sizeof h);
        #define LESS(c, p50, p90, d) rbad_less_ok(&h, c, p50, p90, d)
        for (int i = 0; i < 4; i++) rbad_less_add(&h, 1.0);
        eq("less: 4 matches known: no", LESS(-1, 60000, 62000, 5), 0);
        rbad_less_add(&h, 1.0);
        eq("less: 5 good matches, steady: yes", LESS(-1, 60000, 62000, 5), 1);
        eq("less: also with a cheap rollback", LESS(39.9, 60000, 62000, 5), 1);
        eq("less: not with a dear one", LESS(40, 60000, 62000, 5), 0);
        eq("less: spread 5.9 ms yes", LESS(-1, 60000, 65900, 5), 1);
        eq("less: spread 6 ms no", LESS(-1, 60000, 66000, 5), 0);
        eq("less: no median: no", LESS(-1, -1, 62000, 5), 0);
        eq("less: never under 2", LESS(-1, 1000, 2000, 2), 0);
        eq("less: 3 -> 2 allowed", LESS(-1, 1000, 2000, 3), 1);
        rbad_less_add(&h, 9.0); eq("less: one of five at 9 %: yes", LESS(-1, 60000, 62000, 5), 1);
        rbad_less_add(&h, 7.0); eq("less: two at 7 % and more: no", LESS(-1, 60000, 62000, 5), 0);
        for (int i = 0; i < 5; i++) rbad_less_add(&h, 0.0);
        eq("less: good again", LESS(-1, 60000, 62000, 5), 1);
        rbad_less_add(&h, 10.1); eq("less: one bad match switches it off", LESS(-1, 60000, 62000, 5), 0);
        for (int i = 0; i < 4; i++) { rbad_less_add(&h, 0.0); eq("less: still off", LESS(-1, 60000, 62000, 5), 0); }
        rbad_less_add(&h, 0.0); eq("less: on after 5 others", LESS(-1, 60000, 62000, 5), 1);
        /* the share: 1,000 pads of transit 4, 100 of transit 5, in 6,000 frames */
        uint32_t c[3] = {50, 1000, 100};                /* transit 3, 4, 5 */
        eq("less: at 5 as measured", (long)(rbad_less_pct(c, 3, 3, 5, 100, 6000, 5) * 1000 + 0.5), 1667);
        eq("less: one frame less", (long)(rbad_less_pct(c, 3, 3, 5, 100, 6000, 4) * 1000 + 0.5), 20000);
        eq("less: scaled by what was measured", (long)(rbad_less_pct(c, 3, 3, 5, 50, 6000, 4) * 1000 + 0.5), 10000);
        eq("less: no rollback at the delay played: the histogram as it is", (long)(rbad_less_pct(c, 3, 3, 6, 0, 6000, 5) * 1000 + 0.5), 1667);
        eq("less: no pads", (long)rbad_less_pct(c, 0, 0, 5, 0, 6000, 4), 0);
    }
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("all passed\n");
    return 0;
}
