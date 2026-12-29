/* (0.2.21) One file for the shader records (included by nvn_vk_m4.c). ..\cache\vk\spv and \stage hold about 75 000 small files: a
 * start after the PC was turned on opened each one, which is what the load's wait was (35 s here against 9 s with the files already
 * in memory, far worse on a hard disk). Once a preparation is done they are joined into shaders_v1.pack, read through a view of the
 * file, and the small files are removed (what the game makes later still goes to small files: both are read, the pack first).
 *
 * Layout: u32 'SPK1', u32 entries, u64 file size, then the entries sorted by (kind, hash): u64 hash, u32 kind, u32 size, u64 offset,
 * then the data. Kind: 0x100 spv, 0x200 | stage .st, 0x300 | stage .var.
 * Made after the game's load is done, on a thread at background priority; written to a temporary name and renamed when whole.
 * SSBU_VK_PACK=0: not used, not made. Any thread may read; the view is set once. */
#define VKP_FILE "shaders_v1.pack"
typedef struct { uint64_t h; uint32_t kind, size; uint64_t off; } VkpEntry;
static const VkpEntry *volatile g_vkp_index;
static const uint8_t *g_vkp_view;
static uint32_t g_vkp_n;
static uint64_t g_vkp_size;

static int vkp_cmp(uint32_t ka, uint64_t ha, const VkpEntry *b) {
    if (ka != b->kind) return ka < b->kind ? -1 : 1;
    return ha < b->h ? -1 : ha > b->h ? 1 : 0;
}
/* the record, or NULL (not in the pack: the small file may be there) */
static const void *vkp_get(uint32_t kind, uint64_t h, size_t *size) {
    const VkpEntry *ix = g_vkp_index;
    if (!ix) return NULL;
    uint32_t lo = 0, hi = g_vkp_n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int c = vkp_cmp(kind, h, &ix[mid]);
        if (!c) { *size = ix[mid].size; return g_vkp_view + ix[mid].off; }
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}
static int vkp_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_PACK"); on = !(e && e[0] == '0'); } return on; }
static int vkp_open(void) {
    if (g_vkp_index || !vkp_on()) return g_vkp_index != NULL;
    HANDLE f = CreateFileA(vkc_file(VKP_FILE), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
    HANDLE m = sz.QuadPart > 16 ? CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
    const uint8_t *v = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : NULL;
    CloseHandle(f);
    if (m) CloseHandle(m);
    if (!v) return 0;
    uint32_t magic = *(const uint32_t *)v, n = ((const uint32_t *)v)[1];
    if (magic != 0x314B5053 || *(const uint64_t *)(v + 8) != (uint64_t)sz.QuadPart || 16 + (uint64_t)n * sizeof(VkpEntry) > (uint64_t)sz.QuadPart) {
        printf("nvn_vk_pack: %s is not whole: not used\n", VKP_FILE); fflush(stdout);
        UnmapViewOfFile(v);
        return 0;
    }
    g_vkp_view = v; g_vkp_n = n; g_vkp_size = (uint64_t)sz.QuadPart;
    MemoryBarrier();
    g_vkp_index = (const VkpEntry *)(v + 16);
    printf("nvn_vk_pack: %s: %u records, %llu MB\n", VKP_FILE, n, (unsigned long long)(sz.QuadPart >> 20)); fflush(stdout);
    return 1;
}

/* (shader_load = start) the whole file read ahead in one go, in file order: what makes the load fast after the PC was turned on */
static DWORD WINAPI vkp_prefetch_thread(LPVOID a) {
    (void)a;
    typedef struct { PVOID VirtualAddress; SIZE_T NumberOfBytes; } Range;
    typedef BOOL (WINAPI *Prefetch)(HANDLE, ULONG_PTR, Range *, ULONG);
    Prefetch p = (Prefetch)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "PrefetchVirtualMemory");
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
    if (!p || !g_vkp_index || !GlobalMemoryStatusEx(&ms) || ms.ullAvailPhys < g_vkp_size + (g_vkp_size >> 2)) return 0;
    Range r = {(PVOID)g_vkp_view, (SIZE_T)g_vkp_size};
    LONG64 t0 = tk();
    BOOL ok = p(GetCurrentProcess(), 1, &r, 0);
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    printf("nvn_vk_pack: read ahead asked %s in %.2f s\n", ok ? "and answered" : "and refused", (double)(tk() - t0) / (double)fq.QuadPart); fflush(stdout);
    return 0;
}
static void vkp_prefetch(void) { if (g_vkp_index) { HANDLE t = CreateThread(NULL, 0, vkp_prefetch_thread, NULL, 0, NULL); if (t) CloseHandle(t); } }

typedef struct { uint64_t h; uint32_t kind, size; uint64_t off; char name[40]; } VkpNew;
static int vkp_new_cmp(const void *a, const void *b) {
    const VkpNew *x = a, *y = b;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    return x->h < y->h ? -1 : x->h > y->h ? 1 : 0;
}
/* (0.2.72, field crash 24/11 417eae60: malloc of the index (1.8 MB) returned NULL with the commit exhausted by a host fiber leak and was
 * written: access violation at 0) every allocation of the pack's build checked: none, the work is skipped with a line (the small files
 * stay, the pack is made at a later start). SSBU_VK_PACK_OOMCHECK=0: not checked, as before. */
static int vkp_oomcheck(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_PACK_OOMCHECK"); on = !(e && e[0] == '0'); } return on; }
static void vkp_list(const char *sub, VkpNew **list, uint32_t *n, uint32_t *cap) {
    char pat[300];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s/%s/*", vkc_dir(), sub);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        unsigned long long hash = 0;
        int s = 0;
        char ext[8] = "";
        uint32_t kind;
        if (sscanf(fd.cFileName, "%llx.%3s", &hash, ext) == 2 && !strcmp(ext, "spv") && !strcmp(sub, "spv")) kind = 0x100;
        else if (sscanf(fd.cFileName, "%d_%llx.%3s", &s, &hash, ext) == 3 && !strcmp(sub, "stage") && (!strcmp(ext, "st") || !strcmp(ext, "var"))) kind = (ext[0] == 's' ? 0x200u : 0x300u) | (uint32_t)s;
        else continue;
        if (*n == *cap) {
            uint32_t nc = *cap ? *cap * 2 : 65536; VkpNew *nl = realloc(*list, nc * sizeof **list);
            if (!nl && vkp_oomcheck()) { printf("nvn_vk_pack: no memory for the list of %u small files: listed so far, the rest left out\n", *n); fflush(stdout); break; }
            *list = nl; *cap = nc;
        }
        VkpNew *e = &(*list)[(*n)++];
        e->h = hash; e->kind = kind; e->size = fd.nFileSizeLow;
        snprintf(e->name, sizeof e->name, "%s", fd.cFileName);
        e->off = (uint64_t)(uintptr_t)sub;           /* (the folder, until the offsets are known) */
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
static int wipe_glob(const char *pattern);
/* a stop while the small files were being removed: the rest of them. The .var files stay: one beside the pack holds only what came later. */
static void vkp_clean(void) {
    VkpNew *l = NULL; uint32_t n = 0, cap = 0, gone = 0;
    size_t sz;
    vkp_list("stage", &l, &n, &cap);
    vkp_list("spv", &l, &n, &cap);
    for (uint32_t i = 0; i < n; i++) {
        if ((l[i].kind & 0xf00) == 0x300 || !vkp_get(l[i].kind, l[i].h, &sz)) continue;
        char path[300];
        snprintf(path, sizeof path, "%s/%s/%s", vkc_dir(), l[i].kind == 0x100 ? "spv" : "stage", l[i].name);
        if (DeleteFileA(path)) gone++;
    }
    if (gone) { printf("nvn_vk_pack: %u small files left by a stop removed\n", gone); fflush(stdout); }
    free(l);
}
/* (29/12) THE PACK WRITTEN DIRECTLY. The preparation wrote each record as a small file (59 131 of them) and the next start read them all
 * into the pack and removed them. In SSBU_PREPARE_ONLY the records now go one behind the other into shaders_new.pack, which has room for
 * the pack's header and index at its start: at the end of the preparation the index is written there and the file renamed; no record is
 * copied. Each record has a head of its own ('SPKR', kind, size, 0, hash): a stopped preparation goes on from the whole records found
 * (its last 4 MB at most are lost). The small files stay the way of everything made outside the preparation, and of a record that does
 * not fit. SSBU_VK_PACK_DIRECT=0: small files, as before. (The Mac packs its SPIR-V when it writes the file, spz_write: not used there.) */
#ifdef __linux__
#include <sys/file.h>
#endif
#define VKJ_FILE "shaders_new.pack"
#define VKJ_CAP 131072u                                 /* records there is room for in the index (3 MB) */
#define VKJ_DATA (16 + (uint64_t)VKJ_CAP * sizeof(VkpEntry))
typedef struct { uint32_t magic, kind, size, zero; uint64_t h; } VkjHead;
typedef struct { VkpEntry e; uint32_t next; } VkjRec;   /* next: + 1, of the same bucket, newest first */
static struct {
    volatile LONG on;
    CRITICAL_SECTION lk;
    HANDLE f;
    VkjRec *r; uint32_t n; uint32_t *bucket;
    uint8_t *buf; uint32_t have;
    uint64_t pos;                                       /* where buf goes */
} VKJ;
enum { VKJ_BUF = 4 << 20 };
static int vkj_io(int wr, uint64_t at, void *b, uint32_t n) {
    LARGE_INTEGER li; DWORD k = 0;
    li.QuadPart = (LONGLONG)at;
    return SetFilePointerEx(VKJ.f, li, NULL, FILE_BEGIN) && (wr ? WriteFile(VKJ.f, b, n, &k, NULL) : ReadFile(VKJ.f, b, n, &k, NULL)) && k == n;
}
static uint32_t vkj_slot(uint32_t kind, uint64_t h) { return (uint32_t)((h ^ (h >> 32)) * 31u + kind) & 65535u; }
static void vkj_add(uint32_t kind, uint64_t h, uint32_t size, uint64_t off) {
    VkjRec *r = &VKJ.r[VKJ.n]; uint32_t b = vkj_slot(kind, h);
    r->e.h = h; r->e.kind = kind; r->e.size = size; r->e.off = off; r->next = VKJ.bucket[b];
    VKJ.bucket[b] = ++VKJ.n;
}
static int vkj_flush(void) { if (VKJ.have && !vkj_io(1, VKJ.pos, VKJ.buf, VKJ.have)) return 0; VKJ.pos += VKJ.have; VKJ.have = 0; return 1; }
static void vkj_free(void) {
    free(VKJ.r); free(VKJ.bucket); free(VKJ.buf); VKJ.r = NULL; VKJ.bucket = NULL; VKJ.buf = NULL; VKJ.n = VKJ.have = 0;
    if (VKJ.f && VKJ.f != INVALID_HANDLE_VALUE) CloseHandle(VKJ.f);
    VKJ.f = NULL;
}
/* before the workers start. A new one only for the preparation alone and an empty cache; one that was left by a stop always */
static void vkj_open(int prepare_only) {
#ifndef __APPLE__
    const char *e = getenv("SSBU_VK_PACK_DIRECT");
    if (!vkp_on() || g_vkp_index || VKJ.on || (e && e[0] == '0')) return;
    int there = GetFileAttributesA(vkc_file(VKJ_FILE)) != INVALID_FILE_ATTRIBUTES;
    if (!there) {
        VkpNew *l = NULL; uint32_t n = 0, cap = 0;
        if (!prepare_only) return;
        vkp_list("stage", &l, &n, &cap); free(l);
        if (n) return;
    }
    VKJ.f = CreateFileA(vkc_file(VKJ_FILE), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (VKJ.f == INVALID_HANDLE_VALUE) { VKJ.f = NULL; return; }      /* (Windows: another game has it) */
#ifdef __linux__
    if (flock(plat_handle_fd(VKJ.f), LOCK_EX | LOCK_NB)) { CloseHandle(VKJ.f); VKJ.f = NULL; return; }
#endif
    VKJ.r = malloc(VKJ_CAP * sizeof *VKJ.r); VKJ.bucket = calloc(65536, sizeof *VKJ.bucket); VKJ.buf = malloc(VKJ_BUF);
    if (!VKJ.r || !VKJ.bucket || !VKJ.buf) { vkj_free(); return; }
    LARGE_INTEGER sz; sz.QuadPart = 0; GetFileSizeEx(VKJ.f, &sz);
    VKJ.pos = VKJ_DATA;
    while (VKJ.n < VKJ_CAP && VKJ.pos + sizeof(VkjHead) <= (uint64_t)sz.QuadPart) {      /* the whole records of a stopped preparation */
        VkjHead hd;
        if (!vkj_io(0, VKJ.pos, &hd, sizeof hd) || hd.magic != 0x524B5053u || hd.size > VKJ_BUF || VKJ.pos + sizeof hd + hd.size > (uint64_t)sz.QuadPart) break;
        vkj_add(hd.kind, hd.h, hd.size, VKJ.pos + sizeof hd);
        VKJ.pos += sizeof hd + ((hd.size + 7u) & ~7u);
    }
    InitializeCriticalSection(&VKJ.lk);
    MemoryBarrier();
    VKJ.on = 1;
    if (VKJ.n) printf("nvn_vk_pack: %s goes on: %u records, %llu MB\n", VKJ_FILE, VKJ.n, (unsigned long long)(VKJ.pos >> 20));
    else printf("nvn_vk_pack: the preparation writes its records into one file, %s (SSBU_VK_PACK_DIRECT=0: small files)\n", VKJ_FILE);
    fflush(stdout);
#else
    (void)prepare_only;
#endif
}
/* 1: the record is in the file being made (0: the caller writes its small file) */
static int vkj_put(uint32_t kind, uint64_t h, const void *d, size_t n) {
    int ok = 0;
    if (!VKJ.on || n > VKJ_BUF / 2) return 0;
    EnterCriticalSection(&VKJ.lk);
    uint32_t room = (uint32_t)sizeof(VkjHead) + (((uint32_t)n + 7u) & ~7u);
    if (VKJ.on && VKJ.n < VKJ_CAP && (VKJ.have + room <= VKJ_BUF || vkj_flush())) {
        VkjHead hd = {0x524B5053u, kind, (uint32_t)n, 0, h};
        memcpy(VKJ.buf + VKJ.have, &hd, sizeof hd);
        memcpy(VKJ.buf + VKJ.have + sizeof hd, d, n);
        memset(VKJ.buf + VKJ.have + sizeof hd + n, 0, room - sizeof hd - n);
        vkj_add(kind, h, (uint32_t)n, VKJ.pos + VKJ.have + sizeof hd);
        VKJ.have += room;
        ok = 1;
    }
    LeaveCriticalSection(&VKJ.lk);
    return ok;
}
static int vkj_read(const VkpEntry *e, uint8_t *b) {
    if (e->off >= VKJ.pos) { memcpy(b, VKJ.buf + (e->off - VKJ.pos), e->size); return 1; }
    return vkj_io(0, e->off, b, e->size);
}
/* the record (malloc'ed; b = NULL: only whether it is there), all of them one behind the other for kind 0x300 (.var); 0: not there */
static int vkj_get(uint32_t kind, uint64_t h, void **b, size_t *size) {
    int found = 0; size_t n = 0;
    if (!VKJ.on) return 0;
    EnterCriticalSection(&VKJ.lk);
    if (VKJ.on) {
        uint32_t first = VKJ.bucket[vkj_slot(kind, h)];
        for (uint32_t i = first; i; i = VKJ.r[i - 1].next) {
            const VkpEntry *e = &VKJ.r[i - 1].e;
            if (e->h != h || e->kind != kind) continue;
            found = 1; n += e->size;
            if ((kind & 0xf00) != 0x300) break;
        }
        if (found && b) {
            uint8_t *d = malloc(n + 1); size_t at = n;      /* newest first: filled from the end */
            for (uint32_t i = first; d && i && at; i = VKJ.r[i - 1].next) {
                const VkpEntry *e = &VKJ.r[i - 1].e;
                if (e->h != h || e->kind != kind) continue;
                at -= e->size;
                if (!vkj_read(e, d + at)) { free(d); d = NULL; }
            }
            if (d) { *b = d; *size = n; } else found = 0;
        }
    }
    LeaveCriticalSection(&VKJ.lk);
    return found;
}
static int vkj_cmp(const void *a, const void *b) {      /* by kind and hash; the later of two first */
    const VkpEntry *x = a, *y = b; int c = vkp_cmp(x->kind, x->h, y);
    return c ? c : x->off > y->off ? -1 : x->off < y->off;
}
/* the end of the preparation: the index goes to the start of the file, the file gets the pack's name. No worker writes any more, or its
 * record goes to a small file from here on. 0: not made (the file stays: the next start goes on from it) */
static int vkj_finish(void) {
    if (!VKJ.on) return 0;
    LONG64 t0 = tk(), t1;
    EnterCriticalSection(&VKJ.lk);
    uint32_t n0 = VKJ.n, k = 0; int ok = 1;
    VkpEntry *ix = malloc(((size_t)n0 + 1) * sizeof *ix);
    for (uint32_t i = 0; ix && i < n0; i++) ix[i] = VKJ.r[i].e;
    if (ix) qsort(ix, n0, sizeof *ix, vkj_cmp); else ok = 0;
    for (uint32_t i = 0; ok && i < n0;) {
        uint32_t j = i + 1;
        while (j < n0 && ix[j].h == ix[i].h && ix[j].kind == ix[i].kind) j++;
        VkpEntry e = ix[i];
        if ((e.kind & 0xf00) == 0x300 && j - i > 1) {      /* the variants of one code, listed one at a time: one record */
            size_t n = 0; uint8_t *d;
            for (uint32_t m = i; m < j; m++) n += ix[m].size;
            d = malloc(n); ok = d != NULL && n <= VKJ_BUF;
            for (uint32_t m = j, at = 0; ok && m-- > i; at += ix[m].size) ok = vkj_read(&ix[m], d + at);
            if (ok && VKJ.have + n + 8 > VKJ_BUF) ok = vkj_flush();
            if (ok) { memcpy(VKJ.buf + VKJ.have, d, n); e.off = VKJ.pos + VKJ.have; e.size = (uint32_t)n; VKJ.have += ((uint32_t)n + 7u) & ~7u; }
            free(d);
        }
        ix[k++] = e;
        i = j;
    }
    ok = ok && k >= 100 && vkj_flush();
    if (ok) {
        uint32_t head[4] = {0x314B5053u, k}; memcpy(head + 2, &VKJ.pos, 8);
        LARGE_INTEGER end; end.QuadPart = (LONGLONG)VKJ.pos;
        ok = SetFilePointerEx(VKJ.f, end, NULL, FILE_BEGIN) && SetEndOfFile(VKJ.f) && vkj_io(1, 16, ix, k * (uint32_t)sizeof *ix) && vkj_io(1, 0, head, 16);
    }
    free(ix);
    t1 = tk();
    if (ok) FlushFileBuffers(VKJ.f);
    char fin[300]; uint64_t size = VKJ.pos;
    snprintf(fin, sizeof fin, "%s", vkc_file(VKP_FILE));
    CloseHandle(VKJ.f); VKJ.f = NULL;
    if (ok) ok = MoveFileExA(vkc_file(VKJ_FILE), fin, MOVEFILE_REPLACE_EXISTING) != 0;
    if (ok) vkp_open();                                 /* (a reader that missed both finds nothing and makes its record again) */
    VKJ.on = 0;
    vkj_free();
    LeaveCriticalSection(&VKJ.lk);
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    if (ok) printf("nvn_vk_pack: %s made without small files: %u records, %llu MB; index %.2f s, on the disk after %.2f s\n", VKP_FILE, k, (unsigned long long)(size >> 20), (double)(t1 - t0) / (double)fq.QuadPart, (double)(tk() - t0) / (double)fq.QuadPart);
    else printf("nvn_vk_pack: %s could not be ended (disk full?): it stays, the next start goes on from it\n", VKJ_FILE);
    fflush(stdout);
    return ok;
}
static DWORD WINAPI vkp_build_thread(LPVOID a) {
    (void)a;
    if (VKJ.on && vkj_finish()) return 0;
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    HANDLE one = CreateMutexA(NULL, FALSE, "ssbu_vk_pack");           /* two games on one PC: one makes it */
    if (one && WaitForSingleObject(one, 0) == WAIT_TIMEOUT) { CloseHandle(one); return 0; }
    if (vkp_open()) { vkp_clean(); if (one) { ReleaseMutex(one); CloseHandle(one); } return 0; }
    wipe_glob(VKP_FILE ".tmp*");
    char tmp[300], fin[300];
    snprintf(tmp, sizeof tmp, "%s/%s.tmp%lu", vkc_dir(), VKP_FILE, GetCurrentProcessId());
    snprintf(fin, sizeof fin, "%s/%s", vkc_dir(), VKP_FILE);
    VkpNew *l = NULL; uint32_t n = 0, cap = 0;
    LONG64 t0 = tk();
    vkp_list("stage", &l, &n, &cap);
    vkp_list("spv", &l, &n, &cap);
    if (n < 100) { free(l); if (one) { ReleaseMutex(one); CloseHandle(one); } return 0; }
    qsort(l, n, sizeof *l, vkp_new_cmp);
    HANDLE out = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (out == INVALID_HANDLE_VALUE) { free(l); if (one) { ReleaseMutex(one); CloseHandle(one); } return 0; }
    uint64_t pos = 16 + (uint64_t)n * sizeof(VkpEntry);
    enum { BUF = 4 << 20 };
    uint8_t *buf = malloc(BUF);
    if (!buf && vkp_oomcheck()) {
        CloseHandle(out); DeleteFileA(tmp); free(l);
        printf("nvn_vk_pack: no memory for the copy buffer (%u MB): not made now, the small files stay\n", (unsigned)(BUF >> 20)); fflush(stdout);
        if (one) { ReleaseMutex(one); CloseHandle(one); }
        return 0;
    }
    LARGE_INTEGER at; at.QuadPart = (LONGLONG)pos;
    SetFilePointerEx(out, at, NULL, FILE_BEGIN);
    uint32_t have = 0, kept = 0;
    DWORD w;
    int bad = 0;
    for (uint32_t i = 0; i < n && !bad; i++) {
        VkpNew *e = &l[i];
        char path[300];
        snprintf(path, sizeof path, "%s/%s/%s", vkc_dir(), (const char *)(uintptr_t)e->off, e->name);
        e->off = (uint64_t)-1;
        HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (f == INVALID_HANDLE_VALUE) continue;
        DWORD size = GetFileSize(f, NULL), got = 0;
        if (size > (DWORD)BUF) { CloseHandle(f); continue; }          /* (none is that large: stays a small file) */
        have += (uint32_t)((4u - ((pos + have) & 3u)) & 3u);          /* the words of a shader, aligned */
        if (have + size > BUF) { if (!WriteFile(out, buf, have, &w, NULL) || w != have) bad = 1; pos += have; have = 0; }
        if (ReadFile(f, buf + have, size, &got, NULL) && got == size) { e->off = pos + have; e->size = size; have += size; kept++; }
        CloseHandle(f);
    }
    if (have && !bad) { if (!WriteFile(out, buf, have, &w, NULL) || w != have) bad = 1; pos += have; }
    free(buf);
    if (!bad) {
        VkpEntry *ix = malloc(n * sizeof *ix);
        uint32_t k = 0;
        if (!ix && vkp_oomcheck()) { bad = 1; printf("nvn_vk_pack: no memory for the index of %u records (%.1f MB): not made now (the small files stay)\n", n, (double)n * sizeof *ix / 1048576.0); fflush(stdout); }
        else {
        for (uint32_t i = 0; i < n; i++) if (l[i].off != (uint64_t)-1) { ix[k].h = l[i].h; ix[k].kind = l[i].kind; ix[k].size = l[i].size; ix[k].off = l[i].off; k++; }
        uint32_t head[2] = {0x314B5053, k};
        at.QuadPart = 0;
        SetFilePointerEx(out, at, NULL, FILE_BEGIN);
        /* (the entries take room for all that were listed; the ones left out only leave a gap: the offsets are absolute) */
        if (!WriteFile(out, head, 8, &w, NULL) || !WriteFile(out, &pos, 8, &w, NULL) || !WriteFile(out, ix, k * (DWORD)sizeof *ix, &w, NULL) || w != k * sizeof *ix) bad = 1;
        free(ix);
        }
    }
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);      /* (the last part at normal priority: at background priority, during a fight, it did not end in minutes) */
    FlushFileBuffers(out);
    CloseHandle(out);
    if (bad || !MoveFileExA(tmp, fin, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(tmp);
        printf("nvn_vk_pack: not made (disk full?): the small files stay\n"); fflush(stdout);
        free(l);
        if (one) { ReleaseMutex(one); CloseHandle(one); }
        return 0;
    }
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    printf("nvn_vk_pack: %s made: %u records, %llu MB, %.1f s\n", VKP_FILE, kept, (unsigned long long)(pos >> 20), (double)(tk() - t0) / (double)fq.QuadPart); fflush(stdout);
    if (vkp_open()) {                                /* whole and in use: the small files it holds go */
        uint32_t gone = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (l[i].off == (uint64_t)-1) continue;
            char path[300];
            snprintf(path, sizeof path, "%s/%s/%s", vkc_dir(), l[i].kind == 0x100 ? "spv" : "stage", l[i].name);
            if (DeleteFileA(path)) gone++;
        }
        printf("nvn_vk_pack: %u small files removed, %.1f s in all\n", gone, (double)(tk() - t0) / (double)fq.QuadPart); fflush(stdout);
    }
    free(l);
    if (one) { ReleaseMutex(one); CloseHandle(one); }
    return 0;
}
static void vkp_after_load(void) {
    if (!vkp_on()) return;
    HANDLE t = CreateThread(NULL, 0, vkp_build_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
