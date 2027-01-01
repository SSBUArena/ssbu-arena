/* Ranked's tutorial over the fighter select (hle_set_guide.c; gpu_set.h set_guide_*), a part of gpu_set_pictures.c: seven pages in
 * the form of the game's own Mode Guide, each one question, a picture out of a set, and two lines. The game's guides are web pages
 * outside of data.arc, so this one is drawn here, by measures taken from them; the letters are the player's own game's, and so is what
 * the pictures show: they are drawn with the page, no file of them is anywhere. Each page is one picture, and the ones beside the page
 * shown are drawn before they are asked for. The words are the lobby's rules (ranked_set.h, and nex/sets.py there): change both. */
#define GUIDE_VERSION 0x5F000000u
enum { GUIDE_SLOTS = 4, GUIDE_IN_MS = 100, GUIDE_HALF = 736 };   /* slots: the one in use, and the page wanted with its two neighbours; half: where the light half begins */
#define GUIDE_TAG_VERSION 0x5F100000u
enum { GUIDE_TAG_W = 206, GUIDE_TAG_H = 56 };
enum { GUIDE_PIC_X = 401, GUIDE_PIC_Y = 121, GUIDE_PIC_W = 1118, GUIDE_PIC_H = 629 };
#define GUIDE_PLAIN 0x2A2A2E         /* the panel without its picture */
#define GUIDE_MOST 1.3334f          /* (larger screens get this size enlarged) */
static const struct { const char *title, *line[2]; } GUIDE[SET_GUIDE_PAGES] = {   /* (" + ": the button) */
    {"How do I win a set?", {"Win two games to win the set!", "A draw is played again with one stock and three minutes."}},
    {"Can I change my fighter?", {"Your fighter is locked in until the set is over!", "Choose one you want to play for every game."}},
    {"What are the battle rules?", {"Three stocks, seven minutes, no items!", "If time runs out, more stocks wins, then less damage."}},
    {"How is the first stage chosen?", {"One player strikes one, the other strikes two, then the first picks!", "You have 30 seconds for each choice."}},
    {"What about the next stages?", {"The winner bans two stages, then the loser picks one!", "The loser can't pick a stage they already won on."}},
    {"What if I need to stop?", {"Press + and vote to cancel. If your opponent agrees, no rating changes.", "Forfeiting or leaving loses the set!"}},
    {"How does my rating change?", {"Each fighter has its own rating. It changes once, after the set!", "Win to raise it, more against higher-rated players. Lose, and it drops."}}};
static const short GUIDE_FACET[][7] = {   /* the upper half's glass: three corners, and how light, of 255 */
    {56, -192, 118, -201, 86, -186, 10}, {278, 534, 279, 528, 103, 773, 12}, {178, 247, 128, 285, -84, 520, 26}, {1722, 545, 1450, 471, 1664, 432, 17}, {1664, 131, 2080, -42, 1905, -115, 29},
    {1740, 332, 1591, 88, 1661, 298, 10}, {1880, 8, 1805, 61, 1679, 21, 17}, {1434, 678, 1481, 567, 1545, 740, 30}, {1552, 686, 1566, 750, 1656, 694, 8}, {1737, 810, 1819, 522, 1933, 893, 29},
    {1611, 148, 1851, 251, 1492, 316, 11}, {-264, 608, -119, 810, 156, 795, 23}, {1781, 431, 1978, 341, 1962, 354, 14}, {613, 402, 542, 273, 667, 538, 13}, {1697, 604, 1416, 357, 1513, 625, 14},
    {204, 610, 278, 694, 392, 906, 19}, {390, 20, 653, 72, 254, 193, 19}, {511, 701, 193, 874, 279, 880, 20}, {93, 465, 296, 636, 98, 641, 23}, {423, -266, 436, -245, 569, -214, 14},
    {-30, 702, -193, 670, 89, 644, 24}, {-40, 366, 30, 178, 296, 251, 23}, {298, 339, 105, 243, 166, 121, 11}, {217, 323, 306, 294, 230, 306, 15}, {1732, 692, 1863, 659, 1801, 829, 21},
    {34, 743, -111, 800, 98, 631, 11}, {161, 15, 37, 7, 241, -109, 25}, {1826, 13, 2052, 360, 2046, 32, 16}, {68, 270, 164, 111, 2, 271, 26}, {1578, -229, 1840, 58, 1771, -224, 15},
    {1852, 223, 1986, -350, 2044, 238, 13}, {1410, 451, 1613, 375, 1670, 689, 9}, {-67, 424, -7, 424, -38, 493, 24}, {226, 310, 51, 143, -152, 17, 10}, {1990, 160, 1953, 31, 1858, 33, 22},
    {343, 194, -124, 463, -82, 72, 8}, {1487, 230, 1420, 254, 1458, 241, 8}, {211, 506, 196, 602, 54, 362, 23}, {248, 51, 157, 159, -189, -9, 24}, {428, 727, 336, 518, 31, 474, 19},
    {1704, 502, 1638, 176, 1787, 534, 24}, {551, 715, 317, 678, 315, 635, 22}, {1502, 756, 1551, 746, 1593, 762, 30}, {300, 185, -12, 346, 191, 261, 22}, {186, 158, 98, 206, 301, 314, 20},
    {109, -50, 22, 27, 83, -46, 11}};
static struct {                     /* (page_lock) */
    struct { u8 *px; int page, w, h; float k; unsigned made; } slot[GUIDE_SLOTS];
    int page, open, used, bad;
    float want_k;
    unsigned version, shown;        /* shown: the picture the graphics card has */
    ULONGLONG seen, open_at;
} guide = {.used = -1};
static struct { u8 *ground; int w, h; } guide_kept;   /* (its thread) */
static struct { u8 *px[2]; int w[2], h[2], front, used; float k[2], want_k; unsigned version, made[2]; } guide_tag = {.front = -1, .used = -1};   /* (page_lock) "ZL Rules": the one shown next, the one in use */

static void guide_free(void) {      /* (page_lock held) */
    for (int i = 0; i < GUIDE_SLOTS; i++) { free(guide.slot[i].px); guide.slot[i].px = NULL; }
    guide.used = -1;
    free(guide_tag.px[0]); free(guide_tag.px[1]);
    guide_tag.px[0] = guide_tag.px[1] = NULL;
    guide_tag.front = guide_tag.used = -1;
    free(guide_kept.ground);
    memset(&guide_kept, 0, sizeof guide_kept);
}
/* What is behind every page: orange glass above (Online's colour), light below; as it is shown */
static int guide_ground(int w, int h, float k) {
    if (guide_kept.ground && guide_kept.w == w && guide_kept.h == h) return 1;
    static const float BASE[3] = {172, 66, 6}, EDGE[3] = {255, 150, 50};
    int half = (int)(GUIDE_HALF * k + 0.5f);
    float *a = malloc((size_t)w * (size_t)half * 3 * sizeof *a);
    free(guide_kept.ground);
    guide_kept.ground = malloc((size_t)w * (size_t)h * 3);
    if (!a || !guide_kept.ground) { free(a); free(guide_kept.ground); guide_kept.ground = NULL; return 0; }
    guide_kept.w = w; guide_kept.h = h;
    for (int y = 0; y < half; y++) for (int x = 0; x < w; x++) {
        float light = (1 - 0.38f * (float)y / (float)half) * (0.82f + 0.25f * fabsf(2 * ((float)x + 0.5f) / (float)w - 1));
        for (int j = 0; j < 3; j++) a[((size_t)y * (size_t)w + (size_t)x) * 3 + (size_t)j] = BASE[j] * light;
    }
    for (size_t i = 0; i < sizeof GUIDE_FACET / sizeof *GUIDE_FACET; i++) {
        const short *f = GUIDE_FACET[i];
        float p[6], e[3][3], area;
        for (int j = 0; j < 6; j++) p[j] = (float)f[j] * k;
        area = (p[2] - p[0]) * (p[5] - p[1]) - (p[4] - p[0]) * (p[3] - p[1]);
        for (int j = 0; j < 3; j++) {   /* how far inside of each side */
            float ax = p[2 * j], ay = p[2 * j + 1], bx = p[(2 * j + 2) % 6], by = p[(2 * j + 3) % 6], len = hypotf(bx - ax, by - ay);
            if (area < 0) len = -len;
            e[j][0] = (ay - by) / len; e[j][1] = (bx - ax) / len; e[j][2] = -(e[j][0] * ax + e[j][1] * ay);
        }
        int x0 = (int)fmaxf(0, fminf(p[0], fminf(p[2], p[4])) - 1), x1 = (int)fminf((float)w, fmaxf(p[0], fmaxf(p[2], p[4])) + 2);
        int y0 = (int)fmaxf(0, fminf(p[1], fminf(p[3], p[5])) - 1), y1 = (int)fminf((float)half, fmaxf(p[1], fmaxf(p[3], p[5])) + 2);
        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
            float in = 1e9f;
            for (int j = 0; j < 3; j++) in = fminf(in, e[j][0] * ((float)x + 0.5f) + e[j][1] * ((float)y + 0.5f) + e[j][2]);
            if (in <= -0.5f) continue;
            float edge = slice_unit(2 * k + 0.5f - in), much = slice_unit(in + 0.5f) * ((float)f[6] + (46 - (float)f[6]) * edge) / 255;
            float *to = a + ((size_t)y * (size_t)w + (size_t)x) * 3;
            for (int j = 0; j < 3; j++) to[j] += (EDGE[j] - to[j]) * much;
        }
    }
    for (size_t i = 0; i < (size_t)w * (size_t)half * 3; i++) guide_kept.ground[i] = (u8)fminf(255, a[i] + 0.5f);
    memset(guide_kept.ground + (size_t)w * (size_t)half * 3, 247, (size_t)w * (size_t)(h - half) * 3);
    free(a);
    return 1;
}
/* ---- the pictures ---- each is drawn here when its page is, out of the player's own archive (the fighters, the stages, the menu, the
 * padlock) and shapes; what the archive hasn't is left out. In their own places: GUIDE_PIC_W x GUIDE_PIC_H, y down. */
enum { GUIDE_FIRST = 0xCE161E, GUIDE_OTHER = 0x1C54D6, GUIDE_GOLD = 0xFFB80B, GUIDE_SLATE = 0x4A525E };
enum { GUIDE_MARIO = 0, GUIDE_FOX = 7, GUIDE_LINK = 2, GUIDE_SONIC = 40 };   /* (set_fighters.h's numbers) */
enum { GUIDE_SLICE_TOP = 118, GUIDE_SLICE_H = 440 };
enum { GUIDE_OPEN, GUIDE_STRUCK, GUIDE_TAKEN, GUIDE_SHUT };
typedef struct { int is; const char *who; unsigned rgb; } GuideMark;
static GuiCanvas guide_piece(float w, float h, float k) {
    GuiCanvas c = {NULL, (int)ceilf(w * k), (int)ceilf(h * k)};
    c.px = calloc((size_t)c.w * (size_t)c.h, 8);
    return c;
}
static void guide_put(const GuiCanvas *c, const GuiCanvas *from, float x, float y) {   /* its upper left corner, in c's dots */
    int x0 = (int)floorf(x + 0.5f), y0 = (int)floorf(y + 0.5f);
    for (int v = 0; from->px && v < from->h; v++) for (int u = 0; u < from->w; u++) {
        const u16 *p = from->px + ((size_t)v * (size_t)from->w + (size_t)u) * 4;
        int to_x = x0 + u, to_y = y0 + v;
        if (!p[3] || to_x < 0 || to_y < 0 || to_x >= c->w || to_y >= c->h) continue;
        const float dot[3] = {(float)p[0] / 65535, (float)p[1] / 65535, (float)p[2] / 65535};
        gui_put(c->px + ((size_t)to_y * (size_t)c->w + (size_t)to_x) * 4, dot, (float)p[3] / 65535, 0);
    }
}
static void guide_dark(const GuiCanvas *c, float k) {   /* the stripes under the stage page's players */
    const Paint dark = paint(0x0F1013), stripe = paint(0x1E2025);
    for (int v = 0; v < c->h; v++) for (int u = 0; u < c->w; u++) {
        float way = fmodf(((float)(u + v) + 1) / k, 24), a = slice_unit(0.5f + (6 - fabsf(way - 6)) * 0.7071f * k) + slice_unit(0.5f + (6 - fabsf(way - 30)) * 0.7071f * k);
        u16 *to = c->px + ((size_t)v * (size_t)c->w + (size_t)u) * 4;
        gui_put(to, &dark.r, 1, 0);
        gui_put(to, &stripe.r, a, 0);
    }
}
static void guide_glass(const GuiCanvas *c, float k, int rgb) { half_ground(c, 0, rgb, k * GUIDE_PIC_H / HALF_S); }   /* all of it as the upper part of a player's half */
static void guide_fighter(const GuiCanvas *c, float k, int number, float x, float y, float z) {   /* as on their half, that half's corner at x, y, z as large */
    GuiTex who = half_fighter(number, 0);
    if (who.px) {
        GuiAt at = {k * z, 0, 0, k * z, x * k, y * k};
        float px, py, size = half_place(number, 0, &px, &py), w = (float)who.w * size;
        px += w / 2; py += (float)who.h * size / 2;
        half_smaller(&who, size * z * k);
        new_picture(c, at, px + 16, py + 16, w, &who, 0x140810, 0.373f, 0);
        new_picture(c, at, px, py, w, &who, -1, 1, 0);
    }
    free(who.px);
}
static void guide_plate(const GuiCanvas *c, GuiAt at, float x, float y, float w, float h, unsigned rgb) {   /* slanted, on a black edge */
    float lean = h * SLICE_LEAN;
    SHAPE(c, at, 0x000000, x + lean - 4, y - 4, x + w + lean + 5, y - 4, x + w + 4, y + h + 4, x - 5, y + h + 4);
    SHAPE(c, at, rgb, x + lean, y, x + w + lean, y, x + w, y + h, x, y + h);
}
static void guide_text(const GuiCanvas *c, GuiAt at, float x, float y, float size, float room, int how, unsigned rgb, const char *t) {
    gui_text(c, at, x, y, room > 0 ? new_size(t, size, room, how) : size, 0, how, letters(rgb), 1, t);
}
static void guide_lock(const GuiCanvas *c, GuiAt at, float x, float y, float w) { new_picture(c, at, x, y, w, gui_tex(page_arc(ARC_LOCK), "icon_other_lock_00^t"), -1, 1, 0); }

static void guide_set(const GuiCanvas *c, float k) {        /* 1: two of three games are won */
    static const char *const GAME[3] = {"Game 1", "Game 2", "Game 3"}, *const WHO[3] = {"You win!", "Opponent wins", "You win!"};
    GuiAt at = {k, 0, 0, k, 0, 0};
    const float z = GUIDE_PIC_W / 1920.0f;
    SetBoard n;
    guide_dark(c, k);
    memset(&n, 0, sizeof n);
    n.number[0] = GUIDE_MARIO; n.number[1] = GUIDE_SONIC; n.wins[0] = 2; n.wins[1] = 1; n.rating[0] = 1532; n.rating[1] = 1498;
    snprintf(n.name[0], sizeof n.name[0], "You"); snprintf(n.name[1], sizeof n.name[1], "Opponent");
    for (int i = 1; i >= 0; i--) {                          /* (the left one has the line between them) */
        const BoardCell *q = &CELL_3[i ? SLICE_HALF_2 : SLICE_HALF_1];
        GuiCanvas half = guide_piece(q->w, q->h, k * z);
        if (half.px) half_player(&half, &n, i, k * z);
        guide_put(c, &half, q->sx * z * k, 0);
        free(half.px);
    }
    for (int i = 0; i < 3; i++) {
        float x = 52 + 340 * (float)i;
        guide_plate(c, at, x, 322, 300, 266, i == 1 ? 0x2A2D33 : 0x3A3222);
        guide_text(c, at, x + 186, 356, 38, 260, TEXT_MIDDLE, 0xFFFFFF, GAME[i]);
        hud_star(c, gui_in(at, x + 170, 456, 0, 3.2f, 3.2f), i != 1);
        guide_text(c, at, x + 155, 554, 33, 268, TEXT_MIDDLE, i == 1 ? 0xB8BCC4 : GUIDE_GOLD, WHO[i]);
    }
}
static void guide_locked(const GuiCanvas *c, float k) {     /* 2: the same fighter in every game */
    static const char *const GAME[3] = {"Game 1", "Game 2", "Game 3"};
    GuiAt at = {k, 0, 0, k, 0, 0};
    guide_glass(c, k, half_own(GUIDE_LINK));
    guide_fighter(c, k, GUIDE_LINK, -130, 0, 1.55f);
    for (int i = 0; i < 3; i++) {
        float x = 624 - 28 * (float)i, y = 60 + 180 * (float)i;
        guide_plate(c, at, x, y, 436, 140, 0x24272D);
        guide_text(c, at, x + 40, y + 70, 44, 170, TEXT_LEFT, 0xFFFFFF, GAME[i]);
        new_picture(c, at, x + 282, y + 68, 96, ranking_icon(GUIDE_LINK), -1, 1, 0);
        guide_lock(c, at, x + 384, y + 70, 84);
    }
}
static void guide_rules(const GuiCanvas *c, float k) {      /* 3: three stocks, the clock, no items */
    static const char *const RULE[3] = {"Stocks", "Time limit", "Items"};
    GuiAt at = {k, 0, 0, k, 0, 0};
    guide_dark(c, k);
    for (int i = 0; i < 3; i++) {
        float x = 24 + 346 * (float)i;
        guide_plate(c, at, x, 92, 310, 440, 0x24272D);
        SHAPE(c, at, GUIDE_GOLD, x + 72 * SLICE_LEAN, 460, x + 310 + 72 * SLICE_LEAN, 460, x + 310, 532, x, 532);
        guide_text(c, at, x + 160, 497, 42, 290, TEXT_MIDDLE, 0x14161A, RULE[i]);
    }
    for (int i = 0; i < 3; i++) new_picture(c, at, 24 + 92 + 92 * (float)i, 345, 88, ranking_icon(GUIDE_MARIO), -1, 1, 0);
    guide_text(c, at, 24 + 205, 210, 150, 0, TEXT_MIDDLE | TEXT_ULTRA, 0xFFFFFF, "3");
    guide_text(c, at, 370 + 194, 280, 120, 280, TEXT_MIDDLE | TEXT_ULTRA, 0xFFFFFF, "7:00");
    {   /* a crate, crossed out */
        const float x = 716 + 87, y = 164, s = 216;
        SHAPE(c, at, 0x3E2A14, x - 6, y - 6, x + s + 6, y - 6, x + s + 6, y + s + 6, x - 6, y + s + 6);
        SHAPE(c, at, 0xA8743A, x, y, x + s, y, x + s, y + s, x, y + s);
        for (int i = 1; i < 4; i++) { float fronty = y + s * (float)i / 4; SHAPE(c, at, 0x6E4820, x, fronty - 2, x + s, fronty - 2, x + s, fronty + 2, x, fronty + 2); }
        SHAPE(c, at, 0xC89150, x, y + 8, x + 26, y, x + s, y + s - 26, x + s, y + s, x + s - 26, y + s, x, y + 26);
        SHAPE(c, at, 0xC89150, x, y, x + s, y, x + s, y + 24, x, y + 24);
        SHAPE(c, at, 0xC89150, x, y + s - 24, x + s, y + s - 24, x + s, y + s, x, y + s);
        SHAPE(c, at, 0xC89150, x, y, x + 24, y, x + 24, y + s, x, y + s);
        SHAPE(c, at, 0xC89150, x + s - 24, y, x + s, y, x + s, y + s, x + s - 24, y + s);
        new_mark(c, at, x + s / 2, y + s / 2, 210, 0, MARK_RED);
    }
}
/* The stages as the stage page has them, with who struck or took them */
static void guide_slices(const GuiCanvas *c, float k, int n, const char *title, const GuideMark *mark) {
    GuiAt at = {k, 0, 0, k, 0, 0};
    const float lean = GUIDE_SLICE_H * SLICE_LEAN, gap = 14, wide = (GUIDE_PIC_W - 44 - lean - gap * (float)(n - 1)) / (float)n, h = GUIDE_SLICE_H;
    guide_dark(c, k);
    SHAPE(c, at, 0x0D0D0D, 260, 0, 858, 0, 836, 74, 282, 74);
    guide_text(c, at, GUIDE_PIC_W / 2.0f, 38, 40, 520, TEXT_MIDDLE, 0xFFFFFF, title);
    for (int i = 0; i < n; i++) {
        const float x = 22 + (wide + gap) * (float)i, mid = (wide + lean) / 2;
        const float edge[] = {lean, 0, lean + wide, 0, wide, h, 0, h};
        const GuideMark *m = &mark[i];
        GuiCanvas all = guide_piece(wide + lean, h, k), cut = guide_piece(wide + lean, h, k);
        GuiAt own = {k, 0, 0, k, 0, 0}, page = {k, 0, 0, k, x * k, GUIDE_SLICE_TOP * k};
        if (m->is == GUIDE_TAKEN) SHAPE(c, page, GUIDE_GOLD, lean - 7, -9, lean + wide + 10, -9, wide + 7, h + 9, -10, h + 9);
        if (all.px && cut.px && pg.stage[i].px) {
            slice_enlarge(&all, &pg.stage[i], 1);
            for (size_t j = 0; m->is != GUIDE_OPEN && m->is != GUIDE_TAKEN && j < (size_t)all.w * (size_t)all.h * 4; j++) if (j % 4 < 3) all.px[j] = (u16)(all.px[j] / 5);
            shape_of(&cut, &all, own, edge, 4);
            guide_put(c, &cut, x * k, GUIDE_SLICE_TOP * k);
        } else shape(c, page, edge, 4, GUIDE_SLATE);
        free(all.px); free(cut.px);
        for (int j = 0; j < 2; j++) {
            const char *t = SLICE_NAME[i][j];
            if (t) guide_text(c, page, 38 * SLICE_LEAN + wide / 2 + (j ? -3 : 3), h - (SLICE_NAME[i][1] ? j ? 28 : 60 : 40), 28, wide - 14, TEXT_MIDDLE | TEXT_BOLD | TEXT_EDGE, 0xFFFFFF, t);
        }
        if (m->is == GUIDE_STRUCK || m->is == GUIDE_TAKEN) new_mark(c, page, mid, 160, 128, m->is == GUIDE_TAKEN, m->is == GUIDE_TAKEN ? MARK_WHITE : MARK_RED);
        if (m->is == GUIDE_SHUT) guide_lock(c, page, mid, 160, 104);
        if (m->who) {
            float room = wide - 16, w = gui_text_wide(m->who, 30, 0) + 28, left = mid - 16 - (w > room ? room : w) / 2;
            guide_plate(c, page, left, 262, w > room ? room : w, 44, m->rgb);
            guide_text(c, page, left + (w > room ? room : w) / 2 + 3, 285, 30, room - 18, TEXT_MIDDLE, m->rgb == GUIDE_GOLD ? 0x14161A : 0xFFFFFF, m->who);
        }
    }
}
static void guide_first(const GuiCanvas *c, float k) {      /* 4: the starters; one strike, two, and the pick */
    static const GuideMark MARK[RS_STARTERS] = {{GUIDE_STRUCK, "Second", GUIDE_OTHER}, {GUIDE_STRUCK, "First", GUIDE_FIRST}, {GUIDE_TAKEN, "First", GUIDE_FIRST},
        {GUIDE_STRUCK, "Second", GUIDE_OTHER}, {GUIDE_OPEN}};
    guide_slices(c, k, RS_STARTERS, "Game 1: five stages", MARK);
}
static void guide_next(const GuiCanvas *c, float k) {       /* 5: all six; two bans, a stage that is shut, and the pick */
    static const GuideMark MARK[RS_STAGES] = {{GUIDE_STRUCK, "Winner", GUIDE_FIRST}, {GUIDE_OPEN}, {GUIDE_SHUT, "Won here", GUIDE_SLATE}, {GUIDE_TAKEN, "Loser", GUIDE_OTHER},
        {GUIDE_STRUCK, "Winner", GUIDE_FIRST}, {GUIDE_OPEN}};
    guide_slices(c, k, RS_STAGES, "Games 2 and 3: all six stages", MARK);
}
static void guide_vote(const GuiCanvas *c, float k) {       /* 6: the set's own menu, this player's and the other's */
    static const char *const WHOSE[2] = {"You", "Opponent"};
    GuiAt at = {k, 0, 0, k, 0, 0};
    const float z = 1.24f;
    guide_dark(c, k);
    for (int i = 0; i < 2; i++) {
        float x = 24 + 560 * (float)i;
        SetMenuView n;
        memset(&n, 0, sizeof n);
        n.up = n.popup = 1; n.game = 2; n.vote.row = SET_MENU_VOTE; n.vote.vote = i ? SET_MENU_AGREE : SET_MENU_CAN; n.vote.secs = 12; n.vote.ping = 48; n.vote.wins = !i; n.vote.losses = i;
        guide_plate(c, at, x + 120, 22, 270, 52, i ? GUIDE_OTHER : GUIDE_FIRST);
        guide_text(c, at, x + 259, 49, 36, 240, TEXT_MIDDLE, 0xFFFFFF, WHOSE[i]);
        GuiCanvas menu = guide_piece(MENU_W, MENU_H, k * z);
        if (menu.px) menu_picture(&menu, &n, k * z);
        guide_put(c, &menu, x * k, 94 * k);
        SHAPE(c, at, 0x969696, x + 510, 104, x + 517, 104, x + 517, 594, x + 510, 594);   /* (it stands at the screen's edge: that side is open) */
        free(menu.px);
    }
}
static void guide_rating(const GuiCanvas *c, float k) {     /* 7: a rating for each fighter; only the one played moves */
    static const struct { int number; const char *rating; } ROW[3] = {{GUIDE_MARIO, "1548"}, {GUIDE_FOX, "1410"}, {GUIDE_SONIC, "1365"}};
    GuiAt at = {k, 0, 0, k, 0, 0};
    guide_glass(c, k, half_own(GUIDE_MARIO));
    guide_fighter(c, k, GUIDE_MARIO, -290, 20, 1.6f);
    for (int i = 0; i < 3; i++) {
        float x = 610 - 28 * (float)i, y = 60 + 180 * (float)i;
        guide_plate(c, at, x, y, 450, 140, i ? 0x24272D : GUIDE_GOLD);
        new_picture(c, at, x + 82, y + 68, 100, ranking_icon(ROW[i].number), -1, 1, 0);
        guide_text(c, at, x + 152, y + 70, 72, 0, TEXT_LEFT | TEXT_ULTRA, i ? 0xB8BCC4 : 0x14161A, ROW[i].rating);
        if (i) continue;
        SHAPE(c, at, 0x14161A, x + 374, y + 62, x + 406, y + 30, x + 438, y + 62);
        guide_text(c, at, x + 404, y + 92, 42, 0, TEXT_MIDDLE | TEXT_ULTRA, 0x14161A, "+16");
    }
}
static void guide_picture(const GuiCanvas *c, int page, float k) {
    static void (*const DRAW[SET_GUIDE_PAGES])(const GuiCanvas *, float) = {guide_set, guide_locked, guide_rules, guide_first, guide_next, guide_vote, guide_rating};
    DRAW[page](c, k);
    for (size_t i = 0; i < (size_t)c->w * (size_t)c->h; i++) if (c->px[i * 4 + 3] != 65535) {   /* (what the archive hasn't: the plain panel shows) */
        const Paint plain = paint(GUIDE_PLAIN);
        float a = (float)c->px[i * 4 + 3] / 65535;
        for (int j = 0; j < 3; j++) c->px[i * 4 + (size_t)j] = (u16)((float)c->px[i * 4 + (size_t)j] * a + (&plain.r)[j] * (1 - a) * 65535);
        c->px[i * 4 + 3] = 65535;
    }
}

/* ---- a page ---- */
static void guide_book(const GuiCanvas *c, GuiAt at, float x, float y) {
    for (int s = -1; s < 2; s += 2) {
        #define X(v) (x + (float)s * (v))
        SHAPE(c, at, 0xFFFFFF, x, y + 6, X(8), y, X(36), y, X(36), y + 42, X(8), y + 42, x, y + 48);
        SHAPE(c, at, 0xFFFFFF, X(36), y + 5, X(41), y + 5, X(41), y + 48, X(4), y + 48, X(4), y + 44, X(36), y + 44);
        #undef X
    }
    SHAPE(c, at, 0xD65200, x - 1.5f, y + 4, x + 1.5f, y + 4, x + 1.5f, y + 50, x - 1.5f, y + 50);
}
static void guide_dot(const GuiCanvas *c, GuiAt at, float x, float y, float r, unsigned rgb) {
    float xy[48];
    for (int i = 0; i < 24; i++) { xy[2 * i] = x + r * cosf(6.2831853f * (float)i / 24); xy[2 * i + 1] = y + r * sinf(6.2831853f * (float)i / 24); }
    shape(c, at, xy, 24, rgb);
}
static void guide_line(const GuiCanvas *c, GuiAt at, float y, const char *t) {
    const unsigned ink = letters(0x323232);
    const float size = new_size(t, 46, 1560, 0), gap = size * 1.5f;
    const char *key = strstr(t, " + ");
    char first[64];
    if (!key) { gui_text(c, at, 960, y, size, 0, TEXT_MIDDLE, ink, 1, t); return; }
    snprintf(first, sizeof first, "%.*s", (int)(key - t), t);
    float a = gui_text_wide(first, size, 0), x = 960 - (a + gap + gui_text_wide(key + 3, size, 0)) / 2;
    gui_text(c, at, x, y, size, 0, TEXT_LEFT, ink, 1, first);
    gui_key_in(c, at, x + a + gap / 2, y, size, 1, 0xE0EF, ink);
    gui_text(c, at, x + a + gap, y, size, 0, TEXT_LEFT, ink, 1, key + 3);
}
static void guide_page(const GuiCanvas *c, int page, float k) {
    GuiAt at = {k, 0, 0, k, 0, 0};
    const unsigned orange = 0xF78422, dark = 0xE65C00, grey = letters(0x969696);
    for (size_t i = 0; i < (size_t)c->w * (size_t)c->h; i++) {
        for (size_t j = 0; j < 3; j++) c->px[i * 4 + j] = gui_linear[guide_kept.ground[i * 3 + j]];
        c->px[i * 4 + 3] = 65535;
    }
    SHAPE(c, at, orange, 346, 0, 1574, 0, 1530, 90, 390, 90);
    SHAPE(c, at, 0xD65200, 390, 0, 1530, 0, 1486, 90, 434, 90);
    guide_book(c, at, 484, 20);
    gui_text(c, at, 980, 46, new_size(GUIDE[page].title, 46, 900, 0), 0, TEXT_MIDDLE, 0xFFFFFF, 1, GUIDE[page].title);
    const float x = GUIDE_PIC_X, y = GUIDE_PIC_Y, r = x + GUIDE_PIC_W, b = y + GUIDE_PIC_H;
    SHAPE(c, at, orange, x - 8, y - 8, r + 8, y - 8, r + 8, b + 8, x - 8, b + 8);
    GuiCanvas pic = {NULL, (int)floorf(r * k + 0.5f) - (int)floorf(x * k + 0.5f), (int)floorf(b * k + 0.5f) - (int)floorf(y * k + 0.5f)};
    pic.px = calloc((size_t)pic.w * (size_t)pic.h, 8);
    if (pic.px) { guide_picture(&pic, page, k); guide_put(c, &pic, x * k, y * k); }
    else SHAPE(c, at, GUIDE_PLAIN, x, y, r, y, r, b, x, b);
    free(pic.px);
    for (int i = 0; i < 2; i++) guide_line(c, at, (float)(848 + 64 * i), GUIDE[page].line[i]);
    if (page + 1 < SET_GUIDE_PAGES) SHAPE(c, at, dark, 1839, 843, 1878, 879, 1839, 915);
    if (page) SHAPE(c, at, dark, 81, 843, 42, 879, 81, 915);
    gui_text(c, at, 31, 1046, 34, 0, TEXT_LEFT, grey, 1, "Ranked");
    for (int i = 0; i < SET_GUIDE_PAGES; i++) guide_dot(c, at, 960 + ((float)i - (SET_GUIDE_PAGES - 1) / 2.0f) * 30, 1043, i == page ? 9 : 6, i == page ? dark : 0xAAAAAE);
    gui_text(c, at, 1896, 1046, 34, 0, TEXT_RIGHT | TEXT_BOLD, grey, 1, "Back");
    gui_key_in(c, at, 1896 - gui_text_wide("Back", 34, TEXT_BOLD) - 28, 1045, 30, 1, 0xE0E1, grey);
}
static int guide_slot(int page, float k) {   /* (page_lock held) which one has it; k 0: of any size */
    for (int i = 0; i < GUIDE_SLOTS; i++) if (guide.slot[i].px && guide.slot[i].page == page && (k == 0 || guide.slot[i].k == k)) return i;
    return -1;
}
static int guide_live(void) { return !guide.bad && GetTickCount64() - guide.seen < 250; }   /* (page_lock held) */
static void guide_tag_step(void) {
    AcquireSRWLockExclusive(&page_lock);
    float k = guide_tag.want_k;
    int front = guide_tag.front, to = front == 0, due = guide_live() && k > 0 && guide_tag.used == front && (front < 0 || guide_tag.k[front] != k);
    ReleaseSRWLockExclusive(&page_lock);
    if (!due) return;
    GuiCanvas c = guide_piece(GUIDE_TAG_W, GUIDE_TAG_H, k);
    GuiAt at = {k, 0, 0, k, 0, 0};
    u8 *px = c.px ? malloc((size_t)c.w * (size_t)c.h * 4) : NULL;
    if (px) {   /* (as ranking_tag) */
        SHAPE(&c, at, 0x0D0D0D, 0, 0, GUIDE_TAG_W, 0, GUIDE_TAG_W, 54, 24, 54);
        gui_key(&c, at, 58, 27, 42, 1, 0xE0E6);
        gui_text(&c, at, 90, 28, 30, 130, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, "Rules");
        ranking_dots(&c, px);
    }
    free(c.px);
    AcquireSRWLockExclusive(&page_lock);
    if (px) {
        free(guide_tag.px[to]);     /* (not the one in use) */
        guide_tag.px[to] = px; guide_tag.w[to] = c.w; guide_tag.h[to] = c.h; guide_tag.k[to] = k; guide_tag.made[to] = ++guide_tag.version; guide_tag.front = to;
    }
    else guide_tag.want_k = 0;      /* (no memory: asked again with the next frame) */
    ReleaseSRWLockExclusive(&page_lock);
}
static void guide_step(void) {      /* (its thread) one page a call: the one wanted, then those beside it */
    int page = -1, to = -1, want[3];
    guide_tag_step();
    AcquireSRWLockExclusive(&page_lock);
    float k = guide.want_k;
    if (guide_live() && k > 0) {
        want[0] = guide.page; want[1] = guide.open ? guide.page + 1 : -1; want[2] = guide.open ? guide.page - 1 : -1;
        for (int i = 0; i < 3 && page < 0; i++) if (want[i] >= 0 && want[i] < SET_GUIDE_PAGES && guide_slot(want[i], k) < 0) page = want[i];
        for (int i = 0; i < GUIDE_SLOTS && page >= 0; i++) {   /* (an empty one, or one not in use that isn't wanted) */
            int keep = i == guide.used;
            for (int j = 0; j < 3; j++) keep |= guide.slot[i].px && guide.slot[i].page == want[j] && guide.slot[i].k == k;
            if (!keep && (to < 0 || !guide.slot[i].px)) to = i;
        }
    }
    ReleaseSRWLockExclusive(&page_lock);
    if (page < 0 || to < 0) return;
    ULONGLONG start = GetTickCount64();
    GuiCanvas c = {NULL, (int)(1920 * k + 0.5f), (int)(1080 * k + 0.5f)};
    size_t dots = (size_t)c.w * (size_t)c.h;
    const char *wrong = NULL;
    u8 *px = malloc(dots * 4);
    c.px = px ? malloc(dots * 8) : NULL;
    if (c.px && guide_ground(c.w, c.h, k)) { guide_page(&c, page, k); ranking_dots(&c, px); }
    else wrong = "no memory";
    free(c.px);
    if (wrong) { free(px); os_log("[guide] Ranked's tutorial can't be drawn: %s\n", wrong); }
    else os_log("[guide] page %d is drawn, %d x %d, in %llu ms\n", page + 1, c.w, c.h, GetTickCount64() - start);
    AcquireSRWLockExclusive(&page_lock);
    if (wrong) guide.bad = 1;
    else if (guide.used == to) free(px);   /* (turned back to the page that was to go, meanwhile: again, into another) */
    else {
        free(guide.slot[to].px);
        guide.slot[to].px = px; guide.slot[to].page = page; guide.slot[to].w = c.w; guide.slot[to].h = c.h; guide.slot[to].k = k;
        guide.slot[to].made = ++guide.version;
    }
    ReleaseSRWLockExclusive(&page_lock);
}

void set_guide_show(int page, int open) {
    AcquireSRWLockExclusive(&page_lock);
    guide.seen = GetTickCount64();
    if (open && !guide.open) guide.open_at = guide.seen;
    guide.page = page; guide.open = open;
    page_wake();
    ReleaseSRWLockExclusive(&page_lock);
}
int set_guide_there(void) {
    AcquireSRWLockShared(&page_lock);
    int there = guide_live() && book.state >= 0 && guide_slot(0, 0) >= 0;
    ReleaseSRWLockShared(&page_lock);
    return there;
}
int set_guide_up(void) {
    AcquireSRWLockShared(&page_lock);
    int up = guide_live() ? 1 + guide.open : 0;
    ReleaseSRWLockShared(&page_lock);
    return up;
}
int set_guide_draw(float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, x0 = floorf((w - 1920 * s) / 2), y0 = floorf((h - 1080 * s) / 2);
    if (s < 0.1f) return 0;
    AcquireSRWLockExclusive(&page_lock);
    guide.want_k = s < GUIDE_MOST ? s : GUIDE_MOST;
    int up = guide_live() && guide.open, at = guide_slot(guide.page, guide.want_k);
    if (at < 0) at = guide_slot(guide.page, 0);
    if (at < 0) at = guide.used;    /* (the page before, until this one is there) */
    if (up) guide.used = at;
    ULONGLONG since = GetTickCount64() - guide.open_at;
    ReleaseSRWLockExclusive(&page_lock);
    if (!up || at < 0) return 0;    /* (from here on: the one in use changes on this thread alone) */
    const u8 *px = guide.slot[at].px;
    unsigned pw = (unsigned)guide.slot[at].w, ph = (unsigned)guide.slot[at].h, version = GUIDE_VERSION + (guide.slot[at].made & 0xFFFFF);
    unsigned a = since < GUIDE_IN_MS ? (unsigned)(255 * since / GUIDE_IN_MS) : 255;
    if (guide.shown && guide.shown != version) {   /* (two pages differ in these places alone; of another size: it is sent whole) */
        static const struct { int x, y, w, h; } PLACE[] = {{380, 0, 1160, 92}, {392, 112, 1136, 647}, {30, 806, 1860, 146}, {840, 1024, 240, 40}};
        OvlPart part[4];
        for (int i = 0; i < 4; i++) {
            float k = guide.slot[at].k;
            part[i].x = (unsigned)((float)PLACE[i].x * k); part[i].y = (unsigned)((float)PLACE[i].y * k);
            part[i].w = (unsigned)ceilf((float)PLACE[i].w * k) + 1; part[i].h = (unsigned)ceilf((float)PLACE[i].h * k) + 1;
        }
        ovl_image_changed(version, guide.shown, part, 4);
    }
    guide.shown = version;
    ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, a));   /* (beside the 16 : 9) */
    ovl_image_tint(px, pw, ph, version, 0, 0, (float)pw, (float)ph, x0, y0, 1920 * s, 1080 * s, OVL_RGBA(255, 255, 255, a), 1);
    return 1;
}
int set_guide_tag_draw(float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, x0 = floorf((w - 1920 * s) / 2), y0 = floorf((h - 1080 * s) / 2);
    if (s < 0.1f) return 0;
    AcquireSRWLockExclusive(&page_lock);
    guide_tag.want_k = s < 2 ? s : 2;
    int at = guide_tag.used = guide_tag.front, there = at >= 0 && guide_live() && !guide.open;
    ReleaseSRWLockExclusive(&page_lock);
    if (!there) return 0;           /* (from here on: the one in use changes on this thread alone) */
    float pw = (float)guide_tag.w[at], ph = (float)guide_tag.h[at], tw = pw / guide_tag.k[at] * s;
    ovl_image_tint(guide_tag.px[at], (unsigned)guide_tag.w[at], (unsigned)guide_tag.h[at], GUIDE_TAG_VERSION + (guide_tag.made[at] & 0xFFFFF), 0, 0, pw, ph,
                   floorf(x0 + 1920 * s - tw + 0.5f), y0, tw, ph / guide_tag.k[at] * s, 0xFFFFFFFFu, 1);
    return 1;
}
