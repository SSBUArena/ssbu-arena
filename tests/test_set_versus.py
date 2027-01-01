"""The versus screen of a Ranked set (runtime/gpu_set_versus.h): the stage page turns into it, and the fight comes from under it; and the
tag of a search in its corner (gpu_set.c corner_frame). The page's own code with empty pieces, on a clock that the test steps, so that how
busy the PC is changes nothing. No game, no lobby, no pictures (those: set_page_test.py).
  python -B -m unittest tests/test_set_versus.py        (compiler: test_ranked_set.py)"""
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

PICTURES = r"""#include <windows.h>
#define SET_CLOCK_TEST
#include "gpu_set_pictures.c"
void t_begin(void) { book.alive = 1; book.state = 1; }     /* (as if the page's own ran) */
void t_board_made(const SetBoard *n) {
    over_scene.w[0] = BOARD_W + 1; over_scene.h[0] = BOARD_H + 1; over_scene.k[0] = 1;
    over_scene.px[0] = calloc((size_t)over_scene.w[0] * (size_t)over_scene.h[0], 4);
    over_scene.front = 0; over_scene.made[0] = ++over_scene.version; over_scene.has[0] = *n;
}
void t_versus_made(void) {
    versus.w[0] = VERSUS_W + 1; versus.h[0] = VERSUS_H + 1; versus.k[0] = over_scene.want_k;
    versus.px[0] = calloc((size_t)versus.w[0] * (size_t)versus.h[0], 4);
    versus.name_z[0][0] = versus.name_z[0][1] = 0.58f;
    versus_wants(&versus.has[0]);
    versus.made[0] = ++versus.version; versus.front = 0;
}
int t_versus_goes(void) { return versus.up && versus.out_at; }
int t_cells(void) {                                         /* pieces outside of the picture, or less than 2 apart */
    int bad = 0;
    for (int i = 0; i < VERSUS_CELLS; i++) {
        const VersusCell *a = &CELL_VS[i];
        int out = a->w < 1 || a->h < 1 || a->x < 0 || a->y < 0 || a->x + a->w > VERSUS_W || a->y + a->h > VERSUS_H;
        for (int j = 0; j < VERSUS_CELLS; j++) {
            const VersusCell *b = &CELL_VS[j];
            if (i != j && a->x < b->x + b->w + 2 && b->x < a->x + a->w + 2 && a->y < b->y + b->h + 2 && b->y < a->y + a->h + 2) out = 1;
        }
        bad += out;
    }
    return bad;
}
"""
STATE = r"""#include <windows.h>
unsigned long long set_test_clock(int ms);
#define GetTickCount64() set_test_clock(0)
#include "gpu_set.c"
int t_corner(int *secs, int *found) { SetCorner c; if (!corner_look(&c)) return 0; *secs = c.secs; *found = c.found_ms; return 1; }
int t_plate(void) { if (set_notice.on && !set_notice.drawn) set_notice.drawn = GetTickCount64(); return set_line_up && set_notice.on && !strcmp(set_line.big, "Set canceled"); }
"""
MAIN = r"""#define main page_main
#define set_room_black page_room_black
#include "set_page_test.c"
#undef main
#undef set_room_black
static unsigned long long now = 100000;
unsigned long long set_test_clock(int ms) { return now += (unsigned long long)ms; }
static int black;
int set_room_black(void) { return black; }
void t_begin(void); void t_board_made(const SetBoard *); void t_versus_made(void); int t_versus_goes(void), t_cells(void), t_corner(int *secs, int *found), t_plate(void);
static SetBoard b; static SetMark m[SET_MARKS];
static int scene, room;     /* the page's scene goes on; 1: the waiting stage's clock runs, 2: it has stopped */
static OvlFrame f;
static void step(void) {
    now += 16;
    if (scene) set_board_show(&b, m);
    if (room == 1) set_corner_stage();
    ovl_frame((float)W, (float)H, &f);
}
static int whole(void) {    /* how many pictures lie over all of the screen */
    int n = 0;
    for (int k = 0; k < 2; k++) {
        const OvlVertex *v = k ? f.over : f.under;
        for (unsigned i = 0; i < (k ? f.n_over : f.n_under); i += 3) {
            int all = 1;
            for (unsigned j = i; j < i + 3; j++) if ((v[j].x != 0 && v[j].x != W) || (v[j].y != 0 && v[j].y != H)) all = 0;
            n += all;
        }
    }
    return n / 2;
}
static void corner(void) {
    int secs, found;
    if (!t_corner(&secs, &found)) printf("none\n");
    else if (found < 0) printf("searching %d\n", secs);
    else printf("found\n");
}
int main(int argc, char **argv) {
    _putenv("SSBU_ROMFS="); _putenv("SSBU_FONTS=");
    t_begin();
    net.id = 0;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i], *eq = strchr(a, '=');
        int v = eq ? atoi(eq + 1) : 0;
        if (eq) *eq = 0;
        if (!strcmp(a, "page")) {     /* the stage page of game 2, its stage decided, there for a moment (page=2: a fighter that isn't known) */
            state("versus", &b, m);
            if (v == 2) b.number[1] = -1;
            net = (NetSet){.id = 7, .step = 5, .phase = RS_PLAY, .game = 2, .wins = 1, .stage = 2, .name = "Bravo"};
            t_board_made(&b);
            scene = 1;
            step(); t_versus_made();
            for (int k = 0; k < 10; k++) step();
        }
        else if (!strcmp(a, "walk")) for (int k = 0; k < v; k += 16) step();
        else if (!strcmp(a, "least")) { unsigned n = 99999; for (int k = 0; k < v; k += 16) { step(); if (f.n_under + f.n_over < n) n = f.n_under + f.n_over; } printf("%u\n", n / 3); }
        else if (!strcmp(a, "looks")) { int k = 0; while (k < v && !set_versus_up()) { step(); k += 16; } if (set_versus_up()) printf("up %d\n", k); else printf("not up\n"); }
        else if (!strcmp(a, "versus")) printf("%d %d page=%d takes=%d\n", set_versus_up(), t_versus_goes(), ovl_page_up(), set_versus_takes());
        else if (!strcmp(a, "whole")) printf("%d\n", whole());
        else if (!strcmp(a, "drawn")) printf("%u\n", (f.n_under + f.n_over) / 3);
        else if (!strcmp(a, "hang")) now += (unsigned)v;              /* no picture for so long */
        else if (!strcmp(a, "end")) { scene = 0; set_board_end(v); }
        else if (!strcmp(a, "other")) b.number[0] = SONIC;            /* the picture there is another game's */
        else if (!strcmp(a, "fight")) set_fight_on(v);
        else if (!strcmp(a, "runs")) set_versus_end("the entrances run");
        else if (!strcmp(a, "menu")) { over.menu = v; over.m.wins = 1; }
        else if (!strcmp(a, "over")) { net.phase = RS_OVER; net.step++; net.why = RS_WHY_THEY_LEFT; }
        else if (!strcmp(a, "canceled")) { net.phase = RS_OVER; net.step++; net.why = RS_WHY_CANCELLED; }
        else if (!strcmp(a, "results")) set_results_cover();
        else if (!strcmp(a, "plate")) printf("%d %d\n", t_plate(), set_cover_on());
        else if (!strcmp(a, "search")) set_search_on(v);
        else if (!strcmp(a, "room")) { room = v; over.room = v != 0; }
        else if (!strcmp(a, "black")) black = v;
        else if (!strcmp(a, "set")) net = (NetSet){.id = (unsigned)v, .step = net.step + 1, .phase = RS_STRIKE, .game = 1, .stage = -1, .name = "Bravo"};
        else if (!strcmp(a, "game")) { net.phase = RS_PLAY; net.step++; net.game = (unsigned char)v; net.wins = v > 1; }
        else if (!strcmp(a, "none")) net.id = 0;
        else if (!strcmp(a, "corner")) corner();
        else if (!strcmp(a, "heard")) printf("%d\n", set_corner_heard());
        else if (!strcmp(a, "cells")) printf("%d\n", t_cells());
        else return 3;
    }
    return 0;
}
"""


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Screen(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        parts = []
        for name, code in (('pictures', PICTURES), ('state', STATE)):
            parts.append(Path(cls.tmp.name, name + '.c'))
            parts[-1].write_text(code, encoding='utf-8')
        code = MAIN.replace('"set_page_test.c"', '"{}"'.format((ROOT / 'tests/set_page_test.c').as_posix()))
        cls.exe = build(cls.tmp.name, 'versus', code, *map(str, parts), 'ovl_arena.c', 'arc_host.c', 'tex_decode.c', libs=('kernel32', 'user32'))

    def says(self, *steps):
        """What the steps answer, and the log beside it."""
        env = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
        r = subprocess.run([self.exe, *steps], capture_output=True, text=True, env=env, cwd=self.tmp.name, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        lines = r.stdout.splitlines()
        self.log = [s for s in lines if s.startswith('[set]')]
        return [s for s in lines if not s.startswith('[')]


class Versus(Screen):
    def test_pieces(self):
        self.assertEqual(self.says('cells'), ['0'])

    def test_comes_and_goes(self):
        """Once the stage has been read for a second; it stays when the page's scene goes, over everything, until the fight is there."""
        up, now, whole, goes, gone, drawn, later = self.says('page', 'looks=1200', 'end=1', 'walk=1400', 'versus', 'whole', 'fight=1', 'versus', 'walk=600', 'versus', 'drawn', 'looks=500')
        self.assertTrue(700 < int(up.split()[1]) <= 1010, up)
        self.assertEqual(now, '1 0 page=1 takes=2')
        self.assertGreaterEqual(int(whole), 2)                       # (the ground, and the stage on it)
        self.assertEqual((goes, gone, drawn, later), ('1 1 page=1 takes=2', '0 0 page=0 takes=0', '0', 'not up'))
        self.assertTrue(any('versus: up, game 2 on Pokemon Stadium 2' in s for s in self.log), self.log)
        self.assertTrue(any('a fight begins' in s for s in self.log), self.log)

    def test_the_entrances_end_it(self):
        """The fight's first frames (rb_rollback.c), well before its GO!, which then changes nothing."""
        self.assertEqual(self.says('page', 'looks=1200', 'end=1', 'walk=3000', 'runs', 'walk=600', 'versus', 'fight=1', 'walk=100', 'versus')[1:], ['0 0 page=0 takes=0'] * 2)

    def test_never_gone_before_it_is_whole(self):
        got = self.says('page', 'looks=1200', 'end=1', 'walk=200', 'runs', 'walk=400', 'versus', 'walk=1000', 'versus')
        self.assertEqual(got[1:], ['1 1 page=1 takes=2', '0 0 page=0 takes=0'])

    def test_the_page_ends_first(self):
        """The scene ends the page before the stage was read for long: it goes on into this all the same, and never goes dark."""
        up, least = self.says('page', 'end=0', 'looks=32', 'least=600')
        self.assertIn('up', up)
        self.assertNotEqual(up, 'not up')
        self.assertGreater(int(least), 5)

    def test_no_picture_as_the_page_ends(self):
        """The PC hangs just then: this follows the page with the next picture, and nothing dark between."""
        for end in ('end=0', 'end=1'):
            with self.subTest(end):
                up, least = self.says('page', 'walk=640', 'hang=1500', 'end=0', 'hang=400', *(['end=1'] if end[-1] == '1' else []), 'looks=16', 'least=1000')
                self.assertEqual(up, 'up 0' if end[-1] == '1' else 'up 16')
                self.assertGreater(int(least), 5)

    def test_not(self):
        """Its picture is another game's, or a fighter isn't known: the page goes dark, as without it."""
        for steps in (('page', 'other'), ('page=2',)):
            with self.subTest(steps=steps):
                self.assertEqual(self.says(*steps, 'looks=1600', 'end=0', 'looks=600', 'drawn'), ['not up', 'not up', '0'])

    def test_no_fight_comes(self):
        for why in ('search=1', 'search=0', 'over'):
            with self.subTest(why):
                self.assertEqual(self.says('page', 'looks=1200', 'end=1', 'walk=1000', why, 'walk=1000', 'versus')[1:], ['0 0 page=0 takes=0'])
        got = self.says('page', 'looks=1200', 'end=1', 'walk=59000', 'versus', 'walk=2000', 'versus')
        self.assertEqual(got[1:], ['1 0 page=1 takes=2', '0 0 page=0 takes=0'])
        self.assertTrue(any('NO fight came' in s for s in self.log), self.log)

    def test_the_menu_gives_way(self):
        """None is opened from when the stage is decided until this is gone; one that is open doesn't keep it from coming."""
        first, up, now, gone = self.says('page', 'versus', 'menu=1', 'looks=1200', 'end=1', 'walk=1000', 'versus', 'menu=0', 'fight=1', 'walk=600', 'versus')
        self.assertEqual((first, now, gone), ('0 0 page=1 takes=1', '1 0 page=1 takes=2', '0 0 page=0 takes=0'))
        self.assertNotEqual(up, 'not up')


class Corner(Screen):
    def test_search(self):
        """Since when; then once that there is an opponent, with its sound; from the start when that set is over and the search goes on."""
        self.assertEqual(self.says('search=1', 'walk=100', 'corner', 'room=1', 'walk=3100', 'corner', 'heard', 'set=7', 'walk=32', 'corner', 'heard', 'heard',
                                   'over', 'walk=32', 'corner', 'room=0', 'walk=300', 'corner'),
                         ['none', 'searching 3', '0', 'found', '1', '0', 'searching 0', 'none'])

    def test_the_opponent_is_there_first(self):
        """Paired before the stage is there: never "Searching" first. Nothing between two games of that set; the next set's is said again."""
        self.assertEqual(self.says('search=1', 'set=7', 'room=1', 'walk=16', 'walk=32', 'corner', 'heard', 'black=1', 'walk=300', 'corner', 'room=0', 'black=0', 'walk=16',
                                   'game=1', 'room=1', 'walk=300', 'corner', 'room=0', 'walk=16', 'game=2', 'room=1', 'walk=300', 'corner', 'heard', 'set=9', 'walk=32', 'corner', 'heard'),
                         ['found', '1', 'none', 'none', 'none', '0', 'found', '1'])

    def test_until_the_black(self):
        """The stage is seen for some 2 s more once its clock has stopped: the tag stays until the game's black, and is gone for good."""
        self.assertEqual(self.says('black=1', 'search=1', 'room=1', 'walk=100', 'corner', 'black=0', 'walk=100', 'set=7', 'walk=32', 'corner', 'room=2', 'walk=1900', 'corner',
                                   'black=1', 'walk=300', 'corner', 'room=1', 'walk=500', 'corner'),
                         ['searching 0', 'found', 'found', 'none', 'none'])

    def test_a_search_given_up(self):
        """Its clock has stopped and no black came: it goes once the fighter select says that this game searches no more."""
        self.assertEqual(self.says('search=1', 'room=1', 'walk=500', 'room=2', 'walk=1400', 'corner', 'search=0', 'walk=300', 'corner', 'search=1', 'room=1', 'walk=32', 'corner'),
                         ['searching 1', 'none', 'searching 0'])

    def test_not_in_a_fight(self):
        self.assertEqual(self.says('search=1', 'room=1', 'walk=300', 'fight=1', 'walk=300', 'corner'), ['none'])


class Wired(unittest.TestCase):
    """What begins and ends them in the game: one line each, read as text."""
    def test_wired(self):
        read = lambda name: (ROOT / 'runtime' / name).read_text(encoding='utf-8')   # noqa: E731
        flat = lambda s: re.sub(r'\s+', ' ', s)   # noqa: E731
        self.assertIn('set_versus_end("the entrances run")', read('rb_rollback.c'))
        self.assertIn('if (ranked_sets_on()) { set_fight_on(1);', flat(read('rb_rollback.c')))
        self.assertIn('set_versus_end("the match was not agreed")', read('debug_mode.c'))
        self.assertIn('set_search_on(1);', read('debug_mode.c'))
        select = read('hle_set_select.c')
        self.assertIn('set_corner_stage();', select)
        self.assertIn('if (set_corner_heard())', select)


class Canceled(Screen):
    """A set called off in its fight: "Set canceled" is to be read until the fighter select is there, over the black too."""
    def test_stays_through_the_walk_off_and_the_black(self):
        got = self.says('set=7', 'game=1', 'fight=1', 'walk=500', 'canceled', 'walk=500', 'plate', 'walk=14000', 'plate', 'fight=0', 'walk=2500', 'plate',
                        'results', 'walk=200', 'plate', 'walk=10000', 'plate', 'search=0', 'walk=200', 'plate')
        self.assertEqual(got, ['1 0', '1 0', '1 0', '1 1', '1 1', '0 0'])

    def test_has_a_limit(self):
        """The fighter select never comes."""
        got = self.says('set=7', 'game=1', 'fight=1', 'walk=500', 'canceled', 'walk=58000', 'plate', 'walk=3000', 'plate')
        self.assertEqual(got, ['1 0', '0 0'])

    def test_not_for_another_set(self):
        got = self.says('set=7', 'game=1', 'fight=1', 'walk=500', 'fight=0', 'set=8', 'walk=100', 'canceled', 'walk=500', 'plate', 'walk=11000', 'plate')
        self.assertEqual(got, ['1 0', '0 0'])


del Screen
if __name__ == '__main__':
    unittest.main()
