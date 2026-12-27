/* (round 21) SSBU_ZSTD_NATIVE=1 (default 0 = as before): the game's zstd block decoder run as native code.
 *
 * The game decompresses data.arc with zstd v1.3.5 (pinned: the DCtx offsets of 1.3.5 are the only ones that match the lifted code,
 * litBuffer +0x71d0, entropy.rep +0x703c, litEntropy +0x70a8, litPtr +0x7118, litSize +0x7138, sizeof 0x271f0; the literal
 * wildcopy pad is 8 bytes; the three default FSE tables of 1.3.5 are found byte for byte, once each, in main.elf). The lifted call
 * tree under 0x71039a1580 = ZSTD_decompressBlock_internal(dctx, dst, dstCapacity, src, srcSize, frame) (literals: raw / RLE /
 * 4-stream Huffman 0x71039a9e00, table builders 0x71039a82c0 / 0x71039a8c00, the sequence decoder) is ~83 % of the CPU of the game's
 * ResInflateThread at a match load and the decompression part of main's boot (round 13).
 *
 * The hook replaces that ONE function with the same function of zstd 1.3.5 compiled natively (runtime/zstd135, unmodified but for
 * one line: see ZSTDN_DEFAULT_DTABLE). Why this level:
 *  - all its state is the game's DCtx in guest memory (no host state between calls): a ring load that rewinds the guest rewinds
 *    the decoder with it, as before (rollback-safe by construction);
 *  - it allocates nothing (the stream level, 0x71039a4040, may allocate through the DCtx's customMem: it stays lifted);
 *  - it is a pure function of (DCtx, src) -> (DCtx, dst bytes, return value), so CHECK mode can run both on one snapshot and
 *    compare every byte.
 * Before writing, the whole DCtx and the destination range the block can reach are marked with r1_wrote (a superset of the pages
 * the lifted code marks; nothing in a build without the ring's marks). In the predefined FSE mode zstd stores a pointer to its
 * static default table in the DCtx: the native code stores the address of the game's own copy (zstdn_guest_table), so the DCtx
 * bytes are the lifted code's.
 *
 * Installed (hook_host.c hook_start, before the game runs) only on 13.0.4 and 13.0.5 and only if 16 words of the function and the
 * three default tables in main.elf are the ones read off the 13.0.4 main.elf. On 13.0.5 the function is 0x71039a1b30 (+0x5b0) and
 * the tables are 0x1000 further on: the function and the ten it calls are the same words in both (branches and page addresses apart). SSBU_ZSTD_CHECK=1 (test): every call runs the lifted
 * function and the native one on the same snapshot of the DCtx + destination window and compares the return value and every byte;
 * a mismatch is logged and the lifted result is kept. Counts in the exit report ("zstd native:" line).
 *
 * zstd is (c) Yann Collet, Facebook, Inc., BSD licence (runtime/zstd135/LICENSE; the files keep their headers). */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <windows.h>
#include "hostrt.h"

/* ---------------------------------------------------------------- zstd 1.3.5, decompression side only, one unit */
static const void *zstdn_guest_table(const void *t);
#define ZSTDN_DEFAULT_DTABLE(t) ((const ZSTD_seqSymbol *)zstdn_guest_table(t))
#define ZSTD_STATIC_LINKING_ONLY
#define XXH_NAMESPACE ZSTDN_
#define DYNAMIC_BMI2 0                                 /* the game's code has no BMI2 variant; the DCtx's bmi2 field is 0 anyway */
#include "zstd135/error_private.c"
#include "zstd135/entropy_common.c"
#include "zstd135/fse_decompress.c"
#include "zstd135/zstd_common.c"
#include "zstd135/xxhash.c"
#include "zstd135/huf_decompress.c"
#include "zstd135/zstd_decompress.c"

/* ---------------------------------------------------------------- the hook */
#define ZN_FN 0x71039a1580ull                         /* ZSTD_decompressBlock_internal (13.0.4) */
#define ZN_FN_5 0x71039a1b30ull                       /* the same (13.0.5) */
#define ZN_DCTX_SIZE 0x271f0ull                        /* sizeof(ZSTD_DCtx) of 1.3.5 */
#define ZN_DST_REACH (ZSTD_BLOCKSIZE_MAX + 64)         /* a block writes at most 128 KB (+ the 8-byte wildcopy) from dst */
#define ZN_CHECK_WIN 0x40000ull                        /* CHECK: destination window snapshot (twice the reach: a write past the reach shows) */
static uint64_t g_zn_guest_tab[3];                     /* the game's LL / OF / ML default tables (same bytes as ours) */
static const void *zstdn_guest_table(const void *t) {
    if (t == LL_defaultDTable && g_zn_guest_tab[0]) return (const void *)(uintptr_t)g_zn_guest_tab[0];
    if (t == OF_defaultDTable && g_zn_guest_tab[1]) return (const void *)(uintptr_t)g_zn_guest_tab[1];
    if (t == ML_defaultDTable && g_zn_guest_tab[2]) return (const void *)(uintptr_t)g_zn_guest_tab[2];
    return t;
}
void r1_wrote(uint64_t a, uint64_t n);                 /* r1_state.c: host code that writes guest memory (nothing without the ring's marks) */
static ImportFn g_zn_orig;
static int g_zn_on, g_zn_check;
static volatile LONG64 g_zn_calls, g_zn_out, g_zn_ticks, g_zn_err;
static volatile LONG64 g_zc_calls, g_zc_bytes, g_zc_mism, g_zc_unmarked, g_zc_lifted_ticks;
static LONG64 g_zn_freq;

static size_t zn_native(uint64_t dctx, uint64_t dst, uint64_t cap, uint64_t src, uint64_t n, uint64_t frame) {
    r1_wrote(dctx, ZN_DCTX_SIZE);                      /* marked before the first write (the ring takes the old bytes first) */
    if (dst && cap) r1_wrote(dst, cap < ZN_DST_REACH ? cap : ZN_DST_REACH);
    return ZSTD_decompressBlock_internal((ZSTD_DCtx *)(uintptr_t)dctx, (void *)(uintptr_t)dst, (size_t)cap, (const void *)(uintptr_t)src, (size_t)n, (int)frame);
}
static void zn_count(size_t r, LONGLONG t0) {
    LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
    InterlockedIncrement64(&g_zn_calls);
    InterlockedAdd64(&g_zn_ticks, t1.QuadPart - t0);
    if (ZSTD_isError(r)) InterlockedIncrement64(&g_zn_err); else InterlockedAdd64(&g_zn_out, (LONG64)r);
}
static void zn_diff_log(const char *what, const uint8_t *a, const uint8_t *b, uint64_t n, uint64_t base, LONG64 k) {
    uint64_t first = n, last = 0, cnt = 0;
    for (uint64_t i = 0; i < n; i++) if (a[i] != b[i]) { if (first == n) first = i; last = i; cnt++; }
    if (!cnt || k > 40) return;
    printf("zstd native: CHECK MISMATCH #%lld in %s %llx: %llu bytes differ, offsets 0x%llx..0x%llx (lifted %02x native %02x at the first)\n", (long long)k, what,
           (unsigned long long)base, (unsigned long long)cnt, (unsigned long long)first, (unsigned long long)last, a[first], b[first]);
}
static void zn_check(Ctx *c, uint64_t dctx, uint64_t dst, uint64_t cap, uint64_t src, uint64_t n, uint64_t frame) {
    uint64_t win = dst ? (cap < ZN_CHECK_WIN ? cap : ZN_CHECK_WIN) : 0, reach = cap < ZN_DST_REACH ? cap : ZN_DST_REACH;
    uint8_t *s0 = (uint8_t *)malloc((size_t)(2 * (ZN_DCTX_SIZE + win)));
    if (!s0) { g_zn_orig(c); return; }
    uint8_t *sl = s0 + ZN_DCTX_SIZE + win;
    uint8_t *pd = (uint8_t *)(uintptr_t)dctx, *pw = (uint8_t *)(uintptr_t)dst;
    memcpy(s0, pd, (size_t)ZN_DCTX_SIZE); if (win) memcpy(s0 + ZN_DCTX_SIZE, pw, (size_t)win);
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
    g_zn_orig(c);                                      /* 1. the lifted decoder */
    QueryPerformanceCounter(&t1); InterlockedAdd64(&g_zc_lifted_ticks, t1.QuadPart - t0.QuadPart);
    uint64_t rl = c->x[0];
    memcpy(sl, pd, (size_t)ZN_DCTX_SIZE); if (win) memcpy(sl + ZN_DCTX_SIZE, pw, (size_t)win);
    memcpy(pd, s0, (size_t)ZN_DCTX_SIZE); if (win) memcpy(pw, s0 + ZN_DCTX_SIZE, (size_t)win);      /* 2. back to the snapshot */
    QueryPerformanceCounter(&t0);
    size_t rn = zn_native(dctx, dst, cap, src, n, frame);                                                /* 3. the native decoder */
    zn_count(rn, t0.QuadPart);
    LONG64 k = InterlockedIncrement64(&g_zc_calls);
    InterlockedAdd64(&g_zc_bytes, (LONG64)(ZN_DCTX_SIZE + win));
    int bad = rn != rl || memcmp(sl, pd, (size_t)ZN_DCTX_SIZE) || (win && memcmp(sl + ZN_DCTX_SIZE, pw, (size_t)win));
    if (win > reach && memcmp(s0 + ZN_DCTX_SIZE + reach, pw + reach, (size_t)(win - reach))) {
        LONG64 u = InterlockedIncrement64(&g_zc_unmarked);
        if (u <= 10) printf("zstd native: CHECK: the native decoder wrote past the marked reach (dst %llx cap %llu)\n", (unsigned long long)dst, (unsigned long long)cap);
    }
    if (bad) {
        LONG64 m = InterlockedIncrement64(&g_zc_mism);
        if (m <= 40) {
            printf("zstd native: CHECK MISMATCH #%lld (call %lld): return lifted %llx native %llx, src %llu bytes, cap %llu, frame %d\n", (long long)m, (long long)k,
                   (unsigned long long)rl, (unsigned long long)rn, (unsigned long long)n, (unsigned long long)cap, (int)frame);
            zn_diff_log("DCtx", sl, pd, ZN_DCTX_SIZE, dctx, m);
            if (win) zn_diff_log("dst", sl + ZN_DCTX_SIZE, pw, win, dst, m);
        }
        memcpy(pd, sl, (size_t)ZN_DCTX_SIZE); if (win) memcpy(pw, sl + ZN_DCTX_SIZE, (size_t)win);      /* keep the lifted result */
        rn = (size_t)rl;
    }
    free(s0);
    c->x[0] = rn;
    if ((k & 4095) == 0) printf("zstd native: CHECK %lld calls, %lld MB compared, %lld mismatches, %lld writes past the reach\n", (long long)k,
                                (long long)(g_zc_bytes >> 20), (long long)g_zc_mism, (long long)g_zc_unmarked);
}
static void zn_hook(Ctx *c, void *user) {
    (void)user;
    uint64_t dctx = c->x[0], dst = c->x[1], cap = c->x[2], src = c->x[3], n = c->x[4], frame = c->x[5];
    if (g_zn_check) { zn_check(c, dctx, dst, cap, src, n, frame); return; }
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    size_t r = zn_native(dctx, dst, cap, src, n, frame);
    zn_count(r, t0.QuadPart);
    c->x[0] = r;
}
void zstd_native_report(FILE *out) {
    if (!g_zn_on) return;
    double f = g_zn_freq ? (double)g_zn_freq : 1.0;
    fprintf(out, "zstd native: %lld block calls, %.1f MB out, %lld errors, native %.1f ms", (long long)g_zn_calls, (double)g_zn_out / 1048576.0, (long long)g_zn_err, 1000.0 * (double)g_zn_ticks / f);
    if (g_zn_check) fprintf(out, "; CHECK: %lld calls, %.1f MB compared, %lld MISMATCHES, %lld writes past the reach, lifted %.1f ms", (long long)g_zc_calls,
                            (double)g_zc_bytes / 1048576.0, (long long)g_zc_mism, (long long)g_zc_unmarked, 1000.0 * (double)g_zc_lifted_ticks / f);
    fprintf(out, "\n");
    fflush(out);
}
void zstd_native_install(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("SSBU_ZSTD_NATIVE");
    if (e && e[0] && atoi(e) != 1) return;      /* (test 0.2.94) default on; =0 off */
    static const uint32_t w0[8] = {0xa9ba6ffcu, 0xa90167fau, 0xa9025ff8u, 0xa90357f6u, 0xa9044ff4u, 0xa9057bfdu, 0x910143fdu, 0xd10743ffu};
    static const uint32_t w1[8] = {0x528e0788u, 0x8b080006u, 0x39400068u, 0xaa0303f6u, 0xaa0203f4u, 0xaa0103f3u, 0xaa0003f9u, 0x72000517u};    /* +0x64: dctx + 0x703c (entropy.rep) */
    uint64_t tab[3] = {0x7104ad84d8ull, 0x7104ad87e0ull, 0x7104ad88e8ull};
    const void *ours[3] = {LL_defaultDTable, OF_defaultDTable, ML_defaultDTable};
    const size_t tsz[3] = {sizeof LL_defaultDTable, sizeof OF_defaultDTable, sizeof ML_defaultDTable};
    int is5 = g_game_build == GAME_13_0_5;
    uint64_t a = GUEST_BASE + ((is5 ? ZN_FN_5 : ZN_FN) - 0x7100000000ull);
    if (is5) for (int i = 0; i < 3; i++) tab[i] = GA(tab[i]);
    if ((g_game_build != GAME_13_0_4 && !is5) || memcmp((const void *)(uintptr_t)a, w0, sizeof w0) || memcmp((const void *)(uintptr_t)(a + 0x64), w1, sizeof w1)) {
        printf("zstd native: SSBU_ZSTD_NATIVE: not the zstd 1.3.5 block decoder of 13.0.4 / 13.0.5 at %llx: off\n", (unsigned long long)a);
        return;
    }
    for (int i = 0; i < 3; i++)
        if (memcmp((const void *)(uintptr_t)tab[i], ours[i], tsz[i])) { printf("zstd native: SSBU_ZSTD_NATIVE: default table %d of main.elf differs from zstd 1.3.5's: off\n", i); return; }
    for (int i = 0; i < 3; i++) g_zn_guest_tab[i] = tab[i];
    { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_zn_freq = f.QuadPart; }
    const char *ck = getenv("SSBU_ZSTD_CHECK");
    g_zn_check = ck && atoi(ck) == 1;
    int hook_install(uint64_t addr, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);      /* fighter_sdk\hook_host.c */
    if (!hook_install(a, zn_hook, NULL, &g_zn_orig)) { printf("zstd native: SSBU_ZSTD_NATIVE: hook FAILED: off\n"); return; }
    g_zn_on = 1;
    printf("zstd native: SSBU_ZSTD_NATIVE: the zstd block decoder 0x%llx runs as native zstd 1.3.5 code%s\n", (unsigned long long)a,
           g_zn_check ? " (SSBU_ZSTD_CHECK=1: every call also runs the lifted decoder on the same snapshot and compares)" : "");
}
