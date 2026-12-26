"""SSBU_RB_DCDEFER (r1_state.c): pages the game gives back in a rollback match stay committed and are cleared when it takes them again, also
when a load went back to before that, and also after the match. The functions are the runtime's own; the memory is made up, no game."""
import unittest

import src_cut

HEAD = r'''
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PG 4096
#define LOG(...) ((void)0)
static uint8_t *g_win1; static uint64_t g_wn1 = 256 * PG; static int g_rbg_in_match, g_rbg_noring, g_rg_count;
static void dch_note(void *p, size_t n, int k) {} void r1_wrote(uint64_t a, uint64_t n) {}
static void r1_dc_begin(void) {} static void r1_dc_end(void) {} static void r1_on_decommit(void *p, size_t n) {} static void cxxrt_mem_changed(uint64_t a, uint64_t n) {}
'''
MAIN = r'''
#define CHECK(x) do { if (!(x)) { printf("failed: %s (line %d)\n", #x, __LINE__); return 1; } } while (0)
static uint8_t *pg(int i) { return g_win1 + i * PG; }
static void give(int i, int n) { if (!r1_dc_defer(pg(i), n * PG)) { r1_dc_defer_real(pg(i), n * PG); VirtualFree(pg(i), n * PG, MEM_DECOMMIT); } }       /* as nnsdk.c */
static void take(int i, int n) { VirtualAlloc(pg(i), n * PG, MEM_COMMIT, PAGE_READWRITE); r1_dc_defer_commit(pg(i), n * PG); }
static void fill(int i, int n) { memset(pg(i), 0xab, n * PG); }
static int zero(int i, int n) { for (int k = 0; k < n * PG; k++) if (pg(i)[k]) return 0; return 1; }
int main(void) {
    int mode = dfr_mode(); g_win1 = VirtualAlloc(NULL, g_wn1, MEM_RESERVE, PAGE_READWRITE); take(0, 256); fill(0, 256);
    g_rbg_in_match = 1;
    give(10, 4); CHECK(!zero(10, 4)); take(10, 4); CHECK(zero(10, 4));          /* given back, taken again: zeros */
    fill(10, 4); take(10, 4); CHECK(zero(10, 4));                               /* a load to before that take (old bytes back), the re-run takes it */
    give(20, 4); take(20, 4); fill(20, 4);                                      /* taken again, then a load to before the take; the match ends there */
    give(30, 4); take(30, 4); fill(30, 4); give(30, 4);                         /* given back twice, still so at the end */
    give(40, 4);                                                                /* given back once, still so */
    g_rbg_in_match = 0; dfr_flush(); CHECK(g_dfr_now == 0 && g_dfr_nrun == 0);
    if (mode == 2) CHECK(!zero(20, 4) && !zero(30, 4) && !zero(40, 4));         /* nothing is touched at the end */
    take(20, 4); CHECK(zero(20, 4)); take(30, 4); CHECK(zero(30, 4)); take(40, 4); CHECK(zero(40, 4));
    fill(20, 24); take(20, 24); CHECK(pg(20)[0] == 0xab && pg(30)[0] == 0xab && pg(40)[0] == 0xab);      /* the match is over: cleared once, the game's own from then on */
    CHECK(pg(50)[0] == 0xab);                                                   /* never given back: never touched */
    give(40, 4); take(40, 4); CHECK(zero(40, 4));                               /* outside a match: a real decommit */
    printf("ok\n"); return 0;
}
'''


@unittest.skipUnless(src_cut.HAVE, 'Windows, with clang')
class DcDefer(unittest.TestCase):
    def test_pages(self):
        code = HEAD + src_cut.region('r1_state.c', 'static uint8_t *g_dfr;', '/* (0.2.77, TEST ONLY) SSBU_RB_TEST_DCSTALE') + MAIN
        self.assertEqual(src_cut.run(code, *[((), {'SSBU_RB_DCDEFER': m}) for m in ('2', '1')]), ['ok', 'ok'])


if __name__ == '__main__':
    unittest.main()
