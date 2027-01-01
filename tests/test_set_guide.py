"""Ranked's tutorial over the fighter select (runtime/hle_set_guide.c), against a made-up select, lobby and clock: when it opens, what the
buttons do, that the game gets none while it is up, and that it does nothing elsewhere. And the line in graphics.ini that it was seen
(runtime/gfx_options.c). Its pages are drawn by tests/set_page_test.py (guide_1 .. guide_7, guide_tag).
  python -B -m unittest tests/test_set_guide.py        (compiler: test_ranked_set.py)"""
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

A, B, X, L, R, ZL, LEFT, RIGHT = 1, 2, 4, 1 << 6, 1 << 7, 1 << 8, 1 << 12, 1 << 14
COMES, GOES = 3, 5       # (the view's states; 4: in)

# script: "state n" (-9: no select is up), "mode HEX", "sets 0/1" (the lobby plays them), "set 0/1" (one is on), "there 0/1" (it is drawn),
# "view 0/1" (the scene's view is as expected), "board 0/1" (a leaderboard is open), "seen 0/1", "pad n", "hold BUTTONS MS" or "stick X MS"
# (a frame and a poll every 16 ms); those two print what the game got last, and the page
HARNESS = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_types.h"
static ULONGLONG fake = 100000;
#define GetTickCount64() fake
typedef struct { u64 x[32]; } Cpu;
typedef void (*ImportFn)(Cpu *);
static u32 mode = 0x07010100;
#define GA(a) ((a) == 0x71053040f0ull ? (u64)(uintptr_t)&mode : 0)
#define ld8(a) (*(u8 *)(uintptr_t)(a))
#define ld32(a) (*(u32 *)(uintptr_t)(a))
#define ld64(a) (*(u64 *)(uintptr_t)(a))
#define HLE_WRAP(addr) ImportFn f_##addr##_orig; void hle_wrap_##addr(Cpu *c)
#define os_log(...) ((void)0)
int os_sets_hooked(void) { return 1; }
%s
static int there = 1, set_on, sets = 1, board, seen, shown, page, ran, asked;
static volatile LONG marked;
static u8 scene[0x200], holder[0x100], view[0x400];
int cxxrt_readable(uint64_t p, size_t n) { asked++; return p >= 0x10000; }
int gfx_ranked_guide_seen(void) { return seen; }
int gfx_ini_set(const char *key, const char *value) { if (!strcmp(key, "ranked_guide") && !strcmp(value, "seen")) InterlockedIncrement(&marked); return 1; }
void set_menu_sound(int which) { printf("%%s ", which == MENU_SOUND_PICK ? "pick" : which == MENU_SOUND_BACK ? "back" : "move"); }
void set_guide_show(int p, int open) { page = p; shown = 1 + open; }
int set_guide_there(void) { return there; }
static int black; int set_room_black(void) { return black; }
int set_ranking_up(void) { return 1 + board; }
int net_sets_on(void) { return sets; }
static int ranked = -1, bottoms;   /* (os_port.c, hle_set_bottom.c: heard of every select, and of Ranked's alone) */
void os_pads_select(int is) { ranked = is; }
void set_bottom_frame(u64 of) { bottoms++; if (of != (*(u64 *)(holder + 0x80) == 8 ? 0 : (u64)(uintptr_t)view)) exit(6); }
int net_set_get(NetSet *s) { memset(s, 0, sizeof *s); s->id = 7; s->phase = set_on ? RS_STRIKE : RS_OVER; return 1; }
static int boards; void ranked_board_frame(int state) { boards++; if (state != *(int *)(view + 0x138) && state != -1) exit(4); }
static void update(Cpu *c) { ran++; c->x[0] = 77; c->x[19] = 5; }
int main(int argc, char **argv) {
    int state = 4, pad = 0, good = 1;
    f_7101831c70_orig = update;
    *(u64 *)(scene + 0xe8) = (u64)(uintptr_t)holder;
    for (int i = 1; i < argc; i++) {
        int a = 0, b = 0, push = 0;
        if (sscanf(argv[i], "state %%d", &state) == 1 || sscanf(argv[i], "set %%d", &set_on) == 1 || sscanf(argv[i], "sets %%d", &sets) == 1 || sscanf(argv[i], "there %%d", &there) == 1 ||
            sscanf(argv[i], "mode %%x", &mode) == 1 || sscanf(argv[i], "view %%d", &good) == 1 ||
            sscanf(argv[i], "board %%d", &board) == 1 || sscanf(argv[i], "black %%d", &black) == 1 || sscanf(argv[i], "seen %%d", &seen) == 1 || sscanf(argv[i], "pad %%d", &pad) == 1) continue;
        if (sscanf(argv[i], "stick %%d %%d", &push, &b) != 2 && sscanf(argv[i], "hold %%d %%d", &a, &b) != 2) return 1;
        unsigned long long got = 0;
        int x = 0, y = 0;
        *(u64 *)(holder + 0x80) = good ? (u64)(uintptr_t)view : 8;
        for (int ms = 0; ms < b; ms += 16, fake += 16) {
            shown = 0;
            if (state != -9) {
                Cpu c = {{(u64)(uintptr_t)scene}};
                int before = ran, asked_board = boards, was = bottoms, is = sets && mode >> 8 == 0x070101;
                *(u32 *)(view + 0x138) = (u32)state;
                hle_wrap_7101831c70(&c);
                if (boards - asked_board != (sets && (mode & ~0xffu) == 0x07010100)) return 5;   /* (the leaderboard is told of the same select) */
                if (ran != before + 1 || c.x[0] != 77 || c.x[19] != 5) return 3;   /* (the game's own always runs, and what it left is left) */
                if (ranked != is || bottoms != was + is) return 5;
            }
            got = (unsigned long long)a; x = push; y = 0;
            int ours = set_guide_pad((unsigned)pad, &got, &x, &y);
            if (ours && (got || x || y)) return 2;
        }
        if (shown == 2) printf("%%d %%d page %%d\n", (int)got, x, page + 1);
        else printf("%%d %%d %%s\n", (int)got, x, shown ? set_guide_tag() ? "tag" : "up" : "-");
    }
    Sleep(50);   /* (the file is written on a thread of its own) */
    printf("marked %%d\n", (int)marked);
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Guide(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.dir.cleanup)
        code = (ROOT / 'runtime/hle_set_guide.c').read_text(encoding='utf-8').replace('#include "os_port.h"\n', '').replace('#include "hle_set_bottom.h"\n', 'void os_pads_select(int is), set_bottom_frame(u64 view);\n').replace('#include "gfx_options.h"\n', '')
        cls.exe = build(cls.dir.name, 'guide', HARNESS % code)

    def run_it(self, *script, **env):
        clean = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
        r = subprocess.run([self.exe, *script], capture_output=True, text=True, env={**clean, **env}, timeout=60)
        self.assertEqual(r.returncode, 0, script)
        return r.stdout.split('\n')[:-1]

    def test_elsewhere(self):
        """No lobby that plays sets, and every other fighter select: nothing of it, and ZL is the game's."""
        for other in ('sets 0', 'mode 7070000', 'mode 7030100', 'mode 1000000'):
            self.assertEqual(self.run_it(other, 'hold 0 400', f'hold {ZL} 100'), ['0 0 -', f'{ZL} 0 -', 'marked 0'], other)
        self.assertIn('pick', self.run_it('mode 7010101', 'hold 0 400')[0])   # (Quickplay with one player)

    def test_first_time(self):
        """It opens by itself once; the A held then is no press, and the B that closes it is not the game's."""
        got = self.run_it(f'hold {A} 600', 'hold 0 32', f'hold {B} 100', 'hold 0 32', f'hold {B} 32', 'state -9', 'hold 0 400', 'state 4', 'hold 0 400')
        self.assertEqual(got, ['pick 0 0 page 1', '0 0 page 1', 'back 0 0 tag', '0 0 tag', f'{B} 0 tag', '0 0 -', '0 0 tag', 'marked 1'])

    def test_a_press_just_as_it_opens(self):
        self.assertEqual(self.run_it('hold 0 100', f'hold {B} 100', 'hold 0 100')[2], '0 0 page 1')

    def test_not_by_itself(self):
        for script, env in ((['seen 1'], {}), ([], {'SSBU_SET_GUIDE': '2'})):
            self.assertEqual(self.run_it(*script, 'hold 0 400', f'hold {ZL} 32', **env), ['0 0 tag', 'pick 0 0 page 1', 'marked 0'])

    def test_waits(self):
        """Not while the select comes in or a set runs, nor before it is drawn, nor over a leaderboard."""
        for wait, go in ((f'state {COMES}', 'state 4'), ('set 1', 'set 0'), ('there 0', 'there 1'), ('board 1', 'board 0')):
            got = self.run_it(wait, 'hold 0 400', f'hold {ZL} 100', 'hold 0 32', go, 'hold 0 100')
            self.assertEqual(got[1].split()[0], str(ZL), wait)       # (and ZL is the select's own there)
            self.assertNotIn('page', ''.join(got[:3]), wait)
            self.assertEqual(got[3], 'pick 0 0 page 1', wait)

    def test_the_tag_goes_with_its_button(self):
        """"ZL Rules" is not over a select that comes in or goes out, a set, or the black after it."""
        for change, back in ((f'state {COMES}', 'state 4'), (f'state {GOES}', 'state 4'), ('set 1', 'set 0'), ('black 1', 'black 0')):
            self.assertEqual(self.run_it('seen 1', 'hold 0 400', change, 'hold 0 100', back, 'hold 0 100')[:3], ['0 0 tag', '0 0 up', '0 0 tag'], change)

    def test_a_view_not_known(self):
        """The scene's view isn't what is expected: it is not touched, and the tutorial can be read all the same."""
        self.assertEqual(self.run_it('view 0', 'hold 0 400', f'hold {B} 32'), ['pick 0 0 page 1', 'back 0 0 tag', 'marked 1'])

    def test_pages(self):
        go = ['seen 1', 'hold 0 100', f'hold {ZL} 32', 'hold 0 400']
        for on, back in ((f'hold {RIGHT} 600', f'hold {LEFT} 600'), (f'hold {R} 100', f'hold {L} 100'), ('stick 30000 100', 'stick -30000 100'), (f'hold {A} 100', f'hold {L} 100')):
            got = self.run_it(*go, *[on, 'hold 0 32'] * 8, *[back, 'hold 0 32'] * 8)[3:-1:2]
            self.assertEqual([g.split()[-1] for g in got], list('2345677765432111'), on)    # (one a press; it doesn't go round)
            self.assertEqual([g.startswith('move') for g in got], [True] * 6 + [False] * 2 + [True] * 6 + [False] * 2, on)
        self.assertEqual(self.run_it(*go, f'hold {R} 100', 'hold 0 32', f'hold {B} 32', 'hold 0 32', f'hold {ZL} 32')[-2], 'pick 0 0 page 1')   # (from the first again)

    def test_other_buttons(self):
        """What it has no use for doesn't reach the game either, until all of it is let go."""
        self.assertEqual(self.run_it('hold 0 500', f'hold {X} 100', f'hold {X | B} 32', f'hold {X} 100', 'hold 0 32', f'hold {X} 32')[1:-1],
                         ['0 0 page 1', 'back 0 0 tag', '0 0 tag', '0 0 tag', f'{X} 0 tag'])

    def test_goes_with_the_select(self):
        for change, after in ((f'state {GOES}', 'up'), ('state -9', '-'), ('set 1', 'up'), ('sets 0', '-')):
            got = self.run_it('hold 0 500', change, f'hold {A} 400', 'hold 0 32', f'hold {A} 32')
            self.assertEqual(re.sub('^move ', '', got[1]).split()[0], '0', change)   # (what is held as it goes is not the game's)
            self.assertNotIn('page', ''.join(got[1:]), change)
            self.assertEqual(got[3].split()[0], str(A), change)


INI = r'''
#include <stdio.h>
#include "gfx_options.h"
int main(int n, char **a) { int was = gfx_ranked_guide_seen(); if (n > 1) gfx_ini_set("ranked_guide", "seen"); printf("\nwas %d\n", was); return 0; }
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Seen(unittest.TestCase):
    def test_kept(self):
        """In the build's own config folder, beside its bin; the rest of the file stays; without the line it is new again."""
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
            bin_, ini = Path(d, 'bin'), Path(d, 'config', 'graphics.ini')
            bin_.mkdir()
            ini.parent.mkdir()
            ini.write_text('# mine\nranked_sets = on\nvolume = 40\n', encoding='utf-8')
            exe = build(str(bin_), 'ini', INI, 'gfx_options.c')
            clean = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
            was = lambda *a: subprocess.run([exe, *a], capture_output=True, text=True, env=clean, check=True, timeout=60).stdout.split()[-1]
            self.assertEqual((was(), was('mark'), was(), was()), ('0', '0', '1', '1'))
            text = ini.read_text(encoding='utf-8')
            for line in ('# mine', 'ranked_sets = on', 'volume = 40', 'ranked_guide = seen'):
                self.assertEqual(text.split('\n').count(line), 1, text)
            ini.write_text(text.replace('ranked_guide = seen', ''), encoding='utf-8')
            self.assertEqual(was(), '0')


if __name__ == '__main__':
    unittest.main()
