"""Left and right on a Ranked set's stage page (runtime/hle_set_select.c, as it is): nothing moves, and so nothing is heard, while the
point for the game before is awarded, before the page is up, or from what was held meanwhile; then a press moves. Compiler: src_cut.py.
  python -B -m unittest tests/test_set_cursor.py"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, cut, region, run  # noqa: E402

CODE = r'''
#include <stdio.h>
#include <windows.h>
#include "os_types.h"
#include "ranked_set.h"
#include "set_steps.h"
typedef struct { u64 x[31]; } Cpu;
static volatile LONG slices_dir, slices_tap;
static volatile LONG64 slices_at;
static u32 ticks;
static SetSteps now;
static int out, point, held, moved, up = 1;      /* moved: the game's hand was sent on, which is what is heard */
int set_board_point(void) { return point; }
int set_between_held(void) { return held; }
int set_page_slices(void) { return 1; }
#define HAND_TILE 1
static void rt_call(Cpu *c, u64 f) { moved++; }
static void picture(Cpu *c, u64 ui, int tile) {}
static int stage_tile(u64 ui, int stage) { return stage; }
%s
static void go(const char *say, int keys, int frames) {
    static Cpu c;
    moved = 0;
    for (int i = 0; i < frames; i++) {
        u64 b = (u64)keys; i32 x = 0, y = 0;
        set_slices_pad(0, &b, &x, &y);
        ticks++;
        slices_frame(&c, 0);
        if (b) printf("LEFT TO THE GAME ");
    }
    printf("%%s %%d %%d %%d\n", say, slice.stage, moved, set_hand_put());
}
int main(void) {
    enum { LEFT = 1 << 12, RIGHT = 1 << 14 };
    now.can_act = 1; now.phase = RS_BAN; now.allowed = 0x3f; slice.stage = -1;
    slices_at = (LONG64)GetTickCount64();
    held = 1; go("held", 0, 2);
    go("held-right", RIGHT, 60);
    held = 0; point = 1; go("point-held", RIGHT, 60);
    go("point-let-go", 0, 2); go("point-right", RIGHT, 2); go("point-let-go", 0, 2); go("point-left", LEFT, 60);
    point = 2; go("lands", LEFT, 60);
    point = 0; go("over-still-held", LEFT, 60);
    go("let-go", 0, 2); go("right", RIGHT, 2); go("right-held", RIGHT, 30);
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'no clang')
class Cursor(unittest.TestCase):
    def test_still_while_the_point_is_awarded(self):
        body = region('hle_set_select.c', 'enum { SLICE_WAIT', 'static void picture(') + cut('hle_set_select.c', 'void set_slices_pad(') + region('hle_set_select.c', 'static int hand_put;', 'static int slices_frame(') + cut('hle_set_select.c', 'static int slices_frame(')
        got = [line.split() for line in run(CODE % body)[0].splitlines()]
        self.assertEqual(got[0], ['held', '0', '1', '1'])      # (it is put on the first open stage, before the page is up)
        for name, stage, moved, put in got[1:10]:
            self.assertEqual((stage, moved, put), ('0', '0', '1'), name)     # (put there: its sound is left out)
        self.assertEqual(got[10], ['right', '1', '1', '0'])      # (a press: heard)
        self.assertGreater(int(got[11][1]), 1)            # (held down it goes on)


if __name__ == '__main__':
    unittest.main()
