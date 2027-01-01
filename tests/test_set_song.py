"""The stage page's own song (runtime/set_song.h's rule, built alone with clang): once from its start when the page is first seen,
out once as it closes, and what else asks for music meanwhile. That the game plays it only a match with the game shows."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE  # noqa: E402
from test_ranked_set import build  # noqa: E402

SOURCE = r'''#include <stdio.h>
#include "set_song.h"
int main(void) {
    int is = 0, seen, closing;
    char k;
    while (scanf(" %c", &k) == 1) {
        if (k == 'n') { is = SONG_OFF; continue; }   /* (the next page) */
        seen = k != 'l'; closing = k == 'c' || k == 'x';
        if (k == 'x') seen = 0;
        static const char SAID[] = "-<>";
        printf("%c", SAID[song_frame(&is, seen, closing)]);
    }
    printf(" %d%d%d%d%d%d %llx", song_keeps_menus_out(0), song_keeps_menus_out(SONG_GONE), song_keeps_menus_out(SONG_GONE + 1),
           song_keeps_playing(SONG_ON, 3), song_keeps_playing(SONG_OVER, 0), song_keeps_playing(SONG_OFF, 0) || song_keeps_playing(SONG_ON, SONG_GONE + 1),
           (unsigned long long)SONG_ID);
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'no clang')
class Song(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(cls.tmp.name, 'song', SOURCE)

    def said(self, frames):
        """l the page loads, s it is seen, c it closes, x it closes unseen, n the next page: < starts, > fades out."""
        return subprocess.run([self.exe], input=frames, capture_output=True, text=True, check=True).stdout.split()

    def test_from_its_start_on_every_page(self):
        self.assertEqual(self.said('lllsssccc')[0], '---<--> --'.replace(' ', ''))
        self.assertEqual(self.said('lsscc n lsscc')[0], '-<->--<->-')

    def test_a_page_never_seen_has_none(self):
        self.assertEqual(self.said('lllxx')[0], '-----')

    def test_what_else_asks_for_music(self):
        self.assertEqual(self.said('l')[1], '110100')   # (the menus' song: kept out before the page is seen too, not once its match is gone)

    def test_the_song(self):
        name = b'ui_bgm_crs2_07_vs_table'
        self.assertEqual(int(self.said('l')[2], 16), 0xd9ffff << 40 | len(name) << 32 | zlib.crc32(name))


if __name__ == '__main__':
    unittest.main()
