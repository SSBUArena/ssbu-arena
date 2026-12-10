/* tests/test_rb_tel.c - (10/12, rb-delay-telemetry) runtime/rb_tel.h alone: the transit bins, the in-match round trips and their
 * quantiles, the float quantile, and the match's JSON line (fields, nulls, size, no buffer overrun).
 * Build and run (any C compiler):  clang -O1 -Wall -o test_rb_tel.exe tests/test_rb_tel.c && test_rb_tel.exe
 * Exit 0 = all passed; the line is printed. */
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/rb_tel.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); } } while (0)

int main(void) {
    /* bins */
    CHECK(rbt_bin(-100) == 0 && rbt_bin(RBT_LO) == 0 && rbt_bin(0) == -RBT_LO && rbt_bin(27) == RBT_NB - 1 && rbt_bin(500) == RBT_NB - 1, "bins");
    static RbTelHist h; memset(&h, 0, sizeof h);
    rbt_pad(&h, 3, 1, 0, 0); rbt_pad(&h, 5, 1, 1, 1); rbt_pad(&h, 5, 0, 1, 0); rbt_pad(&h, -9, 0, 0, 0);
    CHECK(h.all[rbt_bin(3)] == 1 && h.all[rbt_bin(5)] == 2 && h.chg[rbt_bin(5)] == 1 && h.late[rbt_bin(5)] == 2 && h.miss[rbt_bin(5)] == 1 && h.all[0] == 1, "pad counts");
    /* round trips */
    CHECK(rbt_rtt_q(&h, 0.5) == -1, "no rtt: -1");
    for (int i = 1; i <= 100; i++) rbt_rtt(&h, i * 1000L);
    rbt_rtt(&h, -5);                                    /* ignored */
    CHECK(h.rtt_n == 100 && rbt_rtt_q(&h, 0.5) == 50 && rbt_rtt_q(&h, 0.9) == 90 && rbt_rtt_q(&h, 0.99) == 99 && h.rtt_lo == 1 && h.rtt_hi == 100, "rtt quantiles %d %d", rbt_rtt_q(&h, 0.5), rbt_rtt_q(&h, 0.9));
    rbt_rtt(&h, 5000000L); CHECK(h.rtt_hi == RBT_RTT_MS - 1, "huge rtt clamped");
    /* float quantile */
    float v[10]; for (int i = 0; i < 10; i++) v[i] = (float)(10 - i);
    qsort(v, 10, sizeof *v, rbt_cmpf);
    CHECK(rbt_fq(v, 10, 0.5) == 5 && rbt_fq(v, 10, 0.99) == 10 && rbt_fq(v, 0, 0.5) == -1, "float quantile");
    /* the line */
    RbTelDelay d; memset(&d, 0, sizeof d);
    d.played = 4; d.setting = 1; d.fixed = -1; d.wish = 4; d.auto_would = 4; d.agreed = 1; d.peer_wish = 3; d.peer_auto = 1;
    d.pre_n = 20; d.pre_p50 = 61.2; d.pre_p90 = 70.9; d.lockd = 3; d.peer_lockd = -1;
    RbTelRb r; memset(&r, 0, sizeof r);
    r.real_frames = 6000; r.rollbacks = 300; r.frames_again = 600; r.depth[1] = 100; r.depth[2] = 150; r.depth[8] = 2;
    r.gap_p50 = 16.67; r.gap_p99 = 22.5; r.gap_max = 80; r.gaps_over_25 = 4; r.gaps_over_50 = 1; r.gaps_n = 5999;
    r.work_rb_p50 = 9.1; r.work_rb_p99 = 15.2; r.work_rb_over_pct = 0.5; r.work_rb_n = 290;
    char line[8192];
    size_t n = rbt_line(line, sizeof line, 0x1234abcdu, 2, 1, "online", 101.25, &d, &h, &r);
    printf("%s", line);
    CHECK(n > 0 && n == strlen(line) && line[n - 1] == '\n', "line made (%zu)", n);
    CHECK(n < 2048, "small: %zu bytes", n);
    CHECK(strstr(line, "{\"v\":1,\"kind\":\"rb_match\",\"mid\":\"1234abcd\",\"match_n\":2,\"player\":1,\"mode\":\"online\",\"secs\":101.2") == line, "head");
    CHECK(strstr(line, "\"delay\":{\"played\":4,\"setting\":\"auto\",\"fixed\":null,\"wish\":4,\"auto_would\":4,\"agreed\":1,\"peer_wish\":3,\"peer_auto\":1,\"rule\":\"v4\"}") != NULL, "delay");
    CHECK(strstr(line, "\"pre_rtt\":{\"n\":20,\"p50\":61.2,\"p90\":70.9}") != NULL, "pre rtt");
    CHECK(strstr(line, "\"lockd\":[3,null]") != NULL, "lockd");
    CHECK(strstr(line, "\"rtt\":{\"n\":101,\"p50\":51,\"p90\":91,\"p99\":100,\"min\":1,\"max\":999}") != NULL, "rtt");
    CHECK(strstr(line, "\"frames\":6000,\"rb\":{\"n\":300,\"frames_again\":600,\"again_pct\":10.00,") != NULL, "rb");
    CHECK(strstr(line, "\"depth\":[100,150,0,0,0,0,0,2]") != NULL, "depth");
    CHECK(strstr(line, "\"ticks\":{\"n\":5999,\"gap_p50\":16.67,\"gap_p99\":22.50,\"gap_max\":80.0,\"over_25\":4,\"over_50\":1,\"rb_n\":290,\"rb_work_p50\":9.10,\"rb_work_p99\":15.20,\"rb_over_pct\":0.50}") != NULL, "ticks");
    CHECK(strstr(line, "\"desync\":{\"n\":0,\"first\":null},\"padcheck_bad\":0") != NULL, "desync");
    CHECK(strstr(line, "\"late\":{\"lo\":-4,\"all\":[1,0,0,0,0,0,0,1,0,2],\"chg\":[0,0,0,0,0,0,0,1,0,1],\"late\":[0,0,0,0,0,0,0,0,0,2],\"miss\":[0,0,0,0,0,0,0,0,0,1]}}") != NULL, "late (bins in use only)");
    {   static RbTelHist e; char l2[8192]; memset(&e, 0, sizeof e); rbt_pad(&e, 4, 1, 0, 0); rbt_pad(&e, 6, 0, 1, 1);
        CHECK(rbt_line(l2, sizeof l2, 1, 1, 1, "rb", 1, &d, &e, &r) && strstr(l2, "\"late\":{\"lo\":4,\"all\":[1,0,1],\"chg\":[1,0,0],\"late\":[0,0,1],\"miss\":[0,0,1]}"), "trimmed: %s", l2);
        memset(&e, 0, sizeof e);
        CHECK(rbt_line(l2, sizeof l2, 1, 1, 1, "rb", 1, &d, &e, &r) && strstr(l2, "\"late\":{\"lo\":-4,\"all\":[],\"chg\":[],\"late\":[],\"miss\":[]}"), "empty: %s", l2); }
    CHECK(strstr(line, "]}}\n") != NULL, "closed");
    /* braces balance */
    int depth = 0, bad = 0; for (size_t i = 0; i < n; i++) { if (line[i] == '{' || line[i] == '[') depth++; if (line[i] == '}' || line[i] == ']') depth--; if (depth < 0) bad = 1; }
    CHECK(!bad && depth == 0, "balanced");
    /* no mid, fixed delay, old rule */
    d.setting = 2; d.fixed = 5; d.auto_would = -1; d.pre_p50 = -1;
    n = rbt_line(line, sizeof line, 0, 1, 2, "rb", -1, &d, &h, &r);
    CHECK(n && strstr(line, "\"mid\":null") && strstr(line, "\"setting\":\"fixed\",\"fixed\":5") && strstr(line, "\"auto_would\":null") && strstr(line, "\"p50\":null") && strstr(line, "\"secs\":0.0"), "nulls: %s", line);
    /* too small a buffer: 0, nothing written past it */
    char small[100]; memset(small, 'x', sizeof small);
    CHECK(rbt_line(small, 64, 1, 1, 1, "rb", 1, &d, &h, &r) == 0 && small[64] == 'x', "small buffer refused");
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("ALL RB_TEL TESTS PASSED\n");
    return 0;
}
