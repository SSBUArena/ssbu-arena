/* The stage select laid out for a Ranked set (hle_set_select.c shows it): the preview in the upper half, the set's
 * stages below it, the five starters over the counterpick, the back button and the two buttons on the preview gone.
 *
 * The places are in the game's layouts (ui/layout/menu/stage_select/stage_select/layout.arc), and the scene's code asks
 * the layout for them: where a tile can be pointed at is its pane "hit", added up over its parents (main 13.0.5
 * + 0x1b2b8cc). So the panes are changed where a layout is built from its file, before anything has read them:
 * nn::ui2d::Layout's build (LAYOUT_BUILD: layout, device, resources, the file "FLYT") gets the player's own file with the
 * numbers below written over its own, and the file is as it was again when the build returns. Animations that set a place
 * themselves are left alone: what they move is moved by its parent, or once a frame (set_layout_frame).
 *
 * The tiles' small picture (stage_1, 108 x 90) is too coarse at this size. The scene loads the preview's (stage_2,
 * 512 x 256) for every tile anyway: it goes on the tile as soon as it is there. A stage's picture is laid on its pane one
 * texel for one unit, about the middle, whatever the pane's corners say (its material projects it): the pane's size says how
 * much of it is seen, and the pane's scale how large.
 *
 * The names on the tiles use the panes of the random stages' switch ("On" the name, "Off" a note), whose turn it is the tab at
 * the right. A text too wide for its place is made smaller. (A tile's "All" can't be had: the scene's animations write its
 * alpha in every frame.) The players, the button and the crosses are not in the scene: they are drawn over it (gpu_set.h
 * SetBoard).
 *
 * One more layout is not the stage select's: the waiting stage's (info_waiting), with its plates taken out for Ranked
 * (hle_set_room.c, set_layout_room), by a scale of 0 too, which hides what is under a pane whatever shows it.
 *
 * Both hooks go in with the others of a set as the game starts (os_port.c), and only with ranked_sets_on().
 *
 * Log: "[set layout] <layout>: N panes placed", "[set layout] large pictures on the tiles", or once why there are none. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu_set.h"
#include "hle_set_layout.h"
#include "hle_set_bottom.h"
#include "ranked_set.h"

#define LAYOUT_BUILD  GA(0x7100049ee0ull)   /* (layout, device, resources, file, ..) */
#define SELECT_INIT   GA(0x7101b2a1f0ull)   /* the stage select's own set-up: (screen, the stages: a vector of their ids, ..) */
#define STAGE_PICTURE GA(0x710323eef0ull)   /* (pictures, ui_stage id, kind) -> a texture's handle */
#define TEXT_SET      GA(0x71037a1cc0ull)   /* (a text pane, UTF-16, -1, 0) */
#define NO_PICTURE    GA(0x710532e4a8ull)   /* the handle for one that is not loaded */
#define PICTURE_SET   GA(0x71037785d0ull)   /* (a pane's handle, a texture's handle) */
#define PICTURE_MAKE  GA(0x71037a2f60ull)   /* (a texture): a step from its file to one that can be drawn, on the game's workers; nothing once it is */
#define PICTURE_LARGE 0xe               /* stage_2 */

/* ---- the places: 1920 x 1080 about the middle, y up ---- */
#define TILE_W 328
#define TILE_H 184
#define GAP 18
#define TILE_ZOOM 1.05f   /* the tile the hand is on: the scene's script makes it 1.3 times as large, over its neighbours here */
#define PANEL_Y -285
#define PANEL_W 1752
#define PANEL_H 472
#define PANEL_TOP (PANEL_Y + PANEL_H / 2)
#define CARD_Y 225
#define SEEN_W (TILE_W - 4.0f)   /* the picture on a tile */
#define SEEN_H (TILE_H - 4.0f)
#define SMALL (SEEN_W / 108)     /* the scale at which the picture covers that: by its width, or by its height */
#define LARGE (SEEN_H / 256)
#define NAME_H 32
#define ROW_1 -195
#define ROW_2 (ROW_1 - TILE_H - GAP)
/* the preview's card in its own units (the game shows it at 0.9): 656 x 520 there, here 978 x 544 */
#define CARD_W 978
#define CARD_H 544
#define WIDER (CARD_W / 656.0f)
#define TAB_X 612
#define TURN_X 34       /* the turn on its tab, and the icon beside it (the preview is over the tab's left end) */
#define TURN_ICON -142

enum { AT_X = 1, AT_Y = 2, AT = 3, SIZED = 4, SCALE = 8, HIDE = 16, MIDDLE = 32 };   /* MIDDLE: a text, in the middle of its pane */
typedef struct { const char *pane; int what; float x, y, w, h, sx, sy; } Place;
typedef struct { const char *layout; const Place *place; int n; } Change;

static const Place SCREEN[] = {
    {"set_parts_btn_back", HIDE}, {"header_tips", HIDE}, {"arrows", HIDE}, {"set_parts_btn_make", HIDE}, {"set_parts_rule", HIDE},
    {"preview_stage", AT, 0, CARD_Y + 41},   /* (the card's own y is an animation's, -41) */
    {"set_preview_st_00", AT_X, 0},
    {"bg_mode_base_color", AT | SIZED, 20, PANEL_Y, PANEL_W + 70, PANEL_H + 20},
    {"black_base_com", AT | SIZED, 0, PANEL_Y, PANEL_W, PANEL_H},
    {"black_base_def", AT | SIZED, 0, PANEL_Y, PANEL_W, PANEL_H},
    {"mask_00", AT | SIZED, 0, PANEL_Y, PANEL_W, PANEL_H},
    {"set_bg_normal_rect", AT | SIZED, 0, PANEL_Y, PANEL_W, PANEL_H},
    {"bg_mask_t", AT | SIZED, 0, PANEL_TOP, PANEL_W, 80},
    {"tab", AT, TAB_X - 316, PANEL_TOP - 452},
};
static const Place TILE[] = {
    {"hit", SIZED, 0, 0, TILE_W, TILE_H},
    {"cur_rect", SIZED, 0, 0, TILE_W + 58, TILE_H + 58},
    {"bg_base", SIZED, 0, 0, TILE_W, TILE_H},
    {"set_rep_stage", SIZED | SCALE, 0, 0, SEEN_W / SMALL, SEEN_H / SMALL, SMALL, SMALL},
    {"txt_off", AT | SIZED, 0, SEEN_H / 2 - 22, SEEN_W, 96},
    {"txt_on", AT | SIZED, 0, (NAME_H - SEEN_H) / 2, SEEN_W, 96},
    {"crs_p_color", SIZED, 0, 0, TILE_W + 18, TILE_H + 16},
    {"crs_h_light", SIZED, 0, 0, TILE_W + 18, TILE_H + 16},
    {"crs_black", SIZED, 0, 0, TILE_W + 26, TILE_H + 24},
    {"crs_line", SIZED, 0, 0, TILE_W + 20, TILE_H + 18},
};
static const Place CARD[] = {
    {"mask_00", SIZED, 0, 0, CARD_W, CARD_H},
    {"frame_00", SIZED, 0, 0, CARD_W, CARD_H},
    {"base_00", SCALE, .sx = WIDER, .sy = CARD_H / 520.0f},
    {"view_anim_change_type", AT, 0, -37},
    {"rep_stage", SCALE, .sx = 2.12f, .sy = 2.12f},
    {"hight_light_decide", SCALE, .sx = WIDER, .sy = 1},
    {"csr_preview_00", SIZED, 0, 0, 700 * WIDER, 580 * CARD_H / 520.0f},
    {"csr_preview_01", SCALE, .sx = WIDER, .sy = CARD_H / 520.0f},
    {"un_select_cover", SCALE, .sx = WIDER, .sy = CARD_H / 520.0f},
    {"sdw_00", SCALE, .sx = WIDER, .sy = 1},
    {"bg_stage_name_00", SCALE, .sx = WIDER, .sy = 1},
    {"pic_01", AT_X | SCALE, -303 + 90 / WIDER, .sx = 1 / WIDER, .sy = 1},   /* (in the bar: as wide as it was, at the bar's left end) */
    {"set_rep_st_mark", AT_X, -(CARD_W - 656) / 2 + 12},
    {"btns", HIDE}, {"view_random_stage", HIDE},
};
static const Place TAB[] = {
    {"set_txt_normal", AT_X | SIZED, TURN_X, 0, 230, 70},
    {"icon_normal", AT_X, TURN_ICON},
};
/* The second look (gpu_set_board.h): what is another way there. The preview is smaller, between the cards: 762 x 424, its middle
 * at 960, 291; its name is in its middle, and the step's header is the board's */
#define CARD_2 0.828f
static const Place SCREEN_2[] = {{"preview_stage", AT | SCALE, 0, 246 + 41 * CARD_2, .sx = CARD_2, .sy = CARD_2}};
#define NAME_X -18.0f     /* (an animation puts it back at 25: set_layout_frame) */
static const Place CARD_2ND[] = {
    {"set_txt_st_name", AT | SIZED | MIDDLE, NAME_X, 0, 700, 82},
    {"bg_stage_name_00", AT | SCALE, 0, -175.5f, .sx = WIDER, .sy = 1.086f},   /* (down to the frame: the scene showed through under it) */
    {"nul_mark", AT_Y, 0, -176}, {"size_stage_name", AT_Y, 0, -173},
    {"csr_preview", HIDE},   /* (its light filled the gaps to the cards and the headers; whose turn it is lights a card) */
};
static const Place TILE_2[] = {{"txt_off", AT | SIZED, 0, -44, SEEN_W, 96}};
#define GONE HIDE | SCALE, .sx = 0, .sy = 0
static const Place ROOM[] = {{"players", GONE}, {"info_progress", GONE}, {"info_timer", GONE}, {"info_shoot", GONE}};
#undef GONE
#define N(a) a, (int)(sizeof a / sizeof *a)
static const Change CHANGES[] = {
    {"stage_select", N(SCREEN)}, {"melee_com_btn0_00", N(TILE)}, {"p2_melee_com_btn0_preview_stage", N(CARD)},
    {"p2_stage_select_btn3_00", N(TAB)}, {"info_waiting", N(ROOM)},
};
#define ROOM_AT (sizeof CHANGES / sizeof *CHANGES - 1)
static const struct { const Place *place; int n; } SECOND[sizeof CHANGES / sizeof *CHANGES] = {{N(SCREEN_2)}, {N(TILE_2)}, {N(CARD_2ND)}};
#undef N

static volatile int on, room;   /* room: the waiting stage that was set up last is to have no plates */
static u64 screen_layout, stages[SET_LAYOUT_TILES], pictures;   /* the layout built last, its tiles' stages, the screen's pictures */
static int stage_count, large;   /* large: bits, the tiles that have the large picture */

/* the starters above, the others below, about the middle */
static float column(int i) { return (float)(i < RS_STARTERS ? 2 * i - (RS_STARTERS - 1) : 2 * (i - RS_STARTERS) - (RS_STAGES - RS_STARTERS - 1)) * (TILE_W + GAP) / 2; }
static float row(int i) { return i < RS_STARTERS ? ROW_1 : ROW_2; }

int set_layout_tile(int i, float *x, float *y, float *w, float *h) {
    if (i < 0 || i >= SET_LAYOUT_TILES) return 0;
    *x = column(i); *y = row(i); *w = TILE_W; *h = TILE_H;
    return 1;
}

/* ---- the file: sections of a "FLYT" (magic, size, ..; + 0xc the file's size, + 0x10 how many), a pane's: flags +8, name +0xc,
 * place +0x2c, scale +0x44, size +0x4c ---- */
enum { PANE_SIZE = 0x54, FILE_MAX = 0x10000 };
static _Alignas(16) u8 files[sizeof CHANGES / sizeof *CHANGES][FILE_MAX];   /* (a layout goes on reading its file) */

static u32 file32(const u8 *b) { u32 v; memcpy(&v, b, 4); return v; }
static void put(u8 *b, float v) { memcpy(b, &v, 4); }
static void place_pane(u8 *s, const Place *p) {
    if (p->what & AT_X) put(s + 0x2c, p->x);
    if (p->what & AT_Y) put(s + 0x30, p->y);
    if (p->what & SCALE) { put(s + 0x44, p->sx); put(s + 0x48, p->sy); }
    if (p->what & SIZED) { put(s + 0x4c, p->w); put(s + 0x50, p->h); }
    if (p->what & HIDE) s[8] &= 0xFE;
    if (p->what & MIDDLE && !memcmp(s, "txt1", 4) && file32(s + 4) > 0x5e) s[0x5c] = s[0x5d] = 0;
}
static int place_named(u8 *s, const Change *change) {   /* a pane's section: 1 when it is one of ours */
    char name[25] = {0};
    int k, len = 0;
    memcpy(name, s + 0xc, 24);
    if (change == CHANGES && sscanf(name, "set_parts_n_stage_%3d%n", &k, &len) == 1 && !name[len] && k >= 0 && k < SET_LAYOUT_TILES) {
        place_pane(s, &(Place){NULL, AT, column(k), row(k)});
        return 1;
    }
    for (int j = 0; set_page_second() && j < SECOND[change - CHANGES].n; j++)
        if (!strcmp(SECOND[change - CHANGES].place[j].pane, name)) { place_pane(s, &SECOND[change - CHANGES].place[j]); return 1; }
    for (int j = 0; j < change->n; j++) if (!strcmp(change->place[j].pane, name)) { place_pane(s, &change->place[j]); return 1; }
    return 0;
}

/* Our copy of the file, with the numbers written over it; how many panes. NULL: not one of the layouts above */
static u8 *placed_file(const u8 *file, const Change **which, int *panes) {
    if (memcmp(file, "FLYT", 4)) return NULL;
    u32 end = file32(file + 0xc), first = file[6] | file[7] << 8, count = file[0x10] | file[0x11] << 8, at = first;
    const Change *change = NULL;
    if (end > FILE_MAX || at < 0x14 || at > end) return NULL;
    for (u32 i = 0; i < count && at + 8 <= end; i++) {   /* (first: is it one of them) */
        const u8 *s = file + at;
        u32 size = file32(s + 4);
        if (size < 8 || size > end - at) return NULL;
        if (!memcmp(s, "lyt1", 4) && size > 0x1c)
            for (size_t j = 0; j < sizeof CHANGES / sizeof *CHANGES; j++) {
                size_t len = strlen(CHANGES[j].layout) + 1;
                if (len <= size - 0x1c && !memcmp(s + 0x1c, CHANGES[j].layout, len) && (j == ROOM_AT ? room && set_room_quiet() : on)) change = &CHANGES[j];
            }
        at += size;
    }
    if (!change) return NULL;
    u8 *out = calloc(1, FILE_MAX);
    if (!out) return NULL;
    memcpy(out, file, end);
    *panes = 0;
    at = first;
    for (u32 i = 0; i < count && at + 8 <= end; i++) {
        u8 *s = out + at;
        u32 size = file32(s + 4);
        if (size >= PANE_SIZE && s[3] == '1' && (!memcmp(s, "pan", 3) || !memcmp(s, "pic", 3) || !memcmp(s, "txt", 3) ||
                                                 !memcmp(s, "wnd", 3) || !memcmp(s, "bnd", 3) || !memcmp(s, "prt", 3))) *panes += place_named(s, change);
        at += size;
    }
    u8 *keep = files[change - CHANGES];
    if (memcmp(keep, out, FILE_MAX)) memcpy(keep, out, FILE_MAX);   /* (the same every time, and others may be reading it) */
    free(out);
    *which = change;
    return keep;
}

/* ---- the texts: said by hle_set_select.c, put on the panes once a frame ---- */
enum { TURN, NAME, PLATE = NAME + SET_LAYOUT_TILES, TEXTS = PLATE + SET_LAYOUT_TILES };
static struct { char say[128]; u16 text[128]; int due; } texts[TEXTS];
static u32 frames;
static int dark[SET_LAYOUT_TILES];     /* SET_TILE_* */

static void text_say(int i, const char *s) {
    if (!strncmp(texts[i].say, s, sizeof texts[i].say - 1)) return;
    snprintf(texts[i].say, sizeof texts[i].say, "%s", s);
    texts[i].due = 1;
}

/* (layout, device, resources, file, ..): a layout is built from its file */
HLE_WRAP(7100049ee0) {
    const Change *which = NULL;
    int panes = 0;
    u64 layout = c->x[0], file = c->x[3];
    u8 *ours = (on || room) && file ? placed_file(P(u8, file), &which, &panes) : NULL;
    u64 bottom = ours ? 0 : set_bottom_file(file);   /* (hle_set_bottom.c: Ranked's fighter select) */
    if (ours) c->x[3] = H2G(ours);
    else if (bottom) c->x[3] = bottom;
    f_7100049ee0_orig(c);
    if (!ours) { set_bottom_built(layout, file); return; }
    static unsigned said;   /* (a tile's is built a hundred times) */
    unsigned bit = 1u << (which - CHANGES);
    if (which == CHANGES) {
        screen_layout = layout; large = 0; said = 0;
        for (int i = 0; i < TEXTS; i++) texts[i].due = 1;
    }
    if (!(said & bit)) { said |= bit; os_log("[set layout] %s: %d panes placed\n", which->layout, panes); }
}

/* (screen, the stages): the stage select sets itself up */
HLE_WRAP(7101b2a1f0) {
    u64 screen = c->x[0], list = c->x[1];
    if (on) {
        u64 from = ld64(list), to = ld64(list + 8);
        stage_count = to > from ? (int)((to - from) / 8) : 0;
        if (stage_count > SET_LAYOUT_TILES) stage_count = SET_LAYOUT_TILES;
        for (int i = 0; i < stage_count; i++) stages[i] = ld64(from + 8ull * (u64)i);
        large = 0;
    }
    f_7101b2a1f0_orig(c);
    if (on) pictures = screen + 0x50;   /* (+ 0x48: the small ones) */
}

/* ---- the live panes: parent +0x18, children +0x28 (their links +8), place +0x30, scale +0x48, size +0x50, flags +0x58,
 * alpha +0x59, name +0xb0. A part's panes are not among its pane's children: they are its own layout's, +0xe8 ---- */
static u64 pane_in(u64 p, const char *name, int depth) {
    if (!p || depth > 24) return 0;
    if (!strncmp(P(char, p + 0xb0), name, 24)) return p;
    int n = 0;
    for (u64 link = ld64(p + 0x28); link && link != p + 0x20 && n < 512; link = ld64(link + 8), n++) {
        u64 hit = pane_in(link - 8, name, depth + 1);
        if (hit) return hit;
    }
    return 0;
}
static void pane_at(u64 p, int y, float v) {   /* its x (0), its y (1) */
    u64 at = p + 0x30 + 4 * (u64)y;
    if (p && ldf(at) != v) { stf(at, v); st8(p + 0x58, ld8(p + 0x58) | 0x10); }
}
static void pane_zoom_most(u64 p, float most) {   /* (the script sets a scale while it changes, over 4 frames, and not after) */
    if (!p || (ldf(p + 0x48) <= most && ldf(p + 0x4c) <= most)) return;
    if (ldf(p + 0x48) > most) stf(p + 0x48, most);
    if (ldf(p + 0x4c) > most) stf(p + 0x4c, most);
    st8(p + 0x58, ld8(p + 0x58) | 0x10);
}
static u64 part_in(u64 root, const char *name) {   /* the root of the part's own layout */
    u64 p = pane_in(root, name, 0), layout = p ? ld64(p + 0xe8) : 0;
    return layout ? ld64(layout + 0x18) : 0;
}
u64 set_layout_pane(u64 layout, const char *const *names, int n) {
    u64 root = layout ? ld64(layout + 0x18) : 0;
    for (int i = 0; root && i < n - 1; i++) root = part_in(root, names[i]);
    return root ? pane_in(root, names[n - 1], 0) : 0;
}
static void pane_put(u64 p, u32 at, float a, float b) {   /* two numbers: 0x48 its scale, 0x50 its size */
    if (!p || (ldf(p + at) == a && ldf(p + at + 4) == b)) return;
    stf(p + at, a); stf(p + at + 4, b);
    st8(p + 0x58, ld8(p + 0x58) | 0x10);
}
static void pane_alpha(u64 p, int alpha) { if (p && ld8(p + 0x59) != alpha) st8(p + 0x59, (u8)alpha); }
static void pane_hide(u64 p) { if (p && ld8(p + 0x58) & 1) st8(p + 0x58, ld8(p + 0x58) & 0xFE); }

static u64 picture_texture(u64 handle) {
    u64 holder = handle && handle != NO_PICTURE ? ld64(handle + 8) : 0, shared = holder ? ld64(holder) : 0;
    return shared ? ld64(shared + 8) : 0;
}
static int picture_there(u64 t) {   /* (the tests the pane's own setter makes) */
    if (!t || ld64(t + 0x18) || ld32(t) != 0xffffff) return 0;
    u64 load = ld64(t + 0x60);
    return !load || ld32(load + 0x18) == 3;
}

/* The scene has the files of all of them, but makes a texture only of what a pane is given: the previewed stage's. So the others
 * are asked for here, as that pane does it, every frame until they are there */
static void large_pictures(Cpu *c, u64 root) {
    int all = (1 << stage_count) - 1;
    if (!pictures || !ld64(pictures) || large == all) return;
    int why = frames == 180;   /* (three seconds: they should have come) */
    Cpu saved = *c;
    u64 pane = (CPU_SP(c) - 0x40) & ~15ull;
    for (int i = 0; i < stage_count; i++) {
        if (large >> i & 1) continue;
        char name[32];
        snprintf(name, sizeof name, "set_parts_n_stage_%03d", i);
        u64 at = pane_in(part_in(root, name), "set_rep_stage", 0);
        if (!at) {
            if (why) { why = 0; os_log("[set layout] NO large pictures: tile %d has no picture pane\n", i); }
            continue;
        }
        CPU_SP(c) = pane;
        c->x[0] = pictures; c->x[1] = stages[i]; c->x[2] = PICTURE_LARGE;
        rt_call(c, STAGE_PICTURE);
        u64 picture = c->x[0], t = picture_texture(picture);
        if (t && !picture_there(t)) {
            c->x[0] = t;
            rt_call(c, PICTURE_MAKE);
        }
        if (picture_there(t)) {
            st64(pane, 0); st64(pane + 8, at); st64(pane + 0x10, 0); st64(pane + 0x18, 0);
            c->x[0] = pane; c->x[1] = picture;
            rt_call(c, PICTURE_SET);
            pane_put(at, 0x48, LARGE, LARGE);
            pane_put(at, 0x50, SEEN_W / LARGE, 256);
            large |= 1 << i;
            if (large == all) os_log("[set layout] large pictures on the tiles\n");
        } else if (why) {
            why = 0;
            os_log("[set layout] NO large pictures: tile %d, stage %llx: %s (%x %llx)\n", i, (unsigned long long)stages[i],
                    picture == NO_PICTURE ? "never asked for" : !t ? "nothing behind its handle" : "not made",
                    t ? ld32(t) : 0, t ? (unsigned long long)ld64(t + 0x18) : 0ull);
        }
        *c = saved;
    }
    *c = saved;
}

void set_layout_turn(const char *utf8) { text_say(TURN, utf8); }
void set_layout_tile_say(int tile, const char *note, const char *name) {
    if (tile < 0 || tile >= SET_LAYOUT_TILES) return;
    text_say(NAME + tile, name);
    text_say(PLATE + tile, note);
}
void set_layout_tile_dark(int tile, int how) { if (tile >= 0 && tile < SET_LAYOUT_TILES) dark[tile] = how; }
int set_layout_shown(void) { return on && screen_layout; }

/* About how wide a line is in the game's font at width 39 (measured on "Ranked   Game 1 of 3"), of the widest line */
static float text_wide(const char *s) {
    float most = 0, w = 0;
    for (const unsigned char *c = (const unsigned char *)s; ; c++) {
        if (!*c || *c == '\n') { if (w > most) most = w; w = 0; if (!*c) return most; }
        else if (*c >= 0xC0) w += *c >= 0xE0 ? 39 : 25;
        else if (*c >= 0x80) continue;   /* (the rest of a letter) */
        else if (strchr("MWmw@%", *c)) w += 34;
        else if (strchr("ilIjI.,:;'!| ", *c)) w += 11;
        else if (strchr("frt-()", *c)) w += 15;
        else w += *c >= 'A' && *c <= 'Z' ? 28 : 23;
    }
}
/* font: the pane's font's width; size: as large as it may be; room: how wide its place is. Its scale. */
static float text_put(Cpu *c, u64 pane, int i, float font, float size, float room) {
    if (!pane) return 1;
    float wide = text_wide(texts[i].say) * font / 39, scale = wide * size > room ? room / wide : size;
    if (scale < 0.4f) scale = 0.4f;
    pane_put(pane, 0x48, scale, scale);
    pane_put(pane, 0x50, room / scale * 1.05f, ldf(pane + 0x54));   /* (a line wider than its pane is squeezed) */
    if (texts[i].due || i == TURN) {   /* (the scene's script has texts of its own for that one) */
        int n = MultiByteToWideChar(CP_UTF8, 0, texts[i].say, -1, (wchar_t *)texts[i].text, 128);
        texts[i].due = 0;
        if (n > 0) {
            Cpu saved = *c;
            c->x[0] = pane; c->x[1] = H2G(texts[i].text); c->x[2] = 0xffffffffu; c->x[3] = 0;
            rt_call(c, TEXT_SET);   /* (the pane takes a copy) */
            *c = saved;
        }
    }
    return scale;
}
static void turn_frame(Cpu *c, u64 root) {   /* the tab at the right */
    u64 turn = part_in(root, "set_parts_btn_normal");
    float scale = text_put(c, pane_in(turn, "set_txt_normal", 0), TURN, 38, 1, 212);
    u64 icon = pane_in(turn, "icon_normal", 0);   /* (on the text's pane: where and as large as it was) */
    pane_at(icon, 0, TURN_ICON / scale);
    pane_put(icon, 0x48, 1 / scale, 1 / scale);
}
static void tile_frame(Cpu *c, u64 part, int i) {
    static const int SHOWN[] = {[SET_TILE_OPEN] = 255, [SET_TILE_MARKED] = 66, [SET_TILE_CLOSED] = 35};   /* (35: as the scene's own "Check" has it) */
    if (!part) return;
    if (dark[i] != SET_TILE_AS_IT_IS) {
        pane_alpha(pane_in(part, "set_rep_stage", 0), SHOWN[dark[i]]);
        pane_alpha(pane_in(part, "bg_base", 0), dark[i] == SET_TILE_OPEN ? 255 : 0);   /* (grey: a dark picture was washed out by it) */
    }
    text_put(c, pane_in(part, "txt_off", 0), PLATE + i, 35, 0.75f, SEEN_W - 40);
    text_put(c, pane_in(part, "txt_on", 0), NAME + i, 35, 0.7f, SEEN_W - 20);
    pane_alpha(pane_in(part, "nul_txt_off", 0), texts[PLATE + i].say[0] ? 255 : 0);
    pane_alpha(pane_in(part, "nul_txt_on", 0), texts[NAME + i].say[0] ? 255 : 0);
}

void set_layout_frame(Cpu *c) {
    if (!on || !screen_layout) return;
    u64 root = ld64(screen_layout + 0x18);
    if (!root) return;
    u64 normal = pane_in(root, "set_parts_btn_normal", 0);
    if (set_page_second() && set_board_state() > 0) pane_hide(pane_in(root, "tab", 0));   /* (the board's header says it) */
    if (normal) pane_at(pane_in(root, "tab", 0), 0, TAB_X - ldf(normal + 0x30));   /* (the tab's x is an animation's: 170 or 316) */
    pane_hide(pane_in(root, "set_parts_btn_make", 0));
    pane_hide(pane_in(root, "set_parts_rule", 0));
    u64 card = part_in(root, "set_preview_st_00");
    pane_at(pane_in(card, "set_rep_st_logo", 0), 0, 293 + (CARD_W - 656) / 2);
    if (set_page_second()) { pane_at(pane_in(card, "set_txt_st_name", 0), 0, NAME_X); pane_hide(pane_in(card, "csr_preview", 0)); }
    pane_hide(pane_in(root, "set_parts_btn_back", 0));
    pane_hide(pane_in(card, "btns", 0));
    for (int i = 0; i < SET_LAYOUT_TILES; i++) {
        char name[32];
        snprintf(name, sizeof name, "set_parts_n_stage_%03d", i);
        pane_zoom_most(pane_in(root, name, 0), TILE_ZOOM);
        if (i < stage_count) tile_frame(c, part_in(root, name), i);
    }
    turn_frame(c, root);
    frames++;
    large_pictures(c, root);
}

/* The waiting stage is set up (its layout is built after that): its plates go, or stay */
void set_layout_room(int want) { room = want && os_sets_hooked() > 0; }

void set_layout_on(int want) {
    screen_layout = pictures = 0;
    stage_count = large = 0;
    memset(texts, 0, sizeof texts);
    memset(dark, 0, sizeof dark);
    frames = 0;
    on = want && os_sets_hooked() > 0;
}
