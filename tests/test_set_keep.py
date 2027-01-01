"""The fighter kept after a Ranked set (runtime/hle_set_keep.c), with a made-up game: what this player picked is put back as
Quickplay's select starts without a fighter after a match's room, once, and nothing else is.
  python -B -m unittest tests/test_set_keep.py        (compiler: test_ranked_set.py)"""
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

SOURCE = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64; typedef uint32_t u32; typedef uint8_t u8; typedef int32_t i32; typedef unsigned long long ULONGLONG; typedef long long LONG64;
typedef struct { u64 x[32]; } Cpu;
#define GA(a) (a)
#define os_log(...) fprintf(stderr, __VA_ARGS__)
#define HLE_WRAP(a) void f_##a##_orig(Cpu *c); void hle_wrap_##a(Cpu *c)
#define BASE 0x7105304000ull
static u8 mem[0x10000]; static u64 now = 1000; static int fight, marks;
static void *at(u64 a) { if (a < BASE || a - BASE > sizeof mem - 8) abort(); return mem + (a - BASE); }
static u64 ld64(u64 a) { u64 v; memcpy(&v, at(a), 8); return v; }
static u32 ld32(u64 a) { u32 v; memcpy(&v, at(a), 4); return v; }
static u8 ld8(u64 a) { return *(u8 *)at(a); }
static void st8(u64 a, u8 v) { *(u8 *)at(a) = v; }
static ULONGLONG GetTickCount64(void) { return now; }
int game_fight_on(void) { return fight; }
static void os_wrote(u64 a, u64 n) { if (n != (marks++ & 1 ? 0x240 : 0x1c8)) abort(); at(a); }
#define P(T, a) ((T *)at(a))
%s
static void put(u64 a, u64 v, int n) { memcpy(at(a), &v, (size_t)n); }
static u64 seen; static u32 seen_colour;
/* the game's own: it puts its copy back with the mark only; a new select empties the panels and lets the controller go */
static void picked(void) { put(PANELS + PANEL_KIND, 0, 4); put(PANELS + PANEL_CHARA, 0xC1002B0EF9D43E1Bull, 8); st8(PANELS + PANEL_COLOUR, 5); put(PANELS + 0xe50, 0, 4); }
static void emptied(void) { memset(at(PANELS), 0, 0x2050); put(PANELS + PANEL_KIND, 3, 4); for (int i = 0; i < 8; i++) put(PANELS + 0xe50 + 0x240 * i, 0xffffffff, 4); }
void f_7102316c00_orig(Cpu *c) { if (!c->x[1] && ld8(SAVED_THERE)) { picked(); st8(SAVED_THERE, 0); } }
void f_710178c150_orig(Cpu *c) { (void)c; emptied(); }
void f_7101846880_orig(Cpu *c) {
    if (c->x[0] != 77) abort();
    seen = has_fighter(PANELS) && ld32(PANELS + 0xe50) == 0;
    seen_colour = seen ? ld8(PANELS + PANEL_COLOUR) : 0;
}
int main(int argc, char **argv) {
    /* p picked, 1 the search's waiting stage starts, f a frame of it, m the match is set up (the game's copy),
     * w waits in the room, l leaves it, e the panels are emptied, o a select starts, 2 it is Co-op's, s 31 s pass, z a fight is on, g a guest,
     * M a set's match is set up, x another mode's select is set up */
    (void)argc;
    put(MODE, 0x07010101, 4); put(SAVED_MODE, 0x07010101, 4); emptied();
    for (const char *p = argv[1]; *p; p++) {
        Cpu c; memset(&c, 0, sizeof c);
        if (*p == 'w') { c.x[1] = 1; hle_wrap_7102316c00(&c); }
        else if (*p == 'l') hle_wrap_7102316c00(&c);
        else if (*p == 'p') picked();
        else if (*p == '1') set_keep_take(1);
        else if (*p == 'f') set_keep_take(0);
        else if (*p == 'g') {   /* (in someone else's room: they are the first panel, this player the second) */
            picked(); memcpy(at(PANELS + 0x10 + 0x1c8), at(PANELS + 0x10), 0x1c8); memcpy(at(PANELS + 0xe50 + 0x240), at(PANELS + 0xe50), 0x240);
            st8(PANELS + PANEL_COLOUR, 3); put(PANELS + 0xe50, 0xffffffff, 4); st8(PANELS + 0x10 + 0x1c8, 1);
        }
        else if (*p == 'M') set_keep_match();
        else if (*p == 'x') { put(MODE, 0x07010100, 4); hle_wrap_710178c150(&c); put(MODE, 0x07010101, 4); }
        else if (*p == 'm') st8(SAVED_THERE, 1);
        else if (*p == 'e') hle_wrap_710178c150(&c);
        else if (*p == 'o') { c.x[0] = 77; hle_wrap_7101846880(&c); }
        else if (*p == '2') put(MODE, 0x07010102, 4);
        else if (*p == 's') now += 31000;
        else if (*p == 'z') fight = 1;
        else abort();
    }
    if (ld8(PANELS + 0x10)) abort();   /* (the first panel is station 0's) */
    printf("%%d %%u %%d\n", (int)seen, seen_colour, marks);
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Keep(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        code = (ROOT / 'runtime/hle_set_keep.c').read_text(encoding='utf-8')
        code = re.sub(r'^#include .*$', '', code, flags=re.M)
        cls.exe = build(cls.tmp.name, 'keep', SOURCE % code)

    def after(self, steps):
        """Whether the last select starts with a fighter chosen, and the costume."""
        r = subprocess.run([self.exe, steps], capture_output=True, text=True, check=True)
        fighter, costume, marks = map(int, r.stdout.split())
        self.written = marks == 2
        return fighter, costume

    def test_the_set_ends_on_the_stage_page(self):
        self.assertEqual(self.after('p1wwleo'), (1, 5))      # (the room is left over a few frames)
        self.assertTrue(self.written)
        self.assertEqual(self.after('p1zwwleo'), (0, 0))
        self.assertFalse(self.written)

    def test_picked_a_moment_after_the_stage_starts(self):
        self.assertEqual(self.after('1fpfleo'), (1, 5))

    def test_in_someone_elses_room(self):
        self.assertEqual(self.after('g1leo'), (1, 5))
        self.assertEqual(self.after('1fgfleo'), (1, 5))

    def test_the_other_player_gone(self):
        self.assertEqual(self.after('p1meo'), (1, 5))        # (no step put the game's copy back)

    def test_the_other_player_gone_and_the_room_not_left(self):
        self.assertEqual(self.after('p1Meo'), (1, 5))        # (r1-04: neither the room's step nor the game's copy)
        self.assertEqual(self.after('p1Meoeo'), (0, 0))      # (once)
        self.assertEqual(self.after('p1Mxeo'), (0, 0))       # (by way of another select)

    def test_a_later_game_of_the_set(self):
        self.assertEqual(self.after('p1Me1feo'), (1, 5))     # (its waiting stage has no fighter in the panels: the first pick stays)
        self.assertEqual(self.after('p1M1leo'), (1, 5))

    def test_rematch_no_is_as_before(self):
        self.assertEqual(self.after('p1mlo'), (1, 5))
        self.assertFalse(self.written)                       # (the game's own copy)

    def test_once(self):
        self.assertEqual(self.after('p1leoeo'), (0, 0))
        self.assertEqual(self.after('p1mloeo'), (0, 0))

    def test_not_otherwise(self):
        self.assertEqual(self.after('p1eo'), (0, 0))         # (a search given up: no room was left)
        self.assertEqual(self.after('p1lseo'), (0, 0))
        self.assertEqual(self.after('p1le2o'), (0, 0))
        self.assertEqual(self.after('pMeo'), (0, 0))         # (no search of Ranked's: nothing was kept)
        self.assertEqual(self.after('p1eo1leo'), (0, 0))      # (the search after it, without a fighter)


if __name__ == '__main__':
    unittest.main()
