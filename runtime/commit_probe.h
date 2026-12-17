/* commit_probe.h - asking Windows for commit before the rollback ring gives up on it, game-free (r1_state.c includes it; the
 * unit test tests/test_commit_probe.c too). No game content.
 *
 * The ring's first full save checks the PC's free commit (RAM + page file, GlobalMemoryStatusEx ullAvailPageFile) before it
 * allocates, and turns rollback off for the match when it is short (r1_state.c save). That number is measured against the
 * page file as it is NOW: a system-managed page file grows when a commit reaches the limit, and nobody had asked yet. On a
 * 32 GB PC (2026-12-17; 38.6 GB committed by other programs, the game ~10.5 GB with shader_load = start) the check saw
 * 525 MB, then 1077 MB at the match (1125 + 1024 MB needed): rollback off, delay 7 for both players, 2.6 s of stalls.
 *
 * commit_probe commits `mb` in one block and releases it at once (no page is touched: no RAM is used), retrying while Windows
 * answers "commitment limit" (it extends the page file meanwhile, as nnsdk.c's AllocateMemoryPages retry relies on). A fixed
 * page file cannot grow: the probe fails and the ring's check decides as before. SSBU_RB_COMMIT_PROBE=0: no probe (the old way). */
#ifndef COMMIT_PROBE_H
#define COMMIT_PROBE_H
#ifdef _WIN32
#include <windows.h>

static int commit_probe_retryable(DWORD e) {
    return e == ERROR_COMMITMENT_LIMIT || e == ERROR_NOT_ENOUGH_MEMORY || e == ERROR_OUTOFMEMORY || e == ERROR_NO_SYSTEM_RESOURCES;
}
/* 1: `mb` of commit was granted (and given back); 0: not within `tries` x `wait_ms` */
static int commit_probe(double mb, int tries, int wait_ms) {
    if (mb <= 0) return 1;
    SIZE_T n = (SIZE_T)(mb * 1048576.0);
    for (int t = 0; t < tries; t++) {
        void *p = VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) { VirtualFree(p, 0, MEM_RELEASE); return 1; }
        if (!commit_probe_retryable(GetLastError())) return 0;
        if (t + 1 < tries) Sleep((DWORD)wait_ms);
    }
    return 0;
}
/* the ring's own allocations: the same retry, so a page file that grows in the meantime is used */
static void *commit_alloc_retry(SIZE_T n, int tries, int wait_ms) {
    if (!n) return NULL;
    for (int t = 0; t < tries; t++) {
        void *p = VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p || !commit_probe_retryable(GetLastError())) return p;
        if (t + 1 < tries) Sleep((DWORD)wait_ms);
    }
    return NULL;
}
#else
static int commit_probe(double mb, int tries, int wait_ms) { (void)mb; (void)tries; (void)wait_ms; return 0; }      /* no page file to grow */
#endif
#endif
