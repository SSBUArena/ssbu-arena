/* The Ranked fighter select's bottom is one picture made for it (gpu_set_bottom.h): the game's card for a player, wide, with the
 * fighter and the tag's button on it, and on its slate part Arena's own three rows (Elo, Peak, Mastery Points: online_mastery.c).
 *
 * In the game (13.0.5, read off the binary and its files, ui/layout/menu/chara_select_base; the addresses in the code are 13.0.4's):
 *   chara_select_base_lct_panel = a player's card. The first player's is about (491, 886) of 1920 x 1080 when that player is alone, and is
 *                  moved and faded by the layout around it
 *   chara_select_base_btn0_12 = the button with the tag on it, a part of the card
 *   ..._window_color_m_1p .. _4p, _cp, _fp = the card's ground in the players' colours: six pictures of 568 x 376 in the archive's own
 *                  textures (timg/__Combined.bntx), BC7. Ranked has one player, on a card without its ground here: none of them is seen
 *   set_parts_score_0 .. _2 = the rows of numbers beside the card, 784 x 112 each. They stay the game's, with what online_mastery.c puts
 *                  on them; only a pane of ours around each makes it smaller, for the place that is left beside the wide card
 *   a fighter select's view: + 0x250..0x258 its panels, [first + 8]: + 0x200 the fighter shown, + 0x210 the costume
 *
 * So where the select is built for Ranked (hle_set_layout.c hears of it) it, the card and the button get files of ours, made from the
 * player's own: what is on the card is put under a pane of scale 0 (its animations set places, scales and alphas themselves), six panes
 * with those six pictures are the first on it, and the tag's button, its list and the costumes' window are where the picture has them.
 * The pictures' texels are written over in the game's memory. The renderer sees that as with any texture the game writes: its heap's pages
 * are watched (nvn_gl.c nvn_front_tex_changed, nvn_vk_draw.c vt_get2), and what was there comes back before another select is built. All of it
 * stays the game's own menu: the hand, the lists, the dialogs and the fades are over it.
 *
 * That memory is the select's: once it is closed the game may give it back, or to something else, or keep the archive for the next one. So
 * no place in it is kept beyond the select (set_bottom_over): the next one's archive is found from its own file, and the game's
 * pictures are put into that, where it has ours. And as a select may go away without its end, a frame looks whether the pictures are still
 * the ones put there, by reads that fail and do not fault, before anything is written. Nothing is written in a fight.
 *
 * Where anything is not as it is known here (the file, the textures, no picture in time), the select stays the game's. Only the select
 * before a search: every other mode has the game's own. Nothing without ranked_sets_on() and a lobby that plays sets.
 *
 * Log: "[set bottom] ..." */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os_port.h"
#include "gpu_set.h"
#include "hle_set_bottom.h"
#include "hle_set_layout.h"
#include "net_set.h"

#define SELECT_MODE   GA(0x71053040f0ull)   /* which fighter select (hle_set_keep.c) */
#define SELECT_SOLO   0x07010101u
#define RANDOM_ID     0x0fd5f7fa78ull       /* "ui_chara_random" */
#define ID_OF(chara)  ((chara) & 0xffffffffffull)

enum { FIRST_MS = 1500, PICK_MS = 2000 };   /* how long a select may wait for its first picture; how long the costumes stay */
enum { TILES = SET_BOTTOM_TILES };

int nnhid_native_gc0(void);                 /* nnhid.c: the controller this player uses is a GameCube one, and the game's */
int game_fight_on(void);
int set_fighter_number_of(u64 chara);

static int broken;                          /* something was not as it is known here: the game's own from then on */
static int patched;                         /* the card built last is ours */

static void give_up(const char *why) {
    if (!broken) os_log("[set bottom] NOT shown, the game's own from now on: %s\n", why);
    broken = 1;
}
static int here(void) { return !broken && net_sets_on() && ld32(SELECT_MODE) == SELECT_SOLO && !game_fight_on(); }

/* ---- the textures ---- */
static const char *const PLAYER[TILES] = {"1p", "2p", "3p", "4p", "cp", "fp"};
#define PICTURE_NAME "chara_select_base_lct_panel_window_color_m_"
static u64 archive, combined, texels[TILES];   /* the archive in the game's memory, its textures, and where the six are. 0: no select is up */
static u8 *mine[TILES], *theirs[TILES];     /* what we put there last, and what was there: the file's, the same in every copy of it */
static unsigned have[TILES];
static int kept;                            /* theirs is known */

static u32 at32(const u8 *b) { u32 v; memcpy(&v, b, 4); return v; }
static u64 at64(const u8 *b) { u64 v; memcpy(&v, b, 8); return v; }
static u32 at16(const u8 *b) { return b[0] | (u32)b[1] << 8; }
static void set16(u8 *b, u32 v) { b[0] = (u8)v; b[1] = (u8)(v >> 8); }
static void set32(u8 *b, u32 v) { memcpy(b, &v, 4); }
static void setf(u8 *b, float v) { memcpy(b, &v, 4); }

/* A place in the textures' file: an offset, or, once the game has loaded them, an address. 0: none with `room` bytes */
static u64 inside(u64 base, u64 size, u64 v, u64 room) {
    if (v >= base && v < base + size) v -= base;
    return v && v < size && room <= size - v ? v : 0;
}
static int find_texels(u64 base, u64 size, u64 to[TILES]) {
    const u8 *b = P(u8, base);
    int found = 0;
    if (size < 0x40 || memcmp(b, "BNTX", 4) || memcmp(b + 0x20, "NX  ", 4)) return 0;
    u32 count = at32(b + 0x24);
    u64 table = inside(base, size, at64(b + 0x28), 8ull * count);
    if (!table || count > 4096) return 0;
    for (u32 i = 0; i < count; i++) {
        u64 info = inside(base, size, at64(b + table + 8ull * i), 0xa0);
        if (!info || memcmp(b + info, "BRTI", 4)) return 0;
        u64 name = inside(base, size, at64(b + info + 0x60), 2);
        u32 len = name ? at16(b + name) : 0, own = sizeof PICTURE_NAME - 1;
        if (len != own + 4 || len > size - name - 2 || memcmp(b + name + 2, PICTURE_NAME, own)) continue;
        for (int k = 0; k < TILES; k++) {
            if (memcmp(b + name + 2 + own, PLAYER[k], 2) || memcmp(b + name + 4 + own, "^u", 2)) continue;
            u64 levels = inside(base, size, at64(b + info + 0x70), 8), data = levels ? inside(base, size, at64(b + levels), SET_BOTTOM_TILE) : 0;
            if (!data || at32(b + info + 0x1c) != 0x2006 || at32(b + info + 0x24) != SET_BOTTOM_TILE_W || at32(b + info + 0x28) != SET_BOTTOM_TILE_H ||
                at32(b + info + 0x34) != 4 || at32(b + info + 0x50) != SET_BOTTOM_TILE) return 0;
            to[k] = base + data;
            found |= 1 << k;
        }
    }
    return found == (1 << TILES) - 1;
}
static int copied(u64 a, void *to, SIZE_T n) {   /* (by a read that fails, not faults) */
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), P(u8, a), to, n, &got) && got == n;
}
static int readable(u64 a) { u8 b; return copied(a, &b, 1); }
/* The archive a layout's file is in, back from that: its textures */
static int find_archive(u64 file) {
    u64 found = 0, at = 0, to[TILES];
    for (u64 back = 0x10; back < 64u << 20 && back < file; back += 0x10) {
        at = file - back;
        const u8 *b = P(u8, at);
        if ((file - back) >> 12 != (file - back + 0x10) >> 12 && !readable(file - back)) return 0;
        if (memcmp(b, "SARC", 4)) continue;
        u32 size = at32(b + 8), data = at32(b + 12), count = at16(b + 0x1a);
        if (at16(b + 4) != 0x14 || at16(b + 6) != 0xFEFF || size <= back || memcmp(b + 0x14, "SFAT", 4) || at16(b + 0x18) != 0xc || 0x20 + 16ull * count > back) return 0;
        for (u32 i = 0; i < count; i++) {
            const u8 *n = b + 0x20 + 16ull * i;
            u32 from = at32(n + 8), end = at32(n + 12);
            if (from >= end || data > size || end > size - data || end - from < 0x40 || memcmp(b + data + from, "BNTX", 4)) continue;
            if (find_texels(file - back + data + from, end - from, to)) found = file - back + data + from;
        }
        break;
    }
    if (!found) return 0;
    archive = at;
    combined = found;
    memcpy(texels, to, sizeof texels);
    return 1;
}
/* The pictures are there as we put them: both ends of each */
static int still(void) {
    enum { END = 64 };
    u8 b[END];
    if (!combined || !copied(combined, b, 4) || memcmp(b, "BNTX", 4)) return 0;
    for (int i = 0; i < TILES; i++)
        for (u32 at = 0; at < SET_BOTTOM_TILE; at += SET_BOTTOM_TILE - END) if (!copied(texels[i] + at, b, END) || memcmp(b, mine[i] + at, END)) return 0;
    return 1;
}
static int room_for_them(void) {
    for (int i = 0; i < TILES; i++) {
        if (!mine[i]) mine[i] = calloc(1, SET_BOTTOM_TILE);
        if (!theirs[i]) theirs[i] = malloc(SET_BOTTOM_TILE);
        if (!mine[i] || !theirs[i]) return 0;
    }
    return 1;
}
static void put(int i, const u8 *from) { os_wrote(texels[i], SET_BOTTOM_TILE); memcpy(P(u8, texels[i]), from, SET_BOTTOM_TILE); }
static int is_ours(int i) { return !memcmp(P(u8, texels[i]), mine[i], SET_BOTTOM_TILE); }
/* (another select is built, from that file) The game's own again, if the game has kept the archive with ours */
static void put_back(u64 file) {
    int n = 0;
    if (kept && find_archive(file))
        for (int i = 0; i < TILES; i++) if (memcmp(P(u8, texels[i]), theirs[i], SET_BOTTOM_TILE)) { put(i, theirs[i]); n++; }
    if (n) os_log("[set bottom] %d of the game's pictures put back\n", n);
    set_bottom_over();
}
static void put_ours(void) {                /* what is new */
    unsigned was[TILES];
    memcpy(was, have, sizeof was);
    if (!set_bottom_take((void *const *)mine, have)) return;
    for (int i = 0; i < TILES; i++) if (have[i] != was[i]) put(i, mine[i]);
}
static void put_all(void) {                 /* (a card is built: what is there the first time is the game's) */
    int n = 0;
    for (int i = 0; i < TILES && !kept; i++) memcpy(theirs[i], P(u8, texels[i]), SET_BOTTOM_TILE);
    kept = 1;
    set_bottom_take((void *const *)mine, have);
    for (int i = 0; i < TILES; i++) if (!is_ours(i)) { put(i, mine[i]); n++; }
    if (n) os_log("[set bottom] the card is ours, its pictures at %llx\n", (unsigned long long)combined);
}

/* ---- the layouts' files: sections (kind, size, ..); a pane's: flags +8, name +0xc, place +0x2c, scale +0x44, size +0x4c ---- */
enum { FILE_MAX = 0x10000, PANE = 0x54, PICTURE = 0x88, GROUND = 5 };   /* GROUND: the material of window_l_color_m */
enum { FILES = 3 };
static _Alignas(16) u8 files[FILES][FILE_MAX];                          /* (a layout goes on reading its file) */

/* the screen's 1920 x 1080 from above as places on the card, up */
#define CARD_X(x) ((x) - 491.0f)
#define CARD_Y(y) (886.0f - (y))
enum { TOP = 1080 - 404, PART = 1920 / TILES };
/* NARROW: in a pane of ours, as wide as w says, of 1; SMALL: in one at x, y, w of its size; WIDE: the pane itself so wide; OWN: under a name of
 * ours, so no animation finds it */
enum { AT = 1, SIZED = 2, GONE = 4, NARROW = 8, WIDE = 16, OWN = 32, SMALL = 64 };
typedef struct { const char *pane; int what; float x, y, w, h; } Move;
static const Move CARD[] = {
    {"window_color_entry", GONE}, {"window_color", GONE}, {"mark_m", GONE}, {"mask_root", GONE}, {"dash_pos", GONE}, {"controller", GONE},
    {"local_entry", GONE}, {"window_l_color_l", GONE}, {"set_btn_panel", GONE}, {"set_rep_mark_l", GONE}, {"set_txt_chara_name", GONE},
    {"window_l_line_l", GONE}, {"window_l_line_m", GONE}, {"amiibo_bg", GONE}, {"gekitui", GONE}, {"team", GONE}, {"option_hd", GONE},
    {"pic_clear", GONE}, {"set_part_amiibo_status", GONE}, {"set_parts_load", GONE},
    {"btn_onoff_fp", AT, 228, -48},         /* (the button's own place in it is an animation's: 204, -72) */
    {"subwindow", AT, 432, -4}, {"wnd_bg", NARROW, .w = 0.525f},
    /* Where a hand counts as on the card: outside it none of its buttons is asked (main 13.0.5 0x7101a05018). The card's ends at 944, the
     * tag's button and its list go on to 1161; the pane's width is an animation's (906), its place and its scale are not. */
    {"set_window", AT | WIDE, 110.5f, 0, 1127 / 906.0f},
    {"btn_onoff", OWN},                     /* (the game shows it two seconds late, after its "Joined!": our button would be empty) */
};
/* Arena's rows, on the card's slate part (gpu_set_bottom.h BOTTOM_X2 to BOTTOM_R). Their own places are animations' (match_waiting_1p: 472, and
 * -208, -331, -449 from the screen's middle): the panes of ours are where those come to 575, and -250, -350, -450 */
#define ROW 0.66f
#define ROW_AT(own, at) SMALL, 575 - ROW * 472, (at) - ROW * (own), ROW
static const Move BASE[] = {{"set_parts_score_0", ROW_AT(-208, -250)}, {"set_parts_score_1", ROW_AT(-331, -350)}, {"set_parts_score_2", ROW_AT(-449, -450)}};
static const Move TAG[] = {
    {"hit", SIZED, 0, 0, 446, 64}, {"btn_color_onoff", GONE}, {"cp_level", GONE}, {"disable", GONE}, {"name", AT, 42, -1}, {"set_txt_00", SIZED, 0, 0, 507, 87},
};
#define N(a) a, (int)(sizeof a / sizeof *a)
typedef struct { u8 *b; u32 n, sections; int bad; } Out;

static u8 *add(Out *o, const void *from, u32 size) {
    if (o->bad || size > FILE_MAX - o->n) { o->bad = 1; return NULL; }
    u8 *to = o->b + o->n;
    if (from) memcpy(to, from, size); else memset(to, 0, size);
    o->n += size;
    return to;
}
static void mark(Out *o, const char *kind) {   /* children begin ("pas1"), and end ("pae1") */
    u8 *s = add(o, NULL, 8);
    if (s) { memcpy(s, kind, 4); set32(s + 4, 8); o->sections++; }
}
static int is_pane(const u8 *s) {
    static const char *const KIND[] = {"pan1", "pic1", "txt1", "wnd1", "bnd1", "prt1"};
    for (int i = 0; i < 6; i++) if (!memcmp(s, KIND[i], 4)) return at32(s + 4) >= PANE;
    return 0;
}
static void own_name(u8 *name) { memset(name, 0, 24); memcpy(name, "ranked_shown", 12); }
static void around(Out *o, int i, const Move *m) {   /* a pane of the scale it says; GONE: 0, what is in it is not seen, whatever shows it */
    const int none = m->what & GONE, small = m->what & SMALL;
    char name[24];
    u8 *s = add(o, NULL, PANE);
    if (!s) return;
    snprintf(name, sizeof name, none ? "ranked_none_%d" : "ranked_less_%d", i);
    memcpy(s, "pan1", 4); set32(s + 4, PANE);
    s[8] = 1; s[10] = 255;
    memcpy(s + 0xc, name, strlen(name));
    if (small) { setf(s + 0x2c, m->x); setf(s + 0x30, m->y); }
    setf(s + 0x44, none ? 0 : m->w); setf(s + 0x48, none ? 0 : small ? m->w : 1);
    setf(s + 0x4c, 30); setf(s + 0x50, 40);
    o->sections++;
}
static void names(Out *o, const u8 *s, u32 size) {      /* "txl1" with the five others of the six pictures */
    u32 count = at16(s + 8), room = size - 12, more = TILES - 1, len = sizeof PICTURE_NAME - 1 + 5;
    u32 whole = (12 + room + more * (4 + len) + 3) & ~3u;
    u8 *to = add(o, NULL, whole);
    if (!to) return;
    memcpy(to, s, 12);
    set32(to + 4, whole); set16(to + 8, count + more);
    for (u32 i = 0; i < count; i++) set32(to + 12 + 4 * i, at32(s + 12 + 4 * i) + 4 * more);
    memcpy(to + 12 + 4 * (count + more), s + 12 + 4 * count, room - 4 * count);
    for (u32 i = 0; i < more; i++) {
        u32 at = 4 * more + room + i * len;
        set32(to + 12 + 4 * (count + i), at);
        snprintf((char *)to + 12 + at, len, "%s%s^u", PICTURE_NAME, PLAYER[i + 1]);
    }
    o->sections++;
}
static void materials(Out *o, const u8 *s, u32 size, u32 first, u32 pictures) {   /* "mat1" with one for each: the ground's, under other names */
    u32 count = at16(s + 8), from = at32(s + 12 + 4 * GROUND), one = at32(s + 12 + 4 * (GROUND + 1)) - from, whole = size + TILES * (4 + one);
    u8 *to = add(o, NULL, whole);
    if (!to) return;
    memcpy(to, s, 12);
    set32(to + 4, whole); set16(to + 8, count + TILES);
    for (u32 i = 0; i < count; i++) set32(to + 12 + 4 * i, at32(s + 12 + 4 * i) + 4 * TILES);
    memcpy(to + 12 + 4 * (count + TILES), s + 12 + 4 * count, size - 12 - 4 * count);
    for (u32 i = 0; i < TILES; i++) {
        u32 at = size + 4 * TILES + i * one;
        u8 *m = to + at;
        set32(to + 12 + 4 * (count + i), at);
        memcpy(m, s + from, one);
        memset(m, 0, 28);
        snprintf((char *)m, 28, "ranked_bottom_%u", i);
        memset(m + 0x24, 0, 3); memset(m + 0x28, 0xFF, 4);       /* (black to white, whatever the ground's are) */
        set16(m + 0x2c, i ? pictures + i - 1 : first);
    }
    o->sections++;
}
static void pictures(Out *o, u32 material) {
    for (int i = 0; i < TILES; i++) {
        u8 *s = add(o, NULL, PICTURE);
        char name[24];
        if (!s) return;
        snprintf(name, sizeof name, "ranked_bottom_%d", i);
        memcpy(s, "pic1", 4); set32(s + 4, PICTURE);
        s[8] = 1; s[10] = 255;
        memcpy(s + 0xc, name, strlen(name));
        setf(s + 0x2c, CARD_X(i * PART + PART / 2.0f)); setf(s + 0x30, CARD_Y((TOP + 1080) / 2.0f));
        setf(s + 0x44, 1); setf(s + 0x48, 1);
        setf(s + 0x4c, PART); setf(s + 0x50, 1080 - TOP);
        memset(s + 0x54, 0xFF, 16);
        set16(s + 0x64, material + (u32)i); s[0x66] = 1;
        for (int k = 0; k < 4; k++) {                            /* left above, right above, left below, right below: it lies on its side */
            setf(s + 0x68 + 8 * k, (float)(SET_BOTTOM_EDGE + (k > 1 ? 1080 - TOP : 0)) / SET_BOTTOM_TILE_W);
            setf(s + 0x6c + 8 * k, (float)(SET_BOTTOM_EDGE + (k & 1 ? PART : 0)) / SET_BOTTOM_TILE_H);
        }
        o->sections++;
    }
}
/* 1: it is a file as they are, and its layout has that name */
static int layout_is(const u8 *f, const char *name) {
    if (memcmp(f, "FLYT", 4) || at16(f + 6) < 0x14 || at32(f + 0xc) > FILE_MAX || at32(f + 0xc) < at16(f + 6) + 0x20u) return 0;
    const u8 *s = f + at16(f + 6);
    u32 size = at32(s + 4), len = (u32)strlen(name) + 1;
    return !memcmp(s, "lyt1", 4) && size <= at32(f + 0xc) - at16(f + 6) && size >= 0x1c + len && !memcmp(s + 0x1c, name, len);
}
/* The file f again with those moves, and on the card (card 1) the six pictures. How many bytes; 0: it is not as it is known here */
static u32 made(const u8 *f, u8 *to, const Move *move, int moves, int card) {
    enum { DEEP = 32 };
    Out o = {to};
    int depth = 0, shut[DEEP] = {0}, open = -1, seen = 0, panel = 0, put = 0;
    u32 end = at32(f + 0xc), first = at16(f + 6), count = at16(f + 0x10), at = first, first_picture = 0, own_names = 0, own_materials = 0;
    add(&o, f, first);
    for (u32 i = 0; i < count && !o.bad; i++) {
        const u8 *s = f + at;
        if (at + 8 > end || at32(s + 4) < 8 || at32(s + 4) > end - at) return 0;
        u32 size = at32(s + 4);
        int begins = !memcmp(s, "pas1", 4), notes = !memcmp(s, "usd1", 4);
        if (open >= 0 && !begins && !notes) { mark(&o, "pae1"); open = -1; }   /* (one in a pane of ours, without children, is over) */
        if (card && !memcmp(s, "txl1", 4)) {
            own_names = at16(s + 8);
            if (size < 12 + 4 * own_names) return 0;
            names(&o, s, size);
        } else if (card && !memcmp(s, "mat1", 4)) {
            own_materials = size >= 12 ? at16(s + 8) : 0;
            if (own_materials < GROUND + 2 || size < 12 + 4 * own_materials) return 0;
            u32 from = at32(s + 12 + 4 * GROUND), next = at32(s + 12 + 4 * (GROUND + 1));
            if (next > size || from > next || next - from < 0x30 || (s[from + 28] & 3) != 1 || memcmp(s + from, "window_l_color_m", 17)) return 0;
            first_picture = at16(s + from + 0x2c);
            if (!own_names || first_picture >= own_names) return 0;
            materials(&o, s, size, first_picture, own_names);
        } else if (is_pane(s)) {
            char name[25] = {0};
            int hit = -1;
            memcpy(name, s + 0xc, 24);
            for (int k = 0; k < moves; k++) if (!strcmp(move[k].pane, name)) hit = k;
            panel = card && !strcmp(name, "panel");
            if (hit >= 0 && move[hit].what & (GONE | NARROW | SMALL)) { around(&o, seen, &move[hit]); mark(&o, "pas1"); open = 0; }
            u8 *p = add(&o, s, size);
            o.sections++;
            if (hit >= 0) seen++;
            if (p && hit >= 0 && move[hit].what & AT) { setf(p + 0x2c, move[hit].x); setf(p + 0x30, move[hit].y); }
            if (p && hit >= 0 && move[hit].what & WIDE) setf(p + 0x44, move[hit].w);
            if (p && hit >= 0 && move[hit].what & OWN) { own_name(p + 0xc); }
            if (p && hit >= 0 && move[hit].what & SIZED) { setf(p + 0x4c, move[hit].w); setf(p + 0x50, move[hit].h); }
        } else {
            u8 *p = add(&o, s, size);
            o.sections++;
            if (p && !memcmp(s, "grp1", 4)) {          /* (a group ends with its panes' names) */
                for (int k = 0; k < moves; k++) if (move[k].what & OWN)
                    for (u32 e = size; e >= 24 + 8 + 24; e -= 24) if (!strncmp((const char *)p + e - 24, move[k].pane, 24)) own_name(p + e - 24);
            }
            if (begins) {
                if (depth >= DEEP) return 0;
                shut[depth++] = open >= 0;
                open = -1;
                if (panel && own_materials) { pictures(&o, own_materials); put = 1; }
                panel = 0;
            } else if (!memcmp(s, "pae1", 4)) {
                if (!depth) return 0;
                if (shut[--depth]) mark(&o, "pae1");
            }
        }
        at += size;
    }
    if (o.bad || depth || at != end || seen != moves || put != card) return 0;
    set32(to + 0xc, o.n); set16(to + 0x10, o.sections);
    return o.n;
}
static int file_of(const u8 *f, u8 *keep, const Move *move, int moves, int card) {
    u8 *to = calloc(1, FILE_MAX);
    u32 size = to ? made(f, to, move, moves, card) : 0;
    if (size && memcmp(keep, to, FILE_MAX)) memcpy(keep, to, FILE_MAX);   /* (the same every time, and others may be reading it) */
    free(to);
    return size != 0;
}
static u64 file_named(const char *name) {  /* a layout in that archive */
    const u8 *b = P(u8, archive);
    u32 size = at32(b + 8), data = at32(b + 12), count = at16(b + 0x1a);
    for (u32 i = 0; i < count; i++) {
        u32 from = at32(b + 0x28 + 16ull * i), end = at32(b + 0x2c + 16ull * i);
        if (from < end && end <= size - data && end - from > 0x40 && at32(b + data + from + 0xc) <= end - from && layout_is(b + data + from, name)) return archive + data + from;
    }
    return 0;
}

/* ---- the select ---- */
static SetBottom now;                       /* what is shown */
static u64 base_layout, tag_light;          /* the select's own layout, and the light of the tag's button in it */
static u64 shown_chara;
static int shown_colour;
static ULONGLONG picked;                    /* when the costume was changed */

/* (the first layout built once the lobby plays sets, long before the select's) the first picture is made ready */
static void ready(void) {
    static int asked;
    if (asked || broken || !net_sets_on()) return;
    asked = 1;
    now = (SetBottom){.number = SET_NO_FIGHTER};
    set_bottom_show(&now);
}
/* A select is closed, or another one is built: nothing of its memory is known from here on */
void set_bottom_over(void) {
    patched = 0;
    archive = combined = base_layout = tag_light = 0;
    memset(texels, 0, sizeof texels);
}
static int up(void) {
    if (!patched || !here()) return 0;
    if (still()) return 1;
    os_log("[set bottom] the card's pictures are gone: left alone\n");
    set_bottom_over();
    return 0;
}

static int picture_there(void) {            /* (the select is being loaded: a moment more is not seen) */
    ULONGLONG start = GetTickCount64();
    while (!set_bottom_there() && GetTickCount64() - start < FIRST_MS) { set_bottom_show(&now); Sleep(4); }
    return set_bottom_there() == 1;
}
/* The select's own layout comes first, and with it its parts are built: all three files are made then, or none */
u64 set_bottom_file(u64 file) {
    static const struct { const char *name; const Move *move; int moves; } CHANGED[] = {
        {"chara_select_base", N(BASE)}, {"chara_select_base_lct_panel", N(CARD)}, {"chara_select_base_btn0_12", N(TAG)}};
    if (!file) return 0;
    ready();
    const u8 *f = P(u8, file);
    int which = 0;
    while (which < FILES && !layout_is(f, CHANGED[which].name)) which++;
    if (which == FILES) return 0;
    if (which) return patched ? H2G(files[which]) : 0;
    set_bottom_over();
    if (!here()) { if (kept && !game_fight_on()) put_back(file); return 0; }
    if (!find_archive(file)) { give_up("the card's pictures were not found"); return 0; }
    for (int i = 0; i < FILES; i++) {
        u64 own = file_named(CHANGED[i].name);
        if (!own || !file_of(P(u8, own), files[i], CHANGED[i].move, CHANGED[i].moves, i == 1)) { give_up("its layouts are not as they are known"); put_back(file); return 0; }
    }
    if (!room_for_them()) { give_up("no memory"); put_back(file); return 0; }
    if (!picture_there()) {
        if (set_bottom_there() < 0) give_up("it can't be drawn");
        else os_log("[set bottom] not drawn in time: the game's own this time\n");
        put_back(file);
        return 0;
    }
    put_all();
    patched = 1;
    return H2G(files[0]);
}
void set_bottom_built(u64 layout, u64 file) {
    if (!patched || !file || !layout_is(P(u8, file), "chara_select_base")) return;
    base_layout = layout;
    tag_light = 0;
    shown_chara = 0;
}

HLE_WRAP(7101833020) {   /* (13.0.5: main+0x1832fe0) a fighter select's end, whichever */
    set_bottom_over();
    f_7101833020_orig(c);
}

void set_bottom_frame(u64 view) {
    if (!up()) return;
    u64 first = view ? ld64(view + 0x250) : 0, panel = first && first < ld64(view + 0x258) ? ld64(first + 8) : 0;
    if (panel) {
        u64 chara = ld64(panel + 0x200);
        int colour = ld8(panel + 0x210) & 7, number = set_fighter_number_of(chara);
        if (ID_OF(chara) == RANDOM_ID) number = SET_RANDOM_FIGHTER;
        else if (number < 0) number = SET_NO_FIGHTER;
        if (number < 0) colour = 0;
        if (chara != shown_chara) picked = 0;
        else if (colour != shown_colour && number >= 0) picked = GetTickCount64();
        if (chara != shown_chara) {
            static int said;
            if (said < 40) { said++; os_log("[set bottom] fighter %016llx: %d, costume %d\n", (unsigned long long)chara, number, colour); }
        }
        shown_chara = chara; shown_colour = colour;
        now.number = number; now.colour = colour;
    }
    if (picked && GetTickCount64() - picked > PICK_MS) picked = 0;
    now.pick = picked != 0;
    if (!tag_light && base_layout) {
        tag_light = set_layout_pane(base_layout, (const char *const[]){"set_panel_1p", "set_btn_name", "btn_select"}, 3);
        u64 own = set_layout_pane(base_layout, &(const char *const){"set_panel_1p"}, 1);
        float x = 960, y = 540;
        for (u64 p = own; p; p = ld64(p + 0x18)) { x += *P(float, p + 0x30); y -= *P(float, p + 0x34); }   /* (it is in panes with a place of their own) */
        if (own) os_log("[set bottom] the card is at %g, %g\n", x, y);   /* (491, 886) */
        if (!tag_light) { base_layout = 0; os_log("[set bottom] the tag's light was not found: it stays dark\n"); }
    }
    now.lit = tag_light && ld8(tag_light + 0x59) > 127;
    now.gc = nnhid_native_gc0() != 0;
    set_bottom_show(&now);
    put_ours();
}
