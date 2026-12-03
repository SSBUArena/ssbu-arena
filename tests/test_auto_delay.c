/* tests/test_auto_delay.c - (0.2.80, 0.2.81) runtime/rb_autodelay.h alone: the Auto input delay rule of online rollback matches
 * (0.2.81: v3 less one frame, at least 2, rbad_v3_frames; 0.2.80: v3, rbad_v3_0280_frames).
 * Build and run (any C compiler):  clang -O1 -Wall -o test_auto_delay.exe tests/test_auto_delay.c && test_auto_delay.exe
 * Checks: the 90th percentile (nearest rank), the rule's edges (1 under 15 ms, at least 2, at most 8 / SSBU_RB_NET_DELAY_MAX),
 * its bands, the 0.2.81 rule = the 0.2.80 v3 less one (at least 2), the 0.2.80 v3 >= v2 (the 0.2.68 rule as documented in
 * rb_net.c), and the table of pings 20..200 ms with jitter 5 ms ("cable")
 * and 15 ms ("Wi-Fi"): 20 round trips = ping + jitter x the 20 quantiles of a normal distribution (jitter = its standard
 * deviation), so RTT_p90 = ping + 1.15 x jitter. Exit 0 = all passed; the table is printed. */
#include <stdio.h>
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
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("all passed\n");
    return 0;
}
