/* The stages' pictures on the strike screen (gpu_set.c): the game's own, of its stage select, read out of the player's
 * data.arc when Ranked is picked, once, on a thread of its own. Nothing of them is kept on the disk. data.arc's file table is
 * read as tools/arc.py reads it; a picture is ui/replace/stage/stage_2/stage_2_<name>.bntx (ui/replace_patch/... for the
 * stages the updates added), 512 x 256 in BC7. All of them go into one picture, the overlay's one a frame. What can't be
 * read is left out, with a line in the log: that stage's tile stays plain. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu_set_port.h"
#include "gpu_set.h"
#include "ranked_set.h"
#include "set_menu_sound.h"

#include "zstd_read.h"

int rom_arc_read(u64 at, void *buf, u64 size);   /* (arc_host.c) data.arc's bytes, 0 when they can't be read */
int tex_decode_rgba8(int nvn_format, const void *src, int w, int h, uint8_t *dst);   /* (tex_decode.c) */
size_t tex_bl_size(int wbytes, int hrows, int depth, int bh_log2, int bd_log2);
void tex_bl_to_linear(void *dst, const void *src, int wbytes, int hrows, int depth, int bh_log2, int bd_log2);

static const char *const PICTURE[RS_STAGES] = {"battlefield", "battlefields", "poke_stadium2", "animal_village",
                                               "animal_city", "end"};
#define ARC_LOW40 0xFFFFFFFFFFull
static void *volatile pic_all;
static unsigned pic_have;

/* data.arc's file table (tools/arc.py Arc): where each of its lists begins, and how many entries it has */
typedef struct { u64 at, n; u32 size; } ArcList;
typedef struct {
    u8 *t; u64 size, files;            /* the table; where the files' data begins in data.arc */
    u64 buckets_at; u32 buckets;
    ArcList hashes, paths, indices, infos, to_datas, folders, datas;
} ArcTable;

static const u8 *arc_entry(const ArcTable *a, const ArcList *l, u64 i) {
    return i < l->n && l->at + (i + 1) * l->size <= a->size ? a->t + l->at + i * l->size : NULL;
}
static u32 arc_u32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 arc_u64(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }

/* size bytes of data.arc, unpacked from `stored` when packed; to free */
static u8 *arc_bytes(u64 at, u64 stored, u64 size, int packed) {
    if (!stored || !size || stored > 256u << 20 || size > 256u << 20 || (!packed && stored != size)) return NULL;
    u8 *in = malloc(stored + 8), *out = in;
    if (!in) return NULL;
    memset(in + stored, 0, 8);
    int ok = rom_arc_read(at, in, stored);
    if (ok && packed) {
        out = malloc(size);
        ok = out && zstd_read(in, stored, out, size);
        free(in);
    }
    if (ok) return out;
    free(out);
    return NULL;
}

static const char *arc_open(ArcTable *a) {   /* NULL, or what is wrong */
    u64 h[7];
    u32 z[4], c[11], x[8], q[4];
    if (!rom_arc_read(0, h, sizeof h) || h[0] != 0xABCDEF9876543210ull) return "there is no data.arc";
    if (!rom_arc_read(h[4], z, sizeof z) || z[0] != 0x10) return "its file table is not 13.0.5's";
    a->files = h[2]; a->size = z[1];
    if (a->size < 0x100 || !(a->t = arc_bytes(h[4] + z[0], z[2], z[1], 1))) return "its file table can't be unpacked";
    memcpy(c, a->t, sizeof c);
    memcpy(x, a->t + 56, sizeof x);   /* (x[0]: the regions' number is its first byte) */
    u64 o = 0x58 + (u64)(x[0] & 0xFF) * 12;
    if (o + 16 > a->size) return "its file table is too short";
    memcpy(q, a->t + o, sizeof q);
    o += 16 + (u64)q[0] * 12 + (u64)q[1] * 20 + (u64)q[2] * 4 + (u64)q[3] * 16;
    if (o + 8 > a->size) return "its file table is too short";
    u32 groups = arc_u32(a->t + o);
    a->buckets = arc_u32(a->t + o + 4); a->buckets_at = o + 8;
    o = a->buckets_at + (u64)a->buckets * 8;
    if (!a->buckets || o > a->size) return "its file table is too short";
    ArcList skip, *const list[] = {&a->hashes, &a->paths, &a->indices, &skip, &skip, &a->folders, &skip, &a->infos, &a->to_datas, &a->datas};
    const u64 n[] = {groups, c[1], c[2], c[3], c[3], (u64)c[4] + c[9] + x[2], c[5], (u64)c[6] + c[10] + x[5],
                     (u64)c[7] + c[10] + x[6], (u64)c[8] + c[10] + x[7]};
    static const u32 SIZE[] = {8, 32, 8, 8, 0x34, 0x1C, 8, 16, 12, 16};
    for (int i = 0; i < 10; i++) { *list[i] = (ArcList){o, n[i], SIZE[i]}; o += n[i] * SIZE[i]; }
    return o > a->size ? "its file table is too short" : NULL;
}

static u64 path_hash(const char *s) {   /* (hash40: the CRC-32, the length over it) */
    u32 c = ~0u;
    u64 n = 0;
    for (; s[n]; n++) {
        c ^= (u8)s[n];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return (u64)(u32)~c | n << 32;
}

static u8 *arc_hashed(const ArcTable *a, u64 h, u64 *size) {   /* the file whose path has this hash, to free; NULL: not there */
    u64 b = a->buckets_at + (h % a->buckets) * 8;
    const u8 *e = NULL;
    for (u32 i = arc_u32(a->t + b), left = arc_u32(a->t + b + 4); left; i++, left--) {
        if (!(e = arc_entry(a, &a->hashes, i))) return NULL;
        if ((arc_u64(e) & ARC_LOW40) == h) break;
        e = NULL;
    }
    if (!e || !(e = arc_entry(a, &a->paths, arc_u64(e) >> 40)) || !(e = arc_entry(a, &a->indices, arc_u64(e) >> 40))
        || !(e = arc_entry(a, &a->infos, arc_u32(e + 4)))) return NULL;
    u32 to = arc_u32(e + 8), flags = arc_u32(e + 12);
    if (!(e = arc_entry(a, &a->to_datas, flags & 0x8000 ? (u64)to + 1 : to))) return NULL;   /* (one a region: the first) */
    const u8 *folder = arc_entry(a, &a->folders, arc_u32(e)), *d = arc_entry(a, &a->datas, arc_u32(e + 4));
    if (!folder || !d) return NULL;
    *size = arc_u32(d + 8);
    return arc_bytes(a->files + arc_u64(folder) + (u64)arc_u32(d) * 4, arc_u32(d + 4), *size, arc_u32(d + 12) & 3);
}
static u8 *arc_file(const ArcTable *a, const char *path, u64 *size) { return arc_hashed(a, path_hash(path), size); }

/* The one picture of a .bntx into the whole one, at stage i's place. NULL, or what is wrong. */
static const char *picture_put(const u8 *b, u64 n, int i, u8 *all) {
    enum { W = SET_PICTURE_W, H = SET_PICTURE_H, ACROSS = SET_PICTURES_ACROSS };
    if (n < 0x100 || memcmp(b, "BNTX", 4) || memcmp(b + 0x20, "NX  ", 4) || !arc_u32(b + 0x24)) return "not a picture file";
    u64 at = arc_u64(b + 0x28);
    if (at > n - 8) return "cut short";
    at = arc_u64(b + at);
    if (at > n - 0x78 || memcmp(b + at, "BRTI", 4)) return "not a picture file";
    u32 form = arc_u32(b + at + 0x1C), w = arc_u32(b + at + 0x24), h = arc_u32(b + at + 0x28), block = arc_u32(b + at + 0x34) & 7;
    if ((form != 0x2001 && form != 0x2006) || w != W || h != H || block > 5) return "of another kind";
    u64 data = arc_u64(b + at + 0x70);
    if (data > n - 8) return "cut short";
    data = arc_u64(b + data);
    if (data > n || n - data < tex_bl_size(W / 4 * 16, H / 4, 1, (int)block, 0)) return "cut short";
    u8 *blocks = malloc(W * H), *px = malloc(W * H * 4);
    const char *wrong = "no memory for it";
    if (blocks && px) {
        tex_bl_to_linear(blocks, b + data, W / 4 * 16, H / 4, 1, (int)block, 0);
        wrong = tex_decode_rgba8(0x4D, blocks, W, H, px) ? "not decoded" : NULL;   /* (NVN's BC7; the overlay's colours are the bytes) */
    }
    for (int y = 0; !wrong && y < H; y++) {
        u8 *to = all + (size_t)((i / ACROSS * H + y) * ACROSS + i % ACROSS) * W * 4;
        memcpy(to, px + (size_t)y * W * 4, W * 4);
        for (int x = 0; x < W; x++) to[x * 4 + 3] = 255;
    }
    free(blocks); free(px);
    return wrong;
}

/* The two threads here are over before the program's end takes the C runtime's files, locks and heap away: exit() does that while other
 * threads still run, and a thread in the middle of a read, a free or a line for the log would fault on what is gone. */
enum { THREAD_PICTURES, THREAD_PAGE, THREADS };
static struct { SRWLOCK lock; HANDLE run[THREADS]; int said; } threads = {SRWLOCK_INIT};
static volatile LONG leaving;
static void threads_end(void) {   /* (atexit) */
    HANDLE run[THREADS];
    AcquireSRWLockExclusive(&threads.lock);
    InterlockedExchange(&leaving, 1);              /* (none is started from now on) */
    memcpy(run, threads.run, sizeof run);
    ReleaseSRWLockExclusive(&threads.lock);
    for (int i = 0; i < THREADS; i++) {
        if (!run[i]) continue;
        SetThreadPriority(run[i], THREAD_PRIORITY_NORMAL);
        WaitForSingleObject(run[i], 2000);         /* (one step of theirs takes half a second at most; a disk that hangs holds no exit up) */
    }
}
static int thread_start(int which, LPTHREAD_START_ROUTINE run) {
    HANDLE t = NULL;
    AcquireSRWLockExclusive(&threads.lock);
    if (!leaving) {
        if (!threads.said) threads.said = !atexit(threads_end);
        t = CreateThread(NULL, 0, run, NULL, 0, NULL);
        if (t) {
            if (threads.run[which]) CloseHandle(threads.run[which]);
            threads.run[which] = t;
        }
    }
    ReleaseSRWLockExclusive(&threads.lock);
    return t != NULL;
}

static int thread_low(void) {   /* (a thread's first step) below the game's own; 0: the program ends already (and waits for it: not lowered then) */
    AcquireSRWLockExclusive(&threads.lock);
    int on = !leaving;
    if (on) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ReleaseSRWLockExclusive(&threads.lock);
    return on;
}

static DWORD WINAPI pictures_run(LPVOID p) {
    (void)p;
    if (!thread_low()) return 0;
    ULONGLONG start = GetTickCount64();
    ArcTable a = {0};
    const char *wrong = arc_open(&a);
    u8 *all = wrong ? NULL : calloc((RS_STAGES + SET_PICTURES_ACROSS - 1) / SET_PICTURES_ACROSS * SET_PICTURES_ACROSS, SET_PICTURE_W * SET_PICTURE_H * 4);
    unsigned have = 0;
    if (wrong) os_log("[set] no stage pictures: %s\n", wrong);
    for (int i = 0; all && !leaving && i < RS_STAGES; i++) {
        static const char *const FOLDER[] = {"replace", "replace_patch"};
        u8 *b = NULL;
        u64 n = 0;
        for (int k = 0; !b && k < 2; k++) {
            char path[120];
            snprintf(path, sizeof path, "ui/%s/stage/stage_2/stage_2_%s.bntx", FOLDER[k], PICTURE[i]);
            b = arc_file(&a, path, &n);
        }
        wrong = b ? picture_put(b, n, i, all) : "not found, or not readable";
        if (wrong) os_log("[set] no picture of %s: %s\n", RANKED_STAGES[i].name, wrong);
        else have |= 1u << i;
        free(b);
    }
    free(a.t);
    if (have) {
        os_log("[set] %d of %d stage pictures read in %.1f s\n", rs_count(have), RS_STAGES, (double)(GetTickCount64() - start) / 1000.0);
        pic_have = have;
        __atomic_store_n(&pic_all, all, __ATOMIC_RELEASE);   /* (last: from now on it is drawn) */
    } else free(all);
    return 0;
}

void set_pictures_start(void) {
    static volatile LONG started;
    if (started || InterlockedExchange(&started, 1)) return;
    thread_start(THREAD_PICTURES, pictures_run);
}
const unsigned char *set_pictures(unsigned *have) {
    const unsigned char *all = __atomic_load_n(&pic_all, __ATOMIC_ACQUIRE);
    *have = all ? pic_have : 0;
    return all;
}

/* ---- the set's screens as the game's own -------------------------------------------------------
 * The stage select's and the fighter select's layouts, drawn once into a picture of at most 1920 x 1080 (the size the game's
 * menus have) and after that only where something changed, on a thread of its own; the thread that presents shows the last one
 * whole, and the cursor and the hand over it as parts of the same picture, so they move at once. 20 s without the screen: the
 * thread ends, and what it read goes. */
#include <math.h>
#include "gpu_overlay.h"
#include "ui_utf8.h"
#include "set_fighters.h"
#include "game_ui.h"

#define PAGE_VERSION 0x5E800000u   /* (of the overlay's one picture: the news posts' count up from 1) */
#define PAGE_IDLE_MS 20000
enum { SPRITE_FRAME, SPRITE_LIGHT, SPRITE_COIN, SPRITE_HAND, SPRITES };
static const float SPRITE_SIZE[SPRITES][2] = {{420, 256}, {420, 256}, {260, 260}, {260, 260}};
enum { SPRITE_HIGH = 262 };        /* the row of them under the picture */
static const char *const SERIES[RS_STAGES] = {"smashbros", "smashbros", "pokemon", "doubutsu", "doubutsu", "smashbros"};
/* The game's three fonts by their paths' hashes in data.arc's table: the paths themselves are not known. */
static const u64 FONT[3] = {0x2D24073D3Aull, 0x2C46F6BB68ull, 0x2D58BC0C11ull};

enum { LAY_BACK, LAY_STAGE, LAY_CARD, LAY_TILE, LAY_TAB, LAY_RULE, LAY_BAR, LAY_FRAME, LAY_HAND, LAY_COIN, LAY_FIGHTERS, LAY_FACE, LAY_PANEL, LAY_TITLE,
       LAY_PLAYER, LAY_TAG, LAY_WINS, LAY_LABEL, LAY_BUTTON, LAY_RESULT, LAY_CLOCK, LAY_POPUP, LAY_POPUP_BUTTON, LAY_POPUP_FRAME, LAY_WAIT, LAY_WAIT_INFO, LAY_WAIT_KEY, LAY_PAUSE, LAY_PAUSE_ROW, LAYS };   /* (the second row: the board's and the plate's, below) */
enum { ARC_BACK, ARC_STAGE, ARC_FIGHTERS, ARC_BASE, ARC_ENTRY, ARC_FRAME, ARC_WAITING, ARC_LOCK, ARC_RESULT, ARC_CLOCK, ARC_POPUP, ARC_PAUSE, ARCS };
static const char *const LAYOUT_ARC[ARCS] = {"ui/layout/menu/select_bg/select_bg/layout.arc", "ui/layout/menu/stage_select/stage_select/layout.arc",
    "ui/layout/menu/chara_select/chara_select/layout.arc", "ui/layout/menu/chara_select_base/chara_select_base/layout.arc",
    [ARC_CLOCK] = "ui/layout/system/anyone_count/anyone_count/layout.arc", [ARC_POPUP] = "ui/layout/system/popup/popup/layout.arc",
    [ARC_PAUSE] = "ui/layout/info/info_pause/info_pause/layout.arc"};
static const u64 LAYOUT_HASH[ARCS] = {[ARC_ENTRY] = 0x3d577f81f0ull, [ARC_FRAME] = 0x2d3d443a7bull, [ARC_WAITING] = 0x379db955b2ull, [ARC_LOCK] = 0x35a50a2779ull,
    [ARC_RESULT] = 0x39ac14cabfull};   /* (their paths' hashes) */
static const struct { u8 arc; const char *name; } LAYOUT[LAYS] = {
    {ARC_BACK, "select_bg"}, {ARC_STAGE, "stage_select"}, {ARC_STAGE, "p2_melee_com_btn0_preview_stage"}, {ARC_STAGE, "p2_stage_select_btn0_01"},
    {ARC_STAGE, "p2_stage_select_btn3_00"}, {ARC_STAGE, "stage_select_lct_rule"}, {ARC_STAGE, "stage_select_btn0_01_sub_csr"},
    {ARC_STAGE, "melee_com_crs_lct0_00"}, {ARC_STAGE, "com_lct_hand"}, {ARC_STAGE, "stage_select_btn3_medal"}, {ARC_FIGHTERS, "chara_select"},
    {ARC_FIGHTERS, "chara_select_btn0_00"}, {ARC_BASE, "chara_select_base_lct_panel"}, {ARC_BASE, "chara_select_base_btn3_02"},
    {ARC_ENTRY, "com_lct_chara_panel"}, {ARC_ENTRY, "controller_assign_base_01"},
    {ARC_BASE, "chara_select_base_lct_win"}, {ARC_BASE, "chara_select_base_btn0_12"}, {ARC_FRAME, "com_btn0_00_m_decide"}, {ARC_RESULT, "standard_result"},
    {ARC_CLOCK, "anyone_count"}, {ARC_POPUP, "popup"}, {ARC_POPUP, "popup_btn0_00"}, {ARC_POPUP, "com_csr_lct0_01"}, {ARC_WAITING, "match_waiting"},
    {ARC_WAITING, "match_waiting_lct0_00"}, {ARC_WAITING, "match_waiting_btn_keyhelp_00"},
    {ARC_PAUSE, "info_pause"}, {ARC_PAUSE, "info_pause_btn0_00"}};

static SRWLOCK page_lock = SRWLOCK_INIT;
static struct {                     /* (page_lock) */
    SetPage want;
    int w, h, alive, state;         /* the picture asked for; the thread runs; 1 drawn, -1 can't be, 0 not yet */
    ULONGLONG asked;
    u8 *px[2];
    int front, used, pw, ph, kind;  /* the one shown next, the one in use; their size, with the row under the page; the page on it */
    unsigned version;
    float k;
} book = {.front = -1, .used = -1};
static struct {                     /* (its thread) */
    ArcTable table;
    GuiArc arc[ARCS];
    GuiLay lay[LAYS];
    GuiTex stage[RS_STAGES], mark[RS_STAGES], face[96], big, who[2];
    GuiTex card[2], crest[2];       /* (gpu_set_board.h) */
    GuiTex icon;                    /* (gpu_set_vote.h) */
    GuiTex menu_icon[3];            /* (gpu_set_hud.h) */
    int menu_tried[3];
    GuiTex head[96];                /* (gpu_set_ranking.h) */
    int head_tried[96];
    int icon_tried, icon_number, icon_colour, card_tried[2], card_number[2], card_colour[2];
    int face_tried[96], big_number, big_colour, who_number[2], who_colour[2];
    GuiCanvas base, work, view;     /* view: work without the row under the page */
    u8 *shown;                      /* work's pixels as they are shown */
    int x0, y0, x1, y1;             /* what changed in it */
    SetPage have;
    int any;
} pg;
#define LAY(i) (&pg.lay[i])

static u8 *page_file(u64 *n, const char *form, ...) {   /* ui/replace/..., or an update's */
    static const char *const FOLDER[] = {"replace", "replace_patch"};
    char name[100], path[140];
    va_list v;
    va_start(v, form);
    vsnprintf(name, sizeof name, form, v);
    va_end(v);
    u8 *b = NULL;
    for (int i = 0; !b && i < 2; i++) {
        snprintf(path, sizeof path, "ui/%s/%s.bntx", FOLDER[i], name);
        b = arc_file(&pg.table, path, n);
    }
    return b;
}
static void page_picture(GuiTex *t, u8 *b, u64 n) { gui_picture(b, n, NULL, t); free(b); }
static GuiArc *page_arc(int i) {
    GuiArc *a = &pg.arc[i];
    if (!a->b) a->b = LAYOUT_ARC[i] ? arc_file(&pg.table, LAYOUT_ARC[i], &a->n) : arc_hashed(&pg.table, LAYOUT_HASH[i], &a->n);
    return a;
}
static int page_lay(int i) {
    if (LAY(i)->pane) return 1;
    GuiArc *a = page_arc(LAYOUT[i].arc);
    if (a->b && gui_open(LAY(i), a, LAYOUT[i].name)) return 1;
    os_log("[set] the game's layout %s can't be read\n", LAYOUT[i].name);
    return 0;
}
static const char *page_open(void) {   /* what every page needs; NULL, or what is wrong */
    const char *wrong = arc_open(&pg.table);
    if (wrong) return wrong;
    for (int i = 0; i < 3; i++) {
        if (face_state[i]) continue;
        u64 n = 0;
        Face f = {.d = arc_hashed(&pg.table, FONT[i], &n)};
        f.n = (size_t)n;
        if (!f.d || !face_read(&f, 1)) {
            if (i == FACE_ULTRA) { face_state[i] = -1; continue; }   /* (then in the next thickest) */
            return "the game's font can't be read";
        }
        face[i] = f; face_state[i] = 1;
    }
    for (int i = 0; i < LAY_FIGHTERS; i++) if (!page_lay(i)) return "a layout is missing";
    for (int i = 0; i < RS_STAGES; i++) {
        u64 n = 0;
        u8 *b = page_file(&n, "stage/stage_2/stage_2_%s", PICTURE[i]);
        page_picture(&pg.stage[i], b, n);
        b = page_file(&n, "series/series_0/series_0_%s", SERIES[i]);
        page_picture(&pg.mark[i], b, n);
    }
    gui_pose(LAY(LAY_CARD), "p2_melee_com_btn0_preview_stage_view_content_normal", 0);
    gui_pose(LAY(LAY_CARD), "p2_melee_com_btn0_preview_stage_type_normal", 5);
    gui_pose(LAY(LAY_CARD), "p2_melee_com_btn0_preview_stage_view_size_l", 0);
    gui_pose(LAY(LAY_CARD), "p2_melee_com_btn0_preview_stage_select", 5);
    gui_pane(LAY(LAY_CARD), "set_rep_st_logo")->shown = 0;
    gui_pane(LAY(LAY_TILE), "icon_limit")->shown = gui_pane(LAY(LAY_TILE), "icon_share")->shown = 0;
    gui_pose(LAY(LAY_FRAME), "melee_com_crs_lct0_00_player_color_1p", 0);
    gui_pane(LAY(LAY_HAND), "playernumber")->shown = 0;
    return NULL;
}
static void page_close(void) {
    for (int i = 0; i < LAYS; i++) gui_free(LAY(i));
    for (int i = 0; i < ARCS; i++) {
        for (int j = 0; j < pg.arc[i].texes; j++) free(pg.arc[i].tex[j].t.px);
        free(pg.arc[i].b);
    }
    for (int i = 0; i < RS_STAGES; i++) { free(pg.stage[i].px); free(pg.mark[i].px); }
    for (int i = 0; i < 96; i++) free(pg.face[i].px);
    free(pg.icon.px);
    for (int i = 0; i < 96; i++) free(pg.head[i].px);
    for (int i = 0; i < 2; i++) { free(pg.who[i].px); free(pg.card[i].px); free(pg.crest[i].px); }
    free(pg.big.px); free(pg.base.px); free(pg.work.px); free(pg.shown); free(pg.table.t);
    memset(&pg, 0, sizeof pg);
}

/* ---- its pieces: each clears its own place to the base first ---- */
static GuiAt page_at(void) { float k = (float)pg.work.w / 1920; return (GuiAt){k, 0, 0, -k, 960 * k, 540 * k}; }   /* (the layouts': from the middle, up) */
static void page_clear(float x, float y, float w, float h) {   /* (its middle) */
    GuiAt at = page_at();
    int x0 = (int)floorf((x - w / 2) * at.a + at.x), x1 = (int)ceilf((x + w / 2) * at.a + at.x), y0 = (int)floorf((y + h / 2) * at.d + at.y), y1 = (int)ceilf((y - h / 2) * at.d + at.y);
    int high = (int)(1080 * at.a + 0.5f);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > pg.work.w) x1 = pg.work.w;
    if (y1 > high) y1 = high;
    for (int v = y0; v < y1; v++) {
        size_t o = ((size_t)v * (size_t)pg.work.w + (size_t)x0) * 4;
        if (x1 > x0) memcpy(pg.work.px + o, pg.base.px + o, (size_t)(x1 - x0) * 8);
    }
    if (x0 < pg.x0) pg.x0 = x0;
    if (y0 < pg.y0) pg.y0 = y0;
    if (x1 > pg.x1) pg.x1 = x1;
    if (y1 > pg.y1) pg.y1 = y1;
}
static void page_show(void) {   /* what changed, as it is shown */
    for (int y = pg.y0; y < pg.y1; y++) {
        const u16 *p = pg.work.px + ((size_t)y * (size_t)pg.work.w + (size_t)pg.x0) * 4;
        u8 *q = pg.shown + ((size_t)y * (size_t)pg.work.w + (size_t)pg.x0) * 4;
        for (int x = pg.x0; x < pg.x1; x++, p += 4, q += 4) { for (int c = 0; c < 3; c++) q[c] = gui_shown[p[c] >> 4]; q[3] = (u8)(p[3] >> 8); }
    }
    pg.x0 = pg.y0 = 1 << 30; pg.x1 = pg.y1 = 0;
}
static const char *page_named(const char *t) {   /* (as the game writes it: the lists' names are plain letters) */
    static char out[80];
    snprintf(out, sizeof out, "%s%s", strncmp(t, "Pokemon", 7) ? "" : "Pok\xC3\xA9mon", strncmp(t, "Pokemon", 7) ? t : t + 7);
    return out;
}

static void page_card(float x, float y, float size, int stage) {
    GuiLay *l = LAY(LAY_CARD);
    GuiAt at = gui_in(page_at(), x, y, 0, size, size);
    page_clear(x, y, 700 * size, 580 * size);
    if (stage < 0) return;
    int m = gui_pane(l, "set_rep_stage")->mat, r = gui_pane(l, "set_rep_st_mark")->mat;
    if (m >= 0 && m < l->mats) l->mat[m].tex[0] = pg.stage[stage].px ? &pg.stage[stage] : NULL;
    if (r >= 0 && r < l->mats) l->mat[r].tex[0] = &pg.mark[stage];
    gui_pane(l, "set_rep_stage")->shown = pg.stage[stage].px != NULL;
    gui_pane(l, "set_rep_st_mark")->shown = pg.mark[stage].px != NULL;
    gui_draw(&pg.view, l, NULL, at, 1);
    const GuiPane *t = gui_pane(l, "set_txt_st_name");
    gui_text(&pg.view, gui_where(l, "set_txt_st_name", at), -t->w / 2, 0, 64, t->w, TEXT_LEFT | TEXT_EDGE, 0xFFFFFF, 1, page_named(RANKED_STAGES[stage].name));
}
#define TILE_ZOOM 0.75f
static float tile_at_x(int i) { return -113 + (float)rs_column(i) * 290; }
static float tile_at_y(int i) { return 150 - (float)rs_row(i) * 200; }
static void page_tile(int i) {
    float x = tile_at_x(i), y = tile_at_y(i);
    GuiLay *l = LAY(LAY_TILE);
    GuiAt at = gui_in(page_at(), x, y, 0, TILE_ZOOM, TILE_ZOOM);
    page_clear(x, y, 384 * TILE_ZOOM, 219 * TILE_ZOOM);
    gui_draw(&pg.view, l, "bg_00", at, 1);
    if (pg.stage[i].px) gui_fill(&pg.view, &pg.stage[i], at, 372, 208, 1, 0, 1, 1);
    gui_draw(&pg.view, l, "bg_txt", at, 1);
    gui_text(&pg.view, at, 0, -78, 32, 350, TEXT_MIDDLE | TEXT_BOLD | TEXT_EDGE, 0xFFFFFF, 1, page_named(RANKED_STAGES[i].name));
    if (pg.have.dark[i]) {   /* (as the random stages' switch shows one that is off) */
        gui_flat(&pg.view, at, -190, -108, 190, 108, 0, 0, 0, 0.72f);
        gui_text(&pg.view, at, 0, 6, 46, 350, TEXT_MIDDLE | TEXT_EDGE, 0xFFFFFF, 1, pg.have.say[i]);
    }
    if (pg.have.coin[i]) gui_draw(&pg.view, LAY(LAY_COIN), "medal", gui_in(at, -132, 52, 0, 1, 1), 1);
}
static void page_rule(void) {
    GuiLay *l = LAY(LAY_RULE);
    GuiAt at = gui_in(page_at(), -408, 502, 0, 1, 1);
    page_clear(-408, 502, 760, 72);
    gui_pane(l, "null_gimmick")->shown = 0;
    gui_draw(&pg.view, l, "bg_base", at, 1);
    gui_text(&pg.view, at, 0, 0, 39, 690, TEXT_MIDDLE | TEXT_BOLD, 0xFFFFFF, 1, pg.have.rule);
}
static void page_tab(float x, float y, float up) {
    GuiLay *l = LAY(LAY_TAB);
    GuiAt at = gui_in(page_at(), x, y, 0, 1, 1);
    page_clear(x, y + 30, 404, 114);
    gui_pane(l, "tab_make")->shown = gui_pane(l, "tab_normal")->shown = 0;
    gui_draw(&pg.view, l, NULL, at, 1);
    unsigned c = pg.have.urgent ? 0x3C46FF : 0x00C9FF;   /* (the layout's: the battlefield form's red, the normal one's yellow) */
    float wide = gui_text_wide(pg.have.tab, 38, 0), clock = pg.have.secs >= 0 ? 78 : 0, room = 290 - clock;
    if (wide > room) wide = room;
    gui_text(&pg.view, at, -(wide + clock) / 2, up, 38, room, TEXT_LEFT, c, 1, pg.have.tab);
    if (pg.have.secs >= 0) {
        char t[16];
        snprintf(t, sizeof t, "%d", pg.have.secs > 999 ? 999 : pg.have.secs);
        gui_text(&pg.view, at, (wide + clock) / 2, up, 38, 60, TEXT_RIGHT, c, 1, t);
    }
}
static void page_bar(float x, float y, float w, const char *text, int state, int over) {   /* state: 0 can't be pressed, 1 can, 2 and the cursor is on it */
    GuiLay *l = LAY(LAY_BAR);
    if (!over) page_clear(x, y, w + 4, 136);
    if (!text[0]) return;
    GuiPane *p = gui_pane(l, "bg_blink"), *on = gui_pane(l, "bg_decide");
    GuiAt at = gui_in(page_at(), x, y, 0, 1, 1);
    p->w = on->w = w; on->alpha = 0;
    p->alpha = state == 2 ? 1 : state ? 0.32f : 0.03f;
    gui_draw(&pg.view, l, "bg_blink", at, 1);
    gui_text(&pg.view, at, 0, 0, 52, w - 160, TEXT_MIDDLE | TEXT_EDGE, state ? 0xFFFFFF : 0x858585, 1, text);
}
static void page_note(float x, float y, float room, float size, const char *t) {
    page_clear(x, y, room + 20, size * 1.7f);
    gui_text(&pg.view, page_at(), x, y, size, room, TEXT_MIDDLE | TEXT_EDGE, 0xFFFFFF, 1, t);
}

static const GuiTex *page_face(int number) {
    const char *key = discord_fighter_key(number);
    if (!key) return NULL;
    if (!pg.face_tried[number]) {
        u64 n = 0;
        u8 *b = page_file(&n, "chara/chara_7/chara_7_%s_00", strcmp(key, "element") ? key : "eflame_first");
        pg.face_tried[number] = 1;
        page_picture(&pg.face[number], b, n);
        GuiTex *t = &pg.face[number], half = {t->w / 2, t->h / 2, NULL};   /* (shown at a third of it) */
        if (t->px && (half.px = malloc((size_t)half.w * (size_t)half.h * 8))) {
            for (int y = 0; y < half.h; y++) for (int x = 0; x < half.w; x++) for (int c = 0; c < 4; c++) {
                const u16 *p = t->px + ((size_t)(2 * y) * (size_t)t->w + (size_t)(2 * x)) * 4 + c;
                half.px[((size_t)y * (size_t)half.w + (size_t)x) * 4 + (size_t)c] = (u16)((p[0] + p[4] + p[t->w * 4] + p[t->w * 4 + 4]) / 4);
            }
            free(t->px);
            *t = half;
        }
    }
    return pg.face[number].px ? &pg.face[number] : NULL;
}
static void page_portrait(GuiTex *t, const char *key, int colour) {
    u64 n = 0;
    u8 *b = page_file(&n, "chara/chara_1/chara_1_%s_%02d", strcmp(key, "element") ? key : "eflame_first", colour);
    if (!b && colour) b = page_file(&n, "chara/chara_1/chara_1_%s_00", key);
    free(t->px);
    memset(t, 0, sizeof *t);
    page_picture(t, b, n);
}
static const GuiTex *page_big(int number, int colour) {
    const char *key = discord_fighter_key(number);
    if (!key) return NULL;
    if (!pg.big.px || pg.big_number != number || pg.big_colour != colour) {
        page_portrait(&pg.big, key, colour);
        pg.big_number = number; pg.big_colour = colour;
    }
    return pg.big.px ? &pg.big : NULL;
}
static void page_fighter_at(int i, int count, float *x, float *y) {   /* (a last row that isn't full: in the middle, as the game's) */
    int rows = (count + SET_FACES_ACROSS - 1) / SET_FACES_ACROSS, row = i / SET_FACES_ACROSS, in = row == rows - 1 ? count - row * SET_FACES_ACROSS : SET_FACES_ACROSS;
    *x = ((float)(i % SET_FACES_ACROSS) - (float)(in - 1) / 2) * 144;
    *y = 169 + ((float)(rows - 1) / 2 - (float)row) * 82;
}
static void page_fighter(int i) {
    const SetPage *p = &pg.have;
    float x, y;
    int number = p->list[i];
    const char *name = discord_fighter_name(number);
    page_fighter_at(i, p->count, &x, &y);
    GuiAt at = gui_in(page_at(), x, y, 0, 1, 1);
    page_clear(x, y, 144, 82);
    const GuiTex *t = page_face(number);
    gui_flat(&pg.view, at, -69, -39, 69, 39, i % SET_FACES_ACROSS < 6 ? 0.10f : 0.75f, i % SET_FACES_ACROSS < 6 ? 0.52f : 0.55f, i % SET_FACES_ACROSS < 6 ? 0.75f : 0.03f, 1);
    if (t) gui_fill(&pg.view, t, at, 138, 78, 1.64f, 0, 1, 1);
    char up[64], *cut = NULL;
    size_t n = 0;
    for (const char *c = page_named(name ? name : ""); *c && n < sizeof up - 1; c++) up[n++] = (char)((*c >= 'a' && *c <= 'z') || *c == '\xA9' ? *c - 32 : *c);   /* (e with its accent too) */
    up[n] = 0;
    if (gui_text_wide(up, 18, 0) > 134)   /* (two lines, cut nearest to the middle) */
        for (char *c = up; *c; c++) if (*c == ' ' && (!cut || abs((int)(c - up) - (int)n / 2) < abs((int)(cut - up) - (int)n / 2))) cut = c;
    if (cut) { *cut = 0; gui_text(&pg.view, at, 0, -12, 18, 134, TEXT_MIDDLE | TEXT_EDGE, 0xFFFFFF, 1, up); }
    gui_text(&pg.view, at, 0, -30, 18, 134, TEXT_MIDDLE | TEXT_EDGE, 0xFFFFFF, 1, cut ? cut + 1 : up);
}
static void page_panel(void) {   /* the player's own, at the bottom left */
    GuiLay *l = LAY(LAY_PANEL);
    const SetPage *p = &pg.have;
    GuiAt at = gui_in(page_at(), -491, -347, 0, 1, 1);
    char t[48];
    page_clear(-491, -347, 920, 392);
    const GuiTex *big = page_big(p->number, p->colour);
    int m = gui_pane(l, "set_rep_chara")->mat;
    gui_pane(l, "set_rep_chara")->shown = big != NULL;
    if (m >= 0 && m < l->mats && big) { l->mat[m].texes = 1; l->mat[m].tex[0] = big; }
    gui_draw(&pg.view, l, NULL, at, 1);
    const char *name = discord_fighter_name(p->number);
    gui_text(&pg.view, at, 416, 8, 52, 420, TEXT_RIGHT | TEXT_EDGE, 0xFFFFFF, 1, page_named(name ? name : ""));
    gui_text(&pg.view, at, 416, -62, 34, 420, TEXT_RIGHT | TEXT_EDGE, 0xFFFFFF, 1, p->player);
    if (p->colour >= 0) { snprintf(t, sizeof t, "Costume %d", p->colour + 1); gui_text(&pg.view, at, 416, -128, 34, 420, TEXT_RIGHT | TEXT_EDGE, 0xFFFFFF, 1, t); }
}

/* ---- the whole of it ---- */
static int page_size(int w, int h) {   /* the canvases, for a picture of this width; 1: new ones */
    if (pg.work.px && pg.work.w == w) return 0;
    int all = h + 2 + (int)(SPRITE_HIGH * (float)w / 1920 + 1);
    size_t n = (size_t)w * (size_t)all;
    free(pg.base.px); free(pg.work.px); free(pg.shown);
    pg.base = (GuiCanvas){calloc(n, 8), w, all}; pg.work = (GuiCanvas){calloc(n, 8), w, all};
    pg.view = (GuiCanvas){pg.work.px, w, h};
    pg.shown = calloc(n, 4);
    pg.any = 0;
    return 1;
}
static void page_ground(int kind) {   /* what stays */
    GuiAt at = page_at();
    const GuiCanvas c = {pg.base.px, pg.base.w, (int)(1080 * at.a + 0.5f)};
    for (size_t i = 0, n = (size_t)c.w * (size_t)c.h; i < n; i++) { u16 *p = c.px + i * 4; p[0] = p[1] = p[2] = 0; p[3] = 65535; }
    gui_draw(&c, LAY(LAY_BACK), NULL, at, 1);
    if (kind == SET_PAGE_STAGES) { gui_draw(&c, LAY(LAY_STAGE), "bg", at, 1); return; }
    GuiLay *l = LAY(LAY_FIGHTERS);
    static const char *const PART[] = {"bg_mode_base", "black_base_com", "black_base_def", "bg_mask01"};
    for (int i = 0; i < 4; i++) gui_draw(&c, l, PART[i], at, 1);
}
static void page_sprites(void) {
    float k = (float)pg.work.w / 1920, x = 0;
    int top = (int)(1080 * k + 0.5f) + 2;
    memset(pg.work.px + (size_t)top * (size_t)pg.work.w * 4, 0, (size_t)(pg.work.h - top) * (size_t)pg.work.w * 8);
    for (int i = 0; i < SPRITES; i++) {
        GuiAt at = {k, 0, 0, -k, (x + SPRITE_SIZE[i][0] / 2) * k, (float)top + SPRITE_SIZE[i][1] / 2 * k};
        x += SPRITE_SIZE[i][0];
        if (i == SPRITE_FRAME) { gui_draw(&pg.work, LAY(LAY_FRAME), "crs_p_color", at, 1); gui_draw(&pg.work, LAY(LAY_FRAME), "crs_black", at, 1); }
        else if (i == SPRITE_LIGHT) { gui_pane(LAY(LAY_FRAME), "crs_h_light")->alpha = 1; gui_draw(&pg.work, LAY(LAY_FRAME), "crs_h_light", at, 1); }
        else {
            if (i == SPRITE_COIN) gui_draw(&pg.work, LAY(LAY_COIN), "medal", at, 1);
            gui_pose(LAY(LAY_HAND), i == SPRITE_COIN ? "com_lct_hand_hand_hold" : "com_lct_hand_hand_point", 100);
            gui_draw(&pg.work, LAY(LAY_HAND), "hand", gui_in(at, i == SPRITE_COIN ? 13 : 0, i == SPRITE_COIN ? 15 : 0, 0, 1, 1), 1);
        }
    }
    pg.x0 = 0; pg.x1 = pg.work.w; pg.y0 = top; pg.y1 = pg.work.h;
    page_show();
}
static int page_make(const SetPage *n, int w, int h) {   /* 1: drawn, 0: it can't be */
    int sized = page_size(w, h), all = !pg.any || pg.have.kind != n->kind;
    if (!pg.base.px || !pg.work.px || !pg.shown) return 0;
    SetPage was = pg.have;
    if (n->kind == SET_PAGE_FIGHTERS && all) {
        for (int i = LAY_FIGHTERS; i <= LAY_TITLE; i++) if (!page_lay(i)) return 0;
        static const char *const POSE[] = {"set_2", "player_color_1p", "chara_size", "dash_pokemon_off", "gekitui_off", "lizhi_off", "win_off", "clear_off", "amiibo_off", "subwindow_off", "controller_alloff"};
        for (size_t i = 0; i < sizeof POSE / sizeof *POSE; i++) {
            char t[80];
            snprintf(t, sizeof t, "chara_select_base_lct_panel_%s", POSE[i]);
            gui_pose(LAY(LAY_PANEL), t, 100);
        }
        static const char *const OFF[] = {"dash_pos", "mark_m", "set_rep_chara_change", "chara_sd", "set_rep_mark_l", "set_rep_chara_decide", "entry_bg", "mask_00", "local_entry", "pic_clear", "subwindow", "amiibo_bg", "window_color_entry"};
        for (size_t i = 0; i < sizeof OFF / sizeof *OFF; i++) gui_pane(LAY(LAY_PANEL), OFF[i])->shown = 0;
        GuiPane *cut = gui_pane(LAY(LAY_PANEL), "mask_root");   /* (it is no picture: what is in it is cut by it; what sticks out lies under the red) */
        if (cut->mat >= 0 && cut->mat < LAY(LAY_PANEL)->mats) LAY(LAY_PANEL)->mat[cut->mat].white[3] = 0;
        cut->shown = gui_pane(LAY(LAY_PANEL), "chara_change")->shown = 1;
    }
    if (sized) page_sprites();
    if (all) { page_ground(n->kind); page_clear(0, 0, 1920, 1080); }
    pg.have = *n; pg.any = 1;
    #define NEW(f) (all || memcmp(&was.f, &n->f, sizeof n->f))
    if (n->kind == SET_PAGE_STAGES) {
        if (NEW(stage)) page_card(-643, -41, 1, n->stage);
        if (NEW(rule)) page_rule();
        if (NEW(tab) || NEW(secs) || NEW(urgent)) page_tab(322, 452, 42);
        if (NEW(note)) page_note(299, 372, 1100, 52, n->note);
        for (int i = 0; i < RS_STAGES; i++) if (NEW(dark[i]) || NEW(say[i]) || NEW(coin[i])) page_tile(i);
        if (NEW(bar) || NEW(bar_state)) page_bar(299, -440, 1150, n->bar[0], n->bar_state[0], 0);
    } else {
        int listed = NEW(count) || NEW(list) || NEW(bar) || NEW(bar_state) || NEW(note);   /* (the bars and the note lie over the list) */
        if (NEW(rule)) {
            GuiAt at = gui_in(page_at(), -303, 496, 0, 1, 1);
            page_clear(-303, 496, 640, 68);
            gui_pane(LAY(LAY_TITLE), "pic_arrow")->shown = 0;
            gui_draw(&pg.view, LAY(LAY_TITLE), NULL, at, 1);
            gui_text(&pg.view, at, 0, -1, 41, 560, TEXT_MIDDLE, 0x202020, 1, n->rule);
        }
        if (listed) {
            page_clear(0, 160, 1920, 584);
            for (int i = 0; i < n->count; i++) page_fighter(i);
            if (n->note[0]) {
                gui_flat(&pg.view, page_at(), -960, -132, 960, 452, 0, 0, 0, 0.72f);
                gui_text(&pg.view, page_at(), 0, 290, 60, 1700, TEXT_MIDDLE | TEXT_EDGE, 0xFFFFFF, 1, n->note);
            }
            for (int i = 0; i < 2; i++) page_bar(i ? 440 : -440, 130, 820, n->bar[i], n->bar_state[i], 1);
        }
        if (NEW(tab) || NEW(secs) || NEW(urgent) || listed) page_tab(420, 490, 22);
        if (NEW(number) || NEW(colour) || NEW(player)) page_panel();
        if (NEW(stage)) page_card(500, -347, 0.7f, n->stage);
    }
    #undef NEW
    page_show();
    return 1;
}

/* ---- the board over the scene (gpu_set.h SetBoard): drawn on the same thread, piece by piece, into a small picture; the thread
 * that presents puts the pieces where they belong ---- */
#define BOARD_VERSION 0x5EA00000u
enum { CELL_YOU, CELL_THEY, CELL_BUTTON, CELL_LOW, CELL_HIGH, CELL_CROSS, CELL_CHECK, CELLS };
enum { NEW_YOU, NEW_THEY, NEW_TOP, NEW_HEAD, NEW_BUTTON, NEW_CLOCK, NEW_HIGH, NEW_LOW, NEW_CROSS, NEW_CHECK, NEW_LOCK, NEW_TAG_1, NEW_TAG_2, NEW_HINT, NEW_DARK, NEW_PLATE, NEW_WINDOW, NEW_MENU,
       NEW_RAYS, NEW_POINT, NEW_RING, NEW_SPARK, NEW_WAS, CELLS_2,   /* the second look's; and the third's */
       SLICE_HALF_1 = CELLS_2, SLICE_HALF_2, SLICE_PIC, SLICE_SMALL = SLICE_PIC + RS_STAGES, SLICE_LARGE = SLICE_SMALL + RS_STAGES, SLICE_DIGIT = SLICE_LARGE + RS_STAGES,
       SLICE_SAY = SLICE_DIGIT + 10, SLICE_TAB_1, SLICE_TAB_2, SLICE_NOTE, SLICE_WHITE, SLICE_OUT, SLICE_AGAIN, SLICE_END, CELLS_3 };
/* a piece: its place in the picture, its size, and its place on the screen (1920 x 1080 from the top left; the marks': any tile) */
typedef struct { float x, y, w, h, sx, sy; } BoardCell;
static const BoardCell CELL[CELLS] = {
    {0, 0, 470, 470, 8, 6}, {472, 0, 470, 470, 1442, 6}, {944, 0, 386, 180, 1460, 836}, {944, 182, 356, 76, 90, 900},
    {944, 260, 234, 44, 96, 594}, {944, 306, 200, 176, 0, 0}, {1146, 306, 200, 176, 0, 0}};
enum { BOARD_W = 1348, BOARD_H = 484, BOARD_W_2 = 1766, BOARD_H_2 = 636, BOARD_H_ASK = 1478 };
enum { BOARD_IN_MS = 130, BOARD_OUT_MS = 100, BOARD_DARK_MS = 500, BOARD_PAGE_HOLD_MS = 145, BOARD_PAGE_DARK_MS = 255, BOARD_STALE_MS = 1000, BOARD_LOADS_MS = 10000 /* (it came before its scene: that may load for long) */, BOARD_NO_MS = 260 };
static struct {                     /* (page_lock) */
    SetBoard want, has[2];
    int secs, hand;                 /* (the third look) as they are: the pieces don't change with them */
    float want_k, k[2];             /* their size: 1 for a picture 1080 high */
    u8 *px[2];
    int w[2], h[2], front, used, bad;
    unsigned version, made[2], from[2];   /* from: the one it differs from by `part` alone; 0: none */
    OvlPart part[2][OVL_IMAGE_CHANGES]; int parts[2];
    int up, shown;                  /* it is wanted; not only to be made ready */
    ULONGLONG seen, in_at, out_at, since[SET_MARKS], no_at, dark;   /* dark: set_board_dark was last asked for; 0: no */
    int no;                         /* set_board_no's */
    int enter, next;                /* how it came (gpu_set_enter.h), and how it will */
    SetMark mark[SET_MARKS];
} over_scene = {.front = -1, .used = -1};

/* What moves is timed by this one: GetTickCount64 goes on in steps of 15.6 ms, and a frame is 16.7 */
#ifdef SET_CLOCK_TEST
ULONGLONG set_test_clock(int ticks);   /* (tools/dev/lobbymenutest.c) */
static ULONGLONG board_now(void) { return set_test_clock(0); }
#else
static ULONGLONG board_now(void) {
    static LARGE_INTEGER per;
    LARGE_INTEGER at;
    if (!per.QuadPart) QueryPerformanceFrequency(&per);
    QueryPerformanceCounter(&at);
    return (ULONGLONG)(at.QuadPart / per.QuadPart * 1000 + at.QuadPart % per.QuadPart * 1000 / per.QuadPart);
}
#endif
static void board_free(void) {      /* (page_lock held) */
    free(over_scene.px[0]); free(over_scene.px[1]);
    over_scene.px[0] = over_scene.px[1] = NULL;
    over_scene.front = over_scene.used = -1;
}
static GuiLay *board_lay(int i) {   /* as the file has it */
    gui_free(LAY(i));
    return page_lay(i) ? LAY(i) : NULL;
}
static void board_picture(const GuiCanvas *k, GuiAt at, float x, float y, float w, const GuiTex *t, const float *black, const float *white) {
    if (!t) return;
    static const float ALL[1][8] = {{0, 0, 1, 0, 0, 1, 1, 1}};
    float h = w * (float)t->h / (float)t->w;
    GuiMat m = {.texes = 1, .tex = {t}, .srt = {{0, 0, 0, 1, 1}}};
    memcpy(m.black, black, sizeof m.black);
    memcpy(m.white, white, sizeof m.white);
    GuiSkin s = {.m = {&m}, .uv = ALL, .uvs = 1, .box = {-w / 2, -h / 2, w / 2, h / 2}};
    for (int i = 0; i < 16; i++) s.corner[i / 4][i % 4] = 1;
    gui_quad(k, gui_in(at, x, y, 0, 1, 1), -w / 2, -h / 2, w / 2, h / 2, &s, 1);
}
/* A cross or a check: the waiting stage's marks beside a player, in the colours they have there. They are 60 dots wide: larger,
 * their dots are smoothed out (a cubic B-spline) and the two edges in them, of the mark and of its rim, made one dot sharp again */
static float board_smooth(const GuiTex *t, float x, float y, int ch) {
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float sum = 0, w[2][4], f[2] = {x - (float)x0, y - (float)y0};
    for (int i = 0; i < 2; i++) {
        float a = f[i], b = 1 - a;
        w[i][0] = b * b * b / 6; w[i][3] = a * a * a / 6;
        w[i][1] = (4 - 6 * a * a + 3 * a * a * a) / 6; w[i][2] = (4 - 6 * b * b + 3 * b * b * b) / 6;
    }
    for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
        int u = x0 - 1 + i, v = y0 - 1 + j;
        if (u >= 0 && v >= 0 && u < t->w && v < t->h) sum += w[0][i] * w[1][j] * (float)t->px[((size_t)v * (size_t)t->w + (size_t)u) * 4 + (size_t)ch];
    }
    return sum / 65535;
}
static void board_mark(const GuiCanvas *k, GuiAt at, float x, float y, float w, int check, int lit) {
    static const float COLOUR[2][2][2][4] = {{{{0, 0, 0, 0}, {0.05f, 0.05f, 0.05f, 1}}, {{0, 0, 0, 0}, {0.592f, 0.0119f, 0.0119f, 1}}},
                                             {{{0, 0, 0, 0}, {0.05f, 0.05f, 0.05f, 1}}, {{0.0135f, 1, 0, 0}, {1, 1, 1, 1}}}};
    const GuiTex *t = gui_tex(page_arc(ARC_WAITING), check ? "match_waiting_lct0_00_icon_ready^t" : "match_waiting_lct0_00_icon_cancel^t");
    const float *black = COLOUR[check][lit][0], *white = COLOUR[check][lit][1];
    if (!t) return;
    float dot = w * at.a / (float)t->w, left = at.a * x + at.x - dot * (float)t->w / 2, top = at.d * y + at.y - dot * (float)t->h / 2, hard = dot * 1.6f;
    if (dot < 1.5f) { board_picture(k, at, x, y, w, t, black, white); return; }
    for (int v = 0; v < k->h; v++) for (int u = 0; u < k->w; u++) {
        float tx = ((float)u + 0.5f - left) / dot - 0.5f, ty = ((float)v + 0.5f - top) / dot - 0.5f, c[3];
        if (tx < -2 || ty < -2 || tx > (float)t->w + 1 || ty > (float)t->h + 1) continue;
        float a = (board_smooth(t, tx, ty, 3) - 0.5f) * hard + 0.5f, in = (board_smooth(t, tx, ty, 0) - 0.5f) * hard + 0.5f;
        a = a < 0 ? 0 : a > 1 ? 1 : a; in = in < 0 ? 0 : in > 1 ? 1 : in;
        for (int i = 0; i < 3; i++) c[i] = black[i] + (white[i] - black[i]) * in;
        if (a > 0) gui_put(k->px + ((size_t)v * (size_t)k->w + (size_t)u) * 4, c, a, 0);
    }
}
static GuiAt board_at(int cell, float k, float x, float y, float z) {   /* about this point of the screen */
    return (GuiAt){k * z, 0, 0, -k * z, (x - CELL[cell].sx) * k, (y - CELL[cell].sy) * k};
}
static const GuiTex *board_fighter(int i, int number, int colour) {
    const char *key = number == SET_HIDDEN_FIGHTER ? "random" : number >= 0 ? discord_fighter_key(number) : NULL;
    if (!key) return NULL;
    if (number < 0 || colour < 0) colour = 0;
    if (!pg.who[i].px || pg.who_number[i] != number || pg.who_colour[i] != colour) {
        page_portrait(&pg.who[i], key, colour);
        pg.who_number[i] = number; pg.who_colour[i] = colour;
    }
    return pg.who[i].px ? &pg.who[i] : NULL;
}
/* The controller screen's panel of a player, the fighter select's title bar over it and its medal of the games won on it */
static int board_player(const GuiCanvas *c, const SetBoard *n, int i, float k) {
    static u16 full[4] = {65535, 65535, 65535, 65535};
    static const GuiTex FULL = {1, 1, full};
    static const char *const OFF[] = {"mark_m", "masking", "mask_root_00", "set_rep_chara_decide", "window_white", "amiibo_bg",
                                      "window_l_line_l", "window_l_line_m", "window_l_line_u"};
    float x = i ? 1677 : 243;
    int cell = i ? CELL_THEY : CELL_YOU, turn = n->turn == i + 1;
    char t[80];
    GuiLay *l = board_lay(LAY_PLAYER);
    if (!l) return 0;
    snprintf(t, sizeof t, "com_lct_chara_panel_player_color_%dp", i + 1);
    gui_pose(l, t, 100);
    for (size_t j = 0; j < sizeof OFF / sizeof *OFF; j++) gui_pane(l, OFF[j])->shown = 0;
    gui_pane(l, "window_select")->shown = gui_pane(l, "ready")->shown = 0;
    gui_pane(l, "window_color")->alpha = 1;
    GuiPane *cut = gui_pane(l, "mask_root"), *q = gui_pane(l, "set_rep_chara");
    if (cut->mat < 0 || cut->mat >= l->mats || q->mat < 0 || q->mat >= l->mats) return 0;
    cut->shown = 1; cut->alpha = 1; cut->w = 446; cut->h = 384;   /* (it is no picture: what is in it is cut by it) */
    l->mat[cut->mat].flags |= 1u << 18; l->mat[cut->mat].texes = 1; l->mat[cut->mat].tex[0] = &FULL;
    const GuiTex *who = board_fighter(i, n->number[i], n->colour[i]);
    GuiPane *dark = gui_pane(l, "set_rep_chara_sd"), *shadow = gui_pane(l, "chara_sd");
    q->shown = who != NULL;
    shadow->shown = who && n->number[i] >= 0 && dark->mat >= 0 && dark->mat < l->mats;
    shadow->t[0] += 11; shadow->t[1] -= 11;   /* (as it falls in the fighter select) */
    for (int j = 0; who && j < (shadow->shown ? 2 : 1); j++) {
        GuiPane *to = j ? dark : q;
        GuiMat *m = &l->mat[to->mat];
        const float down = q->h / q->w, uv[8] = {0, 0, 1, 0, 0, down, 1, down}, still[5] = {0, 0, 0, 1, 1};   /* (as wide as the panel, from its top) */
        m->texes = 1; m->tex[0] = who; m->cast[0] = 0;
        memcpy(m->srt[0], still, sizeof still);
        memcpy(to->uv[0], uv, sizeof uv);
        to->uvs = 1;
        if (j) for (int e = 0; e < 3; e++) m->black[e] = m->white[e] = 0;
    }
    GuiAt at = board_at(cell, k, x, 282, 0.93f);
    gui_draw(c, l, NULL, at, 1);
    GuiLay *tag = board_lay(LAY_TAG);
    if (!tag) return 0;
    snprintf(t, sizeof t, "controller_assign_base_01_player_color_%dp", i + 1);
    gui_pose(tag, t, 100);
    gui_pane(tag, "wnd_color_r_on")->shown = gui_pane(tag, "wnd_color_l_off")->shown = 0;   /* (its colour behind the number, white behind the name) */
    gui_mat(tag, "wnd_color_r_off")->flags |= GUI_HELD;   /* (its cut corner is the tab's own) */
    gui_mask.t = &FULL; gui_mask.in = gui_back(at); gui_mask.w = 446; gui_mask.h = 384;
    gui_draw(c, tag, NULL, gui_where(l, "set_btn_panel", at), 1);
    if (turn) { gui_pane(l, "window_select")->shown = 1; gui_draw(c, l, "window_select", at, 1); }
    for (size_t j = 6; j < sizeof OFF / sizeof *OFF; j++) { gui_pane(l, OFF[j])->shown = 1; gui_draw(c, l, OFF[j], at, 1); }
    gui_text(c, at, 60, -157, 30, 226, TEXT_MIDDLE, 0x0D0D0D, 1, n->name[i]);
    gui_text(c, at, -118, -157, 38, 110, TEXT_MIDDLE | TEXT_ULTRA | TEXT_EDGE | TEXT_LIGHT, 0x000000, 1, i ? "P2" : "P1");
    if (n->decided) {
        gui_pane(l, "ready")->shown = 1;
        gui_draw(c, l, "ready", at, 1);
        gui_text(c, gui_where(l, "txt_ready", at), 0, 0, 32.3f, 200, TEXT_MIDDLE | TEXT_ULTRA, 0xFFFFFF, 1, "Ready!");
    } else {
        GuiLay *h = page_lay(LAY_TITLE) ? LAY(LAY_TITLE) : NULL;
        if (!h) return 0;
        GuiPane *bar = gui_pane(h, "bg_color");
        float was = bar->w;
        GuiAt top = board_at(cell, k, x, 46, 0.86f);
        gui_pane(h, "pic_arrow")->shown = 0;
        bar->w = 430;
        gui_draw(c, h, NULL, top, 1);
        bar->w = was;   /* (the fighter page has it too) */
        snprintf(t, sizeof t, "Game %d", n->game);
        gui_text(c, gui_where(h, "set_txt_title_00", top), 0, 0, 33.8f, 400, TEXT_MIDDLE, 0x000000, 1, i ? t : "Ranked");
    }
    GuiLay *win = board_lay(LAY_WINS);
    if (!win) return 0;
    at = board_at(cell, k, x - 176, 132, 0.95f);
    gui_draw(c, win, NULL, at, 1);
    snprintf(t, sizeof t, "%d", n->wins[i]);
    gui_text(c, gui_where(win, "set_txt_win_00", at), 0, 0, 65.5f, 120, TEXT_MIDDLE, 0x0D0D0D, 1, t);
    return 1;
}
/* The fighter select's bar of a computer player's level: the word where "Level" is; a padlock where the number is */
static int board_label(const GuiCanvas *c, GuiAt at, const char *word, float size, int locked) {
    static const float NONE[4] = {0, 0, 0, 0}, ALL[4] = {1, 1, 1, 1};
    GuiLay *l = board_lay(LAY_LABEL);
    if (!l) return 0;
    gui_pane(l, "btn_select")->shown = 0;
    gui_pane(l, "btn_color_off")->shown = locked;
    gui_draw(c, l, NULL, at, 1);
    gui_text(c, at, -78, 0, size, 190, TEXT_MIDDLE, 0xFFFFFF, 1, word);
    if (locked) board_picture(c, at, 112, 1, 52, gui_tex(page_arc(ARC_LOCK), "icon_other_lock_00^t"), NONE, ALL);
    return 1;
}
/* The menus' yellow button with its key; under it a mark for each stage of the step */
static int board_button(const GuiCanvas *c, const SetBoard *n, float k) {
    if (!n->word[0]) return 1;
    GuiLay *l = board_lay(LAY_BUTTON);
    if (!l) return 0;
    if (!n->mine) gui_pose(l, "com_btn0_00_m_decide_Disable", 100);
    GuiPane *p = gui_pane(l, "bg_unsel");
    for (int j = 0; j < p->frames; j++)
        if (p->frame[j] < l->mats) { GuiMat *m = &l->mat[p->frame[j]]; m->flags = (m->flags & ~(1u << 11)) | GUI_CORNERS; }
    GuiAt at = board_at(CELL_BUTTON, k, 1653, 898, 0.66f);
    GuiPane *veil = gui_pane(l, "sel_bo");   /* (what makes it grey lies over the word too) */
    int veiled = veil->shown;
    veil->shown = 0;
    gui_draw(c, l, NULL, at, 1);
    const float *ink = gui_mat(l, "set_txt_00")->white;
    unsigned colour = 0;
    for (int j = 0; j < 3; j++) colour |= (unsigned)gui_shown[(int)((ink[j] < 0 ? 0 : ink[j] > 1 ? 1 : ink[j]) * 4095)] << 8 * j;
    gui_text(c, gui_where(l, "set_txt_00", at), 0, 0, 64.5f, 270, TEXT_MIDDLE | TEXT_ULTRA, colour, 1, n->word);
    if (veiled) { veil->shown = 1; gui_draw(c, l, "sel_bo", at, 1); }
    if (n->mine && n->keys) gui_key(c, gui_where(l, "guide_size", at), 0, 0, 60, n->ready ? 1 : 0.35f, 0xE0EF);
    at = board_at(CELL_BUTTON, k, n->keys ? 1572 : 1653, 984, 1);
    for (int j = 0; j < n->to_mark; j++) board_mark(c, at, ((float)j - (float)(n->to_mark - 1) / 2) * 62, 0, 57, n->check != 0, j < n->marked);
    if (n->keys) {
        at = board_at(CELL_BUTTON, k, 1672, 984, 1);
        gui_key(c, at, 0, 0, 42, 1, 0xE0E0);
        gui_text(c, at, 74, 0, 26.7f, 100, TEXT_MIDDLE | TEXT_BOLD, 0xFFFFFF, 1, "Mark");
    }
    return 1;
}
static const GuiTex *vote_icon(int number, int colour) {   /* a fighter's small head */
    const char *key = number >= 0 ? discord_fighter_key(number) : NULL;
    if (!key) return NULL;
    if (!pg.icon_tried || pg.icon_number != number || pg.icon_colour != colour) {
        u64 n = 0;
        free(pg.icon.px); memset(&pg.icon, 0, sizeof pg.icon);
        u8 *b = page_file(&n, "chara/chara_2/chara_2_%s_%02d", key, colour);
        page_picture(&pg.icon, b, n);
        pg.icon_tried = 1; pg.icon_number = number; pg.icon_colour = colour;
    }
    return pg.icon.px ? &pg.icon : NULL;
}
#include "gpu_set_vote.h"
static const BoardCell CELL_3[CELLS_3];
static int menu_asks(const SetMenuView *n);
static SetMenuView menu_part(const SetMenuView *n, int window);
static int menu_window(const GuiCanvas *c, const SetMenuView *n, float k);
#include "gpu_set_board.h"
#include "gpu_set_point.h"
#include "gpu_set_enter.h"
static void page_wake(void);
#include "gpu_set_hud.h"
#include "gpu_set_banner.h"
#include "gpu_set_slices.h"
static SetBoard board_part(const SetBoard *n, int cell) {   /* what is on this piece, and nothing else */
    SetBoard p;
    if (n->look == 2) return new_part(n, cell);
    if (n->look == 3) return slice_part(n, cell);
    memset(&p, 0, sizeof p);
    if (cell == CELL_YOU || cell == CELL_THEY) {
        int i = cell == CELL_THEY;
        memcpy(p.name[i], n->name[i], sizeof p.name[i]);
        p.wins[i] = n->wins[i]; p.number[i] = n->number[i]; p.colour[i] = n->colour[i];
        p.game = n->game; p.turn = n->turn == i + 1; p.decided = n->decided;
    } else if (cell == CELL_BUTTON) {
        memcpy(p.word, n->word, sizeof p.word);
        p.mine = n->mine; p.keys = n->keys; p.ready = n->ready; p.to_mark = n->to_mark; p.marked = n->marked; p.check = n->check;
    } else if (cell == CELL_LOW) p.locked = n->locked;
    return p;
}
static void canvas_put(const GuiCanvas *c, u8 *px, int w, int x0, int y0) {   /* as it is shown, into a picture w wide */
    for (int y = 0; y < c->h; y++) {
        const u16 *p = c->px + (size_t)y * (size_t)c->w * 4;
        u8 *q = px + ((size_t)(y0 + y) * (size_t)w + (size_t)x0) * 4;
        for (int x = 0; x < c->w; x++, p += 4, q += 4) { for (int i = 0; i < 3; i++) q[i] = gui_shown[p[i] >> 4]; q[3] = (u8)(p[3] >> 8); }
    }
}
static int board_cell(const SetBoard *n, int cell, float k, u8 *px, int w, int h) {   /* 0: a layout is missing, or no memory */
    const BoardCell *own = n->look == 3 ? &CELL_3[cell] : n->look == 2 ? &CELL_2[cell] : &CELL[cell];
    int ok = 1, x0 = (int)(own->x * k), y0 = (int)(own->y * k), cw = (int)ceilf(own->w * k), ch = (int)ceilf(own->h * k);
    if (x0 + cw > w || y0 + ch > h) return 0;
    GuiCanvas c = {calloc((size_t)cw * (size_t)ch, 8), cw, ch};
    if (!c.px) return 0;
    if (n->look == 3) ok = slice_cell(&c, n, cell, k);
    else if (n->look == 2) ok = new_cell(&c, n, cell, k);
    else if (cell <= CELL_THEY) ok = board_player(&c, n, cell == CELL_THEY, k);
    else if (cell == CELL_BUTTON) ok = board_button(&c, n, k);
    else if (cell == CELL_LOW) ok = board_label(&c, board_at(cell, k, 268, 938, 0.93f), "Counterpick", 28, n->locked);
    else if (cell == CELL_HIGH) ok = board_label(&c, board_at(cell, k, 241, 616, 0.78f), "Starters", 33.4f, 0)   /* (a lower bar, letters as large) */;
    else board_mark(&c, board_at(cell, k, CELL[cell].w / 2, CELL[cell].h / 2, 1), 0, 0, cell == CELL_CROSS ? 195 : 170, cell == CELL_CHECK, 1);
    canvas_put(&c, px, w, x0, y0);
    free(c.px);
    return ok;
}
static int board_high(const SetBoard *n) {   /* how much of the picture there is: the last pieces are not always wanted */
    return n->look == 3 ? n->over ? BOARD_H_3_END : n->ask || set_menu_popup() ? BOARD_H_3_ASK : set_menu_on() ? BOARD_H_3_MENU : n->point || n->again ? BOARD_H_3_POINT : BOARD_H_3 : n->look != 2 ? BOARD_H : n->ask || n->point ? BOARD_H_ASK : BOARD_H_2;
}
static void board_step(void) {      /* (its thread) the pieces that changed */
    AcquireSRWLockExclusive(&page_lock);
    SetBoard n = over_scene.want, was = {0};
    float k = over_scene.want_k;
    int at = over_scene.front, due = over_scene.up && !over_scene.bad && k > 0 && over_scene.used == at && (at < 0 || over_scene.k[at] != k || memcmp(&n, &over_scene.has[at], sizeof n)), to = at == 0;
    int same = at >= 0 && over_scene.k[at] == k && over_scene.has[at].look == n.look && over_scene.has[at].select == n.select && (n.look == 3 || board_high(&over_scene.has[at]) == board_high(&n));
    if (same) was = over_scene.has[at];
    ReleaseSRWLockExclusive(&page_lock);
    if (!due) return;
    ULONGLONG start = GetTickCount64();
    int w = (int)ceilf((float)(n.look == 3 ? BOARD_W_3 : n.look == 2 ? BOARD_W_2 : BOARD_W) * k) + 1, h = (int)ceilf((float)board_high(&n) * k) + 1, ok = 1, parts = 0;
    OvlPart part[OVL_IMAGE_CHANGES];
    if (same && n.look == 3 && h < over_scene.h[at]) h = over_scene.h[at];   /* (the same size: only what changed goes to the graphics card) */
    size_t size = (size_t)w * (size_t)h * 4;
    u8 *px = calloc(1, size);
    if (px && same) {                /* (only this thread frees or changes it) */
        size_t old = (size_t)over_scene.w[at] * (size_t)over_scene.h[at] * 4;
        memcpy(px, over_scene.px[at], old < size ? old : size);
    }
    for (int i = 0; px && ok && i < (n.look == 3 ? CELLS_3 : n.look == 2 ? CELLS_2 : CELLS); i++) {
        if (n.look == 3 && !slice_there(&n, i)) continue;
        if (n.look == 2 && ((i == NEW_WINDOW && !n.ask) || i == NEW_MENU || (i >= NEW_RAYS && !n.point))) continue;   /* (no room for it) */
        SetBoard a = board_part(&n, i), b = board_part(&was, i);
        if (!same || memcmp(&a, &b, sizeof a) || (n.look == 3 && !slice_there(&was, i))) {
            const BoardCell *c = n.look == 3 ? &CELL_3[i] : n.look == 2 ? &CELL_2[i] : &CELL[i];
            ok = board_cell(&n, i, k, px, w, h);
            if (parts < OVL_IMAGE_CHANGES) part[parts] = (OvlPart){(unsigned)(c->x * k), (unsigned)(c->y * k), (unsigned)ceilf(c->w * k), (unsigned)ceilf(c->h * k)};
            parts++;
        }
    }
    if (!px || !ok) os_log("[set] the panels over the stage select can't be drawn (%s): plain notes on the tiles\n", px ? "a layout is missing" : "no memory");
    else if (!same) os_log("[set] the panels over the stage select are drawn, %d x %d, in %.2f s\n", w, h, (double)(GetTickCount64() - start) / 1000.0);
    AcquireSRWLockExclusive(&page_lock);
    if (!px || !ok) { over_scene.bad = 1; free(px); }
    else {
        free(over_scene.px[to]);         /* (not the one in use) */
        over_scene.px[to] = px; over_scene.w[to] = w; over_scene.h[to] = h; over_scene.k[to] = k; over_scene.has[to] = n;
        over_scene.from[to] = same && over_scene.w[at] == w && over_scene.h[at] == h && parts <= OVL_IMAGE_CHANGES ? over_scene.made[at] : 0;
        over_scene.parts[to] = over_scene.from[to] ? parts : 0;
        memcpy(over_scene.part[to], part, (size_t)over_scene.parts[to] * sizeof *part);
        over_scene.made[to] = ++over_scene.version;
        if (over_scene.from[to] && !parts) {   /* (the same picture: nothing to send) */
            over_scene.made[to] = over_scene.made[at]; over_scene.from[to] = over_scene.from[at]; over_scene.parts[to] = over_scene.parts[at];
            memcpy(over_scene.part[to], over_scene.part[at], sizeof over_scene.part[to]);
        }
        over_scene.front = to;
    }
    ReleaseSRWLockExclusive(&page_lock);
}

static LONG64 board_read(ULONGLONG now);
#include "gpu_set_versus.h"

/* ---- the line at the top (gpu_set.h SetPlate): a small picture of its own, drawn on the same thread ---- */
#define PLATE_VERSION 0x5E900000u
enum { PLATE_PAD = 8, PLATE_ACROSS = 900 };   /* round the bars, for the bubble's shadow; the room side by side */
#define PLATE_SPLIT 0.585f                    /* where a bar's dark part ends, of its width */
static struct {                     /* (page_lock) */
    SetPlate want, shown[2];
    float want_k, k[2], wide[2], high[2];
    u8 *px[2];
    int w[2], h[2], front, used, bad;
    unsigned version, made[2];
} plate = {.front = -1, .used = -1};

static void plate_free(void) {      /* (page_lock held) */
    free(plate.px[0]); free(plate.px[1]);
    plate.px[0] = plate.px[1] = NULL;
    plate.front = plate.used = -1;
}
static float plate_row(const SetPlate *n, int only) {   /* a bar's width: all are as wide as the longest text needs; own, across: only that one */
    float w = n->across && n->rows > 1 ? 364 : 430, most = n->rows == 1 || n->own ? 640 : n->across ? 380 : 500;   /* (several: clear of the winner's "1") */
    for (int i = 0; i < n->rows; i++) {
        if (n->own && n->across && i != only) continue;
        float label = gui_text_wide(n->label[i], 28, TEXT_MIDDLE);
        float a = (label + (label > 215 ? 72 : 44)) / PLATE_SPLIT,   /* (a long one, "Forfeited the set": clear of the slant) */
               b = (gui_text_wide(n->value[i], 31, TEXT_MIDDLE) + 48) / (1 - PLATE_SPLIT);
        w = a > w ? a : w;
        w = b > w ? b : w;
    }
    w = ceilf(w / 20) * 20;   /* (a clock's digits don't move it) */
    return w > most ? most : w;
}
static int plate_bubble(const GuiCanvas *c, GuiAt at, const SetPlate *n) {
    GuiLay *l = board_lay(LAY_RESULT);
    if (!l) return 0;
    GuiPane *p = gui_pane(l, "gsp_sub");
    GuiMat *m = gui_mat(l, "gsp_sub_bg");
    const float colour[2][3] = {{0.72f, 0.006f, 0.006f}, {0, 0.31f, 0.035f}};
    p->shown = 1; p->alpha = 1; p->t[0] = p->t[1] = 0;
    for (int i = 0; i < 3; i++) m->white[i] = colour[n->up != 0][i];
    gui_draw(c, l, "gsp_sub", at, 1);
    gui_text(c, at, 0, 13, 29, 200, TEXT_MIDDLE, 0xFFFFFF, 1, n->more);
    return 1;
}
static int plate_draw(const GuiCanvas *c, const SetPlate *n, float k, const float wide[SET_PLATE_ROWS], float z) {   /* 0: a layout is missing */
    static const char *const WIDER[] = {"btn_color_off", "btn_select", "btn_color_cp_level", "btn_color_cp_level_strip"};
    float w = 0, x = 0, y = 0, left = 0;
    for (int i = 0; i < n->rows; i++) {
        GuiLay *l = board_lay(LAY_LABEL);
        if (!l) return 0;
        w = wide[i];
        for (size_t j = 0; j < sizeof WIDER / sizeof *WIDER; j++) gui_pane(l, WIDER[j])->w += w - 364;
        gui_mat(l, "btn_color_off")->white[3] = 1;   /* (it is over a fight, not over a panel: nothing shows through) */
        float split = PLATE_SPLIT * w;
        x = PLATE_PAD + (left + 0.5f * w) * z;
        if (n->across) left += w;
        y = PLATE_PAD + (34 + (n->across ? 0 : (float)i * 66)) * z;
        GuiAt at = {k * z, 0, 0, -k * z, x * k, y * k};
        gui_draw(c, l, NULL, at, 1);
        gui_text(c, at, (split - w) / 2, 0, 28, split - 40, TEXT_MIDDLE, 0xFFFFFF, 1, n->label[i]);
        gui_text(c, at, split / 2 + 4, 0, 31, w - split - 40, TEXT_MIDDLE, i == 0 && n->urgent ? 0x1010D8 : 0x0D0D0D, 1, n->value[i]);
    }
    if (!n->more[0]) return 1;
    float b = 0.86f * z;
    x += (w / 2 + (n->across ? 108 : 66)) * z;   /* (beside the last bar, or on its upper corner) */
    y -= (n->across ? -11 : 16) * z;
    return plate_bubble(c, (GuiAt){k * b, 0, 0, -k * b, x * k, y * k}, n);
}
static void plate_step(void) {      /* (its thread) the one wanted, if it is another than the one shown */
    AcquireSRWLockExclusive(&page_lock);
    SetPlate n = plate.want;
    float k = plate.want_k;
    int at = plate.front, due = k > 0 && !plate.bad && plate.used == at && (at < 0 || plate.k[at] != k || memcmp(&n, &plate.shown[at], sizeof n)), to = at == 0;
    ReleaseSRWLockExclusive(&page_lock);
    if (!due) return;
    float row[SET_PLATE_ROWS] = {0}, z = 1.06f, more = n.more[0] ? 230 : 0, wide, high;
    for (int i = 0; i < n.rows; i++) row[i] = plate_row(&n, i);
    if (n.across) {
        wide = more;
        for (int i = 0; i < n.rows; i++) wide += row[i];
        z = 0.9f * wide > PLATE_ACROSS ? PLATE_ACROSS / wide : 0.9f;
        wide *= z; high = 68 * z; more = 0;
    } else { wide = row[0] * z; high = (68 + (float)(n.rows - 1) * 66) * z; }
    int w = (int)ceilf((wide + more * z + 2 * PLATE_PAD) * k), h = (int)ceilf((high + 2 * PLATE_PAD) * k), ok = 0;
    if (n.vote) { wide = VOTE_W; high = VOTE_H; w = (int)ceilf(wide * k); h = (int)ceilf(high * k); }
    size_t dots = (size_t)w * (size_t)h;
    GuiCanvas c = {calloc(dots, 8), w, h};
    u8 *px = malloc(dots * 4);
    if (c.px && px) ok = n.vote ? vote_plate(&c, &n, k) : plate_draw(&c, &n, k, row, z);
    for (size_t i = 0; ok && i < dots; i++) {
        for (size_t j = 0; j < 3; j++) px[i * 4 + j] = gui_shown[c.px[i * 4 + j] >> 4];
        px[i * 4 + 3] = (u8)(c.px[i * 4 + 3] >> 8);
    }
    free(c.px);
    if (!ok) os_log("[set] the line at the top can't be drawn as the game's bars: a plain one\n");
    else if (at < 0) os_log("[set] the line at the top is drawn, %d x %d\n", w, h);
    AcquireSRWLockExclusive(&page_lock);
    if (!ok) { plate.bad = 1; free(px); }
    else {
        free(plate.px[to]);             /* (not the one in use) */
        plate.px[to] = px; plate.w[to] = w; plate.h[to] = h; plate.k[to] = k; plate.wide[to] = wide * k; plate.high[to] = high * k; plate.shown[to] = n;
        plate.front = to; plate.made[to] = ++plate.version;
    }
    ReleaseSRWLockExclusive(&page_lock);
}

#include "gpu_set_ranking.h"
#include "gpu_set_guide.h"
#include "gpu_set_corner.h"
#include "gpu_set_bottom.h"

static void menu_sounds_step(void) {   /* (its thread, once) */
    static int tried;
    if (tried || !set_mixed_sounds_on()) return;
    tried = 1;
    ULONGLONG start = GetTickCount64();
    u64 n = 0, m = 0;
    u8 *a = arc_file(&pg.table, "sound/bank/common/se_common.nus3audio", &n), *b = arc_file(&pg.table, "sound/bank/common/se_common.nus3bank", &m);
    int there = set_menu_sounds_read(a, n, b, m);
    os_log("[set] the menu's sounds: %d of %d, read in %llu ms\n", there, MENU_SOUNDS, GetTickCount64() - start);
    free(a); free(b);
}
static DWORD WINAPI page_run(LPVOID unused) {
    (void)unused;
    if (!thread_low()) return 0;
    ULONGLONG start = GetTickCount64();
    gui_tables();
    const char *wrong = page_open();
    if (wrong) os_log("[set] the game's stage select can't be drawn (%s): the plain screen\n", wrong);
    else os_log("[set] the game's stage select is read in %.1f s\n", (double)(GetTickCount64() - start) / 1000.0);
    SetPage done = {0};
    int dw = 0, said = 0;
    while (!leaving) {
        SetPage n;
        int w, h, to = -1;
        if (!wrong) { plate_step(); hud_step(); banner_step(); corner_step(); board_step(); versus_step(); ranking_step(); guide_step(); bottom_step(); menu_sounds_step(); menu_warm(over_scene.up ? over_scene.want_k : hud.want_k); }
        AcquireSRWLockExclusive(&page_lock);
        n = book.want; w = book.w; h = book.h;
        if (wrong) book.state = -1;
        if (GetTickCount64() - book.asked > PAGE_IDLE_MS || wrong) {   /* (can't: it stays so while the program runs) */
            free(book.px[0]); free(book.px[1]);
            book.px[0] = book.px[1] = NULL;
            book.front = book.used = -1; book.alive = 0; book.state = wrong ? -1 : 0;
            plate_free();
            hud_free();
            banner_free();
            corner_free();
            board_free();
            versus_free();
            ranking_free();
            guide_free();
            bottom_free();
            page_close();
            window_forget();
            ReleaseSRWLockExclusive(&page_lock);
            return 0;
        }
        if (n.kind && w > 0 && (w != dw || memcmp(&n, &done, sizeof n)) && book.used == book.front) to = book.front == 0 ? 1 : 0;
        ReleaseSRWLockExclusive(&page_lock);
        if (to < 0) { Sleep(4); continue; }
        start = GetTickCount64();
        int resized = w != dw;
        if (!page_make(&n, w, h)) { wrong = "a layout, or no memory"; os_log("[set] the game's menus can't be drawn (%s): the plain screen\n", wrong); continue; }
        done = n; dw = w;
        if (said != n.kind) os_log("[set] the game's %s select is drawn, %d x %d, in %.2f s\n", n.kind == SET_PAGE_STAGES ? "stage" : "fighter", w, h, (double)(GetTickCount64() - start) / 1000.0);
        said = n.kind;
        size_t size = (size_t)pg.work.w * (size_t)pg.work.h * 4;
        static size_t room[2];
        if (resized || !book.px[to] || room[to] != size) {
            u8 *p = malloc(size);
            AcquireSRWLockExclusive(&page_lock);
            free(book.px[to]);
            book.px[to] = p; room[to] = size;
            ReleaseSRWLockExclusive(&page_lock);
            if (!p) { wrong = "no memory"; continue; }
        }
        memcpy(book.px[to], pg.shown, size);
        AcquireSRWLockExclusive(&page_lock);
        book.front = to; book.version++; book.state = 1; book.kind = n.kind; book.pw = pg.work.w; book.ph = pg.work.h; book.k = (float)w / 1920;
        ReleaseSRWLockExclusive(&page_lock);
    }
    return 0;   /* (the program ends: what it read goes with it) */
}
static void page_wake(void) {   /* (page_lock held) */
    book.asked = GetTickCount64();
    if (book.alive || book.state < 0) return;
    if (thread_start(THREAD_PAGE, page_run)) book.alive = 1;
    else book.state = -1;
}
void set_page_warm(void) {
    AcquireSRWLockExclusive(&page_lock);
    page_wake();
    ReleaseSRWLockExclusive(&page_lock);
}

int set_plate(const SetPlate *n, float s, float *wide, float *high) {
    if (s < 0.1f) return 0;
    AcquireSRWLockExclusive(&page_lock);
    plate.want = *n; plate.want_k = s;
    page_wake();
    int cannot = book.state < 0 || plate.bad, at = plate.used = plate.front, there = at >= 0 && plate.k[at] == s;
    if (there) {   /* (a clock may be a moment behind: the last one stays) */
        SetPlate a = *n, b = plate.shown[at];
        int c = a.clock - 1;
        if (c >= 0 && a.clock == b.clock) { memset(a.value[c], 0, sizeof a.value[c]); memset(b.value[c], 0, sizeof b.value[c]); a.urgent = b.urgent = 0; }
        if (a.vote && a.vote == b.vote) a.share = b.share = 0;
        there = !memcmp(&a, &b, sizeof a);
        *wide = plate.wide[at]; *high = plate.high[at];
    }
    ReleaseSRWLockExclusive(&page_lock);
    return cannot ? -1 : there;
}
void set_plate_put(float x, float y) {   /* (the picture in use changes in set_plate alone, on this thread) */
    int at = plate.used;
    if (at < 0 || !plate.px[at]) return;
    float w = (float)plate.w[at], h = (float)plate.h[at], pad = plate.shown[at].vote ? 0 : PLATE_PAD * plate.k[at];
    ovl_image_tint(plate.px[at], (unsigned)plate.w[at], (unsigned)plate.h[at], PLATE_VERSION + (plate.made[at] & 0xFFFFF), 0, 0, w, h,
                   floorf(x - pad + 0.5f), floorf(y - pad + 0.5f), w, h, 0xFFFFFFFFu, 1);
}

void set_board_ready(const SetBoard *n) {
    AcquireSRWLockExclusive(&page_lock);
    SetMenuView menu = over_scene.want.menu;
    over_scene.want = *n; over_scene.want.menu = menu; over_scene.seen = board_now(); over_scene.secs = n->secs; over_scene.hand = n->hand;
    if (n->look == 3) { over_scene.want.hand = 0; over_scene.want.secs = n->secs < 0 ? n->secs : n->secs <= 1 ? 1 : n->secs <= 3 ? 3 : n->secs <= 5 ? 5 : 6; }   /* (new_clock's looks) */
    if (!over_scene.up) { over_scene.up = 1; over_scene.shown = 0; over_scene.in_at = over_scene.out_at = 0; memset(over_scene.mark, 0, sizeof over_scene.mark); }
    page_wake();
    ReleaseSRWLockExclusive(&page_lock);
}
int set_board_menu(const SetMenuView *n) {
    AcquireSRWLockExclusive(&page_lock);
    int can = over_scene.up && over_scene.shown && over_scene.want.look == 3 && !over_scene.want.select && !over_scene.bad;
    if (n && can) over_scene.want.menu = *n;
    else over_scene.want.menu.up = 0;   /* (the rest stays: it slides out as it was) */
    ReleaseSRWLockExclusive(&page_lock);
    return can;
}
void set_board_show(const SetBoard *n, const SetMark mark[SET_MARKS]) {
    set_board_ready(n);
    AcquireSRWLockExclusive(&page_lock);
    over_scene.shown = 1;
    for (int i = 0; i < SET_MARKS; i++) if (mark[i].kind && mark[i].kind != over_scene.mark[i].kind) over_scene.since[i] = over_scene.seen;
    memcpy(over_scene.mark, mark, sizeof over_scene.mark);
    ReleaseSRWLockExclusive(&page_lock);
}
void set_board_no(int what) {
    AcquireSRWLockExclusive(&page_lock);
    if (what >= 0 && (what >= SET_MARKS || !over_scene.mark[what].kind)) what = SET_NO_BUTTON;
    over_scene.no = what; over_scene.no_at = board_now();
    ReleaseSRWLockExclusive(&page_lock);
}
void set_board_end(int now) {
    AcquireSRWLockExclusive(&page_lock);
    if (now || !over_scene.in_at) over_scene.up = 0;
    else if (over_scene.up && !over_scene.out_at) over_scene.out_at = board_now();
    ReleaseSRWLockExclusive(&page_lock);
}
int set_board_state(void) {
    AcquireSRWLockShared(&page_lock);
    int state = book.state < 0 || over_scene.bad ? -1 : over_scene.front >= 0;
    ReleaseSRWLockShared(&page_lock);
    return state;
}
int set_board_up(void) {
    AcquireSRWLockShared(&page_lock);
    int up = over_scene.up;
    ReleaseSRWLockShared(&page_lock);
    return up;
}
/* The picture there is may be the last game's, or the last set's: it is not shown for this one (seen in build 23: game 1's page for
 * 0.1 s before game 2's). What changes while a page is up (the turn, the clock, the words) doesn't count */
static int board_fresh(void) {   /* (page_lock held) */
    if (over_scene.front < 0) return 0;
    const SetBoard *a = &over_scene.has[over_scene.front], *b = &over_scene.want;
    return a->look == b->look && a->select == b->select && a->game == b->game && a->point == b->point && a->again == b->again && a->over == b->over && !memcmp(a->wins, b->wins, sizeof a->wins) &&
           !memcmp(a->number, b->number, sizeof a->number) && !memcmp(a->colour, b->colour, sizeof a->colour) && !memcmp(a->name, b->name, sizeof a->name);
}
static int board_covers(void) { return over_scene.enter == ENTER_FADE ? ENTER_BLACK_MS : over_scene.enter == ENTER_PIECES ? ENTER_COVER_MS : BOARD_IN_MS; }   /* (page_lock held) */
int set_board_there(void) {
    AcquireSRWLockShared(&page_lock);
    int there = !over_scene.up ? 0 : over_scene.shown && over_scene.in_at && board_now() - over_scene.in_at >= (ULONGLONG)board_covers() ? 2 : board_fresh();
    ReleaseSRWLockShared(&page_lock);
    return there;
}
static LONG64 board_read(ULONGLONG now) {   /* (page_lock held) set_board_read_ms; below 0: not there */
    int there = over_scene.up && over_scene.shown && over_scene.in_at && !over_scene.out_at && over_scene.want.again && board_fresh();
    return there ? (LONG64)(now - over_scene.in_at) - (over_scene.enter ? enter_words_ms(over_scene.enter) : BOARD_IN_MS) : -1;
}
int set_board_read_ms(void) {
    AcquireSRWLockShared(&page_lock);
    LONG64 ms = board_read(board_now());
    ReleaseSRWLockShared(&page_lock);
    return ms < 0 ? -1 : (int)ms;
}
void set_board_enter(int how) {
    AcquireSRWLockExclusive(&page_lock);
    if (!over_scene.up || !over_scene.in_at) over_scene.next = how;   /* (not once it is there: that would be for the page after it) */
    ReleaseSRWLockExclusive(&page_lock);
}
static unsigned board_dims;        /* (the thread that presents) set_board_dims, for the next set_board_draw */
int set_board_dims(unsigned black) {
    ULONGLONG now = board_now();
    AcquireSRWLockShared(&page_lock);
    int at = over_scene.front, own = at >= 0 && over_scene.up && over_scene.shown && over_scene.in_at && over_scene.has[at].look == 3 &&
                                     !(over_scene.enter == ENTER_FADE && now - over_scene.in_at < ENTER_BLACK_MS);
    ReleaseSRWLockShared(&page_lock);
    board_dims = own ? black : 0;
    return own;
}
static int board_dark(ULONGLONG now) {   /* (page_lock held) */
    if (!over_scene.dark || over_scene.bad || now - over_scene.dark > BOARD_STALE_MS) return 0;
    return !over_scene.up || !over_scene.in_at || now - over_scene.in_at < BOARD_IN_MS;
}
void set_board_dark(int on) {
    AcquireSRWLockExclusive(&page_lock);
    over_scene.dark = on ? board_now() : 0;
    ReleaseSRWLockExclusive(&page_lock);
}
int set_board_darkens(void) {
    AcquireSRWLockShared(&page_lock);
    int dark = board_dark(board_now());
    ReleaseSRWLockShared(&page_lock);
    return dark;
}
static int board_point_ms(void) {   /* since the point began, -1: there is none, or it is over */
    AcquireSRWLockShared(&page_lock);
    ULONGLONG ms = over_scene.in_at ? board_now() - over_scene.in_at : 0, late = (ULONGLONG)enter_ms(over_scene.enter);
    ms = ms > late ? ms - late : 0;
    int is = !over_scene.up || !over_scene.shown || !over_scene.want.point || over_scene.want.look < 2 || over_scene.want.select || over_scene.bad || ms >= POINT_END_MS ? -1 : (int)ms;
    ReleaseSRWLockShared(&page_lock);
    return is;
}
int set_board_band_due(void) {
    AcquireSRWLockShared(&page_lock);
    LONG64 ms = over_scene.up && over_scene.shown && over_scene.in_at && over_scene.want.over && !over_scene.bad ?
                (LONG64)(board_now() - over_scene.in_at) - enter_ms(over_scene.enter) - (over_scene.want.point ? POINT_END_MS + SLICE_END_AFTER_MS : SLICE_END_AFTER_MS) : -1;
    ReleaseSRWLockShared(&page_lock);
    return ms < 0 ? -1 : (int)ms;
}
void set_board_band(int ms) { slice_band = ms; }
int set_board_point(void) { int ms = board_point_ms(); return ms < 0 ? 0 : ms < POINT_LAND_MS ? 1 : 2; }
int set_board_point_heard(void) { int ms = board_point_ms(); return ms < POINT_WAIT_MS ? 0 : ms < POINT_LAND_MS - POINT_SOON_MS ? 1 : 2; }
int set_board_select(void) {
    AcquireSRWLockShared(&page_lock);
    int up = over_scene.up && over_scene.want.select;
    ReleaseSRWLockShared(&page_lock);
    return up;
}
int set_board_draw(float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, x0 = floorf((w - 1920 * s) / 2), y0 = floorf((h - 1080 * s) / 2), a = 1;
    unsigned dims = board_dims;
    board_dims = 0;
    if (s < 0.1f) return 0;
    ULONGLONG now = board_now(), since[SET_MARKS];
    SetMark mark[SET_MARKS];
    AcquireSRWLockExclusive(&page_lock);
    over_scene.want_k = s < 2 ? s : 2;
    page_wake();
    int at = over_scene.used = over_scene.front;
    if (over_scene.up && now > over_scene.seen + (over_scene.enter ? BOARD_LOADS_MS : BOARD_STALE_MS)) {   /* (its scene is gone, or hangs, or never came) */
        if (!over_scene.shown) over_scene.up = 0;
        else if (!over_scene.out_at) over_scene.out_at = now;
    }
    if (over_scene.shown && !over_scene.in_at && board_fresh()) { over_scene.in_at = now; over_scene.enter = over_scene.has[at].look == 3 ? over_scene.next : ENTER_NONE; over_scene.next = 0; }
    int there = at >= 0 && over_scene.up && over_scene.shown && over_scene.in_at;
    if (there) versus_begin(now);
    if (there) a = now - over_scene.in_at < BOARD_IN_MS ? (float)(now - over_scene.in_at) / BOARD_IN_MS : 1;
    int second = at >= 0 && over_scene.has[at].look >= 2, out_ms = second ? over_scene.want.select ? BOARD_DARK_MS : BOARD_PAGE_DARK_MS : BOARD_OUT_MS;   /* (the second look is most of the page: it goes dark with the scene) */
    int hold_ms = second && !over_scene.want.select ? BOARD_PAGE_HOLD_MS : 0;   /* (the stage select is as it was for so long, measured in the game, and black at BOARD_PAGE_DARK_MS) */
    float light = 1;
    if (there && over_scene.out_at && !versus.up) {   /* (the versus screen takes over: it stays light) */
        int out = now - over_scene.out_at < (ULONGLONG)out_ms ? (int)(now - over_scene.out_at) : out_ms;
        float gone = out <= hold_ms ? 0 : (float)(out - hold_ms) / (float)(out_ms - hold_ms);
        *(second ? &light : &a) *= 1 - (hold_ms ? gone * gone : gone);   /* (the game's page: slowly at first) */
    }
    if (over_scene.out_at && now >= over_scene.out_at + (ULONGLONG)out_ms) over_scene.up = 0;
    memcpy(mark, over_scene.mark, sizeof mark);
    memcpy(since, over_scene.since, sizeof since);
    int no = over_scene.no, secs = over_scene.secs, hand = over_scene.hand;
    SetBoard want = over_scene.want;
    ULONGLONG in_at = over_scene.in_at;
    int enter = there ? over_scene.enter : ENTER_NONE, came = there ? (int)(now - in_at) : 0;
    int dark = !versus.up && board_dark(now), soon = at >= 0 && over_scene.up && !over_scene.shown && over_scene.has[at].look == 3 && board_fresh();
    float shake = 0;
    if (over_scene.no_at && now - over_scene.no_at < BOARD_NO_MS) {   /* (three times to and fro, less and less) */
        float t = (float)(now - over_scene.no_at) / BOARD_NO_MS;
        shake = 12 * (1 - t) * sinf(6.2831853f * 3 * t);
    }
    ReleaseSRWLockExclusive(&page_lock);
    if (soon && set_page_enter()) {   /* (it is drawn, and comes after the fight's last picture: it is on the graphics card then) */
        unsigned v = BOARD_VERSION + (over_scene.made[at] & 0xFFFFF);
        if (over_scene.from[at]) ovl_image_changed(v, BOARD_VERSION + (over_scene.from[at] & 0xFFFFF), over_scene.part[at], over_scene.parts[at]);
        ovl_image_warm(over_scene.px[at], (unsigned)over_scene.w[at], (unsigned)over_scene.h[at], v);
    }
    if (enter) a = 1;
    if (enter == ENTER_FADE && came < ENTER_BLACK_MS) { ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, (unsigned)(255 * enter_black(came) + 0.5f))); return 1; }
    if (enter == ENTER_FADE) { light *= enter_light(came); dark |= light <= 0; }
    if (dark && there) { light *= a; a = 1; }
    if (dark && (!there || light <= 0)) { ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, 255)); return 1; }
    if (!there || a <= 0 || light <= 0) return 0;   /* (from here on: the picture in use changes on this thread alone) */
    float k = over_scene.k[at];
    unsigned version = BOARD_VERSION + (over_scene.made[at] & 0xFFFFF);
    if (over_scene.from[at]) ovl_image_changed(version, BOARD_VERSION + (over_scene.from[at] & 0xFFFFF), over_scene.part[at], over_scene.parts[at]);
    if (over_scene.has[at].look == 3) {
        const SlicePen pen = {over_scene.px[at], (unsigned)over_scene.w[at], (unsigned)over_scene.h[at], version, k, s, x0, y0, (unsigned)(255 * light + 0.5f), a};
        if (dims)   /* (before the page's ground) */
            ovl_image_tint(pen.px, pen.w, pen.h, version, (float)(int)((CELL_3[SLICE_WHITE].x + 2) * k), (float)(int)((CELL_3[SLICE_WHITE].y + 2) * k), 2, 2, 0, 0, w, h, OVL_RGBA(0, 0, 0, dims), 0);
        versus_warm();
        slices_draw(&pen, &want, &over_scene.has[at], secs, hand, mark, since, no, shake, in_at, now, enter);
        return 1;
    }
    if (over_scene.has[at].look == 2) {
        #define PIECE(i, to_x, to_y, z, alpha) ovl_image_tint(over_scene.px[at], (unsigned)over_scene.w[at], (unsigned)over_scene.h[at], version, (float)(int)(CELL_2[i].x * k), (float)(int)(CELL_2[i].y * k), \
            ceilf(CELL_2[i].w * k), ceilf(CELL_2[i].h * k), x0 + (to_x) * s, y0 + (to_y) * s, ceilf(CELL_2[i].w * k) / k * s * (z), ceilf(CELL_2[i].h * k) / k * s * (z), \
            OVL_RGBA(lit, lit, lit, (unsigned)(255 * (alpha) + 0.5f)), 1)
        static const int KIND[] = {[SET_MARK_CROSS] = NEW_CROSS, [SET_MARK_CHECK] = NEW_CHECK, [SET_MARK_LOCK] = NEW_LOCK, [SET_MARK_THEIRS] = NEW_CROSS};
        unsigned lit = (unsigned)(255 * light + 0.5f);
        int ask = over_scene.has[at].ask;
        if (over_scene.has[at].select) {
            PIECE(NEW_YOU, PICK_X, PICK_Y, 1, a);
            PIECE(NEW_THEY, PICK_THEY_X - 22 * PICK_THEY, PICK_THEY_Y - 19 * PICK_THEY, PICK_THEY, a);
            PIECE(NEW_CLOCK, CELL_2[NEW_CLOCK].sx, CELL_2[NEW_CLOCK].sy, 1, a);
            return 1;
        }
        for (int i = 0; i < NEW_CROSS; i++) if (i != NEW_CLOCK || !ask) PIECE(i, CELL_2[i].sx + (i == (no == SET_NO_TURN ? NEW_HEAD : no == SET_NO_BUTTON ? over_scene.has[at].one ? NEW_HEAD : NEW_BUTTON : -1) ? shake : 0), CELL_2[i].sy, 1, a);
        PIECE(NEW_HINT, CELL_2[NEW_HINT].sx, CELL_2[NEW_HINT].sy, 1, a);
        for (int i = 0; i < SET_MARKS; i++) {
            if (mark[i].kind <= SET_MARK_NONE || mark[i].kind > SET_MARK_THEIRS) continue;
            int cell = KIND[mark[i].kind];
            ULONGLONG age = now > since[i] ? now - since[i] : 0;
            float z = cell != NEW_LOCK && age < 130 ? 1 + 0.4f * (1 - (float)age / 130) : 1;
            float b = mark[i].open ? 0.75f + 0.25f * cosf(6.2831853f * (float)(age % 1000) / 1000) : 1;
            PIECE(cell, mark[i].x + (i == no ? shake : 0) - CELL_2[cell].w / 2 * z, mark[i].y - CELL_2[cell].h / 2 * z, z, a * b);
            if (mark[i].by) { int tag = mark[i].by == 1 ? NEW_TAG_1 : NEW_TAG_2; PIECE(tag, mark[i].x - 164 - 2, mark[i].y - 77 - 2, 1, a); }   /* (the tile's corner) */
        }
        static ULONGLONG notice_at;
        if (!over_scene.has[at].notice[0]) notice_at = 0;
        else {   /* (slides in from the right edge) */
            if (!notice_at) notice_at = now;
            float u = now - notice_at < 160 ? 1 - (float)(now - notice_at) / 160 : 0;
            PIECE(NEW_PLATE, CELL_2[NEW_PLATE].sx + u * u * CELL_2[NEW_PLATE].w, CELL_2[NEW_PLATE].sy, 1, a);
        }
        int point = over_scene.has[at].point;
        if (point && !over_scene.has[at].select) {
            PointPiece p[POINT_SPARKS + 8];
            for (int i = 0, count = point_pieces(p, &POINT_AT[0], point, (int)(now - in_at)); i < count; i++)
                PIECE(p[i].cell, p[i].x - CELL_2[p[i].cell].w / 2 * p[i].z, p[i].y - CELL_2[p[i].cell].h / 2 * p[i].z, p[i].z, a * p[i].a);
        }
        if (ask) {   /* (the whole picture goes dark, beside the 16 : 9 too) */
            ovl_image_tint(over_scene.px[at], (unsigned)over_scene.w[at], (unsigned)over_scene.h[at], version, (float)(int)((CELL_2[NEW_DARK].x + 2) * k), (float)(int)((CELL_2[NEW_DARK].y + 2) * k),
                           2, 2, 0, 0, w, h, OVL_RGBA(255, 255, 255, (unsigned)(170 * a)), 1);
            PIECE(NEW_WINDOW, CELL_2[NEW_WINDOW].sx, CELL_2[NEW_WINDOW].sy, 1, a);
            PIECE(NEW_CLOCK, CELL_2[NEW_CLOCK].sx, CELL_2[NEW_CLOCK].sy, 1, a);
        }
        #undef PIECE
        return 1;
    }
    #define PIECE(i, to_x, to_y, z, alpha) ovl_image_tint(over_scene.px[at], (unsigned)over_scene.w[at], (unsigned)over_scene.h[at], version, (float)(int)(CELL[i].x * k), (float)(int)(CELL[i].y * k), \
        ceilf(CELL[i].w * k), ceilf(CELL[i].h * k), x0 + (to_x) * s, y0 + (to_y) * s, ceilf(CELL[i].w * k) / k * s * (z), ceilf(CELL[i].h * k) / k * s * (z), \
        OVL_RGBA(255, 255, 255, (unsigned)(255 * (alpha) + 0.5f)), 1)
    for (int i = 0; i < CELL_CROSS; i++) PIECE(i, CELL[i].sx, CELL[i].sy, 1, a);
    for (int i = 0; i < SET_MARKS; i++) {
        if (!mark[i].kind) continue;
        int cell = mark[i].kind == SET_MARK_CHECK ? CELL_CHECK : CELL_CROSS;
        ULONGLONG age = now > since[i] ? now - since[i] : 0;
        float z = age < 130 ? 1 + 0.4f * (1 - (float)age / 130) : 1;   /* (it comes down on the tile) */
        float b = mark[i].open ? 0.75f + 0.25f * cosf(6.2831853f * (float)(age % 1000) / 1000) : 1;
        PIECE(cell, mark[i].x - CELL[cell].w / 2 * z, mark[i].y - CELL[cell].h / 2 * z, z, a * b);
    }
    #undef PIECE
    return 1;
}

int set_page_draw(const SetPage *n, int cursor, int coin, float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, x0, y0;
    if (s < 0.1f) return 0;
    x0 = floorf((w - 1920 * s) / 2); y0 = floorf((h - 1080 * s) / 2);
    AcquireSRWLockExclusive(&page_lock);
    book.want = *n;
    book.w = (int)(1920 * (s < 1 ? s : 1) + 0.5f); book.h = (int)(1080 * (s < 1 ? s : 1) + 0.5f);
    page_wake();
    int state = book.state, at = book.used = book.front, other = book.kind != n->kind;
    const u8 *px = at >= 0 ? book.px[at] : NULL;
    unsigned version = PAGE_VERSION + (book.version & 0xFFFFF), pw = (unsigned)book.pw, ph = (unsigned)book.ph;
    float k = book.k;
    ReleaseSRWLockExclusive(&page_lock);
    if (state < 0) return 0;
    ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, 255));
    if (!px) return -1;
    #define PART(sx, sy, sw, sh, x, y, how, color) ovl_image_tint(px, pw, ph, version, sx, sy, sw, sh, x0 + (x) * s, y0 + (y) * s, (sw) / k * s, (sh) / k * s, color, how)
    PART(0, 0, 1920 * k, 1080 * k, 0, 0, 1, 0xFFFFFFFFu);
    if (cursor < 0 || other) return 1;
    float x, y, size = 1, frame = 1, from = 0, top = floorf(1080 * k + 0.5f) + 2;
    if (n->kind == SET_PAGE_STAGES) {
        if (cursor < RS_STAGES) { x = tile_at_x(cursor); y = tile_at_y(cursor); size = TILE_ZOOM; }
        else { x = 299; y = -440; frame = 0; }
    } else if (cursor < SET_PAGE_BAR) { page_fighter_at(cursor, n->count, &x, &y); size = 0.38f; }
    else { x = cursor == SET_PAGE_BAR ? -440 : 440; y = 130; frame = 0; }
    float blink = 0.5f - 0.5f * cosf(6.2831853f * (float)(GetTickCount64() % 667) / 667);   /* (the light's 40 frames) */
    for (int i = 0; i < SPRITES; from += SPRITE_SIZE[i][0], i++) {
        float sw = SPRITE_SIZE[i][0], sh = SPRITE_SIZE[i][1], z = i <= SPRITE_LIGHT ? size : 1, px_x = 960 + x, px_y = 540 - y;
        if (i <= SPRITE_LIGHT ? !frame : i == (coin ? SPRITE_HAND : SPRITE_COIN)) continue;
        if (i > SPRITE_LIGHT) { px_x += frame ? 95 * (size < 0.5f ? 0.3f : 1) : 330; px_y += frame ? 40 * (size < 0.5f ? 0.5f : 1) : 20; }
        unsigned a = i == SPRITE_LIGHT ? (unsigned)(blink * 128) : 255;
        ovl_image_tint(px, pw, ph, version, from * k, top, sw * k, sh * k, x0 + (px_x - sw * z / 2) * s, y0 + (px_y - sh * z / 2) * s, sw * z * s, sh * z * s, OVL_RGBA(255, 255, 255, a), 1);
    }
    #undef PART
    return 1;
}
