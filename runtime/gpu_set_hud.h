/* What a Ranked set puts over a fight, in one picture of its own (the overlay takes one a frame), a part of gpu_set_pictures.c: the
 * set's menu as the game's own pause menu, seven tenths as large, at the right edge under the clock; on
 * the two damage panels' portraits a circled star for each game to win, gray until it is won; and the vote's plate, for there is no second picture for it.
 * Over the stage page the menu is a piece of the page's own picture (gpu_set_slices.h). Drawn on the page's thread from the player's
 * own files, only when something on it changed; where each goes is said in every frame. */
enum { HUD_PLATE, HUD_MENU, HUD_STARS_1, HUD_STARS_2, HUD_WHITE, HUD_WINDOW, HUD_CELLS };
enum { MENU_X = 1508, MENU_Y = 124, MENU_W = 412, MENU_H = 412, STAR = 42, STARS_W = 92, STARS_H = 46 };   /* the menu's piece, on the screen (1920 x 1080) */
static const BoardCell HUD[HUD_CELLS] = {{0, 0, VOTE_W, VOTE_H, VOTE_X, VOTE_Y}, {0, 98, MENU_W, MENU_H, MENU_X, MENU_Y},
                                         {414, 98, STARS_W, STARS_H}, {414, 146, STARS_W, STARS_H},
                                         {560, 98, 8, 8}, {0, 512, 1420, 840, 250, 122}};
enum { HUD_W = VOTE_W, HUD_H = 512, HUD_W_ASK = 1420, HUD_H_ASK = 1352 };   /* (ASK: once there was a menu with a window for its questions) */
#define MENU_DARK 0.667f             /* (as behind the stage page's windows; the game's own pause menu goes pale) */
#define HUD_VERSION 0x5EF00000u

/* ---- the menu ---- the pause menu's own places are 1920 x 1080 about the middle, y up: here MENU_Z as large, its right edge the screen's */
#define MENU_Z 0.72f
#define MENU_LETTERS 49.28f         /* its rows' */
#define MENU_MID 330.0f             /* its middle's height on the screen */
enum { MENU_RESUME_ICON, MENU_VOTE_ICON, MENU_FORFEIT_ICON, MENU_ICONS, MENU_NO_ICON = -1 };
typedef struct { int icon, dim, asks; char text[32], low[48]; } MenuRow;   /* asks: a question, no row to pick */

static const GuiTex *menu_icon(int i) {   /* the game's white signs (mark_0): three fighters, a stock's count, the end of a game */
    static const u64 PATH[MENU_ICONS] = {0x2d40839da3ull, 0x2c6c157ab9ull, 0x2b85fb9db7ull};
    if (i < 0) return NULL;
    if (!pg.menu_tried[i]) {
        u64 n = 0;
        u8 *b = arc_hashed(&pg.table, PATH[i], &n);
        page_picture(&pg.menu_icon[i], b, n);
        pg.menu_tried[i] = 1;
    }
    return pg.menu_icon[i].px ? &pg.menu_icon[i] : NULL;
}
static void menu_left(char *to, size_t size, int secs) { snprintf(to, size, "%d second%s left", secs, secs == 1 ? "" : "s"); }
static int menu_asks(const SetMenuView *n) { return n->up && n->popup && n->vote.confirm; }   /* in a window of its own */
static SetMenuView menu_part(const SetMenuView *n, int window) {   /* what is on the menu, or in that window, and nothing else */
    SetMenuView p = *n;
    if (!window) { if (n->popup) p.vote.confirm = p.vote.yes = 0; return p; }
    memset(&p, 0, sizeof p);
    if (!menu_asks(n)) return p;
    p.up = p.popup = 1; p.vote.confirm = n->vote.confirm; p.vote.yes = n->vote.yes;
    if (n->vote.confirm == SET_MENU_VOTE && n->vote.vote == SET_MENU_AGREE) { p.vote.vote = SET_MENU_AGREE; p.vote.secs = n->vote.secs; }
    return p;
}
static int menu_rows(MenuRow row[SET_MENU_ROWS], const VoteMenu *m) {   /* what they say; the one under the cursor */
    memset(row, 0, SET_MENU_ROWS * sizeof *row);
    #define ROW(i, ic, t) (row[i].icon = ic, snprintf(row[i].text, sizeof row[i].text, "%s", t))
    int asked = m->vote == SET_MENU_AGREE;
    if (m->confirm) {
        int vote = m->confirm == SET_MENU_VOTE;
        ROW(0, vote ? MENU_VOTE_ICON : MENU_FORFEIT_ICON, !vote ? "Forfeit the set?" : asked ? "Agree to cancel?" : "Vote to cancel?");
        row[0].asks = 1;
        if (vote && asked) menu_left(row[0].low, sizeof row[0].low, m->secs);
        else snprintf(row[0].low, sizeof row[0].low, "%s", vote ? "Your opponent must agree" : "It counts as a loss");
        ROW(1, MENU_NO_ICON, "No"); ROW(2, MENU_NO_ICON, "Yes");
        return m->yes ? 2 : 1;
    }
    ROW(SET_MENU_RESUME, MENU_RESUME_ICON, "Resume");
    ROW(SET_MENU_VOTE, MENU_VOTE_ICON, asked ? "Agree to cancel" : m->vote == SET_MENU_ASKED ? "Voted to cancel" : "Vote to cancel");
    ROW(SET_MENU_FORFEIT, MENU_FORFEIT_ICON, "Forfeit");
    if (asked || m->vote == SET_MENU_ASKED) menu_left(row[SET_MENU_VOTE].low, sizeof row[0].low, m->secs);
    else if (m->vote == SET_MENU_CANT) snprintf(row[SET_MENU_VOTE].low, sizeof row[0].low, "Not available right now");
    row[SET_MENU_VOTE].dim = m->vote == SET_MENU_CANT || m->vote == SET_MENU_ASKED;
    return m->row;
    #undef ROW
}
static int menu_window(const GuiCanvas *c, const SetMenuView *n, float k) {   /* the question, on a piece of the size and place of HUD_WINDOW */
    static const char *const WORD[2] = {"No", "Yes"};
    MenuRow row[SET_MENU_ROWS];
    if (!menu_asks(n)) return 1;
    menu_rows(row, &n->vote);
    GuiAt at = {k, 0, 0, -k, (960 - HUD[HUD_WINDOW].sx) * k, (540 - HUD[HUD_WINDOW].sy) * k};
    return message_window(c, at, row[0].text, row[0].low, WORD, n->vote.yes, 1);
}
static int tell_window(const GuiCanvas *c, const SetTell *n, float k) {   /* what the player is told, in the same place */
    static const char *const WORD[2] = {"OK", NULL};
    GuiAt at = {k, 0, 0, -k, (960 - HUD[HUD_WINDOW].sx) * k, (540 - HUD[HUD_WINDOW].sy) * k};
    return message_window(c, at, n->line, n->low, WORD, 0, 1);
}
static int hud_asks(const SetHud *n) { return n->tell.line[0] || menu_asks(&n->menu); }
static void menu_warm(float k) {    /* (the page's thread) before it is asked for */
    static float tried;
    static int cannot;
    if (k <= 0 || cannot || !set_menu_popup() || (tried == k && window_kept.px)) return;
    tried = k;
    GuiCanvas c = {NULL, (int)ceilf(HUD[HUD_WINDOW].w * k), (int)ceilf(HUD[HUD_WINDOW].h * k)};
    c.px = calloc((size_t)c.w * (size_t)c.h, 8);
    cannot = !c.px || !message_window(&c, (GuiAt){k, 0, 0, -k, (960 - HUD[HUD_WINDOW].sx) * k, (540 - HUD[HUD_WINDOW].sy) * k}, NULL, NULL, NULL, 0, 1) || !window_kept.px;
    free(c.px);
}
static unsigned menu_ink(const float *v) {
    unsigned rgb = 0;
    for (int j = 0; j < 3; j++) rgb |= (unsigned)gui_shown[(int)((v[j] < 0 ? 0 : v[j] > 1 ? 1 : v[j]) * 4095)] << 8 * j;
    return rgb;
}
static int menu_picture(const GuiCanvas *c, const SetMenuView *n, float k) {   /* the piece's upper left corner is the canvas's; 0: a layout is missing */
    static const char *const PLACE[SET_MENU_ROWS] = {"set_parts_00", "set_parts_01", "set_parts_02"};
    const SetMenuView own = menu_part(n, 0);
    const VoteMenu *m = &own.vote;
    MenuRow row[SET_MENU_ROWS];
    char t[48];
    if (!n->up) return 1;
    int on = menu_rows(row, m);
    GuiLay *l = board_lay(LAY_PAUSE);
    if (!l) return 0;
    gui_pose(l, "info_pause_in", 200);
    gui_pose(l, "info_pause_btn_ptn", 1);   /* (three rows) */
    GuiAt at = {k * MENU_Z, 0, 0, -k * MENU_Z, (1920 - 960 * MENU_Z - MENU_X) * k, (MENU_MID - MENU_Y) * k};
    SHAPE(c, at, 0x000000, 420, -258, 980, -258, 980, 258, 420, 258);   /* (under the window's five parts: seven tenths as large, their seams let light through) */
    gui_draw(c, l, "bg", gui_where(l, l->pane[gui_pane(l, "bg")->parent].name, at), 1);
    /* the game, or the queue, and the connection: small, in the margin over the rows */
    if (n->page) snprintf(t, sizeof t, "Ranked");
    else snprintf(t, sizeof t, "Game %d     %d - %d", n->game, m->wins, m->losses);
    gui_text(c, at, 444, 241, 27, 0, TEXT_LEFT | TEXT_BOLD, 0xB2B0B0, 1, t);
    if (m->ping >= 0) { snprintf(t, sizeof t, "Ping %d ms", m->ping); gui_text(c, at, 936, 241, 27, 0, TEXT_RIGHT | TEXT_BOLD, 0xB2B0B0, 1, t); }
    for (int i = 0; i < SET_MENU_ROWS; i++) {
        GuiLay *b = board_lay(LAY_PAUSE_ROW);
        if (!b) return 0;
        gui_pose(b, i == on ? "info_pause_btn0_00_SelectOn" : "info_pause_btn0_00_SelectOff", 100);
        if (row[i].dim) gui_pose(b, "info_pause_btn0_00_grayout", 1);
        GuiPane *icon = gui_pane(b, "set_icn_00");
        const GuiTex *sign = menu_icon(row[i].icon);
        float seen = gui_pane(b, "gray")->alpha;
        GuiAt to = gui_where(l, PLACE[i], at), text = gui_where(b, "set_txt_title_00", to);
        gui_pane(b, "sel_csr")->shown = i == on;
        icon->shown = sign != NULL;
        if (row[i].icon == MENU_VOTE_ICON) icon->s[0] = icon->s[1] = 0.72f;   /* (it is cut larger than the others) */
        if (sign && icon->mat >= 0 && icon->mat < b->mats) {
            GuiMat *q = &b->mat[icon->mat];
            q->texes = 1; q->tex[0] = sign;
            if (row[i].asks) q->white[0] = q->white[1] = q->white[2] = 1;
        }
        gui_draw(c, b, NULL, to, 1);
        gui_text(c, text, 0, row[i].low[0] ? 20 : 0, MENU_LETTERS, 362, TEXT_LEFT, row[i].asks ? 0xFFFFFF : menu_ink(gui_mat(b, "set_txt_title_00")->white), seen, row[i].text);
        gui_text(c, text, 1, -35, 30, 362, TEXT_LEFT | TEXT_BOLD, i == on ? 0x4A3200 : 0xB2B0B0, seen, row[i].low);
    }
    return 1;
}
/* How far it still is from its place, 0 .. 1 (1: not there): it slides in from the right edge and out again */
enum { MENU_IN_MS = 130, MENU_OUT_MS = 100 };
typedef struct { int up; ULONGLONG at; } MenuMove;
static float menu_away(MenuMove *v, int up, ULONGLONG now) {   /* (now: board_now) */
    if (up != v->up) { v->up = up; v->at = now; }
    float t = (float)(now - v->at) / (up ? MENU_IN_MS : MENU_OUT_MS);
    if (!v->at || t >= 1) return up ? 0 : 1;
    return up ? (1 - t) * (1 - t) * (1 - t) : t * t;
}

/* ---- the stars ---- */
static void hud_star(const GuiCanvas *c, GuiAt at, int won) {   /* about the origin, STAR wide */
    float ring[2][96], star[20];
    for (int i = 0; i < 48; i++) for (int j = 0; j < 2; j++) {
        float a = 6.2831853f * (float)i / 48, r = STAR * (j ? 0.43f : 0.5f);
        ring[j][i * 2] = r * cosf(a); ring[j][i * 2 + 1] = r * sinf(a);
    }
    for (int i = 0; i < 10; i++) {
        float a = 3.14159265f * (float)i / 5, r = STAR * (i & 1 ? 0.16f : 0.36f);
        star[i * 2] = r * sinf(a); star[i * 2 + 1] = STAR * 0.02f - r * cosf(a);
    }
    shape(c, at, ring[0], 48, won ? 0xF5F5F5 : 0x969696);
    shape(c, at, ring[1], 48, 0x141414);
    shape(c, at, star, 10, won ? 0xFFCD0A : 0x4A4A4A);
}

/* ---- the picture ---- */
static struct {                     /* (page_lock) */
    SetHud want, shown[2];
    float want_k, k[2];
    u8 *px[2];
    int w[2], h[2], front, used, bad;
    unsigned version, made[2], from[2];
    OvlPart part[2][HUD_CELLS]; int parts[2];   /* what is new in it since the one before, from */
    ULONGLONG seen;
} hud = {.front = -1, .used = -1};
static MenuMove hud_move, hud_ask;   /* (the thread that presents) */

static void hud_free(void) {        /* (page_lock held) */
    if (hud.seen && GetTickCount64() - hud.seen < 1000) return;   /* (the stars are up for a whole fight: they need no thread) */
    free(hud.px[0]); free(hud.px[1]);
    hud.px[0] = hud.px[1] = NULL;
    hud.front = hud.used = -1;
}
static int hud_cell(const SetHud *n, int cell, float k, const GuiCanvas *c) {
    if (cell == HUD_PLATE) return !n->plate.vote || vote_plate(c, &n->plate, k);
    if (cell == HUD_MENU) return menu_picture(c, &n->menu, k);
    if (cell == HUD_WINDOW) return n->tell.line[0] ? tell_window(c, &n->tell, k) : menu_window(c, &n->menu, k);
    if (cell == HUD_WHITE) { GuiAt all = {k, 0, 0, k, 0, 0}; SHAPE(c, all, 0xFFFFFF, 0, 0, 8, 0, 8, 8, 0, 8); return 1; }
    for (int i = 0; n->stars && i < 2; i++) hud_star(c, (GuiAt){k, 0, 0, k, (STARS_W / 2 + ((float)i - 0.5f) * (STAR + 4)) * k, STARS_H / 2 * k}, i < n->wins[cell - HUD_STARS_1]);
    return 1;
}
static int hud_same(const SetHud *a, const SetHud *b, int cell) {
    if (cell == HUD_WHITE) return 1;
    if (cell == HUD_WINDOW && (a->tell.line[0] || b->tell.line[0])) return !hud_asks(b) || (b->tell.line[0] && !memcmp(&a->tell, &b->tell, sizeof a->tell));
    if (cell == HUD_WINDOW || cell == HUD_MENU) {
        SetMenuView p = menu_part(&a->menu, cell == HUD_WINDOW), q = menu_part(&b->menu, cell == HUD_WINDOW);
        return !memcmp(&p, &q, sizeof p) || !q.up;   /* (gone: it goes away as it was) */
    }
    return cell == HUD_PLATE ? !memcmp(&a->plate, &b->plate, sizeof a->plate) : a->stars == b->stars && a->wins[cell - HUD_STARS_1] == b->wins[cell - HUD_STARS_1];
}
static void hud_step(void) {        /* (its thread) the pieces that changed */
    AcquireSRWLockExclusive(&page_lock);
    SetHud n = hud.want, was = {0};
    float k = hud.want_k;
    int at = hud.front, due = k > 0 && !hud.bad && hud.used == at && (at < 0 || hud.k[at] != k || memcmp(&n, &hud.shown[at], sizeof n)), to = at == 0, same = at >= 0 && hud.k[at] == k;
    if (same) was = hud.shown[at];
    int old_w = same ? hud.w[at] : 0, old_h = same ? hud.h[at] : 0;
    ReleaseSRWLockExclusive(&page_lock);
    if (!due) return;
    LARGE_INTEGER per, from, till;
    QueryPerformanceFrequency(&per); QueryPerformanceCounter(&from);
    int w = (int)ceilf(HUD_W * k) + 1, h = (int)ceilf(HUD_H * k) + 1, ok = 1, ask = (n.menu.up && n.menu.popup) || n.tell.line[0] || old_w > w;   /* (it stays as large then: a new size is sent whole) */
    if (ask) { w = (int)ceilf(HUD_W_ASK * k) + 1; h = (int)ceilf(HUD_H_ASK * k) + 1; }
    size_t size = (size_t)w * (size_t)h * 4;
    u8 *px = calloc(1, size);
    OvlPart part[HUD_CELLS];
    int parts = 0;
    for (int y = 0; px && y < old_h; y++) memcpy(px + (size_t)y * (size_t)w * 4, hud.px[at] + (size_t)y * (size_t)old_w * 4, (size_t)old_w * 4);   /* (only this thread frees or changes it) */
    for (int i = 0; px && ok && i < HUD_CELLS; i++) {
        if ((same && hud_same(&was, &n, i)) || (i == HUD_WINDOW && !ask)) continue;
        int x0 = (int)(HUD[i].x * k), y0 = (int)(HUD[i].y * k), cw = (int)ceilf(HUD[i].w * k), ch = (int)ceilf(HUD[i].h * k);
        if (cw > w - x0) cw = w - x0;
        if (ch > h - y0) ch = h - y0;
        part[parts++] = (OvlPart){(unsigned)x0, (unsigned)y0, (unsigned)cw, (unsigned)ch};
        GuiCanvas c = {calloc((size_t)cw * (size_t)ch, 8), cw, ch};
        ok = c.px && hud_cell(&n, i, k, &c);
        for (int y = 0; ok && y < ch; y++) {
            const u16 *p = c.px + (size_t)y * (size_t)cw * 4;
            u8 *q = px + ((size_t)(y0 + y) * (size_t)w + (size_t)x0) * 4;
            for (int x = 0; x < cw; x++, p += 4, q += 4) { for (int j = 0; j < 3; j++) q[j] = gui_shown[p[j] >> 4]; q[3] = (u8)(p[3] >> 8); }
        }
        free(c.px);
    }
    QueryPerformanceCounter(&till);
    if (!px || !ok) os_log("[set] the set's menu and stars can't be drawn as the game's: plain, or none\n");
    else if (!same || (n.menu.up && !was.menu.up)) os_log("[set] %s drawn, %d x %d, in %.1f ms\n", n.tell.line[0] ? "the window with OK is" : n.menu.up ? "the set's menu is" : "the stars over the fight are", w, h, (double)(till.QuadPart - from.QuadPart) * 1000.0 / (double)per.QuadPart);
    AcquireSRWLockExclusive(&page_lock);
    if (!px || !ok) { hud.bad = 1; free(px); }
    else {
        free(hud.px[to]);               /* (not the one in use) */
        hud.px[to] = px; hud.w[to] = w; hud.h[to] = h; hud.k[to] = k; hud.shown[to] = n;
        hud.from[to] = same && old_w == w && old_h == h ? hud.made[at] : 0;
        hud.parts[to] = parts;
        memcpy(hud.part[to], part, (size_t)parts * sizeof *part);
        hud.front = to; hud.made[to] = ++hud.version;
        if (hud.from[to] && !parts) { hud.made[to] = hud.made[at]; hud.from[to] = 0; }   /* (the same picture: nothing to send) */
    }
    ReleaseSRWLockExclusive(&page_lock);
}
int set_hud(const SetHud *n, float s) {
    if (s < 0.1f) return 0;
    AcquireSRWLockExclusive(&page_lock);
    hud.want = *n; hud.want_k = s;
    hud.seen = GetTickCount64();
    int at = hud.used = hud.front, there = at >= 0 && hud.k[at] == s;
    if (!there || memcmp(n, &hud.shown[at], sizeof *n)) page_wake();
    int cannot = book.state < 0 || hud.bad;
    ReleaseSRWLockExclusive(&page_lock);
    return cannot ? -1 : there;
}
int set_hud_leaving(void) { return (hud_move.at && board_now() - hud_move.at < MENU_OUT_MS) || (hud_ask.at && !hud_ask.up && board_now() - hud_ask.at < MENU_OUT_MS); }
static void hud_put(int cell, float x, float y, float z, float alpha, int over) {   /* its upper left corner, in the picture's pixels */
    int at = hud.used;
    float k = hud.k[at], w = ceilf(HUD[cell].w * k), h = ceilf(HUD[cell].h * k);
    if (z == 1) { x = floorf(x + 0.5f); y = floorf(y + 0.5f); }
    ovl_image_tint(hud.px[at], (unsigned)hud.w[at], (unsigned)hud.h[at], HUD_VERSION + (hud.made[at] & 0xFFFFF), (float)(int)(HUD[cell].x * k), (float)(int)(HUD[cell].y * k), w, h,
                   x, y, w * z, h * z, OVL_RGBA(255, 255, 255, (unsigned)(255 * alpha + 0.5f)), over);
}
void set_hud_draw(const SetHud *n, const SetHudPlace *p, float w, float h) {   /* (the picture in use changes in set_hud alone, on this thread) */
    int at = hud.used;
    if (at < 0 || !hud.px[at]) return;
    const SetHud *has = &hud.shown[at];
    if (hud.from[at]) ovl_image_changed(HUD_VERSION + (hud.made[at] & 0xFFFFF), HUD_VERSION + (hud.from[at] & 0xFFFFF), hud.part[at], hud.parts[at]);
    float s = hud.k[at], away = menu_away(&hud_move, n->menu.up && has->menu.up, board_now());
    for (int i = 0; n->stars && has->stars && !memcmp(n->wins, has->wins, sizeof n->wins) && i < 2; i++) {   /* (under every shape: what darkens the fight's last picture darkens them) */
        float z = p->z[i], x = w / 2 + (p->x[i] - 160 * z) * s - STARS_W * s * z / 2, y = h / 2 - (p->y[i] + 65 * z) * s - STARS_H * s * z / 2;
        if (p->a[i] > 0) hud_put(HUD_STARS_1 + i, x, y, z, p->a[i], 0);
    }
    float off = menu_away(&hud_ask, hud_asks(n) && hud_asks(has), board_now()), z = 1 - 0.06f * off;
    if (away < 1) hud_put(HUD_MENU, w - MENU_W * s * (1 - away), MENU_Y * s, 1, 1, 1);
    else if (n->plate.vote && has->plate.vote) hud_put(HUD_PLATE, w - VOTE_W * s, VOTE_Y * s, 1, 1, 1);
    if (off >= 1) return;
    /* the question's window: what is behind it goes dark */
    ovl_image_tint(hud.px[at], (unsigned)hud.w[at], (unsigned)hud.h[at], HUD_VERSION + (hud.made[at] & 0xFFFFF), (float)(int)((HUD[HUD_WHITE].x + 2) * s), (float)(int)((HUD[HUD_WHITE].y + 2) * s), 2, 2,
                   0, 0, w, h, OVL_RGBA(0, 0, 0, (unsigned)(255 * MENU_DARK * (1 - off) + 0.5f)), 1);
    hud_put(HUD_WINDOW, w / 2 + (HUD[HUD_WINDOW].sx - 960 + HUD[HUD_WINDOW].w / 2 * (1 - z)) * s, h / 2 + (HUD[HUD_WINDOW].sy - 540 + HUD[HUD_WINDOW].h / 2 * (1 - z)) * s, z, 1 - off, 1);
}
