/* Track V, session 11: the CONTAINER STORE made by the host itself (included by nvn_vk_m4.c; not a build unit of its own).
 *
 * Until session 10 the folder ..\cache\vk_containers was written by tools_vk/bnsh_extract.py; a PC that has never run that
 * tool had no preparation and no index. This file does the same reading in the host, on the preparation thread's helpers:
 * data.arc (%SSBU_ROMFS% or ..\romfs) is read as a flat file, without its file table: every zstd frame is opened with THE
 * GAME'S OWN zstd decoder (the lifted functions the feasibility demo host.c proved byte-exact: 0x71039a4040 = decompress
 * stream, 0x71039a3e70 = free stream), its first bytes say what the file is, and files that can hold a shader container
 * (effect files "EFFN" / "VFXB", container files "BNSH", and - new in session 11 - layout archives "SARC", which hold the
 * "__ArchiveShader" / "ArchiveShader" / "ArchiveShader-y2rgb" containers) are decoded whole and searched for the header
 * "BNSH" + byte-order mark 0xFEFF at +0x0C; the container is file-size bytes (u32 at +0x1C) from there. Each distinct
 * container (by content) becomes <fnv64>.bnsh.
 *
 * The decoder state is made HERE (zeroed host memory + the fields the game's own creator 0x7103541ae0 writes: allocator
 * pair, opaque pointer, largest window), with host malloc / free as its allocator, so no call reaches the game's heap from
 * our threads; the decoder itself is pure (tables in the image's read-only data). One guest register context and one guest
 * stack per helper thread.
 * While a build is under way the folder holds "store_building.txt"; a start that finds it builds again.
 *
 * (all shaders, 27/12) The programs of fighters, stages and items are not in BNSH containers but in the material shader
 * files ("HBSS", *.nushdb: 41 files, about 7,700 programs) and a few in the executable: each a control section (0x98761234)
 * with its code right behind it. They go into the store too, a file of theirs each: <fnv64>.nush = records {'NUSH', control
 * bytes, code bytes, 0}, control, code (nvn_vk_m4.c nush_walk). Until then nothing prepared them: each was translated and
 * its pipelines were made the first time the game drew with it. SSBU_VK_NUSH=0: left out, as before. */
#include "hostrt.h"

#define VKS_DCTX_SIZE 0x271f0u
#define VKS_ZSTD_DECOMPRESS GA(0x71039a4040ULL)
#define VKS_ZSTD_FREE GA(0x71039a3e70ULL)
#define VKS_SLICE (64ull << 20)
#define VKS_ROOM 0x40000ull

static void vks_h_alloc(Ctx *c) { c->x[0] = (uint64_t)(uintptr_t)malloc(c->x[1] ? (size_t)c->x[1] : 1); }
static void vks_h_free(Ctx *c) { if (c->x[1]) free((void *)(uintptr_t)c->x[1]); }

static struct {
    HANDLE map;
    int arcl;                           /* data.arcl (arclink.c, shared game data): no mapping, the bytes are read through the link */
    uint64_t total;
    volatile LONG64 next_slice, frames, opened, wanted, hits, dup, raw, bad, bytes_out, bytes_dec, scanned;
    volatile LONG ncont, nnush, nnushp;
    uint64_t fn_alloc, fn_free;
    CRITICAL_SECTION lock;
    uint64_t seen[8192];
    int nseen;
    char dir[240];
    int nthread;
    volatile LONG fail;
    int listed;                         /* the places of nvn_vk_store_list.h are read, not the whole archive */
    volatile LONG nlisted;
    FILE *dump;                         /* SSBU_VK_STORE_DUMP */
} VKS;

/* (29/12) WHERE THE CONTAINERS ARE. Of the 16.4 GB of 13.0.5's data.arc about 1 GB holds shaders, always at the same places. The list
 * (nvn_vk_store_list.h: place, size and fingerprint of each compressed file, nothing of its content) is made by one whole read with
 * SSBU_VK_STORE_DUMP=<file> and tools/vk/store_list.py. It is used only for an archive of exactly that size; each file's fingerprint is
 * checked before it is opened and the numbers found must be the list's: at the first difference everything is thrown away and the whole
 * archive is read as before. SSBU_VK_STORE_LIST=0: always the whole archive. */
typedef struct { uint64_t at; uint32_t size; uint64_t fp; } VksPlace;
#include "nvn_vk_store_list.h"
#define VKS_STR_(x) #x
#define VKS_STR(x) VKS_STR_(x)
static __declspec(thread) uint64_t t_vks_found[1024]; static __declspec(thread) int t_vks_nfound;      /* (the dump) what the file being read holds */
static void vks_note(uint64_t h) { if (VKS.dump && t_vks_nfound < 1024) t_vks_found[t_vks_nfound++] = h; }

static uint64_t vks_dctx_new(void) {
    uint8_t *d = calloc(1, VKS_DCTX_SIZE);
    if (!d) return 0;
    uint64_t a = (uint64_t)(uintptr_t)d;
    wr64(a + 28960, VKS.fn_alloc);
    wr64(a + 28968, VKS.fn_free);
    wr64(a + 28976, 0);
    wr64(a + 29064, 0x8000001ULL);          /* largest window the game's creator allows */
    return a;
}
static void vks_dctx_free(Ctx *c, uint64_t d) { c->x[0] = d; call_guest(c, VKS_ZSTD_FREE); }

static void vks_keep(const uint8_t *blob, uint32_t size, int raw) {
    uint64_t h = fnv(0xcbf29ce484222325ULL, blob, size) ^ ((uint64_t)size << 40);
    char path[400];
    vks_note(h);
    EnterCriticalSection(&VKS.lock);
    int k;
    for (k = 0; k < VKS.nseen; k++) if (VKS.seen[k] == h) break;
    if (k < VKS.nseen || VKS.nseen == 8192) { LeaveCriticalSection(&VKS.lock); InterlockedIncrement64(&VKS.dup); return; }
    VKS.seen[VKS.nseen++] = h;
    LeaveCriticalSection(&VKS.lock);
    snprintf(path, sizeof path, "%s/%016llx.bnsh", VKS.dir, (unsigned long long)h);
    FILE *f = fopen(path, "wb");
    int bad = !f || fwrite(blob, 1, size, f) != size;
    if (f && fclose(f)) bad = 1;      /* (29/12) a full disk is often said only here */
    if (bad) InterlockedIncrement(&VKS.fail);
    InterlockedIncrement(&VKS.ncont);
    InterlockedExchangeAdd64(&VKS.bytes_out, size);
    if (raw) InterlockedIncrement64(&VKS.raw);
}
static int vks_nush_on(void) { static int on = -1; if (on < 0) on = !(getenv("SSBU_VK_NUSH") && !atoi(getenv("SSBU_VK_NUSH"))); return on; }
#define VKS_HBSS 0x53534248u                       /* a .nushdb file */
static void vks_nush_in(const uint8_t *buf, size_t len) {
    if (!vks_nush_on()) return;
    size_t cap = 0, n = 0; uint8_t *out = NULL; int np = 0;
    for (size_t pos = 0; pos + 0x760 < len;) {
        const uint8_t *q = memchr(buf + pos, 0x34, len - pos - 0x760);
        uint32_t m, w[9];
        if (!q) break;
        pos = (size_t)(q - buf) + 1;
        memcpy(&m, q, 4);
        if (m != 0x98761234u) continue;
        memcpy(w, q + 0x6f0, sizeof w);            /* control bytes, -, code bytes, constants' bytes, constants' place, .., stage (+0x714) */
        memcpy(&w[8], q + 0x714, 4);
        size_t at = (size_t)(q - buf), head = w[8] == 5 ? 0 : 0x30, dl;
        if (w[0] < 0x760 || w[0] > 0x10000 || !w[2] || w[2] > (4u << 20) || w[3] > (4u << 20) || w[4] > (8u << 20)) continue;
        dl = head + w[2];
        if (w[3] && w[4] && (size_t)w[4] + w[3] > dl) dl = (size_t)w[4] + w[3];
        if (at + w[0] + dl > len) continue;
        if (head) { memcpy(&m, q + w[0], 4); if (m != 0x12345678u) continue; }
        size_t rl = 16 + (((size_t)w[0] + 15) & ~(size_t)15) + ((dl + 15) & ~(size_t)15);
        if (n + rl > cap) { size_t nc = cap ? cap * 2 : 1u << 20; while (nc < n + rl) nc *= 2; uint8_t *nb = realloc(out, nc); if (!nb) { InterlockedIncrement(&VKS.fail); break; } out = nb; cap = nc; }
        uint32_t h[4] = {0x4853554Eu, w[0], (uint32_t)dl, 0};
        memset(out + n, 0, rl);
        memcpy(out + n, h, 16); memcpy(out + n + 16, q, w[0]); memcpy(out + n + 16 + (((size_t)w[0] + 15) & ~(size_t)15), q + w[0], dl);
        n += rl; np++;
        pos = at + w[0];
    }
    if (np) {
        char path[400];
        snprintf(path, sizeof path, "%s/%016llx.nush", VKS.dir, (unsigned long long)(fnv(0xcbf29ce484222325ULL, out, n) ^ ((uint64_t)n << 40)));
        vks_note(fnv(0xcbf29ce484222325ULL, out, n) ^ ((uint64_t)n << 40));
        FILE *f = fopen(path, "wb");
        int bad = !f || fwrite(out, 1, n, f) != n;
        if (f && fclose(f)) bad = 1;      /* (29/12) a full disk is often said only here */
        if (bad) InterlockedIncrement(&VKS.fail);
        InterlockedIncrement(&VKS.nnush); InterlockedExchangeAdd(&VKS.nnushp, np); InterlockedExchangeAdd64(&VKS.bytes_out, (LONG64)n);
    }
    free(out);
}
static void vks_containers_in(const uint8_t *buf, size_t len) {
    size_t pos = 0;
    while (pos + 0x20 <= len) {
        const uint8_t *q = memchr(buf + pos, 'B', len - pos - 0x1f);
        if (!q) return;
        pos = (size_t)(q - buf);
        uint32_t m, size;
        memcpy(&m, q, 4);
        if (m == 0x48534E42u && q[0xC] == 0xff && q[0xD] == 0xfe) {
            memcpy(&size, q + 0x1C, 4);
            if (size >= 0x60 && size <= len - pos) { InterlockedIncrement64(&VKS.hits); vks_keep(q, size, 0); pos += size; continue; }
        }
        pos++;
    }
}
/* One zstd frame at `src` (at most `avail` bytes of the archive behind it). Returns the compressed bytes consumed when
 * the frame was decoded to its end (the caller skips them), 0 otherwise. */
static uint64_t vks_frame(Ctx *c, const uint8_t *src, uint64_t avail, const uint8_t *far_src, uint64_t far_avail) {
    uint8_t head[16];
    uint64_t d = vks_dctx_new(), in[3], out[3], ret, used = 0;
    if (!d) return 0;
    in[0] = (uint64_t)(uintptr_t)src; in[1] = avail < 0x22000 ? avail : 0x22000; in[2] = 0;
    out[0] = (uint64_t)(uintptr_t)head; out[1] = sizeof head; out[2] = 0;
    c->x[0] = d; c->x[1] = (uint64_t)(uintptr_t)out; c->x[2] = (uint64_t)(uintptr_t)in;
    call_guest(c, VKS_ZSTD_DECOMPRESS);
    ret = c->x[0];
    if (ret >= 0xffffffffffffff89ULL || out[2] < 4) { if (ret >= 0xffffffffffffff89ULL) InterlockedIncrement64(&VKS.bad); else InterlockedIncrement64(&VKS.opened); vks_dctx_free(c, d); return 0; }
    InterlockedIncrement64(&VKS.opened);
    uint32_t m;
    memcpy(&m, head, 4);
    if (m != 0x4E464645u /* EFFN */ && m != 0x42584656u /* VFXB */ && m != 0x48534E42u /* BNSH */ && m != 0x43524153u /* SARC */ && !(m == VKS_HBSS && vks_nush_on())) { vks_dctx_free(c, d); return 0; }
    InterlockedIncrement64(&VKS.wanted);
    /* whole: the same stream goes on, into a buffer that grows; the input is now the far view (the whole frame) */
    size_t cap = 4u << 20, n = (size_t)out[2];
    uint8_t *buf = malloc(cap);
    int ok = buf != NULL, calls = 0;
    if (ok) memcpy(buf, head, n);
    in[0] = (uint64_t)(uintptr_t)far_src; in[1] = far_avail;            /* in[2] (position) stays: same bytes, longer view */
    while (ok && ret != 0) {
        if (n == cap) { uint8_t *nb = cap < (1u << 30) ? realloc(buf, cap * 2) : NULL; if (!nb) { ok = 0; break; } buf = nb; cap *= 2; }
        out[0] = (uint64_t)(uintptr_t)(buf + n); out[1] = cap - n; out[2] = 0;
        uint64_t before = in[2];
        c->x[0] = d; c->x[1] = (uint64_t)(uintptr_t)out; c->x[2] = (uint64_t)(uintptr_t)in;
        call_guest(c, VKS_ZSTD_DECOMPRESS);
        ret = c->x[0];
        if (ret >= 0xffffffffffffff89ULL) { InterlockedIncrement64(&VKS.bad); ok = 0; break; }
        n += (size_t)out[2];
        if (out[2] == 0 && in[2] == before && ++calls > 4) { ok = 0; break; }       /* no progress: the archive ends inside the frame */
        if (in[2] >= in[1] && ret != 0 && out[2] == 0) { ok = 0; break; }
    }
    if (buf && n >= 0x60) { InterlockedExchangeAdd64(&VKS.bytes_dec, (LONG64)n); if (m != VKS_HBSS) vks_containers_in(buf, n); else if (ok) vks_nush_in(buf, n); }     /* like the Python tool: what was decoded is searched even when the frame broke; a material file only whole: a linked archive is read 512 KB first and its cut start went into the store as a second file */
    if (ok) used = in[2];
    free(buf);
    vks_dctx_free(c, d);
    return used;
}
/* (shared game data) the linked archive data.arcl cannot be mapped: its views are read through the link into memory of
 * ours. A slice is read whole (16 MB + the room); the far view of a wanted frame is read 512 KB first, then 4 times more
 * while the frame goes on past it (vks_frame gives 0 for a frame cut short), up to the 1 GB of the mapped case. */
uint64_t arcl_pread(uint64_t off, void *buf, uint64_t size); int arcl_load(const char *dir); uint64_t arcl_total(void);   /* arclink.c */
#define VKS_SLICE_ARCL (16ull << 20)
static uint64_t vks_far_arcl(Ctx *c, uint64_t at, uint64_t fo, uint64_t flen) {
    uint64_t want = 512ull << 10, used = 0;
    for (;;) {
        uint64_t n = want < flen ? want : flen;
        uint8_t *b = malloc((size_t)n);
        if (!b) { InterlockedIncrement(&VKS.fail); return 0; }
        if (arcl_pread(fo, b, n) != n) { free(b); InterlockedIncrement(&VKS.fail); return 0; }
        used = vks_frame(c, b + (at - fo), n - (at - fo), b + (at - fo), n - (at - fo));
        free(b);
        if (used || n == flen) return used;
        InterlockedDecrement64(&VKS.opened); InterlockedDecrement64(&VKS.wanted);     /* (counted again by the next try) */
        want *= 4;
    }
}
/* n bytes of the archive at `at` */
static int vks_read(uint64_t at, uint8_t *b, uint64_t n) {
    if (at + n > VKS.total) return 0;
    if (VKS.arcl) return arcl_pread(at, b, n) == n;
    uint64_t fo = at & ~0xffffull;
    const uint8_t *v = MapViewOfFile(VKS.map, FILE_MAP_READ, (DWORD)(fo >> 32), (DWORD)fo, (SIZE_T)(at + n - fo));
    if (!v) return 0;
    memcpy(b, v + (at - fo), (size_t)n);
    UnmapViewOfFile(v);
    return 1;
}
static void vks_dump(uint64_t at, uint64_t used) {      /* one line of the dump: place, size, fingerprint, what was found */
    uint8_t *b = t_vks_nfound && used ? malloc((size_t)used) : NULL;
    if (b && vks_read(at, b, used)) {
        uint64_t fp = fnv(0xcbf29ce484222325ULL, b, (uint32_t)used);
        EnterCriticalSection(&VKS.lock);
        fprintf(VKS.dump, "%llu %llu %016llx", (unsigned long long)at, (unsigned long long)used, (unsigned long long)fp);
        for (int k = 0; k < t_vks_nfound; k++) fprintf(VKS.dump, " %016llx", (unsigned long long)t_vks_found[k]);
        fprintf(VKS.dump, "\n");
        LeaveCriticalSection(&VKS.lock);
    }
    free(b);
}
static DWORD WINAPI vks_list_thread(void *arg) {
    Ctx *c = calloc(1, sizeof *c);
    size_t stack_size = 4u << 20;
    uint8_t *stack = _aligned_malloc(stack_size, 16);
    (void)arg;
    if (!c || !stack) { InterlockedIncrement(&VKS.fail); return 1; }
    c->x[31] = (uint64_t)(uintptr_t)(stack + stack_size - 256);
    for (;;) {
        LONG64 i = InterlockedIncrement64(&VKS.next_slice) - 1;
        if (i >= VKS_NPLACE || g_m4_quit || VKS.fail) break;
        const VksPlace *p = &vks_place[i];
        uint8_t *b = malloc(p->size);
        if (!b || !vks_read(p->at, b, p->size) || fnv(0xcbf29ce484222325ULL, b, p->size) != p->fp || vks_frame(c, b, p->size, b, p->size) != p->size) InterlockedIncrement(&VKS.fail);
        else InterlockedIncrement(&VKS.nlisted);
        free(b);
        InterlockedExchangeAdd64(&VKS.scanned, (LONG64)(VKS.total / VKS_NPLACE));      /* (the percentage) */
    }
    _aligned_free(stack);
    free(c);
    return 0;
}
static DWORD WINAPI vks_thread(void *arg) {
    Ctx *c = calloc(1, sizeof *c);
    size_t stack_size = 4u << 20;
    uint8_t *stack = _aligned_malloc(stack_size, 16);
    (void)arg;
    if (!c || !stack) { InterlockedIncrement(&VKS.fail); return 1; }
    c->x[31] = (uint64_t)(uintptr_t)(stack + stack_size - 256);
    uint64_t slice = VKS.arcl ? VKS_SLICE_ARCL : VKS_SLICE;
    uint64_t nslice = (VKS.total + slice - 1) / slice;
    uint8_t *sbuf = VKS.arcl ? malloc((size_t)(slice + VKS_ROOM)) : NULL;
    if (VKS.arcl && !sbuf) { InterlockedIncrement(&VKS.fail); free(c); _aligned_free(stack); return 1; }
    for (;;) {
        uint64_t s = (uint64_t)InterlockedIncrement64(&VKS.next_slice) - 1;
        if (s >= nslice || g_m4_quit) break;
        uint64_t lo = s * slice, hi = lo + slice < VKS.total ? lo + slice : VKS.total;
        uint64_t vlen = hi + VKS_ROOM < VKS.total ? hi + VKS_ROOM - lo : VKS.total - lo;
        const uint8_t *v = VKS.arcl ? (arcl_pread(lo, sbuf, vlen) == vlen ? sbuf : NULL) : MapViewOfFile(VKS.map, FILE_MAP_READ, (DWORD)(lo >> 32), (DWORD)lo, (SIZE_T)vlen);
        if (!v) { InterlockedIncrement(&VKS.fail); continue; }
        uint64_t end = hi - lo, lim = vlen >= 4 ? vlen - 3 : 0;
        if (end > lim) end = lim;
        for (uint64_t p = 0; p < end; p++) {
            const uint8_t *q = v + p;
            if (*q != 0x28 && *q != 'B') continue;
            uint32_t m;
            memcpy(&m, q, 4);
            if (m == 0xFD2FB528u) {
                InterlockedIncrement64(&VKS.frames);
                /* the far view: the frame from its start to (at most) 1 GB behind it, for a file decoded whole */
                uint64_t fo = (lo + p) & ~0xffffull, flen = VKS.total - fo < (1ull << 30) ? VKS.total - fo : (1ull << 30);
                uint64_t used;
                /* the far view is mapped only when the first bytes say the file is wanted: vks_frame gets it lazily */
                const uint8_t *fv = NULL;
                {   /* cheap first look without the far view */
                    uint8_t head[16];
                    uint64_t d = vks_dctx_new(), in[3], out[3], ret;
                    int want = 0;
                    if (d) {
                        in[0] = (uint64_t)(uintptr_t)q; in[1] = vlen - p < 0x22000 ? vlen - p : 0x22000; in[2] = 0;
                        out[0] = (uint64_t)(uintptr_t)head; out[1] = sizeof head; out[2] = 0;
                        c->x[0] = d; c->x[1] = (uint64_t)(uintptr_t)out; c->x[2] = (uint64_t)(uintptr_t)in;
                        call_guest(c, VKS_ZSTD_DECOMPRESS);
                        ret = c->x[0];
                        if (ret >= 0xffffffffffffff89ULL) InterlockedIncrement64(&VKS.bad);
                        else {
                            InterlockedIncrement64(&VKS.opened);
                            if (out[2] >= 4) { memcpy(&m, head, 4); want = m == 0x4E464645u || m == 0x42584656u || m == 0x48534E42u || m == 0x43524153u || (m == VKS_HBSS && vks_nush_on()); }
                        }
                        vks_dctx_free(c, d);
                    }
                    if (!want) continue;
                }
                if (VKS.arcl) {                                                       /* the linked archive: read, not mapped */
                    InterlockedDecrement64(&VKS.opened);                              /* vks_frame counts it again */
                    t_vks_nfound = 0;
                    used = vks_far_arcl(c, lo + p, fo, flen);
                    if (VKS.dump) vks_dump(lo + p, used);
                    if (used > 4) p += used - 1;
                    continue;
                }
                fv = MapViewOfFile(VKS.map, FILE_MAP_READ, (DWORD)(fo >> 32), (DWORD)fo, (SIZE_T)flen);
                if (!fv) { InterlockedIncrement(&VKS.fail); continue; }
                InterlockedDecrement64(&VKS.opened);                                 /* vks_frame counts it again */
                t_vks_nfound = 0;
                used = vks_frame(c, fv + (lo + p - fo), flen - (lo + p - fo), fv + (lo + p - fo), flen - (lo + p - fo));
                UnmapViewOfFile(fv);
                if (VKS.dump) vks_dump(lo + p, used);
                if (used > 4) p += used - 1;                                          /* the frame is done: go on behind it */
            } else if (m == 0x48534E42u && p + 0x60 <= vlen && q[0xC] == 0xff && q[0xD] == 0xfe) {       /* a container stored without compression */
                uint32_t size;
                int grsc = 0;
                memcpy(&size, q + 0x1C, 4);
                for (int k = 0x20; k + 4 <= 0x60; k++) if (!memcmp(q + k, "grsc", 4)) { grsc = 1; break; }
                if (grsc && size >= 0x60 && size <= (64u << 20) && lo + p + size <= VKS.total) {
                    uint64_t fo = (lo + p) & ~0xffffull, flen = lo + p + size - fo;
                    if (VKS.arcl) {                                                   /* the linked archive: read, not mapped */
                        uint8_t *b = malloc(size);
                        if (b && arcl_pread(lo + p, b, size) == size) vks_keep(b, size, 1);
                        free(b);
                        continue;
                    }
                    const uint8_t *fv = MapViewOfFile(VKS.map, FILE_MAP_READ, (DWORD)(fo >> 32), (DWORD)fo, (SIZE_T)flen);
                    if (fv) { vks_keep(fv + (lo + p - fo), size, 1); UnmapViewOfFile(fv); }
                }
            }
        }
        if (!VKS.arcl) UnmapViewOfFile(v);
        InterlockedExchangeAdd64(&VKS.scanned, (LONG64)(hi - lo));
    }
    free(sbuf);
    _aligned_free(stack);
    free(c);
    return 0;
}
/* Builds the store in `dir`. Returns the number of containers written (0: no archive, or nothing found). Blocks the
 * caller (the preparation thread) until done; the helpers run at normal priority: it is the first thing a first start
 * needs and it is seconds. */
void display_title_note(const char *note);      /* display.c */
static int vks_build(const char *dir) {
    char arc[400], mark[400];
    const char *rom = getenv("SSBU_ROMFS");
    LARGE_INTEGER fq, sz;
    QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk(), last = t0;
    snprintf(arc, sizeof arc, "%s\\data.arc", rom && rom[0] ? rom : "..\\romfs");
    if (GetFileAttributesA(arc) == INVALID_FILE_ATTRIBUTES) strcat(arc, "p");      /* the light archive (arcpack.c): its ranges are whole zstd frames */
    HANDLE fh = INVALID_HANDLE_VALUE;
    if (GetFileAttributesA(arc) == INVALID_FILE_ATTRIBUTES) {                        /* the linked archive data.arcl (arclink.c) */
        char rdir[400];
        snprintf(rdir, sizeof rdir, "%s", rom && rom[0] ? rom : "..\\romfs");
        arc[strlen(arc) - 1] = 'l';
        if (arcl_load(rdir) != 1) { printf("nvn_vk_store: %s cannot be used: no container store\n", arc); return 0; }
        memset(&VKS, 0, sizeof VKS);
        VKS.arcl = 1;
        VKS.total = arcl_total();
    } else {
        fh = CreateFileA(arc, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (fh == INVALID_HANDLE_VALUE || !GetFileSizeEx(fh, &sz)) { printf("nvn_vk_store: %s cannot be opened: no container store\n", arc); if (fh != INVALID_HANDLE_VALUE) CloseHandle(fh); return 0; }
        memset(&VKS, 0, sizeof VKS);
        VKS.total = (uint64_t)sz.QuadPart;
        VKS.map = CreateFileMappingA(fh, NULL, PAGE_READONLY, 0, 0, NULL);
        if (!VKS.map) { printf("nvn_vk_store: %s cannot be mapped: no container store\n", arc); CloseHandle(fh); return 0; }
    }
    snprintf(VKS.dir, sizeof VKS.dir, "%s", dir);
    CreateDirectoryA("../cache", NULL); CreateDirectoryA(dir, NULL);
    snprintf(mark, sizeof mark, "%s/store_building.txt", dir);
    { FILE *f = fopen(mark, "wb"); if (f) { fputs("the container store is being written\n", f); fclose(f); } else { printf("nvn_vk_store: the folder %s cannot be written: no container store\n", dir); if (VKS.map) CloseHandle(VKS.map); if (fh != INVALID_HANDLE_VALUE) CloseHandle(fh); return 0; } }
    InitializeCriticalSection(&VKS.lock);
    VKS.fn_alloc = hostfn_address("vk_store_zstd_alloc", vks_h_alloc);
    VKS.fn_free = hostfn_address("vk_store_zstd_free", vks_h_free);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    VKS.nthread = (int)si.dwNumberOfProcessors / 2;
    if (VKS.nthread > 12) VKS.nthread = 12;
    if (VKS.nthread < 2) VKS.nthread = 2;
    if (getenv("SSBU_VK_STORE_THREADS") && atoi(getenv("SSBU_VK_STORE_THREADS")) > 0 && atoi(getenv("SSBU_VK_STORE_THREADS")) <= 32) VKS.nthread = atoi(getenv("SSBU_VK_STORE_THREADS"));
    { const char *e = getenv("SSBU_VK_STORE_DUMP"); if (e && *e) VKS.dump = fopen(e, "w"); e = getenv("SSBU_VK_STORE_LIST");
      VKS.listed = !VKS.dump && VKS_NPLACE > 0 && VKS.total == VKS_LIST_TOTAL && !(e && e[0] == '0'); }
again:
    printf("nvn_vk_store: no container store in %s: reading %s%s (%.1f GB) with the game's own zstd decoder on %d threads (frame %lld)\n", dir, VKS.listed ? "the known places of " : "", arc, (double)VKS.total / 1073741824.0, VKS.nthread, (long long)nvn_front_frame_next());
    fflush(stdout);
    HANDLE th[32];
    for (int i = 0; i < VKS.nthread; i++) th[i] = CreateThread(NULL, 0, VKS.listed ? vks_list_thread : vks_thread, NULL, 0, NULL);
    for (;;) {
        DWORD w = WaitForMultipleObjects((DWORD)VKS.nthread, th, TRUE, 500);
        if (w != WAIT_TIMEOUT) break;
        g_store_pct = VKS.listed ? (int)(100 * (LONG64)VKS.nlisted / (VKS_NPLACE ? VKS_NPLACE : 1)) : (int)(100 * (uint64_t)VKS.scanned / (VKS.total ? VKS.total : 1));
        { char n[160]; snprintf(n, sizeof n, "first start: preparing the game data, %d %% (once; a few minutes on a slow disk)", g_store_pct); display_title_note(n); }
        if (tk() - last > 5 * fq.QuadPart) {
            last = tk();
            printf("nvn_vk_store: %d %% of data.arc read, %lld zstd frames, %lld files that can hold containers, %d containers (%.1f s, frame %lld)\n", g_store_pct, (long long)VKS.frames, (long long)VKS.wanted, (int)VKS.ncont, (double)(last - t0) / (double)fq.QuadPart, (long long)nvn_front_frame_next());
            fflush(stdout);
        }
    }
    for (int i = 0; i < VKS.nthread; i++) CloseHandle(th[i]);
    if (VKS.listed && !g_m4_quit && (VKS.fail || VKS.nlisted != VKS_NPLACE || VKS.ncont != VKS_LIST_NCONT || VKS.nnush != VKS_LIST_NNUSH || VKS.nnushp != VKS_LIST_NPROG)) {
        printf("nvn_vk_store: the known places do not fit this archive (%d of %d read, %d containers, %d material files with %d programs): the whole archive is read\n",
               (int)VKS.nlisted, VKS_NPLACE, (int)VKS.ncont, (int)VKS.nnush, (int)VKS.nnushp);
        VKS.listed = 0; VKS.fail = 0; VKS.nseen = 0; VKS.ncont = VKS.nnush = VKS.nnushp = 0;
        VKS.next_slice = VKS.frames = VKS.opened = VKS.wanted = VKS.hits = VKS.dup = VKS.raw = VKS.bad = VKS.bytes_out = VKS.bytes_dec = VKS.scanned = 0;
        goto again;
    }
    if (VKS.dump) { fclose(VKS.dump); VKS.dump = NULL; }
    if (VKS.listed) VKS.scanned = (LONG64)VKS.total;
    if (VKS.map) CloseHandle(VKS.map);
    if (fh != INVALID_HANDLE_VALUE) CloseHandle(fh);
    display_title_note(NULL);
    {   /* the containers built into the game's EXECUTABLE ("TextureShader", "IconShader", "ui2d_BuildinShader_Nvn_Binary",
         * "font_BuildinShader_Nvn_Binary": 4 in 13.0.4, two of them in its data segment, where the game changes them in place
         * when it starts): read from the file the runtime was started with, not from memory */
        const char *elf = __argc > 1 && __argv && __argv[1] && __argv[1][0] != '-' ? __argv[1] : "..\\binaries\\13.0.4\\main.elf";
        FILE *ef = fopen(elf, "rb");
        LONG before = VKS.ncont;
        if (ef) {
            _fseeki64(ef, 0, SEEK_END); long long en = _ftelli64(ef); _fseeki64(ef, 0, SEEK_SET);
            uint8_t *eb = en > 0x60 && en < (1ll << 30) ? malloc((size_t)en) : NULL;
            if (eb && fread(eb, 1, (size_t)en, ef) == (size_t)en) { vks_containers_in(eb, (size_t)en); vks_nush_in(eb, (size_t)en); }
            free(eb);
            fclose(ef);
        }
        printf("nvn_vk_store: %d container(s) built into the executable %s%s\n", (int)(VKS.ncont - before), elf, ef ? "" : " (the file cannot be opened)");
    }
    printf("nvn_vk_store: %d material shader files with %d programs (the executable's own among them)\n", (int)VKS.nnush, (int)VKS.nnushp);
    g_store_pct = 100;
    int whole = !g_m4_quit && !VKS.fail && (uint64_t)VKS.scanned == VKS.total;
    printf("nvn_vk_store: data.arc read in %.1f s (frame %lld): %lld zstd frames (%lld not decodable), %lld effect / container / layout files decoded whole (%lld MB), %d distinct containers (%lld of them stored uncompressed, %lld repeats), %.1f MB written to %s%s\n",
           (double)(tk() - t0) / (double)fq.QuadPart, (long long)nvn_front_frame_next(), (long long)VKS.frames, (long long)VKS.bad, (long long)VKS.wanted, (long long)(VKS.bytes_dec >> 20), (int)VKS.ncont, (long long)VKS.raw, (long long)VKS.dup, (double)VKS.bytes_out / 1048576.0, dir,
           whole ? "" : g_m4_quit ? ": STOPPED (the game is closing); the next start builds it again" : ": NOT COMPLETE (a file could not be mapped or written); the next start builds it again");
    fflush(stdout);
    if (whole) DeleteFileA(mark);
    DeleteCriticalSection(&VKS.lock);
    return whole ? (int)VKS.ncont : 0;
}
