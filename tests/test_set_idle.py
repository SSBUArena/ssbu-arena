"""How long a player of a set's fight stood still (runtime/set_idle.h), and how it is taken from the rollback's input queues
and the fighters' lines of the checksums (runtime/rb_net.c rbn_set_idle, rbn_hash_add, rbn_line_player and rbn_pass_hash with
rb_input.c, all as they are). No game. Compiler: src_cut.py.
  python -B -m unittest tests/test_set_idle.py"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, cut, run  # noqa: E402

RULE = r'''
#include <stdio.h>
#include "set_idle.h"
static SetIdle s;
static void play(int frames, int a, int b) {   /* a, b: 0 does nothing, else an input that changes every so many frames */
    static uint32_t ka, kb;
    for (int f = 0; f < frames; f++) { if (a && f % a == 0) ka ^= 1; if (b && f % b == 0) kb ^= 2; si_frame(&s, ka, kb, 3); }
    printf("%d %d\n", si_seconds(&s, 0), si_seconds(&s, 1));
}
int main(void) {
    si_begin(&s);
    play(60 * 20, 30, 0);                    /* one plays, the other stands: 20 s */
    play(60 * 15, 30, 0);                    /* 35 s */
    play(60, 30, 7);                         /* it moves: from 0 */
    play(60 * 60, 0, 0);                     /* both rest: the time stands just under 10 s */
    play(60 * 20, 60 * 5, 0);                /* one is back: the other's goes on */
    si_begin(&s);
    play(60 * 40, 60 * 15, 0);               /* who waits taps now and then: ten seconds after each count */
    /* trembling, and what is held for good, is no input; the other side is one */
    printf("%d %d %d %d\n", si_key(0, 900, -900, 0, 0) == si_key(0, 0, 0, 0, 0), si_key(0, 32767, 0, 0, 0) == si_key(0, 20000, 100, 0, 0),
           si_key(0, 32767, 0, 0, 0) == si_key(0, -32767, 0, 0, 0), si_key(1u << 18, 0, 0, 0, 0) == si_key(0, 0, 0, 0, 0));
    return 0;
}
'''
STATES = r'''
#include <stdio.h>
#include <stdlib.h>
#include "set_idle.h"
static uint8_t was[8][40], now[8][40]; static int nwas, n; static float t;
static void frame(void) { memcpy(was, now, sizeof now); nwas = n; n = 0; t += 1; }
static void line(int who, int st, float mf, float x) {
    uint64_t mot = 77; float y = 0; memset(now[n], 0, 40);
    memcpy(now[n], &who, 4); memcpy(now[n] + 4, &st, 4); memcpy(now[n] + 8, &mot, 8); memcpy(now[n] + 16, &mf, 4); memcpy(now[n] + 20, &x, 4); memcpy(now[n] + 24, &y, 4); n++;
}
static int can(int p) { return si_can_act((const uint8_t (*)[40])now, n, (const uint8_t (*)[40])was, nwas, p); }
static int seconds(int st, int s) {   /* player 2 does nothing: 5 s standing, s seconds in st, 5 s standing; player 1 plays */
    SetIdle i; si_begin(&i); n = 0;
    for (int f = 0; f < 60 * (10 + s); f++) {
        frame(); line(0, 0, t, 0); line(1, f < 300 || f >= 300 + 60 * s ? 0 : st, t, 9);
        si_frame(&i, f / 20 & 1, 0, can(0) | can(1) << 1);
    }
    return si_seconds(&i, 1);
}
int main(int argc, char **argv) {
    for (int a = 1; a < argc; a++) printf("%d ", seconds(atoi(argv[a]), 20));
    printf("\n");
    frame(); line(0, 0, 5, 0); line(1, 0, 5, 9); printf("%d%d ", can(0), can(1));      /* both stand */
    frame(); line(0, 0, 6, 0); line(1, 0, 5, 9); printf("%d%d ", can(0), can(1));      /* player 2 is held by the game */
    frame(); line(0, 28, 6, 0); printf("%d%d ", can(0), can(1));                       /* a shield; no line of player 2 */
    frame(); line(0, 28, 6, 0); line(1, 0, 8, 9); printf("%d%d ", can(0), can(1));     /* a shield whose motion rests */
    frame(); line(-1, 0, 9, 0); line(-1, 0, 9, 9); printf("%d%d ", can(0), can(1));    /* lines that do not say whose they are */
    frame(); line(0, 0, 1, 0); line(0, 0, 1, 3); line(1, 0, 1, 9); line(1, 470, 1, 9); line(1, 470, 1, 9); printf("%d%d ", can(0), can(1));   /* two climbers; two that wait outside */
    frame(); line(0, 0, 2, 0); line(0, 73, 2, 3); line(1, 0, 2, 9); printf("%d%d ", can(0), can(1));      /* the second climber is hit */
    frame(); line(0, 0, 3, 0); line(0, 181, 3, 3); line(1, 181, 3, 9); printf("%d%d\n", can(0), can(1));  /* it is out; player 2 is */
    /* who leads waits 40 s, moves a little, waits 40 s more; then an opponent who never gives up a minute of it */
    SetIdle i; si_begin(&i); int most = 0;
    for (int f = 0; f < 60 * 80; f++) { si_frame(&i, f / 20 & 1, f >= 60 * 40, 3); if (si_seconds(&i, 1) > most) most = si_seconds(&i, 1); }
    printf("%d %d", most, si_seconds(&i, 1));
    for (int f = 0; f < 60 * 21; f++) si_frame(&i, f / 20 & 1, 1, 3);
    printf(" %d\n", si_seconds(&i, 1));
    return 0;
}
'''
QUEUES = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "rb_input.c"
#include "set_idle.h"
#define HR 512
#define HR2 512
#define UL 8
static int g_side, g_on = 1, g_started = 1, g_loop, g_match_n = 1; static long long g_f0, g_hfinal_upto; static int mine, theirs;
static uint64_t g_hash[HR], g_hacc, g_hlines; static long long g_hframe[HR];
static RbPad g_acc_pad[2], g_upad[HR2][2]; static int g_acc_n[2], g_acc_var[2], g_un[HR2][2], g_uvar[HR2][2], g_unl[HR2], g_lacc_n;
static uint8_t g_ulines[HR2][UL][40], g_lacc[UL][40];
void net_set_idle(int m, int t) { mine = m; theirs = t; }
void rv_pass(long long f) {}
static uint64_t hash_pads(uint64_t h) { return h; }
#define g_local g_side
CUTS
static int hit = 0;
static void pass(int f, int wrong) {   /* player 2 is hit in seconds 10 to 14 (hit); a pass on a guess has it hit always */
    for (int p = 0; p < 2; p++) {
        struct { int k, st; uint64_t mot; float mf, x, y, dmg; uint64_t rh; } l = {-1, p && (wrong || (hit && f > 600 && f <= 840)) ? 73 : 0, 7, (float)f, (float)p, 0, 0, 0};
        rbn_hash_add(&l, sizeof l); rbn_line_player(p);
    }
    rbn_pass_hash(f);
}
int main(int argc, char **argv) {   /* player 1's game (its own pad 0), or player 2's, the other one's pads LATE frames late, in lumps */
    int me = atoi(argv[1]), late = atoi(argv[2]); RbPad pad[2]; memset(pad, 0, sizeof pad); hit = atoi(argv[3]);
    g_side = me; rb_input_reset(2, me, 3); rbn_pass_hash(0);
    for (int f = 1; f <= 60 * 33; f++) {
        for (int p = 0; p < 2; p++) { pad[p].buttons = p == 0 ? (f + 3) / 20 & 1 : f + 3 < 100 ? f & 1 : 0; pad[p].lx = (int16_t)(p ? f % 900 : 0); }
        rb_input_local(f, pad[me]);
        int had = rb_input_remote_latest(1 - me);
        pass(f, had < f);
        if (f % 7 == 0) for (int g = had + 1; g <= f + 3 - late; g++) {
            RbPad r; memset(&r, 0, sizeof r); if (g > 3) { r.buttons = me == 1 ? g / 20 & 1 : g < 100 ? (g - 3) & 1 : 0; r.lx = (int16_t)(me ? 0 : (g - 3) % 900); }
            rb_input_remote_put(1 - me, g, r); }
        rb_input_get(1 - me, f, NULL);
        if (rb_input_remote_latest(1 - me) > had) for (int g = had + 1; g <= f; g++) pass(g, 0);      /* rolled back */
        g_hfinal_upto = rb_input_remote_latest(1 - me) < f ? rb_input_remote_latest(1 - me) : f;
        rbn_set_idle(f);
    }
    printf("%d %d", mine, theirs);
    g_match_n++; g_f0 = 60 * 33; rbn_set_idle(60 * 33);
    printf(" %d %d\n", mine, theirs);
    return 0;
}
'''
CUTS = 'void rbn_hash_add(', 'void rbn_line_player(', 'void rbn_pass_hash(', 'void rbn_set_idle('
# (name, the game's number, is it time in which the player could act)
KINDS = (('standing', 0, 1), ('walking', 1, 1), ('falling', 14, 1), ('crouching', 18, 1), ('a shield', 28, 1), ('a jab held', 40, 1),
         ('a smash attack held', 46, 1), ('hanging on the edge', 119, 1), ('at the brink', 127, 1), ('a special', 476, 1),
         ('shield stun', 30, 0), ('grabbed', 65, 0), ('held', 66, 0), ('hit in the grab', 67, 0), ('thrown', 70, 0), ('hit', 71, 0),
         ('hit in the air', 72, 0), ('flying', 73, 0), ('tumbling', 79, 0), ('down', 80, 0), ('shield broken', 92, 0), ('dizzy', 95, 0),
         ('sung to sleep', 99, 0), ('asleep', 420, 0), ('asleep 2', 424, 0), ('bound', 102, 0), ('out', 181, 0), ('coming back', 182, 0),
         ('on the platform', 183, 0), ('buried', 200, 0), ('buried 2', 201, 0), ('frozen', 203, 0), ('swallowed', 230, 0),
         ('in an egg', 244, 0), ('target of a Final Smash', 344, 0), ('stabbed', 371, 0), ('outside', 470, 0), ('the entrance', 473, 0),
         ('won', 474, 0), ('a Final Smash', 480, 0), ("a fighter's own", 481, 0), ("a fighter's own 2", 530, 0), ('none', -1, 0))


@unittest.skipUnless(HAVE, 'no clang')
class Idle(unittest.TestCase):
    def test_the_time(self):
        out, = run(RULE)
        self.assertEqual(out.splitlines(), ['0 20', '0 35', '0 0', '10 9', '0 29', '0 29', '1 1 0 1'])

    def test_only_while_it_could_act(self):
        """20 s in each state between twice 5 s of standing; whose line it is, a motion that rests, second fighters; and who leads and waits."""
        kinds, frames, leader = run(STATES, (tuple(k[1] for k in KINDS), {}))[0].splitlines()
        for (name, _, acts), got in zip(KINDS, kinds.split(), strict=True):
            with self.subTest(name):
                self.assertIn(int(got), (30, 29) if acts else (10, 9))
        self.assertEqual(frames, '11 10 10 11 00 11 01 10')
        self.assertEqual(leader, '40 39 60')                     # (never at 45, where the lobby warns; at 60 only after a minute without an input)

    def test_both_games_count_the_same(self):
        code = QUEUES.replace('CUTS', ''.join(cut('rb_net.c', c) for c in CUTS))
        for hit, still in ((0, 31), (1, 27)):
            with self.subTest(hit=hit):
                a, b = (o.splitlines()[-1] for o in run(code, ((0, 3, hit), {}), ((1, 9, hit), {})))
                self.assertEqual(a, f'0 {still} 0 0')            # (its own first, then the other's; another match begins at 0)
                self.assertEqual(b, f'{still} 0 0 0')


if __name__ == '__main__':
    unittest.main()
