/* The player's own game archive, read by the runtime itself (gpu_set_pictures.c), beside the game's own reads: data.arc, or the light
 * archive data.arcp (arcpack.c says what it is), or the linked one data.arcl (arclink.c), in the RomFS folder, in that order as the game
 * takes them. Read only, its own handles, any thread. Nothing of it is kept on the disk. And where the console's fonts are (nnpl.c). */
#include "gpu_set_port.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int arcl_load(const char *dir);                    /* (arclink.c) */
uint64_t arcl_pread(uint64_t off, void *buf, uint64_t size);
int rom_arc_read(u64 at, void *buf, u64 size);

typedef struct { u64 off, len, at; } Range;        /* (as data.arcp has them, sorted by off) */
typedef struct { HANDLE h; u64 size, n; Range *r; } Pack;
enum { ARC_NONE, ARC_WHOLE, ARC_LIGHT, ARC_LINKED };
static struct { int kind; Pack pack[2]; } arc;     /* pack: the archive's (or the whole file, without ranges), and data.arcp.extra's */
static INIT_ONCE arc_once = INIT_ONCE_STATIC_INIT;

static int file_read(HANDLE h, u64 at, void *buf, u64 size) {
    for (u64 done = 0; done < size;) {
        OVERLAPPED o = {0};
        DWORD want = size - done > 1u << 30 ? 1u << 30 : (DWORD)(size - done), got = 0;
        o.Offset = (DWORD)(at + done); o.OffsetHigh = (DWORD)((at + done) >> 32);
        if (!ReadFile(h, (u8 *)buf + done, want, &got, &o) || !got) return 0;
        done += got;
    }
    return 1;
}
static HANDLE file_open(const char *path, u64 *size) {
    LARGE_INTEGER n;
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(h, &n)) { CloseHandle(h); return NULL; }
    *size = (u64)n.QuadPart;
    return h;
}
static int pack_open(Pack *p, const char *path) {
    u64 size, head[3];
    HANDLE h = file_open(path, &size);
    if (!h) return 0;
    Range *r = NULL;
    int ok = size >= sizeof head && file_read(h, 0, head, sizeof head) && !memcmp(head, "SSBUARCP", 8) && head[2] && head[2] <= (size - sizeof head) / sizeof *r
             && (r = malloc((size_t)head[2] * sizeof *r)) && file_read(h, sizeof head, r, head[2] * sizeof *r);
    for (u64 i = 0; ok && i < head[2]; i++)
        ok = r[i].at <= size && r[i].len <= size - r[i].at && r[i].off + r[i].len >= r[i].off && (!i || r[i].off >= r[i - 1].off + r[i - 1].len);
    if (!ok) { free(r); CloseHandle(h); return 0; }
    *p = (Pack){h, head[1], head[2], r};
    return 1;
}
static BOOL CALLBACK arc_open_once(PINIT_ONCE once, PVOID arg, PVOID *out) {
    char dir[MAX_PATH], path[MAX_PATH + 32];
    const char *rom = getenv("SSBU_ROMFS");
    (void)once; (void)arg; (void)out;
    snprintf(dir, sizeof dir, "%s", rom && rom[0] ? rom : "..\\romfs");
    snprintf(path, sizeof path, "%s\\data.arc", dir);
    if ((arc.pack[0].h = file_open(path, &arc.pack[0].size))) arc.kind = ARC_WHOLE;
    else {
        snprintf(path, sizeof path, "%s\\data.arcp", dir);
        if (pack_open(&arc.pack[0], path)) {
            arc.kind = ARC_LIGHT;
            snprintf(path, sizeof path, "%s\\data.arcp.extra", dir);
            if (pack_open(&arc.pack[1], path) && arc.pack[1].size != arc.pack[0].size) arc.pack[1].n = 0;   /* (another archive's) */
        } else if (arcl_load(dir) == 1) arc.kind = ARC_LINKED;
    }
    os_log("[set] the game's files: %s\n", arc.kind == ARC_WHOLE ? "data.arc" : arc.kind == ARC_LIGHT ? "data.arcp, the light archive" : arc.kind == ARC_LINKED ? "data.arcl, the linked archive" : "none can be read");
    return TRUE;
}
/* The range that has byte `at`; NULL: this file hasn't it */
static const Range *pack_find(const Pack *p, u64 at) {
    u64 lo = 0, hi = p->n;
    while (lo < hi) { u64 mid = (lo + hi) / 2; if (p->r[mid].off + p->r[mid].len <= at) lo = mid + 1; else hi = mid; }
    return lo < p->n && p->r[lo].off <= at ? &p->r[lo] : NULL;
}
/* All of the bytes, or 0. The game's own reads take a hole of the light archive for zeros; here it is a file that isn't there. */
int rom_arc_read(u64 at, void *buf, u64 size) {
    InitOnceExecuteOnce(&arc_once, arc_open_once, NULL, NULL);
    if (arc.kind == ARC_NONE || at + size < at) return 0;
    if (arc.kind == ARC_LINKED) return arcl_pread(at, buf, size) == size;
    if (arc.kind == ARC_WHOLE) return at <= arc.pack[0].size && size <= arc.pack[0].size - at && file_read(arc.pack[0].h, at, buf, size);
    for (u64 done = 0; done < size;) {
        const Pack *p = &arc.pack[0];
        const Range *r = pack_find(p, at + done);
        if (!r) r = pack_find(p = &arc.pack[1], at + done);
        if (!r) return 0;
        u64 in = at + done - r->off, n = r->len - in < size - done ? r->len - in : size - done;
        if (!file_read(p->h, r->at + in, (u8 *)buf + done, n)) return 0;
        done += n;
    }
    return 1;
}

int arc_host_font(const char *name, char *path, size_t size) {   /* (nnpl.c load_font's two places) */
    const char *own = getenv("SSBU_FONTS");
    snprintf(path, size, "%s\\%s", own ? own : "..\\sysdata\\fonts", name);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return 1;
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
    char *end = n && n < sizeof exe ? strrchr(exe, '\\') : NULL;
    if (!end) return 0;
    *end = 0;
    snprintf(path, size, "%s\\fonts_open\\%s", exe, name);
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}
