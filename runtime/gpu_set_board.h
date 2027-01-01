/* The board over the stage select in its second look (gpu_set.h SetBoard.look 2), a part of gpu_set_pictures.c:
 * a card for each player with their fighter, the header with the queue and the game, the header with what is done now and by whom,
 * the time, the button with its marks, the rows' names, and what lies on a tile (a cross, a check, a padlock, who struck it).
 * The pictures and letters are the player's own game's; the plain shapes between them are drawn here. */

static const BoardCell CELL_2[CELLS_2] = {   /* where in the picture, and where on the screen */
    [NEW_YOU] = {0, 0, 524, 480, 62, 60}, [NEW_THEY] = {526, 0, 524, 480, 1344, 60}, [NEW_TOP] = {1052, 0, 712, 58, 604, 0},
    [NEW_HEAD] = {1052, 60, 664, 70, 628, 526}, [NEW_BUTTON] = {1052, 132, 348, 190, 1478, 838}, [NEW_CLOCK] = {1402, 132, 130, 80, 1790, 0},
    [NEW_HIGH] = {1402, 214, 250, 42, 102, 596}, [NEW_LOW] = {1402, 258, 250, 42, 102, 844},
    [NEW_CROSS] = {1052, 324, 140, 140}, [NEW_CHECK] = {1336, 324, 140, 140}, [NEW_LOCK] = {1478, 324, 80, 80},
    [NEW_TAG_1] = {1560, 324, 64, 44}, [NEW_TAG_2] = {1628, 324, 64, 44},
    [NEW_HINT] = {0, 482, 340, 54, 100, 962}, [NEW_DARK] = {1698, 324, 8, 8}, [NEW_PLATE] = {0, 538, VOTE_W, VOTE_H, VOTE_X, 497}, [NEW_WINDOW] = {0, 636, 1420, 840, 250, 122},
    [NEW_RAYS] = {1424, 638, 340, 340}, [NEW_POINT] = {1424, 980, 240, 240}, [NEW_RING] = {1424, 1222, 240, 240}, [NEW_SPARK] = {1666, 980, 96, 96}, [NEW_WAS] = {1666, 1078, 100, 110}};   /* (gpu_set_point.h) */

static int point_cell(const GuiCanvas *c, const SetBoard *n, int cell, float k);
typedef struct { float r, g, b; } Paint;
static Paint paint(unsigned rgb) {   /* 0xRRGGBB, linear */
    return (Paint){(float)gui_linear[rgb >> 16 & 255] / 65535, (float)gui_linear[rgb >> 8 & 255] / 65535, (float)gui_linear[rgb & 255] / 65535};
}
static unsigned letters(unsigned rgb) { return (rgb & 255) << 16 | (rgb & 0xFF00) | (rgb >> 16 & 255); }   /* (gui_text's order) */

/* How much of each pixel lies in the outline xy (n corners, `at`'s units), 0..1; to free */
static float *shape_in(const GuiCanvas *c, GuiAt at, const float *xy, int n) {
    Ink ink = {calloc((size_t)(c->w + 2) * (size_t)c->h, sizeof(float)), c->w, c->h};
    if (!ink.a) return NULL;
    for (int i = 0; i < n; i++) {
        const float *p = xy + 2 * i, *q = xy + 2 * ((i + 1) % n);
        ink_line(&ink, at.a * p[0] + at.c * p[1] + at.x, at.b * p[0] + at.d * p[1] + at.y, at.a * q[0] + at.c * q[1] + at.x, at.b * q[0] + at.d * q[1] + at.y);
    }
    for (int y = 0; y < c->h; y++) {
        const float *row = ink.a + (size_t)y * (size_t)(c->w + 2);
        float *to = ink.a + (size_t)y * (size_t)c->w, sum = 0;   /* (never ahead of what is read) */
        for (int x = 0; x < c->w; x++) { sum += row[x]; float a = fabsf(sum); to[x] = a > 1 ? 1 : a; }
    }
    return ink.a;
}
static void shape(const GuiCanvas *c, GuiAt at, const float *xy, int n, unsigned rgb) {
    float *in = shape_in(c, at, xy, n);
    Paint p = paint(rgb);
    for (size_t i = 0; in && i < (size_t)c->w * (size_t)c->h; i++) gui_put(c->px + i * 4, &p.r, in[i], 0);
    free(in);
}
#define SHAPE(c, at, rgb, ...) do { const float xy_[] = {__VA_ARGS__}; shape(c, at, xy_, (int)(sizeof xy_ / sizeof *xy_ / 2), rgb); } while (0)
/* What is drawn on `from`, a canvas of the same size, through that outline */
static void shape_of(const GuiCanvas *c, const GuiCanvas *from, GuiAt at, const float *xy, int n) {
    float *in = shape_in(c, at, xy, n);
    for (size_t i = 0; in && i < (size_t)c->w * (size_t)c->h; i++) {
        const u16 *p = from->px + i * 4;
        const float dot[3] = {(float)p[0] / 65535, (float)p[1] / 65535, (float)p[2] / 65535};
        gui_put(c->px + i * 4, dot, in[i] * (float)p[3] / 65535, 0);
    }
    free(in);
}
static void smear(float *to, const float *from, int n, int step, int r) {   /* the mean of 2 r + 1 along a line */
    float sum = 0;
    for (int i = -r; i < n; i++) {
        if (i + r < n) sum += from[(i + r) * step];
        if (i - r - 1 >= 0) sum -= from[(i - r - 1) * step];
        if (i >= 0) to[i * step] = sum / (float)(2 * r + 1);
    }
}
static void shape_shadow(const GuiCanvas *c, GuiAt at, const float *xy, int n, float soft, float alpha) {
    float *a = shape_in(c, at, xy, n), *b = malloc((size_t)c->w * (size_t)c->h * sizeof *b);
    const float black[3] = {0};
    int r = (int)(soft * at.a + 0.5f);
    for (int k = 0; a && b && k < 3; k++) {
        for (int y = 0; y < c->h; y++) smear(b + (size_t)y * (size_t)c->w, a + (size_t)y * (size_t)c->w, c->w, 1, r);
        for (int x = 0; x < c->w; x++) smear(a + x, b + x, c->h, c->w, r);
    }
    for (size_t i = 0; a && b && i < (size_t)c->w * (size_t)c->h; i++) gui_put(c->px + i * 4, black, a[i] * alpha, 0);
    free(a); free(b);
}

static GuiAt new_at(int cell, float k) { return (GuiAt){k, 0, 0, k, -CELL_2[cell].sx * k, -CELL_2[cell].sy * k}; }   /* the screen's own places, y down */
/* A picture of the game's, its middle and width; one colour in its shape, or (rgb < 0) as it is; mirror: turned over */
static void new_picture(const GuiCanvas *c, GuiAt at, float x, float y, float w, const GuiTex *t, int rgb, float alpha, int mirror) {
    float black[4] = {0, 0, 0, 0}, white[4] = {1, 1, 1, alpha};
    if (rgb >= 0) { Paint p = paint((unsigned)rgb); black[0] = white[0] = p.r; black[1] = white[1] = p.g; black[2] = white[2] = p.b; }
    board_picture(c, gui_in(at, x, y, 0, mirror ? -1 : 1, -1), 0, 0, w, t, black, white);
}
/* As large as given, or as fits */
static float new_size(const char *t, float size, float room, int how) {
    float w = gui_text_wide(t, size, how);
    return w > room ? size * room / w : size;
}

/* The series of the fighters, by set_fighters.h's numbers (ui_chara_db's ui_series_id) */
static const char *new_series(int number) {
    static const char *const OF[] = {
        "mario", "donkeykong", "zelda", "metroid", "metroid", "yoshi", "kirby", "starfox", "pokemon", "mario",
        "mother", "fzero", "pokemon", "mario", "mario", "mario", "iceclimber", "zelda", "zelda", "mario",
        "pokemon", "starfox", "fireemblem", "fireemblem", "zelda", "zelda", "pokemon", "fireemblem", "fireemblem", "gamewatch",
        "kirby", "palutena", "palutena", "metroid", "wario", "metalgear", "fireemblem", "pokemon", "donkeykong", "mother",
        "sonic", "kirby", "pikmin", "pokemon", "famicomrobot", "zelda", "starfox", "doubutsu", "rockman", "wiifit",
        "mario", "punchout", "pokemon", "palutena", "pacman", "fireemblem", "xenoblade", "mario", "duckhunt", "streetfighter",
        "streetfighter", "finalfantasy", "fireemblem", "bayonetta", "castlevania", "splatoon", "metroid", "donkeykong", "castlevania", "doubutsu",
        "pokemon", "smashbros", "smashbros", "smashbros", "mario", "persona", "dragonquest", "banjokazooie", "fatalfury", "fireemblem",
        "arms", "minecraft", "finalfantasy", "xenoblade", "tekken", "kingdomhearts"};
    return number >= 0 && number < (int)(sizeof OF / sizeof *OF) ? OF[number] : NULL;
}
static void new_fighter(int i, int number, int colour) {   /* pg.card[i], pg.crest[i]: the larger portrait, and the series' mark */
    if (pg.card_tried[i] && pg.card_number[i] == number && pg.card_colour[i] == colour) return;
    const char *key = number == SET_HIDDEN_FIGHTER ? "random" : number >= 0 ? discord_fighter_key(number) : NULL, *series = new_series(number);
    u64 n = 0;
    pg.card_tried[i] = 1; pg.card_number[i] = number; pg.card_colour[i] = colour;
    free(pg.card[i].px); free(pg.crest[i].px);
    memset(&pg.card[i], 0, sizeof pg.card[i]); memset(&pg.crest[i], 0, sizeof pg.crest[i]);
    if (!key) return;
    if (number < 0 || colour < 0) colour = 0;
    const char *file = strcmp(key, "element") ? key : "eflame_first";
    u8 *b = number < 0 ? NULL : page_file(&n, "chara/chara_5/chara_5_%s_%02d", file, colour);
    if (!b && number >= 0 && colour) b = page_file(&n, "chara/chara_5/chara_5_%s_00", file);
    if (b) page_picture(&pg.card[i], b, n);
    if (!pg.card[i].px) page_portrait(&pg.card[i], key, colour);   /* (the panels' own) */
    if (series && (b = page_file(&n, "series/series_0/series_0_%s", series))) page_picture(&pg.crest[i], b, n);
}

static int new_player(const GuiCanvas *c, const SetBoard *n, int i, float k) {
    enum { H = 424, SIDE = 7, TOP = 14, CUT = 58, IN_H = H - SIDE - TOP };
    const int W = n->select ? 456 : 470, IN_W = W - 2 * SIDE;   /* (on the stage page: as far from the preview as from the headers) */
    static const unsigned BRIGHT[2] = {0xFF2E2E, 0x2878FF}, DEEP[2] = {0xB00E12, 0x0E38B0}, PALE[2] = {0xFFA0A0, 0xA0C8FF};
    const float x = i ? 1366 : 84, y = 79;
    const unsigned edge = 0x101113;
    char t[80];
    GuiAt at = new_at(i ? NEW_THEY : NEW_YOU, k), in = gui_in(at, x + SIDE, y + TOP, 0, 1, 1);
    #define ACROSS(v) (i ? x + W - ((v) - x) : (v))   /* (the outer upper corner is the one cut off) */
    const float out[] = {ACROSS(x + CUT), y, ACROSS(x + W), y, ACROSS(x + W), y + H, ACROSS(x), y + H, ACROSS(x), y + CUT};
    shape_shadow(c, gui_in(at, 9, 11, 0, 1, 1), out, 5, 7, 0.51f);
    if (n->turn == i + 1) {   /* (whose turn it is: a light round their card) */
        float *a = shape_in(c, at, out, 5), *b = malloc((size_t)c->w * (size_t)c->h * sizeof *b);
        Paint glow = paint(0xFFF0A0);
        int r = (int)(4 * k + 0.5f);
        for (int j = 0; a && b && j < 3; j++) {
            for (int v = 0; v < c->h; v++) smear(b + (size_t)v * (size_t)c->w, a + (size_t)v * (size_t)c->w, c->w, 1, r);
            for (int u = 0; u < c->w; u++) smear(a + u, b + u, c->h, c->w, r);
        }
        for (size_t j = 0; a && b && j < (size_t)c->w * (size_t)c->h; j++) gui_put(c->px + j * 4, &glow.r, a[j] * 2 > 1 ? 1 : a[j] * 2, 0);
        free(a); free(b);
    }
    shape(c, at, out, 5, edge);
    /* the fighter on the player's colour, cut to the card */
    GuiCanvas art = {calloc((size_t)c->w * (size_t)c->h, 8), c->w, c->h};
    if (!art.px) return 0;
    snprintf(t, sizeof t, "chara_select_base_lct_panel_window_color_s_%dp^u", i + 1);
    const GuiTex *back = gui_tex(page_arc(ARC_BASE), t);
    SHAPE(&art, in, DEEP[i], 0, 0, IN_W, 0, IN_W, IN_H, 0, IN_H);
    if (back) new_picture(&art, in, IN_W / 2.0f, (float)IN_W * (float)back->h / (float)back->w / 2, IN_W, back, -1, 1, i);
    new_fighter(i, n->number[i], n->colour[i]);
    const GuiTex *who = &pg.card[i], *crest = &pg.crest[i];
    if (crest->px) new_picture(&art, in, IN_W - 109, 111, 190, crest, (int)DEEP[i], 0.59f, 0);
    if (who->px) {
        float w = who->w == who->h ? IN_W : (float)who->w * 0.98f, h = w * (float)who->h / (float)who->w, left = who->w == who->h ? 0 : -8, up = n->number[i] < 0 ? 62 : 0;   /* (the "?" clear of the plate) */
        if (n->number[i] >= 0) new_picture(&art, in, left + w / 2 + 12, h / 2 + 14, w, who, 0x140A14, 0.35f, 0);
        new_picture(&art, in, left + w / 2, h / 2 + 2 - up, w, who, -1, 1, 0);
    }
    int from = (int)((float)(IN_H - 230) * k + in.y), rows = (int)(120 * k);   /* (darker down to the plate, for the name) */
    for (int v = 0; v < rows; v++) for (int u = 0; u < c->w && from + v >= 0 && from + v < c->h; u++) {
        const float black[3] = {0};
        gui_put(art.px + ((size_t)(from + v) * (size_t)c->w + (size_t)u) * 4, black, (float)v / (float)rows * 0.47f, 0);
    }
    const float cut[] = {ACROSS(x + SIDE + CUT - 1), y + TOP, ACROSS(x + W - SIDE), y + TOP, ACROSS(x + W - SIDE), y + H - SIDE, ACROSS(x + SIDE), y + H - SIDE, ACROSS(x + SIDE), y + TOP + CUT - 1};
    shape_of(c, &art, at, cut, 5);
    /* the plate: their number and name */
    float p = y + H - 118, h = 62, r = p + h + 5, end = y + H - SIDE;
    SHAPE(c, at, edge, x, p - 5, x + W, p - 5, x + W, p + h + 6, x, p + h + 6);
    memset(art.px, 0, (size_t)c->w * (size_t)c->h * 8);
    SHAPE(&art, at, BRIGHT[i], x, p, x + 142, p, x + 142, p + h, x, p + h);
    for (int j = -4; j < 6; j++) { float s = x + SIDE + (float)j * 16; SHAPE(&art, at, DEEP[i], s, p + h, s + h, p, s + h + 8, p, s + 8, p + h); }
    const float number[] = {x + SIDE, p, x + 142, p, x + 122, p + h, x + SIDE, p + h};
    shape_of(c, &art, at, number, 4);
    free(art.px);
    SHAPE(c, at, PALE[i], x + 147, p, x + W - SIDE, p, x + W - SIDE, p + h, x + 127, p + h);
    gui_text(c, at, x + 68, p + h / 2, 46, 110, TEXT_MIDDLE | TEXT_ULTRA | TEXT_EDGE | TEXT_LIGHT, 0, 1, i ? "P2" : "P1");
    gui_text(c, at, x + (137 + W) / 2.0f, p + h / 2, new_size(n->name[i], 34, W - 180, TEXT_MIDDLE), 0, TEXT_MIDDLE, letters(0x0C0C0E), 1, n->name[i]);
    /* the rating */
    SHAPE(c, at, 0xE4EAF0, x + SIDE, r, x + W - SIDE, r, x + W - SIDE, end, x + SIDE, end);
    SHAPE(c, at, 0x566472, x + SIDE, r, x + 214, r, x + 194, end, x + SIDE, end);
    gui_text(c, at, x + 26, (r + end) / 2, 27, 160, TEXT_LEFT, 0xFFFFFF, 1, "Rating");
    snprintf(t, sizeof t, "%d", n->rating[i]);
    gui_text(c, at, x + W - 24, (r + end) / 2, 32, 200, TEXT_RIGHT | TEXT_ULTRA, letters(0x3C4856), 1, n->rating[i] > 0 ? t : "-");
    /* the fighter's name as on the panels: a thick edge and a black block behind it */
    const char *name = n->number[i] >= 0 ? discord_fighter_name(n->number[i]) : NULL;
    if (name && !strcmp(name, "Pokemon Trainer")) name = "Pok\xC3\xA9mon Trainer";
    if (name) {
        float size = new_size(name, 50, W - 60, TEXT_ULTRA);
        for (int j = 7; j >= 0; j--) gui_text(c, at, x + W - 24 + (float)j, p - 38 + (float)j, size, 0, TEXT_RIGHT | TEXT_ULTRA | TEXT_EDGE, j ? 0 : 0xFFFFFF, 1, name);
    }
    /* the games won */
    const GuiTex *medal = gui_tex(page_arc(ARC_BASE), "chara_select_base_lct_win_bg_s^u");   /* (its left half) */
    float mx = x + (i ? W - 40 : 40), my = y + 46;
    if (medal) { new_picture(c, at, mx - 25, my, 50, medal, -1, 1, 0); new_picture(c, at, mx + 25, my, 50, medal, -1, 1, 1); }
    snprintf(t, sizeof t, "%d", n->wins[i]);
    gui_text(c, at, mx, my - 12, 40, 60, TEXT_MIDDLE | TEXT_ULTRA, 0, 1, t);
    #undef ACROSS
    return 1;
}

/* The header at the top edge: the fighter select's own, turned over */
static int new_top(const GuiCanvas *c, const SetBoard *n, float k) {
    char game[24];
    if (n->over) snprintf(game, sizeof game, "Final score"); else snprintf(game, sizeof game, "Game %d", n->game);
    GuiAt at = new_at(NEW_TOP, k);
    float a = 60 + gui_text_wide("Ranked", 36, 0), b = gui_text_wide(game, 36, 0), x = 960 - (a + b + 62) / 2, q = x + a + 22;
    SHAPE(c, at, 0x0D0D0D, 606, 0, 1314, 0, 1290, 54, 630, 54);
    new_picture(c, at, x + 24, 26.5f, 48, gui_tex(page_arc(ARC_BASE), "chara_select_bace_lct_score_window_crown^s"), 0xFFD628, 1, 0);
    gui_text(c, at, x + 60, 28, 36, 0, TEXT_LEFT, 0xFFFFFF, 1, "Ranked");
    SHAPE(c, at, 0x6E7278, q + 14, 12, q + 18, 12, q + 4, 44, q, 44);
    gui_text(c, at, q + 40, 28, 36, 0, TEXT_LEFT, 0xFFFFFF, 1, game);
    return 1;
}
/* A button and what it does in a small capsule; its left end and its middle's height, and how wide it is */
enum { PILL_H = 42 };
static float pill_wide(const char *does) { return 5 + 32 + 8 + gui_text_wide(does, 27, TEXT_BOLD) + 17; }
static void new_pill(const GuiCanvas *c, GuiAt at, float x, float y, int key, const char *does) {
    enum { ROUND = 16 };
    float xy[4 * (ROUND + 1)], r = PILL_H / 2.0f, w = pill_wide(does);
    for (int i = 0; i <= ROUND; i++) {
        float t = 3.14159265f * (float)i / ROUND, across = r * sinf(t), up = r * cosf(t);
        xy[2 * i] = x + w - r + across; xy[2 * i + 1] = y - up;
        xy[2 * (ROUND + 1 + i)] = x + r - across; xy[2 * (ROUND + 1 + i) + 1] = y + up;
    }
    shape(c, at, xy, 2 * (ROUND + 1), 0x3C3E42);
    gui_key(c, at, x + 5 + 16, y, 32, 1, key == 3 ? 0xE0EF : key == 2 ? 0xE0E0 : 0xE0E2);
    gui_text(c, at, x + 5 + 32 + 8, y + 1, 27, 0, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, does);
}
/* The header on the panel, in its middle: what is done now; yellow when it is this player's to do */
static int new_head(const GuiCanvas *c, const SetBoard *n, float k) {
    GuiAt at = new_at(NEW_HEAD, k);
    unsigned rgb = n->turn == 2 ? 0xFFFFFF : 0xFFB80B;
    float pill = n->key ? 22 + pill_wide(n->does) : 0, size = new_size(n->say, 36, 530 - pill, 0), w = 60 + gui_text_wide(n->say, size, 0), x = 960 - (w + pill) / 2;
    SHAPE(c, at, 0x0D0D0D, 652, 528, 1268, 528, 1290, 592, 1290, 594, 630, 594, 630, 592);
    if (!n->say[0]) return 1;
    if (n->key) new_pill(c, at, x + w + 22, 563, n->key, n->does);
    new_picture(c, at, x + 23, 563, 46, gui_tex(page_arc(ARC_STAGE), "melee_com_btn0_preview_stage_icon_01^s"), (int)rgb, 1, 0);
    gui_text(c, at, x + 60, 564, size, 0, TEXT_LEFT, letters(rgb), 1, n->say);
    return 1;
}
static GuiLay *clock_lay(int secs, unsigned *colour) {   /* the box of the game's countdowns as it is then, and its letters' colour */
    GuiLay *l = board_lay(LAY_CLOCK);
    if (!l) return NULL;
    gui_pose(l, "anyone_count_in", 100);
    gui_pose(l, secs <= 1 ? "anyone_count_count_1" : secs <= 3 ? "anyone_count_count_3" : secs <= 5 ? "anyone_count_count_5" : "anyone_count_count_max", 0);
    const float *ink = gui_mat(l, "set_txt_count")->white;
    *colour = 0;
    for (int j = 0; j < 3; j++) *colour |= (unsigned)gui_shown[(int)((ink[j] < 0 ? 0 : ink[j] > 1 ? 1 : ink[j]) * 4095)] << 8 * j;
    return l;
}
/* The time left, in the box the game's own countdowns have, with its looks of the last seconds */
static int new_clock(const GuiCanvas *c, const SetBoard *n, float k) {
    char t[12];
    unsigned colour;
    if (n->secs < 0) return 1;
    GuiLay *l = clock_lay(n->secs, &colour);
    if (!l) return 0;
    GuiAt at = {k, 0, 0, -k, (960 - CELL_2[NEW_CLOCK].sx) * k, (540 - CELL_2[NEW_CLOCK].sy) * k};
    gui_draw(c, l, NULL, at, 1);
    if (n->look == 3) return 1;   /* (its digits are pieces of their own) */
    snprintf(t, sizeof t, "%d", n->secs);
    gui_text(c, gui_where(l, "set_txt_count", at), 0, 0, 40, 100, TEXT_MIDDLE, colour, 1, t);
    return 1;
}
/* The marks of the vote's plate (its cross and its check), drawn here so that they are sharp at any size: strokes of one width with a
 * little round corners, one black edge all round, and a soft shadow; about the middle of a square of n */
static float new_bar(float x, float y, float ax, float ay, float bx, float by, float half) {   /* how far x, y is from this bar's edge, < 0 in it */
    float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy), round = half * 0.3f;
    float u = fabsf(((x - (ax + bx) / 2) * dx + (y - (ay + by) / 2) * dy) / len) - len / 2 + round, v = fabsf(((x - ax) * dy - (y - ay) * dx) / len) - half + round;
    float out = sqrtf((u > 0 ? u * u : 0) + (v > 0 ? v * v : 0)), in = u > v ? u : v;
    return out + (in < 0 ? in : 0) - round;
}
static void new_mark(const GuiCanvas *c, GuiAt at, float x, float y, float n, int check, unsigned rgb) {
    static const float BAR[2][2][4] = {{{-0.29f, -0.29f, 0.29f, 0.29f}, {0.29f, -0.29f, -0.29f, 0.29f}}, {{-0.32f, -0.01f, -0.03f, 0.28f}, {-0.155f, 0.28f, 0.37f, -0.245f}}};
    const float half = 0.093f, edge = 0.05f, black[3] = {0};
    Paint p = paint(rgb);
    float s = n * at.a, mx = at.a * x + at.x, my = at.d * y + at.y;
    for (int v = 0; v < c->h; v++) for (int u = 0; u < c->w; u++) {
        float a = ((float)u + 0.5f - mx) / s, b = ((float)v + 0.5f - my) / s, away[2] = {9, 9};
        if (fabsf(a) > 0.62f || fabsf(b) > 0.62f) continue;
        for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {   /* (0: the shadow's, a little down and right) */
            const float *q = BAR[check][i];
            float d = new_bar(a - (j ? 0 : 0.022f), b - (j ? 0 : 0.03f), q[0], q[1], q[2], q[3], half);
            if (d < away[j]) away[j] = d;
        }
        u16 *to = c->px + ((size_t)v * (size_t)c->w + (size_t)u) * 4;
        float dark = 0.5f - (away[0] - edge) / 0.08f, rim = 0.5f - (away[1] - edge) * s, in = 0.5f - away[1] * s;
        #define UNIT(v) ((v) < 0 ? 0 : (v) > 1 ? 1 : (v))
        gui_put(to, black, UNIT(dark) * 0.45f, 0);
        gui_put(to, black, UNIT(rim), 0);
        gui_put(to, &p.r, UNIT(in), 0);
        #undef UNIT
    }
}
enum { MARK_RED = 0xE8161C, MARK_WHITE = 0xFFFFFF, MARK_TO_COME = 0x4A4A4A };
/* The button in the last column, and under it the step's marks and what A does */
static int new_button(const GuiCanvas *c, const SetBoard *n, float k) {
    if (!n->word[0] || !n->keys || n->one) return 1;   /* (one press: the header has the button) */
    GuiAt at = new_at(NEW_BUTTON, k);
    const float x = 1488, y = 848, w = 328, h = 96;
    int lit = n->ready;
    SHAPE(c, at, lit ? 0xFFFFFF : 0x969696, x, y, x + w, y, x + w, y + h, x, y + h);
    SHAPE(c, at, 0x000000, x + 4, y + 4, x + w - 4, y + 4, x + w - 4, y + h - 4, x + 4, y + h - 4);
    SHAPE(c, at, 0x222222, x + 9, y + 9, x + 62, y + 9, x + 62, y + h - 9, x + 9, y + h - 9);
    SHAPE(c, at, lit ? 0xFFE81C : 0x787874, x + 62, y + 9, x + w - 9, y + 9, x + w - 9, y + h - 9, x + 62, y + h - 9);
    gui_key(c, at, x + 36, y + h / 2, 49, lit ? 1 : 0.45f, 0xE0EF);
    gui_text(c, at, x + 62 + (w - 71) / 2, y + h / 2 + 1, 46, w - 90, TEXT_MIDDLE | TEXT_ULTRA, letters(lit ? 0x764800 : 0x464646), 1, n->word);
    float mx = 1522, my = 988;
    for (int j = 0; j < n->to_mark; j++, mx += 50) {
        new_mark(c, at, mx, my, 52, n->check, j >= n->marked ? MARK_TO_COME : n->check ? MARK_WHITE : MARK_RED);
    }
    gui_key(c, at, mx + 22, my, 45, 1, 0xE0E0);
    gui_text(c, at, mx + 52, my + 1, 28, 140, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, n->unmark ? "Unmark" : "Mark");
    return 1;
}
static void slice_tab(const GuiCanvas *c, GuiAt at, float x, float y, const char *word) {
    float w = gui_text_wide(word, 24, 0) + 44;
    SHAPE(c, at, 0x343436, x, y, x + w + 12, y, x + w - 6, y + 38, x, y + 38);
    gui_text(c, at, x + 16, y + 19, 24, 0, TEXT_LEFT, 0xFFFFFF, 1, word);
}
static int new_row(const GuiCanvas *c, int cell, float y, const char *word, float k) { slice_tab(c, new_at(cell, k), 104, y, word); return 1; }
static int new_tag(const GuiCanvas *c, int i, float k) {   /* who struck the tile it is on */
    GuiAt at = {k, 0, 0, k, 2 * k, 2 * k};
    SHAPE(c, at, 0x000000, 0, 0, 60, 0, 50, 40, 0, 40);
    SHAPE(c, at, i ? 0x1C5CE2 : 0xD62024, 3, 3, 55, 3, 47, 37, 3, 37);
    gui_text(c, at, 26, 20, 25, 0, TEXT_MIDDLE | TEXT_ULTRA, 0xFFFFFF, 1, i ? "P2" : "P1");
    return 1;
}
static int new_hint(const GuiCanvas *c, const SetBoard *n, float k) {   /* the vote to cancel, small and grey at the lower left: B's kind of hint, not a button of the step */
    GuiAt at = new_at(NEW_HINT, k);
    float left = 104, dim = n->hint_key == 2 ? 0.4f : 1;
    int asked = !n->hint_key;   /* (what is said once it is asked: white, it counts down) */
    if (!n->hint[0]) return 1;
    if (n->hint_key) { gui_key(c, at, left + 14, 996, 28, 0.55f * dim, n->hint_key == 3 ? 0xE0EF : 0xE0F0); left += 36; }
    gui_text(c, at, left, 997, 24, 432 - left, TEXT_LEFT, asked ? 0xFFFFFF : 0x9A9A9A, dim, n->hint);
    return 1;
}
static int new_window(const GuiCanvas *c, const SetBoard *n, float k) {
    static const char *const WORD[] = {"No", "Yes"};
    char t[128];
    GuiAt at = {k, 0, 0, -k, (960 - CELL_2[NEW_WINDOW].sx) * k, (540 - CELL_2[NEW_WINDOW].sy) * k};
    if (!n->ask) return menu_window(c, &n->menu, k);
    if (n->ask == 1) return vote_window(c, at, "Vote to cancel this set?", "*Your opponent must agree. Ratings won't change.", WORD, n->sel);
    snprintf(t, sizeof t, "%s voted to cancel this set. Cancel it?", n->name[1]);
    return n->ask != 2 || vote_window(c, at, t, "*Ratings won't change.", WORD, n->sel);
}
/* How the vote ended, or that the other player asks: the plate that says it over a fight, here in the free place between player 2's card and the stages */
static int new_plate(const GuiCanvas *c, const SetBoard *n, float k) {
    SetPlate p;
    if (!n->notice[0]) return 1;
    memset(&p, 0, sizeof p);
    p.vote = n->vote ? SET_VOTE_OPEN : SET_VOTE_NO;
    if (n->vote) { p.hold = n->vote == 1 ? 2 : 0; p.share = n->vote_share; p.number = n->number[1]; p.colour = n->colour[1]; }
    snprintf(p.label[0], sizeof p.label[0], "%s", n->notice);
    return vote_plate(c, &p, k);
}
/* Over the fighter select, in the place of this player's card: the stage of the next game, and under it what B and X do */
enum { PICK_X = 797, PICK_Y = 684, PICK_THEY_X = 1262, PICK_THEY_Y = 694 };   /* where on the screen: the cell, the other's card */
#define PICK_THEY 0.86f
static int new_stage(const GuiCanvas *c, const SetBoard *n, float k) {
    GuiAt at = {k, 0, 0, k, 0, 0};
    const float x = 20, y = 10, w = 346, h = 256;
    char t[24];
    const float out[] = {x, y, x + w, y, x + w, y + h, x, y + h};
    shape_shadow(c, gui_in(at, 7, 8, 0, 1, 1), out, 4, 6, 0.5f);
    shape(c, at, out, 4, 0x101113);
    snprintf(t, sizeof t, "Game %d", n->game);
    gui_text(c, at, x + w / 2, y + 32, 36, 0, TEXT_MIDDLE, 0xFFFFFF, 1, t);
    if (n->stage >= 0 && n->stage < RS_STAGES && pg.stage[n->stage].px) {
        gui_fill(c, &pg.stage[n->stage], gui_in(at, x + w / 2, y + 156, 0, 1, -1), w - 18, 184, 1, 0, 1, 1);
        gui_text(c, at, x + w / 2, y + 225, new_size(n->say, 28, w - 40, TEXT_MIDDLE | TEXT_BOLD), 0, TEXT_MIDDLE | TEXT_BOLD | TEXT_EDGE, 0xFFFFFF, 1, n->say);
    }
    const char *const does[2] = {n->hint, "Costume"};
    for (int i = 0; i < 2; i++) {
        float top = y + h + 12 + (float)i * 56;
        const float bar[] = {x, top, x + w, top, x + w, top + 48, x, top + 48};
        shape_shadow(c, gui_in(at, 5, 6, 0, 1, 1), bar, 4, 4, 0.4f);
        shape(c, at, bar, 4, 0x101113);
        gui_key(c, at, x + 36, top + 24, 40, 1, i ? 0xE0E2 : 0xE0E1);
        gui_text(c, at, x + 70, top + 25, new_size(does[i], 28, w - 90, TEXT_BOLD), 0, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, does[i]);
    }
    return 1;
}
static int new_cell(const GuiCanvas *c, const SetBoard *n, int cell, float k) {   /* 0: a layout is missing, or no memory */
    float x = CELL_2[cell].w / 2, y = CELL_2[cell].h / 2;
    GuiAt own = {k, 0, 0, k, 0, 0};
    if (n->select && cell != NEW_THEY && cell != NEW_CLOCK) return cell != NEW_YOU || new_stage(c, n, k);
    switch (cell) {
    case NEW_YOU: case NEW_THEY: return new_player(c, n, cell == NEW_THEY, k);
    case NEW_TOP: return new_top(c, n, k);
    case NEW_HEAD: return new_head(c, n, k);
    case NEW_BUTTON: return new_button(c, n, k);
    case NEW_CLOCK: return new_clock(c, n, k);
    case NEW_HIGH: return new_row(c, cell, 596, "Starters", k);
    case NEW_LOW: return new_row(c, cell, 846, "Counterpick", k);
    case NEW_CROSS: case NEW_CHECK: new_mark(c, own, x, y, 146, cell == NEW_CHECK, cell == NEW_CHECK ? MARK_WHITE : MARK_RED); return 1;
    case NEW_PLATE: return new_plate(c, n, k);
    case NEW_LOCK: new_picture(c, own, x, y, 76, gui_tex(page_arc(ARC_LOCK), "icon_other_lock_00^t"), -1, 1, 0); return 1;
    case NEW_HINT: return new_hint(c, n, k);
    case NEW_DARK: SHAPE(c, own, 0x000000, 0, 0, 8, 0, 8, 8, 0, 8); return 1;
    case NEW_WINDOW: return new_window(c, n, k);
    case NEW_RAYS: case NEW_POINT: case NEW_RING: case NEW_SPARK: case NEW_WAS: return point_cell(c, n, cell, k);
    default: return new_tag(c, cell == NEW_TAG_2, k);
    }
}
static SetBoard new_part(const SetBoard *n, int cell) {   /* what is on this piece, and nothing else */
    SetBoard p;
    memset(&p, 0, sizeof p);
    p.look = n->look; p.select = n->select;
    if (cell >= NEW_RAYS) { p.point = n->point; if (n->point && (cell == NEW_POINT || cell == NEW_WAS)) p.wins[n->point - 1] = n->wins[n->point - 1]; }
    else if (n->select && cell == NEW_YOU) { p.game = n->game; p.stage = n->stage; memcpy(p.say, n->say, sizeof p.say); memcpy(p.hint, n->hint, sizeof p.hint); }
    else if (cell == NEW_YOU || cell == NEW_THEY) {
        int i = cell == NEW_THEY;
        memcpy(p.name[i], n->name[i], sizeof p.name[i]);
        p.wins[i] = n->wins[i]; p.number[i] = n->number[i]; p.colour[i] = n->colour[i]; p.rating[i] = n->rating[i];
        p.turn = n->turn == i + 1;
    } else if (cell == NEW_TOP) { p.game = n->game; p.over = n->over != 0; }
    else if (cell == NEW_HEAD) { memcpy(p.say, n->say, sizeof p.say); p.turn = n->turn == 2; p.key = n->key; memcpy(p.does, n->does, sizeof p.does); }
    else if (cell == NEW_CLOCK) p.secs = n->secs;
    else if (cell == NEW_HINT) { memcpy(p.hint, n->hint, sizeof p.hint); p.hint_key = n->hint_key; }
    else if (cell == NEW_PLATE) { memcpy(p.notice, n->notice, sizeof p.notice); if (n->vote) { p.vote = n->vote; p.vote_share = n->vote_share; p.number[1] = n->number[1]; p.colour[1] = n->colour[1]; } }
    else if (cell == NEW_WINDOW) { p.ask = n->ask; p.sel = n->sel; memcpy(p.name[1], n->name[1], sizeof p.name[1]); if (!n->ask) p.menu = menu_part(&n->menu, 1); }
    else if (cell == NEW_MENU) { if (n->menu.up) p.menu = menu_part(&n->menu, 0); }
    else if (cell == NEW_BUTTON) {
        memcpy(p.word, n->word, sizeof p.word);
        p.keys = n->keys; p.ready = n->ready; p.to_mark = n->to_mark; p.marked = n->marked; p.check = n->check; p.unmark = n->unmark; p.one = n->one;
    }
    return p;
}
