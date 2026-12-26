"""The hash that lets a save or load of the rollback skip a page (r1_state.c, SSBU_RB_LOADHASH): the default is on only with the AES hash
(cph_strong), and that one sees what a game writes: the same small step in two neighbours, at every place of the page (OpenSmash's hash
missed 1 in 130 of those in a page's last 64 bytes). Its three forms agree. The functions are the runtime's own; no game."""
import unittest

import src_cut

MAIN = r'''
#define LOG(...) ((void)0)
@LOADHASH@
static uint64_t seed = 0x9e3779b97f4a7c15ull; static uint64_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }
static long long miss(void (*h)(const uint8_t *, uint64_t *), int rounds) {
    static __declspec(align(4096)) uint8_t p[4096]; long long bad = 0;
    static const int gap[] = {4, 8, 12, 16, 32, 48, 64, 128};
    for (int r = 0; r < rounds; r++) {
        for (int i = 0; i < 4096; i += 8) *(uint64_t *)(p + i) = r % 3 == 0 ? rnd() : r % 3 == 1 ? rnd() % 1000 : 0;     /* noise; small counts; an empty page */
        uint64_t a[2], b[2]; h(p, a);
        for (int o = 0; o < 4096; o += 4) for (int g = 0; g < 8; g++) {
            if (o + gap[g] >= 4096) continue;
            uint32_t *u = (uint32_t *)(p + o), *v = (uint32_t *)(p + o + gap[g]), s = r & 1 ? 1 : 0x3f800000u, u0 = *u, v0 = *v;
            *u += s; *v += s; h(p, b); bad += a[0] == b[0] && a[1] == b[1];
            *v = v0 - s; h(p, b); bad += a[0] == b[0] && a[1] == b[1];          /* one up, one down */
            *v = v0; h(p, b); bad += a[0] == b[0] && a[1] == b[1];              /* one alone */
            *u = u0;
        }
    }
    return bad;
}
int main(int argc, char **argv) {
    int lh = rg_loadhash(); cph_pick();
    printf("%d %d %d %d", g_cpu_aes, lh, g_cph_aesni, cph_strong());
    if (argc > 1 && g_cph_aesni) {
        static __declspec(align(4096)) uint8_t s[4096], d[4096]; int same = 1;
        for (int r = 0; r < 200; r++) { uint64_t a[2], b[2], c[2]; for (int i = 0; i < 512; i++) ((uint64_t *)s)[i] = rnd(); page_hash_aesni(s, a); cp_page_nt_h_aesni(d, s, b); same &= !memcmp(a, b, 16) && !memcmp(s, d, 4096);
            if (g_cpu_avx2) { memset(d, 0, 4096); cp_page_nt_h_aesni_avx2(d, s, c); same &= !memcmp(a, c, 16) && !memcmp(s, d, 4096); } }
        printf(" %lld %d", miss(page_hash_aesni, 60), same);
    }
    printf("\n"); return 0;
}
'''


@unittest.skipUnless(src_cut.HAVE, 'Windows, with clang')
class PageHash(unittest.TestCase):
    def test_hash(self):
        code = '#include <windows.h>\n#include <intrin.h>\n#include <immintrin.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#define PG 4096\n'
        code += 'static void cp_page_nt_sse2(uint8_t *d, const uint8_t *s) {}\nstatic void (*g_cp_nt_fn)(uint8_t *, const uint8_t *) = cp_page_nt_sse2;\n'
        code += src_cut.region('r1_state.c', 'static uint8_t *g_cph_pool;', 'static inline long long cph_index(')
        code += MAIN.replace('@LOADHASH@', src_cut.region('r1_ring.c', 'static int rg_loadhash(void)', 'static int rg_init(void)'))
        jobs = [((1,), {}), ((), {'SSBU_RB_FASTHASH': '0'}), ((), {'SSBU_RB_LOADHASH_AVX2': '0'}), ((), {'SSBU_RB_FASTHASH': '0', 'SSBU_RB_LOADHASH': '6'}), ((), {'SSBU_RB_LOADHASH': '0'})]
        out = [list(map(int, o.split())) for o in src_cut.run(code, *jobs)]
        aes = out[0][0]
        self.assertEqual(out[0][1:4], [6, 1, 1] if aes else [0, 0, 0])
        if aes:
            self.assertEqual(out[0][4:], [0, 1])          # none missed in 1.4 million; the three forms agree
        self.assertEqual([o[1:4] for o in out[1:4]], [[0, 0, 0], [0, 0, 0], [6, 0, 0]])
        self.assertEqual(out[4][1], 0)


if __name__ == '__main__':
    unittest.main()
