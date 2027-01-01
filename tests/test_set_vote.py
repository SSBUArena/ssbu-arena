"""A Ranked set's menu on + and the vote to cancel the set (runtime/hle_set_vote.c), against a made-up set and clock: what a press asks of
the lobby's side, what the game is given of the pad, and what the page and the plate say.
  python -B -m unittest tests/test_set_vote.py        (compiler: test_ranked_set.py)"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

A, B, PLUS, MINUS, LEFT, UP, RIGHT, DOWN = 1, 2, 1 << 10, 1 << 11, 1 << 12, 1 << 13, 1 << 14, 1 << 15
YOURS, THEIRS = 1, 2
AGREED, DECLINED, NO_ANSWER = 1, 2, 3

# script: "page 0/1", "vote v left end may", "name x", "over", "hold BUTTONS MS" (a poll every 16 ms): the hold prints the
# buttons the game got last and what was sent; "look" prints the page's or the plate's words
HARNESS = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "os_types.h"
#define os_log(...) fprintf(stderr, __VA_ARGS__)
static ULONGLONG fake = 100000;
#define GetTickCount64() fake
%s
static NetSet set = {.id = 7, .phase = RS_STRIKE, .game = 1, .name = "Bravo", .may_ask = 1};
static int sent = -1, rules = 1, fight = 1, quits, me;
static int lobby = 1;
int net_sets_on(void) { return lobby; }
int net_set_rules_on(void) { return rules; }
int net_set_get(NetSet *s) { *s = set; return 1; }
int net_set_cancel(int yes) { sent = yes; return 1; }
void net_set_quit(void) { quits++; set.quitting = 1; }
int set_in_fight(void) { return fight; }
static int versus;
int set_versus_takes(void) { return versus; }
int rbn_rtt_ms(void) { return 48; }
int rbn_local_player(void) { return me; }
u64 set_fighter_had(int *colour) { *colour = 1; return 10; }
u64 set_fighter_theirs(int *colour) { *colour = 2; return 20; }
int set_fighter_number_of(u64 chara) { return (int)chara; }
static char heard[64];
void set_menu_sound(int which) { if (strlen(heard) < 60) strncat(heard, &"OMPBN"[which], 1); }
int main(int argc, char **argv) {
    int page = 0, ask = 0, sel = 0, key = 0, secs = 24, open = 0, share = 0;
    char hint[48] = "", notice[64] = "";
    for (int i = 1; i < argc; i++) {
        int a = 0, b = 0, c = 0, d = 0;
        if (sscanf(argv[i], "page %%d", &page) == 1) continue;
        if (sscanf(argv[i], "rules %%d", &rules) == 1) continue;
        if (sscanf(argv[i], "fight %%d", &fight) == 1) continue;
        if (sscanf(argv[i], "lobby %%d", &lobby) == 1) continue;
        if (sscanf(argv[i], "versus %%d", &versus) == 1) continue;
        if (sscanf(argv[i], "heard_ms %%d %%d", &a, &b) == 2) { set.heard_ms = (unsigned)a; set.phase = b ? RS_PLAY : RS_STRIKE; continue; }
        if (sscanf(argv[i], "score %%d %%d", &set.wins, &set.losses) == 2) continue;
        if (sscanf(argv[i], "why %%d %%d", &set.why, &me) == 2) continue;
        if (sscanf(argv[i], "idle %%d", &set.idle) == 1) { set.phase = RS_PLAY; continue; }
        if (sscanf(argv[i], "given %%d", &a) == 1) { i32 x = 0; u64 on = 0x40; fake += (ULONGLONG)a; b = set_given_up(&x, &on); printf("%%d %%d\n", b, x); continue; }
        if (!strcmp(argv[i], "heard")) { printf("row heard %%s\n", heard); heard[0] = 0; continue; }
        if (!strcmp(argv[i], "menu")) {
            VoteMenu m;
            if (!set_vote_menu(&m)) printf("no menu, quits %%d\n", quits);
            else printf("row %%d vote %%d %%d confirm %%d %%d score %%d-%%d ping %%d\n", m.row, m.vote, m.secs, m.confirm, m.yes, m.wins, m.losses, m.ping);
            continue;
        }
        if (sscanf(argv[i], "stick %%d %%d", &a, &b) == 2) {
            i32 x = a, y = b;
            u64 got = 0;
            set_vote_pad(0, &got, &x, &y); fake += 16;
            printf("%%d %%d %%d\n", x, y, set_menu_holds(0));
            continue;
        }
        if (!strcmp(argv[i], "over")) { set.phase = RS_OVER; continue; }
        if (sscanf(argv[i], "vote %%d %%d %%d %%d", &a, &b, &c, &d) == 4) { set.vote = a; set.vote_left_s = b; set.vote_end = c; set.may_ask = d; continue; }
        if (sscanf(argv[i], "hold %%d %%d", &a, &b) == 2) {
            u64 got = 0;
            sent = -1;
            for (int ms = 0; ms < b; ms += 16, fake += 16) {
                i32 x = 0, y = 0;
                secs = 24;
                if (page) set_vote_board(hint, sizeof hint, &key, notice, sizeof notice, &ask, &sel, &secs, &open, &share);
                got = (u64)a;
                set_vote_pad(0, &got, &x, &y);
            }
            printf("%%d %%d\n", (int)got, sent);
        } else if (page) {
            secs = 24;
            set_vote_board(hint, sizeof hint, &key, notice, sizeof notice, &ask, &sel, &secs, &open, &share);
            printf("%%s%%s%%s|%%d|%%d|%%d|%%d", hint, notice[0] ? " + " : "", notice, key, ask, sel, secs);
            if (open) printf("|open %%d %%d", open, share);
            printf("\n");
        } else {
            SetVotePlate p;
            printf("%%d|", set_vote_plate(&p));
            printf("%%s|%%d|%%d|%%d|%%d\n", p.say, p.kind, p.share, p.hold, p.number);
        }
    }
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Vote(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        code = (ROOT / 'runtime/hle_set_vote.c').read_text(encoding='utf-8').replace('#include "os_port.h"\n', '')
        cls.exe = build(cls.dir.name, 'vote', HARNESS % code)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_it(self, *script):
        return subprocess.run([self.exe, *script], check=True, capture_output=True, text=True).stdout.split('\n')[:-1]

    def test_off(self):
        self.assertEqual(self.run_it('rules 0', 'page 1', f'hold {MINUS} 100', 'look', 'page 0', 'hold 0 400', f'hold {PLUS} 2000', 'look'),
                         [f'{MINUS} -1', '|0|0|0|24', '0 -1', f'{PLUS} -1', '0||0|0|0|0'])

    def test_the_lobby_goes(self):
        """A menu that is up goes with the lobby: the sticks are the game's again, a button once it is let go."""
        got = self.run_it('fight 1', 'hold 0 32', f'hold {PLUS} 32', 'stick 900 800', 'lobby 0', f'hold {A} 32', 'stick 900 800', f'hold {A} 32', 'lobby 1', 'stick 900 800')
        self.assertEqual(got, ['0 -1', '0 -1', '0 0 1', '0 -1', '900 800 0', f'{A} -1', '900 800 0'])

    @staticmethod
    def tap(*keys):
        return [s for k in keys for s in (f'hold {k} 32', 'hold 0 32')]

    def menu(self, *script):   # what the menu says, and what was asked of the lobby
        got = self.run_it('hold 0 32', *script)
        return [g for g in got if g[0] in 'rn'], [g.split()[1] for g in got if g[0] not in 'rn' and '|' not in g and g.split()[1] != '-1']

    def test_menu_resume(self):
        """+ opens it on Resume; A, B and + each close it; the fight gets no button of it, and one held on only once let go"""
        for key in (A, B, PLUS):
            got = self.run_it('score 1 0', 'hold 0 32', f'hold {PLUS} 32', 'menu', 'hold 0 32', f'hold {key | LEFT} 32', 'menu', f'hold {key | LEFT | 4} 32', 'hold 0 32', f'hold {key} 32')
            self.assertEqual(got[1:8], ['0 -1', 'row 0 vote 1 0 confirm 0 0 score 1-0 ping 48', '0 -1', '0 -1', 'no menu, quits 0', '4 -1', '0 -1'])
            self.assertEqual(got[9 - 1], f'{key} -1' if key != PLUS else '0 -1')

    def test_menu_sticks(self):
        got = self.run_it('hold 0 32', *self.tap(PLUS), 'stick 0 -30000', 'menu', 'stick 0 -30000', 'menu', *self.tap(B), 'stick 30000 0')
        self.assertEqual([got[3], got[5], got[-1]], ['0 0 1', '0 0 1', '30000 0 0'])
        self.assertTrue(got[4].startswith('row 1') and got[6].startswith('row 1'), got)   # (one push is one row)

    def test_menu_rows_go_round(self):
        says, _ = self.menu(*self.tap(PLUS, UP), 'menu', *self.tap(DOWN), 'menu')
        self.assertEqual([s[:5] for s in says], ['row 2', 'row 0'])

    def test_menu_vote(self):
        """asks only after Yes; No, B and a second A don't"""
        for keys in ((A,), (B,), (RIGHT, LEFT, A), (DOWN, UP, A)):
            self.assertEqual(self.menu(*self.tap(PLUS, DOWN, A, *keys), 'menu'), (['row 1 vote 1 0 confirm 0 0 score 0-0 ping 48'], []))
        says, sent = self.menu(*self.tap(PLUS, DOWN, A), 'menu', *self.tap(RIGHT, A), 'menu')
        self.assertEqual((says, sent), (['row 1 vote 1 0 confirm 1 0 score 0-0 ping 48', 'no menu, quits 0'], ['1']))

    def test_menu_vote_not_now(self):
        for vote, said in (('vote 0 0 0 0', '0 0'), ('vote 1 9 0 0', '3 9')):
            self.assertEqual(self.menu(vote, *self.tap(PLUS, DOWN, A, RIGHT, A), 'menu'), ([f'row 1 vote {said} confirm 0 0 score 0-0 ping 48'], []))

    def test_menu_answer(self):
        for yes in (0, 1):
            says, sent = self.menu('vote 2 12 0 0', *self.tap(PLUS), 'menu', *self.tap(A, *[RIGHT] * yes, A), 'menu')
            self.assertEqual((says, sent), (['row 1 vote 2 12 confirm 0 0 score 0-0 ping 48', 'no menu, quits 0'], [str(yes)]))
        # it ran out while the question was up: Yes does not ask for a vote of this player's own
        self.assertEqual(self.menu('vote 2 12 0 0', *self.tap(PLUS, A, RIGHT), 'vote 0 0 3 1', *self.tap(A), 'menu')[1], [])

    def test_a_hold_asks_nothing(self):
        """+ alone does it all: held, it opens the menu once; - is not the page's, and does nothing in a fight"""
        got = self.run_it('hold 0 32', f'hold {PLUS} 3000', 'look', 'menu', 'hold 0 32', f'hold {B} 32', 'hold 0 32', f'hold {MINUS} 32')
        self.assertEqual(got, ['0 -1', '0 -1', '0||0|0|0|10', 'row 0 vote 1 0 confirm 0 0 score 0-0 ping 48', '0 -1', '0 -1', '0 -1', f'{MINUS} -1'])

    def test_plate_words(self):
        """this player's own request and how it ended, with this player's fighter"""
        got = self.run_it('hold 0 32', 'vote 1 15 0 0', 'hold 0 16', 'look', 'vote 0 0 3 0', 'hold 0 16', 'look', 'vote 1 15 0 0', 'hold 0 16', 'vote 0 0 2 0', 'hold 0 16', 'look')
        self.assertEqual([g for g in got if '|' in g], ['1|Voted to cancel...|1|100|0|10', '1|No answer.|3|0|0|10', '1|Bravo declined.|3|0|0|10'])

    def test_menu_plate(self):
        got = self.run_it('hold 0 32', 'vote 2 12 0 0', 'hold 0 600', 'look', f'hold {PLUS} 2000', 'look', 'hold 0 32', *self.tap(A, A), 'look')
        looks = [g for g in got if '|' in g]
        self.assertEqual(looks, ['1|Vote to cancel|1|80|2|20'] * 2 + ['0||0|0|0|0'])   # (held for 2 s: not agreed to; declined: gone)

    def test_menu_forfeit(self):
        for keys, quits in (((A,), 0), ((B,), 0), ((RIGHT, A), 1)):
            says, sent = self.menu(*self.tap(PLUS, UP, A), 'menu', *self.tap(*keys), 'menu')
            self.assertEqual(says[0], 'row 2 vote 1 0 confirm 2 0 score 0-0 ping 48')
            self.assertEqual((says[1], sent), ('no menu, quits 1' if quits else 'row 2 vote 1 0 confirm 0 0 score 0-0 ping 48', []))

    def test_menu_page(self):
        """the stage page: + for -, its hint says so; the other's request leaves the menu as it is; a fight's menu doesn't stay"""
        got = self.run_it('page 1', 'hold 0 100', 'look', *self.tap(MINUS), 'menu', *self.tap(PLUS), 'menu', 'vote 2 12 0 0', 'hold 0 32', 'menu', 'look')
        self.assertEqual([g for g in got if '|' in g], ['Menu|3|0|0|24', 'Menu + Vote to cancel|3|0|0|24|open 1 80'])
        self.assertEqual([g[:12] for g in got if g[0] in 'rn'], ['no menu, qui', 'row 0 vote 1', 'row 0 vote 2'])
        self.assertEqual(self.menu(*self.tap(PLUS), 'fight 0', 'hold 0 32', 'menu', *self.tap(PLUS), 'menu')[0], ['no menu, quits 0'] * 2)

    def test_menu_page_theirs(self):
        """the other's request on the stage page is only said: the page keeps its buttons, nothing is sent when it is ignored; + opens the
        menu on its row, Yes agrees, No declines and takes the plate away"""
        ask = ('page 1', 'hold 0 100', 'vote 2 12 0 0', 'hold 0 600')
        got = self.run_it(*ask, f'hold {A} 32', 'hold 0 32', f'hold {RIGHT} 32', f'hold {A} 32', 'look', 'menu', 'vote 0 0 3 1', 'hold 0 32', 'look')
        self.assertEqual(got[2:], [f'{A} -1', '0 -1', f'{RIGHT} -1', f'{A} -1', 'Menu + Vote to cancel|3|0|0|24|open 1 80', 'no menu, quits 0', '0 -1', 'Menu|3|0|0|24'])
        for keys, sent, look in (((RIGHT, A), '1', 'Menu + Agreed...|3|0|0|24|open 2 80'), ((A,), '0', 'Menu|3|0|0|24')):
            got = self.run_it(*ask, *self.tap(PLUS), 'menu', *self.tap(A, *keys), 'menu', 'look')
            self.assertEqual([g for g in got if g[0] in 'rnM'], ['row 1 vote 2 12 confirm 0 0 score 0-0 ping 48', 'no menu, quits 0', look])
            self.assertEqual([g.split()[1] for g in got if g[0].isdigit() and not g.endswith(' -1')], [sent])

    def test_menu_versus(self):
        """from when the stage is decided until the versus screen is gone + opens nothing, is silent and isn't the game's; held on, it opens nothing after"""
        for versus, page, fight in ((1, 1, 0), (2, 1, 0), (2, 0, 0), (2, 0, 1)):
            got = self.run_it(f'page {page}', f'fight {fight}', 'hold 0 100', f'versus {versus}', f'hold {PLUS} 32', 'menu', f'hold {PLUS | A} 32',
                              'versus 0', 'page 0', 'fight 1', f'hold {PLUS} 32', 'menu', 'hold 0 32', 'heard', f'hold {PLUS} 32', 'menu', 'heard')
            self.assertEqual(got, ['0 -1', '0 -1', 'no menu, quits 0', f'{A} -1', '0 -1', 'no menu, quits 0', '0 -1', 'row heard ', '0 -1',
                                   'row 0 vote 1 0 confirm 0 0 score 0-0 ping 48', 'row heard O'])

    def test_menu_open_as_versus_comes(self):
        """it stays while the decided stage is read and goes with the versus screen, silent, its question unanswered; the vote goes on and is
        answered in the fight"""
        for vote, keys in (('vote 0 0 0 1', (PLUS, DOWN, A, RIGHT)), ('vote 2 14 0 0', (PLUS, A, RIGHT)), ('vote 1 14 0 0', (PLUS, DOWN))):
            got = self.run_it('page 1', 'fight 0', 'hold 0 100', vote, *self.tap(*keys), 'heard', 'versus 1', 'hold 0 32', 'menu',
                              'versus 2', f'hold {A} 32', 'menu', 'heard', 'page 0', 'hold 0 400', 'look', 'versus 0', 'fight 1', *self.tap(PLUS), 'menu', *self.tap(A, RIGHT, A))
            says = [g for g in got if g[0] == 'r' or g[:2] == 'no']
            self.assertTrue(says[1].startswith('row 1') and says[2:4] == ['no menu, quits 0', 'row heard '], got)
            sent = [g.split()[1] for g in got if g[0].isdigit() and '|' not in g and not g.endswith(' -1')]
            plate = next(g for g in got if '|' in g)
            if vote.startswith('vote 2'):
                self.assertTrue(plate.startswith('1|Vote to cancel|') and says[4].startswith('row 1 vote 2 14'), got)
                self.assertEqual(sent, ['1'])              # (agreed to in the fight, and not before)
            else:
                self.assertEqual((plate[:22], sent), ('1|Voted to cancel...|1' if vote.startswith('vote 1') else '0||0|0|0|10', []))

    def test_menu_popup(self):
        """the question in a window: left and right go round, up and down do nothing; No and B go back to the row, Yes does it"""
        for keys, yes in (((), 0), ((RIGHT,), 1), ((RIGHT, RIGHT), 0), ((LEFT,), 1), ((LEFT, LEFT), 0), ((UP,), 0), ((DOWN,), 0), ((RIGHT, UP), 1)):
            self.assertEqual(self.menu(*self.tap(PLUS, UP, A, *keys), 'menu')[0], [f'row 2 vote 1 0 confirm 2 {yes} score 0-0 ping 48'], keys)
        for keys in ((A,), (B,), (RIGHT, B), (RIGHT, LEFT, A)):
            for row, to in (((DOWN,), 1), ((UP,), 2)):
                self.assertEqual(self.menu(*self.tap(PLUS, *row, A, *keys), 'menu'), ([f'row {to} vote 1 0 confirm 0 0 score 0-0 ping 48'], []))
        self.assertEqual(self.menu(*self.tap(PLUS, UP, A, LEFT, A), 'menu')[0], ['no menu, quits 1'])
        self.assertEqual(self.menu(*self.tap(PLUS, DOWN, A, RIGHT, A), 'menu'), (['no menu, quits 0'], ['1']))
        self.assertEqual(self.menu('vote 2 12 0 0', *self.tap(PLUS, A, RIGHT, A), 'menu'), (['no menu, quits 0'], ['1']))

    def test_menu_sounds(self):
        """O open, M moved, P picked, B back, N not now: one for each press that does something"""
        for keys, want in (((PLUS, PLUS), 'OB'), ((PLUS, B), 'OB'), ((PLUS, A), 'OP'), ((PLUS, DOWN, UP, UP), 'OMMM'), ((PLUS, UP, A, A), 'OMPB'),
                           ((PLUS, UP, A, B), 'OMPB'), ((PLUS, UP, A, RIGHT, A), 'OMPMP'), ((PLUS, UP, A, UP, RIGHT, LEFT), 'OMPMM'), ((A, UP), '')):
            self.assertEqual(self.menu(*self.tap(*keys), 'heard')[0], ['row heard ' + want], keys)
        self.assertEqual(self.menu('vote 0 0 0 0', *self.tap(PLUS, DOWN, A), 'heard')[0], ['row heard OMN'])
        self.assertEqual(self.menu(*self.tap(PLUS), f'hold {DOWN} 1000', 'heard')[0], ['row heard OM'])

    def test_the_time_between_two_words(self):
        """between two words of the lobby the time goes down, but not while a fight loads: the lobby may have stopped it"""
        for script, share in (('heard_ms 900 0', 74), ('heard_ms 900 1', 74), ('fight 0', 80)):
            got = self.run_it('hold 0 32', 'vote 2 12 0 0', 'hold 0 32', *(['heard_ms 900 1'] if script == 'fight 0' else []), script, 'look')
            self.assertEqual(got[-1].split('|')[3], str(share), script)

    def test_given_up(self):
        """a set over in its fight: who gave it up, or player 1 of one that doesn't count, goes to one side, and after a while to the other; 90 s at most"""
        SELF, THEY, VOID, CANCELED, LOST = 4, 3, 5, 6, 2
        for why, me, walks in ((SELF, 0, 1), (SELF, 1, 1), (THEY, 0, 0), (VOID, 0, 1), (VOID, 1, 0), (CANCELED, 0, 1), (CANCELED, 1, 0), (LOST, 0, 0)):
            got = self.run_it(f'why {why} {me}', 'given 0', 'over', 'given 0', 'given 1000', 'given 4000', 'given 200', 'given 84700', 'given 200', 'fight 0', 'given 0')
            self.assertEqual(got, ['0 0', *(['1 0', '1 -32767', '1 0', '1 32767', '1 -32767', '0 0'] if walks else ['0 0'] * 6), '0 0'], (why, me))

    def test_stood_still(self):
        """the lobby's idle rule: who lost the game by it walks off too, in the fight alone"""
        got = self.run_it('idle 1', 'given 0', 'idle 3', 'given 0', 'idle 2', 'given 0', 'given 100', 'fight 0', 'given 0', 'fight 1', 'idle 0', 'given 0')
        self.assertEqual(got, ['0 0', '0 0', '1 0', '1 -32767', '0 0', '0 0'])

    def test_over(self):
        got = self.run_it('page 1', 'hold 0 100', 'vote 2 12 0 0', 'hold 0 100', 'over', 'hold 0 32', f'hold {A} 32', 'look')
        self.assertEqual(got[2:], ['0 -1', f'{A} -1', '|0|0|0|24'])


if __name__ == '__main__':
    unittest.main()
