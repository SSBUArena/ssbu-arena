/* The bottom of the Ranked fighter select (hle_set_bottom.c), a part of gpu_set_pictures.c: the game's own card for a
 * player (chara_select_base_lct_panel) as wide as the fighters' tiles, in player 1's red, and a third part of it in the slate of the game's rows
 * of numbers, which stand on it: they are the game's, with Arena's Elo, peak and mastery points (hle_set_bottom.c has their places).
 *
 * It is not drawn over the game: it goes into pictures of the game's own menu that Ranked never shows, on panes of the card's own
 * layout, so the hand, the list of tags and the costumes' window are over it as they are over the card. The page's thread draws it in
 * 1920 x 404, packs it as those pictures are (bc7_tile.h), a sixth of it in each, lying on its side (they are 568 x 376), and
 * hle_set_bottom.c copies what is new. The tag's words are the game's own: here is only the button under them. */
#include "bc7_tile.h"

enum { BOTTOM_W = 1920, BOTTOM_TOP = 676, BOTTOM_LINE = 704, BOTTOM_H = 1080 - BOTTOM_TOP, BOTTOM_PART = BOTTOM_W / SET_BOTTOM_TILES };
/* It is as wide as the fighters' tiles over it, BOTTOM_L to BOTTOM_R, and around it is their ground's black.
 * As the game's card: its dark edge from BOTTOM_EDGE down with the corner cut, its colours from BOTTOM_LINE. BOTTOM_X1, _X2: where its two
 * slanted lines are at BOTTOM_LINE; they lean by BOTTOM_LEAN */
enum { BOTTOM_L = 98, BOTTOM_R = 1822, BOTTOM_EDGE = 692, BOTTOM_X1 = 730, BOTTOM_X2 = 1262, BOTTOM_BESIDE = 0x0B0E0F };
enum { CARD_ROW = 702, CARD_COLUMN = 152 };   /* window_color_l: its first row's height, and how far left of its slanted line its first column is */
#define BOTTOM_LEAN (95 / 376.0f)
enum { NAMED_X = 700, NAMED_Y = 1006, NAMED_W = 446, NAMED_H = 64, NAMED_END = 96 };   /* (the button: hle_set_bottom.c puts the game's there) */
enum { COSTUME_X = 691, COSTUME_Y = 914, COSTUME_STEP = 56, COSTUME_H = 70, COSTUME_W = 8 * COSTUME_STEP + 16 };
enum { BOTTOM_ON_TAG = 1, BOTTOM_PICKS = 2 };
_Static_assert(BOTTOM_PART + 2 * SET_BOTTOM_EDGE <= SET_BOTTOM_TILE_H && BOTTOM_H + 2 * SET_BOTTOM_EDGE <= SET_BOTTOM_TILE_W, "a sixth fits in a picture");

static struct {                     /* (page_lock) */
    SetBottom want;
    u8 *tile[SET_BOTTOM_TILES];     /* as the game's pictures have them */
    unsigned version[SET_BOTTOM_TILES];
    int wanted, bad;
    ULONGLONG seen;
} bottom;
static struct {                     /* (the page's thread) */
    GuiCanvas ground;               /* without the tag and the costumes */
    u8 *shown, *packed;             /* what is in the tiles: as it is seen, and packed */
    SetBottom has;
    GuiTex stock[8];
    int stock_of, any;
} floor_;

static void bottom_free(void) {     /* (page_lock held; the thread ends) */
    for (int i = 0; i < SET_BOTTOM_TILES; i++) { free(bottom.tile[i]); bottom.tile[i] = NULL; bottom.version[i] = 0; }
    for (int i = 0; i < 8; i++) free(floor_.stock[i].px);
    free(floor_.ground.px); free(floor_.shown); free(floor_.packed);
    memset(&floor_, 0, sizeof floor_);
    bottom.wanted = 0;
}

static float bottom_edge(float x, float y) { return x - BOTTOM_LEAN * (y - BOTTOM_LINE); }   /* a slanted line's place at y */
/* A dot of one of the game's pictures, between its four nearest */
static float card_dot(const GuiTex *t, float x, float y, float to[3]) {
    float sum[4] = {0};
    int a = (int)floorf(x), b = (int)floorf(y);
    for (int q = 0; q < 4; q++) {
        int u = a + q % 2, v = b + q / 2;
        float part = (q % 2 ? x - (float)a : 1 - x + (float)a) * (q / 2 ? y - (float)b : 1 - y + (float)b);
        u = u < 0 ? 0 : u >= t->w ? t->w - 1 : u; v = v < 0 ? 0 : v >= t->h ? t->h - 1 : v;
        const u16 *p = t->px + ((size_t)v * (size_t)t->w + (size_t)u) * 4;
        part *= (float)p[3] / 65535;
        for (int j = 0; j < 3; j++) sum[j] += part * (float)p[j] / 65535;
        sum[3] += part;
    }
    for (int j = 0; j < 3; j++) to[j] = sum[3] > 0 ? sum[j] / sum[3] : 0;
    return sum[3];
}
/* The card's ground behind the fighter: as wide as that part is here, and let through as its pane does */
static void card_fan(const GuiCanvas *c, GuiAt at) {
    const GuiTex *t = gui_tex(page_arc(ARC_BASE), "chara_select_base_lct_panel_window_color_m_1p^u");
    const float left = BOTTOM_L + 4, wide = BOTTOM_X1 - left + 4;
    for (int y = 0; t && y < c->h; y++) for (int x = 0; x < c->w; x++) {
        float u = ((float)x + 0.5f - at.x - left) / wide * (float)t->w - 0.5f, v = (float)y - at.y - BOTTOM_LINE, dot[3];
        if (v < 0 || u < -0.5f || u >= (float)t->w - 0.5f) continue;
        float a = card_dot(t, u, v, dot) * 160 / 255;
        gui_put(c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4, dot, a, 0);
    }
}
/* The card's part right of a slanted line, with that line's see-through edge: from the line on it goes on as it is at the picture's end.
 * grey: of the grey card (nobody's), in the slate of the rows of numbers */
static void card_part(const GuiCanvas *c, GuiAt at, int line, int grey) {
    const GuiTex *t = gui_tex(page_arc(ARC_BASE), grey ? "chara_select_base_lct_panel_window_color_l_cp^u" : "chara_select_base_lct_panel_window_color_l_1p^u");
    const Paint slate = paint(0x566472), was = paint(0x9F9F9F);
    const float by[3] = {grey ? slate.r / was.r : 1, grey ? slate.g / was.g : 1, grey ? slate.b / was.b : 1};
    for (int y = 0; t && y < c->h; y++) for (int x = 0; x < c->w; x++) {
        int u = x - (int)at.x - line + CARD_COLUMN, v = y - (int)at.y - CARD_ROW;
        if (u < 0 || v < BOTTOM_LINE - CARD_ROW) continue;
        u = u >= t->w ? t->w - 1 : u; v = v >= t->h ? t->h - 1 : v;
        const u16 *p = t->px + ((size_t)v * (size_t)t->w + (size_t)u) * 4;
        const float dot[3] = {(float)p[0] / 65535 * by[0], (float)p[1] / 65535 * by[1], (float)p[2] / 65535 * by[2]};
        gui_put(c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4, dot, (float)p[3] / 65535, 0);
    }
}
/* A series' mark in the upper right corner of the red part, as large and as dark as on the card; what is wide keeps off the line */
static void card_mark(const GuiCanvas *c, GuiAt at, const char *series) {
    enum { WIDE = 246, OFF = 22 };
    u64 n = 0;
    GuiTex t = {0};
    u8 *b = series ? page_file(&n, "series/series_0/series_0_%s", series) : NULL;
    if (b) page_picture(&t, b, n);
    if (!t.px) return;
    const float k = (float)WIDE / (float)t.w, y = BOTTOM_LINE + 2 + WIDE / 2, x = bottom_edge(BOTTOM_X2, y) - 18 - WIDE / 2;
    float over = 0;
    for (int v = 0; v < t.h; v++) for (int u = t.w - 1; u >= 0; u--) {
        if (t.px[((size_t)v * (size_t)t.w + (size_t)u) * 4 + 3] < 0x8000) continue;
        float o = x - WIDE / 2 + (float)u * k + OFF - bottom_edge(BOTTOM_X2, y - (float)t.h * k / 2 + (float)v * k);
        if (o > over) over = o;
        break;
    }
    new_picture(c, at, x - over, y, WIDE, &t, 0, 160 / 255.0f, 0);
    free(t.px);
}
static void card_figure(const GuiCanvas *c, GuiAt at, float x, float y, float w, const GuiTex *who) {   /* with the card's soft shadow */
    new_picture(c, at, x + 10, y + 10, w, who, 0x140810, 0.62f, 0);
    new_picture(c, at, x, y, w, who, -1, 1, 0);
}
/* Where each fighter stands on the card, by set_fighters.h's numbers: the large picture's scale in thousandths, and its upper left
 * corner on the screen. As on the game's own card, whose small picture of a fighter is cut out of the large one by hand, a pose at a time:
 * where that cut is, measured, and from there a little lower or smaller where a hat, the hair or the ears were cut off at the top */
typedef struct { short scale, x, y; } CardStand;
static const CardStand CARD_OF[] = {
    {420, 250, 648}, {331, 142, 706}, {363, -10, 588}, {324, 204, 642}, {343, 6, 704}, {346, 238, 728}, {378, 260, 706}, {363, 206, 689},
    {387, 268, 672}, {405, 118, 704}, {380, 246, 696}, {398, -58, 696}, {387, 228, 698}, {426, -16, 618}, {426, 218, 652}, {340, 66, 592},
    {421, 154, 676}, {376, 18, 668}, {378, -50, 710}, {419, 288, 710}, {366, 287, 701}, {403, 114, 646}, {414, -244, 674}, {422, -274, 712},
    {447, 28, 650}, {370, -54, 694}, {363, 30, 712}, {426, 182, 610}, {420, 16, 652}, {391, 236, 684}, {370, 100, 544}, {382, 32, 600},
    {386, -108, 604}, {360, 2, 698}, {365, 162, 706}, {336, 12, 696}, {413, -22, 664}, {377, 110, 708}, {379, 158, 682}, {343, 184, 706},
    {396, 152, 700}, {404, 142, 698}, {342, 183, 681}, {397, 193, 701}, {437, 68, 730}, {392, 204, 690}, {390, 80, 692}, {411, 222, 640},
    {418, 250, 693}, {476, 44, 708}, {428, 110, 708}, {379, 204, 690}, {409, 213, 673}, {421, -324, 504}, {355, 242, 704}, {460, -58, 612},
    {404, 180, 518}, {420, 228, 702}, {438, 224, 628}, {394, 62, 710}, {389, 74, 708}, {389, 202, 646}, {405, -262, 678}, {395, -180, 616},
    {387, 32, 552}, {388, 170, 676}, {332, 182, 544}, {327, 114, 714}, {375, -24, 670}, {400, 263, 701}, {401, 166, 688}, {413, 120, 692},
    {435, 196, 678}, {404, 162, 706}, {358, 170, 734}, {400, 26, 682}, {390, 178, 712}, {319, 204, 664}, {292, -4, 656}, {396, -98, 702},
    {393, -106, 568}, {290, 248, 718}, {448, -322, 552}, {278, -142, 698}, {276, 210, 704}, {346, 82, 688}};
_Static_assert(sizeof CARD_OF / sizeof *CARD_OF == sizeof HALF_OF / sizeof *HALF_OF, "a place for every fighter");
static const CardStand CARD_ALSO[] = {   /* the costumes with a picture of their own (HALF_ALSO) */
    {375, 130, 710}, {472, 40, 712}, {410, -20, 572}, {382, 186, 691}, {426, 268, 740}, {396, 260, 719}, {354, 259, 694}, {394, 218, 712},
    {358, 224, 703}, {387, 218, 704}, {391, -210, 670}, {407, -104, 704}, {401, -268, 554}, {373, 168, 632}, {390, 126, 688}, {347, -208, 634},
    {307, 100, 682}, {364, -152, 706}, {389, 66, 678}, {380, -324, 718}, {302, 16, 740}, {354, -56, 558}, {319, -170, 492}, {356, 222, 678}};
_Static_assert(sizeof CARD_ALSO / sizeof *CARD_ALSO == sizeof HALF_ALSO / sizeof *HALF_ALSO, "a place for every picture");
static void bottom_fighter(const GuiCanvas *c, GuiAt at, int number, int colour) {
    const int known = number >= 0 && number < (int)(sizeof HALF_OF / sizeof *HALF_OF);
    if (colour < 0) colour = 0;
    if (number == SET_RANDOM_FIGHTER) {
        u64 n = 0;
        GuiTex who = {0};
        u8 *b = page_file(&n, "chara/chara_1/chara_1_random_00");
        if (b) page_picture(&who, b, n);
        if (who.px) card_figure(c, at, 410, BOTTOM_LINE + 200, 440, &who);
        free(who.px);
    } else if (known) {
        GuiTex who = half_fighter(number, colour);
        if (!who.px) return;
        const int pose = half_pose(number, colour);
        const CardStand *stand = pose < 0 ? &CARD_OF[number] : &CARD_ALSO[pose];
        const float z = (float)stand->scale / 1000, w = (float)who.w * z, x = (float)stand->x + w / 2, y = (float)stand->y + (float)who.h * z / 2;
        half_smaller(&who, z);
        card_figure(c, at, x, y, w, &who);
        free(who.px);
    }
}
/* All of it but the tag and the costumes */
static void bottom_card(const GuiCanvas *c, GuiAt at, const SetBottom *n) {
    SHAPE(c, at, BOTTOM_BESIDE, -9, BOTTOM_TOP - 9, BOTTOM_W + 9, BOTTOM_TOP - 9, BOTTOM_W + 9, 1089, -9, 1089);
    card_fan(c, at);
    bottom_fighter(c, at, n->number, n->colour);
    card_part(c, at, BOTTOM_X1, 0);
    if (n->number != SET_RANDOM_FIGHTER) card_mark(c, at, n->number >= 0 ? new_series(n->number) : "smashbros");
    card_part(c, at, BOTTOM_X2, 1);
    /* around it, over whatever a fighter has there; and the card's edge, as thick as the game's, which is 12 above and 4 beside */
    SHAPE(c, at, BOTTOM_BESIDE, -9, BOTTOM_TOP - 9, BOTTOM_W + 9, BOTTOM_TOP - 9, BOTTOM_W + 9, 1089, BOTTOM_R, 1089, BOTTOM_R, BOTTOM_EDGE,
          BOTTOM_L + 74, BOTTOM_EDGE, BOTTOM_L, BOTTOM_EDGE + 74, BOTTOM_L, 1089, -9, 1089);
    SHAPE(c, at, 0x161616, BOTTOM_L, 1089, BOTTOM_L, BOTTOM_EDGE + 74, BOTTOM_L + 74, BOTTOM_EDGE, BOTTOM_R, BOTTOM_EDGE, BOTTOM_R, 1089, BOTTOM_R - 4, 1089,
          BOTTOM_R - 4, BOTTOM_LINE, BOTTOM_L + 92, BOTTOM_LINE, BOTTOM_L + 4, BOTTOM_EDGE + 100, BOTTOM_L + 4, 1089);
}
static void see_through(const GuiCanvas *c, GuiAt at, unsigned rgb, float alpha, float x0, float y0, float x1, float y1) {
    const Paint p = paint(rgb);
    for (int y = (int)(y0 + at.y); y < (int)(y1 + at.y); y++) for (int x = (int)(x0 + at.x); x < (int)(x1 + at.x); x++)
        if (x >= 0 && y >= 0 && x < c->w && y < c->h) gui_put(c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4, &p.r, alpha, 0);
}
/* The button under the tag, as the game's (chara_select_base_btn0_12: a pale plate let through, its edge 4 thick; with the hand on it paler,
 * the edge 6 and 2 further out). Its left end is striped as the card's tab for the player is, with the game's controller: the tag has the
 * controls too */
static void bottom_tag(const GuiCanvas *c, GuiAt at, int lit, int gc) {
    const float out = lit ? 2 : 0, thick = lit ? 6 : 4, u = NAMED_Y - NAMED_H / 2 - out, v = NAMED_Y + NAMED_H / 2 + out, l = NAMED_X - out, r = NAMED_X + NAMED_W + out;
    const float a = u + thick, b = v - thick, x = l + thick, cap = x + NAMED_END, low = cap - (b - a) / 2;
    GuiCanvas end = {calloc((size_t)c->w * (size_t)c->h, 8), c->w, c->h};
    see_through(c, at, lit ? 0xFFF8F8 : 0xFFB2B2, (lit ? 229 : 200) / 255.0f, x, a, r - thick, b);
    if (end.px) {
        const float in[] = {x, a, cap, a, low, b, x, b};
        SHAPE(&end, at, 0x96080C, x - 9, a - 9, cap + 9, a - 9, cap + 9, b + 9, x - 9, b + 9);
        for (float s = x - 56; s < cap; s += 14) SHAPE(&end, at, 0xBA161A, s, b, s + (b - a) / 2, a, s + (b - a) / 2 + 7, a, s + 7, b);
        shape_of(c, &end, at, in, 4);
        free(end.px);
    }
    SHAPE(c, at, 0x0D0D0D, cap - 2, a, cap + 2, a, low + 2, b, low - 2, b);
    SHAPE(c, at, 0x0D0D0D, l, u, r, u, r, a, l, a); SHAPE(c, at, 0x0D0D0D, l, b, r, b, r, v, l, v);
    SHAPE(c, at, 0x0D0D0D, l, a, x, a, x, b, l, b); SHAPE(c, at, 0x0D0D0D, r - thick, a, r, a, r, b, r - thick, b);
    const GuiTex *pad = gui_tex(page_arc(ARC_BASE), gc ? "com_controller_01_gc^t" : "com_controller_01_pro^t");
    if (pad) new_picture(c, at, NAMED_X + 46, NAMED_Y, 73, pad, -1, 1, 0);
}
/* The costumes, while one is chosen: the fighter's stock icons on a plate as the tag's, the chosen one on white */
static void bottom_costumes(const GuiCanvas *c, GuiAt at, const SetBottom *n) {
    const float u = COSTUME_Y - COSTUME_H / 2, v = COSTUME_Y + COSTUME_H / 2;
    SHAPE(c, at, 0x0D0D0D, COSTUME_X, u, COSTUME_X + COSTUME_W, u, COSTUME_X + COSTUME_W, v, COSTUME_X, v);
    SHAPE(c, at, 0xFAA0A0, COSTUME_X + 4, u + 4, COSTUME_X + COSTUME_W - 4, u + 4, COSTUME_X + COSTUME_W - 4, v - 4, COSTUME_X + 4, v - 4);
    for (int i = 0; i < 8; i++) {
        const float x = COSTUME_X + 8 + COSTUME_STEP * (float)i, r = x + COSTUME_STEP;
        if (i == n->colour) {
            SHAPE(c, at, 0x0D0D0D, x - 2, u + 2, r + 2, u + 2, r + 2, v - 2, x - 2, v - 2);
            SHAPE(c, at, 0xFFFFFF, x + 2, u + 6, r - 2, u + 6, r - 2, v - 6, x + 2, v - 6);
        }
    }
    for (int i = 0; i < 8; i++) if (floor_.stock[i].px) new_picture(c, at, COSTUME_X + 8 + COSTUME_STEP * ((float)i + 0.5f), COSTUME_Y, 54, &floor_.stock[i], -1, 1, 0);
}
static void bottom_stock(int number) {
    if (floor_.stock_of == number + 1) return;
    const char *key = discord_fighter_key(number), *file = key && !strcmp(key, "element") ? "eflame_first" : key;
    floor_.stock_of = number + 1;
    for (int i = 0; i < 8; i++) {
        u64 n = 0;
        free(floor_.stock[i].px);
        memset(&floor_.stock[i], 0, sizeof floor_.stock[i]);
        u8 *b = file ? page_file(&n, "chara/chara_2/chara_2_%s_%02d", file, i) : NULL;
        if (b) page_picture(&floor_.stock[i], b, n);
    }
}

/* A piece of the page as it is seen: what is on the ground, and on that the tag and the costumes, as far as they are in it */
static int bottom_piece(const SetBottom *n, int x, int y, int w, int h, int what) {   /* (the page's own places; 0: no memory) */
    GuiCanvas c = {malloc((size_t)w * (size_t)h * 8), w, h};
    GuiAt at = {1, 0, 0, 1, (float)-x, (float)-y};
    if (!c.px) return 0;
    for (int v = 0; v < h; v++) memcpy(c.px + (size_t)v * (size_t)w * 4, floor_.ground.px + ((size_t)(y + v - BOTTOM_TOP) * BOTTOM_W + (size_t)x) * 4, (size_t)w * 8);
    if (what & BOTTOM_ON_TAG) bottom_tag(&c, at, n->lit, n->gc);
    if (what & BOTTOM_PICKS && n->pick && n->number >= 0) { bottom_stock(n->number); if (floor_.stock[0].px) bottom_costumes(&c, at, n); }   /* (a Mii has none) */
    for (int v = 0; v < h; v++) {
        const u16 *p = c.px + (size_t)v * (size_t)w * 4;
        u8 *q = floor_.shown + ((size_t)(y + v - BOTTOM_TOP) * BOTTOM_W + (size_t)x) * 4;
        for (int u = 0; u < w; u++, p += 4, q += 4) { for (int j = 0; j < 3; j++) q[j] = gui_shown[p[j] >> 4]; q[3] = 255; }
    }
    free(c.px);
    return 1;
}
/* Tile i, where it is another one than it was between the columns x0 and x1; its rows are the page's columns. 1: it is */
static int bottom_pack(int i, int x0, int x1) {
    enum { WIDE = (SET_BOTTOM_TILE_W + 3) / 4, USED = (BOTTOM_H + 2 * SET_BOTTOM_EDGE + 3) / 4, DOWN = (BOTTOM_PART + 2 * SET_BOTTOM_EDGE + 3) / 4 };
    u8 *to = floor_.packed + (size_t)i * SET_BOTTOM_TILE;
    int changed = 0;
    for (int d = 0; d < DOWN; d++) {
        const int first = i * BOTTOM_PART - SET_BOTTOM_EDGE + d * 4;
        if (first + 4 <= x0 || first >= x1) continue;
        for (int a = 0; a < USED; a++) {
            u8 dot[64], block[16];
            for (int q = 0; q < 16; q++) {
                int x = first + q / 4, y = a * 4 + q % 4 - SET_BOTTOM_EDGE;
                x = x < 0 ? 0 : x >= BOTTOM_W ? BOTTOM_W - 1 : x; y = y < 0 ? 0 : y >= BOTTOM_H ? BOTTOM_H - 1 : y;
                memcpy(dot + q * 4, floor_.shown + ((size_t)y * BOTTOM_W + (size_t)x) * 4, 4);
            }
            tile_block(dot, block);
            u8 *at = to + tile_place(a, d, WIDE, 4);
            if (memcmp(at, block, 16)) { memcpy(at, block, 16); changed = 1; }
        }
    }
    return changed;
}
static void bottom_step(void) {     /* (the page's thread) */
    AcquireSRWLockExclusive(&page_lock);
    SetBottom n = bottom.want;
    int due = bottom.wanted && !bottom.bad && (!floor_.any || memcmp(&n, &floor_.has, sizeof n));
    ReleaseSRWLockExclusive(&page_lock);
    if (!due) return;
    ULONGLONG start = GetTickCount64();
    const int all = !floor_.any, left = all || n.number != floor_.has.number || n.colour != floor_.has.colour;
    const size_t dots = (size_t)BOTTOM_W * BOTTOM_H;
    const GuiAt at = {1, 0, 0, 1, 0, -BOTTOM_TOP};
    int ok = 1, x0 = BOTTOM_W, x1 = 0;
    if (all) {
        floor_.ground = (GuiCanvas){calloc(dots, 8), BOTTOM_W, BOTTOM_H};
        floor_.shown = calloc(dots, 4); floor_.packed = calloc(SET_BOTTOM_TILES, SET_BOTTOM_TILE);
        ok = floor_.ground.px && floor_.shown && floor_.packed;
    }
    if (ok && left) {                       /* (the parts let each other through: all of it anew, but only what can be another is packed) */
        bottom_card(&floor_.ground, at, &n);
        x0 = 0; x1 = all ? BOTTOM_W : BOTTOM_X2 + 4;
    }
    if (ok && x1 > x0) ok = bottom_piece(&n, x0, BOTTOM_TOP, x1 - x0, BOTTOM_H, BOTTOM_ON_TAG | BOTTOM_PICKS);
    else if (ok) {   /* the tag, or the costumes, alone */
        x0 = COSTUME_X - 12; x1 = NAMED_X + NAMED_W + 20;
        if (x1 < COSTUME_X + COSTUME_W + 12) x1 = COSTUME_X + COSTUME_W + 12;
        if (n.lit != floor_.has.lit || n.gc != floor_.has.gc) ok = bottom_piece(&n, NAMED_X - 12, NAMED_Y - NAMED_H / 2 - 12, NAMED_W + 24, NAMED_H + 24, BOTTOM_ON_TAG);
        if (ok && n.pick != floor_.has.pick) ok = bottom_piece(&n, COSTUME_X - 12, COSTUME_Y - COSTUME_H / 2 - 2, COSTUME_W + 24, COSTUME_H + 4, BOTTOM_PICKS);
    }
    unsigned changed = 0;
    for (int i = 0; ok && i < SET_BOTTOM_TILES; i++) if (all) { bottom_pack(i, -99, BOTTOM_W + 99); changed |= 1u << i; } else if (bottom_pack(i, x0, x1)) changed |= 1u << i;
    AcquireSRWLockExclusive(&page_lock);
    for (int i = 0; ok && i < SET_BOTTOM_TILES; i++) {
        if (!(changed >> i & 1)) continue;
        if (!bottom.tile[i]) bottom.tile[i] = malloc(SET_BOTTOM_TILE);
        ok = bottom.tile[i] != NULL;
        if (ok) { static unsigned made; memcpy(bottom.tile[i], floor_.packed + (size_t)i * SET_BOTTOM_TILE, SET_BOTTOM_TILE); if (!++made) made = 1; bottom.version[i] = made; }
    }
    if (!ok) bottom.bad = 1;
    ReleaseSRWLockExclusive(&page_lock);
    static int said;
    if (!ok || said < 24) { said++; os_log("[set] the Ranked select's bottom %s: fighter %d, costume %d, in %llu ms\n", ok ? "is drawn" : "can't be drawn (no memory)", n.number, n.colour, GetTickCount64() - start); }
    floor_.has = n; floor_.any = 1;
}

void set_bottom_show(const SetBottom *n) {
    AcquireSRWLockExclusive(&page_lock);
    bottom.want = *n; bottom.wanted = 1;
    page_wake();
    ReleaseSRWLockExclusive(&page_lock);
}
int set_bottom_there(void) {
    AcquireSRWLockShared(&page_lock);
    int is = bottom.bad || book.state < 0 ? -1 : bottom.tile[SET_BOTTOM_TILES - 1] != NULL;
    ReleaseSRWLockShared(&page_lock);
    return is;
}
int set_bottom_take(void *const to[SET_BOTTOM_TILES], unsigned have[SET_BOTTOM_TILES]) {
    int taken = 0;
    AcquireSRWLockShared(&page_lock);
    for (int i = 0; bottom.tile[SET_BOTTOM_TILES - 1] && i < SET_BOTTOM_TILES; i++)
        if (bottom.version[i] != have[i]) { memcpy(to[i], bottom.tile[i], SET_BOTTOM_TILE); have[i] = bottom.version[i]; taken++; }
    ReleaseSRWLockShared(&page_lock);
    return taken;
}
