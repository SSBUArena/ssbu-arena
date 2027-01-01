"""The lobby's ratings on the fighter select (runtime/online_mastery.c online_mastery_ratings, as it is): each fighter's row has its own,
also after a new start of the game and after a set without a VERDICT. Compiler: src_cut.py.
  python -B -m unittest tests/test_set_ratings.py"""
import re
import struct
import sys
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, cut, run, source  # noqa: E402

C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
static void ms_load(void) {}
%s
int main(int argc, char **argv) {
    for (int a = 1; a < argc; a++) {
        uint8_t b[2048]; int n = 0;
        for (const char *s = argv[a]; *s; s += 2) { unsigned v; sscanf(s, "%%2x", &v); b[n++] = (uint8_t)v; }
        online_mastery_ratings(b, n);
        printf("-\n");
    }
    for (int i = 0; i < g_nrkf; i++) printf("%%s %%d %%d peak %%d emblem %%d\n", g_rkf[i].key, g_rkf[i].rating, g_rkf[i].games, g_rkf[i].peak, g_rkf[i].emb);
    return 0;
}
'''


def names():
    s = '\n'.join(source('online_mastery.c'))
    a, b = s.index('static const char *const MS_NAMES'), s.index('#define MS_NF')
    c, d = s.index('static const char *const MS_PARTS'), s.index('static uint64_t ms_hash40')
    return s[a:b] + s[b:s.index('\n', b)] + '\n' + s[c:d]


def message(*rows):
    out = bytes([len(rows)])
    for key, rating, games, tier in rows:
        name = f'ui_chara_{key}'.encode()
        out += bytes([len(name)]) + struct.pack('>I', zlib.crc32(name)) + struct.pack('>HHBB', rating, games, tier, 5)
    return out.hex()


@unittest.skipUnless(HAVE, 'no clang')
class Ratings(unittest.TestCase):
    def say(self, *messages):
        f = 'online_mastery.c'
        s = '\n'.join(source(f))
        table = s[s.index('typedef struct { char key[24]; int rating'):s.index('int online_mastery_per_fighter(void)')]
        code = names() + ''.join(cut(f, x) for x in ('static uint64_t ms_hash40(', 'static const char *ms_key_of_chara(')) + table + ''.join(
            cut(f, x) for x in ('static void rkf_put_locked(', 'static int rkf_get(', 'void online_mastery_fighter_verdict(', 'void online_mastery_ratings('))
        out, = run(C % code, (messages, {}))
        return out.splitlines()

    def test_each_fighter_has_its_own(self):
        got = self.say(message(('mario', 1531, 2, 0), ('kirby', 1712, 9, 5), ('sora', 1, 1, 1)))
        self.assertEqual(got[-2:], ['mario 1531 2 peak 1531 emblem 0', 'kirby 1712 9 peak 1712 emblem 5'])

    def test_said_again_and_changed(self):
        one = message(('mario', 1531, 2, 0))
        got = self.say(one, one, message(('mario', 1515, 3, 0)))
        self.assertEqual([bool(re.match(r'\[mastery\] ranked mario', line)) for line in got], [True, False, False, True, False, False])
        self.assertEqual(got[-1], 'mario 1515 3 peak 1531 emblem 0')

    def test_cut_short(self):
        self.assertEqual(self.say(message(('mario', 1531, 2, 0))[:-2], '00'), ['-', '-'])

    def test_only_with_sets_on(self):
        s = '\n'.join(source('net_relay.c'))
        self.assertIn('if (g_joined && ranked_sets_on()) { void online_mastery_ratings(', s[s.index('case NET_SET_RATINGS:'):][:260])


if __name__ == '__main__':
    unittest.main()
