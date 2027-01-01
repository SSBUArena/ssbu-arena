/* The leaderboard over the Ranked fighter select (hle_ranked_board.c; gpu_set.h SetRanking), a part of gpu_set_pictures.c: the tag
 * that says which button opens it, and the page. Both are in one picture, so the page is there at once. The pictures and letters
 * are the player's own game's. */
enum { RANK_W = 1640, RANK_H = 1080, RANK_X = 140, RANK_TAG_W = 600, RANK_TAG_H = 56, RANK_TAG_X = 1920 - RANK_TAG_W, RANK_IN_MS = 100 };
#define RANK_VERSION 0x5EB00000u    /* (each picture's own range, 0x100000 long: two with one number show each other's) */
static struct {                     /* (page_lock) */
    SetRanking want, has[2];
    float want_k, k[2];
    u8 *px[2];
    int w[2], h[2], front, used, bad, open, pick;
    unsigned version, made[2];
    int page[2], list[2], no_list;  /* the page's lines in the picture; the list is under them; it can't be drawn */
    ULONGLONG seen, open_at, pick_at;
} ranking = {.front = -1, .used = -1, .pick = -1};
static struct { u8 *px; int w, h, picks; float k; char pick[4][32]; } list_kept;   /* (its thread) the list, drawn before it is asked for */

static void ranking_free(void) {    /* (page_lock held) */
    free(ranking.px[0]); free(ranking.px[1]);
    ranking.px[0] = ranking.px[1] = NULL;
    ranking.front = ranking.used = -1;
    free(list_kept.px); list_kept.px = NULL;
}
static const GuiTex *ranking_icon(int number) {   /* a fighter's small head, kept while the thread runs */
    const char *key = number >= 0 && number < 96 ? discord_fighter_key(number) : NULL;
    if (!key) return NULL;
    if (!pg.head_tried[number]) {
        u64 n = 0;
        u8 *b = page_file(&n, "chara/chara_2/chara_2_%s_00", strcmp(key, "element") ? key : "eflame_first");
        page_picture(&pg.head[number], b, n);
        pg.head_tried[number] = 1;
    }
    return pg.head[number].px ? &pg.head[number] : NULL;
}
static void ranking_number(const GuiCanvas *c, GuiAt at, float x, float y, float size, unsigned n) {
    char t[12];
    snprintf(t, sizeof t, "%u", n);
    gui_text(c, at, x, y, size, 150, TEXT_MIDDLE, 0xFFFFFF, 1, t);
}
static void ranking_row(const GuiCanvas *c, GuiAt at, float y, const SetRankingRow *r) {   /* y: its upper edge */
    if (r->mine) {   /* (the player's own: the menus' colour of what is chosen) */
        SHAPE(c, at, 0xE04400, 196, y, 1740, y, 1724, y + 68, 180, y + 68);
        SHAPE(c, at, 0xFF6A00, 199, y + 3, 1735, y + 3, 1721, y + 65, 185, y + 65);
    } else SHAPE(c, at, 0x2E383F, 196, y, 1740, y, 1724, y + 68, 180, y + 68);
    float m = y + 35;
    ranking_number(c, at, 290, m, 30, r->place);
    const GuiTex *t = ranking_icon(r->number);
    if (t) new_picture(c, at, 396, y + 34, 58, t, -1, 1, 0);
    gui_text(c, at, 456, m, 30, 660, TEXT_LEFT, r->name[0] ? 0xFFFFFF : 0xA8A8A8, 1, r->name[0] ? r->name : "(no name)");
    ranking_number(c, at, 1250, m, 36, r->rating);
    ranking_number(c, at, 1460, m, 30, r->won);
    ranking_number(c, at, 1610, m, 30, r->lost);
}
static void ranking_page(const GuiCanvas *c, const SetRanking *n, float k) {
    GuiAt at = {k, 0, 0, k, -RANK_X * k, 0};
    float a = 60 + gui_text_wide("Leaderboard", 36, 0), more = n->region[0] ? 62 + gui_text_wide(n->region, 36, 0) : 0, x = 960 - (a + more) / 2;
    float side = (a + more) / 2 + 70 > 432 ? (a + more) / 2 + 70 : 432;   /* (the header's half, wider for a long region; it covers the select's own title, x 579 to 736, down to y 59) */
    SHAPE(c, at, 0x0D0D0D, 960 - side, 0, 960 + side, 0, 932 + side, 63, 988 - side, 63);
    new_picture(c, at, x + 24, 29.5f, 48, gui_tex(page_arc(ARC_BASE), "chara_select_bace_lct_score_window_crown^s"), 0xFFD628, 1, 0);
    gui_text(c, at, x + 60, 31, 36, 0, TEXT_LEFT, 0xFFFFFF, 1, "Leaderboard");
    if (more) {   /* (as the stage page's "Ranked / Game 1") */
        SHAPE(c, at, 0x8C8C8C, x + a + 34, 16, x + a + 38, 16, x + a + 28, 45, x + a + 24, 45);
        gui_text(c, at, x + a + 62, 31, 36, 0, TEXT_LEFT, 0xFFFFFF, 1, n->region);
    }
    if (n->regions) {
        gui_key(c, at, 220, 980, 44, 1, 0xE0E3);
        gui_text(c, at, 252, 980, 30, 0, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, "Region");
    }
    if (n->say[0]) gui_text(c, at, 960, 500, 40, 1400, TEXT_MIDDLE, 0xFFFFFF, 1, n->say);
    else {
        static const struct { float x; int how; const char *t; } HEAD[] = {{456, TEXT_LEFT, "Player"}, {1250, TEXT_MIDDLE, "Rating"}, {1460, TEXT_MIDDLE, "Won"}, {1610, TEXT_MIDDLE, "Lost"}};
        for (int i = 0; i < 4; i++) gui_text(c, at, HEAD[i].x, 122, 26, 0, HEAD[i].how, 0xD0D0D0, 1, HEAD[i].t);
    }
    for (int i = 0; i < n->count; i++) ranking_row(c, at, 150 + 80 * (float)i, &n->rows[i]);
    if (n->own.place) ranking_row(c, at, 150 + 80 * SET_RANKING_ROWS + 20, &n->own);   /* (not on this page) */
    if (n->pages > 1) {
        char t[32];
        snprintf(t, sizeof t, "%d / %d", n->page, n->pages);
        gui_text(c, at, 960, 980, 32, 150, TEXT_MIDDLE, 0xFFFFFF, 1, t);
        gui_key(c, at, 960 - 110, 980, 48, n->page > 1 ? 1 : 0.3f, 0xE0E4);
        gui_key(c, at, 960 + 110, 980, 48, n->page < n->pages ? 1 : 0.3f, 0xE0E5);
    }
    float wide = gui_text_wide("Back", 30, TEXT_BOLD);
    gui_text(c, at, 1724 - wide, 980, 30, 0, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, "Back");
    gui_key(c, at, 1724 - wide - 32, 980, 44, 1, 0xE0E1);
}
static void ranking_tag(const GuiCanvas *c, float k, int guide) {   /* at the right end of the title's bar; in the picture under the page */
    GuiAt at = {k, 0, 0, k, -RANK_TAG_X * k, (RANK_H + 2) * k};
    float left = guide ? 1336 : 1580;
    SHAPE(c, at, 0x0D0D0D, left, 0, 1920, 0, 1920, 54, left + 24, 54);
    if (guide) {
        gui_key(c, at, left + 58, 27, 42, 1, 0xE0E6);
        gui_text(c, at, left + 90, 28, 30, 130, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, "Rules");
    }
    gui_key(c, at, 1638, 27, 42, 1, 0xE0F0);
    gui_text(c, at, 1670, 28, 30, 236, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, "Leaderboard");
}
/* The list Y opens: small, at the key that opens it (under it on the menu's page, over it here), the page as it was round it. Under it
 * in the picture is each line once more as it is under the cursor, so that a move of the cursor needs no new picture. */
enum { LIST_W = 392, LIST_ROW = 52, LIST_PAD = 10, LIST_X = 196, LIST_LOW = 944, LIST_MENU_X = 140, LIST_MENU_Y = 162 };
static float list_high(int picks) { return (float)(2 * LIST_PAD + LIST_ROW * picks); }
static float list_line(int picks, int i) { return list_high(picks) + 2 + (float)((LIST_ROW + 2) * i); }   /* where the line under the cursor is in the picture */
static void ranking_list(const GuiCanvas *c, const SetRanking *n, float k) {
    GuiAt at = {k, 0, 0, k, 0, 0};
    float h = list_high(n->picks);
    SHAPE(c, at, 0x4A4A4A, 0, 0, LIST_W, 0, LIST_W, h, 0, h);
    SHAPE(c, at, 0x141414, 2, 2, LIST_W - 2, 2, LIST_W - 2, h - 2, 2, h - 2);
    for (int i = 0; i < n->picks; i++) {
        float y = list_line(n->picks, i);
        gui_text(c, at, 40, (float)(LIST_PAD + LIST_ROW * i) + LIST_ROW / 2 + 1, 28, LIST_W - 64, TEXT_LEFT | TEXT_BOLD, 0xB8B8B8, 1, n->pick[i]);
        SHAPE(c, at, 0x141414, 2, y, LIST_W - 2, y, LIST_W - 2, y + LIST_ROW, 2, y + LIST_ROW);
        SHAPE(c, at, 0xE85A00, 20, y + 3, LIST_W - 10, y + 3, LIST_W - 20, y + LIST_ROW - 3, 10, y + LIST_ROW - 3);
        gui_text(c, at, 40, y + LIST_ROW / 2 + 1, 28, LIST_W - 64, TEXT_LEFT | TEXT_BOLD, 0xFFFFFF, 1, n->pick[i]);
    }
}
static void ranking_dots(const GuiCanvas *c, u8 *px) {
    for (size_t i = 0, dots = (size_t)c->w * (size_t)c->h; i < dots; i++) {
        for (size_t j = 0; j < 3; j++) px[i * 4 + j] = gui_shown[c->px[i * 4 + j] >> 4];
        px[i * 4 + 3] = (u8)(c->px[i * 4 + 3] >> 8);
    }
}
static int list_ready(const SetRanking *n, float k) {   /* 1: list_kept is this one's; 0: it can't be drawn */
    if (list_kept.px && list_kept.k == k && list_kept.picks == n->picks && !memcmp(list_kept.pick, n->pick, sizeof n->pick)) return 1;
    ULONGLONG start = GetTickCount64();
    GuiCanvas c = {NULL, (int)ceilf(RANK_W * k), (int)ceilf((list_line(n->picks, n->picks) + 1) * k)};
    size_t dots = (size_t)c.w * (size_t)c.h;
    free(list_kept.px);
    list_kept.px = malloc(dots * 4);
    c.px = calloc(dots, 8);
    int ok = c.px && list_kept.px;
    if (ok) {
        ranking_list(&c, n, k);
        ranking_dots(&c, list_kept.px);
        list_kept.w = c.w; list_kept.h = c.h; list_kept.picks = n->picks; list_kept.k = k;
        memcpy(list_kept.pick, n->pick, sizeof n->pick);
        os_log("[set] the leaderboard's regions are drawn, %d x %d, in %.2f s\n", c.w, c.h, (double)(GetTickCount64() - start) / 1000.0);
    } else { free(list_kept.px); list_kept.px = NULL; os_log("[set] the leaderboard's regions can't be drawn (no memory)\n"); }
    free(c.px);
    return ok;
}
static void ranking_step(void) {    /* (its thread) the one wanted, if it is another than the one shown */
    AcquireSRWLockExclusive(&page_lock);
    SetRanking n = ranking.want;
    float k = ranking.want_k;
    int at = ranking.front, same = at >= 0 && ranking.k[at] == k && !memcmp(&n, &ranking.has[at], sizeof n), lists = n.picks && !ranking.no_list && (n.only || ranking.pick >= 0);
    int free_one = k > 0 && !ranking.bad && ranking.used == at, due = free_one && (!same || (lists && !ranking.list[at])), to = at == 0;
    ReleaseSRWLockExclusive(&page_lock);
    if (!free_one) return;
    if (n.picks && !ranking.no_list && (lists || !due) && !list_ready(&n, k)) {
        AcquireSRWLockExclusive(&page_lock);
        ranking.no_list = 1;
        ReleaseSRWLockExclusive(&page_lock);
        return;
    }
    if (!due || (n.only && !lists)) return;
    ULONGLONG start = GetTickCount64();
    int page = n.only ? 0 : (int)ceilf((RANK_H + 2 + RANK_TAG_H + 6) * k), w = (int)ceilf(RANK_W * k), h = page + (lists ? list_kept.h : 0);
    size_t line = (size_t)w * 4;
    u8 *px = malloc(line * (size_t)h);
    int ok = px != NULL;
    if (ok && same) memcpy(px, ranking.px[at], line * (size_t)page);   /* (only the list is new. This thread alone frees or changes a picture) */
    else if (ok && page) {
        GuiCanvas c = {calloc((size_t)w * (size_t)page, 8), w, page};
        ok = c.px != NULL;
        if (ok) {
            ranking_page(&c, &n, k);
            ranking_tag(&c, k, n.guide);
            GuiAt dot = {k, 0, 0, k, 0, 0};   /* (black, for what is behind the page) */
            float y = RANK_H + 2;
            SHAPE(&c, dot, 0x000000, 1600, y, 1612, y, 1612, y + 12, 1600, y + 12);
            ranking_dots(&c, px);
        }
        free(c.px);
    }
    if (ok && lists) memcpy(px + line * (size_t)page, list_kept.px, line * (size_t)list_kept.h);
    if (at < 0) os_log("[set] the leaderboard%s is %s, %d x %d, in %.2f s\n", n.only ? "'s regions, over the menu," : " over the fighter select", ok ? "drawn" : "NOT drawn (no memory)", w, h, (double)(GetTickCount64() - start) / 1000.0);
    AcquireSRWLockExclusive(&page_lock);
    if (!ok) { ranking.bad = 1; free(px); }
    else {
        free(ranking.px[to]);       /* (not the one in use) */
        ranking.px[to] = px; ranking.w[to] = w; ranking.h[to] = h; ranking.k[to] = k; ranking.has[to] = n;
        ranking.page[to] = page; ranking.list[to] = lists;
        ranking.front = to; ranking.made[to] = ++ranking.version;
    }
    ReleaseSRWLockExclusive(&page_lock);
}
static int ranking_live(void) { return GetTickCount64() - ranking.seen < 250; }   /* (page_lock held) */
static int ranking_right(void) { return ranking.front >= 0 && ranking.has[ranking.front].only == ranking.want.only; }   /* (page_lock held) not the other screen's, from before */

void set_ranking_show(const SetRanking *n, int open, int pick) {
    AcquireSRWLockExclusive(&page_lock);
    ranking.want = *n;
    ranking.seen = GetTickCount64();
    if (open && !ranking.open) ranking.open_at = ranking.seen;
    ranking.open = open;
    if (pick >= 0 && ranking.pick < 0) ranking.pick_at = 0;
    ranking.pick = pick;
    page_wake();
    ReleaseSRWLockExclusive(&page_lock);
}
int set_ranking_there(void) {
    AcquireSRWLockShared(&page_lock);
    int there = ranking_right() && ranking_live();
    ReleaseSRWLockShared(&page_lock);
    return there;
}
int set_ranking_list(void) {
    AcquireSRWLockShared(&page_lock);
    int is = ranking.bad || ranking.no_list || book.state < 0 ? -1 : ranking_right() && ranking.list[ranking.front] && ranking_live();
    ReleaseSRWLockShared(&page_lock);
    return is;
}
int set_ranking_up(void) {
    AcquireSRWLockShared(&page_lock);
    int up = ranking_live() ? 1 + ranking.open : 0;
    ReleaseSRWLockShared(&page_lock);
    return up;
}
int set_ranking_draw(float w, float h) {
    float s = h / 1080 < w / 1920 ? h / 1080 : w / 1920, x0 = floorf((w - 1920 * s) / 2), y0 = floorf((h - 1080 * s) / 2);
    if (s < 0.1f) return 0;
    AcquireSRWLockExclusive(&page_lock);
    ranking.want_k = s < 2 ? s : 2;
    int at = ranking.used = ranking.front, live = ranking_live() && ranking_right(), open = ranking.open, pick = at >= 0 && ranking.list[at] ? ranking.pick : -1;
    ULONGLONG now = GetTickCount64(), since = now - ranking.open_at;
    if (pick >= 0 && !ranking.pick_at) ranking.pick_at = now;   /* (shown from now on) */
    float listed = now - ranking.pick_at < RANK_IN_MS ? (float)(now - ranking.pick_at) / RANK_IN_MS : 1;
    ReleaseSRWLockExclusive(&page_lock);
    if (at < 0 || !live) return 0;  /* (from here on: the picture in use changes on this thread alone) */
    float k = ranking.k[at], a = open && since < RANK_IN_MS ? (float)since / RANK_IN_MS : 1;
    unsigned version = RANK_VERSION + (ranking.made[at] & 0xFFFFF), pw = (unsigned)ranking.w[at], ph = (unsigned)ranking.h[at];
    float low = ceilf((RANK_H + 2) * k);
    int only = ranking.has[at].only;
    if (!open && only) return 1;
    if (!open) {
        float tw = floorf(RANK_TAG_W * k), th = floorf(RANK_TAG_H * k);
        ovl_image_tint(ranking.px[at], pw, ph, version, 0, low, tw, th, x0 + RANK_TAG_X * s, y0, tw / k * s, th / k * s, 0xFFFFFFFFu, 1);
        return 1;
    }
    if (!only) {
        ovl_image_tint(ranking.px[at], pw, ph, version, floorf(1605 * k), low + floorf(5 * k), 1, 1, 0, 0, w, h, OVL_RGBA(255, 255, 255, (unsigned)(238 * a)), 1);
        float high = floorf(RANK_H * k);
        ovl_image_tint(ranking.px[at], pw, ph, version, 0, 0, (float)pw, high, x0 + RANK_X * s, y0, (float)pw / k * s, high / k * s, OVL_RGBA(255, 255, 255, (unsigned)(255 * a)), 1);
    }
    int picks = ranking.has[at].picks;
    if (pick < 0 || pick >= picks) return 1;
    float top = (float)ranking.page[at], high = list_high(picks), x = only ? LIST_MENU_X : LIST_X, y = only ? LIST_MENU_Y : LIST_LOW - high;
    #define PIECE(sy, sw, sh, y) ovl_image_tint(ranking.px[at], pw, ph, version, 0, top + floorf((sy) * k), floorf((sw) * k), floorf((sh) * k), \
        x0 + (x) * s, y0 + (y) * s, floorf((sw) * k) / k * s, floorf((sh) * k) / k * s, OVL_RGBA(255, 255, 255, (unsigned)(255 * listed)), 1)
    PIECE(0, LIST_W, high, y);
    PIECE(list_line(picks, pick), LIST_W, LIST_ROW, y + (float)(LIST_PAD + LIST_ROW * pick));
    #undef PIECE
    return 1;
}
