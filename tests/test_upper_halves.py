"""Windows: a copy or fill of the game's memory made by the exe never meets a read-only page of the rollback's lazy base, and where one
does (another way in), no 32-byte instruction is the one that faults (runtime/upper_halves.h). The copies are r1_state.c's own; no game."""
import unittest

import src_cut

HEAD = r'''
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "upper_halves.h"
#define PG 4096
typedef struct { uint64_t x[31]; } Ctx;
static unsigned char *mem; static int opens = 1; static volatile long faults, wide; static int marks, r1_n1;
static void unlock_page(uint64_t p) { DWORD o; VirtualProtect((void *)p, PG, PAGE_READWRITE, &o); }
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e) {
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->ExceptionInformation[0] != 1 || r->ExceptionInformation[1] - (ULONG_PTR)mem >= 0x10000) return EXCEPTION_CONTINUE_SEARCH;
    const unsigned char *i = (const unsigned char *)e->ContextRecord->Rip; faults++;
    if ((i[0] == 0xC5 && i[1] & 4) || (i[0] == 0xC4 && i[2] & 4)) wide++;      /* VEX.L: a 32-byte one */
    unlock_page(r->ExceptionInformation[1] & ~(uint64_t)(PG - 1)); return EXCEPTION_CONTINUE_EXECUTION;
}
static void lb_open(uint64_t a, uint64_t n) { if (opens) for (uint64_t p = a & ~(uint64_t)(PG - 1); p < a + n; p += PG) unlock_page(p); }
static void r1_mark_range(uint64_t a, uint64_t n) { marks++; }
static void hm_mark(uint64_t d, uint64_t n) { marks++; }
'''
MAIN = r'''
int main(int argc, char **argv) {
    static unsigned char was[0x10000], src[0x10000]; int bad = 0; DWORD old; int what = atoi(argv[1]); opens = atoi(argv[2]); g_hm_mode = atoi(argv[3]);
    mem = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); AddVectoredExceptionHandler(1, on_fault);
    for (int i = 0; i < 0x10000; i++) src[i] = (unsigned char)(i * 37 + i / 251 + 1);
    static const int N[] = {33, 64, 96, 0x100, 0x101, 0x528, 0x1000, 0x5000};
    for (int k = 0; k < 8; k++) for (int at = 0; at < 0x100; at += 24) {
        int n = N[k]; VirtualProtect(mem, 0x10000, PAGE_READWRITE, &old); memcpy(mem, src, 0x10000); memcpy(was, src, 0x10000); VirtualProtect(mem, 0x10000, PAGE_READONLY, &old);
        Ctx c; c.x[0] = (uint64_t)mem + at; c.x[2] = n;
        if (what == 0) { memmove(was + at, was + at + 8, n); c.x[1] = c.x[0] + 8; m_memmove(&c); }                  /* over itself */
        if (what == 1) { memcpy(was + at, src + 0x6000, n); c.x[1] = (uint64_t)src + 0x6000; m_memcpy(&c); }
        if (what == 2) { memset(was + at, 0x5a, n); c.x[1] = 0x5a; m_memset(&c); }
        bad += memcmp(mem, was, 0x10000) != 0;
    }
    printf("%ld %ld %d %d\n", faults, wide, bad, __isa_available); return 0;
}
'''


@unittest.skipUnless(src_cut.HAVE, "Windows' C library, with clang")
class UpperHalves(unittest.TestCase):
    def test_copies(self):
        code = HEAD + src_cut.region('r1_state.c', 'static int g_hm_mode', '/* (round 10, SSBU_RB_LINES) a changed piece')
        code += src_cut.region('r1_state.c', 'static void hm_copy(', 'static uint8_t *g_dc_unused') + MAIN
        jobs = [((w, o, m), {'SSBU_UPPER_HALVES': b}) for w in (0, 1, 2) for m in (1, 2) for o, b in ((1, '0'), (0, '0'), (0, '1'))]
        wide_before = 0
        for ((w, o, m), e), line in zip(jobs, src_cut.run(code, *jobs)):
            faults, wide, bad, isa = map(int, line.split())
            with self.subTest(what=w, opens=o, mode=m, before=e):
                self.assertEqual(bad, 0)
                if o:                                     # the pages are taken before the copy: no fault at all
                    self.assertEqual(faults, 0)
                else:                                     # (as if they were not: the faults are there, and none is a 32-byte store)
                    self.assertGreater(faults, 0)
                if e['SSBU_UPPER_HALVES'] == '0':
                    self.assertEqual(wide, 0)
                    self.assertLessEqual(isa, 2)
                else:
                    wide_before += wide
                    has_avx = isa > 2
        if has_avx:                                       # the test can see one: with the switch as before there are some
            self.assertGreater(wide_before, 0)

    def test_page_copy(self):
        # a load's page copy: the store that meets the read-only page is not a 32-byte one, and the page is right
        code = HEAD.replace('static LONG CALLBACK on_fault', '#include <intrin.h>\n#include <immintrin.h>\n#ifndef __AVXINTRIN_H\n#include <avxintrin.h>\n#include <avx2intrin.h>\n#endif\nstatic LONG CALLBACK on_fault')
        code += 'static void cp_page_nt_sse2(uint8_t *d, const uint8_t *s) { memcpy(d, s, PG); }\n' + src_cut.cut('r1_state.c', '__attribute__((target("avx2"))) static void cp_page_nt_avx2(')
        code += r'''
int main(void) {
    static __declspec(align(4096)) unsigned char src[PG]; DWORD old; int bad = 0; if (__isa_available < 2) { printf("0 0 0"); return 0; } if (!IsProcessorFeaturePresent(40)) { printf("0 0 0"); return 0; }
    mem = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); AddVectoredExceptionHandler(1, on_fault);
    for (int r = 0; r < 200; r++) { for (int i = 0; i < PG; i++) src[i] = (unsigned char)(i * 37 + r + 1); VirtualProtect(mem, PG, PAGE_READONLY, &old); cp_page_nt_avx2(mem, src); bad += memcmp(mem, src, PG) != 0; }
    printf("%ld %ld %d", faults, wide, bad); return 0;
}
'''
        faults, wide, bad = map(int, src_cut.run(code)[0].split())
        self.assertIn(faults, (0, 200))
        self.assertEqual((wide, bad), (0, 0))


if __name__ == '__main__':
    unittest.main()
