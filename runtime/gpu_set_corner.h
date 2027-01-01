/* The tag in the top right corner while a Ranked search waits in its stage (gpu_set.h SetCorner), a part of
 * gpu_set_pictures.c: the crown on a gold block, "Searching" and how long it has been, and under it how many players are in sets.
 * With an opponent the gold runs over the whole tag, which says "Opponent found"; it comes in like that where they are there already. Its pieces are drawn once, on the page's thread,
 * with the player's own game's letters and crown; each frame only places them. All places are for 1920 x 1080, from the right edge. */
enum { CORNER_PLATE, CORNER_GOLD, CORNER_WHITE, CORNER_BLOCK, CORNER_BLOCK_FOUND, CORNER_SEARCHING, CORNER_FOUND, CORNER_STRIP, CORNER_PLAYERS, CORNER_PLAYER,
       CORNER_LIGHT, CORNER_COLON, CORNER_DIGIT, CORNER_SMALL = CORNER_DIGIT + 10, CORNER_CELLS = CORNER_SMALL + 10, CORNER_PIECES = 20 };
enum { CORNER_LEFT = 1380, CORNER_TOP = 22, CORNER_LOW = 106, CORNER_SLANT = 22, CORNER_CROWN = 96, CORNER_EDGE = 5, CORNER_UNDER = 44, CORNER_ENDS = 1894 };
/* ms from the opponent on: the strip is gone and the gold is over the tag; the word comes; the light passes */
enum { CORNER_RUNS = 100, CORNER_WORD = 100, CORNER_POPS = 50, CORNER_SHINE = 133, CORNER_SHINES = 430, CORNER_FLASH = 67, CORNER_IN = 220 };
typedef struct { int cell; float x, y, w, h, u, v, a; } CornerPiece;   /* its left, its top, its size; from where in its cell; how much it covers */
typedef struct { float w, h; } CornerSize;                             /* a cell's, in 1920's */
#define CORNER_SOFT 2.0f               /* clear all round a piece: its place is that of its outline */

static float corner_part(float t, float from, float takes) { float u = (t - from) / takes; return u < 0 ? 0 : u > 1 ? 1 : u; }
/* How many pieces, at most CORNER_PIECES, in the order they are drawn */
static int corner_pieces(CornerPiece *to, const CornerSize *size, const SetCorner *c) {
    int n = 0, found = c->found_ms >= 0, there = found && c->found_ms >= c->ms;   /* there: the opponent was, as the tag came */
    float in = 1 - corner_part((float)c->ms, 0, CORNER_IN), a = c->shown, t = (float)c->found_ms;
    float side = in * in * (1920 - CORNER_LEFT + 20);   /* (it comes in from the right) */
    if (a <= 0) return 0;
    #define PUT(...) to[n++] = (CornerPiece){__VA_ARGS__}
    #define WHOLE(cell, x, y, a) PUT(cell, (x) + side - CORNER_SOFT, (y) - CORNER_SOFT, size[cell].w, size[cell].h, 0, 0, a)
    #define BESIDE(cell, x, y, a) PUT(cell, (x) + side - size[cell].w / 2, (y) - size[cell].h / 2, size[cell].w, size[cell].h, 0, 0, a)
    /* the players in sets: the strip goes up under the tag when there is an opponent */
    float down = c->players < 0 || there ? 0 : found ? 1 - corner_part(t, 0, CORNER_RUNS) : 1;
    if (down > 0) {
        float hid = CORNER_UNDER * (1 - down), top = CORNER_LOW + CORNER_EDGE;
        #define UNDER(cell, x, y) do { float y_ = (y) - hid, cut = y_ < top ? top - y_ : 0; \
            if (cut < size[cell].h) PUT(cell, (x) + side, y_ + cut, size[cell].w, size[cell].h - cut, 0, cut, a); } while (0)
        unsigned v = c->players > 9999 ? 9999 : (unsigned)c->players;
        int word = v == 1 ? CORNER_PLAYER : CORNER_PLAYERS;
        float x = CORNER_ENDS + 4 - size[word].w, mid = top + CORNER_UNDER / 2.0f;
        UNDER(CORNER_STRIP, CORNER_LEFT + 208 - CORNER_SOFT, top);
        UNDER(word, x, mid - size[word].h / 2);
        do { int d = CORNER_SMALL + (int)(v % 10); x -= size[d].w; UNDER(d, x, mid - size[d].h / 2); v /= 10; } while (v);
        #undef UNDER
    }
    WHOLE(CORNER_PLATE, CORNER_LEFT - 9, CORNER_TOP - CORNER_EDGE, a);
    float mid = (CORNER_TOP + CORNER_LOW) / 2.0f;
    if (!found) {
        int s = c->secs < 0 ? 0 : c->secs > 3599 ? 3599 : c->secs, digit[4] = {s / 600, s / 60 % 10, s % 60 / 10, s % 10};
        float x = CORNER_ENDS;
        for (int i = 3; i >= (digit[0] ? 0 : 1); i--) {
            x -= size[CORNER_DIGIT].w;
            BESIDE(CORNER_DIGIT + digit[i], x + size[CORNER_DIGIT].w / 2, mid, a);
            if (i == 2) { x -= size[CORNER_COLON].w; BESIDE(CORNER_COLON, x + size[CORNER_COLON].w / 2, mid, a); }
        }
        WHOLE(CORNER_BLOCK, CORNER_LEFT, CORNER_TOP, a);
        BESIDE(CORNER_SEARCHING, CORNER_LEFT + 122 + size[CORNER_SEARCHING].w / 2, mid, a);
    } else {
        /* the gold comes out of the crown's block: its right end is where it is, its left end is cut off under the block */
        float run = there ? 0 : 1 - corner_part(t, 0, CORNER_RUNS), ends = CORNER_LEFT + CORNER_CROWN + (1960 - CORNER_LEFT - CORNER_CROWN) * (1 - run * run);
        float left = ends - size[CORNER_GOLD].w, cut = CORNER_LEFT + 50 - left;
        PUT(CORNER_GOLD, left + cut + side, CORNER_TOP - CORNER_SOFT, size[CORNER_GOLD].w - cut, size[CORNER_GOLD].h, cut, 0, a);
        WHOLE(CORNER_BLOCK_FOUND, CORNER_LEFT, CORNER_TOP, a);
        if (there || t >= CORNER_WORD) {
            float z = there ? 1 : 1 + 0.07f * (1 - corner_part(t, CORNER_WORD, CORNER_POPS)), w = size[CORNER_FOUND].w * z, h = size[CORNER_FOUND].h * z;
            PUT(CORNER_FOUND, CORNER_LEFT + 321 - w / 2 + side, mid - h / 2, w, h, 0, 0, a);
        }
        float shine = corner_part(t, there ? CORNER_IN : CORNER_SHINE, CORNER_SHINES);
        if (shine > 0 && shine < 1) WHOLE(CORNER_LIGHT, CORNER_LEFT + CORNER_CROWN + 6 + 470 * shine, CORNER_TOP, 0.42f * a);
        float flash = there ? 0 : 1 - corner_part(t, 0, CORNER_FLASH);
        if (flash > 0) WHOLE(CORNER_WHITE, CORNER_LEFT, CORNER_TOP, 0.6f * flash * a);
    }
    #undef BESIDE
    #undef WHOLE
    #undef PUT
    return n;
}

/* ---- the pieces ---- */
#define CORNER_VERSION 0x5ED00000u
enum { CORNER_WIDE = 1240, CORNER_HIGH = 620 };
typedef struct { int x, y, w, h; } CornerCell;   /* where in the picture, in its pixels */
static struct {                     /* (page_lock) */
    float want_k, k[2];
    u8 *px[2];
    int w[2], h[2], front, used, bad;
    unsigned version, made[2];
    CornerCell cell[2][CORNER_CELLS];
    CornerSize size[2][CORNER_CELLS];
} corner = {.front = -1, .used = -1};

static void corner_free(void) {     /* (page_lock held) */
    free(corner.px[0]); free(corner.px[1]);
    corner.px[0] = corner.px[1] = NULL;
    corner.front = corner.used = -1;
}
static const char *const CORNER_SAYS[CORNER_CELLS] = {[CORNER_SEARCHING] = "Searching", [CORNER_FOUND] = "Opponent found", [CORNER_PLAYERS] = " players in sets", [CORNER_PLAYER] = " player in sets", [CORNER_COLON] = ":"};
static CornerSize corner_room(int cell) {
    const float high = CORNER_LOW - CORNER_TOP, soft = 2 * CORNER_SOFT;
    char t[2] = {'0', 0};
    float most = 0;
    switch (cell) {
    case CORNER_PLATE: return (CornerSize){1920 - CORNER_LEFT + 30, high + 2 * CORNER_EDGE + soft};
    case CORNER_GOLD: case CORNER_WHITE: return (CornerSize){1960 - CORNER_LEFT, high + soft};
    case CORNER_BLOCK: case CORNER_BLOCK_FOUND: return (CornerSize){CORNER_SLANT + CORNER_CROWN + soft, high + soft};
    case CORNER_STRIP: return (CornerSize){1920 - CORNER_LEFT - 208 + 10, CORNER_UNDER + soft};
    case CORNER_LIGHT: return (CornerSize){CORNER_SLANT + 70 + soft, high + soft};
    case CORNER_SEARCHING: return (CornerSize){gui_text_wide(CORNER_SAYS[cell], 42, 0) + 8, 70};
    case CORNER_FOUND: return (CornerSize){fminf(gui_text_wide(CORNER_SAYS[cell], 47, TEXT_ULTRA), 384) + 8, 76};
    case CORNER_PLAYERS: case CORNER_PLAYER: return (CornerSize){gui_text_wide(CORNER_SAYS[cell], 28, 0) + 8, 42};
    case CORNER_COLON: return (CornerSize){gui_text_wide(":", 48, TEXT_ULTRA) + 2, 70};
    }
    if (cell >= CORNER_SMALL) { t[0] = (char)('0' + cell - CORNER_SMALL); return (CornerSize){gui_text_wide(t, 28, 0) + 1, 42}; }
    for (t[0] = '0'; t[0] <= '9'; t[0]++) most = fmaxf(most, gui_text_wide(t, 48, TEXT_ULTRA));   /* (every digit as wide: the clock stands still) */
    return (CornerSize){ceilf(most) + 1, 70};
}
static void corner_piece(const GuiCanvas *c, int cell, CornerSize z, float k) {
    enum { GOLD = 0xFFB80B, DARK = 0x0F1013, STRIPE = 0x1E2025, LINE = 0x43474F, UNDER = 0x34373D, WHITE = 0xF0F2F5 };
    const float high = CORNER_LOW - CORNER_TOP, o = CORNER_SOFT, lean = CORNER_SLANT, beyond = z.w + 40;
    GuiAt at = {k, 0, 0, k, 0, 0};
    char t[2] = {0, 0};
    switch (cell) {
    case CORNER_PLATE: {            /* a line round it, dark, with the stage page's stripes */
        const float whole = high + 2 * CORNER_EDGE, l = o + 9, e = o + CORNER_EDGE;
        const float in[] = {l + lean, e, beyond, e, beyond, e + high, l, e + high};
        SHAPE(c, at, LINE, l + lean - 7, o, beyond, o, beyond, o + whole, o, o + whole);
        SHAPE(c, at, DARK, l + lean, e, beyond, e, beyond, e + high, l, e + high);
        GuiCanvas s = {calloc((size_t)c->w * (size_t)c->h, 8), c->w, c->h};
        if (!s.px) return;
        for (float x = -120; x < beyond + 120; x += 24) SHAPE(&s, at, STRIPE, x + 100, 0, x + 112, 0, x + 12, 100, x, 100);
        shape_of(c, &s, at, in, 4);
        free(s.px);
        return;
    }
    case CORNER_GOLD:               /* (its right end leans; its left one is never seen) */
        SHAPE(c, at, GOLD, 0, o, z.w - o, o, z.w - o - lean, o + high, 0, o + high);
        return;
    case CORNER_WHITE: SHAPE(c, at, 0xFFFFFF, o + lean, o, beyond, o, beyond, o + high, o, o + high); return;
    case CORNER_LIGHT: SHAPE(c, at, 0xFFFFFF, o + lean, o, o + lean + 70, o, o + 70, o + high, o, o + high); return;
    case CORNER_BLOCK: case CORNER_BLOCK_FOUND:
        SHAPE(c, at, cell == CORNER_BLOCK ? GOLD : DARK, o + lean, o, o + lean + CORNER_CROWN, o, o + CORNER_CROWN, o + high, o, o + high);
        new_picture(c, at, o + (CORNER_CROWN + lean) / 2, o + high / 2, 56, gui_tex(page_arc(ARC_BASE), "chara_select_bace_lct_score_window_crown^s"), cell == CORNER_BLOCK ? DARK : GOLD, 1, 0);
        return;
    case CORNER_STRIP: SHAPE(c, at, UNDER, o + 12, 0, beyond, 0, beyond, CORNER_UNDER, o, CORNER_UNDER); return;
    case CORNER_SEARCHING: gui_text(c, at, z.w / 2, z.h / 2, 42, 0, TEXT_MIDDLE, letters(WHITE), 1, CORNER_SAYS[cell]); return;
    case CORNER_FOUND: gui_text(c, at, z.w / 2, z.h / 2, 47, 384, TEXT_MIDDLE | TEXT_ULTRA, letters(DARK), 1, CORNER_SAYS[cell]); return;
    case CORNER_PLAYERS: case CORNER_PLAYER: gui_text(c, at, 4, z.h / 2, 28, 0, TEXT_LEFT, letters(0xEBEDF0), 1, CORNER_SAYS[cell]); return;
    case CORNER_COLON: gui_text(c, at, z.w / 2, z.h / 2, 48, 0, TEXT_MIDDLE | TEXT_ULTRA, letters(GOLD), 1, ":"); return;
    }
    t[0] = (char)('0' + (cell >= CORNER_SMALL ? cell - CORNER_SMALL : cell - CORNER_DIGIT));
    if (cell >= CORNER_SMALL) gui_text(c, at, z.w / 2, z.h / 2, 28, 0, TEXT_MIDDLE, letters(0xEBEDF0), 1, t);
    else gui_text(c, at, z.w / 2, z.h / 2, 48, 0, TEXT_MIDDLE | TEXT_ULTRA, letters(GOLD), 1, t);
}
static int corner_draw(float k, u8 *px, int w, int h, CornerCell *cell, CornerSize *size) {   /* 0: no letters, or no room */
    int x = 0, y = 0, row = 0;
    if (gui_text_wide("0", 48, TEXT_ULTRA) <= 0 || gui_text_wide("0", 28, 0) <= 0) return 0;
    for (int i = 0; i < CORNER_CELLS; i++) {   /* one after another, in rows */
        CornerCell *q = &cell[i];
        size[i] = corner_room(i);
        q->w = (int)ceilf(size[i].w * k); q->h = (int)ceilf(size[i].h * k);
        if (x + q->w > w) { x = 0; y += row + 2; row = 0; }
        q->x = x; q->y = y;
        x += q->w + 2; row = q->h > row ? q->h : row;
        if (q->w > w || y + q->h > h) return 0;
        GuiCanvas c = {calloc((size_t)q->w * (size_t)q->h, 8), q->w, q->h};
        if (!c.px) return 0;
        corner_piece(&c, i, size[i], k);
        size[i] = (CornerSize){(float)q->w / k, (float)q->h / k};
        for (int v = 0; v < c.h; v++) {
            const u16 *from = c.px + (size_t)v * (size_t)c.w * 4;
            u8 *to = px + ((size_t)(q->y + v) * (size_t)w + (size_t)q->x) * 4;
            for (int u = 0; u < c.w; u++, from += 4, to += 4) { for (int j = 0; j < 3; j++) to[j] = gui_shown[from[j] >> 4]; to[3] = (u8)(from[3] >> 8); }
        }
        free(c.px);
    }
    return 1;
}
static void corner_step(void) {     /* (the page's thread) for the size wanted, if there are none yet */
    AcquireSRWLockExclusive(&page_lock);
    float k = corner.want_k;
    int at = corner.front, due = k > 0 && !corner.bad && corner.used == at && (at < 0 || corner.k[at] != k), to = at == 0;
    ReleaseSRWLockExclusive(&page_lock);
    if (!due) return;
    ULONGLONG start = GetTickCount64();
    int w = (int)ceilf(CORNER_WIDE * k) + 1, h = (int)ceilf(CORNER_HIGH * k) + 1;
    CornerCell cell[CORNER_CELLS];
    CornerSize size[CORNER_CELLS];
    u8 *px = calloc((size_t)w * (size_t)h, 4);
    int ok = px && corner_draw(k, px, w, h, cell, size);
    if (!ok) os_log("[set] the search's tag can't be drawn: the plain one\n");
    else os_log("[set] the search's tag is drawn, %d x %d, in %.2f s\n", w, h, (double)(GetTickCount64() - start) / 1000.0);
    AcquireSRWLockExclusive(&page_lock);
    if (!ok) { corner.bad = 1; free(px); }
    else {
        free(corner.px[to]);            /* (not the one in use) */
        corner.px[to] = px; corner.w[to] = w; corner.h[to] = h; corner.k[to] = k;
        memcpy(corner.cell[to], cell, sizeof cell); memcpy(corner.size[to], size, sizeof size);
        corner.front = to; corner.made[to] = ++corner.version;
    }
    ReleaseSRWLockExclusive(&page_lock);
}
int set_corner(float s) {
    if (s < 0.1f) return 0;
    AcquireSRWLockExclusive(&page_lock);
    corner.want_k = s < 2 ? s : 2;
    page_wake();
    int cannot = book.state < 0 || corner.bad, at = corner.used = corner.front;   /* (another size: this one is stretched until it is drawn) */
    ReleaseSRWLockExclusive(&page_lock);
    return cannot ? -1 : at >= 0;
}
void set_corner_draw(const SetCorner *c, float w, float h) {   /* (the picture in use changes in set_corner alone, on this thread) */
    int at = corner.used;
    if (at < 0 || !corner.px[at]) return;
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, x0 = w - 1920 * s, k = corner.k[at];
    CornerPiece piece[CORNER_PIECES];
    int n = corner_pieces(piece, corner.size[at], c);
    for (int i = 0; i < n; i++) {
        const CornerPiece *p = &piece[i];
        const CornerCell *q = &corner.cell[at][p->cell];
        float all = p->w / (corner.size[at][p->cell].w - p->u), x = floorf(x0 + p->x * s + 0.5f), y = floorf(p->y * s + 0.5f);   /* (all: how much larger than drawn; whole pixels: sharp) */
        ovl_image_tint(corner.px[at], (unsigned)corner.w[at], (unsigned)corner.h[at], CORNER_VERSION + (corner.made[at] & 0xFFFFF),
                       (float)q->x + p->u * k, (float)q->y + p->v * k, p->w * k / all, p->h * k / all, x, y, p->w * s, p->h * s,
                       OVL_RGBA(255, 255, 255, (unsigned)(255 * p->a + 0.5f)), 1);
    }
}
