/* tests/test_commit_probe.c - runtime/commit_probe.h alone (Windows): the commit probe the rollback ring asks before it turns
 * rollback off for lack of memory.
 * Build and run:  clang-cl /W4 tests/test_commit_probe.c && test_commit_probe.exe
 * Checks: a small probe is granted and given back (the PC's free commit is the same after it, within 64 MB of other programs'
 * noise); nothing asked = granted; a probe no PC can grant (1 PB) fails within its tries; commit_alloc_retry gives usable
 * memory. Not checked here: a page file that grows (that needs a PC near its commit limit). Exit 0 = all passed. */
#include <stdio.h>
#include "../runtime/commit_probe.h"

static int fails;
static void ok(const char *what, int cond) { if (!cond) { printf("FAIL %s\n", what); fails++; } }
static double avail_mb(void) { MEMORYSTATUSEX m; m.dwLength = sizeof m; return GlobalMemoryStatusEx(&m) ? m.ullAvailPageFile / 1048576.0 : -1; }

int main(void) {
    ok("nothing asked: granted", commit_probe(0, 1, 0) == 1);

    double before = avail_mb();
    ok("256 MB granted", commit_probe(256, 3, 10) == 1);
    double after = avail_mb();
    ok("the probe gave its commit back", after > before - 64 && after < before + 64);

    ULONGLONG t0 = GetTickCount64();
    ok("1 PB not granted", commit_probe(1e9, 3, 10) == 0);
    ok("a probe that fails stops after its tries", GetTickCount64() - t0 < 2000);

    unsigned char *p = commit_alloc_retry(1 << 20, 3, 10);
    ok("commit_alloc_retry: 1 MB", p != NULL);
    if (p) { p[0] = 1; p[(1 << 20) - 1] = 2; ok("commit_alloc_retry: writable", p[0] == 1 && p[(1 << 20) - 1] == 2); VirtualFree(p, 0, MEM_RELEASE); }
    ok("commit_alloc_retry: 0 bytes = NULL", commit_alloc_retry(0, 1, 0) == NULL);

    if (!fails) printf("test_commit_probe: all passed (free commit %.0f MB)\n", avail_mb());
    return fails != 0;
}
