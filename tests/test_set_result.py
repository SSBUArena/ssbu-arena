"""Ranked sets: what a set's game says to the lobby at its end (online_elo.c's own code around a made-up match), and the pure parts of it
(test_set_result.c). No game, no lobby. Compiler as src_cut.py."""
import os
import shlex
import unittest

import src_cut

FLAGS = ('-O1', *shlex.split(os.environ.get('RECOMP_TEST_FLAGS', ''), posix=False))
STUBS = r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <windows.h>
#include "online_elo_panel.h"
#include "hle_set_select.h"
typedef struct { uint64_t x[32]; } Ctx;
#define GA(a) mem(a)
static uint8_t block[0x2000]; static uint64_t mem(uint64_t a) { return (uint64_t)(uintptr_t)block; }
static void wr32(uint64_t a, uint32_t v) { *(uint32_t *)(uintptr_t)a = v; }
int rbn_online_rb(void) { return 1; } int online_rb_on(void) { return 1; }
static uint32_t mid; static int me, sets, dk, dmg[2]; static SetMatch m;
uint32_t rbn_match_id(void) { return mid; } int rbn_local_player(void) { return me; }
void rbn_result_info(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, int *e, uint64_t ch[2], uint64_t *s) { *a = *b = *c = *d = 7; *e = 0; *s = 0; }
int ranked_sets_on(void) { return sets; }
int set_match(SetMatch *o) { if (!m.on) return 0; if (o) *o = m; return 1; }
int rbn_clock_damage(int d[2]) { d[0] = dmg[0]; d[1] = dmg[1]; return dk; }
int ranked_rule_last(uint32_t *h, uint8_t *f) { return 0; } static int oe_rule_hash_on(void) { return 0; }
uint32_t rbn_prep_info(uint32_t i, const char **t) { return 0; } uint32_t rbn_prep_diff(const char **t) { return 0; }
uint64_t online_mastery_canon_chara(uint64_t c) { return c == 0xC100000000000022ull ? 0xC100000000000020ull : c; }
void online_mastery_fake_end(void) {} void r1_wrote(uint64_t a, uint64_t b) {}
void menu_popup(const char *t, const char *x) {}
static uint8_t rec[2][0x200]; static uint64_t entry[2][64], impl[8], impl_p, mgr;
void set_flow_end(int won, int left) { fprintf(stderr, "FLOW %u won %d left %d\n", (unsigned)mid, won, left); }
uint64_t hook_address(const char *n) { return (uint64_t)(uintptr_t)&mgr; }
void net_ranked_result(const uint8_t *b, int n, uint64_t gid) {
    fprintf(stderr, "RESULT %x side %d winner %d end %d stocks %d %d damage %d %d fighters %x %x\n", (unsigned)gid, b[9], b[10], b[11], b[12], b[13],
            b[14] << 8 | b[15], b[16] << 8 | b[17], b[43], b[51]); }
'''
MAIN = r'''
static void fight(uint32_t id, int s0, int s1, int f0, int f1, long long frames) {
    mid = id;
    *(uint32_t *)(rec[0] + 0xd8) = 3; *(uint32_t *)(rec[1] + 0xd8) = 3;
    *(uint64_t *)(block + 0x580) = f0 ? 0xC100000000000000ull | f0 : 0; *(uint64_t *)(block + 0x580 + 0x260) = f1 ? 0xC100000000000000ull | f1 : 0;
    online_elo_sample(10);
    *(uint32_t *)(rec[0] + 0xd8) = s0; *(uint32_t *)(rec[1] + 0xd8) = s1;
    m.on = 0;                                          /* (the lobby has gone on) */
    online_elo_fight_end(frames);
}
static void game(int stocks, int seconds) { m.on = sets; m.id = 5; m.stocks = stocks; m.seconds = seconds; }
int main(int argc, char **argv) {
    setvbuf(stderr, NULL, _IONBF, 0);
    mgr = (uint64_t)(uintptr_t)&impl_p; impl_p = (uint64_t)(uintptr_t)impl;
    for (int i = 0; i < 2; i++) { impl[4 + i] = (uint64_t)(uintptr_t)entry[i]; entry[i][(0xf0 + 8) / 8] = (uint64_t)(uintptr_t)rec[i]; }
    sets = argv[1][0] == '1'; dk = 1; dmg[0] = 45; dmg[1] = 120;
    game(3, 420); fight(1, 2, 2, 0x20, 0x30, 25200);   /* a tie at 7:00 */
    game(1, 180); fight(2, 1, 1, 0x22, 0x30, 10800);   /* 3:00, a form of the same fighter */
    dk = 0; game(1, 180); fight(3, 1, 1, 0x20, 0x30, 10800);
    dk = 1; game(3, 420); fight(4, 2, 1, 0x20, 0x30, 25200);
    me = 1; game(3, 420); fight(5, 0, 2, 0, 0x20, 9000);   /* the sides changed, the other's fighter not read */
    game(3, 420); fight(6, 2, 0, 0x31, 0x20, 9000);    /* another fighter: said as it is */
    fprintf(stderr, "sides %d %d\n", online_elo_side_of(OE_TAG | 1), online_elo_side_of(OE_TAG | 6));
    ExitProcess(0);
}
'''


@unittest.skipUnless(src_cut.HAVE, 'Windows, with clang')
class Result(unittest.TestCase):
    def test_pure(self):
        code = (src_cut.ROOT / 'tests/test_set_result.c').read_text(encoding='utf-8').replace('../runtime/', '')
        self.assertIn('test_set_result: ok', src_cut.run(code, flags=FLAGS)[0])

    def results(self, on, what=('RESULT', 'sides')):
        code = (STUBS + src_cut.region('online_elo.c', '#define OE_TAG', '/* ---------------------------------------------------------------- phase 1: the notice')
                + src_cut.cut('online_elo.c', 'int online_elo_side_of') + MAIN).replace('fprintf(stderr, ', 'printf(').replace('setvbuf(stderr', 'setvbuf(stdout')
        return [x for x in src_cut.run(code, ((on,), {}), flags=FLAGS)[0].splitlines() if x.startswith(what)]

    def test_a_set(self):
        """A tie is said at once with both players' damage, by this game's own time limit; the fighters are the set's."""
        self.assertEqual(self.results(1), [
            'RESULT 1 side 0 winner 255 end 2 stocks 2 2 damage 45 120 fighters 20 30',
            'RESULT 2 side 0 winner 255 end 2 stocks 1 1 damage 45 120 fighters 20 30',
            'RESULT 3 side 0 winner 255 end 2 stocks 1 1 damage 0 0 fighters 20 30',
            'RESULT 4 side 0 winner 0 end 2 stocks 2 1 damage 45 120 fighters 20 30',
            'RESULT 5 side 1 winner 1 end 1 stocks 0 2 damage 0 0 fighters 30 20',
            'RESULT 6 side 1 winner 0 end 1 stocks 2 0 damage 0 0 fighters 31 20',
            'sides 0 1'])

    def test_what_follows(self):
        """set_flow.c hears once of each game of a set who won it, a tie by the damage as the lobby has it; and nothing of other matches."""
        self.assertEqual(self.results(1, 'FLOW'), [f'FLOW {i} won {won} left 0' for i, won in enumerate((1, 1, -1, 1, 1, 0), 1)])
        self.assertEqual(self.results(0, 'FLOW'), [])

    def test_off(self):
        """Without the switch: a tie waits, 3:00 is no time limit, no damage, a fighter that was not read stays so."""
        self.assertEqual(self.results(0), [
            'RESULT 2 side 0 winner 255 end 4 stocks 1 1 damage 0 0 fighters 20 30',
            'RESULT 3 side 0 winner 255 end 4 stocks 1 1 damage 0 0 fighters 20 30',
            'RESULT 4 side 0 winner 0 end 2 stocks 2 1 damage 0 0 fighters 20 30',
            'RESULT 5 side 1 winner 1 end 1 stocks 0 2 damage 0 0 fighters 0 20',
            'RESULT 6 side 1 winner 0 end 1 stocks 2 0 damage 0 0 fighters 31 20',
            'sides 1 1'])


if __name__ == '__main__':
    unittest.main()
