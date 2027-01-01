"""A Ranked set's messages and steps (runtime/net_set.c, net_set_steps.c), both as they are in one small program with a clock that the test
moves: no waiting, no network, no game files. The lobby's words go in as bytes, what the game would send comes out as bytes.
  python -B -m unittest tests/test_set_steps.py        (compiler: test_ranked_set.py)"""
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE  # noqa: E402
from test_ranked_set import CONFIRM_AT, build  # noqa: E402

NONE, STRIKE, BAN, PICK, PLAY, SEARCH, OVER, FIGHTER = range(8)
HELLO, MARKS, CONFIRM, QUIT, READY, NOT_APPLIED, TAKE, CANCEL_YES, CANCEL_NO, SEEN, IDLE = range(11)
YOU, THEY = 1, 2
WAIT, ON, DONE, FAILED = range(4)
COUNTERPICK, SID = 0x20, 0x01020304
SET_STATE = struct.Struct('>IHBBBBBBBBHHHHHBII32sQB')
EXTRA = struct.Struct('>BBBBBHBI')
FOX = 0xC1 << 56 | len('ui_chara_fox') << 32 | zlib.crc32(b'ui_chara_fox')
NAV = dict(UP=1, DOWN=2, LEFT=4, RIGHT=8, A=16, B=32, PLUS=64, L=128, R=256)

SOURCE = r'''#include <stdarg.h>
#include <stdio.h>
#include <windows.h>
static unsigned long long clock_now = 100000;
#define GetTickCount64() clock_now
#include "net_set.c"
#include "net_set_steps.c"
static int sets = 1, ranked = 1, board = 0, read_ms = -1, versus, showing, sent_line;
int ranked_sets_on(void) { return sets; }
int ranked_rule_active(void) { return ranked; }
int set_board_state(void) { return board; }
int set_board_read_ms(void) { return read_ms; }
int set_versus_on(void) { return versus; }
int os_log(const char *f, ...) { va_list a; va_start(a, f); printf("# "); int n = vprintf(f, a); va_end(a); return n; }
void input_mark(const char *w) { printf("* %s\n", w); }
static void sent(const u8 *b, int n) { printf("> "); for (int i = 0; i < n; i++) printf("%02x", b[i]); printf("\n"); }
static SetSteps o;
int main(void) {
    static char line[1024], a[1024];
    int x, y, z, w; unsigned id;
    while (fgets(line, sizeof line, stdin)) {
        if (sscanf(line, "lobby %d %d", &x, &y) == 2) net_set_lobby(x, y, "Alpha", sent);
        else if (!strncmp(line, "lost", 4)) net_set_lobby_gone();
        else if (sscanf(line, "sets %d", &x) == 1) sets = x;
        else if (sscanf(line, "ranked %d", &x) == 1) ranked = x;
        else if (sscanf(line, "rollback %d", &x) == 1) net_sets_rollback(x);
        else if (sscanf(line, "page %d %d %d", &x, &y, &z) == 3) { board = x; read_ms = y; versus = z; }
        else if (sscanf(line, "state %1000s", a) == 1) {
            u8 b[256]; int n = 0;
            for (; sscanf(a + 2 * n, "%2x", &id) == 1; n++) b[n] = (u8)id;
            net_set_state(b, n);
        } else if (sscanf(line, "wait %d", &x) == 1)          /* 50 ms at a time, as the client thread; the page's frame with it */
            for (; x > 0; x -= 50) { clock_now += 50; net_set_tick(clock_now); if (showing) set_steps_frame(0, &o); }
        else if (sscanf(line, "begin %d", &x) == 1) { showing = set_steps_begin(x); printf("%d\n", showing); }
        else if (!strncmp(line, "end", 3)) { showing = 0; set_steps_end(); }
        else if (sscanf(line, "press %d", &x) == 1) set_steps_frame((unsigned)x, &o);
        else if (sscanf(line, "fighters %d %d %d %d", &x, &y, &z, &w) == 4) {
            SetFighters f = {.mine = x, .mine_colour = y, .theirs = z, .theirs_colour = w};
            memset(f.can, 1, sizeof f.can);
            set_screen_fighters(&f);
        } else if (!strncmp(line, "look", 4)) {
            set_steps_look(&o);
            printf("%d|%d|%d|%d|%d|%d|%d|%d|%s|%s|%s|%s|%s\n", o.state, o.stage, o.secs, o.cursor, o.marks, o.confirmed, o.can_act, o.again, o.rule, o.turn, o.say, o.they, o.why ? o.why : "");
        } else if (!strncmp(line, "pick", 4)) { set_steps_look(&o); printf("%d %d %d %d\n", o.listed, o.change, o.number, o.colour); }
        else if (!strncmp(line, "get", 3)) {
            NetSet s; x = net_set_get(&s);
            printf("%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%s\n", x, s.phase, s.step, s.waiting, s.vote, s.vote_left_s, s.vote_end, s.may_ask, s.stocks, s.seconds, s.unrated | s.silent << 1, s.name);
        } else if (sscanf(line, "cancel %d", &x) == 1) printf("%d\n", net_set_cancel(x));
        else if (!strncmp(line, "quit", 4)) net_set_quit();
        else if (sscanf(line, "seen %u", &id) == 1) net_set_seen(id);
        else if (sscanf(line, "unapplied %d", &x) == 1) net_set_not_applied(x);
        else if (sscanf(line, "still %d %d", &x, &y) == 2) net_set_idle(x, y);
        else if (!strncmp(line, "idle", 4)) { NetSet s; net_set_get(&s); printf("%d\n", s.idle); }
        else if (sscanf(line, "taken %u %d", &id, &x) == 2) set_steps_taken(id, x);
        else if (!strncmp(line, "on", 2)) printf("%d %d %d %s\n", net_sets_on(), net_sets_need_rollback(), net_set_ping_ms(), net_player_name());
        else return 1;
        printf(".\n");
        fflush(stdout);
    }
    return 0;
}
'''


def state(phase=STRIKE, step=1, sid=SID, game=1, best=3, wins=0, losses=0, turn=0, mark=0, stage=255, yours=0, theirs=0, closed=0,
          marks=0, left=299, why=0, was=1500, now=1500, name=b'Bravo', fighter=0, colour=0, extra=None):
    body = SET_STATE.pack(sid, step, phase, game, best, wins, losses, turn, mark, stage, yours, theirs, closed, marks, left, why, was, now, name, fighter, colour)
    return body + (EXTRA.pack(*extra) if extra else b'')


def my_strike(**kw):
    return state(**{**dict(turn=YOU, mark=1, closed=COUNTERPICK), **kw})


@unittest.skipUnless(HAVE, 'no clang')
class Steps(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(cls.tmp.name, 'steps', SOURCE)

    def game(self, lobby=1, begin=1, **env):
        self.p = subprocess.Popen([self.exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env={**os.environ, **env})
        self.addCleanup(self.close, self.p)
        self.log, self.marks = [], []
        self.do(f'lobby {lobby} 0')
        if begin:
            self.assertEqual(self.do(f'begin {begin}')[0], ['1'])
        return self

    @staticmethod
    def close(p):
        p.stdin.close()
        p.wait(10)
        p.stdout.close()

    def do(self, line):
        """(what it says, what it sends)"""
        self.p.stdin.write(line + '\n')
        self.p.stdin.flush()
        said, sent = [], []
        while (got := self.p.stdout.readline().rstrip('\n')) != '.':
            self.assertTrue(got or self.p.poll() is None, f'{line}: the program ended')
            if got[:2] == '# ':
                self.log.append(got[2:])
            elif got[:2] == '* ':
                self.marks.append(got[2:])
            elif got[:2] == '> ':
                sid, step, kind, marks, fighter, colour = struct.unpack('>IHBHQB', bytes.fromhex(got[2:]))
                sent.append((sid, step, kind, marks, *((fighter, colour) if kind == TAKE else ())))
                if kind != TAKE:
                    self.assertEqual((fighter, colour), (0, 0))   # (a fighter in its own kind alone)
            else:
                said.append(got)
        return said, sent

    def wait(self, ms):
        return self.do(f'wait {ms}')[1]

    def lobby(self, body, ms=50):
        self.do('state ' + body.hex())
        return self.wait(ms)

    def press(self, *keys):
        for k in keys:
            self.do(f'press {NAV[k]}')

    def look(self):
        v = self.do('look')[0][0].split('|')
        return dict(zip(('state', 'stage', 'secs', 'cursor', 'marks', 'confirmed', 'can', 'again', 'rule', 'turn', 'say', 'they', 'why'),
                        [int(x) for x in v[:8]] + v[8:]))

    def shown(self, cursor, marks, confirmed=0):
        o = self.look()
        self.assertEqual((o['state'], o['cursor'], o['marks'], o['confirmed']), (ON, cursor, marks, confirmed))

    def logged(self, text):
        self.assertTrue(any(text in line for line in self.log), f'{text}: {self.log}')

    # ---- the messages
    def test_nothing_without_the_switch_or_the_lobby(self):
        for setup in (['sets 0', 'lobby 1 0'], ['lobby 0 0']):       # (off, though the lobby has sets; on, and the lobby has none)
            with self.subTest(setup):
                self.game(lobby=0, begin=0)
                self.log.clear()
                for line in setup:
                    self.do(line)
                self.assertEqual(self.lobby(my_strike(), 12000), [])
                self.assertEqual(self.do('on')[0][0].split()[:3], ['0', '0', '1000'])
                self.assertEqual(self.do('begin 1')[0], ['0'])
                self.assertFalse([x for x in self.log if 'step' in x])
                for line in ('quit', 'seen 5', 'unapplied 1'):
                    self.do(line)
                self.assertEqual(self.wait(3000), [])

    def test_without_rollback(self):
        self.game(begin=0)
        self.do('rollback 0')
        self.assertEqual(self.lobby(my_strike(), 12000), [])
        self.assertEqual(self.do('on')[0], ['0 1 1000 Alpha'])

    def test_not_in_ranked(self):
        self.game(begin=0)
        self.do('ranked 0')
        self.assertEqual(self.do('begin 1')[0], ['0'])

    def test_hello_until_answered(self):
        self.game(begin=0)
        self.assertEqual(self.wait(50), [(0, 0, HELLO, 1)])          # (1: this game says SEEN)
        self.assertEqual(self.wait(4900), [])
        self.assertEqual(self.wait(100), [(0, 0, HELLO, 1)])         # (lost: again after 5 s)
        self.assertEqual(self.lobby(state(NONE, 0, 0, 0), 12000), [])
        self.do('lobby 1 1')                                         # (the pass renewed: the same stay)
        self.assertEqual(self.wait(6000), [])
        self.do('lost')
        self.assertEqual(self.wait(6000), [])
        self.do('lobby 1 0')                                         # (joined again)
        self.assertEqual(self.wait(100), [(0, 0, HELLO, 1)])

    def test_silent_lobby_is_asked(self):
        self.game(begin=0)
        self.wait(50)
        self.assertEqual(self.lobby(state(PLAY, 4, stage=1), 4800), [])
        self.assertEqual(self.wait(400), [(0, 0, HELLO, 1)])

    def test_marks_said_until_the_step_moves(self):
        self.game()
        self.lobby(my_strike(step=7, turn=THEY))
        self.press('A')                                              # (not this player's turn)
        self.assertEqual(self.look()['marks'], 0)
        self.lobby(my_strike(step=8, mark=2, theirs=1))
        self.shown(1, 0)                                             # (the first open one)
        self.press('A')
        self.assertEqual(self.wait(1100), [(SID, 8, MARKS, 2)] * 2)
        self.press('PLUS')                                           # (one of two: nothing to confirm)
        self.press('RIGHT', 'A')
        self.shown(CONFIRM_AT, 6)
        self.assertEqual(self.wait(50), [(SID, 8, MARKS, 6)])
        self.press('B')                                              # (the last one back)
        self.shown(2, 2)
        self.press('RIGHT', 'A', 'A')                                # (on Confirm)
        self.shown(CONFIRM_AT, 10, 1)
        self.assertEqual(self.wait(1050), [(SID, 8, CONFIRM, 10)] * 2)
        self.assertEqual(self.lobby(my_strike(step=8, mark=2, theirs=1, left=100), 1000), [(SID, 8, CONFIRM, 10)])   # (the same step: nothing forgotten)
        self.assertEqual(self.lobby(my_strike(step=9, turn=THEY, yours=10, theirs=1), 2000), [])
        self.shown(2, 0)
        self.lobby(my_strike(step=8, mark=2, theirs=1))              # (a late one of the step before)
        self.shown(2, 0)

    def test_the_pick_of_the_last_two(self):
        """Game 1's last step: the first to strike picks one of the two stages left, never a struck or a closed one."""
        two = dict(phase=PICK, mark=1, closed=COUNTERPICK)
        self.game()
        self.lobby(state(step=3, turn=YOU, yours=1, theirs=6, **two))
        self.assertEqual((self.look()['say'], self.look()['can']), ('Pick 1 stage', 1))
        self.shown(3, 0)                                             # (the first of the two)
        self.press('LEFT', 'DOWN')
        self.shown(3, 0)
        self.press('RIGHT', 'A')
        self.shown(CONFIRM_AT, 16)
        self.press('A')
        self.assertEqual(self.wait(50), [(SID, 3, CONFIRM, 16)])
        self.lobby(state(PLAY, 4, stage=4, yours=1, theirs=6, closed=COUNTERPICK))
        self.assertEqual((self.look()['stage'], self.look()['turn']), (4, 'Get ready'))
        self.logged('[set] the stage is decided: Town & City')
        self.game()
        self.lobby(state(step=3, turn=THEY, yours=6, theirs=1, **two))
        self.assertEqual((self.look()['say'], self.look()['can']), ('Bravo is picking 1 stage', 0))
        self.press('A')
        self.assertEqual((self.wait(50), self.look()['marks']), ([], 0))

    def test_the_pick_of_the_last_two_out_of_time(self):
        self.game(begin=2)
        self.lobby(state(PICK, 3, turn=YOU, mark=1, yours=1, theirs=6, closed=COUNTERPICK, left=20))
        self.wait(1900)
        self.lobby(state(PLAY, 4, stage=3, yours=1, theirs=6, closed=COUNTERPICK))   # (the lobby drew it)
        self.assertEqual((self.look()['turn'], self.look()['stage']), ("Time's up! Random stage", 3))

    def test_final_destination_from_game_2(self):
        self.game()
        self.lobby(my_strike(step=1))
        self.press('RIGHT', 'RIGHT', 'DOWN', 'A')                    # (closed in game 1: the cursor stays above it)
        self.shown(CONFIRM_AT, 4)
        self.lobby(state(PICK, 9, game=2, losses=1, turn=YOU, mark=1, theirs=3))
        self.press('DOWN', 'A', 'A')
        self.assertEqual(self.wait(50), [(SID, 9, CONFIRM, 32)])
        self.lobby(state(PLAY, 10, game=2, losses=1, stage=5))
        self.assertEqual(self.look()['stage'], 5)
        self.logged('[set] the stage is decided: Final Destination')

    def test_time_never_goes_up(self):
        self.game()
        self.lobby(my_strike(step=7, turn=THEY, marks=2, left=100))
        self.logged("[set] game 1: the steps' time runs")
        self.lobby(my_strike(step=7, turn=THEY, left=299))
        self.logged('[set] stale state dropped: step 7 with 29.9 s left')
        self.assertEqual((self.look()['secs'], self.look()['marks']), (10, 2))
        self.lobby(my_strike(step=7, turn=THEY, marks=1, left=50))   # (a newer one is taken)
        self.assertEqual(self.look()['secs'], 5)
        self.wait(2000)
        self.assertEqual(self.look()['secs'], 3)
        self.lobby(my_strike(step=8, left=299))                      # (and the next step's whole time)
        self.assertEqual(self.look()['secs'], 30)

    def test_pings_in_a_set(self):
        self.game(begin=0)
        ping = lambda: self.do('on')[0][0].split()[2]                # noqa: E731
        self.assertEqual(ping(), '1000')
        self.lobby(state(PLAY, 4, stage=1))
        self.assertEqual(ping(), '250')
        self.lobby(state(OVER, 5, wins=2, why=1))
        self.assertEqual(ping(), '1000')

    def test_ready_until_the_time_runs(self):
        self.game(begin=0)
        self.wait(50)
        self.assertEqual(self.lobby(my_strike(step=7, turn=THEY, left=300), 1500), [])   # (no page yet: not ready)
        self.do('begin 1')
        self.assertEqual(self.wait(1200), [(SID, 7, READY, 0)] * 2)
        self.assertEqual((self.look()['turn'], self.look()['secs']), ('Waiting for opponent', -1))
        self.assertEqual(self.lobby(my_strike(step=8, left=300), 1100)[-1], (SID, 8, READY, 0))   # (the other one confirmed already)
        self.assertEqual(self.lobby(my_strike(step=8, left=299), 1500), [])
        self.assertEqual(self.lobby(my_strike(step=9, turn=THEY, left=300), 1500), [])   # (a later step has the whole time too, but it runs)
        self.assertNotEqual(self.look()['turn'], 'Waiting for opponent')
        self.lobby(state(PLAY, 10, stage=1))
        self.lobby(state(SEARCH, 11, stage=1, left=1200))
        self.assertIn((SID, 12, READY, 0), self.lobby(my_strike(step=12, left=300), 1100))   # (played again: ready again)

    def test_nothing_taken_while_waiting(self):
        self.game()
        self.lobby(my_strike(step=7, left=300))
        self.press('A')
        self.assertEqual((self.look()['marks'], self.look()['can']), (0, 0))
        self.lobby(my_strike(step=7, left=299))
        self.press('A')
        self.assertEqual(self.look()['marks'], 1)

    def test_not_applied(self):
        self.game(begin=0)
        self.wait(50)
        self.lobby(my_strike(step=6))
        self.do('unapplied 1')
        self.assertEqual(self.wait(50), [(SID, 6, NOT_APPLIED, 0)])
        for step, phase in ((7, dict(phase=BAN, turn=YOU, mark=2)), (8, dict(phase=PICK, turn=THEY, mark=1)), (9, dict(phase=PLAY, stage=2))):
            self.assertEqual(self.lobby(state(step=step, **phase), 4800), [(SID, step, NOT_APPLIED, 0)] * 4)
        self.assertEqual(sum('the lobby is told that game 1' in line for line in self.log), 1)
        self.do('unapplied 0')
        self.assertEqual(self.lobby(my_strike(step=11), 2000), [])

    def test_a_game_that_did_not_begin(self):
        """A slow PC: the two did not agree on the match in time (unapplied 2). Said in that step alone, and also when the fight that
        never was is over before the next message; the game played again is not touched by it, and is told of again if it fails too."""
        play = dict(phase=PLAY, stage=2)
        for over in (0, 1):
            self.game(begin=0)
            self.wait(50)
            self.lobby(state(step=6, **play))
            self.do('unapplied 2')
            if over:
                self.do('unapplied 0')
            self.assertEqual(self.wait(50), [(SID, 6, NOT_APPLIED, 0)])
            self.assertEqual(self.lobby(state(step=6, **play), 4800), [(SID, 6, NOT_APPLIED, 0)] * 3)
            self.assertEqual(self.lobby(state(step=7, **play), 4800), [])        # (the lobby starts it again)
            self.do('unapplied 0')
            self.do('unapplied 2')
            self.assertEqual(self.wait(50), [(SID, 7, NOT_APPLIED, 0)])
            self.do('unapplied 0')                                               # (said: enough)
            self.assertEqual(self.lobby(state(step=7, **play), 4800), [])
        self.game(begin=0)
        self.wait(50)
        self.lobby(state(step=6, **play))
        self.do('unapplied 2')
        self.do('unapplied 0')
        self.assertEqual(self.lobby(state(step=7, **play), 4800), [])            # (too late: it would be another game's)

    def test_the_game_played_again_is_not_the_failed_one(self):
        """The check before a match failed: its RESULT told the lobby at once, and the game is to be played again (step 7) while the fighter
        still walks off the stage. The word for the failed one, said at that fight's end, must not void the next."""
        play = dict(phase=PLAY, stage=2)
        self.game(begin=0)
        self.wait(50)
        self.lobby(state(step=6, **play))
        self.do('unapplied 0')                                                   # (set up)
        self.lobby(state(step=7, **play))
        self.do('unapplied 2')                                                   # (and over)
        self.assertEqual(self.wait(3000), [])
        self.logged('the game of step 6 did not begin')
        self.do('unapplied 0')                                                   # (the replay is set up, and fails too, at once)
        self.do('unapplied 2')
        self.assertEqual(self.wait(50), [(SID, 7, NOT_APPLIED, 0)])

    def test_standing_still(self):
        """The seconds without an input in the fight, once a second from 10 on, in the step the match was set up in; and what the lobby says of it."""
        self.game(begin=0)
        heard = lambda ms: [x for x in self.wait(ms) if x[2] != HELLO]
        play = dict(phase=PLAY, step=4, stage=3)
        self.lobby(state(**play))
        self.do('unapplied 0')                                                       # (the match's set-up)
        self.do('still 4 9')
        self.assertEqual(heard(3000), [])
        self.do('still 2 10')
        self.assertEqual(heard(2000), [(SID, 4, IDLE, 10 << 8 | 2)] * 2)
        self.do('still 300 0')
        self.assertEqual(heard(1000), [(SID, 4, IDLE, 255)])
        for flags, idle in ((0, 0), (16, 1), (4, 2), (8, 3), (2, 0)):
            self.lobby(state(**play, extra=(0, 0, 0, 0, 0, 0, flags, 1500)))
            self.assertEqual(self.do('idle')[0], [str(idle)])
        self.logged('stood still too long and loses this game')
        self.lobby(state(phase=PLAY, step=7, stage=3))                               # (played again: the fight there still is is not that one)
        self.assertEqual(heard(3000), [])
        self.do('unapplied 0')
        self.assertEqual(heard(1000), [(SID, 7, IDLE, 255)])
        self.do('still -1 -1')
        self.assertEqual(heard(3000), [])

    def test_not_believed(self):
        self.game()
        self.lobby(my_strike(step=3))
        for wrong in (dict(phase=8), dict(phase=FIGHTER, mark=0, stage=255), dict(phase=FIGHTER, stage=1), dict(phase=FIGHTER, mark=0, stage=1, turn=0),
                      dict(phase=PLAY, stage=1, fighter=5), dict(phase=PLAY, stage=1, fighter=FOX, colour=8), dict(phase=PLAY, stage=1, colour=1),
                      dict(phase=PLAY, stage=1, fighter=FOX, turn=0), dict(sid=0), dict(best=5), dict(game=0), dict(game=4), dict(wins=3), dict(wins=2, losses=2),
                      dict(turn=0), dict(turn=3), dict(mark=0), dict(mark=6), dict(yours=0x40), dict(marks=0x8000),
                      dict(phase=PICK, mark=2), dict(phase=PLAY, stage=6), dict(phase=PLAY, stage=255), dict(phase=OVER, why=0), dict(phase=OVER, why=6)):
            with self.subTest(wrong):
                self.lobby(my_strike(**{**dict(step=4), **wrong}))
                self.assertEqual(self.do('get')[0][0].split('|')[1:3], [str(STRIKE), '3'])
        self.lobby(my_strike(step=4)[:-1])
        self.assertEqual(self.do('get')[0][0].split('|')[2], '3')
        self.logged('[set] a SET_STATE of the lobby not understood')

    def test_the_name(self):
        """What would hide, move or turn the text around it is a question mark."""
        self.game(begin=0)
        for name, shown in ((b'Bravo', 'Bravo'), (b'a\nb', 'a?b'), ('a\u202eb'.encode(), 'a?b'), (b'\xff\xc3', '??'), (b'x' * 32, 'x' * 32)):
            self.do('lost')
            self.do('lobby 1 0')
            self.lobby(state(PLAY, 4, stage=1, name=name))
            self.assertEqual(self.do('get')[0][0].split('|')[-1], shown)

    def test_the_vote(self):
        self.game(begin=0)
        self.wait(50)
        self.lobby(state(PLAY, 4, stage=1, extra=(0, 0, 0, 0, 0, 0, 0, 1510)))
        self.assertEqual(self.do('cancel 1')[0], ['0'])              # (may not ask yet)
        self.lobby(state(PLAY, 4, stage=1, extra=(0, 0, 0, 1, 0, 0, 0, 1510)))
        self.assertEqual(self.do('cancel 1')[0], ['1'])
        self.assertEqual(self.wait(2000), [(SID, 4, CANCEL_YES, 0)] * 3)
        self.do('cancel 1')
        self.assertEqual(self.wait(50), [(SID, 4, CANCEL_YES, 0)])
        self.assertEqual(self.lobby(state(PLAY, 4, stage=1, extra=(1, 20, 0, 0, 0, 0, 0, 1510)), 2000), [])   # (heard)
        self.lobby(state(PLAY, 4, stage=1, extra=(2, 20, 0, 0, 0, 0, 0, 1510)))
        self.do('cancel 0')
        self.assertEqual(self.wait(2000), [(SID, 4, CANCEL_NO, 0)] * 3)
        self.lobby(state(OVER, 5, why=6, extra=(0, 0, 1, 0, 0, 0, 0, 1510)))
        self.logged('cancelled: both players agreed')

    def test_giving_up_and_the_end_seen(self):
        self.game(begin=0)
        self.wait(50)
        self.lobby(state(PLAY, 4, stage=1))
        self.do('quit')
        self.assertEqual(self.wait(1100), [(SID, 4, QUIT, 0)] * 2)
        self.assertEqual(self.lobby(state(OVER, 5, losses=2, why=4, now=1484), 3000), [])
        self.logged('over, game 1, 0-2: lost: this player left, rating 1500 -> 1484')
        self.do(f'seen {SID}')
        self.assertEqual(self.wait(3000), [(SID, 0, SEEN, 0)] * 3)
        self.lobby(state(PLAY, 6, stage=1))                          # (a late word of that set)
        self.assertEqual(self.do('get')[0][0].split('|')[1], str(OVER))

    # ---- the steps
    def test_course(self):
        self.game()
        self.assertEqual(self.look()['state'], WAIT)
        self.lobby(my_strike())
        self.assertEqual(self.marks, ['set1', 'strikes:1', 'set1turn1'])
        o = self.look()
        self.assertEqual((o['rule'], o['turn'], o['say'], o['they']), ('Ranked   Game 1 of 3   0 - 0', 'Your turn', 'Strike 1 stage', 'Bravo'))
        self.lobby(my_strike(step=2, turn=THEY, mark=2, yours=1))
        self.assertEqual(self.look()['say'], 'Bravo is striking 2 stages')
        self.lobby(state(PLAY, 4, stage=3))
        self.wait(1400)
        self.assertEqual(self.look()['state'], ON)
        self.wait(200)
        self.assertEqual((self.look()['state'], self.look()['stage']), (DONE, 3))
        self.do('end')
        self.do(f'taken {SID} 4')
        self.do('begin 1')
        self.wait(1000)
        self.assertEqual(self.look()['state'], WAIT)                 # (that stage was played: the next is to come)
        self.lobby(state(BAN, 5, game=2, losses=1, turn=YOU, mark=2))
        self.assertEqual((self.look()['state'], self.look()['say']), (ON, 'Ban 2 stages'))

    def test_one_at_a_time(self):
        self.game()
        self.assertEqual(self.do('begin 2')[0], ['0'])

    def test_the_time_ran_out(self):
        self.game(begin=2)                                           # (the drawn page; the scene says it itself)
        self.lobby(my_strike(left=20))
        self.wait(1900)
        self.lobby(my_strike(step=2, turn=THEY, mark=2, yours=1))
        self.assertEqual(self.look()['turn'], "Time's up!")
        self.wait(1600)
        self.assertEqual(self.look()['turn'], 'Bravo')
        self.lobby(my_strike(step=3, yours=1, theirs=6, left=20))
        self.press('A', 'A')
        self.wait(1900)
        self.lobby(state(PLAY, 4, stage=4))                          # (confirmed in time)
        self.assertEqual(self.look()['turn'], 'Get ready')

    def test_a_drawn_game_again(self):
        again = dict(stage=2, extra=(0, 0, 0, 0, 1, 180, 0, 1500))
        self.game()
        self.do('page -1 -1 0')                                      # (its pictures can't be drawn: 3 s)
        self.lobby(state(PLAY, 4, **again))
        self.wait(2800)
        self.assertEqual((self.look()['state'], self.look()['again']), (ON, 1))
        self.wait(300)
        self.assertEqual(self.look()['state'], DONE)
        self.game()
        self.do('page 1 -1 0')                                       # (drawn: until its words stood for 2 s, 7 s at most)
        self.lobby(state(PLAY, 4, **again))
        self.wait(4000)
        self.assertEqual(self.look()['state'], ON)
        self.do('page 1 2000 0')
        self.wait(50)
        self.assertEqual(self.look()['state'], DONE)

    def fails(self, why, ms):
        self.wait(ms - 300)
        self.assertNotEqual(self.look()['state'], FAILED)
        self.wait(600)
        self.assertEqual((self.look()['state'], self.look()['why']), (FAILED, why))

    def test_no_set(self):
        self.game()
        self.lobby(state(NONE, 0, 0, 0))
        self.fails('the lobby has no game of a set for this match', 10000)

    def test_left_in_the_strikes(self):
        self.game()
        self.lobby(my_strike())
        self.lobby(state(OVER, 2, why=3, now=1516))
        self.assertEqual((self.look()['state'], self.look()['why']), (FAILED, 'the set is over'))
        self.do('end')
        self.assertEqual(self.do('begin 2')[0], ['0'])               # (that match is not held for them again, once)
        self.assertEqual(self.do('begin 2')[0], ['1'])

    def test_the_other_player_left(self):
        self.game()
        self.lobby(my_strike())
        self.lobby(state(SEARCH, 2, stage=255, left=1200))
        self.assertEqual(self.look()['say'], 'Bravo left')
        self.fails('the other player left', 4000)

    def test_the_lobby_gone_or_silent(self):
        self.game()
        self.lobby(my_strike())
        self.do('lost')
        self.fails('the lobby is gone', 10000)
        self.game()
        self.lobby(my_strike())
        self.fails('the lobby is silent', 10000)

    # ---- the fighter (a lobby without --locked-fighters)
    def fighter_step(self, **env):
        self.game(**env)
        self.do('fighters 7 2 60 0')                                 # (Fox in costume 3 against Ken)
        self.lobby(state(PICK, 12, game=2, losses=1, turn=YOU, mark=1))
        self.lobby(state(FIGHTER, 13, game=2, losses=1, turn=YOU, stage=3))
        self.logged('[set] step 13: this player may change fighter')

    def picked(self, *want):
        self.assertEqual(tuple(map(int, self.do('pick')[0][0].split())), want)

    def test_fighter_kept(self):
        self.fighter_step()
        self.assertIn('set2fighter', self.marks)
        self.press('A')
        self.assertEqual(self.wait(1100), [(SID, 13, TAKE, 0, 0, 0)] * 2)
        self.assertEqual(self.lobby(state(PLAY, 14, game=2, losses=1, stage=3), 1500), [])

    def test_fighter_changed(self):
        self.fighter_step()
        self.press('RIGHT', 'A')
        self.picked(1, 1, 7, 2)                                      # (the list, on the one played last)
        self.press('B')
        self.picked(0, 0, 7, 2)
        self.press('RIGHT', 'A', 'RIGHT')
        self.picked(1, 1, 8, 0)
        self.press('L')
        self.picked(1, 1, 8, 7)
        self.press('LEFT', 'R', 'A')
        self.assertEqual(self.wait(50), [(SID, 13, TAKE, 0, FOX, 3)])
        self.lobby(state(PLAY, 14, game=2, losses=1, stage=3, turn=YOU, fighter=FOX, colour=3))
        self.logged("this player's fighter is c1")

    def test_fighter_same_is_kept(self):
        self.fighter_step()
        self.press('RIGHT', 'A', 'A')
        self.assertEqual(self.wait(50), [(SID, 13, TAKE, 0, 0, 0)])

    # ---- the tests' own player
    def test_bot(self):
        self.game(SSBU_SET_BOT='1')
        got = self.lobby(state(BAN, 12, game=2, wins=1, turn=YOU, mark=2, closed=1), 2500)
        self.assertEqual((got[-1], (SID, 12, MARKS, 6) in got), ((SID, 12, CONFIRM, 6), True))
        self.game(SSBU_SET_BOT='1')
        self.assertEqual(self.lobby(state(PICK, 3, turn=YOU, mark=1, yours=1, theirs=6, closed=COUNTERPICK), 2500)[-1], (SID, 3, CONFIRM, 8))

    def test_bot_leaves_a_step_alone(self):
        self.game(SSBU_SET_BOT='1', SSBU_SET_BOT_SKIP='set1turn1')
        self.assertNotIn(MARKS, [x[2] for x in self.lobby(my_strike(), 4000)])

    def test_fighter_bot(self):
        for wanted, said in (('', (0, 0)), ('fox:4', (FOX, 4)), ('nobody:1', (0, 0))):
            with self.subTest(wanted):
                self.fighter_step(SSBU_SET_BOT='1', SSBU_SET_BOT_FIGHTER=wanted)
                self.assertEqual(self.wait(2500)[-1], (SID, 13, TAKE, 0, *said))


if __name__ == '__main__':
    unittest.main()
