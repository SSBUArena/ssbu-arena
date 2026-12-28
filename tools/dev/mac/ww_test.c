/* The macOS write watch (runtime/plat_posix.c, ww_take) under load: threads write counters into random pages of a watched
 * area while another one asks GetWriteWatch with the reset flag and copies the pages it names. Afterwards the copy must be
 * equal to the memory (no write without a mark), and the rounds with the writers stopped must be exact too.
 *   clang -O2 -w -Iruntime/plat -I/opt/homebrew/include -L/opt/homebrew/lib -L/opt/homebrew/opt/openssl/lib \
 *         -lSDL3 -lcrypto -lssl -o ww_test tools/dev/mac/ww_test.c && ./ww_test 10   (needs nothing of the game)
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../../runtime/plat_posix.c"
#include <stdatomic.h>
#define NP 4096
#define TH 3
static uint8_t *mem, *copy;
static atomic_int stop_, paused, npaused;
static void *writer(void *a) {
    uint64_t r = 88172645463325252ull + (uintptr_t)a * 7919;
    while (!stop_) {
        if (paused) { npaused++; while (paused && !stop_) sched_yield(); npaused--; }
        r ^= r << 13; r ^= r >> 7; r ^= r << 17;
        unsigned pg = (unsigned)(r >> 20) % (r & 1 ? 64 : NP);                      /* half of the writes on few pages: more races */
        __atomic_fetch_add((uint64_t *)(mem + (size_t)pg * 4096 + 8 * ((r >> 40) & 511)), 1, __ATOMIC_RELAXED);
    }
    return NULL;
}
static long long named;
static void take(unsigned cap, int all) {
    static PVOID ad[NP + 1]; ULONG g;
    for (;;) {
        ULONG_PTR n = cap;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, mem, (SIZE_T)NP * 4096, ad, &n, &g)) { puts("GetWriteWatch failed"); exit(1); }
        for (ULONG_PTR i = 0; i < n; i++) memcpy(copy + ((uint8_t *)ad[i] - mem), ad[i], 4096);
        named += (long long)n;
        if (n < cap || !all) return;
    }
}
int main(int argc, char **argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 5, bad = 0, rounds = 0; long long takes = 0;
    mem = VirtualAlloc(NULL, (SIZE_T)NP * 4096, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    copy = calloc(NP, 4096);
    pthread_t t[TH]; for (intptr_t i = 0; i < TH; i++) pthread_create(&t[i], NULL, writer, (void *)(i + 1));
    ULONGLONG end = GetTickCount64() + (ULONGLONG)secs * 1000;
    while (GetTickCount64() < end) {
        for (int k = 0; k < 20; k++) { take(k % 3 ? NP : 7 + (unsigned)k, 0); takes++; }
        paused = 1; while (npaused != TH) sched_yield();
        take(NP + 1, 1); rounds++; if (memcmp(mem, copy, (size_t)NP * 4096)) bad++;
        paused = 0; while (npaused) sched_yield();
    }
    stop_ = 1; for (int i = 0; i < TH; i++) pthread_join(t[i], NULL);
    LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); double ms = 0;
    for (int k = 0; k < 50; k++) { memset(mem, k, (size_t)NP * 4096); QueryPerformanceCounter(&a); take(NP + 1, 1); QueryPerformanceCounter(&b); ms += 1e3 * (double)(b.QuadPart - a.QuadPart) / (double)f.QuadPart; }
    printf("ww_test: %d rounds, %lld questions with the writers running, %lld pages named, %lld faults: %d rounds DIFFERENT; 16 MB written, taken and copied in %.2f ms\n",
           rounds, takes, named, (long long)g_ww_faults, bad, ms / 50);
    return bad != 0;
}
