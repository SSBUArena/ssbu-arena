"""How a fighter leaves the stage by itself (runtime/set_walk.h), and where the walk-off of a match that was not agreed takes it from
(runtime/rb_rollback.c rbg_pad, as it is): a set's alone, 60 s at most; any other match as Arena has it. Compiler: src_cut.py.
  python -B -m unittest tests/test_set_walk.py"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, cut, run, source  # noqa: E402

WALK = r'''
#include <stdio.h>
#include "set_walk.h"
int main(void) {   /* a line for each run of frames with the same pad, 60 a second */
    int was = 9, n = 0; uint64_t had = 9;
    for (int f = 0; f <= 60 * 60; f++) {
        uint64_t b = 77; int x = f == 60 * 60 ? 5 : set_walk(f * 1000LL / 60, &b);
        if (x != was || b != had) { if (n) printf("%d %d %d\n", was / 32767, (int)had, n); was = x; had = b; n = 0; }
        n++;
    }
    return 0;
}
'''
PAD = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "rb.h"
#include "set_walk.h"
static int g_rbg_in_match = 2, g_rbg_prep_abort = 1, g_rbg_basefix, g_rg_ready, g_rbg_noring, g_ra_off, g_ra_phase, g_rbg_pg, conduct, notices;
static long long g_rbg_ff_first, g_ff, g_rgs_next, g_rbg_lastlocal; static double clock_now = 1000, g_rbg_quit_t0 = 1000, g_rbg_pg_t0;
static double now_ms(void) { return clock_now; }
int rb_set_conduct(void) { return conduct; }
const char *rbn_hs_why(void) { return "why"; }
void menu_notice(const char *t) { if (t) { notices++; printf("said "); for (; *t; t++) putchar(*t == '\n' ? ' ' : *t); printf("\n"); } }
int rbn_fight_pending(void) { return 0; } int rbn_match_cancelled(void) { return 1; } int rbn_started(void) { return 0; } int rbn_match_number(void) { return 1; }
int rbn_local_player(void) { return 0; } void rbn_local_pad(long long f, RbPad p) {} RbPad rbn_pad(int p, long long f) { RbPad z; memset(&z, 0, sizeof z); return z; }
#define LOG(...) (printf("# "), printf(__VA_ARGS__))
%s
int main(int argc, char **argv) {
    conduct = atoi(argv[1]);
    static const int AT[] = {0, 400, 1000, 6000, 45000, 50350, 52000, 59900, 60100, 70000};
    for (int i = 0; i < 10; i++) for (int id = 0; id < 2; id++) {
        uint64_t b = 0x33; int x = 7, y = 7, rx = 7, ry = 7; clock_now = 1000 + AT[i];
        rbg_pad(id, &b, &x, &y, &rx, &ry);
        printf("%%d %%d %%x %%d %%d\n", AT[i], id, (unsigned)b, x, y);
    }
    printf("notices %%d\n", notices);
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'no clang')
class Walk(unittest.TestCase):
    def test_dash_jump_and_the_other_side(self):
        out, = run(WALK)
        runs = [tuple(map(int, line.split())) for line in out.splitlines()]
        rests = [i for i, r in enumerate(runs) if r[0] == 0]
        self.assertEqual(len(rests), 8)                                   # (4 sides of 5 s, 4 of 10)
        self.assertTrue(all(2 <= runs[i][2] <= 4 and runs[i][1] == 0 for i in rests))   # (let go: the side after it is a dash)
        self.assertEqual([runs[i + 1][0] for i in rests], [-1, 1] * 4)
        jumps = [r for r in runs if r[1]]
        self.assertTrue(all(r[1] == 4 and r[0] and 2 <= r[2] <= 4 for r in jumps))      # (X, let go between two)
        self.assertGreater(len(jumps), 80)

    def pads(self, on):
        out, = run(PAD % cut('rb_rollback.c', 'static void rbg_pad('), ((on,), {}))
        return out.splitlines()

    def test_a_sets_match(self):
        got = self.pads(1)
        at = {tuple(map(int, line.split()[:2])): line.split()[2:] for line in got if line[0].isdigit()}
        self.assertEqual(at[0, 0], ['0', '0', '0'])
        self.assertEqual([at[t, 0] for t in (1000, 6000, 45000)], [['4', '-32767', '0'], ['4', '32767', '0'], ['0', '-32767', '0']])
        self.assertEqual((at[50350, 0][0], at[52000, 0][0]), ('400', 'c1'))     # (the last resort)
        self.assertEqual(at[59900, 1], ['0', '0', '0'])
        self.assertEqual((at[60100, 0], at[70000, 1]), (['33', '7', '7'],) * 2)  # (the player's own)
        self.assertEqual(sum(line[0] == '#' for line in got), 1)

    def test_what_is_said(self):
        """In a set nothing of Arena's words for a match alone ("does not count", "no online match"); what is said is of the set."""
        said = [line for line in self.pads(1) if line.startswith('said')]
        self.assertEqual(len(said), 5)
        self.assertTrue(all('The set goes on: this game is played again.' in line for line in said))
        self.assertTrue(any('does not count' in line for line in self.pads(0)))

    def test_any_other_match_as_before(self):
        got = self.pads(0)
        at = {tuple(map(int, line.split()[:2])): line.split()[2:] for line in got if line[0].isdigit()}
        self.assertEqual([at[t, 0] for t in (0, 1000, 6000)], [['0', '-32767', '0']] * 3)
        self.assertEqual(at[60100, 0], ['33', '7', '7'])
        self.assertNotEqual(got[-1], 'notices 0')

    def test_the_silent_games_fighter(self):
        s = '\n'.join(source('rb_rollback.c'))
        self.assertIn('if (rb_set_conduct()) *lx = set_walk((long long)(now_ms() - g_rbg_pg_t0), b);', s)


if __name__ == '__main__':
    unittest.main()
