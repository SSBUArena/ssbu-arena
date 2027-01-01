"""The stage of a Ranked set's match is the same on both games, its music too (runtime/debug_mode.c, set_agreed_stage and the hook that
makes the stage's parameters from the choice, both as they are). The game's own function is a stand-in: number, form and music out of the
choice's entry. The prep check itself is not touched: with another stage the two games still differ.
  python -B -m unittest tests/test_set_stage_agreed.py        (compiler: src_cut.py)"""
import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, cut, run, source  # noqa: E402

CODE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t x[31]; } Ctx;
typedef void (*ImportFn)(Ctx *);
typedef struct { int game, stage; } SetMatch;
static uint8_t mem[0x40000];
#define GA(a) ((a) == 0x71053097c0ULL ? 0x100ull : (a) == 0x7105309968ULL ? 0x80ull : 0ull)
#define MELEE_INFO 0x1000ull
#define ONLINE_MATCH_MM(mm) ((mm) == 14 || (mm) == 16)
static uint8_t rd8(uint64_t a) { return mem[a]; }
static uint32_t rd32(uint64_t a) { uint32_t v; memcpy(&v, mem + a, 4); return v; }
static uint64_t rd64(uint64_t a) { uint64_t v; memcpy(&v, mem + a, 8); return v; }
static void wr8(uint64_t a, uint8_t v) { mem[a] = v; }
static void wr32(uint64_t a, uint32_t v) { memcpy(mem + a, &v, 4); }
static int set = 1, place;
static int set_match(SetMatch *m) { (void)m; return set; }
static const char *set_match_stage(void) { return "stage"; }
static void game(Ctx *c) {
    uint64_t sel = 0x100 + 0x20 * rd32(0x80), out = c->x[2], entry = c->x[0] + 0x24720;
    if (rd32(entry) != 0xffffffffu) { memcpy(mem + out, mem + entry, 0xb0); return; }
    memset(mem + out, 0x77, 0xb0); memcpy(mem + out, mem + sel, 4); memcpy(mem + out + 0x28, mem + sel + 0x10, 8);   /* (0x77: a field) */
    for (int k = 0; k < 0xb0; k++) if ((k >= 4 && k < 8) || (k >= 0x11 && k < 0x18) || (k >= 0x24 && k < 0x28)) mem[out + k] = (uint8_t)(place + k);   /* what was on the stack */
}
%s
static void entry(uint8_t *e, const char *stage, const char *music) {
    uint64_t s = strtoull(stage, 0, 16), m = strtoull(music, 0, 16);
    memset(e, 0, 0x20); memcpy(e, &s, 8); memcpy(e + 0x10, &m, 8);
}
int main(int argc, char **argv) {   /* stage and music here, stage and music agreed, a set's match */
    uint8_t agreed[0x20]; Ctx c; memset(&c, 0, sizeof c);
    set = atoi(argv[5]); place = argc > 6 ? atoi(argv[6]) : 0x75;
    entry(mem + 0x100, argv[1], argv[2]); entry(agreed, argv[3], argv[4]);
    mem[MELEE_INFO] = 14; wr32(0x2000 + 0x24720, 0x6b);
    if (set) set_agreed_stage(0x100, agreed);
    c.x[0] = 0x2000; c.x[1] = 0; c.x[2] = 0x1420;
    hle_wrap_71016b9e70(&c);
    printf("= "); for (int i = 0; i < 0xb0; i++) printf("%%02x", mem[0x1420 + i]);
    printf(" %%x", rd32(0x2000 + 0x24720));
    return 0;
}
'''
SMASHVILLE, OTHER = '69002f17d35a2eab', '6900111111111111'
A, B = 'd9022b1324d1c880', 'd9022f148bf4d235'   # (the songs of the first run's two games, s3b)


def block(out):
    return re.search(r'^= (\S+) (\S+)', out, re.M).groups()


@unittest.skipUnless(HAVE, 'no clang')
class Agreed(unittest.TestCase):
    def test_both_games(self):
        code = CODE % ('ImportFn f_71016b9e70_orig = game;\n' + cut('debug_mode.c', 'void hle_wrap_71016b9e70') + cut('debug_mode.c', 'static int set_agreed_stage'))
        a, b, other, single = run(code, *(((*v,), {}) for v in (
            (SMASHVILLE, A, SMASHVILLE, A, 1), (SMASHVILLE, B, SMASHVILLE, A, 1), (OTHER, B, SMASHVILLE, A, 1), (SMASHVILLE, B, SMASHVILLE, A, 0))))
        self.assertEqual(block(a), block(b))                     # (each had its own song: the same block now, the session's number put back)
        self.assertIn(bytes.fromhex(A)[::-1].hex(), block(b)[0])
        self.assertEqual(block(a)[1], '6b')
        self.assertNotEqual(block(a)[0], block(other)[0])        # (another stage here: left alone, so the check refuses it)
        self.assertIn('left as it is', other)
        self.assertNotIn('[set]', single)                        # (no set's match: the game's own function and nothing else)
        self.assertEqual(block(single)[0][:2], '6b')

    def test_memory_at_another_place(self):   # (the run e2 of 2026-12-31: one game's memory at 0x8000000000, the other's at 0x6000000000)
        code = CODE % ('ImportFn f_71016b9e70_orig = game;\n' + cut('debug_mode.c', 'void hle_wrap_71016b9e70') + cut('debug_mode.c', 'static int set_agreed_stage'))
        a, b = run(code, *(((SMASHVILLE, A, SMASHVILLE, A, 1, p), {}) for p in (0x75, 0x95)))
        self.assertEqual(block(a), block(b))
        got = bytes.fromhex(block(a)[0])
        gaps = {*range(4, 8), *range(0x11, 0x18), *range(0x24, 0x28)}
        self.assertEqual({k for k in range(0xb0) if got[k] != 0x77}, gaps | {*range(4), *range(0x28, 0x30)})   # (no field is touched)
        self.assertFalse(any(got[k] for k in gaps))

    def test_where_it_is_asked(self):
        s = '\n'.join(source('debug_mode.c'))
        self.assertEqual(s.count('set_agreed_stage('), 2)
        self.assertIn('if (g_hs_onlrb && set_match(&set)) set_agreed_stage(sel, g_hs_m.stage);', s)


if __name__ == '__main__':
    unittest.main()
