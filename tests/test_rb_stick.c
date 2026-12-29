/* tests/test_rb_stick.c - runtime/rb_stick.h alone: the sticks as an online rollback match sends them.
 * Build and run (any C compiler):  clang -O1 -Wall -o test_rb_stick.exe tests/test_rb_stick.c && test_rb_stick.exe
 * Every one of the 65,535 values, for both kinds of controller: the value sent gives the game the same step and the same half way
 * bit, and is sent as itself again. Then made-up sticks against the rule of before (the threshold alone): never more changes of the
 * pad, never further from the true stick, and exact on the frame a button changes. Exit 0 = all passed. */
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/rb_stick.h"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL " __VA_ARGS__); printf("\n"); } } } while (0)
static int16_t old1(int v, int16_t *last, int h) {
    if (v >= -RB_STICK_REST && v <= RB_STICK_REST) { *last = 0; return 0; }
    if (v == 32767 || v == -32767 || abs(v - *last) > h) *last = (int16_t)v;
    return *last;
}
static unsigned g_s = 1; static int rnd(int n) { g_s = g_s * 1103515245u + 12345u; return (int)((g_s >> 8) % (unsigned)n); }
static int lim(int v) { return v > 32767 ? 32767 : v < -32767 ? -32767 : v; }
int main(void) {
    for (int gc = 0; gc < 2; gc++) {
        int seen = 0, last = -1;
        for (int v = -32767; v <= 32767; v++) {
            int c = rbst_canon(v, gc);
            CHECK(rbst_step(c, gc) == rbst_step(v, gc), "step gc %d v %d: sent %d gives %d, not %d", gc, v, c, rbst_step(c, gc), rbst_step(v, gc));
            CHECK((c > 16383) == (v > 16383) && (c < -16383) == (v < -16383), "half way gc %d v %d: sent %d", gc, v, c);
            CHECK(rbst_canon(c, gc) == c, "sent again gc %d v %d: %d then %d", gc, v, c, rbst_canon(c, gc));
            if (rbst_step(v, gc) != last) { seen++; last = rbst_step(v, gc); }
        }
        CHECK(seen == 255, "gc %d: %d steps, not 255", gc, seen);
        CHECK(rbst_canon(0, gc) == 0 && rbst_canon(32767, gc) == 32767 && rbst_canon(-32767, gc) == -32767, "ends gc %d", gc);
    }
    CHECK(rbst_step(2457, 0) == 0 && rbst_step(32113, 0) == 127 && rbst_step(200, 1) == 0 && rbst_step(300, 1) == 1, "the dead zone and the rim");
    for (int gc = 0; gc < 2; gc++) for (int amp = 0; amp <= 900; amp += 150) {
        RbStick st; memset(&st, 0, sizeof st); int16_t ol[4] = {0}; RbPad po, pn; memset(&po, 0, sizeof po); pn = po;
        long co = 0, cn = 0, eo = 0, en = 0, mo = 0, mn = 0; int at[4] = {0}, to[4] = {0}; uint64_t b = 0;
        for (int f = 0; f < 200000; f++) {
            if (!rnd(25)) { int k = rnd(2) * 2; to[k] = rnd(5) ? rnd(65535) - 32767 : 0; to[k + 1] = rnd(5) ? rnd(65535) - 32767 : 0; }
            int press = !rnd(12); if (press) b ^= 1ull << rnd(8);
            RbPad p; p.buttons = b; int16_t *ax[4] = {&p.lx, &p.ly, &p.rx, &p.ry};
            for (int k = 0; k < 4; k++) { int d = to[k] - at[k]; at[k] += d > 9000 ? 9000 : d < -9000 ? -9000 : d; *ax[k] = (int16_t)(at[k] ? lim(at[k] + (amp ? rnd(2 * amp) - amp : 0)) : 0); }
            RbPad o = p, n; o.lx = old1(p.lx, &ol[0], 600); o.ly = old1(p.ly, &ol[1], 600); o.rx = old1(p.rx, &ol[2], 600); o.ry = old1(p.ry, &ol[3], 600);
            n = rbst_send(&st, p, gc, 600);
            int16_t *ao[4] = {&o.lx, &o.ly, &o.rx, &o.ry}, *an[4] = {&n.lx, &n.ly, &n.rx, &n.ry};
            for (int k = 0; k < 4; k++) {
                int t = abs(*ax[k]) <= RB_STICK_REST ? 0 : *ax[k], a = abs(rbst_step(*ao[k], gc) - rbst_step(t, gc)), c = abs(rbst_step(*an[k], gc) - rbst_step(t, gc));
                eo += a; en += c; if (a > mo) mo = a; if (c > mn) mn = c;
                CHECK(!press || c == 0, "a button changed and the stick is %d steps off (gc %d, frame %d)", c, gc, f);
            }
            co += memcmp(&o, &po, sizeof o) != 0; cn += memcmp(&n, &pn, sizeof n) != 0; po = o; pn = n;
        }
        printf("%s, tremble %3d: pads that change %6ld -> %6ld (%+.1f %%); steps off: mean %.3f -> %.3f, most %ld -> %ld\n", gc ? "GameCube" : "Pro     ", amp, co, cn, 100.0 * (cn - co) / co, eo / 8e5, en / 8e5, mo, mn);
        CHECK(cn <= co, "more changes than before (gc %d, tremble %d)", gc, amp); CHECK(en <= eo && mn <= mo, "further from the stick than before (gc %d, tremble %d)", gc, amp);
    }
    printf(fails ? "%d FAILED\n" : "ALL RB_STICK TESTS PASSED\n", fails);
    return fails != 0;
}
