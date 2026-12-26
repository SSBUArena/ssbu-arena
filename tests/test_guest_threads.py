"""The table of guest threads (os_threads.c): a session can make thousands; each keeps a place, its context and its TLS slots there, and an
older run of the same thread object gives no handle out. The functions are the runtime's own; the threads are made up, no game."""
import re
import unittest

import src_cut

HEAD = r'''
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "r1_limits.h"
typedef struct { int finished; HANDLE thread; uint64_t name, key; } Obj; typedef struct { uint64_t x[31]; } Ctx;
static void guest_trap(const char *s, uint64_t a) { exit(9); }
static __declspec(thread) uint64_t *t_tlsp;
'''
MAIN = r'''
#define CHECK(x) do { if (!(x)) { printf("failed: %s (line %d)\n", #x, __LINE__); return 1; } } while (0)
static Obj o[GT_MAX + 8]; static Ctx c[GT_MAX + 8];
int main(void) {
    Ctx *tc; const char *nm; HANDLE h; int n = 0;
    CHECK(GT_MAX >= 4000);
    for (int i = 0; i < 1000; i++) { o[i].thread = (HANDLE)(uintptr_t)(i + 1); t_tlsp = NULL; thread_register(&o[i], &c[i]); CHECK(t_tlsp == os_guest_tls(i)); t_tlsp[3] = i; }
    o[1000] = o[7]; thread_register(&o[7], &c[1000]);                           /* thread 7 started again */
    while (guest_thread_info(n, &tc, &nm, &h)) { CHECK(tc == &c[n] && h == (n == 7 ? NULL : n == 1000 ? o[7].thread : o[n].thread)); n++; }
    CHECK(n == 1001);
    long b; g_th_began = 1002; CHECK(os_threads_starting(&b) == 1 && b == 1002); g_th_began = 1001; CHECK(os_threads_starting(NULL) == 0);
    for (int i = 0; i < 1000; i++) CHECK(os_guest_tls(i)[3] == i);              /* (each its own) */
    CHECK(guest_thread_tid(900, o[900].thread) == GetCurrentThreadId());
    o[900].finished = 1; CHECK(guest_thread_info(900, &tc, &nm, &h) && !h);
    for (int i = 1001; i < GT_MAX + 8; i++) { t_tlsp = NULL; thread_register(&o[i], &c[i]); }
    CHECK(!t_tlsp && !guest_thread_info(GT_MAX, &tc, &nm, &h) && !os_guest_tls(GT_MAX) && guest_thread_info(GT_MAX - 1, &tc, &nm, &h));      /* no place: nothing written past the end */
    printf("ok\n"); return 0;
}
'''


@unittest.skipUnless(src_cut.HAVE, 'Windows, with clang')
class GuestThreads(unittest.TestCase):
    def test_table(self):
        code = HEAD
        for start in ('static uint64_t g_tls_tab[', 'static struct { Obj *o; Ctx *c;', 'static volatile LONG g_threads_n;', 'static int g_tidcache', 'static volatile LONG g_th_began'):
            line = [l for l in src_cut.source('os_threads.c') if l.startswith(start)]
            self.assertEqual(len(line), 1, start)
            code += line[0] + '\n'
        for start in ('static __attribute__((noinline)) uint64_t *tls_mine(', 'uint64_t *os_guest_tls(', 'static void thread_slots_stale(', 'int os_threads_starting(', 'static void thread_register(',
                      'int guest_thread_info(', 'DWORD guest_thread_tid('):
            code += src_cut.cut('os_threads.c', start)
        out = src_cut.run(code + MAIN)[0].split('\n')
        self.assertEqual(out[-1], 'ok', out)
        self.assertEqual(len(out), 3, out)                # (the two lines that say the places come to an end, once each)

    def test_both_starts_use_it(self):
        s = '\n'.join(src_cut.source('os_threads.c'))
        self.assertEqual(len(re.findall(r'InterlockedIncrement\(&g_th_began\);\s+ResumeThread\(o->thread\);', s)), 2)
        self.assertEqual(s.count('ResumeThread(o->thread);'), 2)
        self.assertEqual(len(re.findall(r'^    thread_register\(o, c\);', s, re.M)), 2)


if __name__ == '__main__':
    unittest.main()
