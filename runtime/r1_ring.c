/* Track R2 (TEST ONLY, default OFF): the SNAPSHOT RING for rollback, on top of R1's marked-page save (r1_state.c).
 * Included by r1_state.c (it uses that file's statics: the mark maps, the flat shadow of the first full save, the
 * thread holds, the fiber save, the parallel page copy). No game content in this file. Plan: plan\phases\R2_snapshot_ring.md.
 *
 * Design ("pointer shadow + undo log"):
 *  - every guest page the ring tracks has a global id: window 1 (the game's 62 GB region) pages, then window 2
 *    (image + modules) pages, then the "extras" (main's guest stack, TLS blocks, fighter DLL data, catch table, malloc
 *    arena: the ranges r1 copies whole);
 *  - g_rg_idx[id] says where the page's value AT THE NEWEST CAPTURE is: 0 = the flat shadow of the first full save
 *    (never written since), 1 = decommitted by the game, >= 2 = a 4 KB buffer of the page pool;
 *  - capture(f): every page marked since the previous capture (and every extras page that differs) gets a NEW pool
 *    buffer with its current bytes (one copy, done by main + helper threads); the slot of f keeps the list
 *    (id, previous idx) = an undo log: the buffers of the values at the previous capture are not copied, only moved
 *    into the log. Plus per slot: main's registers, the other threads' wait places and registers, the fibers' host
 *    state, the command buffers' recordings in progress (nvn_gl.c's save area, through the linker map);
 *  - load(g): the undo logs of the slots newer than g are applied newest first, pointers only (no copy); every page
 *    they name, every page marked since the newest capture and every extras page is then copied ONCE from its value at
 *    g into memory; the slots newer than g are dropped (g becomes the newest), older ones stay loadable;
 *  - the oldest slot is dropped when the ring is full (SSBU_RB_DEPTH, default 7 frames back = 8 states).
 * Public API (a future rb_rollback.c, at the safe point run-ahead uses, the kick after the submission):
 *    int r1_ring_capture(long long frame, Ctx *c);  1 = captured; 0 = not now (a thread not at a wait in time)
 *    int r1_ring_load(long long frame, Ctx *c);     1 = loaded (c = main's registers of that frame); 0 = not in the ring; -1 = refused for now (pub1: a thread was running)
 *    void r1_ring_release(void);                    every slot dropped
 *    long long r1_ring_oldest(void), r1_ring_newest(void);   (-1 = empty)
 *    double r1_ring_last_ms(int load);              the last capture / load in ms
 * Test driver (SSBU_RB_SIM=<N>[,<K>[,<warm>]]): a ROLLBACK SIMULATION in one process: every pass of the fight is
 * captured; every N real passes the state of k passes back is loaded (k = 1..K rotating) and those passes run again
 * with player 1's recorded pads, not presented (run-ahead's quiet phase); tests\rb_sim_cmp.py checks the real timeline
 * against a run without it and every re-run frame against the frame it replays. SSBU_RB_SIM_SKIP=<mask>: run-ahead's
 * kick-skip mask in re-run passes except the last one (experiment). SSBU_RB_PARK_MS (default 5; 30 before 0.2.85): hold limit. */

#define RG_MAXSLOT 16
/* (Arena perf, TEST ONLY) SSBU_RB_AB=<mask>: A/B of the rollback-tick features in ONE run: rb_rollback.c sets the side per
 * rollback (blocks of 8 rollbacks on, 8 off) and its report gives both groups. Bits: 1 re-run passes do not wait in
 * nvnSyncWait (nvn_gl.c), 2 NT stores in captures, 8 the sound threads held through the re-run passes, 16 the extras through
 * write watch. Without SSBU_RB_AB every feature has its normal setting. */
static int g_rbab = -1, g_rbab_side;
static int rb_feat(int bit, int dflt) { if (g_rbab < 0) { const char *e = getenv("SSBU_RB_AB"); g_rbab = e ? atoi(e) : 0; } return (g_rbab & bit) ? g_rbab_side : dflt; }
int r1_rb_feat(int bit, int dflt) { return rb_feat(bit, dflt); }
extern volatile int g_rgp_seg;                            /* (R2 round 3, profile 3: which part of a pass main is in) */
/* (rb-8ms round 8, TEST ONLY) SSBU_PMCMARK=<file>[,<seconds>]: every change of the main thread's (pass kind, part of the pass) with
 * its time (GetSystemTimePreciseAsFileTime, the clock tracerpt prints for ETW events), so that a WPR PMC sampling profile can be
 * split into real passes / re-run passes / load / capture. Parts: 1 safe point -> poll, 2 poll -> frame end (the logic step),
 * 3 frame end -> safe point, 4 capture, 5 load, 6 the safe point itself (hold, rollback decision), 7 pacing wait. Kinds: 0 real,
 * 1 re-run but the last, 2 the last re-run. The file is written once, <seconds> (default 30) after the first load, with the
 * lifted function table (hostrt.c fn_table_dump) for the symbols. Nothing is recorded without the variable. */
static int g_pmk_on = -1; static double g_pmk_t0, g_pmk_dur; static char g_pmk_file[400]; static int g_pmk_last = -1;
static struct PmkRec { ULONG64 t; int ks; } *g_pmk; static unsigned g_pmk_n, g_pmk_cap;
void fn_table_dump(FILE *f);
static void pmk_mark(int seg) {
    if (g_pmk_on < 0) {
        const char *e = getenv("SSBU_PMCMARK"); g_pmk_on = 0;
        if (!e || !*e) return;
        snprintf(g_pmk_file, sizeof g_pmk_file, "%s", e); char *cm = strrchr(g_pmk_file, ','); g_pmk_dur = 30.0;
        if (cm && cm > g_pmk_file + 2) { g_pmk_dur = atof(cm + 1); *cm = 0; }
        g_pmk_cap = 1u << 21; g_pmk = VirtualAlloc(NULL, (size_t)g_pmk_cap * sizeof *g_pmk, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_pmk) return;
        memset(g_pmk, 0, (size_t)g_pmk_cap * sizeof *g_pmk); g_pmk_on = 1; g_pmk_t0 = now_ms();
    }
    if (g_pmk_on <= 0) return;
    if (g_pmk_on == 1) { if (seg != 5) return; g_pmk_on = 2; g_pmk_t0 = now_ms(); }      /* the window starts at the first load (the fight) */
    int kd = g_ra_phase == 2 ? (g_rgs_left <= 1 ? 2 : 1) : 0, ks = kd * 16 + seg;
    if (ks == g_pmk_last) return;
    g_pmk_last = ks;
    FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
    if (g_pmk_n < g_pmk_cap) { g_pmk[g_pmk_n].t = ((ULONG64)ft.dwHighDateTime << 32) | ft.dwLowDateTime; g_pmk[g_pmk_n].ks = ks; g_pmk_n++; }
    if (now_ms() - g_pmk_t0 >= g_pmk_dur * 1000.0 || g_pmk_n >= g_pmk_cap) {
        FILE *f = fopen(g_pmk_file, "w"); g_pmk_on = 0;
        if (!f) return;
        fprintf(f, "T %lu\n", (unsigned long)GetCurrentThreadId());
        for (unsigned i = 0; i < g_pmk_n; i++) fprintf(f, "M %llu %d %d\n", (unsigned long long)g_pmk[i].t, g_pmk[i].ks >> 4, g_pmk[i].ks & 15);
        {   HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0); MODULEENTRY32 me; me.dwSize = sizeof me;      /* the modules ("I <base> <size> <name>") */
            if (sn != INVALID_HANDLE_VALUE) { for (BOOL ok = Module32First(sn, &me); ok; ok = Module32Next(sn, &me))
                fprintf(f, "I %llx %lx %s\n", (unsigned long long)(uintptr_t)me.modBaseAddr, (unsigned long)me.modBaseSize, me.szModule); CloseHandle(sn); } }
        fn_table_dump(f); fclose(f);
        LOG("r1: PMCMARK: %u marks written to %s\n", g_pmk_n, g_pmk_file);
    }
}
static void pmk_note(void) { pmk_mark(g_rgp_seg); }
#define PMK_NOTE() do { if (g_pmk_on) pmk_note(); } while (0)
#define RG_FLAT 0u
#define RG_DECOM 1u
#define RG_POOL_MAX (1u << 20)                 /* 4 GB of 4 KB buffers (reserved, committed as used) */
#define RG_ENT_RES (64ull << 20)               /* per slot: room for 8 M (id, old) pairs */
#define RG_FP_RES (256ull << 20)               /* per slot: fibers' host stacks */
#define RG_CB_RES (64ull << 20)                /* per slot: command-buffer recordings */
#define RG_CBS_SIZE 144                        /* nvn_gl.c CbSave: CmdBuf *cb; CmdBuf copy (120: data, len, cap, ...); data; cap */
typedef struct {
    long long frame;
    uint32_t *ent; size_t nent, entcom;
    Ctx ctx;
    Th th[256]; int nth, ninfo; TlsSave tls;
    Fib *fib; int nfib; uint8_t *fpool; size_t fpool_used, fpool_com;
    int ncbs; uint8_t *cbs; uint8_t *cbd; size_t cbd_used, cbd_com;
    size_t pages, xpages;
    long long posted;                                   /* (Arena) the submissions main had posted at this capture (nvn_gl.c) */
    long acq_next;                                      /* (rb-8ms 13/11, C1) win_acquire's host counter at this capture (nvn_gl.c) */
    uint32_t nex_tag;                                   /* (SSBU_ONLINE_NEX_REPLAY) this capture's number for nnldn.c's NEX stream log */
    unsigned long long snd_mix;                         /* nnaudio.c: the buffers the game's mixer had made at this capture */
} RgSlot;
/* (hs13) g_rg_nomem: 1 = the ring's base could not be made for lack of memory (nothing kept: tried again at the next match),
 * 2 = the ring broke on the way (its own allocations or a rebase failed: off for the rest of the process). rb_rollback.c then
 * plays the match without rollback (each frame waits for the other player's pad: delay-based, never a guess). */
static int g_rg_nomem;
static int rbg_on(void);
static RgSlot *g_rg; static int g_rg_cap, g_rg_head, g_rg_count, g_rg_ready, g_rg_depth = 7;
static uint32_t *g_rg_idx; static uint8_t *g_rg_touch; static uint32_t *g_rg_tl; static size_t g_rg_ntl, g_rg_tlcap;
static size_t g_rg_n1, g_rg_n2, g_rg_nx;               /* page counts: window 1, window 2, extras */
static uint8_t **g_rg_xa, **g_rg_xb;                   /* extras page e: its address, its flat (first save) bytes */
static uint8_t *g_rg_pool; static uint32_t g_rg_bump, g_rg_pcom, *g_rg_free, g_rg_nfree;
static uint8_t *g_rg_cbs; static int *g_rg_ncbs; static int g_rg_cb_ok = -1; extern long long g_wake_nolock;
/* (0.2.85, stutter; found by Piaka11's testers) the hold limit of a capture: a task worker busy in a job for longer than this
 * makes the capture skipped (an older state stays in the ring: the next rollback starts one capture further back). At 30 ms
 * the whole 30 ms was often spent and the capture skipped anyway: a ~35 ms frame, 15-20 a minute in online fights. 5 ms:
 * those frames gone, rollbacks not deeper, no desync (their two-PC tests). SSBU_RB_PARK_MS=<ms>: another limit (30 = 0.2.84). */
static double g_rg_park_ms = 5;
static int g_rg_keep, g_rg_kept, g_rg_keep_on = -1; static long long g_rg_kept_n, g_rg_kept_same;   /* capture -> load at the same safe point: threads stay held */
static long long g_rg_caps, g_rg_cap_fail, g_rg_loads, g_rg_overflow;
static double g_rg_last[2];
static int g_rgs_on; static long long g_rgv_target; static void rgv_before(int si, long long target); static void rgv_after(void);   /* (simulation / verify, below) */
/* costs: capture (all, hold, sweep + queue, copy, fibers / threads / cb), load per k */
#define RG_NST 65536
static double *g_rgc[5]; static size_t *g_rgc_pg, *g_rgc_xp; static int g_rgc_n;
#define RG_NL 4096
static double g_rgl[RG_MAXSLOT][RG_NL][3]; static size_t g_rgl_pg[RG_MAXSLOT][RG_NL]; static int g_rgl_n[RG_MAXSLOT];

void rt_memtag(const char *owner, const void *p, unsigned long long n);      /* (round 19) hostrt.c, SSBU_MEMTAG=1 */
static uint8_t *rg_vres(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_READWRITE); }
/* (round 20, memory) SSBU_RB_TBL_LAZY=1 (default 0 = committed whole as before): the ring's page tables (idx 4 B, touch 1 B per page of the
 * two guest windows = ~88 MB; the touched list, 32 MB; the pool's free list, 4 MB) are only reserved; the first access to a 64 KB piece
 * commits it (tbl_veh, the pattern of lb_shadow_fault: zeros, as a committed page that was never written). In a match ~2 MB of
 * them are ever touched: ~120 MB less private commit. Every access is a plain load / store of this code (no system call writes into
 * them); the lazy base's state map stays committed (lb_veh reads it inside an exception handler). */
static int g_tbl_lazy = -1;
static int tbl_lazy_on(void) { if (g_tbl_lazy < 0) { const char *e = getenv("SSBU_RB_TBL_LAZY"); g_tbl_lazy = e && e[0] ? e[0] == '1' : 1; } return g_tbl_lazy; }
#define TBL_MAX 8
static struct { uint8_t *volatile lo; volatile size_t n; uint8_t *bits; } g_tbl[TBL_MAX];      /* bits: 1 per 64 KB piece committed */
static volatile LONG64 g_tbl_commits, g_tbl_fail;
static LONG CALLBACK tbl_veh(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->ExceptionRecord->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)(uintptr_t)e->ExceptionRecord->ExceptionInformation[1];
    for (int i = 0; i < TBL_MAX; i++) {
        uint8_t *lo = g_tbl[i].lo; size_t n = g_tbl[i].n;
        if (!lo || a < lo || a >= lo + n) continue;
        uint8_t *c0 = lo + ((size_t)(a - lo) & ~(size_t)0xffff); size_t len = 0x10000; if (c0 + len > lo + n) len = (size_t)(lo + n - c0);
        for (int t = 0; t < 40; t++) { if (VirtualAlloc(c0, len, MEM_COMMIT, PAGE_READWRITE)) { InterlockedIncrement64(&g_tbl_commits); if (g_tbl[i].bits) g_tbl[i].bits[(size_t)(c0 - lo) >> 16] = 1; return EXCEPTION_CONTINUE_EXECUTION; } Sleep(5); }
        InterlockedIncrement64(&g_tbl_fail);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void *tbl_alloc(size_t n) {                     /* a table: committed whole, or (SSBU_RB_TBL_LAZY) reserved and committed on first access */
    if (!tbl_lazy_on()) return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    static int veh; if (!veh) { veh = 1; AddVectoredExceptionHandler(1, tbl_veh); }
    uint8_t *p = VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_READWRITE);
    if (!p) return NULL;
    for (int i = 0; i < TBL_MAX; i++) if (!g_tbl[i].lo) {
        size_t nr = (n + PG - 1) & ~(size_t)(PG - 1), nb = ((nr + 0xffff) >> 16) + 1;
        g_tbl[i].bits = VirtualAlloc(NULL, nb, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);      /* zeros: no piece committed */
        if (!g_tbl[i].bits) break;
        g_tbl[i].n = nr; MemoryBarrier(); g_tbl[i].lo = p; return p;
    }
    VirtualFree(p, 0, MEM_RELEASE);
    return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);      /* no free slot: committed whole */
}
static void tbl_free(void *p) {
    if (!p) return;
    for (int i = 0; i < TBL_MAX; i++) if (g_tbl[i].lo == p) { g_tbl[i].lo = NULL; MemoryBarrier(); g_tbl[i].n = 0; if (g_tbl[i].bits) VirtualFree(g_tbl[i].bits, 0, MEM_RELEASE); g_tbl[i].bits = NULL; }
    VirtualFree(p, 0, MEM_RELEASE);
}
static int tbl_find(const void *p) { for (int i = 0; i < TBL_MAX; i++) if (g_tbl[i].lo && (const uint8_t *)p >= g_tbl[i].lo && (const uint8_t *)p < g_tbl[i].lo + g_tbl[i].n) return i; return -1; }
/* 0 = the 64 KB piece of p is a lazy table's and was never committed (all zeros: a scan may skip it), 1 = otherwise */
static int tbl_piece_on(const void *p) { int i = tbl_find(p); return i < 0 || !g_tbl[i].bits || g_tbl[i].bits[(size_t)((const uint8_t *)p - g_tbl[i].lo) >> 16]; }
/* the rebase's whole-table work without committing the pieces never touched: dst (new, zeros) gets only src's committed pieces */
static void tbl_copy(void *dst, const void *src, size_t n) {
    int i = tbl_find(src);
    if (i < 0 || !g_tbl[i].bits) { memcpy(dst, src, n); return; }
    for (size_t o = 0; o < n; o += (size_t)1 << 16) { size_t k = n - o < ((size_t)1 << 16) ? n - o : ((size_t)1 << 16); if (g_tbl[i].bits[o >> 16]) memcpy((uint8_t *)dst + o, (const uint8_t *)src + o, k); }
}
static void tbl_zero(void *p, size_t n) {          /* p = a table's start: the committed pieces decommitted (zeros again, commit given back) */
    int i = tbl_find(p);
    if (i < 0 || !g_tbl[i].bits || (uint8_t *)p != g_tbl[i].lo) { memset(p, 0, n); return; }
    for (size_t o = 0; o < n; o += (size_t)1 << 16) {
        size_t k = n - o < ((size_t)1 << 16) ? n - o : ((size_t)1 << 16);
        if (!g_tbl[i].bits[o >> 16]) continue;
        if (k == ((size_t)1 << 16) && VirtualFree((uint8_t *)p + o, k, MEM_DECOMMIT)) g_tbl[i].bits[o >> 16] = 0; else memset((uint8_t *)p + o, 0, k);
    }
}
static int rg_vcom(uint8_t *base, size_t *com, size_t need, size_t step) {   /* commit [0, need) of a reservation */
    if (need <= *com) return 1;
    size_t to = (need + step - 1) / step * step;
    if (!VirtualAlloc(base + *com, to - *com, MEM_COMMIT, PAGE_READWRITE)) return 0;
    *com = to; return 1;
}
/* (hs14) THE POOL RUNNING OUT IN A MATCH. Before: a capture that found no pool buffer (or no log room) went on without the
 * rest of its pages (their marks already cleared by the sweep), then dropped every older state: a later rollback could find
 * no state, or load a newest state with stale pages (= a desync). Now (SSBU_RB_POOLFIX=0: the old way):
 *  - g_rg_need = the oldest frame a rollback may still need (rb_rollback.c: the newest frame with both players' pads known;
 *    -1 = not known): the newest slot at or before it and every newer one are never dropped;
 *  - out of buffers in a capture: first the slots older than that one are dropped (their buffers go back to the pool);
 *  - still none: the capture is GIVEN UP cleanly: the pages it took go back to their previous values, every page it swept
 *    is marked again, nothing else changes (as a capture skipped for a thread not at its wait); g_rg_short tells
 *    rb_rollback.c, which then runs no frame on a guess (each real pass waits for the other player's pad) until a capture
 *    succeeds again: no rollback is ever needed for a state the ring could not keep;
 *  - the ring full with its oldest slot the only one at or before g_rg_need: the capture is skipped instead of dropping it.
 * Test (forces it): SSBU_RB_NET_TEST_POOL=<from frame>,<frames>[,<mode>]: captures of those frames get at most 64 buffers;
 * mode 1 (default): then only buffers given back to the pool, 2: none at all. */
static long long g_rg_need = -1; static int g_rg_poolfix = -1, g_rg_short; static long long g_rg_short_n, g_rg_freed_slots, g_rg_skip_full;
static long long g_rg_tp_f = -2, g_rg_tp_n; static int g_rg_tp_mode, g_rg_tp_active, g_rg_tp_gets; static long long g_rg_tp_refused;
static uint32_t rg_pool_get(void) {
    if (g_rg_tp_active && ++g_rg_tp_gets > 64) {          /* (test) */
        if (g_rg_tp_mode != 2 && g_rg_nfree) return g_rg_free[--g_rg_nfree];
        g_rg_tp_refused++; return 0;
    }
    if (g_rg_nfree) return g_rg_free[--g_rg_nfree];
    if (g_rg_bump >= RG_POOL_MAX) return 0;
    if (g_rg_bump >= g_rg_pcom) {
        if (!VirtualAlloc(g_rg_pool + (size_t)g_rg_pcom * PG, 256 * PG, MEM_COMMIT, PAGE_READWRITE)) return 0;
        g_rg_pcom += 256;
    }
    return 2 + g_rg_bump++;
}
static void rg_pool_put(uint32_t i) { if (i >= 2) g_rg_free[g_rg_nfree++] = i; }
static uint8_t *rg_pool_ptr(uint32_t i) { return g_rg_pool + (size_t)(i - 2) * PG; }
static uint8_t *rg_addr(uint32_t id) {
    if (id < g_rg_n1) return g_win1 + (size_t)id * PG;
    if (id < g_rg_n1 + g_rg_n2) return (uint8_t *)(uintptr_t)WIN2 + (size_t)(id - g_rg_n1) * PG;
    return g_rg_xa[id - g_rg_n1 - g_rg_n2];
}
/* the bytes of page `id` as recorded at the newest capture (NULL = zero page, (uint8_t *)1 = decommitted) */
static uint8_t *rg_src(uint32_t id) {
    uint32_t v = g_rg_idx[id];
    if (v >= 2) return rg_pool_ptr(v);
    if (v == RG_DECOM) return (uint8_t *)1;
    if (id < g_rg_n1) return g_sh1c[id] ? g_sh1 + (size_t)id * PG : NULL;
    if (id < g_rg_n1 + g_rg_n2) { size_t j = id - g_rg_n1; return g_sh2c[j] ? g_sh2 + j * PG : NULL; }
    return g_rg_xb[id - g_rg_n1 - g_rg_n2];
}
static int rg_push(RgSlot *s, uint32_t id, uint32_t old) {
    if (!rg_vcom((uint8_t *)s->ent, &s->entcom, (s->nent + 1) * 8, 1u << 20)) return 0;
    s->ent[2 * s->nent] = id; s->ent[2 * s->nent + 1] = old; s->nent++;
    return 1;
}
/* SSBU_RB_LINES (r1_state.c g_lines): per page id of both windows, 1 = written since its last load by a
 * writer without line marks (the exe, the script modules, the stacks' write watch, a re-mark): that page is written back whole. Set by
 * the sweeps, cleared (with the page's line marks) when a load lists the page. g_rg_ln_last: the frame of the newest load (or base):
 * the line marks kept are those written since it, so a load of an OLDER frame writes whole pages (the lines written before it are gone). */
static uint8_t *g_rg_full; static long long g_rg_ln_last = -1; static int g_rg_lnload, g_ln_mode = 1; static long long g_ln_main;
static long long g_ln_loads, g_ln_fall, g_ln_pg, g_ln_lines, g_ln_whole, g_ln_host, g_ln_zero;
static volatile long long g_ln_kpg[9], g_ln_klines[9], g_ln_khost[9], g_ln_kzero[9]; static long long g_ln_defer_n; static int g_ln_defer = -1;
static int g_bu; static int bu_alloc(void); static int bu_tables(size_t tot); static void bu_free(void); static void bu_drop(RgSlot *s); static void bu_report(void);      /* rb_blocks.c; g_bu: the ring works by blocks */
static void rg_full_init(void) {
    if (g_rg_full || !g_lines) return;
    { const char *e = getenv("SSBU_RB_LINES_CHECK"); g_ln_check = e && atoi(e) > 0; e = getenv("SSBU_RB_LINES"); g_ln_mode = e && *e ? atoi(e) : 1; }
    g_rg_full = VirtualAlloc(NULL, (size_t)g_rg_n1 + g_rg_n2 + 64, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); rt_memtag("rb_ring_fullflags", g_rg_full, (size_t)g_rg_n1 + g_rg_n2 + 64);
    if (!g_rg_full) { g_ln_off = 1; LOG("r1: RING: the line loads' page flags could not be made: SSBU_RB_LINES off\n"); }
}
static uint64_t ln_take(uint32_t id);
/* (round 10, SSBU_RB_LINES_DEFER, default 1) a copy thread (k) takes the line marks and the flags of the page of its job d: 0 = the whole page */
static uint64_t rg_ln_job(uint8_t *d, int k) {
    uint32_t id = (g_win1 && d >= g_win1 && d < g_win1 + g_wn1) ? (uint32_t)((size_t)(d - g_win1) >> 12) : (uint32_t)(g_rg_n1 + (((uintptr_t)d - WIN2) >> 12));
    uint64_t m = ln_take(id); uint8_t *rm = id < g_rg_n1 ? g_rm1 + id : g_rm2 + (id - g_rg_n1); int fu = g_rg_full[id] | *rm; g_rg_full[id] = 0; *rm = 0;
    int kk = k < 9 ? k : 8;
    if (fu) { g_ln_khost[kk]++; return 0; }
    if (!m) { g_ln_kzero[kk]++; return 0; }
    g_ln_kpg[kk]++; g_ln_klines[kk] += __builtin_popcountll(m); return m;
}
/* the page's 64 line marks as a mask (bit n = line n written), cleared */
static uint64_t ln_take(uint32_t id) {
    /* the block marks: 4 lines a block, and the line after it, or two (a store may end there: runtime.h R1_REACH) */
    uint16_t *b = id < g_rg_n1 ? g_bm1 + id : g_bm2 + (id - g_rg_n1); uint64_t m = *b;
    if (!m) return 0;
    *b = 0;
    m = (m | m << 24) & 0x000000ff000000ffull; m = (m | m << 12) & 0x000f000f000f000full; m = (m | m << 6) & 0x0303030303030303ull; m = (m | m << 3) & 0x1111111111111111ull;
    m *= 15; m |= (m & 0x8888888888888888ull) << 1; if (R1_REACH > 64) m |= (m & 0x8888888888888888ull) << 2;
    return m;
}
static void rg_touch(uint32_t id) {
    if (g_rg_touch[id]) return;
    if (g_rg_ntl >= g_rg_tlcap) { g_rg_overflow++; return; }
    g_rg_touch[id] = 1; g_rg_tl[g_rg_ntl++] = id;
}
/* THE TABLE OF THE BLOCK MARKS EMPTIED INTO THE PAGE MAPS (r1_state.c g_blocks), before every sweep, threads held: each of its pages that
 * holds marks (a page = 1 MB of the game's memory; those ever written since the base) is read, 16 bytes for a page of the game. A marked
 * page's byte is set in *pm1 / *pm2 as the DLL's own page marks used to be, its blocks are added to g_bm1 / g_bm2. On main and the copy helpers.
 * A mark in a page's last block may be of a store that ends in the next page: that page is marked only if its first bytes changed. */
static double g_bt_ms; static long long g_bt_folds, g_bt_tpages, g_bt_marked, g_bt_blocks, g_bt_spills; static int g_bt_parts; static long g_bt_now; static long long g_bt_late;
static volatile LONG64 g_bt_k[3]; static int cp_par(void (*fn)(int k)); static int lb_is_pending(uint32_t id);
static int bt_spilled(uint32_t id) {                    /* the first bytes of page id, R1_REACH of them, differ from their newest value (or it is not known) */
    if (!g_rg_ready) return 1;
    if (id < g_rg_n1 && g_dc[id]) return 0;                /* (decommitted: marked by that) */
    if (g_rg_idx[id] == RG_FLAT && lb_is_pending(id)) return 0;      /* (read-only since the base: a store there would have taken it) */
    const uint8_t *src = rg_src(id);
    return src == NULL || src == (uint8_t *)1 || memcmp(src, rg_addr(id), R1_REACH) != 0;
}
static void bt_fold_pages(const uint32_t *more, long a, long b) {      /* the list's from a to b; more: these pages instead (bt_missed) */
    __m128i z = _mm_setzero_si128(); long long marked = 0, blocks = 0, spills = 0;
    for (long i = a; i < b; i++) {
        uint32_t p = more ? more[i] + 1 : __atomic_load_n(&g_bt_list[i], __ATOMIC_ACQUIRE); if (!p) continue;      /* (being added: bt_missed has it) */
        uint8_t *t = (uint8_t *)(uintptr_t)(R1_BT + ((uint64_t)--p << 12)); uint64_t at = (uint64_t)p << 20; at += at - R1_IMG_OFF < WN2 ? R1_LOW : g_r1_low;
        int w = at - WIN2 < WN2; uint8_t *map = w ? *pm2 : *pm1; uint16_t *bm = w ? g_bm2 : g_bm1; uint64_t j0 = (at - (w ? WIN2 : (uint64_t)(uintptr_t)g_win1)) >> 12, np = w ? WN2 >> 12 : g_wn1 >> 12;
        int in = j0 < np;
        for (int l = 0; l < 4096; l += 64) {
            __m128i *q = (__m128i *)(t + l), v[4] = {_mm_load_si128(q), _mm_load_si128(q + 1), _mm_load_si128(q + 2), _mm_load_si128(q + 3)};
            if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_or_si128(_mm_or_si128(v[0], v[1]), _mm_or_si128(v[2], v[3])), z)) == 0xffff) continue;
            for (int s = 0; s < 4; s++) _mm_store_si128(q + s, z);
            if (!in) continue;
            for (int s = 0; s < 4; s++) {
                unsigned m = (unsigned)~_mm_movemask_epi8(_mm_cmpeq_epi8(v[s], z)) & 0xffff; size_t j = (size_t)j0 + (size_t)(l >> 4) + (size_t)s;
                if (!m || j >= np) continue;
                map[j] = 1; if (bm) __atomic_fetch_or(&bm[j], (uint16_t)m, __ATOMIC_RELAXED);
                marked++; blocks += __builtin_popcount(m);
                if (m >> 15 && j + 1 < np && bt_spilled((uint32_t)(w ? g_rg_n1 + j + 1 : j + 1))) { map[j + 1] = 1; if (bm) __atomic_fetch_or(&bm[j + 1], 1, __ATOMIC_RELAXED); spills++; }
            }
        }
    }
    InterlockedExchangeAdd64(&g_bt_k[0], marked); InterlockedExchangeAdd64(&g_bt_k[1], blocks); InterlockedExchangeAdd64(&g_bt_k[2], spills);
}
static void bt_fold_part(int k) { bt_fold_pages(NULL, g_bt_now * k / g_bt_parts, g_bt_now * (k + 1) / g_bt_parts); }
static int g_bt_early; static double g_bt_early_ms; static long long g_bt_early_n;      /* a load empties the table before its helpers are busy (SSBU_RB_LOADFOLD): the sweep after it does not again */
static void bt_fold(void) {
    if (g_bt_early) { g_bt_early = 0; return; }
    double t0 = now_ms(); long n = g_bt_n; if (n > (long)BT_PAGES) n = BT_PAGES;
    g_bt_now = n; g_bt_parts = g_ncp > 0 ? g_ncp + 1 : 1;
    if (!cp_par(bt_fold_part)) { g_bt_parts = 1; bt_fold_part(0); }
    if (g_bt_busy) { static uint32_t more[BT_PAGES]; long m = bt_missed(more, BT_PAGES); bt_fold_pages(more, 0, m); g_bt_late += m; }      /* (a thread held while it opens a page of the table) */
    g_bt_folds++; g_bt_tpages += n; g_bt_marked = g_bt_k[0]; g_bt_blocks = g_bt_k[1]; g_bt_spills = g_bt_k[2]; g_bt_ms += now_ms() - t0;
}
/* every page marked since the last sweep, in both windows (the same block lists as mark_sweep); marks cleared */
TT_DEFV(rg_sweep, (void (*fn)(uint32_t id, int w, size_t j)), (fn), 10)
/* (rb-8ms 2026-11-11) THE SWEEP ON EVERY COPY THREAD. The scan of the mark maps (both windows' block lists, ~0.25 ms of each capture and
 * load on main) is cut in g_ncp + 1 parts: main and the copy helpers (idle at that moment) each scan theirs, clear the marks they find
 * and list the page ids; then main calls fn for every id, part after part (the same pages; their order inside a capture or a load does
 * not matter: each page is once in it). A part whose list is full stops clearing: the serial sweep after it takes what is left.
 * SSBU_RB_PSWEEP=0: the scan on main alone. */
#define PSW_MAX 9
static uint32_t *g_psw_ids[PSW_MAX]; static size_t g_psw_n[PSW_MAX], g_psw_cap = 1u << 16; static volatile LONG g_psw_full;
static size_t g_psw_nq[2]; static uint32_t *g_psw_bl[2]; static int g_psw_parts, g_psw_on = -1; static long long g_psw_runs, g_psw_fallback;
static void rg_load_page(uint32_t id, int w, size_t j);
static int g_fast_sweep = -1;
static int fast_sweep_on(void) {
    if (g_fast_sweep < 0) { cpu_simd_probe(); const char *e = getenv("SSBU_RB_FASTSWEEP"); g_fast_sweep = !(e && e[0] == '0'); }
    return g_fast_sweep && g_cpu_avx2;
}
/* (perf-neon 10/12) SSBU_RB_FASTSWEEP (default 1 on AVX2, =0: scalar 8-byte sweep): scans each 64-byte mark block with
 * two 256-bit AVX2 loads + testz, clearing marked blocks with two 32-byte zero stores and iterating only set bits via ctzll. */
#ifndef __APPLE__
__attribute__((target("avx2"))) static void rg_psweep_part_avx2(int k) {
    size_t nb0 = g_psw_nq[0] >> 3, nb1 = g_psw_nq[1] >> 3, tot = nb0 + nb1;
    size_t ba = tot * (size_t)k / (size_t)g_psw_parts, bb = tot * (size_t)(k + 1) / (size_t)g_psw_parts;
    uint32_t *ids = g_psw_ids[k]; size_t n = 0; int audio_free = g_audio_free, pf = rb_pf_on();
    __m256i z = _mm256_setzero_si256();
    for (int w = 0; w < 2; w++) {
        size_t s = w ? (ba > nb0 ? ba - nb0 : 0) : (ba < nb0 ? ba : nb0);
        size_t e = w ? (bb > nb0 ? bb - nb0 : 0) : (bb < nb0 ? bb : nb0);
        if (s >= e) continue;
        uint8_t *map = w ? *pm2 : *pm1, *mem = w ? (uint8_t *)(uintptr_t)WIN2 : g_win1, *ns = w ? g_ns2 : g_ns1;
        uint32_t *bl = g_psw_bl[w]; size_t id_off = w ? g_rg_n1 : 0; uint8_t *hm = g_lines ? (w ? g_m2h : g_m1h) : NULL;      /* (hm: the other writers' marks) */
        for (size_t bi = s; bi < e; bi++) {
            if (pf && bi + 8 < e) { _mm_prefetch((const char *)(map + ((size_t)bl[bi + 8] << 6)), _MM_HINT_T0); if (hm) _mm_prefetch((const char *)(hm + ((size_t)bl[bi + 8] << 6)), _MM_HINT_T0); }
            size_t base = (size_t)bl[bi] << 6;
            __m256i v0 = _mm256_loadu_si256((const __m256i *)(map + base));
            __m256i v1 = _mm256_loadu_si256((const __m256i *)(map + base + 32));
            __m256i h0 = z, h1 = z; if (hm) { h0 = _mm256_loadu_si256((const __m256i *)(hm + base)); h1 = _mm256_loadu_si256((const __m256i *)(hm + base + 32)); }
            __m256i vh = _mm256_or_si256(h0, h1), vo = _mm256_or_si256(_mm256_or_si256(v0, v1), vh);
            if (_mm256_testz_si256(vo, vo)) continue;
            if (n + 64 > g_psw_cap) { g_psw_full = 1; g_psw_n[k] = n; return; }
            _mm256_storeu_si256((__m256i *)(map + base), z);
            _mm256_storeu_si256((__m256i *)(map + base + 32), z);
            uint64_t hbits = 0;
            if (!_mm256_testz_si256(vh, vh)) {
                hbits = ~((uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(h0, z)) | (uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(h1, z)) << 32);
                _mm256_storeu_si256((__m256i *)(hm + base), z); _mm256_storeu_si256((__m256i *)(hm + base + 32), z);
                if (g_rg_full) for (uint64_t hb = hbits; hb; hb &= hb - 1) g_rg_full[id_off + base + (size_t)__builtin_ctzll(hb)] = 1;
            }
            uint32_t m0 = ~(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v0, z));
            uint32_t m1 = ~(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v1, z));
            uint64_t mask = (uint64_t)m0 | ((uint64_t)m1 << 32) | hbits;
            while (mask) {
                unsigned bit = (unsigned)__builtin_ctzll(mask); mask &= mask - 1;
                size_t j = base + bit;
                if (audio_free && is_async(mem + j * PG)) continue;
                if (ns[j]) continue;
                ids[n++] = (uint32_t)(id_off + j);
            }
        }
    }
    g_psw_n[k] = n;
}
__attribute__((target("avx2"))) static void rg_sweep_serial_avx2(void (*fn)(uint32_t id, int w, size_t j)) {
    int audio_free = g_audio_free, is_load = (fn == rg_load_page), pf = rb_pf_on();
    __m256i z = _mm256_setzero_si256();
    for (int w = 0; w < 2; w++) {
        uint8_t *map = w ? *pm2 : *pm1, *mem = w ? (uint8_t *)(uintptr_t)WIN2 : g_win1, *ns = w ? g_ns2 : g_ns1;
        uint32_t *bl = w ? g_blk2_list : g_blk1_list; size_t nb = w ? g_blk2_n : g_blk1_n, id_off = w ? g_rg_n1 : 0; uint8_t *hm = g_lines ? (w ? g_m2h : g_m1h) : NULL;
        for (size_t bi = 0; bi < nb; bi++) {
            if (pf && bi + 8 < nb) { _mm_prefetch((const char *)(map + ((size_t)bl[bi + 8] << 6)), _MM_HINT_T0); if (hm) _mm_prefetch((const char *)(hm + ((size_t)bl[bi + 8] << 6)), _MM_HINT_T0); }
            size_t base = (size_t)bl[bi] << 6;
            __m256i v0 = _mm256_loadu_si256((const __m256i *)(map + base));
            __m256i v1 = _mm256_loadu_si256((const __m256i *)(map + base + 32));
            __m256i h0 = z, h1 = z; if (hm) { h0 = _mm256_loadu_si256((const __m256i *)(hm + base)); h1 = _mm256_loadu_si256((const __m256i *)(hm + base + 32)); }
            __m256i vh = _mm256_or_si256(h0, h1), vo = _mm256_or_si256(_mm256_or_si256(v0, v1), vh);
            if (_mm256_testz_si256(vo, vo)) continue;
            _mm256_storeu_si256((__m256i *)(map + base), z);
            _mm256_storeu_si256((__m256i *)(map + base + 32), z);
            uint64_t hbits = 0;
            if (!_mm256_testz_si256(vh, vh)) {
                hbits = ~((uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(h0, z)) | (uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(h1, z)) << 32);
                _mm256_storeu_si256((__m256i *)(hm + base), z); _mm256_storeu_si256((__m256i *)(hm + base + 32), z);
                if (g_rg_full) for (uint64_t hb = hbits; hb; hb &= hb - 1) g_rg_full[id_off + base + (size_t)__builtin_ctzll(hb)] = 1;
            }
            uint32_t m0 = ~(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v0, z));
            uint32_t m1 = ~(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v1, z));
            uint64_t mask = (uint64_t)m0 | ((uint64_t)m1 << 32) | hbits;
            while (mask) {
                unsigned bit = (unsigned)__builtin_ctzll(mask); mask &= mask - 1;
                size_t j = base + bit;
                if (audio_free && is_async(mem + j * PG)) continue;
                if (ns[j]) continue;
                uint32_t id = (uint32_t)(id_off + j);
                if (is_load) rg_touch(id); else fn(id, w, j);
            }
        }
    }
}
#endif
static void rg_psweep_part(int k) {
#ifndef __APPLE__
    if (fast_sweep_on() && g_psw_bl[0] && g_psw_bl[1]) { rg_psweep_part_avx2(k); return; }
#endif
    size_t tot = g_psw_nq[0] + g_psw_nq[1], a = tot * (size_t)k / (size_t)g_psw_parts, b = tot * (size_t)(k + 1) / (size_t)g_psw_parts;
    uint32_t *ids = g_psw_ids[k]; size_t n = 0;
    for (size_t x = a; x < b; x++) {
        int w = x >= g_psw_nq[0]; size_t qi = w ? x - g_psw_nq[0] : x;
        uint8_t *map = w ? *pm2 : *pm1; uint64_t *q = (uint64_t *)map; uint32_t *bl = g_psw_bl[w];
        uint8_t *hm = g_lines ? (w ? g_m2h : g_m1h) : map; uint64_t *qh = (uint64_t *)hm;      /* (round 10) the other writers' marks */
        size_t i = !bl ? qi : (size_t)bl[qi >> 3] * 8 + (qi & 7);
        if (!q[i] && !qh[i]) continue;
        if (n + 8 > g_psw_cap) { g_psw_full = 1; break; }      /* (the rest stays marked: the serial sweep takes it) */
        uint8_t *mem = w ? (uint8_t *)(uintptr_t)WIN2 : g_win1;
        for (size_t j = i * 8; j < i * 8 + 8; j++) {
            uint8_t hv = hm[j];
            if (!map[j] && !hv) continue;
            map[j] = 0; hm[j] = 0;
            if (hv && hm != map && g_rg_full) g_rg_full[w ? g_rg_n1 + j : j] = 1;
            if (g_audio_free && is_async(mem + j * PG)) continue;
            if (w ? g_ns2[j] : g_ns1[j]) continue;
            ids[n++] = (uint32_t)(w ? g_rg_n1 + j : j);
        }
    }
    g_psw_n[k] = n;
}
static void rg_sweep_tt(void (*fn)(uint32_t id, int w, size_t j)) {
    if (g_blocks) bt_fold();
    if (!g_rg_full && g_lines) rg_full_init();      /* (round 10) the other writers' pages flagged from the first sweep on */
    if (g_full_sweep < 0) g_full_sweep = getenv("SSBU_R1_FULL_SWEEP") != NULL;
    if (!g_blk1 && !g_full_sweep && g_win1) blk1_init();
    if (g_blk1 && g_blk1_dirty) blk1_rebuild();
    if (g_psw_on < 0) { const char *e = getenv("SSBU_RB_PSWEEP"); g_psw_on = !(e && e[0] == '0'); }
    if (g_psw_on && g_ncp > 0 && g_ncp + 1 <= PSW_MAX) {
        int ok = 1;
        for (int k = 0; k <= g_ncp && ok; k++) if (!g_psw_ids[k]) { g_psw_ids[k] = VirtualAlloc(NULL, g_psw_cap * 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); ok = g_psw_ids[k] != NULL; }
        if (ok) {
            for (int w = 0; w < 2; w++) { size_t np = (size_t)((w ? WN2 : g_wn1) >> 12); uint32_t *bl = !g_blk1 ? NULL : w ? g_blk2_list : g_blk1_list;
                g_psw_bl[w] = bl; g_psw_nq[w] = !bl ? np / 8 : (w ? g_blk2_n : g_blk1_n) * 8; }
            g_psw_parts = g_ncp + 1; g_psw_full = 0;
            if (cp_par(rg_psweep_part)) {
                g_psw_runs++;
                for (int k = 0; k < g_psw_parts; k++) for (size_t n = 0; n < g_psw_n[k]; n++) {
                    uint32_t id = g_psw_ids[k][n]; int w = id >= g_rg_n1; fn(id, w, w ? id - g_rg_n1 : id); }
                if (!g_psw_full) return;
                g_psw_fallback++;                       /* a list was full: the marks it left go through the loop below */
            }
        }
    }
#ifndef __APPLE__
    if (fast_sweep_on() && g_blk1) { rg_sweep_serial_avx2(fn); return; }
#endif
    for (int w = 0; w < 2; w++) {
        uint8_t *map = w ? *pm2 : *pm1; size_t np = (size_t)((w ? WN2 : g_wn1) >> 12);
        uint8_t *mem = w ? (uint8_t *)(uintptr_t)WIN2 : g_win1;
        uint64_t *q = (uint64_t *)map;
        uint8_t *hm = g_lines ? (w ? g_m2h : g_m1h) : map; uint64_t *qh = (uint64_t *)hm;      /* (round 10) the other writers' marks */
        uint32_t *bl = !g_blk1 ? NULL : w ? g_blk2_list : g_blk1_list;
        size_t nq = !bl ? np / 8 : (w ? g_blk2_n : g_blk1_n) * 8;
        for (size_t qi = 0; qi < nq; qi++) {
            size_t i = !bl ? qi : (size_t)bl[qi >> 3] * 8 + (qi & 7);
            if (!q[i] && !qh[i]) continue;
            for (size_t j = i * 8; j < i * 8 + 8; j++) {
                uint8_t hv = hm[j];
                if (!map[j] && !hv) continue;
                map[j] = 0; hm[j] = 0;
                if (hv && hm != map && g_rg_full) g_rg_full[w ? g_rg_n1 + j : j] = 1;
                if (g_audio_free && is_async(mem + j * PG)) continue;
                if (w ? g_ns2[j] : g_ns1[j]) continue;          /* not simulation */
                fn((uint32_t)(w ? g_rg_n1 + j : j), w, j);
            }
        }
    }
}
static RgSlot *g_rg_cur; static int g_rg_fail_now; static int g_rgs_left;
#ifndef _WIN32
static void lb_first_write(uint32_t id, int fault); static void lb_drain(void);
#endif
#include "rb_learned.c"                              /* R4: the learned-set save (the ring on the normal, unmarked game build) */
/* (R2 round 3) SSBU_RB_SIM_PAGES=1: the captured pages counted per 1 MB block and pass kind (0 real, 1 re-run with the skips, 2 the
 * last re-run pass): which memory a frame writes, and which of it only the presentation writes (absent from the skipped passes). */
static int g_rgpg_on = -1; static int g_rgpg_kind; static long long g_rgpg_caps[3];
#define RGPG_N 16384
static struct { uint64_t blk; long long n[3]; } g_rgpg[RGPG_N];
static int r1_in_pool(const uint8_t *p); static volatile LONG g_npool;      /* (r1_state.c, below) */
static void r1_pool_map_update(void); static int r1_pool_page(const uint8_t *a);      /* (r1_state.c, below; LOADSNAP) */
static long long g_rgpg_pool[3], g_rgpg_ldn, g_rgpg_ldpool, g_rgpg_lds;
static void rgpg_note(uint8_t *a) {
    if (r1_in_pool(a)) g_rgpg_pool[g_rgpg_kind]++;
    uint64_t b = (uint64_t)(uintptr_t)a >> 20; unsigned h = (unsigned)((b * 0x9e3779b97f4a7c15ull) >> 50) % RGPG_N;
    for (int i = 0; i < 64; i++) { unsigned k = (h + (unsigned)i) % RGPG_N; if (g_rgpg[k].blk == b) { g_rgpg[k].n[g_rgpg_kind]++; return; } if (!g_rgpg[k].blk) { g_rgpg[k].blk = b; g_rgpg[k].n[g_rgpg_kind]++; return; } }
}
static uint32_t rg_pool_get_cap(void); static void rg_remark(uint32_t id);
static void rg_cap_page(uint32_t id, int w, size_t j) {
    if (g_rg_fail_now) { if (g_rg_poolfix) rg_remark(id); return; }
    uint32_t old = g_rg_idx[id];
    if (!w && g_dc[j]) {                                        /* decommitted by the game: its value is "decommitted" */
        if (old == RG_DECOM) return;
        if (!rg_push(g_rg_cur, id, old)) { g_rg_fail_now = 1; if (g_rg_poolfix) rg_remark(id); return; }
        g_rg_idx[id] = RG_DECOM; g_rg_cur->pages++;
        return;
    }
    uint32_t nb = rg_pool_get_cap();
    if (!nb || !rg_push(g_rg_cur, id, old)) { if (nb) rg_pool_put(nb); g_rg_fail_now = 1; if (g_rg_poolfix) rg_remark(id); return; }
    if (g_cph_dedup) cp_add_prev(rg_pool_ptr(nb), rg_addr(id), old >= 2 ? (long long)old - 2 : -1); else cp_add(rg_pool_ptr(nb), rg_addr(id));
    g_rg_idx[id] = nb; g_rg_cur->pages++;
    if (g_rgpg_on > 0) rgpg_note(rg_addr(id));
}
static void rg_load_page(uint32_t id, int w, size_t j) { (void)w; (void)j; rg_touch(id); }
/* (rb-8ms, TEST ONLY) SSBU_RB_TEST_PERTURB=<mask>: at the safe point after the first re-run pass of a rollback (k >= 2), what a load
 * does to the caches / TLB, without a load: bit 1 = a write-watch reset of a written 4 MB MEM_WRITE_WATCH region (as the stacks' and
 * extras' write watch of a load / capture); bit 2 = every page marked since the last sweep (= written by that pass) written over with
 * itself through non-temporal stores (the cache lines dropped, the values unchanged). The next pass is timed apart (r1_ring.c,
 * "first after a test reload"). */
static void rg_test_perturb(int mask) {
    if (mask & 12) {      /* 4: the copy threads (main + helpers) copy 3500 pages between two host buffers, non-temporal like a load; 8: the helpers only */
        static uint8_t *sa, *sb; size_t np = 3500;
        if (!sa) { sa = VirtualAlloc(NULL, np * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); sb = VirtualAlloc(NULL, np * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
        if (sa && sb) { for (size_t i = 0; i < np; i++) cp_add(sb + i * PG, sa + i * PG); g_cp_nt = 1; g_cp_mw = (mask & 8) ? 0.0 : 1.0; cp_run(); g_cp_nt = 0; g_cp_mw = 1.0; }
    }
    if (mask & 1) {
        static uint8_t *ww; static SIZE_T wwn = 4u << 20;
        if (!ww) ww = VirtualAlloc(NULL, wwn, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
        if (ww) { for (SIZE_T o = 0; o < wwn; o += PG) ww[o]++; static void *addr[1024]; ULONG_PTR n = 1024; ULONG gr; GetWriteWatch(WRITE_WATCH_FLAG_RESET, ww, wwn, addr, &n, &gr); }
    }
    if (mask & 2) {
        static __declspec(align(64)) uint8_t tmp[PG];
        for (int w = 0; w < 2; w++) {
            uint8_t *map = w ? *pm2 : *pm1; size_t np = (size_t)((w ? WN2 : g_wn1) >> 12);
            uint8_t *mem = w ? (uint8_t *)(uintptr_t)WIN2 : g_win1;
            uint64_t *q = (uint64_t *)map;
            uint32_t *bl = !g_blk1 ? NULL : w ? g_blk2_list : g_blk1_list;
            size_t nq = !bl ? np / 8 : (w ? g_blk2_n : g_blk1_n) * 8;
            for (size_t qi = 0; qi < nq; qi++) {
                size_t i = !bl ? qi : (size_t)bl[qi >> 3] * 8 + (qi & 7);
                if (!q[i]) continue;
                for (size_t j = i * 8; j < i * 8 + 8; j++) {
                    if (!map[j] || (w ? g_ns2[j] : g_ns1[j]) || (!w && g_dc[j])) continue;
                    if (g_audio_free && is_async(mem + j * PG)) continue;
                    memcpy(tmp, mem + j * PG, PG); cp_page_nt(mem + j * PG, tmp);
                }
            }
        }
        _mm_sfence();
    }
}
/* (round 13, TEST ONLY) SSBU_RB_TEST_PART=<mask> (rb_rollback.c): between the first and the second re-run pass of a rollback (k >= 2),
 * with every thread held, parts of a load's work that change no guest byte; the second (last) re-run pass then shows which part makes
 * the first re-run pass after a load dearer than the others (the bench's "first" / "last" columns; the bisection of the round 10 plan):
 * 1 the hold itself (r1_ring_hold / let go, always made); 2 a read of the mark maps' blocks (the sweep's reads); 4 main copies 160 pages
 * between two host buffers (LOADSNAP's part on main); 8 the copy helpers (other L3) rewrite the last load's pages with their own bytes,
 * non-temporal (the copy's effect on main's caches); 16 a protection change on 2 MB of a host buffer (a TLB flush of the process);
 * 32 main reads the last load's page list and each page's index entry (the list build). */
static void rg_helpers_on(int other);
static void rg_test_part(int mask) {
    if (mask & 2) { volatile uint64_t acc = 0;
        for (int w = 0; w < 2; w++) {
            uint8_t *map = w ? *pm2 : *pm1; size_t np = (size_t)((w ? WN2 : g_wn1) >> 12);
            uint64_t *q = (uint64_t *)map; uint32_t *bl = !g_blk1 ? NULL : w ? g_blk2_list : g_blk1_list;
            size_t nq = !bl ? np / 8 : (w ? g_blk2_n : g_blk1_n) * 8;
            for (size_t qi = 0; qi < nq; qi++) { size_t i = !bl ? qi : (size_t)bl[qi >> 3] * 8 + (qi & 7); acc += q[i]; }
        } (void)acc; }
    if (mask & 4) { static uint8_t *a, *b; size_t np = 160;
        if (!a) { a = VirtualAlloc(NULL, np * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); b = VirtualAlloc(NULL, np * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
        if (a && b) for (size_t i = 0; i < np; i++) { a[i * PG] = (uint8_t)i; memcpy(b + i * PG, a + i * PG, PG); } }
    if (mask & 8) {
        rg_helpers_on(1);
        for (size_t n = 0; n < g_rg_ntl; n++) { uint32_t id = g_rg_tl[n]; if (id < g_rg_n1 && g_dc[id]) continue; uint8_t *a = rg_addr(id);
            if (id < g_rg_n1 + g_rg_n2 && g_audio_free && is_async(a)) continue; cp_add(a, a); }
        g_cp_nt = 1; g_cp_mw = 0.0; cp_run(); g_cp_nt = 0; g_cp_mw = 1.0; _mm_sfence(); }
    if (mask & 16) { static uint8_t *t; size_t n = 2u << 20; DWORD old;
        if (!t) { t = VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (t) for (size_t o = 0; o < n; o += PG) t[o] = 1; }
        if (t) { VirtualProtect(t, n, PAGE_READONLY, &old); VirtualProtect(t, n, PAGE_READWRITE, &old); } }
    if (mask & 32) { volatile uint64_t acc = 0; for (size_t n = 0; n < g_rg_ntl; n++) { uint32_t id = g_rg_tl[n]; acc += g_rg_idx[id] + (uintptr_t)rg_addr(id); } (void)acc; }
}
static void rg_remark(uint32_t id) {                     /* (hs14) a window page marked as written again (a capture given up) */
    if (id < g_rg_n1) (g_lines ? g_m1h : *pm1)[id] = 1; else if (id < g_rg_n1 + g_rg_n2) (g_lines ? g_m2h : *pm2)[id - g_rg_n1] = 1;      /* (round 10: whole page) */
}
static void rg_slot_drop(RgSlot *s, int log_too) {     /* log_too: the values in its undo log are no longer reachable */
    if (g_bu) { bu_drop(s); s->nent = 0; s->frame = -1; return; }
    if (log_too) for (size_t i = 0; i < s->nent; i++) rg_pool_put(s->ent[2 * i + 1]);
    s->nent = 0; s->frame = -1;
}
static RgSlot *rg_slot(int i);
/* (hs14) the oldest slots no rollback can need (a newer slot at or before g_rg_need exists) dropped; their buffers back to the pool */
static int rg_free_unneeded(void) {
    int n = 0;
    if (g_rg_need < 0) return 0;
    while (g_rg_count >= 2 && rg_slot(1)->frame <= g_rg_need) { rg_slot_drop(rg_slot(0), 1); g_rg_head = (g_rg_head + 1) % g_rg_cap; g_rg_count--; n++; }
    g_rg_freed_slots += n;
    return n;
}
static uint32_t rg_pool_get_cap(void) {                  /* a buffer for the capture now running */
    uint32_t nb = rg_pool_get();
    if (!nb && g_rg_poolfix && rg_free_unneeded()) nb = rg_pool_get();
    return nb;
}
static void rg_cb_find(void) {
    if (g_rg_cb_ok >= 0) return;
    uint64_t a = map_sym("g_cbs"), n = map_sym("g_ncbs"), all = map_sym("g_all_cb");
    size_t nvn_gl_r1_cb_size(void);                      /* (R3 pub1) the entry size from nvn_gl.c itself: the compiler of the package exe put g_ncbs between the two arrays */
    g_rg_cb_ok = a && n && all && (all - a == 512ull * RG_CBS_SIZE || nvn_gl_r1_cb_size() == RG_CBS_SIZE);
    if (g_rg_cb_ok) { g_rg_cbs = (uint8_t *)(uintptr_t)a; g_rg_ncbs = (int *)(uintptr_t)n; }
    LOG("r1: RING: command-buffer save area of nvn_gl.c %s (g_cbs %llx, g_ncbs %llx, g_all_cb %llx)\n", g_rg_cb_ok ? "found: saved per slot" : "NOT found (layout differs): the newest capture's is put back at every load",
        (unsigned long long)a, (unsigned long long)n, (unsigned long long)all);
}
static int rg_cb_capture(RgSlot *s) {
    s->ncbs = 0; s->cbd_used = 0;
    if (!g_rg_cb_ok) return 1;
    int n = *g_rg_ncbs; if (n < 0 || n > 512) return 0;
    memcpy(s->cbs, g_rg_cbs, (size_t)n * RG_CBS_SIZE);
    for (int i = 0; i < n; i++) {
        uint8_t *e = g_rg_cbs + (size_t)i * RG_CBS_SIZE;
        size_t len = *(size_t *)(e + 16); uint8_t *d = *(uint8_t **)(e + 128);
        if (!*(void **)e || !len || !d) continue;
        if (!rg_vcom(s->cbd, &s->cbd_com, s->cbd_used + len, 1u << 20)) return 0;
        memcpy(s->cbd + s->cbd_used, d, len); s->cbd_used += len;
    }
    s->ncbs = n;
    return 1;
}
TT_DEFV(rg_cb_load, (RgSlot *s), (s), 12)
static void rg_cb_load_tt(RgSlot *s) {
    if (g_rg_cb_ok) {
        size_t off = 0;
        for (int i = 0; i < s->ncbs; i++) {
            uint8_t *e = g_rg_cbs + (size_t)i * RG_CBS_SIZE, *se = s->cbs + (size_t)i * RG_CBS_SIZE;
            uint8_t *d = *(uint8_t **)(e + 128); size_t cap = *(size_t *)(e + 136);
            memcpy(e, se, 128);                                 /* cb + the record's copy; the save area's own buffer stays */
            size_t len = *(size_t *)(se + 16);
            if (*(void **)se && len && *(uint8_t **)(se + 128)) {
                if (cap < len) { cap = len + 65536; d = realloc(d, cap); }
                memcpy(d, s->cbd + off, len); off += len;
            }
            *(uint8_t **)(e + 128) = d; *(size_t *)(e + 136) = cap;
        }
        *g_rg_ncbs = s->ncbs;
    }
    nvn_r1_cb_restore();
}
void fontll_rb_save(int slot); void fontll_rb_load(int slot);
TT_DEFV(rg_meta_capture, (RgSlot *s, Ctx *c), (s, c), 13)
static void rg_meta_capture_tt(RgSlot *s, Ctx *c) {       /* threads still held: their places, the fibers, the command buffers */
    fontll_rb_save((int)(s - g_rg));                      /* (crash phase) the font engines' settings (nnfontll.c) */
    s->ctx = *c;
    { long long nvn_r1_posted(void); s->posted = nvn_r1_posted(); }
    { long nvn_win_acq_next(void); s->acq_next = nvn_win_acq_next(); }
    { unsigned long long audio_rb_save(void); s->snd_mix = audio_rb_save(); }
    { uint32_t nnldn_ring_capture(uint32_t oldest_tag); s->nex_tag = nnldn_ring_capture(g_rg_count > 0 && rg_slot(0) != s ? rg_slot(0)->nex_tag : 0); }      /* (SSBU_ONLINE_NEX_REPLAY) */
    s->nth = g_nth; s->ninfo = g_ninfo;
    memcpy(s->th, g_th, (size_t)g_nth * sizeof *g_th);
    for (int i = 0; i < s->nth; i++) { s->th[i].held = 0; s->th[i].cok = 0; }
    tls_save(&s->tls);
    s->nfib = g_nfib; memcpy(s->fib, g_fib, (size_t)g_nfib * sizeof *g_fib);
    s->fpool_used = 0;
    if (g_fpool_used && rg_vcom(s->fpool, &s->fpool_com, g_fpool_used, 1u << 20)) { memcpy(s->fpool, g_fpool, g_fpool_used); s->fpool_used = g_fpool_used; }
    else if (g_fpool_used) for (int i = 0; i < s->nfib; i++) s->fib[i].susp = 0;
    if (!rg_cb_capture(s)) s->ncbs = 0;
}
static void rg_free_all(void) {                         /* (hs13) a ring that could not be made: what it took is given back */
    bu_free();
    tbl_free(g_rg_idx);
    tbl_free(g_rg_touch);
    tbl_free(g_rg_tl);
    if (g_rg_pool) VirtualFree(g_rg_pool, 0, MEM_RELEASE);
    tbl_free(g_rg_free);
    free(g_rg_xa); free(g_rg_xb);
    for (int i = 0; g_rg && i < g_rg_cap; i++) {
        RgSlot *s = &g_rg[i];
        if (s->ent) VirtualFree(s->ent, 0, MEM_RELEASE);
        if (s->fpool) VirtualFree(s->fpool, 0, MEM_RELEASE);
        if (s->cbd) VirtualFree(s->cbd, 0, MEM_RELEASE);
        free(s->fib); free(s->cbs);
    }
    free(g_rg);
    g_rg_idx = g_rg_tl = g_rg_free = NULL; g_rg_touch = g_rg_pool = NULL; g_rg_xa = g_rg_xb = NULL; g_rg = NULL;
    g_rg_pcom = 0; g_rg_bump = 0; g_rg_nfree = 0;
}
/* (rb-ms 2026-11-10) SSBU_RB_LOADHASH=1: captures hash the pages they copy, loads skip the pages already holding the value (r1_state.c cp_part_hash) */
/* (rb-8ms 2026-11-12) default 6 = bits 2 + 4: a capture does not keep a page written with the same bytes as its newest value (~63% of
 * them: capture 1.45 -> 1.27 ms, ~1100 pages kept of ~2950), a load hashes only the pages that were "the same" at their newest capture and
 * skips those that still are (~54%; the others are copied at once): load 1.95 -> 1.67 ms (TaC). SSBU_RB_LOADHASH=0: off (as before).
 * (26/12) The default only with the AES hash (cph_pick): on a processor without AES-NI the hash is a sum of products, a weaker one that no
 * match has tried, and a changed page it misses is a wrong frame that nobody sees. There every page is copied, unless SSBU_RB_LOADHASH asks.
 * (No miss is known of either: tests/test_rb_page_hash.py.) */
static int rg_loadhash(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_LOADHASH"); v = e && *e ? atoi(e) : cph_strong() ? 6 : 0;
    if (!v) LOG("r1: RING: every page written is copied, none skipped by its hash (%s)\n", e && *e ? "SSBU_RB_LOADHASH=0" : "no AES hash here"); } return v; }
static int rg_init(void) {
    g_rg_n1 = g_win1 ? (size_t)(g_wn1 >> 12) : 0; g_rg_n2 = (size_t)(WN2 >> 12);
    g_rg_nx = 0; for (int i = 0; i < g_nx; i++) g_rg_nx += g_x[i].n / PG;
    size_t tot = g_rg_n1 + g_rg_n2 + g_rg_nx;
    { const char *e = getenv("SSBU_RB_DEPTH"); if (e) g_rg_depth = atoi(e); if (g_rg_depth < 1) g_rg_depth = 1; if (g_rg_depth > RG_MAXSLOT - 1) g_rg_depth = RG_MAXSLOT - 1; }
    g_rg_cap = g_rg_depth + 1;
    rg_full_init(); g_bu = rb_blocks_wanted() && g_blocks && g_rg_full && !g_ls_active;      /* rb_blocks.c */
    g_rg_idx = tbl_alloc(tot * 4);                     /* (round 20) SSBU_RB_TBL_LAZY: reserved, committed on first access */
    g_rg_touch = tbl_alloc(tot);
    g_rg_tlcap = 8u << 20; g_rg_tl = tbl_alloc(g_rg_tlcap * 4);
    if (g_pf_pool_ready) { g_rg_pool = g_pf_pool_ready; g_rg_pcom = g_pf_pool_ready_com; g_pf_pool_ready = NULL; }      /* (feat/rb-start, r1_state.c SSBU_RB_PREFILL_POOL) reserved early, its first MB in memory */
    else g_rg_pool = rg_vres(g_bu ? PG : (size_t)RG_POOL_MAX * PG);
    g_rg_free = tbl_alloc((size_t)RG_POOL_MAX * 4);
    rt_memtag("rb_ring_idx", g_rg_idx, tot * 4); rt_memtag("rb_ring_touch", g_rg_touch, tot); rt_memtag("rb_ring_tl", g_rg_tl, g_rg_tlcap * 4); rt_memtag("rb_ring_pool", g_rg_pool, (size_t)RG_POOL_MAX * PG); rt_memtag("rb_ring_free", g_rg_free, (size_t)RG_POOL_MAX * 4);
    g_rg_xa = malloc((g_rg_nx + 1) * sizeof *g_rg_xa); g_rg_xb = malloc((g_rg_nx + 1) * sizeof *g_rg_xb);
    g_rg = calloc((size_t)g_rg_cap, sizeof *g_rg);
    if (g_bu && !(bu_alloc() && bu_tables(tot))) { LOG("r1: RING: the blocks' tables could not be made\n"); rg_free_all(); return 0; }
    if (rb_test_nomem() == 3 || !g_rg_idx || !g_rg_touch || !g_rg_tl || !g_rg_pool || !g_rg_free || !g_rg_xa || !g_rg_xb || !g_rg) { LOG("r1: RING: allocation FAILED%s\n", rb_test_nomem() == 3 ? " (TEST: SSBU_RB_NET_TEST_NOMEM=3)" : ""); rg_free_all(); return 0; }
    size_t e = 0;
    for (int i = 0; i < g_nx; i++) for (size_t o = 0; o < g_x[i].n; o += PG) { g_rg_xa[e] = g_x[i].a + o; g_rg_xb[e] = g_x[i].b + o; e++; }
    for (int i = 0; i < g_rg_cap; i++) {
        RgSlot *s = &g_rg[i]; s->frame = -1;
        s->ent = (uint32_t *)rg_vres(RG_ENT_RES); s->fpool = rg_vres(RG_FP_RES); s->cbd = rg_vres(RG_CB_RES);
        s->fib = malloc(1024 * sizeof *s->fib); s->cbs = malloc(512 * RG_CBS_SIZE);
        if (!s->ent || !s->fpool || !s->cbd || !s->fib || !s->cbs) { LOG("r1: RING: slot allocation FAILED\n"); rg_free_all(); return 0; }
    }
    for (int k = 0; k < 5; k++) if (!g_rgc[k]) g_rgc[k] = calloc(RG_NST, sizeof(double));
    if (!g_rgc_pg) g_rgc_pg = calloc(RG_NST, sizeof(size_t));
    if (!g_rgc_xp) g_rgc_xp = calloc(RG_NST, sizeof(size_t));
    for (int k = 0; k < 5; k++) if (!g_rgc[k]) { LOG("r1: RING: statistics allocation FAILED\n"); rg_free_all(); return 0; }
    if (!g_rgc_pg || !g_rgc_xp) { LOG("r1: RING: statistics allocation FAILED\n"); rg_free_all(); return 0; }
    if (getenv("SSBU_RB_PARK_MS")) g_rg_park_ms = atof(getenv("SSBU_RB_PARK_MS"));
    rg_cb_find(); cp_init();
    if (!g_bu && rg_loadhash()) {                          /* (rb-ms) SSBU_RB_LOADHASH: a hash per pool buffer (r1_state.c cp_part_hash) */
        if (!g_cph) { g_cph = VirtualAlloc(NULL, (size_t)RG_POOL_MAX * 16, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); g_cph_ok = VirtualAlloc(NULL, (size_t)RG_POOL_MAX, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
        if ((rg_loadhash() & 2) && !g_cph_same) g_cph_same = VirtualAlloc(NULL, (size_t)RG_POOL_MAX, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (g_cph && g_cph_ok) { memset(g_cph_ok, 0, (size_t)RG_POOL_MAX); g_cph_pool = g_rg_pool; g_cph_n = RG_POOL_MAX; if (g_cph_same) { memset(g_cph_same, 0, (size_t)RG_POOL_MAX); g_cph_dedup = 1; } }
        else g_cph = NULL;
        cph_pick();
        LOG("r1: RING: loads skip the pages that hash as the value loaded (SSBU_RB_LOADHASH=%d, hash %s, nt %s, sweep %s)%s\n",
            rg_loadhash(), g_cph_aesni ? "AES-NI" : g_cph_avx2 ? "AVX2" : "SSE2",
            g_cp_nt_fn == cp_page_nt_sse2 ? "SSE2" : "AVX2", fast_sweep_on() ? "AVX2" : "scalar",
            g_cph ? "" : ": NOT on (no memory for the hashes)");
    }
    if (g_bu) LOG("r1: RING: saves and loads by blocks of 256 bytes (SSBU_RB_BLOCKS): old blocks kept, no page copied whole\n");
    LOG("r1: RING on: depth %d frames (%d states), pages: window 1 %zu, window 2 %zu, extras %zu (%.1f MB); pool up to %.0f GB; hold limit %.1f ms\n",
        g_rg_depth, g_rg_cap, g_rg_n1, g_rg_n2, g_rg_nx, g_rg_nx * PG / 1048576.0, (double)RG_POOL_MAX * PG / 1073741824.0, g_rg_park_ms);
    return 1;
}
static RgSlot *rg_slot(int i) { return &g_rg[(g_rg_head + i) % g_rg_cap]; }     /* i = 0 oldest */
static void jl2_load_check(long long frame, int k); static void jl2_hold_note(int kind, long long frame); static void jl2_dump(const char *why); static void jl2_init(void);      /* (rb-8ms 13/11) SSBU_RB_JOBLOG=2, at the end */
static void ma_open(void);
void r1_ring_let_go(void) { if (g_rg_kept) { unpark(); g_rg_kept = 0; } }      /* after a capture made with g_rg_keep and no load */
/* (R3 hs11) the threads held for a load that follows at once, WITHOUT a capture of the state that is about to be thrown away
 * (the load finds what was written since the newest capture by its own sweep); r1_ring_load / r1_ring_let_go lets them go */
int r1_ring_hold(void) {
    if (!g_rg_ready || g_rg_kept) return g_rg_kept;
    if (!ra_hold_quiet(g_rg_park_ms)) return 0;
    jl2_hold_note(9, g_ff);
    ma_open();
    g_rg_kept = 1; return 1;
}
long long r1_ring_oldest(void) { return g_rg_count ? rg_slot(0)->frame : -1; }
long long r1_ring_newest(void) { return g_rg_count ? rg_slot(g_rg_count - 1)->frame : -1; }
double r1_ring_last_ms(int load) { return g_rg_last[load ? 1 : 0]; }
void r1_ring_release(void) {                              /* every slot dropped: the newest values stay (g_rg_idx), the logs' old values go back to the pool */
    for (int i = 0; i < g_rg_count; i++) rg_slot_drop(rg_slot(i), 1);
    ma_open();
    g_rg_count = 0; g_rg_head = 0;
    { void nnldn_ring_reset(void); nnldn_ring_reset(); }      /* (SSBU_ONLINE_NEX_REPLAY) no load can come: the NEX stream log is dropped */
}
/* (R3 hs16, test) the metadata parts of captures / loads, ms (printed with SSBU_RB_HOLD_PROF) */
static double g_mp[9], g_mp_b[2]; static long long g_mp_n[2];
static void rg_meta_prof_report(void) {
    if (g_hp_on <= 0) return;
    double a = g_mp_n[0] ? (double)g_mp_n[0] : 1, b = g_mp_n[1] ? (double)g_mp_n[1] : 1;
    LOG("r1: META PROF captures %lld: fibers %.4f (fiber pool %.0f KB), command buffers %.4f (%.0f KB), threads %.4f, let go %.4f ms; loads %lld: thread registers %.4f, fibers %.4f, catch table %.4f, command buffers %.4f, let go %.4f ms\n",
        g_mp_n[0], g_mp[0] / a, g_mp_b[0] / a / 1024, g_mp[1] / a, g_mp_b[1] / a / 1024, g_mp[2] / a, g_mp[3] / a, g_mp_n[1], g_mp[4] / b, g_mp[5] / b, g_mp[6] / b, g_mp[7] / b, g_mp[8] / b);
}
/* (Arena perf) EXTRAS THROUGH WRITE WATCH (see the allocations in os_threads.c, boot.c, r1_state.c): rgx_each calls fn(e)
 * for every extras page written since the last capture / load (the OS's write watch, reset by the call; the threads are
 * held, so nothing writes in between), and for every page of a range the OS does not watch. Correct also before the
 * first reset (the OS then lists every page written since the allocation: more pages, never fewer). SSBU_RB_XWW=0: off. */
static int g_pw_nx, g_pw_x_ready; static void **g_pw_xaddr; static ULONG_PTR *g_pw_xcnt; static int8_t *g_pw_xok;      /* (rb-8ms, rg_pww below) */
static int g_rgx_ww = -1; static void **g_rgx_addr; static size_t g_rgx_cap, g_rgx_nq, g_rgx_qcap; static uint32_t *g_rgx_q; static uint8_t *g_rgx_res;
static double g_rgx_ms[2]; static long long g_rgx_n[2], g_rgx_pages[2], g_rgx_fallback[2];
static int rgx_on(void) { if (g_rgx_ww < 0) { const char *e = getenv("SSBU_RB_XWW"); g_rgx_ww = !(e && e[0] == '0'); } return g_rgx_ww > 0 && rb_feat(16, 1); }      /* (bit 16 of the A/B test) */
/* an extras range can span several allocations (64 KB TLS blocks and stacks side by side are one run of pages): it is split
 * at the allocations (VirtualQuery, once per set of ranges); each piece is asked on its own (ww: -1 not asked yet, 0 the OS
 * does not watch it: compared / copied whole from then on, 1 watched) */
typedef struct { uint8_t *a; size_t n, e0; int ww; } RgxSub;
static RgxSub *g_rgx_sub; static int g_rgx_nsub, g_rgx_subcap; static uint64_t g_rgx_sig; static int g_rgx_nww;
static void rgx_build(void) {
    uint64_t sig = (uint64_t)g_nx; for (int i = 0; i < g_nx; i++) sig = sig * 131 + (uint64_t)(uintptr_t)g_x[i].a + g_x[i].n;
    if (g_rgx_sub && sig == g_rgx_sig) return;
    g_rgx_sig = sig; g_rgx_nsub = 0; size_t e0 = 0;
    for (int i = 0; i < g_nx; i++) {
        uint8_t *p = g_x[i].a, *end = g_x[i].a + g_x[i].n;
        while (p < end) {
            MEMORY_BASIC_INFORMATION m; uint8_t *q = end;
            if (VirtualQuery(p, &m, sizeof m)) {
                void *ab = m.AllocationBase; q = (uint8_t *)m.BaseAddress + m.RegionSize;
                while (q < end && VirtualQuery(q, &m, sizeof m) && m.AllocationBase == ab) q = (uint8_t *)m.BaseAddress + m.RegionSize;
                if (q > end || q <= p) q = end;
            }
            if (g_rgx_nsub >= g_rgx_subcap) { int nc = g_rgx_subcap ? g_rgx_subcap * 2 : 64; RgxSub *ns = realloc(g_rgx_sub, (size_t)nc * sizeof *ns); if (!ns) { g_rgx_ww = 0; return; } g_rgx_sub = ns; g_rgx_subcap = nc; }
            RgxSub *s = &g_rgx_sub[g_rgx_nsub++]; s->a = p; s->n = (size_t)(q - p); s->e0 = e0 + (size_t)(p - g_x[i].a) / PG; s->ww = -1;
            p = q;
        }
        e0 += g_x[i].n / PG;
    }
}
static void rgx_each(int kind, void (*fn)(size_t e)) {
    double t = now_ms();
    int on = rgx_on(); if (on) rgx_build(); on = on && g_rgx_ww > 0;
    if (!on) {                                         /* every extras page */
        for (size_t e = 0; e < g_rg_nx; e++) fn(e);
        g_rgx_pages[kind] += (long long)g_rg_nx; g_rgx_ms[kind] += now_ms() - t; g_rgx_n[kind]++; return;
    }
    g_rgx_nww = 0;
    for (int i = 0; i < g_rgx_nsub; i++) {
        RgxSub *s = &g_rgx_sub[i]; size_t np = s->n / PG;
        if (s->ww != 0) {
            if (g_rgx_cap < np) { free(g_rgx_addr); g_rgx_cap = np + 256; g_rgx_addr = malloc(g_rgx_cap * sizeof *g_rgx_addr); if (!g_rgx_addr) g_rgx_cap = 0; }
            ULONG_PTR cnt = np; ULONG gran = 0; void **ad = g_rgx_addr; int ok;
            if (g_pw_x_ready && i < g_pw_nx && g_pw_xok[i] >= 0) { ok = g_pw_xok[i] == 1; cnt = g_pw_xcnt[i]; ad = g_pw_xaddr + s->e0; }      /* (rb-8ms) asked already (rg_pww) */
            else ok = g_rgx_addr && GetWriteWatch(WRITE_WATCH_FLAG_RESET, s->a, s->n, g_rgx_addr, &cnt, &gran) == 0 && gran == PG && cnt <= np;
            if (ok) {
                s->ww = 1; g_rgx_nww++;
                for (ULONG_PTR k = 0; k < cnt; k++) { size_t off = (size_t)((uint8_t *)ad[k] - s->a) / PG; if (off < np) fn(s->e0 + off); }
                g_rgx_pages[kind] += (long long)cnt; continue;
            }
            s->ww = 0;                                    /* (not watched: never asked again) */
        }
        g_rgx_fallback[kind]++;
        for (size_t p = 0; p < np; p++) fn(s->e0 + p);
        g_rgx_pages[kind] += (long long)np;
    }
    g_pw_x_ready = 0;
    g_rgx_ms[kind] += now_ms() - t; g_rgx_n[kind]++;
}
static void rgx_queue(size_t e) {                       /* capture: compare page e with its newest value */
    if (g_rgx_nq >= g_rgx_qcap) return;
    cp_add(g_rg_xa[e], rg_src((uint32_t)(g_rg_n1 + g_rg_n2 + e))); g_rgx_q[g_rgx_nq++] = (uint32_t)e;
}
static void rgx_touch(size_t e) { rg_touch((uint32_t)(g_rg_n1 + g_rg_n2 + e)); }      /* load: page e copied back */
/* (Arena perf) the guest stacks inside the windows: the pages written since the last question are marked (stores relative to
 * the SP carry no mark: runtime.h wrsN). Called with every guest thread held, right before a sweep. */
void os_r1_stacks(void (*cb)(uint64_t lo, uint64_t n));
static void **g_sw_addr; static size_t g_sw_cap; static long long g_sw_pages, g_sw_calls, g_sw_fail, g_sw_badsp; static double g_sw_ms;
static void rg_stack_one(uint64_t lo, uint64_t n, void **buf, size_t cap, long long *pages, long long *fail) {      /* (rb-8ms) one stack, its own buffer */
    uint64_t w1 = (uint64_t)(uintptr_t)g_win1, a = lo & ~0xfffull, e = (lo + n + 0xfff) & ~0xfffull; uint8_t *map; uint64_t base;
    if (w1 && a >= w1 && e <= w1 + g_wn1) { map = g_lines ? g_m1h : *pm1; base = w1; } else if (a >= WIN2 && e <= WIN2 + WN2) { map = g_lines ? g_m2h : *pm2; base = WIN2; } else return;      /* (round 10: whole pages) */
    size_t np = (size_t)((e - a) >> 12); if (!map || !buf) return;
    ULONG_PTR cnt = np; ULONG gran = 0;
    if (np > cap || GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void *)(uintptr_t)a, (SIZE_T)(e - a), buf, &cnt, &gran) != 0) {      /* not watched / not committed: every page marked */
        (*fail)++;                                     /* only the committed, writable parts (a stack freed since may be decommitted) */
        for (uint64_t q = a; q < e;) { MEMORY_BASIC_INFORMATION m; if (!VirtualQuery((void *)(uintptr_t)q, &m, sizeof m)) break;
            uint64_t qe = (uint64_t)(uintptr_t)m.BaseAddress + m.RegionSize; if (qe > e) qe = e;
            if (m.State == MEM_COMMIT && (m.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(m.Protect & PAGE_GUARD)) for (uint64_t r = q; r < qe; r += 0x1000) map[(r - base) >> 12] = 1;
            q = qe; }
        return; }
    for (ULONG_PTR k = 0; k < cnt; k++) map[((uint64_t)(uintptr_t)buf[k] - base) >> 12] = 1;
    *pages += (long long)cnt;
}
/* (round 15) SSBU_RB_STKSKIP (1 = on, 2 = control, 0 = off; default below): a thread's OWN stack is not asked again while the thread has
 * not run since that stack's last question (QueryThreadCycleTime unchanged, ~1 us against ~3.7 us for a GetWriteWatch): its SP-relative
 * stores are the only unmarked writes there, and it made none (the guest code of other threads marks what it writes). Fibres' stacks
 * (a fibre can run on any thread) are always asked. The writes it did not see stay in the OS's watch and come with the next question.
 * Control (=2): every stack asked, the pages found on those that would have been skipped counted (must stay 0: a host handler writing
 * into a sleeping thread's stack for it would show there). Report line "RING stack questions".
 * RESULT (round 15, loop BF r15h1, control): ~9.8 of ~56 stacks per question round would be skipped, but 2618 pages were found on them in
 * 27659 such questions (the load's own copies into held threads' stacks show up at the next question): not proved safe, and the gain is
 * at most ~10 x 2.7 us per round. OFF by default (0); do not turn on without handling the load's writes. */
static int g_sk_on = -1; static uint64_t g_sk_cyc[R1_STK_MAX], g_sk_lo[R1_STK_MAX]; static uint8_t g_sk_have[R1_STK_MAX], g_sk_flag;
static long long g_sk_asked, g_sk_skipped, g_sk_ctl_n, g_sk_ctl_pages, g_sk_qfail;
static void (*g_sk_inner)(uint64_t lo, uint64_t n);
void os_r1_stacks_ex(void (*cb)(int idx, uint64_t lo, uint64_t n, HANDLE h));
static void rg_sk_cb(int i, uint64_t lo, uint64_t n, HANDLE h) {
    g_sk_flag = 0;
    if (g_sk_on > 0 && h && i < R1_STK_MAX) {
        ULONG64 cy = 0;
        if (QueryThreadCycleTime(h, &cy)) {
            if (g_sk_have[i] && cy == g_sk_cyc[i] && lo == g_sk_lo[i]) { if (g_sk_on == 1) { g_sk_skipped++; return; } g_sk_flag = 1; g_sk_ctl_n++; }
            else { g_sk_cyc[i] = cy; g_sk_lo[i] = lo; g_sk_have[i] = 1; }
        } else { g_sk_have[i] = 0; g_sk_qfail++; }
    }
    g_sk_asked++;
    g_sk_inner(lo, n);
}
static void rg_stacks_each(void (*cb)(uint64_t lo, uint64_t n)) {
    if (g_sk_on < 0) { const char *e = getenv("SSBU_RB_STKSKIP"); g_sk_on = e ? atoi(e) : 0; }
    if (g_sk_on <= 0) { os_r1_stacks(cb); return; }                 /* (off: the plain list, as before) */
    g_sk_inner = cb; os_r1_stacks_ex(rg_sk_cb); g_sk_flag = 0;
}
static void rg_stack_cb(uint64_t lo, uint64_t n) {
    long long p0 = g_sw_pages; int fl = g_sk_flag;
    size_t np = (size_t)((((lo + n + 0xfff) & ~0xfffull) - (lo & ~0xfffull)) >> 12);
    if (g_sw_cap < np) { free(g_sw_addr); g_sw_cap = np + 256; g_sw_addr = malloc(g_sw_cap * sizeof *g_sw_addr); if (!g_sw_addr) { g_sw_cap = 0; return; } }
    rg_stack_one(lo, n, g_sw_addr, g_sw_cap, &g_sw_pages, &g_sw_fail);
    if (fl) g_sk_ctl_pages += g_sw_pages - p0;
}
/* (rb-8ms 2026-11-11) THE WRITE-WATCH QUESTIONS ON EVERY COPY THREAD. A capture / load asked the OS one stack and one extras piece at a time
 * on main (~60 GetWriteWatch, 0.06 + 0.04 ms). rg_pww asks them all before the sweep, spread over main and the copy helpers: the stacks'
 * pages are marked in the mark maps as rg_stack_cb does (two threads may set the same byte to 1), the extras' answers are kept per piece
 * for the rgx_each that follows (it uses them instead of asking). Same questions, same answers. SSBU_RB_PWW=0: on main as before. */
static uint64_t g_pw_lo[R1_STK_MAX], g_pw_n[R1_STK_MAX]; static int g_pw_ns, g_pw_nx, g_pw_parts, g_pw_on = -1, g_pw_stacks_done, g_pw_x_ready;
static void **g_pw_buf[PSW_MAX]; static size_t g_pw_bufcap; static long long g_pw_pages[PSW_MAX], g_pw_fail[PSW_MAX], g_pw_runs;
static void **g_pw_xaddr; static size_t g_pw_xcap; static ULONG_PTR *g_pw_xcnt; static int8_t *g_pw_xok; static int g_pw_xn;
static uint8_t g_pw_cf[R1_STK_MAX]; static long long g_pw_cpg[PSW_MAX];
static void rg_pw_collect(uint64_t lo, uint64_t n) { if (g_pw_ns < R1_STK_MAX) { g_pw_lo[g_pw_ns] = lo; g_pw_n[g_pw_ns] = n; g_pw_cf[g_pw_ns] = g_sk_flag; g_pw_ns++; } }
static void rg_pw_part(int k) {
    g_pw_pages[k] = g_pw_fail[k] = g_pw_cpg[k] = 0;
    for (int t = k; t < g_pw_ns + g_pw_nx; t += g_pw_parts) {
        if (t < g_pw_ns) { rg_stack_one(g_pw_lo[t], g_pw_n[t], g_pw_buf[k], g_pw_bufcap, g_pw_cf[t] ? &g_pw_cpg[k] : &g_pw_pages[k], &g_pw_fail[k]); continue; }
        int i = t - g_pw_ns; RgxSub *s = &g_rgx_sub[i]; size_t np = s->n / PG; ULONG_PTR cnt = np; ULONG gran = 0;
        if (s->ww == 0) { g_pw_xok[i] = -1; continue; }
        g_pw_xok[i] = GetWriteWatch(WRITE_WATCH_FLAG_RESET, s->a, s->n, g_pw_xaddr + s->e0, &cnt, &gran) == 0 && gran == PG && cnt <= np;
        g_pw_xcnt[i] = cnt;
    }
}
static void rg_pww(int extras) {                       /* extras: the extras' answers will be taken by an rgx_each of this capture / load */
    g_pw_stacks_done = 0; g_pw_x_ready = 0;
    if (g_pw_on < 0) { const char *e = getenv("SSBU_RB_PWW"); g_pw_on = !(e && e[0] == '0'); }
    if (!g_pw_on || g_ncp <= 0 || g_ncp + 1 > PSW_MAX) return;
    g_pw_ns = 0; rg_stacks_each(rg_pw_collect);
    if (g_pw_ns >= R1_STK_MAX) return;                        /* (more stacks than the list holds: the old way) */
    size_t mx = 0; for (int i = 0; i < g_pw_ns; i++) { size_t np = (size_t)((g_pw_n[i] + 0x2fff) >> 12); if (np > mx) mx = np; }
    if (mx + 256 > g_pw_bufcap) { for (int k = 0; k < PSW_MAX; k++) { free(g_pw_buf[k]); g_pw_buf[k] = NULL; } g_pw_bufcap = mx + 256; }
    for (int k = 0; k <= g_ncp; k++) if (!g_pw_buf[k] && !(g_pw_buf[k] = malloc(g_pw_bufcap * sizeof(void *)))) return;
    g_pw_nx = 0;
    if (extras && rgx_on()) { rgx_build();
        if (g_rgx_ww > 0) {
            if (g_pw_xcap < g_rg_nx + 1 || g_pw_xn < g_rgx_nsub) { free(g_pw_xaddr); free(g_pw_xcnt); free(g_pw_xok); g_pw_xcap = g_rg_nx + 1; g_pw_xn = g_rgx_nsub + 64;
                g_pw_xaddr = malloc(g_pw_xcap * sizeof(void *)); g_pw_xcnt = malloc(g_pw_xn * sizeof *g_pw_xcnt); g_pw_xok = malloc((size_t)g_pw_xn); }
            if (g_pw_xaddr && g_pw_xcnt && g_pw_xok) g_pw_nx = g_rgx_nsub; else g_pw_xcap = 0; } }
    g_pw_parts = g_ncp + 1;
    if (!cp_par(rg_pw_part)) return;
    for (int k = 0; k < g_pw_parts; k++) { g_sw_pages += g_pw_pages[k] + g_pw_cpg[k]; g_sw_fail += g_pw_fail[k]; g_sk_ctl_pages += g_pw_cpg[k]; }
    g_pw_stacks_done = 1; g_pw_x_ready = g_pw_nx > 0; g_pw_runs++;
}
static uint64_t g_sw_lo[R1_STK_MAX], g_sw_hi[R1_STK_MAX]; static int g_sw_n;
static void rg_stack_list(uint64_t lo, uint64_t n) { if (g_sw_n < R1_STK_MAX) { g_sw_lo[g_sw_n] = lo; g_sw_hi[g_sw_n] = lo + n; g_sw_n++; } }
static void rg_sp_check(uint64_t sp, const char *who) {      /* an SP inside a window must be in a registered stack */
    uint64_t w1 = (uint64_t)(uintptr_t)g_win1;
    if (!((w1 && sp >= w1 && sp < w1 + g_wn1) || (sp >= WIN2 && sp < WIN2 + WN2))) return;
    for (int k = 0; k < g_sw_n; k++) if (sp >= g_sw_lo[k] && sp <= g_sw_hi[k]) return;
    if (g_sw_badsp++ < 20) LOG("r1: RING stack write watch: %s has its SP %llx inside a window but in no registered stack: its stores are NOT tracked\n", who, (unsigned long long)sp);
}
TT_DEFV(rg_stack_ww, (Ctx *main_c), (main_c), 9)
static void rg_stack_ww_tt(Ctx *main_c) {
    double t = now_ms();
    if (g_pw_stacks_done) g_pw_stacks_done = 0; else rg_stacks_each(rg_stack_cb);
    g_sw_calls++;
    if ((g_sw_calls & 63) == 1) {                       /* every 64th call: every held thread's and main's SP checked */
        g_sw_n = 0; os_r1_stacks(rg_stack_list);
        if (main_c) rg_sp_check(main_c->x[31], "the main thread");
        for (int i = 0; i < g_nth; i++) if (g_th[i].c) rg_sp_check(g_th[i].c->x[31], g_th[i].name ? g_th[i].name : "a thread");
    }
    g_sw_ms += now_ms() - t;
}
/* (memory phase 2026-11-03) see r1_state.c fr_add. Picked with the threads held (no allocation; the registry lock only if free), deleted
 * after they are let go: a fiber no guest fiber object (g_fib, just saved), no ring slot (its fibers' host fibers and objects), no
 * held thread (TEB FiberData) and not main uses, made more than 4 rings ago, can never be switched to again. */
static void *g_fr_pick[256]; static int g_fr_npick; static volatile LONG g_lb_active;      /* (below) */
static volatile LONG g_lb_cowrun;      /* (round 10, SSBU_RB_SHCOW, below) a lazy pass without copy threads: pages taken at their first write until the match ends */
static volatile LONG g_lb_ending; static HANDLE g_lb_end_th;      /* (round 10) that pass being ended by its own thread (lb_cow_end) */
static long long g_fo_fin_forgot, g_fo_stale;
static int fo_fin_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_FIB_REAP_FIN"); on = !(e && e[0] == '0'); } return on; }
TT_DEFV(fib_reap_pick, (void), (), 14)
static void fib_reap_pick_tt(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_FIBREAP"); on = !(e && e[0] == '0'); }
    g_rg_caps_seen = g_rg_caps;
    if (g_fr_npick) return;                               /* picked before, not deleted yet (threads kept for a load): nothing can use them still */
    /* (round 10) a copy-on-first-write pass lasts the whole match: the reaper is not held back by it (no copy thread walks the page list;
     * host fiber stacks are never in it: hs_exclude, taken during the hold), or the host fibers would pile up as in 0.2.50 (~1 GB / min) */
    if (!on || (g_lb_active && !g_lb_cowrun) || (g_rg_caps & 15) || !TryAcquireSRWLockExclusive(&g_fr_lock)) return;
    static uint64_t th_f[256]; int nth = 0;
    for (int i = 0; i < g_nth && nth < 256; i++) { uint64_t fd, sb, sl; live_teb(g_th[i].h, &fd, &sb, &sl); th_f[nth++] = fd; }
    void *me = GetCurrentFiber();
    for (int j = 0; j < g_fr_n && g_fr_npick < 256; ) {
        void *f = g_fr_f[j]; int used = f == me || g_rg_caps - g_fr_t[j] < 4ll * g_rg_cap + 16;
        for (int i = 0; !used && i < nth; i++) if ((void *)(uintptr_t)th_f[i] == f) used = 1;
        for (int i = 0; !used && i < g_nfib; i++) if (g_fib[i].fiber == f || (void *)(uintptr_t)g_fib[i].obj[0] == f) used = 1;
        for (int k = 0; !used && k < g_rg_cap; k++) { RgSlot *s = &g_rg[k]; if (s->fib) for (int i = 0; i < s->nfib; i++) if (s->fib[i].fiber == f || (void *)(uintptr_t)s->fib[i].obj[0] == f) { used = 1; break; } }
        if (used) { j++; continue; }
        g_fr_pick[g_fr_npick++] = f;
        g_fr_f[j] = g_fr_f[g_fr_n - 1]; g_fr_t[j] = g_fr_t[g_fr_n - 1]; g_fr_n--;
    }
    ReleaseSRWLockExclusive(&g_fr_lock);
    /* (0.2.51, field crashes 17/11) a fiber object finalized in this session still points at its host fiber (left out of the saved
     * lists, so it is picked here): it forgets it now, with the threads held, or after the session fib_init / fib_finalize would
     * hand the deleted fiber to fib_reap_out: DeleteFiber twice. SSBU_FIB_REAP_FIN=0: as 0.2.50. */
    if (g_fr_npick && fo_fin_on()) { int os_r1_fiber_reaped(void *f); for (int i = 0; i < g_fr_npick; i++) g_fo_fin_forgot += os_r1_fiber_reaped(g_fr_pick[i]); }
}
static void fo_forget(void *f);                          /* (0.2.50) below */
static void fib_reap_delete(void) {                      /* threads running again */
    for (int i = 0; i < g_fr_npick; i++) {
        void *f = g_fr_pick[i]; uint64_t lo = *(uint64_t *)((uint8_t *)f + 0x20), hi = *(uint64_t *)((uint8_t *)f + 0x10);
        { void r1_mem_note(void *p, size_t n, int kind); r1_mem_note((void *)(uintptr_t)lo, (size_t)(hi - lo), 2); } fo_forget(f); DeleteFiber(f); { extern volatile LONG64 g_fib_host_deleted; InterlockedIncrement64(&g_fib_host_deleted); } hs_unexclude(lo, hi); g_fr_deleted++;
    }
    g_fr_npick = 0;
}
/* (0.2.50, field crashes 11/11 and 15/11) THE SAME REAPER OUTSIDE ROLLBACK SESSIONS (SSBU_FIB_REAP_OUT, default 1; =0: as before).
 * fib_reap_pick / fib_reap_delete above run only inside ring captures, i.e. only in online rollback matches. With R1 on (every Arena
 * game) fib_finalize kept every host fiber (g_r1_keep_fibers) and the game initialises fibers again ~37 times a second: in local
 * matches, against the CPU, CPU against CPU, waiting-stage fights and menus nothing deleted them (1 MB of commit each): 45-56 GB of
 * private memory after 40-50 min, then "error 1455" and a crash. Now, outside a session (no ring state kept: g_rg_count 0, no
 * threads kept, no pick pending, no run-ahead pass), os_threads.c hands over a host fiber no guest fiber object uses any more
 * (finalized, or its object initialised again) and this deleter, on the main thread at the frame end (the thread that makes the
 * ring's states: none can be made meanwhile), deletes those that no thread runs now (each guest thread's TEB FiberData), that are
 * not in the last saved fiber list (g_fib: a run-ahead restore); each is taken out of the registry (g_fr_f) so the ring's reaper
 * never deletes it again, and one the ring's reaper deleted is dropped from the queue (fo_forget). A handed-over fiber's object
 * has no host fiber any more (o->fiber NULL), so no fiber is handed over twice. The ring's own reaper is unchanged. */
static void **g_fo_q; static int g_fo_n, g_fo_cap; static SRWLOCK g_fo_lock = SRWLOCK_INIT; static long long g_fo_queued, g_fo_deleted, g_fo_waits;
static int fo_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_FIB_REAP_OUT"); on = !(e && e[0] == '0'); } return on; }
/* (0.2.72, field crash 24/11 417eae60, v0.2.69: 11 308 host fibers, 21.7 GB private, error 1455, then a NULL malloc in the pack
 * thread) "ring states kept" (g_rg_count != 0) is NOT "a rollback session": the room's waiting-stage fight makes the ring's base
 * (rb_rollback.c, SSBU_RB_PREWARM, 0.2.11) and only the end of a ROLLBACK match emptied it. A player who then plays rooms with the
 * game's own netcode (no rollback) and local fights kept that base for good: fo_out() stayed 0 for the rest of the run, nothing
 * was handed over ("handed over 12" all session), every fiber the game initialised again in fights (~16 a second there) kept its
 * 1 MB of commit. Two fixes: rb_rollback.c empties the ring right after the waiting stage's full save (SSBU_RB_PREWARM_DROP), and
 * here (SSBU_FIB_REAP_IDLE, default 1; =0: g_rg_count == 0 only, as 0.2.50) the ring's states do not stop the deleter while no
 * rollback match runs (online rollback mode on, no match of it in progress: no ring load can come, rbg_no_loads); fib_reap_out
 * then also keeps any host fiber a kept ring state still lists (as the ring's own reaper does). Inside a rollback match: as before. */
static int rbg_no_loads(void);                            /* rb_rollback.c */
static int fo_idle_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_FIB_REAP_IDLE"); on = !(e && e[0] == '0'); } return on; }
static int fo_ring_idle(void) { return g_rg_count == 0 || (fo_idle_on() && rbg_on() && rbg_no_loads() && (!g_lb_active || g_lb_cowrun)); }      /* (no lazy-base pass running, as the ring's reaper) */
static int fo_out(void) { return fo_on() && fo_ring_idle() && !g_rg_kept && !g_rg_keep && !g_fr_npick && g_ra_phase == 0; }
static int r1_fiber_out(void) { return fo_out(); }
static void r1_fiber_dead(void *f) {
    if (!f) return;
    AcquireSRWLockExclusive(&g_fo_lock);
    if (g_fo_n == g_fo_cap) { int nc = g_fo_cap ? g_fo_cap * 2 : 1024; void **q = realloc(g_fo_q, (size_t)nc * sizeof *q); if (q) { g_fo_q = q; g_fo_cap = nc; } }
    if (g_fo_n < g_fo_cap) { g_fo_q[g_fo_n++] = f; g_fo_queued++; }      /* (no room: kept, as before) */
    ReleaseSRWLockExclusive(&g_fo_lock);
}
static void fo_forget(void *f) {                         /* the ring's reaper deleted f: never again from this queue */
    if (!g_fo_n) return;
    AcquireSRWLockExclusive(&g_fo_lock);
    for (int j = 0; j < g_fo_n; ) if (g_fo_q[j] == f) g_fo_q[j] = g_fo_q[--g_fo_n]; else j++;
    ReleaseSRWLockExclusive(&g_fo_lock);
}
/* (0.2.51, field crashes 17/11: three access violations inside DeleteFiber, the fiber's block already freed and used again) the
 * last check before a delete outside a session: the block is readable and its stack (CreateFiberEx: one reservation, base at
 * + 0x20, top at + 0x10) is still that reservation. A fiber deleted before has its stack released: refused, counted, said
 * (the first 20), never deleted again. SSBU_FIB_REAP_CHECK=0: no check, as 0.2.50. */
static int fo_alive(void *f, uint64_t *plo, uint64_t *phi) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_FIB_REAP_CHECK"); on = !(e && e[0] == '0'); }
    uint64_t v[5] = { 0 }; SIZE_T got = 0; MEMORY_BASIC_INFORMATION mb;
    if (!on) { *plo = *(uint64_t *)((uint8_t *)f + 0x20); *phi = *(uint64_t *)((uint8_t *)f + 0x10); return 1; }
    if (!ReadProcessMemory(GetCurrentProcess(), f, v, sizeof v, &got) || got != sizeof v) return 0;
    uint64_t lo = v[4], hi = v[2]; *plo = lo; *phi = hi;
    if (!lo || (lo & 0xffff) || hi <= lo || hi - lo > (1ull << 32)) return 0;
    if (!VirtualQuery((void *)(uintptr_t)lo, &mb, sizeof mb) || mb.State == MEM_FREE || (uint64_t)(uintptr_t)mb.AllocationBase != lo) return 0;
    if (!VirtualQuery((void *)(uintptr_t)(hi - 0x1000), &mb, sizeof mb) || mb.State != MEM_COMMIT || (uint64_t)(uintptr_t)mb.AllocationBase != lo) return 0;
    return 1;
}
static void fib_reap_out(void) {                          /* main thread, every frame end */
    static long long nfe; if (fo_on() && ++nfe % 3600 == 1) {      /* about once a minute: the counts and this process's private memory */
        typedef BOOL (WINAPI *PmiFn)(HANDLE, void *, DWORD); static PmiFn pmi; if (!pmi) pmi = (PmiFn)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
        struct { DWORD cb, pf; SIZE_T peak_ws, ws, a, b, c, d, pagefile, peak_pagefile, priv; } pm; memset(&pm, 0, sizeof pm); pm.cb = sizeof pm;
        if (pmi) pmi(GetCurrentProcess(), &pm, pm.cb);
        LOG("r1: FIBREAP OUT (SSBU_FIB_REAP_OUT): host fibers handed over %lld, deleted %lld, waits (a thread ran it) %lld, queued now %d; registry %d; private memory %.0f MB; pointers to fibers the ring's reaper took, forgotten %lld; stale fibers refused %lld\n",
            g_fo_queued, g_fo_deleted, g_fo_waits, g_fo_n, g_fr_n, pm.priv / 1048576.0, g_fo_fin_forgot, g_fo_stale);
    }
    {   /* (0.2.72, SSBU_FIB_LOG=0: no line) about once a minute: the host fibers alive (made - deleted, every path), the fiber inits that
         * replaced a host fiber without handing it over (kept for the ring's reaper: inside rollback matches only), and why the deleter
         * waits if it does. A leak shows as "live" growing in fights while "deleted" stays still. */
        static int lg = -1; static long long nfl; if (lg < 0) { const char *e = getenv("SSBU_FIB_LOG"); lg = !(e && e[0] == '0'); }
        if (lg && ++nfl % 3600 == 1) {
            extern volatile LONG64 g_fib_host_made, g_fib_host_deleted; extern long long g_fib_made[4];
            LOG("r1: HOST FIBERS: live %lld (made %lld, deleted %lld); fiber inits %lld, of them replacing a host fiber not handed over %lld; deleter outside rollback %s (ring states %d%s, threads kept %d, pick pending %d, run-ahead phase %d)\n",
                (long long)(g_fib_host_made - g_fib_host_deleted), (long long)g_fib_host_made, (long long)g_fib_host_deleted, g_fib_made[0], g_fib_made[1],
                !fo_on() ? "OFF" : fo_out() ? "on" : "WAITING", g_rg_count, g_rg_count && fo_ring_idle() ? ", no rollback match: not in the way" : "", g_rg_kept, g_fr_npick, g_ra_phase);
        }
    }
    if (!g_fo_n || !fo_out()) return;
    static uint64_t cur[513]; int nc = 0; Ctx *tc; const char *nm; HANDLE h;
    /* every guest thread's TEB FiberData (the fiber it runs now). The threads are NOT held here: one can end at any moment (a room's
     * waiting-stage fight) and its TEB is freed (the release smoke test crashed reading one), so: ended threads are skipped (alive 0:
     * the "ended?" question, no cached TEB taken blindly) and the TEB is read with ReadProcessMemory (no fault if it went away just
     * now); a thread still running whose TEB cannot be read stops this frame's deleting (none deleted: the next frame end). */
    for (int i = 0; nc < 512 && guest_thread_info(i, &tc, &nm, &h); i++) {
        if (!h) continue;
        uint8_t *t = live_teb_addr_k(h, guest_thread_tid(i, h), 0);
        if (!t) continue;                                 /* ended */
        uint64_t fd = 0; SIZE_T got = 0;
        if (ReadProcessMemory(GetCurrentProcess(), t + 0x20, &fd, sizeof fd, &got) && got == sizeof fd) cur[nc++] = fd;
        else if (WaitForSingleObject(h, 0) != WAIT_OBJECT_0) { g_fo_waits++; return; }
    }
    if (nc >= 512) return;                                /* (more threads than the list holds: not sure, nothing deleted) */
    cur[nc++] = (uint64_t)(uintptr_t)GetCurrentFiber();
    static void *del[512]; int nd = 0;
    AcquireSRWLockExclusive(&g_fo_lock);
    for (int j = 0; j < g_fo_n && nd < 512; ) {
        void *f = g_fo_q[j]; int used = 0;
        for (int k = 0; !used && k < nc; k++) if ((void *)(uintptr_t)cur[k] == f) used = 1;
        for (int i = 0; !used && i < g_nfib; i++) if (g_fib[i].fiber == f || (void *)(uintptr_t)g_fib[i].obj[0] == f) used = 1;
        for (int k = 0; !used && g_rg_ready && k < g_rg_count; k++) { RgSlot *s = rg_slot(k); if (s->fib) for (int i = 0; i < s->nfib; i++) if (s->fib[i].fiber == f || (void *)(uintptr_t)s->fib[i].obj[0] == f) { used = 1; break; } }      /* (0.2.72) a kept ring state lists it */
        if (used) { g_fo_waits++; j++; continue; }       /* a thread runs it now: the next frame end */
        del[nd++] = f; g_fo_q[j] = g_fo_q[--g_fo_n];
    }
    ReleaseSRWLockExclusive(&g_fo_lock);
    for (int d = 0; d < nd; d++) {
        void *f = del[d]; int mine = 0; uint64_t lo, hi;
        if (!fo_alive(f, &lo, &hi)) {                    /* (0.2.51) not a live host fiber any more: left alone (the registry too) */
            if (g_fo_stale++ < 20) LOG("r1: FIBREAP OUT: host fiber %p refused: not a live fiber any more (stack %llx .. %llx); not deleted (stale fibers refused so far %lld)\n", f, (unsigned long long)lo, (unsigned long long)hi, g_fo_stale);
            continue;
        }
        AcquireSRWLockExclusive(&g_fr_lock);
        for (int j = 0; j < g_fr_n; j++) if (g_fr_f[j] == f) { g_fr_f[j] = g_fr_f[g_fr_n - 1]; g_fr_t[j] = g_fr_t[g_fr_n - 1]; g_fr_n--; mine = 1; break; }
        ReleaseSRWLockExclusive(&g_fr_lock);
        (void)mine;      /* (not in the registry: born before the ring's first setup made the registry; the ring's reaper never sees it) */
        { void r1_mem_note(void *p, size_t n, int kind); r1_mem_note((void *)(uintptr_t)lo, (size_t)(hi - lo), 2); } DeleteFiber(f); { extern volatile LONG64 g_fib_host_deleted; InterlockedIncrement64(&g_fib_host_deleted); } hs_unexclude(lo, hi); g_fo_deleted++; g_fr_deleted++;
    }
}
static void rg_loader_print(void (*pr)(const char *fmt, ...));      /* (below) */
/* (rb-ms 2026-11-10) SSBU_RB_CPMAIN=<load>,<capture>: main's share of the page copies of a ring load / capture against one copy
 * helper's (1 = equal shares, as before; 0 = main copies nothing and waits). Default 1,1. */
/* (rb-8ms) rb_rollback.c rbg_pin: g_rg_copy_ccx 1 = the copy helpers do the LOADS on another L3 than main's (SSBU_RB_COPYCCX; masks:
 * g_rg_cm_same = main's L3, g_rg_cm_other); captures stay on main's L3 (reading the game's pages from main's caches; on the other L3
 * the recapture was 0.2 ms slower). rg_helpers_on(1) / (0) moves them (an affinity change of the idle helpers, only when it changes). */
static int g_rg_copy_ccx, g_rg_cm_cur; static unsigned long long g_rg_cm_same, g_rg_cm_other;
/* (rb-8ms, option) SSBU_RB_DCFAR=1: a capture made in the pacing wait (RECAP=7 / CAPDEFER: g_rg_cap_far set by rb_rollback.c) copies
 * on the other L3 and main copies nothing in it: its time does not count (it is in the wait), and the helpers' / main's L2 and main's
 * L3 keep the game's data for the real pass that follows the go (CAPDEFER: that pass was slower after a capture right before it). */
static int g_rg_cap_far;
static int g_rg_ncp_all = -1, g_rg_cap_helpers = -1;      /* (rb-8ms, option) SSBU_RB_CAPHELPERS=<n>: with COPYCCX, captures use n of the helpers (loads all) */
static void rg_helpers_on(int other) {
    if (!g_rg_copy_ccx) return;
    if (g_rg_ncp_all < 0) { g_rg_ncp_all = g_ncp; const char *e = getenv("SSBU_RB_CAPHELPERS"); g_rg_cap_helpers = e ? atoi(e) : g_ncp; if (g_rg_cap_helpers < 0 || g_rg_cap_helpers > g_ncp) g_rg_cap_helpers = g_ncp; }
    g_ncp = other ? g_rg_ncp_all : g_rg_cap_helpers;
    if (other == g_rg_cm_cur) return;
    unsigned long long m = other ? g_rg_cm_other : g_rg_cm_same; if (!m) return;
    for (int k = 0; k < g_rg_ncp_all; k++) if (g_cp_h[k]) SetThreadAffinityMask(g_cp_h[k], (DWORD_PTR)m);
    g_rg_cm_cur = other;
}
static double rg_cpmain(int capture) {
    static double v[2] = {-1, -1}; static int ccx = -1;
    if (ccx != g_rg_copy_ccx) { ccx = g_rg_copy_ccx; v[0] = -1; }      /* (rb-8ms) with the loads on another L3, main copies nothing in them */
    if (v[0] < 0) { v[0] = ccx ? 0.0 : 1.0; v[1] = 1.0; const char *e = getenv("SSBU_RB_CPMAIN"); if (e && *e) { sscanf(e, "%lf,%lf", &v[0], &v[1]); if (v[0] < 0) v[0] = 0; if (v[1] < 0) v[1] = 0; }
        if (v[0] != 1.0 || v[1] != 1.0) LOG("r1: RING: main's share of the page copies (SSBU_RB_CPMAIN%s): load %.2f, capture %.2f of a helper's\n", ccx ? ", helpers on another L3" : "", v[0], v[1]); }
    return v[capture ? 1 : 0];
}
/* (rb-ms, SSBU_RB_LOADHASH bit 2) after the copy: the entries whose new buffer the helpers flagged "same as the newest value" are
 * dropped (buffer back to the pool, the newest value stays the old one), the slot's undo log compacted */
static long long g_rg_dedup_n, g_rg_dedup_kept;
/* (rb-8ms, SSBU_RB_LOADHASH bit 4) per page id: 1 = its newest capture found the same bytes (not kept), 0 = kept (changed). A load
 * hashes only those pages before copying (the others are copied at once): ~60% of the pages of a load are written each frame with the
 * same bytes and mostly stay so; a page skipped this way is read once instead of read twice and written. */
static uint8_t *g_rg_same; static size_t g_rg_same_n;
static void rg_cap_dedup(RgSlot *s) {
    size_t o = 0;
    size_t nid = (size_t)g_rg_n1 + g_rg_n2 + g_rg_nx + 1;
    if ((rg_loadhash() & 4) && g_rg_same_n < nid) { uint8_t *b = realloc(g_rg_same, nid); if (b) { memset(b + g_rg_same_n, 0, nid - g_rg_same_n); g_rg_same = b; g_rg_same_n = nid; } }
    for (size_t n = 0; n < s->nent; n++) {
        uint32_t id = s->ent[2 * n], old = s->ent[2 * n + 1], nb = g_rg_idx[id];
        if (nb >= 2 && g_cph_same[nb - 2]) {
            g_cph_same[nb - 2] = 0; rg_pool_put(nb); g_rg_idx[id] = old; g_rg_dedup_n++; if (id < g_rg_same_n) g_rg_same[id] = 1;
            if (id >= g_rg_n1 + g_rg_n2) { if (s->xpages) s->xpages--; } else if (s->pages) s->pages--;
            continue;
        }
        s->ent[2 * o] = id; s->ent[2 * o + 1] = old; o++; g_rg_dedup_kept++; if (id < g_rg_same_n) g_rg_same[id] = 0;
    }
    s->nent = o;
}
static volatile LONG g_rg_loading; static volatile LONG64 g_rg_loadfault, g_rg_capfault; static int rg_fault_on(void);
static int jl_on(void); static int jl_fmt(char *b, size_t n); static char g_jl_before[200]; static long long g_jl_n;      /* (rb-8ms 13/11) SSBU_RB_JOBLOG, below */      /* (below: rg_load_fault) */
static double g_lsw[6]; static long long g_lsw_n;      /* (round 14) load sweep parts: before (snapshot start), write-watch questions, line init, stacks, mark sweep, extras */
static double g_cq[3]; static long long g_cqn; static double g_ldp[3]; static long long g_ldp_n;      /* (rb-8ms) load parts: sweep (write watch, marks, extras), page list, copy */
/* ---- SSBU_RB_MARK_AUDIT=<n> (TEST ONLY, default off): are all the written pages marked? The ring's own check (SSBU_RB_SIM_VERIFY) compares
 * marked pages only, so a writer without a mark is not seen by it. Here, at every capture, with the threads held and the marked pages
 * just taken, the committed read-write pages of both windows are compared with the ring's newest value of them (rg_src), whatever the marks
 * say: a page that differs was written without a mark (or its mark was not swept). n = 1: every page at every capture; n > 1: every page once in n
 * captures (a missed page stays different until somebody marks it). A page found is marked, so that it is told once for each time.
 * Left out, as in the sweep: g_ns1 / g_ns2 (not simulation), the audio threads' pages, decommitted pages. Needs SSBU_RB_LAZY=0 (the whole
 * base copied: a pending page has no value to compare with). Slow (~2 GB read at n = 1).
 * SSBU_RB_MARK_AUDIT_FAULT=1: a planted fault: once in 25 captures the mark of a page whose bytes did change is taken away before the sweep, one
 * page each time and in turn in window 1 and 2, which is what a store without its mark leaves behind; each must be found by the audit.
 * SSBU_RB_MARK_AUDIT_WHO=1: a page found is made read-only (four times at most for each page): a write that changes it while it has no mark is
 * counted by its place in the code (module + offset, thread, the guest function entered last).
 * SSBU_RB_MARK_AUDIT_NOMOD=<text>: the module DLLs whose file name holds the text do not get the mark maps (r1_state.c lmod_maps). */
static int g_ma_n = -1, g_ma_fault; static long long g_ma_runs, g_ma_pages, g_ma_miss, g_ma_late, g_ma_planted, g_ma_found, g_ma_gone; static double g_ma_ms;
typedef struct { uint8_t *a; uint32_t n; } MaBlk; static MaBlk *g_ma_b; static int g_ma_nb; static volatile LONG g_ma_next, g_ma_nhit; static volatile LONG64 g_ma_cmp;
#define MA_HITS 4096
static uint32_t g_ma_hit[MA_HITS], g_ma_pl = 0xffffffffu; static uint8_t g_ma_zero[PG];
static struct { uint32_t id; int n; } g_ma_u[1024]; static int g_ma_nu;
static int g_ma_who; static volatile LONG g_ma_ro_n; static uint32_t g_ma_ro[1024];      /* the pages made read-only */
static SRWLOCK g_ma_lock = SRWLOCK_INIT;
static uint8_t *ma_map(uint32_t id, int host) {
    return id < g_rg_n1 ? (host && g_lines ? g_m1h : *pm1) + id : (host && g_lines ? g_m2h : *pm2) + (id - g_rg_n1);
}
/* the page has a mark: in the page maps, or (by blocks) still in the table, where a thread that is not held (nopus decode) puts it between the
 * sweep and the compare: the next sweep takes it, nothing is lost. 29/12: without the look at the table every such write was told as NOT MARKED. */
static int ma_marked(uint32_t id) {
    if (*ma_map(id, 0) || *ma_map(id, 1)) return 1;
    if (!g_blocks || !g_bt_there) return 0;
    const uint8_t *t = R1_BT_OF((uint64_t)(uintptr_t)rg_addr(id)); if (!g_bt_page[((uint64_t)(uintptr_t)t - R1_BT) >> 12]) return 0;
    for (int i = 0; i < 16; i++) if (__atomic_load_n(t + i, __ATOMIC_ACQUIRE)) return 1;
    return 0;
}
static uint32_t ma_id(uint8_t *a) { return g_win1 && a >= g_win1 && a < g_win1 + g_wn1 ? (uint32_t)((size_t)(a - g_win1) >> 12) : (uint32_t)(g_rg_n1 + (((uintptr_t)a - WIN2) >> 12)); }
/* a write to such a page runs alone (trap flag) and the page is closed again behind it; it counts only if it changed the page and the page had
 * no mark (a store of the same bytes needs none). The first write with a mark opens the page.
 * SSBU_RB_MARK_AUDIT_READ=1 (with WHO): who READS the pages found? From one capture or load to the next each of them is closed (no access); a read or a
 * write in it runs alone, the page is closed again, and the reader is kept with its call chain. A copy routine may read a page in a thousand
 * pieces, so a page is left open after 16 steps (every fourth capture, page by page in turn: 2000): counted as "left open". Open while the threads are
 * held (the ring and the audit read it). What the kernel reads for a caller fails in a closed page: only for tests.
 * (27/12) THE LAST WRITER. A writer that marks its page and then writes has a mark at that moment, and is no "write without a mark"; yet a capture
 * between the two loses the write. So for a page whose writer is not known the last write that changed it since the capture is kept, marked or not,
 * and when the next capture finds the page changed without a mark that write is listed ("LAST WRITE BEFORE A MISS"). Such a page is left open
 * only after 20000 steps. */
#define MA_CH 14
typedef struct { int rd, nf, n, ndiff, npg; uint64_t base[MA_CH], rva[MA_CH], gfn; const char *thr; uint32_t pg[24]; int lo, hi; long long f0; } MaSite;
static MaSite g_ma_s[512]; static int g_ma_ns; static long long g_ma_s_over, g_ma_frame;
static struct { int nf; uint64_t base[14], rva[14], gfn; const char *thr; } g_ma_lw[1024]; static int g_ma_known[1024], g_ma_unseen[1024];
static int g_ma_rd; static volatile LONG g_ma_closed; static SRWLOCK g_ma_pl_lock = SRWLOCK_INIT;
static volatile LONG g_ma_st[1024]; static int g_ma_blind[1024], g_ma_lo[1024], g_ma_hi[1024]; static volatile LONG g_ma_steps; static long long g_ma_closes, g_ma_nolock;
typedef struct { uint8_t *p; int k, wr; uint64_t rip; } MaPend;
static __declspec(thread) MaPend t_ma_q[4]; static __declspec(thread) int t_ma_nq; static __declspec(thread) uint8_t *t_ma_old;
/* the call chain from ctx by the unwind tables: (module base, offset) each */
static int ma_chain(const CONTEXT *from, uint64_t *base, uint64_t *rva, int max) {
    CONTEXT c = *from; int n = 0;
    while (n < max && c.Rip) {
        DWORD64 b = 0; RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(c.Rip, &b, NULL); uint64_t rip = c.Rip;
        if (!b) { HMODULE h = NULL; if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)rip, &h)) b = (DWORD64)(uintptr_t)h; }
        base[n] = b; rva[n++] = rip - b; uint64_t sp = c.Rsp;
        if (!b || (sp & 7)) break;
        if (rf) { void *hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, b, c.Rip, rf, &c, &hd, &est, NULL); }
        else { c.Rip = *(uint64_t *)(uintptr_t)c.Rsp; c.Rsp += 8; }
        if (c.Rsp <= sp) break;
    }
    return n;
}
/* the game's own code: a module that is neither the program nor a system one */
static int ma_is_game(uint64_t base) {
    static struct { uint64_t b; int g; } m[256]; static int n;
    if (!base || base == (uint64_t)(uintptr_t)GetModuleHandleA(NULL)) return 0;
    for (int i = 0; i < n; i++) if (m[i].b == base) return m[i].g;
    char f[MAX_PATH] = ""; GetModuleFileNameA((HMODULE)(uintptr_t)base, f, MAX_PATH); _strlwr(f); int g = f[0] && !strstr(f, "\\windows\\");
    if (n < 256) { m[n].b = base; m[n++].g = g; }
    return g;
}
static void ma_print_chain(const uint64_t *base, const uint64_t *rva, int nf) {
    char b[1500]; int at = 0;
    for (int i = 0; i < nf && at < (int)sizeof b - 90; i++) {
        char f[MAX_PATH] = "?"; const char *p = "?"; if (base[i]) { GetModuleFileNameA((HMODULE)(uintptr_t)base[i], f, MAX_PATH); p = strrchr(f, '\\'); p = p ? p + 1 : f; }
        at += snprintf(b + at, sizeof b - (size_t)at, "%s%.40s+%llx", i ? " < " : "", p, (unsigned long long)rva[i]);
    }
    LOG("r1:       %s\n", b);
}
static void ma_site_at(int rd, const uint64_t *base, const uint64_t *rva, int nf, const char *thr, uint64_t gfn, int k, int off);
static void ma_site(const CONTEXT *c, int rd, uint64_t rip, int k, int off) {      /* rd 0 a write without a mark, 1 a read, 2 any write that changed the page: kept as the page's last */
    uint64_t base[MA_CH] = {0}, rva[MA_CH] = {0}; CONTEXT cc = *c; cc.Rip = rip; int nf = ma_chain(&cc, base, rva, MA_CH);
    Ctx *tc; const char *nm, *thr = "main or host"; HANDLE th; uint64_t gfn = 0;
    for (int i = 0; guest_thread_info(i, &tc, &nm, &th); i++) if (th && GetThreadId(th) == GetCurrentThreadId()) { thr = nm ? nm : "?"; gfn = tc->fn; }
    if (rd == 2) {
        AcquireSRWLockExclusive(&g_ma_lock);
        g_ma_lw[k].nf = nf; memcpy(g_ma_lw[k].base, base, sizeof base); memcpy(g_ma_lw[k].rva, rva, sizeof rva); g_ma_lw[k].thr = thr; g_ma_lw[k].gfn = gfn;
        ReleaseSRWLockExclusive(&g_ma_lock); return;
    }
    if (!rd) g_ma_known[k] = 1;
    ma_site_at(rd, base, rva, nf, thr, gfn, k, off);
}
static void ma_site_at(int rd, const uint64_t *base, const uint64_t *rva, int nf, const char *thr, uint64_t gfn, int k, int off) {
    AcquireSRWLockExclusive(&g_ma_lock);
    int i; for (i = 0; i < g_ma_ns; i++) { MaSite *q = &g_ma_s[i];      /* the same place for the first six frames, but for the place inside the innermost function */
        if (q->rd == rd && q->nf == nf && q->base[0] == base[0] && (q->rva[0] >> 6) == (rva[0] >> 6) && !memcmp(q->rva + 1, rva + 1, sizeof *rva * (size_t)(nf > 6 ? 5 : nf - 1))) break; }
    if (i == g_ma_ns) { if (i < 512) { MaSite *q = &g_ma_s[g_ma_ns++]; memset(q, 0, sizeof *q); q->rd = rd; q->nf = nf; memcpy(q->base, base, sizeof q->base); memcpy(q->rva, rva, sizeof q->rva); q->thr = thr; q->gfn = gfn; q->lo = PG; q->f0 = g_ma_frame; } else g_ma_s_over++; }
    if (i < 512) { MaSite *q = &g_ma_s[i]; q->n++; if (off < q->lo) q->lo = off; if (off > q->hi) q->hi = off; if (off + 32 > g_ma_lo[k] && off <= g_ma_hi[k]) q->ndiff++;
        int p = 0; while (p < q->npg && p < 24 && q->pg[p] != g_ma_ro[k]) p++; if (p == q->npg && p < 24) q->pg[q->npg++] = g_ma_ro[k]; }
    ReleaseSRWLockExclusive(&g_ma_lock);
}
static LONG CALLBACK ma_veh(EXCEPTION_POINTERS *e) {
    DWORD old;
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_SINGLE_STEP && t_ma_nq) {
        for (int j = 0; j < t_ma_nq; j++) {
            MaPend *q = &t_ma_q[j]; uint32_t id = ma_id(q->p); int un = !ma_marked(id);
            if (q->wr && t_ma_old && (un || !g_ma_known[q->k]) && memcmp(q->p, t_ma_old + j * PG, PG)) { ma_site(e->ContextRecord, un ? 0 : 2, q->rip, q->k, 0); if (un && !g_ma_lw[q->k].nf) g_ma_lw[q->k].nf = -1; }
            LONG st = InterlockedIncrement(&g_ma_st[q->k]);
            AcquireSRWLockShared(&g_ma_pl_lock);
            if (g_ma_rd) { if (g_ma_closed) { if (st < (!g_ma_known[q->k] ? 20000 : (q->k + g_ma_closes) % 4 ? 16 : 2000)) VirtualProtect(q->p, PG, PAGE_NOACCESS, &old); else g_ma_blind[q->k]++; } }
            else if (un && InterlockedIncrement(&g_ma_steps) < 200000) VirtualProtect(q->p, PG, PAGE_READONLY, &old);
            ReleaseSRWLockShared(&g_ma_pl_lock);
        }
        t_ma_nq = 0; e->ContextRecord->EFlags &= ~0x100u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (!g_ma_ro_n || e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    int wr = e->ExceptionRecord->ExceptionInformation[0] == 1; if (!wr && !(g_ma_rd && e->ExceptionRecord->ExceptionInformation[0] == 0)) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)(uintptr_t)e->ExceptionRecord->ExceptionInformation[1], *m; size_t pi;
    if (!win_index(a, &m, &pi)) return EXCEPTION_CONTINUE_SEARCH;
    uint32_t id = ma_id(a); int k = 0, n = g_ma_ro_n; while (k < n && g_ma_ro[k] != id) k++;
    if (k == n) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *p = (uint8_t *)((uintptr_t)a & ~(uintptr_t)(PG - 1)); if (!VirtualProtect(p, PG, PAGE_READWRITE, &old)) return EXCEPTION_CONTINUE_SEARCH;      /* (given back meanwhile: not ours) */
    if (!wr) ma_site(e->ContextRecord, 1, e->ContextRecord->Rip, k, (int)(a - p));
    if (t_ma_nq < 4 && (g_ma_rd || !ma_marked(id))) {
        if (wr && !t_ma_old) t_ma_old = VirtualAlloc(NULL, 4 * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (wr && t_ma_old) memcpy(t_ma_old + t_ma_nq * PG, p, PG);
        t_ma_q[t_ma_nq].p = p; t_ma_q[t_ma_nq].k = k; t_ma_q[t_ma_nq].wr = wr; t_ma_q[t_ma_nq++].rip = e->ContextRecord->Rip; e->ContextRecord->EFlags |= 0x100u;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}
/* the threads are held: every closed page open (before the ring looks at memory) / closed again (after it) */
static void ma_open(void) {
    if (!g_ma_rd || !g_ma_closed) return;
    int got = 0; for (double t = now_ms(); !(got = TryAcquireSRWLockExclusive(&g_ma_pl_lock)) && now_ms() - t < 50;) SwitchToThread();
    if (!got) g_ma_nolock++;
    InterlockedExchange(&g_ma_closed, 0);
    for (int k = 0; k < g_ma_ro_n; k++) { DWORD old; VirtualProtect(rg_addr(g_ma_ro[k]), PG, PAGE_READWRITE, &old); }
    if (got) ReleaseSRWLockExclusive(&g_ma_pl_lock);
}
static void ma_close(void) {
    if (!g_ma_rd || g_ma_closed) return;
    g_ma_closes++;
    for (int k = 0; k < g_ma_ro_n; k++) g_ma_st[k] = 0;
    InterlockedExchange(&g_ma_closed, 1);
    for (int k = 0; k < g_ma_ro_n; k++) { MEMORY_BASIC_INFORMATION m; DWORD old; uint8_t *a = rg_addr(g_ma_ro[k]); if (VirtualQuery(a, &m, sizeof m) && m.State == MEM_COMMIT && m.Protect == PAGE_READWRITE) VirtualProtect(a, PG, PAGE_NOACCESS, &old); }
}
/* the graphics side: a compute program's buffer copied back into guest memory (nvn_vk_draw.c cb_land) */
static struct { uint64_t a, n; uint32_t prog, len, gx, gy, gz; int c; } g_ma_cb[512]; static int g_ma_ncb; int g_ma_cb_on;
void r1_ma_cb(uint64_t a, uint64_t n, const uint32_t *w) {
    AcquireSRWLockExclusive(&g_ma_lock);
    int i = 0; while (i < g_ma_ncb && !(g_ma_cb[i].a == a && g_ma_cb[i].n == n && g_ma_cb[i].prog == w[0])) i++;
    if (i == g_ma_ncb && i < 512) { g_ma_ncb++; g_ma_cb[i].a = a; g_ma_cb[i].n = n; g_ma_cb[i].prog = w[0]; g_ma_cb[i].len = w[1]; g_ma_cb[i].gx = w[2]; g_ma_cb[i].gy = w[3]; g_ma_cb[i].gz = w[4]; }
    if (i < 512) g_ma_cb[i].c++;
    ReleaseSRWLockExclusive(&g_ma_lock);
}
static void ma_report(void) {                              /* every page, every place that wrote or read one */
    if (g_ma_n <= 0) return;
    LOG("r1: MARK AUDIT LIST after %lld captures: %d pages not marked\n", g_ma_runs, g_ma_nu);
    for (int u = 0; u < g_ma_nu; u++) {
        uint64_t a = (uint64_t)(uintptr_t)rg_addr(g_ma_u[u].id); char b[400] = ""; int at = 0, k = 0;
        while (k < g_ma_ro_n && g_ma_ro[k] != g_ma_u[u].id) k++;
        for (int i = 0; i < g_ma_ncb && at < 300; i++) if (g_ma_cb[i].a < a + PG && g_ma_cb[i].a + g_ma_cb[i].n > a)
            at += snprintf(b + at, sizeof b - (size_t)at, "; compute %08x wrote %llx+%llx %d times", g_ma_cb[i].prog, (unsigned long long)g_ma_cb[i].a, (unsigned long long)g_ma_cb[i].n, g_ma_cb[i].c);
        LOG("r1:   PAGE %llx %s: %d times, bytes %x..%x, left open %d times, changed by a write not seen %d times%s\n", (unsigned long long)a, where((uint8_t *)(uintptr_t)a), g_ma_u[u].n, k < 1024 ? g_ma_lo[k] : 0, k < 1024 ? g_ma_hi[k] : 0, k < 1024 ? g_ma_blind[k] : 0, k < 1024 ? g_ma_unseen[k] : 0, b);
    }
    for (int i = 0; i < g_ma_ncb; i++) LOG("r1:   COMPUTE %08x (%u bytes of code, last %u x %u x %u) wrote %llx+%llx %d times\n", g_ma_cb[i].prog, g_ma_cb[i].len, g_ma_cb[i].gx, g_ma_cb[i].gy, g_ma_cb[i].gz, (unsigned long long)g_ma_cb[i].a, (unsigned long long)g_ma_cb[i].n, g_ma_cb[i].c);
    int cnt[6] = {0};
    for (int i = 0; i < g_ma_ns; i++) {
        MaSite *q = &g_ma_s[i]; int g = ma_is_game(q->base[0]), via = 0; for (int f = 1; f < q->nf; f++) via |= ma_is_game(q->base[f]);
        cnt[q->rd * 2 + g]++;
        char b[300]; int at = 0; b[0] = 0; for (int p = 0; p < q->npg && at < 250; p++) at += snprintf(b + at, sizeof b - (size_t)at, " %llx", (unsigned long long)(uintptr_t)rg_addr(q->pg[p]));
        LOG("r1:   %s %s [%s] f_%llx %d times (%d in the bytes that differ), first at frame %lld, offsets %x..%x, pages%s%s\n", g ? "GAME CODE" : via ? "program, for the game," : "program", q->rd == 2 ? "LAST WRITE BEFORE A MISS" : q->rd ? "READS" : "WRITES WITHOUT A MARK", q->thr, (unsigned long long)q->gfn, q->n, q->ndiff, q->f0, q->lo, q->hi, b, q->npg >= 24 ? " ..." : "");
        ma_print_chain(q->base, q->rva, q->nf);
    }
    LOG("r1: MARK AUDIT PLACES: written by game code %d, by the program %d; read by game code %d, by the program %d; readers looked for %s (closed %lld times, not alone %lld times); %lld places over the table\n", cnt[1], cnt[0], cnt[3], cnt[2], g_ma_rd ? "yes" : "NO", g_ma_closes, g_ma_nolock, g_ma_s_over);
}
static const uint8_t *ma_want(uint32_t id, const uint8_t *a) {      /* the value the page must have; NULL: not one of the ring's */
    if (id < g_rg_n1 ? g_ns1[id] || g_dc[id] : g_ns2[id - g_rg_n1]) return NULL;
    if (g_audio_free && is_async((uint8_t *)a)) return NULL;
    const uint8_t *w = rg_src(id);
    return w == (uint8_t *)1 ? NULL : w ? w : g_ma_zero;
}
static volatile LONG64 g_ma_freed;                        /* pages a thread that is not held gave back between the list and the compare (seen 23/12: a fault in memcmp) */
static void ma_part(int k) {                               /* the pages are read by the kernel (ReadProcessMemory): a page given back meanwhile is a failed read, not a fault */
    (void)k; LONG i; long long n = 0; HANDLE me = GetCurrentProcess(); SIZE_T got;
    uint8_t *buf = VirtualAlloc(NULL, 256 * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (!buf) return;
    while ((i = InterlockedIncrement(&g_ma_next) - 1) < g_ma_nb) {
        int whole = ReadProcessMemory(me, g_ma_b[i].a, buf, (SIZE_T)g_ma_b[i].n * PG, &got) != 0;
        for (uint32_t p = 0; p < g_ma_b[i].n; p++) {
            const uint8_t *a = g_ma_b[i].a + (size_t)p * PG; uint32_t id = ma_id((uint8_t *)a); const uint8_t *w = ma_want(id, a);
            if (!w) continue;
            if (!whole && !ReadProcessMemory(me, a, buf + (size_t)p * PG, PG, &got)) { InterlockedIncrement64(&g_ma_freed); continue; }
            n++;
            if (memcmp(buf + (size_t)p * PG, w, PG)) { LONG h = InterlockedIncrement(&g_ma_nhit) - 1; if (h < MA_HITS) g_ma_hit[h] = id; }
        }
    }
    VirtualFree(buf, 0, MEM_RELEASE);
    InterlockedExchangeAdd64(&g_ma_cmp, n);
}
static void ma_blocks(uint8_t *lo, uint8_t *hi, int *seq) {
    MEMORY_BASIC_INFORMATION m;
    for (uint8_t *p = lo; p < hi && VirtualQuery(p, &m, sizeof m); p = (uint8_t *)m.BaseAddress + m.RegionSize) {
        if (m.State != MEM_COMMIT || !rw(m.Protect) || (m.Protect & PAGE_GUARD)) continue;
        uint8_t *a = (uint8_t *)m.BaseAddress, *b = a + m.RegionSize; if (a < lo) a = lo; if (b > hi) b = hi;
        for (; a < b; a += 256 * PG) {
            size_t n = (size_t)(b - a) / PG; if (n > 256) n = 256;
            if (((size_t)(a - lo) >> 20) % (size_t)g_ma_n != (size_t)(g_ma_runs % g_ma_n)) continue;      /* (by address: the same page always in the same turn) */
            if (g_ma_nb < 65536) { g_ma_b[g_ma_nb].a = a; g_ma_b[g_ma_nb++].n = (uint32_t)n; }
        }
    }
    (void)seq;
}
static int ma_on(void) {
    if (g_ma_n < 0) {
        const char *e = getenv("SSBU_RB_MARK_AUDIT"), *l = getenv("SSBU_RB_LAZY"); g_ma_n = e ? atoi(e) : 0; if (g_ma_n < 0) g_ma_n = 0;
        if (g_ma_n && !(l && l[0] == '0')) { LOG("r1: MARK AUDIT: needs SSBU_RB_LAZY=0: NOT on\n"); g_ma_n = 0; }
        if (g_ma_n && g_ls_active) { LOG("r1: MARK AUDIT: the learned set is on, not the marks: NOT on\n"); g_ma_n = 0; }
        if (g_ma_n && !(g_ma_b = malloc(65536 * sizeof *g_ma_b))) g_ma_n = 0;
        e = getenv("SSBU_RB_MARK_AUDIT_FAULT"); g_ma_fault = e ? atoi(e) : 0;
        e = getenv("SSBU_RB_MARK_AUDIT_WHO"); g_ma_who = g_ma_n && e && atoi(e) > 0; e = getenv("SSBU_RB_MARK_AUDIT_READ"); g_ma_rd = g_ma_who && e && atoi(e) > 0; g_ma_cb_on = g_ma_n > 0; if (g_ma_who) AddVectoredExceptionHandler(1, ma_veh);
        if (g_ma_n) LOG("r1: MARK AUDIT on: every page once in %d captures%s\n", g_ma_n, g_ma_fault ? ", with planted faults" : "");
    }
    return g_ma_n > 0;
}
static long long g_ma_plb;                              /* planted faults that were one block of a page */
static void ma_plant(void) {                               /* before the sweep: one changed page loses its mark */
    if (!ma_on() || !g_ma_fault || g_ma_pl != 0xffffffffu || g_ma_runs % 25 != 24) return;
    if (g_blocks) bt_fold();
    int w = (int)(g_ma_planted & 1); size_t np = w ? g_rg_n2 : g_rg_n1, k0 = (size_t)(g_ma_planted * 7919 % 97);
    uint8_t *m = w ? *pm2 : *pm1; uint32_t pick = 0xffffffffu; size_t seen = 0;
    for (size_t i = 0; i + 8 <= np && seen <= k0; i += 8) {
        if (!*(uint64_t *)(m + i)) continue;
        for (size_t j = i; j < i + 8; j++) if (m[j]) {
            uint32_t id = (uint32_t)(w ? g_rg_n1 + j : j); const uint8_t *a = rg_addr(id), *v = ma_want(id, a);
            if (v && memcmp(a, v, PG)) { pick = id; seen++; }
        }
    }
    if (pick == 0xffffffffu) return;
    if (g_bu && (g_ma_planted & 2) && !*ma_map(pick, 1) && !g_rg_full[pick]) {      /* (by blocks) one changed block of the page loses its mark, the page keeps its own */
        uint16_t *b = pick < g_rg_n1 ? g_bm1 + pick : g_bm2 + (pick - g_rg_n1); const uint8_t *a = rg_addr(pick), *v = ma_want(pick, a); int i = 0;
        while (i < 16 && !((*b >> i & 1) && memcmp(a + i * 256, v + i * 256, 256))) i++;
        if (i < 16 && (*b & ~(1u << i)) && !(i && (*b >> (i - 1) & 1) && memcmp(a + i * 256, v + i * 256, 16))) { *b &= (uint16_t)~(1u << i); g_ma_pl = pick; g_ma_planted++; g_ma_plb++; return; }
    }
    *ma_map(pick, 0) = 0; *ma_map(pick, 1) = 0; g_ma_pl = pick; g_ma_planted++;
}
static void ma_run(long long frame) {                      /* threads held, the marked pages taken */
    if (!ma_on()) return;
    g_ma_frame = frame;
    double t = now_ms(); int wd = g_ra_wd_pause; g_ra_wd_pause = 1;
    g_ma_nb = 0; g_ma_next = 0; g_ma_nhit = 0;
    dc_copy_lock(1);
    if (g_win1) ma_blocks(g_win1, g_win1 + g_wn1, NULL);
    ma_blocks((uint8_t *)(uintptr_t)WIN2, (uint8_t *)(uintptr_t)(WIN2 + WN2), NULL);
    if (!(g_ncp > 0 && cp_par(ma_part))) ma_part(0);
    static uint8_t *pro[MA_HITS]; int npro = 0;
    int nh = g_ma_nhit < MA_HITS ? (int)g_ma_nhit : MA_HITS;
    if (g_ma_nhit > MA_HITS) LOG("r1: MARK AUDIT frame %lld: %ld pages differ, only %d looked at\n", frame, (long)g_ma_nhit, MA_HITS);
    for (int h = 0; h < nh; h++) {
        uint32_t id = g_ma_hit[h]; uint8_t *a = rg_addr(id); const uint8_t *w = ma_want(id, a);
        if (id == g_ma_pl) { g_ma_found++; g_ma_pl = 0xffffffffu; LOG("r1: MARK AUDIT frame %lld: the planted fault found (%s): %lld of %lld\n", frame, where(a), g_ma_found, g_ma_planted); rg_remark(id); continue; }
        if (ma_marked(id)) {                                /* marked since the sweep: a thread that is not held */
            static uint32_t seen[64]; static int ns; int q = 0; while (q < ns && seen[q] != id) q++;
            if (q == ns && ns < 64) { seen[ns++] = id; LOG("r1: MARK AUDIT frame %lld: %s written and marked during the hold (a thread that is not held)\n", frame, where(a)); }
            g_ma_late++; continue; }
        g_ma_miss++;
        int u = 0; while (u < g_ma_nu && g_ma_u[u].id != id) u++;
        int first = -1, last = -1, nd = 0; for (int i = 0; w && i < PG; i++) if (a[i] != w[i]) { if (first < 0) first = i; last = i; nd++; }
        if (u < g_ma_nu) g_ma_u[u].n++;
        else {
            if (g_ma_nu < 1024) { g_ma_u[g_ma_nu].id = id; g_ma_u[g_ma_nu++].n = 1; }
            if (g_ma_nu <= 60) {
                LOG("r1: MARK AUDIT frame %lld: NOT MARKED %s: %d bytes differ, the first at +%x (was %016llx, is %016llx)\n", frame, where(a), nd, first,
                    first < 0 ? 0ull : *(const unsigned long long *)(w + (first & ~7)), first < 0 ? 0ull : *(const unsigned long long *)(a + (first & ~7)));
            }
        }
        rg_remark(id);
        if (g_ma_who && u < 1024) {
            int k = 0; while (k < g_ma_ro_n && g_ma_ro[k] != id) k++;
            if (k == g_ma_ro_n && k < 1024) { g_ma_ro[k] = id; g_ma_lo[k] = PG; g_ma_hi[k] = -1; MemoryBarrier(); g_ma_ro_n = k + 1; }
            if (k < 1024 && first >= 0) { if (first < g_ma_lo[k]) g_ma_lo[k] = first; if (last > g_ma_hi[k]) g_ma_hi[k] = last; }
            if (k < 1024 && !g_ma_known[k] && g_ma_u[u].n > 1) {      /* (from the second time on: the page was watched since the capture before) */
                if (g_ma_lw[k].nf > 0) { ma_site_at(2, g_ma_lw[k].base, g_ma_lw[k].rva, g_ma_lw[k].nf, g_ma_lw[k].thr, g_ma_lw[k].gfn, k, first < 0 ? 0 : first); if (g_ma_u[u].n > 12) g_ma_known[k] = 1; }
                else if (!g_ma_lw[k].nf) g_ma_unseen[k]++; }
            if (g_ma_u[u].n > 4) continue;
            MEMORY_BASIC_INFORMATION mq; DWORD old; if (k < 1024 && VirtualQuery(a, &mq, sizeof mq) && mq.Protect == PAGE_READWRITE) { pro[npro++] = a; (void)old; }
        }
    }
    dc_copy_lock(0);
    if (g_ma_pl != 0xffffffffu && g_ma_n == 1) { LOG("r1: MARK AUDIT frame %lld: THE PLANTED FAULT WAS NOT FOUND (%s)\n", frame, where(rg_addr(g_ma_pl))); rg_remark(g_ma_pl); g_ma_pl = 0xffffffffu; g_ma_gone++; }
    for (int i = 0; i < npro; i++) { uint32_t id = ma_id(pro[i]); DWORD old; *ma_map(id, 0) = 0; *ma_map(id, 1) = 0; if (!g_ma_rd) VirtualProtect(pro[i], PG, PAGE_READONLY, &old); }      /* (no mark left by the lines above: it must come from the writer) */
    for (int k = 0; k < g_ma_ro_n; k++) g_ma_lw[k].nf = 0;
    ma_close();
    g_ra_wd_pause = wd; g_ma_runs++; g_ma_ms += now_ms() - t;
    if (g_ma_runs == 1 || g_ma_runs % 100 == 0) {
        LOG("r1: MARK AUDIT: %lld captures, %.0f pages compared each, %.1f ms each: %lld times a page NOT MARKED (%d pages), %lld written during the hold; planted %lld, found %lld, not found %lld (single blocks %lld); %lld given back meanwhile\n",
            g_ma_runs, (double)g_ma_cmp / (double)g_ma_runs, g_ma_ms / (double)g_ma_runs, g_ma_miss, g_ma_nu, g_ma_late, g_ma_planted, g_ma_found, g_ma_gone, g_ma_plb, (long long)g_ma_freed);
        for (int u = 0; u < g_ma_nu && u < 12; u++) if (g_ma_u[u].n > 1) LOG("r1:   %s %d times\n", where(rg_addr(g_ma_u[u].id)), g_ma_u[u].n);
    }
    if (g_ma_runs % 250 == 0) ma_report();
}
/* SSBU_RB_SKIP_WHO=1 (TEST ONLY, default off): a capture skipped because a thread did not reach its wait: where is that thread (all the task workers when a job
 * fiber is the cause)? Its call chain at the end of the wait, added up by place; the list at the end of the match. */
static struct { int nf, n; uint64_t base[MA_CH], rva[MA_CH], gfn; char thr[40]; long long f0, f1; } g_skw[256]; static int g_nskw, g_skw_on = -1; static long long g_skw_over;
static void skw_note(long long frame) {
    if (g_skw_on < 0) { const char *e = getenv("SSBU_RB_SKIP_WHO"); g_skw_on = e && atoi(e) > 0; }
    if (g_skw_on <= 0) return;
    int fib = g_ra_busy && strstr(g_ra_busy, "job fiber") != NULL;
    for (int i = 0; i < g_nth; i++) {
        if (!(g_th[i].name && (fib ? strstr(g_th[i].name, "TaskWorker") != NULL : g_th[i].name == g_ra_busy))) continue;
        static CONTEXT c; uint64_t base[MA_CH], rva[MA_CH]; int nf = 0; memset(&c, 0, sizeof c); c.ContextFlags = CONTEXT_FULL;
        if (SuspendThread(g_th[i].h) == (DWORD)-1) continue;
        if (GetThreadContext(g_th[i].h, &c)) nf = ma_chain(&c, base, rva, MA_CH);
        uint64_t gfn = g_th[i].c ? g_th[i].c->fn : 0; ResumeThread(g_th[i].h);
        if (nf < 2) continue;
        int k = 0; for (; k < g_nskw; k++) {              /* the same functions around it: the frames from the third on (the innermost place moves) */
            int from = nf > 4 && g_skw[k].nf > 4 ? 2 : 0; if (g_skw[k].nf == nf && !strncmp(g_skw[k].thr, g_th[i].name, 39) && !memcmp(g_skw[k].rva + from, rva + from, sizeof *rva * (size_t)(nf - from))) break; }
        if (k == g_nskw) { if (k >= 256) { g_skw_over++; continue; } g_nskw++; g_skw[k].nf = nf; memcpy(g_skw[k].base, base, sizeof base); memcpy(g_skw[k].rva, rva, sizeof rva); g_skw[k].gfn = gfn; strncpy(g_skw[k].thr, g_th[i].name, 39); g_skw[k].f0 = frame; }
        g_skw[k].n++; g_skw[k].f1 = frame;
    }
}
static void skw_report(void) {
    if (g_skw_on <= 0) return;
    LOG("r1: SKIPPED CAPTURES by place: %lld skipped, %d places, %lld over the table; holds that failed: task worker %lld, audio %lld, other thread %lld, job fiber %lld\n", g_rg_cap_fail, g_nskw, g_skw_over, g_ra_skip_why[0], g_ra_skip_why[1], g_ra_skip_why[2], g_ra_skip_why[3]);
    for (int k = 0; k < g_nskw; k++) { LOG("r1:   %d times [%s] f_%llx, frames %lld .. %lld\n", g_skw[k].n, g_skw[k].thr, (unsigned long long)g_skw[k].gfn, g_skw[k].f0, g_skw[k].f1); ma_print_chain(g_skw[k].base, g_skw[k].rva, g_skw[k].nf); }
}
static int r1_ring_capture_i(long long frame, Ctx *c);
#define LB_PENDING 1
#define LB_BUSY 2
#define LB_DONE 3
static volatile uint8_t *g_lb_st; static volatile LONG g_lb_active; static long long g_lb_kept; static int lb_commit(uint32_t id);      /* (the lazy base, below) */
#include "rb_blocks.c"
int r1_ring_capture(long long frame, Ctx *c) {      /* (SSBU_PMCMARK: the capture as its own part) */
    if (!g_pmk_on) return r1_ring_capture_i(frame, c);
    pmk_mark(4); int r = r1_ring_capture_i(frame, c); pmk_note(); return r;
}
static int g_rg_capkind; static double g_ck_t[2][10], g_ck_hm[2]; static long long g_ck_n[2], g_ck_h1[2], g_ck_b[2][4];      /* rb_rollback.c sets the kind: 1 = the save put off after a rollback */
static int r1_ring_capture_i(long long frame, Ctx *c) {
    { extern void (*g_os_wait_extra)(void (*pr)(const char *fmt, ...)); g_os_wait_extra = rg_loader_print; }
    R1_CTR("capture (frame)", frame, 0);
    double t0 = now_ms(); int seg_was = g_rgp_seg; g_rgp_seg = 4;
    if (!g_rg_ready) {                                    /* the first time: r1's full save (shadow filled, marks on: one hitch), the ring's base */
        g_rgp_seg = seg_was;
        if (g_rg_nomem) return 0;                         /* (hs13) out of memory: not tried again in this match */
        g_save_failed = 0; g_ra_wd_pause = 1; g_rs_drop = 1;
        double ts0 = now_ms(); save(c); double ts1 = now_ms(); release(); g_rs_drop = 0; double ts2 = now_ms();
        g_ra_wd_pause = 0;
        if (g_save_failed == 2) { g_rg_nomem = 1; LOG("r1: RING: the base state was NOT made (out of memory: free commit %.0f MB, needed %.0f MB + 1024 MB left for the game): no rollback ring\n", g_save_avail_mb, g_save_need_mb); return 0; }
        if (g_save_failed) return 0;
        g_ra_ready = 1; g_cycle = 1;
        if (g_mark <= 0) { g_ra_off = 1; LOG("r1: RING: no marks (the game DLL with marks is not loaded): OFF\n"); return 0; }
        if (!rg_init()) { g_rg_nomem = 2; if (!rbg_on()) g_ra_off = 1; LOG("r1: RING: its own allocations FAILED (out of memory): no rollback ring for the rest of this session\n"); return 0; }
        g_rg_ready = 1;
        RgSlot *s = &g_rg[0]; g_rg_head = 0; g_rg_count = 1;
        s->frame = frame; s->nent = 0; g_rg_ln_last = frame;      /* (round 10) */
        rg_meta_capture(s, &g_ctx_save);
        s->tls = g_tls_sv;                                /* (2026-12-24) save() let the threads go already: their nn::os TLS slots as they were with the memory, not as they are now */
        LOG("r1: RING: base state (frame %lld): full save in %.1f ms (save %.1f, release %.1f, ring init + meta %.1f)\n", frame, now_ms() - t0, ts1 - ts0, ts2 - ts1, now_ms() - ts2);
        return 1;
    }
    if (g_rg_poolfix < 0) { const char *e = getenv("SSBU_RB_POOLFIX"); g_rg_poolfix = !(e && e[0] == '0'); }
    if (g_rg_tp_f == -2) { const char *e = getenv("SSBU_RB_NET_TEST_POOL"); g_rg_tp_f = -1; g_rg_tp_mode = 1; if (e && *e) { sscanf(e, "%lld,%lld,%d", &g_rg_tp_f, &g_rg_tp_n, &g_rg_tp_mode); LOG("r1: RING TEST: captures of frames %lld .. %lld get at most 64 pool buffers (mode %d)\n", g_rg_tp_f, g_rg_tp_f + g_rg_tp_n - 1, g_rg_tp_mode); } }
    g_rg_tp_active = g_rg_tp_f >= 0 && frame >= g_rg_tp_f && frame < g_rg_tp_f + g_rg_tp_n; g_rg_tp_gets = 0;
    if (g_rg_poolfix && g_rg_count == g_rg_cap && g_rg_need >= 0 && g_rg_cap >= 2 && rg_slot(1)->frame > g_rg_need) {      /* (hs14) full, and its oldest state is still needed */
        g_rgp_seg = seg_was; g_rg_skip_full++;
        if (g_rg_skip_full <= 10) LOG("r1: RING: capture at frame %lld skipped: the ring is full and its oldest state (frame %lld) is the newest one at or before frame %lld, which a rollback may still need\n", frame, rg_slot(0)->frame, g_rg_need);
        return 0;
    }
    if (!ra_hold_quiet(g_rg_park_ms)) { g_rgp_seg = seg_was; g_rg_cap_fail++; skw_note(frame); if (g_rg_cap_fail <= 20 || g_rg_cap_fail % 100 == 0) LOG("r1: RING: capture %lld (frame %lld) skipped: thread %s not at a wait within %.1f ms (in %s)\n", g_rg_cap_fail, frame, g_ra_busy ? g_ra_busy : "?", g_rg_park_ms, g_ra_busy_imp ? g_ra_busy_imp : "guest code"); return 0; }
    jl2_hold_note(10, frame);
    ma_open();
    double t1 = now_ms();
    { void os_r1_fibers_inc_on(void); os_r1_fibers_inc_on(); }      /* (rollback 8 ms) the threads are held: the fiber list from now on kept, not rebuilt */
    if (g_rg_count == g_rg_cap) { rg_slot_drop(rg_slot(0), 1); g_rg_head = (g_rg_head + 1) % g_rg_cap; g_rg_count--; }
    RgSlot *s = rg_slot(g_rg_count);
    s->frame = frame; s->nent = 0; s->pages = 0; s->xpages = 0;
    g_rg_cur = s; g_rg_fail_now = 0;
    static uint8_t *xdiff; static size_t xdn; if (xdn < g_rg_nx + 1) { free(xdiff); xdn = g_rg_nx + 1; xdiff = calloc(xdn, 1); }   /* (hs12: the extras can change at a rebase) */
    double tq0 = now_ms();                                /* (rb-8ms) the capture's sweep part timed piece by piece (report: RING capture sweep part) */
    rg_helpers_on(g_rg_cap_far ? 1 : 0);                  /* (rb-8ms) captures: the helpers on main's L3 (DCFAR: a capture in the wait on the other) */
    cp_hot_begin();
    rg_pww(g_bu || g_rgx_q != NULL || g_rgx_qcap < g_rg_nx + 1);      /* (rb-8ms) the write-watch questions on every copy thread */
    if (g_bu) { g_rg_ntl = 0; rgx_each(0, bu_list_x); bu_xagain_list(); }
    else {   /* (round 3) extras compared by main + the copy threads; (Arena perf) only those written since the last capture / load */
        if (g_rgx_qcap < g_rg_nx + 1) { free(g_rgx_q); free(g_rgx_res); g_rgx_qcap = g_rg_nx + 1; g_rgx_q = malloc(g_rgx_qcap * 4); g_rgx_res = malloc(g_rgx_qcap); if (!g_rgx_q || !g_rgx_res) { free(g_rgx_q); free(g_rgx_res); g_rgx_q = NULL; g_rgx_res = NULL; g_rgx_qcap = 0; } }
        if (g_rgx_q && rgx_on()) {
            g_rgx_nq = 0; rgx_each(0, rgx_queue);
            memset(xdiff, 0, g_rg_nx + 1);
            g_cp_cmp = g_rgx_res; cp_run(); g_cp_cmp = NULL;
            for (size_t j = 0; j < g_rgx_nq; j++) xdiff[g_rgx_q[j]] = g_rgx_res[j];
        } else {                                          /* (the old way: every extras page) */
            double t = now_ms();
            for (size_t e = 0; e < g_rg_nx; e++) cp_add(g_rg_xa[e], rg_src((uint32_t)(g_rg_n1 + g_rg_n2 + e)));
            g_cp_cmp = xdiff; cp_run(); g_cp_cmp = NULL;
            g_rgx_ms[0] += now_ms() - t; g_rgx_n[0]++; g_rgx_pages[0] += (long long)g_rg_nx;
        } }
    if (g_rgpg_on < 0) g_rgpg_on = getenv("SSBU_RB_SIM_PAGES") != NULL;
    g_rgpg_kind = g_ra_phase != 2 ? 0 : g_rgs_left > 1 ? 1 : 2; g_rgpg_caps[g_rgpg_kind]++;
    double tq1 = now_ms();
    rg_stack_ww(c);                                       /* (Arena perf) the stack pages written (no marks there) */
    double tq2 = now_ms();
    ma_plant();                                           /* (TEST, SSBU_RB_MARK_AUDIT_FAULT) */
    dc_copy_lock(1);                                      /* (crash phase) no decommit from here to the end of the copy */
    if (g_bu) rg_sweep(bu_list); else if (g_ls_active) ls_capture(rg_cap_page); else rg_sweep(rg_cap_page);      /* R4: the learned set (rb_learned.c) instead of the marks */
    double tq3 = now_ms(); g_cq[0] += tq1 - tq0; g_cq[1] += tq2 - tq1; g_cq[2] += tq3 - tq2; g_cqn++;
    for (size_t e = 0; !g_bu && e < g_rg_nx && !g_rg_fail_now; e++) {             /* extras: the pages that differ from their newest value */
        uint32_t id = (uint32_t)(g_rg_n1 + g_rg_n2 + e);
        if (!xdiff[e]) continue;
        uint32_t nb = rg_pool_get_cap();
        if (!nb || !rg_push(s, id, g_rg_idx[id])) { if (nb) rg_pool_put(nb); g_rg_fail_now = 1; break; }
        { uint32_t old = g_rg_idx[id]; if (g_cph_dedup) cp_add_prev(rg_pool_ptr(nb), g_rg_xa[e], old >= 2 ? (long long)old - 2 : -1); else cp_add(rg_pool_ptr(nb), g_rg_xa[e]); }
        g_rg_idx[id] = nb; s->xpages++;
    }
    double t2 = now_ms();
    {   static int nt = -1; if (nt < 0) { const char *e = getenv("SSBU_RB_NT"); nt = !e || atoi(e) != 0; }      /* (Arena perf) non-temporal stores into the pool (r1_state.c cp_page_nt) */
        int cf = rg_fault_on(); LONG64 cf0 = g_rg_capfault; if (cf) InterlockedExchange(&g_rg_loading, 2);      /* (rb-8ms) a read of a page only reserved: see rg_load_fault */
        if (g_bu) { if (!bu_capture(s, !(g_rg_cap_far && g_rg_copy_ccx) && rg_cpmain(1) > 0)) g_rg_fail_now = g_rg_poolfix = 1; }
        else { g_cp_nt = rb_feat(2, nt); g_cp_mw = g_rg_cap_far && g_rg_copy_ccx ? 0.0 : rg_cpmain(1); g_cp_hmode = g_cph ? 1 : 0; cp_run(); g_cp_hmode = 0; g_cp_mw = 1.0; g_cp_nt = 0; }
        if (cf) InterlockedExchange(&g_rg_loading, 0);
        if (g_rg_capfault != cf0) LOG("r1: RING capture of frame %lld: a page only reserved was read (the copy / hash): committed (zeros) and copied (%lld so far, SSBU_RB_LOADFAULT)\n", frame, (long long)g_rg_capfault); }
    dc_copy_lock(0);
    cp_hot_end();
    if (g_rg_fail_now && g_rg_poolfix) {                    /* (hs14) given up: this capture's pages back to their previous values, marked again */
        size_t undone = s->nent;
        for (size_t n = s->nent; n-- > 0;) { uint32_t id = s->ent[2 * n], old = s->ent[2 * n + 1]; rg_pool_put(g_rg_idx[id]); g_rg_idx[id] = old; rg_remark(id); }
        s->nent = 0; s->frame = -1; s->pages = s->xpages = 0;
        if (g_rg_keep) g_rg_kept = 1; else unpark();
        g_rg_short = 1; g_rg_short_n++; g_rgp_seg = seg_was;
        if (g_rg_short_n <= 20 || g_rg_short_n % 100 == 0) LOG("r1: RING: capture at frame %lld GIVEN UP: out of pool memory (pool %u buffers made, %u free; %lld old states freed so far; test refusals %lld): %zu pages put back, nothing lost; states kept %d (frames %lld .. %lld), needed from frame %lld\n",
            frame, g_rg_bump, g_rg_nfree, g_rg_freed_slots, g_rg_tp_refused, undone, g_rg_count, r1_ring_oldest(), r1_ring_newest(), g_rg_need);
        return 0;
    }
    g_rg_short = 0;
    if (g_cph_dedup) rg_cap_dedup(s);                      /* (rb-ms) pages written with the same bytes: not kept */
    ma_run(frame);                                        /* (TEST, SSBU_RB_MARK_AUDIT) */
    double t3 = now_ms();
    ls_capture_end();                                     /* R4 (SSBU_LS_DECAY) */
    fibers_save(); double t3a = now_ms();
    nvn_r1_cb_save(); double t3b = now_ms();
    rg_meta_capture(s, c);
    fib_reap_pick();                                      /* (memory phase) host fibers nothing can use any more */
    double t4 = now_ms();
    if (g_rg_keep) g_rg_kept = 1;                          /* a load follows at once (r1_ring_load / r1_ring_let_go lets them go) */
    else unpark();                                         /* every thread, the audio ones too (a real pass follows) */
    if (!g_rg_keep && g_fr_npick) fib_reap_delete();
    double t5 = now_ms();
    g_mp[0] += t3a - t3; g_mp[1] += t3b - t3a; g_mp[2] += t4 - t3b; g_mp[3] += t5 - t4; g_mp_n[0]++; g_mp_b[0] += (double)g_fpool_used; g_mp_b[1] += (double)s->cbd_used;
    g_rg_count++; g_rg_caps++;
    if (g_rg_fail_now) {                                   /* out of pool / log room: the newest values are right, the older states are not reachable */
        LOG("r1: RING: capture at frame %lld ran out of room (pool %u buffers): older states dropped\n", frame, g_rg_bump);
        while (g_rg_count > 1) { rg_slot_drop(rg_slot(0), 1); g_rg_head = (g_rg_head + 1) % g_rg_cap; g_rg_count--; }
    }
    g_tt[0] += t5 - t0; g_ttn[0]++; g_rg_last[0] = t5 - t0; g_rgp_seg = seg_was;
    {   double v[11] = {t5 - t0, t1 - t0, tq1 - tq0 + (tq0 - t1), tq2 - tq1, tq3 - tq2, t3 - t2, t3a - t3, t3b - t3a, t4 - t3b, t5 - t4, 0}; int q = g_rg_capkind != 0;      /* (30/12) a save after a rollback beside the others */
        for (int i = 0; i < 10; i++) g_ck_t[q][i] += v[i]; g_ck_n[q]++; if (v[1] > g_ck_hm[q]) g_ck_hm[q] = v[1]; g_ck_h1[q] += v[1] > 0.5;
        if (g_bu) { static long long was[4]; long long x[4] = {0}; for (int k = 0; k < 9; k++) { x[0] += g_bu_st[k].pages; x[1] += g_bu_st[k].blocks; x[2] += g_bu_st[k].kept; x[3] += g_bu_st[k].same; } for (int i = 0; i < 4; i++) { g_ck_b[q][i] += x[i] - was[i]; was[i] = x[i]; } } }
    if (g_rgc_n < RG_NST) { int i = g_rgc_n++; g_rgc[0][i] = t5 - t0; g_rgc[1][i] = t1 - t0; g_rgc[2][i] = t2 - t1; g_rgc[3][i] = t3 - t2; g_rgc[4][i] = (t4 - t3) + (t5 - t4); g_rgc_pg[i] = s->pages; g_rgc_xp[i] = s->xpages; }
    return 1;
}
/* (R3 hs12) a NEW BASE for the next match of the same process (two online matches in one session). Between two matches
 * the game loaded and freed a lot through host code that marks nothing (file loads, module loads, the loader threads), so
 * the ring's newest values (g_rg_idx, the flat shadow) are stale: every slot is dropped and, with every guest thread held,
 * the base is made again the way the first full save made it, in place: every committed read-write page of both windows
 * is copied into the shadow (its value = the shadow again, pool buffers freed), the shadow of a page not committed now is
 * decommitted (= a zero page, as for a page the first save never saw), the marks are cleared, the extras (pages outside
 * the windows: main's guest stack, TLS blocks, fighter DLL data, catch table, malloc arena) are listed again from scratch
 * (their count may change), host stacks made since are left out, modules loaded since get the mark maps. Then slot 0 = this
 * frame (threads, fibers, command buffers as a capture). 1 = done; 0 = not now (a thread not at a wait: next pass). */
static void rg_noop(uint32_t id, int w, size_t j) { (void)id; (void)w; (void)j; }
/* (0.2.11) THE LAZY BASE: the match's base state without a stop. A rebase used to bring the shadow (the flat copy of the base
 * state) up to date before the match's first frame: every simulation page of both windows compared with it (~1.9 GB) while
 * the game waited (0.6-0.7 s even on 9 threads). Now the rebase only makes those pages PENDING and read-only (a few ms with
 * the threads held), lets the game go, and copy threads bring the shadow up to date behind it:
 *  - a pending page has not been written since the base (it is read-only): its bytes ARE the base's. A copy thread takes it
 *    (pending -> busy), writes it into the shadow where it differs, makes it writable again (done);
 *  - the first write of a pending page faults into lb_veh, which does the same for that page at once, then the write goes on;
 *  - the host's own writes into guest memory that cannot fault (the kernel's: file reads, nnfs.c / nnalbum.c, compute
 *    write-backs) and the game's commits / decommits go through r1_wrote / r1_on_commit / r1_on_decommit, which take the
 *    pages first (lb_open) - a decommit before its pages go, so the shadow keeps their base value;
 *  - a ring load or capture needs the shadow's value only of pages written since the base: those were taken when written.
 * Pages of a region that is not plain PAGE_READWRITE are taken during the hold, as before. The next rebase (or anything that
 * needs the shadow whole) first finishes the pass (lb_drain). SSBU_RB_LAZY=0: the shadow brought up to date during the hold
 * (the parallel compare of 0.2.11's first step). SSBU_RB_LAZY_THREADS=<n> (default 4). */
#define LB_CHUNK 64
#define LB_CHUNK_MAX 4096
static void lb_drain(void);
/* (feat/rb-start, 03/12) the match-start hitches: in the head-to-head almost every tick over 100 ms of the first 10 s fell while this
 * pass ran (2-3.8 s after the base, two games on one PC). Measured per pass (logged with "the shadow complete"): the copy threads'
 * time in commit + compare + copy and in VirtualProtect, and the game's first-write faults (time inside lb_take, the longest one).
 * Options (each 0 / unset = as before):
 *  SSBU_RB_LAZY_PRIO=<n>   the copy threads' priority (Windows THREAD_PRIORITY_*, -2..2; e.g. -2 = lowest): the game's threads take
 *                          the CPU first (they were equal: a copy thread on main's pinned CPU kept main waiting up to a quantum);
 *  SSBU_RB_LAZY_AVOID=1    the copy threads never on main's core (both logical CPUs) once the threads are placed (rbg_pin);
 *  SSBU_RB_LAZY_CHUNK=<n>  pages per chunk (8..4096, default 64): fewer VirtualProtect calls with bigger chunks. */
static int g_lb_chunk = LB_CHUNK, g_lb_prio, g_lb_avoid_on;
static volatile unsigned long long g_lb_avoid;            /* main's core (set by rbg_pin when SSBU_RB_LAZY_AVOID=1) */
static volatile LONG64 g_lbs_work_us, g_lbs_prot_us, g_lbs_prot_n, g_lbs_flt_us, g_lbs_flt_max_us, g_lbs_flt_n, g_lbs_busy_n;
static volatile LONG64 g_lbs_tb_n[4], g_lbs_tb_us[4];      /* (round 10, SSBU_RB_SHCOW) first-write faults by time after the base: <1 s, 1-5 s, 5-30 s, later */
static double lb_us(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart * 1e6 / g_qpf; }
static double lb_avail_mb(void) { MEMORYSTATUSEX m; m.dwLength = sizeof m; return GlobalMemoryStatusEx(&m) ? m.ullAvailPhys / 1048576.0 : -1; }      /* (the PC's free RAM, logged) */
static int g_lb_on = -1, g_lb_nth; static size_t g_lb_ns;      /* g_lb_ns: host stack pages met in this base (taken in the hold) */
static volatile uint8_t *g_lb_st;                       /* per ring page id (window 1, then window 2) */
static uint32_t *g_lb_list; static size_t g_lb_n, g_lb_cap;
static volatile LONG64 g_lb_next, g_lb_left, g_lb_copied, g_lb_by_fault, g_lb_by_hook, g_lb_workers, g_lb_commit_fail;
static long long g_lb_kept;                               /* pages a load left as they were (still pending: their base value) */
static volatile LONG g_lb_active;
static volatile LONG g_lb_vehon;      /* (match-start crash) only lb_veh is on, while lb_start protects the pages */
static HANDLE g_lb_go;
static double g_lb_t0, g_lb_hold_ms; static long long g_lb_frame;
static uint8_t *lb_page(uint32_t id) { return id < g_rg_n1 ? g_win1 + (size_t)id * PG : (uint8_t *)(uintptr_t)(WIN2 + (size_t)(id - g_rg_n1) * PG); }
static uint8_t *lb_shadow(uint32_t id) { return id < g_rg_n1 ? g_sh1 + (size_t)id * PG : g_sh2 + (size_t)(id - g_rg_n1) * PG; }
static int lb_is_pending(uint32_t id) { return g_lb_active && g_lb_st[id] == LB_PENDING; }
static int lb_id(const uint8_t *a, uint32_t *id) {
    if (g_win1 && a >= g_win1 && a < g_win1 + g_wn1) { *id = (uint32_t)((size_t)(a - g_win1) >> 12); return 1; }
    if ((uintptr_t)a >= WIN2 && (uintptr_t)a < WIN2 + WN2) { *id = (uint32_t)(g_rg_n1 + (((uintptr_t)a - WIN2) >> 12)); return 1; }
    return 0;
}
#ifndef _WIN32
/* With the library's marks (g_blocks) there is no learned set: the lazy base holds its pages by itself, whole host pages (16 KB; plat/rb_mac.h
 * plat_ro_*). The first write to one takes the base value of its pages that are still pending, then it is writable; the copy threads let
 * go of a host page when none of its pages is pending any more. */
static int g_lb_holds;
static void lb_flt_time(double us) {                     /* one write into a held page: its time in the report, by time after the base (as lb_veh) */
    LONG64 d = (LONG64)us; InterlockedAdd64(&g_lbs_flt_us, d); InterlockedIncrement64(&g_lbs_flt_n);
    if (g_lb_cowrun) { double ms = now_ms() - g_lb_t0; int b = ms < 1000 ? 0 : ms < 5000 ? 1 : ms < 30000 ? 2 : 3; InterlockedIncrement64(&g_lbs_tb_n[b]); InterlockedAdd64(&g_lbs_tb_us[b], d); }
    for (LONG64 m = g_lbs_flt_max_us; d > m && InterlockedCompareExchange64(&g_lbs_flt_max_us, d, m) != m; m = g_lbs_flt_max_us) {}
}
static void lb_host_open(uintptr_t h, uint64_t pc) {     /* (timed: the copies only, not the signal nor the page's opening, which are the caller's) */
    uint32_t id; if (!lb_id((const uint8_t *)h, &id)) return;
    double t0 = pc ? lb_us() : 0;
    for (uint32_t i = 0; i < PLAT_HOST_PAGE / PG; i++) lb_first_write(id + i, pc != 0);
    if (pc) lb_flt_time(lb_us() - t0);
}
static void lb_host_let_go(uint32_t id, size_t n) {      /* pages id .. id + n - 1 are done (in one window) */
    const uintptr_t H = PLAT_HOST_PAGE; uintptr_t a = (uintptr_t)lb_page(id), e = a + n * PG, run = 0; int in = 0;
    for (uintptr_t h = a & ~(H - 1); ; h += H) {
        int go = h < e;
        for (uintptr_t p = h; go && p < h + H; p += PG) { uint32_t i; if (lb_id((const uint8_t *)p, &i) && (g_lb_st[i] == LB_PENDING || g_lb_st[i] == LB_BUSY)) go = 0; }
        if (go && !in) { run = h; in = 1; }
        if (!go && in) { plat_ro_begin(); plat_ro_set((void *)run, h - run, 0); plat_ro_end(); in = 0; }
        if (h >= e) return;
    }
}
#endif
/* the shadow page committed (64 KB at a time, as sh_commit; a commit of committed pages is harmless, so two threads may race) */
static int lb_commit(uint32_t id) {
    uint8_t *cm = id < g_rg_n1 ? g_sh1c : g_sh2c; size_t pi = id < g_rg_n1 ? id : id - g_rg_n1;
    if (cm[pi]) return 1;
    size_t c0 = pi & ~(size_t)15;
    {   static int skip = -1; static long long n; if (skip < 0) { const char *e = getenv("SSBU_RB_TEST_SHSKIP"); skip = e ? atoi(e) : 0; }      /* (TEST ONLY, see sh_commit) */
        if (skip > 0 && ++n % skip == 0) { memset(cm + c0, 1, 16); return 1; } }
    /* (rollback 8 ms) two crashes of a copy thread here (memcmp on a shadow page not committed, 1 run in ~30, r11 = STATUS_COMMITMENT_LIMIT): the commit
     * was refused for a moment (the page file growing). Tried again for up to ~200 ms; only then it counts as out of memory. */
    for (int t = 0; t < 40; t++) {
        if (VirtualAlloc(lb_shadow(id) - (pi - c0) * PG, 16 * PG, MEM_COMMIT, PAGE_READWRITE)) { memset(cm + c0, 1, 16); if (t) LOG("r1: LAZY BASE: a shadow commit refused %d times, then made\n", t); return 1; }
        Sleep(5);
    }
    LOG("r1: LAZY BASE: a shadow commit refused for 200 ms (error %lu)\n", (unsigned long)GetLastError());
    InterlockedIncrement64(&g_lb_commit_fail);           /* out of memory: the page's base value is lost; lb_finished turns the ring off */
    return 0;
}
static void lb_finished(void) {
    if (g_lb_commit_fail && g_rg_nomem != 2) { g_rg_nomem = 2; LOG("r1: LAZY BASE: %lld shadow commits FAILED (out of memory): no rollback ring for the rest of this session\n", (long long)g_lb_commit_fail); }
    if (InterlockedExchange(&g_lb_active, 0))
    {   LOG("r1: LAZY BASE (frame %lld): the shadow complete %.1f ms after the base (hold %.1f ms): %zu pages, %lld copied (%.1f MB), %lld taken at their first write, %lld by host writes / commits, %lld left as they were by loads\n",
            g_lb_frame, now_ms() - g_lb_t0, g_lb_hold_ms, g_lb_n, (long long)g_lb_copied, g_lb_copied * (double)PG / 1048576.0, (long long)g_lb_by_fault, (long long)g_lb_by_hook, g_lb_kept);
        LOG("r1: LAZY BASE pass parts: copy threads %d (priority %d, main's core avoided %s, chunk %d pages): commit + compare + copy %.1f ms, VirtualProtect %.1f ms (%lld calls) (summed over the threads); first-write faults %lld: %.1f ms in all, longest %.2f ms, %lld waited for a page being taken; the PC's free RAM now %.0f MB\n",
            g_lb_nth, g_lb_prio, g_lb_avoid_on ? "yes" : "no", g_lb_chunk, g_lbs_work_us / 1000.0, g_lbs_prot_us / 1000.0, (long long)g_lbs_prot_n,
            (long long)g_lbs_flt_n, g_lbs_flt_us / 1000.0, g_lbs_flt_max_us / 1000.0, (long long)g_lbs_busy_n, lb_avail_mb()); }
}
/* one page: 1 = taken here, 0 = it was not pending (or another thread had it: waited until it is done) */
static int lb_take(uint32_t id) {
    if (g_lb_st[id] == LB_DONE || !g_lb_st[id]) return 0;
    if (__sync_val_compare_and_swap((volatile char *)&g_lb_st[id], (char)LB_PENDING, (char)LB_BUSY) != LB_PENDING) {
        if (g_lb_st[id] == LB_BUSY) InterlockedIncrement64(&g_lbs_busy_n);
        while (g_lb_st[id] == LB_BUSY) YieldProcessor();
        return 0;
    }
    uint8_t *a = lb_page(id), *sh = lb_shadow(id);
    if (g_lb_cowrun) {                                    /* (round 10, SSBU_RB_SHCOW) a fresh shadow page: copied without reading it first */
        if (g_lb_ending) {}                               /* (the match is over, the pass ends: made writable without a copy) */
        else if (lb_commit(id)) { memcpy(sh, a, PG); InterlockedIncrement64(&g_lb_copied); }
        else if (g_rg_nomem != 2) { g_rg_nomem = 2; LOG("r1: SHADOW COW: a shadow commit FAILED (out of memory): no rollback ring for the rest of this session\n"); }
    } else if (lb_commit(id) && memcmp(sh, a, PG)) { memcpy(sh, a, PG); InterlockedIncrement64(&g_lb_copied); }
#ifdef _WIN32                                       /* (macOS: whoever holds it opens it: ls_open_host, or lb_host_open below) */
    DWORD old; VirtualProtect(a, PG, PAGE_READWRITE, &old);
#endif
    MemoryBarrier(); g_lb_st[id] = LB_DONE;
    if (InterlockedDecrement64(&g_lb_left) == 0) lb_finished();
    return 1;
}
/* (crash phase, 2026-11-03: "mcmp60", 3 runs in ~150, a lazy-base copy thread's memcmp on a shadow page that was not committed although its commit flag was set;
 * r11 = STATUS_COMMITMENT_LIMIT each time: a commit refused for a moment while the page file grows). A READ fault inside the shadow while the lazy base runs:
 * the 64 KB chunk is committed (tried again for up to 2 s; logged with what the OS said) and the read goes on: a fresh page reads zeros, so the copy thread
 * finds it different and copies the page, which is the right value. SSBU_RB_SHVEH=0: off. */
/* (0.2.38, mcmp60 again, 0.2.35 test: main's memcmp right after "MARK on", no lazy base running) the same for ANY access to the shadow at any
 * time: a page whose commit was refused (sh_commit, lb_commit) is committed here, its commit flags set, and the access goes on. */
static volatile LONG g_shveh_n; static int g_lbveh_added;
static LONG lb_shadow_fault(EXCEPTION_POINTERS *e) {
    static int on = -1; if (on < 0) { const char *v = getenv("SSBU_RB_SHVEH"); on = !(v && v[0] == '0'); }
    if (!on || e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)(uintptr_t)e->ExceptionRecord->ExceptionInformation[1], *base = NULL; size_t n = 0;
    if (g_sh1 && a >= g_sh1 && a < g_sh1 + g_wn1) { base = g_sh1; n = g_wn1; } else if (g_sh2 && a >= g_sh2 && a < g_sh2 + WN2) { base = g_sh2; n = WN2; }
    if (!base) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *c0 = base + ((size_t)(a - base) & ~(size_t)0xffff);
    MEMORY_BASIC_INFORMATION mi; memset(&mi, 0, sizeof mi); VirtualQuery(a, &mi, sizeof mi);
    for (int t = 0; t < 400; t++) {
        if (VirtualAlloc(c0, 0x10000, MEM_COMMIT, PAGE_READWRITE)) {
            { uint8_t *cm = base == g_sh1 ? g_sh1c : g_sh2c; if (cm) memset(cm + ((size_t)(c0 - base) >> 12), 1, 16); }
            if (InterlockedIncrement(&g_shveh_n) <= 20) LOG("r1: LAZY BASE: a shadow page not committed was read (%p, state %lx protect %lx, flag %d): committed after %d tries\n", (void *)a, mi.State, mi.Protect,
                (int)((base == g_sh1 ? g_sh1c : g_sh2c)[(size_t)(a - base) >> 12]), t + 1);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        Sleep(5);
    }
    LOG("r1: LAZY BASE: a shadow page not committed was read (%p) and could not be committed (error %lu)\n", (void *)a, (unsigned long)GetLastError());
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG CALLBACK lb_veh(EXCEPTION_POINTERS *e) {
    if (lb_shadow_fault(e) == EXCEPTION_CONTINUE_EXECUTION) return EXCEPTION_CONTINUE_EXECUTION;
    if (!g_lb_st || e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->ExceptionRecord->ExceptionInformation[0] != 1) return EXCEPTION_CONTINUE_SEARCH;
    uint32_t id;
    if (!lb_id((const uint8_t *)(uintptr_t)e->ExceptionRecord->ExceptionInformation[1], &id)) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t s = g_lb_st[id];
    if ((g_lb_vehon || g_lb_active) && (s == LB_PENDING || s == LB_BUSY)) {
        double t0 = lb_us();
        if (lb_take(id)) InterlockedIncrement64(&g_lb_by_fault);
        LONG64 d = (LONG64)(lb_us() - t0); InterlockedAdd64(&g_lbs_flt_us, d); InterlockedIncrement64(&g_lbs_flt_n);
        if (g_lb_cowrun) { double ms = now_ms() - g_lb_t0; int b = ms < 1000 ? 0 : ms < 5000 ? 1 : ms < 30000 ? 2 : 3; InterlockedIncrement64(&g_lbs_tb_n[b]); InterlockedAdd64(&g_lbs_tb_us[b], d); }
        for (LONG64 m = g_lbs_flt_max_us; d > m && InterlockedCompareExchange64(&g_lbs_flt_max_us, d, m) != m; m = g_lbs_flt_max_us) {}
        return EXCEPTION_CONTINUE_EXECUTION;              /* the write again, on a writable page */
    }
    /* (0.2.17) the crashes of the render dispatch threads at the start of a fight (2 runs in 6): this thread's write faulted on a
     * read-only page, a copy thread finished that page (or the whole pass) before this handler read its state, and the fault was
     * taken for someone else's. A page that is writable by now: the write again. */
    if (s == LB_DONE) {
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((const void *)(uintptr_t)e->ExceptionRecord->ExceptionInformation[1], &mi, sizeof mi) && mi.State == MEM_COMMIT && (mi.Protect & 0xff) == PAGE_READWRITE) return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
/* r1_wrote / r1_on_commit / r1_on_decommit: the pages of a range taken before the host or the kernel writes or drops them */
static void lb_open(uint64_t a, uint64_t n) {
    if (!g_lb_active || !n) return;
#ifndef _WIN32
    if (g_lb_holds) { plat_ro_open((void *)(uintptr_t)a, n); return; }      /* (lb_host_open takes them) */
#endif
    for (uint64_t p = a & ~(uint64_t)(PG - 1); p < a + n; p += PG) { uint32_t id; if (lb_id((const uint8_t *)(uintptr_t)p, &id) && lb_take(id)) InterlockedIncrement64(&g_lb_by_hook); }
}
/* a copy thread's share: chunks of the list; the pages it takes in a chunk are made writable together (fewer system calls) */
static __declspec(thread) int g_lb_is_thread;               /* a copy thread (not main helping in lb_drain) */
static void lb_work(void) {
    static __declspec(thread) uint8_t mine[LB_CHUNK_MAX];
    static __declspec(thread) unsigned long long applied;   /* (SSBU_RB_LAZY_AVOID) the core this thread keeps off */
    const LONG64 ch = g_lb_chunk;
    for (;;) {
        if (g_lb_avoid_on && g_lb_is_thread && g_lb_avoid != applied) {
            DWORD_PTR pa = 0, sa = 0; GetProcessAffinityMask(GetCurrentProcess(), &pa, &sa);
            unsigned long long want = g_lb_avoid ? (pa & ~g_lb_avoid) : pa; if (!want) want = pa;
            SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)want); applied = g_lb_avoid;
        }
        LONG64 k = InterlockedAdd64(&g_lb_next, ch) - ch;
        if (k >= (LONG64)g_lb_n) break;
        double tw0 = lb_us();
        size_t e = (size_t)k + ch < g_lb_n ? (size_t)k + ch : g_lb_n;
        for (size_t j = (size_t)k; j < e; j++) {
            uint32_t id = g_lb_list[j]; mine[j - k] = 0;
            if (g_lb_st[id] != LB_PENDING || __sync_val_compare_and_swap((volatile char *)&g_lb_st[id], (char)LB_PENDING, (char)LB_BUSY) != LB_PENDING) continue;
            uint8_t *a = lb_page(id), *sh = lb_shadow(id);
            if (lb_commit(id) && memcmp(sh, a, PG)) { memcpy(sh, a, PG); InterlockedIncrement64(&g_lb_copied); }
            mine[j - k] = 1;
        }
        double tw1 = lb_us(); LONG64 np = 0;
        for (size_t j = (size_t)k; j < e; ) {               /* runs of consecutive pages taken here: writable in one call, then done */
            if (!mine[j - k]) { j++; continue; }
            size_t r = j + 1;
            while (r < e && mine[r - k] && g_lb_list[r] == g_lb_list[r - 1] + 1 && (g_lb_list[r] < g_rg_n1) == (g_lb_list[j] < g_rg_n1)) r++;
#ifdef _WIN32
            DWORD old; VirtualProtect(lb_page(g_lb_list[j]), (r - j) * PG, PAGE_READWRITE, &old); np++;
#endif
            MemoryBarrier();
            for (size_t q = j; q < r; q++) g_lb_st[g_lb_list[q]] = LB_DONE;
#ifndef _WIN32
            if (g_lb_holds) { lb_host_let_go(g_lb_list[j], r - j); np++; }
#endif
            if (InterlockedAdd64(&g_lb_left, -(LONG64)(r - j)) == 0) lb_finished();
            j = r;
        }
        double tw2 = lb_us();
        InterlockedAdd64(&g_lbs_work_us, (LONG64)(tw1 - tw0)); InterlockedAdd64(&g_lbs_prot_us, (LONG64)(tw2 - tw1)); InterlockedAdd64(&g_lbs_prot_n, np);
    }
}
static DWORD WINAPI lb_thread(void *p) {
    (void)p;
    g_lb_is_thread = 1;
    if (g_lb_prio) SetThreadPriority(GetCurrentThread(), g_lb_prio);      /* (SSBU_RB_LAZY_PRIO) */
    for (;;) { WaitForSingleObject(g_lb_go, INFINITE); lb_work(); InterlockedDecrement64(&g_lb_workers); }
    return 0;
}
static int lb_wanted(void) {
    if (g_lb_on < 0) {
        const char *e = getenv("SSBU_RB_LAZY"); g_lb_on = !(e && e[0] == '0');
#ifndef _WIN32
        if (!ls_on() && !g_blocks) g_lb_on = 0;          /* (its pages are held by the learned set, or with the library's marks by itself) */
#endif
        e = getenv("SSBU_RB_LAZY_THREADS"); g_lb_nth = e ? atoi(e) : 4; if (g_lb_nth < 1) g_lb_nth = 1; if (g_lb_nth > 16) g_lb_nth = 16;
        e = getenv("SSBU_RB_LAZY_PRIO"); g_lb_prio = e ? atoi(e) : 0; if (g_lb_prio < -2) g_lb_prio = -2; if (g_lb_prio > 2) g_lb_prio = 2;
        e = getenv("SSBU_RB_LAZY_AVOID"); g_lb_avoid_on = e && atoi(e) > 0;
        e = getenv("SSBU_RB_LAZY_CHUNK"); g_lb_chunk = e ? atoi(e) : LB_CHUNK; if (g_lb_chunk < 8) g_lb_chunk = 8; if (g_lb_chunk > LB_CHUNK_MAX) g_lb_chunk = LB_CHUNK_MAX;
    }
    return g_lb_on;
}
/* before the rebase's hold: the previous pass finished; the state map and the list ready (no allocation while threads are held) */
static int lb_prepare(size_t np) {
    if (!lb_wanted()) return 0;
    lb_drain();
    if (!g_lb_st) {
        g_lb_st = VirtualAlloc(NULL, g_rg_n1 + g_rg_n2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); rt_memtag("rb_lazybase_state", g_lb_st, g_rg_n1 + g_rg_n2);
        g_lb_go = CreateSemaphoreA(NULL, 0, 64, NULL);
        if (!g_lb_st || !g_lb_go) { g_lb_on = 0; LOG("r1: LAZY BASE: allocation FAILED: the shadow is brought up to date during the hold\n"); return 0; }
#ifndef _WIN32
        if (!ls_on()) {
            g_lb_holds = plat_ro_region(g_win1, g_wn1, lb_host_open) && plat_ro_region((void *)(uintptr_t)WIN2, WN2, lb_host_open);
            if (!g_lb_holds) { g_lb_on = 0; LOG("r1: LAZY BASE: the windows cannot be held read-only: the shadow is brought up to date during the hold\n"); return 0; }
        }
#endif
        for (int k = 0; k < g_lb_nth; k++) { HANDLE t = CreateThread(NULL, 0, lb_thread, NULL, 0, NULL); if (t) CloseHandle(t); }
        if (!g_lbveh_added) { g_lbveh_added = 1; AddVectoredExceptionHandler(1, lb_veh); }
    }
    if (g_lb_cap < np) { uint32_t *nl = realloc(g_lb_list, np * sizeof *nl); if (!nl) { g_lb_on = 0; return 0; } g_lb_list = nl; g_lb_cap = np; }
    g_lb_n = 0; g_lb_ns = 0;
    return 1;
}
/* the rebase's loop, threads held: one simulation page of a window to bring into the shadow */
static void lb_add(uint8_t *a, int xrw) {
    uint32_t id; if (!lb_id(a, &id)) return;
    /* (0.2.11, the replay agent's detA8 crashes) a host thread's or host fiber's stack inside a window (hs13: the OS may put them
     * there) is never made read-only: the thread's own next push would fault on its stack and the exception could not even be
     * delivered (it is written on that stack). Such pages are taken during the hold, as before. The rebase skipped them already;
     * the lazy first save (mark_setup) did not. */
    if (id < g_rg_n1 ? g_ns1[id] : g_ns2[id - g_rg_n1]) { xrw = 1; g_lb_ns++; }
    if (xrw) { if (lb_commit(id)) cp_add(lb_shadow(id), a); else g_rg_nomem = 2; return; }        /* (a range not all plain read-write: taken during the hold) */
    if (g_lb_n < g_lb_cap) { g_lb_list[g_lb_n++] = id; g_lb_st[id] = LB_PENDING; }
    else cp_add(lb_shadow(id), a);                        /* (no room left in the list: taken during the hold) */
}
/* still in the hold: the listed pages read-only (plain read-write regions; the others are taken now), then the copy threads go */
static void lb_start(long long frame, double hold_t0) {
    double t0 = now_ms();
    static int early = -1; if (early < 0) { const char *e = getenv("SSBU_LB_EARLY"); early = !(e && e[0] == '0'); }
#ifndef _WIN32
    if (g_lb_holds) early = 1;                           /* (a held page is opened once: its base value is taken there or never) */
#endif
    g_lb_next = 0; g_lb_left = (LONG64)g_lb_n + (early ? 1 : 0); g_lb_copied = g_lb_by_fault = g_lb_by_hook = 0; g_lb_kept = 0; g_lb_frame = frame;
    g_lbs_work_us = g_lbs_prot_us = g_lbs_prot_n = g_lbs_flt_us = g_lbs_flt_max_us = g_lbs_flt_n = g_lbs_busy_n = 0; for (int b = 0; b < 4; b++) g_lbs_tb_n[b] = g_lbs_tb_us[b] = 0;
    size_t eager = 0, runs = 0, bad = 0;
    /* (match-start crash; SSBU_LB_EARLY, default 1; 0 = the old order) the fault handler was enabled (g_lb_active) only after the VirtualProtect
     * loop, so a write that faulted on an already read-only page inside the loop was not served by lb_veh and crashed. Only the fault handler goes up
     * early (g_lb_vehon): lb_open and the ring's other g_lb_active users must not see the pass before every listed page is read-only (lb_open could
     * take a page the loop has not protected yet, and the loop would make it read-only again). The loop only moves forward, so a fault can only hit a
     * page already read-only, which lb_take handles. lb_add marked every listed page LB_PENDING already; g_lb_t0 only feeds the log.
     * g_lb_left carries a bias of one while the loop runs (early): a fault that takes the last pending page cannot reach 0 and call lb_finished
     * before g_lb_active is set (it would do nothing, and the pass would then never end). The bias is dropped after g_lb_active is set. */
    if (early) { g_lb_t0 = t0; g_lb_hold_ms = 0; g_lb_vehon = 1; MemoryBarrier(); }
    for (size_t j = 0; j < g_lb_n; ) {                    /* runs of consecutive pages inside plain read-write ranges (collect): one call each */
        size_t r = j + 1;
        while (r < g_lb_n && g_lb_list[r] == g_lb_list[r - 1] + 1 && (g_lb_list[r] < g_rg_n1) == (g_lb_list[j] < g_rg_n1)) r++;
#ifndef _WIN32                                        /* the learned set holds them already (its protection comes first); one it does not hold: taken now */
        r = j + 1;
        int held = g_ls_st && g_ls_st[g_lb_list[j]] == 1;
        while (r < g_lb_n && r - j < 4096 && (g_ls_st && g_ls_st[g_lb_list[r]] == 1) == held) r++;
        if (g_lb_holds) {                                /* the library's marks: no learned set, held here */
            r = j + 1; while (r < g_lb_n && g_lb_list[r] == g_lb_list[r - 1] + 1 && (g_lb_list[r] < g_rg_n1) == (g_lb_list[j] < g_rg_n1)) r++;
            plat_ro_begin(); plat_ro_set(lb_page(g_lb_list[j]), (r - j) * PG, 1); plat_ro_end(); held = 1;
        }
        if (!held) {
#else
        DWORD old;
        if (!VirtualProtect(lb_page(g_lb_list[j]), (r - j) * PG, PAGE_READONLY, &old)) {      /* (should not happen) taken now */
#endif
            bad++;
#ifndef _WIN32
            for (size_t q = j; q < r; q++) eager += (size_t)lb_take(g_lb_list[q]);
#else
            for (size_t q = j; q < r; q++) { uint32_t id = g_lb_list[q]; uint8_t *p = lb_page(id), *sh = lb_shadow(id); if (memcmp(sh, p, PG)) memcpy(sh, p, PG); g_lb_st[id] = LB_DONE; if (early) InterlockedDecrement64(&g_lb_left); else g_lb_left--; eager++; }
#endif
        }
        runs++; j = r;
    }
    double t1 = now_ms();
    g_lb_t0 = t1; g_lb_hold_ms = t1 - hold_t0;
    if (early) {
        if (g_lb_left == 1) { g_lb_vehon = 0; g_lb_left = 0; LOG("r1: LAZY BASE (frame %lld): nothing pending (%zu pages taken during the hold, %lld by faults in the protect loop)\n", frame, eager, (long long)g_lb_by_fault); return; }
        g_lb_active = 1; MemoryBarrier(); g_lb_vehon = 0;
        if (InterlockedDecrement64(&g_lb_left) == 0) { lb_finished(); return; }      /* (the faults took the rest during the loop) */
    } else {
        if (g_lb_left == 0) { LOG("r1: LAZY BASE (frame %lld): nothing pending (%zu pages taken during the hold)\n", frame, eager); return; }
        g_lb_active = 1;
    }
    if (shcow_on()) {                                     /* (round 10, SSBU_RB_SHCOW) no copy threads: a page goes into the shadow only at its first write */
        g_lb_cowrun = 1;
        LOG("r1: LAZY BASE (frame %lld): %lld pages pending (read-only in %.1f ms, %zu runs%s), %zu taken during the hold, %zu host stack pages left writable; SHADOW COW: no copy threads, each page copied at its first write until the match ends; the PC's free RAM %.0f MB\n", frame, (long long)g_lb_left, t1 - t0, runs, bad ? ", SOME REFUSED: taken" : "", eager, g_lb_ns, lb_avail_mb());
        return;
    }
    InterlockedExchange64(&g_lb_workers, g_lb_nth);
    ReleaseSemaphore(g_lb_go, g_lb_nth, NULL);
    LOG("r1: LAZY BASE (frame %lld): %lld pages pending (read-only in %.1f ms, %zu runs%s), %zu taken during the hold, %zu host stack pages left writable; %d copy threads behind the game; the PC's free RAM %.0f MB\n", frame, (long long)g_lb_left, t1 - t0, runs, bad ? ", SOME REFUSED: taken" : "", eager, g_lb_ns, g_lb_nth, lb_avail_mb());
}
/* (round 10, SSBU_RB_SHCOW) the end of a copy-on-first-write pass (the match is over: no load can come): the pages still pending are
 * made writable WITHOUT a copy (their shadow value is never needed again), then the whole shadow is decommitted (its commit flags
 * cleared): the next base starts from an empty shadow and takes each page again at its first write. Safe while the game runs: a page
 * is taken from PENDING to BUSY first (a write that faults on it meanwhile waits in lb_take until it is DONE, then goes on), and only
 * runs still committed read-only (VirtualQuery) are made writable: a range released and given to other memory is left alone. */
static void lb_cow_end_work(const char *why) {
    double t0 = now_ms(); size_t freed = 0, runs = 0, skipped = 0;
    if (g_lb_st && g_lb_active) {
        for (size_t j = 0; j < g_lb_n; ) {
            uint32_t id = g_lb_list[j];
            if (g_lb_st[id] != LB_PENDING || __sync_val_compare_and_swap((volatile char *)&g_lb_st[id], (char)LB_PENDING, (char)LB_BUSY) != LB_PENDING) { j++; continue; }
            size_t r = j + 1;
            while (r < g_lb_n && g_lb_list[r] == g_lb_list[r - 1] + 1 && (g_lb_list[r] < g_rg_n1) == (id < g_rg_n1) && r - j < 4096
                   && g_lb_st[g_lb_list[r]] == LB_PENDING && __sync_val_compare_and_swap((volatile char *)&g_lb_st[g_lb_list[r]], (char)LB_PENDING, (char)LB_BUSY) == LB_PENDING) r++;
            uint8_t *a = lb_page(id), *e = a + (r - j) * PG;
#ifndef _WIN32
            if (g_lb_holds) { a = e; runs++; }              /* (let go below, once the pages are done) */
#endif
            for (uint8_t *p = a; p < e; ) {                 /* by the OS's regions: only committed read-only parts */
                MEMORY_BASIC_INFORMATION mi; size_t n;
                if (!VirtualQuery(p, &mi, sizeof mi)) { skipped += (size_t)(e - p) / PG; break; }
                n = (size_t)((uint8_t *)mi.BaseAddress + mi.RegionSize - p); if (p + n > e) n = (size_t)(e - p);
                DWORD old;
                if (mi.State == MEM_COMMIT && (mi.Protect & 0xff) == PAGE_READONLY) { VirtualProtect(p, n, PAGE_READWRITE, &old); runs++; } else skipped += n / PG;
                p += n;
            }
            MemoryBarrier();
            for (size_t q = j; q < r; q++) g_lb_st[g_lb_list[q]] = LB_DONE;
#ifndef _WIN32
            if (g_lb_holds) lb_host_let_go(id, r - j);
#endif
            freed += r - j; j = r;
        }
        g_lb_active = 0;
    }
    g_lb_cowrun = 0; g_lb_left = 0; MemoryBarrier();
    while (g_lb_workers > 0) YieldProcessor();
    double t1 = now_ms(); size_t ch1 = 0, ch2 = 0;
    for (size_t i = 0; i < g_rg_n1; i += 16) ch1 += g_sh1c && g_sh1c[i];
    for (size_t i = 0; i < g_rg_n2; i += 16) ch2 += g_sh2c && g_sh2c[i];
    if (g_sh1) VirtualFree(g_sh1, 0, MEM_DECOMMIT);
    if (g_sh2) VirtualFree(g_sh2, 0, MEM_DECOMMIT);
    if (g_sh1c) memset(g_sh1c, 0, g_rg_n1);
    if (g_sh2c) memset(g_sh2c, 0, g_rg_n2);
    MemoryBarrier(); g_lb_ending = 0;
    LOG("r1: SHADOW COW end (%s): %lld pages had been copied at their first write (%lld by faults, %lld by host writes / commits), %zu still pending made writable without a copy (%zu calls, %zu pages not committed read-only any more) in %.1f ms; shadow decommitted: %.1f MB of commit (%.1f + %.1f MB) in %.1f ms; the PC's free RAM now %.0f MB\n",
        why, (long long)g_lb_copied, (long long)g_lb_by_fault, (long long)g_lb_by_hook, freed, runs, skipped, t1 - t0, (ch1 + ch2) * 16.0 * PG / 1048576.0, ch1 * 16.0 * PG / 1048576.0, ch2 * 16.0 * PG / 1048576.0, now_ms() - t1, lb_avail_mb());
}
/* the end of the pass: at the match's end on its own low-priority thread (the ~500k pages made writable cost 60-70 ms: not on main at the
 * fight's end); a new base (lb_drain) waits for that thread, or ends the pass itself. Faults meanwhile take their page without a copy. */
static DWORD WINAPI lb_cow_end_thread(void *why) { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); lb_cow_end_work((const char *)why); return 0; }
static void lb_cow_end_wait(void) {
    if (!g_lb_end_th) return;
    double t0 = now_ms(); WaitForSingleObject(g_lb_end_th, INFINITE); CloseHandle(g_lb_end_th); g_lb_end_th = NULL;
    if (now_ms() - t0 > 1) LOG("r1: SHADOW COW: a new base waited %.1f ms for the end of the last pass\n", now_ms() - t0);
}
static void lb_cow_end(const char *why, int async) {
    lb_cow_end_wait();
    if (!g_lb_cowrun) return;
    g_lb_ending = 1; MemoryBarrier();
    if (async && (g_lb_end_th = CreateThread(NULL, 0, lb_cow_end_thread, (void *)why, 0, NULL)) != NULL) return;
    lb_cow_end_work(why);
}
/* rb_rollback.c: a rollback match is over (its ring released); also the bench / the next base through lb_drain */
void r1_ring_match_end(void) {
    if (!g_lb_cowrun) return;
    if (g_lb_end_th) { if (WaitForSingleObject(g_lb_end_th, 0) != WAIT_OBJECT_0) return; CloseHandle(g_lb_end_th); g_lb_end_th = NULL; }      /* (this pass is being ended already) */
    lb_cow_end("the match is over", 1);
}
#ifndef _WIN32
/* a page is about to be written for the first time (plat/rb_learned_mac.h) */
static void lb_first_write(uint32_t id, int fault) {
    if (!g_lb_st || !(g_lb_vehon || g_lb_active) || (g_lb_st[id] != LB_PENDING && g_lb_st[id] != LB_BUSY)) return;
    if (lb_take(id)) InterlockedIncrement64(fault ? &g_lb_by_fault : &g_lb_by_hook);
}
#endif
/* the pass finished (main helps), every page writable and the shadow whole */
static void lb_drain(void) {
    if (g_lb_cowrun || g_lb_end_th) { lb_cow_end("a new base", 0); return; }      /* (round 10, SSBU_RB_SHCOW) */
    if (!g_lb_st || !g_lb_active) { while (g_lb_workers > 0) YieldProcessor(); return; }
    double t0 = now_ms();
    lb_work();
    while (g_lb_workers > 0 || g_lb_active) YieldProcessor();
    if (now_ms() - t0 > 1) LOG("r1: LAZY BASE: the pass finished by main before the next base: %.1f ms\n", now_ms() - t0);
}
int r1_ring_rebase(long long frame, Ctx *c) {
    if (g_rg_nomem == 2) return 0;                        /* (hs13) the ring broke earlier: no rollback */
    if (!g_rg_ready) return r1_ring_capture(frame, c);
    double t0 = now_ms();
    r1_ring_let_go();
    r1_ring_release();
    int lazy;
    { size_t np = 0; for (int i = 0; i < g_nr; i++) np += g_r[i].n / PG; cp_init(); cp_reserve(np + np / 4 + 65536); lazy = lb_prepare(np + np / 4 + 65536); }   /* (0.2.11) before the hold */
    if (!ra_hold_quiet(200)) { LOG("r1: RING rebase (frame %lld): no quiet moment within 200 ms: next pass\n", frame); return 0; }
    double t1 = now_ms();
    hs_exclude_all();
    int nmod = 0;
    {   /* (0.2.11) the modules registered at their load (r1_module_loaded): any whose maps are not set yet (loaded before the marks
         * were on: mark_setup set the ones it found); no module snapshot */
        AcquireSRWLockShared(&g_lmod_lock);
        for (LONG k = 0; k < g_nlmod; k++) if (lmod_maps(g_lmod[k])) { char mn[MAX_PATH] = "?"; GetModuleFileNameA(g_lmod[k], mn, MAX_PATH); nmod++; LOG("r1: RING rebase: mark maps set in %s (loaded after the first save)\n", mn); }
        ReleaseSRWLockShared(&g_lmod_lock); }
    double tq[8]; tq[0] = now_ms();
    rg_stack_ww(c); rg_sweep(rg_noop);                    /* marks since the last capture: the copy below takes everything */
    g_rg_ntl = 0;
    tq[1] = now_ms();
    collect(c);
    {   int nb = blk2_add_ranges();                       /* (0.2.85, HERO_CRASH_0812) the modules loaded since the first save: swept from here */
        if (nb) LOG("r1: RING rebase: %d blocks of window 2 (modules loaded after the first save) added to the sweep (SSBU_RB_BLK2)\n", nb); }
    tq[2] = now_ms();
    size_t nwin = g_rg_n1 + g_rg_n2, copied = 0, dropped = 0, freed = 0;
    uint8_t *in = calloc(nwin, 1);
    static Extra nx[8192]; int nnx = 0;
    for (int i = 0; i < g_nr; i++) {
        Rng *r = &g_r[i];
        for (size_t p = 0; p < r->n / PG; p++) {
            uint8_t *a = r->a + p * PG, *cm; size_t pi;
            uint8_t *sh = in_shadow(a, &cm, &pi);
            if (sh) {
                int w2 = cm == g_sh2c;
                if (w2 ? g_ns2[pi] : g_ns1[pi]) continue;                    /* not simulation (a host stack) */
                in[w2 ? g_rg_n1 + pi : pi] = 1;
                if (!(lazy && shcow_on()) && !sh_commit(sh, cm, pi)) {      /* (round 10, SSBU_RB_SHCOW: committed at the first write, lb_take) */ cp_clear(); free(in); g_rg_nomem = 2; unpark(); LOG("r1: RING rebase: commit of the shadow FAILED (out of memory): no rollback ring for the rest of this session\n"); return 0; }
                if (lazy) lb_add(a, r->xrw); else cp_add(sh, a); copied++;      /* (0.2.11) pending (the lazy base) / compared and copied below */
                if (!w2) g_dc[pi] = 0;
            } else if (nnx < 8192) {
                if (nnx && nx[nnx - 1].a + nx[nnx - 1].n == a) nx[nnx - 1].n += PG;
                else { nx[nnx].a = a; nx[nnx].n = PG; nx[nnx].b = NULL; nnx++; }
            }
        }
    }
    tq[3] = now_ms();
    long long wrote = 0;
#ifndef _WIN32
    ls_rebase();                                          /* (the hold on the pages comes first: it serves the lazy base too) */
#endif
    if (lazy) { if (g_ncj) cp_run_big(); lb_start(frame, t1); wrote = -1; }      /* (0.2.11) the lazy base: the copy threads bring the shadow up to date behind the game */
    else {   /* (0.2.11) the rebase was a copy of every page (~1.9 GB) by main alone: 0.7-1.3 s at the first frame of each match after the
         * first one. The shadow already holds the previous base: only the pages that differ are written, by main + the helpers. */
        for (int k = 0; k < 9; k++) g_cp_wrote[k] = 0;
        g_cp_cond = 1; cp_run_big(); g_cp_cond = 0;
        for (int k = 0; k < 9; k++) wrote += g_cp_wrote[k];
    }
    tq[4] = now_ms();
    /* (0.2.11) the pool buffers given back and the shadow pages of pages no longer committed dropped: only the 8-byte words of the
     * maps that hold something are looked at (it went through every one of the ~18 M page ids), and the drops go by runs */
    for (size_t w = 0; w < nwin / 2; w++) {
        if (!(w & 8191) && !tbl_piece_on((uint64_t *)g_rg_idx + w)) { w += 8191; continue; }      /* (round 20) SSBU_RB_TBL_LAZY: a piece never touched is all RG_FLAT */
        if (!((uint64_t *)g_rg_idx)[w]) continue;
        for (size_t id = w * 2; id < w * 2 + 2; id++) if (g_rg_idx[id] != RG_FLAT) { if (g_rg_idx[id] >= 2) freed++; rg_pool_put(g_rg_idx[id]); g_rg_idx[id] = RG_FLAT; }
    }
    for (size_t id = nwin & ~(size_t)1; id < nwin; id++) if (g_rg_idx[id] != RG_FLAT) { if (g_rg_idx[id] >= 2) freed++; rg_pool_put(g_rg_idx[id]); g_rg_idx[id] = RG_FLAT; }
    for (int w2 = 0; w2 < 2; w2++) {
        uint8_t *cm = w2 ? g_sh2c : g_sh1c, *shb = w2 ? g_sh2 : g_sh1; size_t np = w2 ? g_rg_n2 : g_rg_n1, off = w2 ? g_rg_n1 : 0;
        size_t run0 = 0, runn = 0;
        for (size_t pi = 0; pi < np; ) {
            if (!(pi & 7) && pi + 8 <= np && !*(uint64_t *)(cm + pi)) { pi += 8; continue; }
            if (cm[pi] && !in[off + pi]) {
                if (runn && run0 + runn == pi) runn++;
                else { if (runn) VirtualFree(shb + run0 * PG, runn * PG, MEM_DECOMMIT); run0 = pi; runn = 1; }
                cm[pi] = 0; dropped++;
            }
            pi++;
        }
        if (runn) VirtualFree(shb + run0 * PG, runn * PG, MEM_DECOMMIT);
    }
    free(in);
    tq[5] = now_ms();
    {   /* the extras again */
        size_t npg = 0; for (int i = 0; i < nnx; i++) npg += nx[i].n / PG;
        size_t tot = nwin + npg;
        for (size_t e = 0; e < g_rg_nx; e++) rg_pool_put(g_rg_idx[nwin + e]);
        static size_t s_idx_cap;                          /* (0.2.11) the tables reused when big enough (made again and copied, ~90 MB, every time) */
        uint32_t *nidx; uint8_t *ntouch;
        if (s_idx_cap >= tot) { nidx = g_rg_idx; ntouch = g_rg_touch; for (size_t e2 = nwin; e2 < tot; e2++) nidx[e2] = RG_FLAT; tbl_zero(ntouch, tot); }      /* (round 20) tbl_zero: memset, or with SSBU_RB_TBL_LAZY the touched pieces decommitted */
        else { nidx = tbl_alloc((tot + 65536) * 4); ntouch = tbl_alloc(tot + 65536); }
        uint8_t **nxa = malloc((npg + 1) * sizeof *nxa), **nxb = malloc((npg + 1) * sizeof *nxb);
        if (!nidx || !ntouch || !nxa || !nxb) { LOG("r1: RING rebase: allocation FAILED (out of memory): no rollback ring for the rest of this session\n"); g_rg_nomem = 2; unpark(); return 0; }
        if (nidx != g_rg_idx) { tbl_copy(nidx, g_rg_idx, nwin * 4); tbl_free(g_rg_idx); tbl_free(g_rg_touch); s_idx_cap = tot + 65536; }
        free(g_rg_xa); free(g_rg_xb);
        for (int i = 0; i < g_nx; i++) free(g_x[i].b);
        g_rg_idx = nidx; g_rg_touch = ntouch; g_rg_xa = nxa; g_rg_xb = nxb;
        if (g_bu && !bu_tables(tot)) { LOG("r1: RING rebase: no memory for the blocks' table: no rollback ring for the rest of this session\n"); g_rg_nomem = 2; unpark(); return 0; }
        g_nx = nnx; g_xbytes = 0; size_t e = 0;
        for (int i = 0; i < nnx; i++) {
            g_x[i] = nx[i]; g_x[i].b = malloc(g_x[i].n);
            if (!g_x[i].b) { g_nx = i; g_rg_nx = e; g_rg_nomem = 2; unpark(); LOG("r1: RING rebase: allocation of an extra FAILED (out of memory): no rollback ring for the rest of this session\n"); return 0; }
            memcpy(g_x[i].b, g_x[i].a, g_x[i].n); g_xbytes += g_x[i].n;
            for (size_t o = 0; o < g_x[i].n; o += PG) { g_rg_xa[e] = g_x[i].a + o; g_rg_xb[e] = g_x[i].b + o; e++; }
        }
        g_rg_nx = npg;
    }
    double t2 = now_ms();
    RgSlot *s = &g_rg[0]; g_rg_head = 0; g_rg_count = 1;
    s->frame = frame; s->nent = 0; s->pages = 0; s->xpages = 0; g_rg_ln_last = frame;      /* (round 10) a new base: line loads relative to it */
    fibers_save();
    nvn_r1_cb_save();
    rg_meta_capture(s, c);
#ifdef _WIN32                                       /* (macOS: done above) */
    ls_rebase();                                          /* R4: the windows read-only again, the learned set emptied */
#endif
    unpark();
    g_rg_caps++;
    LOG("r1: RING rebase: base state (frame %lld) made again in %.1f ms (hold %.1f, copy %.1f): %zu window pages compared with the shadow (%.1f MB), %lld differed and were copied (%.1f MB; main + %d helpers), %zu pool buffers freed, %zu shadow pages of pages not committed now dropped; extras %d ranges %.1f MB (%zu pages); %d modules got the mark maps\n",
        frame, now_ms() - t0, t1 - t0, t2 - t1, copied, copied * (double)PG / 1048576.0, wrote, wrote * (double)PG / 1048576.0, g_ncp_big, freed, dropped, g_nx, g_xbytes / 1048576.0, g_rg_nx, nmod);
    LOG("r1: RING rebase parts (ms): modules %.1f, sweep %.1f, collect %.1f, page list %.1f, copy / lazy start %.1f, shadow drop %.1f, extras + maps %.1f, threads + fibers + meta %.1f\n",
        tq[0] - t1, tq[1] - tq[0], tq[2] - tq[1], tq[3] - tq[2], tq[4] - tq[3], tq[5] - tq[4], t2 - tq[5], now_ms() - t2);
    return 1;
}
/* (M121) the rebase's work that does not need the GO! frame, done at the entrance hold (rb_rollback.c rbg_entrance) with the threads
 * held: the ring's pool buffers of the last match given back, and the shadow pages of pages not committed now dropped (the rebase's
 * "shadow drop", 13-35 ms, mostly VirtualFree of ~25k pages). The rebase at GO! runs the same two loops again and finds (almost)
 * nothing left: a page committed again between the hold and GO! gets its shadow page back there (sh_commit) and the lazy base
 * copies it whole, as for any new page. SSBU_GO_HOLD_PREBASE=0: not done (the rebase does it all at GO!, as 0.2.86). */
int r1_ring_prebase(Ctx *c) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_GO_HOLD_PREBASE"); on = !(e && e[0] == '0'); }
    if (!on || g_rg_nomem == 2 || !g_rg_ready) return 0;
    double t0 = now_ms();
    r1_ring_let_go();
    r1_ring_release();
    if (lb_wanted()) lb_drain();                          /* (the last match's lazy pass: done before its shadow pages are touched) */
    if (!ra_hold_quiet(200)) { LOG("r1: RING prebase: no quiet moment within 200 ms: left to the rebase at GO!\n"); return 0; }
    double t1 = now_ms(), tq[3];
    hs_exclude_all();
    collect(c);
    tq[0] = now_ms();
    size_t nwin = g_rg_n1 + g_rg_n2, freed = 0, dropped = 0, listed = 0;
    uint8_t *in = calloc(nwin, 1);
    if (!in) { unpark(); return 0; }
    for (int i = 0; i < g_nr; i++) {
        Rng *r = &g_r[i];
        for (size_t p = 0; p < r->n / PG; p++) {
            uint8_t *a = r->a + p * PG, *cm; size_t pi;
            if (!in_shadow(a, &cm, &pi)) continue;
            int w2 = cm == g_sh2c;
            if (w2 ? g_ns2[pi] : g_ns1[pi]) continue;
            in[w2 ? g_rg_n1 + pi : pi] = 1; listed++;
        }
    }
    tq[1] = now_ms();
    for (size_t w = 0; w < nwin / 2; w++) {              /* (as r1_ring_rebase) */
        if (!(w & 8191) && !tbl_piece_on((uint64_t *)g_rg_idx + w)) { w += 8191; continue; }      /* (round 20) SSBU_RB_TBL_LAZY */
        if (!((uint64_t *)g_rg_idx)[w]) continue;
        for (size_t id = w * 2; id < w * 2 + 2; id++) if (g_rg_idx[id] != RG_FLAT) { if (g_rg_idx[id] >= 2) freed++; rg_pool_put(g_rg_idx[id]); g_rg_idx[id] = RG_FLAT; }
    }
    for (size_t id = nwin & ~(size_t)1; id < nwin; id++) if (g_rg_idx[id] != RG_FLAT) { if (g_rg_idx[id] >= 2) freed++; rg_pool_put(g_rg_idx[id]); g_rg_idx[id] = RG_FLAT; }
    for (int w2 = 0; w2 < 2; w2++) {
        uint8_t *cm = w2 ? g_sh2c : g_sh1c, *shb = w2 ? g_sh2 : g_sh1; size_t np = w2 ? g_rg_n2 : g_rg_n1, off = w2 ? g_rg_n1 : 0;
        size_t run0 = 0, runn = 0;
        for (size_t pi = 0; pi < np; ) {
            if (!(pi & 7) && pi + 8 <= np && !*(uint64_t *)(cm + pi)) { pi += 8; continue; }
            if (cm[pi] && !in[off + pi]) {
                if (runn && run0 + runn == pi) runn++;
                else { if (runn) VirtualFree(shb + run0 * PG, runn * PG, MEM_DECOMMIT); run0 = pi; runn = 1; }
                cm[pi] = 0; dropped++;
            }
            pi++;
        }
        if (runn) VirtualFree(shb + run0 * PG, runn * PG, MEM_DECOMMIT);
    }
    free(in);
    tq[2] = now_ms();
    unpark();
    LOG("r1: RING prebase (entrance hold): %.1f ms (hold %.1f; host stacks + collect %.1f, page list %.1f, shadow drop %.1f): %zu window pages listed, %zu pool buffers freed, %zu shadow pages of pages not committed now dropped\n",
        now_ms() - t0, t1 - t0, tq[0] - t1, tq[1] - tq[0], tq[2] - tq[1], listed, freed, dropped);
    return 1;
}
/* (M121.3, SSBU_GO_HOLD_BASE) the match's base made at the entrance hold (rb_rollback.c rbg_entrance: r1_ring_capture / r1_ring_rebase)
 * and kept as slot 0 until GO!. The signature: what a rebase would pick up that a capture does not (a capture only copies the pages
 * written since the base, listed by the marks / the learned set): the registered module count (g_nlmod: mark maps, fighter DLL
 * extras) and every guest thread's handle and TLS block (collect() lists those as extras). (M124) Also the committed size of every
 * extras range of the ring (g_x: stacks, malloc arena, TLS blocks), by a VirtualQuery walk: a range that grew or shrank between the
 * hold and GO! changes the signature. Cheap: no collect(). Not covered: an extras range that changed without a size change, a block
 * the game commits outside the windows and the extras list, and host writes that mark nothing (file / module loads between the hold
 * and GO!); the capture's marks do not see those. */
/* (M124.3) the parts of the last signature, kept so a mismatch at GO! can say which part changed (r1_ring_holdsig_why) */
#define HS_NX 8192
#define HS_NT 256
static struct { LONG nlmod; int nthr, nx; uint64_t thr, ar_com, catch_rw, dll_rw; uint64_t com[HS_NX]; uint8_t *xa[HS_NX]; uint64_t tp[HS_NT]; HANDLE th[HS_NT]; const char *tn[HS_NT]; } g_hs_at, g_hs_now;
static uint64_t hs_span_rw(uint8_t *a, uint8_t *e) {
    uint64_t bytes = 0;
    while (a < e) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(a, &mbi, sizeof mbi) || !mbi.RegionSize) break;
        uint8_t *re = (uint8_t *)mbi.BaseAddress + mbi.RegionSize; if (re > e) re = e;
        if (mbi.State == MEM_COMMIT && rw(mbi.Protect) && !(mbi.Protect & PAGE_GUARD)) bytes += (uint64_t)(re - a);
        a = re;
    }
    return bytes;
}
static uint64_t hs_parts(void) {
    uint64_t h = 1469598103934665603ull, th_h = 1469598103934665603ull;
#define HS_MIX(x, v) (x = (x ^ (uint64_t)(v)) * 1099511628211ull)
    HS_MIX(h, g_nlmod); g_hs_now.nlmod = g_nlmod;
    Ctx *tc; const char *nm; HANDLE th; int n = 0;
    /* (M124.4) only each guest thread's TLS block (tpidr) is in the signature, not its host handle: collect() adds the TLS block of every
     * thread slot, finished ones too, so a thread that FINISHED between the hold and GO! (its handle given as NULL from then on) leaves
     * the extras a rebase would list as they were (PC, m1244 r3: "guest threads 40 -> 40 (same count, other threads)" every match,
     * the kept base dropped and the GO! frame 121-130 ms). The handles are kept for the log (r1_ring_holdsig_why). */
    for (int i = 0; guest_thread_info(i, &tc, &nm, &th); i++) { HS_MIX(th_h, tc ? tc->tpidr : 0);
        if (n < HS_NT) { g_hs_now.tp[n] = tc ? tc->tpidr : 0; g_hs_now.th[n] = th; g_hs_now.tn[n] = nm; } n++; }
    HS_MIX(h, th_h); HS_MIX(h, n); g_hs_now.thr = th_h; g_hs_now.nthr = n;
    HS_MIX(h, g_nx); g_hs_now.nx = g_nx;
    for (int i = 0; i < g_nx; i++) {                    /* (M124) the extras ranges' committed bytes now */
        uint64_t com = 0; uint8_t *a = g_x[i].a, *e = a + g_x[i].n;
        while (a < e) { MEMORY_BASIC_INFORMATION mbi; if (!VirtualQuery(a, &mbi, sizeof mbi) || !mbi.RegionSize) break;
            uint8_t *re = (uint8_t *)mbi.BaseAddress + mbi.RegionSize; if (re > e) re = e;
            if (mbi.State == MEM_COMMIT) com += (uint64_t)(re - a);
            a = re; }
        HS_MIX(h, com);
        if (i < HS_NX) { g_hs_now.com[i] = com; g_hs_now.xa[i] = g_x[i].a; }
    }
    uint64_t ar_com = ar_committed(); HS_MIX(h, ar_com); g_hs_now.ar_com = ar_com;
    uint64_t catch_rw = 0;
    if (g_catch_addr && !getenv("SSBU_R1_NO_CATCH")) {
        size_t cn = 8192 * 16; const char *e = getenv("SSBU_R1_TEST_CATCH_KB");
        if (e && atoi(e) > 0 && (size_t)atoi(e) * 1024 < cn) cn = (size_t)atoi(e) * 1024;
        catch_rw = hs_span_rw((uint8_t *)(uintptr_t)g_catch_addr, (uint8_t *)(uintptr_t)g_catch_addr + cn);
    }
    HS_MIX(h, catch_rw); g_hs_now.catch_rw = catch_rw;
    uint64_t dll_rw = 0;
    if (!getenv("SSBU_R1_NO_DLLS")) {
        AcquireSRWLockShared(&g_lmod_lock);
        for (LONG k = 0; k < g_nlmod; k++) {
            if (!g_lmod_f[k]) continue;
            uint8_t *b = (uint8_t *)g_lmod[k];
#ifdef _WIN32
            IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
            IMAGE_SECTION_HEADER *sh = IMAGE_FIRST_SECTION(nt);
            for (int si = 0; si < nt->FileHeader.NumberOfSections; si++)
                if (sh[si].Characteristics & IMAGE_SCN_MEM_WRITE) {
                    size_t sn = (sh[si].Misc.VirtualSize + PG - 1) & ~(size_t)(PG - 1);
                    dll_rw += hs_span_rw(b + sh[si].VirtualAddress, b + sh[si].VirtualAddress + sn);
                }
#endif
        }
        ReleaseSRWLockShared(&g_lmod_lock);
    }
    HS_MIX(h, dll_rw); g_hs_now.dll_rw = dll_rw;
#undef HS_MIX
    return h;
}
uint64_t r1_ring_holdsig(void) { uint64_t h = hs_parts(); g_hs_at = g_hs_now; return h; }      /* at the hold: the parts kept */
uint64_t r1_ring_holdsig_now(void) { return hs_parts(); }                                          /* at GO!: compared, the hold's parts kept */
/* (M124.3) after r1_ring_holdsig_now gave another value: which parts differ from the hold's, in words */
void r1_ring_holdsig_why(char *b, size_t n) {
    int o = 0; b[0] = 0;
#define HW(...) do { if (o < (int)n - 1) o += snprintf(b + o, n - (size_t)o, __VA_ARGS__); } while (0)
    if (g_hs_now.nlmod != g_hs_at.nlmod) HW("modules %ld -> %ld; ", (long)g_hs_at.nlmod, (long)g_hs_now.nlmod);
    if (g_hs_now.nthr != g_hs_at.nthr || g_hs_now.thr != g_hs_at.thr) { HW("guest threads %d -> %d%s; ", g_hs_at.nthr, g_hs_now.nthr, g_hs_now.nthr == g_hs_at.nthr ? " (same count, other TLS blocks)" : "");
        int k = 0, m = g_hs_now.nthr < g_hs_at.nthr ? g_hs_now.nthr : g_hs_at.nthr; if (m > HS_NT) m = HS_NT;      /* (M124.4) which slots */
        for (int i = 0; i < m; i++) if (g_hs_now.tp[i] != g_hs_at.tp[i]) { if (k < 4) HW("thread %d %s: TLS %llx -> %llx; ", i, g_hs_now.tn[i] ? g_hs_now.tn[i] : "?", (unsigned long long)g_hs_at.tp[i], (unsigned long long)g_hs_now.tp[i]); k++; }
        if (k > 4) HW("%d more threads changed; ", k - 4); }
    {   int m = g_hs_now.nthr < g_hs_at.nthr ? g_hs_now.nthr : g_hs_at.nthr, k = 0; if (m > HS_NT) m = HS_NT;      /* (M124.4, log only) threads that finished or started since the hold */
        for (int i = 0; i < m; i++) if ((g_hs_now.th[i] != NULL) != (g_hs_at.th[i] != NULL) && k++ < 4) HW("(thread %d %s %s since the hold); ", i, g_hs_now.tn[i] ? g_hs_now.tn[i] : "?", g_hs_now.th[i] ? "started" : "finished"); }
    if (g_hs_now.nx != g_hs_at.nx) HW("extras ranges %d -> %d; ", g_hs_at.nx, g_hs_now.nx);
    else { int k = 0, m = g_hs_now.nx < HS_NX ? g_hs_now.nx : HS_NX;
        for (int i = 0; i < m; i++) if (g_hs_now.com[i] != g_hs_at.com[i] || g_hs_now.xa[i] != g_hs_at.xa[i]) {
            if (k < 4) HW("extras range %d at %p: committed %llu -> %llu KB; ", i, (void *)g_hs_now.xa[i], (unsigned long long)(g_hs_at.com[i] >> 10), (unsigned long long)(g_hs_now.com[i] >> 10));
            k++; }
        if (k > 4) HW("%d more extras ranges changed; ", k - 4); }
    if (g_hs_now.ar_com != g_hs_at.ar_com) HW("malloc arena committed %llu -> %llu KB; ", (unsigned long long)(g_hs_at.ar_com >> 10), (unsigned long long)(g_hs_now.ar_com >> 10));
    if (g_hs_now.catch_rw != g_hs_at.catch_rw) HW("catch table RW %llu -> %llu KB; ", (unsigned long long)(g_hs_at.catch_rw >> 10), (unsigned long long)(g_hs_now.catch_rw >> 10));
    if (g_hs_now.dll_rw != g_hs_at.dll_rw) HW("fighter DLLs RW %llu -> %llu KB; ", (unsigned long long)(g_hs_at.dll_rw >> 10), (unsigned long long)(g_hs_now.dll_rw >> 10));
    if (!o) HW(g_hs_now.nx > HS_NX ? "no part differs among the first %d extras ranges (a change past them?)" : "no part differs (a hash collision?)", HS_NX);
#undef HW
}
/* GO!: a normal capture of the pages written since the hold's base, then every older slot dropped: this capture's slot is the oldest
 * = the base (a load of its frame undoes only the NEWER slots' logs, r1_ring_load_i; its own log holds older values that nothing
 * reads again, given back to the pool when the slot is dropped). 1 = done; 0 = not made (the caller does the rebase). */
int r1_ring_holdbase_go(long long frame, Ctx *c) {
    if (!g_rg_ready || g_rg_nomem || g_rg_count < 1) return 0;
    double t0 = now_ms();
    if (!r1_ring_capture(frame, c)) return 0;
    while (g_rg_count > 1) { rg_slot_drop(rg_slot(0), 1); g_rg_head = (g_rg_head + 1) % g_rg_cap; g_rg_count--; }
    g_rg_ln_last = frame;
    LOG("r1: RING base at GO! (frame %lld): one capture on the base kept from the entrance hold, %.1f ms, %zu pages + %zu extras pages; the older slot dropped\n",
        frame, now_ms() - t0, rg_slot(0)->pages, rg_slot(0)->xpages);
    return 1;
}
/* (R3 hs13: tl4 / nmr / le3a / lg2a / lh4, c00000ff in ntdll's unwinder at a lua2cpp L2CExceptionShutdown throw, about 1 loop
 * run in 5 at the same frame) nnunwind.c's catch table g_catch maps a guest frame (CFA) to a host jmp_buf ON A HOST STACK.
 * The table is state (an extra, rolled back with the rest), but only SOME host stacks go back with it: those of the fibers
 * that were switched away at the capture and are copied back by fibers_restore_all. Every other host stack (the threads,
 * the fibers running now, a fiber that got a new host fiber since) keeps its present frames, while the table got the
 * entries of the capture: a coroutine whose entry frame was registered on its new host fiber found, after a load, the older
 * entry of the same guest frame pointing into its previous host fiber, and longjmp'ed across stacks (proved by the
 * nnunwind.c check: "CROSS-STACK longjmp", lh4a / lh4b). Now, after a load: the restored table keeps only the entries whose
 * jmp_buf lies on a host stack that was copied back; the present entries of every other stack are put back.
 * SSBU_R1_CATCHFIX=0: the old way (test). */
typedef struct { uint64_t cfa; uint64_t jb; } RgCatch;
static int g_rgc_fix = -1, g_rgc_fast = -1, g_rgc_now_n; static long long g_rgc_kept, g_rgc_dropped, g_rgc_loads_changed;
static RgCatch g_rgc_now[8192];
static int rgc_fast_on(void) {
    if (g_rgc_fast < 0) { cpu_simd_probe(); const char *e = getenv("SSBU_RB_FASTCATCH"); g_rgc_fast = !(e && e[0] == '0'); }
#ifdef __APPLE__
    return g_rgc_fast;
#else
    return g_rgc_fast && g_cpu_avx2;
#endif
}
/* (perf-neon 10/12) SSBU_RB_FASTCATCH (default 1 on AVX2, =0: full 128 KB memcpy + 2x8192 scalar scans):
 * collects only live catch entries (typically ~10 of 8192) via AVX2 testz without dirtying 128 KB of L2 cache. */
#ifdef __APPLE__
#define RGC_AVX2
#define RGC_NONE(p) (!((p)[0].cfa | (p)[0].jb | (p)[1].cfa | (p)[1].jb))
#else
#define RGC_AVX2 __attribute__((target("avx2")))
#define RGC_NONE(p) ({ __m256i v_ = _mm256_loadu_si256((const __m256i *)(p)); _mm256_testz_si256(v_, v_); })
#endif
RGC_AVX2 static int rgc_before_avx2(const RgCatch *src) {
    int n = 0;
    for (int i = 0; i < 8192; i += 2) {
        if (RGC_NONE(src + i)) continue;
        if (src[i].cfa > 1) g_rgc_now[n++] = src[i];
        if (src[i + 1].cfa > 1) g_rgc_now[n++] = src[i + 1];
    }
    return n;
}
static void rgc_before(void) {                          /* threads held, before the load copies: the table as it is now */
    if (g_rgc_fix < 0) { const char *e = getenv("SSBU_R1_CATCHFIX"); g_rgc_fix = !(e && e[0] == '0'); }
    if (!g_rgc_fix || !g_catch_addr) return;
    if (rgc_fast_on()) { g_rgc_now_n = rgc_before_avx2((const RgCatch *)(uintptr_t)g_catch_addr); return; }
    memcpy(g_rgc_now, (void *)(uintptr_t)g_catch_addr, sizeof g_rgc_now);
}
void nnunwind_catch_reinsert(uint64_t cfa, uint64_t jb); void nnunwind_catch_free(unsigned i);   /* nnunwind.c (hs15: its hash and probing) */
/* (hs15) after a load: the host fiber stacks still in use (some guest fiber's host fiber, a thread's current fiber, a stack a
 * thread's stack pointer is on); a catch record on any other host fiber stack ever made is dead (the coroutine there was made
 * again on a new host fiber, or the fiber exists only in states thrown away): dropped instead of kept for ever. These dead
 * records piled up at the same CFA (h15e0: 25 of one frame) and, with the old hash, overwrote live ones (pp3h). */
static uint64_t g_rgc_live[2048]; static int g_rgc_nlive; static long long g_rgc_dead;
static void rgc_live_cb(uint64_t key, Ctx *c, uint64_t stack, uint64_t size, void *fiber) {
    (void)key; (void)c; (void)stack; (void)size;
    if (fiber && g_rgc_nlive < 2048) g_rgc_live[g_rgc_nlive++] = *(uint64_t *)((uint8_t *)fiber + 0x20);
}
static int rgc_dead(uint64_t jb) {                     /* jb on a host fiber stack that nothing uses now */
    size_t i; for (i = 0; i < g_nbf; i++) if (jb >= g_bf_lo[i] && jb < g_bf_hi[i]) break;
    if (i == g_nbf) return 0;                           /* not a fiber stack made by os_threads.c (a thread's own stack): kept */
    uint64_t lo = g_bf_lo[i], hi = g_bf_hi[i];
    for (int k = 0; k < g_rgc_nlive; k++) if (g_rgc_live[k] == lo) return 0;
    for (int k = 0; k < g_nlive; k++) if (g_live_rsp[k] >= lo && g_live_rsp[k] < hi) return 0;     /* (live_rsps of fibers_restore_all: a thread is on it) */
    return 1;
}
RGC_AVX2 static void rgc_after_avx2(RgCatch *t, int deadfix, long long *dropped_out, long long *kept_out) {
    long long dropped = 0, kept = 0;
    for (int i = 0; i < 8192; i += 2) {
        if (RGC_NONE(t + i)) continue;
        if (t[i].cfa > 1 && !rest_stack(t[i].jb)) { nnunwind_catch_free((unsigned)i); dropped++; }
        if (t[i + 1].cfa > 1 && !rest_stack(t[i + 1].jb)) { nnunwind_catch_free((unsigned)(i + 1)); dropped++; }
    }
    for (int k = 0; k < g_rgc_now_n; k++) {
        if (!g_rgc_now[k].jb || rest_stack(g_rgc_now[k].jb)) continue;
        if (deadfix && rgc_dead(g_rgc_now[k].jb)) { g_rgc_dead++; continue; }
        nnunwind_catch_reinsert(g_rgc_now[k].cfa, g_rgc_now[k].jb); kept++;
    }
    *dropped_out = dropped; *kept_out = kept;
}
TT_DEFV(rgc_after, (void), (), 15)
static void rgc_after_tt(void) {                           /* after the copies and fibers_restore_all (g_rest_lo / g_rest_hi: the stacks copied back) */
    if (!g_rgc_fix || !g_catch_addr) return;
    RgCatch *t = (RgCatch *)(uintptr_t)g_catch_addr; long long dropped = 0, kept = 0;
    static int deadfix = -1; if (deadfix < 0) { const char *e = getenv("SSBU_R1_CATCHDEAD"); deadfix = !(e && e[0] == '0'); }
    if (deadfix) { g_rgc_nlive = 0; os_r1_fibers(rgc_live_cb); AcquireSRWLockShared(&g_bf_lock); }
    static int tr = -1; if (tr < 0) tr = getenv("SSBU_UNWIND_TRACE") != NULL;
    if (tr) { void nnunwind_trace_note(const char *what, uint64_t cfa, uint64_t jb);
              int lim = rgc_fast_on() ? g_rgc_now_n : 8192;
              for (int i = 0; i < 8192; i++) if (t[i].cfa > 1) nnunwind_trace_note(rest_stack(t[i].jb) ? "load: restored record kept (its stack copied back)" : "load: restored record dropped", t[i].cfa, t[i].jb);
              for (int k = 0; k < lim; k++) if (g_rgc_now[k].cfa > 1) nnunwind_trace_note(rest_stack(g_rgc_now[k].jb) ? "load: present record not kept (its stack copied back)" : deadfix && rgc_dead(g_rgc_now[k].jb) ? "load: present record dead" : "load: present record kept", g_rgc_now[k].cfa, g_rgc_now[k].jb); }
    if (rgc_fast_on()) {
        rgc_after_avx2(t, deadfix, &dropped, &kept);
    } else {
        for (int i = 0; i < 8192; i++) if (t[i].cfa > 1 && !rest_stack(t[i].jb)) { nnunwind_catch_free((unsigned)i); dropped++; }
        for (int k = 0; k < 8192; k++) {                    /* nnunwind.c catch_put, without its lock (every guest thread is held) */
            if (g_rgc_now[k].cfa <= 1 || !g_rgc_now[k].jb || rest_stack(g_rgc_now[k].jb)) continue;
            if (deadfix && rgc_dead(g_rgc_now[k].jb)) { g_rgc_dead++; continue; }
            nnunwind_catch_reinsert(g_rgc_now[k].cfa, g_rgc_now[k].jb); kept++;     /* (the records are per host stack: nnunwind.c catch_here) */
        }
    }
    if (deadfix) ReleaseSRWLockShared(&g_bf_lock);
    g_rgc_dropped += dropped; g_rgc_kept += kept; if (dropped || kept) g_rgc_loads_changed++;
}
static long long g_rg_fibrefused, g_rg_fibforced; static int g_rg_fibstreak;      /* (rb-8ms 13/11, D2) SSBU_RB_FIBREFUSE */
/* (0.2.78, field crash of 0.2.77: render dispatch reads null+0x10 in f_7103816730 ~20 s after "N fibers cannot be put back whole, refused 3
 * times in a row: loaded anyway"; the fiber had been RUNNING at that save, in mutex::unlock, and
 * was not any more: such a fiber never comes back to that place, so refusing the same state again cannot help, and loading it
 * anyway leaves its job half done in the loaded memory.)
 * SSBU_RB_FIBRUN_FORCE (default 0; =1: as 0.2.77, loaded anyway after 3 refusals in a row; with SSBU_RB_FIBRUN=0 also as 0.2.77):
 * a load refused for its fibers looks, while the threads are still held, for an OLDER state in the ring whose fibers can all be put
 * back now (the same check). If there is one, the pending wrong guess is moved back to the frame after it (rb_rollback.c): the next
 * tick loads that state and runs a few frames more again. Both games stay in sync: those frames' pads are all known and were the
 * same (the wrong guess was later), so running them again gives the same frames, as in any rollback. Otherwise the state is refused
 * again at the next ticks, up to SSBU_RB_FIBRUN_TRIES refusals in a row (default 10); then (no state can be put back whole, no older
 * one either) it is loaded anyway as before (logged, counted): the only other way out the code has is not rolling back at all
 * ("NOT rolled back (desync)"), which would leave the two games apart for the rest of the match.
 * SSBU_RB_TEST_FIBREFUSE=<n>[,<mode>] (TEST ONLY): every n-th load that gets to the fiber check is refused as if one of its fibers could
 * not be put back, and so is every later load of that same state until a load goes through; mode 1 (default): only that state (an
 * older one can be taken), mode 2: every state (the refusals go on to the limit). */
static long long g_rg_fib_alt = -1;                    /* older state found for the load refused now (rb_rollback.c moves the wrong guess back to it) */
static long long g_fibrun_alt, g_fibrun_final, g_fibrun_logn;
static int fibrun_new(void) { static int f = -1; if (f < 0) { const char *e = getenv("SSBU_RB_FIBRUN_FORCE"); f = !(e && e[0] == '1'); } return f && fibrun_on(); }
static int fibrun_tries(void) { static int t = -1; if (t < 0) { const char *e = getenv("SSBU_RB_FIBRUN_TRIES"); t = e ? atoi(e) : 10; if (t < 1) t = 1; } return t; }
static int g_frt_n = -1, g_frt_mode; static long long g_frt_cnt, g_frt_f = -1, g_frt_eps;
static int fibrt_bad(long long frame, int older) {      /* (TEST ONLY) SSBU_RB_TEST_FIBREFUSE */
    if (g_frt_n < 0) { const char *e = getenv("SSBU_RB_TEST_FIBREFUSE"); g_frt_n = 0; g_frt_mode = 1; if (e && *e) sscanf(e, "%d,%d", &g_frt_n, &g_frt_mode); if (g_frt_n < 0) g_frt_n = 0; }
    if (!g_frt_n) return 0;
    if (!older && g_frt_f < 0 && ++g_frt_cnt % g_frt_n == 0) { g_frt_f = frame; g_frt_eps++;
        LOG("r1: FIBRUN TEST: the load of frame %lld is refused as if a fiber could not be put back (case %lld, mode %d)\n", frame, g_frt_eps, g_frt_mode); }
    if (g_frt_f < 0) return 0;
    return g_frt_mode == 2 || frame == g_frt_f;
}
/* (0.2.78) a load of slot si refused for bad fibers (threads still held): 0 = load it anyway (refused too many times), else bad */
static int fibrun_refuse(int si, long long frame, int k, int bad) {
    int lim = fibrun_tries();
    g_fibrun_quiet = 1;                                   /* the newest older state whose fibers can all be put back now */
    for (int s = si - 1; s >= 0; s--) { RgSlot *o = rg_slot(s); if (fibers_precheck(o->fib, o->nfib) + fibrt_bad(o->frame, 1) == 0) { g_rg_fib_alt = o->frame; break; } }
    g_fibrun_quiet = 0;
    if (g_rg_fib_alt < 0 && g_rg_fibstreak >= lim) {      /* (bounded: each older state taken is older than the one before, the ring is finite) */
        g_fibrun_final++; LOG("r1: FIBRUN: RING load of frame %lld (k %d): %d fibers still cannot be put back whole after %d refusals in a row, and no older state can: loaded anyway (%lld so far)\n", frame, k, bad, g_rg_fibstreak, g_fibrun_final);
        return 0;
    }
    if (g_rg_fib_alt >= 0) g_fibrun_alt++;
    if (g_fibrun_logn++ < 20) {
        if (g_rg_fib_alt >= 0) LOG("r1: FIBRUN: RING load of frame %lld (k %d): %d fibers cannot be put back whole (refusal %d in a row); the older state of frame %lld can: the rollback goes back to it at the next tick\n", frame, k, bad, g_rg_fibstreak + 1, g_rg_fib_alt);
        else LOG("r1: FIBRUN: RING load of frame %lld (k %d): %d fibers cannot be put back whole (refusal %d in a row, at most %d), no older state in the ring can: tried again next tick\n", frame, k, bad, g_rg_fibstreak + 1, lim);
    }
    return bad;
}
static long long g_rg_refused;                        /* (R3 pub1) loads refused: a thread still running after the hold */
static int g_rg_refuse_run_max;                       /* (0.2.85) the longest run of refusals in a row (g_rg_refuse_run, r1_state.c: now); a load that goes through ends a run */
static long long g_rg_forced_n, g_rg_forced_running;  /* (0.2.85, SSBU_RB_REFUSE_MAX) loads forced after the limit; of them with a thread still running after 500 ms */
static long long g_rg_refuse_hist[4];                 /* (0.2.85) runs of refusals that ended: 1, 2, 3-4, 5 and more */
static int g_rg_runfix = -1;                          /* SSBU_R1_RUNFIX (below) */
static int rg_runfix(void) { if (g_rg_runfix < 0) { const char *e = getenv("SSBU_R1_RUNFIX"); g_rg_runfix = !(e && e[0] == '0'); } return g_rg_runfix; }
static long long g_rg_rezero;                         /* (Arena) pages decommitted at the loaded frame, committed since: zeroed by the load */
static long long g_rg_ldpg, g_rg_recommit, g_rg_rewake, g_rg_cvwake;           /* (R3 net3) pages to load, all loads (the written ones: g_cp_wrote); pages committed again by a load */
/* (Battle Arena squad, run csh2, 2026-11-10: main waited > 5 min in the game's release of a weapon's resource handle, 0x7103737a10
 * polling its job; ResLoadingThread / ResInflateThread asleep at their events, last woken 43 s before, at the last change of fighter)
 * The resource service (*(0x7105331f28)) keeps its threads' hand-shake in guest memory: + 0xe0 = 2 "the loader is awake" (written by
 * ResUpdateThread before it signals the loader's event [[svc + 8]], and by the loader itself when it wakes; 3 when it goes idle;
 * the loader waits only if it reads + 0xe0 != 2, ResUpdateThread signals only if + 0xe0 != 2), + 0xe4 the update thread's count
 * to that signal (4 = signalled, 0 = the loader took the queues), + 0x248 = 1 while the inflater works (ResUpdateThread's own update
 * is skipped meanwhile), + 0x228 / + 0x22c the inflater's batch. A ring load puts that memory back, the events are host objects and
 * are not: a state saved between "+ 0xe0 = 2, signalled" and the loader's wake-up, loaded after the loader went idle again, says the
 * loader is awake while it sleeps, and NOTHING wakes it again: every file request after that waits for good (as the task workers'
 * wake-ups did, above). After every load: a loader asleep at its idle wait while the loaded state says it is awake or was signalled
 * (+ 0xe0 == 2, or + 0xe4 == 4), and an inflater asleep at its wait while + 0x248 says it works, are woken
 * (an extra wake-up is harmless: the thread finds the queues as they are and goes idle). SSBU_RB_LOADERWAKE=0: off.
 * Seen in run csv1 (match 2, NETSIM 27): the load of frame 1094 gave + 0xe0 3, + 0xe4 4 with the loader asleep on both games; a
 * request queued then waits until the NEXT request (each one sets + 0xe4 = 1), for good if main waits for it first (csh2). */
static long long g_rg_ldwake[2];
static void rg_loader_print(void (*pr)(const char *fmt, ...)) {      /* (in the freeze report: os_threads.c os_wait_print) */
    uint64_t svc = *(volatile uint64_t *)(uintptr_t)GA(0x7105331f28ull);
    if (!svc || (svc >> 32) == 0) return;
    volatile uint8_t *s = (volatile uint8_t *)(uintptr_t)svc;
    uint64_t fs = *(volatile uint64_t *)(s + 0xd0);
    pr("  resource service %llx: loader hand-shake +0xe0 %u, +0xe4 %u, +0xe6 %u, +0xe7 %u; inflater busy +0x248 %u, batch %u of %u; update flag [+0xd0]+0x68 %u; woken after loads %lld / %lld\n",
       (unsigned long long)svc, *(volatile uint32_t *)(s + 0xe0), s[0xe4], s[0xe6], s[0xe7], s[0x248], *(volatile uint32_t *)(s + 0x228), *(volatile uint32_t *)(s + 0x22c),
       fs ? *(volatile uint8_t *)(uintptr_t)(fs + 0x68) : 0, g_rg_ldwake[0], g_rg_ldwake[1]);
}
static void rg_loader_wake(long long frame) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_LOADERWAKE"); on = !(e && e[0] == '0'); }
    if (!on) return;
    uint64_t svc = *(volatile uint64_t *)(uintptr_t)GA(0x7105331f28ull);
    if (!svc || (svc >> 32) == 0) return;
    uint64_t os_r1_event_waiter(uint64_t lr, int *sig); int os_r1_wake_waits_from(uint64_t lr);
    volatile uint8_t *s = (volatile uint8_t *)(uintptr_t)svc;
    int sig = 0; uint32_t e0 = *(volatile uint32_t *)(s + 0xe0); uint8_t e4 = s[0xe4], busy = s[0x248];
    uint32_t bi = *(volatile uint32_t *)(s + 0x228), bn = *(volatile uint32_t *)(s + 0x22c);
    if (os_r1_event_waiter(GA(0x710354314cull), &sig) && !sig && (e0 == 2 || e4 == 4)) {
        int k = os_r1_wake_waits_from(GA(0x710354314cull)); g_rg_ldwake[0]++;
        if (g_rg_ldwake[0] <= 20) LOG("r1: RING load of frame %lld: the resource loader sleeps while the loaded state says it is awake / signalled (+0xe0 %u, +0xe4 %u): woken (%d; %lld so far)\n", frame, e0, e4, k, g_rg_ldwake[0]);
    }
    sig = 0;
    if (os_r1_event_waiter(GA(0x7103544504ull), &sig) && !sig && busy) {      /* (run csv1: + 0x228 / + 0x22c are not a progress: "0 of N" also after the batch is done) */
        int k = os_r1_wake_waits_from(GA(0x7103544504ull)); g_rg_ldwake[1]++;
        if (g_rg_ldwake[1] <= 20) LOG("r1: RING load of frame %lld: the resource inflater sleeps while the loaded state says it works (+0x248 %u, batch %u of %u): woken (%d; %lld so far)\n", frame, busy, bi, bn, k, g_rg_ldwake[1]);
    }
}
void dm_alloc_check(const char *when, long long frame);    /* debug_mode.c */
/* (0.2.40, crash "match start memcpy", r1_ring_load + 0x7c2, 2026-11-06 rc1_0_2) a page of window 1 the load writes that is
 * only reserved now (state MEM_RESERVE, no game decommit of it in the history, g_dc not set): the load's memset / page copy
 * faulted. While a load copies, a write fault on a reserved page of the guest windows commits that page and the copy goes on:
 * the copy writes the page whole, so a fresh commit gives the same value. SSBU_RB_LOADFAULT=0: off (the crash as before). */
/* (rb-8ms, 2026-11-12, run r8_dhb_1_1) g_rg_loading 2 = a CAPTURE copies: a READ fault on a page only reserved (a page in the capture's
 * list that is not committed any more: a decommit the decommit tracking missed; crash in the capture's copy + hash) commits it (zeros:
 * what a fresh commit gives; the game has given that page up, it does not read it) and the copy goes on. */
static LONG CALLBACK rg_load_fault(EXCEPTION_POINTERS *ep) {
    if (!g_rg_loading || ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || ep->ExceptionRecord->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    { ULONG_PTR rw = ep->ExceptionRecord->ExceptionInformation[0];
      if (g_rg_loading == 2 ? rw != 0 : rw > 1) return EXCEPTION_CONTINUE_SEARCH; }      /* (rb-ms) a load reads the page first too: its hash (LOADHASH), LOADSNAP's copy */
    uint8_t *a = (uint8_t *)(uintptr_t)(ep->ExceptionRecord->ExceptionInformation[1] & ~(uintptr_t)(PG - 1));
    int in1 = g_win1 && a >= g_win1 && a < g_win1 + g_wn1, in2 = (uintptr_t)a >= WIN2 && (uintptr_t)a < WIN2 + WN2;
    if (!in1 && !in2) return EXCEPTION_CONTINUE_SEARCH;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(a, &mi, sizeof mi) || mi.State != MEM_RESERVE) return EXCEPTION_CONTINUE_SEARCH;
    if (!VirtualAlloc(a, PG, MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
    if (in1) g_dc[(size_t)(a - g_win1) / PG] = 0;
    InterlockedIncrement64(g_rg_loading == 2 ? &g_rg_capfault : &g_rg_loadfault);
    return EXCEPTION_CONTINUE_EXECUTION;
}
static int rg_fault_on(void) { static int lf = -1; if (lf < 0) { const char *e = getenv("SSBU_RB_LOADFAULT"); lf = !(e && e[0] == '0'); if (lf) AddVectoredExceptionHandler(1, rg_load_fault); } return lf; }
/* (rb-8ms 13/11) the load's page list, ids g_rg_tl[from .. to): each page once, from its value at `frame` (queued with cp_add, or
 * handled here: base value left, decommitted, recommitted, zero). clr: its listing mark cleared now (0: the caller clears it later). */
static int g_rg_sn5;                                     /* (LOADSNAP=5) this load lists the snapshot's slots */
static void r1_pool_map_update(void); static int r1_pool_page(const uint8_t *a); uint8_t *nvn_r1_snap_slot(const uint8_t *page);
void nvn_r1_snap_page(const uint8_t *page); void nvn_r1_snap_fill(uint8_t *slot, const uint8_t *page);
static void rg_load_list(long long frame, size_t from, size_t to, int clr) {
    int pf = rb_pf_on();
    for (size_t n = from; n < to; n++) {
        if (pf && n + 8 < to) {
            uint32_t pid = g_rg_tl[n + 8];
            _mm_prefetch((const char *)&g_rg_idx[pid], _MM_HINT_T0);
            _mm_prefetch((const char *)&g_rg_touch[pid], _MM_HINT_T0);
            if (g_rg_same && pid < g_rg_same_n) _mm_prefetch((const char *)&g_rg_same[pid], _MM_HINT_T0);
        }
        uint32_t id = g_rg_tl[n]; if (clr) g_rg_touch[id] = 0;
        uint8_t *a = rg_addr(id), *src = rg_src(id);
        uint64_t lmk = 0; int lwhy = 0, ldef = 0;         /* (round 10, SSBU_RB_LINES) the lines to write back (0: the whole page; lwhy 1 other writer, 2 no line mark) */
        if (g_rg_full && id < g_rg_n1 + g_rg_n2 && g_rg_lnload && g_ln_mode != 2 && g_ln_defer && src && src != (uint8_t *)1
            && !(g_lb_active && g_rg_idx[id] == RG_FLAT && g_lb_st[id] == LB_PENDING)) ldef = 1;      /* (it reaches cp_add: the copy thread takes its marks) */
        else if (g_rg_full && id < g_rg_n1 + g_rg_n2) {      /* the page holds its value at `frame` after this load: its line marks start again */
            uint64_t m = ln_take(id); uint8_t *rm = id < g_rg_n1 ? g_rm1 + id : g_rm2 + (id - g_rg_n1); int fu = g_rg_full[id] | *rm; g_rg_full[id] = 0; *rm = 0;
            if (g_rg_lnload) { if (fu) lwhy = 1; else if (!m) lwhy = 2; else lmk = m; }
        }
        uint8_t *sn5 = g_rg_sn5 && r1_pool_page(a) ? nvn_r1_snap_slot(a) : NULL;      /* (LOADSNAP=5) listed now, filled by whoever writes the page */

        if (g_lb_active && id < g_rg_n1 + g_rg_n2 && g_rg_idx[id] == RG_FLAT && g_lb_st[id]) {
            /* (0.2.11, the lazy base: the replay agent's detA8 crashes) a page whose value at `frame` is the base's: while it is still
             * PENDING it was not written since the base (it is read-only), so it already holds that value - left as it is. The load
             * used to copy it from the shadow, which a lazy base has not filled yet (pages reported written that were not: the
             * stacks' write watch, ranges marked whole); with a full shadow that copy was harmless. One being taken: waited for. */
            if (g_lb_st[id] == LB_PENDING) { g_lb_kept++; continue; }
            while (g_lb_st[id] == LB_BUSY) YieldProcessor();
        }
        if (src == (uint8_t *)1) {                         /* decommitted then */
            /* (Arena) committed since (by the frames thrown away): zeroed, as a fresh commit; it was left as it was and the game's
             * next commit of it found the old bytes (nu::GraphicsDevice::Update crash). SSBU_RB_DECOMFIX=0: left as it is */
            static int df = -1; if (df < 0) { const char *e = getenv("SSBU_RB_DECOMFIX"); df = !(e && e[0] == '0'); }
            if (df && id < g_rg_n1 && !g_dc[id]) { if (sn5) nvn_r1_snap_fill(sn5, a); memset(a, 0, PG); g_rg_rezero++;
                if (g_rg_rezero <= 10 || g_rg_rezero % 1000 == 0) LOG("r1: RING load of frame %lld: page %p decommitted then, committed since: zeroed (%lld so far)\n", frame, (void *)a, g_rg_rezero); }
            continue;
        }
        /* a page decommitted since (the game freed it) that was committed at `frame`: committed again, also when its value
         * there was all zeros (a fresh commit is zero). (Arena) it was left decommitted for zeros: a fiber stack page
         * freed after the capture, the fiber taken back by the load, its next write deeper on the stack crashed (c0000005) */
        if (id < g_rg_n1 && g_dc[id]) { VirtualAlloc(a, PG, MEM_COMMIT, PAGE_READWRITE); g_dc[id] = 0; g_rg_recommit++; if (!src) continue; }
        if (!src) { if (sn5) nvn_r1_snap_fill(sn5, a); memset(a, 0, PG); } else { cp_add(a, src); if (g_rg_same) cp_set_try(id < g_rg_same_n ? g_rg_same[id] : 0); if (g_rg_sn5) cp_set_snap(sn5);
            if (ldef) { cp_set_lk(); g_ln_defer_n++; } else if (lmk) { cp_set_lmask(lmk); g_ln_pg++; g_ln_lines += __builtin_popcountll(lmk); } else if (g_rg_lnload) { if (lwhy == 1) g_ln_host++; else if (lwhy == 2) g_ln_zero++; else g_ln_whole++; } }
    }
}
/* (perf-neon 10/12) SSBU_RB_SNAPOVL (default 1, =0: serial SNAPHELP then rg_load_list): builds the load copy jobs
 * into a separate buffer g_ldj on main WHILE the copy helpers run SNAPHELP on g_cj, deferring rare zero/recommit pages
 * until after nvn_r1_snap_end() so zero guest memory is written before the snapshot finishes. */
static int g_rb_snapovl = -1;
static int snap_ovl_on(void) { if (g_rb_snapovl < 0) { const char *e = getenv("SSBU_RB_SNAPOVL"); g_rb_snapovl = !(e && e[0] == '0'); } return g_rb_snapovl; }
static CopyJob *g_ldj; static size_t g_nldj, g_ldjcap;
static uint8_t *g_ldj_try; static size_t g_ldj_trycap;
static struct { uint32_t id; uint8_t *src; } *g_ld_post; static size_t g_nld_post, g_ld_post_cap;
static void rg_load_list_prep(size_t from, size_t to) {
    int pf = rb_pf_on();
    g_nldj = 0; g_nld_post = 0;
    size_t want = to - from;
    if (g_ldjcap < want) { size_t nc = want + 4096; CopyJob *p = realloc(g_ldj, nc * sizeof *p); if (p) { g_ldj = p; g_ldjcap = nc; } }
    if (g_rg_same && g_ldj_trycap < g_ldjcap) { uint8_t *p = realloc(g_ldj_try, g_ldjcap); if (p) { g_ldj_try = p; g_ldj_trycap = g_ldjcap; } }
    for (size_t n = from; n < to; n++) {
        if (pf && n + 8 < to) {
            uint32_t pid = g_rg_tl[n + 8];
            _mm_prefetch((const char *)&g_rg_idx[pid], _MM_HINT_T0);
            _mm_prefetch((const char *)&g_rg_touch[pid], _MM_HINT_T0);
            if (g_rg_same && pid < g_rg_same_n) _mm_prefetch((const char *)&g_rg_same[pid], _MM_HINT_T0);
        }
        uint32_t id = g_rg_tl[n]; g_rg_touch[id] = 0;
        uint8_t *a = rg_addr(id), *src = rg_src(id);
        if (g_lb_active && id < g_rg_n1 + g_rg_n2 && g_rg_idx[id] == RG_FLAT && g_lb_st[id]) {
            if (g_lb_st[id] == LB_PENDING) { g_lb_kept++; continue; }
            while (g_lb_st[id] == LB_BUSY) YieldProcessor();
        }
        if (src == (uint8_t *)1 || (id < g_rg_n1 && g_dc[id]) || !src) {
            if (g_nld_post >= g_ld_post_cap) { size_t nc = g_ld_post_cap ? g_ld_post_cap * 2 : 256; void *p = realloc(g_ld_post, nc * sizeof *g_ld_post); if (p) { g_ld_post = p; g_ld_post_cap = nc; } }
            g_ld_post[g_nld_post].id = id; g_ld_post[g_nld_post].src = src; g_nld_post++;
            continue;
        }
        g_ldj[g_nldj].d = a; g_ldj[g_nldj].s = src;
        if (g_rg_same) g_ldj_try[g_nldj] = id < g_rg_same_n ? g_rg_same[id] : 0;
        g_nldj++;
    }
}
static void rg_load_post_run(long long frame) {
    static int df = -1; if (df < 0) { const char *e = getenv("SSBU_RB_DECOMFIX"); df = !(e && e[0] == '0'); }
    for (size_t i = 0; i < g_nld_post; i++) {
        uint32_t id = g_ld_post[i].id; uint8_t *a = rg_addr(id), *src = g_ld_post[i].src;
        if (src == (uint8_t *)1) {
            if (df && id < g_rg_n1 && !g_dc[id]) { memset(a, 0, PG); g_rg_rezero++;
                if (g_rg_rezero <= 10 || g_rg_rezero % 1000 == 0) LOG("r1: RING load of frame %lld: page %p decommitted then, committed since: zeroed (%lld so far)\n", frame, (void *)a, g_rg_rezero); }
            continue;
        }
        if (id < g_rg_n1 && g_dc[id]) { VirtualAlloc(a, PG, MEM_COMMIT, PAGE_READWRITE); g_dc[id] = 0; g_rg_recommit++; if (!src) continue; }
        if (!src) memset(a, 0, PG);
        else { cp_add(a, src); if (g_rg_same) cp_set_try(id < g_rg_same_n ? g_rg_same[id] : 0); }
    }
    g_nld_post = 0;
}
static void rbg_rpause(int bit, int on);                  /* (rb_rollback.c) */
static long long g_rg_ls_n; static double g_rg_ls_ms; static long long g_rg_sn_n; static double g_rg_sn_ms; static long long g_rg_sn_mainpg, g_rg_sn_helppg, g_rg_sn_help2;      /* (LOADSNAP=3) snapshot pages copied by main after the sweep / by the helpers during it */      /* (LOADSNAP) loads that made a snapshot, ms */      /* (LOADSYNC) loads that waited for the render thread, ms */
static long long g_rg_lp_n; static double g_rg_lp_wait;      /* (LOADPIPE) loads piped, ms main waited for the first part after its sweep */
/* (LOADSNAP=2) the snapshot's page copies, part k of main (0) and the helpers (1 .. g_ncp); -1 = all */
static uint8_t *g_rg_sn_d[4096]; static const uint8_t *g_rg_sn_s[4096]; static int g_rg_sn_cnt;
static void rg_snap_part(int k) { int step = k < 0 ? 1 : g_ncp + 1; for (int i = k < 0 ? 0 : k; i < g_rg_sn_cnt; i += step) memcpy(g_rg_sn_d[i], g_rg_sn_s[i], PG); }
uint8_t *nvn_r1_snap_slot(const uint8_t *page);
static int r1_ring_load_i(long long frame, Ctx *c);
/* (round 11, TEST ONLY) SSBU_RB_H1LOAD: the first re-run pass after a load spends ~0.22 ms more than the last one between its safe point
 * and the pad poll (r10_pl: 0.30 against 0.08, and the same with SSBU_RB_TEST_POSTLOAD), and the PMC profile of that part (r9_pmc_tc1,
 * rer1-start) shows MAIN running the model / animation code (f_710368d130, f_71036906b0, f_71036a0550 ...): the preparation list A jobs
 * kicked at H1 of the loaded frame, queued in its state. The task workers stay suspended by H1 (of the real pass just thrown away) through
 * the whole load and are let go only back at H2 (ra_kick2), so POSTLOAD could not let them run, and main helps with the jobs at its join.
 * =1: H1 let go (and the workers' park) at the end of the load; =2: right after the threads' registers and fibers are back (the workers
 * may run while main restores the catch table, command buffers, fonts and wakes: TEST, not proven safe). Default 0 = at H2 as before. */
static int rg_h1load(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_H1LOAD"); v = e ? atoi(e) : 0; } return v; }
static long long g_rg_h1early;
static void rg_workers_go_early(void) {
    if (!g_ra_wh_on) return;
    for (int w = 0; w < g_ra_nwh; w++) for (int i = 0; i < g_nth; i++) if (g_th[i].h == g_ra_wh[w] && g_th[i].held) { g_th[i].held = 0; ResumeThread(g_th[i].h); break; }
    ra_workers_release(); SetEvent(g_ra_wd_ev); g_rg_h1early++;
}
/* (rb-8ms round 12, OPTION) SSBU_RB_LOADWARM=1 (A/B bit 512 of SSBU_RB_AB): the first re-run pass after a load costs ~0.6 ms more
 * than the last one with the same instructions and the same misses (PMC, round 10): its misses go further. The load's helpers write
 * the pages back from the OTHER L3 with non-temporal stores, which takes those lines (the pages the last real passes wrote: the game's
 * hot data) out of main's L3. Here a thread on main's L3 (not main's core) reads every line of the loaded pages right after the copy,
 * while main finishes the load and starts the first re-run pass, so main finds them in its L3. Reads only; the decommit lock is held
 * (exclusive, as the copy holds it) so no page goes away under it; 2 ms at most. */
static int rg_dc_try_excl(void); static void rg_dc_rel_excl(void);      /* r1_state.c */
static HANDLE g_lw_ev; static volatile LONG g_lw_gen; static uint32_t *g_lw_ids; static size_t g_lw_n, g_lw_cap; static int g_lw_on = -1;
static volatile long long g_lw_runs, g_lw_skips, g_lw_pages; static volatile double g_lw_ms;
static DWORD WINAPI lw_thread(LPVOID u) {
    (void)u;
    for (;;) {
        WaitForSingleObject(g_lw_ev, INFINITE);
        LONG gen = g_lw_gen; double t0 = now_ms(); size_t n = 0;
        if (!rg_dc_try_excl()) { g_lw_skips++; continue; }
        volatile uint64_t acc = 0;
        for (; n < g_lw_n && g_lw_gen == gen; n++) {
            uint32_t id = g_lw_ids[n]; if (id < g_rg_n1 && g_dc[id]) continue;
            const uint8_t *a = rg_addr(id); for (size_t o = 0; o < PG; o += 64) acc += *(const volatile uint64_t *)(a + o);
            if ((n & 63) == 63 && now_ms() - t0 > 2.0) break;
        }
        rg_dc_rel_excl(); (void)acc; g_lw_runs++; g_lw_pages += (long long)n; g_lw_ms += now_ms() - t0;
    }
    return 0;
}
static void rg_loadwarm(size_t pages) {
    if (g_lw_on < 0) { const char *e = getenv("SSBU_RB_LOADWARM"); g_lw_on = e ? atoi(e) : 0;
        if (g_lw_on > 0 || (g_rbab & 512)) { g_lw_ev = CreateEventW(NULL, FALSE, FALSE, NULL); HANDLE h = CreateThread(NULL, 0, lw_thread, NULL, 0, NULL);
            if (h && g_rg_cm_same) SetThreadAffinityMask(h, (DWORD_PTR)g_rg_cm_same);
            LOG("r1: RING: SSBU_RB_LOADWARM %d: warm thread on mask %llx\n", g_lw_on, (unsigned long long)g_rg_cm_same); } }
    if (!g_lw_ev || !rb_feat(512, g_lw_on > 0) || !pages) return;
    if (pages > g_lw_cap) { free(g_lw_ids); g_lw_cap = pages + 1024; g_lw_ids = malloc(g_lw_cap * sizeof *g_lw_ids); if (!g_lw_ids) { g_lw_cap = 0; return; } }
    memcpy(g_lw_ids, g_rg_tl, pages * sizeof *g_lw_ids); g_lw_n = pages;
    InterlockedIncrement(&g_lw_gen); SetEvent(g_lw_ev);
}
/* (round 16, DIAGNOSIS) SSBU_RB_LDCLASS=1: the pages of every load counted by class, to size "load fewer pages": a guest stack page
 * entirely below the lowest SP the loaded state has in that stack (main's registers, the held threads' registers, the fibres' saved
 * registers) holds no live data of the loaded frame (AArch64 has no red zone: nothing reads below SP before writing it); a stack with no
 * SP of the loaded state in it counts as live (its owner may be on another stack, e.g. a thread running a fibre); main's own stack is
 * the extras' allocation that holds its SP. Also: NVN pool pages, other window pages, other extras; each split by "predicted the same"
 * (LOADHASH bit 4: hashed, not copied when equal). Report line "RING load classes". Nothing changes in the load. */
static int g_lc_on = -1; static long long g_lc_loads, g_lc_cnt[8][2];
static uint64_t g_lc_slo[R1_STK_MAX], g_lc_shi[R1_STK_MAX]; static int g_lc_ns;
static void rg_lc_stk(uint64_t lo, uint64_t n) { if (g_lc_ns < R1_STK_MAX) { g_lc_slo[g_lc_ns] = lo; g_lc_shi[g_lc_ns] = lo + n; g_lc_ns++; } }
static uint64_t g_lc_mlo, g_lc_mhi, g_lc_msp_seen;
static void rg_ldclass(RgSlot *g) {
    if (g_lc_on < 0) { const char *e = getenv("SSBU_RB_LDCLASS"); g_lc_on = e ? atoi(e) : 0; }
    if (g_lc_on <= 0) return;
    g_lc_ns = 0; os_r1_stacks(rg_lc_stk);
    static uint64_t minsp[R1_STK_MAX]; for (int k = 0; k < g_lc_ns; k++) minsp[k] = ~0ull;
    uint64_t msp = g->ctx.x[31];
    if (!(msp >= g_lc_mlo && msp < g_lc_mhi)) {           /* main's stack allocation (extras): found once */
        MEMORY_BASIC_INFORMATION m; g_lc_mlo = g_lc_mhi = 0;
        if (VirtualQuery((void *)(uintptr_t)msp, &m, sizeof m)) { void *ab = m.AllocationBase; uint8_t *q = (uint8_t *)ab;
            while (VirtualQuery(q, &m, sizeof m) && m.AllocationBase == ab) q = (uint8_t *)m.BaseAddress + m.RegionSize;
            g_lc_mlo = (uint64_t)(uintptr_t)ab; g_lc_mhi = (uint64_t)(uintptr_t)q; }
    }
    uint64_t sps[1100]; int nsp = 0; sps[nsp++] = msp;
    for (int i = 0; i < g->nth && nsp < 1100; i++) sps[nsp++] = g->th[i].regs.x[31];
    for (int i = 0; i < g->nfib && nsp < 1100; i++) sps[nsp++] = g->fib[i].regs.x[31];
    for (int s = 0; s < nsp; s++) for (int k = 0; k < g_lc_ns; k++) if (sps[s] >= g_lc_slo[k] && sps[s] <= g_lc_shi[k] && sps[s] < minsp[k]) minsp[k] = sps[s];
    g_lc_loads++; r1_pool_map_update();
    for (size_t n = 0; n < g_rg_ntl; n++) {
        uint32_t id = g_rg_tl[n]; uint64_t a = (uint64_t)(uintptr_t)rg_addr(id); int same = g_rg_same && id < g_rg_same_n && g_rg_same[id];
        int cl = -1;
        if (id >= g_rg_n1 + g_rg_n2) { cl = (a >= g_lc_mlo && a < g_lc_mhi) ? (a + PG <= (msp & ~0xfffull) ? 3 : 4) : 5; }
        else {
            for (int k = 0; k < g_lc_ns && cl < 0; k++) if (a + PG > g_lc_slo[k] && a < g_lc_shi[k]) cl = minsp[k] == ~0ull ? 2 : a + PG <= (minsp[k] & ~0xfffull) ? 0 : 1;
            if (cl < 0) cl = r1_pool_page((const uint8_t *)(uintptr_t)a) ? 6 : 7;
        }
        g_lc_cnt[cl][same]++;
    }
}
static void rg_ldclass_report(void) {
    if (g_lc_on <= 0 || !g_lc_loads) return;
    static const char *nm[8] = { "window stacks dead (below the lowest SP)", "window stacks live", "window stacks with no SP of the state", "main's stack dead", "main's stack live", "other extras", "NVN pool pages", "other window pages" };
    char b[1600]; int at = 0; double L = (double)g_lc_loads;
    for (int c = 0; c < 8 && at < 1500; c++) at += snprintf(b + at, sizeof b - at, "%s %s %.1f (%.1f hashed)", c ? ";" : "", nm[c], (g_lc_cnt[c][0] + g_lc_cnt[c][1]) / L, g_lc_cnt[c][1] / L);
    LOG("r1: RING load classes (SSBU_RB_LDCLASS, %lld loads, pages per load):%s\n", g_lc_loads, b);
}
/* (round 16, DIAGNOSIS) SSBU_RB_LDTRAP=<n>: every n-th load (lazy base done), each loaded page of the two windows is made PAGE_NOACCESS
 * right before the threads go on; the first access to it (a vectored handler: read / write, main or another thread, in a re-run pass or
 * after) is counted and the page made read-write again; pages still untouched at the next load are counted as such. Upper bound of
 * "load fewer pages": only a page whose first access after the load is a WRITE could be left out of a load (and only if that write and
 * the ones after it cover every byte read later). Changes timing (faults), not the game's values (kernel-mode reads of a trapped page
 * fail instead: the replay recorder's ReadProcessMemory). Report line "RING load trap". */
static int g_tr_on = -1; static uint8_t *g_tr_st, *g_tr_cl; static uint32_t *g_tr_ids; static size_t g_tr_n, g_tr_cap; static DWORD g_tr_main;
static volatile LONG64 g_tr_cnt[9][4]; static long long g_tr_loads, g_tr_armed, g_tr_vpfail, g_tr_dup, g_tr_odd; static volatile LONG64 g_tr_unk; static volatile uint64_t g_tr_unk_a; static volatile LONG g_tr_armed_now;
static LONG CALLBACK rg_trap_fault(EXCEPTION_POINTERS *ep) {
    if (!g_tr_armed_now || ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || ep->ExceptionRecord->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)(uintptr_t)(ep->ExceptionRecord->ExceptionInformation[1] & ~(uintptr_t)(PG - 1)); uint32_t id;
    if (g_win1 && a >= g_win1 && a < g_win1 + g_wn1) id = (uint32_t)((size_t)(a - g_win1) / PG);
    else if ((uintptr_t)a >= WIN2 && (uintptr_t)a < WIN2 + WN2) id = (uint32_t)(g_rg_n1 + ((uintptr_t)a - WIN2) / PG); else return EXCEPTION_CONTINUE_SEARCH;
    uint8_t st = g_tr_st[id];
    if (st == 0) { MEMORY_BASIC_INFORMATION m; DWORD op;      /* (a page left no-access that is not in the armed list: made read-write, counted) */
        if (VirtualQuery(a, &m, sizeof m) && m.State == MEM_COMMIT && m.Protect == PAGE_NOACCESS && VirtualProtect(a, PG, PAGE_READWRITE, &op)) {
            InterlockedIncrement64(&g_tr_unk); g_tr_unk_a = (uint64_t)(uintptr_t)a; return EXCEPTION_CONTINUE_EXECUTION; }
        return EXCEPTION_CONTINUE_SEARCH; }
    if (st == 1 && __sync_val_compare_and_swap(&g_tr_st[id], (uint8_t)1, (uint8_t)2) == 1) {
        DWORD op; if (!VirtualProtect(a, PG, PAGE_READWRITE, &op)) g_tr_vpfail++;
        int w = ep->ExceptionRecord->ExceptionInformation[0] == 1, other = GetCurrentThreadId() != g_tr_main, rr = g_ra_phase == 2;
        InterlockedIncrement64(&g_tr_cnt[other * 4 + w * 2 + !rr][g_tr_cl[id]]);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    for (int i = 0; i < 100000 && g_tr_st[id] == 2; i++) { MEMORY_BASIC_INFORMATION m; if (VirtualQuery(a, &m, sizeof m) && m.Protect == PAGE_READWRITE) break; YieldProcessor(); }
    return EXCEPTION_CONTINUE_EXECUTION;                 /* (another thread is making it read-write) */
}
static void rg_trap_disarm(void) {
    if (!g_tr_n) return;
    for (size_t i = 0; i < g_tr_n; i++) { uint32_t id = g_tr_ids[i];
        if (g_tr_st[id] == 1) { DWORD op; VirtualProtect(rg_addr(id), PG, PAGE_READWRITE, &op); g_tr_cnt[8][g_tr_cl[id]]++; } g_tr_st[id] = 0; }
    g_tr_n = 0; InterlockedExchange(&g_tr_armed_now, 0);
}
static void rg_trap_arm(size_t pages) {
    if (g_tr_on < 0) { const char *e = getenv("SSBU_RB_LDTRAP"); g_tr_on = e ? atoi(e) : 0;
        if (g_tr_on > 0) { size_t nw = g_rg_n1 + g_rg_n2; g_tr_st = VirtualAlloc(NULL, nw, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); g_tr_cl = VirtualAlloc(NULL, nw, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!g_tr_st || !g_tr_cl) g_tr_on = 0; else AddVectoredExceptionHandler(1, rg_trap_fault); } }
    if (g_tr_on <= 0 || g_lb_active || ++g_tr_loads % g_tr_on) return;
    if (pages > g_tr_cap) { free(g_tr_ids); g_tr_cap = pages + 4096; g_tr_ids = malloc(g_tr_cap * sizeof *g_tr_ids); if (!g_tr_ids) { g_tr_cap = 0; return; } }
    g_tr_main = GetCurrentThreadId(); r1_pool_map_update(); g_tr_n = 0; InterlockedExchange(&g_tr_armed_now, 1);      /* (before the first page: host threads run meanwhile) */
    for (size_t n = 0; n < pages; n++) {
        uint32_t id = g_rg_tl[n]; if (id >= g_rg_n1 + g_rg_n2 || (id < g_rg_n1 && g_dc[id])) continue;
        uint8_t *a = rg_addr(id); DWORD op;
        if (g_tr_st[id]) { g_tr_dup++; continue; }
        g_tr_cl[id] = (uint8_t)((r1_pool_page(a) ? 2 : 0) | (g_rg_same && id < g_rg_same_n && g_rg_same[id] ? 1 : 0)); g_tr_st[id] = 1;
        if (!VirtualProtect(a, PG, PAGE_NOACCESS, &op)) { g_tr_st[id] = 0; g_tr_vpfail++; continue; }
        if (op != PAGE_READWRITE) { DWORD o2; VirtualProtect(a, PG, op, &o2); g_tr_st[id] = 0; if (g_tr_odd++ < 8) LOG("r1: LDTRAP: page %p had protection %lx: left as it was\n", (void *)a, (unsigned long)op); continue; }
        g_tr_ids[g_tr_n++] = id;
    }
    g_tr_armed += (long long)g_tr_n;
}
static void rg_trap_report(void) {
    if (g_tr_on <= 0 || !g_tr_armed) return;
    static const char *nm[9] = { "main read in a re-run", "main read later", "main WRITE in a re-run", "main WRITE later", "other thread read in a re-run", "other read later", "other WRITE in a re-run", "other WRITE later", "untouched to the next load" };
    char b[2400]; int at = 0;
    for (int k = 0; k < 9 && at < 2200; k++) at += snprintf(b + at, sizeof b - at, "%s %s: other %lld (hashed %lld), pool %lld (hashed %lld)", k ? ";" : "", nm[k],
        (long long)g_tr_cnt[k][0], (long long)g_tr_cnt[k][1], (long long)g_tr_cnt[k][2], (long long)g_tr_cnt[k][3]);
    LOG("r1: RING load trap (SSBU_RB_LDTRAP=%d): %lld loads armed, %lld pages (%.1f per load), protect failures %lld, duplicates %lld, other faults in the windows %lld (last %llx); first access:%s\n", g_tr_on, g_tr_loads / (g_tr_on > 0 ? g_tr_on : 1), g_tr_armed,
        g_tr_loads >= g_tr_on ? (double)g_tr_armed / (double)(g_tr_loads / g_tr_on) : 0.0, g_tr_vpfail, g_tr_dup, (long long)g_tr_unk, (unsigned long long)g_tr_unk_a, b);
}
static void dcstale_after_load(void);                   /* (0.2.77, TEST ONLY) r1_state.c */
/* (2026-12-24, TEST ONLY: SSBU_RB_TLS=2) after a load: do the nn::os TLS slots of a thread that is never held (ra_free: nopus decode; tls_load
 * leaves them as they are) point into memory this load put back? The slot itself can be unchanged and what it points to be older. A slot's
 * value is looked up in the load's page list (16 KB from it); a value that is no guest address is counted, nothing is read or changed. */
static long long g_tfc_loads, g_tfc_seen, g_tfc_set, g_tfc_back;
static void rg_tls_free_check(long long frame) {
    int top = os_tls_top(); g_tfc_loads++;
    for (int i = 0; i < g_nth; i++) {
        if (!g_th[i].tls || !ra_free(g_th[i].name)) continue;
        g_tfc_seen++;
        for (int j = 0; j < top; j++) {
            uint64_t v = g_th[i].tls[j]; int hit = 0;
            if (!v) continue;
            g_tfc_set++;
            for (size_t n = 0; n < g_rg_ntl && !hit; n++) {
                uint32_t id = g_rg_tl[n]; if (id < g_rg_n1 && g_dc[id]) continue;
                uint64_t a = (uint64_t)(uintptr_t)rg_addr(id); hit = a + PG > v && a < v + 0x4000;
            }
            if (hit && g_tfc_back++ < 20) LOG("r1: TLS: load of frame %lld: %s: slot %d (%llx) points into memory this load put back\n", frame, g_th[i].name, j, (unsigned long long)v);
        }
    }
}
static void rg_tls_free_report(void) {
    if (g_tfc_loads) LOG("r1: TLS: never-held threads: %lld loads looked at, thread there %lld times, slots in use by it %lld, pointing into memory put back %lld\n", g_tfc_loads, g_tfc_seen, g_tfc_set, g_tfc_back);
}
int r1_ring_load(long long frame, Ctx *c) {         /* (SSBU_PMCMARK: the load as its own part) */
    if (!g_pmk_on) return r1_ring_load_i(frame, c);
    pmk_mark(5); int r = r1_ring_load_i(frame, c); pmk_note(); return r;
}
static int r1_ring_load_i(long long frame, Ctx *c) {
    int si = -1;
    for (int i = 0; i < g_rg_count; i++) if (rg_slot(i)->frame == frame) si = i;
    if (si < 0) return 0;
    g_rg_fib_alt = -1;                                    /* (0.2.78) set only by a refusal for the fibers (fibrun_refuse) */
    double t0 = now_ms(); g_rgp_seg = 5;
    if (g_tr_n) rg_trap_disarm();                         /* (round 16, diagnosis) SSBU_RB_LDTRAP */
    /* (rb-8ms 13/11) SSBU_RB_LOADSYNC (=1 on; default 0 until the cheaper fix, see ROLLBACK_STATO 5.2): THE ROLLBACK FRAME GLITCHES (black stripes across the screen on Town and City,
     * a huge mis-placed platform on Smashville, single frames, only with rollbacks: rb8ms visual check r8_vis / r8_stp). The host render
     * thread replays a submission LATER and reads the guest memory it names (vertex / uniform / storage buffers) when it replays it
     * (nvn_gl.c P3: the game's fences keep the game itself from changing that memory too early). A load does not wait for those fences:
     * the replay of the real pass just run (still queued, and with the render pause it ran only after the re-run passes) read the
     * buffers rewritten by the load and the re-run passes: geometry with another frame's vertices / matrices. Now the render thread goes
     * on during the load's hold and sweep, and the load waits for its queue to be replayed before it writes any guest page (rollbacks in
     * the pacing wait, most of them online, find it empty); the render pause starts again after that, for the re-run passes. */
    static int lsync = -1; if (lsync < 0) { const char *e = getenv("SSBU_RB_LOADSYNC"); lsync = e && atoi(e) > 0; }      /* (default 0 for now: ~3 ms per load on the loop bench, r8_lsc) */
    void nvn_r1_render_pause(int on); int nvn_r1_sync_submits(void);
    if (lsync) nvn_r1_render_pause(0);
    RgSlot *g = rg_slot(si);
    int k = g_rg_count - 1 - si;
    static Th cur[256]; int ncur = g_rg_kept ? g_nth : 0;  /* threads still held from the capture just made (g_rg_keep) */
    if (ncur) memcpy(cur, g_th, (size_t)ncur * sizeof *cur);
    g_rg_kept = 0;
    g_ninfo = g->ninfo;
    stop_born_threads();
    if (g_nborn) LOG("r1: RING: %d guest threads created after frame %lld, held for good:%s\n", g_nborn, frame, g_born);
    g_nth = g->nth; memcpy(g_th, g->th, (size_t)g->nth * sizeof *g_th);
    if (ncur) g_rg_kept_n++;
    for (int j = 0; j < ncur; j++) {                      /* held at the same wait as in capture g: stays held; otherwise let go (the loop below waits for it) */
        if (!cur[j].held) continue;
        int keep = 0;
        for (int i = 0; i < g_nth; i++) if (g_th[i].h == cur[j].h) { if (g_th[i].parked && cur[j].from == g_th[i].from && cur[j].imp == g_th[i].imp) { g_th[i].held = 1; g_th[i].rsp = cur[j].rsp; g_th[i].rip = cur[j].rip; g_th[i].cok = cur[j].cok; keep = 1; } break; }
        if (keep) g_rg_kept_same++; else ResumeThread(cur[j].h);
    }
    for (double tq = now_ms();;) {                        /* each thread at the wait it was held at in that capture, no job running */
        ra_hold_restore();
        /* (0.2.85, stutter) a thread not back at its wait: the load is refused below anyway; before, a busy job fiber made this loop
         * wait for that thread once more each turn (up to 200 ms). SSBU_RB_REFUSE_EARLY=0: as 0.2.84 */
        {   static int re = -1; if (re < 0) { const char *e = getenv("SSBU_RB_REFUSE_EARLY"); re = !(e && e[0] == '0'); }
            if (re && g_th_running && rg_runfix() && rgs_wanted() && !rg_force_load()) break; }
        if (ra_fibers_quiet() || now_ms() - tq > 200) { if (g_ra_busy_fibers) LOG("r1: RING load: %d fibers still busy after 200 ms\n", g_ra_busy_fibers); break; }
        for (int i = 0; i < g_nth; i++) if (g_th[i].held) { ResumeThread(g_th[i].h); g_th[i].held = 0; }
        SwitchToThread();
    }
    /* (26/12, SSBU_RB_HOLDMORE) a guest thread started after stop_born_threads' count, by one that was not back at its wait yet: it would run
     * on under the load. It is at its very start (maybe inside a lock of the host's), so the load is refused as for a thread still
     * running, and the next one finds it in the count; a load that may not be refused any more holds it here */
    {   int late = g_th_running ? 0 : born_late(g_ra_park_ms);
        if (late) {
            int refuse = rg_runfix() && rgs_wanted() && !rg_force_load(); static int said;
            if (said++ < 20) LOG("r1: RING load of frame %lld: %d guest threads started while the others were being held: %s\n", frame, late, refuse ? "the load is refused" : "held for good");
            if (refuse) g_th_running += late; else stop_born_more();
        } }
    ma_open();
    jl2_load_check(frame, k);
    /* (R3 pub1: fx2j / fx3h, c0000005 in the sound thread's memcpy right after "nus3::audio update not back at its wait after 500 ms
     * ... now guest code") a thread that is still RUNNING guest code (not blocked at a wait) after the hold's 500 ms was suspended in
     * the middle of its code, and the load then changed the memory under its registers. Now such a load is REFUSED: every thread
     * goes on, nothing was changed yet, the wrong guess stays pending (rb_rollback.c) and the next tick loads again (one frame
     * further back). SSBU_R1_RUNFIX=0: the old way (loaded anyway). SSBU_RB_NET_TEST_REFUSE=<n> (TEST ONLY): every n-th load is
     * refused as if a thread were running (the timeline must not change). */
    {   static int tn = -1; static long long tc; int runfix = rg_runfix();
        if (tn < 0) { const char *e = getenv("SSBU_RB_NET_TEST_REFUSE"); tn = e ? atoi(e) : 0; }
        int frc = rgs_wanted() && rg_force_load();      /* (0.2.85, SSBU_RB_REFUSE_MAX) this load is not refused */
        int forced = !frc && tn > 0 && ++tc % tn == 0, fibbad = 0;
        {   static int fr = -1; if (fr < 0) { const char *e = getenv("SSBU_RB_FIBREFUSE"); fr = !(e && e[0] == '0'); }      /* (rb-8ms 13/11, D2) r1_state.c fibers_precheck */
            /* at most 3 refusals in a row: then loaded as before (a fiber that can never be put back must not keep the wrong guess forever) */
            if (fr && !frc && !g_th_running && !forced && rgs_wanted()) { fibbad = fibers_precheck(g->fib, g->nfib) + fibrt_bad(frame, 0);
                if (fibbad && !fibrun_new()) { if (g_rg_fibstreak >= 3) { g_rg_fibforced++; LOG("r1: RING load of frame %lld (k %d): %d fibers cannot be put back whole, refused 3 times in a row: loaded anyway (%lld so far)\n", frame, k, fibbad, g_rg_fibforced); fibbad = 0; } }
                else if (fibbad) fibbad = fibrun_refuse(si, frame, k, fibbad);      /* (0.2.78) SSBU_RB_FIBRUN_FORCE */
                if (fibbad) { g_fib_pre = 0; g_rg_fibrefused++; g_rg_fibstreak++; } else { g_rg_fibstreak = 0; g_frt_f = -1; } } }
        if (frc) { g_rg_forced_n++; if (g_th_running) g_rg_forced_running++;
            if (g_rg_forced_n <= 20 || g_rg_forced_n % 100 == 0) LOG("r1: RING load of frame %lld (k %d) FORCED after %d refusals in a row (SSBU_RB_REFUSE_MAX): %s (%lld so far)\n",
                frame, k, g_rg_refuse_run, g_th_running ? "a thread was still running after 500 ms, loaded anyway" : "every thread back at its wait", g_rg_forced_n); }
        if (!frc && ((runfix && g_th_running) || forced || fibbad)) {
            unpark();
            Ctx *tc2; const char *nm2; HANDLE h2;                  /* the threads made after that frame (stop_born_threads) go on too */
            for (int i = g_ninfo; guest_thread_info(i, &tc2, &nm2, &h2); i++) if (h2 && GetThreadId(h2) != GetCurrentThreadId()) ResumeThread(h2);
            g_rg_refused++; if (++g_rg_refuse_run > g_rg_refuse_run_max) g_rg_refuse_run_max = g_rg_refuse_run;
            if (g_rg_refused <= 20 || g_rg_refused % 100 == 0) LOG("r1: RING load of frame %lld (k %d) REFUSED (%lld so far, %d in a row): %s; every thread goes on, the rollback is tried again next tick\n",
                frame, k, g_rg_refused, g_rg_refuse_run, forced ? "test switch SSBU_RB_NET_TEST_REFUSE" : fibbad ? "a fiber could not be put back whole (SSBU_RB_FIBREFUSE)" : "a thread not back at its wait (SSBU_RB_RUN_WAIT / SOCK_WAIT, or 500 ms)");
            g_rgp_seg = 1;
            return -1;
        }
    }
    if (g_rg_refuse_run) { int r = g_rg_refuse_run; g_rg_refuse_hist[r == 1 ? 0 : r == 2 ? 1 : r <= 4 ? 2 : 3]++; g_rg_refuse_run = 0; }      /* (0.2.85) a run of refusals ends */
    ra_kd_drop();                                         /* (round 11, SSBU_RB_KICKDEFER) the thrown-away real pass's kept list kicks */
    double t1 = now_ms();
    { long long nvn_r1_posted(void); void nvn_vk_r1_load_cut(long long, long long); nvn_vk_r1_load_cut(g->posted, nvn_r1_posted()); }      /* (Arena) compute results of the abandoned submissions: not landed (nvn_vk_draw.c) */
    R1_CTR("load (state of frame)", frame, 0);
    if (jl_on()) jl_fmt(g_jl_before, sizeof g_jl_before);
    rgc_before();
    g_rg_ntl = 0;
    if (g_rgs_on > 0) rgv_before(si, r1_ring_newest());
    if (g_bu) bu_touch(si);                                /* (their records are taken back by bu_load, below) */
    else { int pf = rb_pf_on();
    for (int i = g_rg_count - 1; i > si; i--) {           /* undo logs newest first: pointers only */
        RgSlot *s = rg_slot(i);
        for (size_t n = 0; n < s->nent; n++) {
            if (pf && n + 8 < s->nent) {
                uint32_t pid = s->ent[2 * (n + 8)];
                _mm_prefetch((const char *)&g_rg_idx[pid], _MM_HINT_T0);
                _mm_prefetch((const char *)&g_rg_touch[pid], _MM_HINT_T0);
            }
            uint32_t id = s->ent[2 * n], old = s->ent[2 * n + 1];
            rg_pool_put(g_rg_idx[id]); g_rg_idx[id] = old; rg_touch(id);
        }
        rg_slot_drop(s, 0);
    } }
    g_rg_count = si + 1;
    dc_copy_lock(1);                                      /* (crash phase) no decommit from here to the end of the copy */
    if (rg_fault_on()) InterlockedExchange(&g_rg_loading, 1);
    double tl0 = now_ms(), tlc = 0;                      /* (rb-8ms) the load's parts timed (report: RING load parts); tlc: the copy's start (round 9, SLOWLOAD) */
    rg_helpers_on(1);                                     /* (rb-8ms) loads: the helpers on the other L3 (SSBU_RB_COPYCCX) */
    cp_hot_begin();
    /* (rb-8ms 13/11) SSBU_RB_LOADPIPE=1 (test, default 0): the pages of the undo logs (known before any sweep) are copied by the helpers
     * WHILE main sweeps the marks and asks the write watch (on main alone: the helpers are busy, cp_par refuses); the pages the sweep adds
     * are copied after. Each page is still copied once from its value at `frame` (rg_src is final once the undo logs are applied; the
     * sweep only adds ids not yet listed). Only with COPYCCX (main copies nothing in a load) and helpers in a chain. */
    static int lpipe = -1; if (lpipe < 0) { const char *e = getenv("SSBU_RB_LOADPIPE"); lpipe = e ? atoi(e) : 0; }
    size_t nl1 = 0; int piped = 0; double tlp0 = now_ms(), tlp1 = tlp0;
    static int lc = -1, lnt; if (lc < 0) { const char *e = getenv("SSBU_RB_LOADCMP"); lc = e && e[0] == '1' ? 1 : e && e[0] == '2' ? 2 : 0; e = getenv("SSBU_RB_LOADNT"); lnt = !(e && e[0] == '0'); }
    int lsynced = 0;
    /* (rb-8ms 13/11 evening) SSBU_RB_LOADSNAP (default 3; 1 = main copies the snapshot, 2 = main + helpers after the sweep, 3 = the
     * helpers copy the undo-log pages' part during main's sweep, main the rest; 0 = off, the glitches come back): the exact fix of the rollback frame glitches without LOADSYNC's wait
     * (~3 ms per load: the render thread is always ~one submission behind at a load, also without the render pause): the load's pages
     * in NVN memory pools are copied into nvn_gl.c's snapshot before any is written, and the submissions still queued read them from it
     * (nvn_snap_copy). Not with LOADPIPE (pages written before the list is complete): that one waits (LOADSYNC). */
    static int lsnap = -1; if (lsnap < 0) { const char *e = getenv("SSBU_RB_LOADSNAP"); lsnap = e ? atoi(e) : 3; if (g_bu && lsnap == 5) lsnap = 3; }      /* (5: see below) */
    int nvn_r1_snap_start(void); void nvn_r1_snap_page(const uint8_t *page); int nvn_r1_snap_end(void); void nvn_r1_snap_waited(void);
    if (lsnap && lpipe > 0 && !lsync) lsync = 1;
#define RG_LSYNC() do { if (lsync && !lsynced) { double _t = now_ms(); if (nvn_r1_sync_submits()) { g_rg_ls_ms += now_ms() - _t; g_rg_ls_n++; } lsynced = 1; rbg_rpause(1, 1); } } while (0)
    if (g_bu && lpipe > 0) lpipe = 0;
    if (lpipe > 0 && !g_ls_active && g_rg_copy_ccx && rg_cpmain(0) == 0.0 && !lc) {
        RG_LSYNC();                                       /* (LOADSYNC) before the first guest page is written */
        nl1 = g_rg_ntl;
        rg_load_list(frame, 0, nl1, 0);
        g_cp_cond = lc; g_cp_nt = lnt; g_cp_mw = rg_cpmain(0); g_cp_hmode = g_cph && (rg_loadhash() & 1) ? 2 : g_cph && (rg_loadhash() & 4) && g_rg_same ? 3 : 0;
        piped = cp_start_async();
        if (!piped) { g_cp_hmode = 0; g_cp_mw = 1.0; g_cp_cond = 0; g_cp_nt = 0; }      /* (too few: queued, the copy below takes them) */
        tlp1 = now_ms(); g_rg_lp_n += piped;
    }
    /* (LOADSNAP=3) the snapshot's copies of the pool pages already listed (undo logs) run on the copy helpers WHILE main sweeps (the
     * sweep only reads: the game threads are held); the pool pages the sweep adds are copied by main after it, before any page is written */
    /* (round 9, option) SSBU_RB_LOADPWW=1 (default 0): the write-watch questions (stacks, extras) asked on main + the copy helpers BEFORE
     * the snapshot's copies start on the helpers (LOADSNAP=3): asked after, cp_par found the helpers busy and main asked them all alone
     * (~90 GetWriteWatch per load: rb8ms/sysstack.py r9_sys_tc2). The questions only mark the mark maps / keep the extras' answers (no
     * page listed yet): the snapshot's page list (the undo logs') is the same. MEASURED WORSE (TaC r9_st: load sweep 0.29 -> 0.32, load
     * 1.36 -> 1.40): the questions do not go faster in parallel (the kernel serialises them on the address space) and the snapshot's
     * copies start later. Left off. */
    static int lpww = -1; if (lpww < 0) { const char *e = getenv("SSBU_RB_LOADPWW"); lpww = e && atoi(e) > 0; }
    int pww_early = 0;
    if (lpww && !piped && lsnap == 3 && lpipe <= 0 && !lsynced) { rg_pww(1); pww_early = 1; }
    /* (30/12, block marks) SSBU_RB_LOADFOLD=0: off. The table emptied here by main and the helpers together: after the snapshot's start
     * the helpers are busy (cp_par refuses) and main read all of it alone, ~0.27 ms of each load. The threads are held: no mark comes between. */
    static int lfold = -1; if (lfold < 0) { const char *e = getenv("SSBU_RB_LOADFOLD"); lfold = !(e && e[0] == '0'); }
    if (lfold && g_blocks && !piped && !g_ls_active) { double t = now_ms(); g_bt_early = 0; bt_fold(); g_bt_early = 1; g_bt_early_ms += now_ms() - t; g_bt_early_n++; }
    int snap3 = 0; size_t snap_n1 = 0; double tsn0 = 0;
    if (lsnap == 3 && !piped && lpipe <= 0 && !lsynced) {
        tsn0 = now_ms(); snap3 = nvn_r1_snap_start();
        if (snap3 > 0) {
            r1_pool_map_update(); snap_n1 = g_rg_ntl;
            for (size_t n = 0; n < snap_n1; n++) { uint8_t *a = rg_addr(g_rg_tl[n]); if (!r1_pool_page(a)) continue; uint8_t *d = nvn_r1_snap_slot(a); if (d) { cp_add(d, a); g_rg_sn_helppg++; } }
            g_cp_cond = 0; g_cp_nt = 1; g_cp_mw = 0.0; g_cp_hmode = 0;
            if (cp_start_async()) snap3 = 2; else { g_cp_mw = 1.0; cp_run(); g_ncj = 0; }
            if (snap3 == 1) { g_cp_mw = 1.0; g_cp_nt = 0; }
        }
        tsn0 = now_ms() - tsn0;                           /* main's own time so far */
    }
    double tsw0 = now_ms();                               /* (round 14) the sweep's parts timed (report: RING load sweep parts) */
    if (!pww_early) rg_pww(1);                            /* (rb-8ms) the write-watch questions on every copy thread */
    double tsw1 = now_ms();
    rg_full_init();                                       /* (round 10, SSBU_RB_LINES) line loads for this load: not for an older frame than the last load's */
    g_rg_lnload = g_rg_full && !g_ln_off && !lc && lpipe <= 0 && !g_ls_active && frame >= g_rg_ln_last;
    if (g_ln_defer < 0) { const char *e = getenv("SSBU_RB_LINES_DEFER"); g_ln_defer = !(e && e[0] == '0'); }
    if (g_rg_full) { if (g_rg_lnload) g_ln_loads++; else g_ln_fall++; }
    double tsw2 = now_ms();
    rg_stack_ww(NULL);                                    /* (Arena perf) the stack pages written since the newest capture */
    double tsw3 = now_ms();
    if (g_ls_active) ls_each(rg_load_page); else rg_sweep(rg_load_page);      /* written since the newest capture (R4: the learned set) */
    double tsw4 = now_ms();
    rgx_each(1, rgx_touch);                               /* the extras: (Arena perf) those written since the newest capture (write watch) */
    size_t pages = g_rg_ntl; g_rg_ldpg += (long long)pages;
    if (g_lc_on) rg_ldclass(g);                           /* (round 16, diagnosis) SSBU_RB_LDCLASS */
    double tl1 = now_ms();
    g_lsw[0] += tsw0 - tl0; g_lsw[1] += tsw1 - tsw0; g_lsw[2] += tsw2 - tsw1; g_lsw[3] += tsw3 - tsw2; g_lsw[4] += tsw4 - tsw3; g_lsw[5] += tl1 - tsw4; g_lsw_n++;
    if (piped) { cp_wait_async(); g_rg_lp_wait += now_ms() - tl1; g_cp_hmode = 0; g_cp_mw = 1.0; g_cp_cond = 0; g_cp_nt = 0; }
    if (g_rgpg_on > 0) { g_rgpg_lds++; for (size_t n = 0; n < g_rg_ntl; n++) { g_rgpg_ldn++; if (r1_in_pool(rg_addr(g_rg_tl[n]))) g_rgpg_ldpool++; } }      /* (rb-8ms, diagnosis) */
    int snap5 = 0; double tsn5 = 0;
    if (lsnap == 5 && !lsynced && !piped) {               /* (LOADSNAP=5) live now, each slot filled by the copy right before its page is written */
        double ts = now_ms(); int st = nvn_r1_snap_start();
        if (st > 0) { r1_pool_map_update(); void nvn_r1_snap_live(void); nvn_r1_snap_live(); g_rg_sn5 = 1; snap5 = 1; }
        if (st >= 0) lsynced = 1;
        else { nvn_r1_snap_waited(); if (nvn_r1_sync_submits()) { g_rg_ls_ms += now_ms() - ts; g_rg_ls_n++; } lsynced = 1; rbg_rpause(1, 1); }
        tsn5 = now_ms() - ts;
    }
    int list_ready = 0;
    if (lsnap == 3 && !lsynced && !piped) {               /* (LOADSNAP=3) the helpers' part taken back, the sweep's pages, made visible */
        int st = snap3; double tsn1 = now_ms();
        if (st == 2) { cp_wait_async(); g_cp_mw = 1.0; g_cp_nt = 0; }
        /* (rb-8ms 14/11) SSBU_RB_SNAPNT=1 (option, default 0 = memcpy): main's own snapshot copies (the pool pages the sweep added, ~105-175
         * of ~270-370 per load) with non-temporal stores. Measured no gain (TaC n3 r8_snt: snapshot 0.080-0.105 ms on / 0.084-0.092 off,
         * tick 8.04 / 7.94): left off */
        static int snt = -1; if (snt < 0) { const char *e = getenv("SSBU_RB_SNAPNT"); snt = e && atoi(e) > 0; }
        /* (round 13) SSBU_RB_SNAPHELP (default 1 from r13m6, =0 off; bit 2048 of SSBU_RB_AB): with COPYCCX, the sweep's pool pages are copied
         * into the snapshot by the copy helpers on the other L3 too (non-temporal), not by main: main's caches keep the game's data for the
         * first re-run pass (round 13 bisection: main copying 160 pages between two re-run passes made the second one +0.05..0.12 ms).
         * Bench A/B in the same process (b13sh1 / b13sh2): six-stage mean 7.105 -> 6.970 and 7.128 -> 7.002 */
        static int shelp = -1; if (shelp < 0) { const char *e = getenv("SSBU_RB_SNAPHELP"); shelp = !(e && e[0] == '0'); }
        int helped = 0;
        if (st > 0 && g_rg_copy_ccx && g_ncj == 0 && rb_feat(2048, shelp)) {
            for (size_t n = snap_n1; n < g_rg_ntl; n++) { uint8_t *a = rg_addr(g_rg_tl[n]); if (!r1_pool_page(a)) continue; uint8_t *d = nvn_r1_snap_slot(a); if (d) { cp_add(d, a); g_rg_sn_helppg++; } }
            if (g_ncj >= 64) {
                g_cp_cond = 0; g_cp_nt = 1; g_cp_mw = 0.0; g_cp_hmode = 0;
                if (snap_ovl_on() && !g_bu && !g_rg_lnload && !g_rg_full && nl1 == 0 && cp_start_async()) {
                    rg_load_list_prep(0, g_rg_ntl);
                    cp_wait_async(); g_cp_nt = 0; g_cp_mw = 1.0; g_rg_sn_help2++;
                    list_ready = 1;
                } else {
                    cp_run(); g_cp_nt = 0; g_cp_mw = 1.0; g_rg_sn_help2++;
                }
            }
            else { for (size_t q = 0; q < g_ncj; q++) cp_page_nt(g_cj[q].d, g_cj[q].s); _mm_sfence(); g_ncj = 0; }      /* (too few for the helpers' chain: main, non-temporal) */
            helped = 1;
        }
        if (st > 0 && !helped) { for (size_t n = snap_n1; n < g_rg_ntl; n++) { uint8_t *a = rg_addr(g_rg_tl[n]); if (!r1_pool_page(a)) continue;
                          if (snt) { uint8_t *d = nvn_r1_snap_slot(a); if (d) { cp_page_nt(d, a); g_rg_sn_mainpg++; } } else { nvn_r1_snap_page(a); g_rg_sn_mainpg++; } }
                      if (snt) _mm_sfence(); }
        if (st > 0) {
                      if (nvn_r1_snap_end() < 0) st = -1; }
        if (st >= 0) { if (st > 0) { g_rg_sn_ms += tsn0 + (now_ms() - tsn1); g_rg_sn_n++; } lsynced = 1; }
        else { nvn_r1_snap_waited(); double _t = now_ms(); if (nvn_r1_sync_submits()) { g_rg_ls_ms += now_ms() - _t; g_rg_ls_n++; } lsynced = 1; rbg_rpause(1, 1); }
    }
    if (lsnap && !lsynced && !piped) {                    /* (LOADSNAP) before the load writes any guest page */
        double ts = now_ms(); int st = nvn_r1_snap_start();
        if (st > 0) {
            r1_pool_map_update();
            if (lsnap == 2) {                             /* (=2) the copies split between main and the copy helpers */
                g_rg_sn_cnt = 0;
                for (size_t n = 0; n < g_rg_ntl; n++) { uint8_t *a = rg_addr(g_rg_tl[n]); if (!r1_pool_page(a)) continue;
                    uint8_t *d = nvn_r1_snap_slot(a); if (d && g_rg_sn_cnt < 4096) { g_rg_sn_d[g_rg_sn_cnt] = d; g_rg_sn_s[g_rg_sn_cnt++] = a; } }
                if (!cp_par(rg_snap_part)) rg_snap_part(-1);
            } else
            for (size_t n = 0; n < g_rg_ntl; n++) { uint8_t *a = rg_addr(g_rg_tl[n]); if (r1_pool_page(a)) nvn_r1_snap_page(a); }
            if (nvn_r1_snap_end() < 0) st = -1;
        }
        if (st >= 0) { if (st > 0) { g_rg_sn_ms += now_ms() - ts; g_rg_sn_n++; } lsynced = 1; }
        else { nvn_r1_snap_waited(); if (nvn_r1_sync_submits()) { g_rg_ls_ms += now_ms() - ts; g_rg_ls_n++; } lsynced = 1; rbg_rpause(1, 1); }
    }
    RG_LSYNC();                                           /* (LOADSYNC) the render thread's queue replayed before the load writes guest memory */
    if (g_bu) {                                           /* rb_blocks.c */
        static int nt = -1; if (nt < 0) { const char *e = getenv("SSBU_RB_LOADNT"); nt = !(e && e[0] == '0'); } g_bu_nt = nt;
        double tl2 = now_ms(); tlc = tl2; bu_load(si, k, frame, rg_cpmain(0) > 0); g_rg_lnload = 0;
        g_ldp[0] += tl1 - tl0; g_ldp[1] += tl2 - tl1; g_ldp[2] += now_ms() - tl2; g_ldp_n++;
    } else {
    if (list_ready) {
        CopyJob *tj = g_cj; size_t tc = g_cjcap; g_cj = g_ldj; g_cjcap = g_ldjcap; g_ldj = tj; g_ldjcap = tc; g_ncj = g_nldj; g_nldj = 0;
        if (g_rg_same) { uint8_t *tt = g_cj_try; size_t ttc = g_cj_trycap; g_cj_try = g_ldj_try; g_cj_trycap = g_ldj_trycap; g_ldj_try = tt; g_ldj_trycap = ttc; }
        if (g_nld_post) rg_load_post_run(frame);
    } else { double t5 = now_ms(); rg_load_list(frame, nl1, g_rg_ntl, 1); if (snap5) tsn5 += now_ms() - t5; }      /* (=5: the slots listed in it) */
    g_rg_sn5 = 0;
    for (size_t n = 0; n < nl1; n++) g_rg_touch[g_rg_tl[n]] = 0;      /* (LOADPIPE) the first part's ids, kept listed during the sweep */
    {   /* (R3 net3) SSBU_RB_LOADCMP=1 (option, default off: measured no faster, na0 / na1): a page is written only if it differs from the value loaded;
         * (rb-ms) =2: each 64-byte line written only if it differs (r1_state.c cp_page_lines). SSBU_RB_LOADNT (default ON since rb-ms
         * 2026-11-11, =0 the old way): the load writes with non-temporal stores (no read for ownership of ~14 MB, the loaded lines
         * do not push the game's data out of the caches): loop bench BF -0.6..-0.9 ms, load 2.37 -> 1.9 ms. SSBU_RB_CPMAIN: main's share of the copies (rg_cpmain) */
        g_cp_cond = lc; g_cp_nt = lc != 1 && lnt; g_cp_mw = rg_cpmain(0); g_cp_hmode = g_cph && (rg_loadhash() & 1) ? 2 : g_cph && (rg_loadhash() & 4) && g_rg_same ? 3 : 0;      /* (rb-8ms) 3: only the pages same at their newest capture */
        double tl2 = now_ms(); tlc = tl2;
        g_cp_sn5 = snap5;                                 /* (LOADSNAP=5) the copy fills the snapshot's slots */
        g_cp_lmask = g_rg_lnload;                         /* (round 10) the jobs with a line mask write those lines only */
        if (g_rg_lnload && g_ln_mode == 2 && g_rg_copy_ccx && g_cp_mw == 0.0) {
            /* (SSBU_RB_LINES=2) the helpers (other L3) write the whole pages while MAIN writes the lines with plain stores: the lines the
             * re-run passes find changed are then in main's own caches */
            size_t nj = g_ncj; g_cp_lskip = 1;
            int as = cp_start_async();
            for (size_t i = 0; i < nj; i++) if (i < g_cj_lmcap && g_cj_lmask[i]) { CP_SN5(i); cp_page_lmask(g_cj[i].d, g_cj[i].s, g_cj_lmask[i], 0); }
            if (as) cp_wait_async(); else cp_run();
            g_cp_lskip = 0; g_ln_main++;
        }
        else if (!(g_rg_copy_ccx && cp_run_lh())) cp_run();
        g_cp_sn5 = 0; g_cp_lmask = 0; g_rg_lnload = 0;
        if (snap5) { nvn_r1_snap_end(); g_rg_sn_ms += tsn5; g_rg_sn_n++; }      /* (rb-8ms, option SSBU_RB_LHMAIN: main hashes, the helpers copy what differs) */
        g_ldp[0] += tl1 - tlp1 + (tlp0 - tl0); g_ldp[1] += tl2 - tl1 + (tlp1 - tlp0); g_ldp[2] += now_ms() - tl2; g_ldp_n++;
        g_cp_hmode = 0; g_cp_mw = 1.0; g_cp_cond = 0; g_cp_nt = 0; }
    }
    InterlockedExchange(&g_rg_loading, 0);
    {   /* (rb-8ms, TEST ONLY) SSBU_RB_TEST_TOUCH=1: main reads every line of every page the load wrote back (they come into its caches /
         * the L3) before the first re-run pass: is that pass slow because the loaded data is cold? =2: only one line per page (the TLB) */
        static int tt = -1; if (tt < 0) { const char *e = getenv("SSBU_RB_TEST_TOUCH"); tt = e ? atoi(e) : 0; }
        if (tt) { volatile uint64_t acc = 0; size_t step = tt == 2 ? PG : 64;
            for (size_t n = 0; n < pages; n++) { uint32_t id = g_rg_tl[n]; if (id < g_rg_n1 && g_dc[id]) continue; const uint8_t *a = rg_addr(id);
                for (size_t o = 0; o < PG; o += step) acc += *(const volatile uint64_t *)(a + o); } (void)acc; } }
    { static LONG64 said; if (g_rg_loadfault != said) { said = g_rg_loadfault; LOG("r1: RING load of frame %lld: a page only reserved was written: committed and copied (%lld so far, SSBU_RB_LOADFAULT)\n", frame, (long long)said); } }
    dc_copy_lock(0);
    cp_hot_end();
    rg_loadwarm(pages);                                   /* (round 12, option) SSBU_RB_LOADWARM */
    double t2 = now_ms();
    g_nfib = g->nfib; memcpy(g_fib, g->fib, (size_t)g->nfib * sizeof *g_fib);
    if (g->fpool_used && fpool_room(g->fpool_used)) memcpy(g_fpool, g->fpool, g->fpool_used);      /* (round 19) fpool_room: always 1 (committed at the capture); SSBU_RB_FPOOL_LAZY */
    g_fpool_used = g->fpool_used;
    restore_thread_regs(); tls_load(&g->tls); if (g_tls_on == 2) rg_tls_free_check(frame); double t2a = now_ms();
    fibers_restore_all(); double t2b = now_ms();
    if (rg_h1load() == 2) rg_workers_go_early();          /* (round 11, TEST) SSBU_RB_H1LOAD=2: the task workers go on here (below) */
    rgc_after(); double t2c = now_ms();
    rg_cb_load(g);
    /* (rb-8ms 13/11, OpenSmash bf1f76c: C1) SSBU_RB_WINSLOT (default 1, 0 = off): win_acquire (nvn_gl.c) hands out the window texture
     * index from a host counter that a load did not rewind, and every pass acquires (re-run passes too: JOBLOG=2 event 20): after a
     * rollback of k frames the re-run passes got other indices than their first pass, and the next real pass the SAME index as the real
     * pass before it (a k = 2 rollback with 3 textures: i, then i + 3 = i). The game keys per-texture data by that index (OpenSmash: the
     * camera jumped at every rollback). Now the counter goes back with the state: each frame gets the index it got the first time. */
    { static int ws = -1; if (ws < 0) { const char *e = getenv("SSBU_RB_WINSLOT"); ws = !(e && e[0] == '0'); }
      if (ws) { void nvn_win_acq_set(long v); nvn_win_acq_set(g->acq_next); } }
    { void audio_rb_load(unsigned long long mix); audio_rb_load(g->snd_mix); }
    { void nnldn_ring_load(uint32_t tag); nnldn_ring_load(g->nex_tag); }      /* (SSBU_ONLINE_NEX_REPLAY) the NEX stream's bytes read after that capture: back in its queue (nnldn.c) */
    fontll_rb_load((int)(g - g_rg));                      /* (crash phase) the font engines' settings of that frame */
    double t3 = now_ms();
    {   int os_r1_wake_waits_from(uint64_t lr);      /* (Arena: the 6700K hang) the task workers' idle wait: woken again (os_threads.c) */
        g_rg_rewake += os_r1_wake_waits_from(GA(0x710354a5acull));
        {   int os_r1_wake_cv_waits(int mode); static int cw = -1; if (cw < 0) { const char *e = getenv("SSBU_RB_CVWAKE"); cw = e ? atoi(e) : 1; }      /* (rb-8ms) os_threads.c */
            if (cw > 0) g_rg_cvwake += os_r1_wake_cv_waits(cw); }
        {   extern long long g_wake_nolock; static long long seen; static int said;      /* (crash phase) a wake-up done without the event's lock */
            if (g_wake_nolock != seen) { seen = g_wake_nolock; if (said++ < 10) LOG("r1: RING: load at frame %lld: a worker's event was locked by a suspended thread: woken without its lock (%lld so far)\n", (long long)frame, seen); } } }
    rg_loader_wake(frame);
    if (jl_on() && g_jl_n++ < 400) { char a[200]; jl_fmt(a, sizeof a); LOG("r1: JOBLOG load of frame %lld: before: %s | after: %s\n", frame, g_jl_before, a); }
    { double _t = now_ms(); dm_alloc_check("after the load", frame); g_tt[16] += now_ms() - _t; g_ttn[16]++; }
    { extern volatile LONG g_font_job_in; g_font_job_in = 0; }      /* (crash phase) every capture was taken with the font job not running: so is the loaded state */
    if (g_tr_on) rg_trap_arm(pages);                       /* (round 16, diagnosis) SSBU_RB_LDTRAP */
    ma_close();
    unpark();
    if (rg_h1load() == 1) rg_workers_go_early();          /* (round 11, TEST) SSBU_RB_H1LOAD=1: H1 let go at the end of the load */
    g_mp[4] += t2a - t2; g_mp[5] += t2b - t2a; g_mp[6] += t2c - t2b; g_mp[7] += t3 - t2c; g_mp[8] += now_ms() - t3; g_mp_n[1]++;
    *c = g->ctx;
    if (g_ln_check) trap_arm();                          /* (round 10, TEST) SSBU_RB_LINES_TRAP */
    {   /* (round 10, TEST ONLY) SSBU_RB_TEST_POSTLOAD=<us>: main spins that long after the load (the workers, woken, run the preparation
         * jobs of the loaded frame meanwhile): is the first re-run pass dearer because those jobs run beside it? (the spin counts in the load) */
        static int pl = -1; if (pl < 0) { const char *e = getenv("SSBU_RB_TEST_POSTLOAD"); pl = e ? atoi(e) : 0; }
        if (pl > 0) { double te = now_ms() + pl / 1000.0; while (now_ms() < te) YieldProcessor(); } }
    g_rg_loads++; g_rg_ln_last = frame;                 /* (round 10) the line marks from now on are relative to this frame */
    if (g_th_mismatch || g_fib_diff) LOG("r1: RING load of frame %lld (k %d): %d threads not at their wait, %d fibers not restored\n", frame, k, g_th_mismatch, g_fib_diff);
    dcstale_after_load();                                 /* (0.2.77, TEST ONLY) SSBU_RB_TEST_DCSTALE (r1_state.c) */
    {   /* (round 9, diagnosis) SSBU_RB_SLOWLOAD=<ms> (default 10, 0 = off): a load longer than that logs where its time went (1-2 loads of
         * 25-35 ms in about a third of the loop runs, with every timed part small: rb8ms r9_hp_1_3, r9_st_1_3, r8_st10 BF / PS2) */
        static double sl = -1; if (sl < 0) { const char *e = getenv("SSBU_RB_SLOWLOAD"); sl = e ? atof(e) : 10.0; }
        double te = now_ms(); static int said;
        if (sl > 0 && te - t0 > sl && said++ < 40) LOG("r1: SLOWLOAD frame %lld (k %d): %.2f ms: hold + restore %.2f, undo logs + copy lock %.2f, sweep %.2f, list + snapshot %.2f, copy %.2f, thread regs %.2f, fibers %.2f, catch table %.2f, command buffers + font %.2f, wakes + alloc check + let go %.2f; pages %zu\n",
            frame, k, te - t0, t1 - t0, tl0 - t1, tl1 - tl0, (tlc > 0 ? tlc : t2) - tl1, tlc > 0 ? t2 - tlc : 0.0, t2a - t2, t2b - t2a, t2c - t2b, t3 - t2c, te - t3, pages);
    }
    g_tt[1] += now_ms() - t0; g_ttn[1]++; g_rg_last[1] = now_ms() - t0; g_rgp_seg = 1;
    if (k < RG_MAXSLOT && g_rgl_n[k] < RG_NL) { int i = g_rgl_n[k]++; g_rgl[k][i][0] = now_ms() - t0; g_rgl[k][i][1] = t1 - t0; g_rgl[k][i][2] = t2 - t1; g_rgl_pg[k][i] = pages; (void)t3; }
    return 1;
}

/* ---------------------------------------------------------------- the rollback simulation (SSBU_RB_SIM) */
static DWORD g_rgp_main; static int g_rgs_prof; extern volatile int g_rgp_seg; static void rgs_samp_start(void);
/* (rb-8ms 2026-11-12, Smashville freeze, pair r8_gmix game B, exe r8m42) the freeze report now shows it: every TaskWorker SUSPENDED by
 * us, main spinning with nn::os::YieldThread in the submission (f_710384f460) for the render dispatch, which needs those workers. A
 * guest thread left suspended while main runs guest code is a hold not given back. r1_unstick (os_threads.c os_YieldThread, main
 * thread only, after SSBU_RB_UNSTICK ms of yields from one place, default 50; 0 = off): the H1 hold let go if it is on, then every
 * other guest thread still suspended (not a sound thread kept on purpose, not a thread born after the loaded frame) resumed; logged. */
static int g_unstick_ms = -1; static long long g_unstick_n, g_unstick_res;
/* (rb-8ms 12/11 notte, BF pair r8_fzpbf: UNSTICK let go of H1 and main still spun for 15 min: H1 was not the only cause) a guest
 * u64 read for the report, 0 when the page is not readable */
static uint64_t us_rd64(uint64_t a) {
    MEMORY_BASIC_INFORMATION mi;
    if (!a || (a & 7) || !VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    return *(volatile uint64_t *)(uintptr_t)a;
}
static long long g_unstick2_n, g_unstick2_w, g_unstick2_cv;
/* (rb-8ms 13/11) SSBU_RB_JOBLOG=1 (test, default 0): the render submission counters around every load (the lost-render-jobs freeze): the
 * current slot index [obj+7472], each slot's submitted [+0x18a0] / done [+0x18a8] (slot stride 0x438), and win_acquire's host counter */
static int jl_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("SSBU_RB_JOBLOG"); v = e && e[0] == '1'; } return v; }
static int jl_fmt(char *b, size_t n) {
    extern uint64_t g_sub_obj; long nvn_win_acq_next(void); uint64_t o = g_sub_obj;
    if (!o) return snprintf(b, n, "(submission object not seen yet)");
    return snprintf(b, n, "idx %llu, slot0 %llu/%llu, slot1 %llu/%llu, window acquire %ld", (unsigned long long)us_rd64(o + 7472),
        (unsigned long long)us_rd64(o + 0x18a0), (unsigned long long)us_rd64(o + 0x18a8), (unsigned long long)us_rd64(o + 0x438 + 0x18a0),
        (unsigned long long)us_rd64(o + 0x438 + 0x18a8), nvn_win_acq_next());
}

void r1_unstick(double spun_ms, uint64_t lr, Ctx *c) {
    if (g_unstick_ms < 0) { const char *e = getenv("SSBU_RB_UNSTICK"); g_unstick_ms = e ? atoi(e) : 50; }
    if (!g_unstick_ms || spun_ms < g_unstick_ms || !g_rg_ready || GetCurrentThreadId() != g_rgp_main) return;
    g_unstick_n++;
    jl2_dump("UNSTICK");
    {   /* (rb-8ms 12/11 notte) SSBU_RB_UNSTICK2 (default 1, 0 = off): from the second call of one streak (main still spinning a
         * second after the first, so H1 was not the cause, or not the only one) the task workers' idle waits (710354a5ac) are woken
         * again as after a load, and every guest condition wait (the render dispatch threads, nu::GraphicsDevice::Update): a job in
         * the queue whose wake-up was lost gets its worker. In the submission loop (lr 710384f4c8) the log gives the two counters
         * main compares (x22 -> submitted, x21 -> done, f_710384f460): equal again after the wake = it was a lost wake-up. */
        static int u2 = -1; if (u2 < 0) { const char *e = getenv("SSBU_RB_UNSTICK2"); u2 = !(e && e[0] == '0'); }
        uint64_t sub = 0, done = 0; int sp = lr == GA(0x710384f4c8ull) && c;
        if (sp) { sub = us_rd64(c->x[22]); done = us_rd64(c->x[21]); }
        if (u2 && spun_ms >= 1000) {
            int os_r1_wake_waits_from(uint64_t lr); int os_r1_wake_cv_waits(int mode);
            int w = os_r1_wake_waits_from(GA(0x710354a5acull)), cv = os_r1_wake_cv_waits(2);
            g_unstick2_n++; g_unstick2_w += w; g_unstick2_cv += cv;
            if (g_unstick2_n <= 30) LOG("r1: UNSTICK2 %lld: main still spinning (%.0f ms at %llx): task worker waits woken again %d, condition waits woken %d%s", g_unstick2_n, spun_ms, (unsigned long long)lr, w, cv, sp ? "" : "\n");
            if (g_unstick2_n <= 30 && sp) LOG("; submission counters: submitted %llu, done %llu\n", (unsigned long long)sub, (unsigned long long)done);
        } else if (sp && g_unstick_n <= 30) LOG("r1: UNSTICK: submission counters: submitted %llu, done %llu\n", (unsigned long long)sub, (unsigned long long)done);
    }
    int wh = (int)g_ra_wh_on, nwh = g_ra_nwh, pause = g_ra_wd_pause, res = 0;
    if (wh) ra_workers_release();
    char buf[1200]; int at = 0; buf[0] = 0;
    Ctx *tc; const char *nm; HANDLE h; DWORD me = GetCurrentThreadId();
    for (int i = 0; i < g_ninfo && guest_thread_info(i, &tc, &nm, &h); i++) {      /* (threads born after the loaded frame stay held: stop_born_threads) */
        if (!h || GetThreadId(h) == me || (g_snd_keep && snd_kept_at(h) >= 0)) continue;
        DWORD c = SuspendThread(h); if (c == (DWORD)-1) continue;
        ResumeThread(h);
        if (c > 0) { for (DWORD k = 0; k < c; k++) ResumeThread(h); res++; if (at < 1100) at += snprintf(buf + at, sizeof buf - at, " %s(%lu)", nm ? nm : "?", (unsigned long)c); }
    }
    g_unstick_res += res;
    if (g_unstick_n <= 30) LOG("r1: UNSTICK %lld: main spun %.0f ms in yields at %llx; H1 hold was %s (%d workers, watchdog pause %d); other guest threads found suspended and resumed: %d:%s\n",
        g_unstick_n, spun_ms, (unsigned long long)lr, wh ? "ON: let go" : "off", nwh, pause, res, buf);
}

static int g_rgs_lastlite;                              /* R3 (SSBU_RB_NET_LASTLITE=1): the last re-run pass skips like the others (the real pass after it runs everything) */
static int g_rgs_on = -1, g_rgs_n = 10, g_rgs_k = 7, g_rgs_warm = 30, g_rgs_skip, g_rgs_left, g_rgs_ki;
static long long g_rgs_next, g_rgs_real_since, g_rgs_done, g_rgs_nocap, g_rgs_padmiss, g_rgs_ksum[RG_MAXSLOT];
static PadRec g_rgs_pad[256]; static long long g_rgs_padf[256]; static int g_rgs_polls_cur; static long long g_rgs_multi;
static double g_rgs_pass_t0, g_rgs_pass[2]; static long long g_rgs_npass[2];
static double g_rgs_pl[2], g_rgs_plv[2][RG_NST / 4]; static long long g_rgs_npl[2]; static int g_rgs_nplv[2];      /* (round 3) re-run passes: 0 = skipped ones (not the last), 1 = the last one */
static double g_rgs_pass_v[2][RG_NST / 4]; static int g_rgs_pass_nv[2];
static void rbg_entrance(Ctx *c); static int rbg_on(void); static void rbg_step(Ctx *c); static void rbg_pad(int id, uint64_t *b, int *lx, int *ly, int *rx, int *ry); static void rbg_report(void); static void rbg_fight_off(void); static int rbg_holdbase_on(void);   /* R3: rb_rollback.c */
static int rgs_wanted(void) {
    if (g_rgs_on < 0 && rbg_on()) { g_rgs_on = 1; g_rgs_n = 1 << 30; return 1; }      /* R3 online rollback (SSBU_RB_NET): the ring driven by the input queues */
    if (g_rgs_on < 0) { const char *e = getenv("SSBU_RB_SIM"); g_rgs_on = e && e[0] && e[0] != '0'; if (g_rgs_on) sscanf(e, "%d,%d,%d", &g_rgs_n, &g_rgs_k, &g_rgs_warm); if (g_rgs_k < 1) g_rgs_k = 1; if (g_rgs_k > RG_MAXSLOT - 1) g_rgs_k = RG_MAXSLOT - 1; if (g_rgs_n < 1) g_rgs_n = 1; }
    return g_rgs_on;
}
static void rgs_report(void);
/* (R3 hs16) the main thread's CPU cycles per pass (QueryThreadCycleTime): a measure of the code's own speed that other
 * processes on the PC disturb much less than wall time (A/B of builds on a busy PC) */
/* (rb-8ms) re-run passes by place: 0 the first after a load (not the last), 1 a middle one, 2 the last, 3 the first after a TEST reload
 * (SSBU_RB_TEST_RELOAD, rb_rollback.c); [ms, cycles, n]. g_rgs_firstp: set by a load (1) or the test reload (2), cleared at the next safe point */
static double g_rgs_ct[4][3]; static int g_rgs_firstp;
static ULONG64 g_rgs_cyc0; static double g_rgs_cyc[2], g_rgs_cycl[2];      /* (rb-8ms) g_rgs_cycl: re-run passes but the last / the last ones */
static ULONG64 rgs_cyc_now(void) { ULONG64 v = 0; QueryThreadCycleTime(GetCurrentThread(), &v); return v; }
/* at the safe point (H2) of every pass while the fight runs */
static void rgs_step(Ctx *c) {
    { void errq_held_tick(Ctx *c); errq_held_tick(c); }      /* (10/12, SSBU_QUIT_NOERR: an error held for the opponent-quit notice, debug_mode.c) */
    double t = now_ms(); ULONG64 cy = rgs_cyc_now();
    g_rgp_main = GetCurrentThreadId(); g_rgp_seg = 1; if (g_rgs_prof == 3 && g_rg_ready) rgs_samp_start();
    if (g_pmk_on) pmk_mark(6);
    mo_pass_end();                                        /* (SSBU_RB_MEMO, memo.c) a unit call still open is dropped; the next pass counts again */
    if (g_rgs_pass_t0 > 0 && g_rg_ready) {                /* the pass that just ended: real (0) or re-run (1), without the capture / load */
        int kd = g_ra_phase == 2; double d = t - g_rgs_pass_t0; if (g_rgs_cyc0) g_rgs_cyc[kd] += (double)(cy - g_rgs_cyc0);
        if (kd) { int ct = g_rgs_left <= 1 ? 2 : g_rgs_firstp == 1 ? 0 : g_rgs_firstp == 2 ? 3 : 1; g_rgs_ct[ct][0] += d; g_rgs_ct[ct][1] += (double)(cy - g_rgs_cyc0); g_rgs_ct[ct][2] += 1; }
        g_rgs_firstp = 0;
        if (kd) { int l = g_rgs_left <= 1; g_rgs_pl[l] += d; if (g_rgs_cyc0) g_rgs_cycl[l] += (double)(cy - g_rgs_cyc0); g_rgs_npl[l]++; if (g_rgs_nplv[l] < RG_NST / 4) g_rgs_plv[l][g_rgs_nplv[l]++] = d; }
        g_rgs_pass[kd] += d; g_rgs_npass[kd]++; if (g_rgs_pass_nv[kd] < RG_NST / 4) g_rgs_pass_v[kd][g_rgs_pass_nv[kd]++] = d;
    }
    if (g_rgs_polls_cur > 1) g_rgs_multi++;
    g_rgs_polls_cur = 0;
    if (g_ra_off || !ra_fight_on()) { snd_let_go(); if (!rbg_holdbase_on()) ls_fight_off(); /* (M121.3: the base kept from the entrance hold: its learned set / protection stays until GO!) */ if (g_ra_phase) g_ra_after_quiet = 1; g_ra_phase = 0; g_rgs_left = 0; g_rgs_pass_t0 = 0; if (rbg_on()) { rbg_fight_off(); rbg_entrance(c); } return; }   /* (R3: the report once at the end of each match; hs12: the session reset for the next match; M121: the entrance hold) */
    if (rbg_on()) { rbg_step(c); PMK_NOTE(); g_rgs_pass_t0 = now_ms(); g_rgs_cyc0 = rgs_cyc_now(); g_ra_t_mark = g_rgs_pass_t0; return; }      /* R3: online rollback */
    long long i = g_rgs_next;                             /* the pass that ended here */
    if (g_rg_keep_on < 0) { const char *e = getenv("SSBU_RB_KEEP"); g_rg_keep_on = !e || atoi(e) != 0; }
    {   /* will a load follow this capture? then the threads stay held from the capture to the load (SSBU_RB_KEEP=0: not) */
        int ph = g_ra_phase == 2 && g_rgs_left - 1 <= 0 ? 0 : g_ra_phase;
        g_rg_keep = g_rg_keep_on && g_rg_ready && ph == 0 && g_rg_caps + 1 >= g_rgs_warm && g_rgs_real_since + (ph == 0) >= g_rgs_n;
    }
    int ok = r1_ring_capture(i, c);
    g_rg_keep = 0;
    if (g_rgv_target >= 0 && i == g_rgv_target) { if (ok) rgv_after(); else g_rgv_target = -1; }
    if (!g_rg_ready) { g_rgs_pass_t0 = 0; return; }
    if (!ok) g_rgs_nocap++;
    if (g_ra_phase == 2 && --g_rgs_left <= 0) { g_ra_phase = 0; g_ra_after_quiet = 1; g_rgs_left = 0; }
    g_rgs_next = i + 1;
    if (g_ra_phase == 0) g_rgs_real_since++;
    if (g_ra_phase == 0 && ok && g_rg_caps >= g_rgs_warm && g_rgs_real_since >= g_rgs_n) {
        int k = 1 + g_rgs_ki % g_rgs_k;
        long long target = i - k, best = -1;
        for (int s = 0; s < g_rg_count; s++) { long long f = rg_slot(s)->frame; if (f <= target && f > best) best = f; }
        if (best >= 0 && r1_ring_load(best, c) > 0) {
            g_rgs_ki++; g_rgs_real_since = 0; g_rgs_done++;
            g_rgs_left = (int)(i - best); g_rgs_next = best + 1; g_ra_phase = 2;
            if (g_rgs_left < RG_MAXSLOT) g_rgs_ksum[g_rgs_left]++;
            if (g_rgs_done <= 30 || g_rgs_done % 50 == 0) LOG("r1: RB SIM: rollback %lld at pass %lld (fight frame %lld) to pass %lld (k %d) in %.3f ms\n", g_rgs_done, i, g_ff, best, g_rgs_left, g_rg_last[1]);
        }
    }
    r1_ring_let_go();                                     /* (no load after a kept capture) */
    g_rgs_pass_t0 = now_ms(); g_ra_t_mark = g_rgs_pass_t0;
}
/* ---- logic-only re-run (R2_logic_only_study.md section 6): presentation-side callees of the main loop skipped in re-run passes
 * but the last (SSBU_RB_SIM_LITE=<mask>: 1 camera, 2 UI, 4 lighting, 8 render layers, 16 recorder, 32 dynamic resolution,
 * 64 effect emitter tick); only when called from the main loop FUN 0x7103747270. SSBU_RB_SIM_PROF=1: the same hooks time their
 * calls (real and re-run passes) without skipping anything. */
typedef struct { uint64_t a; int grp; uint64_t ret; ImportFn orig; long long n[2], sk; double ms[2]; int keep; } RgsLite;
static RgsLite g_rgl_h[] = {
    {0x710361d040ull, 1, 0}, {0x71036186d0ull, 1, 0}, {0x7103864700ull, 1, 0}, {0x7103619080ull, 1, 0}, {0x7103618b80ull, 1, 0},
    {0x7103632850ull, 2, 0}, {0x710361e7e0ull, 2, 0}, {0x71035c13d0ull, 2, 0},
    {0x7103575fa0ull, 4, 0}, {0x7103575c60ull, 4, 0}, {0x71035763c0ull, 4, 0}, {0x7103593c40ull, 4, 0},
    {0x71037857f0ull, 8, 0},
    {0x71036f2c00ull, 16, 0}, {0x71036f2d40ull, 16, 0}, {0x71036e6e00ull, 16, 0}, {0x71036f7410ull, 16, 1},
    {0x7103618ef0ull, 32, 0},
    {0x710356d7a0ull, 64, 0},
};
#define RGL_N ((int)(sizeof g_rgl_h / sizeof g_rgl_h[0]))
static int g_rgs_lite; static uint64_t g_rgl_lo, g_rgl_hi;
/* (0.2.59, OpenSmash PR 513) SSBU_RB_LITE_MIN=<n> (default 1 = off in Arena): re-run passes with g_rgs_left <= n run their lite groups whole (OpenSmash
 * lite_skipped_now: frames at rb_fast <= n); the last re-run pass still follows LASTLITE (OpenSmash's LITE_POST1 exception for rb_fast 1).
 * 1 = as before (every re-run pass but a last one without LASTLITE skips them), the default: Arena never shows a re-run
 * frame (r1_ra_quiet), so running them whole would only add work; 2 = as OpenSmash. */
static int g_rgs_litemin = -1;
static int rgs_lastpic_lite(void);                   /* (0.2.80, SSBU_RB_LASTPIC: below) lite groups the last re-run pass runs whole */
static int rgs_litemin(void) { if (g_rgs_litemin < 0) { const char *e = getenv("SSBU_RB_LITE_MIN"); g_rgs_litemin = e && *e ? atoi(e) : 1; } return g_rgs_litemin; }
static void rgs_lite_hook(Ctx *c, void *user) {
    RgsLite *h = user; uint64_t lr = c->x[30];
    int inloop = lr >= g_rgl_lo && lr < g_rgl_hi, kd = g_ra_phase == 2;
    if (inloop && (g_rgs_lite & h->grp) && !h->keep && g_rgs_on > 0 && g_ra_phase == 2 && (g_rgs_left > rgs_litemin() || (g_rgs_left <= 1 && g_rgs_lastlite && !(h->grp & rgs_lastpic_lite())))) { h->sk++; c->x[0] = h->ret; return; }
    if (!g_rgs_prof || !inloop) { h->orig(c); return; }
    double t = now_ms(); h->orig(c); h->ms[kd] += now_ms() - t; h->n[kd]++;
}
/* ---- SSBU_RB_SIM_PROF=2 (R2 round 3): where the logic step's time goes. The game's task tree walker FUN 0x7103724a80
 * (main_loop calls it at 0x710374c624 per sim step; it calls node->vt[0x28], the children through vt[0x28] of the child
 * container with a callback that re-enters the walker, then node->vt[0x30]) is timed per node class (vtable), exclusive of
 * its children, on the main thread; the job-counter waits by return address; the job runner FUN 0x7103548240 per job
 * (worker CPU time, keyed by the job object's vtable). Real and re-run passes apart. */
#define RGP_N 4096
typedef struct { uint64_t key; long long n[2]; double incl[2], excl[2]; int dmin; } RgpE;
static RgpE g_rgp[RGP_N], g_rgpj[RGP_N], g_rgpw[64]; static SRWLOCK g_rgpj_lock = SRWLOCK_INIT;
static ImportFn g_rgp_orig_tree, g_rgp_orig_run, g_rgp_orig_x[8]; static int g_rgp_depth; static double g_rgp_child[256];
static RgpE *rgp_slot(RgpE *t, int cap, uint64_t key) {
    unsigned h = (unsigned)((key * 0x9e3779b97f4a7c15ull) >> 52) % (unsigned)cap;
    for (int i = 0; i < cap; i++) { RgpE *e = &t[(h + (unsigned)i) % (unsigned)cap]; if (e->key == key) return e; if (!e->key) { e->key = key; e->dmin = 999; return e; } }
    return NULL;
}
/* (rb-8ms, test) SSBU_RB_PROF2_SEL: which re-run passes profile 2 counts as "re-run": 0 all, 1 only the first after a load, 2 the others */
static int g_rgp_sel = -1;
static int rgp_kd(void) {
    if (g_rgp_sel < 0) { const char *e = getenv("SSBU_RB_PROF2_SEL"); g_rgp_sel = e ? atoi(e) : 0; }
    if (g_ra_phase != 2) return 0;
    int first = g_rgs_firstp == 1 && g_rgs_left > 1;
    return g_rgp_sel == 1 ? (first ? 1 : -1) : g_rgp_sel == 2 ? (first ? -1 : 1) : 1;
}
static void rgp_tree(Ctx *c, void *user) {
    (void)user;
    if (!g_rg_ready || GetCurrentThreadId() != g_rgp_main || g_rgp_depth >= 255) { g_rgp_orig_tree(c); return; }
    uint64_t node = c->x[0], vt = node ? rd64(node) : 0, lr = c->x[30]; int kd = rgp_kd(), d = g_rgp_depth; if (kd < 0) { g_rgp_orig_tree(c); return; }
    g_rgp_child[d + 1] = 0; g_rgp_depth++;
    double t0 = now_ms(); g_rgp_orig_tree(c); double dt = now_ms() - t0;
    g_rgp_depth--;
    RgpE *e = rgp_slot(g_rgp, RGP_N, vt ? vt : 1);
    if (e) { e->n[kd]++; e->incl[kd] += dt; e->excl[kd] += dt - g_rgp_child[d + 1]; if (d < e->dmin) e->dmin = d; }
    if (vt == GA(0x71050a0070ull)) { RgpE *w = rgp_slot(g_rgpw, 64, (node & 0x3fffffffffffffffull) | (2ull << 62)); if (w) { w->n[kd]++; w->incl[kd] += dt; } }      /* (round 16) per node of that class ("function <node>") */
    g_rgp_child[d] += dt;
    if (d == 0) { RgpE *w = rgp_slot(g_rgpw, 64, lr | (1ull << 62)); if (w) { w->n[kd]++; w->incl[kd] += dt; } }
}
static void rgp_run(Ctx *c, void *user) {          /* the job runner (task workers): x0 = the job's node */
    (void)user;
    if (!g_rg_ready) { g_rgp_orig_run(c); return; }
    uint64_t node = c->x[0], vt = node ? rd64(node - 8) : 0; int kd = rgp_kd(); if (kd < 0) { g_rgp_orig_run(c); return; }
    double t0 = now_ms(); g_rgp_orig_run(c); double dt = now_ms() - t0;
    AcquireSRWLockExclusive(&g_rgpj_lock);
    RgpE *e = rgp_slot(g_rgpj, RGP_N, vt ? vt : 1); if (e) { e->n[kd]++; e->incl[kd] += dt; }
    ReleaseSRWLockExclusive(&g_rgpj_lock);
}
/* a few single functions of the logic step, timed when called on main: poll, dispatch, the EffectManager update */
#define RGP_NX 4
static uint64_t g_rgp_xa[RGP_NX];                        /* (the running build's addresses, set by rgp_init) */
static void rgp_x(Ctx *c, void *user) {
    int i = (int)(intptr_t)user; int kd = rgp_kd();
    if (kd < 0 || !g_rg_ready || GetCurrentThreadId() != g_rgp_main) { g_rgp_orig_x[i](c); return; }
    double t0 = now_ms(); g_rgp_orig_x[i](c); double dt = now_ms() - t0;
    RgpE *w = rgp_slot(g_rgpw, 64, g_rgp_xa[i] | (2ull << 62)); if (w) { w->n[kd]++; w->incl[kd] += dt; }
}
static void rgp_wait_note(uint64_t lr, double dt) {      /* from ra_kick: a job-counter wait on main */
    if (g_rgs_prof < 2 || !g_rg_ready || GetCurrentThreadId() != g_rgp_main) return;
    int kd = rgp_kd(); if (kd < 0) return;
    RgpE *w = rgp_slot(g_rgpw, 64, lr | (3ull << 62)); if (w) { w->n[kd]++; w->incl[kd] += dt; w->excl[kd] += g_rgp_wcyc / 1e6; }
}
static void rgp_init(void) {
    g_rgp_xa[0] = GA(0x71036676e0ull); g_rgp_xa[1] = GA(0x710375ea70ull); g_rgp_xa[2] = GA(0x710355b540ull); g_rgp_xa[3] = GA(0x7103569c70ull);
    int a = hook_install(GA(0x7103724a80ull), rgp_tree, NULL, &g_rgp_orig_tree), b = hook_install(GA(0x7103548240ull), rgp_run, NULL, &g_rgp_orig_run), x = 0;
    for (int i = 0; i < RGP_NX; i++) x += hook_install(g_rgp_xa[i], rgp_x, (void *)(intptr_t)i, &g_rgp_orig_x[i]);
    LOG("r1: RB SIM profile 2: task tree walker %s, job runner %s, %d of %d single functions\n", a ? "hooked" : "FAILED", b ? "hooked" : "FAILED", x, RGP_NX);
}
static int rgp_cmp(const void *a, const void *b) { const RgpE *x = a, *y = b; double p = x->excl[0] + x->incl[0] * 1e-9, q = y->excl[0] + y->incl[0] * 1e-9; return p < q ? 1 : p > q ? -1 : 0; }
static int rgp_cmpi(const void *a, const void *b) { const RgpE *x = a, *y = b; return x->incl[0] < y->incl[0] ? 1 : x->incl[0] > y->incl[0] ? -1 : 0; }
/* ---- SSBU_RB_SIM_PROF=3: a SAMPLING profile of the main thread during the fight (one helper thread suspends main every
 * ~100 us, walks its host stack with the x64 unwind data and maps every frame to the lifted guest function it is in,
 * guest_function_of). Per segment of the pass (1 = safe point -> poll, 2 = poll -> frame end = the logic step, 3 = frame
 * end -> safe point) and pass kind (real / re-run): self and inclusive sample counts per guest function. Test only. */
uint64_t guest_function_of(uint64_t rip);
volatile int g_rgp_seg;                                     /* set by r1_poll / r1_frame_end / rgs_step */
#define RGS_SN 65536
typedef struct { uint64_t fn; long long self[3][6], incl[3][6]; } RgsS;      /* (rb-8ms) kinds: 0 real, 1 re-run not the last, 2 the last re-run */
static RgsS g_rgss[RGS_SN]; static long long g_rgss_tot[3][6], g_rgss_host[3][6]; static HANDLE g_rgss_main; static volatile int g_rgss_run;
static RgsS *rgss_slot(uint64_t fn) {
    unsigned h = (unsigned)((fn * 0x9e3779b97f4a7c15ull) >> 48) % RGS_SN;
    for (int i = 0; i < 64; i++) { RgsS *e = &g_rgss[(h + (unsigned)i) % RGS_SN]; if (e->fn == fn) return e; if (!e->fn) { e->fn = fn; return e; } }
    return NULL;
}
static DWORD WINAPI rgss_thread(void *p) {
    (void)p; uint64_t fr[64]; int nf;
    double next = now_ms();
    for (;;) {
        while (now_ms() < next) YieldProcessor();
        next += 0.1;
        int seg = g_rgp_seg, kd = g_ra_phase == 2 ? (g_rgs_left <= 1 && seg < 4 ? 2 : 1) : 0;      /* (rb-8ms: the last re-run pass skips like the others since LASTLITE: its own kind) */
        if (!g_rg_ready || !g_rgss_main || seg < 1 || seg > 5) { if (now_ms() > next + 5) next = now_ms(); continue; }
        if (SuspendThread(g_rgss_main) == (DWORD)-1) continue;
        CONTEXT x; memset(&x, 0, sizeof x); x.ContextFlags = CONTEXT_FULL; nf = 0;
        if (GetThreadContext(g_rgss_main, &x)) {
            for (int d = 0; d < 64 && nf < 64; d++) {
                DWORD64 base = 0; PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(x.Rip, &base, NULL);
                uint64_t g = guest_function_of(x.Rip);
                if (g && (!nf || fr[nf - 1] != g)) fr[nf++] = g; else if (!g && (d == 0 || (d < 8 && !(nf && !(fr[nf - 1] >> 63))))) fr[nf++] = ((uint64_t)x.Rip >> 4 << 4) | (1ull << 63);      /* 1 = host code (imports, hooks); capture / load: the host address; (rb-8ms) also the host callers up to the first guest frame */
                if (!f) break;
                void *hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, x.Rip, f, &x, &hd, &est, NULL);
                if (!x.Rip) break;
            }
        }
        ResumeThread(g_rgss_main);
        if (!nf) continue;
        g_rgss_tot[kd][seg]++;
        RgsS *e = rgss_slot(fr[0]); if (e) e->self[kd][seg]++;
        if (fr[0] == 1 || (fr[0] >> 63)) g_rgss_host[kd][seg]++;
        for (int i = 0; i < nf; i++) { int dup = 0; for (int j = 0; j < i; j++) if (fr[j] == fr[i]) dup = 1; if (dup) continue; RgsS *q = rgss_slot(fr[i]); if (q) q->incl[kd][seg]++; }
    }
    return 0;
}
static void rgs_samp_start(void) {
    if (g_rgss_run || g_rgs_prof != 3) return;
    g_rgss_run = 1;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_rgss_main, 0, FALSE, DUPLICATE_SAME_ACCESS);
    CloseHandle(CreateThread(NULL, 0, rgss_thread, NULL, 0, NULL));
    LOG("r1: RB PROF 3: sampling the main thread every 0.1 ms during the fight\n");
}
static int g_rgss_k[3];
static int rgss_cmp(const void *a, const void *b) {
    const RgsS *x = a, *y = b; int k = g_rgss_k[0];
    int sg = g_rgss_k[2]; long long p = g_rgss_k[1] ? x->incl[k][sg] : x->self[k][sg], q = g_rgss_k[1] ? y->incl[k][sg] : y->self[k][sg];
    return p < q ? 1 : p > q ? -1 : 0;
}
static RgsS g_rgss_c[RGS_SN];
static void rgs_samp_report(void) {
    if (!g_rgss_run) return;
    long long np = g_rgs_npass[0] ? g_rgs_npass[0] : 1, nr = g_rgs_npl[0] ? g_rgs_npl[0] : 1, nl = g_rgs_npl[1] ? g_rgs_npl[1] : 1;      /* re-run = the passes but the last; kind 2 the last ones */
    LOG("r1: RB PROF 3 samples (0.1 ms each) real / re-run: start->poll %lld / %lld, logic %lld / %lld, frame end->safe point %lld / %lld; host code in the logic %lld / %lld; passes %lld / %lld\n",
        g_rgss_tot[0][1], g_rgss_tot[1][1], g_rgss_tot[0][2], g_rgss_tot[1][2], g_rgss_tot[0][3], g_rgss_tot[1][3], g_rgss_host[0][2], g_rgss_host[1][2], np, nr);
    LOG("r1: RB PROF 3 samples in captures %lld / %lld, loads %lld / %lld (host code %lld / %lld)\n", g_rgss_tot[0][4], g_rgss_tot[1][4], g_rgss_tot[0][5], g_rgss_tot[1][5], g_rgss_host[0][4] + g_rgss_host[0][5], g_rgss_host[1][4] + g_rgss_host[1][5]);
    memcpy(g_rgss_c, g_rgss, sizeof g_rgss);
    static const char *sgn[6] = {"", "start->poll", "logic", "frame end->safe point", "capture", "load"};
    LOG("r1: RB PROF 3 samples last re-run: start->poll %lld, logic %lld, frame end->safe point %lld; host code in the logic %lld; passes %lld\n", g_rgss_tot[2][1], g_rgss_tot[2][2], g_rgss_tot[2][3], g_rgss_host[2][2], nl);
    for (int sg = 1; sg <= 5; sg++) for (int kd = 0; kd < 3; kd++) for (int inc = 1; inc >= 0; inc--) {
        if (sg >= 4 && kd >= 1) continue;                    /* captures / loads: one list (real + re-run passes together) */
        /* (rb-8ms) start->poll and the tail of the real passes too */
        g_rgss_k[0] = kd; g_rgss_k[1] = inc; g_rgss_k[2] = sg;
        if (sg >= 4) for (int i = 0; i < RGS_SN; i++) { g_rgss_c[i].self[0][sg] += g_rgss[i].self[1][sg]; g_rgss_c[i].incl[0][sg] += g_rgss[i].incl[1][sg]; }
        qsort(g_rgss_c, RGS_SN, sizeof *g_rgss_c, rgss_cmp);
        long long tot = sg >= 4 ? g_rgss_tot[0][sg] + g_rgss_tot[1][sg] : g_rgss_tot[kd][sg]; long long div = sg >= 4 ? (g_rg_caps + g_rg_loads ? (sg == 4 ? g_rg_caps : g_rg_loads) : 1) : (kd == 2 ? nl : kd ? nr : np);
        for (int i = 0; i < (sg == 2 ? 80 : 40); i++) {
            RgsS *e = &g_rgss_c[i]; long long v = inc ? e->incl[kd][sg] : e->self[kd][sg]; if (!v) break;
            LOG("r1: RB PROF 3 %s %s %s %llx: %.4f ms per %s (%lld of %lld samples); self %.4f\n", kd == 2 ? "last-re-run" : kd ? "re-run" : "real", sgn[sg], inc ? "incl" : "self", (unsigned long long)e->fn,
                v * 0.1 / div, sg == 4 ? "capture" : sg == 5 ? "load" : "pass", v, tot, e->self[kd][sg] * 0.1 / div);
        }
        memcpy(g_rgss_c, g_rgss, sizeof g_rgss);
    }
}
static RgpE g_rgp_s[RGP_N];
static void rgp_report(void) {
    if (g_rgs_prof < 2) return;
    rgs_samp_report();
    if (g_rgs_prof != 2) return;
    long long np = g_rgs_npass[0] ? g_rgs_npass[0] : 1, nr = g_rgs_npass[1] ? g_rgs_npass[1] : 1;
    if (g_rgp_sel == 1) nr = (long long)g_rgs_ct[0][2]; else if (g_rgp_sel == 2) nr = (long long)(g_rgs_ct[1][2] + g_rgs_ct[2][2] + g_rgs_ct[3][2]); if (nr < 1) nr = 1;
    LOG("r1: RB PROF per pass (real %lld, re-run %lld): ms per pass real / re-run\n", g_rgs_npass[0], g_rgs_npass[1]);
    memcpy(g_rgp_s, g_rgpw, sizeof g_rgpw); qsort(g_rgp_s, 64, sizeof *g_rgp_s, rgp_cmpi);
    for (int i = 0; i < 64; i++) if (g_rgp_s[i].key) { uint64_t k = g_rgp_s[i].key; int ty = (int)(k >> 62); k &= ~(3ull << 62);
        LOG("r1: RB PROF %s %llx: calls %lld / %lld, %.4f / %.4f ms per pass\n", ty == 1 ? "tree walk from" : ty == 2 ? "function" : "wait at", (unsigned long long)k, g_rgp_s[i].n[0], g_rgp_s[i].n[1], g_rgp_s[i].incl[0] / np, g_rgp_s[i].incl[1] / nr);
        if (ty == 3) LOG("r1: RB PROF   (wait at %llx: main's own cycles in it %.4f / %.4f M per pass)\n", (unsigned long long)k, g_rgp_s[i].excl[0] / np, g_rgp_s[i].excl[1] / nr); }
    memcpy(g_rgp_s, g_rgp, sizeof g_rgp); qsort(g_rgp_s, RGP_N, sizeof *g_rgp_s, rgp_cmp);
    for (int i = 0; i < RGP_N && i < 80; i++) if (g_rgp_s[i].key) LOG("r1: RB PROF node vt %llx depth %d: calls/pass %.2f / %.2f, exclusive %.4f / %.4f ms per pass, inclusive %.4f / %.4f\n",
        (unsigned long long)g_rgp_s[i].key, g_rgp_s[i].dmin, g_rgp_s[i].n[0] / (double)np, g_rgp_s[i].n[1] / (double)nr, g_rgp_s[i].excl[0] / np, g_rgp_s[i].excl[1] / nr, g_rgp_s[i].incl[0] / np, g_rgp_s[i].incl[1] / nr);
    AcquireSRWLockExclusive(&g_rgpj_lock); memcpy(g_rgp_s, g_rgpj, sizeof g_rgpj); ReleaseSRWLockExclusive(&g_rgpj_lock); qsort(g_rgp_s, RGP_N, sizeof *g_rgp_s, rgp_cmpi);
    for (int i = 0; i < RGP_N && i < 60; i++) if (g_rgp_s[i].key) LOG("r1: RB PROF job vt %llx: jobs/pass %.2f / %.2f, worker ms per pass %.4f / %.4f\n",
        (unsigned long long)g_rgp_s[i].key, g_rgp_s[i].n[0] / (double)np, g_rgp_s[i].n[1] / (double)nr, g_rgp_s[i].incl[0] / np, g_rgp_s[i].incl[1] / nr);
}
/* ---- (rb crash, 2026-11-08) SSBU_RB_SRVDIAG=1 (TEST ONLY): the render dispatch crash of long matches (indirect call to 0x0529d74030444f4d
 * = the bytes "MOD0" at main + 8, f_71038156f0 <- nu::BindMaterialCommand dtor f_710381ee00 <- release f_7103813120 <- dispatch loop
 * 0x7103816180) and its sibling (nu::Instance deleting dtor f_71037c37a0 on a freed object, jemalloc bin 9 = 160 bytes = the size of
 * nu::ShaderResourceView_NX: "alloc check: BAD" with the free count growing) are a nu::InstanceRetainer<ShaderResourceView_NX> (table
 * at + 0x288 of the command's binding block, 0x28 each, count at + 0x508: + 0x10 the object, + 0x18 the address of a generation word,
 * + 0x20 its value when taken) whose object was already destroyed (its vtable is then nu::Instance 0x7105240a68, or garbage once the
 * memory is used again). Here: every retainer table of the block is checked before f_71038156f0 runs; the SRV destructors are logged
 * (object, thread, fight frame, pass kind, guest stack) in a ring, so a bad retainer names who destroyed its object and when.
 * SSBU_RB_SRVDIAG=2: a bad retainer is also left alone (its release is skipped: a leak of one reference instead of a double delete). */
static int g_sd_on, g_sd_fix; static ImportFn g_sd_orig_clear, g_sd_orig_dt[2];
#define SD_N 16384
#define SD_ST 10
typedef struct { uint64_t obj; long long ff; int phase, left; DWORD tid; uint64_t st[SD_ST]; } SdEv;
static SdEv g_sd_ev[SD_N]; static volatile LONG g_sd_n; static volatile LONG g_sd_bad, g_sd_checked;
static long long g_sd_kind[2][3];                    /* destructions: [main / other][pass kind: normal or real, re-run not last, re-run last] */
static void sd_stack(uint64_t *out, int n) {
    CONTEXT ctx; RtlCaptureContext(&ctx); uint64_t last = 0; int k = 0;
    for (int depth = 0; depth < 200 && k < n; depth++) {
        uint64_t g = guest_function_of(ctx.Rip);
        if (g && g != last) { out[k++] = g; last = g; }
        DWORD64 base; RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
        if (!rf) break;
        void *hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, rf, &ctx, &hd, &est, NULL);
        if (!ctx.Rip) break;
    }
    for (; k < n; k++) out[k] = 0;
}
static int sd_pk(void) { return g_ra_phase == 2 ? (g_rgs_left > 1 ? 1 : 2) : 0; }
static void sd_dt(Ctx *c, void *user) {
    int i = (int)(intptr_t)user;
    if (g_rg_ready) {
        LONG n = InterlockedIncrement(&g_sd_n) - 1; SdEv *e = &g_sd_ev[n % SD_N];
        e->obj = c->x[0]; e->ff = g_ff; e->phase = sd_pk(); e->left = g_rgs_left; e->tid = GetCurrentThreadId(); sd_stack(e->st, SD_ST);
        g_sd_kind[e->tid != g_rgp_main][e->phase]++;
    }
    g_sd_orig_dt[i](c);
}
static void sd_clear(Ctx *c, void *user) {
    (void)user;
    uint64_t b = c->x[0], vinst = GA(0x7105240a68ull), vlo = GA(0x7105000000ull), vhi = GA(0x7105400000ull);
    static const struct { uint32_t base, cnt; const char *what; } tb[3] = {{0x288, 0x508, "SRV"}, {0x510, 0x5b0, "UAV"}, {0, 0x280, "CB"}};
    InterlockedIncrement(&g_sd_checked);
    for (int t = 0; b && t < 3; t++) {
        uint64_t cnt = rd64(b + tb[t].cnt); if (cnt > 16) continue;
        for (uint64_t k = 0; k < cnt; k++) {
            uint64_t e = b + tb[t].base + 0x28 * k, gp = rd64(e + 0x18);
            if (!gp || rd64(gp) != rd64(e + 0x20)) continue;
            uint64_t o = rd64(e + 0x10); if (!o) continue;
            uint64_t vt = rd64(o);
            if (vt != vinst && vt >= vlo && vt < vhi && rd64(o + 8) == gp) continue;      /* alive, and still the object the retainer was taken on */
            LONG nb = InterlockedIncrement(&g_sd_bad);
            if (g_sd_on > 0 && nb <= 40) {
                LOG("r1: SRVDIAG BAD %ld: thread %lu (main %lu), fight frame %lld, pass kind %d (left %d): block %llx %s retainer %llu: object %llx vtable %llx%s, record %llx (gen %llx count %lld), gen word %llx = %llx\n",
                    nb, GetCurrentThreadId(), g_rgp_main, g_ff, sd_pk(), g_rgs_left, (unsigned long long)b, tb[t].what, (unsigned long long)k, (unsigned long long)o, (unsigned long long)vt,
                    vt == vinst ? " (destroyed: nu::Instance)" : " (garbage)", (unsigned long long)rd64(o + 8), (unsigned long long)(rd64(o + 8) ? rd64(rd64(o + 8)) : 0),
                    (long long)(rd64(o + 8) ? (int32_t)rd32(rd64(o + 8) + 8) : 0), (unsigned long long)gp, (unsigned long long)rd64(gp));
                LONG n = g_sd_n; int shown = 0;
                for (LONG j = n - 1; j >= 0 && j >= n - SD_N && shown < 2; j--) {
                    SdEv *d = &g_sd_ev[j % SD_N]; if (d->obj != o) continue; shown++;
                    LOG("r1: SRVDIAG   destroyed (%ld events ago) at fight frame %lld, pass kind %d (left %d), thread %lu: %llx %llx %llx %llx %llx %llx %llx %llx %llx %llx\n", n - 1 - j, d->ff, d->phase, d->left, d->tid,
                        (unsigned long long)d->st[0], (unsigned long long)d->st[1], (unsigned long long)d->st[2], (unsigned long long)d->st[3], (unsigned long long)d->st[4],
                        (unsigned long long)d->st[5], (unsigned long long)d->st[6], (unsigned long long)d->st[7], (unsigned long long)d->st[8], (unsigned long long)d->st[9]);
                }
                if (!shown) LOG("r1: SRVDIAG   (its destruction is not in the last %d logged)\n", SD_N);
                { uint64_t st[SD_ST]; sd_stack(st, SD_ST); LOG("r1: SRVDIAG   here: %llx %llx %llx %llx %llx %llx %llx %llx\n", (unsigned long long)st[0], (unsigned long long)st[1], (unsigned long long)st[2],
                    (unsigned long long)st[3], (unsigned long long)st[4], (unsigned long long)st[5], (unsigned long long)st[6], (unsigned long long)st[7]); }
            }
            if (g_sd_on >= 2 || g_sd_fix) wr64(e + 0x18, 0);   /* the release is skipped (a reference leaked instead of a double delete) */
        }
    }
    g_sd_orig_clear(c);
}
static int g_rgn_on; static void rgn_call(Ctx *c, int which, ImportFn orig);      /* (alloc crash) below */
/* the binding list a command block is filled from (FUN 0x7103817170: x0 block, [x1, x2) entries of 0x30, type at + 8 (1 = SRV), the object at + 0x18) */
static ImportFn g_sd_orig_fill; static volatile LONG g_sd_srcbad;
static void sd_fill(Ctx *c, void *user) {
    (void)user;
    uint64_t vinst = GA(0x7105240a68ull), vlo = GA(0x7105000000ull), vhi = GA(0x7105400000ull);
    for (uint64_t p = c->x[1], n = 0; p < c->x[2] && n < 64; p += 0x30, n++) {
        int32_t ty = (int32_t)rd32(p + 8); ty ^= ty >> 31;
        if (ty != 1) continue;
        uint64_t o = rd64(p + 0x18); if (!o) continue;
        uint64_t vt = rd64(o);
        if (vt != vinst && vt >= vlo && vt < vhi) continue;
        LONG nb = InterlockedIncrement(&g_sd_srcbad);
        if (nb <= 12) {
            uint64_t st[SD_ST]; sd_stack(st, SD_ST);
            LOG("r1: SRVDIAG SOURCE %ld: thread %lu, fight frame %lld, pass kind %d: binding list %llx..%llx entry %llu (%llx): SRV %llx vtable %llx, + 0x20 %llx + 0x28 %llx; caller %llx; stack %llx %llx %llx %llx %llx %llx %llx %llx %llx %llx\n",
                nb, GetCurrentThreadId(), g_ff, sd_pk(), (unsigned long long)c->x[1], (unsigned long long)c->x[2], (unsigned long long)n, (unsigned long long)p, (unsigned long long)o, (unsigned long long)vt,
                (unsigned long long)rd64(p + 0x20), (unsigned long long)rd64(p + 0x28), (unsigned long long)c->x[30],
                (unsigned long long)st[0], (unsigned long long)st[1], (unsigned long long)st[2], (unsigned long long)st[3], (unsigned long long)st[4], (unsigned long long)st[5], (unsigned long long)st[6], (unsigned long long)st[7], (unsigned long long)st[8], (unsigned long long)st[9]);
        }
    }
    if (g_rgn_on > 0) rgn_call(c, 0, g_sd_orig_fill); else g_sd_orig_fill(c);
}
/* the other filler (FUN 0x7103817f90, from the material's own list [[x1 + 8] + 0x70]): the block's SRV table checked after it ran */
static ImportFn g_sd_orig_fill2; static volatile LONG g_sd_srcbad2;
static void sd_fill2(Ctx *c, void *user) {
    (void)user;
    uint64_t b = c->x[0], a1 = c->x[1], a2 = c->x[2], lr = c->x[30];
    static struct { uint64_t l; long long ff[3]; } lt[4096];
    unsigned hh = (unsigned)((a1 * 0x9e3779b97f4a7c15ull) >> 52); int pk = sd_pk(); long long seen[3] = {-1, -1, -1};
    for (int j = 0; j < 8; j++) { unsigned s = (hh + (unsigned)j) & 4095; if (lt[s].l == a1 || !lt[s].l) { if (!lt[s].l) { lt[s].l = a1; lt[s].ff[0] = lt[s].ff[1] = lt[s].ff[2] = -1; } memcpy(seen, lt[s].ff, sizeof seen); lt[s].ff[pk] = g_ff; break; } }
    if (g_rgn_on > 0) rgn_call(c, 1, g_sd_orig_fill2); else g_sd_orig_fill2(c);
    uint64_t vinst = GA(0x7105240a68ull), vlo = GA(0x7105000000ull), vhi = GA(0x7105400000ull), cnt = rd64(b + 0x508);
    for (uint64_t k = 0; k < cnt && k < 16; k++) {
        uint64_t o = rd64(b + 0x288 + 0x28 * k + 0x10); if (!o) continue;
        uint64_t vt = rd64(o);
        if (vt != vinst && vt >= vlo && vt < vhi) continue;
        LONG nb = InterlockedIncrement(&g_sd_srcbad2);
        if (nb <= 12) {
            uint64_t st[SD_ST]; sd_stack(st, SD_ST);
            LOG("r1: SRVDIAG SOURCE2 %ld: thread %lu, fight frame %lld, pass kind %d: block %llx SRV retainer %llu: object %llx vtable %llx; list %llx..%llx; caller %llx; stack %llx %llx %llx %llx %llx %llx %llx %llx %llx %llx\n",
                nb, GetCurrentThreadId(), g_ff, sd_pk(), (unsigned long long)b, (unsigned long long)k, (unsigned long long)o, (unsigned long long)vt, (unsigned long long)a1, (unsigned long long)a2, (unsigned long long)lr,
                (unsigned long long)st[0], (unsigned long long)st[1], (unsigned long long)st[2], (unsigned long long)st[3], (unsigned long long)st[4], (unsigned long long)st[5], (unsigned long long)st[6], (unsigned long long)st[7], (unsigned long long)st[8], (unsigned long long)st[9]);
            LOG("r1: SRVDIAG   this list was filled last at fight frame %lld in a real pass, %lld in a re-run pass, %lld in a last re-run pass\n", seen[0], seen[1], seen[2]);
            {   /* SSBU_RB_SRVDIAG_WATCH=<the SSBU_HWWATCH command file>: from now on a data watchpoint on the dead entry (who writes it) */
                const char *wf = getenv("SSBU_RB_SRVDIAG_WATCH"); static int armed;
                for (uint64_t j = 0; wf && !armed && j < a2 && j < 16; j++) if (rd64(a1 + 0x30 * j + 0x18) == o) {
                    FILE *f = fopen(wf, "w"); if (f) { fprintf(f, "%llx 8 w\n", (unsigned long long)(a1 + 0x30 * j + 0x18)); fclose(f); armed = 1; LOG("r1: SRVDIAG   watch armed on %llx (list entry %llu)\n", (unsigned long long)(a1 + 0x30 * j + 0x18), (unsigned long long)j); } }
            }
            for (uint64_t j = 0; j < a2 && j < 16; j++) { uint64_t p = a1 + 0x30 * j, o2 = rd64(p + 0x18), gp = rd64(p + 0x20);
                LOG("r1: SRVDIAG   list entry %llu: %016llx type %d obj %llx vt %llx gen word %llx = %llx, taken %llx\n", (unsigned long long)j, (unsigned long long)rd64(p), (int)rd32(p + 8), (unsigned long long)o2,
                    (unsigned long long)(o2 ? rd64(o2) : 0), (unsigned long long)gp, (unsigned long long)(gp ? rd64(gp) : 0), (unsigned long long)rd64(p + 0x28)); }
        }
    }
}
/* ---- (alloc crash, 2026-11-09) SSBU_RB_RETAINGEN (default 1 with the snapshot ring; =0 off: as before). The two fillers of a command's
 * binding block (FUN 0x7103817170: list [x1, x2); FUN 0x7103817f90: list x1, x2 entries; entries of 0x30: + 8 type, 1 = SRV, 3 = UAV,
 * + 0x18 the object, + 0x20 the address of its record's generation word, + 0x28 the generation the list saw) make a retainer for each SRV /
 * UAV entry (table + 0x288 / + 0x510 of the block, 0x28 each, counts at + 0x508 / + 0x5b0): + 0x10 the object, + 0x18 its record
 * [object + 8], + 0x20 the record's CURRENT generation; and they add a reference ([record + 8] + 1) ONLY if the list's generation is still
 * the record's. The release (f_71038156f0) takes one away whenever the retainer's own generation is still the record's: so an entry
 * whose list generation is stale gives a retainer that takes away a reference it never added. In a game without rollback such an entry
 * does not exist. In re-run passes it does (the stale effect material lists, HANDOFF_RBCRASH: SRVDIAG showed "gen word 1, taken 0"):
 * - the view is dead: the release deletes it a second time (the RETAINFIX case above, caught there by its vtable);
 * - the view's memory and record were used again by a NEW view (jemalloc gives the freed 160 bytes back first): every check passes, the
 *   release takes away one of the new view's references, the new view is deleted while its texture still owns it, and the texture's
 *   destructor on the resource thread frees it again: heap broken, then crashes in a free (pair cssm12, B: nu::GraphicsDevice::Update
 *   thread, ResourceAdapterContract<Texture_NX> dtor 71037d4950 -> SRV dtor 71037df8b0 -> jemalloc free -> rtree read at 0x1fc00).
 * Here: such a retainer gets no record (+ 0x18 = 0, as the game's own retainer of a null object), so its release does nothing; the draw
 * path (0x7103812c6c) reads only + 0x10, so what a re-run pass draws is unchanged. Cost: 3 reads per SRV / UAV entry. */
static ImportFn g_rgn_orig[2]; static volatile LONG g_rgn_n[3], g_rgn_live[3], g_rgn_said;
/* ---- (TaskWorker1 crash f_7103817f90, 13.0.5 f_7103818540, 2026-12-16) SSBU_RB_RETAINNULL (default 1; =0 as before). The check above knows
 * that an entry is stale, but it ran the game's filler on it anyway, and the filler reads [[object + 8]] (0x710381812c .. 0x7103818134) for the
 * retainer's generation. That holds only while the dead view's 160 bytes are not used again: once another allocation owns them, object + 8 is
 * anything (0, 0xe6750c4ed, 0x2300000ec1 in the reports) and the read faults. The draw path (0x7103812c90) reads the same two words later.
 * Here: the filler gets a copy of the list in which a stale SRV / UAV entry is empty (object, record, generation 0). That is what the game
 * itself makes of a weak reference whose generation is no longer the record's: the filler and the draw path both test for a null object, and
 * the parameter setters (SRV 0x7103802d10 and its five sisters, UAV 0x7103801d80 ..) unbind the slot. The game's own list is not written:
 * the state a snapshot holds is the same with and without this. SSBU_RB_RETAINNULL_TEST=<hex>[,<n>] (TEST ONLY): a stale entry's object is replaced
 * by a block full of that value, as if its memory had been used again: with RETAINNULL=0 the game then dies like the reports;
 * with <n>, also the first live SRV entry of every n-th list filled in a re-run pass is taken as stale. */
static int g_rnl_on = 1; static uint64_t g_rnl_test, g_rnl_fake[32]; static int g_rnl_every; static volatile LONG g_rnl_seen;
static volatile LONG g_rnl_n, g_rnl_kind[3], g_rnl_said[3];    /* [0] dead, its memory not used again; [1] used again, the read would have worked; [2] it would have crashed */
static int rnl_readable(uint64_t a, size_t n) {
    MEMORY_BASIC_INFORMATION mi;
    if (a < 0x10000 || !VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) return 0;
    if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    return a + n <= (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
}
static void rnl_note(uint64_t o, uint64_t gp, uint64_t gen, uint64_t j) {
    if (InterlockedIncrement(&g_rnl_n) > 4096) return;        /* (a system call per entry: the first ones are enough) */
    uint64_t vt = 0, rec = 0; int k = 2;
    if (rnl_readable(o, 16)) { vt = rd64(o); rec = rd64(o + 8); k = rec == gp ? 0 : rnl_readable(rec, 8) ? 1 : 2; }
    InterlockedIncrement(&g_rnl_kind[k]);
    if (InterlockedIncrement(&g_rnl_said[k]) <= 8)
        LOG("r1: RB retainer null: fight frame %lld, pass kind %d, thread %lu: stale list entry %llu given as empty (object %llx vtable %llx record %llx; the list's record %llx = %llx, list saw %llx): %s\n",
            g_ff, sd_pk(), GetCurrentThreadId(), (unsigned long long)j, (unsigned long long)o, (unsigned long long)vt, (unsigned long long)rec, (unsigned long long)gp,
            (unsigned long long)(gp ? rd64(gp) : 0), (unsigned long long)gen, k == 0 ? "dead, its memory not used again" : k == 1 ? "its memory is USED AGAIN (readable)" : "its memory is USED AGAIN: the game would have CRASHED here");
}
static void rgn_call(Ctx *c, int which, ImportFn orig) {
    uint64_t b = c->x[0], l = c->x[1], n = which ? c->x[2] : (c->x[2] - c->x[1]) / 0x30;
    uint8_t no[64]; int any = 0, whole = n <= 64;
    if (n > 64) n = 64;                                   /* (the block holds 16 SRV + 4 UAV: more would be the game's own overflow stop) */
    for (uint64_t j = 0; j < n; j++) {
        uint64_t p = l + 0x30 * j; int32_t ty = (int32_t)rd32(p + 8); ty ^= ty >> 31;
        no[j] = 0;
        if (ty != 1 && ty != 3) continue;
        uint64_t o = rd64(p + 0x18), gp = rd64(p + 0x20);
        if (o && (!gp || rd64(gp) != rd64(p + 0x28))) { no[j] = 1; any = 1; }
    }
    if (g_rnl_every && !any && whole && sd_pk() && InterlockedIncrement(&g_rnl_seen) % g_rnl_every == 0)      /* (TEST ONLY) */
        for (uint64_t j = 0; j < n && !any; j++) if ((rd32(l + 0x30 * j + 8) == 1 || rd32(l + 0x30 * j + 8) == 0xfffffffeu) && rd64(l + 0x30 * j + 0x18)) no[j] = 1, any = 1;
    if (!any) { orig(c); return; }
    uint64_t cp[64 * 6];                                  /* (only with whole: the list as the filler gets it) */
    if (whole && (g_rnl_on || g_rnl_test)) {
        memcpy(cp, (void *)(uintptr_t)l, (size_t)n * 0x30);
        for (uint64_t j = 0; j < n; j++) if (no[j]) {
            uint64_t *e = cp + 6 * j;
            if (g_rnl_test) e[3] = (uint64_t)(uintptr_t)g_rnl_fake;
            if (g_rnl_on) { rnl_note(e[3], e[4], e[5], j); e[3] = e[4] = e[5] = 0; }
        }
        l = (uint64_t)(uintptr_t)cp; c->x[1] = l; if (!which) c->x[2] = l + n * 0x30;
        if (g_rnl_on) { InterlockedIncrement(&g_rgn_n[sd_pk()]); orig(c); return; }      /* (an empty retainer: no reference added, none taken away) */
    }
    uint64_t si = rd64(b + 0x508), ui = rd64(b + 0x5b0);
    orig(c);
    uint64_t vinst = GA(0x7105240a68ull), vlo = GA(0x7105000000ull), vhi = GA(0x7105400000ull);
    for (uint64_t j = 0; j < n; j++) {
        uint64_t p = l + 0x30 * j; int32_t ty = (int32_t)rd32(p + 8); ty ^= ty >> 31;
        if (ty != 1 && ty != 3) continue;
        uint64_t k = ty == 1 ? si++ : ui++;
        if (!no[j] || k >= (ty == 1 ? 16u : 4u)) continue;
        uint64_t e = b + (ty == 1 ? 0x288 : 0x510) + 0x28 * k, o = rd64(p + 0x18);
        if (rd64(e + 0x10) != o) continue;                /* (not the retainer made from this entry: left as it is) */
        uint64_t rec = rd64(e + 0x18), vt = rd64(o);
        int live = vt != vinst && vt >= vlo && vt < vhi && rd64(o + 8) == rec;      /* what RETAINFIX would have let through */
        int pk = sd_pk(); InterlockedIncrement(&g_rgn_n[pk]); if (live) InterlockedIncrement(&g_rgn_live[pk]);
        if (InterlockedIncrement(&g_rgn_said) <= 12)
            LOG("r1: RB retainer gen fix: fight frame %lld, pass kind %d, thread %lu: block %llx %s retainer %llu from a stale list entry (object %llx vtable %llx, gen word %llx = %llx, list saw %llx): no reference was added, so none is taken away%s\n",
                g_ff, pk, GetCurrentThreadId(), (unsigned long long)b, ty == 1 ? "SRV" : "UAV", (unsigned long long)k, (unsigned long long)o, (unsigned long long)vt, (unsigned long long)rd64(p + 0x20),
                (unsigned long long)(rd64(p + 0x20) ? rd64(rd64(p + 0x20)) : 0), (unsigned long long)rd64(p + 0x28), live ? " (the object looks ALIVE: a view made again in the same memory; RETAINFIX alone would have released it)" : "");
        wr64(e + 0x18, 0); wr64(e + 0x20, 0);
    }
}
static void rgn_hook0(Ctx *c, void *user) { (void)user; rgn_call(c, 0, g_rgn_orig[0]); }
static void rgn_hook1(Ctx *c, void *user) { (void)user; rgn_call(c, 1, g_rgn_orig[1]); }
/* (rb crash, 2026-11-08) SSBU_RB_RETAINFIX (default 1 with the snapshot ring; =0 off): the same check without the log, and such a retainer is
 * left alone: its object is dead (nu::Instance vtable, a vtable outside the image, or another record at + 8 = the memory was used again), so
 * the release could only delete it a second time. In a game without rollback such a retainer never exists (the game would crash), so this
 * changes nothing there. What it guards: a re-run pass builds commands from a material binding list (FUN 0x7103817f90 from 0x7103819dac,
 * a task worker job 71035ac050 -> 71035c6d40 -> 71035fb830) whose SRV entry (slot 5 of a 10-entry list) is a texture view that the
 * resource thread had destroyed (nu::ResourceAdapterContract<Texture_NX>, 2 .. 1700 frames before); real passes fill the same list
 * with a live view (the entry is rewritten by something a re-run pass skips: not found, see HANDOFF_RBCRASH). Cost: ~10 reads per block. */
static void sd_init(void) {
    static int once; if (once++) return;                 /* (run-ahead and the ring may both ask) */
    const char *e = getenv("SSBU_RB_SRVDIAG"); g_sd_on = e ? atoi(e) : 0;
    e = getenv("SSBU_RB_RETAINFIX"); g_sd_fix = !(e && e[0] == '0');
    e = getenv("SSBU_RB_RETAINGEN"); g_rgn_on = !(e && e[0] == '0');
    e = getenv("SSBU_RB_RETAINNULL"); g_rnl_on = !(e && e[0] == '0');
    e = getenv("SSBU_RB_RETAINNULL_TEST"); g_rnl_test = e && *e ? strtoull(e, NULL, 16) : 0;
    { const char *q = g_rnl_test ? strchr(e, ',') : NULL; g_rnl_every = q ? atoi(q + 1) : 0; }
    for (int i = 0; i < 32; i++) g_rnl_fake[i] = g_rnl_test;
    if (g_rgn_on) LOG("r1: RB stale list entries given as empty (SSBU_RB_RETAINNULL): %s\n", g_rnl_on ? "on" : "off");
    if (g_rnl_test) LOG("r1: TEST: the objects of stale list entries are replaced by a block full of %llx (SSBU_RB_RETAINNULL_TEST)\n", (unsigned long long)g_rnl_test);
    if (g_rgn_on && g_sd_on <= 0) {
        const char *hook_error(void); int a0 = hook_install(GA(0x7103817170ull), rgn_hook0, NULL, &g_rgn_orig[0]); if (!a0) LOG("r1: RB RETAINGEN / RETAINNULL, first filler: hook FAILED: %s\n", hook_error());
        int a1 = hook_install(GA(0x7103817f90ull), rgn_hook1, NULL, &g_rgn_orig[1]); if (!a1) LOG("r1: RB RETAINGEN / RETAINNULL, second filler: hook FAILED: %s\n", hook_error());
        LOG("r1: RB retainer gen fix (SSBU_RB_RETAINGEN): %s\n", a0 && a1 ? "on" : "hook FAILED"); }
    else if (g_rgn_on) LOG("r1: RB retainer gen fix (SSBU_RB_RETAINGEN): on (inside the SRVDIAG hooks)\n");
    if (g_sd_on <= 0) { if (g_sd_fix) LOG("r1: RB retainer fix (SSBU_RB_RETAINFIX): %s\n", hook_install(GA(0x71038156f0ull), sd_clear, NULL, &g_sd_orig_clear) ? "on" : "hook FAILED"); return; }
    hook_install(GA(0x7103817170ull), sd_fill, NULL, &g_sd_orig_fill);
    hook_install(GA(0x7103817f90ull), sd_fill2, NULL, &g_sd_orig_fill2);
    int a = hook_install(GA(0x71038156f0ull), sd_clear, NULL, &g_sd_orig_clear);
    int b = hook_install(GA(0x71037df7e0ull), sd_dt, (void *)0, &g_sd_orig_dt[0]), d = hook_install(GA(0x71037df8b0ull), sd_dt, (void *)1, &g_sd_orig_dt[1]);
    LOG("r1: SRVDIAG %d: retainer check %s, SRV destructors %s / %s\n", g_sd_on, a ? "hooked" : "FAILED", b ? "hooked" : "FAILED", d ? "hooked" : "FAILED");
}
static void sd_report(void) {
    if (g_rgn_on > 0 && (g_rgn_n[0] | g_rgn_n[1] | g_rgn_n[2])) LOG("r1: RB retainer gen fix: retainers from a stale list entry, per pass kind (normal or real / re-run / last re-run): %ld / %ld / %ld; of them on an object that looks alive (a view made again in the same memory): %ld / %ld / %ld\n",
        g_rgn_n[0], g_rgn_n[1], g_rgn_n[2], g_rgn_live[0], g_rgn_live[1], g_rgn_live[2]);
    if (g_rnl_n) LOG("r1: RB retainer null: %ld stale list entries given as empty; of the first 4096: dead %ld, memory used again %ld, WOULD HAVE CRASHED %ld\n", g_rnl_n, g_rnl_kind[0], g_rnl_kind[1], g_rnl_kind[2]);
    if (g_sd_fix && g_sd_bad) LOG("r1: RB retainer fix: %ld releases of a dead object skipped so far (%ld command blocks checked)\n", g_sd_bad, g_sd_checked);
    if (g_sd_on <= 0) return;
    LOG("r1: SRVDIAG report: %ld binding blocks checked, %ld bad retainers; SRV destructions in the fight %ld: main normal/real %lld, re-run %lld, last re-run %lld; other threads %lld / %lld / %lld\n",
        g_sd_checked, g_sd_bad, g_sd_n, g_sd_kind[0][0], g_sd_kind[0][1], g_sd_kind[0][2], g_sd_kind[1][0], g_sd_kind[1][1], g_sd_kind[1][2]);
}
static void rgs_lite_init(void) {
    const char *e = getenv("SSBU_RB_SIM_LITE"); g_rgs_lite = e ? atoi(e) : 0; g_rgs_prof = getenv("SSBU_RB_SIM_PROF") ? atoi(getenv("SSBU_RB_SIM_PROF")) : 0;
    if (g_rgs_prof == 2) rgp_init();
    sd_init();
    jl2_init();
    if (!g_rgs_lite && !g_rgs_prof) return;
    g_rgl_lo = GA(0x7103747270ull); g_rgl_hi = GA(0x710374e000ull);
    {   /* (rb crash, 2026-11-08, TEST) SSBU_RB_SIM_LITE_KEEP=<hex>,<hex>..: these callees run in every re-run pass although their group is in
         * the mask. Used to bisect the camera group for the dead texture view crash (SSBU_RB_SRVDIAG, SSBU_RB_RETAINFIX above): keeping
         * 7103864700, 7103619080, 71036186d0 or 7103618b80 left it; 710361d040 (0.05 ms per re-run pass) looked clean in 2 runs, then not
         * (2 of 4 runs with bad references): no single one of the five is the cause. Default: none kept. */
        const char *k = getenv("SSBU_RB_SIM_LITE_KEEP");
        for (const char *p = k; p && *p; ) { uint64_t a = strtoull(p, (char **)&p, 16); for (int i = 0; i < RGL_N; i++) if (g_rgl_h[i].a == a) { g_rgl_h[i].keep = 1; LOG("r1: RB SIM lite %llx: kept (not skipped)\n", (unsigned long long)a); } while (*p == ',' || *p == ' ') p++; if (!a) break; }
    }
    int ok = 0;
    for (int i = 0; i < RGL_N; i++) if ((g_rgs_prof || (g_rgs_lite & g_rgl_h[i].grp)) && hook_install(GA(g_rgl_h[i].a), rgs_lite_hook, &g_rgl_h[i], &g_rgl_h[i].orig)) ok++;
    LOG("r1: RB SIM logic-only re-run: skip mask %d, profile %d: %d hooks installed\n", g_rgs_lite, g_rgs_prof, ok);
}
static void jl2_report(void);
static void rgs_lite_report(void) {
    sd_report(); jl2_report();
    if (!g_rgs_lite && !g_rgs_prof) return;
    for (int i = 0; i < RGL_N; i++) if (g_rgl_h[i].orig) LOG("r1: RB SIM lite %llx (group %d): skipped %lld; timed real %lld calls %.4f ms/call, re-run %lld calls %.4f ms/call\n", (unsigned long long)g_rgl_h[i].a, g_rgl_h[i].grp, g_rgl_h[i].sk,
        g_rgl_h[i].n[0], g_rgl_h[i].n[0] ? g_rgl_h[i].ms[0] / g_rgl_h[i].n[0] : 0, g_rgl_h[i].n[1], g_rgl_h[i].n[1] ? g_rgl_h[i].ms[1] / g_rgl_h[i].n[1] : 0);
}
/* ---- SSBU_RB_SIM_VERIFY=1: every rollback, the whole tracked state is compared, not only the fighters' hash: at the load, a hash of the
 * NEWEST value of every page the newer slots changed; when the re-run is back at that pass, the same pages (and every page the re-run
 * wrote that the original window did not: against its value at the loaded state). Window pages and extras counted apart. */
static int g_rgv_on = -1; static uint8_t *g_rgv_in; static uint32_t *g_rgv_id; static uint64_t *g_rgv_h; static size_t g_rgv_n;
#define RGV_MAX (8u << 20)
static long long g_rgv_target = -1, g_rgv_from, g_rgv_runs, g_rgv_bad_runs, g_rgv_pages, g_rgv_diff[3];
static uint64_t rgv_hash(const uint8_t *p) {
    if (!p) return 0x9e3779b97f4a7c15ull;
    if (p == (uint8_t *)1) return 1;
    const uint64_t *q = (const uint64_t *)p; uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < PG / 8; i++) h = (h ^ q[i]) * 1099511628211ull + (h >> 29);
    return h;
}
static void rgvd_keep(size_t n, const uint8_t *src); static void rgvd_show(size_t n, uint32_t id, const uint8_t *now);
static uint8_t *rg_src_v(uint32_t id, uint32_t v) { uint32_t s = g_rg_idx[id]; g_rg_idx[id] = v; uint8_t *r = rg_src(id); g_rg_idx[id] = s; return r; }
static void rgv_bu_before(RgSlot *s) {                    /* (rb_blocks.c) the pages of one slot's logs, their newest value */
    BuLog *l = g_bu_log[s - g_rg];
    for (int c = 0; c < BU_CH; c++) for (size_t r = 0; r < l[c].nrec; r++) {
        uint32_t id = l[c].rec[r].id; if (g_rgv_in[id] || g_rgv_n >= RGV_MAX / 2) continue;
        g_rgv_in[id] = 1; g_rgv_id[g_rgv_n] = id; g_rgv_h[g_rgv_n] = rgv_hash(rg_src(id)); rgvd_keep(g_rgv_n, rg_src(id)); g_rgv_n++;
    }
}
static void rgv_before(int si, long long target) {        /* in r1_ring_load, before the undo logs are applied */
    if (g_rgv_on < 0) g_rgv_on = getenv("SSBU_RB_SIM_VERIFY") ? (atoi(getenv("SSBU_RB_SIM_VERIFY")) > 1 ? 2 : 1) : 0;
    if (!g_rgv_on) return;
    size_t tot = g_rg_n1 + g_rg_n2 + g_rg_nx;
    if (!g_rgv_in) { g_rgv_in = calloc(tot, 1); g_rgv_id = malloc((size_t)RGV_MAX * 4); g_rgv_h = malloc((size_t)RGV_MAX * 8); }
    g_rgv_n = 0;
    for (int i = g_rg_count - 1; i > si; i--) {
        RgSlot *s = rg_slot(i);
        if (g_bu) { rgv_bu_before(s); continue; }
        for (size_t n = 0; n < s->nent; n++) {
            uint32_t id = s->ent[2 * n]; if (g_rgv_in[id] || g_rgv_n >= RGV_MAX / 2) continue;
            g_rgv_in[id] = 1; g_rgv_id[g_rgv_n] = id; g_rgv_h[g_rgv_n] = rgv_hash(rg_src(id)); rgvd_keep(g_rgv_n, rg_src(id)); g_rgv_n++;
        }
    }
    g_rgv_target = target; g_rgv_from = rg_slot(si)->frame;
    { static int said; if (said++ < 5) LOG("r1: RB VERIFY armed: from %lld to %lld, %zu pages\n", g_rgv_from, target, g_rgv_n); }
}
/* (R2 round 3) SSBU_RB_SIM_VERIFY=2: for the first 12 rollbacks the original bytes of the compared pages are kept and every
 * differing page is printed: its address (where()), the number of differing 8-byte words, the first 4 (offset, original, re-run). */
#define RGVD_MAX 8192
static uint8_t *g_rgvd; static long long g_rgvd_lines;
static void rgvd_keep(size_t n, const uint8_t *src) {
    if (g_rgv_on < 2 || g_rgv_runs >= 12 || n >= RGVD_MAX) return;
    if (!g_rgvd) g_rgvd = VirtualAlloc(NULL, (size_t)RGVD_MAX * PG, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_rgvd) return;
    if (!src) memset(g_rgvd + n * PG, 0, PG); else if (src == (uint8_t *)1) memset(g_rgvd + n * PG, 0xdd, PG); else memcpy(g_rgvd + n * PG, src, PG);
}
static void rgvd_show(size_t n, uint32_t id, const uint8_t *now) {
    if (g_rgv_on < 2 || g_rgv_runs >= 12 || n >= RGVD_MAX || !g_rgvd || g_rgvd_lines > 6000) return;
    static uint8_t z[PG]; if (!now) now = z; if (now == (uint8_t *)1) return;
    const uint64_t *a = (const uint64_t *)(g_rgvd + n * PG), *b = (const uint64_t *)now; int nd = 0; char t[400]; int o = 0; t[0] = 0;
    for (int i = 0; i < PG / 8; i++) if (a[i] != b[i]) { nd++; if (nd <= 4 && o < 360) o += snprintf(t + o, sizeof t - o, " +%03x: %llx -> %llx", i * 8, (unsigned long long)a[i], (unsigned long long)b[i]); }
    g_rgvd_lines++;
    LOG("r1: RB VERIFY page %s (%p) rollback %lld: %d words differ;%s\n", where(rg_addr(id)), (void *)rg_addr(id), g_rgv_runs, nd, t);
}
static int rgv_kind(uint32_t id) { return id < g_rg_n1 ? 0 : id < g_rg_n1 + g_rg_n2 ? 1 : 2; }
/* differing pages by 64 KB block (where() name of the block), over every rollback: which memory is not reproduced */
#define RGV_NB 4096
static struct { uint64_t blk; long long n, runs; long long last; } g_rgv_b[RGV_NB]; static int g_rgv_nb;
static void rgv_note(uint32_t id) {
    uint64_t blk = (uint64_t)(uintptr_t)rg_addr(id) >> 16;
    for (int i = 0; i < g_rgv_nb; i++) if (g_rgv_b[i].blk == blk) { g_rgv_b[i].n++; if (g_rgv_b[i].last != g_rgv_runs) { g_rgv_b[i].runs++; g_rgv_b[i].last = g_rgv_runs; } return; }
    if (g_rgv_nb < RGV_NB) { g_rgv_b[g_rgv_nb].blk = blk; g_rgv_b[g_rgv_nb].n = 1; g_rgv_b[g_rgv_nb].runs = 1; g_rgv_b[g_rgv_nb].last = g_rgv_runs; g_rgv_nb++; }
}
static int rgv_cmpb(const void *a, const void *b) { long long x = ((const long long *)a)[1], y = ((const long long *)b)[1]; return x < y ? 1 : x > y ? -1 : 0; }
static void rgv_blocks_report(void) {
    if (!g_rgv_nb) return;
    qsort(g_rgv_b, (size_t)g_rgv_nb, sizeof g_rgv_b[0], rgv_cmpb);
    char b[3000]; int o = 0;
    for (int i = 0; i < g_rgv_nb && i < 40 && o < 2900; i++) o += snprintf(b + o, sizeof b - o, " [%s: %lld pages, %lld rollbacks]", where((uint8_t *)(uintptr_t)(g_rgv_b[i].blk << 16)), g_rgv_b[i].n, g_rgv_b[i].runs);
    b[o] = 0;
    LOG("r1: RB VERIFY differing 64 KB blocks (%d, the 40 largest):%s\n", g_rgv_nb, b);
}
static void rgv_after(void) {                               /* right after the capture of the re-run pass that reached the target */
    long long d[3] = {0, 0, 0}, pages = (long long)g_rgv_n; char first[400]; int o = 0; first[0] = 0;
    for (size_t n = 0; n < g_rgv_n; n++) {
        uint32_t id = g_rgv_id[n];
        if (rgv_hash(rg_src(id)) != g_rgv_h[n]) { int k = rgv_kind(id); d[k]++; rgv_note(id); rgvd_show(n, id, rg_src(id)); if (o < 330 && d[k] <= 3) o += snprintf(first + o, sizeof first - o, " %s", where(rg_addr(id))); }
    }
    size_t extra = 0;
    for (int i = 0; i < g_rg_count; i++) {                  /* pages the re-run wrote that the original window did not */
        RgSlot *s = rg_slot(i); if (s->frame <= g_rgv_from || s->frame > g_rgv_target) continue;
        if (g_bu) {
            BuLog *l = g_bu_log[s - g_rg]; static uint8_t was[PG]; int from = 0; while (from + 1 < g_rg_count && rg_slot(from)->frame < g_rgv_from) from++;
            for (int c = 0; c < BU_CH; c++) for (size_t r = 0; r < l[c].nrec; r++) {
                uint32_t id = l[c].rec[r].id; if (g_rgv_in[id] || g_rgv_n + extra >= RGV_MAX) continue;
                g_rgv_in[id] = 2; g_rgv_id[g_rgv_n + extra++] = id; pages++;
                if (rgv_hash(rg_src(id)) != rgv_hash(bu_value(id, from, was))) { int k = rgv_kind(id); d[k]++; rgv_note(id); if (o < 330 && d[k] <= 3) o += snprintf(first + o, sizeof first - o, " %s(re-run only)", where(rg_addr(id))); }
            }
            continue;
        }
        for (size_t n = 0; n < s->nent; n++) {
            uint32_t id = s->ent[2 * n]; if (g_rgv_in[id]) continue;
            if (g_rgv_n + extra >= RGV_MAX) continue;
            g_rgv_in[id] = 2; g_rgv_id[g_rgv_n + extra++] = id;
            pages++;
            if (rgv_hash(rg_src(id)) != rgv_hash(rg_src_v(id, s->ent[2 * n + 1]))) { int k = rgv_kind(id); d[k]++; rgv_note(id); if (o < 330 && d[k] <= 3) o += snprintf(first + o, sizeof first - o, " %s(re-run only)", where(rg_addr(id))); }
        }
    }
    for (size_t n = 0; n < g_rgv_n + extra; n++) g_rgv_in[g_rgv_id[n]] = 0;
    g_rgv_runs++; g_rgv_pages += pages; for (int k = 0; k < 3; k++) g_rgv_diff[k] += d[k];
    if (d[0] || d[1]) g_rgv_bad_runs++;
    if (d[0] || d[1] || d[2] || g_rgv_runs <= 5) LOG("r1: RB VERIFY rollback to %lld, back at %lld: %lld pages compared; differ: window 1 %lld, window 2 %lld, extras %lld;%s\n", g_rgv_from, g_rgv_target, pages, d[0], d[1], d[2], first);
    g_rgv_target = -1;
}
/* (round 11; DEFAULT ON from round 14, user decision 15/11; SSBU_RB_LASTLISTS=0 off) SSBU_RB_LASTLISTS: the LAST re-run pass kicks the preparation list A (SIM_SKIP bit 16 not applied to it): the real
 * pass after a rollback then prepares its picture from list A results of the frame before it, not of an older one (with LASTLITE every re-run
 * pass skipped it: the results came from the first re-run pass, or with SSBU_RB_KICKDEFER from the loaded state). The jobs run in the pacing
 * wait (H1 holds the workers to H2 as in a real pass); the deferred recapture (RECAP=7) is made after them. Simulation untouched (bit 16 is
 * proven exact in every re-run pass). */
static int g_rgs_lastlists = -1;
/* (0.2.80, feat/rb-smooth) SSBU_RB_LASTPIC=1 (default; 0 = the old way: LASTLITE + the LASTLISTS rule above): THE LAST RE-RUN PASS
 * PREPARES THE PICTURE OF THE REAL PASS AFTER IT. That real pass renders the state the last re-run pass left. With the camera group
 * skipped there (SIM_LITE 1, LASTLITE) its submission had 4 lists instead of 5 (SSBU_LAT_TRACE=2: "submission of 4 lists" in every
 * real pass after a rollback): nothing was drawn into the window texture, the present found a texture ~3 frames old and the
 * stale-picture guard (nvn_vk_draw.c SSBU_STALE_GUARD) showed the last picture again instead: ONE REPEATED PICTURE PER ROLLBACK
 * (pairs 02/12: 170-222 a match; OpenSmash, whose last re-run frame draws its picture: 0). Short bench, battle_field, 95 rollbacks:
 * stale pictures 95 with LASTLITE as before or with only the kicks below, 0 with the camera group run in the last re-run pass.
 * SSBU_RB_LASTPIC_LITE=<mask> (default 1 = camera): the lite groups the last re-run pass runs whole; SSBU_RB_LASTPIC_KICKS=<mask>
 * (default 48 = 16 | 32: lists A and B; 49 adds the preparation kick 1, as in a real pass): the kicks it makes, so that the lists
 * are prepared from that pass's own state, not from the loaded one. Kick 1 carries the cost and is not needed for the picture
 * (03/12, loop bench battle_field, one run each, base 511b957 6.45 / 6.44 ms: kicks 49 7.70, 17 7.66, 48 6.88 / 6.83, 16 6.88,
 * 32 6.91, 0 6.81 = the camera group alone ~+0.36; stale pictures 581 in the base, 0 with every mask; pair 150/10 with 48:
 * repeats 0 / 0, IDENTICAL). Kick 1 was skipped in the last re-run pass before 0.2.80 too. Simulation untouched: the camera and the preparation are
 * presentation (every re-run pass ran them before the 8 ms work, pairs IDENTICAL); the kicks' jobs run in the pacing wait, before
 * the deferred recapture (RECAP=7), as LASTLISTS' did. */
static int g_rgs_lastpic = -1, g_rgs_lastpic_kicks, g_rgs_lastpic_lt;
static void rgs_lastpic_init(void) {
    if (g_rgs_lastpic >= 0) return;
    const char *e = getenv("SSBU_RB_LASTPIC"); g_rgs_lastpic = !(e && e[0] == '0');
    e = getenv("SSBU_RB_LASTPIC_KICKS"); g_rgs_lastpic_kicks = e && *e ? (int)strtol(e, NULL, 0) : 48;
    e = getenv("SSBU_RB_LASTPIC_LITE"); g_rgs_lastpic_lt = e && *e ? (int)strtol(e, NULL, 0) : 1;
}
static int rgs_lastpic_lite(void) { rgs_lastpic_init(); return g_rgs_lastpic ? g_rgs_lastpic_lt : 0; }
static int rgs_skip_now(void) {
    if (!(g_rgs_on > 0 && g_ra_phase == 2 && (g_rgs_left > 1 || g_rgs_lastlite))) return 0;
    if (g_rgs_left <= 1) {
        rgs_lastpic_init();
        if (g_rgs_lastpic) return g_rgs_skip & ~g_rgs_lastpic_kicks;
        if (g_rgs_lastlists < 0) { const char *e = getenv("SSBU_RB_LASTLISTS"); g_rgs_lastlists = e && *e ? atoi(e) > 0 : 1; } if (g_rgs_lastlists) return g_rgs_skip & ~16; }
    return g_rgs_skip;
}
static int rgs_poll(void) { g_rgs_polls_cur++; return g_ra_phase == 2; }    /* a re-run pass: the input sequence waits */
static void rgs_pad(uint64_t *b, int *lx, int *ly, int *rx, int *ry) {
    if (rbg_on()) { rbg_pad(0, b, lx, ly, rx, ry); return; }      /* R3 */
    long long p = g_rgs_next; int x = (int)(p & 255);
    if (g_ra_phase == 2) {
        if (g_rgs_padf[x] == p) { PadRec r = g_rgs_pad[x]; *b = r.b; *lx = r.lx; *ly = r.ly; *rx = r.rx; *ry = r.ry; } else g_rgs_padmiss++;
    } else { PadRec r = {*b, *lx, *ly, *rx, *ry}; g_rgs_pad[x] = r; g_rgs_padf[x] = p; }
}
static int cmp_d(const void *a, const void *b);
static double rg_pct(const double *v, int n, int p) {
    if (g_rep_win > 0 && n > g_rep_win) { v += n - g_rep_win; n = g_rep_win; }      /* (stability phase) periodic report: the newest samples */
    if (n <= 0) return 0;
    double *w = malloc((size_t)n * sizeof *w); memcpy(w, v, (size_t)n * sizeof *w); qsort(w, (size_t)n, sizeof *w, cmp_d);
    double r = w[(size_t)n * p / 100 < (size_t)n ? (size_t)n * p / 100 : (size_t)n - 1]; free(w); return r;
}
static double rg_mean(const double *v, int n) { double s = 0; for (int i = 0; i < n; i++) s += v[i]; return n ? s / n : 0; }
/* (TEST ONLY) the lists of the page audit and of the skipped captures, at the end of a match and of a bench run: the process may end with neither a report */
void r1_ring_lists(void) { if (g_rg_ready) { ma_open(); ma_report(); skw_report(); } }
static void rgs_report(void) {
    ls_report();                                          /* R4 */
    if (!g_rg_ready) { if (rbg_on()) rbg_report(); return; }      /* (hs14: a match without the ring has its report at the exit too) */
    rbg_report(); tls_report(); rg_tls_free_report();
    ma_open(); ma_report(); skw_report();
    LOG("r1: RING memory (hs14, fix %s): captures given up for lack of pool memory %lld (pages put back and marked again), old states freed early %lld, captures skipped to keep the oldest needed state %lld; test refusals %lld\n",
        g_rg_poolfix ? "on" : "OFF", g_rg_short_n, g_rg_freed_slots, g_rg_skip_full, g_rg_tp_refused);
    int n = g_rgc_n; double pg = 0, xp = 0; for (int i = 0; i < n; i++) { pg += (double)g_rgc_pg[i]; xp += (double)g_rgc_xp[i]; }
    if (tbl_lazy_on()) LOG("r1: RING tables committed on first access (SSBU_RB_TBL_LAZY): %lld pieces of 64 KB (%.1f MB), %lld refused\n", (long long)g_tbl_commits, g_tbl_commits / 16.0, (long long)g_tbl_fail);
    LOG("r1: RING stack write watch: %lld calls, %.4f ms each, %.1f pages each; ranges not watched %lld; SPs in no registered stack %lld\n",
        g_sw_calls, g_sw_calls ? g_sw_ms / g_sw_calls : 0.0, g_sw_calls ? (double)g_sw_pages / g_sw_calls : 0.0, g_sw_fail, g_sw_badsp);
    LOG("r1: RING stack questions (SSBU_RB_STKSKIP=%d): asked %lld, skipped (owner thread not run since) %lld, control: would skip %lld with %lld pages written (must be 0), cycle-time failures %lld; per question round asked %.1f skipped %.1f\n",
        g_sk_on, g_sk_asked, g_sk_skipped, g_sk_ctl_n, g_sk_ctl_pages, g_sk_qfail, g_sw_calls ? (double)g_sk_asked / g_sw_calls : 0.0, g_sw_calls ? (double)(g_sk_skipped + g_sk_ctl_n) / g_sw_calls : 0.0);
    LOG("r1: RING report: %lld captures (%lld skipped: a thread not at a wait), %lld loads, %u pool buffers made (%.1f MB), %u free; log overflows %lld\n",
        g_rg_caps, g_rg_cap_fail, g_rg_loads, g_rg_bump, g_rg_bump * (double)PG / 1048576.0, g_rg_nfree, g_rg_overflow);
    if (g_lb_cowrun) LOG("r1: SHADOW COW so far: %lld pages copied at their first write (%.1f MB; %lld by faults, %lld by host writes / commits), %lld left as they were by loads; faults %lld: %.1f ms in all, longest %.2f ms; by time after the base: <1 s %lld (%.1f ms), 1-5 s %lld (%.1f ms), 5-30 s %lld (%.1f ms), later %lld (%.1f ms)\n",
        (long long)g_lb_copied, g_lb_copied * (double)PG / 1048576.0, (long long)g_lb_by_fault, (long long)g_lb_by_hook, g_lb_kept, (long long)g_lbs_flt_n, g_lbs_flt_us / 1000.0, g_lbs_flt_max_us / 1000.0,
        (long long)g_lbs_tb_n[0], g_lbs_tb_us[0] / 1000.0, (long long)g_lbs_tb_n[1], g_lbs_tb_us[1] / 1000.0, (long long)g_lbs_tb_n[2], g_lbs_tb_us[2] / 1000.0, (long long)g_lbs_tb_n[3], g_lbs_tb_us[3] / 1000.0);
    { void cxxrt_readable_report(FILE *out); if (g_log) cxxrt_readable_report(g_log); }      /* (rb-8ms) the C++ runtime's VirtualQuery count */
    for (int q = 0; q < 2; q++) if (g_ck_n[q]) { double m = (double)g_ck_n[q], *t = g_ck_t[q]; long long *b = g_ck_b[q];
        LOG("r1: RING saves %s: %lld, mean %.3f ms: hold %.3f (longest %.2f, over 0.5 ms %lld), questions + extras %.3f, stacks %.3f, marks %.3f, copy %.3f, fibers %.3f, command buffers %.3f, registers %.3f, let go %.3f; each: %.0f pages looked at (%.0f unchanged), %.0f blocks compared, %.0f kept\n",
            q ? "after a rollback" : "of a normal frame", g_ck_n[q], t[0] / m, t[1] / m, g_ck_hm[q], g_ck_h1[q], t[2] / m, t[3] / m, t[4] / m, t[5] / m, t[6] / m, t[7] / m, t[8] / m, t[9] / m, b[0] / m, b[3] / m, b[1] / m, b[2] / m); }
    LOG("r1: RING capture sweep part (means ms): extras + write watch questions %.4f, stack write watch %.4f, sweep + undo log + queue %.4f (%lld captures)\n", g_cqn ? g_cq[0] / g_cqn : 0.0, g_cqn ? g_cq[1] / g_cqn : 0.0, g_cqn ? g_cq[2] / g_cqn : 0.0, g_cqn);
    LOG("r1: RING sweeps on the copy threads (SSBU_RB_PSWEEP): %lld, a list full (rest swept on main) %lld\n", g_psw_runs, g_psw_fallback);
    LOG("r1: RING loads right after a capture with the threads kept held: %lld (threads kept at the same wait: %lld); fibers %d (last); stale fiber-block notes refused %lld\n", g_rg_kept_n, g_rg_kept_same, g_nfib, g_r1_fls_stale);
    if (g_hold_par_fast + g_hold_par_ok + g_hold_par_back) LOG("r1: HOLDPAR (round 9): threads held in the first pass %lld (same wait, same place) + %lld (asked), let go to the usual loop %lld\n", g_hold_par_fast, g_hold_par_ok, g_hold_par_back);
    LOG("r1: KEEP: sound threads kept suspended from a load to the last re-run pass %lld; kept after a second try %lld; not kept (suspended outside a system call) %lld; worker wake-ups without the event lock %lld\n", g_snd_keeps, g_keep_settled, g_keep_unsafe, g_wake_nolock);
    LOG("r1: RING capture: median %.3f mean %.3f p99 %.3f ms; parts (means): hold %.3f, sweep + undo log %.3f, page copy (parallel) %.3f, fibers + threads + command buffers + let go %.3f; pages %.0f + extras %.0f mean (%.1f MB)\n",
        rg_pct(g_rgc[0], n, 50), rg_mean(g_rgc[0], n), rg_pct(g_rgc[0], n, 99), rg_mean(g_rgc[1], n), rg_mean(g_rgc[2], n), rg_mean(g_rgc[3], n), rg_mean(g_rgc[4], n), n ? pg / n : 0, n ? xp / n : 0, n ? (pg + xp) / n * PG / 1048576.0 : 0);
    LOG("r1: RING extras (write watch %s): %zu pages in %d ranges (%d pieces, %d watched); captures %lld: %.3f ms, %.1f pages to compare each, ranges not watched %lld; loads %lld: %.3f ms, %.1f pages to copy each, ranges not watched %lld\n",
        g_rgx_ww > 0 ? "on" : "OFF", g_rg_nx, g_nx, g_rgx_nsub, g_rgx_nww, g_rgx_n[0], g_rgx_n[0] ? g_rgx_ms[0] / g_rgx_n[0] : 0.0, g_rgx_n[0] ? (double)g_rgx_pages[0] / g_rgx_n[0] : 0.0, g_rgx_fallback[0],
        g_rgx_n[1], g_rgx_n[1] ? g_rgx_ms[1] / g_rgx_n[1] : 0.0, g_rgx_n[1] ? (double)g_rgx_pages[1] / g_rgx_n[1] : 0.0, g_rgx_fallback[1]);
    {   long long w = 0; for (int q = 0; q < 9; q++) w += g_cp_wrote[q];
        long long l = 0; for (int q = 0; q < 9; q++) l += g_cp_lines[q];
        LOG("r1: RING loads (net3, SSBU_RB_LOADCMP): pages to load %lld, of them written (they differed) %lld (%.1f%%); 64-byte lines written (LOADCMP=2) %lld (%.1f%% of the lines to load, %.1f per page written)\n", g_rg_ldpg, w, g_rg_ldpg ? 100.0 * (double)w / (double)g_rg_ldpg : 0.0,
            l, g_rg_ldpg ? 100.0 * (double)l / (double)(g_rg_ldpg * 64) : 0.0, w ? (double)l / (double)w : 0.0); }
    if (g_cph) { long long sk = 0, ck = 0; for (int q = 0; q < 9; q++) { sk += g_cph_skip[q]; ck += g_cph_chk[q]; }
        LOG("r1: RING loads (SSBU_RB_LOADHASH): pages to load %lld, hashed %lld (%.1f%%), skipped as already holding the value %lld (%.1f%% of the pages to load)\n", g_rg_ldpg, ck, g_rg_ldpg ? 100.0 * (double)ck / (double)g_rg_ldpg : 0.0, sk, g_rg_ldpg ? 100.0 * (double)sk / (double)g_rg_ldpg : 0.0);
        if (g_lh_hash_ms_x1000) LOG("r1: RING loads (SSBU_RB_LHMAIN): main's hashing %.3f ms per load\n", g_rg_loads ? g_lh_hash_ms_x1000 / 1000.0 / (double)g_rg_loads : 0.0);
        if (g_cph_dedup) LOG("r1: RING captures (SSBU_RB_LOADHASH bit 2): pages written with the same bytes, not kept %lld; kept %lld (%.1f%% not kept)\n", g_rg_dedup_n, g_rg_dedup_kept, g_rg_dedup_n + g_rg_dedup_kept ? 100.0 * (double)g_rg_dedup_n / (double)(g_rg_dedup_n + g_rg_dedup_kept) : 0.0); }
    LOG("r1: RING loads: pages committed again (freed by the game after the loaded frame) %lld; pages decommitted at the loaded frame and committed since, zeroed %lld; task worker wake-ups given again %lld; resource loader / inflater woken after a load (SSBU_RB_LOADERWAKE) %lld / %lld\n", g_rg_recommit, g_rg_rezero, g_rg_rewake, g_rg_ldwake[0], g_rg_ldwake[1]);
    LOG("r1: RING loads: render dispatch condition waits woken again (SSBU_RB_CVWAKE) %lld\n", g_rg_cvwake);
    { long long os_lost_wakeups(long long *cv_slices); long long cs = 0, le = os_lost_wakeups(&cs); LOG("r1: OS waits (SSBU_OS_WAITSLICE): event wake-ups lost and found again after a slice %lld; condition waits ended by a slice %lld\n", le, cs); }
    { long long nvn_r1_render_pause_stats(long long *broken, long long *stale); long long br = 0, sl = 0, pn = nvn_r1_render_pause_stats(&br, &sl);
      { void nvn_r1_snap_stats(long long *v); long long v[7] = {0}; nvn_r1_snap_stats(v);
        LOG("r1: SSBU_RB_LOADSNAP: %lld loads made a snapshot (%.1f pool pages, %.3f ms mean), %lld waited for the render thread instead; stale replays: %lld reads from guest memory, %lld page parts from the snapshot, %lld writes followed; =5: %lld slots filled by the copy\n",
            v[0], v[0] ? (double)v[1] / v[0] : 0.0, g_rg_sn_n ? g_rg_sn_ms / g_rg_sn_n : 0.0, v[2], v[3], v[4], v[5], v[6]); }
      rc_report();
      mo_report();
      if (g_rg_sn_n) LOG("r1: SSBU_RB_LOADSNAP=3: pages per snapshot copied by the helpers during the sweep %.1f, by main after it %.1f\n", (double)g_rg_sn_helppg / g_rg_sn_n, (double)g_rg_sn_mainpg / g_rg_sn_n);
      LOG("r1: render pauses (SSBU_RB_RPAUSE) %lld, ended by a wait for the render thread %lld, started with submissions still queued %lld\n", pn, br, sl); }
    for (int k = 0; k < 9; k++) { g_ln_pg += g_ln_kpg[k]; g_ln_lines += g_ln_klines[k]; g_ln_host += g_ln_khost[k]; g_ln_zero += g_ln_kzero[k]; g_ln_kpg[k] = g_ln_klines[k] = g_ln_khost[k] = g_ln_kzero[k] = 0; }
    if (g_bu) bu_report();
    if (g_bt_folds) LOG("r1: RING block marks: %lld sweeps, %.4f ms each on main to empty the table; a sweep: %.0f pages of the table, %.0f pages of the game marked, %.0f blocks, %.1f next pages\n",
        g_bt_folds, g_bt_ms / (double)g_bt_folds, (double)g_bt_tpages / (double)g_bt_folds, (double)g_bt_marked / (double)g_bt_folds, (double)g_bt_blocks / (double)g_bt_folds, (double)g_bt_spills / (double)g_bt_folds);
    if (g_ln_loads + g_ln_fall) LOG("r1: RING line loads (SSBU_RB_LINES): %lld loads by lines, %lld whole (an older frame than the last load or not possible); pages: by lines %lld (%.1f lines each), whole: written by other writers %lld, no block mark %lld, other %lld; lines written by main (=2) in %lld loads\n",
        g_ln_loads, g_ln_fall, g_ln_pg, g_ln_pg ? (double)g_ln_lines / (double)g_ln_pg : 0.0, g_ln_host, g_ln_zero, g_ln_whole, g_ln_main);
    if (g_ln_check) LOG("r1: RING LINES CHECK (SSBU_RB_LINES_CHECK): %lld pages checked, %lld with a line that differed and had no mark (%lld lines)\n", (long long)g_ln_chk_pg, (long long)g_ln_chk_bad, (long long)g_ln_chk_badl);
    rg_ldclass_report();
    rg_trap_report();
    if (g_bt_early_n) LOG("r1: RING load: the table emptied before the snapshot (SSBU_RB_LOADFOLD), %lld loads, %.4f ms each (in \"up to the questions\")\n", g_bt_early_n, g_bt_early_ms / (double)g_bt_early_n);
    if (g_lsw_n) LOG("r1: RING load sweep parts (means ms, %lld loads): up to the questions (snapshot start) %.4f, write-watch questions (rg_pww) %.4f, line-load set-up %.4f, stack write watch %.4f, mark sweep %.4f, extras %.4f\n",
        g_lsw_n, g_lsw[0] / g_lsw_n, g_lsw[1] / g_lsw_n, g_lsw[2] / g_lsw_n, g_lsw[3] / g_lsw_n, g_lsw[4] / g_lsw_n, g_lsw[5] / g_lsw_n);
    if (g_ldp_n) LOG("r1: RING load parts (means ms): sweep (write watch questions, marks, extras) %.3f, page list %.3f, copy %.3f (%lld loads; SSBU_RB_LOADPIPE: %lld piped, main waited %.3f ms for their first part after its sweep; SSBU_RB_LOADSYNC: %lld waits for the render thread, %.3f ms mean)\n", g_ldp[0] / g_ldp_n, g_ldp[1] / g_ldp_n, g_ldp[2] / g_ldp_n, g_ldp_n, g_rg_lp_n, g_rg_lp_n ? g_rg_lp_wait / g_rg_lp_n : 0.0, g_rg_ls_n, g_rg_ls_n ? g_rg_ls_ms / g_rg_ls_n : 0.0);
    for (int k = 0; k < RG_MAXSLOT; k++) {
        int m = g_rgl_n[k]; if (!m) continue;
        static double v[RG_NL], h[RG_NL], cpy[RG_NL]; double p = 0;
        for (int i = 0; i < m; i++) { v[i] = g_rgl[k][i][0]; h[i] = g_rgl[k][i][1]; cpy[i] = g_rgl[k][i][2]; p += (double)g_rgl_pg[k][i]; }
        LOG("r1: RING load k %d (%d): median %.3f mean %.3f p99 %.3f ms (hold %.3f, undo + page copy %.3f, rest %.3f); pages to load %.0f mean (%.1f MB)\n",
            k, m, rg_pct(v, m, 50), rg_mean(v, m), rg_pct(v, m, 99), rg_mean(h, m), rg_mean(cpy, m), rg_mean(v, m) - rg_mean(h, m) - rg_mean(cpy, m), p / m, p / m * PG / 1048576.0);
    }
    if (g_rgs_on > 0) {
        if (g_rgv_on > 0) rgv_blocks_report();
        if (g_rgv_on > 0) LOG("r1: RB VERIFY: %lld rollbacks checked, %lld with window pages differing; pages compared %lld; differ: window 1 %lld, window 2 %lld, extras %lld\n", g_rgv_runs, g_rgv_bad_runs, g_rgv_pages, g_rgv_diff[0], g_rgv_diff[1], g_rgv_diff[2]);
        rgs_lite_report();
        if (g_rgpg_on > 0) {
            static struct { uint64_t blk; long long n[3]; } c[RGPG_N]; memcpy(c, g_rgpg, sizeof c);
            for (int i = 0; i < RGPG_N; i++) for (int j = i + 1; j < RGPG_N; j++) if (c[j].n[0] > c[i].n[0]) { uint64_t b = c[i].blk; long long n0 = c[i].n[0], n1 = c[i].n[1], n2 = c[i].n[2]; c[i] = c[j]; c[j].blk = b; c[j].n[0] = n0; c[j].n[1] = n1; c[j].n[2] = n2; }
            double t0 = 0, t1 = 0; for (int i = 0; i < RGPG_N; i++) { t0 += c[i].n[0]; t1 += c[i].n[1]; }
            LOG("r1: RB PAGES in NVN memory pools (%d pools): per capture real %.0f, last re-run %.0f; per load %.0f of %.0f\n", (int)g_npool, g_rgpg_pool[0] / (double)(g_rgpg_caps[0] ? g_rgpg_caps[0] : 1), g_rgpg_pool[2] / (double)(g_rgpg_caps[2] ? g_rgpg_caps[2] : 1), g_rgpg_ldpool / (double)(g_rgpg_lds ? g_rgpg_lds : 1), g_rgpg_ldn / (double)(g_rgpg_lds ? g_rgpg_lds : 1));
            LOG("r1: RB PAGES captures real %lld / re-run skipped %lld / last re-run %lld; pages per capture real %.0f, re-run skipped %.0f\n", g_rgpg_caps[0], g_rgpg_caps[1], g_rgpg_caps[2], t0 / (g_rgpg_caps[0] ? g_rgpg_caps[0] : 1), t1 / (g_rgpg_caps[1] ? g_rgpg_caps[1] : 1));
            for (int i = 0; i < 60 && c[i].n[0]; i++) LOG("r1: RB PAGES block %s (1 MB): per capture real %.1f, re-run skipped %.1f, last re-run %.1f\n", where((uint8_t *)(uintptr_t)(c[i].blk << 20)),
                c[i].n[0] / (double)(g_rgpg_caps[0] ? g_rgpg_caps[0] : 1), c[i].n[1] / (double)(g_rgpg_caps[1] ? g_rgpg_caps[1] : 1), c[i].n[2] / (double)(g_rgpg_caps[2] ? g_rgpg_caps[2] : 1));
        }
        rgp_report();
        LOG("r1: RB SIM: %lld rollbacks (k: 1 %lld, 2 %lld, 3 %lld, 4 %lld, 5 %lld, 6 %lld, 7 %lld), captures failed %lld, re-run pads missing %lld, passes with more than one poll %lld\n",
            g_rgs_done, g_rgs_ksum[1], g_rgs_ksum[2], g_rgs_ksum[3], g_rgs_ksum[4], g_rgs_ksum[5], g_rgs_ksum[6], g_rgs_ksum[7], g_rgs_nocap, g_rgs_padmiss, g_rgs_multi);
        LOG("r1: RB SIM passes (safe point to safe point, without the capture / load): real %lld mean %.3f median %.3f ms; re-run %lld mean %.3f median %.3f ms (kick skip mask in re-run passes but the last: %d)\n",
            g_rgs_npass[0], g_rgs_npass[0] ? g_rgs_pass[0] / g_rgs_npass[0] : 0, rg_pct(g_rgs_pass_v[0], g_rgs_pass_nv[0], 50), g_rgs_npass[1], g_rgs_npass[1] ? g_rgs_pass[1] / g_rgs_npass[1] : 0, rg_pct(g_rgs_pass_v[1], g_rgs_pass_nv[1], 50), g_rgs_skip);
        LOG("r1: RB SIM main-thread CPU per pass (safe point to safe point, without the capture / load; QueryThreadCycleTime): real %.3f, re-run %.3f million cycles (re-run but the last %.3f, the last %.3f)\n",
            g_rgs_npass[0] ? g_rgs_cyc[0] / g_rgs_npass[0] / 1e6 : 0, g_rgs_npass[1] ? g_rgs_cyc[1] / g_rgs_npass[1] / 1e6 : 0, g_rgs_npl[0] ? g_rgs_cycl[0] / g_rgs_npl[0] / 1e6 : 0, g_rgs_npl[1] ? g_rgs_cycl[1] / g_rgs_npl[1] / 1e6 : 0);
        LOG("r1: RB SIM re-run passes by place (ms / M cycles / n): first after the load %.3f / %.3f / %.0f, middle %.3f / %.3f / %.0f, last %.3f / %.3f / %.0f, first after a test reload %.3f / %.3f / %.0f; H1 let go in the load %lld (SSBU_RB_H1LOAD); list kicks kept %lld, made at the early go %lld, after H2 %lld, dropped by loads %lld, SP moved %d, over %lld (SSBU_RB_KICKDEFER)\n",
            g_rgs_ct[0][2] ? g_rgs_ct[0][0] / g_rgs_ct[0][2] : 0, g_rgs_ct[0][2] ? g_rgs_ct[0][1] / g_rgs_ct[0][2] / 1e6 : 0, g_rgs_ct[0][2], g_rgs_ct[1][2] ? g_rgs_ct[1][0] / g_rgs_ct[1][2] : 0, g_rgs_ct[1][2] ? g_rgs_ct[1][1] / g_rgs_ct[1][2] / 1e6 : 0, g_rgs_ct[1][2],
            g_rgs_ct[2][2] ? g_rgs_ct[2][0] / g_rgs_ct[2][2] : 0, g_rgs_ct[2][2] ? g_rgs_ct[2][1] / g_rgs_ct[2][2] / 1e6 : 0, g_rgs_ct[2][2], g_rgs_ct[3][2] ? g_rgs_ct[3][0] / g_rgs_ct[3][2] : 0, g_rgs_ct[3][2] ? g_rgs_ct[3][1] / g_rgs_ct[3][2] / 1e6 : 0, g_rgs_ct[3][2], g_rg_h1early, g_ra_kd_n, g_ra_kd_early, g_ra_kd_late, g_ra_kd_drop, g_ra_kd_sp, g_ra_kd_over);
        LOG("r1: RB SIM re-run passes but the last (the replayed frames a rollback pays for): %lld mean %.3f median %.3f ms; last re-run passes %lld mean %.3f median %.3f ms\n", g_rgs_npl[0], g_rgs_npl[0] ? g_rgs_pl[0] / g_rgs_npl[0] : 0, rg_pct(g_rgs_plv[0], g_rgs_nplv[0], 50), g_rgs_npl[1], g_rgs_npl[1] ? g_rgs_pl[1] / g_rgs_npl[1] : 0, rg_pct(g_rgs_plv[1], g_rgs_nplv[1], 50));
        for (int k = 0; k < 3; k++) if (g_rapn[k]) LOG("r1: RB SIM %s passes (%lld), means ms: pass start -> poll %.3f, poll -> frame end %.3f, frame end call %.3f, frame end -> safe point %.3f\n",
            k == 0 ? "real" : k == 1 ? "re-run (not the last)" : "re-run (the last)", g_rapn[k], g_rap[k][0] / g_rapn[k], g_rap[k][1] / g_rapn[k], g_rap[k][2] / g_rapn[k], g_rap[k][3] / g_rapn[k]);
    }
}

/* ---------------------------------------------------------------- (rb-8ms 13/11) SSBU_RB_JOBLOG=2 (TEST ONLY): the lost-render-jobs freeze
 * An event ring (host memory, never rolled back) of the render submission: f_710384f560 (frame start: the expected count [list + 0x1400]
 * into slot [obj + 0x1d20]), f_7103815cb0 (a job pushed into the render dispatch queue, count [q + 0x1468]), f_7103815da0 (a job taken
 * by a render dispatch thread), f_710384f820 (a job done: slot + 0x18a8), f_710384f460 (main's wait), plus the ring's captures, pre-holds
 * and loads; dumped at the first UNSTICK. And at every load: each thread held as "at the same wait as at the capture" whose guest SP is
 * NOT the capture's (the same import from the same SDK wrapper, e.g. any std::condition_variable wait, at another depth). */
typedef struct { double t; uint32_t tid; int16_t kind, ph; long long fr; uint64_t a, b, c, d; } Jl2Ev;
#define JL2_N 16384
static uint64_t g_jl2_site[32][4]; static int g_jl2_nsite;
static Jl2Ev g_jl2[JL2_N]; static volatile LONG64 g_jl2_n; static int g_jl2_on = -1; static long long g_jl2_spdiff, g_jl2_spdiff_rd, g_jl2_loads;
static ImportFn g_jl2_o560, g_jl2_opush, g_jl2_opop, g_jl2_o820, g_jl2_o460;
static int jl2_on(void) { if (g_jl2_on < 0) { const char *e = getenv("SSBU_RB_JOBLOG"); g_jl2_on = e && e[0] == '2' ? 2 : e && e[0] == '3' ? 3 : 0; } return g_jl2_on; }      /* 3: no hooks, only the holds' places and the loads' SP check (less in the way of the timing) */
static void jl2_ev(int kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    if (jl2_on() <= 0) return;
    LONG64 i = InterlockedIncrement64(&g_jl2_n) - 1; Jl2Ev *e = &g_jl2[i & (JL2_N - 1)];
    e->t = now_ms(); e->tid = GetCurrentThreadId(); e->kind = (int16_t)kind; e->ph = (int16_t)(g_ra_phase * 10 + (g_rgs_left > 9 ? 9 : g_rgs_left)); e->fr = g_ff; e->a = a; e->b = b; e->c = c; e->d = d;
}
void r1_jl2_ev(int kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { if (g_jl2_on != 0) jl2_ev(kind, a, b, c, d); }      /* (for nvn_gl.c: 20 = window acquire) */
static void jl2_h560(Ctx *c, void *u) { (void)u; uint64_t o = c->x[0], l = c->x[1]; jl2_ev(1, o, rd64(l + 0x1400), rd8(o + 0x1d18) ? rd64(o + 0x1d20) : 0, c->x[30]); g_jl2_o560(c); }
static void jl2_hpush(Ctx *c, void *u) { (void)u; uint64_t o = c->x[0], e = c->x[1], sl = rd32(e + 4), q0 = rd64(o + 0x1468); g_jl2_opush(c); jl2_ev(2, o, sl, q0, rd64(o + 0x1468)); }
static void jl2_hpop(Ctx *c, void *u) { (void)u; uint64_t out = c->x[0], o = c->x[1]; g_jl2_opop(c); jl2_ev(3, o, rd32(out + 4), rd32(out + 0x20), rd64(o + 0x1468));
    /* (TEST) SSBU_RB_JOBLOG_RDSLOW=<ms>,<every>: every <every>-th job taken, the render dispatch thread sleeps <ms> first (a slow render dispatch, as with the
     * host render thread on its cores: does the lost-jobs freeze come more often?) */
    static int ms = -1, ev = 1; static volatile LONG n; if (ms < 0) { const char *e = getenv("SSBU_RB_JOBLOG_RDSLOW"); ms = 0; if (e) sscanf(e, "%d,%d", &ms, &ev); if (ev < 1) ev = 1; }
    if (ms > 0 && rd32(out + 0x20) == 1 && InterlockedIncrement(&n) % ev == 0) Sleep((DWORD)ms); }
static void jl2_h820(Ctx *c, void *u) { (void)u; uint64_t o = c->x[0], sl = (uint32_t)c->x[1]; g_jl2_o820(c); uint64_t s = o + sl * 0x438; jl2_ev(4, o, sl, rd64(s + 0x18a8), rd64(s + 0x18a0)); }
static void jl2_h460(Ctx *c, void *u) { (void)u; uint64_t o = c->x[0], sl = rd64(o + 0x1d30), s = o + (sl & 1) * 0x438; jl2_ev(5, o, sl | (c->x[1] & 1) << 8, rd64(s + 0x18a0), rd64(s + 0x18a8)); g_jl2_o460(c); jl2_ev(6, o, sl, 0, 0); }
/* f_71037f5160: a command buffer object's begin of recording; it refuses (0xf0044009) when the object's byte + 0xa0 says it is still
 * recording (main's submission f_71037f0590 clears it when it ends the recording): the render dispatch job then ends WITHOUT its done
 * (0x710381643c), main waits for it for good. f_71037f0590: the submission (x1 list, w2 count) */
static ImportFn g_jl2_obeg, g_jl2_osub; static long long g_jl2_begfail;
static void jl2_hbeg(Ctx *c, void *u) { (void)u; uint64_t out = c->x[0], o = c->x[1]; uint8_t f0 = rd8(o + 0xa0); g_jl2_obeg(c); uint32_t r = rd32(out);
    jl2_ev(7, o, f0, r, 0);
    if (r & 0x80000000u) { g_jl2_begfail++; const char *guest_thread_name_of(DWORD tid); const char *nm = guest_thread_name_of(GetCurrentThreadId());
        if (g_jl2_begfail <= 40) LOG("r1: JOBLOG 2: command buffer object %llx: begin of recording REFUSED (%08x, still recording) on %s at frame %lld (phase %d, left %d)" "%c", (unsigned long long)o, r, nm ? nm : "?", g_ff, g_ra_phase, g_rgs_left, 10); } }
static void jl2_hsub(Ctx *c, void *u) { (void)u; uint64_t l = c->x[1], n = (uint32_t)c->x[2], on = 0; for (uint64_t i = 0; i < n && i < 64; i++) { uint64_t o = rd64(l + 8 * i); if (o && rd8(o + 0xa0)) on++; }
    jl2_ev(8, l, n, on, c->x[30]); for (uint64_t i = 0; i < n && i < 16; i++) { uint64_t o = rd64(l + 8 * i); jl2_ev(18, o, o ? rd8(o + 0xa0) : 0, i, 0); } g_jl2_osub(c); }
static void jl2_init(void) {
    if (jl2_on() != 2) return;
    int a = hook_install(GA(0x710384f560ull), jl2_h560, NULL, &g_jl2_o560), b = hook_install(GA(0x7103815cb0ull), jl2_hpush, NULL, &g_jl2_opush),
        d = hook_install(GA(0x7103815da0ull), jl2_hpop, NULL, &g_jl2_opop), e = hook_install(GA(0x710384f820ull), jl2_h820, NULL, &g_jl2_o820),
        f = hook_install(GA(0x710384f460ull), jl2_h460, NULL, &g_jl2_o460), g = hook_install(GA(0x71037f5160ull), jl2_hbeg, NULL, &g_jl2_obeg),
        h = hook_install(GA(0x71037f0590ull), jl2_hsub, NULL, &g_jl2_osub);
    LOG("r1: JOBLOG 2: hooks frame start %d, push %d, pop %d, done %d, wait %d, begin %d, submission %d\n", a, b, d, e, f, g, h);
}
/* the first return address of game code (main's image) in a held thread's guest frame chain: the game's call site of an SDK wait */
static uint64_t jl2_rd(uint64_t a) { return a && !(a & 7) && !IsBadReadPtr((const void *)(uintptr_t)a, 8) ? *(volatile uint64_t *)(uintptr_t)a : 0; }      /* (no VirtualQuery: slow on the 62 GB window) */
static uint64_t jl2_site(uint64_t fp, uint64_t sp) {
    for (int n = 0; n < 8 && fp >= sp && fp - sp < (1u << 20); n++) {
        uint64_t lr = jl2_rd(fp + 8);
        if (lr >= 0x7100000000ull && lr < 0x7104000000ull) return lr;
        uint64_t nf = jl2_rd(fp); if (nf <= fp) break; fp = nf;
    }
    return 0;
}
/* r1_ring_load, after its hold: threads taken as at their capture's wait whose SP differs (counted; logged; an event each) */
static void jl2_load_check(long long frame, int k) {
    if (jl2_on() <= 0) return;
    g_jl2_loads++;
    jl2_ev(11, (uint64_t)frame, (uint64_t)k, (uint64_t)g_th_mismatch, (uint64_t)g_th_running);
    for (int i = 0; i < g_nth; i++) {
        Th *t = &g_th[i];
        if (!t->held || !t->same || !t->imp || strstr(t->imp, "Fiber")) continue;
        if (t->c->x[31] == t->regs.x[31]) continue;
        g_jl2_spdiff++; int rd = t->name && (strstr(t->name, "render dispatch") || strstr(t->name, "GraphicsDevice")); if (rd) g_jl2_spdiff_rd++;
        uint64_t sn = jl2_site(t->c->x[29], t->c->x[31]);
        jl2_ev(12, (uint64_t)GetThreadId(t->h), t->regs.x[31], t->c->x[31], sn);
        if (g_jl2_spdiff <= 60) LOG("r1: JOBLOG 2: load of frame %lld (k %d): thread %s held as at its capture's wait (%s from %llx) but its SP differs: capture %llx, now %llx (game call site now %llx)\n",
            frame, k, t->name ? t->name : "?", t->imp, (unsigned long long)t->from, (unsigned long long)t->regs.x[31], (unsigned long long)t->c->x[31], (unsigned long long)sn);
    }
}
static void jl2_hold_note(int kind, long long frame) {      /* 9 = pre-hold of a load, 10 = capture: each render dispatch thread's place */
    if (jl2_on() <= 0) return;
    jl2_ev(kind, (uint64_t)frame, 0, 0, 0);
    for (int i = 0; i < g_nth; i++) {
        Th *t = &g_th[i];
        if (!t->held || !t->name || !(strstr(t->name, "render dispatch") || strstr(t->name, "GraphicsDevice"))) continue;
        uint64_t site = jl2_site(t->c->x[29], t->c->x[31]);
        jl2_ev(kind + 20, (uint64_t)GetThreadId(t->h), t->from, t->c->x[31], site);
        {   static long long said; if (strstr(t->name, "render dispatch") && site != GA(0x71038161f0ull) && said++ < 60)
                LOG("r1: JOBLOG: %s of frame %lld: render dispatch %lu held NOT at its idle wait: %s from %llx, game site %llx, sp %llx\n", kind == 10 ? "capture" : "pre-hold", frame,
                    (unsigned long)GetThreadId(t->h), t->imp ? t->imp : "guest code", (unsigned long long)t->from, (unsigned long long)site, (unsigned long long)t->c->x[31]); }
        int j; for (j = 0; j < g_jl2_nsite; j++) if (g_jl2_site[j][0] == site && g_jl2_site[j][1] == t->from) break;
        if (j == g_jl2_nsite && j < 32) { g_jl2_site[j][0] = site; g_jl2_site[j][1] = t->from; g_jl2_nsite++; }
        if (j < 32) g_jl2_site[j][kind == 10 ? 2 : 3]++;
    }
}
static void jl2_report(void) {
    if (jl2_on() <= 0) return;
    if (getenv("SSBU_RB_JOBLOG_END")) jl2_dump("report");
    LOG("r1: JOBLOG 2 report: begins of recording refused %lld; loads %lld, threads held as at their capture's wait with another SP %lld (render dispatch / GraphicsDevice %lld); render dispatch places at holds (game site, import from: captures / pre-holds):", g_jl2_begfail, g_jl2_loads, g_jl2_spdiff, g_jl2_spdiff_rd);
    for (int j = 0; j < g_jl2_nsite; j++) LOG(" [%llx %llx: %llu / %llu]", (unsigned long long)g_jl2_site[j][0], (unsigned long long)g_jl2_site[j][1], (unsigned long long)g_jl2_site[j][2], (unsigned long long)g_jl2_site[j][3]);
    LOG("\n");
}
static void jl2_dump(const char *why) {
    if (jl2_on() <= 0) return;
    static int dumped; if (dumped++ >= 2) return;
    LONG64 n = g_jl2_n, from = n > 1500 ? n - 1500 : 0;
    const char *guest_thread_name_of(DWORD tid);
    LOG("r1: JOBLOG 2 DUMP (%s): events %lld .. %lld; loads %lld, threads held as same with another SP %lld (render dispatch %lld). kinds: 1 frame start (obj, expected, slot, lr) 2 push (q, slot, count before, after) 3 pop (q, slot, status, count after) 4 done (obj, slot, done, submitted) 5 wait in (obj, slot | skip-submit << 8, submitted, done) 6 wait out 7 begin recording (cb object, its flag before, result) 8 submission (list, count, still recording) 18 each buffer of it (cb object, its flag); 20 window acquire (index given, count); 9 pre-hold, 10 capture, 11 load (frame, k, mismatch, running), 12 same-wait SP diff (tid, sp then, sp now, site); 29/30 render dispatch place (tid, from, sp, site)\n",
        why, (long long)from, (long long)n, g_jl2_loads, g_jl2_spdiff, g_jl2_spdiff_rd);
    for (LONG64 i = from; i < n; i++) {
        Jl2Ev *e = &g_jl2[i & (JL2_N - 1)]; const char *nm = guest_thread_name_of(e->tid);
        LOG("r1: JL2 %.3f %s ph %d fr %lld k%d %llx %llx %llx %llx\n", e->t, nm ? nm : "host", e->ph, e->fr, e->kind, (unsigned long long)e->a, (unsigned long long)e->b, (unsigned long long)e->c, (unsigned long long)e->d);
    }
}
