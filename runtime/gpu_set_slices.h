/* The stage page in its third look (gpu_set.h SetBoard.look 3), a part of gpu_set_pictures.c: the whole page is
 * drawn here, the game's own stage select runs unseen under it. Above, the two players as two halves side by side, each in
 * their fighter's own colour with the Smash menu's glass pattern, their games won as medals on the line between them, their tags and
 * ratings on a strip; below, the stages as slanted slices, the one under the cursor wider; at the bottom what is to be done.
 * The page's thread draws the pieces (CELL_3), the slices' places are worked out in every frame (slices_places), so they move.
 * The pictures and letters are the player's own game's; the colours are picked by hand, one for each fighter. */

#define SLICE_LEAN 0.155f           /* how far the stages lean: to the left, for each dot down */
enum { HALF_H = 478, HALF_S = 374, SLICE_TOP = 504, SLICE_LOW = 984, SLICE_H = SLICE_LOW - SLICE_TOP, SLICE_X0 = 22, SLICE_X1 = 1898, SLICE_GAP = 12, SLICE_APART = 18, SAY_Y = 1041 };
enum { SLICE_MEDAL = 156, SLICE_MEDAL_Y = 262 };
enum { SLICE_PIC_W = 492, SLICE_PIC_H = 384 };   /* a stage's picture in the atlas; it is drawn 1.25 times as large */
#define SLICE_ZOOM ((float)SLICE_H / SLICE_PIC_H)
#define HALF_X 960.0f               /* where the halves meet */
static float half_medal(int i) { return HALF_X + (i ? 98.0f : -98.0f); }

#define ROW_3(first, across, x, y, w, h) [first] = {x, y, w, h}, [first + 1] = {(x) + ((w) + 2) * (1 % (across)), (y) + ((h) + 2) * (1 / (across)), w, h}, \
    [first + 2] = {(x) + ((w) + 2) * (2 % (across)), (y) + ((h) + 2) * (2 / (across)), w, h}, [first + 3] = {(x) + ((w) + 2) * (3 % (across)), (y) + ((h) + 2) * (3 / (across)), w, h}, \
    [first + 4] = {(x) + ((w) + 2) * (4 % (across)), (y) + ((h) + 2) * (4 / (across)), w, h}, [first + 5] = {(x) + ((w) + 2) * (5 % (across)), (y) + ((h) + 2) * (5 / (across)), w, h}
enum { DIGIT_W = 40, DIGIT_STEP = 25, CLOCK_X = 1869, CLOCK_Y = 40 };   /* the time's digits; where their middle is */
static const BoardCell CELL_3[CELLS_3] = {   /* as CELL_2; the pieces both looks have are drawn by its code */
    [SLICE_HALF_1] = {0, 0, 1010, 484, 0, 0}, [SLICE_HALF_2] = {1012, 0, 1010, 484, 910, 0},
    ROW_3(SLICE_PIC, 4, 0, 486, SLICE_PIC_W, SLICE_PIC_H),
    ROW_3(SLICE_SMALL, 6, 0, 1258, 300, 84), ROW_3(SLICE_LARGE, 4, 0, 1430, 500, 84),
    [SLICE_SAY] = {0, 1602, 1300, 66, 310, 1008}, [NEW_HINT] = {1302, 1602, 440, 66, 20, 1008}, [NEW_CLOCK] = {1744, 1602, 130, 80, 1790, 0}, [SLICE_WHITE] = {1876, 1602, 8, 8}, [SLICE_OUT] = {1738, 1756, 250, 80, 1670, 0},
    [NEW_TOP] = {0, 1670, 712, 58, 604, 0}, [NEW_CROSS] = {1876, 1612, 140, 140}, [SLICE_NOTE] = {714, 1670, 250, 84}, [SLICE_TAB_1] = {966, 1670, 250, 42}, [SLICE_TAB_2] = {1218, 1670, 250, 42},
    [SLICE_DIGIT] = {1470, 1684, DIGIT_W, 60}, {1510, 1684, DIGIT_W, 60}, {1550, 1684, DIGIT_W, 60}, {1590, 1684, DIGIT_W, 60}, {1630, 1684, DIGIT_W, 60},
                    {1670, 1684, DIGIT_W, 60}, {1710, 1684, DIGIT_W, 60}, {1750, 1684, DIGIT_W, 60}, {1790, 1684, DIGIT_W, 60}, {1830, 1684, DIGIT_W, 60},
    [NEW_PLATE] = {0, 1756, 512, 77, 1408, 1003},
    [NEW_RAYS] = {642, 1756, 340, 340}, [NEW_POINT] = {984, 1756, 240, 240}, [NEW_RING] = {1226, 1756, 240, 240}, [NEW_SPARK] = {1468, 1756, 96, 96}, [NEW_WAS] = {1566, 1756, 170, 180},
    [SLICE_AGAIN] = {642, 1756, 1094, 136, 413, 632},   /* (in the point's place: a drawn game has none) */
    [SLICE_END] = {0, 2098, 2024, 1400},   /* (in the window's and the menu's place: a set that is over has neither) */
    [NEW_WINDOW] = {0, 2098, 1420, 840, 250, 122}, [NEW_MENU] = {1422, 2098, MENU_W, MENU_H, MENU_X, MENU_Y}};
enum { BOARD_W_3 = 2024, BOARD_H_3 = 1854, BOARD_H_3_POINT = 2098, BOARD_H_3_MENU = 2512 /* (as soon as there can be one: a taller picture is sent whole) */, BOARD_H_3_ASK = 2940, BOARD_H_3_END = 3500 };

/* By set_fighters.h's numbers: the fighter's colour (one that says who it is, from the first costume), and where the large
 * picture goes on the left half (its scale in thousandths, its upper left corner): the head is on one place for all of them */
static const struct { int rgb, scale, x, y; } HALF_OF[] = {
    {0xCE161E, 518, 238, -25}, {0x925428, 388, 64, 29}, {0x2480C4, 550, -244, -121}, {0xE87818, 561, 14, -64}, {0x186896, 561, -291, 29}, {0x46AA3C, 442, 127, 60},
    {0xF070A0, 396, 242, 36}, {0xDE842C, 456, 129, 25}, {0xF6C414, 460, 230, -21}, {0x1E9634, 493, 38, 43}, {0xDC362C, 479, 165, 48}, {0x383A9C, 573, -294, 46},
    {0xF48EB8, 392, 212, 29}, {0xF67CA8, 596, -183, -85}, {0xF8A01A, 602, 85, -10}, {0x46822C, 404, -59, -92}, {0x689EE8, 489, 99, 12}, {0x4C609C, 534, -146, 9},
    {0xCE64A8, 540, -256, 41}, {0x8CA0B8, 508, 247, 39}, {0xFAD646, 404, 261, 9}, {0x2C5CC8, 513, -4, -16}, {0x3458BE, 556, -510, 10}, {0x2C469A, 578, -568, 41},
    {0x58A232, 590, -110, -3}, {0x62327A, 573, -331, 27}, {0x8054B0, 529, -164, 27}, {0xCA3622, 590, 87, -74}, {0x264AA8, 573, -150, -17}, {0x787E88, 534, 221, -15},
    {0x3C3CA4, 465, 42, -184}, {0x5CACEA, 567, -181, -85}, {0x543C70, 573, -378, -83}, {0x2896DC, 545, -256, 13}, {0xEABC18, 433, 90, 39}, {0x5E726A, 513, -336, 34},
    {0x3E62AC, 550, -185, 13}, {0xDA2C2C, 573, -33, 62}, {0xD24624, 513, 38, 3}, {0xF4B830, 460, 61, 10}, {0x1C54D6, 474, 59, 41}, {0xD63824, 534, 35, 18},
    {0x7AB232, 474, 122, -17}, {0x346EBE, 584, 90, 4}, {0xA09692, 665, -146, 76}, {0x5EBA46, 469, 151, 32}, {0x68548E, 513, -49, 27}, {0xD43A38, 474, 212, -13},
    {0x2482E2, 550, 216, 39}, {0x6EBCD6, 550, -16, 34}, {0x54C4CE, 584, -5, 13}, {0x3AA850, 540, 139, 22}, {0x3C64BE, 608, 92, -38}, {0x4CB270, 518, -529, -224},
    {0xFCCE14, 417, 200, 29}, {0x684286, 596, -230, -34}, {0xCE2E2A, 578, 64, -196}, {0xF49426, 590, 139, 15}, {0xB06838, 671, 195, -327}, {0x949CB0, 556, -103, 32},
    {0xD6241C, 567, -99, 20}, {0x4A547A, 545, 97, -67}, {0x647CAC, 524, -477, 27}, {0x802456, 561, -482, -52}, {0x304C8E, 596, -174, -196}, {0xFA7814, 503, 99, 25},
    {0x7C468E, 465, 78, -139}, {0x5E8E30, 513, -49, 11}, {0x984A2C, 584, -303, -3}, {0xF4C850, 493, 216, 6}, {0xCE3224, 620, 52, 12}, {0xE04838, 534, -5, 46},
    {0x346ED2, 534, 160, 34}, {0xF49424, 529, 33, 58}, {0xD42428, 408, 146, 27}, {0xBE1424, 524, -153, 22}, {0x624EB8, 518, 113, 34}, {0xE69C26, 493, 127, -114},
    {0xD02822, 408, -171, 4}, {0x36687A, 534, -230, 29}, {0xF89624, 556, -298, -149}, {0x1EA6AA, 421, 191, 50}, {0x5C6274, 561, -514, -132}, {0xE02C2C, 474, -420, 1},
    {0x8E1E32, 529, 21, 12}, {0xD62A32, 518, -106, 7}};
/* Some costumes have a picture of their own, with the head elsewhere (the other Pokemon Trainer, each Koopaling): the costumes, a bit each,
 * and where that picture goes, as in HALF_OF */
static const struct { short number, colours, scale, x, y; } HALF_ALSO[] = {
    {37, 0xAA, 573, 11, -19}, {49, 0xAA, 550, -51, 29}, {55, 0xAA, 596, -222, -198}, {57, 0x02, 590, 45, -130}, {57, 0x04, 590, 230, 52},
    {57, 0x08, 590, 197, -40}, {57, 0x10, 590, 123, -133}, {57, 0x20, 590, 117, -14}, {57, 0x40, 590, 143, -101}, {57, 0x80, 590, 49, -8},
    {61, 0xAA, 545, -486, -107}, {62, 0xAA, 524, -287, -1}, {63, 0xAA, 561, -541, -241}, {65, 0xAA, 503, 14, -78}, {75, 0xC0, 524, 26, -17},
    {76, 0x22, 518, -522, -146}, {76, 0x44, 518, -78, -158}, {76, 0x88, 518, -446, -21}, {79, 0xAA, 534, -91, -46}, {82, 0xC0, 561, -660, -47},
    {84, 0xAA, 529, -309, 37}, {85, 0x22, 518, -315, -269}, {85, 0x44, 518, -466, -394}, {85, 0x88, 518, 144, -74}};
static int half_pose(int number, int colour) {   /* which of them; -1: the one all the others have */
    for (int i = 0; colour > 0 && colour < 8 && i < (int)(sizeof HALF_ALSO / sizeof *HALF_ALSO); i++) if (HALF_ALSO[i].number == number && HALF_ALSO[i].colours >> colour & 1) return i;
    return -1;
}
/* A fighter's large picture on the left half: its scale, and its upper left corner */
static float half_place(int number, int colour, float *x, float *y) {
    int pose = half_pose(number, colour);
    *x = pose < 0 ? HALF_OF[number].x : HALF_ALSO[pose].x; *y = pose < 0 ? HALF_OF[number].y : HALF_ALSO[pose].y;
    return (float)(pose < 0 ? HALF_OF[number].scale : HALF_ALSO[pose].scale) / 1000;
}
enum { HALF_GREY = 0x70757E, HALF_BLUE = 0x1C54D6, HALF_RED = 0xCE161E, HALF_RANDOM = 0x7A3FC0 };
static int half_apart(int a, int b) {   /* how far two colours are from each other, 0..765 */
    return abs((a >> 16 & 255) - (b >> 16 & 255)) + abs((a >> 8 & 255) - (b >> 8 & 255)) + abs((a & 255) - (b & 255));
}
static int half_own(int number) { return number >= 0 && number < (int)(sizeof HALF_OF / sizeof *HALF_OF) ? HALF_OF[number].rgb : number == SET_RANDOM_FIGHTER ? HALF_RANDOM : HALF_GREY; }
/* This player always has their fighter's colour. The other has too, but one too like it is changed: to blue, or beside blue and violet to red */
static int half_colour(int i, int mine, int theirs) {
    int a = half_own(mine), b = half_own(theirs);
    if (!i || a == HALF_GREY || b == HALF_GREY || half_apart(a, b) >= 90) return i ? b : a;
    return (a & 255) > (a >> 16 & 255) + 20 && (a & 255) > (a >> 8 & 255) + 10 ? HALF_RED : HALF_BLUE;
}

static float slice_unit(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
/* The glass pattern's light at each of its dots, 0..1, its darkest and brightest hundredth left out; to free */
static float *half_glass(const GuiTex *t) {
    size_t dots = (size_t)t->w * (size_t)t->h, sum = 0, count[256] = {0};
    float *a = malloc(dots * sizeof *a), low = -1, high = 255;
    for (size_t i = 0; a && i < dots; i++) { int v = gui_shown[t->px[i * 4] >> 4]; a[i] = (float)v; count[v]++; }
    for (int v = 0; v < 256; v++) {
        sum += count[v];
        if (low < 0 && sum * 100 >= dots) low = (float)v;
        if (sum * 1000 >= dots * 997) { high = (float)v; break; }
    }
    for (size_t i = 0; a && i < dots; i++) a[i] = slice_unit((a[i] - low) / (high > low ? high - low : 1));
    return a;
}
static void half_ground(const GuiCanvas *c, int i, int rgb, float k) {
    const GuiTex *t = gui_tex(page_arc(ARC_FIGHTERS), "com_mode_bg00_melee^u");
    float *glass = t ? half_glass(t) : NULL, left = CELL_3[i ? SLICE_HALF_2 : SLICE_HALF_1].sx;
    const Paint dark = paint(0x0F1013), stripe = paint(0x1E2025);
    Paint shade[257];
    for (int q = 0; q <= 256; q++) {   /* (the shades between are mixed as they are seen, not as light) */
        float v = (float)q / 256, rest = v < 0.6f ? 0 : (v - 0.6f) / 0.4f * 0.28f, less = v < 0.6f ? 0.72f + 0.28f * v / 0.6f : 1;
        float to[3];
        for (int j = 0; j < 3; j++) {
            float a = (float)(rgb >> (16 - 8 * j) & 255) * less, b = a + (255 - a) * rest, part = b - floorf(b);
            int n = (int)b;
            to[j] = ((float)gui_linear[n] * (1 - part) + (float)gui_linear[n < 255 ? n + 1 : 255] * part) / 65535;
        }
        shade[q] = (Paint){to[0], to[1], to[2]};
    }
    for (int v = 0; v < c->h; v++) for (int u = 0; u < c->w; u++) {
        float x = left + ((float)u + 0.5f) / k, y = ((float)v + 0.5f) / k, off = x - HALF_X, s = 0.6f;
        u16 *to = c->px + ((size_t)v * (size_t)c->w + (size_t)u) * 4;
        if (i ? off < -7 : off > 9) continue;   /* (the left half has the line between them, over the right one) */
        if (glass) {
            float gx = (i ? 1920 - x : x) / 1100 * (float)t->w - 0.5f, gy = y / 550 * (float)t->h - 0.5f;
            int a = (int)floorf(gx), b = (int)floorf(gy);
            float p = gx - (float)a, q = gy - (float)b;
            #define DOT(m, n) glass[(size_t)((n) < 0 ? 0 : (n) >= t->h ? t->h - 1 : (n)) * (size_t)t->w + (size_t)((m) < 0 ? 0 : (m) >= t->w ? t->w - 1 : (m))]
            s = (DOT(a, b) * (1 - p) + DOT(a + 1, b) * p) * (1 - q) + (DOT(a, b + 1) * (1 - p) + DOT(a + 1, b + 1) * p) * q;
            #undef DOT
        }
        Paint d = shade[(int)(s * 256)];
        #define OVER(p, a) do { float a_ = (a); d.r += ((p).r - d.r) * a_; d.g += ((p).g - d.g) * a_; d.b += ((p).b - d.b) * a_; } while (0)
        float in = slice_unit(0.5f + (y - HALF_S) * k), way = fmodf(x + y + 2400, 24);
        OVER(dark, in);
        OVER(stripe, in * (slice_unit(0.5f + (6 - fabsf(way - 6)) * 0.7071f * k) + slice_unit(0.5f + (6 - fabsf(way - 30)) * 0.7071f * k)));
        #undef OVER
        gui_put(to, &d.r, slice_unit(0.5f + (HALF_H + 5 - y) * k) * (i ? 1 : slice_unit(0.5f + (8 - off) * k)), 0);
    }
    free(glass);
}
/* A picture half as large, until it is less than twice as large as it will be drawn (drawn as it is it would glitter) */
static void half_smaller(GuiTex *t, float scale) {
    while (scale < 0.75f && t->w > 64 && t->h > 64) {
        int w = t->w / 2, h = t->h / 2;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            u32 sum[4] = {0};
            u64 lit[3] = {0};
            for (int q = 0; q < 4; q++) {
                const u16 *p = t->px + ((size_t)(2 * y + q / 2) * (size_t)t->w + (size_t)(2 * x + q % 2)) * 4;
                for (int j = 0; j < 3; j++) lit[j] += (u64)p[j] * p[3];
                sum[3] += p[3];
            }
            u16 *to = t->px + ((size_t)y * (size_t)w + (size_t)x) * 4;   /* (never ahead of what is read) */
            for (int j = 0; j < 3; j++) to[j] = sum[3] ? (u16)(lit[j] / sum[3]) : 0;
            to[3] = (u16)(sum[3] / 4);
        }
        t->w = w; t->h = h; scale *= 2;
    }
}
static void half_name(const GuiCanvas *c, GuiAt at, float x, float y, float size, float room, int how, const char *t) {   /* the panels' thick letters on a black block */
    size = new_size(t, size, room, TEXT_ULTRA);
    for (int j = 7; j >= 0; j--) gui_text(c, at, x + (float)j, y + (float)j, size, 0, how | TEXT_ULTRA | TEXT_EDGE, j ? 0 : 0xFFFFFF, 1, t);
}
static void slice_medal(const GuiCanvas *c, GuiAt at, float x, float y, int wins) { point_medal(c, gui_in(at, x, y, 0, SLICE_MEDAL / 100.0f, SLICE_MEDAL / 100.0f), wins); }
enum { RATING_W = 262, RATING_H = 52, RATING_SAYS = 122 };
/* The rating's chip, as the fighter select's plates: what it is on slate, the number on white; its left end and its middle's height */
static void half_rating(const GuiCanvas *c, GuiAt at, float x, float y, const char *t) {
    const float r = x + RATING_W, d = x + RATING_SAYS, a = y - RATING_H / 2, b = y + RATING_H / 2, cut = 9;
    SHAPE(c, at, 0x0D0D0D, x - 4 + cut, a - 4, r + 4 - cut, a - 4, r + 4, a - 4 + cut, r + 4, b + 4 - cut, r + 4 - cut, b + 4, x - 4 + cut, b + 4, x - 4, b + 4 - cut, x - 4, a - 4 + cut);
    SHAPE(c, at, 0x4A525E, x + cut, a, d + 10, a, d - 6, b, x + cut, b, x, b - cut, x, a + cut);
    SHAPE(c, at, 0xF0F2F5, d + 10, a, r - cut, a, r, a + cut, r, b - cut, r - cut, b, d - 6, b);
    gui_text(c, at, x + RATING_SAYS / 2.0f, y + 1, 28, 0, TEXT_MIDDLE, 0xFFFFFF, 1, "Rating");
    gui_text(c, at, (d + r) / 2 + 2, y + 1, new_size(t, 44, RATING_W - RATING_SAYS - 22, TEXT_ULTRA), 0, TEXT_MIDDLE | TEXT_ULTRA, 0x14161A, 1, t);
}
/* The fighter's large picture, to free; none (px 0) where the game has none */
static GuiTex half_fighter(int number, int colour) {
    const char *key = number >= 0 ? discord_fighter_key(number) : NULL, *file = key && !strcmp(key, "element") ? "eflame_first" : key;
    u64 size = 0;
    GuiTex who = {0};
    u8 *b = file ? page_file(&size, "chara/chara_3/chara_3_%s_%02d", file, colour) : NULL;
    if (file && !b && colour) b = page_file(&size, "chara/chara_3/chara_3_%s_00", file);
    if (b) page_picture(&who, b, size);
    return who;
}
/* Where each fighter looks in its picture, L or R (-: at us, or with letters that would read backwards), by the same numbers; then the
 * same for HALF_ALSO. With the versus screen on, the one that looks away from the other player is mirrored, here and there */
static const char FACE_OF[] = "L-LLLRRLL-LLRLLR-LLLLRR-RRRLR-RLRLLRLLRLRLRRRLL-LRLLLLLRLLL-LLRL-LLRR-RRRLRL-L-R-RLLRL", FACE_ALSO[] = "RRLL-L-LLLLLLR--LRL-RLL-";
_Static_assert(sizeof FACE_OF - 1 == sizeof HALF_OF / sizeof *HALF_OF && sizeof FACE_ALSO - 1 == sizeof HALF_ALSO / sizeof *HALF_ALSO, "a letter for every picture");
static int half_turned(int number, int colour, int right) {
    if (!set_versus_on() || number < 0 || number >= (int)sizeof FACE_OF - 1) return 0;
    int pose = half_pose(number, colour);
    return (pose < 0 ? FACE_OF[number] : FACE_ALSO[pose]) == (right ? 'R' : 'L');
}
static int half_player(const GuiCanvas *c, const SetBoard *n, int i, float k) {
    GuiAt at = {k, 0, 0, k, -CELL_3[i ? SLICE_HALF_2 : SLICE_HALF_1].sx * k, 0};
    int number = n->number[i], colour = n->colour[i] < 0 ? 0 : n->colour[i], back = i ? TEXT_RIGHT : TEXT_LEFT;
    const char *key = number >= 0 ? discord_fighter_key(number) : NULL;
    char t[16];
    #define F(v) (i ? 1920 - (v) : (float)(v))
    half_ground(c, i, half_colour(i, n->number[0], n->number[1]), k);
    if (key && number < (int)(sizeof HALF_OF / sizeof *HALF_OF)) {
        GuiTex who = half_fighter(number, colour);
        GuiCanvas art = {who.px ? calloc((size_t)c->w * (size_t)c->h, 8) : NULL, c->w, c->h};
        if (art.px) {
            float x, y, z = half_place(number, colour, &x, &y), w = (float)who.w * z;
            const int turned = half_turned(number, colour, i);
            x += w / 2; y += (float)who.h * z / 2;
            if (turned) x = 2 * 400 - x;   /* (the head stays) */
            x += i ? 1150 : 0;
            half_smaller(&who, z * k);
            new_picture(&art, at, x + 16, y + 16, w, &who, 0x140810, 0.373f, turned);
            new_picture(&art, at, x, y, w, &who, -1, 1, turned);
            const float in[] = {F(0), 0, HALF_X, 0, HALF_X, HALF_S, F(0), HALF_S};
            shape_of(c, &art, at, in, 4);
        }
        free(art.px); free(who.px);
    } else if (number == SET_HIDDEN_FIGHTER) half_name(c, at, F(360), HALF_S / 2.0f + 22, 270, 400, TEXT_MIDDLE, "?");
    else if (number == SET_RANDOM_FIGHTER) {
        half_name(c, at, F(330), 160, 215, 400, TEXT_MIDDLE, "?");
        half_name(c, at, F(330), 318, 62, 400, TEXT_MIDDLE, "Random");
    }
    /* the strip: the player's tag; the rating beside the games won (the picture says who the fighter is) */
    const float y = HALF_S + 55;
    const unsigned white = 0xF0F2F5;
    snprintf(t, sizeof t, "%d", n->rating[i]);
    const float chip = 508;   /* (its left end) */
    gui_text(c, at, F(40), y, new_size(n->name[i], 58, 872, 0), 0, back, 0xFFFFFF, 1, n->name[i]);
    half_rating(c, at, i ? 1920 - chip - RATING_W : chip, HALF_S - 24 - RATING_H / 2, n->rating[i] > 0 ? t : "-");
    /* the lines, and the games won */
    SHAPE(c, at, white, F(0), HALF_S - 4, HALF_X, HALF_S - 4, HALF_X, HALF_S + 4, F(0), HALF_S + 4);
    SHAPE(c, at, white, F(0), HALF_H - 4, HALF_X, HALF_H - 4, HALF_X, HALF_H + 5, F(0), HALF_H + 5);
    if (!i) SHAPE(c, at, white, HALF_X - 8, 0, HALF_X + 8, 0, HALF_X + 8, HALF_H + 5, HALF_X - 8, HALF_H + 5);
    if (n->point != i + 1) slice_medal(c, at, half_medal(i), SLICE_MEDAL_Y, n->wins[i]);   /* (the point's winner has none until it lands: gpu_set_point.h) */
    #undef F
    return 1;
}

/* A stage's picture, larger than it is in the file: through the four dots each way (Catmull-Rom); named: darker down to its name */
static void slice_enlarge(const GuiCanvas *c, const GuiTex *t, int named) {
    if (!t->px) return;
    float z = (float)t->h / (float)c->h, x0 = ((float)t->w - (float)c->w * z) / 2;
    float *row = malloc((size_t)c->w * 3 * sizeof *row * 4), *at[4] = {row, row + c->w * 3, row + c->w * 6, row + c->w * 9};
    int have[4] = {-9, -9, -9, -9};
    #define FOUR(w, f) do { float f_ = (f), g_ = f_ * f_, h_ = g_ * f_; w[0] = (-h_ + 2 * g_ - f_) / 2; w[1] = (3 * h_ - 5 * g_ + 2) / 2; w[2] = (-3 * h_ + 4 * g_ + f_) / 2; w[3] = (h_ - g_) / 2; } while (0)
    for (int v = 0; row && v < c->h; v++) {
        float y = ((float)v + 0.5f) * z - 0.5f, wy[4], wx[4], down = named ? slice_unit((((float)v + 0.5f) / (float)c->h - 0.6f) / 0.3f) * 165 / 255 : 0;
        int y0 = (int)floorf(y);
        FOUR(wy, y - (float)y0);
        for (int j = 0; j < 4; j++) {
            int from = y0 - 1 + j < 0 ? 0 : y0 - 1 + j >= t->h ? t->h - 1 : y0 - 1 + j, slot = from & 3;
            if (have[slot] == from) continue;
            have[slot] = from;
            for (int u = 0; u < c->w; u++) {
                float x = x0 + ((float)u + 0.5f) * z - 0.5f;
                int left = (int)floorf(x);
                FOUR(wx, x - (float)left);
                for (int q = 0; q < 3; q++) {
                    float sum = 0;
                    for (int m = 0; m < 4; m++) { int px = left - 1 + m; px = px < 0 ? 0 : px >= t->w ? t->w - 1 : px; sum += wx[m] * (float)gui_shown[t->px[((size_t)from * (size_t)t->w + (size_t)px) * 4 + (size_t)q] >> 4]; }
                    at[slot][u * 3 + q] = sum;
                }
            }
        }
        for (int u = 0; u < c->w; u++) {
            u16 *to = c->px + ((size_t)v * (size_t)c->w + (size_t)u) * 4;
            for (int q = 0; q < 3; q++) {
                float sum = 0;
                for (int j = 0; j < 4; j++) { int from = y0 - 1 + j < 0 ? 0 : y0 - 1 + j >= t->h ? t->h - 1 : y0 - 1 + j; sum += wy[j] * at[from & 3][u * 3 + q]; }
                sum *= 1 - down;
                to[q] = gui_linear[sum < 0 ? 0 : sum > 255 ? 255 : (int)(sum + 0.5f)];
            }
            to[3] = 65535;
        }
    }
    #undef FOUR
    free(row);
}
static const char *const SLICE_NAME[RS_STAGES][2] = {{"Battlefield"}, {"Small", "Battlefield"}, {"Pok\xC3\xA9mon", "Stadium 2"}, {"Smashville"}, {"Town", "and City"},
    {"Final", "Destination"}};
static void slice_name(const GuiCanvas *c, int i, int five, int large, float k) {
    GuiAt at = {k, 0, 0, k, 0, 0};
    const char *a = SLICE_NAME[i][0], *b = SLICE_NAME[i][1];
    char t[48];
    snprintf(t, sizeof t, "%s%s%s", a, b ? " " : "", b ? b : "");
    if (large) half_name(c, at, 250, 42, five ? 62 : 56, five ? 485 : 410, TEXT_MIDDLE, t);
    else if (five || !b) gui_text(c, at, 150, 42, new_size(t, five ? 31 : 30, five ? 280 : 210, TEXT_BOLD), 0, TEXT_MIDDLE | TEXT_BOLD | TEXT_EDGE, 0xFFFFFF, 1, t);
    else for (int j = 0; j < 2; j++) gui_text(c, at, j ? 147 : 152, 42 + (j ? 18 : -18), new_size(j ? b : a, 30, 210, TEXT_BOLD), 0, TEXT_MIDDLE | TEXT_BOLD | TEXT_EDGE, 0xFFFFFF, 1, j ? b : a);
}
static int slice_say(const GuiCanvas *c, const SetBoard *n, float k) {   /* as new_head, on the line at the bottom */
    GuiAt at = {k, 0, 0, k, -CELL_3[SLICE_SAY].sx * k, -CELL_3[SLICE_SAY].sy * k};
    unsigned rgb = n->turn == 2 ? 0xFFFFFF : 0xFFB80B;
    float pill = n->key ? 22 + pill_wide(n->does) : 0, size = new_size(n->say, 38, 880 - pill, 0), x = 960 - (gui_text_wide(n->say, size, 0) + pill) / 2;   /* (880: clear of slice_notice) */
    if (!n->say[0]) return 1;
    if (n->key) new_pill(c, at, 960 * 2 - x - pill + 22, SAY_Y, n->key, n->does);
    gui_text(c, at, x, SAY_Y + 1, size, 0, TEXT_LEFT, letters(rgb), 1, n->say);
    return 1;
}
/* "Time's up" where the clock was: its box, as wide as the words */
static void slice_box(const GuiCanvas *c, GuiAt at, float in, unsigned rgb) {
    enum { ROUND = 8 };
    const float left = 28, low = 76, lean = 7, r = 17;
    float xy[2 * (2 * (ROUND + 1) + 2)], x = left + in, y = low - in, q = r - in * 0.7f;
    int n = 0;
    xy[n++] = 260; xy[n++] = in;
    for (int i = 0; i <= ROUND; i++) { float t = 1.5707963f * (float)i / ROUND; xy[n++] = x + q - q * sinf(t); xy[n++] = in + q - q * cosf(t); }
    for (int i = 0; i <= ROUND; i++) { float t = 1.5707963f * (float)i / ROUND; xy[n++] = x + lean + q - q * cosf(t); xy[n++] = y - q + q * sinf(t); }
    xy[n++] = 260; xy[n++] = y;
    shape(c, at, xy, n / 2, rgb);
}
static int slice_out(const GuiCanvas *c, const SetBoard *n, float k) {
    GuiAt own = {k, 0, 0, k, 0, 0};
    unsigned ink = 0;
    if (n->secs != SET_TIME_OUT) return 1;
    if (!clock_lay(0, &ink)) return 0;
    slice_box(c, own, 0, 0x8E8E8E);
    slice_box(c, own, 5, 0x000000);
    gui_text(c, own, 140, 40, 38, 0, TEXT_MIDDLE, ink, 1, "Time's up");
    return 1;
}
/* A drawn game is played again: said on a band over the stages, as the players' strips are; the words are this piece, the band shapes */
static int slice_again(const GuiCanvas *c, const SetBoard *n, float k) {
    GuiAt own = {k, 0, 0, k, 0, 0};
    const float wide = CELL_3[SLICE_AGAIN].w, mid = CELL_3[SLICE_AGAIN].h / 2 + 2, apart = 44;
    char t[48];
    snprintf(t, sizeof t, "Play again, %d stock%s each", n->again, n->again == 1 ? "" : "s");
    float draw = gui_text_wide("Draw!", 96, TEXT_ULTRA), x = (wide - draw - apart - gui_text_wide(t, 52, TEXT_ULTRA)) / 2;
    gui_text(c, own, x, mid, 96, 0, TEXT_LEFT | TEXT_ULTRA, letters(0xFFB80B), 1, "Draw!");
    gui_text(c, own, x + draw + apart, mid, 52, 0, TEXT_LEFT | TEXT_ULTRA, 0xFFFFFF, 1, t);
    return 1;
}
static int slice_hint(const GuiCanvas *c, const SetBoard *n, float k) {   /* as new_hint */
    GuiAt at = {k, 0, 0, k, -CELL_3[NEW_HINT].sx * k, -CELL_3[NEW_HINT].sy * k};
    float left = 44, dim = n->hint_key == 2 ? 0.4f : 1;
    if (!n->hint[0]) return 1;
    if (n->hint_key) { gui_key(c, at, left + 13, SAY_Y, 26, 0.75f * dim, n->hint_key == 3 ? 0xE0EF : 0xE0F0); left += 36; }
    gui_text(c, at, left, SAY_Y + 1, 24, 440 - left, TEXT_LEFT, n->hint_key ? letters(0xBEC0C4) : 0xFFFFFF, dim, n->hint);
    return 1;
}
/* As new_plate, on the line at the bottom, at its right end, as large as what is to be done: the other player's request in the same
 * yellow, + for the menu it is answered in; this player's own and how it ended in white, that with the stages' red cross after
 * it. While one is open the line over it is yellow for the time left. The words of all of them start at one place and none moves:
 * the longest, the request with its button, ends as far in as the hint at the left starts. */
static int slice_notice(const GuiCanvas *c, const SetBoard *n, float k) {
    enum { AT = 1425, WIDE = 1920 - 44 - AT, TOP = 1003, BAR = 5, MARK = 57 };   /* TOP: on the thin line */
    GuiAt at = {k, 0, 0, k, -CELL_3[NEW_PLATE].sx * k, -CELL_3[NEW_PLATE].sy * k};
    const unsigned yellow = 0xFFB80B;
    if (!n->notice[0]) return 1;
    float pill = n->vote == 1 ? 22 + pill_wide("Menu") : 0, mark = n->vote ? 0 : MARK, size = new_size(n->notice, 38, WIDE - pill - mark, 0), to = AT + WIDE * (float)n->vote_share / 100;
    char t[sizeof n->notice];
    size_t end = strlen(n->notice);
    while (n->vote == 3 && end && n->notice[end - 1] >= '0' && n->notice[end - 1] <= '9') end--;   /* (its seconds are set from their right: the last digit stays too) */
    snprintf(t, sizeof t, "%.*s", (int)end, n->notice);
    if (!n->vote) new_mark(c, at, AT + gui_text_wide(t, size, 0) + 34, SAY_Y, 46, 0, MARK_RED);
    else if (n->vote_share > 0) SHAPE(c, at, yellow, AT, TOP, to, TOP, to, TOP + BAR, AT, TOP + BAR);
    gui_text(c, at, AT, SAY_Y + 1, size, 0, TEXT_LEFT, n->vote == 1 || n->vote == 2 ? letters(yellow) : 0xFFFFFF, 1, t);
    if (n->notice[end]) gui_text(c, at, AT + gui_text_wide("Voted to cancel...  00", size, 0), SAY_Y + 1, size, 0, TEXT_RIGHT, 0xFFFFFF, 1, n->notice + end);
    if (pill) new_pill(c, at, AT + WIDE - pill + 22, SAY_Y, 3, "Menu");
    return 1;
}
/* The set's end: its band (gpu_set_banner.h) as a part of the page, in the middle of the stages. How wide its pieces are is the letters' matter */
enum { SLICE_END_DOWN = (SLICE_TOP + SLICE_LOW) / 2 - BANNER_MID, SLICE_END_AFTER_MS = 200 };
static struct { SetBanner of; float k; BannerCell cell[BANNER_CELLS]; BannerPlaces at; } slice_end;   /* (page_lock) */
static int slice_band = -1;        /* (the thread that presents) set_board_band */
static int slice_end_cell(const GuiCanvas *c, const SetBoard *n, float k) {
    SetBanner b;
    BannerCell cell[BANNER_CELLS] = {0};
    BannerPlaces at;
    memset(&b, 0, sizeof b);
    b.won = n->over == 1; b.was = n->end_was; b.now = n->end_now;
    if (!banner_draw(&b, k, NULL, c->px, c->w, c->h, cell, &at)) return 0;
    AcquireSRWLockExclusive(&page_lock);
    slice_end.of = b; slice_end.k = k; slice_end.at = at;
    memcpy(slice_end.cell, cell, sizeof cell);
    ReleaseSRWLockExclusive(&page_lock);
    return 1;
}
static int slice_cell(const GuiCanvas *c, const SetBoard *n, int cell, float k) {   /* 0: a layout is missing, or no memory */
    GuiAt own = {k, 0, 0, k, 0, 0};
    unsigned ink = 0;
    char t[56];
    if (cell == SLICE_HALF_1 || cell == SLICE_HALF_2) return half_player(c, n, cell == SLICE_HALF_2, k);
    if (cell >= SLICE_PIC && cell < SLICE_PIC + RS_STAGES) { slice_enlarge(c, &pg.stage[cell - SLICE_PIC], 1); return 1; }
    if (cell >= SLICE_SMALL && cell < SLICE_SMALL + RS_STAGES) { slice_name(c, cell - SLICE_SMALL, n->game == 1, 0, k); return 1; }
    if (cell >= SLICE_LARGE && cell < SLICE_LARGE + RS_STAGES) { slice_name(c, cell - SLICE_LARGE, n->game == 1, 1, k); return 1; }
    if (cell >= SLICE_DIGIT && cell < SLICE_DIGIT + 10) {
        if (n->secs < 0) return 1;
        if (!clock_lay(n->secs, &ink)) return 0;
        snprintf(t, sizeof t, "%d", cell - SLICE_DIGIT);
        gui_text(c, own, CELL_3[cell].w / 2, 30, 40, 0, TEXT_MIDDLE, ink, 1, t);
        return 1;
    }
    switch (cell) {
    case SLICE_SAY: return slice_say(c, n, k);
    case SLICE_OUT: return slice_out(c, n, k);
    case SLICE_AGAIN: return slice_again(c, n, k);
    case SLICE_END: return slice_end_cell(c, n, k);
    case NEW_HINT: return slice_hint(c, n, k);
    case NEW_PLATE: return slice_notice(c, n, k);
    case SLICE_TAB_1: case SLICE_TAB_2: slice_tab(c, own, 0, 0, cell == SLICE_TAB_1 ? "Starters" : "Counterpick"); return 1;
    case SLICE_NOTE:   /* (a stage that is closed for who won there) */
        if (!n->shut) return 1;
        gui_text(c, own, 127, 26, new_size(n->shut == 1 ? "You" : n->name[1], 27, 166, TEXT_BOLD), 0, TEXT_MIDDLE | TEXT_BOLD | TEXT_EDGE, 0xFFFFFF, 1, n->shut == 1 ? "You" : n->name[1]);
        gui_text(c, own, 122, 58, 27, 166, TEXT_MIDDLE | TEXT_BOLD | TEXT_EDGE, 0xFFFFFF, 1, "won here");
        return 1;
    case SLICE_WHITE: SHAPE(c, own, 0xFFFFFF, 0, 0, 8, 0, 8, 8, 0, 8); return 1;
    case NEW_TOP: case NEW_CLOCK: case NEW_CROSS: case NEW_WINDOW: return new_cell(c, n, cell, k);
    case NEW_MENU: return menu_picture(c, &n->menu, k);
    case NEW_RAYS: case NEW_POINT: case NEW_RING: case NEW_SPARK: case NEW_WAS: return point_cell(c, n, cell, k);
    default: return 1;
    }
}
static SetBoard slice_part(const SetBoard *n, int cell) {   /* as new_part */
    SetBoard p;
    if (cell < NEW_WAS + 1 && cell != NEW_YOU && cell != NEW_THEY) return new_part(n, cell);
    memset(&p, 0, sizeof p);
    p.look = n->look;
    if (cell == SLICE_HALF_1 || cell == SLICE_HALF_2) {
        int i = cell == SLICE_HALF_2;
        memcpy(p.name[i], n->name[i], sizeof p.name[i]);
        p.wins[i] = n->wins[i]; p.colour[i] = n->colour[i]; p.rating[i] = n->rating[i]; p.number[i] = n->number[i];
        p.point = n->point == i + 1 ? n->point : 0;
        if (i) p.number[0] = n->number[0];   /* (their colour depends on it) */
    } else if (cell >= SLICE_SMALL && cell < SLICE_LARGE + RS_STAGES) p.game = n->game == 1;
    else if (cell == SLICE_SAY) { memcpy(p.say, n->say, sizeof p.say); p.turn = n->turn == 2; p.key = n->key; memcpy(p.does, n->does, sizeof p.does); }
    else if (cell == SLICE_NOTE) { p.shut = n->shut; if (n->shut == 2) memcpy(p.name[1], n->name[1], sizeof p.name[1]); }
    else if ((cell >= SLICE_DIGIT && cell < SLICE_DIGIT + 10) || cell == SLICE_OUT) p.secs = n->secs;
    else if (cell == SLICE_AGAIN) p.again = n->again;
    else if (cell == SLICE_END) { p.over = n->over; p.end_was = n->end_was; p.end_now = n->end_now; }
    return p;
}
static int slice_there(const SetBoard *n, int cell) {   /* 0: this piece has no room in the picture, or is another look's */
    if (cell == SLICE_END) return n->over;
    if (n->over && (cell == NEW_WINDOW || cell == NEW_MENU)) return 0;
    if (cell == NEW_WINDOW) return n->ask || menu_asks(&n->menu);
    if (cell == NEW_MENU) return n->menu.up;
    if (cell >= NEW_RAYS && cell <= NEW_WAS) return n->point;
    if (cell == SLICE_AGAIN) return n->again && !n->point;
    return CELL_3[cell].w > 0;
}

/* ---- the slices' places ---- */
typedef struct { float x, w; } Slice;   /* its lower left corner, how wide; it leans to the right going up */
/* wide[i], 0..1: how far it has grown (all together 1 at most: as large then as one alone) */
static void slices_places(Slice *to, const float *wide, int n) {
    float lean = SLICE_H * SLICE_LEAN, all = SLICE_X1 - SLICE_X0 - lean - (float)(SLICE_GAP * (n - 1)) - (n > RS_STARTERS ? SLICE_APART : 0), big = n > RS_STARTERS ? 500 : 540, sum = 0, x = SLICE_X0;
    for (int i = 0; i < n; i++) sum += wide[i];
    if (sum < 1) sum = 1;
    float more = big - (all - big) / (float)(n - 1), base = all;
    for (int i = 0; i < n; i++) base -= wide[i] / sum * more;
    base /= (float)n;
    for (int i = 0; i < n; i++) {
        to[i] = (Slice){x, base + wide[i] / sum * more};
        x += to[i].w + SLICE_GAP + (i == RS_STARTERS - 1 && n > RS_STARTERS ? SLICE_APART : 0);
    }
}

/* What moves between two frames (the thread that presents): how wide each slice is, how bright its picture */
static float slice_away;            /* (gpu_set_versus.h) 0..1: how far all but the decided stage and the halves is gone */
typedef struct { const u8 *px; unsigned w, h, version; float k, s, x0, y0; unsigned lit; float a; } SlicePen;
static void slice_end_draw(const SlicePen *p, const SetBoard *has, int ms) {
    BannerCell cell[BANNER_CELLS];
    AcquireSRWLockShared(&page_lock);
    BannerPlaces at = slice_end.at;
    SetBanner of = slice_end.of;
    int there = slice_end.k == p->k && of.won == (has->over == 1) && of.was == has->end_was && of.now == has->end_now;
    memcpy(cell, slice_end.cell, sizeof cell);
    ReleaseSRWLockShared(&page_lock);
    if (!there) return;
    banner_put(&(BannerPen){p->px, p->w, p->h, p->version, (float)(int)(CELL_3[SLICE_END].x * p->k), (float)(int)(CELL_3[SLICE_END].y * p->k), p->k, p->s, p->x0, p->y0 + SLICE_END_DOWN * p->s, p->lit, p->a},
               cell, &at, &of, ms);
}
static struct { ULONGLONG up, last; float wide[RS_STAGES], bright[RS_STAGES]; } slice_move;
static unsigned slice_tint(const SlicePen *p, unsigned rgb, float bright, float alpha) {
    #define LIT(v) ((unsigned)((float)((v) & 255) * bright * (float)p->lit / 255 + 0.5f))
    return OVL_RGBA(LIT(rgb >> 16), LIT(rgb >> 8), LIT(rgb), (unsigned)(255 * slice_unit(alpha * p->a) + 0.5f));
    #undef LIT
}
static void slice_piece(const SlicePen *p, int cell, float x, float y, float z, float bright, float alpha) {   /* its upper left corner */
    float cw = ceilf(CELL_3[cell].w * p->k), ch = ceilf(CELL_3[cell].h * p->k), to_x = p->x0 + x * p->s, to_y = p->y0 + y * p->s;
    if (z == 1) { to_x = floorf(to_x + 0.5f); to_y = floorf(to_y + 0.5f); }   /* (sharp) */
    ovl_image_tint(p->px, p->w, p->h, p->version, (float)(int)(CELL_3[cell].x * p->k), (float)(int)(CELL_3[cell].y * p->k), cw, ch, to_x, to_y, cw / p->k * p->s * z, ch / p->k * p->s * z,
                   slice_tint(p, 0xFFFFFF, bright, alpha), 1);
}
/* A slanted strip between two heights, l and r where its sides cross the slices' lower edge */
static void slice_strip(const SlicePen *p, float l, float r, float top, float low, unsigned rgb, float alpha) {
    float up = (SLICE_LOW - top) * SLICE_LEAN, down = (SLICE_LOW - low) * SLICE_LEAN;
    const float q[8] = {p->x0 + (l + up) * p->s, p->y0 + top * p->s, p->x0 + (r + up) * p->s, p->y0 + top * p->s, p->x0 + (r + down) * p->s, p->y0 + low * p->s, p->x0 + (l + down) * p->s, p->y0 + low * p->s};
    if (alpha > 0) ovl_quad_soft(q, slice_tint(p, rgb, 1, alpha));
}
/* the same pen, for a stage that is `down` below its place, along its slant */
static SlicePen slice_below(const SlicePen *p, float down, float seen) {
    SlicePen q = *p;
    q.x0 -= down * SLICE_LEAN * p->s; q.y0 += down * p->s; q.a *= seen;
    return q;
}
static void slice_draw_picture(const SlicePen *p, int stage, Slice at, float bright) {
    const BoardCell *c = &CELL_3[SLICE_PIC + stage];
    float lean = SLICE_H * SLICE_LEAN, cw = ceilf(c->w * p->k), ch = ceilf(c->h * p->k), left = (float)(int)(c->x * p->k), top = (float)(int)(c->y * p->k);
    float dot = p->k / SLICE_ZOOM, mid = left + cw / 2, half = (at.w + lean) / 2 * dot, in = lean * dot;   /* (its middle in the middle of what is seen) */
    const float to[8] = {p->x0 + (at.x + lean) * p->s, p->y0 + SLICE_TOP * p->s, p->x0 + (at.x + lean + at.w) * p->s, p->y0 + SLICE_TOP * p->s,
                         p->x0 + (at.x + at.w) * p->s, p->y0 + SLICE_LOW * p->s, p->x0 + at.x * p->s, p->y0 + SLICE_LOW * p->s};
    const float from[8] = {mid - half + in, top + 0.5f, mid + half, top + 0.5f, mid + half - in, top + ch - 0.5f, mid - half, top + ch - 0.5f};
    ovl_image_quad(p->px, p->w, p->h, p->version, from, to, slice_tint(p, 0xFFFFFF, bright, 1), 0);
}
/* The other player's fighter came after the page (set_first.h): how much white is over their half, 1..0, for HALF_CAME_MS */
enum { HALF_CAME_MS = 200 };
static float half_came(int number, ULONGLONG in_at, ULONGLONG now) {   /* once a frame */
    static ULONGLONG page, at;
    static int was;
    if (page != in_at) { page = in_at; at = 0; }
    else if (was == SET_HIDDEN_FIGHTER && number != was) at = now;
    was = number;
    float left = at && now - at < HALF_CAME_MS ? 1 - (float)(now - at) / HALF_CAME_MS : 0;
    return left * left;
}
/* n: the board as it is wanted now; has: as the pieces are drawn. mark, since: by the stages' own order */
static void slices_draw(const SlicePen *p, const SetBoard *n, const SetBoard *has, int secs, int hand, const SetMark *mark, const ULONGLONG *since, int no, float shake, ULONGLONG in_at, ULONGLONG now, int enter) {
    static ULONGLONG notice_at;
    int count = has->game == 1 ? RS_STARTERS : RS_STAGES, chosen = n->keys ? hand : -1;
    Slice at[RS_STAGES];
    for (int i = 0; i < count; i++) if (mark[i].kind == SET_MARK_CHECK) chosen = i;
    float step = slice_move.up != in_at ? 1 : 1 - expf(-(float)(now - slice_move.last) / 42);
    slice_move.up = in_at; slice_move.last = now;
    for (int i = 0; i < RS_STAGES; i++) {
        int struck = mark[i].kind == SET_MARK_CROSS || mark[i].kind == SET_MARK_THEIRS || mark[i].kind == SET_MARK_SHUT;
        float wide = i == chosen, bright = struck || n->over || (n->decided && i != chosen) ? 0.33f : 1;
        slice_move.wide[i] += (wide - slice_move.wide[i]) * step;
        slice_move.bright[i] += (bright - slice_move.bright[i]) * step;
        if (fabsf(wide - slice_move.wide[i]) < 0.002f) slice_move.wide[i] = wide;
    }
    slices_places(at, slice_move.wide, count);
    int came = (int)(now - in_at), late = enter_ms(enter);
    EnterParts e = enter_parts(enter, came);
    SlicePen pen[RS_STAGES];
    const float stays = 1 - slice_away;
    e.low *= stays;
    for (int i = 0; i < RS_STAGES; i++) pen[i] = slice_below(p, e.stage[i], i == chosen ? e.seen[i] : e.seen[i] * stays);
    if (no >= 0 && no < count) at[no].x += shake;
    /* under the shapes: the page's ground and the pictures */
    const BoardCell *dot = &CELL_3[SLICE_WHITE];
    ovl_image_tint(p->px, p->w, p->h, p->version, (float)(int)((dot->x + 2) * p->k), (float)(int)((dot->y + 2) * p->k), 2, 2, p->x0, p->y0, 1920 * p->s, 1080 * p->s, slice_tint(p, 0x0D0D0D, 1, e.ground), 0);
    for (int i = 0; i < count; i++) slice_draw_picture(&pen[i], i, at[i], slice_move.bright[i]);
    /* the shapes: the gaps (their soft sides are the pictures' too), the edges of the one under the cursor, the line at the bottom */
    for (int i = 0; i <= count; i++) slice_strip(&pen[i < count ? i : count - 1], i ? at[i - 1].x + at[i - 1].w : at[0].x - 4, i < count ? at[i].x : at[count - 1].x + at[count - 1].w + 4, SLICE_TOP, SLICE_LOW, 0x0D0D0D, 1);
    for (int i = 0; i < count; i++) {
        float l = at[i].x, r = l + at[i].w, on = slice_move.wide[i];
        if (on <= 0) continue;
        for (int j = 0; j < 2; j++) {   /* (red, and black between it and the picture) */
            const float out = j ? 5 : 12, in = j ? 0 : 5;
            const unsigned rgb = j ? 0x08080A : 0xFF2E2E;
            slice_strip(p, l - out * 1.1f, l - in * 1.1f, SLICE_TOP - out, SLICE_LOW + out, rgb, on);
            slice_strip(p, r + in * 1.1f, r + out * 1.1f, SLICE_TOP - out, SLICE_LOW + out, rgb, on);
            slice_strip(p, l - in * 1.1f, r + in * 1.1f, SLICE_TOP - out, SLICE_TOP - in, rgb, on);
            slice_strip(p, l - in * 1.1f, r + in * 1.1f, SLICE_LOW + in, SLICE_LOW + out, rgb, on);
        }
    }
    const BoardCell *band = &CELL_3[SLICE_AGAIN];
    int again = has->again && !has->point;
    for (int i = 0; again && i < 2; i++) {   /* (white, and black in it) */
        const float edge = i ? 0 : 8;
        ovl_rect(p->x0, p->y0 + (band->sy - edge) * p->s, 1920 * p->s, (band->h + 2 * edge) * p->s, slice_tint(p, i ? 0x0D0D0D : 0xF0F2F5, 1, e.low));
    }
    ovl_rect(p->x0, p->y0 + 1002 * p->s, 1920 * p->s, 2 * p->s, slice_tint(p, 0x383A3F, 1, e.low));
    /* over them */
    for (int i = 0; i < count; i++) {
        float mid = at[i].x + at[i].w / 2, on = slice_move.wide[i], low = SLICE_LOW - 62, little = SLICE_LOW - (count == RS_STARTERS ? 65 : 57), grey = slice_move.bright[i] < 0.66f && !n->decided ? 0.75f : 1;
        if (n->over) grey = 0.5f;
        if (n->decided && i != chosen) grey = 0.5f;
        slice_piece(&pen[i], SLICE_SMALL + i, mid + (SLICE_LOW - little) * SLICE_LEAN - 150, little - 42, 1, grey, 1 - 2.5f * on);
        slice_piece(&pen[i], SLICE_LARGE + i, mid + (SLICE_LOW - low) * SLICE_LEAN - 250, low - 42, 1, grey, (2.5f * on - 1.5f) * stays);
        float x = mid + SLICE_H * SLICE_LEAN / 2, y = SLICE_TOP + SLICE_H * 0.45f;
        if (n->again) continue;   /* (nothing is struck now, and the band goes over them) */
        if (mark[i].kind == SET_MARK_CROSS || mark[i].kind == SET_MARK_THEIRS) {
            ULONGLONG age = now > since[i] ? now - since[i] : 0;
            float z = age < 130 ? 1 + 0.4f * (1 - (float)age / 130) : 1, b = mark[i].open ? 0.75f + 0.25f * cosf(6.2831853f * (float)(age % 1000) / 1000) : 1;
            slice_piece(p, NEW_CROSS, x - 70 * z, y - 70 * z, z, 1, b * stays);
        } else if (mark[i].kind == SET_MARK_SHUT && has->shut) slice_piece(&pen[i], SLICE_NOTE, x - 125, y - 42, 1, 1, 1);
    }
    for (int i = 0; count > RS_STARTERS && !n->over && i < 2; i++) slice_piece(&pen[i ? RS_STARTERS : 0], i ? SLICE_TAB_2 : SLICE_TAB_1, at[i ? RS_STARTERS : 0].x + SLICE_H * SLICE_LEAN, SLICE_TOP, 1, 1, stays);
    slice_piece(p, SLICE_HALF_2, CELL_3[SLICE_HALF_2].sx + e.halves, 0, 1, 1, 1);
    float white = half_came(has->number[1], in_at, now);
    if (white > 0)   /* (a picture, as shapes are under the halves) */
        ovl_image_tint(p->px, p->w, p->h, p->version, (float)(int)((dot->x + 2) * p->k), (float)(int)((dot->y + 2) * p->k), 2, 2, p->x0 + HALF_X * p->s, p->y0, (1920 - HALF_X) * p->s, (HALF_S - 4) * p->s,
                       slice_tint(p, 0xFFFFFF, 1, 0.9f * white), 1);
    slice_piece(p, SLICE_HALF_1, -e.halves, 0, 1, 1, 1);
    for (int i = 1; e.glow > 0 && i <= 14; i++)   /* (light where the two meet, less and less to the sides; a picture, as shapes are under the halves) */
        ovl_image_tint(p->px, p->w, p->h, p->version, (float)(int)((dot->x + 2) * p->k), (float)(int)((dot->y + 2) * p->k), 2, 2, p->x0 + (960 - 10 * (float)i) * p->s, p->y0, 20 * (float)i * p->s, (HALF_H + 5) * p->s,
                       slice_tint(p, 0xFFFFFF, 1, 0.12f * e.glow), 1);
    slice_piece(p, NEW_TOP, CELL_3[NEW_TOP].sx, -e.top, 1, 1, 1);
    slice_piece(p, SLICE_SAY, CELL_3[SLICE_SAY].sx + (no == SET_NO_TURN || no == SET_NO_BUTTON ? shake : 0), CELL_3[SLICE_SAY].sy, 1, 1, e.low);
    if (again) slice_piece(p, SLICE_AGAIN, band->sx, band->sy, 1, 1, e.low);
    slice_piece(p, NEW_HINT, CELL_3[NEW_HINT].sx, CELL_3[NEW_HINT].sy, 1, 1, e.low);
    if (has->point && came >= late) {
        PointPiece q[POINT_SPARKS + 8];
        for (int i = 0, all = point_pieces(q, &POINT_AT[1], has->point, came - late); i < all; i++)
            slice_piece(p, q[i].cell, q[i].x - CELL_3[q[i].cell].w / 2 * q[i].z, q[i].y - CELL_3[q[i].cell].h / 2 * q[i].z, q[i].z, 1, q[i].a);
    }
    if (has->over) { if (slice_band >= 0) slice_end_draw(p, has, slice_band); return; }   /* (no menu, no window and no clock) */
    static MenuMove menu;
    float away = menu_away(&menu, n->menu.up && has->menu.up, now);
    if (!has->notice[0]) notice_at = 0;
    else {   /* (comes up in its place) */
        if (!notice_at) notice_at = now;
        float in = now - notice_at < 160 ? (float)(now - notice_at) / 160 : 1;
        slice_piece(p, NEW_PLATE, CELL_3[NEW_PLATE].sx, CELL_3[NEW_PLATE].sy, 1, 1, in * away * e.low);   /* (the menu comes over it, and says it too) */
    }
    if (away < 1 && (float)p->h >= BOARD_H_3_MENU * p->k) slice_piece(p, NEW_MENU, CELL_3[NEW_MENU].sx + away * CELL_3[NEW_MENU].w, CELL_3[NEW_MENU].sy, 1, 1, 1);
    static MenuMove asks;
    float off = menu_away(&asks, menu_asks(&n->menu) && menu_asks(&has->menu), now), z = 1 - 0.06f * off;
    if (has->ask) { off = 0; z = 1; }
    if (has->ask || (off < 1 && (float)p->h >= BOARD_H_3_ASK * p->k)) {
        ovl_image_tint(p->px, p->w, p->h, p->version, (float)(int)((dot->x + 2) * p->k), (float)(int)((dot->y + 2) * p->k), 2, 2, 0, 0, 1920 * p->s + 2 * p->x0, 1080 * p->s + 2 * p->y0, slice_tint(p, 0, 1, 0.667f * (1 - off)), 1);
        slice_piece(p, NEW_WINDOW, CELL_3[NEW_WINDOW].sx + CELL_3[NEW_WINDOW].w / 2 * (1 - z), CELL_3[NEW_WINDOW].sy + CELL_3[NEW_WINDOW].h / 2 * (1 - z), z, 1, 1 - off);
    }
    if (has->secs == SET_TIME_OUT && came >= late) slice_piece(p, SLICE_OUT, CELL_3[SLICE_OUT].sx, 0, 1, 1, 1);
    if (secs < 0 || has->secs < 0 || came < late) return;
    slice_piece(p, NEW_CLOCK, CELL_3[NEW_CLOCK].sx, 0, 1, 1, 1);
    int two = secs > 9;
    if (secs > 99) secs = 99;
    for (int i = 0; i <= two; i++) slice_piece(p, SLICE_DIGIT + (two && !i ? secs / 10 : secs % 10), CLOCK_X - DIGIT_W / 2 + (two ? ((float)i - 0.5f) * DIGIT_STEP : 0), CLOCK_Y - 30, 1, 1, 1);
}
