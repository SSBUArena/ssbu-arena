"""Where a fight's damage panels are, for the stars of a Ranked set, and whether it has begun (runtime/hle_set_panels.c), with made-up
layouts: read as the game places its layout, nothing of it once the panels are given back and another layout has their root's address,
and nothing at all without a set's fight or in a pass that is run again. The players' names (hle_fight_names.c) go in before that, for
a layout's root alone, in a fight's scene.
  python -B -m unittest tests/test_set_panels.py        (compiler: test_ranked_set.py)"""
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import subprocess  # noqa: E402
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

HARNESS = r'''
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "os_types.h"
#include "gpu_set.h"
typedef struct { u64 x[32]; } Cpu;
#define HLE_WRAP(a) void f_##a##_orig(Cpu *c); void hle_wrap_##a(Cpu *c)
static u64 camera = 1; static int placed, names, at_placed; static u64 named;
void fight_names_frame(Cpu *c, u64 root) { (void)c; names++; named = root; at_placed = placed; }
static int fight, phase, hooked = 1, reads;
#define GA(a) ((u64)(uintptr_t)&camera)
#define P(t, a) ((t *)(uintptr_t)(a))
static u64 ld64(u64 a) { reads++; return *P(u64, a); }
static u8 ld8(u64 a) { reads++; return *P(u8, a); }
static float ldf(u64 a) { reads++; return *P(float, a); }
int os_sets_hooked(void) { return hooked; }
int set_in_fight(void) { return fight; }
int r1_ra_phase(void) { return phase; }
static u8 impl[0x100]; static u64 impl_at, mgr;
uint64_t hook_address(const char *n) { (void)n; mgr = (u64)(uintptr_t)&impl_at; impl_at = (u64)(uintptr_t)impl; return (u64)(uintptr_t)&mgr; }
%s
void f_7100058700_orig(Cpu *c) { (void)c; placed++; }
static void links(u64 root, const u64 *panes, int n) {
    u64 last = root + 0x20;
    for (int i = 0; i < n; i++) { *P(u64, last + 8) = panes[i] + 8; last = panes[i] + 8; }
    *P(u64, last + 8) = root + 0x20;
}
static u64 pane(const char *name, u64 parent, float x) {
    u64 p = (u64)(uintptr_t)VirtualAlloc(NULL, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    strcpy(P(char, p + 0xb0), name);
    *P(u64, p + 0x18) = parent; *P(u8, p + 0x58) = 1; *P(u8, p + 0x59) = 255;
    *P(float, p + 0x30) = x; *P(float, p + 0x34) = -400; *P(float, p + 0x48) = 1;
    return p;
}
static void calc(u64 at) { Cpu c = {{at}}; hle_wrap_7100058700(&c); }
static void say(const char *what) {
    SetHudPlace p;
    int seen = set_panels_look(&p);
    printf("%%s: %%d %%g %%g on %%d\n", what, seen, p.x[0], p.x[1], game_fight_on());
}
int main(void) {
    u64 root = pane("root", 0, 0), other = pane("x", root, 0), p1 = pane("p1", root, -300), p2 = pane("p2", root, 300);
    u64 two[] = {other, p1, p2}, menu[] = {other};
    links(root, two, 3);
    impl[0xd2] = 1;
    camera = 0; calc(root); printf("no fight's scene: %%d named\n", names); camera = 1;
    reads = 0; calc(root); say("no set's fight"); printf("%%d named, before it is placed %%d\n", names, named == root && at_placed == placed - 1);   /* (the names are there before GO!) */
    fight = 1; phase = 2; reads = 0; calc(root); printf("%%d reads\n", reads); say("run again");
    phase = 0; calc(p1); say("a pane alone"); printf("%%d named\n", names);
    impl[0xd2] = 0; calc(root); say("before its GO");
    impl[0xd2] = 1; calc(root); say("begun");
    *P(u8, p2 + 0x58) = 0; calc(root); say("one is hidden");
    *P(u8, p2 + 0x58) = 1; *P(float, p1 + 0x34) = -100; calc(root); say("not down there yet");
    *P(float, p1 + 0x34) = -400; *P(u8, root + 0x59) = 51; calc(root);
    { SetHudPlace p; set_panels_look(&p); printf("alpha %%.2f\n", p.a[0]); }
    *P(u8, root + 0x59) = 255; calc(root);
    links(root, menu, 1);                                   /* another layout at the root's address; the panels given back */
    VirtualFree(P(void, p1), 0x1000, MEM_DECOMMIT);
    VirtualFree(P(void, p2), 0x1000, MEM_DECOMMIT);
    calc(root); say("given back");                          /* (what was seen last, for a second) */
    camera = 0; say("no fight's scene"); camera = 1;
    p1 = pane("p1", root, -200); p2 = pane("p2", root, 200);   /* the next fight's */
    u64 next[] = {p1, p2};
    links(root, next, 2);
    calc(root); say("the next");
    fight = 0; calc(p1); say("over");
    hooked = -1; say("no sets");
    printf("%%d placed\n", placed);
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Panels(unittest.TestCase):
    def test_panels(self):
        code = (ROOT / 'runtime/hle_set_panels.c').read_text(encoding='utf-8')
        with tempfile.TemporaryDirectory() as d:
            exe = build(d, 'panels', HARNESS % re.sub(r'^#include .*$', '', code, flags=re.M))
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual((r.returncode, r.stdout.splitlines()), (0, [
            "no fight's scene: 0 named", "no set's fight: 0 0 0 on 0", '1 named, before it is placed 1', '0 reads', 'run again: 0 0 0 on 0', 'a pane alone: 0 0 0 on 0', '1 named', 'before its GO: 1 -300 300 on 0',
            'begun: 1 -300 300 on 1', 'one is hidden: 0 -300 300 on 1', 'not down there yet: 0 -300 300 on 1', 'alpha 0.20', 'given back: 1 -300 300 on 1',
            "no fight's scene: -1 0 0 on 1", 'the next: 1 -200 200 on 1', 'over: 1 -200 200 on 0', 'no sets: -1 0 0 on 0', '13 placed']))


if __name__ == '__main__':
    unittest.main()
