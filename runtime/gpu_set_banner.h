/* The band across the picture at a set's end (gpu_set.h SetBanner), a part of gpu_set_pictures.c: "Set won" or
 * "Set lost" on a block of colour, the rating beside it counting to its new value a point at a time, and by how much it changes.
 * Its pieces are drawn once, on the page's thread, with the player's own game's letters; each frame only places them.
 * All places are for 1920 x 1080, before the lean: the whole band rises to the right by BANNER_LEAN of the way across. */
enum { BANNER_LEFT, BANNER_RIGHT, BANNER_TITLE, BANNER_LABEL, BANNER_GAIN, BANNER_ARROWS, BANNER_LIGHT, BANNER_FLASH, BANNER_DIGIT, BANNER_CELLS = BANNER_DIGIT + 10 };
enum { BANNER_MID = 550, BANNER_HALF = 150, BANNER_EDGE = 30, BANNER_DIGITS = 5, BANNER_PIECES = 8 + BANNER_DIGITS };
#define BANNER_LEAN 0.05f
#define BANNER_SLANT (72.0f / 300)     /* the line between the halves: how far left it goes a row down */
/* seconds since it came: the halves have met; the letters, the change; the count; it goes (and SET_BANNER_MS, it is gone) */
#define BANNER_IN 0.30f
#define BANNER_LETTERS 0.34f
#define BANNER_CHANGE 0.72f
#define BANNER_COUNT 1.15f
#define BANNER_COUNTS 1.15f
#define BANNER_OUT 4.05f
#define BANNER_OUTS 0.24f

typedef struct {                       /* what the letters' widths make of it */
    float split;                       /* the line between the halves, in the middle of the band */
    float title, number, gain;         /* the middles across: of the title, of the digits' places, of the change */
    float digit, left[10], label;      /* a digit's place's width; how far in its ink begins; half the label's width */
    int digits;                        /* places, for the longer of the two ratings */
} BannerPlaces;
typedef struct { int cell; float x, y, z, a; } BannerPiece;   /* its middle, its size, how much it covers */

static float banner_part(float t, float from, float takes) { float u = (t - from) / takes; return u < 0 ? 0 : u > 1 ? 1 : u; }
static float banner_soft(float u) { return 1 - (1 - u) * (1 - u) * (1 - u); }
static float banner_dark(int ms) {     /* how dark what is behind it is, 0..1 */
    float t = (float)ms / 1000, out = banner_part(t, BANNER_OUT, BANNER_OUTS);
    return banner_soft(banner_part(t, 0, BANNER_IN)) * (1 - out * out);
}
static int banner_places(unsigned v, int digits, int to[BANNER_DIGITS]) {   /* its digits from the right place on, -1 before them; the first one's place */
    int i = digits;
    do { to[--i] = (int)(v % 10); v /= 10; } while (v && i > 0);
    int first = i;
    while (i > 0) to[--i] = -1;
    return first;
}
static float banner_label(const BannerPlaces *p, unsigned v) {   /* its left edge is that of the number's first digit */
    int d[BANNER_DIGITS], first = banner_places(v, p->digits, d);
    return p->number + ((float)first - (float)p->digits / 2) * p->digit + p->left[d[first]] + p->label;
}
unsigned set_banner_moved(unsigned was, unsigned now, int ms) {
    unsigned all = now >= was ? now - was : was - now;
    float gone = banner_part((float)ms / 1000, BANNER_COUNT, BANNER_COUNTS);
    unsigned step = all ? (unsigned)((1 - powf(1 - gone, 1.7f)) * (float)all + 0.0001f) : 0;
    return gone >= 1 || step > all ? all : step;
}
static int banner_pieces(BannerPiece *to, const BannerPlaces *p, unsigned was, unsigned now, int ms) {   /* how many, at most BANNER_PIECES, in the order they are drawn */
    int n = 0, up = now >= was, digit[BANNER_DIGITS], before[BANNER_DIGITS];
    float t = (float)ms / 1000, out = banner_part(t, BANNER_OUT, BANNER_OUTS), in = banner_soft(banner_part(t, 0, BANNER_IN)) * (1 - out * out);
    if (ms < 0 || in <= 0.004f || out >= 1) return 0;
    float left = -(p->split + 180) * (1 - in), right = (1920 - p->split + 180) * (1 - in);   /* (they come from both sides, and go there) */
    #define PUT(...) to[n++] = (BannerPiece){__VA_ARGS__}
    PUT(BANNER_RIGHT, right, 0, 1, 1);      /* (the halves' own places are in their pieces) */
    PUT(BANNER_LEFT, left, 0, 1, 1);
    PUT(BANNER_TITLE, p->title + left, BANNER_MID + 4, 1, 1);
    /* the count: fast at first; each new digit comes in from the side it counts to */
    unsigned all = up ? now - was : was - now;
    float end = t - (BANNER_COUNT + BANNER_COUNTS);
    unsigned step = set_banner_moved(was, now, ms);
    #define SAID(k) (up ? was + (k) : was - (k))
    #define SINCE(k) (t - (BANNER_COUNT + BANNER_COUNTS * (1 - powf(1 - (float)(k) / (float)all, 1 / 1.7f))))
    float drop = step ? (up ? -10.0f : 10.0f) * (1 - banner_part(SINCE(step), 0, 0.055f)) : 0;
    float label = banner_label(p, SAID(step)), seen = banner_soft(banner_part(t, BANNER_LETTERS, 0.22f));
    for (unsigned ten = 10; ten <= 10000; ten *= 10) {   /* (a digit more or less: it slides to its new place) */
        unsigned k = up ? ten - was : was - (ten - 1);
        if ((up ? was < ten && now >= ten : was >= ten && now < ten) && step >= k) label += (banner_label(p, SAID(k - 1)) - banner_label(p, SAID(k))) * (1 - banner_soft(banner_part(SINCE(k), 0, 0.18f)));
    }
    float bump = all && end > 0 && end < 0.22f ? sinf(3.14159265f * end / 0.22f) : 0;
    if (seen > 0) {
        float z = 1 + 0.03f * bump;
        PUT(BANNER_LABEL, label + right, BANNER_MID - 91, 1, seen);
        banner_places(SAID(step), p->digits, digit);
        banner_places(step ? SAID(step - 1) : was, p->digits, before);
        for (int i = 0; i < p->digits; i++) if (digit[i] >= 0)
            PUT(BANNER_DIGIT + digit[i], p->number + ((float)i + 0.5f - (float)p->digits / 2) * p->digit * z + right, BANNER_MID + 26 + (digit[i] != before[i] ? drop : 0), z, seen);
    }
    float pop = banner_part(t, BANNER_CHANGE, 0.22f);
    if (all && pop > 0) {
        float over = 1 - pop, z = (1 + 0.3f * (0.75f * over * over - 0.1f * sinf(3.14159265f * pop))) * (1 + 0.05f * bump), a = pop * 3 < 1 ? pop * 3 : 1;
        PUT(BANNER_GAIN, p->gain + right, BANNER_MID + 26, z, a);
        PUT(BANNER_ARROWS, p->gain + right, BANNER_MID - 91, 1, a);
    }
    float sweep = (end - 0.02f) / 0.45f, flash = banner_part(t, BANNER_IN * 0.92f, 0.26f);
    if (all && sweep > 0 && sweep < 1) PUT(BANNER_LIGHT, -51 + 2080 * sweep, BANNER_MID, 1, 0.41f);
    if (flash > 0 && flash < 1) PUT(BANNER_FLASH, p->split + 7, BANNER_MID, 1, 0.9f * (1 - flash));
    #undef SAID
    #undef SINCE
    #undef PUT
    return n;
}

/* ---- the pieces ---- */
#define BANNER_VERSION 0x5EC00000u
enum { BANNER_WIDE = 2060, BANNER_HIGH = 1100 };
typedef struct { float x, y, w, h; int cw, ch; } BannerCell;   /* where in the picture and how large, in its pixels; w, h in 1920's */
static struct {                     /* (page_lock) */
    SetBanner want, shown[2];
    float want_k, k[2];
    u8 *px[2];
    int w[2], h[2], front, used, bad;
    unsigned version, made[2];
    BannerCell cell[2][BANNER_CELLS];
    BannerPlaces at[2];
} banner = {.front = -1, .used = -1};

static void banner_free(void) {     /* (page_lock held) */
    free(banner.px[0]); free(banner.px[1]);
    banner.px[0] = banner.px[1] = NULL;
    banner.front = banner.used = -1;
}
static float banner_unit(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static unsigned banner_colour(const SetBanner *n) { return n->won ? 0xFFB80B : 0x3A92FF; }
/* A half of the band, the light over it or the flash on the line: by each dot's place, leaning */
static void banner_ground(const GuiCanvas *c, const SetBanner *n, int cell, float split, float k) {
    const Paint white = paint(0xF0F2F5), colour = paint(banner_colour(n)), dark = paint(0x0F1013), stripe = paint(0x1E2025), light = paint(0xFFFFFF);
    float w = (float)c->w / k, h = (float)c->h / k, steep = 1 / sqrtf(1 + BANNER_SLANT * BANNER_SLANT);
    float mx = cell == BANNER_LEFT ? split + 9 + 4 - w / 2 + 50 : cell == BANNER_RIGHT ? 1924 - w / 2 : 0;
    /* (each half is drawn on whole pixels, at its place moved by less than one: made up for here, or the edges don't meet) */
    float left = mx * k - (float)c->w / 2, top = (BANNER_MID - BANNER_LEAN * (mx - 960)) * k - (float)c->h / 2;
    float sx = cell <= BANNER_RIGHT ? (floorf(left + 0.5f) - left) / k : 0, sy = cell <= BANNER_RIGHT ? (floorf(top + 0.5f) - top) / k : 0;
    for (int v = 0; v < c->h; v++) for (int u = 0; u < c->w; u++) {
        u16 *to = c->px + ((size_t)v * (size_t)c->w + (size_t)u) * 4;
        float x = ((float)u + 0.5f) / k - w / 2 + sx, y = ((float)v + 0.5f) / k - h / 2 + sy + BANNER_LEAN * x;   /* (y: from the band's middle) */
        float away = fabsf(y);
        #define WITHIN(e) banner_unit(0.5f + (e) * k)
        #define BEFORE(o) banner_unit(0.5f + (split + (o) - BANNER_SLANT * y - x) * steep * k)
        if (cell >= BANNER_LIGHT) {
            float d = (x + BANNER_SLANT * y) * steep, half = cell == BANNER_LIGHT ? 65 * steep : 15, soft = (cell == BANNER_LIGHT ? 14 : 16) * 1.41421356f;
            gui_put(to, &light.r, 0.5f * (erff((d + half) / soft) - erff((d - half) / soft)) * WITHIN(BANNER_HALF - away), 0);
            continue;
        }
        x += mx;
        float here = cell == BANNER_LEFT ? BEFORE(14) : 1 - BEFORE(4);   /* (the right one goes on a little under the left one: no gap) */
        float dot[3] = {white.r, white.g, white.b}, line = cell == BANNER_LEFT ? 1 - BEFORE(0) : 0, block = cell == BANNER_LEFT ? BEFORE(0) : 0, inner = WITHIN(BANNER_HALF - away);
        float way = fmodf(x + y + 24000, 24), bar = banner_unit(0.5f + (6 - fabsf(way - 6)) * 0.7071f * k) + banner_unit(0.5f + (6 - fabsf(way - 30)) * 0.7071f * k);
        #define OVER(p, a) do { float a_ = (a); dot[0] += ((p).r - dot[0]) * a_; dot[1] += ((p).g - dot[1]) * a_; dot[2] += ((p).b - dot[2]) * a_; } while (0)
        OVER(colour, WITHIN(BANNER_HALF + 18 - away));
        OVER(dark, inner * (1 - block));   /* (one after the other they left a line round the block) */
        OVER(stripe, inner * (1 - block) * banner_unit(bar));
        OVER(colour, inner * block);
        OVER(white, inner * line);
        gui_put(to, dot, here * WITHIN(BANNER_HALF + BANNER_EDGE - away), 0);
        #undef OVER
        #undef BEFORE
        #undef WITHIN
    }
}
/* What was drawn upright on `from`, twice as large, leaning; mx, my: its middle there */
static void banner_leaning(const GuiCanvas *c, const GuiCanvas *from, float mx, float my) {
    int x0 = (int)floorf(mx - (float)c->w + 0.5f);
    for (int v = 0; v < c->h; v++) for (int u = 0; u < c->w; u++) {
        float sum[4] = {0};
        for (int i = 0; i < 2; i++) {
            int x = x0 + 2 * u + i;
            float at = my - (float)c->h + 2 * (float)v + BANNER_LEAN * (float)(2 * u + i + 1 - c->w), row = floorf(at), part = at - row;
            if (x < 0 || x >= from->w) continue;
            for (int j = 0; j < 3; j++) {
                int y = (int)row + j;
                if (y < 0 || y >= from->h) continue;
                const u16 *p = from->px + ((size_t)y * (size_t)from->w + (size_t)x) * 4;
                float a = (float)p[3] * (j == 0 ? 1 - part : j == 1 ? 1 : part) / 4;
                for (int q = 0; q < 3; q++) sum[q] += (float)p[q] * a;
                sum[3] += a;
            }
        }
        u16 *to = c->px + ((size_t)v * (size_t)c->w + (size_t)u) * 4;
        if (sum[3] <= 0) continue;
        for (int q = 0; q < 3; q++) to[q] = (u16)(sum[q] / sum[3] + 0.5f);
        to[3] = (u16)(sum[3] > 65535 ? 65535 : sum[3] + 0.5f);
    }
}
static void banner_ink(const GuiCanvas *c, float *x0, float *x1, float *y0, float *y1) {   /* where anything is on it */
    int a = c->w, b = 0, p = c->h, q = 0;
    for (int y = 0; y < c->h; y++) for (int x = 0; x < c->w; x++) if (c->px[((size_t)y * (size_t)c->w + (size_t)x) * 4 + 3] > 0x4000) {
        a = x < a ? x : a; b = x >= b ? x + 1 : b; p = y < p ? y : p; q = y >= q ? y + 1 : q;
    }
    if (a >= b) a = b = p = q = 0;
    *x0 = (float)a; *x1 = (float)b; *y0 = (float)p; *y1 = (float)q;
}
/* A piece's letters or arrows, upright, twice as large, on a canvas of its own; to free. ink: how wide what is on it is, and its middle */
typedef struct { GuiCanvas c; float left, wide, x, y; } BannerWord;
static int banner_word(BannerWord *b, const SetBanner *n, int cell, float k) {
    static const struct { int w, h; } ROOM[] = {[BANNER_TITLE] = {800, 230}, [BANNER_LABEL] = {240, 80}, [BANNER_GAIN] = {460, 180}, [BANNER_ARROWS] = {80, 70}, [BANNER_DIGIT] = {180, 230}};
    int kind = cell > BANNER_DIGIT ? BANNER_DIGIT : cell;
    float z = 2 * k, mx = (float)ROOM[kind].w / 2, my = (float)ROOM[kind].h / 2, y0, y1, x1;
    char t[16];
    GuiAt at = {z, 0, 0, z, 0, 0};
    int up = n->now >= n->was;
    b->c = (GuiCanvas){NULL, (int)ceilf((float)ROOM[kind].w * z), (int)ceilf((float)ROOM[kind].h * z)};
    b->c.px = calloc((size_t)b->c.w * (size_t)b->c.h, 8);
    if (!b->c.px) return 0;
    if (kind == BANNER_TITLE) gui_text(&b->c, at, mx, my, 140, 700, TEXT_MIDDLE | TEXT_ULTRA, letters(n->won ? 0x0F1013 : 0xFFFFFF), 1, n->won ? "Set won" : "Set lost");
    else if (kind == BANNER_LABEL) gui_text(&b->c, at, mx, my, 42, 0, TEXT_MIDDLE, letters(0xBEC4CE), 1, "Rating");
    else if (kind == BANNER_GAIN) {
        snprintf(t, sizeof t, "%+d", (int)n->now - (int)n->was);
        gui_text(&b->c, at, mx, my, 100, 400, TEXT_MIDDLE | TEXT_ULTRA | TEXT_EDGE, letters(banner_colour(n)), 1, t);
    } else if (kind == BANNER_ARROWS) for (int i = 0; i < 2; i++) {
        float top = 10 + (float)i * 26, low = top + 23.2f;
        SHAPE(&b->c, at, banner_colour(n), mx - 29, up ? low : top, mx + 29, up ? low : top, mx, up ? top : low);
    } else {
        snprintf(t, sizeof t, "%d", cell - BANNER_DIGIT);
        gui_text(&b->c, at, mx, my, 178, 0, TEXT_MIDDLE | TEXT_ULTRA, 0xFFFFFF, 1, t);
    }
    banner_ink(&b->c, &b->left, &x1, &y0, &y1);
    b->wide = (x1 - b->left) / z;
    b->x = kind == BANNER_DIGIT ? mx * z : (b->left + x1) / 2;   /* (a digit stays in the middle of its place, all on one line) */
    b->y = kind == BANNER_DIGIT ? my * z : (y0 + y1) / 2;
    b->left /= z;
    return b->wide > 0;
}
static int banner_draw(const SetBanner *n, float k, u8 *px, u16 *deep, int w, int h, BannerCell *cell, BannerPlaces *p) {   /* into px, or as it is into deep; 0: no letters, or no room */
    BannerWord word[BANNER_CELLS];
    int ok = 1;
    memset(word, 0, sizeof word);
    memset(p, 0, sizeof *p);
    for (int i = BANNER_TITLE; ok && i < BANNER_CELLS; i++)
        if (i != BANNER_LIGHT && i != BANNER_FLASH && !(n->now == n->was && (i == BANNER_GAIN || i == BANNER_ARROWS))) ok = banner_word(&word[i], n, i, k);
    if (ok) {
        unsigned big = n->now > n->was ? n->now : n->was;
        int d[BANNER_DIGITS];
        float in = 0, right = 0;
        for (p->digits = 1; big >= 10 && p->digits < BANNER_DIGITS; big /= 10) p->digits++;
        for (int i = 0; i < 10; i++) {
            char t[2] = {(char)('0' + i), 0};
            p->digit = fmaxf(p->digit, ceilf(gui_text_wide(t, 178, TEXT_ULTRA)) + 3);
        }
        for (int i = 0; i < 10; i++) {
            p->left[i] = word[BANNER_DIGIT + i].left - 90 + p->digit / 2;
            right = fmaxf(right, p->left[i] + word[BANNER_DIGIT + i].wide);
        }
        in = p->left[banner_places(n->now > n->was ? n->now : n->was, p->digits, d) >= 0 ? d[0] : 0];   /* (the longer one has a digit in the first place) */
        right = p->digit - right;
        float seen = (float)p->digits * p->digit - in - right, gain = fmaxf(word[BANNER_GAIN].wide, word[BANNER_ARROWS].wide), gap = gain > 0 ? 56 : 0;
        float title = gui_text_wide("Set won", 140, TEXT_ULTRA);   /* (the block is as wide for both words) */
        p->split = 260 + (title < 480 ? 480 : title > 640 ? 640 : title);
        float x = p->split + (1920 - p->split - seen - gap - gain) / 2 + 6;
        p->title = (p->split - 20) / 2 + 20;
        p->number = x - in + (float)p->digits * p->digit / 2;
        p->gain = x + seen + gap + gain / 2;
        p->label = word[BANNER_LABEL].wide / 2;
    }
    float x = 0, y = 0, row = 0;
    for (int i = 0; ok && i < BANNER_CELLS; i++) {   /* one after another, in rows */
        BannerCell *q = &cell[i];
        memset(q, 0, sizeof *q);
        if (i == BANNER_LEFT) q->w = p->split + 9 + 4 + 50;
        else if (i == BANNER_RIGHT) q->w = 1924 - (p->split - 9 - 50 - 4);
        else if (i == BANNER_LIGHT || i == BANNER_FLASH) { q->w = 310; q->h = 330; }
        else if (word[i].c.px) { q->w = word[i].wide + 24; q->h = (i == BANNER_TITLE ? 170.0f : i == BANNER_GAIN ? 130.0f : i >= BANNER_DIGIT ? 170.0f : 60.0f) + BANNER_LEAN * q->w; if (i >= BANNER_DIGIT) q->w = p->digit + 8; }
        else continue;
        if (i <= BANNER_RIGHT) q->h = 2 * (BANNER_HALF + BANNER_EDGE) + BANNER_LEAN * q->w + 6;
        q->cw = (int)ceilf(q->w * k); q->ch = (int)ceilf(q->h * k);
        if (x + (float)q->cw > (float)w) { x = 0; y += row + 2; row = 0; }
        q->x = x; q->y = y;
        x += (float)q->cw + 2; row = fmaxf(row, (float)q->ch);
        if (q->x + (float)q->cw > (float)w || y + (float)q->ch > (float)h) { ok = 0; break; }
        GuiCanvas c = {calloc((size_t)q->cw * (size_t)q->ch, 8), q->cw, q->ch};
        if (!c.px) { ok = 0; break; }
        if (word[i].c.px) banner_leaning(&c, &word[i].c, word[i].x, word[i].y);
        else banner_ground(&c, n, i, p->split, k);
        for (int v = 0; v < c.h; v++) {
            const u16 *from = c.px + (size_t)v * (size_t)c.w * 4;
            if (deep) { memcpy(deep + ((size_t)((int)y + v) * (size_t)w + (size_t)q->x) * 4, from, (size_t)c.w * 8); continue; }
            u8 *to = px + ((size_t)((int)y + v) * (size_t)w + (size_t)x - (size_t)q->cw - 2) * 4;
            for (int u = 0; u < c.w; u++, from += 4, to += 4) { for (int j = 0; j < 3; j++) to[j] = gui_shown[from[j] >> 4]; to[3] = (u8)(from[3] >> 8); }
        }
        free(c.px);
    }
    for (int i = 0; i < BANNER_CELLS; i++) free(word[i].c.px);
    return ok;
}
static void banner_step(void) {     /* (the page's thread) the one wanted, if it is another than the one shown */
    AcquireSRWLockExclusive(&page_lock);
    SetBanner n = banner.want;
    float k = banner.want_k;
    int at = banner.front, due = k > 0 && !banner.bad && banner.used == at && (at < 0 || banner.k[at] != k || memcmp(&n, &banner.shown[at], sizeof n)), to = at == 0;
    ReleaseSRWLockExclusive(&page_lock);
    if (!due) return;
    ULONGLONG start = GetTickCount64();
    int w = (int)ceilf(BANNER_WIDE * k) + 1, h = (int)ceilf(BANNER_HIGH * k) + 1;
    BannerCell cell[BANNER_CELLS];
    BannerPlaces p;
    u8 *px = calloc((size_t)w * (size_t)h, 4);
    int ok = px && banner_draw(&n, k, px, NULL, w, h, cell, &p);
    if (!ok) os_log("[set] the band for the set's end can't be drawn: the bars at the top\n");
    else os_log("[set] the band for the set's end is drawn, %d x %d, in %.2f s\n", w, h, (double)(GetTickCount64() - start) / 1000.0);
    AcquireSRWLockExclusive(&page_lock);
    if (!ok) { banner.bad = 1; free(px); }
    else {
        free(banner.px[to]);            /* (not the one in use) */
        banner.px[to] = px; banner.w[to] = w; banner.h[to] = h; banner.k[to] = k; banner.shown[to] = n; banner.at[to] = p;
        memcpy(banner.cell[to], cell, sizeof cell);
        banner.front = to; banner.made[to] = ++banner.version;
    }
    ReleaseSRWLockExclusive(&page_lock);
}
int set_banner(const SetBanner *n, float s) {
    if (s < 0.1f) return 0;
    AcquireSRWLockExclusive(&page_lock);
    banner.want = *n; banner.want_k = s < 2 ? s : 2;
    page_wake();
    int cannot = book.state < 0 || banner.bad, at = banner.used = banner.front, there = at >= 0 && !memcmp(n, &banner.shown[at], sizeof *n);   /* (another size: this one is stretched until it is drawn) */
    ReleaseSRWLockExclusive(&page_lock);
    return cannot ? -1 : there;
}
/* Its pieces out of the picture they are in: the band's own, or the stage page's (gpu_set_slices.h), where they begin at u, v */
typedef struct { const u8 *px; unsigned w, h, version; float u, v, k, s, x0, y0; unsigned lit; float a; } BannerPen;
static void banner_put(const BannerPen *p, const BannerCell *cell, const BannerPlaces *at, const SetBanner *said, int ms) {
    BannerPiece piece[BANNER_PIECES];
    int n = banner_pieces(piece, at, said->was, said->now, ms);
    for (int i = 0; i < n; i++) {
        const BannerCell *c = &cell[piece[i].cell];
        float x = piece[i].x, y = piece[i].y, z = piece[i].z, cw = (float)c->cw / p->k * p->s * z, ch = (float)c->ch / p->k * p->s * z;
        if (!c->cw) continue;
        if (piece[i].cell <= BANNER_RIGHT) {   /* (its own place, and how far it is from it) */
            x += piece[i].cell == BANNER_LEFT ? at->split + 63 - (float)c->cw / p->k / 2 : 1924 - (float)c->cw / p->k / 2;
            y = BANNER_MID;
        }
        y -= BANNER_LEAN * (x - 960);
        x = p->x0 + x * p->s - cw / 2; y = p->y0 + y * p->s - ch / 2;
        if (z == 1) { x = floorf(x + 0.5f); y = floorf(y + 0.5f); }   /* (sharp) */
        ovl_image_tint(p->px, p->w, p->h, p->version, p->u + c->x, p->v + c->y, (float)c->cw, (float)c->ch,
                       x, y, cw, ch, OVL_RGBA(p->lit, p->lit, p->lit, (unsigned)(255 * piece[i].a * p->a + 0.5f)), 1);
    }
}
void set_banner_draw(int ms, float w, float h) {   /* (the picture in use changes in set_banner alone, on this thread) */
    int at = banner.used;
    if (at < 0 || !banner.px[at]) return;
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, x0 = floorf((w - 1920 * s) / 2), y0 = floorf((h - 1080 * s) / 2);
    ovl_rect(0, 0, w, h, OVL_RGBA(0, 0, 0, (unsigned)(153 * banner_dark(ms) + 0.5f)));
    banner_put(&(BannerPen){banner.px[at], (unsigned)banner.w[at], (unsigned)banner.h[at], BANNER_VERSION + (banner.made[at] & 0xFFFFF), 0, 0, banner.k[at], s, x0, y0, 255, 1},
               banner.cell[at], &banner.at[at], &banner.shown[at], ms);
}
