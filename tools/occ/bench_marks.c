/* What a marked store costs: runtime.h's, inlined by clang, and occ's call of occ_marks.S. Nanoseconds a store, the best of
 * several turns. clang -O2 -DR1_MARK [-DR1_GAMEDLL] -Iruntime tools/occ/bench_marks.c tools/occ/occ_marks.S */
#include <windows.h>
#include <stdio.h>
#include "runtime.h"
uint8_t *r1_m1, *r1_m2; uint64_t r1_lo1, r1_n1, r1_n2; int r1_mcmp = 1, r1_fmazero;
void rt_ic_miss(Ctx *c, uint64_t addr, uint64_t *slot) { (void)c; (void)addr; (void)slot; }
void guest_trap(const char *what, uint64_t addr) { (void)what; (void)addr; }
void stx_diag(Ctx *c, uint64_t a, uint64_t e, uint64_t s, uint64_t v, int b) { (void)c; (void)a; (void)e; (void)s; (void)v; (void)b; }
enum { BYTES = 1 << 15, ROUNDS = 6000 };                       /* (32 KB: in the first cache, 8 pages) */
#define OURS(a, v) __asm__ volatile("movq %1, %%r10\n leaq (%0), %%r11\n call occ_w64" : : "r"(a), "r"(v) : "r10", "r11", "cc", "memory")
#define PLAIN(a, v) (*(volatile uint64_t *)(a) = (v))
#define LOOP(name, STORE, change) static __declspec(noinline) void name(uint64_t base) { \
    for (uint64_t r = 0; r < ROUNDS; r++) for (uint64_t i = 0; i < BYTES; i += 64) { uint64_t v = (change) ? r + i : i, a = base + i; \
        STORE(a, v); STORE(a + 8, v); STORE(a + 24, v); STORE(a + 48, v); } }
LOOP(plain_ch, PLAIN, 1) LOOP(plain_same, PLAIN, 0) LOOP(clang_ch, wr64, 1) LOOP(clang_same, wr64, 0) LOOP(ours_ch, OURS, 1) LOOP(ours_same, OURS, 0)
int main(void) {
    static const struct { const char *name; void (*fn)(uint64_t); } t[] = {{"plain, changed", plain_ch}, {"plain, the same", plain_same}, {"clang's, changed", clang_ch}, {"clang's, the same", clang_same}, {"ours, changed", ours_ch}, {"ours, the same", ours_same}};
    static uint8_t maps[4096]; uint8_t *m = VirtualAlloc(0, BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    r1_m1 = r1_m2 = maps; r1_lo1 = (uint64_t)(uintptr_t)m; r1_n1 = BYTES;
    LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f);
    for (int k = 0; k < 6; k++) {
        double best = 1e9;
        for (int r = 0; r < 9; r++) { QueryPerformanceCounter(&a); t[k].fn((uint64_t)(uintptr_t)m); QueryPerformanceCounter(&b); double ns = (double)(b.QuadPart - a.QuadPart) * 1e9 / (double)f.QuadPart / (ROUNDS * (BYTES / 64) * 4.0); if (ns < best) best = ns; }
        printf("%-20s %.2f ns\n", t[k].name, best);
    }
    return 0;
}
