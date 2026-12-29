/* The mark routines (occ_marks.S) beside runtime.h's own stores. For every size, at every offset of a page's start and end,
 * inside and outside both windows and over their ends, with the value there already, one byte of it different and r1_mcmp 0
 * and 1: the same bytes of memory, the same marks, and every register but r10, r11 (xmm5 for 16 bytes) as it was. And on a
 * read-only page (the ring's, until their first write): the modules' store faults, changed or not, and the mark is there by then;
 * the game DLL's faults when it changes something, and its mark (one byte for 256 bytes: runtime.h R1_BT) comes after it.
 * tools/occ/test_marks.py builds it with the game DLL's flags and the script modules', and with planted faults. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "runtime.h"
uint8_t *r1_m1, *r1_m2;
uint64_t r1_lo1, r1_n1, r1_n2;
int r1_mcmp;
static void *reached; static uint64_t *site_slot;             /* (the indirect calls' part, below) */
void one_fn(Ctx *c) { (void)c; reached = (void *)one_fn; }     /* (before rt_ic_miss: its offset is negative) */
void rt_ic_miss(Ctx *c, uint64_t addr, uint64_t *slot) { (void)c; (void)addr; reached = (void *)rt_ic_miss; site_slot = slot; }
void guest_trap(const char *what, uint64_t addr) { (void)what; (void)addr; }
void stx_diag(Ctx *c, uint64_t a, uint64_t e, uint64_t s, uint64_t v, int b) { (void)c; (void)a; (void)e; (void)s; (void)v; (void)b; }
int r1_fmazero;

extern void occ_w8(void), occ_w16(void), occ_w32(void), occ_w64(void), occ_l8(void), occ_l16(void), occ_l32(void), occ_l64(void),
    occ_w128_0(void), occ_w128_1(void), occ_w128_2(void), occ_w128_3(void), occ_w128_4(void);
typedef struct { uint64_t r[16]; uint8_t x[16][16]; } Regs;   /* r[4] (rsp) unused */
void occ_test_call(Regs *in, Regs *out, void (*fn)(void));    /* test_marks.py's stub: loads, calls, stores */

enum { PAGES = 6, MAPS = 64 };
#ifdef R1_GAMEDLL                                             /* the marks: the table's bytes of each area's blocks, some before and some after */
static uint8_t *area[2];
enum { BLOCKS = PAGES * 16 };
typedef uint8_t Marks[2][BLOCKS + 32];
static uint8_t *mark_at(int w) { return R1_BT_OF((uint64_t)(uintptr_t)area[w]) - 16; }
static void marks_get(uint8_t *m) { for (int w = 0; w < 2; w++) memcpy(m + w * (BLOCKS + 32), mark_at(w), BLOCKS + 32); }
static void marks_clear(void) { for (int w = 0; w < 2; w++) memset(mark_at(w), 0, BLOCKS + 32); }
#else
static uint8_t *area[2], maps[2][MAPS];
typedef uint8_t Marks[2][MAPS];
static void marks_get(uint8_t *m) { memcpy(m, maps, sizeof maps); }
static void marks_clear(void) { memset(maps, 0, sizeof maps); }
#endif
static long long done, bad;

static void ref(int kind, uint64_t a, const uint8_t *v) {
    uint64_t q; memcpy(&q, v, 8);
    switch (kind) {
    case 0: wr8(a, (uint8_t)q); break; case 1: wr16(a, (uint16_t)q); break; case 2: wr32(a, (uint32_t)q); break; case 3: wr64(a, q); break;
    case 4: stl8(a, (uint8_t)q); break; case 5: stl16(a, (uint16_t)q); break; case 6: stl32(a, (uint32_t)q); break; case 7: stl64(a, q); break;
    default: { V128 t; memcpy(&t, v, 16); wrv(a, &t, 16); }
    }
}
static void ours(int kind, uint64_t a, const uint8_t *v) {
    static void (*const fn[13])(void) = {occ_w8, occ_w16, occ_w32, occ_w64, occ_l8, occ_l16, occ_l32, occ_l64, occ_w128_0, occ_w128_1, occ_w128_2, occ_w128_3, occ_w128_4};
    Regs in, out;
    for (int k = 0; k < 16; k++) in.r[k] = 0x1111111111111111ull * (uint64_t)k + (uint64_t)done;
    for (int k = 0; k < 16; k++) for (int b = 0; b < 16; b++) in.x[k][b] = (uint8_t)(17 * k + 3 * b + (int)done);
    in.r[11] = a; if (kind < 8) memcpy(&in.r[10], v, 8); else memcpy(in.x[kind - 8], v, 16);
    occ_test_call(&in, &out, fn[kind]);
    for (int k = 0; k < 16; k++) if (k != 4 && k != 10 && k != 11 && in.r[k] != out.r[k]) { bad++; if (bad < 20) printf("kind %d: register %d changed\n", kind, k); }
    for (int k = 0; k < 16; k++) if (!(kind >= 8 && k == 5) && memcmp(in.x[k], out.x[k], 16)) { bad++; if (bad < 20) printf("kind %d: xmm%d changed\n", kind, k); }
}
static int size_of(int kind) { return kind < 8 ? 1 << (kind & 3) : 16; }

static void one(int kind, int w, uint32_t off, const uint8_t *v) {
    uint64_t a = (uint64_t)(uintptr_t)area[w] + off; uint32_t from = off > 64 ? off - 64 : 0, len = 192;
    uint8_t before[192], r[192]; Marks m, mine;
    memcpy(before, area[w] + from, len); marks_clear();
    ref(kind, a, v); memcpy(r, area[w] + from, len); marks_get(m[0]);
    memcpy(area[w] + from, before, len); marks_clear();
    ours(kind, a, v); marks_get(mine[0]);
#ifdef R1_GAMEDLL                                             /* and against what they are for: the block of the first byte, when a byte changed; nothing else */
    int n = size_of(kind), marked = (kind >= 4 && kind < 8) || memcmp(before + (off - from), v, (size_t)n); Marks want; memset(want, 0, sizeof want);
    if (marked) want[w][16 + (off >> 8)] = 1;
    if (memcmp(want, m, sizeof m) && ++bad < 20) printf("kind %d, offset %x: runtime.h's own marks are wrong\n", kind, off);
#endif
    done++;
    if (memcmp(r, area[w] + from, len) || memcmp(m, mine, sizeof m)) {
        if (++bad < 20) printf("kind %d (%d bytes), window %d, offset %x, r1_mcmp %d: %s\n", kind, size_of(kind), w + 1, off, r1_mcmp, memcmp(m, mine, sizeof m) ? "other marks" : "other bytes in memory");
    }
    memcpy(area[w] + from, before, len);
}

/* the order: on a read-only page the store faults; what the maps have by then */
static Marks seen; static volatile int faults;
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    uint64_t at = e->ExceptionRecord->ExceptionInformation[1]; DWORD old;
    if (e->ExceptionRecord->ExceptionInformation[0] != 1 || faults > 4) return EXCEPTION_CONTINUE_SEARCH;
    if (!faults++) marks_get(seen[0]);
    return VirtualProtect((void *)(uintptr_t)(at & ~0xFFFull), 4096, PAGE_READWRITE, &old) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
static void order(int kind, int w, uint32_t off, int change) {
    uint8_t v[16], keep[16]; Marks first, after; DWORD old; int f1;
    for (int k = 0; k < 2; k++) {
        memcpy(keep, area[w] + off, 16); memcpy(v, keep, 16); v[0] ^= (uint8_t)change;
        marks_clear(); memset(seen, 0, sizeof seen); faults = 0;
        VirtualProtect(area[w] + (off & ~0xFFFu), 4096, PAGE_READONLY, &old);
        if (!k) { ref(kind, (uint64_t)(uintptr_t)area[w] + off, v); memcpy(first, seen, sizeof first); f1 = faults; }
        else { ours(kind, (uint64_t)(uintptr_t)area[w] + off, v); marks_get(after[0]); }
        VirtualProtect(area[w] + (off & ~0xFFFu), 4096, PAGE_READWRITE, &old); memcpy(area[w] + off, keep, 16);
    }
    done++;
#ifdef R1_GAMEDLL
    int made = change || (kind >= 4 && kind < 8), over = (off & 0xFFF) + (uint32_t)size_of(kind) > 4096; (void)f1; (void)first;
    if (!over && ((faults > 0) != made || seen[w][16 + (off >> 8)] || after[w][16 + (off >> 8)] != made)) { if (++bad < 20) printf("kind %d, window %d, offset %x: on a read-only page %d faults, mark before %d, after %d\n", kind, w + 1, off, faults, seen[w][16 + (off >> 8)], after[w][16 + (off >> 8)]); }
    if (0) {
#else
    (void)after;
    if (f1 != faults || memcmp(first, seen, sizeof seen)) {
#endif
        if (++bad < 20) printf("kind %d, window %d, offset %x: the marks at the store's fault are others (%d, %d faults)\n", kind, w + 1, off, f1, faults); }
}

/* occ_target beside runtime.h's call_indirect of one site, its cache word empty, right, and wrong in each part. */
#ifdef R1_GAMEDLL
extern void occ_target(void);
static void two_fn(Ctx *c) { (void)c; reached = (void *)two_fn; }
static __declspec(noinline) void site(Ctx *c, uint64_t a) { call_indirect(c, a); }
static void targets(void) {
    static Ctx c; site(&c, 0); uint64_t *slot = site_slot;
    static const uint64_t at[] = {0, 4, 0x7100000000ull, 0x7100000004ull, 0x7101234568ull, 0x7201234568ull, 0x101234568ull, 0x70FFFFFFFCull, 0x71FFFFFFFCull, 0x7200000000ull, ~0ull, 0xFFFFFF7101234568ull};
    void (*fn[3])(Ctx *) = {one_fn, two_fn, 0};
    for (int f = 0; f < 3; f++) for (int w = 0; w < 12; w++) for (int k = 0; k < 12; k++) {
        uint64_t word = !fn[f] ? 0 : (at[w] - 0x7100000000ull) << 32 | (uint32_t)((intptr_t)fn[f] - (intptr_t)rt_ic_miss), mine = word;
        *slot = word; reached = 0; site(&c, at[k]);
        Regs in, out; for (int r = 0; r < 16; r++) in.r[r] = 0x1111111111111111ull * (uint64_t)r; memset(in.x, 7, sizeof in.x);
        in.r[2] = at[k]; in.r[8] = (uint64_t)(uintptr_t)&mine;
        occ_test_call(&in, &out, occ_target); done++;
        int same = out.r[0] == (uint64_t)(uintptr_t)reached && mine == word && !memcmp(in.x, out.x, sizeof in.x);
        for (int r = 0; r < 16; r++) if (r != 0 && r != 4 && r != 9 && r != 10 && r != 11 && in.r[r] != out.r[r]) same = 0;
        if (!same && ++bad < 20) printf("an indirect call to %llx, the word for %llx: another function\n", (unsigned long long)at[k], (unsigned long long)at[w]);
    }
}
#else
static void targets(void) {}
#endif

int main(void) {
    targets();
    area[0] = VirtualAlloc(0, PAGES * 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#ifdef R1_GAMEDLL
    area[0] = VirtualAlloc((void *)(uintptr_t)R1_LOW, 1 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (area[0]) area[0] += 0x10000;
    area[1] = VirtualAlloc((void *)0x7100000000ull, 1 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (area[1]) area[1] += 0x10000;
#else
    area[1] = VirtualAlloc((void *)0x7100000000ull, PAGES * 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#endif
    if (!area[0] || !area[1]) { printf("no memory at 0x7100000000\n"); return 2; }
    for (int w = 0; w < 2; w++) for (int k = 0; k < PAGES * 4096; k++) area[w][k] = (uint8_t)(k * 7 + k / 251);
#ifdef R1_GAMEDLL
    if (VirtualAlloc((void *)(uintptr_t)R1_BT, R1_BT_BYTES, MEM_RESERVE, PAGE_READWRITE) != (void *)(uintptr_t)R1_BT) { printf("no memory for the marks\n"); return 2; }
    for (int w = 0; w < 2; w++) if (!VirtualAlloc((void *)((uintptr_t)mark_at(w) & ~(uintptr_t)4095), 8192, MEM_COMMIT, PAGE_READWRITE)) { printf("no memory for the marks\n"); return 2; }
#else
    /* window 1: the area's pages 1 to 3 (what is before and after is outside); window 2: its first 3 pages and a bit */
    r1_m1 = maps[0] + 8; r1_m2 = maps[1] + 8; r1_lo1 = (uint64_t)(uintptr_t)area[0] + 4096;
#endif
    AddVectoredExceptionHandler(1, on_fault);
    for (int win = 0; win < 3; win++) {
#ifdef R1_GAMEDLL
        if (win == 0) continue;                               /* (no windows here: 1 = page ends, 2 = every offset) */
#endif
        r1_n1 = win == 0 ? 0 : win == 1 ? 3 * 4096 : 3 * 4096 + 0x208; r1_n2 = win == 0 ? 0 : win == 1 ? 3 * 4096 : 2 * 4096 + 0x208;
        for (r1_mcmp = 0; r1_mcmp < 2; r1_mcmp++) for (int w = 0; w < 2; w++) for (int kind = 0; kind < 13; kind++) {
            int n = size_of(kind); uint8_t v[16];
            for (uint32_t p = 0; p < PAGES - 1; p++) for (uint32_t o = 0; o < 4096; o++) {
                if (o == 40 && (win != 2 || p == 1)) o = 4096 - 40;   /* (win 2: windows that end in a page: every offset) */
                uint32_t off = p * 4096 + o; memcpy(v, area[w] + off, 16); one(kind, w, off, v);
                for (int b = 0; b < n; b++) { memcpy(v, area[w] + off, 16); v[b] ^= (uint8_t)(1 << (o & 7)); if (win == 2 && b != (int)(o % (uint32_t)n)) continue; one(kind, w, off, v); }
                memset(v, 0xA5, 16); one(kind, w, off, v);
            }
            if (win == 1) for (int ch = 0; ch < 2; ch++) { order(kind, w, 4096 + 8, ch); if (n > 1) order(kind, w, 2 * 4096 - 1, ch), order(kind, w, 2 * 4096 - (uint32_t)n + 1, ch); }
        }
    }
    printf("%lld stores, %lld different\n", done, bad);
    return bad != 0;
}
