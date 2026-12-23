/* macOS: the page protection part of the learned-set save (rb_learned.c, which includes this file in place of its own). The set, its
 * list and what a capture does with it are the same. What differs:
 *   - the system protects 16 KB at a time: a write opens the whole host page, and its four 4 KB pages join the set together (the
 *     capture's compare leaves out the ones that did not change);
 *   - the pages are held by plat_posix.c (rb_mac.h plat_ro_*), over the rights the game gave them: VirtualQuery goes on saying what
 *     the game asked for, and the memory's own bookkeeping is not split page by page;
 *   - one hold serves the lazy base (r1_ring.c lb_*) as well: ls_open_host first takes the base value of a pending page, then
 *     learns it. */
#define LS_HP (PLAT_HOST_PAGE / PG)
static int g_ls_who = -1;
static void ls_learn(size_t id) {                        /* read-only -> learned; one that another thread is learning: waited for */
    if (__sync_bool_compare_and_swap(&g_ls_st[id], (uint8_t)1, (uint8_t)3)) { ls_push(id); MemoryBarrier(); g_ls_st[id] = 2; return; }
    while (g_ls_st[id] == 3) { InterlockedIncrement64(&g_ls_spin); YieldProcessor(); }
}
/* the first write to a held host page (or plat_ro_open): called before the page gets its write right. pc 0: not a fault */
static void ls_open_host(uintptr_t h, uint64_t pc) {
    size_t id; if (!g_ls_st || !ls_id((const uint8_t *)h, &id)) return;
    for (size_t i = id; i < id + LS_HP; i++) {
        lb_first_write((uint32_t)i, pc != 0);
        if (g_ls_st[i] & 1) ls_learn(i);
    }
    if (!pc) return;
    InterlockedIncrement64(&g_ls_faults);
    if (g_ls_who < 0) { const char *e = getenv("SSBU_LS_WHO"); g_ls_who = e && e[0] == '1'; }      /* (test: who writes; asking the loader is slow) */
    if (g_ls_who) { CONTEXT c = {.Rip = pc}; EXCEPTION_POINTERS e = {NULL, &c}; ls_note_writer(&e); }
}
static int ls_plat_init(void) {
    if (sizeof(g_ls_st[0]) != 1 || !plat_ro_region(g_win1, g_wn1, ls_open_host)) return 0;
    return plat_ro_region((void *)(uintptr_t)WIN2, WN2, ls_open_host);
}
static void ls_protect_all(void) {                       /* threads held: every committed RW simulation page of the windows (g_r = r1's ranges) */
    double t0 = now_ms(); long long before = g_ls_prot_pages;
    plat_ro_begin();
    if (g_ls_active) { plat_ro_set(g_win1, g_wn1, 0); plat_ro_set((void *)(uintptr_t)WIN2, WN2, 0); }
    memset((void *)g_ls_st, 0, g_ls_np); g_ls_n = 0; g_ls_over = 0;
    for (int i = 0; i < g_nr; i++) {
        size_t id0, idn; uint8_t *a = g_r[i].a; size_t np = g_r[i].n / PG;
        if (!ls_id(a, &id0) || !ls_id(a + (np - 1) * PG, &idn) || idn != id0 + np - 1) continue;      /* not (wholly) in one window */
        for (size_t id = id0; id < id0 + np; ) {
            if (ls_ns(id)) { id++; continue; }
            size_t b = id; while (b < id0 + np && !ls_ns(b)) b++;
            memset((void *)(g_ls_st + id), 1, b - id); plat_ro_set(ls_addr(id), (b - id) * PG, 1); g_ls_prot_pages += (long long)(b - id);
            id = b;
        }
    }
    plat_ro_end();
    g_ls_prot_ms += now_ms() - t0; g_ls_bases++; g_ls_active = 1; g_ls_off_done = 0;
    LOG("r1: LS: %lld pages (%.1f MB) held read-only in %.1f ms; learned set emptied\n", g_ls_prot_pages - before, (g_ls_prot_pages - before) * (double)PG / 1048576.0, now_ms() - t0);
}
static void ls_fight_off(void) {                         /* the fight is over: every page still held writable again */
    if (!g_ls_st || g_ls_off_done) return;
    lb_drain();                                          /* (the pages of a pass still running are held by this) */
    g_ls_off_done = 1;
    double t0 = now_ms(); long long n = 0;
    plat_ro_begin();
    g_ls_active = 0;
    for (size_t a = 0; a < g_ls_np; ) {
        if (!(a & 7) && a + 8 <= g_ls_np && !*(volatile uint64_t *)(g_ls_st + a)) { a += 8; continue; }
        if (g_ls_st[a] != 1) { a++; continue; }
        size_t b = a; while (b < g_ls_np && g_ls_st[b] == 1 && (b == a || b != g_ls_n1)) g_ls_st[b++] = 0;
        plat_ro_set(ls_addr(a), (b - a) * PG, 0); n += (long long)(b - a);
        a = b;
    }
    plat_ro_end();
    g_ls_unprot_pages += n;
    LOG("r1: LS: fight over: %lld pages writable again in %.1f ms; learned set %ld pages (%.1f MB); faults %lld (host pages)\n",
        n, now_ms() - t0, (long)g_ls_n, g_ls_n * (double)PG / 1048576.0, (long long)g_ls_faults);
}
static void ls_range(uint64_t a, uint64_t n, int what) { /* 0 r1_wrote: open; 1 decommit: learned; 2 commit: read-only unless learned */
    if (!g_ls_st || !n || !g_ls_active) return;
    const uint64_t H = PLAT_HOST_PAGE, e = a + n;
    for (uint64_t h = a & ~(H - 1); h < e; h += H) {
        size_t id; if (!ls_id((const uint8_t *)(uintptr_t)h, &id)) continue;
        size_t i0 = id, i1 = id + LS_HP;                 /* the pages of [a, a + n) in this host page */
        if (h < a) i0 = id + (size_t)((a - h) >> 12);
        if (h + H > e) i1 = id + (size_t)((e - h + PG - 1) >> 12);
        if (what != 2) {
            if (plat_ro_held((void *)(uintptr_t)h)) { plat_ro_open((void *)(uintptr_t)h, 1); if (!what) InterlockedIncrement64(&g_ls_wrote_open); }
            if (what == 1) for (size_t i = i0; i < i1; i++) if (!ls_ns(i)) {
                if (__sync_bool_compare_and_swap(&g_ls_st[i], (uint8_t)0, (uint8_t)3)) { ls_push(i); MemoryBarrier(); g_ls_st[i] = 2; }
                InterlockedIncrement64(&g_ls_dec_learn);
            }
            continue;
        }
        int want = 0; for (size_t i = i0; i < i1; i++) if (!ls_ns(i) && g_ls_st[i] <= 1) want = 1;
        if (!want) continue;
        plat_ro_begin();                                 /* (no page is opened meanwhile) */
        int open = 0; for (size_t i = id; i < id + LS_HP; i++) if (g_ls_st[i] == 2) open = 1;      /* a neighbour is learned: this host page stays writable */
        for (size_t i = i0; i < i1; i++) {
            if (ls_ns(i) || g_ls_st[i] > 1) continue;
            if (open) { ls_push(i); g_ls_st[i] = 2; } else g_ls_st[i] = 1;
            InterlockedIncrement64(&g_ls_commit_prot);
        }
        if (!open && !plat_ro_held((void *)(uintptr_t)h)) plat_ro_set((void *)(uintptr_t)h, H, 1);
        plat_ro_end();
    }
}
