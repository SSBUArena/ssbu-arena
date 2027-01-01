"""Ranked as best-of-3 sets, the rules alone (runtime/ranked_set.h): which stages may be marked, the cursor's way over the tiles, what a
SET_STATE of the lobby may say. No game files, no network.
  python -B -m unittest tests/test_ranked_set.py
Compiler as the other tests here (src_cut.py: RECOMP_CLANG, INCLUDE, LIB); RECOMP_TEST_FLAGS: more flags for it, such as -fuse-ld=lld."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import CLANG, HAVE, ROOT  # noqa: E402

CONFIRM_AT = 6


def build(folder, name, code, *sources, libs=()):
    """Compiles code with those of runtime's sources into one small program; its path."""
    c, exe = Path(folder, name + '.c'), str(Path(folder, name + '.exe'))
    c.write_text(code, encoding='utf-8')
    r = subprocess.run([CLANG, '-O1', '-w', '-fno-strict-aliasing', *os.environ.get('RECOMP_TEST_FLAGS', '').split(), '-I', str(ROOT / 'runtime'), str(c),
                        *(str(ROOT / 'runtime' / s) for s in sources), '-o', exe, *('-l' + n for n in libs)], capture_output=True, text=True, errors='replace', cwd=folder)
    if r.returncode:
        raise AssertionError(r.stdout + r.stderr)
    return exe


SOURCE = r'''#include <stdio.h>
#include "ranked_set.h"
int main(void) {
    char what[16];
    int a, b, c, d, e;
    while (scanf("%15s", what) == 1) {
        if (!strcmp(what, "toggle") && scanf("%d %d %d %d", &a, &b, &c, &d) == 4) printf("%u\n", rs_toggle(a, b, c, d));
        else if (!strcmp(what, "move") && scanf("%d %d %d %d %d", &a, &b, &c, &d, &e) == 5) printf("%d\n", rs_move(a, b, c, d, e));
        else if (!strcmp(what, "first") && scanf("%d %d", &a, &b) == 2) printf("%u\n", rs_first(a, b));
        else if (!strcmp(what, "allowed") && scanf("%d %d %d", &a, &b, &c) == 3) printf("%u\n", rs_allowed(a, b, c));
        else if (!strcmp(what, "newer") && scanf("%d %d", &a, &b) == 2) printf("%d\n", rs_step_newer(a, b));
        else if (!strcmp(what, "void") && scanf("%d %d %d", &a, &b, &c) == 3) {
            RankedState s = {.phase = a, .why = b, .stage = c};
            printf("%d|%s\n", rs_void_why(&s), rs_void_text(rs_void_why(&s)));
        } else if (!strcmp(what, "late") && scanf("%d %d %d %d", &a, &b, &c, &d) == 4) printf("%d\n", rs_over_late(a, b, c, d));
        else if (!strcmp(what, "time") && scanf("%15s", what) == 1) printf("%d\n", rs_time(strcmp(what, "-") ? what : NULL));
        else if (!strcmp(what, "stage") && scanf("%d", &a) == 1) printf("%s|%s\n", RANKED_STAGES[a].name, RANKED_STAGES[a].key);
        else if (!strcmp(what, "sizes")) printf("%d %d %d %d\n", RS_STAGES, RS_STARTERS, RS_ALL, (int)(sizeof RANKED_STAGES / sizeof *RANKED_STAGES));
        else return 1;
    }
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'no clang')
class Rule(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(cls.tmp.name, 'rule', SOURCE)

    def ask(self, *lines):
        return subprocess.run([self.exe], input='\n'.join(lines), capture_output=True, text=True, check=True).stdout.splitlines()

    def test_stages(self):
        """In the lobby's order: a stage's number is its bit. The first five are the starters."""
        self.assertEqual(self.ask('sizes'), ['6 5 63 6'])
        self.assertEqual(self.ask(*(f'stage {i}' for i in range(6))), [
            'Battlefield|battle_field', 'Small Battlefield|battle_field_s', 'Pokemon Stadium 2|poke_stadium2',
            'Smashville|animal_village', 'Town & City|animal_city', 'Final Destination|end'])

    def test_time(self):
        """7:00, but for a shorter test time."""
        times = {'-': 420, '60': 60, '1': 1, '419': 419, '0': 420, '420': 420, '99999999999999': 420, '-5': 420, '30s': 420}
        self.assertEqual(self.ask(*(f'time {t}' for t in times)), [str(n) for n in times.values()])

    def test_marks(self):
        for marks, at, allowed, n, after in ((0, 1, 0x1F, 1, 2), (2, 1, 0x1F, 1, 0),   # marked, and taken back
                                             (2, 3, 0x1F, 1, 8),                        # one to mark: another replaces it
                                             (2, 3, 0x1F, 2, 10), (10, 4, 0x1F, 2, 10), # two: a third is not taken
                                             (0, 5, 0x3F, 1, 32),                       # Final Destination, after game 1
                                             (0, 3, 0x18, 1, 8), (8, 4, 0x18, 1, 16), (0, 0, 0x18, 1, 0),   # game 1's pick: one of the last two, no struck one
                                             (0, 5, 0x1F, 1, 0), (0, 6, 0xFF, 1, 0), (0, -1, 0x3F, 1, 0)):   # closed; no stage
            with self.subTest(marks=marks, at=at):
                self.assertEqual(self.ask(f'toggle {marks} {at} {allowed} {n}'), [str(after)])

    def test_allowed(self):
        """Never a stage beyond the six, whatever the lobby left open."""
        self.assertEqual(self.ask('allowed 0 0 0', 'allowed 0 0 32', 'allowed 1 6 32', 'allowed 0 3 0'), ['63', '31', '24', '60'])

    def test_cursor(self):
        """Five starters in a row, Final Destination under their middle, Confirm under it."""
        for at, dx, dy, allowed, ready, to in ((0, 1, 0, 0x3F, 0, 1), (0, 1, 0, 0x39, 0, 3),   # the next open one
                                               (4, 1, 0, 0x3F, 0, 4), (0, -1, 0, 0x3F, 0, 0), (5, -1, 0, 0x3F, 0, 5), (5, 1, 0, 0x3F, 0, 5),
                                               (0, 0, 1, 0x3F, 0, 5), (2, 0, 1, 0x3F, 0, 5), (4, 0, 1, 0x3F, 0, 5),
                                               (5, 0, -1, 0x3F, 0, 2), (5, 0, -1, 0x39, 0, 3), (5, 0, -1, 0x21, 0, 0),
                                               (3, 1, 0, 0x18, 0, 4), (4, -1, 0, 0x18, 0, 3), (3, -1, 0, 0x18, 0, 3), (3, 0, 1, 0x18, 0, 3),   # game 1's last two
                                               (2, 0, 1, 0x1F, 0, 2),      # nothing open below
                                               (2, 0, 1, 0x1F, 1, CONFIRM_AT), (5, 0, 1, 0x3F, 0, 5), (5, 0, 1, 0x3F, 1, CONFIRM_AT),
                                               (CONFIRM_AT, 0, -1, 0x3F, 1, 5), (CONFIRM_AT, 0, -1, 0x1F, 1, 2), (CONFIRM_AT, 1, 0, 0x3F, 1, CONFIRM_AT)):
            with self.subTest(at=at, dx=dx, dy=dy, allowed=allowed, ready=ready):
                self.assertEqual(self.ask(f'move {at} {dx} {dy} {allowed} {ready}'), [str(to)])

    def test_bot_and_steps(self):
        self.assertEqual(self.ask('first 63 2', 'first 28 2', 'first 4 1', 'first 4 2'), ['3', '12', '4', '4'])
        self.assertEqual(self.ask('newer 5 5', 'newer 6 5', 'newer 4 5', 'newer 1 65535', 'newer 65535 1'), ['1', '1', '0', '1', '0'])

    def test_void(self):
        """A void set's reason is in the stage byte of its end, 255 or 0 for none; no other end has one."""
        self.assertEqual(self.ask('void 6 5 1', 'void 6 5 2', 'void 6 5 3', 'void 6 5 4'),
                         ['1|No winner', '2|Opponent was gone', '3|Both players left', '4|Could not connect'])
        self.assertEqual(self.ask('void 6 5 255', 'void 6 5 0', 'void 6 5 5', 'void 6 1 1', 'void 4 5 1'), ['0|'] * 5)

    def test_late_end(self):
        """The end of the set told last, again: late once there is another set, or none; not while it is that one."""
        self.assertEqual(self.ask('late 6 7 7 8', 'late 6 7 7 0', 'late 6 7 7 7', 'late 6 8 7 8', 'late 6 8 7 7', 'late 4 7 7 8'),
                         ['1', '1', '0', '0', '0', '0'])


if __name__ == '__main__':
    unittest.main()
