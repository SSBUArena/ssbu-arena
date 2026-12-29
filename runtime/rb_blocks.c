/* THE RING BY BLOCKS (included by r1_ring.c; SSBU_RB_BLOCKS, default 1; 0 = whole pages in a pool, as before).
 *
 * The shadow (g_sh1 / g_sh2, the extras' g_rg_xb) always holds the state of the NEWEST capture. A capture looks at the blocks of 256 bytes
 * marked since then (runtime.h R1_BT; every block of a page another writer wrote): one that differs from the shadow has its old bytes put in
 * the slot's log, then the shadow takes the new ones. A load of slot si takes the logs of the newer slots back into the shadow (the oldest
 * record of a block wins: the logs are read from si + 1 on, and a block already taken back is left alone), then writes to the game's memory
 * the blocks taken back and those marked since the newest capture. No page is copied whole, and there is no pool of pages.
 *
 * The pages go to BU_CH chunks by their number, always the same; main and the copy helpers take chunks, each chunk has its own log in each
 * slot: nothing is locked. g_rg_idx[id] is RG_FLAT, or RG_DECOM: decommitted at the newest capture (the shadow's bytes then mean nothing).
 * The idea of block marks with undo records is AlephZeroChill's (osu-dragoon, GPL-3.0; Dragoon, MIT). */
#define BU_CH 32
#define BU_REC_RES (2u << 20)                            /* per chunk and slot, reserved: records, */
#define BU_DAT_RES (48u << 20)                           /* and old blocks */
#define BU_STEP 65536
enum { BU_DATA = 1, BU_ZERO = 2, BU_WASDECOM = 4 };      /* 0: the blocks of `mask`. The page is decommitted now, its old value: all 16 blocks / zeros. It was decommitted before */
typedef struct { uint32_t id; uint16_t mask, fl; } BuRec;
typedef struct { BuRec *rec; uint8_t *dat; size_t nrec, ndat, reccom, datcom; } BuLog;      /* ndat in blocks, the others in bytes */
static BuLog (*g_bu_log)[BU_CH]; static uint8_t *g_bu_mem; static uint16_t *g_bu_mk; static size_t g_bu_tot;      /* g_bu_mk: per page id, the blocks a load has taken back */
static uint32_t *g_bu_ord; static uint32_t g_bu_at[BU_CH + 1]; static size_t g_bu_ordcap;
static volatile LONG g_bu_next, g_bu_fail; static int g_bu_mainwork, g_bu_si, g_bu_nslot; static BuLog *g_bu_cap; static long long g_bu_frame;
static uint32_t *g_bu_xagain; static size_t g_bu_nxagain;      /* extras of a capture given up: looked at again in the next one */
static struct { volatile LONG64 pages, blocks, kept, same, bytes, lpages, lblocks, chk, bad; char pad[56]; } g_bu_st[9];
static long long g_bu_ncap, g_bu_nload; static int g_bu_check;
static inline int bu_ch(uint32_t id) { return (int)(((id >> 4) * 0x9e3779b1u) >> 27); }
static int bu_alloc(void) {                             /* with the ring's own tables (rg_init); 0 = no memory */
    size_t per = (size_t)BU_REC_RES + BU_DAT_RES;
    { const char *e = getenv("SSBU_RB_LINES_CHECK"); g_bu_check = e && atoi(e) > 0; }
    g_bu_log = calloc((size_t)g_rg_cap, sizeof *g_bu_log); g_bu_mem = rg_vres(per * BU_CH * (size_t)g_rg_cap);
    g_bu_ordcap = 1u << 20; g_bu_ord = tbl_alloc(g_bu_ordcap * 4);
    if (!g_bu_log || !g_bu_mem || !g_bu_ord) return 0;
    for (int s = 0; s < g_rg_cap; s++) for (int c = 0; c < BU_CH; c++) {
        BuLog *l = &g_bu_log[s][c]; l->rec = (BuRec *)(g_bu_mem + per * (size_t)(s * BU_CH + c)); l->dat = (uint8_t *)l->rec + BU_REC_RES; }
    return 1;
}
static int bu_tables(size_t tot) {                      /* per page id (the extras' number changes at a rebase) */
    if (g_bu_mk && tot <= g_bu_tot) return 1;
    if (g_bu_mk) tbl_free(g_bu_mk);
    free(g_bu_xagain); g_bu_xagain = NULL; g_bu_nxagain = 0;
    g_bu_mk = tbl_alloc((tot + 65536) * 2); g_bu_tot = g_bu_mk ? tot + 65536 : 0; return g_bu_mk != NULL;
}
static void bu_free(void) {
    if (g_bu_mem) VirtualFree(g_bu_mem, 0, MEM_RELEASE);
    free(g_bu_log); tbl_free(g_bu_ord); tbl_free(g_bu_mk); g_bu_log = NULL; g_bu_mem = NULL; g_bu_ord = NULL; g_bu_mk = NULL; g_bu_tot = 0;
}
static void bu_drop(RgSlot *s) { BuLog *l = g_bu_log[s - g_rg]; for (int c = 0; c < BU_CH; c++) l[c].nrec = l[c].ndat = 0; }
static size_t bu_mem(void) { size_t n = 0; for (int s = 0; g_bu_log && s < g_rg_cap; s++) for (int c = 0; c < BU_CH; c++) n += g_bu_log[s][c].reccom + g_bu_log[s][c].datcom; return n; }
/* ids[0 .. n) in the order of their chunks: g_bu_ord, chunk c = [g_bu_at[c], g_bu_at[c + 1]) */
static int bu_sort(const uint32_t *ids, size_t n) {
    uint32_t cnt[BU_CH] = {0};
    if (n > g_bu_ordcap) { uint32_t *b = tbl_alloc((n + n / 2) * 4); if (!b) return 0; tbl_free(g_bu_ord); g_bu_ord = b; g_bu_ordcap = n + n / 2; }
    for (size_t i = 0; i < n; i++) cnt[bu_ch(ids[i])]++;
    g_bu_at[0] = 0; for (int c = 0; c < BU_CH; c++) { g_bu_at[c + 1] = g_bu_at[c] + cnt[c]; cnt[c] = g_bu_at[c]; }
    for (size_t i = 0; i < n; i++) g_bu_ord[cnt[bu_ch(ids[i])]++] = ids[i];
    return 1;
}
static void bu_run(void (*fn)(int k), int main_too) {      /* fn on the helpers, on main too if asked or if there are no helpers */
    g_bu_next = 0; g_bu_mainwork = main_too;
    if (!cp_par(fn)) { g_bu_mainwork = 1; fn(0); }
}
/* (xmm only: a write that faults may come back without the upper halves of the ymm registers, upper_halves.h) */
static inline int bu_differs(const uint8_t *a, const uint8_t *b) {
    for (int o = 0; o < 256; o += 64) {
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(a + o)), _mm_loadu_si128((const __m128i *)(b + o)));
        for (int i = 16; i < 64; i += 16) x = _mm_or_si128(x, _mm_xor_si128(_mm_loadu_si128((const __m128i *)(a + o + i)), _mm_loadu_si128((const __m128i *)(b + o + i))));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(x, _mm_setzero_si128())) != 0xffff) return 1;
    }
    return 0;
}
static inline int bu_head_differs(const uint8_t *a, const uint8_t *b) {      /* the bytes after a marked block (runtime.h R1_REACH) */
    for (int o = 0; o < R1_REACH; o += 16) if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + o)), _mm_loadu_si128((const __m128i *)(b + o)))) != 0xffff) return 1;
    return 0;
}
static inline void bu_copy(uint8_t *d, const uint8_t *s) { for (int o = 0; o < 256; o += 16) _mm_storeu_si128((__m128i *)(d + o), _mm_loadu_si128((const __m128i *)(s + o))); }
static inline void bu_copy_nt(uint8_t *d, const uint8_t *s) { for (int o = 0; o < 256; o += 16) _mm_stream_si128((__m128i *)(d + o), _mm_loadu_si128((const __m128i *)(s + o))); }
/* the page's block marks taken; *spill: the blocks after them (a store may end in their first bytes, R1_REACH). No mark at all: 0 */
static inline unsigned bu_take(uint32_t id, unsigned *spill) {
    int w1 = id < g_rg_n1; size_t j = w1 ? id : id - g_rg_n1; uint16_t *b = (w1 ? g_bm1 : g_bm2) + j; uint8_t *rm = (w1 ? g_rm1 : g_rm2) + j;
    unsigned m = *b; int fu = g_rg_full[id] | *rm;
    if (m) *b = 0;
    if (fu) { g_rg_full[id] = 0; *rm = 0; m = 0xffff; }
    *spill = m << 1 & ~m & 0xffff;
    return m;
}
static int bu_room(BuLog *l, int blocks) {              /* one record and so many old blocks */
    if (g_rg_tp_active && l->nrec >= 4) { InterlockedIncrement64((volatile LONG64 *)&g_rg_tp_refused); return 0; }      /* (TEST, SSBU_RB_NET_TEST_POOL) */
    size_t r = (l->nrec + 1) * sizeof(BuRec), d = (l->ndat + (size_t)blocks) * 256;
    if (r > BU_REC_RES || d > BU_DAT_RES) return 0;
    return rg_vcom((uint8_t *)l->rec, &l->reccom, r, BU_STEP) && rg_vcom(l->dat, &l->datcom, d, BU_STEP);
}
static inline void bu_rec(BuLog *l, uint32_t id, unsigned mask, int fl) { BuRec *r = &l->rec[l->nrec++]; r->id = id; r->mask = (uint16_t)mask; r->fl = (uint16_t)fl; }
/* the page's shadow bytes; NULL: its shadow is not committed, its value is zeros. A page of a lazy base being copied is waited for */
static inline uint8_t *bu_shadow(uint32_t id) {
    if (id >= g_rg_n1 + g_rg_n2) return g_rg_xb[id - g_rg_n1 - g_rg_n2];
    if (id < g_rg_n1) return g_sh1c[id] ? g_sh1 + (size_t)id * PG : NULL;
    { size_t j = id - g_rg_n1; return g_sh2c[j] ? g_sh2 + j * PG : NULL; }
}
static void bu_cap_page(BuLog *l, uint32_t id, int k) {
    uint8_t *a = rg_addr(id); int win = id < g_rg_n1 + g_rg_n2; unsigned spill = 0, m = win ? bu_take(id, &spill) : 0xffff; int decom = g_rg_idx[id] == RG_DECOM;
    if (!m) { m = 0xffff; spill = 0; }                   /* (marked as a page only) */
    g_bu_st[k].pages++;
    if (id < g_rg_n1 && g_dc[id]) {                        /* decommitted by the game */
        if (decom) return;
        uint8_t *sh = bu_shadow(id);
        if (!bu_room(l, sh ? 16 : 0)) goto full;
        if (sh) { memcpy(l->dat + l->ndat * 256, sh, PG); l->ndat += 16; g_bu_st[k].kept += 16; }
        bu_rec(l, id, 0xffff, sh ? BU_DATA : BU_ZERO); g_rg_idx[id] = RG_DECOM; return;
    }
    if (win && g_lb_active && g_lb_st[id]) {
        if (g_lb_st[id] == LB_PENDING) return;             /* (read-only since the base: not written, whatever marked it) */
        while (g_lb_st[id] == LB_BUSY) YieldProcessor();
    }
    if (decom) {                                           /* committed again since */
        if (!bu_room(l, 0) || !lb_commit(id)) goto full;
        bu_rec(l, id, 0xffff, BU_WASDECOM); memcpy(bu_shadow(id), a, PG); g_rg_idx[id] = RG_FLAT; return;
    }
    uint8_t *sh = bu_shadow(id);
    if (!sh) { if (!bu_room(l, 16) || !lb_commit(id)) goto full; sh = bu_shadow(id); }      /* (a fresh commit: zeros) */
    else if (!bu_room(l, 16)) goto full;
    uint8_t *d = l->dat + l->ndat * 256; unsigned nm = 0; int n = 0;
    g_bu_st[k].blocks += __builtin_popcount(m);
    for (unsigned b = m; b; b &= b - 1) { int i = __builtin_ctz(b); if (bu_differs(a + i * 256, sh + i * 256)) { bu_copy(d + n++ * 256, sh + i * 256); bu_copy(sh + i * 256, a + i * 256); nm |= 1u << i; } }
    if (__builtin_expect(spill != 0, 0)) {
        unsigned more = 0; for (unsigned b = spill; b; b &= b - 1) { int i = __builtin_ctz(b); if (bu_head_differs(a + i * 256, sh + i * 256)) more |= 1u << i; }
        if (more) {                                        /* (the old blocks lie in the order of the mask's bits: those already taken are put back in order) */
            unsigned all = nm | more; static __declspec(thread) uint8_t t[PG]; int o = 0, q = 0; memcpy(t, d, (size_t)n * 256);
            for (unsigned b = all; b; b &= b - 1) { int i = __builtin_ctz(b); if (nm >> i & 1) bu_copy(d + o++ * 256, t + q++ * 256); else { bu_copy(d + o++ * 256, sh + i * 256); bu_copy(sh + i * 256, a + i * 256); } }
            nm = all; n = o;
        }
    }
    if (!nm) { g_bu_st[k].same++; return; }
    l->ndat += (size_t)n; g_bu_st[k].kept += n; bu_rec(l, id, nm, 0);
    return;
full:
    InterlockedExchange(&g_bu_fail, 1); rg_remark(id);
    if (!win) { LONG i = InterlockedIncrement((volatile LONG *)&g_bu_nxagain) - 1; if (g_bu_xagain) g_bu_xagain[i] = id; }
}
static void bu_cap_part(int k) {
    if (!k && !g_bu_mainwork) return;
    for (LONG c; (c = InterlockedIncrement(&g_bu_next) - 1) < BU_CH;) for (uint32_t i = g_bu_at[c]; i < g_bu_at[c + 1]; i++) {
        if (i + 6 < g_bu_at[c + 1]) { uint32_t p = g_bu_ord[i + 6]; if (p < g_rg_n1 + g_rg_n2) _mm_prefetch((const char *)((p < g_rg_n1 ? g_bm1 + p : g_bm2 + (p - g_rg_n1))), _MM_HINT_T0); }
        bu_cap_page(&g_bu_cap[c], g_bu_ord[i], k);
    }
}
/* the logs of chunk c, slots si + 1 .. si + n (oldest first), taken back into the shadow; g_bu_mk: the blocks taken back */
static void bu_undo(int c, int si, int n) {
    for (int s = si + 1; s <= si + n; s++) {
        BuLog *l = &g_bu_log[rg_slot(s) - g_rg][c]; const uint8_t *d = l->dat;
        for (size_t r = 0; r < l->nrec; r++) {
            BuRec q = l->rec[r]; unsigned done = g_bu_mk[q.id], todo = q.mask & ~done;
            if (q.fl) {
                if (todo) {
                    if (q.fl == BU_WASDECOM) g_rg_idx[q.id] = RG_DECOM;
                    else { uint8_t *sh = bu_shadow(q.id); g_rg_idx[q.id] = RG_FLAT;
                        if (sh) for (unsigned b = todo; b; b &= b - 1) { int i = __builtin_ctz(b); if (q.fl == BU_DATA) bu_copy(sh + i * 256, d + i * 256); else memset(sh + i * 256, 0, 256); } }
                    g_bu_mk[q.id] = 0xffff;
                }
                if (q.fl == BU_DATA) d += PG;
                continue;
            }
            if (todo) { uint8_t *sh = bu_shadow(q.id); g_bu_mk[q.id] = (uint16_t)(done | todo);
                for (unsigned b = q.mask; b; b &= b - 1, d += 256) { int i = __builtin_ctz(b); if (todo >> i & 1) bu_copy(sh + i * 256, d); } }
            else d += (size_t)__builtin_popcount(q.mask) * 256;
        }
    }
}
static int g_bu_nt = 1; static volatile LONG64 g_bu_recommit, g_bu_rezero;
static void bu_load_page(uint32_t id, int k) {
    uint8_t *a = rg_addr(id); int win = id < g_rg_n1 + g_rg_n2; unsigned spill = 0, m = win ? bu_take(id, &spill) : 0xffff, un = g_bu_mk[id];
    g_bu_mk[id] = 0; g_rg_touch[id] = 0; g_bu_st[k].lpages++;
    if (!m && !un) { m = 0xffff; spill = 0; }
    m |= un; spill &= ~m;
    if (g_rg_idx[id] == RG_DECOM) {                        /* decommitted then: committed since, it is zeroed as a fresh commit (SSBU_RB_DECOMFIX) */
        static int df = -1; if (df < 0) { const char *e = getenv("SSBU_RB_DECOMFIX"); df = !(e && e[0] == '0'); }
        if (df && id < g_rg_n1 && !g_dc[id]) { memset(a, 0, PG); InterlockedIncrement64(&g_bu_rezero); }
        return;
    }
    if (win && g_lb_active && g_lb_st[id]) {
        if (g_lb_st[id] == LB_PENDING) { InterlockedIncrement64((volatile LONG64 *)&g_lb_kept); return; }
        while (g_lb_st[id] == LB_BUSY) YieldProcessor();
    }
    const uint8_t *sh = bu_shadow(id);
    if (id < g_rg_n1 && g_dc[id]) {                        /* decommitted since: committed again, also when its value there was zeros */
        VirtualAlloc(a, PG, MEM_COMMIT, PAGE_READWRITE); g_dc[id] = 0; InterlockedIncrement64(&g_bu_recommit); if (!sh) return;
        m = 0xffff; spill = 0;
    }
    g_bu_st[k].lblocks += __builtin_popcount(m);
    if (!sh) { for (unsigned b = m | spill; b; b &= b - 1) memset(a + __builtin_ctz(b) * 256, 0, 256); }
    else {
        if (g_bu_nt) for (unsigned b = m; b; b &= b - 1) { int i = __builtin_ctz(b) * 256; bu_copy_nt(a + i, sh + i); }
        else for (unsigned b = m; b; b &= b - 1) { int i = __builtin_ctz(b) * 256; bu_copy(a + i, sh + i); }
        for (unsigned b = spill; b; b &= b - 1) { int i = __builtin_ctz(b) * 256; for (int o = 0; o < R1_REACH; o += 16) _mm_storeu_si128((__m128i *)(a + i + o), _mm_loadu_si128((const __m128i *)(sh + i + o))); }
    }
    if (g_bu_check) {                                      /* (TEST, SSBU_RB_LINES_CHECK) the rest of the page must hold its value already */
        static const uint8_t z[PG]; const uint8_t *w = sh ? sh : z; g_bu_st[k].chk++;
        if (memcmp(a, w, PG)) { g_bu_st[k].bad++; unsigned bad = 0; for (int i = 0; i < 16; i++) if (bu_differs(a + i * 256, w + i * 256)) bad |= 1u << i;
            static volatile LONG said; if (InterlockedIncrement(&said) <= 40) LOG("r1: RING BLOCKS CHECK: load of frame %lld: %s: blocks %04x differ and had no mark (marked %04x, taken back %04x)\n", g_bu_frame, where(a), bad, m, un);
            memcpy(a, w, PG); }
    }
}
static void bu_load_part(int k) {
    if (!k && !g_bu_mainwork) return;
    for (LONG c; (c = InterlockedIncrement(&g_bu_next) - 1) < BU_CH;) {
        bu_undo(c, g_bu_si, g_bu_nslot);
        for (uint32_t i = g_bu_at[c]; i < g_bu_at[c + 1]; i++) {
            if (i + 4 < g_bu_at[c + 1]) { uint32_t p = g_bu_ord[i + 4]; if (p < g_rg_n1 + g_rg_n2) _mm_prefetch((const char *)((p < g_rg_n1 ? g_bm1 + p : g_bm2 + (p - g_rg_n1))), _MM_HINT_T0); }
            bu_load_page(g_bu_ord[i], k);
        }
    }
    _mm_sfence();
}
/* the pages in the logs of the slots newer than si, listed (rg_touch) */
static void bu_touch(int si) {
    for (int s = si + 1; s < g_rg_count; s++) { BuLog *l = g_bu_log[rg_slot(s) - g_rg]; for (int c = 0; c < BU_CH; c++) for (size_t r = 0; r < l[c].nrec; r++) rg_touch(l[c].rec[r].id); }
}
static void bu_load(int si, int n, long long frame, int main_too) {      /* g_rg_tl holds every page to look at */
    g_bu_si = si; g_bu_nslot = n; g_bu_frame = frame; g_bu_nload++;
    if (!bu_sort(g_rg_tl, g_rg_ntl)) { LOG("r1: RING: no memory for the load's page list\n"); return; }
    bu_run(bu_load_part, main_too);
    for (int s = si + 1; s <= si + n; s++) rg_slot_drop(rg_slot(s), 0);
}
/* a capture's list (rg_sweep, rgx_each) and the capture itself; 0 = out of memory: everything as before it, its pages marked again */
static void bu_list(uint32_t id, int w, size_t j) { (void)w; (void)j; if (g_rg_ntl < g_rg_tlcap) g_rg_tl[g_rg_ntl++] = id; else { g_rg_overflow++; rg_remark(id); } }
static void bu_list_x(size_t e) { bu_list((uint32_t)(g_rg_n1 + g_rg_n2 + e), 0, e); }
static int bu_capture(RgSlot *s, int main_too) {
    BuLog *l = g_bu_log[s - g_rg]; g_bu_cap = l; g_bu_fail = 0; g_bu_ncap++;
    if (!bu_sort(g_rg_tl, g_rg_ntl)) { for (size_t i = 0; i < g_rg_ntl; i++) rg_remark(g_rg_tl[i]); return 0; }
    bu_run(bu_cap_part, main_too);
    for (int c = 0; c < BU_CH; c++) { s->pages += l[c].nrec; g_bu_st[0].bytes += (long long)(l[c].nrec * sizeof(BuRec) + l[c].ndat * 256); }
    if (!g_bu_fail) return 1;
    size_t nw = g_rg_n1 + g_rg_n2;
    if (!g_bu_xagain) g_bu_nxagain = 0;
    for (int c = 0; c < BU_CH; c++) {
        BuLog *q = &l[c]; const uint8_t *d = q->dat;
        for (size_t r = 0; r < q->nrec; r++) {
            BuRec x = q->rec[r]; uint8_t *sh = bu_shadow(x.id);
            if (x.fl) { g_rg_idx[x.id] = x.fl == BU_WASDECOM ? RG_DECOM : RG_FLAT; if (x.fl == BU_DATA) d += PG; }      /* (decommitted: its shadow was not touched) */
            else for (unsigned b = x.mask; b; b &= b - 1, d += 256) bu_copy(sh + __builtin_ctz(b) * 256, d);
            if (x.id < nw) rg_remark(x.id); else if (g_bu_xagain) g_bu_xagain[g_bu_nxagain++] = x.id;
        }
        q->nrec = q->ndat = 0;
    }
    return 0;
}
static void bu_xagain_list(void) {                      /* the extras of the capture given up before this one */
    if (!g_bu_xagain) g_bu_xagain = malloc((g_rg_nx + 4096) * 4);
    size_t n = g_bu_nxagain; g_bu_nxagain = 0;
    for (size_t i = 0; i < n; i++) if (g_bu_xagain[i] < g_rg_n1 + g_rg_n2 + g_rg_nx) { size_t q = 0; while (q < g_rg_ntl && g_rg_tl[q] != g_bu_xagain[i]) q++; if (q == g_rg_ntl) bu_list(g_bu_xagain[i], 0, 0); }
}
/* (SSBU_RB_SIM_VERIFY) the bytes of page id at slot si, in buf; NULL zeros, 1 decommitted */
static const uint8_t *bu_value(uint32_t id, int si, uint8_t *buf) {
    unsigned done = 0; int st = (int)g_rg_idx[id]; const uint8_t *sh = bu_shadow(id); int c = bu_ch(id);
    if (sh) memcpy(buf, sh, PG); else memset(buf, 0, PG);
    for (int s = si + 1; s < g_rg_count; s++) {
        BuLog *l = &g_bu_log[rg_slot(s) - g_rg][c]; const uint8_t *d = l->dat;
        for (size_t r = 0; r < l->nrec; r++) { BuRec q = l->rec[r]; int nb = q.fl == BU_DATA ? 16 : q.fl ? 0 : __builtin_popcount(q.mask);
            if (q.id == id && (q.mask & ~done)) {
                if (q.fl == BU_WASDECOM) st = RG_DECOM; else if (q.fl) st = RG_FLAT;
                const uint8_t *x = d; for (unsigned b = q.mask; b; b &= b - 1) { int i = __builtin_ctz(b); if (!(done >> i & 1)) { if (nb) memcpy(buf + i * 256, x, 256); else memset(buf + i * 256, 0, 256); } x += nb ? 256 : 0; }
                done |= q.mask; }
            d += (size_t)nb * 256; }
    }
    return st == (int)RG_DECOM ? (const uint8_t *)1 : buf;
}
static void bu_report(void) {
    long long v[9] = {0}; for (int k = 0; k < 9; k++) { v[0] += g_bu_st[k].pages; v[1] += g_bu_st[k].blocks; v[2] += g_bu_st[k].kept; v[3] += g_bu_st[k].same; v[4] += g_bu_st[k].bytes; v[5] += g_bu_st[k].lpages; v[6] += g_bu_st[k].lblocks; v[7] += g_bu_st[k].chk; v[8] += g_bu_st[k].bad; }
    double c = g_bu_ncap ? (double)g_bu_ncap : 1, l = g_bu_nload ? (double)g_bu_nload : 1;
    LOG("r1: RING BLOCKS (SSBU_RB_BLOCKS): %lld captures, each: %.0f pages looked at (%.0f unchanged), %.0f blocks compared, %.0f kept (%.0f KB of log); %lld loads, each: %.0f pages, %.0f blocks written; logs committed %.1f MB; pages committed again %lld, zeroed %lld\n",
        g_bu_ncap, v[0] / c, v[3] / c, v[1] / c, v[2] / c, v[4] / c / 1024, g_bu_nload, v[5] / l, v[6] / l, bu_mem() / 1048576.0, (long long)g_bu_recommit, (long long)g_bu_rezero);
    if (g_bu_check) LOG("r1: RING BLOCKS CHECK (SSBU_RB_LINES_CHECK): %lld pages checked, %lld with a block that differed and had no mark\n", v[7], v[8]);
}
