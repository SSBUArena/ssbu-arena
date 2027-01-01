/* The versus screen of a Ranked set, a part of gpu_set_pictures.c: the stage page turns
 * into it once the stage is decided, and it stays over the game's loading and its own versus card until the fight's first picture.
 * The picked stage grows to the whole screen and goes a little darker, the two players' fighters and names grow with it, the line
 * between them goes; then the halves slide off to the sides, over the fight.
 *
 * It has a picture of its own, as one frame can only show one: made on the page's thread a piece at a time, all but the stage while
 * the page is up, so that it is there when the stage is decided. Where it isn't, or a fighter isn't known, the page goes dark and
 * the game's card is seen, as without it. For the first VERSUS_CLEAR_MS the page itself is drawn, all but the picked stage and the
 * halves fading (slice_away): what is left is what this picture begins with.
 *   begins   versus_begin, on the thread that presents: VERSUS_READ_MS after the stage was decided, or as the page ends;
 *            after a draw once the page's words about it have stood still for SET_READ_MS, or as the page ends
 *            (where no picture was shown for a while as it ended: with the next one, as long as the page was not seen going dark)
 *   ends     set_versus_end: hle_rb_core.c, once the fight's frames run; its GO!; the set's end; or after VERSUS_MAX_MS */
enum { VERSUS_READ_MS = 1000, VERSUS_CLEAR_MS = 130, VERSUS_GROW_MS = 660, VERSUS_LIGHT_MS = 280, VERSUS_OUT_MS = 420, VERSUS_BARE_MS = 200, VERSUS_MAX_MS = 60000, VERSUS_WARM_MS = 1300,
       VERSUS_HIT_MS = VERSUS_GROW_MS - 50 - 150 };   /* (the hit is loudest some 0.12 s after it begins: with the light) */
#define VERSUS_DARK 0.62f          /* how bright the stage is behind the fighters */
#define VERSUS_LARGER 1.585f       /* the fighters, to their size on the page */
/* A fighter ends this far from the middle, and fades before it (only long weapons, wings and capes get there) */
enum { VERSUS_GAP = 20, VERSUS_FADE = 60, VERSUS_FADES = 12, VERSUS_SOFTS = 6, VERSUS_RIM = 3 };
enum { VS_ART_1, VS_ART_2, VS_GROUND_1, VS_GROUND_2, VS_MEDAL_1, VS_MEDAL_2, VS_RATING_1, VS_RATING_2, VS_NAME_1, VS_NAME_2, VS_STAGE, VS_TOP, VS_TAG, VS_STRIP, VS_SHADE, VS_WHITE, VS_SOFT_1, VS_SOFT_2, VERSUS_CELLS };
enum { VS_ART_W = 1512, VS_ART_H = 890, VS_TOP_W = 712, VS_CAP = 34, VS_LINE = 884, VS_LOW = 1080 };
typedef struct { float x, y, w, h; } VersusCell;
static const VersusCell CELL_VS[VERSUS_CELLS] = {
    [VS_ART_1] = {0, 0, VS_ART_W, VS_ART_H}, [VS_ART_2] = {0, 892, VS_ART_W, VS_ART_H},
    [VS_MEDAL_1] = {1514, 0, 170, 170}, [VS_MEDAL_2] = {1686, 0, 170, 170}, [VS_RATING_1] = {1514, 172, 272, 64}, [VS_RATING_2] = {1514, 238, 272, 64},
    [VS_SHADE] = {1790, 172, 8, 96}, [VS_WHITE] = {1800, 172, 8, 8},
    [VS_SOFT_1] = {1514, 310, 378, 222}, [VS_SOFT_2] = {1514, 536, 378, 222},
    [VS_STAGE] = {0, 1784, 1152, 648}, [VS_NAME_1] = {1154, 1784, 760, 130}, [VS_NAME_2] = {1154, 1916, 760, 130},
    [VS_GROUND_1] = {0, 2434, 1010, 484}, [VS_GROUND_2] = {1012, 2434, 1010, 484},
    [VS_STRIP] = {0, 2920, 960, 194}, [VS_TOP] = {962, 2920, VS_TOP_W, 58}, [VS_TAG] = {1676, 2920, 346, 58}};
enum { VERSUS_W = 2024, VERSUS_H = 3116 };
/* How each fighter stands here, by set_fighters.h's numbers: how large (in hundredths of VERSUS_LARGER), and where the head is on
 * the left and on the right side: from that side's edge of the screen, and from the top. The same size on both sides; the place is
 * chosen for the face and the pose to be seen, the weapon or the wings too where there is room */
typedef struct { short size, x[2], y[2]; } VersusFrame;
static const VersusFrame FRAME_OF[] = {
    {98, {240, 640}, {355, 305}}, {102, {480, 380}, {305, 305}}, {78, {520, 340}, {355, 305}}, {78, {440, 440}, {330, 330}}, {74, {420, 440}, {305, 305}},
    {114, {540, 380}, {305, 305}}, {138, {480, 440}, {355, 330}}, {98, {380, 520}, {305, 305}}, {114, {400, 500}, {305, 305}}, {106, {540, 380}, {280, 280}},
    {122, {480, 440}, {305, 305}}, {70, {460, 240}, {280, 280}}, {142, {460, 460}, {430, 430}}, {86, {600, 262}, {355, 355}}, {106, {500, 420}, {305, 305}},
    {98, {600, 260}, {355, 355}}, {102, {440, 460}, {330, 305}}, {98, {340, 460}, {305, 355}}, {106, {240, 600}, {380, 380}}, {114, {420, 500}, {305, 305}},
    {134, {440, 480}, {355, 355}}, {98, {540, 340}, {305, 305}}, {102, {460, 440}, {355, 330}}, {98, {540, 360}, {355, 355}}, {98, {520, 340}, {305, 305}},
    {86, {460, 240}, {330, 355}}, {78, {520, 240}, {280, 305}}, {70, {240, 600}, {305, 305}}, {70, {240, 520}, {305, 355}}, {110, {300, 600}, {355, 355}},
    {102, {440, 400}, {455, 455}}, {70, {240, 500}, {355, 305}}, {70, {460, 240}, {305, 355}}, {70, {460, 240}, {280, 305}}, {98, {440, 460}, {305, 305}},
    {90, {640, 260}, {305, 305}}, {102, {440, 240}, {380, 355}}, {98, {460, 440}, {280, 280}}, {102, {500, 400}, {305, 305}}, {106, {560, 340}, {305, 305}},
    {102, {500, 380}, {305, 305}}, {98, {500, 380}, {305, 305}}, {102, {380, 500}, {305, 305}}, {106, {400, 500}, {355, 330}}, {82, {580, 240}, {305, 305}},
    {114, {420, 500}, {305, 305}}, {98, {540, 280}, {305, 305}}, {110, {340, 560}, {305, 305}}, {106, {380, 520}, {305, 305}}, {110, {540, 400}, {305, 305}},
    {94, {420, 400}, {280, 280}}, {98, {320, 520}, {305, 305}}, {90, {240, 500}, {305, 305}}, {70, {440, 240}, {355, 355}}, {118, {440, 480}, {330, 330}},
    {70, {440, 360}, {280, 280}}, {70, {340, 560}, {305, 355}}, {102, {440, 480}, {305, 305}}, {90, {280, 600}, {455, 455}}, {86, {440, 440}, {355, 305}},
    {70, {460, 400}, {305, 305}}, {70, {240, 640}, {280, 305}}, {122, {440, 460}, {355, 355}}, {70, {240, 240}, {305, 305}}, {70, {400, 340}, {355, 355}},
    {98, {380, 460}, {305, 305}}, {70, {240, 580}, {355, 355}}, {78, {460, 400}, {305, 305}}, {70, {240, 460}, {355, 305}}, {130, {500, 420}, {355, 355}},
    {70, {340, 520}, {305, 305}}, {110, {520, 240}, {280, 305}}, {106, {340, 480}, {280, 280}}, {102, {560, 340}, {280, 305}}, {130, {480, 440}, {305, 305}},
    {102, {440, 360}, {380, 355}}, {118, {440, 480}, {355, 330}}, {98, {380, 520}, {355, 355}}, {70, {240, 460}, {305, 305}}, {102, {360, 520}, {305, 355}},
    {70, {240, 240}, {355, 355}}, {106, {460, 440}, {305, 305}}, {70, {460, 240}, {355, 355}}, {110, {260, 640}, {400, 400}}, {94, {420, 460}, {305, 305}},
    {94, {620, 240}, {380, 355}}};
_Static_assert(sizeof FRAME_OF / sizeof *FRAME_OF == sizeof HALF_OF / sizeof *HALF_OF, "a frame for every fighter");
static const VersusFrame FRAME_ALSO[sizeof HALF_ALSO / sizeof *HALF_ALSO] = {   /* the costumes with a picture of their own */
    {102, {520, 380}, {380, 355}}, {106, {560, 360}, {305, 305}}, {70, {260, 640}, {355, 380}}, {102, {480, 420}, {380, 355}}, {102, {340, 580}, {305, 305}},
    {102, {420, 500}, {330, 330}}, {98, {520, 400}, {355, 355}}, {102, {420, 500}, {305, 305}}, {98, {260, 640}, {355, 355}}, {102, {540, 380}, {355, 355}},
    {70, {500, 240}, {305, 280}}, {70, {500, 240}, {305, 305}}, {70, {240, 240}, {355, 380}}, {98, {600, 320}, {355, 355}}, {110, {480, 440}, {305, 305}},
    {98, {260, 280}, {355, 400}}, {78, {240, 560}, {355, 355}}, {102, {620, 260}, {380, 305}}, {102, {520, 240}, {400, 355}}, {102, {420, 420}, {355, 380}},
    {78, {580, 240}, {305, 305}}, {102, {580, 340}, {330, 355}}, {102, {300, 600}, {380, 400}}, {102, {440, 460}, {355, 355}}};
static const float HEAD_PAGE[2] = {400, 175};   /* the middle of every fighter's head on the page (HALF_OF; the right half's is 1150 further) */
/* The same for one of them: its size, its head here and on its piece, and how large the piece is shown (a large one's is drawn smaller:
 * on the page more of it is seen) */
typedef struct { float size, x, y, px, py, shown; } VersusStand;
static VersusStand versus_stand(int number, int colour, int i) {
    static const VersusFrame other = {90, {460, 460}, {330, 330}};
    const int pose = half_pose(number, colour);
    const VersusFrame *f = pose >= 0 ? &FRAME_ALSO[pose] : number >= 0 && number < (int)(sizeof FRAME_OF / sizeof *FRAME_OF) ? &FRAME_OF[number] : &other;
    const int as = half_turned(number, colour, i) ? !i : i;   /* (mirrored, it stands as on the other side) */
    VersusStand a = {(float)f->size / 100, (float)f->x[as], (float)f->y[as], 0, 0, 1};
    if (a.size > 1.1f) a.shown = a.size / 1.1f;
    a.px = a.x / a.shown + 276; a.py = a.y / a.shown;
    if (i) { a.x = 1920 - a.x; a.px = VS_ART_W - a.px; }
    return a;
}

/* What it shows; compared by its bytes */
typedef struct { char name[2][40]; int wins[2], number[2], colour[2], rating[2], game, stage; } Versus;   /* stage: -1 not decided yet */
static struct {                     /* (page_lock) */
    Versus has[2];
    float k[2], name_z[2][2];       /* name_z: how large the names are on the page, to their size here */
    u8 *px[2];
    int w[2], h[2], front, used, bad;
    unsigned version, made[2];
    int up, lit, hit;               /* hit: it was heard to land; lit: the page was shown last with this ready to follow it, and not going dark */
    ULONGLONG decided_at, in_at, out_at;   /* on board_now's clock */
} versus = {.front = -1, .used = -1};

static int versus_wants(Versus *v) {   /* (page_lock held) 0: the page that is up can't go on to it */
    const SetBoard *n = &over_scene.want;
    memset(v, 0, sizeof *v);
    if (!set_versus_on() || !over_scene.up || !over_scene.shown || !over_scene.in_at || n->look != 3 || n->select || n->number[0] < 0 || n->number[1] < 0) return 0;
    memcpy(v->name, n->name, sizeof v->name); memcpy(v->wins, n->wins, sizeof v->wins); memcpy(v->number, n->number, sizeof v->number);
    memcpy(v->colour, n->colour, sizeof v->colour); memcpy(v->rating, n->rating, sizeof v->rating);
    v->game = n->game; v->stage = -1;
    for (int i = 0; n->decided && i < RS_STAGES; i++) if (over_scene.mark[i].kind == SET_MARK_CHECK) v->stage = i;
    return 1;
}
static void versus_free(void) {     /* (page_lock held) */
    if (versus.up) return;
    free(versus.px[0]); free(versus.px[1]);
    versus.px[0] = versus.px[1] = NULL;
    versus.front = versus.used = -1; versus.lit = 0;
}

/* ---- its pieces ---- */
static float versus_name_size(const char *t) { return new_size(t, 100, 700, 0); }
static void versus_art(const GuiCanvas *c, const Versus *v, int i, float k) {
    int number = v->number[i], colour = v->colour[i] < 0 ? 0 : v->colour[i];
    if (number >= (int)(sizeof HALF_OF / sizeof *HALF_OF)) return;
    const VersusStand a = versus_stand(number, colour, i);
    const float f = k * VERSUS_LARGER * a.size / a.shown;
    GuiTex who = half_fighter(number, colour);
    if (!who.px) return;
    GuiAt at = {f, 0, 0, f, a.px * k - HEAD_PAGE[0] * f, a.py * k - HEAD_PAGE[1] * f};
    float x, y, z = half_place(number, colour, &x, &y), w = (float)who.w * z;
    const int turned = half_turned(number, colour, i);
    x += w / 2; y += (float)who.h * z / 2;
    if (turned) x = 2 * HEAD_PAGE[0] - x;
    half_smaller(&who, z * f);
    new_picture(c, at, x + 16, y + 16, w, &who, 0x140810, 0.373f, turned);
    new_picture(c, at, x, y, w, &who, -1, 1, turned);
    free(who.px);
}
static void versus_soft(const GuiCanvas *c, const Versus *v, int i, float k) {   /* the fighter's shape in black, soft */
    float *a = calloc((size_t)c->w * (size_t)c->h, sizeof *a), *b = calloc((size_t)c->w * (size_t)c->h, sizeof *b);
    int r = (int)(7 * k + 0.5f);
    versus_art(c, v, i, k / 4);
    for (size_t j = 0; a && j < (size_t)c->w * (size_t)c->h; j++) { a[j] = (float)c->px[j * 4 + 3] / 65535; memset(c->px + j * 4, 0, 8); }
    for (int n = 0; a && b && n < 3; n++) {
        for (int y = 0; y < c->h; y++) smear(b + (size_t)y * (size_t)c->w, a + (size_t)y * (size_t)c->w, c->w, 1, r);
        for (int x = 0; x < c->w; x++) smear(a + x, b + x, c->h, c->w, r);
    }
    for (size_t j = 0; a && b && j < (size_t)c->w * (size_t)c->h; j++) gui_put(c->px + j * 4, (const float[3]){0, 0, 0}, a[j], 0);
    free(a); free(b);
}
static void versus_strip(const GuiCanvas *c, float k) {   /* as half_ground's under the names */
    const Paint dark = paint(0x0F1013), stripe = paint(0x1E2025);
    for (int y = 0; y < c->h; y++) for (int x = 0; x < c->w; x++) {
        float way = fmodf(((float)(x + y) + 1) / k, 24), on = slice_unit(0.5f + (6 - fabsf(way - 6)) * 0.7071f * k) + slice_unit(0.5f + (6 - fabsf(way - 30)) * 0.7071f * k);
        const float dot[3] = {dark.r + (stripe.r - dark.r) * on, dark.g + (stripe.g - dark.g) * on, dark.b + (stripe.b - dark.b) * on};
        gui_put(c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4, dot, 1, 0);
    }
}
static void versus_cell(const GuiCanvas *c, const Versus *v, int cell, float k) {
    GuiAt own = {k, 0, 0, k, 0, 0};
    const VersusCell *q = &CELL_VS[cell];
    char t[56];
    switch (cell) {
    case VS_ART_1: case VS_ART_2: versus_art(c, v, cell - VS_ART_1, k); return;
    case VS_SOFT_1: case VS_SOFT_2: versus_soft(c, v, cell - VS_SOFT_1, k); return;
    case VS_GROUND_1: case VS_GROUND_2: half_ground(c, cell - VS_GROUND_1, half_colour(cell - VS_GROUND_1, v->number[0], v->number[1]), k); return;
    case VS_MEDAL_1: case VS_MEDAL_2: slice_medal(c, own, q->w / 2, q->h / 2, v->wins[cell - VS_MEDAL_1]); return;
    case VS_RATING_1: case VS_RATING_2:
        snprintf(t, sizeof t, "%d", v->rating[cell - VS_RATING_1]);
        half_rating(c, own, 5, q->h / 2, v->rating[cell - VS_RATING_1] > 0 ? t : "-");
        return;
    case VS_NAME_1: gui_text(c, own, 10, q->h / 2, versus_name_size(v->name[0]), 0, TEXT_LEFT, 0xFFFFFF, 1, v->name[0]); return;
    case VS_NAME_2: gui_text(c, own, q->w - 10, q->h / 2, versus_name_size(v->name[1]), 0, TEXT_RIGHT, 0xFFFFFF, 1, v->name[1]); return;
    case VS_STAGE: if (v->stage >= 0) slice_enlarge(c, &pg.stage[v->stage], 0); return;
    case VS_TOP: { SetBoard n = {.look = 3, .game = v->game}; new_top(c, &n, k); return; }
    case VS_TAG:
        if (v->stage < 0) return;
        SHAPE(c, own, 0x6E7278, 14, 12, 18, 12, 4, 44, 0, 44);
        snprintf(t, sizeof t, "%s%s%s", SLICE_NAME[v->stage][0], SLICE_NAME[v->stage][1] ? " " : "", SLICE_NAME[v->stage][1] ? SLICE_NAME[v->stage][1] : "");   /* (as the page has it) */
        gui_text(c, own, 40, 29, new_size(t, 28, q->w - 44, TEXT_BOLD), 0, TEXT_LEFT | TEXT_BOLD, 0xC8CBD0, 1, t);
        return;
    case VS_STRIP: versus_strip(c, k); return;
    case VS_SHADE:                  /* (slice_picture's, darker down to the name) */
        for (int y = 0; y < c->h; y++) for (int x = 0; x < c->w; x++)
            gui_put(c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4, (const float[3]){0, 0, 0}, slice_unit((((float)y + 0.5f) / (float)c->h - 0.6f) / 0.3f) * 165 / 255, 0);
        return;
    case VS_WHITE: SHAPE(c, own, 0xFFFFFF, 0, 0, 8, 0, 8, 8, 0, 8); return;
    }
}
static unsigned versus_differs(const Versus *a, const Versus *b) {   /* a bit for each piece that is another one */
    unsigned d = 0;
    int colours = a->number[0] != b->number[0] || a->number[1] != b->number[1];
    for (int i = 0; i < 2; i++) {
        if (a->number[i] != b->number[i] || a->colour[i] != b->colour[i]) d |= 1u << (VS_ART_1 + i) | 1u << (VS_SOFT_1 + i);
        if (colours) d |= 1u << (VS_GROUND_1 + i);
        if (a->wins[i] != b->wins[i]) d |= 1u << (VS_MEDAL_1 + i);
        if (a->rating[i] != b->rating[i]) d |= 1u << (VS_RATING_1 + i);
        if (memcmp(a->name[i], b->name[i], sizeof a->name[i])) d |= 1u << (VS_NAME_1 + i);
    }
    if (a->stage != b->stage) d |= 1u << VS_STAGE | 1u << VS_TAG;
    if (a->game != b->game) d |= 1u << VS_TOP;
    return d;
}
static void versus_step(void) {     /* (the page's thread) one piece, so that the page's own never wait for long */
    static struct { u8 *px; Versus v; float k; int w, h; unsigned due; ULONGLONG spent; } make;
    Versus v;
    AcquireSRWLockExclusive(&page_lock);
    float k = over_scene.want_k;
    int at = versus.front, wants = versus_wants(&v) && !versus.up && !versus.bad && k > 0 && (v.stage >= 0 || board_now() - over_scene.in_at > VERSUS_WARM_MS);
    int due = wants && versus.used == at && (at < 0 || versus.k[at] != k || memcmp(&v, &versus.has[at], sizeof v));
    ReleaseSRWLockExclusive(&page_lock);
    if (!wants || (make.px && make.k != k)) { free(make.px); memset(&make, 0, sizeof make); }
    if (!due) return;
    ULONGLONG start = GetTickCount64();
    if (!make.px) {
        make.w = (int)ceilf(VERSUS_W * k) + 1; make.h = (int)ceilf(VERSUS_H * k) + 1; make.k = k; make.spent = 0;
        size_t size = (size_t)make.w * (size_t)make.h * 4;
        make.px = calloc(1, size);
        if (make.px && at >= 0 && versus.k[at] == k) { memcpy(make.px, versus.px[at], size); make.v = versus.has[at]; make.due = 0; }   /* (only this thread frees or changes it) */
        else { make.v = v; make.due = (1u << VERSUS_CELLS) - 1; }
    }
    int ok = make.px != NULL;
    if (ok) { make.due |= versus_differs(&make.v, &v); make.v = v; }
    for (int i = 0; ok && i < VERSUS_CELLS; i++) {
        if (!(make.due >> i & 1)) continue;
        const VersusCell *q = &CELL_VS[i];
        GuiCanvas c = {NULL, (int)ceilf(q->w * k), (int)ceilf(q->h * k)};
        c.px = calloc((size_t)c.w * (size_t)c.h, 8);
        ok = c.px != NULL;
        if (ok) { versus_cell(&c, &v, i, k); canvas_put(&c, make.px, make.w, (int)(q->x * k), (int)(q->y * k)); }
        free(c.px);
        make.due &= ~(1u << i);
        break;
    }
    make.spent += GetTickCount64() - start;
    if (ok && make.due) return;
    if (!ok) os_log("[set] the versus screen can't be drawn (no memory): the game's own\n");
    else os_log("[set] the versus screen is drawn, %d x %d, %s, in %.2f s\n", make.w, make.h, v.stage < 0 ? "no stage yet" : RANKED_STAGES[v.stage].name, (double)make.spent / 1000.0);
    AcquireSRWLockExclusive(&page_lock);
    if (!ok) { versus.bad = 1; free(make.px); }
    else if (versus.up || versus.used != at) { ReleaseSRWLockExclusive(&page_lock); return; }   /* (it began meanwhile, with the one there is) */
    else {
        int to = at == 0;
        free(versus.px[to]);         /* (not the one in use) */
        versus.px[to] = make.px; versus.w[to] = make.w; versus.h[to] = make.h; versus.k[to] = k; versus.has[to] = v;
        for (int i = 0; i < 2; i++) versus.name_z[to][i] = new_size(v.name[i], 58, 872, 0) / versus_name_size(v.name[i]);
        versus.made[to] = ++versus.version;
        versus.front = to;
    }
    memset(&make, 0, sizeof make);
    ReleaseSRWLockExclusive(&page_lock);
}

/* ---- it moves ---- */
#define VERSUS_VERSION 0x5EE00000u   /* (each picture's own range: gpu_set_ranking.h) */
static float versus_mix(float a, float b, float u) { return a + (b - a) * u; }
static float versus_grown(int ms) { return enter_stop(powf(enter_part(ms, 0, VERSUS_GROW_MS), 1.35f)); }   /* 0 as on the page, 1 all of it */
static float versus_gone(int out) { return powf(enter_part(out, 0, VERSUS_OUT_MS), 2.4f); }   /* slowly at first */

/* (page_lock held; the thread that presents, with the page) */
static void versus_up(int at, ULONGLONG now) {
    versus.up = 1; versus.used = at; versus.in_at = now; versus.out_at = versus.decided_at = 0; versus.lit = versus.hit = 0;
    os_log("[set] versus: up, game %d on %s\n", versus.has[at].game, RANKED_STAGES[versus.has[at].stage].name);
    set_end_sound(VERSUS_SOUND);
}
static void versus_begin(ULONGLONG now) {
    Versus v;
    if (versus.up) return;
    int at = versus.front, lit = versus.lit;
    versus.lit = 0;
    if (!versus_wants(&v) || v.stage < 0) { versus.decided_at = 0; return; }
    if (!versus.decided_at) versus.decided_at = now;
    if (over_scene.want.ask || at < 0 || versus.k[at] != over_scene.want_k || memcmp(&v, &versus.has[at], sizeof v)) return;
    int read = over_scene.want.again ? board_read(now) >= SET_READ_MS : now - versus.decided_at >= VERSUS_READ_MS;
    if (over_scene.out_at ? now - over_scene.out_at > BOARD_PAGE_HOLD_MS && !lit : !read) { versus.lit = !over_scene.out_at; return; }   /* (once the page goes dark it is too late) */
    if (set_versus_due()) versus_up(at, now);
}
/* The page ended, and was over, while no picture was shown: this comes with the next one all the same */
static int versus_late(void) { return !versus.up && versus.lit && !over_scene.up && over_scene.out_at && versus.front >= 0; }   /* (page_lock held) */
void set_versus_end(const char *why) {
    AcquireSRWLockExclusive(&page_lock);
    versus.lit = 0;
    if (versus.up && !versus.out_at) {
        ULONGLONG now = board_now(), all = versus.in_at + VERSUS_CLEAR_MS + VERSUS_GROW_MS;
        versus.out_at = now > all ? now : all;   /* (never before it is whole) */
        os_log("[set] versus: over after %llu ms: %s\n", now - versus.in_at, why);
    }
    ReleaseSRWLockExclusive(&page_lock);
}
int set_versus_up(void) {
    AcquireSRWLockShared(&page_lock);
    int up = versus.up || versus_late();
    ReleaseSRWLockShared(&page_lock);
    return up;
}
int set_versus_takes(void) {
    Versus v;
    AcquireSRWLockShared(&page_lock);
    int up = versus.up || versus_late(), soon = !up && versus_wants(&v) && v.stage >= 0;
    ReleaseSRWLockShared(&page_lock);
    return up ? 2 : soon && set_versus_due();
}

typedef struct { const u8 *px; unsigned w, h, version; float k, s, x0, y0; } VersusPen;
static unsigned versus_tint(unsigned rgb, float bright, float alpha) {
    #define LIT(v) ((unsigned)((float)((v) & 255) * bright + 0.5f))
    return OVL_RGBA(LIT(rgb >> 16), LIT(rgb >> 8), LIT(rgb), (unsigned)(255 * slice_unit(alpha) + 0.5f));
    #undef LIT
}
/* A piece, z times as large, its upper left corner at x, y; what is outside of `in` (left, top, right, low) is cut off */
static void versus_piece(const VersusPen *p, int cell, float x, float y, float z, const float in[4], unsigned tint) {
    const VersusCell *q = &CELL_VS[cell];
    float l = x, t = y, r = x + q->w * z, b = y + q->h * z;
    if (in) { l = l > in[0] ? l : in[0]; t = t > in[1] ? t : in[1]; r = r < in[2] ? r : in[2]; b = b < in[3] ? b : in[3]; }
    if (r <= l || b <= t) return;
    ovl_image_tint(p->px, p->w, p->h, p->version, floorf(q->x * p->k) + (l - x) / z * p->k, floorf(q->y * p->k) + (t - y) / z * p->k, (r - l) / z * p->k, (b - t) / z * p->k,
                   p->x0 + l * p->s, p->y0 + t * p->s, (r - l) * p->s, (b - t) * p->s, tint, 0);
}
static void versus_quad(const VersusPen *p, const float at[8], const float from[8], unsigned tint) {   /* from: NULL: one colour */
    float to[8], dot[8];
    for (int i = 0; i < 8; i++) {
        to[i] = (i & 1 ? p->y0 : p->x0) + at[i] * p->s;
        dot[i] = floorf((i & 1 ? CELL_VS[VS_WHITE].y : CELL_VS[VS_WHITE].x) * p->k) + 4 * p->k;
    }
    ovl_image_quad(p->px, p->w, p->h, p->version, from ? from : dot, to, tint, 0);
}
static void versus_rect(const VersusPen *p, float l, float t, float r, float b, unsigned tint) {
    if (r > l && b > t) versus_quad(p, (const float[8]){l, t, r, t, r, b, l, b}, NULL, tint);
}
/* ms: since the page is cleared; out: since it ends, -1: it doesn't yet; loads: since it began, for what goes on all the while */
static void versus_parts(const VersusPen *p, const Versus *v, const float name_z[2], int ms, int out, float w, float h) {
    const float u = versus_grown(ms), gone = out < 0 ? 0 : versus_gone(out), bare = out < 0 ? 1 : 1 - enter_part(out, 0, VERSUS_BARE_MS);
    const float slow = 1 - expf(-(float)ms / 6000), line = versus_mix(HALF_S - 4, VS_LINE, u), low = versus_mix(HALF_H - 4, VS_LOW, u), mid = versus_mix(HALF_S + 55, 986, u);
    const unsigned white = versus_tint(0xF0F2F5, 1, 1);
    /* the page's ground, the halves' colours, the stage over them */
    versus_quad(p, (const float[8]){-p->x0 / p->s, -p->y0 / p->s, (w - p->x0) / p->s, -p->y0 / p->s, (w - p->x0) / p->s, (h - p->y0) / p->s, -p->x0 / p->s, (h - p->y0) / p->s}, NULL, versus_tint(0x0D0D0D, 1, bare));
    for (int i = 0; u < 1 && i < 2; i++) {   /* (they get longer with the halves; without the strip the names are on, on the page) */
        const VersusCell *q = &CELL_VS[VS_GROUND_1 + i];
        const float l = floorf(q->x * p->k) + (i ? 50 * p->k : 0), t = floorf(q->y * p->k), r = l + 960 * p->k, b = t + (HALF_S - 5) * p->k, x = i ? 960 : 0;
        versus_quad(p, (const float[8]){x, 0, x + 960, 0, x + 960, line, x, line}, (const float[8]){l, t, r, t, r, b, l, b}, versus_tint(0xFFFFFF, 1, 1));
    }
    float wide[RS_STAGES] = {0}, lean = SLICE_H * SLICE_LEAN;
    Slice all[RS_STAGES];
    wide[v->stage] = 1;
    slices_places(all, wide, v->game == 1 ? RS_STARTERS : RS_STAGES);
    const Slice a = all[v->stage];
    const float first[8] = {a.x + lean, SLICE_TOP, a.x + lean + a.w, SLICE_TOP, a.x + a.w, SLICE_LOW, a.x, SLICE_LOW}, last[8] = {0, 0, 1920, 0, 1920, 1080, 0, 1080};
    const float cx = versus_mix(a.x + (a.w + lean) / 2, 960, u), cy = versus_mix((SLICE_TOP + SLICE_LOW) / 2.0f, 540, u);
    const float dots = versus_mix(SLICE_H / 256.0f, 1080 / 256.0f * (1.02f + 0.07f * slow), u) * 256 / CELL_VS[VS_STAGE].h;   /* (how large one of the piece's own is) */
    float to[8], from[8];
    for (int i = 0; i < 8; i++) {
        const VersusCell *q = &CELL_VS[VS_STAGE];
        to[i] = versus_mix(first[i], last[i], u);
        from[i] = i & 1 ? floorf(q->y * p->k) + (q->h / 2 + (to[i] - cy) / dots) * p->k : floorf(q->x * p->k) + (q->w / 2 + (to[i] - cx) / dots) * p->k;
    }
    for (int j = 0; u < 1 && j < 2; j++) {   /* (the red edge of the slice under the cursor, and black between it and the picture) */
        const float o = (j ? 5 : 12) * slice_unit(u * 8), x = o * 1.1f;
        versus_quad(p, (const float[8]){to[0] - x, to[1] - o, to[2] + x, to[3] - o, to[4] + x, to[5] + o, to[6] - x, to[7] + o}, NULL, versus_tint(j ? 0x08080A : 0xFF2E2E, 1, 1));
    }
    versus_quad(p, to, from, versus_tint(0xFFFFFF, versus_mix(1, VERSUS_DARK, u), bare));
    if (u < 1) {
        const VersusCell *q = &CELL_VS[VS_SHADE];
        float l = floorf(q->x * p->k) + 2 * p->k, r = l + 4 * p->k, t = floorf(q->y * p->k) + 0.5f, b = t + q->h * p->k - 1;
        versus_quad(p, to, (const float[8]){l, t, r, t, r, b, l, b}, versus_tint(0xFFFFFF, 1, 1 - u));
    }
    /* the two halves; the page's line between them gets thinner until there is none (but at the bottom) */
    const float thin = versus_mix(8, 0, u);
    const float gap = u * (VERSUS_GAP + VERSUS_FADE), fade = u * VERSUS_FADE;
    for (int i = 0; i < 2; i++) {
        const VersusStand a = versus_stand(v->number[i], v->colour[i], i);
        const float side = i ? 1 : -1, dx = side * gone * 1010, z = versus_mix(a.shown / (VERSUS_LARGER * a.size), a.shown, u);
        const float x = versus_mix(HEAD_PAGE[0] + (i ? 1150 : 0), a.x - side * 26 * slow, u) + dx - a.px * z, y = versus_mix(HEAD_PAGE[1], a.y, u) - a.py * z;
        for (int soft = u > 0; soft >= 0; soft--) {
            const int cell = (soft ? VS_SOFT_1 : VS_ART_1) + i, fades = soft ? VERSUS_SOFTS : VERSUS_FADES;
            const float edge = 960 + side * (thin + gap + (soft ? 10 : 0)) + dx, sx = soft ? x + side * 8 * u : x, sy = soft ? y + 14 * u : y, sz = soft ? z * 4 : z, dim = soft ? 0.85f * u : 1;
            versus_piece(p, cell, sx, sy, sz, (const float[4]){i ? edge : 0, 0, i ? 1920 : edge, line}, versus_tint(0xFFFFFF, 1, dim));
            for (int j = 0; u > 0 && j < fades; j++) {
                const float wide = fade / (float)fades, from = edge - side * wide * (float)j, until = from - side * wide;
                versus_piece(p, cell, sx, sy, sz, (const float[4]){i ? until : from, 0, i ? from : until, line}, versus_tint(0xFFFFFF, 1, dim * (1 - ((float)j + 0.5f) / (float)fades)));
            }
        }
    }
    for (int i = 0; i < 2; i++) {
        const float side = i ? 1 : -1, dx = side * gone * 1010, l = (i ? 960 + thin : 0) + dx, r = (i ? 1920 : 960 - thin) + dx;
        versus_piece(p, VS_RATING_1 + i, (i ? 1920 - 508 - RATING_W : 508) - 5, HALF_S - 24 - RATING_H / 2 - 32, 1, NULL, versus_tint(0xFFFFFF, 1, 1 - 5 * u));
        versus_piece(p, VS_STRIP, i ? r - CELL_VS[VS_STRIP].w : l, line + 8, 1, (const float[4]){l, line + 8, r, low}, versus_tint(0xFFFFFF, 1, 1));
        versus_rect(p, l, line, r, line + 8, white);
        if (low < 1080) versus_rect(p, l, low, r, low + 9, white);
        const float rim = 960 + side * (thin > VERSUS_RIM ? thin : VERSUS_RIM) + dx;   /* (between the names and the medals the line stays) */
        versus_rect(p, i ? 960 + dx : rim, line, i ? rim : 960 + dx, low, white);
        float n = versus_mix(name_z[i], 1, u), edge = versus_mix(40, 60, u);
        versus_piece(p, VS_NAME_1 + i, (i ? 1920 - edge - (CELL_VS[VS_NAME_2].w - 10) * n : edge - 10 * n) + dx, mid - CELL_VS[VS_NAME_1].h / 2 * n, n, NULL, versus_tint(0xFFFFFF, 1, 1));
        float m = versus_mix(1, 0.91f, u), half = CELL_VS[VS_MEDAL_1].w / 2 * m;
        versus_piece(p, VS_MEDAL_1 + i, versus_mix(half_medal(i), i ? 1070 : 850, u) + dx - half, versus_mix(SLICE_MEDAL_Y, 986, powf(u, 1.3f)) - half, m, NULL, versus_tint(0xFFFFFF, 1, 1));
        if (!i && thin > 0) versus_rect(p, 960 - thin, 0, 960 + thin, low + 9 < 1080 ? low + 9 : 1080, white);
    }
    /* the header: it gets longer for the stage's name */
    const float up = -80 * slice_unit(gone * 2.5f), more = CELL_VS[VS_TAG].w * u * 0.86f, left = 960 - (VS_TOP_W + more) / 2, cut = VS_TOP_W - VS_CAP;
    versus_piece(p, VS_TOP, left, up, 1, (const float[4]){left, up, left + cut, up + 58}, versus_tint(0xFFFFFF, 1, 1));
    versus_rect(p, left + cut, up, left + cut + more, up + 54, versus_tint(0x0D0D0D, 1, 1));
    versus_piece(p, VS_TOP, left + more, up, 1, (const float[4]){left + cut + more, up, left + VS_TOP_W + more, up + 58}, versus_tint(0xFFFFFF, 1, 1));
    versus_piece(p, VS_TAG, left + 584, up, 1, NULL, versus_tint(0xFFFFFF, 1, 3 * u - 2));
    /* a short light as it stands */
    float light = ms < VERSUS_GROW_MS - 50 || out >= 0 ? 0 : 0.35f * (1 - enter_part(ms, VERSUS_GROW_MS - 50, VERSUS_GROW_MS - 50 + VERSUS_LIGHT_MS));
    if (light > 0) versus_rect(p, 0, 0, 1920, 1080, versus_tint(0xFFFFFF, 1, light));
}
int set_versus_draw(float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920;
    ULONGLONG now = board_now();
    AcquireSRWLockExclusive(&page_lock);
    if (versus_late()) { versus.lit = 0; if (set_versus_due()) versus_up(versus.front, now); }
    if (!versus.up) versus.used = versus.front;
    int at = versus.used;
    if (versus.up && !versus.out_at && now - versus.in_at > VERSUS_MAX_MS) { versus.out_at = now; os_log("[set] versus: NO fight came\n"); }
    if (versus.up && versus.out_at && now >= versus.out_at + VERSUS_OUT_MS) { versus.up = 0; versus.used = versus.front; }
    int up = versus.up && at >= 0, ms = (int)(now - versus.in_at) - VERSUS_CLEAR_MS, out = versus.out_at && now >= versus.out_at ? (int)(now - versus.out_at) : -1;
    if (up && ms < 0 && !over_scene.up) { versus.in_at -= (ULONGLONG)-ms; ms = 0; }   /* (the page is gone already) */
    if (up && !versus.hit && ms >= VERSUS_HIT_MS) { versus.hit = 1; if (out < 0) set_end_sound(VERSUS_HIT); }
    slice_away = up && ms < 0 ? (float)(ms + VERSUS_CLEAR_MS) / VERSUS_CLEAR_MS : 0;
    if (up && ms >= 0 && over_scene.out_at) over_scene.up = 0;   /* (the page is under it: over, as set_board_draw would find) */
    if (up) page_wake();   /* (its picture is kept) */
    ReleaseSRWLockExclusive(&page_lock);
    if (!up || ms < 0 || s < 0.1f) return 0;
    const VersusPen pen = {versus.px[at], (unsigned)versus.w[at], (unsigned)versus.h[at], VERSUS_VERSION + (versus.made[at] & 0xFFFFF), versus.k[at], s,
                           floorf((w - 1920 * s) / 2), floorf((h - 1080 * s) / 2)};
    versus_parts(&pen, &versus.has[at], versus.name_z[at], ms, out, w, h);
    return 1;
}
static void versus_warm(void) {     /* (the thread that presents, while the page is up) it goes to the graphics card a piece a frame */
    AcquireSRWLockShared(&page_lock);
    int at = versus.used;
    ReleaseSRWLockShared(&page_lock);
    if (at >= 0) ovl_image_warm(versus.px[at], (unsigned)versus.w[at], (unsigned)versus.h[at], VERSUS_VERSION + (versus.made[at] & 0xFFFFF));
}
