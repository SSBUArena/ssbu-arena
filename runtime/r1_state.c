/* Track R1 (TEST ONLY, behind SSBU_R1): save / restore of the simulation state, the base of run-ahead and rollback.
 *   SSBU_R1=<N>,<K>[,<P>,<C>]  at fight frame N (counted at player 1's pad poll from the input mark "fight", one per
 *   fight frame in SSBU_DETERMINISTIC mode) the guest state is SAVED at the main loop's frame end (main 0x710386fc30
 *   called from 0x7103747b78: logic of the iteration done, present / tick / fence done); the fight runs K frames
 *   (player 1's pad values are recorded); at fight frame N + K the state is RESTORED and the same K frames run again
 *   with the recorded pad values (the input sequence does not advance meanwhile, so afterwards it continues exactly
 *   where the first pass left it); then every P frames again, C cycles in all (default P = 0, C = 1).
 * What is saved: every committed read-write page of (1) the game's address region(s) (nn::os::AllocateAddressRegion,
 * the one reservation of >= 16 GB), (2) the guest image and the loaded modules (0x7100000000..0x7300000000: .data /
 * .bss), (3) the main thread's guest stack, (4) the guest TLS blocks (tpidr) of every guest thread; plus the main
 * thread's guest registers at the save point. Restore = page compare, only differing pages are copied back.
 * Check: at the end of the re-run the pages the first pass changed are compared with their first-pass end state
 * (SSBU_R1 report "verify"), next to the fighters' hash (SSBU_FIGHT_HASH) that the comparison script reads.
 * Nothing here runs without SSBU_R1. No game content in this file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#ifndef _WIN32
int rbn_room_rollback(void); int rbg_squad_active(void);
#include "plat/rb_mac.h"                           /* macOS and Linux: held threads, fault handlers, page protection for this engine (plat_posix.c) */
#endif
#include "runtime.h"
#include "hostrt.h"
#include "r1_limits.h"
#include "r1_table.h"                               /* the game DLL's marks: their table */
#include "commit_probe.h"                           /* (rb-mem) ask Windows for commit (page file growth) before rollback is turned off */


int hook_install(uint64_t addr, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);
int guest_thread_info(int i, Ctx **c, const char **name, HANDLE *h);
uint64_t *os_guest_tls(int i); int os_tls_top(void); int os_threads_starting(long *began);      /* os_threads.c: the nn::os TLS slots of guest thread i (-1: of the calling thread); how many are in use */
DWORD guest_thread_tid(int i, HANDLE h);          /* (round 9) os_threads.c: GetThreadId(h) without the system call (SSBU_TIDCACHE) */
void os_r1_objs(void (*cb)(uint64_t key, int signaled, int count, uint64_t len, uint64_t thread, uint64_t stack, uint64_t stack_size));     /* os_threads.c */

#define PG 4096
#define MAXR 8192
typedef struct { uint8_t *a; size_t n; uint8_t *s; uint8_t *dirty; uint8_t *learn; uint8_t *async; int xrw; } Rng;   /* dirty / learn: one byte per page; xrw: (0.2.11) some of it not plain PAGE_READWRITE */
static Rng g_r[MAXR];
static int g_nr;
static int g_on = -1, g_n, g_k, g_p, g_c, g_cycle, g_phase;        /* phase 0 idle, 1 first pass, 2 re-run, 3 done */
static long long g_ff, g_target;
static uint8_t *g_heap_base[8]; static int g_nheap;
static Ctx g_ctx_save;
static double g_qpf;
static double now_ms(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / g_qpf; }
/* (stability phase 2026-11-04) per-tick time of our parts (rb_rollback.c logs a slow tick with them) */
double g_tt[20]; long long g_ttn[20];
static double tt_up_s(void) { FILETIME c, e, k, u, n; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u); GetSystemTimeAsFileTime(&n); return (double)((((ULONGLONG)n.dwHighDateTime << 32) | n.dwLowDateTime) - (((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime)) / 1e7; }
static const char *const g_tt_name[20] = {"capture", "load", "hold quiet", "hold restore", "workers hold H1", "unpark", "live rsps", "fibers restore", "fibers save", "stack ww", "sweep", "copy (cp_run)", "cb load", "meta capture", "fiber reap", "rgc after", "alloc check", "lua gc idle", "lua gc step max", "lua gc in pass"};
#define TT_DEF(ret, name, params, args, k) static ret name##_tt params; static ret name params { double _t = now_ms(); ret _r = name##_tt args; g_tt[k] += now_ms() - _t; g_ttn[k]++; return _r; }
#define TT_DEFV(name, params, args, k) static void name##_tt params; static void name params { double _t = now_ms(); name##_tt args; g_tt[k] += now_ms() - _t; g_ttn[k]++; }

static FILE *g_log;
static char g_born[2048]; static int g_nborn;
static uint64_t g_catch_addr;
__declspec(dllexport) uint8_t *r1_m1, *r1_m2;          /* the exe's own copy (r1src\sdklift_gen.c built with R1_MARK) */
__declspec(dllexport) uint64_t r1_lo1, r1_n1, r1_n2;
static int g_fast = -1, g_learn = 5, g_fcheck;
static void async_learn(void); static void fast_report(void); static void fast_check(void); static void mark_report(void);
#define LOG(...) do { fprintf(g_log, __VA_ARGS__); fflush(g_log); } while (0)

/* end-of-first-pass copies of the pages the first pass changed */
typedef struct { uint8_t *a; uint8_t d[PG]; } EPage;
static EPage *g_e; static size_t g_ne, g_ecap;
/* player 1's pad values, recorded in the first pass and given again in the re-run */
typedef struct { uint64_t b; int lx, ly, rx, ry; } PadRec;
static PadRec g_pad[8192]; static int g_npad, g_ipad;
/* timing */
static double g_t_pass1, g_t_rerun, g_t_first_frame;
static long long g_pass_frames;

/* run-ahead (round 5): SSBU_RUNAHEAD=1 (or graphics.ini `runahead = on`, gfx_options.c); default OFF.
 * R2 (r1_ring.c): SSBU_RB_SIM (the snapshot ring's rollback simulation) uses the same machinery; default OFF. */
static double g_rgp_wcyc; static int g_rgs_prof; static int rgs_wanted(void); static void rgs_step(Ctx *c); static int rgs_poll(void); static void rgs_pad(uint64_t *b, int *lx, int *ly, int *rx, int *ry); static int rgs_skip_now(void); static void rgs_report(void); static void rgp_wait_note(uint64_t lr, double dt);
/* (issue #6) on 13.0.5 run-ahead stays off (hostrt.c game_rb_blocked: only with SSBU_R1_1305=0 since 2026-11-09); the player who turned it on (or
 * whose launcher asked for the online rollback, rb_net.c) is told once the menus are on the screen */
static DWORD WINAPI ra_1305_note(void *p) {
    long long nvn_front_frame_next(void); void menu_popup(const char *title, const char *text); extern const char *const g_rb_1305_text;
    for (int i = 0; i < 600 && nvn_front_frame_next() < 240; i++) Sleep(100);      /* the game's menus are up (about 4 s of frames) */
    char t[320];
    snprintf(t, sizeof t, "%s%s Offline play is not affected.", g_rb_1305_text, p ? " Run-ahead (Online & netplay page) is off for the same reason." : "");
#ifdef __APPLE__
    menu_popup("Rollback on macOS", t);
#else
    menu_popup("Game update 13.0.5", t);
#endif
    printf("r1: told the player: %s\n", t); fflush(stdout);      /* (not LOG: g_log is opened only when r1 is on) */
    return 0;
}
static int ra_wanted(void) {
    static int w = -1;
    if (w < 0) {
        const char *e = getenv("SSBU_RUNAHEAD"); int gfx_runahead(void), game_rb_blocked(void);
        int ra = e ? (e[0] && e[0] != '0') : gfx_runahead();
        if (game_rb_blocked()) {
            const char *rb = getenv("SSBU_RB_NET");
            w = 0;
            if (ra || (rb && rb[0] && rb[0] != '0')) CloseHandle(CreateThread(NULL, 0, ra_1305_note, ra ? (void *)1 : NULL, 0, NULL));
        } else w = rgs_wanted() || ra;
    }
    return w;
}
int r1_on(void) {
    if (g_on < 0) {
        const char *e = getenv("SSBU_R1");
        g_on = (e && e[0] && e[0] != '0') || ra_wanted();
        if (g_on) {
            if (e) sscanf(e, "%d,%d,%d,%d", &g_n, &g_k, &g_p, &g_c);
            if (g_k <= 0) g_k = 8;
            if (g_c <= 0) g_c = 1;
            if (g_p < 2 * g_k + 2) g_p = 2 * g_k + 2;
            g_target = g_n;
            LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf = (double)f.QuadPart;
            const char *lp = getenv("SSBU_R1_LOG");
            g_log = lp && lp[0] ? fopen(lp, "w") : NULL;
            if (!g_log) g_log = stdout;
        }
    }
    return g_on;
}

/* ---------------------------------------------------------------- the ranges */
static int g_add_xrw = 1;                               /* (0.2.11) what add_range gets now is not plain read-write (unknown: 1) */
static void add_range(uint8_t *a, size_t n) {
    if (g_nr >= MAXR) return;
    if (g_nr && g_r[g_nr - 1].a + g_r[g_nr - 1].n == a) { g_r[g_nr - 1].n += n; g_r[g_nr - 1].xrw |= g_add_xrw; return; }
    g_r[g_nr].a = a; g_r[g_nr].n = n; g_r[g_nr].xrw = g_add_xrw; g_nr++;
}
static int rw(DWORD p) { return (p & 0xff) == PAGE_READWRITE || (p & 0xff) == PAGE_EXECUTE_READWRITE; }
/* the committed read-write parts of [lo, hi) */
static void add_span(uint8_t *lo, uint8_t *hi) {
    MEMORY_BASIC_INFORMATION m;
    for (uint8_t *p = lo; p < hi && VirtualQuery(p, &m, sizeof m); p = (uint8_t *)m.BaseAddress + m.RegionSize) {
        if (m.State == MEM_COMMIT && rw(m.Protect) && !(m.Protect & PAGE_GUARD)) {
            uint8_t *a = (uint8_t *)m.BaseAddress, *b = a + m.RegionSize;
            if (a < lo) a = lo;
            if (b > hi) b = hi;
            g_add_xrw = m.Protect != PAGE_READWRITE; add_range(a, (size_t)(b - a)); g_add_xrw = 1;
        }
    }
}
static void add_alloc(void *inside) {
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(inside, &m, sizeof m) || !m.AllocationBase) return;
    uint8_t *base = (uint8_t *)m.AllocationBase, *p = base;
    /* (0.2.11) one walk (it walked the reservation twice: to find its end, then add_span over it): the committed read-write parts */
    while (VirtualQuery(p, &m, sizeof m) && m.AllocationBase == base) {
        if (m.State == MEM_COMMIT && rw(m.Protect) && !(m.Protect & PAGE_GUARD)) { g_add_xrw = m.Protect != PAGE_READWRITE; add_range((uint8_t *)m.BaseAddress, m.RegionSize); g_add_xrw = 1; }
        p = (uint8_t *)m.BaseAddress + m.RegionSize;
    }
}
static uint8_t *g_ar;
static uint64_t ar_committed(void);
/* (port of FrankyFromEarthBound e00c648) a reservation of the game's: one it asked for (nn::os::AllocateAddressRegion, nncxxrt.c
 * keeps them) or the guest C heap. Any other mapping of >= 16 GB is not game state: a room maker on Linux had one of 33 GB
 * beside the game's window, and taking it made the first save need 22 GB of free commit: rollback off for that match. */
static int game_reservation(uint8_t *b) {
    if (b == g_ar) return 1;
    uint64_t gb, gs;
    for (int i = 0; cxxrt_guest_region_at(i, &gb, &gs); i++) if ((uint8_t *)(uintptr_t)gb == b) return 1;
    return 0;
}
static void heap_found(uint8_t *b, size_t span) {
    if (!game_reservation(b)) { LOG("r1: a reservation of %.1f GB at %p is not the game's: left out of the state\n", span / 1073741824.0, (void *)b); return; }
    if (g_nheap < 8) g_heap_base[g_nheap++] = b;
}
static void find_heaps(void) {             /* once: the game's reservations of >= 16 GB (its address region, the guest C heap) */
    MEMORY_BASIC_INFORMATION m;
    uint8_t *cur = NULL; size_t span = 0;
    for (uint8_t *p = (uint8_t *)0x10000; (uintptr_t)p < 0x7FFFFFFF0000ull && VirtualQuery(p, &m, sizeof m); p = (uint8_t *)m.BaseAddress + m.RegionSize) {
        if (m.AllocationBase != cur) {
            if (cur && span >= (16ull << 30)) heap_found(cur, span);
            cur = (uint8_t *)m.AllocationBase; span = 0;
        }
        if (cur) span += m.RegionSize;
    }
    if (cur && span >= (16ull << 30)) heap_found(cur, span);
    for (int i = 0; i < g_nheap; i++) LOG("r1: game address region %d at %p\n", i, (void *)g_heap_base[i]);
}
static uint64_t g_ex[512][2]; static int g_nex;                       /* other guest threads' stacks: never saved / restored */
static void ex_cb(uint64_t key, int sig, int cnt, uint64_t len, uint64_t thread, uint64_t stack, uint64_t size) {
    (void)key; (void)sig; (void)cnt; (void)len; (void)thread;
    if (stack && size && g_nex < 512) { g_ex[g_nex][0] = stack & ~(uint64_t)(PG - 1); g_ex[g_nex][1] = (stack + size + PG - 1) & ~(uint64_t)(PG - 1); g_nex++; }
}
static int cmp_rng(const void *x, const void *y) { const Rng *a = x, *b = y; return a->a < b->a ? -1 : a->a > b->a; }
/* host DLLs that run fighter code (fighters_bin\*.dll, track S): their writable sections are simulation state too */
#include <tlhelp32.h>
/* (0.2.11) the modules the game loads (nnro.c: the script modules; fighter_host.c: the fighter DLLs), registered at the load:
 * their mark maps are set at once once the marks are on, and the fighter DLLs' writable sections are listed from here; the
 * ring's base used to take a module snapshot (CreateToolhelp32Snapshot) twice, ~30 ms each, with the game stopped. */
static HMODULE g_lmod[1024]; static uint8_t g_lmod_f[1024]; static volatile LONG g_nlmod;
static SRWLOCK g_lmod_lock = SRWLOCK_INIT;
static uint8_t **pm1, **pm2; static uint64_t *plo1, *pn1, *pn2;
/* THE GAME DLL'S BLOCK MARKS (runtime.h R1_BT, r1_table.h; g_blocks: the DLL exports r1_blocks). Before every sweep bt_fold (r1_ring.c) empties the
 * table into the page maps *pm1 / *pm2 (here g_dm1 / g_dm2, not the DLL's) and, for the loads, into g_bm1 / g_bm2: a bit for each of a page's
 * 16 blocks, kept until a load of the page takes them (ln_take). Everything after that is as with page marks. */
static uint8_t *g_dm1, *g_dm2; static uint16_t *g_bm1, *g_bm2; static int g_blocks; static void bt_fold(void);
static uint8_t *g_win1; static uint64_t g_wn1;
/* SSBU_RB_LINES (default 1; 0 = whole pages): a ring load writes back only the blocks the game DLL wrote (its table, runtime.h R1_BT, emptied
 * into g_bm1 / g_bm2, 16 bits a page). Every other writer of guest memory (the exe's own marks: sdklift_gen.c, r1_wrote; the script modules;
 * the stacks' write watch; re-marks) marks its own page maps g_m1h / g_m2h, whose pages a load writes back whole (r1_ring.c g_rg_full). */
static uint8_t *g_m1h, *g_m2h; static int g_lines, g_ln_off; static HMODULE g_mark_dll;      /* g_lines: the maps are split (for good); g_ln_off: loads write whole pages */
/* (round 10, SSBU_RB_LINES) pages the render thread's replay wrote (nvn_gl.c nvn_snap_wrote: UPDATE_UBO, CLEAR_BUF, COPY_BUF_BUF, compute
 * buffers landing; no marks there) since the page's last load: a load writes such a page back whole, as before the line loads */
static uint8_t *g_rm1, *g_rm2;
static int ma_nomod(HMODULE h) {                      /* (TEST ONLY, r1_ring.c SSBU_RB_MARK_AUDIT_NOMOD=<text>) 1 = this module gets no mark maps: a planted fault */
    static const char *no = (const char *)1; if (no == (const char *)1) no = getenv("SSBU_RB_MARK_AUDIT_NOMOD");
    char mn[MAX_PATH]; if (!no || !*no || !GetModuleFileNameA(h, mn, MAX_PATH) || !strstr(mn, no)) return 0;
    static int said; if (said++ < 4) LOG("r1: TEST: the mark maps are NOT given to %s\n", mn); return 1;
}
static int lmod_maps(HMODULE h) {                     /* 1 = its maps were set now */
    if (!pm1 || !*pm1) return 0;
    if (ma_nomod(h)) return 0;
    uint8_t **a1 = (uint8_t **)GetProcAddress(h, "r1_m1"), **a2 = (uint8_t **)GetProcAddress(h, "r1_m2");
    uint64_t *l1 = (uint64_t *)GetProcAddress(h, "r1_lo1"), *n1 = (uint64_t *)GetProcAddress(h, "r1_n1"), *n2 = (uint64_t *)GetProcAddress(h, "r1_n2");
    if (!a1 || !a2 || !l1 || !n1 || !n2 || h == g_mark_dll || *a1 == (g_m1h ? g_m1h : *pm1)) return 0;      /* (h == g_mark_dll: mark_setup's own) */
    *a1 = g_m1h ? g_m1h : *pm1; *a2 = g_m2h ? g_m2h : *pm2;      /* (round 10) the other writers' maps (SSBU_RB_LINES) */ *l1 = (uint64_t)(uintptr_t)g_win1; MemoryBarrier(); *n2 = 0x200000000ull; *n1 = g_wn1;      /* (WN2) */
    return 1;
}
void r1_module_loaded(void *h, int fighter) {
    if (!h) return;
    AcquireSRWLockExclusive(&g_lmod_lock);
    if (g_nlmod < 1024) { g_lmod[g_nlmod] = (HMODULE)h; g_lmod_f[g_nlmod] = (uint8_t)fighter; g_nlmod++; }
    ReleaseSRWLockExclusive(&g_lmod_lock);
    lmod_maps((HMODULE)h);
}
static void add_fighter_dlls(void) {
    int nmod = 0; size_t bytes = 0;
    AcquireSRWLockShared(&g_lmod_lock);
    for (LONG k = 0; k < g_nlmod; k++) {
        if (!g_lmod_f[k] || getenv("SSBU_R1_NO_DLLS")) continue;
#ifdef _WIN32                                       /* (no module is registered as a fighter's any more: r1_module_loaded's callers) */
        uint8_t *b = (uint8_t *)g_lmod[k];
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
        IMAGE_SECTION_HEADER *sh = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
            if (sh[i].Characteristics & IMAGE_SCN_MEM_WRITE) {
                size_t n = (sh[i].Misc.VirtualSize + PG - 1) & ~(size_t)(PG - 1);
                add_span(b + sh[i].VirtualAddress, b + sh[i].VirtualAddress + n); bytes += n;
            }
#endif
        nmod++;
    }
    ReleaseSRWLockShared(&g_lmod_lock);
    if (g_cycle == 0 && g_phase == 0) LOG("r1: fighter DLLs: %d, writable sections %.1f KB\n", nmod, bytes / 1024.0);
}
/* (R3 hs13, tw1j) the full save's copy of every range (r->s, ~1.9 GB in a match) is page memory of its own, not CRT heap: the
 * first save of the ring / run-ahead gives it back (decommits it) range by range while mark_setup moves it into the shadow,
 * so the peak commit is ~one copy of the game's memory instead of two (tw1j: a failed malloc there, not checked, crashed in
 * memcpy while the PC had 4-8 GB of free commit). Every allocation of that save is checked: on failure the save fails
 * cleanly (g_save_failed = 2) and the caller turns rollback off for the match. */
static int rs_probe_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_COMMIT_PROBE"); on = !(e && e[0] == '0'); } return on; }      /* (rb-mem) commit_probe.h */
#ifdef _WIN32
static void *rs_alloc(size_t n) { return rs_probe_on() ? commit_alloc_retry(n, 10, 50) : n ? VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : NULL; }      /* (rb-mem) a page file growing meanwhile is waited for, 0.5 s at most */
#else
static void *rs_alloc(size_t n) { return n ? VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : NULL; }
#endif
static void rs_free(void *p) { if (p) VirtualFree(p, 0, MEM_RELEASE); }
static void release(void);
static int g_rs_drop;                                   /* set by the first save's callers (the ring, run-ahead): r->s given back during mark_setup */
static double g_fs_t[3];                                  /* (0.2.11) the first save's parts: compare start, compare end, mark setup end */
static uint8_t *g_save_diff;                             /* (0.2.11) the full save's compare after the pause: 1 = the page differs */
/* (Arena 0.2.11) the first full save's passes over the whole game memory (about 2 GB: the copy, the compare after the pause, the
 * shadow's fill) ran on main alone, ~1.5 s at the first frame of a rollback match: the freeze players saw. They now go through
 * the copy threads (cp_*, below) with as many helpers as the CPU allows (cp_run_big). Same bytes, same order of effects.
 * SSBU_R1_BIG_THREADS=<n> (default: logical processors - 2, at most 8; 0 = main alone, the old way). */
static void cp_init(void); static void cp_reserve(size_t n); static void cp_add(uint8_t *d, const uint8_t *s);
static void cp_add_range(uint8_t *d, const uint8_t *s, size_t n); static void cp_run_big(void); static void cp_cmp_big(uint8_t *res);
static void cp_clear(void); static int g_ncp_big;
static double pf_committed_mb(void); static int pf_adopt(uint8_t *base, size_t n);      /* (feat/rb-start) the shadow prefill, below */
static int lb_wanted(void); static int lb_prepare(size_t np); static void lb_add(uint8_t *a, int xrw); static void lb_start(long long frame, double hold_t0);
static size_t g_rg_n1, g_rg_n2; static int rgs_wanted(void);
/* (0.2.11) g_lazy1: this first save is the ring's and lazy: the shadow is filled behind the game (r1_ring.c, the lazy base); no
 * copy of the whole memory (r->s), no pause and compare (the "async" pages: only run-ahead's restore used them). SSBU_RB_LAZY=0: off */
static int g_lazy1;
static int g_rb_test_nomem = -1;                        /* SSBU_RB_NET_TEST_NOMEM (test only): 1 = the commit check says no, 2 = an allocation of the full save fails, 3 = the ring's own allocations fail, 4 = the shadow's commit fails */
static int rb_test_nomem(void) { if (g_rb_test_nomem < 0) { const char *e = getenv("SSBU_RB_NET_TEST_NOMEM"); g_rb_test_nomem = e ? atoi(e) : 0; } return g_rb_test_nomem; }
static double g_save_need_mb, g_save_avail_mb;          /* the last commit check (MB) */
static uint8_t *ls_pool_meta(size_t *n);              /* R4 (rb_learned.c) */
static void collect(Ctx *c) {
    for (int i = 0; i < g_nr; i++) { rs_free(g_r[i].s); g_r[i].s = NULL; free(g_r[i].dirty); free(g_r[i].async); }
    g_nr = 0;
    if (!g_nheap) find_heaps();
    for (int i = 0; i < g_nheap; i++) add_alloc(g_heap_base[i]);
    add_span((uint8_t *)0x7100000000ull, (uint8_t *)0x7300000000ull);
    add_fighter_dlls();
    { size_t pmn; uint8_t *pm = ls_pool_meta(&pmn); if (pm && pmn) add_span(pm, pm + pmn); }      /* R4: the presentation pool's bookkeeping (rb_learned.c) */
    if (g_catch_addr && !getenv("SSBU_R1_NO_CATCH")) {     /* nnunwind.c: the catch frames (guest CFA -> host jmp_buf) */
        size_t before = 0, after = 0; for (int i = 0; i < g_nr; i++) before += g_r[i].n;
        size_t cn = 8192 * 16; { const char *e = getenv("SSBU_R1_TEST_CATCH_KB"); if (e && atoi(e) > 0 && (size_t)atoi(e) * 1024 < cn) cn = (size_t)atoi(e) * 1024; }   /* (hs15, TEST ONLY) only that much of the table in the state: the pp3h crash on purpose */
        add_span((uint8_t *)(uintptr_t)g_catch_addr, (uint8_t *)(uintptr_t)g_catch_addr + cn);
        for (int i = 0; i < g_nr; i++) after += g_r[i].n;
        static int said; if (!said++ || after - before < 8192 * 16) LOG("r1: the catch table (%u KB) is in the state with %.1f KB%s\n", 8192 * 16 / 1024, (after - before) / 1024.0, after - before < 8192 * 16 ? ": NOT ALL OF IT (pages never written are copy-on-write; hs15)" : "");
    }
    if (g_ar) add_alloc(g_ar);
    add_alloc((void *)(uintptr_t)c->x[31]);
    add_alloc((void *)(uintptr_t)c->tpidr);
    Ctx *tc; const char *nm; HANDLE h;
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) if (tc->tpidr) add_alloc((void *)(uintptr_t)tc->tpidr);
    qsort(g_r, (size_t)g_nr, sizeof g_r[0], cmp_rng);
    int o = 0;                                        /* drop duplicates (two threads in one block) */
    for (int i = 0; i < g_nr; i++) {
        if (o && g_r[i].a < g_r[o - 1].a + g_r[o - 1].n) continue;
        g_r[o++] = g_r[i];
    }
    g_nr = o;
    if (!getenv("SSBU_R1_CUT_STACKS")) return;
    g_nex = 0; os_r1_objs(ex_cb);
    for (int e = 0; e < g_nex; e++) {                 /* cut [lo, hi) out of every range */
        uint8_t *lo = (uint8_t *)(uintptr_t)g_ex[e][0], *hi = (uint8_t *)(uintptr_t)g_ex[e][1];
        for (int i = 0; i < g_nr; i++) {
            Rng *r = &g_r[i]; uint8_t *a = r->a, *b = r->a + r->n;
            if (hi <= a || lo >= b) continue;
            if (lo > a && hi < b && g_nr < MAXR) {     /* split */
                memmove(&g_r[i + 2], &g_r[i + 1], (size_t)(g_nr - i - 1) * sizeof g_r[0]); g_nr++;
                g_r[i + 1].a = hi; g_r[i + 1].n = (size_t)(b - hi); r->n = (size_t)(lo - a);
            } else if (lo <= a && hi >= b) { r->n = 0; }
            else if (lo <= a) { r->a = hi; r->n = (size_t)(b - hi); }
            else r->n = (size_t)(lo - a);
        }
    }
    int o2 = 0; for (int i = 0; i < g_nr; i++) if (g_r[i].n) g_r[o2++] = g_r[i];
    g_nr = o2;
}

/* ---------------------------------------------------------------- nn::os objects (compared, not restored) */
typedef struct { uint64_t key; int sig, cnt; uint64_t len; } OsRec;
static OsRec *g_os; static int g_nos, g_oscap, g_os_diff, g_os_mode;
static OsRec *g_os2; static int g_nos2, g_os2cap;
static void os_cb(uint64_t key, int sig, int cnt, uint64_t len, uint64_t thread, uint64_t stack, uint64_t size) {
    (void)stack; (void)size;
    if (thread) return;
    OsRec **arr = g_os_mode ? &g_os2 : &g_os; int *n = g_os_mode ? &g_nos2 : &g_nos, *cap = g_os_mode ? &g_os2cap : &g_oscap;
    if (*n >= *cap) { *cap = *cap ? *cap * 2 : 4096; *arr = realloc(*arr, (size_t)*cap * sizeof **arr); }
    OsRec r = {key, sig, cnt, len}; (*arr)[(*n)++] = r;
}
static int cmp_os(const void *x, const void *y) { const OsRec *a = x, *b = y; return a->key < b->key ? -1 : a->key > b->key; }
static void os_compare(const char *when) {
    g_os_mode = 1; g_nos2 = 0; os_r1_objs(os_cb); g_os_mode = 0;
    qsort(g_os2, (size_t)g_nos2, sizeof *g_os2, cmp_os);
    int diff = 0, shown = 0, j = 0;
    for (int i = 0; i < g_nos2; i++) {
        while (j < g_nos && g_os[j].key < g_os2[i].key) j++;
        int same = j < g_nos && g_os[j].key == g_os2[i].key && g_os[j].sig == g_os2[i].sig && g_os[j].cnt == g_os2[i].cnt && g_os[j].len == g_os2[i].len;
        if (!same) {
            diff++;
            if (shown++ < 12) LOG("r1:   os object %llx %s: signaled %d count %d queue %llu (at the save: %s %d %d %llu)\n", (unsigned long long)g_os2[i].key, when,
                                  g_os2[i].sig, g_os2[i].cnt, (unsigned long long)g_os2[i].len, j < g_nos && g_os[j].key == g_os2[i].key ? "" : "new",
                                  j < g_nos && g_os[j].key == g_os2[i].key ? g_os[j].sig : 0, j < g_nos && g_os[j].key == g_os2[i].key ? g_os[j].cnt : 0,
                                  (unsigned long long)(j < g_nos && g_os[j].key == g_os2[i].key ? g_os[j].len : 0));
        }
    }
    LOG("r1: nn::os objects %s: %d of %d differ from the save point (events / semaphores / queues; not restored)\n", when, diff, g_nos2);
    g_os_diff = diff;
}

static void threads_report(const char *when) {
    Ctx *tc; const char *nm; HANDLE h; char buf[4096]; int o = 0;
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h) && o < 3900; i++)
        if (h) o += snprintf(buf + o, sizeof buf - o, " [%s: %s]", nm ? nm : "?", tc->in_import ? tc->in_import : "guest code");
    buf[o] = 0;
    LOG("r1: guest threads %s:%s\n", when, buf);
}


/* ---------------------------------------------------------------- the other guest threads: held at a wait while memory is copied */
typedef struct { HANDLE h; Ctx *c; const char *name; uint64_t from; const char *imp; Ctx regs; int held, parked, same; double wait_ms; uint64_t rsp, rip; int cok; uint64_t *tls; } Th;      /* tls: the thread's nn::os TLS slots (tls_save) */
/* (R3 hs16) cok: rsp / rip read by th_blocked while this thread is held (suspended by us ever since): live_rsps uses them
 * instead of asking Windows again (GetThreadContext of a thread blocked in the kernel costs ~20 us: 0.5 ms per capture) */
static int g_audio_free;
static void async_add(uint8_t *a);
static long long g_th_audio_other;                   /* (R3 hs11) ring loads that took an audio thread at another wait (ra_hold_restore) */
static Th g_th[256]; static int g_nth, g_th_mismatch, g_ninfo, g_park_ms = 500;
static int g_th_running;                              /* (R3 pub1) ra_hold_restore: threads still RUNNING (not blocked at a wait) after the 500 ms */
static int waiting_import(const char *s) { return s && (strstr(s, "Wait") || strstr(s, "wait") || strstr(s, "Sleep") || strstr(s, "Receive") || strstr(s, "Fiber") || strstr(s, "Timed")); }
/* (A3 online, SSBU_RB_SOCKWAIT, nnldn.c wait_vs) a thread blocked inside a socket call of the virtual network (NEX's recv thread in Poll):
 * its import name is then this marker (a waiting import). Held only when the kernel says it is blocked (never by HOLDFAST) */
static int sock_wait_mark(const char *s) { return s && !strncmp(s, "nn::socket wait", 15); }
static int th_blocked(HANDLE h);                            /* (defined below) */
static long long g_sockwait_holds, g_sockwait_refused;      /* (report) holds that took a thread at a socket wait; loads refused for one not back at its place */
static long long g_sockwait_short;                    /* (0.2.85, report) of those: refused at the short limit (SSBU_RB_SOCK_WAIT) */
/* restore_mode 0: hold every guest thread (except this one) once it is inside a waiting import, note where;
 * restore_mode 1: hold each once it waits at the SAME guest return address as at the save (500 ms at most) */
static struct { HANDLE h; int timeouts; } g_tmo[256]; static int g_ntmo;
static int *tmo_of(HANDLE h) { for (int i = 0; i < g_ntmo; i++) if (g_tmo[i].h == h) return &g_tmo[i].timeouts; if (g_ntmo < 256) { g_tmo[g_ntmo].h = h; return &g_tmo[g_ntmo++].timeouts; } return NULL; }
/* the guest threads that run, from place `from` on, to g_th (not the calling one); returns how many places there are */
static int th_list(int from) {
    DWORD me = GetCurrentThreadId(); Ctx *tc; const char *nm; HANDLE h; int i = from;
    for (; guest_thread_info(i, &tc, &nm, &h); i++) {
        if (!h || guest_thread_tid(i, h) == me) continue;
        if (g_nth >= 256) { static int said; if (!said++) LOG("r1: more than 256 guest threads run at once: thread %s is NOT held by the rollback\n", nm ? nm : "?"); continue; }
        Th *t = &g_th[g_nth++]; memset(t, 0, sizeof *t); t->h = h; t->c = tc; t->name = nm ? nm : "?"; t->tls = os_guest_tls(i);
    }
    return i;
}
/* (26/12) every thread of g_th is held: is one there that was started after the list was made, by a thread that ran on until its hold? It
 * would run while the state is saved or loaded. 0 = none; 1 = put at the end of g_th, to be held too; -1 = one was still starting after
 * `limit` ms (it has no place yet, so nobody can hold it). Asked again until 0: with every thread held nobody starts another.
 * SSBU_RB_HOLDMORE=0: not asked (as before). */
static int g_hold_more_on = -1; static long long g_hold_more_n, g_hold_more_fail;
static int hold_more_on(void) { if (g_hold_more_on < 0) { const char *e = getenv("SSBU_RB_HOLDMORE"); g_hold_more_on = !(e && e[0] == '0'); } return g_hold_more_on; }
/* Is a guest thread just starting? Waited for, `limit` ms; 1 = still there. A load that may not be refused suspends the threads made after its
 * state for good, wherever they are: one stopped before its place is counted (or while it lets another one go) stays "starting" for good, and
 * every hold would fail from then on. So after 500 ms of failed asks with no thread let go meanwhile those are not waited for any more. */
static int g_th_lost; static double g_th_wait0;
static int th_starting(double limit) {
    static long began0; long began; int n;
    for (double t0 = now_ms();; SwitchToThread()) {
        n = os_threads_starting(&began); if (n < g_th_lost) g_th_lost = n > 0 ? n : 0;      /* (a lost one went on after all) */
        if (n <= g_th_lost) { g_th_wait0 = 0; return 0; }
        double t = now_ms();
        if (g_th_wait0 == 0 || began != began0) { g_th_wait0 = t; began0 = began; }
        if (t - g_th_wait0 > 500) { LOG("r1: hold: %d guest threads have been starting for 500 ms (stopped by a load?): not waited for any more\n", n - g_th_lost); g_th_lost = n; g_th_wait0 = 0; return 0; }
        if (t - t0 > limit) return 1;
    }
}
static int th_more(double limit) {
    if (!hold_more_on()) return 0;
    if (th_starting(limit)) { g_hold_more_fail++; return -1; }
    int was = g_nth; g_ninfo = th_list(g_ninfo);
    if (g_nth == was) return 0;
    if (g_hold_more_n++ < 20) LOG("r1: hold: thread %s was started while the others were being held: held too\n", g_th[was].name);
    return 1;
}
static void park(int restore_mode) {
    if (!restore_mode) { g_nth = 0; g_ninfo = th_list(0); }
    g_th_mismatch = 0;
    int first = 0;
more:
    for (int i = first; i < g_nth; i++) {
        Th *t = &g_th[i];
        double t0 = now_ms();
        t->held = 0; t->parked = 0; t->same = 0; t->wait_ms = 0;
        if (g_audio_free && (strstr(t->name, "nus3") || strstr(t->name, "udio") || strstr(t->name, "sindou"))) continue;   /* audio runs on: its memory is left out */
        int *tm = tmo_of(t->h);
        if (tm && *tm >= 2) { if (restore_mode) t->same = 0; continue; }     /* never reaches a wait (nopus decode): not held */
        for (;;) {
            if (SuspendThread(t->h) == (DWORD)-1) break;
            const char *imp = t->c->in_import;
            int ok = waiting_import(imp) && (!restore_mode || (t->c->import_from == t->from && imp == t->imp));
            if (ok && sock_wait_mark(imp)) ok = th_blocked(t->h);      /* (SSBU_RB_SOCKWAIT) only blocked in the kernel */
            if (ok || now_ms() - t0 > g_park_ms) { t->held = 1; t->cok = 0; t->parked = ok; if (!ok && tm) (*tm)++; t->wait_ms = now_ms() - t0; break; }
            ResumeThread(t->h);
            SwitchToThread();
        }
        if (!restore_mode) { t->from = t->c->import_from; t->imp = t->c->in_import; t->regs = *t->c; }
        else { t->same = t->parked; if (!t->same) g_th_mismatch++; }
    }
    if (!restore_mode) { first = g_nth; if (th_more(g_park_ms) > 0) goto more; }
}
static void slow_report(const char *when) {        /* which thread made the hold long */
    char b[1500]; int o = 0;
    for (int i = 0; i < g_nth && o < 1400; i++) if (g_th[i].wait_ms > 1.0) o += snprintf(b + o, sizeof b - o, " [%s %.1f ms%s]", g_th[i].name, g_th[i].wait_ms, g_th[i].parked ? "" : " timeout");
    b[o] = 0;
    if (o) LOG("r1: hold %s: slow threads:%s\n", when, b);
}
/* (Arena perf) g_snd_keep (rb_rollback.c, from a rollback's load to its last re-run pass): unpark leaves the sound threads
 * suspended (one suspension each, kept in g_snd_kept; the next holds find them at their wait at once); snd_let_go resumes them.
 * The sound output has 5 buffers of 10.7 ms queued (nnaudio.c), the threads are held ~10-15 ms. SSBU_RB_SNDKEEP=0: off */
static int g_snd_keep; static HANDLE g_snd_kept[16]; static uint64_t g_snd_rsp[16], g_snd_rip[16]; static int g_nsnd_kept; static long long g_snd_keeps;
static int ra_audio(const char *n);
/* (rollback 8 ms) also threads the game's frames never wait for (network, save, sound helpers): each costs 2 system calls per hold and 1 per
 * let go, ~15 us each, 3 holds per rollback. Not the loaders or the module thread: a frame may wait for those. A kept thread's next holds
 * need no call at all (ra_hold_save: it is suspended at the wait it was checked at). SSBU_RB_IDLEKEEP=0: only the sound threads, checked. */
/* (rollback 8 ms) SSBU_RB_IDLEKEEP_MORE=0: not the loaders, the module thread, VSync. Default on: a frame that really waits for one of them in a re-run pass hangs (not seen; to be checked before a release: Kirby's copy abilities) */
static int g_keep_more = -1;
static int ra_keepable(const char *n) {
    if (g_keep_more < 0) { const char *e = getenv("SSBU_RB_IDLEKEEP_MORE"); g_keep_more = !(e && e[0] == '0'); }
    static int ik = -1; if (ik < 0) { const char *e = getenv("SSBU_RB_IDLEKEEP"); ik = !(e && e[0] == '0'); }
    if (ra_audio(n)) return 1;
    {   int rbg_squad_active(void); if (rbg_squad_active() && (strstr(n, "ResLoadingThread") || strstr(n, "ResInflateThread") || strstr(n, "ResUpdateThread") || strstr(n, "L2CDynamicModuleManager"))) return 0; }      /* (Battle Arena) a squad match: the loaders run (rb_rollback.c rbg_squad_settle) */
    if (ik >= 2 || ik < 0) {}
    return ik && (strstr(n, "BCATCacheStorage") || strstr(n, "LibcurlResolver") || strstr(n, "AsyncTonePreparer") || strstr(n, "nuscFileAsyncRequest") || strstr(n, "SaveStorage")
        || (g_keep_more && (strstr(n, "ResUpdateThread") || strstr(n, "ResLoadingThread") || strstr(n, "ResInflateThread") || strstr(n, "L2CDynamicModuleManager") || strstr(n, "VSync Count") || strstr(n, "UNKNOWN"))));
}
static int snd_kept_at(HANDLE h) { for (int k = 0; k < g_nsnd_kept; k++) if (g_snd_kept[k] == h) return k; return -1; }
/* (crash phase 2026-11-03) a sound thread kept suspended from a load to the last re-run pass may have been held by HOLDFAST (hf_same: the
 * same waiting import as before, no system-call check) while still inside obj() (the waiting-import mark is set before the object look-up):
 * it then owned g_table_lock through the re-run passes and the game's next nn::os call blocked for good (4 runs in 20 with trembling sticks).
 * unpark keeps it suspended only if it is blocked in a system call (one GetThreadContext). One that is not yet (it is a few us before its
 * wait) is let run and suspended again until it is, for up to 0.3 ms while it stays in the same waiting import: dropping the keep cost
 * ~0.25 ms per rollback tick on Battlefield (it had to be held again at the next load). Not there by then: resumed, not kept.
 * The check (a GetThreadContext per kept thread, ~0.25 ms per load with ~10 kept threads) is made only while some thread is inside obj()'s
 * locked part (os_threads.c g_obj_in): never otherwise, since the held threads are the only guest threads then.
 * SSBU_RB_KEEPCHECK=0: off; =2: no second try (resumed at once); =3: checked at every load. */
static int th_blocked(HANDLE h); static uint64_t g_tb_rsp, g_tb_rip;      /* (defined below) */
long long g_keep_unsafe, g_keep_settled; extern volatile LONG g_obj_in;      /* os_threads.c: threads inside obj()'s locked part */                /* (crash phase) sound threads not kept / kept after a second try */
TT_DEFV(unpark, (void), (), 5)
static void unpark_tt(void) {
    static int kc = -1; if (kc < 0) { const char *e = getenv("SSBU_RB_KEEPCHECK"); kc = e && *e ? atoi(e) : 1; }
    for (int i = 0; i < g_nth; i++) if (g_th[i].held) {
        g_th[i].held = 0;
        if (g_snd_keep && g_th[i].name && ra_keepable(g_th[i].name)) {
            int k = snd_kept_at(g_th[i].h);
            if (k >= 0) continue;                                  /* already kept: the hold took no suspension of its own */
            if (kc && (kc == 3 || g_obj_in > 0) && !th_blocked(g_th[i].h)) {      /* (crash phase) a thread is inside obj(): this one, if not at a system call */
                HANDLE h = g_th[i].h; const char *imp = g_th[i].c->in_import; uint64_t from = g_th[i].c->import_from; int st = 0;
                double t0 = now_ms();
                while (kc == 1 && now_ms() - t0 < 0.3) {          /* let it reach its wait, then suspend it there */
                    ResumeThread(h); SwitchToThread();
                    if (SuspendThread(h) == (DWORD)-1) { st = -1; break; }
                    if (g_th[i].c->in_import != imp || g_th[i].c->import_from != from) break;      /* it left the wait: not kept */
                    if (th_blocked(h)) { st = 1; break; }
                }
                if (st == 1 && g_nsnd_kept < 16) { g_snd_rsp[g_nsnd_kept] = g_tb_rsp; g_snd_rip[g_nsnd_kept] = g_tb_rip; g_snd_kept[g_nsnd_kept++] = h; g_snd_keeps++; g_keep_settled++; continue; }
                if (g_keep_unsafe++ < 10) LOG("r1: KEEP: %s suspended outside a system call: resumed, not kept\n", g_th[i].name);
                if (st == -1) continue;                            /* the suspension failed: it runs already */
            } else if (g_nsnd_kept < 16) { g_snd_rsp[g_nsnd_kept] = g_th[i].rsp; g_snd_rip[g_nsnd_kept] = g_th[i].rip; g_snd_kept[g_nsnd_kept++] = g_th[i].h; g_snd_keeps++; continue; }      /* this suspension stays */
        }
        ResumeThread(g_th[i].h);
    }
}
static void snd_let_go(void) { g_snd_keep = 0; for (int k = 0; k < g_nsnd_kept; k++) ResumeThread(g_snd_kept[k]); g_nsnd_kept = 0; }
static void restore_thread_regs(void) {     /* callee-saved registers + sp of each thread held at the same wait as at the save */
    for (int i = 0; i < g_nth; i++) {
        Th *t = &g_th[i];
        if (!t->same || (t->imp && strstr(t->imp, "Fiber"))) continue;
        for (int r = 19; r < 32; r++) t->c->x[r] = t->regs.x[r];
        for (int r = 8; r < 16; r++) t->c->v[r] = t->regs.v[r];
    }
}
/* (2026-12-23) the guest threads' nn::os TLS slots (os_threads.c g_tls_tab: why) go back with the memory they point into: saved with the
 * threads' places while the threads are held, put back while they are held again. Main's (the thread that saves and loads) and those of every
 * thread held at the load, also one held at another wait: the memory goes back under it all the same. Not touched: a thread that is never held
 * (nopus decode: its decoder state and output are left out of the state; it runs on during a load, so its slots cannot be put back: 2 counts
 * those that changed), one that ended, one made after the state (held for good). A slot handed
 * out after the state reads 0 again. SSBU_RB_TLS=0: as before (left as they are); 2: timed and counted (report). */
typedef struct { int n, nth; uint64_t *mp, m[64]; struct { uint64_t *p, v[64]; } t[256]; } TlsSave;
static TlsSave g_tls_sv;                              /* of the savestates other than the ring's (their threads: g_th) */
static int g_tls_on = -1; static long long g_tls_back, g_tls_loads, g_tls_ns, g_tls_nl, g_tls_free_n; static double g_tls_ms[2]; static int ra_free(const char *n);
static int tls_on(void) { if (g_tls_on < 0) { const char *e = getenv("SSBU_RB_TLS"); g_tls_on = e && *e ? atoi(e) : 1; } return g_tls_on; }
static void tls_save(TlsSave *s) {
    s->n = 0; s->nth = 0; if (!tls_on()) return;
    double t0 = g_tls_on == 2 ? now_ms() : 0;
    size_t z = (size_t)(s->n = os_tls_top()) * 8;
    s->mp = os_guest_tls(-1); memcpy(s->m, s->mp, z);
    for (int i = 0; i < g_nth; i++) if ((s->t[i].p = g_th[i].tls)) memcpy(s->t[i].v, g_th[i].tls, z);
    s->nth = g_nth;
    if (g_tls_on == 2) { g_tls_ms[0] += now_ms() - t0; g_tls_ns++; }
    static int seen = -1;                             /* (2) slots in use: at the first state, and whenever a new one is handed out (64 at most: must stay flat) */
    if (g_tls_on == 2 && s->n != seen) { LOG("r1: TLS: %d slots in use at save %lld (before: %d)\n", s->n, g_tls_ns, seen); seen = s->n; }
}
static int tls_put(uint64_t *p, const uint64_t *v, int n, int top, const char *who) {
    int k = 0;
    for (int i = 0; i < top; i++) { uint64_t w = i < n ? v[i] : 0; if (p[i] == w) continue;
        if (g_tls_back++ < 20) LOG("r1: TLS: %s: slot %d goes back from %llx to %llx (SSBU_RB_TLS)\n", who, i, (unsigned long long)p[i], (unsigned long long)w);
        p[i] = w; k = 1; }
    return k;
}
static void tls_load(const TlsSave *s) {              /* g_th: the threads of the state s was saved with, in the same order */
    if (!tls_on()) return;
    double t0 = g_tls_on == 2 ? now_ms() : 0; int top = os_tls_top(), k = 0;
    if (s->mp && s->mp == os_guest_tls(-1)) k |= tls_put(s->mp, s->m, s->n, top, "main");
    for (int i = 0; i < s->nth && i < g_nth; i++) if (g_th[i].held && g_th[i].tls && g_th[i].tls == s->t[i].p) k |= tls_put(g_th[i].tls, s->t[i].v, s->n, top, g_th[i].name);
    g_tls_loads += k;
    if (g_tls_on == 2) { g_tls_ms[1] += now_ms() - t0; g_tls_nl++; }
    if (g_tls_on == 2) for (int i = 0; i < s->nth && i < g_nth; i++) {      /* (only counted) a thread never held whose slots changed since the state: its pointers are not put back */
        if (g_th[i].held || !g_th[i].tls || g_th[i].tls != s->t[i].p || !ra_free(g_th[i].name)) continue;
        for (int j = 0; j < top; j++) if (g_th[i].tls[j] != (j < s->n ? s->t[i].v[j] : 0)) g_tls_free_n++;
    }
}
static void tls_report(void) {
    if (tls_on() == 2) LOG("r1: TLS: %lld slots of threads that are never held had changed at a load (left as they were)\n", g_tls_free_n);
    if (tls_on()) LOG("r1: TLS: %lld loads put %lld slots of the guest threads back to another value (%d slots in use)\n", g_tls_loads, g_tls_back, os_tls_top());
    if (g_tls_ns && g_tls_nl) LOG("r1: TLS: %.5f ms a save (%lld), %.5f ms a load (%lld)\n", g_tls_ms[0] / g_tls_ns, g_tls_ns, g_tls_ms[1] / g_tls_nl, g_tls_nl);
}
static void park_report(const char *when) {
    char buf[6000]; int o = 0;
    for (int i = 0; i < g_nth && o < 5800; i++)
        o += snprintf(buf + o, sizeof buf - o, " [%s %s%s @%llx]", g_th[i].name, g_th[i].parked ? "" : "NOT PARKED ", g_th[i].imp ? g_th[i].imp : "-", (unsigned long long)g_th[i].from);
    buf[o] = 0;
    LOG("r1: other guest threads %s (%d): %s\n", when, g_nth, buf);
}


/* ---------------------------------------------------------------- the job system's fibers */
void os_r1_fibers(void (*cb)(uint64_t key, Ctx *c, uint64_t stack, uint64_t stack_size, void *fiber));
/* A fiber that is switched away (a script coroutine waiting for its next frame, a job waiting on a counter, a finished
 * fiber) keeps its host state in two places that are not guest memory: the Windows fiber block (saved registers:
 * CONTEXT at +0x30, StackBase +0x10, StackLimit +0x18) and its host stack from the saved RSP to StackBase. Both are
 * copied with its guest context (Ctx); a restore puts all three back when the fiber is switched away then too. */
#define FIB_BLOCK 0x500
static long long g_fib_limkept;                           /* (rb-8ms 13/11) SSBU_RB_FIBLIMIT: restores that kept the lower StackLimit */
typedef struct { uint64_t key; uint64_t obj[6]; void *fls; uint8_t flsb[392]; Ctx *c; void *fiber; Ctx regs; const char *imp; uint64_t from, sp; int susp; uint8_t blk[FIB_BLOCK]; uint8_t *stk; size_t n; uint64_t rsp; DWORD tid; } Fib;      /* tid: (0.2.78, logs only) the thread running it at the save, 0 = none */
static Fib g_fib[1024]; static int g_fib_running, g_nfib, g_fib_mode, g_fib_same, g_fib_diff, g_fib_new, g_fib_bad;
void os_r1_fiber_set(uint64_t key, void *fiber, Ctx *fctx, int fresh);
void os_r1_fiber_get(uint64_t key, uint64_t v[6]); void os_r1_fiber_put(uint64_t key, const uint64_t v[6]);
static struct { uint64_t key; void *fiber; Ctx *c; DWORD tid; } g_cur[2048]; static int g_ncur;
DWORD os_r1_fiber_tid(uint64_t key); void *os_r1_fiber_fls(uint64_t key);
void os_r1_fiber_put_fls(uint64_t key, void *fiber, void *fls); extern long long g_r1_fls_stale;      /* os_threads.c (R2: the block note restored with the fiber) */
extern DWORD g_r1_fls_idx;
/* fighter_host.c keeps a per-fiber block (FsFiber: module, script, ctx, depth ...) in a fiber-local slot; its index g_fs_fls is a
 * static there: its address is read from this exe's linker map. The first 72 bytes (mod, script, ctx, the counters) are
 * saved / restored with the fiber. */
static uint64_t g_fls_var;

/* (R3 pub1) The statics of other files that are part of the state (nnunwind.c's catch table, fighter_host.c's FLS index, nvn_gl.c's
 * command-buffer save area) were found by name in the exe's linker map (<exe>.map beside it). The prebuilt runtime package (setup.py
 * --rollback) ships ssbu_native_rb.exe WITHOUT its map (and an exe copied under another name has none either): every lookup gave 0,
 * so the catch table was never captured nor restored by the ring and a load put a coroutine's host stack back without the
 * record of its catch frame ("f_720052e2f0 handled an exception but was not entered through nro_catch_call", pub1h at frame 72).
 * Now the files give the addresses themselves; the map is not read any more (SSBU_R1_MAPSYM=1: the old way, test only). */
void *nnunwind_catch_table(size_t *bytes); void *fighter_host_fls_slot(void); void nvn_gl_r1_cb_area(void **cbs, void **ncbs, void **all);
static uint64_t map_sym_file(const char *want) {      /* a static of this exe, by its linker map (the old way) */
    char path[MAX_PATH]; DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH); if (n < 5) return 0;
    strcpy(path + n - 4, ".map");
    FILE *f = fopen(path, "r"); if (!f) { LOG("r1: %s: NO linker map %s\n", want, path); return 0; }
    char line[512]; uint64_t r = 0;
    while (fgets(line, sizeof line, f)) { char sec[32], name[128]; unsigned long long va; if (sscanf(line, " %31s %127s %llx", sec, name, &va) == 3 && !strcmp(name, want)) { r = (uint64_t)(uintptr_t)GetModuleHandleA(NULL) + va - 0x140000000ull; break; } }
    fclose(f);
    LOG("r1: %s at %llx (linker map)\n", want, (unsigned long long)r);
    return r;
}
static uint64_t map_sym(const char *want) {
    { const char *e = getenv("SSBU_R1_MAPSYM"); if (e && e[0] == '1') return map_sym_file(want); }
    void *cbs, *ncbs, *all; nvn_gl_r1_cb_area(&cbs, &ncbs, &all);
    void *p = !strcmp(want, "g_catch") ? nnunwind_catch_table(NULL) : !strcmp(want, "g_fs_fls") ? fighter_host_fls_slot() :
              !strcmp(want, "g_cbs") ? cbs : !strcmp(want, "g_ncbs") ? ncbs : !strcmp(want, "g_all_cb") ? all : NULL;
    LOG("r1: %s at %llx (from the code)\n", want, (unsigned long long)(uintptr_t)p);
    return (uint64_t)(uintptr_t)p;
}
static void fls_index_find(void) {
    static int tried; if (!tried) { tried = 1; g_fls_var = map_sym("g_fs_fls"); g_catch_addr = map_sym("g_catch"); }
    if (g_fls_var && g_r1_fls_idx == 0xFFFFFFFF && *(DWORD *)(uintptr_t)g_fls_var != 0xFFFFFFFF) g_r1_fls_idx = *(DWORD *)(uintptr_t)g_fls_var;
}


static uint8_t *g_fpool; static size_t g_fpool_used, g_fpool_cap = 256u << 20;
/* (round 19, memory) SSBU_RB_FPOOL_LAZY=1 (default 0 = malloc of the whole 256 MB as before): the full save's fiber pool is only reserved and
 * committed 1 MB at a time as the bump below reaches it (a save uses ~20 KB of it): -256 MB of private commit, nothing else changes (a
 * commit refused = the pool full: the fiber is not kept, as when the 256 MB run out). */
static int g_fpool_lazy = -1; static size_t g_fpool_com;
static int fpool_lazy_on(void) { if (g_fpool_lazy < 0) { const char *e = getenv("SSBU_RB_FPOOL_LAZY"); g_fpool_lazy = e && e[0] ? e[0] == '1' : 1; } return g_fpool_lazy; }
static int fpool_room(size_t need) {                 /* 1 = [0, need) of the pool may be written */
    if (need > g_fpool_cap) return 0;
    if (!fpool_lazy_on() || need <= g_fpool_com) return 1;
    size_t to = (need + (1u << 20) - 1) & ~(size_t)((1u << 20) - 1); if (to > g_fpool_cap) to = g_fpool_cap;
    if (!VirtualAlloc(g_fpool + g_fpool_com, to - g_fpool_com, MEM_COMMIT, PAGE_READWRITE)) return 0;
    g_fpool_com = to; return 1;
}
/* (round 20, memory) SSBU_RB_ELIST_LAZY=1 (default 0 = realloc of the whole list as before): the full save's page list g_e (65 536 entries of
 * an address + a 4 KB copy = 256.5 MB, the 257 MB private block "committed, never touched" of round 19, found with an ETW VirtualAlloc
 * stack: save() -> realloc) is only reserved, and committed 1 MB at a time when an entry is written. In a rollback match only the first
 * save's async-page note writes it (at most 40 entries); the whole list is used by the test cycle's restore() / verify() (SSBU_R1 test
 * runs). -256 MB of private commit. Commits happen with VirtualAlloc (no heap lock), so also while threads are held. */
static int g_elist_lazy = -1; static size_t g_ecom;      /* entries [0, g_ecom) committed */
static int elist_lazy_on(void) { if (g_elist_lazy < 0) { const char *e = getenv("SSBU_RB_ELIST_LAZY"); g_elist_lazy = e && e[0] ? e[0] == '1' : 1; } return g_elist_lazy; }
static int elist_room(size_t n) {                    /* 1 = entries [0, n) of g_e may be written */
    if (n > g_ecap) return 0;
    if (!elist_lazy_on() || n <= g_ecom) return 1;
    size_t per = (1u << 20) / sizeof *g_e, to = (n + per - 1) / per * per; if (to > g_ecap) to = g_ecap;
    uintptr_t lo = (uintptr_t)(g_e + g_ecom) & ~(uintptr_t)(PG - 1), hi = (uintptr_t)(g_e + to);
    if (!VirtualAlloc((void *)lo, hi - lo, MEM_COMMIT, PAGE_READWRITE)) return 0;
    g_ecom = to; return 1;
}
static size_t g_fib_bytes;
static int fib_switched_away(Ctx *c) { return !c->in_import || strstr(c->in_import, "SwitchToFiber") != NULL; }
static int fib_host(void *fiber, uint64_t *rsp, uint64_t *base) {
    uint8_t *f = fiber;
    uint64_t sb = *(uint64_t *)(f + 0x10), sl = *(uint64_t *)(f + 0x18), sp = *(uint64_t *)(f + 0x30 + 0x98);
    if (!(sl < sb && sp >= sl && sp < sb && sb - sp < (64u << 20))) return 0;
    *rsp = sp; *base = sb; return 1;
}
/* (R3 hs13, tl4 / nmr: c00000ff in ntdll's unwinder at a lua2cpp throw, rsp on one fiber's host stack while the thread's
 * TEB names another fiber) a restore must never copy a saved host stack over a stack some thread is running on now: the
 * stack pointers of every guest thread and of this thread are read first, and a switched-away fiber whose host stack
 * holds one of them is not copied back (counted, logged). SSBU_R1_LIVESTK=0: copied anyway (the old way, test). */
static long long g_fib_live_skip, g_fib_live_seen; static int g_fib_live_on = -1;
static uint64_t g_live_rsp[512], g_live_rip[512], g_live_fib[512]; static const char *g_live_nm[512]; static HANDLE g_live_h[512]; static int g_nlive;
static uint8_t *live_teb_addr(HANDLE h); static uint8_t *live_teb_addr_k(HANDLE h, DWORD tid, int alive);
int guest_thread_info(int i, Ctx **c, const char **name, HANDLE *h);
DWORD guest_thread_tid(int i, HANDLE h);          /* (round 9) os_threads.c: GetThreadId(h) without the system call (SSBU_TIDCACHE) */
static int g_live_cache = -1; static long long g_live_cached, g_live_asked;
/* (round 23) a thread not held here can end while this scan runs (it was not finished when guest_thread_info gave its handle), and then
 * its TEB is freed: the cached TEB address faults (HOST EXCEPTION at live_rsps_tt + 0x237 reading TEB + 0x20, main thread at the capture
 * of a fight's start after a stage change, perf_1812 run r22_k_off1; that TEB was no thread's in the minidump). The read is guarded:
 * such a thread runs no fiber (FiberData 0) and its cached TEB is dropped. No system call (the r1_ring.c scan uses ReadProcessMemory;
 * this one runs at every hold). SSBU_R1_TEBGUARD=0: the unguarded read (the old way, test). */
static long long g_teb_faults; static int g_teb_guard = -1;
static void teb_cache_drop(HANDLE h);
/* the load in a function of its own: clang's __try covers the CALLS inside it, not a faulting load written inline (tested with this
 * compiler: an inline read of a freed page is not caught, the same read in a noinline function is) */
__declspec(noinline) static uint64_t teb_read_raw(const volatile uint64_t *a) { return *a; }
static uint64_t teb_fiberdata(uint8_t *t, HANDLE h) {
    if (g_teb_guard < 0) { const char *e = getenv("SSBU_R1_TEBGUARD"); g_teb_guard = e && e[0] ? atoi(e) : 1; }
    if (!g_teb_guard) return *(volatile uint64_t *)(t + 0x20);
#ifndef _WIN32
    (void)h;
    return teb_read_raw((const volatile uint64_t *)(t + 0x20));
#else
    if (g_teb_guard == 2) {                      /* (TEST ONLY) the first read goes to a page just released: the guard must catch it */
        static int once; if (!once) { once = 1; uint8_t *p = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); if (p && VirtualFree(p, 0, MEM_RELEASE)) t = p; }
    }
    uint64_t v = 0; int bad = 0;
    __try { v = teb_read_raw((const volatile uint64_t *)(t + 0x20)); }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { v = 0; bad = 1; }
    if (bad) { teb_cache_drop(h); if (++g_teb_faults <= 8) LOG("r1: live threads: a thread's TEB %p is gone (the thread ended during the scan): read guarded, taken as running no fiber (%lld so far)\n", (void *)t, g_teb_faults); }
    return v;
#endif
}
TT_DEFV(live_rsps, (void), (), 6)
static void live_rsps_tt(void) {
    if (g_live_cache < 0) { const char *e = getenv("SSBU_R1_LIVECACHE"); g_live_cache = !(e && e[0] == '0'); }      /* (hs16) =0: every thread asked again (the old way) */
    g_nlive = 0;
    { volatile uint64_t here = (uint64_t)(uintptr_t)&here; g_live_rsp[g_nlive] = here; g_live_rip[g_nlive] = 0; g_live_nm[g_nlive] = "this thread"; g_live_h[g_nlive] = NULL; g_live_fib[g_nlive] = (uint64_t)(uintptr_t)GetCurrentFiber(); g_nlive++; }
    Ctx *tc; const char *nm; HANDLE h;
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h) && g_nlive < 512; i++) {
        DWORD tid = h ? guest_thread_tid(i, h) : 0;
        if (!h || tid == GetCurrentThreadId()) continue;
        CONTEXT x; memset(&x, 0, sizeof x); x.ContextFlags = CONTEXT_CONTROL;
        int got = 0;
        if (g_live_cache) for (int j = 0; j < g_nth; j++) if (g_th[j].h == h) { if (g_th[j].held && g_th[j].cok) { x.Rsp = g_th[j].rsp; x.Rip = g_th[j].rip; got = 1; g_live_cached++; } break; }
        if (!got) { got = GetThreadContext(h, &x) != 0; g_live_asked++; }
        if (got) { uint8_t *t = live_teb_addr_k(h, tid, 1); g_live_rsp[g_nlive] = x.Rsp; g_live_rip[g_nlive] = x.Rip; g_live_nm[g_nlive] = nm ? nm : "?"; g_live_h[g_nlive] = h; g_live_fib[g_nlive] = t ? teb_fiberdata(t, h) : 0; g_nlive++; }
    }
}
static void live_teb(HANDLE h, uint64_t *fd, uint64_t *sb, uint64_t *sl) {     /* (diagnosis) that thread's TEB: FiberData, StackBase, StackLimit */
    *fd = *sb = *sl = 0;
    typedef LONG (WINAPI *QitFn)(HANDLE, int, void *, ULONG, ULONG *);
    static QitFn qit; if (!qit) qit = (QitFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
    struct { LONG st; void *teb; void *pid, *tid; ULONG_PTR mask; LONG pri, bpri; } tb; memset(&tb, 0, sizeof tb);
    HANDLE hh = h ? h : GetCurrentThread();
    if (!qit || qit(hh, 0, &tb, sizeof tb, NULL) < 0 || !tb.teb) return;
    uint8_t *t = tb.teb; *sb = *(uint64_t *)(t + 0x08); *sl = *(uint64_t *)(t + 0x10); *fd = *(uint64_t *)(t + 0x20);
}
static struct { HANDLE h; DWORD tid; uint8_t *teb; } g_teb_cache[512]; static int g_nteb;
static uint8_t *live_teb_addr(HANDLE h) { return live_teb_addr_k(h, 0, 0); }
static void teb_cache_drop(HANDLE h) { for (int i = 0; i < g_nteb; ) if (g_teb_cache[i].h == h) g_teb_cache[i] = g_teb_cache[--g_nteb]; else i++; }
/* (round 9) tid: the thread's id when the caller knows it (guest_thread_tid), 0 = asked; alive: the handle came from guest_thread_info
 * just now (a run not finished: its thread has not ended), so the "ended?" question (a system call per thread) is not asked when the
 * TEB is cached. SSBU_TIDCACHE=0: asked as before. */
static uint8_t *live_teb_addr_k(HANDLE h, DWORD tid, int alive) {               /* a thread's TEB (cached: it never moves) */
    /* (0.2.11) the cache is keyed by the handle AND the thread id: a thread that ended (the room's waiting-stage fight) gives its
     * handle value back and a new thread may get it: its TEB is another (the old one is freed: crash in a room match, run lwr_rvroom) */
    static int tc = -1; if (tc < 0) { const char *e = getenv("SSBU_TIDCACHE"); tc = !(e && e[0] == '0'); }
    if (!tc) { tid = 0; alive = 0; }
    if (!tid) tid = GetThreadId(h);
    if (alive && tid) for (int i = 0; i < g_nteb; i++) if (g_teb_cache[i].h == h && g_teb_cache[i].tid == tid) return g_teb_cache[i].teb;
    if (!tid || WaitForSingleObject(h, 0) == WAIT_OBJECT_0) return NULL;      /* (an ended thread: no TEB any more) */
    for (int i = 0; i < g_nteb; i++) if (g_teb_cache[i].h == h) {
        if (g_teb_cache[i].tid == tid) return g_teb_cache[i].teb;
        g_teb_cache[i] = g_teb_cache[--g_nteb]; break;
    }
    typedef LONG (WINAPI *QitFn)(HANDLE, int, void *, ULONG, ULONG *);
    static QitFn qit; if (!qit) qit = (QitFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
    struct { LONG st; void *teb; void *pid, *tid; ULONG_PTR mask; LONG pri, bpri; } tb; memset(&tb, 0, sizeof tb);
    if (!qit || qit(h, 0, &tb, sizeof tb, NULL) < 0) return NULL;
    if (g_nteb < 512) { g_teb_cache[g_nteb].h = h; g_teb_cache[g_nteb].tid = tid; g_teb_cache[g_nteb].teb = tb.teb; g_nteb++; }
    return tb.teb;
}
static int live_running(void *fiber) {                 /* the host fiber is the current fiber of a thread (its TEB says so) */
    for (int i = 0; i < g_nlive; i++) if (g_live_fib[i] && g_live_fib[i] == (uint64_t)(uintptr_t)fiber) return i + 1;
    return 0;
}
static long long g_fib_teb_running;                     /* fibers taken as running at a capture because a thread's TEB names them (run tid said not) */
static int live_on_stack(const uint8_t *blk) {          /* a fiber block (saved copy): +0x20 DeallocationStack, +0x10 StackBase */
    uint64_t lo = *(const uint64_t *)(blk + 0x20), hi = *(const uint64_t *)(blk + 0x10);
    for (int i = 0; i < g_nlive; i++) if (g_live_rsp[i] >= lo && g_live_rsp[i] < hi) return i + 1;
    return 0;
}
static void fib_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber) {
    DWORD tid = os_r1_fiber_tid(key);
    static int fiblog = -1; if (fiblog < 0) fiblog = getenv("SSBU_R1_FIBLOG") != NULL;
    if (fiblog) LOG("r1:   [%s] fiber %llx %s tid %lu fn %llx imp %s @%llx sp %llx stack %llx..%llx host %p ctx %p" "\n", g_fib_mode ? "R" : "S", (unsigned long long)key, !c ? "NEVER-RUN" : tid ? "RUNNING" : c->in_import ? "SWITCHED-AWAY" : "FINISHED", (unsigned long)tid, c ? (unsigned long long)c->fn : 0ull, c && c->in_import ? c->in_import : "-", c ? (unsigned long long)c->import_from : 0ull, c ? (unsigned long long)c->x[31] : 0ull, (unsigned long long)stack, (unsigned long long)(stack + size), fiber, (void *)c);
    if (g_fib_mode == 1) {                                    /* restore: the current host fiber / context of each key */
        if (g_ncur < 2048) { g_cur[g_ncur].key = key; g_cur[g_ncur].fiber = fiber; g_cur[g_ncur].c = c; g_cur[g_ncur].tid = tid; g_ncur++; }
        return;
    }
    if (g_nfib >= 1024) return;
    Fib *f = &g_fib[g_nfib++];
    f->key = key; f->c = c; f->fiber = fiber; f->susp = 0; f->tid = 0; f->stk = NULL; f->n = 0; f->imp = NULL; f->from = 0; f->sp = 0; os_r1_fiber_get(key, f->obj); f->fls = tid ? NULL : os_r1_fiber_fls(key); if (f->fls) memcpy(f->flsb, f->fls, sizeof f->flsb);
    if (!c) return;                                           /* initialised, never run */
    f->regs = *c; f->imp = c->in_import; f->from = c->import_from; f->sp = c->x[31];
    if (!tid && g_fib_live_on && fiber && live_running(fiber)) { tid = GetThreadId(g_live_h[live_running(fiber) - 1] ? g_live_h[live_running(fiber) - 1] : GetCurrentThread()); g_fib_teb_running++; }   /* (hs13) running in truth: its stack is live, not saved */
    uint64_t rsp, base;
    if (!tid && fib_host(fiber, &rsp, &base)) {
        size_t n = (size_t)(base - rsp) + 64;
        if (g_fpool_used + n <= g_fpool_cap && fpool_room(g_fpool_used + n)) {
            f->stk = g_fpool + g_fpool_used; g_fpool_used += (n + 63) & ~(size_t)63;
            f->rsp = rsp - 64; f->n = n; memcpy(f->stk, (void *)(uintptr_t)f->rsp, n);
            memcpy(f->blk, fiber, FIB_BLOCK); f->susp = 1; g_fib_bytes += n + FIB_BLOCK + sizeof(Ctx);
        }
    } else if (!tid) g_fib_bad++;
    if (tid) g_fib_running++;
    f->tid = tid;
}
static uint64_t g_rest_lo[1024], g_rest_hi[1024]; static int g_nrest;     /* (hs13) the host stacks the last restore copied back */
static int rest_stack(uint64_t a) { for (int i = 0; i < g_nrest; i++) if (a >= g_rest_lo[i] && a < g_rest_hi[i]) return 1; return 0; }
void nnunwind_trace_note(const char *what, uint64_t cfa, uint64_t jb);      /* (hs15) nnunwind.c, SSBU_UNWIND_TRACE */
static int g_r1_ctr = -1;
#define R1_CTR(w, a, b) do { if (g_r1_ctr < 0) g_r1_ctr = getenv("SSBU_UNWIND_TRACE") != NULL; if (g_r1_ctr) nnunwind_trace_note(w, (uint64_t)(a), (uint64_t)(b)); } while (0)
/* (rb-8ms 13/11, OpenSmash 0c9f96e: D2) SSBU_RB_FIBREFUSE (default 1, 0 = off): before a ring load writes anything, the fibers it would
 * NOT put back whole are counted with the same rules as fibers_restore_all (a saved fiber whose host stack another thread now uses, or one
 * running at the save that is not at the same place now). r8_svf_0_5 crashed right after "1 fibers not restored": such a load is now
 * REFUSED like a load with a thread still running (r1_ring.c pub1: every thread goes on, the rollback is tried again at the next tick).
 * The current fiber list and the live stacks taken here are used again by the restore (no second walk). */
static int g_fib_pre;                                     /* 1: g_cur / the live stacks were taken by fibers_precheck for this load */
/* (0.2.77, field crash ssbu_game_r1.dll +1792cd97 of 0.2.74: TaskWorker1's job fiber 71037dbcb0, "running at the last save", calls an
 * allocator through a dead object, after tens of "capture skipped: TaskWorker1 ... in SwitchToFiber" and refused loads)
 * SSBU_RB_FIBRUN (default 1, 0 = as 0.2.76): a task worker is held for a load when the kernel says it is blocked; its thread shows
 * SwitchToFiber whatever job fiber it runs, so the job fibers decide. The check above let two kinds of RUNNING fibers through:
 *  - a fiber running now (blocked at a wait inside a job) that was not running at the save: not in the saved list (made since) or
 *    never run then. The load changes the memory under its job and fibers_restore_all even gives a never-run fiber a fresh host fiber
 *    while the worker sits on the old one: when its wait ends the job goes on with the discarded timeline's registers and host stack;
 *  - a fiber running at the save and now "at the same place" (same import, return address, sp) but with other callee-saved registers
 *    (x19..x30 cannot change while one call stays blocked): it ran since, finished that job and waits at the same place in ANOTHER
 *    job. Restoring x19..x31 gave the guest the old job back, but the host wait it sits in (its event, its host frames) is the new
 *    job's: it wakes when the new job's event is signalled and runs the old job on.
 * Such a load is refused like one with a fiber that cannot be put back (r1_ring.c: every thread goes on, the rollback is tried again
 * at the next tick; after 3 refusals in a row it is loaded anyway, as before). */
static int g_fibrun = -1; static long long g_fibrun_new, g_fibrun_never, g_fibrun_regs;
static int fibrun_on(void) { if (g_fibrun < 0) { const char *e = getenv("SSBU_RB_FIBRUN"); g_fibrun = !(e && e[0] == '0'); } return g_fibrun; }
/* (0.2.78) which thread owns a fiber that cannot be put back (field crash of 0.2.77: render dispatch reads null+0x10 ~20 s after
 * "1 fibers cannot be put back whole, refused 3 times in a row: loaded anyway"; the fiber had been running at the save in
 * mutex::unlock and was not running any more). Logs only: the first 20 such fibers, with the thread that ran them at the save and
 * where they are now. g_fibrun_quiet: the checks of older ring states (r1_ring.c fibrun_refuse) neither log nor count. */
static int g_fibrun_quiet; static long long g_fibrun_who;
static const char *fib_tname(DWORD tid) {
    if (!tid) return "no thread";
    if (tid == GetCurrentThreadId()) return "main (this thread)";
    Ctx *tc; const char *nm; HANDLE h;
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) if (h && guest_thread_tid(i, h) == tid) return nm ? nm : "?";
    return "?";
}
static void fibrun_who(const Fib *f, int j, const char *why) {
    if (g_fibrun_quiet || g_fibrun_who >= 20) return;
    g_fibrun_who++;
    Ctx *cc = j < g_ncur ? g_cur[j].c : NULL; DWORD tn = j < g_ncur ? g_cur[j].tid : 0; char now[256];
    if (j >= g_ncur) snprintf(now, sizeof now, "not in the fiber list (ended)");
    else if (tn) snprintf(now, sizeof now, "running on %s [tid %lu] at %s @%llx sp %llx", fib_tname(tn), (unsigned long)tn, cc && cc->in_import ? cc->in_import : "guest code", cc ? (unsigned long long)cc->import_from : 0ull, cc ? (unsigned long long)cc->x[31] : 0ull);
    else if (!cc) snprintf(now, sizeof now, "not started");
    else snprintf(now, sizeof now, "%s at %s @%llx sp %llx", cc->in_import ? "switched away" : "finished", cc->in_import ? cc->in_import : "-", (unsigned long long)cc->import_from, (unsigned long long)cc->x[31]);
    LOG("r1: FIBRUN: fiber %llx (entry %llx, arg %llx) cannot be put back whole (%s): at the save %s on %s [tid %lu] at %s @%llx sp %llx; now %s\n",
        (unsigned long long)f->key, (unsigned long long)f->obj[2], (unsigned long long)f->obj[3], why, f->susp ? "switched away" : "running", fib_tname(f->tid), (unsigned long)f->tid,
        f->imp ? f->imp : "guest code", (unsigned long long)f->from, (unsigned long long)f->sp, now);
}
/* (0.2.79, field crash of 0.2.78 649a6e9f: TaskWorker1 reads null in f_7100038e90 at fight frame 6 of a new rollback match, after 3 loads
 * of frame 3; the fiber it ran was "running" at the last save, its run tid was 0 at the crash, and no FIBRUN refusal was logged)
 * SSBU_RB_FIBRUN_WORKERS (default 1; 0 = as 0.2.78): the check above takes "running now" only from the fiber's run tid (os_threads.c
 * run_tid), while the save (fib_cb) also takes a fiber as running when a thread's TEB names its host fiber as the current one (hs13: the
 * run tid said none). The field log counts ~3 such fibers per capture (RB NET report "fibers found running by their thread (TEB) at a
 * capture": +15000..18000 per match of ~6000 captures), and the crashing task-worker fiber was one (tid-now 0 while it ran). For such a
 * fiber both FIBRUN rules were skipped: "running now, not then" and "at the same wait as at the save but with other registers". Now the
 * check takes the live stacks / TEBs first and a fiber another thread's TEB names is checked as running on that thread (main and its
 * own fiber stay out, as before). The restore uses the same list (g_fib_pre): for those fibers it does what it did (registers only at the same
 * place; a switched-away one whose stack is live is not copied back). Only at a load; nothing per frame. */
static int g_fibrun_wk = -1; static long long g_fibrun_wk_teb, g_fibrun_wk_bad, g_fibrun_wk_log; static char g_cur_teb[2048];
static int fibrun_workers_on(void) { if (g_fibrun_wk < 0) { const char *e = getenv("SSBU_RB_FIBRUN_WORKERS"); g_fibrun_wk = !(e && e[0] == '0'); } return g_fibrun_wk && fibrun_on(); }
static int fibers_precheck(const Fib *fs, int n) {
    int wk = fibrun_workers_on();
    if (g_fib_live_on < 0) { const char *e = getenv("SSBU_R1_LIVESTK"); g_fib_live_on = !(e && e[0] == '0'); }
    if (wk) live_rsps();                                  /* (FIBRUN_WORKERS) the TEBs before the list: each thread's current host fiber */
    g_ncur = 0; int mode_was = g_fib_mode; g_fib_mode = 1; os_r1_fibers(fib_cb); g_fib_mode = mode_was;
    if (!wk) live_rsps();
    g_fib_pre = 1;
    if (wk) for (int j = 0; j < g_ncur; j++) {            /* (FIBRUN_WORKERS) running by its thread's TEB, its run tid said none: running */
        g_cur_teb[j] = 0;
        if (g_cur[j].tid || !g_cur[j].fiber || !g_fib_live_on) continue;
        int l = live_running(g_cur[j].fiber); if (l < 2 || !g_live_h[l - 1]) continue;      /* (entry 0 is this thread, main: left as it was) */
        g_cur[j].tid = GetThreadId(g_live_h[l - 1]); if (!g_cur[j].tid || g_cur[j].tid == GetCurrentThreadId()) { g_cur[j].tid = 0; continue; }
        g_cur_teb[j] = 1;
        if (g_fibrun_quiet) continue;
        g_fibrun_wk_teb++;
        if (g_fibrun_wk_log++ < 6) { uint64_t ob[6] = {0}; os_r1_fiber_get(g_cur[j].key, ob);
            LOG("r1: FIBRUN_WORKERS: fiber %llx (entry %llx) runs on %s [tid %lu] by its thread's TEB, its run tid said none: checked as running (%lld so far)\n", (unsigned long long)g_cur[j].key, (unsigned long long)ob[2], fib_tname(g_cur[j].tid), (unsigned long)g_cur[j].tid, g_fibrun_wk_teb); }
    }
    int bad = 0, fr = fibrun_on();
#define WK_BAD(j) do { if (wk && (j) < g_ncur && g_cur_teb[j] && !g_fibrun_quiet) g_fibrun_wk_bad++; } while (0)      /* (FIBRUN_WORKERS) refusals only its rule saw */
    for (int i = 0; i < n; i++) {
        const Fib *f = &fs[i];
        if (!f->c) continue;                                  /* never ran then: a fresh start, always possible (FIBRUN: unless running now, below) */
        int j; for (j = 0; j < g_ncur; j++) if (g_cur[j].key == f->key) break;
        void *cf = j < g_ncur ? g_cur[j].fiber : NULL; Ctx *cc = j < g_ncur ? g_cur[j].c : NULL;
        int running_now = j < g_ncur && g_cur[j].tid != 0;
        if (f->susp && !running_now) { if (g_fib_live_on && live_on_stack(f->blk)) { bad++; fibrun_who(f, j, "its saved host stack is in use now"); } continue; }
        if (!f->susp && cf == f->fiber && cc == f->c && cc->in_import == f->imp && cc->import_from == f->from && cc->x[31] == f->sp) {
            if (fr && running_now && g_cur[j].tid != GetCurrentThreadId() && memcmp(&cc->x[19], &f->regs.x[19], 12 * sizeof cc->x[0])) { bad++; WK_BAD(j); if (!g_fibrun_quiet && g_fibrun_regs++ < 10) LOG("r1: FIBRUN: fiber %llx (fn %llx, on %s [tid %lu]) at the same wait as at the save but with other registers (it ran since): the load is refused\n", (unsigned long long)f->key, (unsigned long long)cc->fn, fib_tname(g_cur[j].tid), (unsigned long)g_cur[j].tid); }      /* (FIBRUN) ran since: another job at the same wait */
            continue;
        }
        bad++; WK_BAD(j); fibrun_who(f, j, f->susp ? "switched away then, running now" : "running then, not at the same place now");
    }
    if (fr) for (int j = 0; j < g_ncur; j++) {                /* (FIBRUN) running now, not running then */
        if (!g_cur[j].tid || g_cur[j].tid == GetCurrentThreadId()) continue;      /* (main's own fiber: its context comes back whole with the load) */
        int i; for (i = 0; i < n; i++) if (fs[i].key == g_cur[j].key) break;
        if (i == n || !fs[i].c) { bad++; WK_BAD(j); if (g_fibrun_quiet) continue; long long k = i == n ? g_fibrun_new++ : g_fibrun_never++;
            if (k < 10) LOG("r1: FIBRUN: fiber %llx (fn %llx, on %s [tid %lu] at %s @%llx) runs now and was %s at the save: the load is refused\n", (unsigned long long)g_cur[j].key, g_cur[j].c ? (unsigned long long)g_cur[j].c->fn : 0ull,
                fib_tname(g_cur[j].tid), (unsigned long)g_cur[j].tid, g_cur[j].c && g_cur[j].c->in_import ? g_cur[j].c->in_import : "guest code", g_cur[j].c ? (unsigned long long)g_cur[j].c->import_from : 0ull, i == n ? "not in the list (made since)" : "never run"); }
    }
#undef WK_BAD
    return bad;
}
TT_DEFV(fibers_restore_all, (void), (), 7)
static void fibers_restore_all_tt(void) {
    g_nrest = 0;
    if (!g_fib_pre) { g_ncur = 0; g_fib_mode = 1; os_r1_fibers(fib_cb); }
    g_fib_same = g_fib_diff = g_fib_new = 0;
    if (g_fib_live_on < 0) { const char *e = getenv("SSBU_R1_LIVESTK"); g_fib_live_on = !(e && e[0] == '0'); }
    if (!g_fib_pre) live_rsps();
    g_fib_pre = 0;
    for (int i = 0; i < g_nfib; i++) {
        Fib *f = &g_fib[i];
        int j; for (j = 0; j < g_ncur; j++) if (g_cur[j].key == f->key) break;
        void *cf = j < g_ncur ? g_cur[j].fiber : NULL; Ctx *cc = j < g_ncur ? g_cur[j].c : NULL;
        os_r1_fiber_put(f->key, f->obj);                     /* entry, argument, stack, host fiber, context as at the save */
        if (f->susp || !f->c) os_r1_fiber_put_fls(f->key, f->fiber, f->susp ? f->fls : NULL);   /* (R2) the block note of the host fiber put back; none for a fresh one */
        if (!f->c) {                                          /* never ran at the save: it must start from the beginning */
            R1_CTR(cf != f->fiber || cc ? "restore: fiber never ran then: fresh host fiber (key, old fiber)" : "restore: fiber never ran then: same (key, fiber)", f->key, (uint64_t)(uintptr_t)cf);
            if (cf != f->fiber || cc) { os_r1_fiber_set(f->key, NULL, NULL, 1); g_fib_new++; } else g_fib_same++;
            continue;
        }
        int running_now = j < g_ncur && g_cur[j].tid != 0;
        int live = f->susp && !running_now ? live_on_stack(f->blk) : 0;
        if (live) {
            g_fib_live_seen++;
            if (g_fib_live_seen <= 20) {
                uint64_t fd, sb, sl; live_teb(g_live_h[live - 1], &fd, &sb, &sl);
                LOG("r1:   fiber %llx: its host stack %p [%llx..%llx] is IN USE now by %s (rsp %llx rip %llx; its TEB: fiber %llx stack %llx..%llx); saved rsp %llx + %zu, host fiber now %p, run tid now %lu: %s\n",
                    (unsigned long long)f->key, f->fiber, (unsigned long long)*(uint64_t *)(f->blk + 0x20), (unsigned long long)*(uint64_t *)(f->blk + 0x10), g_live_nm[live - 1],
                    (unsigned long long)g_live_rsp[live - 1], (unsigned long long)g_live_rip[live - 1], (unsigned long long)fd, (unsigned long long)sl, (unsigned long long)sb,
                    (unsigned long long)f->rsp, f->n, cf, j < g_ncur ? (unsigned long)g_cur[j].tid : 0ul, g_fib_live_on ? "not copied back" : "copied back anyway (SSBU_R1_LIVESTK=0)");
            }
            if (g_fib_live_on) { g_fib_live_skip++; g_fib_diff++; R1_CTR("restore: fiber stack in use, not copied back (key, lo)", f->key, *(uint64_t *)(f->blk + 0x20)); continue; }
        }
        if (f->susp && !running_now) {                        /* whole host + guest state back */
            if (g_nrest < 1024) { g_rest_lo[g_nrest] = *(uint64_t *)(f->blk + 0x20); g_rest_hi[g_nrest] = *(uint64_t *)(f->blk + 0x10); g_nrest++; }
            R1_CTR("restore: fiber stack copied back (key, lo)", f->key, *(uint64_t *)(f->blk + 0x20));
            memcpy((void *)(uintptr_t)f->rsp, f->stk, f->n);
            {   /* (rb-8ms 13/11, OpenSmash 2348216) SSBU_RB_FIBLIMIT (default 1, 0 = the whole block as before): the fiber block's StackLimit
                 * (+0x18, the lowest committed stack address the host knows) is kept when it is LOWER now than at the save: the stack grew
                 * after the save and those pages stay committed; putting back the saved, higher limit made the next large frame's
                 * __chkstk probe (read-modify-write) pages below it that live frames of the restored stack may use */
                static int fl = -1; if (fl < 0) { const char *e = getenv("SSBU_RB_FIBLIMIT"); fl = !(e && e[0] == '0'); }
                uint64_t lim_now = *(uint64_t *)((uint8_t *)f->fiber + 0x18);
                memcpy(f->fiber, f->blk, FIB_BLOCK);
                if (fl && lim_now && lim_now < *(uint64_t *)((uint8_t *)f->fiber + 0x18)) { *(uint64_t *)((uint8_t *)f->fiber + 0x18) = lim_now; g_fib_limkept++;
                    if (g_fib_limkept <= 5 || g_fib_limkept % 1000 == 0) LOG("r1: fiber %llx restored with its current, lower StackLimit %llx (SSBU_RB_FIBLIMIT; %lld so far)\n", (unsigned long long)f->key, (unsigned long long)lim_now, g_fib_limkept); }
            }
            if (f->fls) memcpy(f->fls, f->flsb, sizeof f->flsb);
            *f->c = f->regs;
            g_fib_same++;
        } else if (!f->susp && cf == f->fiber && cc == f->c && cc->in_import == f->imp && cc->import_from == f->from && cc->x[31] == f->sp) {
            R1_CTR("restore: fiber running at the save: registers only (key, fiber)", f->key, (uint64_t)(uintptr_t)f->fiber);
            for (int r = 19; r < 32; r++) cc->x[r] = f->regs.x[r];
            for (int r = 8; r < 16; r++) cc->v[r] = f->regs.v[r];
            g_fib_same++;
        } else {
            g_fib_diff++; R1_CTR("restore: fiber NOT restored (key, fiber)", f->key, (uint64_t)(uintptr_t)f->fiber);
            LOG("r1:   fiber %llx NOT restored: now %s, at the save %s @%llx sp %llx (switched away then: %d, same host fiber: %d)\n", (unsigned long long)f->key,
                running_now ? "running" : "?", f->imp ? f->imp : "guest code", (unsigned long long)f->from, (unsigned long long)f->sp, f->susp, cf == f->fiber);
        }
    }
}
static int g_busy_depth, g_busy_log = 0, g_wait_idle;
static struct { uint64_t key, min_depth; } g_fd[2048]; static int g_nfd;
static void idle_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber) {
    (void)fiber;
    if (!c) return;
    if (!c->in_import || !strstr(c->in_import, "SwitchToFiber")) return;
    uint64_t d = stack + size - c->x[31];
    int i; for (i = 0; i < g_nfd; i++) if (g_fd[i].key == key) break;
    if (i == g_nfd) { if (g_nfd >= 2048) return; g_fd[g_nfd].key = key; g_fd[g_nfd].min_depth = d; g_nfd++; }
    if (d < g_fd[i].min_depth) g_fd[i].min_depth = d;
    if (d != g_fd[i].min_depth) {
        g_busy_depth++;
        if (g_busy_log > 0) {             /* the busy fiber's guest frame chain (x29 links) */
            char b[600]; int o = 0; uint64_t fp = c->x[29];
            for (int n = 0; n < 12 && fp >= c->x[31] && fp < stack + size && o < 560; n++) { o += snprintf(b + o, sizeof b - o, " %llx", (unsigned long long)rd64(fp + 8)); fp = rd64(fp); }
            b[o] = 0;
            LOG("r1:   busy fiber %llx depth %llx (idle %llx): x30 %llx, frames:%s\n", (unsigned long long)key, (unsigned long long)d, (unsigned long long)g_fd[i].min_depth, (unsigned long long)c->x[30], b);
        }
    }
}
/* every fiber that is switched away sits at its shallowest stack depth seen so far (the scheduler's top): no job half
 * done. Called at every frame end of the fight, so the shallowest depth is learnt before the first save. */
static int fibers_idle(void) {
    g_busy_depth = 0;
    os_r1_fibers(idle_cb);
    return g_busy_depth == 0;
}
static int g_busy_run;
static void quiet_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber) {
    (void)key; (void)fiber;
    if (c && !c->in_import && c->x[31] != ((stack + size) & ~15ull)) g_busy_run++;       /* executing guest code right now */
}
/* hold the guest threads at a moment when no fiber is executing guest code (a worker thread looks parked in
 * SwitchToFiber while the fiber it runs may be in the middle of a job) */
static int g_park_retries;
static void park_quiet(int restore_mode) {
    static int on = -1; if (on < 0) on = getenv("SSBU_R1_QUIET") != NULL;     /* opt-in: the 4p run r1t4 hung with it */
    if (!on) { park(restore_mode); return; }
    for (g_park_retries = 0; ; g_park_retries++) {
        park(restore_mode);
        g_busy_run = 0; os_r1_fibers(quiet_cb);
        if (!g_busy_run || g_park_retries >= 300) break;
        unpark(); SwitchToThread();
    }
}
TT_DEFV(fibers_save, (void), (), 8)
static void fibers_save_tt(void) { if (g_fib_live_on < 0) { const char *e = getenv("SSBU_R1_LIVESTK"); g_fib_live_on = !(e && e[0] == '0'); } if (g_fib_live_on) live_rsps(); g_nfib = 0; g_fib_mode = 0; g_ncur = 0; g_fpool_used = 0; g_fib_bytes = 0; g_fib_bad = 0; g_fib_running = 0; os_r1_fibers(fib_cb); }
static void fibers_restore(void) {
    fibers_restore_all();
    int born = 0; for (int j = 0; j < g_ncur; j++) { int i; for (i = 0; i < g_nfib; i++) if (g_fib[i].key == g_cur[j].key) break; if (i == g_nfib) born++; }
    Ctx *tc; const char *nm; HANDLE h; int nt = 0; for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) nt++;
    if (g_nborn) LOG("r1: %d guest threads created in the window, held for good at the restore:%s\n", g_nborn, g_born);
    LOG("r1: in the window: %d fiber objects made that the save did not have; guest threads now %d (at the save %d + this one)\n", born, nt, g_nth);
}
static void fibers_report(void) {
    int shown = 0;
    for (int i = 0; i < g_nfib; i++) {
        int dup = 0; for (int j = 0; j < i; j++) if (g_fib[j].imp == g_fib[i].imp && g_fib[j].from == g_fib[i].from) dup = 1;
        if (dup || shown++ > 12) continue;
        int n = 0; for (int j = i; j < g_nfib; j++) if (g_fib[j].imp == g_fib[i].imp && g_fib[j].from == g_fib[i].from) n++;
        LOG("r1:   %d fibers in %s @%llx\n", n, g_fib[i].imp ? g_fib[i].imp : "guest code", (unsigned long long)g_fib[i].from);
    }
}

/* ---------------------------------------------------------------- save / restore */
static const char *where(uint8_t *a);
static int g_mark; static int mark_setup(void); static void blk1_init(void);
static int g_ra, g_save_failed; static int ra_hold_quiet(double limit); static const char *g_ra_busy_first_save(void);      /* (R3 lwr) the thread that kept the first save from being made */
size_t nvn_r1_cb_save(void); void nvn_r1_cb_restore(void); static size_t g_ra_cb_bytes;      /* nvn_gl.c */
static size_t g_saved_bytes;
static void save(Ctx *c) {
    double t0 = now_ms();
    collect(c);
    double t1 = now_ms();
    g_saved_bytes = 0;
    g_lazy1 = g_rs_drop && g_mark > 0 && g_cycle == 0 && rgs_wanted() && lb_wanted();
    {   /* (hs13) the commit this needs, checked first: the copy below (decommitted again while the shadow takes it when
         * g_rs_drop) + the shadow (as much again) + the ring's maps and pool; 1 GB more is left for the game and the driver */
        size_t tot = 0; for (int i = 0; i < g_nr; i++) tot += g_r[i].n;
        MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
        double need = (g_rs_drop ? 1.0 : 2.0) * tot / 1048576.0 + 512.0, avail = GlobalMemoryStatusEx(&ms) ? ms.ullAvailPageFile / 1048576.0 : 1e12;
        need -= pf_committed_mb(); if (need < 512.0) need = 512.0;      /* (feat/rb-start) the shadow the prefill committed already */
        if (rb_test_nomem() != 1 && avail < need + 1024.0 && rs_probe_on()) {      /* (rb-mem) the page file may grow: ask before giving up */
            double t0p = now_ms(); int ok = commit_probe(need + 1024.0, 10, 50);
            double before = avail; avail = GlobalMemoryStatusEx(&ms) ? ms.ullAvailPageFile / 1048576.0 : avail;
            LOG("r1: FULL SAVE: free commit %.0f MB, short of %.0f MB: asked Windows for %.0f MB (a system-managed page file grows): %s in %.0f ms, free commit now %.0f MB (SSBU_RB_COMMIT_PROBE=0: no asking)\n",
                before, need + 1024.0, need + 1024.0, ok ? "granted" : "NOT granted", now_ms() - t0p, avail);
            if (ok && avail < need + 1024.0) avail = need + 1024.0;      /* granted a moment ago: the commit is there now; the allocations below follow at once (and retry, rs_alloc) */
        }
        g_save_need_mb = need; g_save_avail_mb = avail;
        if (rb_test_nomem() == 1 || avail < need + 1024.0) {
            LOG("r1: FULL SAVE NOT MADE: not enough free commit memory: it needs %.0f MB (+ 1024 MB left for the game), %.0f MB free%s\n", need, avail, rb_test_nomem() == 1 ? " (TEST: SSBU_RB_NET_TEST_NOMEM=1)" : "");
            g_save_failed = 2; return;
        }
    }
    {   int bad = 0;
        for (int i = 0; i < g_nr && !bad; i++) {
            Rng *r = &g_r[i];
            r->s = (rb_test_nomem() == 2 && i == g_nr / 2) ? NULL : g_lazy1 ? (uint8_t *)1 : rs_alloc(r->n);      /* (0.2.11, lazy: no copy; 1 = "allocated") */
            r->dirty = calloc(r->n / PG, 1);
            r->async = calloc(r->n / PG, 1);
            if (!r->s || !r->dirty || !r->async) { bad = 1; LOG("r1: FULL SAVE NOT MADE: allocation of %.1f MB for range %d of %d FAILED%s\n", r->n / 1048576.0, i, g_nr, rb_test_nomem() == 2 ? " (TEST: SSBU_RB_NET_TEST_NOMEM=2)" : ""); }
        }
        if (!bad && !g_fpool) { g_fpool = fpool_lazy_on() ? VirtualAlloc(NULL, g_fpool_cap, MEM_RESERVE, PAGE_READWRITE) : malloc(g_fpool_cap); g_fpool_com = 0; if (!g_fpool) { bad = 1; LOG("r1: FULL SAVE NOT MADE: fiber pool allocation FAILED\n"); } rt_memtag("rb_fiber_pool", g_fpool, g_fpool_cap); }
        if (!bad && elist_lazy_on() && !g_e) {          /* (round 20) SSBU_RB_ELIST_LAZY: reserved; the async-page note's entries committed now (before the hold) */
            g_e = VirtualAlloc(NULL, 65536 * sizeof *g_e, MEM_RESERVE, PAGE_READWRITE); g_ecom = 0;
            if (g_e) { g_ecap = 65536; rt_memtag("rb_save_page_list", g_e, 65536 * sizeof *g_e); }
            if (!g_e || !elist_room(64)) { bad = 1; LOG("r1: FULL SAVE NOT MADE: list allocation FAILED\n"); }
        }
        if (!bad && g_ecap < 65536) { void *ne = realloc(g_e, 65536 * sizeof *g_e); if (ne) { g_e = ne; g_ecap = 65536; } else { bad = 1; LOG("r1: FULL SAVE NOT MADE: list allocation FAILED\n"); } }   /* no allocation while threads are held */
        if (!bad) {                                      /* (0.2.11) the copy threads' job list and the compare results, before the hold */
            size_t np = 0; for (int i = 0; i < g_nr; i++) np += g_r[i].n / PG;
            cp_init(); cp_reserve(np + 64);
            free(g_save_diff); g_save_diff = malloc(np + 64);
            if (!g_save_diff) { bad = 1; LOG("r1: FULL SAVE NOT MADE: compare list allocation FAILED\n"); }
        }
        if (bad) { release(); g_save_failed = 2; return; }
    }
    if (g_fast > 0 && g_cycle < g_learn) async_learn();
    double tp0 = now_ms();
    if (g_ra > 0) { if (!ra_hold_quiet(200)) { LOG("r1: RA: first save: no quiet moment within 200 ms: not now (busy: %s)\n", g_ra_busy_first_save()); g_save_failed = 1; return; } } else park_quiet(0);
    fibers_save(); tls_save(&g_tls_sv);
    double t1b = now_ms();
    if (g_lazy1) { for (int i = 0; i < g_nr; i++) { g_r[i].s = NULL; g_saved_bytes += g_r[i].n; } }      /* (0.2.11) the lazy first save: nothing copied here */
    else { for (int i = 0; i < g_nr; i++) { cp_add_range(g_r[i].s, g_r[i].a, g_r[i].n); g_saved_bytes += g_r[i].n; }
           cp_run_big(); }                               /* (0.2.11) main + the helpers */
    double t2 = now_ms();
    {   /* pages the OTHER threads write while main is held here (audio, vsync counter, loaders, render threads): they are
         * not the simulation's; they are left out of restore and verify. SSBU_R1_PAUSE=<ms> (default 50, 0 = none) */
        const char *pe = getenv("SSBU_R1_PAUSE"); int pause = g_lazy1 ? 0 : pe ? atoi(pe) : 30;      /* (0.2.11) lazy: no pause, no compare */
        size_t np = 0; int shown = 0;
        g_fs_t[0] = now_ms();                            /* (0.2.11: no compare when lazy) */
        if (pause > 0) {
            Sleep((DWORD)pause);
            g_fs_t[0] = now_ms();
            for (int i = 0; i < g_nr; i++) cp_add_range(g_r[i].a, g_r[i].s, g_r[i].n);
            cp_cmp_big(g_save_diff);                         /* (0.2.11) the compare in parallel; the pages that differ, in order, below */
            size_t q = 0;
            for (int i = 0; i < g_nr; i++) {
                Rng *r = &g_r[i];
                for (size_t p = 0; p < r->n / PG; p++)
                    if (g_save_diff[q++]) {
                        r->async[p] = 1; np++; if (g_audio_free) async_add(r->a + p * PG);
                        memcpy(r->s + p * PG, r->a + p * PG, PG);
                        if (g_cycle == 0 && shown < 40 && elist_room((size_t)shown + 1)) g_e[shown++].a = r->a + p * PG;
                    }
            }
        }
        int mfail = 0;
        g_fs_t[1] = now_ms();
        if (g_mark > 0 && g_cycle == 0) { g_ctx_save = *c; mfail = !mark_setup(); }
        g_fs_t[2] = now_ms();     /* round 5: the marks start while the threads are still held (no unmarked gap after this full save) */
        if (g_ra > 0 && !mfail) nvn_r1_cb_save();
        unpark();
        if (mfail) { release(); g_save_failed = 2; return; }
        for (int i = 0; i < shown; i++) LOG("r1:   async page (written by host threads while main and the guest threads were held %d ms): %s\n", pause, where(g_e[i].a));
        LOG("r1: %zu pages written by host threads during a %d ms hold: left out of restore / verify; holding the guest threads took %.2f ms\n", np, pause, t1b - tp0);
    }
    g_ctx_save = *c;
    g_nos = 0; os_r1_objs(os_cb); qsort(g_os, (size_t)g_nos, sizeof *g_os, cmp_os);
    LOG("r1: cycle %d SAVE at fight frame %lld: %d ranges, %.1f MB copied in %.2f ms (+ %.2f ms to list the ranges)\n", g_cycle, g_ff, g_nr, g_saved_bytes / 1048576.0, t2 - t1, t1 - t0);
    if (g_cycle == 0) LOG("r1: first save parts (ms): list %.1f, hold %.1f, copy %.1f, pause + compare %.1f (compare %.1f), mark setup (shadow fill) %.1f, the rest %.1f; main + %d helpers\n",
                          t1 - t0, t1b - tp0, t2 - t1b, g_fs_t[1] - t2, g_fs_t[1] - g_fs_t[0], g_fs_t[2] - g_fs_t[1], now_ms() - g_fs_t[2], g_ncp_big);
    if (g_cycle == 0) {
        for (int i = 0; i < g_nr; i++) if (g_r[i].n >= (4u << 20)) LOG("r1:   range %s + %.1f MB\n", where(g_r[i].a), g_r[i].n / 1048576.0);
        park_report("at the save");
        LOG("r1: %d fibers at the save:\n", g_nfib); fibers_report();
    }
    { int ns = 0; for (int i = 0; i < g_nfib; i++) ns += g_fib[i].susp;
      LOG("r1: fibers: %d running on a thread, %d in all, %d switched away (host stack + fiber block + context saved: %.1f KB), %d switched away but not readable\n", g_fib_running, g_nfib, ns, g_fib_bytes / 1024.0, g_fib_bad); }
}
/* the learned set (union of all changed pages so far): what a fixed-set save / restore would copy */
static size_t g_learn_pages;
static double learned_copy_ms(int restore_dir) {
    static uint8_t *buf; static size_t cap;
    if (cap < g_learn_pages * PG) { free(buf); cap = g_learn_pages * PG + (64u << 20); buf = malloc(cap); }
    double t0 = now_ms(); size_t o = 0;
    for (int i = 0; i < g_nr; i++) {
        Rng *r = &g_r[i];
        if (!r->learn) continue;
        for (size_t p = 0; p < r->n / PG; p++) if (r->learn[p]) {
            if (restore_dir) memcpy(buf + o, r->a + p * PG, PG); else memcpy(buf + o, r->a + p * PG, PG);
            o += PG;
        }
    }
    return now_ms() - t0;
}
typedef struct { uint8_t *a; size_t n; uint8_t *learn; } Learn;      /* the learned set survives the range list */
static Learn g_l[MAXR]; static int g_nl;
static void learn_merge(void) {
    g_learn_pages = 0;
    for (int i = 0; i < g_nr; i++) {
        Rng *r = &g_r[i];
        int j; for (j = 0; j < g_nl; j++) if (g_l[j].a == r->a && g_l[j].n == r->n) break;
        if (j == g_nl && g_nl < MAXR) { g_l[g_nl].a = r->a; g_l[g_nl].n = r->n; g_l[g_nl].learn = calloc(r->n / PG, 1); g_nl++; }
        if (j < g_nl) { for (size_t p = 0; p < r->n / PG; p++) g_l[j].learn[p] |= r->dirty[p]; r->learn = g_l[j].learn; }
    }
    for (int j = 0; j < g_nl; j++) for (size_t p = 0; p < g_l[j].n / PG; p++) g_learn_pages += g_l[j].learn[p];
}
static const char *where(uint8_t *a) {
    static char b[96];
    if ((uintptr_t)a >= 0x7100000000ull && (uintptr_t)a < 0x7107500000ull) snprintf(b, sizeof b, "main+%llx", (unsigned long long)((uintptr_t)a - 0x7100000000ull));
    else if ((uintptr_t)a >= 0x7200000000ull && (uintptr_t)a < 0x7300000000ull) snprintf(b, sizeof b, "module area+%llx", (unsigned long long)((uintptr_t)a - 0x7200000000ull));
    else { int h = -1; for (int i = 0; i < g_nheap; i++) if (a >= g_heap_base[i] && a < g_heap_base[i] + (64ull << 30)) h = i;
           if (h >= 0) snprintf(b, sizeof b, "region%d+%llx", h, (unsigned long long)(a - g_heap_base[h])); else snprintf(b, sizeof b, "stack/tls %p", (void *)a); }
    return b;
}

static int g_born_o, g_born_to;            /* (26/12) g_born_to: the places looked at so far */
static void stop_born_more(void) {         /* those that came since stop_born_threads (called again when every other thread is held; g_th and g_ninfo are the saved state's) */
    Ctx *tc; const char *nm; HANDLE h;
    for (; guest_thread_info(g_born_to, &tc, &nm, &h); g_born_to++) {
        if (!h || GetThreadId(h) == GetCurrentThreadId()) continue;
        SuspendThread(h); g_nborn++;
        if (g_born_o < 1900) g_born_o += snprintf(g_born + g_born_o, sizeof g_born - g_born_o, " [%s %s]", nm ? nm : "?", tc->in_import ? tc->in_import : "guest code");
    }
    g_born[g_born_o] = 0;
}
static void stop_born_threads(void) {      /* guest threads created in the window do not exist at the save point: held for good */
    g_nborn = 0; g_born_o = 0; g_born_to = g_ninfo; stop_born_more();
}
/* (26/12) at a load, every thread held: was one started since stop_born_threads (th_more's case)? It is only counted here */
static int born_late(double limit) {
    if (!hold_more_on()) return 0;
    if (th_starting(limit)) { g_hold_more_fail++; return 1; }
    Ctx *tc; const char *nm; HANDLE h; int n = 0;
    for (int i = g_born_to; guest_thread_info(i, &tc, &nm, &h); i++) if (h && GetThreadId(h) != GetCurrentThreadId()) n++;
    g_hold_more_n += n; return n;
}
static void restore(Ctx *c) {
    double tp0 = now_ms();
    if (!getenv("SSBU_R1_KEEP_NEW_THREADS")) stop_born_threads();
    park_quiet(1);
    if (!getenv("SSBU_R1_KEEP_NEW_THREADS") && hold_more_on()) { th_starting(g_park_ms); stop_born_more(); }
    double t0 = now_ms();
    g_ne = 0;
    size_t pages = 0, ranges_hit = 0, ranges_hit_bytes = 0, skipped = 0;
    for (int i = 0; i < g_nr; i++) {
        Rng *r = &g_r[i];
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(r->a, &m, sizeof m) || m.State != MEM_COMMIT || (uint8_t *)m.BaseAddress + m.RegionSize < r->a + r->n) { skipped++; if (!VirtualAlloc(r->a, r->n, MEM_COMMIT, PAGE_READWRITE)) continue; }   /* decommitted by the game in the window: committed again, its bytes come back below */
        size_t hit = 0;
        for (size_t p = 0; p < r->n / PG; p++) {
            uint8_t *a = r->a + p * PG, *s = r->s + p * PG;
            if (r->async && r->async[p]) continue;
            if (memcmp(a, s, PG)) {
                if (g_ne >= g_ecap || !elist_room(g_ne + 1)) continue;          /* (65,536 pages = 256 MB: not reached); (round 20) SSBU_RB_ELIST_LAZY: committed as written */
                g_e[g_ne].a = a; memcpy(g_e[g_ne].d, a, PG); g_ne++;
                memcpy(a, s, PG);
                r->dirty[p] = 1; hit++;
            }
        }
        pages += hit;
        if (hit) { ranges_hit++; ranges_hit_bytes += r->n; }
    }
    restore_thread_regs(); tls_load(&g_tls_sv);
    fibers_restore();
    double t1 = now_ms();
    unpark();
    *c = g_ctx_save;                                   /* the main thread's guest registers at the save point */
    LOG("r1: holding the guest threads at their save-point waits took %.2f ms; %d of %d not at the same wait\n", t0 - tp0, g_th_mismatch, g_nth);
    if (g_cycle == 0 || g_th_mismatch) park_report("at the restore");
    LOG("r1: fibers at the restore: %d at their save-point state (registers restored), %d not, %d new\n", g_fib_same, g_fib_diff, g_fib_new);
    learn_merge();
    LOG("r1: cycle %d RESTORE at fight frame %lld: %zu pages changed (%.1f MB) in %zu of %d ranges (those ranges %.1f MB); compare + copy back %.2f ms; %zu ranges partly decommitted in the window (committed again)\n",
        g_cycle, g_ff, pages, pages * PG / 1048576.0, ranges_hit, g_nr, ranges_hit_bytes / 1048576.0, t1 - t0, skipped);
    {   /* where the changed pages are: one line per contiguous group (first 40) */
        int shown = 0;
        for (size_t i = 0; i < g_ne && shown < 40; ) {
            size_t j = i + 1;
            while (j < g_ne && g_e[j].a == g_e[j - 1].a + PG) j++;
            if (g_cycle == 0) LOG("r1:   changed %s: %zu pages\n", where(g_e[i].a), j - i);
            shown++; i = j;
        }
    }
    LOG("r1: learned set (union of changed pages, all cycles) %zu pages = %.1f MB: memcpy of it %.2f ms\n", g_learn_pages, g_learn_pages * PG / 1048576.0, learned_copy_ms(0));
    os_compare("at the restore");
}
static void verify(void) {
    double t0 = now_ms();
    size_t bad = 0, extra = 0; int shown = 0;
    for (size_t i = 0; i < g_ne; i++) {
        MEMORY_BASIC_INFORMATION mq; if (!VirtualQuery(g_e[i].a, &mq, sizeof mq) || mq.State != MEM_COMMIT) continue;     /* decommitted in the re-run */
        if (memcmp(g_e[i].a, g_e[i].d, PG)) {
            bad++;
            if (shown++ < 24) {
                size_t o = 0; while (o < PG && g_e[i].a[o] == g_e[i].d[o]) o++;
                LOG("r1:   re-run differs at %s (+%zx: %02x vs %02x first pass)\n", where(g_e[i].a), o, g_e[i].a[o], g_e[i].d[o]);
            }
        }
    }
    for (int i = 0; i < g_nr; i++) {                   /* pages the re-run changed but the first pass did not */
        Rng *r = &g_r[i];
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(r->a, &m, sizeof m) || m.State != MEM_COMMIT || (uint8_t *)m.BaseAddress + m.RegionSize < r->a + r->n) continue;
        for (size_t p = 0; p < r->n / PG; p++)
            if (!r->dirty[p] && !(r->async && r->async[p]) && memcmp(r->a + p * PG, r->s + p * PG, PG)) {
                extra++;
                if (shown++ < 36) LOG("r1:   re-run changed %s, the first pass did not\n", where(r->a + p * PG));
            }
    }
    LOG("r1: cycle %d VERIFY at fight frame %lld (end of the re-run): %zu of %zu changed pages differ from the first pass's end state, %zu pages changed only in the re-run (%.1f ms)\n",
        g_cycle, g_ff, bad, g_ne, extra, now_ms() - t0);
    os_compare("at the end of the re-run");
}
static void release(void) { for (int i = 0; i < g_nr; i++) { rs_free(g_r[i].s); g_r[i].s = NULL; free(g_r[i].dirty); g_r[i].dirty = NULL; free(g_r[i].async); g_r[i].async = NULL; } }

/* ---------------------------------------------------------------- R1 round 2: the fast save (SSBU_R1_FAST=1)
 * The first SSBU_R1_LEARN cycles (default 5) are full ones (above): they learn the pages the simulation changes (union
 * of the pages that differed at the restores) and the pages other threads write on their own (async: changed during a
 * 30 ms hold of main while the other threads RUN: audio, vsync counter, loaders), which are left out. From then on a
 * save copies only the learned pages + the catch table + the fibers' host state + main's registers, with no thread
 * held; a restore copies them back. SSBU_R1_FAST_CHECK=1 also takes the full snapshot and, after the fast restore,
 * counts the pages that still differ (the learned set missed them). */
static uint8_t **g_async; static size_t g_nasync, g_async_cap;
static int cmp_ptr(const void *a, const void *b) { uint8_t *x = *(uint8_t *const *)a, *y = *(uint8_t *const *)b; return x < y ? -1 : x > y; }
static int g_use_async = -1;
static void async_add(uint8_t *a) {
    for (size_t i = 0; i < g_nasync; i++) if (g_async[i] == a) return;
    if (g_nasync >= g_async_cap) { g_async_cap = g_async_cap ? g_async_cap * 2 : 4096; g_async = realloc(g_async, g_async_cap * sizeof *g_async); }   /* (threads are not held here: after unpark) */
    g_async[g_nasync++] = a;
    qsort(g_async, g_nasync, sizeof *g_async, cmp_ptr);
}
static int is_async(uint8_t *a) { if (g_use_async < 0) g_use_async = getenv("SSBU_R1_FAST_ASYNC") != NULL || g_audio_free; return g_use_async && g_nasync && bsearch(&a, g_async, g_nasync, sizeof *g_async, cmp_ptr) != NULL; }
static void async_learn(void) {               /* main held 30 ms, the others running: what do they write? (ranges collected, buffers allocated) */
    for (int i = 0; i < g_nr; i++) memcpy(g_r[i].s, g_r[i].a, g_r[i].n);
    Sleep(30);
    size_t added = 0;
    for (int i = 0; i < g_nr; i++)
        for (size_t p = 0; p < g_r[i].n / PG; p++)
            if (memcmp(g_r[i].a + p * PG, g_r[i].s + p * PG, PG)) {
                uint8_t *a = g_r[i].a + p * PG;
                if (is_async(a)) continue;
                if (g_nasync >= g_async_cap) { g_async_cap = g_async_cap ? g_async_cap * 2 : 4096; g_async = realloc(g_async, g_async_cap * sizeof *g_async); }
                g_async[g_nasync++] = a; added++;
                qsort(g_async, g_nasync, sizeof *g_async, cmp_ptr);
            }
    LOG("r1: async pages (written by other threads while main was held 30 ms, threads running): %zu new, %zu in all\n", added, g_nasync);
}
static uint8_t **g_fpages; static size_t g_nfp, g_fcap; static uint8_t *g_fbuf; static uint8_t g_catch_copy[8192 * 16];
static Ctx g_fctx;

static double g_fs_ms[4096], g_fr_ms[4096], g_fsh_ms[4096], g_frh_ms[4096]; static int g_nfs, g_nfr;
static void fast_build(void) {
    g_nfp = 0;
    for (int j = 0; j < g_nl; j++) for (size_t p = 0; p < g_l[j].n / PG; p++) if (g_l[j].learn[p] && !is_async(g_l[j].a + p * PG)) g_nfp++;
    g_fcap = g_nfp + 16384; g_fpages = realloc(g_fpages, g_fcap * sizeof *g_fpages); g_fbuf = realloc(g_fbuf, g_fcap * PG);
    size_t k = 0;
    for (int j = 0; j < g_nl; j++) for (size_t p = 0; p < g_l[j].n / PG; p++) if (g_l[j].learn[p] && !is_async(g_l[j].a + p * PG)) g_fpages[k++] = g_l[j].a + p * PG;
    LOG("r1: FAST set: %zu pages = %.1f MB (learned %zu, %zu async left out)\n", g_nfp, g_nfp * PG / 1048576.0, g_learn_pages, g_nasync);
}
static void fast_save(Ctx *c) {
    double t0 = now_ms();
    park(0);
    double th = now_ms();
    if (g_cycle < 10) slow_report("at the save");
    for (size_t i = 0; i < g_nfp; i++) memcpy(g_fbuf + i * PG, g_fpages[i], PG);
    if (g_catch_addr) memcpy(g_catch_copy, (void *)(uintptr_t)g_catch_addr, sizeof g_catch_copy);
    fibers_save(); tls_save(&g_tls_sv);
    unpark();
    g_fctx = *c;
    double t1 = now_ms();
    if (g_nfs < 4096) { g_fs_ms[g_nfs] = t1 - t0; g_fsh_ms[g_nfs] = th - t0; g_nfs++; }
    if (!g_fcheck) LOG("r1: cycle %d SAVE at fight frame %lld (fast): %.3f ms (holding threads %.3f)\n", g_cycle, g_ff, t1 - t0, th - t0);
}
static void fast_restore(Ctx *c) {
    double t0 = now_ms();
    park(1);
    double th = now_ms();
    for (size_t i = 0; i < g_nfp; i++) memcpy(g_fpages[i], g_fbuf + i * PG, PG);
    if (g_catch_addr) memcpy((void *)(uintptr_t)g_catch_addr, g_catch_copy, sizeof g_catch_copy);
    restore_thread_regs(); tls_load(&g_tls_sv);
    fibers_restore_all();
    double tc = now_ms();
    if (g_fcheck) fast_check();                        /* debug safety net, still holding the threads */
    th += now_ms() - tc;                               /* (its time is not counted as restore time) */
    t0 += now_ms() - tc;
    unpark();
    *c = g_fctx;
    double t1 = now_ms();
    if (g_nfr < 4096) { g_fr_ms[g_nfr] = t1 - t0; g_frh_ms[g_nfr] = th - t0; g_nfr++; }
    LOG("r1: cycle %d RESTORE at fight frame %lld (fast): %.3f ms (holding threads %.3f; %d threads not at their save wait, %d fibers not restored)\n", g_cycle, g_ff, t1 - t0, th - t0, g_th_mismatch, g_fib_diff);
}

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static void fast_report(void) {
    if (!g_nfs) return;
    qsort(g_fs_ms, (size_t)g_nfs, sizeof(double), cmp_d); qsort(g_fr_ms, (size_t)g_nfr, sizeof(double), cmp_d);
    qsort(g_fsh_ms, (size_t)g_nfs, sizeof(double), cmp_d); qsort(g_frh_ms, (size_t)g_nfr, sizeof(double), cmp_d);
    LOG("r1: FAST hold of the guest threads: save median %.3f p99 %.3f ms, restore median %.3f p99 %.3f ms\n", g_fsh_ms[g_nfs / 2], g_fsh_ms[g_nfs * 99 / 100], g_frh_ms[g_nfr / 2], g_frh_ms[g_nfr * 99 / 100]);
    double ss = 0, rs = 0; for (int i = 0; i < g_nfs; i++) ss += g_fs_ms[i]; for (int i = 0; i < g_nfr; i++) rs += g_fr_ms[i];
    LOG("r1: FAST timing over %d saves / %d restores: save mean %.3f median %.3f p99 %.3f max %.3f ms; restore mean %.3f median %.3f p99 %.3f max %.3f ms (%zu pages + catch table + fibers)\n",
        g_nfs, g_nfr, ss / g_nfs, g_fs_ms[g_nfs / 2], g_fs_ms[g_nfs * 99 / 100], g_fs_ms[g_nfs - 1], rs / g_nfr, g_fr_ms[g_nfr / 2], g_fr_ms[g_nfr * 99 / 100], g_fr_ms[g_nfr - 1], g_nfp);
}
/* SSBU_R1_FAST_CHECK: after a fast restore, the full snapshot taken at the same save says which pages the set missed */
static void fast_check(void) {
    size_t miss = 0; int shown = 0;
    for (int i = 0; i < g_nr; i++) {
        Rng *r = &g_r[i];
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(r->a, &m, sizeof m) || m.State != MEM_COMMIT || (uint8_t *)m.BaseAddress + m.RegionSize < r->a + r->n) continue;
        for (size_t p = 0; p < r->n / PG; p++)
            if (!is_async(r->a + p * PG) && memcmp(r->a + p * PG, r->s + p * PG, PG)) {
                miss++;
                if (shown++ < 10) LOG("r1:   FAST missed %s\n", where(r->a + p * PG));
                memcpy(r->a + p * PG, r->s + p * PG, PG);
                if (g_nfp < g_fcap) g_fpages[g_nfp++] = r->a + p * PG;          /* the set learns it (room made in fast_build: no allocation while threads are held) */
            }
    }
    LOG("r1: FAST check: %zu pages outside the set differed after the fast restore (put back from the full snapshot)\n", miss);
}
/* ---------------------------------------------------------------- R1 round 3: the exact written set (SSBU_R1_MARK=1)
 * With ssbu_game_p15r1.dll (built with -DR1_MARK) every guest store of the lifted code marks its page in a byte map
 * (runtime.h R1M): window 1 = the game's address region, window 2 = 0x7100000000.. (image + modules). The first save is a
 * full one; it also fills a SHADOW (a reservation as large as each window, committed where needed) with the memory. From
 * then on a save copies only the pages marked since the last save / restore into the shadow, a restore copies the pages
 * marked since the save back from it. Memory outside the windows (main's guest stack, TLS blocks, fighter DLL data, the
 * catch table) is copied whole each time ("extras"). SSBU_R1_MARK_CHECK=1: each save is also a full one and after the
 * restore every page that still differs from the full snapshot is counted (a writer that does not mark) and put back. */
static int g_mark = -1, g_mcheck, g_prot_on, g_prot = -1;
static void prot_all(int on); static void prot_report(void);
static Ctx g_mctx;
static uint8_t *g_sh1, *g_sh1c, *g_sh2, *g_sh2c;      /* (0.2.11) pm1 .. pn2, g_win1, g_wn1: declared above (the module registry) */
static uint8_t *g_dc;
static uint8_t *g_ns1, *g_ns2; static int is_nosim(uint8_t *a);
#define WIN2 0x7100000000ull
#define WN2 0x200000000ull
typedef struct { uint8_t *a; size_t n; uint8_t *b; } Extra;
static Extra g_x[8192]; static int g_nx; static size_t g_xbytes;
static double g_ms_s[4096], g_ms_r[4096], g_ms_scan[4096]; static size_t g_pg_s[4096], g_pg_r[4096]; static int g_nms, g_nmr;
static long long g_miss_total, g_miss_remarked, g_miss_remarked_last; static int g_miss_cycles;
static int win_index(uint8_t *a, uint8_t **map, size_t *pi);
static void rc_bind(HMODULE m); static void rc_report(void);      /* (rb-8ms 14/11, TEST ONLY: rc_test.c, SSBU_RC) */
static void mo_bind(HMODULE m); static void mo_report(void); static void mo_pass_end(void);      /* (rb-8ms 14/11) memo.c, SSBU_RB_MEMO */
static HMODULE mark_dll(void) {                         /* the game library, if it is one with marks */
    const char *dn = getenv("SSBU_R1_GAMEDLL");
    HMODULE m = GetModuleHandleA(dn && dn[0] ? dn : "ssbu_game_r1.dll");          /* the players' rollback pair (scripts/setup.py --rollback) */
    if (!m && !(dn && dn[0])) m = GetModuleHandleA("ssbu_game_p15r1.dll");      /* the study builds' name */
#ifndef _WIN32
    if (!m && !(dn && dn[0]) && (m = GetModuleHandleA("ssbu_game_eh_o1.dll")) != NULL && !GetProcAddress(m, "r1_blocks")) m = NULL;      /* (one name there, with marks or without) */
#endif
    return m;
}
static int mark_bind(void) {
    HMODULE m = mark_dll();
    if (!m) { LOG("r1: MARK: the game DLL with marks is not loaded: off\n");
#ifndef _WIN32
        {   static int said; if (!said++) printf("WARNING: THIS GAME LIBRARY HAS NO WRITE MARKS: every rollback copies about 60 MB and is several times slower. Make it again: scripts/setup.py --from compile\n"); fflush(stdout); }      /* (29/12) */
#endif
        return 0; }
    pm1 = (uint8_t **)GetProcAddress(m, "r1_m1"); pm2 = (uint8_t **)GetProcAddress(m, "r1_m2");
    plo1 = (uint64_t *)GetProcAddress(m, "r1_lo1"); pn1 = (uint64_t *)GetProcAddress(m, "r1_n1"); pn2 = (uint64_t *)GetProcAddress(m, "r1_n2");
    if (!pm1 || !pm2 || !plo1 || !pn1 || !pn2) { LOG("r1: MARK: the DLL has no r1_m1.. exports: off\n"); return 0; }
    g_blocks = GetProcAddress(m, "r1_blocks") != NULL;
    if (g_blocks) { if (!g_bt_there) { LOG("r1: MARK: the marks' place in memory (%llx) was taken at the start: off\n", (unsigned long long)R1_BT); return 0; } pm1 = &g_dm1; pm2 = &g_dm2; }
    else { LOG("r1: MARK: the game DLL is of an older build (page marks): off\n"); return 0; }
    g_mark_dll = m;
    {   int *fn = (int *)GetProcAddress(m, "r1_fastneon");      /* (rb-8ms) neon_fast.h copies: SSBU_FASTNEON (default 0: alone -0.12 ms on Smashville heavy, 2 rounds of 3, r8_fz5) */
        const char *e = getenv("SSBU_FASTNEON"); int v = e ? atoi(e) : 0;
        if (fn) { *fn = v; LOG("r1: NEON vector forms (SSBU_FASTNEON) %s\n", v ? "ON" : "off"); } else if (v) LOG("r1: NEON vector forms asked (SSBU_FASTNEON) but the game DLL has none\n"); }
    {   int *fz = (int *)GetProcAddress(m, "r1_fmazero");       /* (rb-8ms) runtime.h rt_fmaf: an exact zero without the library (SSBU_FMAZERO, default 1) */
        const char *e = getenv("SSBU_FMAZERO"); int v = !(e && e[0] == '0');
        if (fz) { *fz = v; LOG("r1: fmaf exact zero without the library (SSBU_FMAZERO) %s\n", v ? "ON" : "off"); } }
    rc_bind(m);
    mo_bind(m);
    return 1;
}
static uint8_t *in_shadow(uint8_t *a, uint8_t **cmap, size_t *pi) {
    if (g_win1 && a >= g_win1 && a < g_win1 + g_wn1) { *pi = (size_t)(a - g_win1) >> 12; *cmap = g_sh1c; return g_sh1 + (a - g_win1); }
    if ((uintptr_t)a >= WIN2 && (uintptr_t)a < WIN2 + WN2) { *pi = (size_t)((uintptr_t)a - WIN2) >> 12; *cmap = g_sh2c; return g_sh2 + ((uintptr_t)a - WIN2); }
    return NULL;
}
static long long g_sh_fail;                             /* (hs13) shadow commits that failed */
/* (0.2.38, "mcmp60": a memcmp on a shadow page not committed, r11 = STATUS_COMMITMENT_LIMIT, right after "MARK on") a commit refused for a
 * moment while the page file grows: tried again for up to ~200 ms, as the lazy base does (lb_commit); what still fails is caught by the
 * shadow handler (r1_ring.c lb_shadow_fault). SSBU_RB_TEST_SHSKIP=<n> (TEST ONLY): every n-th commit is NOT made but counted as made
 * (the old failure, on purpose: the handler must take it). */
static long long g_sh_retry, g_sh_skip_n;
static int sh_commit(uint8_t *sh, uint8_t *cmap, size_t pi) {
    if (cmap[pi]) return 1;
    size_t c0 = pi & ~(size_t)15;                         /* 64 KB at a time */
    if (rb_test_nomem() == 4) { g_sh_fail++; return 0; }
    {   static int skip = -1; if (skip < 0) { const char *e = getenv("SSBU_RB_TEST_SHSKIP"); skip = e ? atoi(e) : 0; }
        if (skip > 0 && ++g_sh_skip_n % skip == 0) { memset(cmap + c0, 1, 16); return 1; } }
    for (int t = 0; t < 40; t++) {
        if (VirtualAlloc(sh - (pi - c0) * PG, 16 * PG, MEM_COMMIT, PAGE_READWRITE)) {
            if (t && ++g_sh_retry <= 20) LOG("r1: MARK: a shadow commit refused %d times, then made\n", t);
            memset(cmap + c0, 1, 16);
            return 1;
        }
        {   static int on = -1; if (on < 0) { const char *v = getenv("SSBU_RB_SHVEH"); on = !(v && v[0] == '0'); }
            if (!on) break; }
        Sleep(5);
    }
    g_sh_fail++; return 0;
}
/* R3 (hs13 crash, 2026-10-20): window 2 (0x7100000000 + 8 GB) is the guest image + the script modules, but the OS may put HOST
 * memory in its free parts: in hs13 the main thread's own Windows stack was at 0x72659f4000. Marked by instrumented code (a host
 * local written through a pointer), its page went into the ring and a load copied the old page back over the live stack while
 * main waited for the copy threads (cp_run): the return address read 0 -> c0000005 at rip 0 on main. Every host thread stack and
 * every host fiber stack inside a window is "not simulation" (g_ns1 / g_ns2): never captured, loaded, restored or checked.
 * SSBU_R1_HOST_STACKS=0: the old way (test only). */
static long long g_hs_pages, g_hs_ranges, g_hs_fibers_later;
static int g_hs_on = -1;
/* (rb-8ms 2026-11-11) the pages of [lo, hi) that lie in a window, set to v in g_ns1 / g_ns2; returns how many changed. A host fiber
 * stack is a 256 MB reservation: the loops below walked its 65536 pages one by one (~0.1 ms per fiber made or deleted, on main in the
 * passes and in the captures: sampled hs_exclude / hs_unexclude) though it is rarely inside a window; only the part inside a window
 * is walked now. Same pages, same result. SSBU_RB_HSCLAMP=0: the old loops. */
static int g_hs_clamp = -1;
static long long hs_set_range(uint64_t lo, uint64_t hi, uint8_t v) {
    long long n = 0;
    uint64_t a = lo & ~(uint64_t)(PG - 1);
    uint64_t w1 = (uint64_t)(uintptr_t)g_win1, ws[2] = { w1, WIN2 }, we[2] = { w1 + g_wn1, WIN2 + WN2 };
    for (int w = 0; w < 2; w++) {
        if (w == 0 && !g_win1) continue;
        uint64_t s0 = a > ws[w] ? a : ws[w], s1 = hi < we[w] ? hi : we[w];
        uint8_t *m = w ? g_ns2 : g_ns1;
        for (uint64_t p = s0; p < s1; p += PG) { size_t i = (size_t)(p - ws[w]) >> 12; if (m[i] != v) { m[i] = v; n++; } }
    }
    return n;
}
static void hs_exclude(uint64_t lo, uint64_t hi, const char *what) {
    if (!g_ns1 || !g_ns2 || hi <= lo || hi - lo > (1ull << 32)) return;
    long long n = 0;
    if (g_hs_clamp < 0) { const char *e = getenv("SSBU_RB_HSCLAMP"); g_hs_clamp = !(e && e[0] == '0'); }
    if (g_hs_clamp) n = hs_set_range(lo, hi, 1);
    else for (uint64_t p = lo & ~(uint64_t)(PG - 1); p < hi; p += PG) {
        if (g_win1 && p >= (uint64_t)(uintptr_t)g_win1 && p < (uint64_t)(uintptr_t)g_win1 + g_wn1) { size_t i = (size_t)(p - (uint64_t)(uintptr_t)g_win1) >> 12; if (!g_ns1[i]) { g_ns1[i] = 1; n++; } }
        else if (p >= WIN2 && p < WIN2 + WN2) { size_t i = (size_t)(p - WIN2) >> 12; if (!g_ns2[i]) { g_ns2[i] = 1; n++; } }
    }
    if (n) { g_hs_pages += n; g_hs_ranges++; LOG("r1: host stack inside a guest window left out of the state: %s %llx..%llx (%lld pages)\n", what, (unsigned long long)lo, (unsigned long long)hi, n); }
}
/* (hs15) every host fiber stack ever made (DeallocationStack .. StackBase): a catch record (nnunwind.c) on one that no guest
 * fiber uses any more after a ring load is dead (r1_ring.c rgc_after drops it instead of keeping it for ever) */
static uint64_t *g_bf_lo, *g_bf_hi; static size_t g_nbf, g_cbf; static SRWLOCK g_bf_lock = SRWLOCK_INIT;
static void bf_add(void *fiber) {
    uint64_t lo = *(uint64_t *)((uint8_t *)fiber + 0x20), hi = *(uint64_t *)((uint8_t *)fiber + 0x10);
    if (!(lo < hi)) return;
    AcquireSRWLockExclusive(&g_bf_lock);
    size_t i; for (i = 0; i < g_nbf; i++) if (g_bf_lo[i] == lo) { g_bf_hi[i] = hi; break; }
    if (i == g_nbf) {
        if (g_nbf == g_cbf) { size_t nc = g_cbf ? g_cbf * 2 : 1024; uint64_t *a = realloc(g_bf_lo, nc * 8), *b = a ? realloc(g_bf_hi, nc * 8) : NULL;
                              if (a) g_bf_lo = a; if (b) { g_bf_hi = b; g_cbf = nc; } }
        if (g_nbf < g_cbf) { g_bf_lo[g_nbf] = lo; g_bf_hi[g_nbf] = hi; g_nbf++; }
    }
    ReleaseSRWLockExclusive(&g_bf_lock);
}
static void hs_fiber_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber) {
    (void)key; (void)c; (void)stack; (void)size;
    if (fiber) bf_add(fiber);
    if (fiber) hs_exclude(*(uint64_t *)((uint8_t *)fiber + 0x20), *(uint64_t *)((uint8_t *)fiber + 0x10), "fiber stack");
}
extern void (*g_r1_fiber_born)(void *fiber);           /* os_threads.c: a host fiber made later (fib_init, a fresh one at a restore) */
/* (memory phase 2026-11-03) every host fiber made since the setup, with the capture count it was made at (r1_ring.c fib_reap deletes the
 * ones nothing can use any more) */
static void **g_fr_f; static long long *g_fr_t; static int g_fr_n, g_fr_cap; static SRWLOCK g_fr_lock = SRWLOCK_INIT; static long long g_fr_made, g_fr_deleted;
static long long g_rg_caps_seen;                        /* r1_ring.c's capture count, as the registry sees it */
static void fr_add(void *fiber) {
    AcquireSRWLockExclusive(&g_fr_lock);
    if (g_fr_n == g_fr_cap) { int nc = g_fr_cap ? g_fr_cap * 2 : 256; void **a = realloc(g_fr_f, nc * sizeof *a); long long *b = a ? realloc(g_fr_t, nc * sizeof *b) : NULL;
                              if (a) g_fr_f = a; if (b) { g_fr_t = b; g_fr_cap = nc; } }
    if (g_fr_n < g_fr_cap) { g_fr_f[g_fr_n] = fiber; g_fr_t[g_fr_n] = g_rg_caps_seen; g_fr_n++; g_fr_made++; }
    ReleaseSRWLockExclusive(&g_fr_lock);
}
static void hs_unexclude(uint64_t lo, uint64_t hi) {     /* the inverse of hs_exclude, for a host fiber stack given back */
    if (!g_ns1 || !g_ns2 || hi <= lo || hi - lo > (1ull << 32)) return;
    long long n = 0;
    if (g_hs_clamp < 0) { const char *e = getenv("SSBU_RB_HSCLAMP"); g_hs_clamp = !(e && e[0] == '0'); }
    if (g_hs_clamp) n = hs_set_range(lo, hi, 0);
    else for (uint64_t p = lo & ~(uint64_t)(PG - 1); p < hi; p += PG) {
        if (g_win1 && p >= (uint64_t)(uintptr_t)g_win1 && p < (uint64_t)(uintptr_t)g_win1 + g_wn1) { size_t i = (size_t)(p - (uint64_t)(uintptr_t)g_win1) >> 12; if (g_ns1[i]) { g_ns1[i] = 0; n++; } }
        else if (p >= WIN2 && p < WIN2 + WN2) { size_t i = (size_t)(p - WIN2) >> 12; if (g_ns2[i]) { g_ns2[i] = 0; n++; } }
    }
    g_hs_pages -= n;
}
static void hs_fiber_born(void *fiber) { if (fiber) { long long b = g_hs_pages; hs_fiber_cb(0, NULL, 0, 0, fiber); if (g_hs_pages != b) g_hs_fibers_later++; fr_add(fiber); } }
static uint64_t g_hs_note[16][2]; static int g_hs_nnote;     /* host stacks this exe makes itself (not threads, not guest fibers): noted, left out at the setup */
static void r1_host_stack_note(uint64_t lo, uint64_t hi) { if (g_hs_nnote < 16) { g_hs_note[g_hs_nnote][0] = lo; g_hs_note[g_hs_nnote][1] = hi; g_hs_nnote++; } if (g_ns2 && (g_hs_on < 0 || g_hs_on)) hs_exclude(lo, hi, "host stack (noted)"); }
typedef struct { LONG st; void *teb; void *pid, *tid; ULONG_PTR mask; LONG pri, bpri; } HsTbi;
static void hs_exclude_all(void) {
    if (g_hs_on < 0) { const char *e = getenv("SSBU_R1_HOST_STACKS"); g_hs_on = !(e && e[0] == '0'); }
    if (!g_hs_on) return;
    typedef LONG (WINAPI *QitFn)(HANDLE, int, void *, ULONG, ULONG *);
    QitFn qit = (QitFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
    HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te; te.dwSize = sizeof te; DWORD pid = GetCurrentProcessId(); int nth = 0;
    for (BOOL ok = qit && sn != INVALID_HANDLE_VALUE && Thread32First(sn, &te); ok; ok = Thread32Next(sn, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID); if (!h) continue;
        HsTbi tb; memset(&tb, 0, sizeof tb);
        if (qit(h, 0, &tb, sizeof tb, NULL) >= 0 && tb.teb) {
            uint8_t *teb = tb.teb; char nm[48]; snprintf(nm, sizeof nm, "thread %lu stack", (unsigned long)te.th32ThreadID);
            hs_exclude(*(uint64_t *)(teb + 0x1478), *(uint64_t *)(teb + 0x08), nm);    /* DeallocationStack .. StackBase (the whole reservation) */
            nth++;
        }
        CloseHandle(h);
    }
    if (sn != INVALID_HANDLE_VALUE) CloseHandle(sn);
    os_r1_fibers(hs_fiber_cb);
    for (int i = 0; i < g_hs_nnote; i++) hs_exclude(g_hs_note[i][0], g_hs_note[i][1], "host stack (noted)");
    g_r1_fiber_born = hs_fiber_born;
    /* (M121) the walk below is diagnosis only (it changes nothing) and costs ~20 ms over window 2's 8 GB: once per process now (it ran at
     * every rebase, in the GO! frame). SSBU_R1_WIN2_WALK=1: at every call, as 0.2.86. */
    static int walked; static int every = -1; if (every < 0) { const char *e = getenv("SSBU_R1_WIN2_WALK"); every = e && e[0] == '1'; }
    if (every || !walked++) {   /* what else lives in window 2 (a line per allocation that has committed read-write pages; diagnosis) */
        MEMORY_BASIC_INFORMATION m; uint8_t *cur = NULL; size_t com = 0; int shown = 0;
        for (uint8_t *p = (uint8_t *)(uintptr_t)WIN2; (uintptr_t)p < WIN2 + WN2 && VirtualQuery(p, &m, sizeof m); p = (uint8_t *)m.BaseAddress + m.RegionSize) {
            if (m.AllocationBase != cur) {
                if (cur && com && shown++ < 40) LOG("r1:   window 2 allocation %s: %.1f MB committed read-write\n", where(cur), com / 1048576.0);
                cur = m.AllocationBase; com = 0;
            }
            if (m.State == MEM_COMMIT && rw(m.Protect)) com += m.RegionSize;
        }
        if (cur && com && shown++ < 40) LOG("r1:   window 2 allocation %s: %.1f MB committed read-write\n", where(cur), com / 1048576.0);
    }
    LOG("r1: host stacks: %d threads and the host fibers looked at; %lld pages in %lld ranges inside the guest windows left out\n", nth, g_hs_pages, g_hs_ranges);
}
/* (feat/rb-start, 03/12) SHADOW PREFILL: the match-start hitches. The first base of a session (the lazy first save) copies ~1.1 GB
 * of the game's pages into a shadow that is only reserved: each page a fresh commit + a demand-zero fault, ~40 us a page (11.5 s
 * of copy-thread time in 2.9 s, run pair_st_p80_base; VirtualProtect only 0.2 s). Those kernel page grabs ran beside the first
 * 50-140 frames of the fight: game frames of 30-800 ms. Here the shadow is reserved early and its pages for the game's resident
 * pages (window 1, plain read-write, valid in the working set: QueryWorkingSetEx) are committed and touched by one low-priority
 * thread from the handshake on (its waiting notice, the loading screen, the intro: before the base). A touch writes 0 into a
 * fresh page: the shadow's bytes stay all zero, as before (nothing else reads or writes the shadow before mark_setup takes it).
 * mark_setup adopts the reservation and its commit flags when the window is the same; the lazy pass then copies into resident pages.
 * Sweeps every 500 ms from the handshake's start until the first save
 * (at most 30 s after the newest kick: handshake start, opponent found, agreed; then given back). SSBU_RB_PREFILL=0: off (as before); 1 (default): on. */
static int g_pf_on = -1; static uint8_t *g_pf_sh, *g_pf_c, *g_pf_tp, *g_pf_base; static size_t g_pf_n;
static volatile LONG g_pf_busy, g_pf_stop, g_pf_kicks; static HANDLE g_pf_go; static volatile double g_pf_last;      /* g_pf_last: the newest kick (ms) */
static long long g_pf_pages, g_pf_chunks; static double g_pf_ms; static int g_pf_sweeps;
/* (same option) SSBU_RB_PREFILL_POOL=<MB> (default 64, 0 = off): the ring's page pool (r1_ring.c rg_init: reserved at the base, its
 * buffers committed 1 MB at a time as captures take them) reserved here too and its first MB committed and touched: the first
 * captures of the match (15-200 ms in pair_st_p80_bl0, copy into fresh pool pages) find them in memory. Adopted by rg_init. */
static int rb_blocks_wanted(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_BLOCKS"); v = !(e && e[0] == '0'); } return v; }      /* rb_blocks.c: no pool of pages then */
static uint8_t *g_pf_pool, *g_pf_pool_ready; static uint32_t g_pf_pool_com, g_pf_pool_ready_com; static int g_pf_pool_mb = -1;
static int pf_wanted(void) {
    if (g_pf_on < 0) { const char *e = getenv("SSBU_RB_PREFILL"); g_pf_on = e ? atoi(e) : 1; }
    return g_pf_on;
}
/* (round 10, memory: 19/12) SSBU_RB_SHCOW=1 (default 0 = as before): THE SHADOW ONLY FOR THE PAGES THE MATCH WRITES. The lazy base
 * (r1_ring.c lb_start) leaves every page of the windows read-only and pending, but no copy thread brings the shadow up to date behind
 * the game: a page is copied into the shadow only when it is first written (lb_veh, or r1_wrote / commit hooks for the kernel's writes:
 * lb_open), for the whole match. Its shadow value is the same one the copy threads would have taken (a pending page has not been written
 * since the base). The shadow is committed page group by page group at those first writes (not by the rebase / the prefill: the
 * prefill only touches the ring's pool), and decommitted whole at the match's end (r1_ring_match_end / the next base: lb_cow_end).
 * Before: the shadow was a full copy of the guest memory (~1.9 GB resident in a rollback match, committed for the rest of the run). */
static int shcow_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_SHCOW"); on = e && e[0] ? atoi(e) > 0 : 1; } return on; }
static uint8_t *pf_window(size_t *n) {                     /* window 1 as mark_setup picks it */
    size_t big = 0; uint8_t *base = NULL;
    for (int i = 0; i < g_nheap; i++) {
        MEMORY_BASIC_INFORMATION m; uint8_t *p = g_heap_base[i];
        while (VirtualQuery(p, &m, sizeof m) && m.AllocationBase == g_heap_base[i]) p = (uint8_t *)m.BaseAddress + m.RegionSize;
        if ((size_t)(p - g_heap_base[i]) > big && g_heap_base[i] != g_ar) { big = (size_t)(p - g_heap_base[i]); base = g_heap_base[i]; }
    }
    *n = big; return base;
}
typedef struct { void *va; ULONG_PTR attr; } PfWs;
BOOL WINAPI K32QueryWorkingSetEx(HANDLE, PVOID, DWORD);
static void pf_sweep(void) {
    static PfWs q[4096];
    double t0 = now_ms(); long long pages = 0, chunks = 0;
    if (g_pf_pool && !g_pf_pool_com && g_pf_pool_mb > 0) {      /* the pool's first MB (256 pages a commit, as rg_pool_get) */
        uint32_t want = (uint32_t)g_pf_pool_mb * 256u, c = 0;
        for (; c < want && !g_pf_stop; c += 256) {
            if (!VirtualAlloc(g_pf_pool + (size_t)c * PG, 256 * PG, MEM_COMMIT, PAGE_READWRITE)) break;
            for (uint32_t k = 0; k < 256; k++) ((volatile uint8_t *)g_pf_pool)[(size_t)(c + k) * PG] = 0;
        }
        g_pf_pool_com = c;
    }
    MEMORY_BASIC_INFORMATION m;
    if (shcow_on()) { g_pf_ms += now_ms() - t0; g_pf_sweeps++; return; }      /* (round 10, SSBU_RB_SHCOW) the shadow is not prefilled: only the pages written get a frame */
    for (uint8_t *p = g_pf_base; p < g_pf_base + g_pf_n && !g_pf_stop && VirtualQuery(p, &m, sizeof m); p = (uint8_t *)m.BaseAddress + m.RegionSize) {
        if (m.State != MEM_COMMIT || m.Protect != PAGE_READWRITE) continue;
        uint8_t *a = (uint8_t *)m.BaseAddress, *e = a + m.RegionSize; if (e > g_pf_base + g_pf_n) e = g_pf_base + g_pf_n;
        while (a < e && !g_pf_stop) {
            DWORD k = 0; for (; k < 4096 && a + (size_t)k * PG < e; k++) { q[k].va = a + (size_t)k * PG; q[k].attr = 0; }
            if (!K32QueryWorkingSetEx(GetCurrentProcess(), q, k * (DWORD)sizeof q[0])) { a += (size_t)k * PG; continue; }
            for (DWORD j = 0; j < k && !g_pf_stop; j++) {
                if (!(q[j].attr & 1)) continue;          /* not resident: never touched (zeros) or paged out: left to the lazy pass */
                size_t pi = (size_t)((uint8_t *)q[j].va - g_pf_base) >> 12, c0 = pi & ~(size_t)15;
                if (g_pf_tp[pi]) continue;               /* (an earlier sweep) */
                if (!g_pf_c[pi]) {
                    if (!VirtualAlloc(g_pf_sh + c0 * PG, 16 * PG, MEM_COMMIT, PAGE_READWRITE)) continue;
                    memset(g_pf_c + c0, 1, 16); chunks++;
                }
                volatile uint8_t *s = g_pf_sh + pi * PG; *s = 0; g_pf_tp[pi] = 1; pages++;      /* (a fresh page: it reads zero; the write gives it a frame now) */
            }
            a += (size_t)k * PG;
        }
    }
    g_pf_pages += pages; g_pf_chunks += chunks; g_pf_ms += now_ms() - t0; g_pf_sweeps++;
}
static DWORD WINAPI pf_thread(void *x) {
    (void)x; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    for (;;) {
        WaitForSingleObject(g_pf_go, INFINITE);
        /* sweeps every 500 ms for up to 30 s (the stage's pages come during the loading), until the first save takes the shadow;
         * none came: the shadow given back (a handshake with no match after it keeps nothing) */
        while (!g_pf_stop && now_ms() - g_pf_last < 30000.0) { pf_sweep(); for (int k = 0; k < 50 && !g_pf_stop; k++) Sleep(10); }
        if (!g_pf_stop && g_pf_sh) {
            LOG("r1: SHADOW PREFILL: no first save within 30 s of the last kick (handshake start / opponent found / agreed): its %.1f MB given back\n", g_pf_pages * (double)PG / 1048576.0);
            VirtualFree(g_pf_sh, 0, MEM_RELEASE); free(g_pf_c); free(g_pf_tp); g_pf_sh = g_pf_c = g_pf_tp = NULL; g_pf_pages = g_pf_chunks = 0; g_pf_ms = 0; g_pf_sweeps = 0;
            if (g_pf_pool) { VirtualFree(g_pf_pool, 0, MEM_RELEASE); g_pf_pool = NULL; g_pf_pool_com = 0; }
        }
        InterlockedExchange(&g_pf_busy, 0);
    }
    return 0;
}
/* rb_net.c: a rollback handshake begins (why 1: its waiting notice / the lobby's opponent search), the opponent is found (2), it is
 * agreed (3: the stage's loading screen follows). Each kick gives the sweeps 30 s more. */
void r1_prefill_kick(int why) {
    (void)why;
    if (pf_wanted() <= 0) return;
    if (g_sh1 || g_pf_stop || !rgs_wanted() || !lb_wanted()) return;      /* the shadow made already (a later match: the rebase's way) */
    g_pf_last = now_ms();
    if (g_pf_busy) return;
    if (!g_nheap) find_heaps();
    size_t n = 0; uint8_t *b = pf_window(&n);
    if (!b || !n) return;
    if (g_pf_sh && (b != g_pf_base || n != g_pf_n)) { VirtualFree(g_pf_sh, 0, MEM_RELEASE); free(g_pf_c); free(g_pf_tp); g_pf_sh = g_pf_c = g_pf_tp = NULL; g_pf_pages = g_pf_chunks = 0; }
    if (!g_pf_sh) {
        g_pf_sh = VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_NOACCESS); g_pf_c = calloc(n >> 12, 1); g_pf_tp = calloc(n >> 12, 1);
        if (!g_pf_sh || !g_pf_c || !g_pf_tp) { if (g_pf_sh) VirtualFree(g_pf_sh, 0, MEM_RELEASE); free(g_pf_c); free(g_pf_tp); g_pf_sh = g_pf_c = g_pf_tp = NULL; return; }
        g_pf_base = b; g_pf_n = n; rt_memtag("rb_prefill_shadow_w1", g_pf_sh, n);
    }
    if (g_pf_pool_mb < 0) { const char *e = getenv("SSBU_RB_PREFILL_POOL"); g_pf_pool_mb = e ? atoi(e) : 64; if (g_pf_pool_mb > 1024) g_pf_pool_mb = 1024; if (rb_blocks_wanted()) g_pf_pool_mb = 0; }
    if (g_pf_pool_mb > 0 && !g_pf_pool) { g_pf_pool = VirtualAlloc(NULL, (size_t)(1u << 20) * PG, MEM_RESERVE, PAGE_READWRITE);      /* (r1_ring.c RG_POOL_MAX pages, as rg_vres) */ g_pf_pool_com = 0; rt_memtag("rb_prefill_pool", g_pf_pool, (size_t)(1u << 20) * PG); }
    if (!g_pf_go) {
        g_pf_go = CreateSemaphoreA(NULL, 0, 4, NULL);
        HANDLE t = g_pf_go ? CreateThread(NULL, 0, pf_thread, NULL, 0, NULL) : NULL;
        if (!t) { g_pf_on = 0; return; }
        CloseHandle(t);
    }
    InterlockedExchange(&g_pf_busy, 1); InterlockedIncrement(&g_pf_kicks);
    ReleaseSemaphore(g_pf_go, 1, NULL);
}
/* mark_setup (threads held): the prefill stopped; its reservation and commit flags adopted when the window is the same (1) */
static int pf_adopt(uint8_t *base, size_t n) {
    if (!g_pf_sh) return 0;
    g_pf_stop = 1;
    double t0 = now_ms(); while (g_pf_busy) { if (now_ms() - t0 > 200) break; Sleep(1); }      /* (its thread is of low priority: Sleep(1), not Sleep(0)) */
    if (g_pf_busy) { LOG("r1: SHADOW PREFILL: its thread did not stop within 200 ms: not used\n"); return 0; }      /* (left to it: never freed) */
    int same = base == g_pf_base && n == g_pf_n;
    LOG("r1: SHADOW PREFILL: %d sweeps (%ld kicks) %.1f ms on its thread: %lld shadow pages given a frame (%.1f MB), %lld chunks committed; %s (stop waited %.1f ms)\n",
        g_pf_sweeps, (long)g_pf_kicks, g_pf_ms, g_pf_pages, g_pf_pages * (double)PG / 1048576.0, g_pf_chunks, same ? "adopted by the first save" : "NOT used: the window changed", now_ms() - t0);
    if (!same) { VirtualFree(g_pf_sh, 0, MEM_RELEASE); free(g_pf_c); free(g_pf_tp); g_pf_sh = g_pf_c = g_pf_tp = NULL; return 0; }
    g_sh1 = g_pf_sh; g_sh1c = g_pf_c; free(g_pf_tp); g_pf_sh = g_pf_c = g_pf_tp = NULL;
    if (g_pf_pool) { g_pf_pool_ready = g_pf_pool; g_pf_pool_ready_com = g_pf_pool_com; g_pf_pool = NULL; LOG("r1: SHADOW PREFILL: the ring's pool: %.0f MB committed and touched before the base\n", g_pf_pool_ready_com * (double)PG / 1048576.0); }
    return 1;
}
static double pf_committed_mb(void) { return g_pf_sh ? g_pf_chunks * 16.0 * PG / 1048576.0 : 0; }      /* (the pool's few MB not counted: the ring's need has room) */
/* (hs13) a mark_setup that could not finish: everything it made is given back, no mark map is set (marks stay off) */
static void mark_undo(void) {
    if (g_sh1) VirtualFree(g_sh1, 0, MEM_RELEASE);
    if (g_sh2) VirtualFree(g_sh2, 0, MEM_RELEASE);
    free(g_sh1c); free(g_sh2c); free(g_dc); free(g_ns1); free(g_ns2);
    g_sh1 = g_sh2 = g_sh1c = g_sh2c = g_dc = g_ns1 = g_ns2 = NULL;
    for (int i = 0; i < g_nx; i++) { free(g_x[i].b); g_x[i].b = NULL; }
    g_nx = 0; g_xbytes = 0; g_win1 = NULL; g_wn1 = 0;
}
/* after the first (full) save: shadows, extras, maps on. 1 = done; 0 = out of memory (mark_undo done: no marks) */
static void ls_after_setup(void);                      /* R4 (rb_learned.c) */
static int mark_setup(void) {
    size_t big = 0; uint8_t *base = NULL;
    for (int i = 0; i < g_nheap; i++) {
        MEMORY_BASIC_INFORMATION m; uint8_t *p = g_heap_base[i];
        while (VirtualQuery(p, &m, sizeof m) && m.AllocationBase == g_heap_base[i]) p = (uint8_t *)m.BaseAddress + m.RegionSize;
        if ((size_t)(p - g_heap_base[i]) > big && g_heap_base[i] != g_ar) { big = (size_t)(p - g_heap_base[i]); base = g_heap_base[i]; }
    }
    g_win1 = base; g_wn1 = big;
    g_mctx = g_ctx_save;                               /* main's registers of this (full) save */
    for (int i = 0; i < g_nheap; i++) LOG("r1: MARK: reservation >= 16 GB at %p%s\n", (void *)g_heap_base[i], g_heap_base[i] == base ? " (window 1)" : g_heap_base[i] == g_ar ? " (malloc arena)" : " (NOT a window: its pages are extras)");
    if (!pf_adopt(g_win1, g_wn1)) { g_sh1 = VirtualAlloc(NULL, g_wn1, MEM_RESERVE, PAGE_NOACCESS); g_sh1c = calloc(g_wn1 >> 12, 1); }      /* (feat/rb-start) the prefilled shadow, or a new reservation */
    g_dc = calloc(g_wn1 >> 12, 1); g_ns1 = calloc(g_wn1 >> 12, 1); g_ns2 = calloc(WN2 >> 12, 1);
    g_sh2 = VirtualAlloc(NULL, WN2, MEM_RESERVE, PAGE_NOACCESS); g_sh2c = calloc(WN2 >> 12, 1); rt_memtag("rb_shadow_w1", g_sh1, g_wn1); rt_memtag("rb_shadow_w2", g_sh2, WN2);
    if (!g_sh1 || !g_sh1c || !g_dc || !g_ns1 || !g_ns2 || !g_sh2 || !g_sh2c) { LOG("r1: MARK setup: allocation of the shadow / its maps FAILED: marks OFF\n"); mark_undo(); return 0; }
    hs_exclude_all();
    g_nx = 0; g_xbytes = 0;
    size_t shb = 0;
    for (int i = 0; i < g_nr; i++) {                    /* the extras: the runs of pages outside both windows */
        Rng *r = &g_r[i];
        for (size_t p = 0; p < r->n / PG; p++) {
            uint8_t *cm; size_t pi;
            if (in_shadow(r->a + p * PG, &cm, &pi)) continue;
            if (g_nx < 8192) {
                if (g_nx && g_x[g_nx - 1].a + g_x[g_nx - 1].n == r->a + p * PG) g_x[g_nx - 1].n += PG;
                else { g_x[g_nx].a = r->a + p * PG; g_x[g_nx].n = PG; g_x[g_nx].b = NULL; g_nx++; }
            }
        }
    }
    for (int i = 0; i < g_nx; i++) {
        g_x[i].b = malloc(g_x[i].n); g_xbytes += g_x[i].n;
        if (!g_x[i].b) { LOG("r1: MARK setup: allocation of %.1f KB for an extra FAILED: marks OFF\n", g_x[i].n / 1024.0); mark_undo(); return 0; }
    }
    if (g_lazy1) {                                       /* (0.2.11) the lazy base's tables, now that the windows are known */
        g_rg_n1 = (size_t)(g_wn1 >> 12); g_rg_n2 = (size_t)(WN2 >> 12);
        size_t np = 0; for (int i = 0; i < g_nr; i++) np += g_r[i].n / PG;
        if (!lb_prepare(np + np / 4 + 65536)) { LOG("r1: MARK setup: the lazy first save could not start: marks OFF\n"); mark_undo(); return 0; }
    }
    {   /* the bytes of the save point into the shadow and the extras; with g_rs_drop the copy of the full save is given back 1 MB at a time behind */
        int cx = 0; size_t xo = 0; long long dropped = 0;
        for (int i = 0; i < g_nr; i++) {
            Rng *r = &g_r[i]; size_t np = r->n / PG, d0 = 0;
            for (size_t p = 0; p < np; p++) {
                uint8_t *a = r->a + p * PG, *cm; size_t pi; uint8_t *sh = in_shadow(a, &cm, &pi);
                if (sh) {
                    if (!g_lazy1 && !sh_commit(sh, cm, pi)) { cp_clear(); LOG("r1: MARK setup: commit of the shadow FAILED after %.1f MB%s: marks OFF\n", shb / 1048576.0, rb_test_nomem() == 4 ? " (TEST: SSBU_RB_NET_TEST_NOMEM=4)" : ""); mark_undo(); return 0; }
                    if (g_lazy1) lb_add(a, r->xrw); else cp_add(sh, r->s + p * PG); shb += PG;      /* (0.2.11) pending (lazy) / queued: copied by main + the helpers at the end of the block */
                } else {
                    if (cx < g_nx && xo == g_x[cx].n) { cx++; xo = 0; }
                    if (cx < g_nx && g_x[cx].a + xo == a) { memcpy(g_x[cx].b + xo, g_lazy1 ? a : r->s + p * PG, PG); xo += PG; }
                }
                if (g_lazy1) { if (p + 1 == np) cp_run_big(); }      /* (0.2.11, lazy: only the pages of ranges not all plain read-write, copied now) */
                else if (p + 1 - d0 == 65536 || p + 1 == np) {     /* (0.2.11) blocks of 256 MB: copied, then (g_rs_drop) given back: peak commit ~one copy + 256 MB */
                    cp_run_big();
                    if (g_rs_drop) { VirtualFree(r->s + d0 * PG, (p + 1 - d0) * PG, MEM_DECOMMIT); dropped += (long long)(p + 1 - d0); }
                    d0 = p + 1;
                }
            }
        }
        if (g_rs_drop) LOG("r1: MARK setup: the copy of the full save given back while the shadow took it (%.1f MB): peak commit ~one copy\n", dropped * (double)PG / 1048576.0);
    }
    uint8_t *m1 = VirtualAlloc(NULL, g_wn1 >> 12, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    uint8_t *m2 = VirtualAlloc(NULL, WN2 >> 12, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!m1 || !m2) { if (m1) VirtualFree(m1, 0, MEM_RELEASE); if (m2) VirtualFree(m2, 0, MEM_RELEASE); LOG("r1: MARK setup: allocation of the mark maps FAILED: marks OFF\n"); mark_undo(); return 0; }
    g_m1h = m1; g_m2h = m2; g_lines = 0;
    {   const char *e = getenv("SSBU_RB_LINES");          /* (the block marks) loads write back only the blocks written (r1_ring.c rg_ln_job); 0: whole pages */
        size_t p1 = (size_t)(g_wn1 >> 12), p2 = (size_t)(WN2 >> 12);
        if (((uintptr_t)g_win1 & 0xfffff) || (uint64_t)(uintptr_t)g_win1 - g_r1_low >= R1_IMG_OFF || g_wn1 > R1_IMG_OFF - ((uint64_t)(uintptr_t)g_win1 - g_r1_low)) {
            VirtualFree(m1, 0, MEM_RELEASE); VirtualFree(m2, 0, MEM_RELEASE); LOG("r1: MARK setup: the game's memory is at %p, where the marks do not reach: marks OFF\n", (void *)g_win1); mark_undo(); return 0; }
        if (!(e && e[0] == '0')) {
            uint8_t *h[4]; for (int i = 0; i < 4; i++) h[i] = VirtualAlloc(NULL, i & 1 ? p2 : p1, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            uint16_t *b1 = VirtualAlloc(NULL, p1 * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), *b2 = VirtualAlloc(NULL, p2 * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (h[0] && h[1] && h[2] && h[3] && b1 && b2) { g_m1h = h[0]; g_m2h = h[1]; g_rm1 = h[2]; g_rm2 = h[3]; g_bm1 = b1; g_bm2 = b2; MemoryBarrier(); g_lines = 1; }
            else { for (int i = 0; i < 4; i++) if (h[i]) VirtualFree(h[i], 0, MEM_RELEASE); if (b1) VirtualFree(b1, 0, MEM_RELEASE); if (b2) VirtualFree(b2, 0, MEM_RELEASE); LOG("r1: MARK setup: the maps of the block loads could not be made: loads write whole pages\n"); }
        }
        /* the marks of everything before this base are of no use, and the table's pages with them: the sweeps visit only what is written from here on */
        long np = bt_reset();
        LOG("r1: MARK: the game DLL marks blocks of 256 bytes (table at %llx: %ld pages of it given back; the game's memory at %llx, place %d); loads by blocks (SSBU_RB_LINES) %s\n", (unsigned long long)R1_BT, np, (unsigned long long)g_r1_low, g_r1_tries, g_lines ? "ON" : "off");
    }
    *pm1 = m1; *pm2 = m2; *plo1 = (uint64_t)(uintptr_t)g_win1; MemoryBarrier(); *pn2 = WN2; *pn1 = g_wn1;
    r1_m1 = g_m1h; r1_m2 = g_m2h; r1_lo1 = (uint64_t)(uintptr_t)g_win1; MemoryBarrier(); r1_n2 = WN2; r1_n1 = g_wn1;
    {   int nmod = 0; char names[1500]; int o = 0;
        HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
        MODULEENTRY32 me; me.dwSize = sizeof me;
        for (BOOL ok = sn != INVALID_HANDLE_VALUE && Module32First(sn, &me); ok; ok = Module32Next(sn, &me)) {
            uint8_t **a1 = (uint8_t **)GetProcAddress(me.hModule, "r1_m1"), **a2 = (uint8_t **)GetProcAddress(me.hModule, "r1_m2");
            uint64_t *l1 = (uint64_t *)GetProcAddress(me.hModule, "r1_lo1"), *n1 = (uint64_t *)GetProcAddress(me.hModule, "r1_n1"), *n2 = (uint64_t *)GetProcAddress(me.hModule, "r1_n2");
            if (!a1 || !a2 || !l1 || !n1 || !n2) continue;
            if (ma_nomod(me.hModule)) continue;
            *a1 = g_m1h; *a2 = g_m2h;                     /* (the game DLL's too: its C++ runtime marks pages; its other code the table) */
            *l1 = (uint64_t)(uintptr_t)g_win1; MemoryBarrier(); *n2 = WN2; *n1 = g_wn1;
            nmod++; if (o < 1400) o += snprintf(names + o, sizeof names - o, " %s", me.szModule);
        }
        if (sn != INVALID_HANDLE_VALUE) CloseHandle(sn);
#if !defined(_WIN32) && !defined(__APPLE__)            /* no list of modules to walk here, and none is needed: the game library and the script modules said at their load */
        for (LONG k = -1; k < g_nlmod; k++) {
            HMODULE h = k < 0 ? g_mark_dll : g_lmod[k]; if (!h || (k >= 0 && h == g_mark_dll)) continue;
            uint8_t **a1 = (uint8_t **)GetProcAddress(h, "r1_m1"), **a2 = (uint8_t **)GetProcAddress(h, "r1_m2");
            uint64_t *l1 = (uint64_t *)GetProcAddress(h, "r1_lo1"), *n1 = (uint64_t *)GetProcAddress(h, "r1_n1"), *n2 = (uint64_t *)GetProcAddress(h, "r1_n2");
            if (!a1 || !a2 || !l1 || !n1 || !n2 || ma_nomod(h)) continue;
            *a1 = g_m1h; *a2 = g_m2h; *l1 = (uint64_t)(uintptr_t)g_win1; MemoryBarrier(); *n2 = WN2; *n1 = g_wn1; nmod++;
        }
#endif
        names[o] = 0;
        LOG("r1: MARK maps set in the exe and %d modules:%s\n", nmod, names);
    }
    blk1_init();
    for (int i = 0; i < g_nx; i++) if (g_x[i].n >= 65536) LOG("r1:   extra %s + %.0f KB\n", where(g_x[i].a), g_x[i].n / 1024.0);
    LOG("r1: MARK on: window 1 = region at %p, %.1f GB (map %.1f MB), window 2 = %llx + %.0f GB (map %.1f MB); shadow filled with %.1f MB; extras %d ranges %.1f MB copied whole each time\n",
        (void *)g_win1, g_wn1 / 1073741824.0, (g_wn1 >> 12) / 1048576.0, WIN2, WN2 / 1073741824.0, (WN2 >> 12) / 1048576.0, shb / 1048576.0, g_nx, g_xbytes / 1048576.0);
    ls_after_setup();                                   /* R4: the learned-set save protects the windows (threads still held) */
    if (g_lazy1) lb_start(g_ff, now_ms());               /* (0.2.11) the shadow filled behind the game from here */
    return 1;
}
/* every marked page: dir 0 memory -> shadow (save), 1 shadow -> memory (restore); marks cleared. Returns pages. */
/* Round 5 (cheaper sweep): window 1 is 62 GB (a 15.5 MB map) but the game commits only ~2 GB of it: the map is swept only
 * in the 64-page blocks that ever had committed pages (the first save's ranges + every commit since: nnsdk.c
 * r1_on_commit). SSBU_R1_FULL_SWEEP=1: the whole map as before. */
static uint8_t *g_blk1; static uint32_t *g_blk1_list, *g_blk2_list; static size_t g_blk1_n, g_blk1_cap, g_blk2_n; static volatile LONG g_blk1_dirty; static int g_full_sweep = -1;
static void blk1_add(size_t p0, size_t p1) {           /* pages [p0, p1) of window 1 */
    if (!g_blk1) return;
    for (size_t b = p0 >> 6; b <= (p1 - 1) >> 6 && b < (g_wn1 >> 18); b++) if (!g_blk1[b]) { g_blk1[b] = 1; InterlockedExchange(&g_blk1_dirty, 1); }
}
static void blk1_rebuild(void) {
    size_t nb = (size_t)(g_wn1 >> 18), k = 0;
    for (size_t b = 0; b < nb; b++) k += g_blk1[b];
    if (k > g_blk1_cap) { g_blk1_cap = k + 4096; g_blk1_list = realloc(g_blk1_list, g_blk1_cap * sizeof *g_blk1_list); }
    g_blk1_n = 0; for (size_t b = 0; b < nb; b++) if (g_blk1[b]) g_blk1_list[g_blk1_n++] = (uint32_t)b;
    g_blk1_dirty = 0;
}
/* (0.2.85, HERO_CRASH_0812) THE WINDOW-2 BLOCK LIST AT A REBASE. The sweeps (captures, loads) visit window 2 only in the blocks of
 * g_blk2_list, built once at the first save of the process. With the first save at the room's waiting stage (SSBU_RB_PREWARM), the
 * script modules of the match's fighters (nn::ro, loaded after it) had no block there: their marked writes (.data / .bss: static
 * locals and their guards) were never captured nor loaded. A load put the heap back but not the module's statics: Hero's command
 * table (lua2cpp_brave f_7201c34900, guard 0x7201ed9448, lib::L2CValue 0x7201ed9408) kept pointing to heap memory given back by the
 * load: crash family f_7103734590. Called by r1_ring_rebase after collect() (threads held; no allocation): the blocks of every
 * window-2 range of the state are added. SSBU_RB_BLK2=0: off (the old list). Returns the blocks added. */
static uint8_t *g_blk2; static int g_blk2_fix = -1;
static int blk2_add_ranges(void) {
    if (g_blk2_fix < 0) { const char *e = getenv("SSBU_RB_BLK2"); g_blk2_fix = !(e && e[0] == '0'); }
    if (!g_blk2_fix || !g_blk2 || !g_blk2_list) return 0;
    size_t nb2 = (size_t)(WN2 >> 18); int added = 0;
    for (int i = 0; i < g_nr; i++) {
        uintptr_t a = (uintptr_t)g_r[i].a;
        if (a < WIN2 || a >= WIN2 + WN2) continue;
        for (size_t q = (size_t)((a - WIN2) >> 18); q <= (size_t)((a + g_r[i].n - 1 - WIN2) >> 18) && q < nb2; q++) if (!g_blk2[q]) { g_blk2[q] = 1; added++; }
    }
    if (added) { size_t n = 0; for (size_t q = 0; q < nb2; q++) if (g_blk2[q]) g_blk2_list[n++] = (uint32_t)q; g_blk2_n = n; }
    return added;
}
static void blk1_init(void) {                           /* mark_setup, threads held */
    if (g_full_sweep < 0) g_full_sweep = getenv("SSBU_R1_FULL_SWEEP") != NULL;
    if (g_full_sweep || g_blk1 || !g_win1) return;
    uint8_t *b = calloc((size_t)(g_wn1 >> 18) + 1, 1);
    if (!b) return;                                     /* (hs13) out of memory: the whole map is swept (slower, the same pages) */
    {   /* window 2 (image + modules, 8 GB): the 64-page blocks of the first save's ranges there (nothing is committed there in a fight).
         * (0.2.85, HERO_CRASH_0812) the block map and a list of room for every block are kept: blk2_add_ranges() adds the blocks of the
         * modules loaded after the first save (the match's fighters when the first save was made at the waiting stage) at each rebase */
        size_t nb2 = (size_t)(WN2 >> 18); uint8_t *b2 = calloc(nb2, 1); size_t k = 0;
        if (!b2) { free(b); return; }
        for (int i = 0; i < g_nr; i++) {
            uintptr_t a = (uintptr_t)g_r[i].a;
            if (a < WIN2 || a >= WIN2 + WN2) continue;
            for (size_t q = (size_t)((a - WIN2) >> 18); q <= (size_t)((a + g_r[i].n - 1 - WIN2) >> 18) && q < nb2; q++) b2[q] = 1;
        }
        for (size_t q = 0; q < nb2; q++) k += b2[q];
        g_blk2_list = malloc((nb2 + 1) * sizeof *g_blk2_list); g_blk2_n = 0;
        if (!g_blk2_list) { free(b2); free(b); return; }
        g_blk1 = b;
        for (size_t q = 0; q < nb2; q++) if (b2[q]) g_blk2_list[g_blk2_n++] = (uint32_t)q;
        g_blk2 = b2;
    }
    for (int i = 0; i < g_nr; i++) if (g_r[i].a >= g_win1 && g_r[i].a < g_win1 + g_wn1) blk1_add((size_t)(g_r[i].a - g_win1) >> 12, (size_t)(g_r[i].a + g_r[i].n - g_win1) >> 12);
}
/* Round 5 (cheaper copy, run-ahead only): the pages a sweep finds are copied by the main thread and SSBU_RUNAHEAD_COPY_THREADS
 * helper threads (default 2; 0 = the main thread alone), in equal shares. The extras go the same way (cp_add_range). */
typedef struct { uint8_t *d; const uint8_t *s; } CopyJob;
static CopyJob *g_cj; static size_t g_ncj, g_cjcap;
static int g_ncp = -1, g_ncp_big;                    /* (0.2.11) g_ncp_big: the helpers of the whole-memory passes (cp_run_big) */
static HANDLE g_cp_go[8], g_cp_done[8], g_cp_h[8];
/* (round 10, SSBU_RB_LINES) per queued job of a ring load: the 64-byte lines to write (bit n = line n), 0 = the whole page as before.
 * Read only while g_cp_lmask is set (the load's copy); cp_add clears the job's entry. */
static uint64_t *g_cj_lmask; static size_t g_cj_lmcap; static int g_cp_lmask;
/* (round 10) per job: 1 = a window page of a line load whose line marks the copy thread takes itself (rg_ln_job: the reads of the line
 * map and the page flags off main); its mask decides there (0: the whole page) */
static uint8_t *g_cj_lk; static size_t g_cj_lkcap; static uint64_t rg_ln_job(uint8_t *d, int k);
static void cp_add(uint8_t *d, const uint8_t *s) { if (g_ncj >= g_cjcap) { g_cjcap = g_cjcap ? g_cjcap * 2 : 65536; g_cj = realloc(g_cj, g_cjcap * sizeof *g_cj); } g_cj[g_ncj].d = d; g_cj[g_ncj].s = s;
    if (g_ncj < g_cj_lmcap) g_cj_lmask[g_ncj] = 0;
    if (g_ncj < g_cj_lkcap) g_cj_lk[g_ncj] = 0;
    g_ncj++; }
static void cp_set_lk(void) { size_t i = g_ncj - 1; if (i >= g_cj_lkcap) { size_t n = g_cjcap > i + 1 ? g_cjcap : i + 65536; uint8_t *b = realloc(g_cj_lk, n); if (!b) return; memset(b + g_cj_lkcap, 0, n - g_cj_lkcap); g_cj_lk = b; g_cj_lkcap = n; } g_cj_lk[i] = 1; }
static void cp_set_lmask(uint64_t m) { size_t i = g_ncj - 1; if (i >= g_cj_lmcap) { size_t n = g_cjcap > i + 1 ? g_cjcap : i + 65536; uint64_t *b = realloc(g_cj_lmask, n * sizeof *b); if (!b) return; memset(b + g_cj_lmcap, 0, (n - g_cj_lmcap) * sizeof *b); g_cj_lmask = b; g_cj_lmcap = n; } g_cj_lmask[i] = m; }
/* (rb-8ms, SSBU_RB_LOADHASH bit 4) per queued job of a load: 1 = hash the page first (it held the same bytes at its newest capture,
 * LOADHASH bit 2), 0 = copy it at once. g_cp_hmode 3 = a load that hashes only those. */
static uint8_t *g_cj_try; static size_t g_cj_trycap;
static void cp_set_try(uint8_t v) { size_t i = g_ncj - 1; if (i >= g_cj_trycap) { size_t n = g_cjcap > i + 1 ? g_cjcap : i + 65536; uint8_t *b = realloc(g_cj_try, n); if (!b) return; g_cj_try = b; g_cj_trycap = n; } g_cj_try[i] = v; }
/* (rb-8ms 13/11, SSBU_RB_LOADSNAP=5) per queued job of a load: the snapshot slot of its page (an NVN pool page), filled by the copy
 * right before the page is written (g_cp_sn5 set during the load's copy) */
static uint8_t **g_cj_snap; static size_t g_cj_snapcap; static int g_cp_sn5;
void nvn_r1_snap_fill(uint8_t *slot, const uint8_t *page);
static void cp_set_snap(uint8_t *slot) { size_t i = g_ncj - 1; if (i >= g_cj_snapcap) { size_t n = g_cjcap > i + 1 ? g_cjcap : i + 65536; uint8_t **b = realloc(g_cj_snap, n * sizeof *b); if (!b) return; g_cj_snap = b; g_cj_snapcap = n; } g_cj_snap[i] = slot; }
#define CP_SN5(i) do { if (g_cp_sn5 && (i) < g_cj_snapcap && g_cj_snap[i]) { nvn_r1_snap_fill(g_cj_snap[i], g_cj[i].d); _mm_sfence(); } } while (0)
static void cp_add_range(uint8_t *d, const uint8_t *s, size_t n) { for (size_t o = 0; o < n; o += PG) cp_add(d + o, s + o); }
static uint8_t *g_cp_cmp;                             /* (R2 round 3) set: the queued jobs are COMPARED (g_cp_cmp[i] = 1 if they differ), not copied */
/* (R3 net3) g_cp_cond set: each queued page is copied only if it differs from its source (a ring load: most learned pages
 * already hold the value being loaded; reading both is cheaper than writing the page); g_cp_wrote[k] counts the copies */
static int g_cp_cond; static volatile long long g_cp_wrote[9];
#ifdef __APPLE__
#include "plat/sse_arm.h"
#else
#include <emmintrin.h>
#endif
/* (Arena perf) g_cp_nt set (ring captures, r1_ring.c): the destination (a pool buffer, read again only by a load) is written with
 * non-temporal stores: the copy does not evict the game's own data from the caches. Both pages are 4 KB aligned. */
static int g_cp_nt;
static void cp_page_nt_sse2(uint8_t *d, const uint8_t *s) {
    __m128i *D = (__m128i *)d; const __m128i *S = (const __m128i *)s;
    for (int i = 0; i < 4096 / 16; i += 8) {
        __m128i a0 = _mm_loadu_si128(S + i), a1 = _mm_loadu_si128(S + i + 1), a2 = _mm_loadu_si128(S + i + 2), a3 = _mm_loadu_si128(S + i + 3);
        __m128i a4 = _mm_loadu_si128(S + i + 4), a5 = _mm_loadu_si128(S + i + 5), a6 = _mm_loadu_si128(S + i + 6), a7 = _mm_loadu_si128(S + i + 7);
        _mm_stream_si128(D + i, a0); _mm_stream_si128(D + i + 1, a1); _mm_stream_si128(D + i + 2, a2); _mm_stream_si128(D + i + 3, a3);
        _mm_stream_si128(D + i + 4, a4); _mm_stream_si128(D + i + 5, a5); _mm_stream_si128(D + i + 6, a6); _mm_stream_si128(D + i + 7, a7);
    }
}
static void (*g_cp_nt_fn)(uint8_t *, const uint8_t *) = cp_page_nt_sse2;
static inline void cp_page_nt(uint8_t *d, const uint8_t *s) { g_cp_nt_fn(d, s); }
/* (round 10) the lines of mask m of page s written into page d (both 4 KB aligned), non-temporal with g_cp_nt as a whole page */
/* (round 10, TEST ONLY) SSBU_RB_LINES_TRAP=1 (with SSBU_RB_LINES_CHECK=1): the first page the check finds with a line that changed without
 * a line mark is made read-only after the load; every write into it faults here: the page is opened for that one instruction (trap
 * flag) and closed again after it; writes into the unmarked line are logged with the instruction's module + offset and the thread. */
static volatile uintptr_t g_trap_pg, g_trap_arm; static volatile int g_trap_line = -1; static volatile LONG g_trap_logs; static int g_trap_on = -1;
static __declspec(thread) int t_trap_step;
static LONG CALLBACK trap_veh(EXCEPTION_POINTERS *e) {
    DWORD code = e->ExceptionRecord->ExceptionCode; uintptr_t pg = g_trap_pg; DWORD old;
    if (code == EXCEPTION_SINGLE_STEP && t_trap_step) { t_trap_step = 0; if (pg) VirtualProtect((void *)pg, 4096, PAGE_READONLY, &old); e->ContextRecord->EFlags &= ~0x100u; return EXCEPTION_CONTINUE_EXECUTION; }
    if (code != EXCEPTION_ACCESS_VIOLATION || e->ExceptionRecord->ExceptionInformation[0] != 1 || !pg) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t a = (uintptr_t)e->ExceptionRecord->ExceptionInformation[1];
    if ((a & ~(uintptr_t)4095) != pg) return EXCEPTION_CONTINUE_SEARCH;
    if ((int)((a & 4095) >> 6) == g_trap_line && g_trap_logs < 40) {
        InterlockedIncrement(&g_trap_logs);
        HMODULE m = NULL; char mn[MAX_PATH] = "?"; uintptr_t rip = (uintptr_t)e->ContextRecord->Rip;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)rip, &m) && m) GetModuleFileNameA(m, mn, sizeof mn);
        const char *b = strrchr(mn, 92);
        LOG("r1: LINES TRAP: write at %p (line %d +%d) by %s+%llx, thread %lu, rcx %llx\n", (void *)a, g_trap_line, (int)(a & 63), b ? b + 1 : mn, (unsigned long long)(rip - (uintptr_t)m), (unsigned long)GetCurrentThreadId(), (unsigned long long)e->ContextRecord->Rcx);
    }
    VirtualProtect((void *)pg, 4096, PAGE_READWRITE, &old); t_trap_step = 1; e->ContextRecord->EFlags |= 0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void trap_note(const uint8_t *d, int l) {      /* the check found line l of page d changed without a mark */
    if (g_trap_on < 0) { const char *e = getenv("SSBU_RB_LINES_TRAP"); g_trap_on = e && atoi(e) > 0; if (g_trap_on) AddVectoredExceptionHandler(1, trap_veh); }
    if (g_trap_on && !g_trap_arm && !g_trap_pg) { g_trap_line = l; g_trap_arm = (uintptr_t)d; }
}
static void trap_arm(void) {                          /* after a load, threads still held */
    uintptr_t p = g_trap_arm; if (!p || g_trap_pg) return;
    DWORD old; if (VirtualProtect((void *)p, 4096, PAGE_READONLY, &old)) g_trap_pg = p;
}
static int r1_in_pool(const uint8_t *p);
static int g_ln_check; static volatile LONG64 g_ln_chk_pg, g_ln_chk_bad, g_ln_chk_badl;      /* (round 10, TEST) SSBU_RB_LINES_CHECK=1 */
static void ln_check(const uint8_t *d, const uint8_t *s, uint64_t m) {      /* every line NOT written must already hold the loaded value */
    InterlockedIncrement64(&g_ln_chk_pg); int bad = 0;
    for (int l = 0; l < 64; l++) if (!(m >> l & 1) && memcmp(d + l * 64, s + l * 64, 64)) { bad++; InterlockedIncrement64(&g_ln_chk_badl); trap_note(d, l);
        if (g_ln_chk_badl <= 12) LOG("r1: LINES CHECK: page %p line %d differs from the loaded value and had no line mark (mask %016llx; NVN pool %d)!\n", (void *)d, l, (unsigned long long)m, r1_in_pool(d)); }
    if (bad) InterlockedIncrement64(&g_ln_chk_bad);
}
static void cp_page_lmask(uint8_t *d, const uint8_t *s, uint64_t m, int nt) {
    uint64_t m0 = m;
    while (m) {
        int b = __builtin_ctzll(m); m &= m - 1;
        const __m128i *S = (const __m128i *)(s + (size_t)b * 64); __m128i *D = (__m128i *)(d + (size_t)b * 64);
        __m128i a0 = _mm_load_si128(S), a1 = _mm_load_si128(S + 1), a2 = _mm_load_si128(S + 2), a3 = _mm_load_si128(S + 3);
        if (nt) { _mm_stream_si128(D, a0); _mm_stream_si128(D + 1, a1); _mm_stream_si128(D + 2, a2); _mm_stream_si128(D + 3, a3); }
        else { _mm_store_si128(D, a0); _mm_store_si128(D + 1, a1); _mm_store_si128(D + 2, a2); _mm_store_si128(D + 3, a3); }
    }
    if (g_ln_check) ln_check(d, s, m0);
}
#define CP_LM(i) (g_cp_lmask && (i) < g_cj_lmcap && g_cj_lmask[i])
static int g_cp_lskip;                                /* (round 10, SSBU_RB_LINES=2) the helpers leave the line jobs to main */
/* (rb-ms 2026-11-10) g_cp_cond == 2 (ring load, SSBU_RB_LOADCMP=2): each 64-byte line written only if it differs (the lines that
 * hold the loaded value stay in the caches of the threads that have them, main's included); g_cp_lines[k] counts the lines written.
 * g_cp_mw: main's share of a cp_run against a helper's (1 = equal shares, 0 = main copies nothing: SSBU_RB_CPMAIN). */
static volatile long long g_cp_lines[9]; static double g_cp_mw = 1.0;
static long long cp_page_lines(uint8_t *d, const uint8_t *s) {
    long long w = 0;
    for (int o = 0; o < PG; o += 64) {
        __m128i a0 = _mm_loadu_si128((const __m128i *)(s + o)), a1 = _mm_loadu_si128((const __m128i *)(s + o + 16)), a2 = _mm_loadu_si128((const __m128i *)(s + o + 32)), a3 = _mm_loadu_si128((const __m128i *)(s + o + 48));
        __m128i b0 = _mm_loadu_si128((const __m128i *)(d + o)), b1 = _mm_loadu_si128((const __m128i *)(d + o + 16)), b2 = _mm_loadu_si128((const __m128i *)(d + o + 32)), b3 = _mm_loadu_si128((const __m128i *)(d + o + 48));
        __m128i e = _mm_and_si128(_mm_and_si128(_mm_cmpeq_epi8(a0, b0), _mm_cmpeq_epi8(a1, b1)), _mm_and_si128(_mm_cmpeq_epi8(a2, b2), _mm_cmpeq_epi8(a3, b3)));
        if (_mm_movemask_epi8(e) != 0xffff) {
            _mm_storeu_si128((__m128i *)(d + o), a0); _mm_storeu_si128((__m128i *)(d + o + 16), a1); _mm_storeu_si128((__m128i *)(d + o + 32), a2); _mm_storeu_si128((__m128i *)(d + o + 48), a3);
            w++;
        }
    }
    return w;
}
/* (rb-ms 2026-11-10) SSBU_RB_LOADHASH: a ring load skips the pages that already hold the value it loads, without reading that value.
 * Measured (LOADCMP=2 counts, BF loop bench): of the ~3500 pages a load writes, 61% hold the loaded value already and only 9% of the
 * 64-byte lines differ, but reading the value (a pool buffer, in DRAM: the captures write it with non-temporal stores) is what costs.
 * So each capture hashes the page while it copies it (the data is in registers: no extra memory read), the hash kept per pool buffer
 * (g_cph, 128 bits); a load hashes the page in memory (in the caches: written in the frames just thrown away) and copies only when the
 * hashes differ. g_cp_hmode: 1 = capture (copy + hash), 2 = load (skip when equal). A 128-bit hash with a key per position in the page
 * (swapped blocks hash differently). */
static uint8_t *g_cph_pool; static size_t g_cph_n; static uint64_t *g_cph; static uint8_t *g_cph_ok; static int g_cp_hmode;
static volatile long long g_cph_skip[9], g_cph_chk[9];
static const uint64_t g_hk[8] = {0xbe4ba423396cfeb8ull, 0x1cad21f72c81017cull, 0xdb979083e96dd4deull, 0x1f67b3b7a4a44072ull,
                                0x78e5c0cc4ee679cbull, 0x2172ffcc7dd05a82ull, 0x8e2443f7744608b8ull, 0x4c263a81e69035e0ull};
#define HSTEP(acc, d, k) do { __m128i _x = _mm_xor_si128((d), (k)); \
    (acc) = _mm_add_epi64((acc), _mm_add_epi64(_mm_mul_epu32(_x, _mm_srli_epi64(_x, 32)), _mm_shuffle_epi32((d), 0x4e))); } while (0)
static inline uint64_t h_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static void h_fold(const __m128i *acc, uint64_t out[2]) {
    uint64_t h0 = 0x243f6a8885a308d3ull, h1 = 0x13198a2e03707344ull;
    for (int j = 0; j < 8; j++) { uint64_t l[2]; _mm_storeu_si128((__m128i *)l, acc[j]);
        h0 = h_rotl(h0 ^ l[0], 29) * 0xff51afd7ed558ccdull; h1 = h_rotl(h1 ^ l[1], 31) * 0xc4ceb9fe1a85ec53ull;
        h0 ^= h_rotl(l[1], 17); h1 ^= h_rotl(l[0], 43); }
    h0 ^= h0 >> 33; h0 *= 0xff51afd7ed558ccdull; h0 ^= h0 >> 29; h1 ^= h1 >> 33; h1 *= 0xc4ceb9fe1a85ec53ull; h1 ^= h1 >> 31;
    out[0] = h0; out[1] = h1;
}
#define H_INIT __m128i acc[8], kv[8], ks = _mm_set1_epi64x((long long)0x9e3779b97f4a7c15ull); \
    for (int j = 0; j < 8; j++) { acc[j] = _mm_setzero_si128(); kv[j] = _mm_set_epi64x((long long)g_hk[j], (long long)h_rotl(g_hk[j], 23)); }
#define H_BLOCK(a0, a1, a2, a3, a4, a5, a6, a7) do { HSTEP(acc[0], a0, kv[0]); HSTEP(acc[1], a1, kv[1]); HSTEP(acc[2], a2, kv[2]); HSTEP(acc[3], a3, kv[3]); \
    HSTEP(acc[4], a4, kv[4]); HSTEP(acc[5], a5, kv[5]); HSTEP(acc[6], a6, kv[6]); HSTEP(acc[7], a7, kv[7]); \
    kv[0] = _mm_add_epi64(kv[0], ks); kv[1] = _mm_add_epi64(kv[1], ks); kv[2] = _mm_add_epi64(kv[2], ks); kv[3] = _mm_add_epi64(kv[3], ks); \
    kv[4] = _mm_add_epi64(kv[4], ks); kv[5] = _mm_add_epi64(kv[5], ks); kv[6] = _mm_add_epi64(kv[6], ks); kv[7] = _mm_add_epi64(kv[7], ks); } while (0)
static void page_hash(const uint8_t *s, uint64_t out[2]) {
    const __m128i *S = (const __m128i *)s; H_INIT
    for (int i = 0; i < 4096 / 16; i += 8) {
        __m128i a0 = _mm_loadu_si128(S + i), a1 = _mm_loadu_si128(S + i + 1), a2 = _mm_loadu_si128(S + i + 2), a3 = _mm_loadu_si128(S + i + 3);
        __m128i a4 = _mm_loadu_si128(S + i + 4), a5 = _mm_loadu_si128(S + i + 5), a6 = _mm_loadu_si128(S + i + 6), a7 = _mm_loadu_si128(S + i + 7);
        H_BLOCK(a0, a1, a2, a3, a4, a5, a6, a7);
    }
    h_fold(acc, out);
}
static void cp_page_nt_h(uint8_t *d, const uint8_t *s, uint64_t out[2]) {      /* cp_page_nt + the hash of the bytes copied */
    __m128i *D = (__m128i *)d; const __m128i *S = (const __m128i *)s; H_INIT
    for (int i = 0; i < 4096 / 16; i += 8) {
        __m128i a0 = _mm_loadu_si128(S + i), a1 = _mm_loadu_si128(S + i + 1), a2 = _mm_loadu_si128(S + i + 2), a3 = _mm_loadu_si128(S + i + 3);
        __m128i a4 = _mm_loadu_si128(S + i + 4), a5 = _mm_loadu_si128(S + i + 5), a6 = _mm_loadu_si128(S + i + 6), a7 = _mm_loadu_si128(S + i + 7);
        _mm_stream_si128(D + i, a0); _mm_stream_si128(D + i + 1, a1); _mm_stream_si128(D + i + 2, a2); _mm_stream_si128(D + i + 3, a3);
        _mm_stream_si128(D + i + 4, a4); _mm_stream_si128(D + i + 5, a5); _mm_stream_si128(D + i + 6, a6); _mm_stream_si128(D + i + 7, a7);
        H_BLOCK(a0, a1, a2, a3, a4, a5, a6, a7);
    }
    h_fold(acc, out);
}
/* The same hash 32 bytes at a time on a CPU with AVX2 (the same values as the SSE2 one, checked on test pages; a process uses one of
 * the two for all its captures and loads, chosen once by cph_pick; SSBU_RB_LOADHASH_AVX2=0: always SSE2). Speed per 4 KB page in the
 * cache (Ryzen 5 3600, -O1): SSE2 0.27 us, AVX2 0.13 us (memcpy 0.03 us). */
#ifndef __APPLE__                                       /* (macOS on Apple silicon: the 128-bit ways only) */
#include <immintrin.h>
#ifdef _WIN32
#include <intrin.h>
#endif
#ifndef __AVXINTRIN_H                                   /* (clang in MSVC mode: immintrin.h leaves the AVX headers out without -mavx) */
#include <avxintrin.h>
#endif
#ifndef __AVX2INTRIN_H
#include <avx2intrin.h>
#endif
#ifndef __WMMINTRIN_H
#include <wmmintrin.h>
#endif
/* (perf-neon 10/12) SSBU_RB_NT_AVX2 (default 1, =0: SSE2 128-bit cp_page_nt): 256-bit AVX2 non-temporal page copy for loads,
 * changed capture pages and LOADSNAP copies; falls back to SSE2 if destination is only 16-byte aligned (e.g. g_catch). */
__attribute__((target("avx2"))) static void cp_page_nt_avx2(uint8_t *d, const uint8_t *s) {
    if (((uintptr_t)d & 31) != 0) { cp_page_nt_sse2(d, s); return; }
    /* (26/12) a load's target can be a page still read-only (the lazy base) or only reserved: its first store faults and is mended (lb_veh,
     * rg_load_fault), and the ymm registers can come back without their upper halves (upper_halves.h). So the first store is this one */
    _mm_stream_si128((__m128i *)d, _mm_loadu_si128((const __m128i *)s)); _ReadWriteBarrier();
    __m256i *D = (__m256i *)d; const __m256i *S = (const __m256i *)s;
    for (int i = 0; i < 4096 / 32; i += 8) {
        __m256i a0 = _mm256_loadu_si256(S + i),     a1 = _mm256_loadu_si256(S + i + 1);
        __m256i a2 = _mm256_loadu_si256(S + i + 2), a3 = _mm256_loadu_si256(S + i + 3);
        __m256i a4 = _mm256_loadu_si256(S + i + 4), a5 = _mm256_loadu_si256(S + i + 5);
        __m256i a6 = _mm256_loadu_si256(S + i + 6), a7 = _mm256_loadu_si256(S + i + 7);
        _mm256_stream_si256(D + i,     a0); _mm256_stream_si256(D + i + 1, a1);
        _mm256_stream_si256(D + i + 2, a2); _mm256_stream_si256(D + i + 3, a3);
        _mm256_stream_si256(D + i + 4, a4); _mm256_stream_si256(D + i + 5, a5);
        _mm256_stream_si256(D + i + 6, a6); _mm256_stream_si256(D + i + 7, a7);
    }
}
#endif
/* (perf-neon 10/12) SSBU_RB_FASTHASH (default 1, =0: AVX2/SSE2 mul-xor hash): 8-lane AES-NI 128-bit page hash.
 * Process-local only (never sent on the wire); every byte passes through >= 5 full AES rounds (SubBytes+ShiftRows+MixColumns)
 * before the 128-bit output, and page_hash_aesni / cp_page_nt_h_aesni / cp_page_nt_h_aesni_avx2 produce identical hashes. */
#define AES_H_INIT \
    __m128i ha0 = _mm_set_epi64x((long long)g_hk[0], (long long)h_rotl(g_hk[0], 23)); \
    __m128i ha1 = _mm_set_epi64x((long long)g_hk[1], (long long)h_rotl(g_hk[1], 23)); \
    __m128i ha2 = _mm_set_epi64x((long long)g_hk[2], (long long)h_rotl(g_hk[2], 23)); \
    __m128i ha3 = _mm_set_epi64x((long long)g_hk[3], (long long)h_rotl(g_hk[3], 23)); \
    __m128i ha4 = _mm_set_epi64x((long long)g_hk[4], (long long)h_rotl(g_hk[4], 23)); \
    __m128i ha5 = _mm_set_epi64x((long long)g_hk[5], (long long)h_rotl(g_hk[5], 23)); \
    __m128i ha6 = _mm_set_epi64x((long long)g_hk[6], (long long)h_rotl(g_hk[6], 23)); \
    __m128i ha7 = _mm_set_epi64x((long long)g_hk[7], (long long)h_rotl(g_hk[7], 23));
#define AES_H_FOLD(out) do { \
    __m128i _k0 = _mm_set_epi64x((long long)g_hk[0], (long long)g_hk[1]); \
    __m128i _k1 = _mm_set_epi64x((long long)g_hk[2], (long long)g_hk[3]); \
    __m128i _k2 = _mm_set_epi64x((long long)g_hk[4], (long long)g_hk[5]); \
    __m128i _k3 = _mm_set_epi64x((long long)g_hk[6], (long long)g_hk[7]); \
    ha0 = _mm_aesenc_si128(ha0, _k0); ha1 = _mm_aesenc_si128(ha1, _k1); \
    ha2 = _mm_aesenc_si128(ha2, _k2); ha3 = _mm_aesenc_si128(ha3, _k3); \
    ha4 = _mm_aesenc_si128(ha4, _k1); ha5 = _mm_aesenc_si128(ha5, _k2); \
    ha6 = _mm_aesenc_si128(ha6, _k3); ha7 = _mm_aesenc_si128(ha7, _k0); \
    ha0 = _mm_aesenc_si128(ha0, ha1); ha2 = _mm_aesenc_si128(ha2, ha3); \
    ha4 = _mm_aesenc_si128(ha4, ha5); ha6 = _mm_aesenc_si128(ha6, ha7); \
    ha0 = _mm_aesenc_si128(ha0, _k2); ha2 = _mm_aesenc_si128(ha2, _k3); \
    ha4 = _mm_aesenc_si128(ha4, _k0); ha6 = _mm_aesenc_si128(ha6, _k1); \
    __m128i _h0 = _mm_aesenc_si128(ha0, ha2); \
    __m128i _h1 = _mm_aesenc_si128(ha4, ha6); \
    _h0 = _mm_aesenc_si128(_h0, _k3); _h1 = _mm_aesenc_si128(_h1, _k0); \
    __m128i _h = _mm_aesenc_si128(_h0, _h1); \
    _h = _mm_aesenc_si128(_h, _k1); \
    _h = _mm_aesenc_si128(_h, _k2); \
    _mm_storeu_si128((__m128i *)(out), _h); \
} while (0)
__attribute__((target("aes"))) static void page_hash_aesni(const uint8_t *s, uint64_t out[2]) {
    const __m128i *S = (const __m128i *)s; AES_H_INIT
    for (int i = 0; i < 4096 / 16; i += 8) {
        ha0 = _mm_aesenc_si128(ha0, _mm_loadu_si128(S + i));
        ha1 = _mm_aesenc_si128(ha1, _mm_loadu_si128(S + i + 1));
        ha2 = _mm_aesenc_si128(ha2, _mm_loadu_si128(S + i + 2));
        ha3 = _mm_aesenc_si128(ha3, _mm_loadu_si128(S + i + 3));
        ha4 = _mm_aesenc_si128(ha4, _mm_loadu_si128(S + i + 4));
        ha5 = _mm_aesenc_si128(ha5, _mm_loadu_si128(S + i + 5));
        ha6 = _mm_aesenc_si128(ha6, _mm_loadu_si128(S + i + 6));
        ha7 = _mm_aesenc_si128(ha7, _mm_loadu_si128(S + i + 7));
    }
    AES_H_FOLD(out);
}
__attribute__((target("aes"))) static void cp_page_nt_h_aesni(uint8_t *d, const uint8_t *s, uint64_t out[2]) {
    __m128i *D = (__m128i *)d; const __m128i *S = (const __m128i *)s; AES_H_INIT
    for (int i = 0; i < 4096 / 16; i += 8) {
        __m128i v0 = _mm_loadu_si128(S + i),     v1 = _mm_loadu_si128(S + i + 1);
        __m128i v2 = _mm_loadu_si128(S + i + 2), v3 = _mm_loadu_si128(S + i + 3);
        __m128i v4 = _mm_loadu_si128(S + i + 4), v5 = _mm_loadu_si128(S + i + 5);
        __m128i v6 = _mm_loadu_si128(S + i + 6), v7 = _mm_loadu_si128(S + i + 7);
        _mm_stream_si128(D + i,     v0); _mm_stream_si128(D + i + 1, v1);
        _mm_stream_si128(D + i + 2, v2); _mm_stream_si128(D + i + 3, v3);
        _mm_stream_si128(D + i + 4, v4); _mm_stream_si128(D + i + 5, v5);
        _mm_stream_si128(D + i + 6, v6); _mm_stream_si128(D + i + 7, v7);
        ha0 = _mm_aesenc_si128(ha0, v0); ha1 = _mm_aesenc_si128(ha1, v1);
        ha2 = _mm_aesenc_si128(ha2, v2); ha3 = _mm_aesenc_si128(ha3, v3);
        ha4 = _mm_aesenc_si128(ha4, v4); ha5 = _mm_aesenc_si128(ha5, v5);
        ha6 = _mm_aesenc_si128(ha6, v6); ha7 = _mm_aesenc_si128(ha7, v7);
    }
    AES_H_FOLD(out);
}
#ifndef __APPLE__
__attribute__((target("avx2,aes"))) static void cp_page_nt_h_aesni_avx2(uint8_t *d, const uint8_t *s, uint64_t out[2]) {
    if (((uintptr_t)d & 31) != 0) { cp_page_nt_h_aesni(d, s, out); return; }
    __m256i *D = (__m256i *)d; const __m256i *S = (const __m256i *)s; AES_H_INIT
    for (int i = 0; i < 4096 / 32; i += 4) {
        __m256i y0 = _mm256_loadu_si256(S + i),     y1 = _mm256_loadu_si256(S + i + 1);
        __m256i y2 = _mm256_loadu_si256(S + i + 2), y3 = _mm256_loadu_si256(S + i + 3);
        _mm256_stream_si256(D + i,     y0); _mm256_stream_si256(D + i + 1, y1);
        _mm256_stream_si256(D + i + 2, y2); _mm256_stream_si256(D + i + 3, y3);
        ha0 = _mm_aesenc_si128(ha0, _mm256_castsi256_si128(y0));
        ha1 = _mm_aesenc_si128(ha1, _mm256_extracti128_si256(y0, 1));
        ha2 = _mm_aesenc_si128(ha2, _mm256_castsi256_si128(y1));
        ha3 = _mm_aesenc_si128(ha3, _mm256_extracti128_si256(y1, 1));
        ha4 = _mm_aesenc_si128(ha4, _mm256_castsi256_si128(y2));
        ha5 = _mm_aesenc_si128(ha5, _mm256_extracti128_si256(y2, 1));
        ha6 = _mm_aesenc_si128(ha6, _mm256_castsi256_si128(y3));
        ha7 = _mm_aesenc_si128(ha7, _mm256_extracti128_si256(y3, 1));
    }
    AES_H_FOLD(out);
}
#define HSTEP8(acc, d, k) do { __m256i _x = _mm256_xor_si256((d), (k)); \
    (acc) = _mm256_add_epi64((acc), _mm256_add_epi64(_mm256_mul_epu32(_x, _mm256_srli_epi64(_x, 32)), _mm256_shuffle_epi32((d), 0x4e))); } while (0)
#define H8_INIT __m256i acc[4], kv[4], ks = _mm256_set1_epi64x((long long)0x9e3779b97f4a7c15ull); \
    for (int j = 0; j < 4; j++) { acc[j] = _mm256_setzero_si256(); kv[j] = _mm256_set_epi64x((long long)g_hk[2 * j + 1], (long long)h_rotl(g_hk[2 * j + 1], 23), (long long)g_hk[2 * j], (long long)h_rotl(g_hk[2 * j], 23)); }
#define H8_BLOCK(a0, a1, a2, a3) do { HSTEP8(acc[0], a0, kv[0]); HSTEP8(acc[1], a1, kv[1]); HSTEP8(acc[2], a2, kv[2]); HSTEP8(acc[3], a3, kv[3]); \
    kv[0] = _mm256_add_epi64(kv[0], ks); kv[1] = _mm256_add_epi64(kv[1], ks); kv[2] = _mm256_add_epi64(kv[2], ks); kv[3] = _mm256_add_epi64(kv[3], ks); } while (0)
__attribute__((target("avx2"))) static void h8_fold(const __m256i *acc, uint64_t out[2]) {
    __m128i a[8]; for (int j = 0; j < 4; j++) { a[2 * j] = _mm256_castsi256_si128(acc[j]); a[2 * j + 1] = _mm256_extracti128_si256(acc[j], 1); }
    h_fold(a, out);
}
__attribute__((target("avx2"))) static void page_hash_avx2(const uint8_t *s, uint64_t out[2]) {
    const __m256i *S = (const __m256i *)s; H8_INIT
    for (int i = 0; i < 4096 / 32; i += 4) {
        __m256i a0 = _mm256_loadu_si256(S + i), a1 = _mm256_loadu_si256(S + i + 1), a2 = _mm256_loadu_si256(S + i + 2), a3 = _mm256_loadu_si256(S + i + 3);
        H8_BLOCK(a0, a1, a2, a3);
    }
    h8_fold(acc, out);
}
__attribute__((target("avx2"))) static void cp_page_nt_h_avx2(uint8_t *d, const uint8_t *s, uint64_t out[2]) {
    __m256i *D = (__m256i *)d; const __m256i *S = (const __m256i *)s; H8_INIT
    for (int i = 0; i < 4096 / 32; i += 4) {
        __m256i a0 = _mm256_loadu_si256(S + i), a1 = _mm256_loadu_si256(S + i + 1), a2 = _mm256_loadu_si256(S + i + 2), a3 = _mm256_loadu_si256(S + i + 3);
        _mm256_stream_si256(D + i, a0); _mm256_stream_si256(D + i + 1, a1); _mm256_stream_si256(D + i + 2, a2); _mm256_stream_si256(D + i + 3, a3);
        H8_BLOCK(a0, a1, a2, a3);
    }
    h8_fold(acc, out);
}
#endif
static void (*g_ph)(const uint8_t *, uint64_t *) = page_hash;
static void (*g_cph_cp)(uint8_t *, const uint8_t *, uint64_t *) = cp_page_nt_h;
static int g_cph_avx2, g_cph_aesni, g_cpu_avx2, g_cpu_aes, g_cpu_simd_probed;
#ifdef __APPLE__                                        /* (every Apple silicon has the AES instructions) */
static void cpu_simd_probe(void) { g_cpu_aes = 1; }
static int cph_strong(void) {
    const char *e = getenv("SSBU_RB_FASTHASH");
    return !(e && e[0] == '0');
}
static void cph_pick(void) {
    const char *e = getenv("SSBU_RB_FASTHASH");
    cpu_simd_probe();
    if (!(e && e[0] == '0')) { g_ph = page_hash_aesni; g_cph_cp = cp_page_nt_h_aesni; g_cph_aesni = 1; }
}
#else
__attribute__((target("xsave"))) static void cpu_simd_probe(void) {
    if (g_cpu_simd_probed) return;
    g_cpu_simd_probed = 1;
#ifndef _WIN32
    __builtin_cpu_init(); g_cpu_aes = __builtin_cpu_supports("aes") != 0; g_cpu_avx2 = __builtin_cpu_supports("avx2") != 0;      /* (the system's part, YMM saved, is in the answer) */
#else
    int r[4]; __cpuid(r, 0); int maxleaf = r[0]; if (maxleaf < 1) return;
    __cpuid(r, 1);
    if (r[2] & (1 << 25)) g_cpu_aes = 1;                                         /* AES-NI */
    if (maxleaf >= 7 && (r[2] & (1 << 27)) && (r[2] & (1 << 28))) {              /* OSXSAVE, AVX */
        unsigned long long x = _xgetbv(0);
        if ((x & 6) == 6) {                                                      /* the OS saves YMM */
            __cpuidex(r, 7, 0);
            if (r[1] & (1 << 5)) g_cpu_avx2 = 1;                                 /* AVX2 */
        }
    }
#endif
    { const char *e = getenv("SSBU_RB_NT_AVX2"); if (g_cpu_avx2 && !(e && e[0] == '0')) g_cp_nt_fn = cp_page_nt_avx2; }
}
static int cph_strong(void) {                             /* 1 = cph_pick takes the AES hash */
    cpu_simd_probe();
    const char *e = getenv("SSBU_RB_LOADHASH_AVX2"), *fh = getenv("SSBU_RB_FASTHASH");
    return g_cpu_aes && !(e && e[0] == '0') && !(fh && fh[0] == '0');
}
static void cph_pick(void) {                              /* once, before the first capture */
    int strong = cph_strong();
    const char *e = getenv("SSBU_RB_LOADHASH_AVX2");
    if (e && e[0] == '0') return;
    if (strong) {
        g_ph = page_hash_aesni;
        g_cph_cp = g_cpu_avx2 ? cp_page_nt_h_aesni_avx2 : cp_page_nt_h_aesni;
        g_cph_aesni = 1; g_cph_avx2 = g_cpu_avx2;
        return;
    }
    if (!g_cpu_avx2) return;
    g_ph = page_hash_avx2; g_cph_cp = cp_page_nt_h_avx2; g_cph_avx2 = 1;
}
#endif
static inline long long cph_index(const uint8_t *p) {    /* a pool buffer's index (its hash slot), -1 = not a pool buffer */
    if (!g_cph || p < g_cph_pool) return -1;
    size_t o = (size_t)(p - g_cph_pool) / PG; return o < g_cph_n ? (long long)o : -1;
}
/* (rb-ms) SSBU_RB_LOADHASH bit 2: a capture does not keep a page that hashes as its newest value (written, but with the same bytes):
 * the helper flags its new buffer (g_cph_same) instead of copying, the ring then gives the buffer back and drops its undo entry
 * (r1_ring.c rg_cap_dedup). g_cj_prev[i]: the hash slot of job i's newest value (-1: none), set by cp_add_prev. */
static uint8_t *g_cph_same; static long long *g_cj_prev; static size_t g_cj_prevcap; static int g_cph_dedup;
static volatile long long g_cph_same_n[9];
static void cp_add_prev(uint8_t *d, const uint8_t *s, long long prev) {
    cp_add(d, s);
    if (g_cj_prevcap < g_cjcap) { long long *n = realloc(g_cj_prev, g_cjcap * sizeof *n); if (!n) { g_cph_dedup = 0; return; } g_cj_prev = n; g_cj_prevcap = g_cjcap; }
    g_cj_prev[g_ncj - 1] = prev;
}
/* (round 9, option) SSBU_RB_CAPPF=<d>: a capture's copy + hash prefetches the whole source page of the job d places ahead (the pages
 * are the game's, written in the frame: in other cores' L2 / the L3 / DRAM; the hardware prefetcher stops at each 4 KB page) */
static int g_cap_pf = -1;
static int g_rb_pf_on = -1, g_rb_pf2_on = -1;
static int rb_pf_on(void) { if (g_rb_pf_on < 0) { const char *e = getenv("SSBU_RB_PF"); g_rb_pf_on = !(e && e[0] == '0'); } return g_rb_pf_on; }
/* (perf-neon 10/12) SSBU_RB_PF2 (default 1, =0: exact Round 3A prefetch/sfence):
 * - Load: prefetch ONLY ps on non-hashed NT-copied pages (no DRAM RFO on pd), and ONLY pd+g_cph on hashed pages (90% skip ps).
 * - Capture: 4-line source + prev-hash prefetch when SSBU_RB_CAPPF==0.
 * - Single _mm_sfence() per helper at end of CPSTEAL loop instead of once per 32-page chunk. */
static int rb_pf2_on(void) { if (g_rb_pf2_on < 0) { const char *e = getenv("SSBU_RB_PF2"); g_rb_pf2_on = !(e && e[0] == '0'); } return g_rb_pf2_on; }
static void cp_part_hash(size_t a, size_t b, int k, int do_sfence) {
    int pf2 = rb_pf2_on();
    if (g_cp_hmode == 1) {                                  /* capture: copy + hash (destination = pool buffer) */
        long long same = 0;
        if (g_cap_pf < 0) { const char *e = getenv("SSBU_RB_CAPPF"); g_cap_pf = e ? atoi(e) : 0; if (g_cap_pf < 0 || g_cap_pf > 8) g_cap_pf = 0; }
        for (size_t i = a; i < b; i++) {
            if (g_cap_pf && i + (size_t)g_cap_pf < b) { const char *q = (const char *)g_cj[i + (size_t)g_cap_pf].s; for (int o = 0; o < PG; o += 64) _mm_prefetch(q + o, _MM_HINT_T0); }
            else if (pf2 && i + 1 < b) {
                const char *ps = (const char *)g_cj[i + 1].s;
                _mm_prefetch(ps, _MM_HINT_T0); _mm_prefetch(ps + 64, _MM_HINT_T0); _mm_prefetch(ps + 128, _MM_HINT_T0); _mm_prefetch(ps + 192, _MM_HINT_T0);
                if (g_cph_dedup) {
                    long long npv = g_cj_prev[i + 1];
                    if (npv >= 0) { _mm_prefetch((const char *)&g_cph_ok[npv], _MM_HINT_T0); _mm_prefetch((const char *)&g_cph[2 * npv], _MM_HINT_T0); }
                }
            }
            long long x = cph_index(g_cj[i].d); uint64_t h[2];
            long long pv = g_cph_dedup && x >= 0 ? g_cj_prev[i] : -1;
            if (pv >= 0 && g_cph_ok[pv]) {
                g_ph(g_cj[i].s, h);
                if (h[0] == g_cph[2 * pv] && h[1] == g_cph[2 * pv + 1]) { g_cph_same[x] = 1; same++; continue; }
                if (g_cp_nt) cp_page_nt(g_cj[i].d, g_cj[i].s); else memcpy(g_cj[i].d, g_cj[i].s, PG);
            }
            else if (g_cp_nt) g_cph_cp(g_cj[i].d, g_cj[i].s, h); else { memcpy(g_cj[i].d, g_cj[i].s, PG); g_ph(g_cj[i].s, h); }
            if (x >= 0) { g_cph[2 * x] = h[0]; g_cph[2 * x + 1] = h[1]; g_cph_ok[x] = 1; if (g_cph_dedup) g_cph_same[x] = 0; }
        }
        g_cph_same_n[k < 9 ? k : 8] += same;
        if (g_cp_nt && do_sfence) _mm_sfence();
        return;
    }
    int pf = rb_pf_on();
    long long sk = 0, ck = 0, l = 0, w = 0;                 /* load: source = pool buffer with a hash -> skip when the page hashes the same */
    for (size_t i = a; i < b; i++) {
        if (pf && i + 1 < b) {
            if (pf2) {
                int ntry = (g_cp_hmode != 3) || (i + 1 < g_cj_trycap && g_cj_try[i + 1]);
                if (ntry) {
                    const char *pd = (const char *)g_cj[i + 1].d;
                    _mm_prefetch(pd, _MM_HINT_T0); _mm_prefetch(pd + 64, _MM_HINT_T0); _mm_prefetch(pd + 128, _MM_HINT_T0); _mm_prefetch(pd + 192, _MM_HINT_T0);
                    long long nx = cph_index(g_cj[i + 1].s);
                    if (nx >= 0) { _mm_prefetch((const char *)&g_cph_ok[nx], _MM_HINT_T0); _mm_prefetch((const char *)&g_cph[2 * nx], _MM_HINT_T0); }
                } else {
                    const char *ps = (const char *)g_cj[i + 1].s;
                    _mm_prefetch(ps, _MM_HINT_T0); _mm_prefetch(ps + 64, _MM_HINT_T0); _mm_prefetch(ps + 128, _MM_HINT_T0); _mm_prefetch(ps + 192, _MM_HINT_T0);
                }
            } else {
                const char *ps = (const char *)g_cj[i + 1].s;
                const char *pd = (const char *)g_cj[i + 1].d;
                _mm_prefetch(ps, _MM_HINT_T0); _mm_prefetch(ps + 64, _MM_HINT_T0); _mm_prefetch(ps + 128, _MM_HINT_T0); _mm_prefetch(ps + 192, _MM_HINT_T0);
                _mm_prefetch(pd, _MM_HINT_T0); _mm_prefetch(pd + 64, _MM_HINT_T0);
                long long nx = cph_index(g_cj[i + 1].s);
                if (nx >= 0) { _mm_prefetch((const char *)&g_cph_ok[nx], _MM_HINT_T0); _mm_prefetch((const char *)&g_cph[2 * nx], _MM_HINT_T0); }
            }
        }
        if (g_cp_lmask && i < g_cj_lkcap && g_cj_lk[i]) { uint64_t m = rg_ln_job(g_cj[i].d, k); if (m) { CP_SN5(i); cp_page_lmask(g_cj[i].d, g_cj[i].s, m, g_cp_nt); continue; } }
        else if (CP_LM(i)) { if (g_cp_lskip) continue; CP_SN5(i); cp_page_lmask(g_cj[i].d, g_cj[i].s, g_cj_lmask[i], g_cp_nt); continue; }      /* (round 10) the lines written since the last load */
        long long x = cph_index(g_cj[i].s);
        if (x >= 0 && g_cph_ok[x] && (g_cp_hmode != 3 || (i < g_cj_trycap && g_cj_try[i]))) { uint64_t h[2]; g_ph(g_cj[i].d, h); ck++;
            if (h[0] == g_cph[2 * x] && h[1] == g_cph[2 * x + 1]) { sk++; continue; } }
        CP_SN5(i);
        if (g_cp_cond == 2) { long long n = cp_page_lines(g_cj[i].d, g_cj[i].s); l += n; w += n != 0; }
        else if (g_cp_nt) cp_page_nt(g_cj[i].d, g_cj[i].s);
        else memcpy(g_cj[i].d, g_cj[i].s, PG);
    }
    if (g_cp_nt && do_sfence) _mm_sfence();
    g_cph_skip[k < 9 ? k : 8] += sk; g_cph_chk[k < 9 ? k : 8] += ck;
    if (g_cp_cond == 2) { g_cp_wrote[k < 9 ? k : 8] += w; g_cp_lines[k < 9 ? k : 8] += l; }
}
/* (perf-neon 10/12) SSBU_RB_CPSTEAL (default 1, =0: static 3-way split): dynamic 32-page work-stealing across helpers on loads (mw==0). */
static int g_cp_steal_on = -1;
static volatile LONG g_cp_next_job;
static void cp_range(size_t a, size_t b, int k);
static void cp_part(int k) {
    if (g_cp_steal_on < 0) { const char *e = getenv("SSBU_RB_CPSTEAL"); g_cp_steal_on = !(e && e[0] == '0'); }
    if (g_cp_steal_on && g_cp_mw == 0.0 && g_ncp > 0 && g_ncj >= 128 && !g_cp_cmp && g_cp_hmode != 1 && !g_cp_lmask && g_cp_cond == 0) {
        if (k == 0) return;
        int pf2 = rb_pf2_on();
        for (;;) {
            LONG c = InterlockedExchangeAdd(&g_cp_next_job, 32);
            if (c >= (LONG)g_ncj) break;
            size_t e = (size_t)c + 32 < g_ncj ? (size_t)c + 32 : g_ncj;
            if (g_cp_hmode) cp_part_hash((size_t)c, e, k, !pf2);
            else if (g_cp_nt) { for (size_t i = (size_t)c; i < e; i++) { CP_SN5(i); cp_page_nt(g_cj[i].d, g_cj[i].s); } }
            else { for (size_t i = (size_t)c; i < e; i++) { CP_SN5(i); memcpy(g_cj[i].d, g_cj[i].s, PG); } }
        }
        if (g_cp_nt && (!g_cp_hmode || pf2)) _mm_sfence();
        return;
    }
    size_t a, b;
    if (g_cp_mw == 1.0) { a = g_ncj * (size_t)k / (size_t)(g_ncp + 1); b = g_ncj * (size_t)(k + 1) / (size_t)(g_ncp + 1); }
    else { double W = g_cp_mw + g_ncp; a = k == 0 ? 0 : (size_t)((double)g_ncj * (g_cp_mw + k - 1) / W); b = k >= g_ncp ? g_ncj : (size_t)((double)g_ncj * (g_cp_mw + k) / W); }
    cp_range(a, b, k);
}
static void cp_range(size_t a, size_t b, int k) {          /* the queued pages [a, b) */
    if (g_cp_hmode && !g_cp_cmp) { cp_part_hash(a, b, k, 1); return; }
    if (g_cp_cmp) { for (size_t i = a; i < b; i++) g_cp_cmp[i] = memcmp(g_cj[i].d, g_cj[i].s, PG) != 0; }
    else if (g_cp_cond == 2) { long long w = 0, l = 0; for (size_t i = a; i < b; i++) { long long n = cp_page_lines(g_cj[i].d, g_cj[i].s); l += n; w += n != 0; } g_cp_wrote[k < 9 ? k : 8] += w; g_cp_lines[k < 9 ? k : 8] += l; }
    else if (g_cp_cond) { long long w = 0; for (size_t i = a; i < b; i++) if (memcmp(g_cj[i].d, g_cj[i].s, PG)) { memcpy(g_cj[i].d, g_cj[i].s, PG); w++; } g_cp_wrote[k < 9 ? k : 8] += w; }
    else if (g_cp_nt) { for (size_t i = a; i < b; i++) { CP_SN5(i);
        if (g_cp_lmask && i < g_cj_lkcap && g_cj_lk[i]) { uint64_t m = rg_ln_job(g_cj[i].d, k); if (m) { cp_page_lmask(g_cj[i].d, g_cj[i].s, m, 1); continue; } cp_page_nt(g_cj[i].d, g_cj[i].s); continue; }
        if (CP_LM(i)) { if (!g_cp_lskip) cp_page_lmask(g_cj[i].d, g_cj[i].s, g_cj_lmask[i], 1); } else cp_page_nt(g_cj[i].d, g_cj[i].s); } _mm_sfence(); }
    else for (size_t i = a; i < b; i++) { CP_SN5(i);
        if (g_cp_lmask && i < g_cj_lkcap && g_cj_lk[i]) { uint64_t m = rg_ln_job(g_cj[i].d, k); if (m) { cp_page_lmask(g_cj[i].d, g_cj[i].s, m, 0); continue; } memcpy(g_cj[i].d, g_cj[i].s, PG); continue; }
        if (CP_LM(i)) { if (!g_cp_lskip) cp_page_lmask(g_cj[i].d, g_cj[i].s, g_cj_lmask[i], 0); } else memcpy(g_cj[i].d, g_cj[i].s, PG); } }
static volatile LONG g_cp_left; static int g_cp_chain, g_cp_chain_on = -1;
/* (perf-neon 10/12) SSBU_RB_HOTCP (default 1, =0: chained SetEvent every phase): keeps copy helpers spinning on a per-helper
 * atomic generation counter ONLY during the ~0.9 ms active capture/load window (g_cp_hot==1), waking all helpers simultaneously
 * in ~100 ns with zero kernel syscalls across phases 2-4; sleeps in WaitForSingleObject immediately when g_cp_hot==0. */
static int g_cp_hot_on = -1;
static volatile LONG g_cp_hot;
static struct { volatile LONG gen, asleep; char pad[56]; } g_cp_s[8];
static void cp_hot_begin(void) { if (g_cp_hot_on > 0) InterlockedExchange(&g_cp_hot, 1); }
static void cp_hot_end(void) { if (g_cp_hot_on > 0) InterlockedExchange(&g_cp_hot, 0); }
static void cp_kick_helpers(int n) {
    for (int k = 0; k < n; k++) {
        InterlockedIncrement(&g_cp_s[k].gen);
        if (g_cp_s[k].asleep) SetEvent(g_cp_go[k]);
    }
}
static void (*volatile g_cp_task)(int k);             /* (rb-8ms) set: the helpers run g_cp_task(k) instead of their share of the copy (cp_par) */
static void cp_work(int k) { void (*f)(int) = g_cp_task; if (f) f(k); else cp_part(k); }
#ifndef _WIN32
/* macOS: the work in units that main and the helpers take one at a time; main waits for the units, not for the helpers. No thread
 * can be tied to a core here, so a helper that wakes late (its fast core taken by another thread) must not hold main up: its share
 * is done by whoever is there. g_cpb_w: batch << 40 | units << 20 | the next unit. */
#define CPB_CHUNK 32
static _Alignas(128) volatile uint64_t g_cpb_w; static _Alignas(128) volatile LONG g_cpb_left; static uint64_t g_cpb_batch;
static void cpb_help(int k) {
    for (;;) {
        uint64_t v = __atomic_load_n(&g_cpb_w, __ATOMIC_ACQUIRE); uint32_t n = v >> 20 & 0xfffff, u = v & 0xfffff;
        if (u >= n) return;
        if (!__atomic_compare_exchange_n(&g_cpb_w, &v, v + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) continue;
        void (*f)(int) = g_cp_task;                      /* (the batch cannot end before this unit does) */
        if (f) f((int)u); else { size_t a = (size_t)u * CPB_CHUNK, b = a + CPB_CHUNK; cp_range(a, b < g_ncj ? b : g_ncj, k); }
        InterlockedDecrement(&g_cpb_left);
    }
}
static void cpb_run(size_t units, int helpers) {
    g_cpb_left = (LONG)units;
    __atomic_store_n(&g_cpb_w, ++g_cpb_batch << 40 | (uint64_t)units << 20, __ATOMIC_SEQ_CST);
    cp_kick_helpers(helpers);
    cpb_help(0);
    for (int spins = 0; g_cpb_left > 0; spins++) { YieldProcessor(); if ((spins & 1023) == 1023) SwitchToThread(); }
}
#endif
static DWORD WINAPI cp_thread(void *p) {
    int k = (int)(intptr_t)p;
    LONG my_gen = 0;
#ifdef __APPLE__
    if (k < 3) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);      /* main waits for these inside a tick: the fast cores, as main itself (boot.c) */
#endif
    for (;;) {
        if (g_cp_hot_on > 0) {
            LONG g = g_cp_s[k].gen;
            if (g == my_gen) {
                int spins = 0;
                while (g_cp_hot && (g = g_cp_s[k].gen) == my_gen) {
                    YieldProcessor();
                    if (++spins >= 200000) break;
                }
            }
            if (g == my_gen) {
                InterlockedExchange(&g_cp_s[k].asleep, 1);
                g = g_cp_s[k].gen;
                if (g == my_gen) {
                    WaitForSingleObject(g_cp_go[k], INFINITE);
                    g = g_cp_s[k].gen;
                }
                InterlockedExchange(&g_cp_s[k].asleep, 0);
                if (g == my_gen) continue;
            }
            my_gen = g;
#ifndef _WIN32
            cpb_help(k + 1); continue;
#endif
            if (g_cp_chain) { cp_work(k + 1); InterlockedDecrement(&g_cp_left); }
            else { cp_work(k + 1); SetEvent(g_cp_done[k]); }
            continue;
        }
        WaitForSingleObject(g_cp_go[k], INFINITE);
        if (g_cp_chain) { if (k + 1 < g_ncp) SetEvent(g_cp_go[k + 1]); cp_work(k + 1); InterlockedDecrement(&g_cp_left); }
        else { cp_work(k + 1); SetEvent(g_cp_done[k]); }
    }
    return 0;
}
static void cp_init(void) {
    if (g_ncp >= 0) return;
    cpu_simd_probe();
    if (g_cp_hot_on < 0) { const char *eh = getenv("SSBU_RB_HOTCP"); g_cp_hot_on = !(eh && eh[0] == '0'); }
#ifndef _WIN32
    g_cp_hot_on = 1;                                     /* (cpb_help: the helpers wait only this way) */
#endif
    const char *e = getenv("SSBU_RUNAHEAD_COPY_THREADS"); g_ncp = e ? atoi(e) : rgs_wanted() ? 3 : 2;      /* (R2 round 3: the ring, 6; Arena loop bench b4c3: 3 as fast, p99 rollback tick 49 -> 37 ms, less CPU) */ if (g_ncp > 8) g_ncp = 8; if (g_ncp < 0) g_ncp = 0;
    SYSTEM_INFO si; GetSystemInfo(&si); if (g_ncp > (int)si.dwNumberOfProcessors - 2) g_ncp = (int)si.dwNumberOfProcessors > 2 ? (int)si.dwNumberOfProcessors - 2 : 0;
    { const char *b = getenv("SSBU_R1_BIG_THREADS"); g_ncp_big = b ? atoi(b) : (int)si.dwNumberOfProcessors - 2;
      if (g_ncp_big > 8) g_ncp_big = 8; if (g_ncp_big > (int)si.dwNumberOfProcessors - 2) g_ncp_big = (int)si.dwNumberOfProcessors > 2 ? (int)si.dwNumberOfProcessors - 2 : 0;
      if (g_ncp_big < 0) g_ncp_big = 0; if (!b && g_ncp_big < g_ncp) g_ncp_big = g_ncp; }
    for (int k = 0; k < (g_ncp_big > g_ncp ? g_ncp_big : g_ncp); k++) { g_cp_go[k] = CreateEventA(NULL, FALSE, FALSE, NULL); g_cp_done[k] = CreateEventA(NULL, FALSE, FALSE, NULL); HANDLE t = CreateThread(NULL, 0, cp_thread, (void *)(intptr_t)k, 0, NULL); SetThreadPriority(t, THREAD_PRIORITY_HIGHEST); g_cp_h[k] = t; }
}
TT_DEFV(cp_run, (void), (), 11)
static void cp_run_tt(void) {                            /* every queued page, then the queue is empty */
    if (g_cp_chain_on < 0) { const char *e = getenv("SSBU_RB_CPCHAIN"); g_cp_chain_on = !(e && e[0] == '0'); }
#ifndef _WIN32
    if (g_ncp > 0 && g_ncj >= 64 && g_ncj <= (size_t)CPB_CHUNK * 0xfffff) { g_cp_task = NULL; cpb_run((g_ncj + CPB_CHUNK - 1) / CPB_CHUNK, g_ncp); g_ncj = 0; return; }
#endif
    g_cp_next_job = 0;
    if (g_ncp > 0 && g_ncj >= 64 && g_cp_chain_on && g_ncp <= 3) {      /* (rollback 8 ms) one kernel wake here, the helpers wake each other; main waits by spinning (they end within ~100 us of it) */
        g_cp_chain = 1; g_cp_left = g_ncp;
        if (g_cp_hot_on > 0) cp_kick_helpers(g_ncp); else SetEvent(g_cp_go[0]);
        cp_part(0);
        for (int spins = 0; g_cp_left > 0; spins++) { YieldProcessor(); if ((spins & 1023) == 1023) SwitchToThread(); }
        g_cp_chain = 0;
    }
    else if (g_ncp > 0 && g_ncj >= 64) {
        if (g_cp_hot_on > 0) cp_kick_helpers(g_ncp); else for (int k = 0; k < g_ncp; k++) SetEvent(g_cp_go[k]);
        cp_part(0); WaitForMultipleObjects((DWORD)g_ncp, g_cp_done, TRUE, INFINITE);
    }
    else { int keep = g_ncp; g_ncp = 0; cp_part(0); g_ncp = keep; }
    g_ncj = 0;
}
/* (0.2.11) the whole-memory passes (first save, shadow fill, ring rebase): every helper the CPU allows, a plain copy (or what the
 * caller set: g_cp_cmp / g_cp_cond) whatever the ring's capture settings are */
/* (rb-8ms) fn(0) on main and fn(1 .. g_ncp) on the copy helpers (woken as for a copy); returns when all are done. 0 = no helpers. */
/* (rb-8ms 13/11, SSBU_RB_LOADPIPE) the queued jobs started on the helpers only, main goes on (cp_wait_async takes them back). Only when
 * main's share is empty (g_cp_mw == 0: the loads with COPYCCX) and the helpers wake each other (chain, <= 3 helpers). While they run,
 * nothing may be queued (cp_add) and cp_par refuses (its callers then do their work on main). 1 = started. */
static volatile int g_cp_async;
static int cp_start_async(void) {
#ifndef _WIN32
    return 0;                                            /* (only for a second L3) */
#endif
    if (g_cp_chain_on < 0) { const char *e = getenv("SSBU_RB_CPCHAIN"); g_cp_chain_on = !(e && e[0] == '0'); }
    if (g_ncp <= 0 || g_ncp > 3 || !g_cp_chain_on || g_cp_mw != 0.0 || g_ncj < 64 || g_cp_async) return 0;
    g_cp_next_job = 0;
    g_cp_task = NULL; g_cp_chain = 1; g_cp_left = g_ncp; g_cp_async = 1;
    if (g_cp_hot_on > 0) cp_kick_helpers(g_ncp); else SetEvent(g_cp_go[0]);
    return 1;
}
static void cp_wait_async(void) {
    if (!g_cp_async) return;
    for (int spins = 0; g_cp_left > 0; spins++) { YieldProcessor(); if ((spins & 1023) == 1023) SwitchToThread(); }
    g_cp_chain = 0; g_cp_async = 0; g_ncj = 0;
}
static int cp_par(void (*fn)(int k)) {
    if (g_ncp <= 0 || g_cp_async) return 0;
    g_cp_task = fn;
#ifndef _WIN32
    cpb_run((size_t)g_ncp + 1, g_ncp); g_cp_task = NULL; return 1;
#endif
    if (g_cp_chain_on < 0) { const char *e = getenv("SSBU_RB_CPCHAIN"); g_cp_chain_on = !(e && e[0] == '0'); }
    if (g_cp_chain_on && g_ncp <= 3) {
        g_cp_chain = 1; g_cp_left = g_ncp;
        if (g_cp_hot_on > 0) cp_kick_helpers(g_ncp); else SetEvent(g_cp_go[0]);
        fn(0);
        for (int spins = 0; g_cp_left > 0; spins++) { YieldProcessor(); if ((spins & 1023) == 1023) SwitchToThread(); }
        g_cp_chain = 0;
    } else {
        if (g_cp_hot_on > 0) cp_kick_helpers(g_ncp); else for (int k = 0; k < g_ncp; k++) SetEvent(g_cp_go[k]);
        fn(0); WaitForMultipleObjects((DWORD)g_ncp, g_cp_done, TRUE, INFINITE);
    }
    g_cp_task = NULL;
    return 1;
}
/* (rb-8ms, option) SSBU_RB_LHMAIN=1 (with SSBU_RB_LOADHASH=1 and the loads on the other L3, COPYCCX): MAIN hashes the game's pages of
 * a load (they are in its own caches: written in the passes just thrown away) and the helpers on the other L3 copy only the pages
 * whose hash differs from the value loaded (~40%), in chunks of 8 behind main (g_lh_done). The pages that already hold the value
 * (~60%) are not written: they stay in main's caches for the re-run passes (an NT store from the other L3 took every loaded line out
 * of them), and the copy is ~40% of the bytes. When main has hashed everything it copies too. The helpers do not read the game's
 * pages (LOADCMP=2 / LOADHASH from the other L3: shared lines that main's next write has to take back, load +0.27). */
static uint8_t *g_lh_skip; static size_t g_lh_cap; static volatile LONG g_lh_done, g_lh_next; static volatile long long g_lh_hash_ms_x1000;
static void cp_lh_copy(void) {
    LONG n = (LONG)g_ncj;
    for (;;) {
        LONG c = InterlockedExchangeAdd(&g_lh_next, 8); if (c >= n) break;
        LONG e = c + 8 < n ? c + 8 : n;
        while (g_lh_done < e) YieldProcessor();
        for (LONG i = c; i < e; i++) if (!g_lh_skip[i]) cp_page_nt(g_cj[i].d, g_cj[i].s);
    }
    _mm_sfence();
}
static void cp_lh_task(int k) {
    if (k) { cp_lh_copy(); return; }
    LONG n = (LONG)g_ncj; long long sk = 0, ck = 0; double t0 = now_ms();
    for (LONG i = 0; i < n; i++) {
        long long x = cph_index(g_cj[i].s); uint8_t s = 0;
        if (x >= 0 && g_cph_ok[x]) { uint64_t h[2]; g_ph(g_cj[i].d, h); ck++; if (h[0] == g_cph[2 * x] && h[1] == g_cph[2 * x + 1]) { s = 1; sk++; } }
        g_lh_skip[i] = s;
        if ((i & 7) == 7) { _ReadWriteBarrier(); InterlockedExchange(&g_lh_done, i + 1); }
    }
    InterlockedExchange(&g_lh_done, n);
    g_lh_hash_ms_x1000 += (long long)((now_ms() - t0) * 1000.0);
    g_cph_skip[0] += sk; g_cph_chk[0] += ck;
    cp_lh_copy();
}
static int cp_run_lh(void) {                          /* 1 = done (the queue is empty), 0 = not this way */
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_LHMAIN"); on = e && atoi(e) > 0; }
    if (!on || g_cp_hmode != 2 || g_ncp <= 0 || g_ncj < 64 || g_cp_cond) return 0;
    if (g_lh_cap < g_ncj) { uint8_t *b = realloc(g_lh_skip, g_ncj + 4096); if (!b) return 0; g_lh_skip = b; g_lh_cap = g_ncj + 4096; }
    g_lh_done = 0; g_lh_next = 0;
    if (!cp_par(cp_lh_task)) return 0;
    g_ncj = 0; return 1;
}
static void cp_run_big(void) {
    cp_init();
    int keep = g_ncp, nt = g_cp_nt; g_ncp = g_ncp_big; g_cp_nt = 0;
    cp_run();
    g_ncp = keep; g_cp_nt = nt;
}
static void cp_cmp_big(uint8_t *res) { g_cp_cmp = res; cp_run_big(); g_cp_cmp = NULL; }
static void cp_reserve(size_t n) { if (g_cjcap < n) { CopyJob *nj = realloc(g_cj, n * sizeof *g_cj); if (nj) { g_cj = nj; g_cjcap = n; } } }
static void cp_clear(void) { g_ncj = 0; }
static int g_cp_defer;                                /* mark_sweep queues its copies (run-ahead) instead of doing them */
static size_t mark_sweep(int dir) {
    size_t n = 0;
    if (g_blocks) bt_fold();
    if (dir && g_lines && !g_ln_off) { g_ln_off = 1; LOG("r1: MARK: a restore from the shadow: line loads (SSBU_RB_LINES) off for this process\n"); }
    if (g_full_sweep < 0) g_full_sweep = getenv("SSBU_R1_FULL_SWEEP") != NULL;
    if (!g_blk1 && !g_full_sweep && g_win1) blk1_init();
    if (g_blk1 && g_blk1_dirty) blk1_rebuild();
    for (int w = 0; w < 2; w++) {
        uint8_t *map = w ? *pm2 : *pm1; size_t np = (size_t)((w ? WN2 : g_wn1) >> 12);
        uint8_t *mem = w ? (uint8_t *)(uintptr_t)WIN2 : g_win1, *sh = w ? g_sh2 : g_sh1, *cm = w ? g_sh2c : g_sh1c;
        uint64_t *q = (uint64_t *)map;
        uint8_t *hm = g_lines ? (w ? g_m2h : g_m1h) : map; uint64_t *qh = (uint64_t *)hm;      /* (round 10) the other writers' marks */
        uint32_t *bl = !g_blk1 ? NULL : w ? g_blk2_list : g_blk1_list;
        size_t nq = !bl ? np / 8 : (w ? g_blk2_n : g_blk1_n) * 8;
        for (size_t qi = 0; qi < nq; qi++) {
            size_t i = !bl ? qi : (size_t)bl[qi >> 3] * 8 + (qi & 7);
            if (!q[i] && !qh[i]) continue;
            for (size_t j = i * 8; j < i * 8 + 8; j++) {
                if (!map[j] && !hm[j]) continue;
                map[j] = 0; hm[j] = 0;
                if (g_audio_free && is_async(mem + j * PG)) continue;
                if (w ? g_ns2[j] : g_ns1[j]) continue;          /* not simulation */     /* audio's pages: not rolled back */
                if (!dir) { if (!w && g_dc[j]) continue; sh_commit(sh + j * PG, cm, j); if (g_cp_defer) cp_add(sh + j * PG, mem + j * PG); else memcpy(sh + j * PG, mem + j * PG, PG); }
                else if (cm[j]) {
                    if (!w && g_dc[j]) { VirtualAlloc(mem + j * PG, PG, MEM_COMMIT, PAGE_READWRITE); g_dc[j] = 0; }
                    if (g_cp_defer) cp_add(mem + j * PG, sh + j * PG); else memcpy(mem + j * PG, sh + j * PG, PG);
                }
                n++;
            }
        }
    }
    return n;
}
static void mark_save(Ctx *c) {
    if (g_mcheck) {                                     /* the full snapshot of the check is taken INSIDE the same hold (round 4) */
        collect(c);
        for (int i = 0; i < g_nr; i++) g_r[i].s = rs_alloc(g_r[i].n);
    }
    double t0 = now_ms();
    park(0);
    double t1 = now_ms();
    if (g_cycle < 6) slow_report("at the save");
    size_t n = mark_sweep(0);
    double t2 = now_ms();
    if (g_mcheck) for (int i = 0; i < g_nr; i++) memcpy(g_r[i].s, g_r[i].a, g_r[i].n);
    for (int i = 0; i < g_nx; i++) memcpy(g_x[i].b, g_x[i].a, g_x[i].n);
    /* (the catch table is one of the extras) */
    fibers_save(); tls_save(&g_tls_sv);
    if (g_prot > 0) prot_all(1);                        /* debug: first writes fault from here on */
    unpark();
    g_mctx = *c;
    double t3 = now_ms();
    if (g_nms < 4096) { g_ms_s[g_nms] = t3 - t1; g_ms_scan[g_nms] = t2 - t1; g_pg_s[g_nms] = n; g_nms++; }
    LOG("r1: cycle %d SAVE at fight frame %lld (marks): %zu pages, %.3f ms (+ %.3f ms holding the threads)\n", g_cycle, g_ff, n, t3 - t1, t1 - t0);
}
static void mark_check(void) {                         /* threads still held */
    size_t miss = 0; int shown = 0;
    for (int i = 0; i < g_nr; i++) {
        Rng *r = &g_r[i];
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(r->a, &m, sizeof m) || m.State != MEM_COMMIT || (uint8_t *)m.BaseAddress + m.RegionSize < r->a + r->n) continue;
        for (size_t p = 0; p < r->n / PG; p++)
            if (!(r->async && r->async[p]) && !(g_audio_free && is_async(r->a + p * PG)) && !is_nosim(r->a + p * PG) && memcmp(r->a + p * PG, r->s + p * PG, PG)) {
                miss++;
                { uint8_t *mp; size_t mi; if (win_index(r->a + p * PG, &mp, &mi) && mp[mi]) g_miss_remarked++; }      /* marked again since the restore's sweep: written NOW by a thread that is not held */
                if (shown++ < 12) {     /* round 6: whose allocation (a guest thread's stack / TLS block, by thread name)? */
                    const char *owner = ""; MEMORY_BASIC_INFORMATION mq; Ctx *tc; const char *nm; HANDLE h;
                    if (VirtualQuery(r->a + p * PG, &mq, sizeof mq))
                        for (int ti = 0; guest_thread_info(ti, &tc, &nm, &h); ti++) {
                            MEMORY_BASIC_INFORMATION m2;
                            if ((tc->tpidr && VirtualQuery((void *)(uintptr_t)tc->tpidr, &m2, sizeof m2) && m2.AllocationBase == mq.AllocationBase) ||
                                (tc->x[31] && VirtualQuery((void *)(uintptr_t)tc->x[31], &m2, sizeof m2) && m2.AllocationBase == mq.AllocationBase)) { owner = nm ? nm : "?"; break; }
                        }
                    LOG("r1:   MARK missed %s%s%s%s\n", where(r->a + p * PG), g_miss_remarked_last != g_miss_remarked ? " (marked since the restore: a running thread wrote it during the hold)" : "", owner[0] ? " in the stack / TLS allocation of thread " : "", owner);
                }
                g_miss_remarked_last = g_miss_remarked;
                memcpy(r->a + p * PG, r->s + p * PG, PG);
                uint8_t *cm; size_t pi; uint8_t *sh = in_shadow(r->a + p * PG, &cm, &pi);
                if (sh) { sh_commit(sh, cm, pi); memcpy(sh, r->s + p * PG, PG); }
            }
    }
    g_miss_total += (long long)miss; g_miss_cycles++;
    LOG("r1: MARK check: %zu pages differed after the marked restore (unmarked writers); put back from the full snapshot\n", miss);
}
static void mark_restore(Ctx *c) {
    double t0 = now_ms();
    park(1);
    if (g_prot > 0 && g_prot_on) { prot_all(0); if (g_cycle % 5 == 4) prot_report(); }
    double t1 = now_ms();
    size_t n = mark_sweep(1);
    for (int i = 0; i < g_nx; i++) memcpy(g_x[i].a, g_x[i].b, g_x[i].n);
    /* (the catch table is one of the extras) */
    restore_thread_regs(); tls_load(&g_tls_sv);
    fibers_restore_all();
    double t2 = now_ms();
    if (g_mcheck) mark_check();
    if (g_prot > 0) prot_all(1);                        /* debug: also the frames between this restore and the next save (a stale shadow page comes from there) */
    unpark();
    *c = g_mctx;
    if (g_nmr < 4096) { g_ms_r[g_nmr] = t2 - t1; g_pg_r[g_nmr] = n; g_nmr++; }
    LOG("r1: cycle %d RESTORE at fight frame %lld (marks): %zu pages, %.3f ms (+ %.3f ms holding the threads; %d threads not at their save wait, %d fibers not restored)\n",
        g_cycle, g_ff, n, t2 - t1, t1 - t0, g_th_mismatch, g_fib_diff);
}
/* ---------------------------------------------------------------- R1 round 4: who writes without marking (SSBU_R1_MARK_PROT=1, debug)
 * After a marked save every committed page of the windows is made read-only; the first write to a page faults here:
 * a page the lifted code marked just before its store is simply made writable again; a page NOT marked is a miss:
 * the writer (host thread, guest thread name, module + offset of the faulting instruction, the guest function the
 * thread entered last) is counted, the page is marked and made writable. At the restore everything is writable again. */
typedef struct { uint64_t rip, caller; char mod[48]; const char *thr; uint64_t gfn; int n; } Site;
static Site g_site[512]; static int g_nsite;
static SRWLOCK g_site_lock = SRWLOCK_INIT;
static volatile LONG g_prot_faults, g_prot_misses;
static int win_index(uint8_t *a, uint8_t **map, size_t *pi) {
    if (g_win1 && a >= g_win1 && a < g_win1 + g_wn1) { *map = g_lines ? g_m1h : *pm1; *pi = (size_t)(a - g_win1) >> 12; return 1; }
    if ((uintptr_t)a >= WIN2 && (uintptr_t)a < WIN2 + WN2) { *map = g_lines ? g_m2h : *pm2; *pi = (size_t)((uintptr_t)a - WIN2) >> 12; return 1; }
    return 0;
}
static LONG CALLBACK prot_veh(EXCEPTION_POINTERS *e) {
    if (!g_prot_on || e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->ExceptionRecord->ExceptionInformation[0] != 1) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)(uintptr_t)e->ExceptionRecord->ExceptionInformation[1], *map; size_t pi;
    if (!win_index(a, &map, &pi)) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *pg = (uint8_t *)((uintptr_t)a & ~(uintptr_t)(PG - 1));
    InterlockedIncrement(&g_prot_faults);
    if (!map[pi]) {                                     /* a write that did not mark */
        InterlockedIncrement(&g_prot_misses);
        uint64_t rip = e->ContextRecord->Rip;
        HMODULE m = NULL; char mn[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)rip, &m)) GetModuleFileNameA(m, mn, MAX_PATH);
        const char *base = strrchr(mn, '\\'); base = base ? base + 1 : mn;
        Ctx *tc; const char *nm; HANDLE h; const char *thr = "main or host"; uint64_t gfn = 0;
        for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) if (h && GetThreadId(h) == GetCurrentThreadId()) { thr = nm ? nm : "?"; gfn = tc->fn; }
        uint64_t off = rip - (uint64_t)(uintptr_t)m, ret = *(uint64_t *)(uintptr_t)e->ContextRecord->Rsp, caller = ret - (uint64_t)(uintptr_t)GetModuleHandleA(NULL);
        AcquireSRWLockExclusive(&g_site_lock);
        int i; for (i = 0; i < g_nsite; i++) if (g_site[i].rip == off && g_site[i].caller == caller && !strcmp(g_site[i].mod, base) && g_site[i].thr == thr) break;
        if (i == g_nsite && g_nsite < 512) { g_site[i].rip = off; g_site[i].caller = caller; strncpy(g_site[i].mod, base, 47); g_site[i].thr = thr; g_site[i].gfn = gfn; g_nsite++; }
        if (i < 512) g_site[i].n++;
        ReleaseSRWLockExclusive(&g_site_lock);
        map[pi] = 1;
    }
    DWORD old; VirtualProtect(pg, PG, PAGE_READWRITE, &old);
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void prot_all(int on) {                          /* the committed RW parts of the saved ranges inside the windows */
    double t0 = now_ms(); size_t n = 0;
    for (int i = 0; i < g_nr; i++) {
        uint8_t *map; size_t pi;
        if (!win_index(g_r[i].a, &map, &pi)) continue;
        MEMORY_BASIC_INFORMATION mq;
        for (uint8_t *p = g_r[i].a; p < g_r[i].a + g_r[i].n && VirtualQuery(p, &mq, sizeof mq); p = (uint8_t *)mq.BaseAddress + mq.RegionSize) {
            uint8_t *x = (uint8_t *)mq.BaseAddress, *y = x + mq.RegionSize;
            if (x < g_r[i].a) x = g_r[i].a;
            if (y > g_r[i].a + g_r[i].n) y = g_r[i].a + g_r[i].n;
            if (mq.State != MEM_COMMIT) continue;
            if (on && (mq.Protect & 0xff) != PAGE_READWRITE) continue;
            DWORD old; VirtualProtect(x, (size_t)(y - x), on ? PAGE_READONLY : PAGE_READWRITE, &old); n += (size_t)(y - x);
        }
    }
    g_prot_on = on;
    if (g_cycle < 3) LOG("r1: PROT %s: %.1f MB in %.1f ms\n", on ? "read-only" : "writable again", n / 1048576.0, now_ms() - t0);
}
static void prot_open(uint64_t a, uint64_t n) {        /* a host writer that marked first (kernel reads): its pages writable again */
    uint8_t *map; size_t pi;
    for (uint64_t p = a & ~(uint64_t)(PG - 1); p < a + n; p += PG)
        if (win_index((uint8_t *)(uintptr_t)p, &map, &pi)) { MEMORY_BASIC_INFORMATION mq; DWORD old; if (VirtualQuery((void *)(uintptr_t)p, &mq, sizeof mq) && mq.State == MEM_COMMIT && (mq.Protect & 0xff) == PAGE_READONLY) VirtualProtect((void *)(uintptr_t)p, PG, PAGE_READWRITE, &old); }
}
static void prot_report(void) {
    LOG("r1: PROT: %ld first-write faults, %ld of them on pages NOT marked; writers (module+offset, thread, last guest function, count):\n", g_prot_faults, g_prot_misses);
    for (int k = 0; k < g_nsite; k++) LOG("r1:   %s+%llx  [%s]  f_%llx  %d\n", g_site[k].mod, (unsigned long long)g_site[k].rip, g_site[k].thr, (unsigned long long)g_site[k].gfn, g_site[k].n);
}
static void mark_report(void) {
    if (!g_nms) return;
    double s = 0, r = 0, sc = 0; size_t ps = 0, pr = 0;
    for (int i = 0; i < g_nms; i++) { s += g_ms_s[i]; sc += g_ms_scan[i]; ps += g_pg_s[i]; }
    for (int i = 0; i < g_nmr; i++) { r += g_ms_r[i]; pr += g_pg_r[i]; }
    qsort(g_ms_s, (size_t)g_nms, sizeof(double), cmp_d); qsort(g_ms_r, (size_t)g_nmr, sizeof(double), cmp_d);
    LOG("r1: MARK timing: %d saves: mean %.3f ms (of it the map sweep + page copy %.3f), median %.3f, p99 %.3f, %.0f pages per save (incl. the frames since the last restore); "
        "%d restores: mean %.3f ms, median %.3f, p99 %.3f, %.0f pages per restore; extras %.1f MB each time; check: %lld missed pages in %d checked restores\n",
        g_nms, s / g_nms, sc / g_nms, g_ms_s[g_nms / 2], g_ms_s[g_nms * 99 / 100], (double)ps / g_nms,
        g_nmr, g_nmr ? r / g_nmr : 0, g_nmr ? g_ms_r[g_nmr / 2] : 0, g_nmr ? g_ms_r[g_nmr * 99 / 100] : 0, g_nmr ? (double)pr / g_nmr : 0, g_xbytes / 1048576.0, g_miss_total, g_miss_cycles);
    if (g_mcheck) LOG("r1: MARK check: of the %lld missed pages %lld were marked again since the restore (written during the hold by a thread that is not held)\n", g_miss_total, g_miss_remarked);
}
/* R1 diagnosis: on an access violation, which host thread and which fiber's host stack (by RSP) it happened on */
static void veh_fib_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber);
static uint64_t g_veh_rsp; static int g_veh_hits;
static void veh_fib_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber) {
    if (!fiber) return;
    uint64_t sb = *(uint64_t *)((uint8_t *)fiber + 0x10), da = *(uint64_t *)((uint8_t *)fiber + 0x20);
    if (g_veh_rsp >= da && g_veh_rsp < sb) {
        int i; for (i = 0; i < g_nfib; i++) if (g_fib[i].key == key) break;
        LOG("r1: CRASH on the host stack of fiber %llx (guest stack %llx..%llx, ctx %p fn %llx sp %llx tid-now %lu; at the last save: %s)\n", (unsigned long long)key,
            (unsigned long long)stack, (unsigned long long)(stack + size), (void *)c, c ? (unsigned long long)c->fn : 0ull, c ? (unsigned long long)c->x[31] : 0ull, (unsigned long)os_r1_fiber_tid(key),
            i == g_nfib ? "not in the list" : !g_fib[i].c ? "never run" : g_fib[i].susp ? "switched away (host state saved)" : "running");
        g_veh_hits++;
    }
}
static LONG CALLBACK r1_veh(EXCEPTION_POINTERS *e) {
    if (bt_veh(e) == EXCEPTION_CONTINUE_EXECUTION) return EXCEPTION_CONTINUE_EXECUTION;      /* the first mark in a page of the table is no crash (this handler is asked before bt_veh itself) */
    static volatile LONG n;
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if ((code != EXCEPTION_ACCESS_VIOLATION && code != 0xC00000FFu && code != 0xC0000409u && code != 0xC0000028u) || (g_cycle == 0 && g_phase < 2)) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&n) > 2) return EXCEPTION_CONTINUE_SEARCH;
    g_veh_rsp = e->ContextRecord->Rsp; g_veh_hits = 0;
    Ctx *tc; const char *nm; HANDLE h; const char *tn = "main or host";
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h); i++) if (h && GetThreadId(h) == GetCurrentThreadId()) tn = nm ? nm : "?";
    LOG("r1: CRASH %08lx at rip %llx addr %llx, host thread %lu (%s), rsp %llx, phase %d cycle %d\n", (unsigned long)code, (unsigned long long)e->ContextRecord->Rip,
        (unsigned long long)e->ExceptionRecord->ExceptionInformation[1], (unsigned long)GetCurrentThreadId(), tn, (unsigned long long)g_veh_rsp, g_phase, g_cycle);
    { HMODULE m = NULL; char mn[MAX_PATH] = "?"; if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)e->ContextRecord->Rip, &m)) GetModuleFileNameA(m, mn, MAX_PATH);
      LOG("r1: CRASH module %s +%llx; rcx %llx rdx %llx; TEB fiber data %p; [rsp] %llx %llx %llx %llx\n", mn, (unsigned long long)(e->ContextRecord->Rip - (uint64_t)(uintptr_t)m), (unsigned long long)e->ContextRecord->Rcx, (unsigned long long)e->ContextRecord->Rdx, GetCurrentFiber(),
          (unsigned long long)((uint64_t *)(uintptr_t)g_veh_rsp)[0], (unsigned long long)((uint64_t *)(uintptr_t)g_veh_rsp)[1], (unsigned long long)((uint64_t *)(uintptr_t)g_veh_rsp)[2], (unsigned long long)((uint64_t *)(uintptr_t)g_veh_rsp)[3]); }
    { int r1_rb_pass_kind(void); LOG("r1: CRASH in fight frame %lld, rollback pass kind %d (0 real or no rollback, 1 re-run, 2 last re-run)\n", g_ff, r1_rb_pass_kind()); }
    { MEMORY_BASIC_INFORMATION mi; memset(&mi, 0, sizeof mi); VirtualQuery((void *)(uintptr_t)e->ExceptionRecord->ExceptionInformation[1], &mi, sizeof mi);
      LOG("r1: CRASH address: region %p size %llx state %lx protect %lx allocation base %p; window 1 %p + %llx\n", mi.BaseAddress, (unsigned long long)mi.RegionSize, (unsigned long)mi.State, (unsigned long)mi.Protect, mi.AllocationBase, (void *)g_win1, (unsigned long long)g_wn1); }
    { void dch_print_fwd(uint64_t a); dch_print_fwd((uint64_t)e->ExceptionRecord->ExceptionInformation[1]); }
    os_r1_fibers(veh_fib_cb);
    if (!g_veh_hits) LOG("r1: CRASH rsp is on no fiber's host stack\n");
    return EXCEPTION_CONTINUE_SEARCH;
}
/* ---------------------------------------------------------------- R1 round 5: RUN-AHEAD of one frame (SSBU_RUNAHEAD=1 or
 * graphics.ini `runahead = on`; default OFF; needs the marks: ssbu_game_p15r1.dll + the marked modules).
 * The game's main loop (FUN 0x7103747270) per iteration: frame end (present bookkeeping, acquire) -> SUBMIT of the command
 * buffers recorded during the previous iteration (with pipe: the picture goes to the window here and the game is held
 * until the tick) -> kick 0x7103749b20 -> render preparation of the last logic frame -> pad poll -> logic -> back. So the
 * picture of logic frame N is recorded in iteration N+1 and submitted in N+2: one frame of the game's own.
 * Here, at the kick right after the submission (hook on FUN 0x7103549170 from 0x7103749b20): the state is SAVED and a
 * SPECULATIVE pass runs one whole iteration (preparation and recording of the last REAL logic frame, a logic frame whose
 * result is thrown away, frame end, submission): its submission carries the picture of the last real logic frame and is
 * the one presented (pipe). Back at the kick the state is RESTORED and the REAL pass runs the same iteration (its own
 * submission is a duplicate of that picture: not presented, the game not held). So every picture reaches the screen one
 * iteration earlier, and it is the picture of real logic (nothing predicted): the speculative pass's own logic frame
 * never reaches the screen. Its pad input does not matter; player 1's last real values are given (the input sequence
 * and the L1 instrument see only real polls). The audio threads stay held from the save to the restore (they never see
 * a speculative frame). A save that cannot hold every thread at a wait within SSBU_RUNAHEAD_PARK_MS (default 3) is
 * skipped: that frame is a normal one (one frame later, nothing repeated). Only while the game's FighterManager says
 * the fight is on (ready-go). */
static int g_ra = -1, g_ra_phase, g_ra_ready, g_ra_after_quiet, g_ra_off;
static double g_ra_park_ms = 3.0;
static ImportFn g_orig_kick, g_orig_line;
static long long g_ra_specs, g_ra_skips, g_ra_kicks, g_ra_fe;
static uint64_t g_ra_site;                                /* GA(13.0.4 0x7103749b24) at init; SSBU_RUNAHEAD_SITE=<return address> (diagnosis) */
static double g_rap[3][4]; static long long g_rapn[3];  /* per pass kind (0 normal, 1 speculative, 2 real after a restore): pass start -> poll, poll -> frame end, frame end call, frame end -> next save point */
static double g_ra_fe_end; static int g_ra_fe_kind; static double g_t_poll;
static double g_ra_comp[2][5];static long long g_ra_ncomp[2];      /* save / restore: sweep + page copy, extras, fibers, command buffers, release */
static volatile int g_ra_wd_pause, g_ra_wd_base;   /* 1 = paused, 2 = long limit (R3 online match, rb_rollback.c) */static int g_ra_submit_mode;
static int g_ra_skip = 1; static long long g_ra_skipped_kicks, g_ra_skipped_lines;      /* default 1: the preparation kicks of a speculative pass (pictures and hash checked identical); 2 (the render kick) changes 0.3 % of the picture */
static long long g_ra_skip_why[4];                      /* holds that failed: task worker, audio, other thread, a job fiber running */
static const char *g_ra_busy;
static const char *g_ra_busy_imp;                       /* (R3 lwr, log) the import the busy thread was in */
static const char *g_ra_busy_first_save(void) { static char b[300]; snprintf(b, sizeof b, "%s, in import %s", g_ra_busy ? g_ra_busy : "?", g_ra_busy_imp ? g_ra_busy_imp : "none"); return b; }
static double g_ra_t_mark, g_ra_spec_sum, g_ra_real_sum; static long long g_ra_nspec, g_ra_nreal;
static double g_ra_s[16384], g_ra_r[16384], g_ra_sh[16384], g_ra_rh[16384]; static size_t g_ra_sp[16384], g_ra_rp[16384]; static int g_ra_ns, g_ra_nr;
static char *g_ra_kind; static long long g_ra_nkind, g_ra_kcap;              /* per fight frame (frame line calls): 'R' real, 'S' speculative */
static volatile LONG g_ra_lines;
static PadRec g_ra_pad;
static int g_rgs_left;
int r1_rb_pass_kind(void) { return g_ra_phase != 2 ? 0 : g_rgs_left > 1 ? 1 : 2; }      /* (test: prof15.c) */
int r1_ra_phase(void) { return g_ra > 0 ? g_ra_phase : 0; }
int r1_ra_quiet(void) { return g_ra > 0 && g_ra_phase == 2; }          /* nvn_gl.c: the real pass's submission is not presented, the game not held */
/* nvn_gl.c queue_present: 0 = as usual; 1 = bookkeeping only (the picture went to the window at the submission); 2 = nothing */
int r1_ra_present_mode(void) {
    if (g_ra <= 0) return 0;
    if (g_ra_phase == 2) return g_ra_submit_mode ? 1 : 2;      /* (submit mode: the real pass's frame end is the only one of the tick) */
    if (g_ra_phase == 1) return 1;
    if (g_ra_after_quiet) { g_ra_after_quiet = 0; return 1; }
    return 0;
}
uint64_t hook_address(const char *name);             /* fighter_sdk\hook_host.c (included by nnro.c) */
int hook_install_name(const char *name, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);
static int ra_fight_on(void) {
    static uint64_t inst;
    if (!inst) inst = hook_address("_ZN3lib9SingletonIN3app14FighterManagerEE9instance_E");
    uint64_t mgr = inst ? rd64(inst) : 0, impl = mgr ? rd64(mgr) : 0;
    return impl && rd8(impl + 0xd2);
}
/* a suspended thread is safe to keep held only if it is BLOCKED in a system call (its RIP right after a `syscall`
 * or `int 2e` instruction; Windows `ntdll` uses `int 2e` when KUSER_SHARED_DATA.SystemCall is set under VBS / Core
 * Isolation): one that is suspended while it runs our import code may hold the os object table lock or an object's
 * critical section (seen: nus3::audio update held inside obj() -> the game's thread blocked on that lock for good) */
static uint64_t g_tb_rsp, g_tb_rip;                     /* (hs16) the context th_blocked read last */
static int th_blocked(HANDLE h) {
    CONTEXT x; memset(&x, 0, sizeof x); x.ContextFlags = CONTEXT_CONTROL;
    g_tb_rsp = g_tb_rip = 0;
    if (!GetThreadContext(h, &x)) return 0;
    g_tb_rsp = x.Rsp; g_tb_rip = x.Rip;
#ifndef _WIN32
    return plat_pc_after_syscall(x.Rip);
#else
    const uint8_t *r = (const uint8_t *)(uintptr_t)x.Rip;
    static uintptr_t lo[8], hi[8]; static int nc;           /* (R2) executable regions already queried: system-call stubs stay put */
    uintptr_t a = (uintptr_t)(r - 2); int known = 0;
    for (int i = 0; i < nc; i++) if (a >= lo[i] && a + 2 <= hi[i]) { known = 1; break; }
    if (!known) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(r - 2, &m, sizeof m) || m.State != MEM_COMMIT || !(m.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE | PAGE_EXECUTE_READWRITE))) return 0;
        if (!(m.Protect & PAGE_EXECUTE_READWRITE)) { int k = nc < 8 ? nc++ : (int)(a >> 12) & 7; lo[k] = (uintptr_t)m.BaseAddress; hi[k] = lo[k] + m.RegionSize; }
    }
    return (r[-2] == 0x0f && r[-1] == 0x05) || (r[-2] == 0xcd && r[-1] == 0x2e);
#endif
}
static int ra_audio(const char *n) { return strstr(n, "nus3::audio") || strstr(n, "sindou") || strstr(n, "AudioDevice"); }
static int ra_free(const char *n) { return strstr(n, "nopus") != NULL; }      /* never in a waiting import; its pages (decoder state, output) are not simulation */
/* save: every other guest thread held inside a waiting import (its place and registers noted); 0 = one was not there in time */
/* (R3 hs16, TEST ONLY) SSBU_RB_HOLD_PROF=1: where a hold's time goes, per thread (suspend + context + retries), and the
 * fiber check; printed in the rollback report */
static int g_hp_on = -1; static struct { const char *n; double ms, mx; long long cnt, spins; } g_hp[64]; static int g_hp_n; static double g_hp_fib_ms; static long long g_hp_fib_n, g_hp_holds;
static int g_hp_pre;                                  /* (round 15) the hold before a rollback's load (rb_rollback.c): its own rows */
static void hp_add(const char *n, double ms, int spins) {
    if (g_ra_phase == 2 && ra_audio(n)) n = !strcmp(n, "nus3::audio update") ? "(re-run passes) nus3::audio update" : "(re-run passes) other sound thread";
    if (g_hp_pre) { static char pn[64][72]; static const char *pk[64]; static int pc; int j; for (j = 0; j < pc; j++) if (pk[j] == n) break;
        if (j == pc && pc < 64) { pk[pc] = n; snprintf(pn[pc], sizeof pn[pc], "(pre-load hold) %s", n); pc++; }
        if (j < pc) n = pn[j]; }
    int i; for (i = 0; i < g_hp_n; i++) if (g_hp[i].n == n || !strcmp(g_hp[i].n, n)) break;
    if (i == g_hp_n) { if (g_hp_n >= 64) return; g_hp[g_hp_n++].n = n; }
    g_hp[i].ms += ms; g_hp[i].cnt++; g_hp[i].spins += spins; if (ms > g_hp[i].mx) g_hp[i].mx = ms;
}
static void r1_hold_prof_report(void) {
    if (g_hp_on <= 0) return;
    LOG("r1: HOLD PROF: %lld holds; fiber checks %lld, %.4f ms each\n", g_hp_holds, g_hp_fib_n, g_hp_fib_n ? g_hp_fib_ms / g_hp_fib_n : 0.0);
    for (int i = 0; i < g_hp_n; i++) LOG("r1: HOLD PROF thread %s: %lld times, mean %.4f ms, max %.3f ms, retries %lld\n", g_hp[i].n, g_hp[i].cnt, g_hp[i].ms / (g_hp[i].cnt ? g_hp[i].cnt : 1), g_hp[i].mx, g_hp[i].spins);
}
static int ra_peek(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_HOLD_PEEK"); v = !(e && e[0] == '0'); } return v; }      /* SSBU_RB_HOLD_PEEK=0: suspend / resume while waiting, as before */
/* (rollback 8 ms) SSBU_RB_HOLDFAST=0: off. A thread that shows the same waiting import from the same place as at its last checked hold is taken as blocked without
 * GetThreadContext (~10 us: it waits for the suspend to land). Not proved: it may be inside the import's own code then (the reason for th_blocked). */
#define HF_N 64
static struct { HANDLE h; uint64_t from, rsp, rip; const char *imp; } g_hf[HF_N]; static int g_hf_on = -1;
/* (v0.2.27 field freeze, 2026-11-03) a task worker running a job on a fiber still shows the waiting import it switched from (SwitchToFiber):
 * HOLDFAST took it as blocked and held it inside the job, once inside nvn_stub.c nobj() owning g_objs_lock (main waited for it: 10 s
 * freezes in a room until the hold watchdog), and a capture with a job half done is a heap half changed (alloc check BAD after a load,
 * then a crash). Task workers are held only when the kernel says they are blocked. SSBU_RB_HFWORK=0: the 0.2.27 way. */
static int g_hf_work = -1;
static int hf_work_safe(void) { if (g_hf_work < 0) { const char *e = getenv("SSBU_RB_HFWORK"); g_hf_work = !(e && e[0] == '0'); } return g_hf_work; }
static int hf_same(Th *t) {
    if (g_hf_on < 0) { const char *e = getenv("SSBU_RB_HOLDFAST"); g_hf_on = !(e && e[0] == '0'); }
    if (!g_hf_on || !t->c->in_import) return 0;
    if (hf_work_safe() && strstr(t->name, "TaskWorker")) return 0;
    if (sock_wait_mark(t->c->in_import)) return 0;      /* (SSBU_RB_SOCKWAIT) the marked span also holds a just-woken thread taking vs_lock back: always ask the kernel */
    unsigned i = (unsigned)(((uintptr_t)t->h >> 2) % HF_N);
    if (g_hf[i].h != t->h || g_hf[i].imp != t->c->in_import || g_hf[i].from != t->c->import_from) return 0;
    t->rsp = g_hf[i].rsp; t->rip = g_hf[i].rip; return 1;
}
static void hf_note(Th *t) { unsigned i = (unsigned)(((uintptr_t)t->h >> 2) % HF_N); g_hf[i].h = t->h; g_hf[i].imp = t->c->in_import; g_hf[i].from = t->c->import_from; g_hf[i].rsp = g_tb_rsp; g_hf[i].rip = g_tb_rip; }
static long long g_hold_par_fast, g_hold_par_ok, g_hold_par_back;      /* (round 9, SSBU_RB_HOLDPAR) threads held by HOLDFAST / by the question, let go */
static int ra_hold_save(void) {
    if (g_hp_on < 0) g_hp_on = getenv("SSBU_RB_HOLD_PROF") && atoi(getenv("SSBU_RB_HOLD_PROF")) > 0;
    if (g_hp_on) g_hp_holds++;
    g_nth = 0; g_ninfo = th_list(0);
    static int all_first = -1; if (all_first < 0) { const char *e = getenv("SSBU_RB_HOLD_ALL"); all_first = rgs_wanted() && e && atoi(e) != 0; }
    int af = all_first;      /* (round 9: 2 = HOLDPAR's pre-suspension for this hold) */      /* opt-in: saved ~0.07 ms only; rb2f1 crashed with it (cause not shown) */
    static uint8_t pre[256];                                /* (R2 round 3, ring only) every thread suspended first, then checked: the kernel delivers the suspends together */
    /* (round 9) SSBU_RB_HOLDPAR=1 (option, default 0): as SSBU_RB_HOLD_ALL but only the threads shown at a waiting import and not kept suspended by
     * SNDKEEP (HOLD_ALL suspended those again and the kept path below never gave that suspension back: a thread left suspended for good,
     * maybe rb2f1's crash), and HOLDFAST's "same wait, same place" first: the GetThreadContext calls (~10 us each, the suspend has to
     * land) of the threads asked overlap instead of following each other */
    static int hpar = -1; if (hpar < 0) { const char *e = getenv("SSBU_RB_HOLDPAR"); hpar = rgs_wanted() && e && atoi(e) > 0; }      /* (option, default 0: the gain first measured, pre-hold 0.18 -> 0.12 ms, came from the leak below stopping the sound thread; fixed, TaC r9_ht: pre 0.18 / 0.22 against 0.18, capture hold 0.17-0.18 against 0.16) */
    if (hpar && !af) {
        int any = 0;
        for (int i = 0; i < g_nth; i++) { Th *t = &g_th[i];
            pre[i] = !ra_free(t->name) && !(g_snd_keep && g_nsnd_kept && snd_kept_at(t->h) >= 0) && waiting_import(t->c->in_import) && SuspendThread(t->h) != (DWORD)-1; any |= pre[i]; }
        /* each one asked right away (the first question waits for its suspend, the others have landed meanwhile); one not blocked in a
         * system call is let go at once (it may hold a lock another thread needs) and goes through the usual loop below */
        if (any) for (int i = 0; i < g_nth; i++) if (pre[i]) { Th *t = &g_th[i]; pre[i] = 0;
            if (waiting_import(t->c->in_import) && hf_same(t)) { t->held = 1; t->parked = 1; t->cok = 1; t->from = t->c->import_from; t->imp = t->c->in_import; t->regs = *t->c; g_hold_par_fast++; continue; }
            if (waiting_import(t->c->in_import) && th_blocked(t->h)) { t->held = 1; t->parked = 1; t->rsp = g_tb_rsp; t->rip = g_tb_rip; t->cok = 1; t->from = t->c->import_from; t->imp = t->c->in_import; t->regs = *t->c; hf_note(t); g_hold_par_ok++; continue; }
            ResumeThread(t->h); g_hold_par_back++;
        }
        if (any) af = 2;      /* (the failure path below lets go every thread held here, also those after the one that timed out: without
                               * this a failed hold left them suspended for good - the sound thread stopped in 3 of 7 TaC runs, r9_hp) */
    }
    if (af == 1) for (int i = 0; i < g_nth; i++) pre[i] = !ra_free(g_th[i].name) && SuspendThread(g_th[i].h) != (DWORD)-1;
    int first = 0;
more:
    for (int i = first; i < g_nth; i++) {
        Th *t = &g_th[i];
        if (ra_free(t->name)) continue;
        if (t->held) continue;                                /* (round 9, HOLDPAR: held in the pass above) */
        if (g_snd_keep && g_nsnd_kept) { int kk = snd_kept_at(t->h);      /* (rollback 8 ms) still suspended at its wait: nothing to ask */
            if (kk >= 0) { t->held = 1; t->parked = 1; t->rsp = g_snd_rsp[kk]; t->rip = g_snd_rip[kk]; t->cok = 1; t->from = t->c->import_from; t->imp = t->c->in_import; t->regs = *t->c; continue; } }
        double t0 = now_ms();
        if (af && pre[i]) {
            pre[i] = 0;
            if (waiting_import(t->c->in_import) && th_blocked(t->h)) { t->held = 1; t->parked = 1; t->rsp = g_tb_rsp; t->rip = g_tb_rip; t->cok = 1; t->from = t->c->import_from; t->imp = t->c->in_import; t->regs = *t->c; continue; }
            ResumeThread(t->h);
            for (int j = i + 1; j < g_nth; j++) if (pre[j]) { ResumeThread(g_th[j].h); pre[j] = 0; }      /* a thread not at a wait: the others go too (it may wait for one of them) */
        }
        int spins = 0;
        for (;;) {
            /* (Arena perf) a thread running guest code is watched without suspending it until it shows a waiting import:
             * each suspend / resume slowed the sound thread (~0.85 ms per hold, 3 holds per rollback tick) */
            if (ra_peek() && !waiting_import(t->c->in_import) && now_ms() - t0 <= g_ra_park_ms) { spins++; SwitchToThread(); continue; }
            if (SuspendThread(t->h) == (DWORD)-1) break;
            if (waiting_import(t->c->in_import) && hf_same(t)) { t->held = 1; t->parked = 1; t->cok = 1; break; }
            if (waiting_import(t->c->in_import) && th_blocked(t->h)) { t->held = 1; t->parked = 1; t->rsp = g_tb_rsp; t->rip = g_tb_rip; t->cok = 1; hf_note(t); break; }
            ResumeThread(t->h); spins++;
            if (now_ms() - t0 > g_ra_park_ms) {
                if (g_hp_on) hp_add(t->name, now_ms() - t0, spins);
                for (int j = 0; j < (af == 2 ? g_nth : i); j++) if (g_th[j].held) { if (!(g_snd_keep && snd_kept_at(g_th[j].h) >= 0)) ResumeThread(g_th[j].h); g_th[j].held = 0; }      /* (HOLDPAR: also those held above, after i) */
                if (af == 1) for (int j = i + 1; j < g_nth; j++) if (pre[j]) { ResumeThread(g_th[j].h); pre[j] = 0; }
                g_ra_busy = t->name; g_ra_busy_imp = t->c->in_import;      /* (R3 lwr) and the import it was in (log) */
                if (strstr(t->name, "TaskWorker")) g_ra_skip_why[0]++; else if (ra_audio(t->name)) g_ra_skip_why[1]++; else g_ra_skip_why[2]++;
                return 0;
            }
            SwitchToThread();
        }
        if (g_hp_on) hp_add(t->name, now_ms() - t0, spins);
        t->from = t->c->import_from; t->imp = t->c->in_import; t->regs = *t->c;
    }
    first = g_nth;
    int mr = th_more(g_ra_park_ms); if (mr > 0) goto more;      /* (26/12) a thread started meanwhile: held too */
    if (mr < 0) {                                         /* (one still starting: this hold fails, as with a thread that reaches no wait) */
        for (int j = 0; j < g_nth; j++) if (g_th[j].held) { if (!(g_snd_keep && snd_kept_at(g_th[j].h) >= 0)) ResumeThread(g_th[j].h); g_th[j].held = 0; }
        g_ra_busy = "a thread that is just starting"; g_ra_busy_imp = NULL; g_ra_skip_why[2]++;
        return 0;
    }
    for (int i = 0; i < g_nth; i++) if (g_th[i].held && sock_wait_mark(g_th[i].imp)) g_sockwait_holds++;
    return 1;
}
static void ra_release_save(void) { for (int i = 0; i < g_nth; i++) if (g_th[i].held && !ra_audio(g_th[i].name)) { ResumeThread(g_th[i].h); g_th[i].held = 0; } }
/* (0.2.85, stutter) SSBU_RB_RUN_WAIT=<ms> (default 10; 40 before 0.2.85): during online rollback, a thread not back at its captured wait
 * after this long makes the load refused (tried again next tick). Before 0.2.85 a 0 turned the limit off (the 500 ms wait below): now 0,
 * or anything that is not a number 1 .. 500, is logged and the default used. A thread running guest code is still watched up to
 * 40 ms first (the peek: the sound thread often comes back within it), as before; the limit applies after that. SSBU_RB_SOCK_WAIT=<ms> (default 5; 0.2.85, our version of
 * Piaka11's change): for a thread captured at a socket wait of the virtual network (NEX's TransportBufferThread(recv)), the
 * shorter of the two: when that thread is busy with a datagram the load waited 40 ms (the peek below did not look at RUN_WAIT) and was
 * then refused anyway; now it is refused after ~5 ms and the next tick loads (as every refusal). SSBU_RB_SOCK_WAIT=40 with
 * SSBU_RB_RUN_WAIT=40: as 0.2.84. */
static int rb_wait_env(const char *name, int def) {
    const char *e = getenv(name);
    if (!e || !*e) return def;
    char *end; long v = strtol(e, &end, 10);
    if (end != e && *end == 0 && v >= 1 && v <= 500) return (int)v;
    LOG("r1: %s=%s refused (a number of ms, 1 .. 500; 0 is no longer \"off\", the 500 ms wait): %d ms used\n", name, e, def);
    return def;
}
static int g_rb_run_wait = -1, g_rb_sock_wait = -1;
/* (0.2.85) after SSBU_RB_RUN_ESCALATE (default 2) refusals in a row the next loads wait as 0.2.84 (40 ms for both limits): a short
 * limit must not keep a rollback away for many ticks (pair new1 on one PC: the sound thread made 24 refusals in a row at 10 ms) */
static int g_rg_refuse_run;                           /* (r1_ring.c, below: refusals in a row now) */
/* (0.2.85) a hard limit: after SSBU_RB_REFUSE_MAX (default 4; 0 = no limit, as 0.2.84) refusals in a row (any reason: a thread not back,
 * a fiber, the test switch) the next load is FORCED: no RUN_WAIT / SOCK_WAIT limit (each thread gets the full 500 ms to come back to its
 * wait, as before RUN_WAIT existed), no early refusal, no fiber or test refusal, and it is loaded even if a thread is still running
 * after the 500 ms (as SSBU_R1_RUNFIX=0 / FIBREFUSE after 3 refusals). So a run of refusals is never longer than this number. */
static int rg_refuse_max(void) { static int n = -1; if (n < 0) { const char *e = getenv("SSBU_RB_REFUSE_MAX"); n = e && *e ? atoi(e) : 4; if (n < 0) n = 0; } return n; }
static int rg_force_load(void) { int n = rg_refuse_max(); return n > 0 && g_rg_refuse_run >= n; }
static void rb_waits_init(void) { if (g_rb_run_wait < 0) { g_rb_run_wait = rb_wait_env("SSBU_RB_RUN_WAIT", 10); g_rb_sock_wait = rb_wait_env("SSBU_RB_SOCK_WAIT", 5); } }
static double g_hr_net_ms;                            /* (29/12) ms that loads waited for a thread of the network (at a socket wait in the capture or now), in all: not this PC's rollback cost (rb_rollback.c, Auto) */
/* (29/12, report) what the loads waited for: thread, its place in the capture, its place when asked (over 1 ms, or refused) */
static struct { char name[32]; const char *cap, *ask; long long n, ref; double ms, max; } g_hw[24]; static long long g_hw_more;
static void hold_wait_note(const Th *t, const char *ask, double w, int refused) {
    if (w <= 1 && !refused) return;
    char nm[32]; snprintf(nm, sizeof nm, "%s", t->name ? t->name : "?"); int i = 0;
    for (; i < 24 && g_hw[i].n; i++) if (g_hw[i].cap == t->imp && g_hw[i].ask == ask && !strcmp(g_hw[i].name, nm)) break;
    if (i == 24) { g_hw_more++; return; }
    if (!g_hw[i].n) { memcpy(g_hw[i].name, nm, sizeof nm); g_hw[i].cap = t->imp; g_hw[i].ask = ask; }
    g_hw[i].n++; g_hw[i].ref += refused; g_hw[i].ms += w; if (w > g_hw[i].max) g_hw[i].max = w;
}
static void hold_wait_report(void) {
    extern long long g_net_gate_opened; const char *e = getenv("SSBU_RB_GATE_OPEN");
    LOG("r1: RB NET report: network threads let out of their gate because a load waited for them (SSBU_RB_GATE_OPEN %s): %lld\n", e && e[0] == '0' ? "OFF" : "on", g_net_gate_opened);
    for (int i = 0; i < 24 && g_hw[i].n; i++) LOG("r1: RB NET report: loads waited for thread %s, at %s in the capture, at %s when asked: %lld times, %.1f ms in all, longest %.1f ms, refused %lld\n",
        g_hw[i].name, g_hw[i].cap ? g_hw[i].cap : "guest code", g_hw[i].ask ? g_hw[i].ask : "guest code", g_hw[i].n, g_hw[i].ms, g_hw[i].max, g_hw[i].ref);
    if (g_hw_more) LOG("r1: RB NET report: loads waited for other threads or places: %lld times\n", g_hw_more);
}
int os_net_gate_open(Ctx *c);                         /* os_threads.c net_thread_gate */
static int gate_open_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_GATE_OPEN"); v = !(e && e[0] == '0'); } return v && rgs_wanted(); }
/* restore: each thread at the SAME wait as at the save (the audio threads were never let go) */
TT_DEFV(ra_hold_restore, (void), (), 3)
void audio_rb_hold(int on);                           /* nnaudio.c: no more sound buffers mixed again meanwhile (the sound thread comes to its wait) */
static void ra_hold_restore_tt(void) {
    g_th_mismatch = 0; g_th_running = 0;
    audio_rb_hold(1);
    for (int i = 0; i < g_nth; i++) {
        Th *t = &g_th[i];
        t->same = 0;
        if (t->held) { t->same = 1; continue; }
        t->cok = 0;
        if (!t->parked) continue;
        double t0 = now_ms();
        rb_waits_init();
        /* (0.2.85) the socket thread: at most RUN_WAIT / SOCK_WAIT (the shorter) in all, also while it runs guest code */
        static int esc = -1; if (esc < 0) { const char *e = getenv("SSBU_RB_RUN_ESCALATE"); esc = e && *e ? atoi(e) : 2; }
        int late = esc > 0 && g_rg_refuse_run >= esc, frc = rg_force_load();
        int swcap = rgs_wanted() && sock_wait_mark(t->imp), rw = late && g_rb_run_wait < 40 ? 40 : g_rb_run_wait, plim = 40;
        if (swcap && !late) { if (g_rb_sock_wait < rw) rw = g_rb_sock_wait; plim = rw; }
        int net = sock_wait_mark(t->imp), gated = 0, mis0 = g_th_mismatch; const char *im0 = t->c->in_import; uint64_t fr0 = t->c->import_from;
        for (;;) {
            if (!net && sock_wait_mark(t->c->in_import)) net = 1;
            if (ra_peek() && !waiting_import(t->c->in_import) && now_ms() - t0 <= plim) { SwitchToThread(); continue; }      /* (Arena perf) as in ra_hold_save */
            if (SuspendThread(t->h) == (DWORD)-1) break;
            if (t->c->import_from == t->from && t->c->in_import == t->imp && th_blocked(t->h)) { t->held = 1; t->same = 1; t->rsp = g_tb_rsp; t->rip = g_tb_rip; t->cok = 1; break; }
            if ((t->c->import_from != t->from || t->c->in_import != t->imp) && gate_open_on() && os_net_gate_open(t->c)) gated = 1;      /* (29/12) it stands in the network threads' gate, not where the capture found it: it may go on, and is given up after RUN_WAIT like a running one */
            /* (R3 hs11) the sound thread sindou::update alternates SleepThread / WaitEvent; at a ring load it sometimes waits for an
             * event no held thread signals, and this loop waited the whole 500 ms (a half-second freeze, 2 in 10 normal-speed runs).
             * An audio thread blocked at another waiting import after 5 ms is taken as it is (what the 500 ms limit did anyway).
             * SSBU_RB_AUDIO_WAIT=0: the old way. */
            {   static int aw = -1; if (aw < 0) { const char *e = getenv("SSBU_RB_AUDIO_WAIT"); aw = !(e && e[0] == '0'); }
                if (aw && rgs_wanted() && ra_audio(t->name) && now_ms() - t0 > 5 && waiting_import(t->c->in_import) && th_blocked(t->h)) { t->held = 1; t->rsp = g_tb_rsp; t->rip = g_tb_rip; t->cok = 1; g_th_audio_other++; break; } }
            /* (Arena) during online rollback a thread still RUNNING guest code makes the load refused anyway (r1_ring.c pub1
             * rule); on a 4-core PC the sound thread often runs on for the whole 500 ms (a half-second freeze each time, 20 in a
             * match on an i7-6700K). Such a thread is given up after SSBU_RB_RUN_WAIT ms (default 10 since 0.2.85, 40 before): the same refusal, sooner. */
            {   /* (0.2.85) rw: SSBU_RB_RUN_WAIT, for the socket thread at most SSBU_RB_SOCK_WAIT (above); never 0 */
                /* (SSBU_RB_SOCKWAIT) a thread held at a socket wait in the capture, or now at one but not at its captured place, after
                 * RUN_WAIT ms: refused as a running one (without the marker that wait was "running guest code": the same refusal as
                 * before, not the 500 ms wait for a thread blocked at another wait) */
                int sw = sock_wait_mark(t->imp) || sock_wait_mark(t->c->in_import);
                if (!frc && rgs_wanted() && now_ms() - t0 > rw && (sw || gated || !(waiting_import(t->c->in_import) && th_blocked(t->h)))) {
                    t->held = 1; g_th_mismatch++; g_th_running++; if (sw) g_sockwait_refused++; if (swcap) g_sockwait_short++;
                    static int said_rw; if (said_rw++ < 5) LOG("r1: hold for a load: thread %s %s after %d ms: the load is refused now\n", t->name ? t->name : "?",
                        sw ? "not back at its place (a socket wait at the capture or now)" : gated ? "not back at its place (let out of the network threads' gate)" : "still running guest code", rw);
                    break; } }
            if (now_ms() - t0 > 500) { t->held = 1; g_th_mismatch++; if (!(waiting_import(t->c->in_import) && th_blocked(t->h))) g_th_running++;
                static int said; if (said++ < 20) LOG("r1: hold for a load: thread %s not back at its wait after 500 ms: held at %s @%llx then, now %s @%llx, blocked %d\n", t->name ? t->name : "?",
                    t->imp ? t->imp : "guest code", (unsigned long long)t->from, t->c->in_import ? t->c->in_import : "guest code", (unsigned long long)t->c->import_from, th_blocked(t->h));
                break; }
            ResumeThread(t->h);
            SwitchToThread();
        }
        double w = now_ms() - t0; if (net) g_hr_net_ms += w;
        if (rgs_wanted()) hold_wait_note(t, im0, w, g_th_mismatch != mis0);
        if (w > 4 && rgs_wanted()) { static int said_w; if (said_w++ < 60) LOG("r1: hold for a load: %.1f ms for thread %s: at %s @%llx in the capture, at %s @%llx when asked, at %s @%llx now: %s\n", w, t->name ? t->name : "?",
            t->imp ? t->imp : "guest code", (unsigned long long)t->from, im0 ? im0 : "guest code", (unsigned long long)fr0, t->c->in_import ? t->c->in_import : "guest code", (unsigned long long)t->c->import_from, t->same ? "back" : "NOT back"); }
    }
    audio_rb_hold(0);
}
static int cmp_d(const void *a, const void *b);
/* the job system at the kick is NOT quiet as at the frame end (the preparation jobs kicked at 0x71037494f8 may still run on
 * the task workers, which always look parked in SwitchToFiber): every fiber that is running on a thread must be inside a
 * waiting import (not SwitchToFiber: that one is a worker between jobs or a job switching). Checked with the threads held. */
static int g_ra_busy_fibers;
static void ra_quiet_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber) {
    (void)stack; (void)size; (void)fiber;
    if (!os_r1_fiber_tid(key)) return;
    if (!c || !c->in_import || strstr(c->in_import, "SwitchToFiber") || !waiting_import(c->in_import)) g_ra_busy_fibers++;
}
static int ra_fibers_quiet(void) { g_ra_busy_fibers = 0; os_r1_fibers(ra_quiet_cb); return g_ra_busy_fibers == 0; }
static long long g_ra_fiber_waits, g_ra_fiber_skips; static double g_ra_fiber_wait_ms;
/* hold the threads at a quiet moment: retry until `limit` ms */
/* (crash phase, 2026-11-02) the HUD's font job (f_710007f870, a TaskWorker job): a capture taken while it was half done, then a load of that capture and the
 * frames after it run again, crashed it (f_710007f870 walking a freed request node, ~1 Battlefield loop run in 5 at a KO; every crash run showed the
 * job in progress at a load, no clean run did). A hold now also waits for that job to end (rb_rollback.c counts it). SSBU_RB_FONTWAIT=0: off. */
volatile LONG g_font_job_in; static int g_fontwait = -1; static long long g_fontwait_n, g_fontwait_reset;
/* (rb-8ms 2026-11-12, Smashville r8_svf_0_5: font job crash after "1 fibers not restored" at a load of k 1) H1 lets the font job end, but
 * the holds of a rollback made in the pacing wait / right after it (the workers were let go before the wait: EARLY_GO) found it half done
 * and quiet (its fiber waits for its own jobs inside a waiting import): the load then restored memory under it. SSBU_RB_FONTHOLD=1
 * (default): every hold treats the font job in progress as not quiet (tried again until its limit; then that hold fails: a capture is
 * skipped, a rollback waits for the next safe point). 0: as before. */
static int g_fonthold = -1; static long long g_fonthold_n;
TT_DEF(int, ra_hold_quiet, (double limit), (limit), 2)
static int ra_hold_quiet_tt(double limit) {
    double t0 = now_ms(); int tries = 0;
    audio_rb_hold(1);
    for (;;) {
        if (ra_hold_save()) {
            double tf = g_hp_on > 0 ? now_ms() : 0; int fq = ra_fibers_quiet();
            if (g_fonthold < 0) { const char *e = getenv("SSBU_RB_FONTHOLD"); g_fonthold = !(e && e[0] == '0'); }
            if (fq && g_fonthold && g_font_job_in > 0) { fq = 0; g_fonthold_n++; } if (fq && g_fontwait == 2 && g_font_job_in > 0) { if (now_ms() - t0 > limit * 0.5) { g_font_job_in = 0; g_fontwait_reset++; } else { fq = 0; g_fontwait_n++; } }      /* (a job that never came back through the hook: a throw, or a load that brought back its fiber from before its start: counted no more) */ if (g_hp_on > 0) { g_hp_fib_ms += now_ms() - tf; g_hp_fib_n++; }
            if (fq) { if (tries) { g_ra_fiber_waits++; g_ra_fiber_wait_ms += now_ms() - t0; } audio_rb_hold(0); return 1; }
            for (int i = 0; i < g_nth; i++) if (g_th[i].held) { if (!(g_snd_keep && snd_kept_at(g_th[i].h) >= 0)) ResumeThread(g_th[i].h); g_th[i].held = 0; }
            g_ra_busy = "a job fiber (task worker)"; g_ra_skip_why[3]++;
        }
        tries++;
        if (now_ms() - t0 > limit) { audio_rb_hold(0); return 0; }
        SwitchToThread();
    }
}
static int ra_save(Ctx *c) {
    double t0 = now_ms();
    {   /* the window's refresh count (written by the game's VSync Count Thread at each tick, + the count at the last present)
         * is wall time: rolled back, every tick's count would be lost (the tick falls inside the speculative pass's hold) */
        uint64_t display_wnd_count_addr(void); void r1_nosim(uint64_t a, uint64_t n);
        static uint64_t done; uint64_t a = display_wnd_count_addr();
        if (a && a != done && !getenv("SSBU_RUNAHEAD_COUNT_ROLL")) { r1_nosim(a, 16); done = a; LOG("r1: RA: the window's refresh count page %llx is not rolled back\n", (unsigned long long)(a & ~0xfffull)); }
    }
    if (!ra_hold_quiet(g_ra_park_ms)) return 0;
    double t1 = now_ms();
    cp_init(); g_cp_defer = 1;
    size_t n = mark_sweep(0);
    g_cp_defer = 0;
    double t2 = now_ms();
    for (int i = 0; i < g_nx; i++) cp_add_range(g_x[i].b, g_x[i].a, g_x[i].n);
    cp_run();                                            /* pages + extras, main + helper threads */
    double t3 = now_ms();
    fibers_save(); tls_save(&g_tls_sv);
    double t4 = now_ms();
    g_ra_cb_bytes = nvn_r1_cb_save();                    /* the command buffers' recordings in progress (host data) */
    double t5 = now_ms();
    ra_release_save();
    g_ra_comp[0][0] += t2 - t1; g_ra_comp[0][1] += t3 - t2; g_ra_comp[0][2] += t4 - t3; g_ra_comp[0][3] += t5 - t4; g_ra_comp[0][4] += now_ms() - t5; g_ra_ncomp[0]++;
    g_mctx = *c;
    if (g_ra_ns < 16384) { g_ra_s[g_ra_ns] = now_ms() - t0; g_ra_sh[g_ra_ns] = t1 - t0; g_ra_sp[g_ra_ns] = n; g_ra_ns++; }
    return 1;
}
static void ra_restore(Ctx *c) {
    double t0 = now_ms();
    stop_born_threads();
    if (g_nborn) LOG("r1: RA: %d guest threads created in a speculative pass, held for good:%s\n", g_nborn, g_born);
    for (double tq = now_ms();;) {                       /* the same quiet moment as at the save (the speculative pass's jobs finished) */
        ra_hold_restore();
        if (ra_fibers_quiet() || now_ms() - tq > 200) { if (g_ra_busy_fibers) LOG("r1: RA restore: %d fibers still busy after 200 ms\n", g_ra_busy_fibers); break; }
        for (int i = 0; i < g_nth; i++) if (g_th[i].held && !ra_audio(g_th[i].name)) { ResumeThread(g_th[i].h); g_th[i].held = 0; }
        g_ra_fiber_waits++;
        SwitchToThread();
    }
    if (hold_more_on()) { th_starting(g_ra_park_ms); stop_born_more(); }
    double t1 = now_ms();
    cp_init(); g_cp_defer = 1;
    size_t n = mark_sweep(1);
    g_cp_defer = 0;
    double t2 = now_ms();
    for (int i = 0; i < g_nx; i++) cp_add_range(g_x[i].a, g_x[i].b, g_x[i].n);
    cp_run();
    double t3 = now_ms();
    restore_thread_regs(); tls_load(&g_tls_sv);
    fibers_restore_all();
    double t4 = now_ms();
    nvn_r1_cb_restore();
    double t5 = now_ms();
    unpark();
    g_ra_comp[1][0] += t2 - t1; g_ra_comp[1][1] += t3 - t2; g_ra_comp[1][2] += t4 - t3; g_ra_comp[1][3] += t5 - t4; g_ra_comp[1][4] += now_ms() - t5; g_ra_ncomp[1]++;
    *c = g_mctx;
    if (g_th_mismatch || g_fib_diff) LOG("r1: RA restore at fight frame %lld: %d threads not at their save wait, %d fibers not restored\n", g_ff, g_th_mismatch, g_fib_diff);
    if (g_ra_nr < 16384) { g_ra_r[g_ra_nr] = now_ms() - t0; g_ra_rh[g_ra_nr] = t1 - t0; g_ra_rp[g_ra_nr] = n; g_ra_nr++; }
}
/* Round 6, SSBU_RUNAHEAD_MODE=submit (experiment, needs a check of the pictures): no speculative pass at all. At the save point
 * the game's submission step (FUN 0x71037f0590: ends the render buffers recorded in the last real pass, records its own, submits
 * them) is CALLED directly with the arguments of its last call from the main loop; its picture is presented (pipe); then the
 * state is restored and the real pass runs (its own submission of the same buffers is not run on the GPU). Per tick: real pass
 * + save + submission + restore. Open: the render jobs of the next pass write data the submitted lists read at replay (the 0.3 %
 * of the picture of SSBU_RUNAHEAD_SKIP=2): that part may lag one frame. */
static ImportFn g_orig_submit;
static uint64_t g_sub_x0, g_sub_x1, g_sub_arr[16], g_sub_lr; static int g_sub_n, g_sub_ok, g_sub_calling; static long long g_sub_calls, g_sub_direct;
static void ra_submit_hook(Ctx *c, void *user) {      /* records the main loop's call */
    (void)user;
    if (!g_sub_calling && c->x[0] && c->x[2] <= 16) {
        g_sub_x0 = c->x[0]; g_sub_x1 = c->x[1]; g_sub_n = (int)c->x[2]; g_sub_lr = c->x[30];
        for (int i = 0; i < g_sub_n; i++) g_sub_arr[i] = rd64(g_sub_x1 + 8ull * (uint64_t)i);
        g_sub_ok = 1; g_sub_calls++;
        if (g_sub_calls <= 3 || g_sub_calls % 3000 == 0) LOG("r1: RA: submission step called from %llx: context %llx, %d buffers at %llx\n", (unsigned long long)g_sub_lr, (unsigned long long)g_sub_x0, g_sub_n, (unsigned long long)g_sub_x1);
    }
    g_orig_submit(c);
}
static void ra_direct_submit(Ctx *c) {
    Ctx t = *c;
    uint64_t sp = (c->x[31] - 0x4000) & ~15ull;          /* below the caller's frame (main's guest stack is saved / restored whole) */
    for (int i = 0; i < g_sub_n; i++) wr64(sp + 8ull * (uint64_t)i, g_sub_arr[i]);
    t.x[0] = g_sub_x0; t.x[1] = sp; t.x[2] = (uint64_t)g_sub_n; t.x[31] = sp - 0x100; t.x[30] = g_sub_lr;
    g_sub_calling = 1; g_orig_submit(&t); g_sub_calling = 0;
    g_sub_direct++;
}
static void ra_step(Ctx *c) {
    double t = now_ms();
    g_ra_kicks++;
    if (g_ra_fe_kind) { int k = g_ra_fe_kind - 1; g_rap[k][3] += t - g_ra_fe_end; g_rapn[k]++; g_ra_fe_kind = 0; }
    if (rgs_wanted()) { rgs_step(c); return; }            /* R2: the snapshot ring's rollback simulation instead of run-ahead */
    if (g_ra_phase == 1) {                               /* end of the speculative pass: its picture is presented; back to the save point */
        g_ra_spec_sum += t - g_ra_t_mark; g_ra_nspec++;
        ra_restore(c);
        g_ra_phase = 2; g_ra_t_mark = now_ms();
        return;
    }
    int was_quiet = g_ra_phase == 2;
    if (was_quiet) { g_ra_real_sum += t - g_ra_t_mark; g_ra_nreal++; }
    g_ra_phase = 0;
    int ok = 0;
    if (!g_ra_ready && (g_ra_kicks == 1 || g_ra_kicks % 300 == 0)) LOG("r1: RA: save point reached %lld times, fight frame %lld, ready-go %d\n", g_ra_kicks, g_ff, ra_fight_on());
    if (!g_ra_off && ra_fight_on()) {
        if (!g_ra_ready) {                               /* the first time: a full save, the shadow and the marks (one hitch) */
            double t0 = now_ms();
            g_save_failed = 0; g_ra_wd_pause = 1; g_rs_drop = 1;
            save(c); release(); g_rs_drop = 0;
            g_ra_wd_pause = 0;
            if (g_save_failed == 2) { g_ra_off = 1; LOG("r1: RA: first save not made (out of memory): run-ahead OFF\n"); return; }
            if (g_save_failed) return;
            g_ra_ready = 1; g_cycle = 1; ok = 1;
            LOG("r1: RA: first save (full, shadow filled, marks on) at fight frame %lld in %.1f ms\n", g_ff, now_ms() - t0);
            if (g_mark <= 0) { g_ra_off = 1; ok = 0; LOG("r1: RA: no marks (the game DLL with marks is not loaded): run-ahead OFF\n"); }
        } else ok = ra_save(c);
        if (!ok && g_ra_ready && !g_ra_off) { g_ra_skips++; if (g_ra_skips <= 20 || g_ra_skips % 100 == 0) LOG("r1: RA: save %lld skipped at fight frame %lld: thread %s not at a wait within %.1f ms\n", g_ra_skips, g_ff, g_ra_busy ? g_ra_busy : "?", g_ra_park_ms); }
    }
    if (!ok) { if (was_quiet) g_ra_after_quiet = 1; g_ra_t_mark = now_ms(); return; }
    g_ra_specs++;
    g_ra_phase = 1; g_ra_t_mark = now_ms();
    if (g_ra_submit_mode && g_sub_ok) {                  /* submit mode: the submission step now, then back to the save point at once */
        double ts = now_ms();
        ra_direct_submit(c);
        g_ra_spec_sum += now_ms() - ts; g_ra_nspec++;
        ra_restore(c);
        g_ra_phase = 2; g_ra_t_mark = now_ms();
    }
}
static ImportFn g_orig_kick2;
static void ra_kick(Ctx *c, void *user) {            /* hook on FUN 0x710354c720 (wait on a job counter): a point at its RETURN */
    (void)user;
    uint64_t lr = c->x[30];
    double tw = now_ms(); ULONG64 cy0 = 0, cy1 = 0; if (g_rgs_prof == 2) QueryThreadCycleTime(GetCurrentThread(), &cy0);
    g_orig_kick(c);
    if (g_rgs_prof == 2) { QueryThreadCycleTime(GetCurrentThread(), &cy1); g_rgp_wcyc = (double)(cy1 - cy0); }      /* (round 16) main's own cycles in the wait (jobs it runs, spins) */
    rgp_wait_note(lr, now_ms() - tw);
    if (lr == g_ra_site) ra_step(c);
}
/* The task workers are busy at the save point (the preparation jobs of the kick at 0x71037494f8 run for 10 ms and more),
 * but blocked and idle just before that kick. So they are HELD from that kick (H1) to the save point after the
 * submission (H2), in every pass: at H2 they are always in the same state (blocked at their idle wait, the kick's jobs
 * queued and not started, its event signaled and not consumed), which is what a save / restore needs. Cost: the kick's
 * jobs start after the submission instead of during it. A watchdog lets them go if H2 does not come within 200 ms. */
static HANDLE g_ra_wh[16]; static int g_ra_nwh; static volatile LONG g_ra_wh_on; static HANDLE g_ra_wd_ev; static long long g_ra_wh_fail, g_ra_wd_fired, g_ra_wh_double;
static void ra_workers_release(void) { if (InterlockedExchange(&g_ra_wh_on, 0)) for (int i = 0; i < g_ra_nwh; i++) ResumeThread(g_ra_wh[i]); g_ra_nwh = 0; }
static DWORD WINAPI ra_watchdog(void *p) {
    (void)p;
    for (;;) {
        WaitForSingleObject(g_ra_wd_ev, INFINITE);
        double t0 = now_ms();
        while (WaitForSingleObject(g_ra_wd_ev, 200) == WAIT_TIMEOUT) {
            if (g_ra_wd_pause == 1) continue;            /* (the first, full save takes seconds; R3: the safe point's waits) */
            if (g_ra_wd_pause == 2 && now_ms() - t0 < 10000) continue;      /* R3 online match: a slow pass must not let them go (10 s: H2 never came) */
            if (g_ra_wh_on) { g_ra_wd_fired++; ra_workers_release(); }
            break;
        }
    }
    return 0;
}
static long long g_fontwait_h1; static double g_fontwait_h1_ms;
TT_DEFV(ra_workers_hold, (void), (), 4)
static void ra_workers_hold_tt(void) {
    /* (crash phase, 2026-11-02) H1 holds the workers until H2. The HUD's font job, kicked earlier in the pass, waits for jobs of its own: held there, it was
     * still half done at the capture of H2, and a load of such a capture then crashed it later (f_710007f870, at a KO; 0 crashes with the Lua collector at
     * its place, whose ~1 ms gave the job time to end before H1). Now H1 first lets that job end (it ends in well under 2 ms; counted by the hook on
     * 0x710007f870 in rb_rollback.c): a cost only in passes where the HUD draws new glyphs. SSBU_RB_FONTWAIT=0: off; 2: the old hold-side wait. */
    if (g_fontwait == 1 && g_font_job_in > 0) { double t0 = now_ms(); g_fontwait_h1++; while (g_font_job_in > 0 && now_ms() - t0 < 3.0) SwitchToThread(); g_fontwait_h1_ms += now_ms() - t0; if (g_font_job_in > 0) g_font_job_in = 0; }
    Ctx *tc; const char *nm; HANDLE h; DWORD me = GetCurrentThreadId();
    /* (rb-8ms 2026-11-12, Smashville freezes: a TaskWorker asleep with its event signalled) H1 again while the previous H1's workers
     * are still held (no H2 between): the list was overwritten and those threads were never resumed. Now let go first, counted.
     * SSBU_RB_WHGUARD=0: as before. */
    { static int wg = -1; if (wg < 0) { const char *e = getenv("SSBU_RB_WHGUARD"); wg = !(e && e[0] == '0'); } if (wg && g_ra_wh_on) { g_ra_wh_double++; ra_workers_release(); } }
    g_ra_nwh = 0;
    /* (round 9) SSBU_RB_H1PAR (default 1, 0 = off): every task worker suspended first, then each one's place asked (GetThreadContext waits
     * until its suspend has landed: ~10 us for a worker asleep in the kernel, one after the other ~50 us per H1; together ~one). A worker
     * not blocked in a system call is let go as before; main takes no lock between the suspends and the questions. */
    static int h1par = -1; if (h1par < 0) { const char *e = getenv("SSBU_RB_H1PAR"); h1par = !(e && e[0] == '0'); }
    if (h1par) {
        HANDLE sh[16]; Ctx *sc[16]; int ns = 0;
        for (int i = 0; guest_thread_info(i, &tc, &nm, &h) && ns < 16; i++) {
            if (!h || !nm || !strstr(nm, "TaskWorker") || guest_thread_tid(i, h) == me) continue;
            if (SuspendThread(h) == (DWORD)-1) continue;
            sh[ns] = h; sc[ns] = tc; ns++;
        }
        for (int j = 0; j < ns; j++) {
            h = sh[j]; tc = sc[j];
            if ((g_hf_on != 1 || hf_work_safe()) && !th_blocked(h)) { ResumeThread(h); g_ra_wh_fail++; continue; }
            if (g_hf_on == 1 && !hf_work_safe() && !waiting_import(tc->in_import) && !th_blocked(h)) { ResumeThread(h); g_ra_wh_fail++; continue; }
            g_ra_wh[g_ra_nwh++] = h;
        }
        InterlockedExchange(&g_ra_wh_on, 1);
        SetEvent(g_ra_wd_ev);
        return;
    }
    for (int i = 0; guest_thread_info(i, &tc, &nm, &h) && g_ra_nwh < 16; i++) {
        if (!h || !nm || !strstr(nm, "TaskWorker") || guest_thread_tid(i, h) == me) continue;      /* (round 9: the name first, the id without a system call) */
        if (SuspendThread(h) == (DWORD)-1) continue;
        if ((g_hf_on != 1 || hf_work_safe()) && !th_blocked(h)) { ResumeThread(h); g_ra_wh_fail++; continue; }      /* busy: not held (that pass will likely skip its save) */
        if (g_hf_on == 1 && !hf_work_safe() && !waiting_import(tc->in_import) && !th_blocked(h)) { ResumeThread(h); g_ra_wh_fail++; continue; }      /* (rollback 8 ms) at a waiting import: no question to the kernel */
        g_ra_wh[g_ra_nwh++] = h;
    }
    InterlockedExchange(&g_ra_wh_on, 1);
    SetEvent(g_ra_wd_ev);
}
/* (round 11) SSBU_RB_KICKDEFER (default 1 = on, 0 = off): THE PREPARATION LISTS A / B OF A REAL PASS KICKED AFTER ITS CAPTURE. Their kicks (calls of
 * 0x7103549170 from 0x71037494f8 / 0x7103749594) come before the safe point H2, so every captured state held their jobs queued (H1 keeps the
 * workers from starting them before the capture). A ring load brought them back: the first re-run pass after a load waited at their join
 * (main itself ran model / animation jobs there: PMC profile r9_pmc_tc1, rer1-start) and the rest ran on the workers beside its logic, while
 * every other re-run pass skips both kicks (SSBU_RB_SIM_SKIP 16 / 32, proven exact) and has neither: the first re-run pass cost ~0.65 ms more
 * than the last (TaC 2.0 / 1.3). Now in a rollback match a real pass's list A / B kick is NOT made at its place: the context of the call is
 * kept and the kick made at the pacing wait's early go (rb_rollback.c, where H1's workers are let go: the jobs start at the same time as
 * before) or, failing that, right after H2's step; a ring load drops the kept ones (that pass is thrown away). Captured states then hold no
 * list A / B jobs, so after a load no pass runs them, as in the other re-run passes. The code between the kicks and H2 runs without them,
 * as in every re-run pass. */
static int rbg_on(void);
static Ctx g_ra_kd[4]; static int g_ra_nkd, g_ra_kd_sp; static long long g_ra_kd_n, g_ra_kd_early, g_ra_kd_late, g_ra_kd_drop, g_ra_kd_over;
static int ra_kd_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_KICKDEFER"); v = e ? atoi(e) : 1; } return v; }
static void ra_kd_flush(const Ctx *cur, int early) {      /* the kept kicks made now, in their order */
    for (int k = 0; k < g_ra_nkd; k++) {
        Ctx *s = &g_ra_kd[k];
        if (cur && s->x[31] > cur->x[31]) { g_ra_kd_sp++; s->x[31] = (cur->x[31] - 0x400) & ~15ull; }      /* (never seen: kept below the live frames) */
        g_orig_kick2(s);
        if (early) g_ra_kd_early++; else g_ra_kd_late++;
    }
    g_ra_nkd = 0;
}
static void ra_kd_drop(void) { g_ra_kd_drop += g_ra_nkd; g_ra_nkd = 0; }      /* (a ring load: that real pass is thrown away) */
/* (round 15, measure) SSBU_JOBSTAT=1: the job-group kicks of a match counted by target (x2: -1 any worker of the pool, i = the worker of
 * console core i; 0 with no thread of its own = the main thread's queue), by pool (x0 + 0x14) and by kicking thread (main or not) */
static int g_js_on = -1; static long long g_js[2][2][6], g_js_moved, g_js_lrn[64]; static DWORD g_js_main; static uint64_t g_js_lr[64]; static int g_js_lrt[64], g_js_nlr;
/* (round 16, DIAGNOSIS) SSBU_JOBTREE=<n>: the logic task tree of 0x710374c540.. (root list at 0x7105332648; node: +0 vtable, +8 job group,
 * +0x48 next sibling, +0x50 first child, +0x68 core, +0x6c ?, +0x70 mode: 1 skipped, 2 called at once by main, else kicked; a kicked
 * node's job 0x7103548240 runs vt[0x10] then walks its children the same way) logged at the first root kick of n fight passes */
static int g_jt_on = -1, g_jt_done;
static void jt_dump(uint64_t node, int depth, char *b, int *at, int cap) {
    for (int guard = 0; node && guard < 200 && *at < cap - 160; guard++) {
        uint64_t vt = rd64(node);
        *at += snprintf(b + *at, (size_t)(cap - *at), "\n    %*s%llx vt %llx run %llx core %d w3 %d mode %d", depth * 2, "", (unsigned long long)node, (unsigned long long)vt,
                        (unsigned long long)(vt ? rd64(vt + 0x10) : 0), (int)rd32(node + 0x68), (int)rd32(node + 0x6c), (int)(rd32(node + 0x70) & 0xff));
        uint64_t ch = rd64(node + 0x50); if (ch && depth < 12) jt_dump(ch, depth + 1, b, at, cap);
        node = rd64(node + 0x48);
    }
}
static void ra_kick2(Ctx *c, void *user) {           /* hook on FUN 0x7103549170 (kick of a job group): points BEFORE the call */
    (void)user;
    uint64_t lr = c->x[30];
    if (g_jt_on < 0) { const char *e = getenv("SSBU_JOBTREE"); g_jt_on = e ? atoi(e) : 0; }
    if (g_jt_on > 0 && lr == GA(0x710374c5b8ull) && ra_fight_on() && g_jt_done < g_jt_on) {
        static uint64_t lastnode; uint64_t head = rd64(GA(0x7105332648ull));
        if (c->x[0] - 8 == head || lastnode == 0) { static char b[24000]; int at = 0; g_jt_done++;
            if (g_jt_done == 1) for (int q = 0; q < 2; q++) { uint64_t vt = GA(q ? 0x71050b5268ull : 0x71050a0070ull);      /* (the logic walker's two node classes of SIM_PROF=2) */
                LOG("r1: JOBTREE walker node vt %llx: vt[0x10] %llx vt[0x18] %llx vt[0x20] %llx vt[0x28] %llx vt[0x30] %llx\n", (unsigned long long)vt, (unsigned long long)rd64(vt + 0x10),
                    (unsigned long long)rd64(vt + 0x18), (unsigned long long)rd64(vt + 0x20), (unsigned long long)rd64(vt + 0x28), (unsigned long long)rd64(vt + 0x30)); }
            jt_dump(head, 0, b, &at, (int)sizeof b); LOG("r1: JOBTREE pass kind %d fight frame %lld, this kick's node %llx:%s\n", g_ra_phase, g_ff, (unsigned long long)(c->x[0] - 8), b); }
        lastnode = c->x[0] - 8;
    }
    if (g_js_on < 0) { const char *e = getenv("SSBU_JOBSTAT"); g_js_on = e && atoi(e) > 0; }
    if (g_js_on > 0 && lr == g_ra_site) g_js_main = GetCurrentThreadId();      /* (the main thread makes the save-point kick) */
    if (g_js_on > 0 && ra_fight_on()) { int t = (int)(int32_t)c->x[2]; int k = t < 0 ? 0 : t < 4 ? t + 1 : 5; unsigned pl = rd32(c->x[0] + 0x14) & 1; g_js[pl][GetCurrentThreadId() == g_js_main][k]++; }
    /* (round 9) SSBU_RB_H1SKIP (default 1, 0 = off): no H1 in a re-run pass whose kick here is skipped (SSBU_RB_SIM_SKIP bit 16, preparation
     * list A: every re-run pass with the default masks and LASTLITE). H1 keeps the jobs of this kick from starting before the capture at H2;
     * with the kick skipped no job starts here, and a re-run pass is not captured at H2 (RECAP=7: the last one in the pacing wait, after
     * its jobs). It cost ~5 SuspendThread + GetThreadContext (~10 us each: the suspend has to land) per re-run pass (rb8ms/sysstack.py). */
    static int h1skip = -1; if (h1skip < 0) { const char *e = getenv("SSBU_RB_H1SKIP"); h1skip = !(e && e[0] == '0'); }
    if (lr == GA(0x71037494fcull) && g_ra_site == GA(0x7103749b24ull) && !g_ra_off && (g_ra_phase || ra_fight_on()) && !(h1skip && g_ra_phase == 2 && (rgs_skip_now() & 16))) {
        ra_workers_hold();      /* H1 */
        {   /* (hs10, test only) SSBU_RB_NET_TEST_H1=<fight frame>,<ms>: a slow pass at the first H1 from that fight frame on (the hold watchdog's case) */
            static long long tf = -2; static int tms;
            if (tf == -2) { const char *e = getenv("SSBU_RB_NET_TEST_H1"); tf = -1; if (e && *e) sscanf(e, "%lld,%d", &tf, &tms); }
            if (tf > 0 && g_ff >= tf && g_ra_phase == 0) { tf = -1; Sleep((DWORD)tms); LOG("r1: TEST: a slow pass of %d ms at fight frame %lld, after the workers' hold (watchdog releases so far %lld)\n", tms, g_ff, g_ra_wd_fired); }
        }
    }
    if (lr != g_ra_site && (lr == GA(0x71037494fcull) || lr == GA(0x7103749598ull)) && g_ra_phase == 0 && ra_kd_on() > 0 && g_ra_site == GA(0x7103749b24ull)
        && !g_ra_off && rbg_on() && ra_fight_on()) {      /* (round 11, SSBU_RB_KICKDEFER) kept for after the capture */
        if (g_ra_nkd >= 4) { g_ra_kd_over++; ra_kd_flush(c, 0); }
        g_ra_kd[g_ra_nkd++] = *c; g_ra_kd_n++; return;
    }
    if (lr == g_ra_site) { ra_step(c); if (g_ra_nkd && g_ra_phase == 0) ra_kd_flush(c, 0); if (g_ra_wh_on) { ra_workers_release(); SetEvent(g_ra_wd_ev); } g_ra_wd_pause = g_ra_wd_base; }      /* H2 (R3: rb_rollback.c pauses the watchdog while it runs here, and keeps the long limit during the match) */
    if ((g_ra_phase == 1 && g_ra_skip) || rgs_skip_now()) {      /* SSBU_RUNAHEAD_SKIP (experiment): job groups of the speculative pass whose result is thrown away (R2: SSBU_RB_SIM_SKIP, re-run passes but the last) */
        int prep = c->x[30] == GA(0x7103749b24ull) || c->x[30] == GA(0x710374b4f8ull) || c->x[30] == GA(0x710374b528ull) || c->x[30] == GA(0x710374b558ull), rend = c->x[30] == GA(0x710374c0d8ull);
        int logic = c->x[30] == GA(0x710374c398ull) || c->x[30] == GA(0x710374c5b8ull);
        int la = c->x[30] == GA(0x71037494fcull), lb = c->x[30] == GA(0x7103749598ull);      /* (R2) preparation lists A / B */
        int sk = g_ra_phase == 1 ? g_ra_skip : rgs_skip_now();
        if (((sk & 1) && prep) || ((sk & 2) && rend) || ((sk & 4) && logic) || (g_ra_phase == 2 && (((sk & 16) && la) || ((sk & 32) && lb)))) {
            if (rend && g_ra_phase == 2) {                    /* (R2) the culling job of the render list sets this byte; the main loop spins on it at 0x7103749f48 */
                uint64_t p = rd64(GA(0x71053365a8ull)); void r1_wrote(uint64_t a, uint64_t n);
                if (p) { r1_wrote(p + 0x140, 1); *(volatile uint8_t *)(uintptr_t)(p + 0x140) = 1; }
            }
            g_ra_skipped_kicks++; return;
        }
    }
    /* (round 15, TEST) SSBU_JOB_CORE0=1: in a fight, pool 0's job groups the main thread kicks for console core 0 (its own queue: only main
     * runs them, inside its job-counter waits; JOBSTAT r15h1: 12730 such kicks against 17012 for any worker) go to the shared queue: every
     * task worker may take them. =2: only those kicked from the place given by SSBU_JOB_CORE0_AT=<hex return address>. Measured (loop BF,
     * r15c0..c3): no gain (rollback tick 6.59 / 6.56 against 6.55 / 6.42, main's cpu per frame the same): the logic tasks of 0x710374c5a0
     * (~19 per pass, core 0 by their own setting) are kicked and waited for one after the other, main takes each one first. Not paired. */
    {   static int c0 = -1; static uint64_t c0at; if (c0 < 0) { const char *e = getenv("SSBU_JOB_CORE0"); c0 = e ? atoi(e) : 0; const char *a = getenv("SSBU_JOB_CORE0_AT"); c0at = a ? GA(strtoull(a, NULL, 16)) : 0; }
        if (c0 > 0 && (uint32_t)c->x[2] == 0 && !(rd32(c->x[0] + 0x14) & 1) && ra_fight_on() && (c0 == 1 || lr == c0at)) { c->x[2] = (uint64_t)-1 & 0xffffffffull; g_js_moved++; } }
    if (g_js_on > 0 && ra_fight_on()) { int t = (int)(int32_t)c->x[2]; int j; for (j = 0; j < g_js_nlr; j++) if (g_js_lr[j] == lr && g_js_lrt[j] == t) break;
        if (j == g_js_nlr && g_js_nlr < 64) { g_js_lr[j] = lr; g_js_lrt[j] = t; g_js_nlr++; } if (j < 64) g_js_lrn[j]++; }
    g_orig_kick2(c);
}
static void ra_line(Ctx *c, void *user) {           /* the fighters' frame line: a fight frame */
    (void)user;
    InterlockedIncrement(&g_ra_lines);
    if (g_ra_phase == 1 && (g_ra_skip & 8)) { g_ra_skipped_lines++; return; }      /* SSBU_RUNAHEAD_SKIP bit 8: a speculative pass's fighters do not run their frame (its result is thrown away) */
    g_orig_line(c);
}
static int g_rep_win;                                  /* (stability phase) >0 while the periodic report runs: only the newest samples */
static void ra_report(void); static int rbg_noring_now(void);
static int g_rgs_left;                                  /* (r1_ring.c) */
static void ra_frame_end(double te) {
    double fe = now_ms();
    if (g_ra_ready && g_t_poll > g_ra_t_mark && te > g_t_poll) { int k = g_ra_phase; if (k == 2 && g_rgs_left > 1) k = 1;      /* (online rollback: 1 = a re-run pass but the last) */ g_rap[k][0] += g_t_poll - g_ra_t_mark; g_rap[k][1] += te - g_t_poll; g_rap[k][2] += fe - te; g_ra_fe_end = fe; g_ra_fe_kind = k + 1; }
    g_ra_fe++;
    /* (0.2.39) in an ONLINE rollback match the periodic report is left out: it cost ~17 ms inside a tick every 1200 frames, a visible
     * stutter every 20 s on every stage (the players' 2026-11-05 evening: a 33 ms tick at exactly every 1200 frames); the match's
     * report is written at its end (rbg_report). The loop tests keep it (their scripts read it). SSBU_RB_REPORT_PERIODIC=1: always. */
    static int rep_per = -1; if (rep_per < 0) { const char *e = getenv("SSBU_RB_REPORT_PERIODIC"); rep_per = e && e[0] == '1'; }
    int r1_rb_paced(void); int rbn_loop(void);
    { static long long n; if (++n % 1200 == 0 && (g_ra_ready || rbg_noring_now()) && (rep_per || !r1_rb_paced() || rbn_loop())) {
        static int w = -1; if (w < 0) { const char *e = getenv("SSBU_RB_REPWIN"); w = e ? atoi(e) : 2400; }
        g_rep_win = w; ra_report(); g_rep_win = 0; } }      /* (stability phase) the periodic report: constant cost (see pct) */      /* (hs14: a match without the ring too) */
    if (InterlockedExchange(&g_ra_lines, 0) > 0) {      /* this iteration ran a fight frame: real or speculative (for tests\r1_ra_cmp.py) */
        if (g_ra_nkind >= g_ra_kcap) { g_ra_kcap = g_ra_kcap ? g_ra_kcap * 2 : 65536; g_ra_kind = realloc(g_ra_kind, (size_t)g_ra_kcap); }
        g_ra_kind[g_ra_nkind++] = g_ra_phase == 1 || (g_ra_phase == 2 && rgs_wanted()) ? 'S' : 'R';      /* (R2 simulation: a re-run pass = 'S') */
    }
}
static double pct(double *v, int n, int p) { static double wbuf[65536]; if (g_rep_win > 0 && n > g_rep_win) { int m = g_rep_win < 65536 ? g_rep_win : 65536; memcpy(wbuf, v + n - m, (size_t)m * sizeof *v); v = wbuf; n = m; } if (!n) return 0; qsort(v, (size_t)n, sizeof *v, cmp_d); return v[(size_t)n * p / 100 < (size_t)n ? (size_t)n * p / 100 : (size_t)n - 1]; }
static void ra_report(void) {
    if (g_js_on > 0 || g_js_moved) { char b[3000]; int at = 0; for (int j = 0; j < g_js_nlr && at < 2900; j++) at += snprintf(b + at, sizeof b - at, " %llx:%d %lld", (unsigned long long)g_js_lr[j], g_js_lrt[j], g_js_lrn[j]); b[at] = 0;
        LOG("r1: JOBSTAT kicks moved from core 0 to any worker (SSBU_JOB_CORE0) %lld; kicks by place:target count:%s\n", g_js_moved, b); }
    if (g_js_on > 0) for (int p = 0; p < 2; p++) LOG("r1: JOBSTAT pool %d kicks (fight): from main: any %lld, core0 %lld, core1 %lld, core2 %lld, core3 %lld, other %lld | from other threads: any %lld, core0 %lld, core1 %lld, core2 %lld, core3 %lld, other %lld\n", p,
        g_js[p][1][0], g_js[p][1][1], g_js[p][1][2], g_js[p][1][3], g_js[p][1][4], g_js[p][1][5], g_js[p][0][0], g_js[p][0][1], g_js[p][0][2], g_js[p][0][3], g_js[p][0][4], g_js[p][0][5]);
    if (g_ra <= 0) return;
    double ps = 0, pr = 0; for (int i = 0; i < g_ra_ns; i++) ps += (double)g_ra_sp[i]; for (int i = 0; i < g_ra_nr; i++) pr += (double)g_ra_rp[i];
    LOG("r1: RA report: %lld speculative passes, %lld saves skipped (a thread not at a wait or a job running), %lld kicks; %lld holds waited for running jobs (%.3f ms in all at saves); spec pass mean %.3f ms, real pass mean %.3f ms (wall, kick to kick)\n",
        g_ra_specs, g_ra_skips, g_ra_kicks, g_ra_fiber_waits, g_ra_fiber_wait_ms, g_ra_nspec ? g_ra_spec_sum / g_ra_nspec : 0, g_ra_nreal ? g_ra_real_sum / g_ra_nreal : 0);
    LOG("r1: RA save: median %.3f p99 %.3f ms (hold median %.3f p99 %.3f), %.0f pages mean; restore: median %.3f p99 %.3f ms (hold median %.3f p99 %.3f), %.0f pages mean; extras %.1f MB each way\n",
        pct(g_ra_s, g_ra_ns, 50), pct(g_ra_s, g_ra_ns, 99), pct(g_ra_sh, g_ra_ns, 50), pct(g_ra_sh, g_ra_ns, 99), g_ra_ns ? ps / g_ra_ns : 0,
        pct(g_ra_r, g_ra_nr, 50), pct(g_ra_r, g_ra_nr, 99), pct(g_ra_rh, g_ra_nr, 50), pct(g_ra_rh, g_ra_nr, 99), g_ra_nr ? pr / g_ra_nr : 0, g_xbytes / 1048576.0);
    LOG("r1: RA holds that failed (attempts): task worker not blocked %lld, audio thread not blocked %lld, other thread %lld, a job fiber running %lld; site %llx; workers busy at H1 %lld, watchdog releases %lld; kicks skipped in speculative passes %lld, fighters' frame lines skipped %lld (mask %d); command-buffer recordings saved %.1f KB (last)\n", g_ra_skip_why[0], g_ra_skip_why[1], g_ra_skip_why[2], g_ra_skip_why[3], (unsigned long long)g_ra_site, g_ra_wh_fail, g_ra_wd_fired, g_ra_skipped_kicks, g_ra_skipped_lines, g_ra_skip, g_ra_cb_bytes / 1024.0);
    for (int k = 0; k < 2; k++) if (g_ra_ncomp[k]) LOG("r1: RA %s parts (means, ms): map sweep %.3f, copy of the pages + extras (parallel) %.3f, fibers %.3f, command buffers %.3f, threads let go %.3f\n", k ? "restore" : "save",
        g_ra_comp[k][0] / g_ra_ncomp[k], g_ra_comp[k][1] / g_ra_ncomp[k], g_ra_comp[k][2] / g_ra_ncomp[k], g_ra_comp[k][3] / g_ra_ncomp[k], g_ra_comp[k][4] / g_ra_ncomp[k]);
    for (int k = 0; k < 3; k++) if (g_rapn[k]) LOG("r1: RA %s passes (%lld), means ms: pass start -> poll %.3f, poll -> frame end %.3f, frame end call %.3f, frame end -> save point %.3f\n",
        k == 0 ? "normal" : k == 1 ? "speculative" : "real", g_rapn[k], g_rap[k][0] / g_rapn[k], g_rap[k][1] / g_rapn[k], g_rap[k][2] / g_rapn[k], g_rap[k][3] / g_rapn[k]);
    static long long printed;
    for (long long i = printed; i < g_ra_nkind; i += 200, printed = i < g_ra_nkind ? i : g_ra_nkind) LOG("r1: RA kinds %lld: %.*s\n", i + 1, (int)(g_ra_nkind - i < 200 ? g_ra_nkind - i : 200), g_ra_kind + i);
    if (rgs_wanted()) rgs_report();
}
static void dc_copy_lock(int on);      /* (crash phase) below */
#include "r1_ring.c"                                  /* R2: the snapshot ring (rollback) */
#include "rb_rollback.c"                              /* R3: online rollback on the ring (SSBU_RB_NET) */
#include "rc_test.c"                                  /* (rb-8ms 14/11, TEST ONLY) SSBU_RC: reads of the model update counted */
#include "memo.c"                                     /* (rb-8ms 14/11) SSBU_RB_MEMO: exact memo of the model update in the re-run passes */
static void ra_init(void) {
    g_ra = 1;
    if (getenv("SSBU_RUNAHEAD_PARK_MS")) g_ra_park_ms = atof(getenv("SSBU_RUNAHEAD_PARK_MS"));
    g_ra_site = GA(0x7103749b24ULL);
    if (getenv("SSBU_RUNAHEAD_SITE")) g_ra_site = strtoull(getenv("SSBU_RUNAHEAD_SITE"), NULL, 16);
    if (getenv("SSBU_RUNAHEAD_SKIP")) g_ra_skip = atoi(getenv("SSBU_RUNAHEAD_SKIP"));
    { const char *m = getenv("SSBU_RUNAHEAD_MODE"); g_ra_submit_mode = m && !strcmp(m, "submit"); }
    if (g_ra_submit_mode) LOG("r1: RUN-AHEAD mode submit (no speculative pass; the submission step 71037f0590 is called at the save point): hook %s\n", hook_install(GA(0x71037f0590ull), ra_submit_hook, NULL, &g_orig_submit) ? "installed" : "FAILED");
    g_ra_wd_ev = CreateEventA(NULL, FALSE, FALSE, NULL); CloseHandle(CreateThread(NULL, 0, ra_watchdog, NULL, 0, NULL));
    g_park_ms = 20;
    g_mark = mark_bind(); if (!g_mark) g_mark = ls_bind();      /* R4: no marked DLL: the learned set (rb_learned.c) */
    int k = hook_install(GA(0x710354c720ull), ra_kick, NULL, &g_orig_kick) && hook_install(GA(0x7103549170ull), ra_kick2, NULL, &g_orig_kick2);
    int l = hook_install_name("_ZN7lua2cpp16L2CFighterCommon31sys_line_system_control_fighterEv", ra_line, NULL, &g_orig_line);
    {   /* (amd-dark-fighters) ra_init also runs for the rollback ring alone (ra_wanted = rgs_wanted() || run-ahead): the line
         * said "RUN-AHEAD on" in every Arena log although run-ahead was off, which misled a bug report. Same facts, honest
         * title: run-ahead itself is asked for only by SSBU_RUNAHEAD or graphics.ini runahead = on. */
        const char *e = getenv("SSBU_RUNAHEAD"); int gfx_runahead(void);
        int asked = e ? (e[0] && e[0] != '0') : gfx_runahead();
        LOG("r1: %s: marks %s; save point: the return of the job-counter wait 710354c720 called at 710374c028 (preparation done, before the render kick): %s; frame line counter: %s; park %.1f ms\n",
            asked ? "RUN-AHEAD on (one frame)" : "snapshot machinery for rollback on (run-ahead itself OFF: graphics.ini runahead = off, no SSBU_RUNAHEAD)",
            g_mark > 0 ? "yes" : asked ? "NO (run-ahead will stay off)" : "NO", k ? "installed" : "FAILED", l ? "installed or waiting" : "FAILED", g_ra_park_ms);
    }
    if (rgs_wanted() && rbg_on()) {                       /* R3: re-run passes skip the preparation kick (1); see below for what they no longer skip */
        /* (Arena, 2026-10-27) defaults 1 / 0 instead of 49 / 123. With 49 / 123 about 1 short run in 10 (loop bench, bot 3
         * frames late, to frame 600) crashed in nu::GraphicsDevice::Update (f_7103929760, read of 0xffff...) or ended in the
         * game's std::terminate (__cxa_pure_virtual in the render dispatch loop 0x7103816180). Bisection, up to 60 short runs
         * each (stopped at the first event): 0 / 0 clean in 65; 1 / 0 clean in 60; lists A/B (16 / 32) skipped: GD crash;
         * lite group 1 (camera) skipped: std::terminate; lite group 64 (effect emitter tick) skipped: GD crash; 2 / 8 cost
         * ~0.01 ms per pass, 16 / 32 are never called in re-runs. Cost of 1 / 0 against 49 / 123: ~+0.5 .. 1.3 ms on the
         * median rollback tick (re-run pass ~4.5 -> ~4.9 ms). SSBU_RB_SIM_SKIP / SSBU_RB_SIM_LITE: the old masks (test). */
        g_rgs_skip = getenv("SSBU_RB_SIM_SKIP") ? atoi(getenv("SSBU_RB_SIM_SKIP")) : 49;      /* (rollback 8 ms, 2026-11-01: speed first on this branch, the crashes noted above are open again; 1 / 0 is the stable pair) */
        /* 123 = 127 without group 4 (lighting): skipping the lighting callees in re-run passes left the fighters' colour
         * blend wrong for the rest of the match (magenta / green / yellow fighters, seen in every rollback fight; groups 1, 2,
         * 8, 16, 32, 64 checked one by one: colours right). Costs ~0.3 of the ~1.3 ms a re-run pass saves.
         * (2026-11-14, the owner's decision) 113 = 123 without groups 2 (UI) and 8 (render layers): they run again in the re-run passes
         * (measured ~0.01 ms per pass, pairs IDENTICAL); SSBU_RB_SIM_LITE=123: the old mask. */
        if (!getenv("SSBU_RB_SIM_LITE")) _putenv("SSBU_RB_SIM_LITE=113");
        hook_install(GA(0x71038fe690ull), rbg_gc_hook, NULL, &g_rbg_gc_orig);      /* (rollback 8 ms) rb_rollback.c */
        rbg_skipf_init();
        { const char *e = getenv("SSBU_RB_FONTWAIT"); g_fontwait = e ? atoi(e) : 1; if (g_fontwait || getenv("SSBU_RB_FONTDIAG")) hook_install(GA(0x710007f870ull), rbg_fd_hook, NULL, &g_fd_orig); }      /* (crash phase) */
        rbn_init();
        LOG("r1: RB NET on (R3 online rollback on the snapshot ring): kick skip mask in re-run passes %d\n", g_rgs_skip);
        rgs_lite_init(); }
    else if (rgs_wanted()) { if (getenv("SSBU_RB_SIM_SKIP")) g_rgs_skip = atoi(getenv("SSBU_RB_SIM_SKIP"));
        LOG("r1: RB SIM on (R2 snapshot ring): a rollback every %d real passes, k = 1..%d rotating, after %d captures; kick skip mask in re-run passes %d\n", g_rgs_n, g_rgs_k, g_rgs_warm, g_rgs_skip);
        rgs_lite_init(); }
    else {
        /* (issue #6, 2026-11-09) plain run-ahead: a 13.0.5 player's crash in nu::GraphicsDevice::Update (the render thread's
         * jemalloc cache broken, freed from 0x71037def40 next to the shader resource view destructors) is the family the
         * retainer fixes of the rollback (SSBU_RB_RETAINFIX a51c594, SSBU_RB_RETAINGEN 1b21fa4: a double release of a
         * destroyed view) cure in re-run passes; a speculative pass is the same kind of pass, so they are on here too.
         * The main loop, the save point and the skipped kicks were checked identical on a 13.0.5 dump (not the cause).
         * SSBU_RA_RETAINFIX=0: off in plain run-ahead (as before); SSBU_RB_RETAINFIX / RETAINGEN=0 turn each one off. */
        const char *e = getenv("SSBU_RA_RETAINFIX");
        if (!(e && e[0] == '0')) sd_init();
        else LOG("r1: RA retainer fixes off (SSBU_RA_RETAINFIX=0)\n");
    }
    atexit(ra_report);
}

/* ---------------------------------------------------------------- the hooks */
static ImportFn g_orig_frame_end;
static int g_postponed, g_k_run; static long long g_save_ff;
extern int g_r1_keep_fibers;
static double g_t_mark;
/* round 2 (3): per fight frame on main: poll -> frame-end entry (the logic step and what the loop does after it), the
 * frame end itself (present / acquire / tick / fence), and frame-end to frame-end; for normal frames and re-run frames.
 */
static double g_t_poll, g_t_fe_prev; static int g_fe_busy;
static double g_st[2][3]; static long long g_stn[2];
static void r1_stats_now(void);
void r1_stats_report(void) {
    static int done; if (done++) return;
    r1_stats_now();
}
static void r1_stats_now(void) {
    for (int k = 0; k < 2; k++) if (g_stn[k])
        LOG("r1: TIMING %s frames (%lld): poll -> frame end %.3f ms, frame end call %.3f ms, frame end -> frame end %.3f ms (means, main thread, wall)\n",
            k ? "re-run" : "normal", g_stn[k], g_st[k][0] / g_stn[k], g_st[k][1] / g_stn[k], g_st[k][2] / g_stn[k]);
}
static void r1_frame_end(Ctx *c, void *user) {
    (void)user;
    uint64_t lr = c->x[30];
    double te = now_ms();
    { extern volatile int g_rgp_seg; if (g_rgp_seg == 2) g_rgp_seg = 3; PMK_NOTE(); }
    int rerun = g_phase == 2;
    g_orig_frame_end(c);         /* (round 2 tried skipping the whole frame end in re-run frames: the game crashed in the first one) */
    if (lr != GA(0x7103747b7cull)) return;
    fib_reap_out();                                      /* (0.2.50) host fibers given up outside rollback sessions (r1_ring.c, SSBU_FIB_REAP_OUT) */
    if (g_ra > 0) { fls_index_find(); ra_frame_end(te); return; }         /* run-ahead (round 5): the save / restore is at the kick after the submission, not here */
    if (g_ff > 0 && g_t_poll > 0 && g_t_fe_prev > 0 && !g_fe_busy) { int k = rerun; g_st[k][0] += te - g_t_poll; g_st[k][1] += now_ms() - te; g_st[k][2] += te - g_t_fe_prev; g_stn[k]++; }
    g_t_fe_prev = te;
    { static long long nfe; if (++nfe % 600 == 0) { LOG("r1: (frame end %lld)\n", nfe); r1_stats_now(); } } { int ph = g_phase; static int last_ph; g_fe_busy = 0; (void)last_ph; last_ph = ph; }
    fls_index_find();
    if (g_ff > 0 && g_phase < 3) {
        int idle = fibers_idle();
        if (!idle && g_wait_idle && (g_phase == 0 || g_phase == 1) && g_ff >= g_target) { g_postponed++; if (g_busy_log > 0) g_busy_log--; return; }   /* a job is half done: the next frame end */
    }
    if (g_phase == 0 && g_ff >= g_target) {
        if (g_postponed) LOG("r1: save postponed %d frame end(s): a fiber was in the middle of a job\n", g_postponed);
        g_postponed = 0;
        if (g_mark > 0) { if (g_cycle == 0) save(c); else mark_save(c); }      /* (cycle 0: save() starts the marks itself) */
        else if (g_fast > 0 && g_cycle >= g_learn) { if (!g_nfp) fast_build(); if (g_fcheck) save(c); fast_save(c); } else save(c);
        g_phase = 1; g_fe_busy = 1; g_npad = 0; g_save_ff = g_ff; g_target = g_ff + g_k; g_t_mark = now_ms();
    } else if (g_phase == 1 && g_ff >= g_target) {
        if (g_postponed) LOG("r1: restore postponed %d frame end(s): a fiber was in the middle of a job\n", g_postponed);
        g_postponed = 0; g_k_run = (int)(g_ff - g_save_ff);
        g_t_pass1 = now_ms() - g_t_mark;
        if (g_mark > 0) mark_restore(c);
        else if (g_fast > 0 && g_cycle >= g_learn) fast_restore(c); else restore(c);
        g_phase = 2; g_fe_busy = 1; g_ipad = 0; g_ff = g_save_ff; g_target = g_ff + g_k_run; g_t_mark = now_ms();
        if (g_ar) LOG("r1: guest C heap: %llu allocations, %llu frees so far (counters inside the heap: rolled back too)\n", (unsigned long long)((uint64_t *)g_ar)[50], (unsigned long long)((uint64_t *)g_ar)[51]);
        LOG("r1: first pass %d frames in %.2f ms (%.2f ms per frame, wall, render included); %d pad polls recorded\n", g_k_run, g_t_pass1, g_t_pass1 / g_k_run, g_npad);
    } else if (g_phase == 2 && g_ff == g_target) {
        g_t_rerun = now_ms() - g_t_mark;
        LOG("r1: re-run %d frames in %.2f ms (%.2f ms per frame); %d of %d recorded pad polls given\n", g_k_run, g_t_rerun, g_t_rerun / g_k_run, g_ipad, g_npad);
        if (g_mark <= 0 && (!(g_fast > 0 && g_cycle >= g_learn) || g_fcheck)) verify();
        release(); g_fe_busy = 1;
        g_cycle++;
        if (g_cycle < g_c) { g_phase = 0; g_target = g_ff + g_p - g_k_run; } else { g_phase = 3; LOG("r1: done, %d cycles\n", g_cycle); fast_report(); mark_report(); if (g_prot > 0) prot_report(); r1_stats_report(); }
    }
}
/* nnhid.c, player 1's poll: ticks = fight frames since the last poll (0 before the fight). Returns 1 while the
 * re-run is replaying (the input sequence must not advance). */
int r1_poll(int ticks) {
    g_ff += ticks;
    g_t_poll = now_ms();
    { extern volatile int g_rgp_seg; g_rgp_seg = 2; PMK_NOTE(); }
    if (g_ra > 0 && rgs_wanted()) return rgs_poll();     /* R2 simulation: a re-run pass's poll does not advance it either */
    if (g_ra > 0) return g_ra_phase == 1;                 /* run-ahead: the speculative pass's poll does not advance the input sequence */
    return g_phase == 2 && g_ipad < g_npad;
}
/* nnhid.c, player 1's values just before they are written: recorded in the first pass, replaced in the re-run */
/* nnhid.c, port 2's values just before they are written (R3 online rollback only) */
void r1_pad_id(int id, uint64_t *b, int *lx, int *ly, int *rx, int *ry) { if (g_ra > 0 && rgs_wanted() && rbg_on()) rbg_pad(id, b, lx, ly, rx, ry); }
int r1_net_on(void) { return rbn_on() > 0; }
void r1_pad(uint64_t *b, int *lx, int *ly, int *rx, int *ry) {
    if (g_ra > 0 && rgs_wanted()) { rgs_pad(b, lx, ly, rx, ry); return; }      /* R2 simulation: recorded per pass, given again in its re-run */
    if (g_ra > 0) {                                       /* run-ahead: the speculative pass gets player 1's last real values */
        if (g_ra_phase == 1) { *b = g_ra_pad.b; *lx = g_ra_pad.lx; *ly = g_ra_pad.ly; *rx = g_ra_pad.rx; *ry = g_ra_pad.ry; }
        else { PadRec r = {*b, *lx, *ly, *rx, *ry}; g_ra_pad = r; }
        return;
    }
    if (g_phase == 1 && g_npad < 8192) { PadRec r = {*b, *lx, *ly, *rx, *ry}; g_pad[g_npad++] = r; }
    else if (g_phase == 2 && g_ipad < g_npad) { PadRec r = g_pad[g_ipad++]; *b = r.b; *lx = r.lx; *ly = r.ly; *rx = r.rx; *ry = r.ry; }
}
void r1_init(void) {
    if (!r1_on()) return;
    if (getenv("SSBU_R1_PARK_MS")) g_park_ms = atoi(getenv("SSBU_R1_PARK_MS"));
    AddVectoredExceptionHandler(1, r1_veh);
    if (!g_lbveh_added) { g_lbveh_added = 1; AddVectoredExceptionHandler(1, lb_veh); }      /* (0.2.38) the shadow handler from the start, before r1_veh */
    atexit(r1_stats_report);
    g_audio_free = getenv("SSBU_R1_AUDIO_FREE") != NULL; g_async_cap = 65536; g_async = malloc(g_async_cap * sizeof *g_async);
    g_mark = getenv("SSBU_R1_MARK") != NULL;
    g_prot = getenv("SSBU_R1_MARK_PROT") != NULL; if (g_prot) AddVectoredExceptionHandler(1, prot_veh); g_mcheck = getenv("SSBU_R1_MARK_CHECK") != NULL; if (g_mark && !mark_bind()) g_mark = 0;
    g_fast = getenv("SSBU_R1_FAST") != NULL; g_fcheck = getenv("SSBU_R1_FAST_CHECK") != NULL; if (getenv("SSBU_R1_LEARN")) g_learn = atoi(getenv("SSBU_R1_LEARN"));
    { extern int (*g_r1_fiber_out)(void); extern void (*g_r1_fiber_dead)(void *fiber); if (fo_on()) { g_r1_fiber_out = r1_fiber_out; g_r1_fiber_dead = r1_fiber_dead; } }      /* (0.2.50) os_threads.c */
    g_r1_keep_fibers = 1; g_wait_idle = getenv("SSBU_R1_WAIT_IDLE") != NULL; g_busy_log = g_wait_idle ? 3 : 0;
    ls_init();                                          /* R4: the presentation pool of the learned-set save */
    if (ra_wanted()) ra_init(); else g_ra = 0;
    int id = hook_install(GA(0x710386fc30ull), r1_frame_end, NULL, &g_orig_frame_end);
    LOG("r1: SSBU_R1 save at fight frame %d, %d frames, every %d frames, %d cycles; hook on the frame end 710386fc30: %s\n", g_n, g_k, g_p, g_c, id ? "installed" : "FAILED");
}

/* ---------------------------------------------------------------- the guest C heap inside the snapshot (SSBU_R1 only)
 * Normally guest malloc / new go to the host CRT heap (boot.c): that memory is outside every saved range, and a block
 * freed during the K frames would come back as a dangling pointer after the restore. With SSBU_R1 the malloc family
 * is served from one reservation whose allocator state (bump pointer, free lists) lives in its own first page, so the
 * save / restore rolls the guest C heap back with everything else. Power-of-two classes, 16-byte header before the
 * payload: [block start, class]. Blocks made before (by the CRT) are recognised by address and freed by the CRT. */
#define AR_SIZE (32ull << 30)
typedef struct { uint64_t bump, committed; uint64_t head[48]; uint64_t allocs, frees; } ArHdr;
static SRWLOCK g_ar_lock = SRWLOCK_INIT;
#define ARH ((ArHdr *)g_ar)
static uint64_t ar_committed(void) {
    if (!g_ar) return 0;
    AcquireSRWLockShared(&g_ar_lock); uint64_t c = ARH->committed; ReleaseSRWLockShared(&g_ar_lock);
    return c;
}
static int in_arena(const void *p) { return g_ar && (const uint8_t *)p >= g_ar && (const uint8_t *)p < g_ar + AR_SIZE; }
static void *ar_alloc(size_t n, size_t align) {
    if (align < 16) align = 16;
    size_t need = n + 16 + (align > 16 ? align : 0);
    int cl = 0; while ((32ull << cl) < need) cl++;
    AcquireSRWLockExclusive(&g_ar_lock);
    uint8_t *b;
    if (ARH->head[cl]) { b = g_ar + ARH->head[cl]; ARH->head[cl] = *(uint64_t *)b; }
    else {
        uint64_t sz = 32ull << cl, off = (ARH->bump + 31) & ~31ull;
        if (off + sz > AR_SIZE) { ReleaseSRWLockExclusive(&g_ar_lock); return NULL; }
        if (off + sz > ARH->committed) {
            uint64_t to = (off + sz + (1u << 20) - 1) & ~(uint64_t)((1u << 20) - 1);
            if (!VirtualAlloc(g_ar + ARH->committed, to - ARH->committed, MEM_COMMIT, PAGE_READWRITE)) { ReleaseSRWLockExclusive(&g_ar_lock); return NULL; }
            ARH->committed = to;
        }
        ARH->bump = off + sz; b = g_ar + off;
    }
    ARH->allocs++;
    ReleaseSRWLockExclusive(&g_ar_lock);
    uint8_t *p = (uint8_t *)(((uintptr_t)b + 16 + align - 1) & ~(uintptr_t)(align - 1));
    ((uint64_t *)p)[-2] = (uint64_t)(uintptr_t)b; ((uint64_t *)p)[-1] = (uint64_t)cl;
    return p;
}
static size_t ar_usable(void *p) { uint8_t *b = (uint8_t *)(uintptr_t)((uint64_t *)p)[-2]; return (32ull << ((uint64_t *)p)[-1]) - (size_t)((uint8_t *)p - b); }
static void ar_free(void *p) {
    if (!p) return;
    if (!in_arena(p)) { _aligned_free(p); return; }
    uint8_t *b = (uint8_t *)(uintptr_t)((uint64_t *)p)[-2]; int cl = (int)((uint64_t *)p)[-1];
    AcquireSRWLockExclusive(&g_ar_lock);
    *(uint64_t *)b = ARH->head[cl]; ARH->head[cl] = (uint64_t)(b - g_ar); ARH->frees++;
    ReleaseSRWLockExclusive(&g_ar_lock);
}
#define RA0 (c->x[0])
#define RA1 (c->x[1])
#define RA2 (c->x[2])
static void r_malloc(Ctx *c) { c->x[0] = (uint64_t)(uintptr_t)ar_alloc(RA0 ? RA0 : 1, 16); }
static void r_free(Ctx *c) { ar_free((void *)(uintptr_t)RA0); }
static void r_calloc(Ctx *c) { size_t n = (size_t)(RA0 * RA1); void *p = ar_alloc(n ? n : 1, 16); if (p) memset(p, 0, n); c->x[0] = (uint64_t)(uintptr_t)p; }
static void r_realloc(Ctx *c) {
    void *o = (void *)(uintptr_t)RA0; size_t n = RA1 ? (size_t)RA1 : 1;
    if (!o) { c->x[0] = (uint64_t)(uintptr_t)ar_alloc(n, 16); return; }
    size_t old = in_arena(o) ? ar_usable(o) : _aligned_msize(o, 16, 0);
    if (in_arena(o) && n <= old) { c->x[0] = RA0; return; }
    void *p = ar_alloc(n, 16);
    if (p) { memcpy(p, o, old < n ? old : n); ar_free(o); }
    c->x[0] = (uint64_t)(uintptr_t)p;
}
static void r_aligned_alloc(Ctx *c) { c->x[0] = (uint64_t)(uintptr_t)ar_alloc(RA1 ? RA1 : 1, RA0); }
static void r_new_aligned(Ctx *c) { c->x[0] = (uint64_t)(uintptr_t)ar_alloc(RA0 ? RA0 : 1, RA1); }
static void r_posix_memalign(Ctx *c) { void *p = ar_alloc(RA2 ? RA2 : 1, RA1); wr64(RA0, (uint64_t)(uintptr_t)p); c->x[0] = p ? 0 : 12; }
static void r_usable_size(Ctx *c) { void *p = (void *)(uintptr_t)RA0; c->x[0] = !p ? 0 : in_arena(p) ? ar_usable(p) : _aligned_msize(p, 16, 0); }


/* (rb-8ms round 8) SSBU_HOSTMEM (default 2, see hm_mode; 0 = as before): the guest's memcpy / memmove / memset stay these host functions (native copy,
 * the pages of the range marked) instead of the SDK code lifted from sdk.elf that nnsdk2.c install_lifted puts over them: the lifted
 * loop moves 32 bytes per step through guest registers, each 16-byte store reading the old bytes for SSBU_R1_MARKCMP and the flags
 * written to Ctx (PMC profile r8_pmc_tc4: ~3% of the cycles of real and re-run passes in the lifted SDK code). Same bytes in guest
 * memory; the marks are a superset of the lifted code's (every page of the range, not only the changed ones). Only when the ring's
 * marks are on (these handlers registered, g_r1_hostmem_ok). */
int g_r1_hostmem_ok;
int r1_hostmem_keep(const char *name) {        /* nnsdk2.c install_lifted: 1 = keep the host handler of this import */
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_HOSTMEM"); on = !(e && e[0] == '0'); }      /* (1 / 2: see m_memcpy) */
    return on && g_r1_hostmem_ok && (!strcmp(name, "memcpy") || !strcmp(name, "memmove") || !strcmp(name, "memset"));
}
static void r1_mark_range(uint64_t a, uint64_t n) {
    if (!n || !r1_n1) return;
    for (uint64_t p = a & ~(uint64_t)(PG - 1); p < a + n; p += PG) {
        uint64_t o = p - r1_lo1;
        if (o < r1_n1) r1_m1[o >> 12] = 1;
        else { o = p - WIN2; if (o < r1_n2) r1_m2[o >> 12] = 1; }
    }
}
/* (round 8) SSBU_HOSTMEM=2 (default): like SSBU_R1_MARKCMP for these copies: per page piece of the destination, the piece is written and
 * its page marked only when its bytes change (memcmp first); an overlapping memcpy / memmove is done whole with every page marked.
 * =1: every page of the range marked (SIM_VERIFY r8_hmv: +8% pages compared against the lifted code). */
static int g_hm_mode = -1;
static int hm_mode(void) { if (g_hm_mode < 0) { const char *e = getenv("SSBU_HOSTMEM"); g_hm_mode = e && e[0] ? atoi(e) : 2; } return g_hm_mode; }
/* a changed piece (inside one page) of a host memcpy / memset, marked as the game DLL's stores are: after it was written, its blocks in the table */
static void hm_mark(uint64_t d, uint64_t n) {
    if (g_blocks) bt_mark(d, n); else r1_mark_range(d, 1);
}
/* (26/12, OpenSmash's match 14 crash) the pages a copy writes are taken (lb_open) before it: a write that faults on a page still read-only
 * can come back from Windows without the upper halves of the ymm registers, and a 32-byte copy then goes on with zeros (upper_halves.h) */
static void lb_open(uint64_t a, uint64_t n);
static void hm_copy(uint64_t d, uint64_t s, uint64_t n) {
    while (n) {
        uint64_t piece = PG - (d & (PG - 1)); if (piece > n) piece = n;
        if (memcmp((void *)(uintptr_t)d, (void *)(uintptr_t)s, (size_t)piece)) { lb_open(d, piece); memcpy((void *)(uintptr_t)d, (void *)(uintptr_t)s, (size_t)piece); hm_mark(d, piece); }
        d += piece; s += piece; n -= piece;
    }
}
static void hm_set(uint64_t d, int v, uint64_t n) {
    while (n) {
        uint64_t piece = PG - (d & (PG - 1)); if (piece > n) piece = n;
        const uint8_t *q = (const uint8_t *)(uintptr_t)d;
        if (q[0] != (uint8_t)v || (piece > 1 && memcmp(q, q + 1, (size_t)piece - 1))) { lb_open(d, piece); memset((void *)(uintptr_t)d, v, (size_t)piece); hm_mark(d, piece); }
        d += piece; n -= piece;
    }
}
static int hm_apart(uint64_t d, uint64_t s, uint64_t n) { return d + n <= s || s + n <= d; }
static void m_memcpy(Ctx *c) { if (hm_mode() >= 2 && hm_apart(c->x[0], c->x[1], c->x[2])) { hm_copy(c->x[0], c->x[1], c->x[2]); return; }
    lb_open(c->x[0], c->x[2]); r1_mark_range(c->x[0], c->x[2]); memcpy((void *)(uintptr_t)c->x[0], (void *)(uintptr_t)c->x[1], (size_t)c->x[2]); }
static void m_memmove(Ctx *c) { if (hm_mode() >= 2 && hm_apart(c->x[0], c->x[1], c->x[2])) { hm_copy(c->x[0], c->x[1], c->x[2]); return; }
    lb_open(c->x[0], c->x[2]); r1_mark_range(c->x[0], c->x[2]); memmove((void *)(uintptr_t)c->x[0], (void *)(uintptr_t)c->x[1], (size_t)c->x[2]); }
static void m_memset(Ctx *c) { if (hm_mode() >= 2) { hm_set(c->x[0], (int)c->x[1], c->x[2]); return; }
    lb_open(c->x[0], c->x[2]); r1_mark_range(c->x[0], c->x[2]); memset((void *)(uintptr_t)c->x[0], (int)c->x[1], (size_t)c->x[2]); }
static uint8_t *g_dc_unused;                           /* window 1: 1 = the game decommitted the page (no VirtualQuery per page: ~1 ms each in this region) */
static void dc_set(void *p, size_t n, int v) {
    if (!g_dc || !g_win1) return;
    uint8_t *a = (uint8_t *)p;
    if (a < g_win1 || a >= g_win1 + g_wn1) return;
    size_t i0 = (size_t)(a - g_win1) >> 12, i1 = (size_t)(a + n - g_win1 + PG - 1) >> 12;
    if (i1 > (g_wn1 >> 12)) i1 = g_wn1 >> 12;
    memset(g_dc + i0, v, i1 - i0);
}
/* (crash phase, 2026-11-03) DECOMMITS AND THE RING'S COPIES. A capture lists the pages written (sweep) and then copies them; a load copies pages back. A guest
 * thread the hold did not stop (never held: the opus decoder; or one taken as blocked) that decommits a page in between made the main thread read or write a
 * page that is no longer there (crash in cp_page_nt / cp_part, ~1 loop run in 20). Now the decommit (nnsdk.c) waits on this lock while a capture or load copies
 * (r1_ring.c); a held thread never holds it (it is taken inside a non-waiting import). The thread that had to wait is named in the log. SSBU_RB_DCLOCK=0: off. */
static SRWLOCK g_dc_lock = SRWLOCK_INIT; static int g_dc_lock_on = -1; static volatile LONG g_dc_waits;
void r1_dc_begin(void) {
    if (g_dc_lock_on < 0) { const char *e = getenv("SSBU_RB_DCLOCK"); g_dc_lock_on = !(e && e[0] == '0'); }
    if (!g_dc_lock_on) return;
    if (!TryAcquireSRWLockShared(&g_dc_lock)) {
        const char *guest_thread_name_of(DWORD tid); const char *nm = guest_thread_name_of(GetCurrentThreadId());
        if (InterlockedIncrement(&g_dc_waits) <= 20) LOG("r1: RING: a decommit by %s waited for a capture / load copy\n", nm ? nm : "a host thread");
        AcquireSRWLockShared(&g_dc_lock);
    }
}
void r1_dc_end(void) { if (g_dc_lock_on > 0) ReleaseSRWLockShared(&g_dc_lock); }
static int rg_dc_try_excl(void) { return g_dc_lock_on > 0 && TryAcquireSRWLockExclusive(&g_dc_lock); }      /* (round 12, SSBU_RB_LOADWARM) no decommit while the warm thread reads */
static void rg_dc_rel_excl(void) { ReleaseSRWLockExclusive(&g_dc_lock); }
/* (2026-11-09, run cssm9) a BLOCK: a TaskWorker inside the decommit (shared lock taken, then stuck in ZwFreeVirtualMemory, cpu 0) and the main
 * thread waiting for the lock exclusive at a capture (Squad Strike fighter change): both games frozen for minutes. Now the capture / load waits
 * at most SSBU_RB_DCLOCK_MS (default 50) and then copies without the lock (as SSBU_RB_DCLOCK=0), logged; SSBU_RB_DCLOCK_MS=0: waits forever. */
static int g_dc_got, g_dc_wait_ms = -1; static long g_dc_timeouts;
static void dc_copy_lock(int on) {
    if (g_dc_lock_on < 0) { const char *e = getenv("SSBU_RB_DCLOCK"); g_dc_lock_on = !(e && e[0] == '0'); }
    if (!g_dc_lock_on) return;
    if (!on) { if (g_dc_got) ReleaseSRWLockExclusive(&g_dc_lock); g_dc_got = 0; return; }
    if (g_dc_wait_ms < 0) { const char *e = getenv("SSBU_RB_DCLOCK_MS"); g_dc_wait_ms = e && *e ? atoi(e) : 50; }
    if (!g_dc_wait_ms) { AcquireSRWLockExclusive(&g_dc_lock); g_dc_got = 1; return; }
    double t0 = now_ms();
    while (!(g_dc_got = TryAcquireSRWLockExclusive(&g_dc_lock) != 0)) {
        if (now_ms() - t0 > g_dc_wait_ms) {
            if (++g_dc_timeouts <= 20 || g_dc_timeouts % 100 == 0) LOG("r1: RING: a decommit holds the copy lock for more than %d ms (%ld times so far): this copy runs without it\n", g_dc_wait_ms, g_dc_timeouts);
            return;
        }
        SwitchToThread();
    }
}
static struct { uint64_t a, n; long long f; DWORD tid; ULONGLONG ms; char dc; } g_dch[1024]; static volatile LONG g_dch_n, g_dch_rn;
static void dch_note(void *p, size_t n, int dc) {       /* (stability phase) history: the game's commits / decommits in 0..511, releases in 512..1023 */
    long long rbn_now(void); int i = dc == 2 ? 512 + ((InterlockedIncrement(&g_dch_rn) - 1) & 511) : (InterlockedIncrement(&g_dch_n) - 1) & 511;
    g_dch[i].a = (uint64_t)(uintptr_t)p; g_dch[i].n = n; g_dch[i].f = rbn_now(); g_dch[i].tid = GetCurrentThreadId(); g_dch[i].ms = GetTickCount64(); g_dch[i].dc = (char)dc;
}
static void dch_print(uint64_t addr) {
    int tot = g_dch_n < 512 ? (int)g_dch_n : 512, totr = g_dch_rn < 512 ? (int)g_dch_rn : 512, shown = 0; ULONGLONG now = GetTickCount64();
    for (int j = 0; j < tot + totr && shown < 12; j++) { int i = j < tot ? (int)((g_dch_n - 1 - j) & 511) : 512 + (int)((g_dch_rn - 1 - (j - tot)) & 511);
        if (addr >= g_dch[i].a && addr < g_dch[i].a + g_dch[i].n) { shown++; const char *guest_thread_name_of(DWORD tid); const char *nm = guest_thread_name_of(g_dch[i].tid);
            LOG("r1: CRASH address history: %s %llx + %llx at net frame %lld by %s, %.1f s ago\n", g_dch[i].dc == 3 ? "given back, KEPT COMMITTED (SSBU_RB_DCDEFER)" : g_dch[i].dc == 2 ? "RELEASED" : g_dch[i].dc ? "DECOMMITTED" : "committed", (unsigned long long)g_dch[i].a, (unsigned long long)g_dch[i].n,
                g_dch[i].f, nm ? nm : "a host thread", (now - g_dch[i].ms) / 1000.0); } }
    if (!shown) LOG("r1: CRASH address history: none of the last %d game commits / decommits covers it\n", tot);
}
void r1_on_decommit(void *p, size_t n) {
    {   static int lg = -1; static volatile LONG k; if (lg < 0) { const char *e = getenv("SSBU_RB_DCLOG"); lg = e && e[0] == '1'; }      /* (TEST) every game decommit */
        long long rbn_now(void); if (lg && rbn_now() > 0 && InterlockedIncrement(&k) <= 2000) { const char *guest_thread_name_of(DWORD tid); const char *nm = guest_thread_name_of(GetCurrentThreadId());
            uint8_t *a = (uint8_t *)p; LOG("r1: DCLOG decommit %s+%llx size %zx at net frame %lld by %s\n", g_win1 && a >= g_win1 && a < g_win1 + g_wn1 ? "window1" : "addr", (unsigned long long)(g_win1 && a >= g_win1 && a < g_win1 + g_wn1 ? (uint64_t)(a - g_win1) : (uint64_t)(uintptr_t)a), n, rbn_now(), nm ? nm : "host"); } }
    dch_note(p, n, 1); lb_open((uint64_t)(uintptr_t)p, n); r1_mark_range((uint64_t)(uintptr_t)p, n); ls_range((uint64_t)(uintptr_t)p, n, 1); dc_set(p, n, 1); }
void dch_print_fwd(uint64_t a) {
    dch_print(a);
    for (int i = 0; i < g_nr; i++) if (a >= (uint64_t)(uintptr_t)g_r[i].a && a < (uint64_t)(uintptr_t)g_r[i].a + g_r[i].n)
        LOG("r1: CRASH address is in extra %d of the state (%p + %zx): copied whole at each capture\n", i, (void *)g_r[i].a, g_r[i].n);
}
void r1_mem_note(void *p, size_t n, int kind) {          /* kind 2: released (MEM_RELEASE); n 0 = the whole allocation (its first region's size) */
    if (!p) return;
    if (!n) { MEMORY_BASIC_INFORMATION m; if (VirtualQuery(p, &m, sizeof m)) n = m.RegionSize; }
    dch_note(p, n, kind);
}
void r1_on_commit(void *p, size_t n) {
    dch_note(p, n, 0);
    lb_open((uint64_t)(uintptr_t)p, n);                  /* (0.2.11) the lazy base: pages taken before they change (rb lazy base, r1_ring.c) */
    dc_set(p, n, 0);
    ls_range((uint64_t)(uintptr_t)p, n, 2);              /* R4: new pages of a fight read-only (their first write faults) */
    uint8_t *a = (uint8_t *)p;
    if (g_blk1 && n && a >= g_win1 && a < g_win1 + g_wn1) blk1_add((size_t)(a - g_win1) >> 12, ((size_t)(a - g_win1) + n + PG - 1) >> 12);      /* round 5: the sweep covers it */
}
/* (0.2.77, field crashes ssbu_game_r1.dll +17696a81 / +15ef645e of 0.2.74, 26/11) DECOMMITS KEPT BACK DURING A ROLLBACK MATCH.
 * The game's allocator (jemalloc) gives pages back with nn::os::FreeMemoryPages from whatever thread frees (here: nus3::audio
 * update). In both crashes the sound thread decommitted a range the main thread used right after (a fiber's guest stack; a job's
 * data), at the net frame of a ring load / once per re-run of the same frames: the decommit came from a thread whose view of the
 * heap was not the restored one (cause not proven: see HANDOFF_RB_LOAD_THREADS), and the page fault killed the game.
 * Now, while a rollback match runs (rb_rollback.c g_rbg_in_match 1 with the ring), a FreeMemoryPages of window 1 leaves the pages
 * COMMITTED and their bytes as they are (nothing written: the ring sees no change); a page map notes them (bit 0: given back now,
 * bit 1: given back at least once in this match). When the game commits such pages again (AllocateMemoryPages) they are cleared
 * first, as a fresh commit gives zero pages (also after a load that brought back a frame from before an earlier clear: bit 1).
 * At the match's end the pages still given back stay committed until the game takes them again (=1: decommitted for real, 0.2.77-0.2.84).
 * Outside a rollback match, outside window 1, or with the run list full: decommitted as before. SSBU_RB_DCDEFER=0: off (as 0.2.76).
 * (0.2.85, field crashes 2f645036 / 412f4f16 of 0.2.83, ssbu_game_r1.dll +1051b4c7 / +e8382a9) DEFAULT 2. With =1 the decommit at the
 * match's end hit pages the game still used: a fiber's guest stack given back at net frame 4377 (or 882) and brought back in use by a
 * ring load (the page is in an extra of the state, copied whole at each capture), never given back again in the frames that counted:
 * the bit stayed on, dfr_flush decommitted it and the next switch to that fiber read a decommitted page (2-13 s after the match).
 * =2 keeps those pages committed with the bytes the game sees; a later AllocateMemoryPages over them clears them (bit 1), as the
 * fresh commit after a real decommit would: same contents for the game in every case, without the fault. Cost: the pages still
 * given back at the end stay committed (12.6 / 21.8 MB in the two crash logs) until the game takes them again. */
void r1_wrote(uint64_t a, uint64_t n);
static uint8_t *g_dfr; static uint32_t (*g_dfr_run)[2]; static size_t g_dfr_nrun, g_dfr_cap; static SRWLOCK g_dfr_lock = SRWLOCK_INIT; static int g_dfr_on = -1;
static long long g_dfr_calls, g_dfr_pg, g_dfr_zero, g_dfr_zcalls, g_dfr_flushpg, g_dfr_full, g_dfr_now, g_dfr_peak;
static int dfr_mode(void) { if (g_dfr_on < 0) { const char *e = getenv("SSBU_RB_DCDEFER"); g_dfr_on = e && *e ? atoi(e) : 2; } return g_dfr_on; }
static int dfr_pages(void *p, size_t n, size_t *i0, size_t *i1) {         /* the pages of window 1 the range covers (whole pages only) */
    uint8_t *a = (uint8_t *)p;
    if (!g_win1 || !n || a < g_win1 || a >= g_win1 + g_wn1 || ((uintptr_t)a & (PG - 1)) || (n & (PG - 1)) || n > (size_t)(g_win1 + g_wn1 - a)) return 0;
    *i0 = (size_t)(a - g_win1) >> 12; *i1 = *i0 + (n >> 12); return 1;
}
int r1_dc_defer(void *p, size_t n) {                     /* nnsdk.c os_FreeMemoryPages: 1 = kept committed (nothing else to do) */
    if (dfr_mode() <= 0 || g_rbg_in_match != 1 || g_rbg_noring) return 0;
    size_t i0, i1; if (!dfr_pages(p, n, &i0, &i1)) return 0;
    AcquireSRWLockExclusive(&g_dfr_lock);
    int ok = g_rbg_in_match == 1;
    if (ok && !g_dfr) { g_dfr = calloc(g_wn1 >> 12, 1); ok = g_dfr != NULL; }
    if (ok && g_dfr_nrun >= g_dfr_cap) {
        size_t nc = g_dfr_cap ? g_dfr_cap * 2 : 4096; void *q = nc <= (1u << 22) ? realloc(g_dfr_run, nc * sizeof *g_dfr_run) : NULL;
        if (q) { g_dfr_run = q; g_dfr_cap = nc; } else ok = 0;
    }
    if (ok) {
        for (size_t i = i0; i < i1; i++) { if (!(g_dfr[i] & 1)) g_dfr_now++; g_dfr[i] |= 3; }
        g_dfr_run[g_dfr_nrun][0] = (uint32_t)i0; g_dfr_run[g_dfr_nrun][1] = (uint32_t)(i1 - i0); g_dfr_nrun++;
        g_dfr_calls++; g_dfr_pg += (long long)(i1 - i0); if (g_dfr_now > g_dfr_peak) g_dfr_peak = g_dfr_now;
        dch_note(p, n, 3);
    } else g_dfr_full++;
    ReleaseSRWLockExclusive(&g_dfr_lock);
    return ok;
}
void r1_dc_defer_real(void *p, size_t n) {               /* nnsdk.c: a decommit made for real (not kept): its pages are not "given back, committed" any more */
    size_t i0, i1; if (!g_dfr || !dfr_pages(p, n, &i0, &i1)) return;
    AcquireSRWLockExclusive(&g_dfr_lock);
    for (size_t i = i0; i < i1; i++) if (g_dfr[i] & 1) { g_dfr[i] &= ~1; g_dfr_now--; }
    ReleaseSRWLockExclusive(&g_dfr_lock);
}
void r1_dc_defer_commit(void *p, size_t n) {             /* nnsdk.c os_AllocateMemoryPages, after VirtualAlloc: pages given back in this match cleared (a fresh commit) */
    if (!g_dfr || !n) return;
    uint8_t *a = (uint8_t *)p;
    if (!g_win1 || a + n <= g_win1 || a >= g_win1 + g_wn1) return;
    if (a < g_win1) { n -= (size_t)(g_win1 - a); a = g_win1; }
    if (n > (size_t)(g_win1 + g_wn1 - a)) n = (size_t)(g_win1 + g_wn1 - a);
    size_t i0 = (size_t)(a - g_win1) >> 12, i1 = ((size_t)(a - g_win1) + n + PG - 1) >> 12;
    uint8_t keep = g_rbg_in_match || g_rg_count ? 2 : 0;      /* (26/12) in the match (or with its base state made) a load can go back to before this clear: noted still; outside one no load comes: done with */
    AcquireSRWLockExclusive(&g_dfr_lock);
    for (size_t i = i0; i < i1; ) {
        if (!(g_dfr[i] & 2)) { i++; continue; }
        size_t j = i; while (j < i1 && (g_dfr[j] & 2)) { if (g_dfr[j] & 1) g_dfr_now--; g_dfr[j] = keep; j++; }
        uint8_t *z = g_win1 + (i << 12); size_t len = (j - i) << 12;
        r1_wrote((uint64_t)(uintptr_t)z, len);            /* marked (the ring takes the old bytes first), then cleared */
        memset(z, 0, len); g_dfr_zero += (long long)(j - i); g_dfr_zcalls++;
        i = j;
    }
    ReleaseSRWLockExclusive(&g_dfr_lock);
}
static void dfr_flush(void) {                            /* rb_rollback.c rbg_fight_off: the end of a rollback match */
    if (!g_dfr) return;
    AcquireSRWLockExclusive(&g_dfr_lock);
    long long fl = 0;
    for (size_t r = 0; r < g_dfr_nrun; r++) {
        size_t i0 = g_dfr_run[r][0], i1 = i0 + g_dfr_run[r][1];
        for (size_t i = i0; i < i1; ) {
            /* =2: still given back: cleared when the game takes it again. (26/12) So is a page the game had taken again (bit 1 alone): a load
             * may have gone back to before that, and it lies there given back with its old bytes. Before, its note went here (the game then got
             * the old bytes instead of zeros), also that of every page given back twice in the match (its second run came by here) */
            if (!(g_dfr[i] & 1) || dfr_mode() == 2) { g_dfr[i] = g_dfr[i] ? 2 : 0; i++; continue; }
            size_t j = i; while (j < i1 && (g_dfr[j] & 1)) { g_dfr[j] = 0; j++; }
            uint8_t *a = g_win1 + (i << 12); size_t len = (j - i) << 12;
            r1_dc_begin(); r1_on_decommit(a, len);
            cxxrt_mem_changed((uint64_t)(uintptr_t)a, len); VirtualFree(a, len, MEM_DECOMMIT); cxxrt_mem_changed((uint64_t)(uintptr_t)a, len);
            r1_dc_end(); fl += (long long)(j - i);
            i = j;
        }
    }
    g_dfr_nrun = 0; g_dfr_flushpg += fl; g_dfr_now = 0;
    ReleaseSRWLockExclusive(&g_dfr_lock);
    LOG("r1: RB NET report: decommits kept committed in the match (SSBU_RB_DCDEFER=%d) %lld (%.1f MB), at most %.1f MB at once; pages cleared when taken again %lld (%lld calls); decommitted at the end %.1f MB; not kept (list full) %lld\n",
        dfr_mode(), g_dfr_calls, g_dfr_pg * 4096.0 / 1048576.0, g_dfr_peak * 4096.0 / 1048576.0, g_dfr_zero, g_dfr_zcalls, fl * 4096.0 / 1048576.0, g_dfr_full);
}
/* (0.2.77, TEST ONLY) SSBU_RB_TEST_DCSTALE=<n>: after every n-th ring load, the newest range of window 1 the game committed (64 KB or
 * more, 1 MB at most, committed now) is given back through the same path as nnsdk.c's FreeMemoryPages, as the field's sound thread
 * did: a stale decommit of memory in use again. SSBU_RB_DCDEFER=0: decommitted (the game crashes when it touches it); default: kept. */
static long long g_dcst_n, g_dcst_done;
static void dcstale_after_load(void) {
    static int every = -1; if (every < 0) { const char *e = getenv("SSBU_RB_TEST_DCSTALE"); every = e ? atoi(e) : 0; }
    if (every <= 0 || ++g_dcst_n % every) return;
    int tot = g_dch_n < 512 ? (int)g_dch_n : 512;
    for (int j = 0; j < tot; j++) { int i = (int)((g_dch_n - 1 - j) & 511);
        if (g_dch[i].dc != 0 || g_dch[i].n < 0x10000 || g_dch[i].n > 0x100000) continue;
        uint8_t *a = (uint8_t *)(uintptr_t)g_dch[i].a; size_t n = (size_t)g_dch[i].n, i0, i1;
        if (!dfr_pages(a, n, &i0, &i1)) continue;
        MEMORY_BASIC_INFORMATION mi; if (!VirtualQuery(a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (uint8_t *)mi.BaseAddress + mi.RegionSize < a + n) continue;
        g_dcst_done++;
        int kept = r1_dc_defer(a, n);
        if (!kept) { r1_dc_begin(); r1_on_decommit(a, n); cxxrt_mem_changed((uint64_t)(uintptr_t)a, n); VirtualFree(a, n, MEM_DECOMMIT); cxxrt_mem_changed((uint64_t)(uintptr_t)a, n); r1_dc_end(); }
        LOG("r1: TEST_DCSTALE (%lld): range %p + %zx (committed %.1f s ago) given back after the load: %s\n", g_dcst_done, (void *)a, n, (GetTickCount64() - g_dch[i].ms) / 1000.0, kept ? "kept committed (SSBU_RB_DCDEFER)" : "DECOMMITTED");
        return;
    }
}
static void prot_open(uint64_t a, uint64_t n);
void r1_read_retry_note(void) { InterlockedIncrement64(&g_read_retry); }      /* (R4) nnfs.c read_at: a read repeated after ERROR_NOACCESS */
void r1_render_wrote(uint64_t a, uint64_t n) {          /* (round 10) render thread: see g_rm1 */
    if (!g_rm1 || !n) return;
    for (uint64_t p = a & ~(uint64_t)(PG - 1); p < a + n; p += PG) { uint64_t o = p - (uint64_t)(uintptr_t)g_win1; if (o < g_wn1) g_rm1[o >> 12] = 1; else { o = p - WIN2; if (o < WN2) g_rm2[o >> 12] = 1; } }
}
void r1_wrote(uint64_t a, uint64_t n) { lb_open(a, n); r1_mark_range(a, n); ls_range(a, n, 0); if (g_prot_on) prot_open(a, n); }          /* host code that writes guest memory (nnhid.c, nnfs.c reads: the kernel's writes do not fault) */
/* (27/12, the mark audit on 13.0.5) writers of ours that left game memory changed without a mark: the touch screen's state (nnhid.c), the small NVN
 * state objects (nvn_gl.c). SSBU_RB_MARKMORE=0: as before. */
void r1_wrote_more(uint64_t a, uint64_t n) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_MARKMORE"); on = !(e && e[0] == '0'); }
    if (on) r1_wrote(a, n);
}
/* (27/12) the compute results copied back into game memory (nvn_vk_draw.c cb_land, cb_keep_back_). Their marks stood behind #ifdef R1_MARK, which the
 * exe's own sources are never built with: no build ever marked them, so a load leaves the newest results in memory. Marked (before the copy: a page
 * still read-only is opened; and after it: a capture in between takes the first mark away) a load puts the older results back, and the re-run
 * passes do not kick the renderer: what the GPU carries on from its last result (particles) may step back. Also, when a result lands depends on the
 * GPU, so the pages can differ between two PCs at the same frame.
 * Decided 27/12: OFF, as every build so far; SSBU_RB_MARKCB=1 marks them (for the page audit). What off leaves open: the game's effects code
 * (f_71000a6760, 13.0.5) reads the results of one shader (three buffers of particles, 0x1a00 apart), so after a load it sees the newest ones, not
 * those of the frame loaded. No fight logic was seen reading them in a 720-frame audit, and a pair of 8,997 frames with rollback stayed identical. */
void r1_wrote_cb(uint64_t a, uint64_t n) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_MARKCB"); on = e && atoi(e) > 0; }
    if (on) r1_wrote(a, n);
}
/* "not simulation": pages written by audio decoding etc.: not rolled back, not checked */
/* (rb-8ms, diagnosis) the NVN memory pools the game made (nvn_stub.c pool_initialize): SSBU_RB_SIM_PAGES counts the ring's pages in them */
static uint64_t g_pool_a[16384], g_pool_n[16384]; static volatile LONG g_npool; static SRWLOCK g_pool_lock = SRWLOCK_INIT; static int g_pool_ns;
void r1_nosim(uint64_t a, uint64_t n);
void r1_pool_note(uint64_t a, uint64_t n) {
    if (!a || !n) return;
    AcquireSRWLockExclusive(&g_pool_lock);
    LONG i; for (i = 0; i < g_npool; i++) if (g_pool_a[i] == a && g_pool_n[i] == n) break;      /* (a pool made again at the same place: once) */
    if (i == g_npool && g_npool < 16384) { g_pool_a[g_npool] = a; g_pool_n[g_npool] = n; g_npool++; }
    ReleaseSRWLockExclusive(&g_pool_lock);
    if (g_pool_ns) r1_nosim(a, n);
}
/* (rb-8ms, option) SSBU_RB_NOPOOL=1: the NVN memory pools' pages (GPU data the game writes for the render: uniform / vertex buffers,
 * ~300 of the ~2750 pages a real pass writes, ~365 of a load's ~3500) are "not simulation": never captured, never loaded. A rollback
 * leaves them as the newest pass wrote them (the next real pass writes its own). Applied at the match start, before the ring's base. */
void r1_pool_nosim_all(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_NOPOOL"); on = e && atoi(e) > 0; }
    if (!on || g_pool_ns) return;
    uint64_t tot = 0; AcquireSRWLockShared(&g_pool_lock);
    for (LONG i = 0; i < g_npool; i++) { r1_nosim(g_pool_a[i], g_pool_n[i]); tot += g_pool_n[i]; }
    ReleaseSRWLockShared(&g_pool_lock);
    g_pool_ns = 1; LOG("r1: NOPOOL: %ld NVN memory pools (%.0f MB) left out of the state" "\n", (long)g_npool, tot / 1048576.0);
}
/* (rb-8ms 13/11, SSBU_RB_LOADSNAP) pages of the NVN memory pools, one byte per page of window 1 / 2: brought up to date with the pools
 * noted since the last call (pools are made at loading screens), then a lookup as is_nosim */
static uint8_t *g_pp1, *g_pp2; static LONG g_pp_done; static uint8_t *g_pp_win1;
static void r1_pool_map_update(void) {
    if (!g_win1) return;
    if (!g_pp1 || g_pp_win1 != g_win1) { free(g_pp1); free(g_pp2); g_pp1 = calloc(g_wn1 >> 12, 1); g_pp2 = calloc(WN2 >> 12, 1); g_pp_done = 0; g_pp_win1 = g_win1; if (!g_pp1 || !g_pp2) return; }
    if (g_pp_done == g_npool) return;
    AcquireSRWLockShared(&g_pool_lock);
    for (LONG i = g_pp_done; i < g_npool; i++)
        for (uint64_t p = g_pool_a[i] & ~(uint64_t)(PG - 1); p < g_pool_a[i] + g_pool_n[i]; p += PG) {
            uint64_t o = p - (uint64_t)(uintptr_t)g_win1;
            if (o < g_wn1) g_pp1[o >> 12] = 1; else { o = p - WIN2; if (o < WN2) g_pp2[o >> 12] = 1; }
        }
    g_pp_done = g_npool;
    ReleaseSRWLockShared(&g_pool_lock);
}
static int r1_pool_page(const uint8_t *a) {
    if (!g_pp1) return 0;
    if (a >= g_win1 && a < g_win1 + g_wn1) return g_pp1[(size_t)(a - g_win1) >> 12];
    if ((uintptr_t)a >= WIN2 && (uintptr_t)a < WIN2 + WN2) return g_pp2[(size_t)((uintptr_t)a - WIN2) >> 12];
    return 0;
}
static int r1_in_pool(const uint8_t *p) { uint64_t a = (uint64_t)(uintptr_t)p; for (LONG i = 0; i < g_npool; i++) if (a - g_pool_a[i] < g_pool_n[i]) return 1; return 0; }
void r1_nosim(uint64_t a, uint64_t n) {
    if (!g_ns1 || !n) return;
    for (uint64_t p = a & ~(uint64_t)(PG - 1); p < a + n; p += PG) {
        uint64_t o = p - (uint64_t)(uintptr_t)g_win1;
        if (o < g_wn1) g_ns1[o >> 12] = 1; else { o = p - WIN2; if (o < WN2) g_ns2[o >> 12] = 1; }
    }
}
static int is_nosim(uint8_t *a) {
    if (!g_ns1) return 0;
    if (g_win1 && a >= g_win1 && a < g_win1 + g_wn1) return g_ns1[(size_t)(a - g_win1) >> 12];
    if ((uintptr_t)a >= WIN2 && (uintptr_t)a < WIN2 + WN2) return g_ns2[(size_t)((uintptr_t)a - WIN2) >> 12];
    return 0;
}     /* nnsdk.c: a decommit changes the pages too */
void r1_register_heap(void) {
    if (r1_on() && (getenv("SSBU_R1_MARK") || ra_wanted())) {
        static const ImportDef md[] = { {"memcpy", m_memcpy}, {"memmove", m_memmove}, {"memset", m_memset} };
        register_imports(md, 3); g_r1_hostmem_ok = 1;
    }
    if (!r1_on() || getenv("SSBU_R1_CRT_HEAP")) return;
    g_ar = r1_low_alloc(R1_PUT_HEAP, AR_SIZE, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS);      /* (Arena perf) write watch: an extra of the ring (r1_ring.c rgx_each) */
    if (!g_ar) g_ar = VirtualAlloc(NULL, AR_SIZE, MEM_RESERVE, PAGE_NOACCESS);
    if (!g_ar || !VirtualAlloc(g_ar, 1u << 20, MEM_COMMIT, PAGE_READWRITE)) { g_ar = NULL; LOG("r1: guest heap reservation FAILED\n"); return; }
    rt_memtag("guest_malloc_arena", g_ar, AR_SIZE);
    ARH->bump = 4096; ARH->committed = 1u << 20;
    static const ImportDef defs[] = {
        {"malloc", r_malloc}, {"free", r_free}, {"calloc", r_calloc}, {"realloc", r_realloc},
        {"aligned_alloc", r_aligned_alloc}, {"memalign", r_aligned_alloc}, {"posix_memalign", r_posix_memalign},
        {"malloc_usable_size", r_usable_size},
        {"_Znwm", r_malloc}, {"_Znam", r_malloc}, {"_ZdlPv", r_free}, {"_ZdaPv", r_free},
        {"_ZnwmRKSt9nothrow_t", r_malloc}, {"_ZnamRKSt9nothrow_t", r_malloc},
        {"_ZdlPvm", r_free}, {"_ZdaPvm", r_free}, {"_ZdlPvRKSt9nothrow_t", r_free}, {"_ZdaPvRKSt9nothrow_t", r_free},
        {"_ZnwmSt11align_val_t", r_new_aligned}, {"_ZnamSt11align_val_t", r_new_aligned},
        {"_ZdlPvSt11align_val_t", r_free}, {"_ZdaPvSt11align_val_t", r_free},
    };
    register_imports(defs, (int)(sizeof defs / sizeof defs[0]));
    LOG("r1: guest malloc / new served from a 32 GB reservation at %p (inside the snapshot)\n", (void *)g_ar);
}
