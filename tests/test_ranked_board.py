"""Ranked's leaderboard. Board: the page over the fighter select (runtime/hle_ranked_board.c) against a made-up select, lobby and clock: what
-, B, Y, L and R do, that the game gets no button while it is up, and what the page shows. Asks: when the lobby is asked and which answers are
taken (runtime/net_board.c). How it is drawn: tests/set_page_test.py (board_...); the lobby's side of the messages: its own tests.
  python -B -m unittest tests/test_ranked_board.py        (compiler: test_ranked_set.py)"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

A, B, Y, L, R, MINUS, UP, DOWN = 1, 2, 1 << 3, 1 << 6, 1 << 7, 1 << 11, 1 << 13, 1 << 15
IN, COMES, GOES = 4, 3, 5       # (the view's states)

# script: "state n" (-9: no select is up), "players n", "own n" (this player's place), "answers 0/1" (they come),
# "lists 0/1" (the lobby has a leaderboard), "sets 0/1", "set 0/1" (one is on), "black 0/1", "guide 0/1" (the tutorial is open), "home n", "hold BUTTONS MS"
# or "stick X Y MS"
# (a frame and a poll every 16 ms; the lobby answers an ask after three); a hold prints what the game got last and what is shown
HARNESS = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_types.h"
static ULONGLONG fake = 100000;
#define GetTickCount64() fake
#define os_log(...) ((void)0)
%s
static SetRanking shown;
static int up, there = 1, set_on, players = 20, own = 13, answers = 1, lists = 1, sets = 1, black, guide, home = 2, due;
static NetBoard board;
static int wanted;
int set_fighter_number_of(u64 chara) { return (int)(chara & 0xff); }
int set_room_black(void) { return black; }
int set_guide_up(void) { return 1 + guide; }
static int pick, drawn = 1;
void set_ranking_show(const SetRanking *n, int open, int at) { shown = *n; up = 1 + open; pick = at; }
int set_ranking_list(void) { return drawn; }
int set_guide_tag(void) { return 1; }
int set_ranking_there(void) { return there; }
int net_set_get(NetSet *s) { memset(s, 0, sizeof *s); s->id = 7; s->phase = set_on ? RS_STRIKE : RS_OVER; return 1; }
void net_board_page(int region, u32 first) { wanted = region; board.first = first; board.state = NET_BOARD_ASKING; due = 3; }
int net_board_get(NetBoard *b) {
    if (!lists || !sets) { memset(b, 0, sizeof *b); return sets; }
    if (due && !--due && answers) {
        u32 n = (u32)players > board.first ? (u32)players - board.first : 0;
        board.state = NET_BOARD_LISTED; board.answers++; board.players = (u32)players; board.count = n < 8 ? (int)n : 8;
        board.region = wanted ? wanted : home; board.home = home;
        for (int i = 0; i < board.count; i++) {
            board.rows[i] = (NetBoardRow){.place = board.first + (u32)i + 1, .rating = 1500, .mine = board.first + (u32)i + 1 == (u32)own, .name = "x", .fighter = i ? 0xC100990000000000ull + (u64)i : 0};
        }
        board.own = (NetBoardRow){.place = (u32)own, .name = "me", .fighter = 0xC100990000000042ull};
    } else if (!due && !answers) board.state = NET_BOARD_NO_ANSWER;
    *b = board;
    return 1;
}
int main(int argc, char **argv) {
    int state = 4;
    for (int i = 1; i < argc; i++) {
        int a = 0, b = 0;
        if (sscanf(argv[i], "state %%d", &state) == 1 || sscanf(argv[i], "players %%d", &players) == 1 || sscanf(argv[i], "own %%d", &own) == 1 ||
            sscanf(argv[i], "answers %%d", &answers) == 1 || sscanf(argv[i], "set %%d", &set_on) == 1 || sscanf(argv[i], "there %%d", &there) == 1 || sscanf(argv[i], "list %%d", &drawn) == 1 || sscanf(argv[i], "home %%d", &home) == 1 ||
            sscanf(argv[i], "lists %%d", &lists) == 1 || sscanf(argv[i], "sets %%d", &sets) == 1 || sscanf(argv[i], "black %%d", &black) == 1 || sscanf(argv[i], "guide %%d", &guide) == 1) continue;
        int b_x = 0, b_y = 0, stick = sscanf(argv[i], "stick %%d %%d %%d", &b_x, &b_y, &b) == 3;
        if (!stick && sscanf(argv[i], "hold %%d %%d", &a, &b) != 2) return 1;
        if (stick) a = 0;
        unsigned long long got = 0;
        for (int ms = 0; ms < b; ms += 16, fake += 16) {
            int x = 10000, y = 0;
            if (stick) { x = b_x; y = b_y; }
            up = 0;
            if (state != -9 && sets) ranked_board_frame(state);   /* (hle_set_guide.c: only on a lobby that plays sets) */
            got = (unsigned long long)a;
            if (!a && !stick) x = 0;
            int ours = ranked_board_pad(0, &got, &x, &y);
            if (ours ? got || x || y : got != (unsigned long long)a) return 2;   /* (the stick goes with the buttons) */
        }
        if (up == 2 && pick >= 0) printf("%%d list %%s, %%s\n", (int)got, shown.pick[pick], shown.region);
        else if (up == 2) printf("%%d page %%d/%%d: %%d rows, first %%u, fighter %%d, own %%u %%s%%s\n", (int)got, shown.page, shown.pages, shown.count, shown.rows[0].place,
                            shown.count > 1 ? shown.rows[1].number : -1, shown.own.place, shown.say, shown.region);
        else printf("%%d %%s\n", (int)got, up ? "tag" : "-");
    }
    return 0;
}
'''


class Versions(unittest.TestCase):
    def test_each_picture_has_a_range_of_its_own(self):
        """The overlay keeps one texture and makes it again only when the number changes (ovl_arena.c)."""
        found = {}
        for f in sorted((ROOT / 'runtime').glob('gpu_set*.[ch]')):
            for name, at in re.findall(r'#define (\w+_VERSION) (0x[0-9A-Fa-f]+)u', f.read_text(encoding='utf-8')):
                found[name] = int(at, 16) >> 20
        self.assertGreaterEqual(len(found), 5, found)
        self.assertEqual(len(set(found.values())), len(found), {n: hex(v << 20) for n, v in found.items()})


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Board(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.dir.cleanup)
        code = (ROOT / 'runtime/hle_ranked_board.c').read_text(encoding='utf-8').replace('#include "os_port.h"\n', '')
        cls.exe = build(cls.dir.name, 'board', HARNESS % code)

    def run_it(self, *script):
        r = subprocess.run([self.exe, *script], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, script)
        return r.stdout.split('\n')[:-1]

    def test_nothing_of_it(self):
        """Without sets, on a lobby without a leaderboard, and while the game goes to black: no tag, and - is the game's."""
        for without in ('sets 0', 'lists 0', 'black 1'):
            self.assertEqual(self.run_it(without, 'hold 0 200', f'hold {MINUS} 100'), ['0 -', f'{MINUS} -'], without)

    def test_not_over_the_tutorial(self):
        got = self.run_it('hold 0 200', 'guide 1', f'hold {MINUS} 100', 'hold 0 32', 'guide 0', f'hold {MINUS} 100')
        self.assertEqual([g.split()[1] for g in got], ['tag', 'tag', 'tag', 'page'])

    def test_open_turn_close(self):
        first = 'page 1/3: 8 rows, first 1, fighter 1, own 13 North America East'
        second = 'page 2/3: 8 rows, first 9, fighter 1, own 0 North America East'    # (the own row is on it)
        third = 'page 3/3: 4 rows, first 17, fighter 1, own 13 North America East'
        got = self.run_it('hold 0 200', f'hold {A} 32', 'hold 0 32', f'hold {MINUS} 32', 'hold 0 200', f'hold {A} 32', f'hold {L} 32', 'hold 0 100',
                          f'hold {R} 100', 'hold 0 32', f'hold {R} 100', 'hold 0 32', f'hold {R} 100', 'hold 0 32', f'hold {L} 100', 'hold 0 32',
                          f'hold {B} 100', 'hold 0 32', f'hold {B} 32')
        self.assertEqual(got, ['0 tag', f'{A} tag', '0 tag', '0 ' + first, '0 ' + first, '0 ' + first, '0 ' + first, '0 ' + first,
                               '0 ' + second, '0 ' + second, '0 ' + third, '0 ' + third, '0 ' + third, '0 ' + third, '0 ' + second, '0 ' + second,
                               '0 tag', '0 tag', f'{B} tag'])       # (the B that closed it is not the game's; the next one is)

    def test_stick_and_pad(self):
        """right and down go on, left and up go back: one page a push"""
        go = ['hold 0 200', f'hold {MINUS} 32', 'hold 0 200']
        for on, back in (('stick 30000 0 100', 'stick -30000 0 100'), ('stick 0 -30000 100', 'stick 0 30000 100'),
                         (f'hold {1 << 14} 100', f'hold {1 << 12} 100'), (f'hold {1 << 15} 100', f'hold {1 << 13} 100')):
            got = self.run_it(*go, on, 'hold 0 100', on, 'hold 0 100', back, 'hold 0 100')
            self.assertEqual([g.split()[2][:3] for g in got[3:]], ['2/3', '2/3', '3/3', '3/3', '2/3', '2/3'], on)

    def test_held(self):
        """held: on and on after a moment, to the last page and no further"""
        go = ['players 202', 'hold 0 200', f'hold {MINUS} 32', 'hold 0 200']
        page = lambda *more: int(self.run_it(*go, *more)[-1].split()[2].split('/')[0])
        self.assertEqual(page(f'hold {R} 380'), 2)
        self.assertIn(page(f'hold {R} 1400'), range(10, 14))
        self.assertEqual(page(f'hold {R} 6000'), 26)
        self.assertEqual(page(f'hold {R} 6000', 'hold 0 50', f'hold {L} 6000'), 1)

    def test_minus_closes_it_too(self):
        got = self.run_it('hold 0 200', f'hold {MINUS} 400', 'hold 0 32', f'hold {MINUS} 100')
        self.assertEqual([g.split()[1] for g in got], ['tag', 'page', 'page', 'tag'])   # (held: not again and again)

    def test_goes_with_the_select(self):
        for change in (f'state {GOES}', 'state -9', 'set 1', 'black 1'):
            got = self.run_it('hold 0 200', f'hold {MINUS} 32', 'hold 0 200', change, f'hold {A} 400', 'hold 0 32', f'hold {A} 32')
            self.assertEqual(got[-3:], ['0 -', '0 -', f'{A} -'], change)

    def test_regions(self):
        """The player's region first (here North America East, the lobby's own), Y the next one's first page where the list can't be drawn; the page is the first again."""
        turn = [f'hold {Y} 100', 'hold 0 100']
        got = self.run_it('list -1', 'hold 0 200', f'hold {MINUS} 32', 'hold 0 200', f'hold {R} 100', 'hold 0 100', *turn, *turn, *turn)
        self.assertEqual([g.split(' ', 1)[1] for g in got[2::2]],
                         ['page 1/3: 8 rows, first 1, fighter 1, own 13 North America East', 'page 2/3: 8 rows, first 9, fighter 1, own 0 North America East']
                         + [f'page 1/3: 8 rows, first 1, fighter 1, own 13 {r}' for r in ('South America', 'Europe', 'North America East')])
        self.assertTrue(self.run_it('players 0', 'own 0', 'hold 0 200', f'hold {MINUS} 32')[-1].endswith('played in this region yetNorth America East'))

    def test_the_list_of_regions(self):
        go = ['hold 0 200', f'hold {MINUS} 32', 'hold 0 200', f'hold {R} 100', 'hold 0 100']

        def press(*keys):
            return [x for k in keys for x in (f'hold {k} 100', 'hold 0 100')]

        def page(region, n=1):
            return f'0 page {n}/3: 8 rows, first {n * 8 - 7}, fighter 1, own {13 if n != 2 else 0} {region}'
        at = '0 list %s, North America East'
        got = self.run_it(*go, *press(Y, DOWN, DOWN, UP, UP, DOWN, A))
        self.assertEqual(got[8::2], [at % r for r in ('South America', 'Europe', 'South America', 'North America East', 'South America')] + [page('South America')])
        self.assertEqual(got[6], at % 'North America East')      # (the one shown is under the cursor)
        self.assertTrue(all(g.startswith('0 ') for g in got[5:]))  # (the game gets nothing)
        for leave in (B, Y, A):                                   # (left, or the same one picked: the page as it was, not closed)
            self.assertEqual(self.run_it(*go, *press(Y, *([DOWN] if leave != A else []), leave))[-1], page('North America East', 2))
        self.assertEqual(self.run_it(*go, *press(Y), 'stick 0 -30000 100', 'hold 0 100', *press(A))[-1], page('South America'))
        self.assertEqual(self.run_it(*go, *press(Y), f'hold {DOWN} 900', 'hold 0 32')[-1], at % 'South America')   # (held: once)
        self.assertEqual(self.run_it(*go, *press(Y, B, B))[-1], '0 tag')                                        # (then B is the page's again)
        self.assertEqual(self.run_it(*go, 'list 0', *press(Y, DOWN, A), 'list 1', 'hold 0 32')[-1], at % 'North America East')   # (not drawn yet: not picked blindly)
        self.assertEqual(self.run_it(*go, 'list 0', *press(Y), 'list -1', 'hold 0 32')[-1], page('North America East', 2))       # (it can't be drawn after all)

    def test_not_while_it_comes_or_is_not_drawn(self):
        self.assertEqual(self.run_it(f'state {COMES}', 'hold 0 100', f'hold {MINUS} 32'), ['0 -', f'{MINUS} -'])
        self.assertEqual(self.run_it('there 0', 'hold 0 100', f'hold {MINUS} 32'), ['0 tag', f'{MINUS} tag'])

    def test_said(self):
        self.assertTrue(self.run_it('players 0', 'own 0', 'hold 0 200', f'hold {MINUS} 32')[-1].endswith('0 rows, first 0, fighter -1, own 0 No Ranked sets played in this region yetNorth America East'))
        got = self.run_it('hold 0 200', f'hold {MINUS} 32', 'hold 0 200', 'answers 0', f'hold {R} 100', 'hold 0 32')   # (it went quiet)
        self.assertTrue(got[-1].endswith("The server didn't answerNorth America East"), got)

    def test_the_list_gets_shorter(self):
        got = self.run_it('hold 0 200', f'hold {MINUS} 32', 'hold 0 200', f'hold {R} 100', 'hold 0 32', 'players 5', f'hold {R} 100', 'hold 0 200')
        self.assertIn('page 1/1: 5 rows, first 1', got[-1])


# script: "look MS" (the page is read, and the client thread runs, each 50 ms), "idle MS", "page REGION FIRST", "again 0/1" (a WELCOME), "sets 0/1",
# "answer HEX" (a BOARD_ROWS); each ask is printed as "at MS: region first", and a look at its end what is known
ASKS = r"""
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_types.h"
static ULONGLONG fake = 100000;
#define GetTickCount64() fake
%s
static int sets = 1;
int net_sets_on(void) { return sets; }
void net_name_read(char *out, const u8 *p) { memcpy(out, p, 32); out[32] = 0; }
static void sent(const u8 *p, int n) { printf("at %%d: %%d %%d%%s\n", (int)(fake - 100000), p[0], p[1] << 24 | p[2] << 16 | p[3] << 8 | p[4], n == 5 ? "" : " ?"); }
int main(int argc, char **argv) {
    net_board_lobby(0, sent);
    for (int i = 1; i < argc; i++) {
        int a, b, look = !strncmp(argv[i], "look", 4);
        if (sscanf(argv[i], "page %%d %%d", &a, &b) == 2) net_board_page(a, (u32)b);
        else if (sscanf(argv[i], "again %%d", &a) == 1) net_board_lobby(a, sent);
        else if (sscanf(argv[i], "sets %%d", &sets) == 1) ;
        else if (!strncmp(argv[i], "answer ", 7)) {
            u8 p[1024]; int n = 0;
            for (const char *h = argv[i] + 7; h[0] && h[1]; h += 2) { char x[3] = {h[0], h[1], 0}; p[n++] = (u8)strtoul(x, NULL, 16); }
            u8 *exact = malloc((size_t)n + 1); memcpy(exact, p, (size_t)n);
            net_board_answer(exact, n); free(exact);
        } else if (sscanf(argv[i], look ? "look %%d" : "idle %%d", &a) == 1) {
            NetBoard n; int on = 0;
            for (int ms = 0; ms < a; ms += 50, fake += 50) { if (look) on = net_board_get(&n); net_board_tick(fake); }
            if (look) {
                static const char *const say[] = {"asking", "listed", "no answer"};
                printf("%%s %%d: %%u of %%d (%%d), from %%u of %%u, %%d", on ? say[n.state] : "off", (int)n.answers, n.rows[0].place, n.region, n.home, n.first, n.players, n.count);
                if (n.count) printf(" %%s %%u %%u-%%u %%d %%llx", n.rows[0].name, n.rows[0].rating, n.rows[0].won, n.rows[0].lost, n.rows[0].mine, (unsigned long long)n.rows[0].fighter);
                printf(n.own.place ? " own %%u %%s\n" : "\n", n.own.place, n.own.name);
            }
        } else return 1;
    }
    return 0;
}
"""
MARIO = 0xC100000000000001


def rows(region, home, first, players, *places, own=0):
    """A BOARD_ROWS, as tools/nex/arena.py of the lobby makes it."""
    def row(place):
        return struct.pack('>IIIIBQ32s', place, 1600 - place, 9, 4, place == own, MARIO, b'P%d' % place)
    return 'answer ' + (struct.pack('>BBIIBB', region, home, first, players, len(places), own > 0) + b''.join(map(row, places)) + (row(own) if own else b'')).hex()


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Asks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.dir.cleanup)
        cls.exe = build(cls.dir.name, 'asks', ASKS % (ROOT / 'runtime/net_board.c').read_text(encoding='utf-8'))

    def run_it(self, *script):
        r = subprocess.run([self.exe, *script], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.split('\n')[:-1]

    def test_a_page(self):
        """The lobby's own list, its rows read right; asked for again every 10 s, and not while nobody looks."""
        got = self.run_it('idle 5000', 'look 100', rows(3, 3, 0, 11, 1, 2, own=11), 'look 10500', rows(3, 3, 0, 11, 1, 2, own=11), 'idle 20000', 'look 50')
        self.assertEqual(got, ['at 5000: 0 0', 'asking 0: 0 of 0 (0), from 0 of 0, 0', 'at 15000: 0 0',
                               'listed 1: 1 of 3 (3), from 0 of 11, 2 P1 1599 9-4 0 c100000000000001 own 11 P11', 'at 35600: 0 0',
                               'listed 2: 1 of 3 (3), from 0 of 11, 2 P1 1599 9-4 0 c100000000000001 own 11 P11'])

    def test_no_answer(self):
        """Again after 2 s, said after 3; a lobby that never answered is asked three times and then every 30 s, until another one."""
        got = self.run_it('look 2500', 'look 1000', 'look 40000', 'again 1', 'look 1000', 'again 0', 'look 50')
        self.assertEqual([g for g in got if g[:2] == 'at'], [f'at {t}: 0 0' for t in (0, 2000, 4000, 34000, 44500)])
        self.assertEqual([g.split(':')[0] for g in got if g[:2] != 'at'], ['asking 0', 'no answer 0', 'no answer 0', 'no answer 0', 'asking 0'])

    def test_another_page(self):
        """Asked at once; what comes late for the page or the region before is not taken."""
        got = self.run_it('look 100', rows(1, 1, 0, 20, 1), 'page 0 8', 'look 100', rows(1, 1, 0, 20, 1), 'look 50', rows(1, 1, 8, 20, 9), 'look 50',
                          'page 3 0', 'look 50', rows(1, 1, 0, 20, 1), 'look 50', rows(3, 1, 0, 0), 'look 50')
        self.assertEqual([g for g in got if g[:2] == 'at'], ['at 0: 0 0', 'at 100: 0 8', 'at 300: 3 0'])
        self.assertEqual([g.split(',')[0] for g in got if g[:2] != 'at'],
                         ['asking 0: 0 of 0 (0)', 'asking 1: 1 of 1 (1)', 'asking 1: 1 of 1 (1)', 'listed 2: 9 of 1 (1)',
                          'asking 2: 9 of 1 (1)', 'asking 2: 9 of 1 (1)', 'listed 3: 0 of 3 (1)'])

    def test_bad_ones(self):
        """Cut short, too many rows, a region there is not: nothing of it."""
        good = rows(1, 1, 0, 20, 1, 2, own=9)
        for bad in (good[:-2], good[:7 + 2 * 11], rows(1, 1, 0, 20, *range(1, 10)), rows(0, 1, 0, 20, 1), rows(4, 1, 0, 20, 1), rows(1, 0, 0, 20, 1)):
            self.assertEqual(self.run_it('look 100', bad, 'look 50')[-1], 'asking 0: 0 of 0 (0), from 0 of 0, 0', bad)

    def test_without_sets(self):
        self.assertEqual(self.run_it('sets 0', 'look 5000', rows(1, 1, 0, 1, 1), 'look 50'), ['off 0: 0 of 0 (0), from 0 of 0, 0'] * 2)


if __name__ == '__main__':
    unittest.main()
