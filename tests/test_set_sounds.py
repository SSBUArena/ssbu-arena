"""The stage page's sounds (runtime/set_sounds.h's rule, built alone with clang): which one, and once each. That the game plays
them only a match with the game shows."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE  # noqa: E402
from test_ranked_set import build  # noqa: E402

SOURCE = r'''#include <stdio.h>
#include "ranked_set.h"
#include "set_steps.h"
#include "set_sounds.h"
int main(void) {
    static const char *const SAID[SOUNDS] = {"-", "ban", "theirs", "back", "stage", "no", "point", "lands", "there"};
    SetSounds h = {0};
    SetSteps s = {0};
    while (scanf("%u %d %d %d %d %d %x %x %x %d", &s.id, &s.game, &s.step, &s.phase, &s.my_turn, &s.confirmed, &s.yours, &s.theirs, &s.marks, &s.stage) == 10)
        printf("%s ", SAID[set_sound(&h, &s)]);
    static const int IS[] = {0, 0, 1, 1, 2, 2, 0, 0, 2, 0, 1};   /* (once each; the first missed; the next game's) */
    static const int WANT[] = {0, 0, SOUND_POINT, 0, SOUND_LANDS, 0, 0, 0, SOUND_LANDS, 0, SOUND_POINT};
    int heard = 0;
    for (int i = 0; i < 11; i++) if (set_point_sound(&heard, IS[i]) != WANT[i]) return 2;
    for (int i = 1; i < SOUNDS; i++) if (!SOUND_NAME[i]) return 1;
    return 0;
}
'''
STRIKE, BAN, PICK, PLAY = 1, 2, 3, 4


@unittest.skipUnless(HAVE, 'no clang')
class Sounds(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(cls.tmp.name, 'sounds', SOURCE)

    def heard(self, *frames, id=1, game=1):
        """A frame: (step, phase, my turn, yours, theirs, marks[, confirmed[, stage[, game]]])."""
        said = []
        for step, phase, mine, yours, theirs, marks, *more in frames:
            confirmed, stage, of = (*more, *(0, -1, game)[len(more):])
            said.append(f'{id} {of} {step} {phase} {mine} {confirmed} {yours:x} {theirs:x} {marks:x} {stage}')
        r = subprocess.run([self.exe], input='\n'.join(said), capture_output=True, text=True, check=True)
        return r.stdout.split()

    def test_my_bans(self):
        """Each is heard as it is marked; not again when they are sent, nor when the marks are gone before they count."""
        self.assertEqual(self.heard((1, STRIKE, 1, 0, 0, 0), (1, STRIKE, 1, 0, 0, 1), (1, STRIKE, 1, 0, 0, 1), (1, STRIKE, 1, 0, 0, 3),
                                    (1, STRIKE, 1, 0, 0, 3, 1), (1, STRIKE, 1, 0, 0, 0, 1), (2, STRIKE, 0, 3, 0, 0)),
                         ['-', 'ban', '-', 'ban', '-', '-', '-'])

    def test_taken_back(self):
        self.assertEqual(self.heard((1, BAN, 1, 0, 0, 0), (1, BAN, 1, 0, 0, 1), (1, BAN, 1, 0, 0, 0), (1, BAN, 1, 0, 0, 1)),
                         ['-', 'ban', 'back', 'ban'])

    def test_their_bans(self):
        """Seen marked first, or only once they count; one they take back says nothing."""
        self.assertEqual(self.heard((1, STRIKE, 0, 0, 0, 0), (1, STRIKE, 0, 0, 0, 1), (1, STRIKE, 0, 0, 0, 0), (1, STRIKE, 0, 0, 0, 2),
                                    (2, STRIKE, 1, 0, 6, 0)),
                         ['-', 'theirs', '-', 'theirs', 'theirs'])

    def test_the_pick(self):
        """Once, whoever picks, and when the time ran out."""
        for mine in (0, 1):
            self.assertEqual(self.heard((3, PICK, mine, 1, 2, 0), (3, PICK, mine, 1, 2, 4), (4, PLAY, 0, 1, 2, 0, 0, 2)), ['-', 'stage', '-'])
        self.assertEqual(self.heard((3, PICK, 1, 1, 2, 0), (4, PLAY, 0, 1, 2, 0, 0, 2)), ['-', 'stage'])

    def test_what_was_there(self):
        """Nothing for what had gone when the page came up, nor when the next game's begins."""
        self.assertEqual(self.heard((2, STRIKE, 1, 1, 6, 0), (2, STRIKE, 1, 1, 6, 8), (3, BAN, 0, 0, 0, 0, 0, -1, 2), (3, BAN, 0, 0, 0, 1, 0, -1, 2)),
                         ['-', 'ban', '-', 'theirs'])
        self.assertEqual(self.heard((1, STRIKE, 1, 0, 0, 1), id=0), ['-'])


if __name__ == '__main__':
    unittest.main()
