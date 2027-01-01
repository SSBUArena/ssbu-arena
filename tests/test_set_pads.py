"""What a set takes of this player's pad before the game and the rollback have it, and what is done while a set's fight waits for the other
player's (runtime/os_port.c, os_pads and os_fight_waits), with everything around them made up.
  python -B -m unittest tests/test_set_pads.py        (compiler: test_ranked_set.py)"""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT, cut, region  # noqa: E402
from test_ranked_set import build  # noqa: E402

HARNESS = r'''
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "os_types.h"
#include "net_set.h"
#include "ranked_set.h"
#include "set_vote.h"
#include "gpu_set.h"
#include "set_way_out.h"
#include "hle_set_select.h"
static int hooked = 1, covered, up, tell, ok, menu, given, held, look, guide, board, waits = -1, shown, tells; static NetSet set; static u64 now = 1000000000ull;
#define os_log(...) ((void)0)
u64 rt_now_ns(void) { return now; }
int os_sets_hooked(void) { return hooked; }
static u32 mode = 0x07010101;
#define GA(a) (a)
static u32 ld32(u64 a) { return a == 0x71053040f0ull ? mode : 0; }
int net_set_get(NetSet *s) { *s = set; return 1; }
int set_screen_up(void) { return up; } void set_screen_pad(u64 b, i32 x, i32 y) { (void)b; (void)x; (void)y; }
int set_tell_up(void) { return tell; } int set_tell_leaves(void) { return ok; }
int set_tell_pad(unsigned id, unsigned long long *b, int *x, int *y) { (void)id; (void)x; (void)y; tells++; if (tell) *b = 0; return tell; }
void set_vote_pad(uint32_t id, uint64_t *b, int32_t *x, int32_t *y) { (void)id; if (menu) { *b = 0; *x = *y = 0; } }
int set_menu_holds(uint32_t id) { (void)id; return menu; }
int set_cover_presses(void) { return covered; }
int set_given_up(int32_t *x, uint64_t *b) { if (given) { *x = -32767; *b = 4; } return given; }
void set_slices_pad(uint32_t id, uint64_t *b, int32_t *x, int32_t *y) { (void)id; (void)b; (void)x; (void)y; }
int set_guide_pad(unsigned id, unsigned long long *b, int *x, int *y) { (void)id; if (guide) *b = 0, *x = *y = 0; return guide; }
int ranked_board_pad(unsigned id, unsigned long long *b, int *x, int *y) { (void)id; if (board) *b = 0, *x = *y = 0; return board; }
void set_banner_pad(unsigned id, unsigned long long *b) { (void)id; (void)b; }
int set_between_held(void) { return held; } int set_way_press(void) { return WAY_NONE; }
void set_fight_waits(int on) { waits = on; } int gfx_present_again(void) { shown++; return 1; }
int nnhid_look(uint64_t *b, int st[4]) { *b = 1; st[0] = st[1] = 0; return look; }
%s
static void pad(const char *what, u32 id) {
    u64 b = 0x43; int lx = 11, ly = 12, rx = 13, ry = 14; unsigned lt = 15, rt = 16;
    os_pads(id, &b, &lx, &ly, &rx, &ry, &lt, &rt);
    printf("%%s: %%x %%d %%d %%d %%d %%u %%u\n", what, (unsigned)b, lx, ly, rx, ry, lt, rt);
}
int main(void) {
    hooked = 0; menu = given = tell = 1; pad("no sets", 0); hooked = -1; pad("not in", 0); hooked = 1; pad("another pad", 1); menu = given = tell = 0;
    pad("nothing up", 0); menu = 1; pad("menu", 0); menu = 0; tell = 1; pad("window", 0); tell = 0; given = 1; pad("given up", 0); given = 0; guide = 1; pad("tutorial", 0); guide = 0; board = 1; pad("leaderboard", 0); board = 0;
    covered = 1; pad("covered", 0); covered = 0; { u64 b = 0; int z = 0; unsigned t = 0; covered = 1; os_pads(0, &b, &z, &z, &z, &z, &t, &t); covered = 0; printf("covered, nothing held: %%x\n", (unsigned)b); }
    hooked = 0; os_fight_waits(5000, 1); set.id = 3; set.phase = RS_OVER; set.why = RS_WHY_THEY_LEFT; ok = 1; printf("no sets %%d %%d %%d\n", waits, shown, os_fight_left());
    hooked = 1; ok = 0; tells = 0;
    os_fight_waits(-1, 1); printf("not known %%d %%d\n", waits, shown);
    os_fight_waits(900, 1); printf("a moment %%d %%d\n", waits, shown);
    for (int i = 0; i < 100; i++, now += 1000000) os_fight_waits(1000 + i, 1);
    printf("stands %%d %%d %%d\n", waits, shown, tells);
    tell = 1; now += 20000000; os_fight_waits(1200, 1); printf("scripts %%d\n", tells);
    look = 1; now += 20000000; os_fight_waits(1220, 1); printf("window %%d\n", tells);
    shown = 0; now += 20000000; os_fight_waits(6000, 0); printf("goes on alone %%d %%d\n", waits, shown);
    os_fight_waits(3, 0); printf("back %%d\n", waits);
    printf("left %%d", os_fight_left()); set.why = RS_WHY_YOU_LEFT; printf(" %%d", os_fight_left()); set.why = RS_WHY_THEY_LEFT; set.phase = RS_PLAY; printf(" %%d", os_fight_left());
    ok = 1; printf(" %%d\n", os_fight_left());
    #define ANY printf(" %%d", os_pads_any())
    printf("any"); ANY; os_pads_select(1); ANY; mode = 0x07070000; ANY; hooked = 0; ANY; hooked = 1; mode = 0x01000000; ANY; mode = 0x07010101; os_pads_select(0); ANY; printf("\n");
    return 0;
}
'''

# the hold between two games as gpu_set.c has it, with no picture ever drawn: how long the game gets no pads
HOLD = r'''
static u64 clock_ms = 5000;
#define QueryPerformanceFrequency(f) ((f)->QuadPart = 1000)
#define QueryPerformanceCounter(t) ((t)->QuadPart = (LONGLONG)clock_ms)
static volatile LONG way_out_on, between_read; static volatile LONG64 between_at;
int ranked_sets_on(void) { return 1; } int set_closed(void) { return 0; } int set_enter_black(void) { return 0; } static int black_stood(int ms, int w) { return 0; }
'''
HOLD_MAIN = r'''
static int still_for(void) {
    u64 from = clock_ms, b; int lx, ly, rx, ry; unsigned lt, rt;
    for (; clock_ms < from + 200000; clock_ms += 16) { b = 1; lx = 9; ly = rx = ry = 0; lt = rt = 0; os_pads(0, &b, &lx, &ly, &rx, &ry, &lt, &rt); if (b == 1 && lx == 9) break; if (b || lx) return -1; }
    return (int)(clock_ms - from);
}
int main(void) {
    printf("none %d\n", still_for());
    set_between_begin(1, 1, 0, 1); int ms = still_for();
    printf("held %d limit %d after follow's %d\n", ms >= BETWEEN_HELD_MS && ms <= BETWEEN_HELD_MS + 32, BETWEEN_HELD_MS <= 60000, BETWEEN_HELD_MS > BETWEEN_MAX_MS && BETWEEN_HELD_MS > BETWEEN_WAY_MS);
    printf("then %d %d\n", still_for(), set_between_drawn());
    set_between_begin(0, 1, 1, 2); clock_ms += 40000; way_out_on = 1; ms = still_for(); printf("the way out %d %d\n", ms >= 4900 && ms < 5100, (int)way_out_on);
    set_between_begin(0, 1, 1, 2); clock_ms += 100; set_between_end("a page"); printf("ended %d\n", still_for());
    return 0;
}
'''
PAGES = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_options.h"
static GfxOptions o; const GfxOptions *gfx_options(void) { return &o; }
%s
int main(int n, char **a) { o.renderer = n > 1; printf("%%s", no_pages() ? no_pages() : "-"); return 0; }
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Pads(unittest.TestCase):
    def test_pads(self):
        code = (ROOT / 'runtime/os_port.c').read_text(encoding='utf-8')
        with tempfile.TemporaryDirectory() as d:
            exe = build(d, 'pads', HARNESS % code[code.index("/* ---- a set's fight whose other player isn't heard ---- */"):])
            r = subprocess.run([exe], capture_output=True, text=True)
        its_own = '43 11 12 13 14 15 16'
        self.assertEqual((r.returncode, r.stdout.splitlines()), (0, [
            f'no sets: {its_own}', f'not in: {its_own}', f'another pad: {its_own}', f'nothing up: {its_own}',
            'menu: 0 0 0 0 0 0 0', 'window: 0 0 0 0 0 0 0', 'given up: 4 -32767 0 0 0 0 0', 'tutorial: 0 0 0 0 0 0 0', 'leaderboard: 0 0 0 0 0 0 0',
            f'covered: {its_own}', 'covered, nothing held: 1',
            'no sets -1 0 0', 'not known 0 0', 'a moment 0 0', 'stands 1 7 0', 'scripts 0', 'window 1', 'goes on alone 1 0', 'back 0', 'left 1 0 0 1', 'any 0 1 1 0 0 0']))
        nnhid = (ROOT / 'runtime/nnhid.c').read_text(encoding='utf-8')
        self.assertEqual(nnhid.count('|| os_pads_any()) && pad_any_on();'), 1)

    def test_the_hold_ends(self):
        """Between two games: the pads are the game's again after a time, also when no picture is drawn that would end the hold."""
        stub = 'int set_between_held(void) { return held; } '
        self.assertIn(stub, HARNESS)
        code = HARNESS[:HARNESS.index('static void pad(')].replace(stub, 'int set_page_enter(void) { return 1; } ') % (
            HOLD + region('gpu_set.c', 'enum { BETWEEN_WAY_MS', 'int set_between_shown') + cut('os_port.c', 'void os_pads('))
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run([build(d, 'hold', code + HOLD_MAIN)], capture_output=True, text=True)
        self.assertEqual((r.returncode, r.stdout.splitlines()), (0, ['none 0', "held 1 limit 1 after follow's 1", 'then 0 0', 'the way out 1 0', 'ended 0']))

    def test_no_sets_without_pages(self):
        with tempfile.TemporaryDirectory() as d:
            exe = build(d, 'pages', PAGES % cut('os_port.c', 'static const char *no_pages('))
            clean = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
            says = lambda *a, **env: subprocess.run([exe, *a], env={**clean, **env}, capture_output=True, text=True, check=True).stdout
            self.assertEqual([says(), says(SSBU_RENDERER='vk'), says('gl', SSBU_RENDERER='vk'), says(SSBU_SET_PAGE_TEST='0')], ['-'] * 4)
            for got in (says('gl'), says(SSBU_RENDERER='gl')):
                self.assertIn('OpenGL', got)
            self.assertIn('SSBU_SET_PAGE_TEST', says(SSBU_SET_PAGE_TEST='1'))


if __name__ == '__main__':
    unittest.main()
