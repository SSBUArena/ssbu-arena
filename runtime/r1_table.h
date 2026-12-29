/* The game DLL's write marks: where they lie, and where the memory they are about lies (runtime.h R1_BT: one byte for each 256 bytes
 * of 0x6000000000 .. 0x7fffffffff). In r1_state.c, for every system: the DLL marks whether a rollback ring runs or not.
 * The idea of the marks is AlephZeroChill's (osu-dragoon, GPL-3.0; Dragoon, MIT).
 *
 * r1_marks_start (boot.c, before any code of the game): the table's 512 MB of addresses reserved, and committed 4 KB at a time (the marks of
 * 1 MB of the game's memory) at the first mark in it, by bt_veh. macOS: 16 KB at a time, its page size; the table is not known to
 * VirtualAlloc, whose lock the thread that marks may hold. Linux has no rollback ring yet (r1_state.c): the whole table is open there, the
 * system gives it memory where a mark falls, and nothing reads it.
 * WHERE THE GAME'S MEMORY LIES. A mark takes only bits 8..36 of the address, so the table serves any 128 GB whose start is a multiple of
 * 128 GB. The first is R1_LOW; Windows puts its own first allocations at a random place, now and then right there (29/12: 1 start in 14,
 * and the match had no rollback). So r1_marks_start takes the first of 1,000 such places that is free, and keeps the two large pieces
 * reserved from then on: the game's own 62 GB (R1_PUT_GAME, nnsdk.c) and the malloc arena (R1_PUT_HEAP). r1_low_alloc hands them out, and
 * puts thread stacks and thread blocks (R1_PUT_SMALL) between them. The game's image stays at 0x7100000000 (WIN2) in every case: no
 * piece has the image's bits 8..36, so no two blocks of the game share a mark. */
#ifndef _WIN32
#include <sys/mman.h>
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#endif
#define BT_PAGES (R1_BT_BYTES >> 12)
#ifdef __APPLE__
#define BT_UNIT 4                                       /* pages of the table opened at once */
#else
#define BT_UNIT 1
#endif
static uint8_t g_bt_page[BT_PAGES];                     /* 1 = this page of the table is committed or about to be, and in the list or about to be */
static uint32_t g_bt_list[BT_PAGES]; static volatile LONG g_bt_n, g_bt_busy; static int g_bt_there;      /* g_bt_busy: threads inside bt_commit */
#ifndef BT_TEST
#define BT_TEST(n)                                      /* (tools/occ/test_table.py holds a thread there) */
#endif
/* A SWEEP COMES WHILE A THREAD IS HELD ANYWHERE IN HERE, and another thread may have marked in the page meanwhile: that mark must be found.
 * So the page says 1 before anybody can write in it, and while a thread is in here a sweep asks the pages (bt_missed), not the list alone. */
static int bt_commit(size_t p) {                        /* 1 = the table's page p can be written */
    int ok = 1; InterlockedIncrement(&g_bt_busy);
    p &= ~(size_t)(BT_UNIT - 1);
    for (size_t i = p; i < p + BT_UNIT; i++) {
        int was = __atomic_exchange_n(&g_bt_page[i], 1, __ATOMIC_ACQ_REL); BT_TEST(1);
        if (!was) { LONG k = InterlockedIncrement(&g_bt_n) - 1; BT_TEST(2); __atomic_store_n(&g_bt_list[k], (uint32_t)i + 1, __ATOMIC_RELEASE); }
    }
    BT_TEST(3);
#ifdef _WIN32
    int t = 0;
    while (!VirtualAlloc((void *)(uintptr_t)(R1_BT + ((uint64_t)p << 12)), 4096, MEM_COMMIT, PAGE_READWRITE)) { if (++t > 40) { ok = 0; break; } Sleep(5); }      /* (the page file growing) */
#elif defined(__APPLE__)
    if (mprotect((void *)(uintptr_t)(R1_BT + ((uint64_t)p << 12)), BT_UNIT * 4096, PROT_READ | PROT_WRITE)) ok = 0;
#endif
    BT_TEST(4); InterlockedDecrement(&g_bt_busy);
    return ok;
}
/* the pages open (or about to be) that the list does not name yet, up to max of them: none unless a thread is held in bt_commit */
static long bt_missed(uint32_t *out, long max) {
    long n = 0, m = g_bt_n; if (!g_bt_busy) return 0;
    static uint8_t in[BT_PAGES]; memset(in, 0, sizeof in); if (m > (long)BT_PAGES) m = BT_PAGES;
    for (long i = 0; i < m; i++) { uint32_t p = __atomic_load_n(&g_bt_list[i], __ATOMIC_ACQUIRE); if (p) in[p - 1] = 1; }
    for (size_t p = 0; p < BT_PAGES && n < max; p++) if (g_bt_page[p] && !in[p]) out[n++] = (uint32_t)p;
    return n;
}
static int bt_open(uint64_t at) { size_t p = (size_t)((at - R1_BT) >> 12); return __atomic_load_n(&g_bt_page[p], __ATOMIC_ACQUIRE) || bt_commit(p); }
static long bt_reset(void) {                            /* every page given back, all marks with it; a mark made meanwhile opens its page again */
    if (g_bt_busy) return 0;                            /* (a thread held in bt_commit has its place in the list already: nothing given back, the old marks only cost a look) */
    static uint32_t old[BT_PAGES]; long n = InterlockedExchange(&g_bt_n, 0); if (n > (long)BT_PAGES) n = BT_PAGES;
    memcpy(old, g_bt_list, (size_t)n * sizeof *old);
    memset(g_bt_list, 0, (size_t)n * sizeof *old);
    for (long i = 0; i < n; i++) {
        if (!old[i]) continue;
        size_t p = old[i] - 1; __atomic_store_n(&g_bt_page[p], 0, __ATOMIC_RELEASE);
#ifdef _WIN32
        VirtualFree((void *)(uintptr_t)(R1_BT + ((uint64_t)p << 12)), 4096, MEM_DECOMMIT);
#elif !defined(__APPLE__)
        memset((void *)(uintptr_t)(R1_BT + ((uint64_t)p << 12)), 0, 4096);
#endif
    }
#ifdef __APPLE__                                        /* (after g_bt_page: the four pages of a unit go together; new memory over it reads zeros) */
    for (long i = 0; i < n; i++) if (old[i] && !((old[i] - 1) % BT_UNIT)) mmap((void *)(uintptr_t)(R1_BT + ((uint64_t)(old[i] - 1) << 12)), BT_UNIT * 4096, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
#endif
    for (int t = 0; g_bt_busy && t < 40; t++) Sleep(1);      /* (threads that came meanwhile, not held: a page of theirs may have got a place in the list as it was) */
    static uint8_t in[BT_PAGES]; memset(in, 0, sizeof in); long m = g_bt_n;
    for (long i = 0; i < m && i < (long)BT_PAGES; i++) { uint32_t p = g_bt_list[i]; if (p) in[p - 1] = 1; }
    for (size_t p = 0; p < BT_PAGES; p++) if (g_bt_page[p] && !in[p]) g_bt_list[InterlockedIncrement(&g_bt_n) - 1] = (uint32_t)p + 1;
    return n;
}
#if defined(_WIN32) || defined(__APPLE__)
static LONG CALLBACK bt_veh(EXCEPTION_POINTERS *e) {
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2 || (uint64_t)r->ExceptionInformation[1] - R1_BT >= R1_BT_BYTES) return EXCEPTION_CONTINUE_SEARCH;
    return bt_commit((size_t)((uint64_t)(r->ExceptionInformation[1] - R1_BT) >> 12)) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
#endif
#define R1_GAME_BYTES 0xf80000000ull                    /* 62 GB: what the game asks for */
#define R1_IMG_OFF 0x1100000000ull                      /* WIN2, 8 GB */
#define R1_SMALL_OFF 0x1510000000ull                    /* (above the SDK image at 0x7500000000) */
#define R1_HEAP_OFF 0x1780000000ull
#define R1_HEAP_BYTES (32ull << 30)                     /* (r1_state.c AR_SIZE) */
static uint64_t g_r1_low = R1_LOW; static void *g_r1_hold[2]; static int g_r1_tries;
static void *r1_at(uint64_t a, size_t n, DWORD type, DWORD prot) {      /* exactly there, or NULL */
    void *p = VirtualAlloc((void *)(uintptr_t)a, n, type, prot); if (!p || p == (void *)(uintptr_t)a) return p;
    VirtualFree(p, 0, MEM_RELEASE); return NULL;
}
static void r1_place(void) {
    const char *e = getenv("SSBU_R1_PLACE"); int first = e ? atoi(e) : 0;      /* (test: the places before this one are taken as not free) */
    for (int k = first; k < 1000; k++) {
        uint64_t w = R1_LOW + (uint64_t)k * R1_LOW_BYTES; g_r1_tries++;
        void *a = r1_at(w, R1_GAME_BYTES, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS), *b = a ? r1_at(w + R1_HEAP_OFF, R1_HEAP_BYTES, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS) : NULL;
        if (b) { g_r1_low = w; g_r1_hold[0] = a; g_r1_hold[1] = b; return; }
        if (a) VirtualFree(a, 0, MEM_RELEASE);
    }
}
int r1_marks_start(void) {
#ifdef _WIN32
    g_bt_there = VirtualAlloc((void *)(uintptr_t)R1_BT, R1_BT_BYTES, MEM_RESERVE, PAGE_READWRITE) == (void *)(uintptr_t)R1_BT;
    if (g_bt_there) AddVectoredExceptionHandler(1, bt_veh);
#elif defined(__APPLE__)
    void *p = mmap((void *)(uintptr_t)R1_BT, R1_BT_BYTES, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);      /* (without MAP_FIXED: elsewhere if the place is taken) */
    g_bt_there = p == (void *)(uintptr_t)R1_BT;
    if (!g_bt_there && p != MAP_FAILED) munmap(p, R1_BT_BYTES);
    if (g_bt_there && !AddVectoredExceptionHandler(1, bt_veh)) g_bt_there = 0;
#else
    void *p = mmap((void *)(uintptr_t)R1_BT, R1_BT_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    g_bt_there = p == (void *)(uintptr_t)R1_BT;
    if (!g_bt_there && p != MAP_FAILED) munmap(p, R1_BT_BYTES);      /* (a kernel that does not know the flag puts it elsewhere) */
    if (g_bt_there) madvise(p, R1_BT_BYTES, MADV_NOHUGEPAGE);      /* (a mark costs 4 KB of memory, not 2 MB) */
#endif
    if (g_bt_there) r1_place();
    return g_bt_there;
}
/* [a, a + n) was written by our own code: its blocks marked as the game's stores do (memory outside the table's reach: nothing) */
static void bt_mark(uint64_t a, uint64_t n) {
    if (!n || !g_bt_there || n > R1_LOW_BYTES || (a - g_r1_low >= R1_LOW_BYTES && a - R1_LOW - R1_IMG_OFF >= 0x200000000ull)) return;
    uint8_t *m = R1_BT_OF(a), *last = R1_BT_OF(a + n - 1);
    for (;;) {
        uint8_t *end = (uint8_t *)(((uintptr_t)m | 4095) + 1); if (end > last + 1) end = last + 1;
        if (bt_open((uint64_t)(uintptr_t)m)) memset(m, 1, (size_t)(end - m));      /* (committed first: no fault inside memset, upper_halves.h) */
        if (end > last) return;
        m = end;
    }
}
void *r1_low_alloc(int what, size_t n, unsigned long type, unsigned long prot) {      /* what: R1_PUT_ (hostrt.h) */
    static volatile LONG64 next; void *p = NULL;
    if (what != R1_PUT_SMALL) {
        void **h = &g_r1_hold[what == R1_PUT_HEAP]; p = InterlockedExchangePointer(h, NULL);
        if (p && n <= (what == R1_PUT_HEAP ? R1_HEAP_BYTES : R1_GAME_BYTES) && !(type & MEM_COMMIT)) return p;
        if (p) { VirtualFree(p, 0, MEM_RELEASE); p = n <= R1_IMG_OFF ? r1_at((uint64_t)(uintptr_t)p, n, type, prot) : NULL; }
    } else {
        uint64_t o = R1_SMALL_OFF + (uint64_t)InterlockedExchangeAdd64(&next, (LONG64)((n + 0xffff) & ~(size_t)0xffff));
        if (o + n <= R1_HEAP_OFF) p = r1_at(g_r1_low + o, n, type, prot);
    }
    return p ? p : VirtualAlloc(NULL, n, type, prot);      /* (elsewhere: the game runs as well, only a mark there falls on some other block) */
}
