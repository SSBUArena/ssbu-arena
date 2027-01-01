/* Ranked's stage page painted on the processor: no game, no window, no graphics card. The runtime's own drawing (gpu_set.c,
 * gpu_set_pictures.c, ovl_arena.c, arc_host.c) with the set, the lobby and the hooks around it made up here, and the lists a renderer
 * gets of it (ovl_draw.h) painted as nvn_vk_ovl.c has the graphics card do it. tests/set_page_test.py builds and runs it.
 *     set_page_test <folder> <state>...   each state to <folder>\<state>.bmp; SSBU_ROMFS: the folder with the player's own archive
 *     set_page_test --check               what needs no archive: the overlay's lists, the slices' places, the test page
 * It ends with 0 when all is well. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "gpu_set_port.h"
#include "gpu_overlay.h"
#include "gpu_set.h"
#include "net_set.h"
#include "ranked_set.h"
#include "set_steps.h"
#include "set_menu_sound.h"
#include "set_vote.h"
#include "bc7_tile.h"
#include "arclink.c"                /* (the linked archive's reader, as arcpack.c includes it) */

#if __clang_major__ < 11            /* (clang 9's linker doesn't make these, which a newer Visual C++'s start-up names; never read here) */
const char __guard_eh_cont_table[1] = {0}, __guard_eh_cont_count[1] = {0};
#endif

/* ---- what is around the pages ---- */
static int sets = 1;
static NetSet net;
static struct { int fight, menu, plate, stars, room; VoteMenu m; SetVotePlate p; double link; } over;   /* what is over a fight; room: the stage a search waits in */
int ranked_sets_on(void) { return sets; }
int os_log(const char *fmt, ...) { va_list a; va_start(a, fmt); int n = vprintf(fmt, a); va_end(a); fflush(stdout); return n; }
int net_set_get(NetSet *out) { *out = net; return 1; }
int net_sets_on(void) { return 1; }
int net_set_end2(void) { return 1; }
int net_set_rules_on(void) { return 1; }
void net_set_seen(u32 id) { (void)id; }
const char *net_player_name(void) { return "Alpha"; }
double net_link_heard_ms(void) { return over.link; }
int game_fight_on(void) { return over.fight && over.stars; }
int gfx_present_again(void) { return 0; }
int set_steps_up(void) { return 0; }
int set_steps_shown(void) { return SET_STEPS_SCENE; }
void set_steps_press(unsigned pressed) { (void)pressed; }
int set_steps_begin(int how) { (void)how; return 0; }
void set_steps_frame(unsigned pressed, SetSteps *out) { (void)pressed; memset(out, 0, sizeof *out); }
void set_steps_look(SetSteps *out) { memset(out, 0, sizeof *out); }
void set_steps_end(void) {}
void set_steps_taken(unsigned id, int step) { (void)id; (void)step; }
int set_steps_list(unsigned char list[96]) { (void)list; return 0; }
const char *set_fighter_name(int number) { (void)number; return "Mario"; }
int set_vote_menu(VoteMenu *m) { if (m && over.menu) *m = over.m; return over.menu; }
int set_vote_plate(SetVotePlate *p) { *p = over.p; return over.plate; }
int set_menu_on(void) { return 1; }
int set_menu_popup(void) { return 1; }
int set_room_black(void) { return 0; }
int set_guide_tag(void) { return set_guide_there(); }
int set_room_quiet(void) { return over.room; }
void set_menu_sound(int which) { (void)which; }
static int end_heard[MENU_SOUNDS];
static ULONGLONG whoosh_at; static int hit_ms;
void set_end_sound(int which) { end_heard[which]++; if (which == VERSUS_SOUND) whoosh_at = GetTickCount64(); if (which == VERSUS_HIT) hit_ms = (int)(GetTickCount64() - whoosh_at); }
int set_mixed_sounds_on(void) { return 0; }
int set_menu_sounds_read(const uint8_t *audio, uint64_t n, const uint8_t *bank, uint64_t bank_n) { (void)audio; (void)n; (void)bank; (void)bank_n; return 0; }
int set_panels_look(SetHudPlace *p) { *p = (SetHudPlace){{-390, 350}, {-420, -420}, {1, 1}, {1, 1}}; return over.fight ? 1 : -1; }
void r1_wrote(uint64_t at, uint64_t n) { (void)at; (void)n; }
void r1_read_retry_note(void) {}

/* ---- the painter: straight alpha, blended as the bytes are (a UNORM window), bilinear, clamped ---- */
static int W = 1920, H = 1080;
static float *canvas;               /* r, g, b, 0..255 */
typedef struct { const u8 *px; unsigned w, h; } Tex;
static const u8 WHITE_PX[4] = {255, 255, 255, 255};
static const Tex WHITE = {WHITE_PX, 1, 1};
static void texel(const Tex *t, float u, float v, float out[4]) {
    float x = u * (float)t->w - 0.5f, y = v * (float)t->h - 0.5f, fx = floorf(x), fy = floorf(y), ax = x - fx, ay = y - fy;
    int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1, y1 = y0 + 1, mx = (int)t->w - 1, my = (int)t->h - 1;
    #define IN_(v, m) ((v) < 0 ? 0 : (v) > (m) ? (m) : (v))
    const u8 *a = t->px + ((size_t)IN_(y0, my) * t->w + (size_t)IN_(x0, mx)) * 4, *b = t->px + ((size_t)IN_(y0, my) * t->w + (size_t)IN_(x1, mx)) * 4;
    const u8 *c = t->px + ((size_t)IN_(y1, my) * t->w + (size_t)IN_(x0, mx)) * 4, *d = t->px + ((size_t)IN_(y1, my) * t->w + (size_t)IN_(x1, mx)) * 4;
    for (int i = 0; i < 4; i++) out[i] = ((float)a[i] * (1 - ax) + (float)b[i] * ax) * (1 - ay) + ((float)c[i] * (1 - ax) + (float)d[i] * ax) * ay;
}
static double edge(const OvlVertex *a, const OvlVertex *b, double x, double y) { return ((double)b->x - a->x) * (y - a->y) - ((double)b->y - a->y) * (x - a->x); }
static int top_left(const OvlVertex *a, const OvlVertex *b) { return (a->y == b->y && b->x > a->x) || b->y < a->y; }   /* (of a clockwise one, y down) */
static void triangle(const OvlVertex *v, const Tex *t) {
    const OvlVertex *a = v, *b = v + 1, *c = v + 2;
    double area = edge(a, b, c->x, c->y);
    if (area == 0) return;
    if (area < 0) { const OvlVertex *s = b; b = c; c = s; area = -area; }
    float lx = fminf(a->x, fminf(b->x, c->x)), rx = fmaxf(a->x, fmaxf(b->x, c->x)), ty = fminf(a->y, fminf(b->y, c->y)), by = fmaxf(a->y, fmaxf(b->y, c->y));
    int x0 = lx < 0 ? 0 : (int)lx, x1 = rx > (float)W ? W : (int)ceilf(rx), y0 = ty < 0 ? 0 : (int)ty, y1 = by > (float)H ? H : (int)ceilf(by);
    int ta = top_left(b, c), tb = top_left(c, a), tc = top_left(a, b);
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            double wa = edge(b, c, x + 0.5, y + 0.5), wb = edge(c, a, x + 0.5, y + 0.5), wc = edge(a, b, x + 0.5, y + 0.5);
            if (wa < 0 || wb < 0 || wc < 0 || (wa == 0 && !ta) || (wb == 0 && !tb) || (wc == 0 && !tc)) continue;
            float fa = (float)(wa / area), fb = (float)(wb / area), fc = 1 - fa - fb, tex[4], ink[4];
            texel(t, a->u * fa + b->u * fb + c->u * fc, a->v * fa + b->v * fb + c->v * fc, tex);
            for (int i = 0; i < 4; i++) ink[i] = tex[i] * ((float)(a->color >> 8 * i & 255) * fa + (float)(b->color >> 8 * i & 255) * fb + (float)(c->color >> 8 * i & 255) * fc) / 255;
            float *p = canvas + ((size_t)y * (size_t)W + (size_t)x) * 3, alpha = ink[3] / 255;
            for (int i = 0; i < 3; i++) p[i] = p[i] * (1 - alpha) + ink[i] * alpha;
        }
}
/* The card's copy of the picture, brought up to date as the renderer does: whole, or by its parts alone */
static struct { u8 *px; unsigned w, h, version; long long whole, parts, texels; int wrong; } card;
static void card_has(const OvlPicture *p) {
    const OvlPart *part;
    if (card.px && card.version == p->version && card.w == p->w && card.h == p->h) return;
    int n = card.px ? ovl_changed(p, card.version, card.w, card.h, &part) : 0;
    if (!n) {
        free(card.px);
        card.px = malloc((size_t)p->w * p->h * 4);
        memcpy(card.px, p->rgba, (size_t)p->w * p->h * 4);
        card.whole++;
    }
    for (int i = 0; i < n; i++)
        for (unsigned y = part[i].y; y < part[i].y + part[i].h; y++) {
            size_t at = ((size_t)y * p->w + part[i].x) * 4;
            memcpy(card.px + at, p->rgba + at, (size_t)part[i].w * 4);
        }
    for (int i = 0; i < n; i++) { card.parts++; card.texels += (long long)part[i].w * part[i].h; }
    card.w = p->w; card.h = p->h; card.version = p->version;
    if (memcmp(card.px, p->rgba, (size_t)p->w * p->h * 4)) { card.wrong++; printf("the parts did not bring the picture up to date\n"); }
}
static void paint(const OvlFrame *f) {
    canvas = realloc(canvas, (size_t)W * (size_t)H * 3 * sizeof *canvas);
    for (int y = 0; y < H; y++)     /* (in the game's picture's place) */
        for (int x = 0; x < W; x++) { float *p = canvas + ((size_t)y * (size_t)W + (size_t)x) * 3; p[0] = 40; p[1] = 90; p[2] = (float)(120 + (x / 60 + y / 60) % 2 * 40); }
    Tex t = {card.px, card.w, card.h};
    for (unsigned i = 0; i < f->n_under; i += 3) triangle(f->under + i, &t);
    for (unsigned i = 0; i < f->n_quads; i += 3) triangle(f->quads + i, &WHITE);
    for (unsigned i = 0; i < f->n_over; i += 3) triangle(f->over + i, &t);
}
static int save(const char *path) {
    int row = (W * 3 + 3) & ~3;
    u8 head[54] = {'B', 'M'}, *line = calloc((size_t)row, 1);
    u32 all = 54 + (u32)row * (u32)H, v[] = {54, 40, (u32)W, (u32)H, 1 | 24 << 16, 0, (u32)row * (u32)H};
    memcpy(head + 2, &all, 4); memcpy(head + 10, v, sizeof v);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite(head, 1, 54, f);
    for (int y = H - 1; y >= 0; y--) {
        for (int x = 0; x < W; x++) for (int c = 0; c < 3; c++) line[x * 3 + 2 - c] = (u8)(canvas[((size_t)y * (size_t)W + (size_t)x) * 3 + (size_t)c] + 0.5f);
        fwrite(line, 1, (size_t)row, f);
    }
    free(line);
    return !fclose(f);
}

/* ---- the states: what hle_set_select.c makes of a step (board_of) ---- */
enum { MARIO = 0, FOX = 7, CLOUD = 61, SONIC = 40 };
static int state(const char *name, SetBoard *b, SetMark m[SET_MARKS]) {
    memset(b, 0, sizeof *b);
    memset(m, 0, SET_MARKS * sizeof *m);
    snprintf(b->name[0], sizeof b->name[0], "Alpha"); snprintf(b->name[1], sizeof b->name[1], "Bravo");
    b->number[0] = MARIO; b->number[1] = FOX;
    b->look = 3; b->one = 1; b->rating[0] = 1532; b->rating[1] = 1498; b->secs = 24; b->hand = -1; b->stage = -1; b->game = 1; b->locked = 1;
    snprintf(b->hint, sizeof b->hint, "Menu"); b->hint_key = 3;
    #define STEP(t, w, s) b->turn = t; b->mine = b->keys = t == 1; snprintf(b->word, sizeof b->word, w); snprintf(b->say, sizeof b->say, s)
    #define PRESS(k, d) b->key = k; snprintf(b->does, sizeof b->does, d)
    #define CROSS(i, who) m[i] = (SetMark){SET_MARK_CROSS, 0, 0, 0, who}
    if (!strcmp(name, "strike")) { STEP(1, "STRIKE", "Strike 1 stage"); PRESS(1, "Strike"); b->to_mark = 1; b->hand = 2; }
    else if (!strcmp(name, "strike_theirs")) { STEP(2, "STRIKE", "Bravo is striking 1 more"); b->to_mark = 2; b->marked = 1; CROSS(2, 1); m[0] = (SetMark){SET_MARK_THEIRS, 1, 0, 0, 2}; b->secs = 9; }
    else if (!strcmp(name, "strike_last")) { STEP(1, "STRIKE", "Strike 1 stage"); PRESS(1, "Strike"); b->to_mark = 1; CROSS(2, 1); CROSS(0, 2); CROSS(3, 2); b->hand = 4; }
    else if (!strcmp(name, "pick_two")) { STEP(1, "PICK", "Pick a stage"); PRESS(2, "Pick"); b->to_mark = 1; b->check = 1; CROSS(2, 1); CROSS(0, 2); CROSS(3, 2); b->hand = 4; }   /* (game 1's last step) */
    else if (!strcmp(name, "pick_two_theirs")) { STEP(2, "PICK", "Bravo is picking a stage"); b->to_mark = 1; b->check = 1; CROSS(2, 2); CROSS(0, 1); CROSS(3, 1); }
    else if (!strcmp(name, "decided_two")) {   /* (the other of the two is not struck) */
        b->decided = 1; b->secs = -1; snprintf(b->say, sizeof b->say, "Game 1 will be played here!"); CROSS(2, 1); CROSS(0, 2); CROSS(3, 2); m[4].kind = SET_MARK_CHECK;
    } else if (!strcmp(name, "ban") || !strcmp(name, "ban_counterpick")) {
        STEP(1, "BAN", "Ban 1 more"); PRESS(1, "Ban"); b->to_mark = 2; b->marked = 1; b->game = 2; b->locked = 0; b->wins[0] = 1; b->hand = name[3] ? 5 : 1;
        m[3] = (SetMark){SET_MARK_CROSS, 1, 0, 0, 1};
    } else if (!strcmp(name, "ban_theirs")) { STEP(2, "BAN", "Bravo is banning 2 stages"); b->to_mark = 2; b->game = 2; b->locked = 0; b->wins[1] = 1; }
    else if (!strcmp(name, "pick")) { STEP(1, "PICK", "Pick a stage"); PRESS(2, "Pick"); b->to_mark = 1; b->check = 1; b->game = 2; b->locked = 0; b->wins[1] = 1; CROSS(1, 2); CROSS(5, 2); b->hand = 3; }
    else if (!strcmp(name, "pick_shut")) {   /* (game 3; a stage closed for who won there) */
        STEP(1, "PICK", "Pick a stage"); PRESS(2, "Pick"); b->to_mark = 1; b->check = 1; b->game = 3; b->locked = 0; b->wins[0] = b->wins[1] = 1;
        CROSS(0, 2); CROSS(4, 2); m[3].kind = SET_MARK_SHUT; b->shut = 1; b->hand = 5; b->number[0] = SONIC; b->number[1] = CLOUD;
    } else if (!strcmp(name, "decided")) {
        b->decided = 1; b->secs = -1; snprintf(b->say, sizeof b->say, "Game 2 will be played here!"); b->game = 2; b->locked = 0; b->wins[1] = 1; CROSS(1, 2); CROSS(5, 2); m[3].kind = SET_MARK_CHECK;
    } else if (!strcmp(name, "draw")) {   /* (game 2 was a draw: once more, with one stock) */
        b->decided = 1; b->again = 1; b->secs = -1; snprintf(b->say, sizeof b->say, "Game 2 again on the same stage!"); b->game = 2; b->locked = 0; b->wins[0] = 1; CROSS(1, 1); CROSS(5, 1); m[3].kind = SET_MARK_CHECK;
    } else if (!strcmp(name, "time_out") || !strcmp(name, "time_out_theirs")) {
        STEP(1, "STRIKE", "Striking 1 stage at random..."); b->mine = b->keys = 0; b->to_mark = 1; b->secs = SET_TIME_OUT; CROSS(2, 2);
        if (name[8]) { b->turn = 2; snprintf(b->say, sizeof b->say, "Striking 1 stage at random for Bravo..."); }
    } else if (!strncmp(name, "point", 5)) {   /* (the point for game 1, as hle_set_select.c's board_of has it meanwhile) */
        b->game = 2; b->locked = 0; b->secs = 28; b->to_mark = 2;
        b->point = b->turn = strstr(name, "theirs") ? 2 : 1; b->wins[b->point - 1] = 1;
        snprintf(b->say, sizeof b->say, "%s won Game 1!", b->name[b->point - 1]);
    } else if (!strncmp(name, "end_", 4)) {   /* (the set's end, as gpu_set.c's end_board has it: end_won, end_lost: the band is there; ..._point, ..._in, ..._up: before that, as it comes, as it counts) */
        int lost = !strncmp(name + 4, "lost", 4), early = strstr(name, "point") != NULL, left = strstr(name, "left") != NULL;
        b->game = 2; b->locked = 0; b->secs = -1; b->over = 1 + lost; b->hint[0] = 0; b->hint_key = 0;
        b->wins[lost] = left ? 1 : 2; b->end_was = 1532; b->end_now = lost ? 1516 : 1548;
        b->point = left ? 0 : 1 + lost; b->turn = 1 + lost;
        if (left) snprintf(b->say, sizeof b->say, "Bravo forfeited the set");
        else snprintf(b->say, sizeof b->say, early ? "%s won Game 2!" : "%s won the set 2-0!", b->name[lost]);
        if (!early && !strstr(name, "in") && !strstr(name, "up")) { b->rating[0] = (int)b->end_now; b->rating[1] += b->end_was - b->end_now; PRESS(2, "Continue"); }
    } else if (!strncmp(name, "versus", 6)) {   /* (the stage is decided, and what the page goes on into) */
        b->decided = 1; b->secs = -1; snprintf(b->say, sizeof b->say, "Game 2 will be played here!"); b->game = 2; b->locked = 0; b->wins[0] = 1; CROSS(1, 1); CROSS(5, 1); m[2].kind = SET_MARK_CHECK;
        if (strstr(name, "names")) {   /* (as long as a name can be; costumes; no rating yet) */
            snprintf(b->name[0], sizeof b->name[0], "The Legendary Blue Blur"); snprintf(b->name[1], sizeof b->name[1], "WWWWWWWWWWWWWWWW");
            b->number[0] = SONIC; b->number[1] = CLOUD; b->colour[1] = 1; b->rating[1] = 0;
        }
    } else return 0;
    return 1;
}
/* over a set's fight, game 2 after one won: its menu, the menu's questions, the vote's plate, the stars, and what is said of a connection */
void set_fight_on(int on), set_fight_waits(int on), set_other_left(void);
static int fight_state(const char *name) {
    const char *n = name + 6;
    over.fight = over.stars = 1; over.link = 0; over.menu = over.plate = 0;
    net = (NetSet){.id = 7, .step = 9, .phase = RS_PLAY, .game = 2, .wins = 1, .stage = 2, .may_ask = 1, .name = "Bravo", .mmr = 1532, .mmr_was = 1532};
    memset(&over.m, 0, sizeof over.m); memset(&over.p, 0, sizeof over.p);
    over.m.ping = 48; over.m.vote = SET_MENU_CAN; over.m.wins = 1; snprintf(over.m.they, sizeof over.m.they, "Bravo");
    if (!strncmp(n, "menu", 4)) {
        over.menu = 1;
        if (!strcmp(n, "menu_agree")) { over.m.row = SET_MENU_VOTE; over.m.vote = SET_MENU_AGREE; over.m.secs = 12; }
        else if (!strcmp(n, "menu_asked")) { over.m.row = SET_MENU_VOTE; over.m.vote = SET_MENU_ASKED; over.m.secs = 9; }
        else if (!strcmp(n, "menu_cancel")) { over.m.row = over.m.confirm = SET_MENU_VOTE; }
        else if (!strcmp(n, "menu_forfeit")) { over.m.row = over.m.confirm = SET_MENU_FORFEIT; over.m.yes = 1; }
        else if (n[4]) return 0;
    } else if (!strncmp(n, "vote", 4)) {
        over.plate = 1; over.p.kind = SET_VOTE_OPEN; over.p.number = MARIO; over.p.share = 60;
        if (!strcmp(n, "vote_theirs")) { over.p.hold = 2; over.p.number = FOX; over.p.share = 80; snprintf(over.p.say, sizeof over.p.say, "Vote to cancel"); }
        else if (!strcmp(n, "vote_mine")) snprintf(over.p.say, sizeof over.p.say, "Voted to cancel...");
        else if (!strcmp(n, "vote_no")) { over.p.kind = SET_VOTE_NO; over.p.share = 0; snprintf(over.p.say, sizeof over.p.say, "Bravo declined."); }
        else return 0;
    } else if (!strcmp(n, "stars")) {}
    else if (!strcmp(n, "waits")) set_fight_waits(1);
    else if (!strcmp(n, "lost")) { set_fight_waits(1); over.link = 1500; }
    else if (!strcmp(n, "lost_window")) { set_fight_waits(1); over.link = 5000; }
    else if (!strcmp(n, "left")) set_other_left();
    else if (!strcmp(n, "they_forfeited") || !strcmp(n, "they_dropped") || !strcmp(n, "you_forfeited")) {
        net.phase = RS_OVER; net.step = 10; net.why = n[0] == 'y' ? RS_WHY_YOU_LEFT : RS_WHY_THEY_LEFT; net.how_left = strstr(n, "dropped") ? RS_HOW_DROPPED : RS_HOW_FORFEITED;
        net.mmr = n[0] == 'y' ? 1516 : 1548;
    } else return 0;
    return 1;
}
static int show_fight(const char *folder, const char *name) {
    char path[1024];
    OvlFrame f = {0};
    static unsigned id = 20;
    over.fight = 0; over.menu = over.plate = 0; over.link = 0;
    set_fight_on(0); set_board_end(0);
    net = (NetSet){.id = ++id, .step = 8, .phase = RS_SEARCH};
    for (int i = 0; i < 40; i++, Sleep(16)) {   /* (what the state before left goes; a window with OK is pressed away) */
        unsigned long long ok = i & 1;
        int x = 0, y = 0;
        set_tell_pad(0, &ok, &x, &y);
        ovl_frame((float)W, (float)H, &f);
    }
    set_fight_on(1);
    unsigned mine = id;
    net = (NetSet){.id = mine, .step = 9, .phase = RS_PLAY, .game = 2, .wins = 1};
    over.fight = over.stars = 1;
    for (int i = 0; i < 20; i++, Sleep(16)) ovl_frame((float)W, (float)H, &f);
    if (!fight_state(name)) { printf("no state %s\n", name); return 0; }
    net.id = mine;
    unsigned version = 0, n = 0;
    int still = 0;
    for (ULONGLONG from = GetTickCount64(); still < 90 || GetTickCount64() - from < 2500; Sleep(16)) {
        ovl_frame((float)W, (float)H, &f);
        const OvlPicture *p = f.picture.rgba ? &f.picture : f.warm.rgba ? &f.warm : NULL;
        if (p) card_has(p);
        unsigned now = f.n_under + f.n_over + f.n_quads;
        still = f.picture.rgba && now == n && f.picture.version == version ? still + 1 : 0;
        n = now; version = f.picture.version;
        if (GetTickCount64() - from > 60000) { printf("%s: it never came to rest\n", name); return 0; }
    }
    paint(&f);
    snprintf(path, sizeof path, "%s\\%s.bmp", folder, name);
    if (!save(path)) { printf("%s can't be written\n", path); return 0; }
    printf("%s: %u, %u and %u triangles, picture %u x %u\n", name, f.n_under / 3, f.n_quads / 3, f.n_over / 3, f.picture.w, f.picture.h);
    return !ovl_page_up();   /* (the fight is seen: the renderer goes on showing it) */
}
/* The point moves: 0 not the moment to paint yet. (point_up: over the stages, point_lands: the sparks, else once it is over) */
static int point_now(const char *name) {
    static ULONGLONG up, landed;
    static const char *of;
    int is = set_board_point();
    ULONGLONG now = GetTickCount64();
    if (of != name) { of = name; up = landed = 0; }
    if (is && !up) up = now;
    if (is == 2 && !landed) landed = now;
    if (!strncmp(name, "point_up", 8)) return up && now - up >= 600;
    if (!strncmp(name, "point_lands", 11)) return landed && now - landed >= 130;
    return landed && !is;
}
static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)
/* The tutorial over the fighter select, guide_1 .. guide_7 (hle_set_guide.c says the page every frame), and guide_tag, its button alone */
static int show_guide(const char *folder, const char *name) {
    char path[1024];
    OvlFrame f = {0};
    int page = atoi(name + 6) - 1, tag = !strcmp(name, "guide_tag"), still = 0;
    if (!tag && (page < 0 || page >= SET_GUIDE_PAGES)) { printf("no state %s\n", name); return 0; }
    over.fight = over.menu = over.plate = 0; over.link = 0;
    set_fight_on(0); set_board_end(1);
    net = (NetSet){0};
    unsigned version = 0;
    for (ULONGLONG from = GetTickCount64(); still < 60; Sleep(16)) {
        set_guide_show(tag ? 0 : page, !tag);
        ovl_frame((float)W, (float)H, &f);
        if (f.picture.rgba) card_has(&f.picture);
        still = set_guide_there() && f.picture.rgba && f.picture.version == version && (!tag || f.picture.w < 400) ? still + 1 : 0;
        version = f.picture.version;
        if (GetTickCount64() - from > 60000) { printf("%s: it never came\n", name); return 0; }
    }
    CHECK(set_guide_up() == (tag ? 1 : 2) && ovl_page_up() == !tag);
    CHECK(tag ? f.picture.w < 400 : f.picture.w >= 1920);
    paint(&f);
    snprintf(path, sizeof path, "%s\\%s.bmp", folder, name);
    if (!save(path)) { printf("%s can't be written\n", path); return 0; }
    printf("%s: %u, %u and %u triangles, picture %u x %u\n", name, f.n_under / 3, f.n_quads / 3, f.n_over / 3, f.picture.w, f.picture.h);
    return 1;
}
static int saved(const char *folder, const char *name, const OvlFrame *f) {
    char path[1024];
    paint(f);
    snprintf(path, sizeof path, "%s\\%s.bmp", folder, name);
    if (!save(path)) { printf("%s can't be written\n", path); return 0; }
    printf("%s: %u, %u and %u triangles, picture %u x %u\n", name, f->n_under / 3, f->n_quads / 3, f->n_over / 3, f->picture.w, f->picture.h);
    return 1;
}
static void frame(OvlFrame *f) {
    ovl_frame((float)W, (float)H, f);
    const OvlPicture *p = f->picture.rgba ? &f->picture : f->warm.rgba ? &f->warm : NULL;
    if (p) card_has(p);
    Sleep(16);
}
/* The versus screen, from the page on whose stage is decided: as it grows, whole, and as the fight comes from under it */
static int show_versus(const char *folder, const char *name) {
    SetBoard b;
    SetMark m[SET_MARKS];
    OvlFrame f = {0};
    static unsigned id = 300;
    over.fight = over.room = 0;
    if (!state(name, &b, m)) return 0;
    set_fight_on(0); set_board_end(1);
    net = (NetSet){.id = ++id, .step = 5, .phase = RS_PLAY, .game = b.game, .wins = b.wins[0], .stage = 2, .name = "Bravo"};
    end_heard[VERSUS_SOUND] = end_heard[VERSUS_HIT] = hit_ms = 0;
    ULONGLONG from = GetTickCount64();
    while (!set_versus_up()) {
        set_board_show(&b, m);
        frame(&f);
        if (set_board_state() < 0 || GetTickCount64() - from > 180000) { printf("%s: it never came\n", name); return 0; }
    }
    int wait = strstr(name, "grows") ? 430 : 1700;
    for (from = GetTickCount64(); GetTickCount64() - from < (ULONGLONG)wait; ) { if (GetTickCount64() - from < 300) set_board_show(&b, m); else set_board_end(1); frame(&f); }
    int page = ovl_page_up(), up = set_versus_up();
    if (strstr(name, "opens")) {
        set_versus_end("the entrances run");
        for (from = GetTickCount64(); GetTickCount64() - from < 260; ) frame(&f);
        up = set_versus_up();
    }
    int ok = saved(folder, name, &f) && up && page && f.n_under + f.n_over;
    set_versus_end("the test goes on");
    for (from = GetTickCount64(); GetTickCount64() - from < 1500; ) frame(&f);
    if (set_versus_up() || ovl_page_up()) { printf("%s: it never went\n", name); return 0; }
    printf("%s: the whoosh %d times, the hit %d times and %d ms after it\n", name, end_heard[VERSUS_SOUND], end_heard[VERSUS_HIT], hit_ms);
    if (end_heard[VERSUS_SOUND] != 1) return 0;
    if (strstr(name, "grows") ? end_heard[VERSUS_HIT] > 1 : end_heard[VERSUS_HIT] != 1 || hit_ms < 440 || hit_ms > 900) return 0;   /* (590 ms; none where it is over before a picture shows it land: its picture is saved meanwhile) */
    return ok;
}
/* The tag of a search, over the stage it waits in: for a while, as the opponent is found, and after that */
static int show_corner(const char *folder, const char *name) {
    OvlFrame f = {0};
    static unsigned id = 400;
    over.fight = 0; over.room = 1; over.menu = over.plate = 0;
    set_board_end(1); set_search_on(1);
    net = (NetSet){.id = 0};
    int found = strcmp(name, "corner_search") != 0, still = !strcmp(name, "corner_search") ? 3400 : 1200;
    for (ULONGLONG from = GetTickCount64(), at = 0; ; ) {
        ULONGLONG now = GetTickCount64();
        set_corner_stage();
        frame(&f);
        if (!at) { if (set_corner(H / 1080.0f) > 0) at = now; else if (now - from > 60000) { printf("%s: its pieces never came\n", name); return 0; } else continue; }
        if (now - at < (ULONGLONG)still) continue;
        if (!found) break;
        if (!net.id) { net = (NetSet){.id = ++id, .step = 1, .phase = RS_STRIKE, .game = 1, .stage = -1, .name = "Bravo"}; from = now; }
        if (now - from >= (strstr(name, "comes") ? 60u : 1500u)) break;
    }
    int ok = saved(folder, name, &f) && !ovl_page_up() && f.n_under + f.n_over;   /* (the stage is seen) */
    if (found && !set_corner_heard()) { printf("%s: no sound for the opponent\n", name); ok = 0; }
    set_search_on(0);                                  /* (given up: the fighter select) */
    over.room = 0; net.id = 0;
    for (int i = 0; i < 40; i++) frame(&f);
    if (f.n_under + f.n_over) { printf("%s: the tag never went\n", name); return 0; }
    return ok;
}
/* The bottom of the fighter select, bottom_*: out of the six pictures as the game's memory has them, read back dot by dot, below the ground its
 * fighters' tiles have. (Arena's rows on its right part, the tag's words and all above are the game's: not here) */
static unsigned bits_of(const u8 *b, int *at, int n) { unsigned v = 0; for (int i = 0; i < n; i++, ++*at) v |= (unsigned)(b[*at >> 3] >> (*at & 7) & 1) << i; return v; }
static void tile_dot(const u8 *tile, int u, int v, int out[3]) {
    static const int STEP[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
    const u8 *b = tile + tile_place(u / 4, v / 4, SET_BOTTOM_TILE_W / 4, 4);
    int at = 7, end[4][2], p[2], step = 0, dot = v % 4 * 4 + u % 4;
    for (int c = 0; c < 4; c++) for (int q = 0; q < 2; q++) end[c][q] = (int)bits_of(b, &at, 7);
    p[0] = (int)bits_of(b, &at, 1); p[1] = (int)bits_of(b, &at, 1);
    for (int i = 0; i <= dot; i++) step = (int)bits_of(b, &at, i ? 4 : 3);
    for (int c = 0; c < 3; c++) out[c] = ((end[c][0] * 2 + p[0]) * (64 - STEP[step]) + (end[c][1] * 2 + p[1]) * STEP[step] + 32) >> 6;
}
static int show_bottom(const char *folder, const char *name) {
    enum { PART = 1920 / SET_BOTTOM_TILES, TOP = 676 };
    static u8 tile[SET_BOTTOM_TILES][SET_BOTTOM_TILE], first[SET_BOTTOM_TILES][SET_BOTTOM_TILE];
    static unsigned have[SET_BOTTOM_TILES];
    static const struct { const char *name; SetBottom n; unsigned may; } CASE[] = {   /* may: the pictures that can be others than the first's */
        {"fighter", {39, 0, 0, 0, 0}, 0}, {"tag", {39, 0, 1, 0, 0}, 0xC}, {"costume", {39, 3, 0, 1, 0}, 0x1F}, {"gc", {39, 0, 0, 0, 1}, 0x4},
        {"random", {SET_RANDOM_FIGHTER, 0, 0, 0, 0}, 0x1F}, {"none", {SET_NO_FIGHTER, 0, 0, 0, 0}, 0x1F}, {"wide", {25, 1, 0, 0, 0}, 0x1F}};
    char path[1024];
    void *to[SET_BOTTOM_TILES];
    static int last = -1;                              /* (what the pictures are of: until another is drawn they stay up) */
    int k = 0, dot[3];
    while (k < (int)(sizeof CASE / sizeof *CASE) && strcmp(CASE[k].name, name + 7)) k++;
    if (k == sizeof CASE / sizeof *CASE) { printf("no state %s\n", name); return 0; }
    over.fight = over.menu = over.plate = 0; over.link = 0;
    set_fight_on(0); set_board_end(1);
    net = (NetSet){0};
    for (int i = 0; i < SET_BOTTOM_TILES; i++) to[i] = tile[i];
    for (int pass = 0; pass < 2; pass++) {             /* (the first case, then this one: only what is another is made anew) */
        const SetBottom *n = &CASE[pass ? k : 0].n;
        OvlFrame f = {0};
        int still = 0, news = last == (pass ? k : 0);
        for (ULONGLONG from = GetTickCount64(); still < 40; Sleep(16)) {
            set_bottom_show(n);
            ovl_frame((float)W, (float)H, &f);
            const int took = set_bottom_take(to, have);
            news |= took;
            still = took || !news || !set_bottom_there() ? 0 : still + 1;
            if (set_bottom_there() < 0 || GetTickCount64() - from > 60000) { printf("%s: it can't be drawn\n", name); return 0; }
        }
        last = pass ? k : 0;
        CHECK(!ovl_page_up() && !f.picture.rgba);      /* (nothing of it is drawn over the game) */
        if (!pass) memcpy(first, tile, sizeof tile);
    }
    for (int i = 0; i < SET_BOTTOM_TILES; i++) CHECK(CASE[k].may >> i & 1 || !memcmp(first[i], tile[i], SET_BOTTOM_TILE));
    CHECK(!k == !memcmp(first, tile, sizeof tile));
    canvas = realloc(canvas, (size_t)W * (size_t)H * 3 * sizeof *canvas);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        dot[0] = 11; dot[1] = 14; dot[2] = 15;
        if (y >= TOP) tile_dot(tile[x / PART], y - TOP + SET_BOTTOM_EDGE, x % PART + SET_BOTTOM_EDGE, dot);
        for (int c = 0; c < 3; c++) canvas[((size_t)y * (size_t)W + (size_t)x) * 3 + (size_t)c] = (float)dot[c];
    }
    #define NEAR(x, y, r, g, b) do { const float *p_ = canvas + ((size_t)(y) * (size_t)W + (x)) * 3; CHECK(fabsf(p_[0] - (r)) < 9 && fabsf(p_[1] - (g)) < 9 && fabsf(p_[2] - (b)) < 9); } while (0)
    NEAR(104, 698, 11, 14, 15); NEAR(40, 900, 11, 14, 15); NEAR(1900, 900, 11, 14, 15);   /* (its corner is cut, and beside it is the tiles' ground) */
    NEAR(190, 698, 22, 22, 22); NEAR(1816, 698, 22, 22, 22);
    int slate = 0;
    for (int y = 753; y < 1027; y++) for (int x = 1276; x < 1794; x++) {
        const float *p = canvas + ((size_t)y * (size_t)W + (size_t)x) * 3;
        slate += p[0] < p[1] && p[1] < p[2] && p[2] < 125;
    }
    CHECK(slate == 274 * 518);                         /* (where Arena's rows stand: slate, and nothing on it) */
    snprintf(path, sizeof path, "%s\\%s.bmp", folder, name);
    if (!save(path)) { printf("%s can't be written\n", path); return 0; }
    printf("%s: drawn\n", name);
    return 1;
}
/* The leaderboard over the same select (hle_ranked_board.c says it every frame): board_page, board_own (this player's row is on another
 * page), board_list (of the regions, over it), board_empty, board_tag (its button with the tutorial's), board_tag_alone */
static int show_ranking(const char *folder, const char *name) {
    static const char *const REGION[] = {"Europe", "North America East", "South America"}, *const WHO[] = {"Alpha", "Bravo", "\xe3\x83\x9e\xe3\x83\xaa\xe3\x82\xaa", "WWWWWWWWWW", "Echo", "Foxtrot", "Golf", "Hotel"};
    static const int FIGHTER[] = {1, 8, 3, 23, 60, 10, 77, 5};
    char path[1024];
    OvlFrame f = {0};
    SetRanking n;
    int tag = !strncmp(name, "board_tag", 9), empty = !strcmp(name, "board_empty"), own = !strcmp(name, "board_own"), list = !strcmp(name, "board_list"), still = 0;
    static char before[32]; static unsigned was;       /* the state before, and its picture: it stays up until the next one is drawn */
    if (!tag && !empty && !own && !list && strcmp(name, "board_page")) { printf("no state %s\n", name); return 0; }
    memset(&n, 0, sizeof n);
    n.page = own ? 2 : 1; n.pages = empty ? 0 : 5; n.regions = 1; n.picks = 3;
    for (int i = 0; i < 3; i++) snprintf(n.pick[i], sizeof n.pick[i], "%s", REGION[i]);
    snprintf(n.region, sizeof n.region, "%s", REGION[own]);
    n.count = empty ? 0 : SET_RANKING_ROWS;
    for (int i = 0; i < n.count; i++) {
        SetRankingRow *r = &n.rows[i];
        r->place = (u32)(own ? 9 + i : i == 2 ? 2 : i + 1); r->rating = (u32)(own ? 1602 - 7 * i : i == 2 ? 1822 : 1847 - 25 * i); r->won = (u32)(41 - 4 * i); r->lost = (u32)(12 + i);
        r->number = FIGHTER[i]; r->mine = !own && i == 4; snprintf(r->name, sizeof r->name, "%s", WHO[i]);
    }
    if (own) { n.own = n.rows[0]; n.own.place = 34; n.own.rating = 1488; n.own.won = 2; n.own.lost = 3; n.own.mine = 1; snprintf(n.own.name, sizeof n.own.name, "Player"); }
    if (empty) snprintf(n.say, sizeof n.say, "No Ranked sets played in this region yet");
    n.guide = strcmp(name, "board_tag_alone") != 0;
    over.fight = over.menu = over.plate = 0; over.link = 0;
    set_fight_on(0); set_board_end(1);
    net = (NetSet){0};
    unsigned version = 0;
    for (ULONGLONG from = GetTickCount64(); still < 60; Sleep(16)) {
        if (n.guide) set_guide_show(0, 0);             /* (the tutorial's own tag gives way to the one of both) */
        set_ranking_show(&n, !tag, list ? 1 : -1);
        ovl_frame((float)W, (float)H, &f);
        if (f.picture.rgba) card_has(&f.picture);
        still = set_ranking_there() && (!list || set_ranking_list() == 1) && f.picture.rgba && f.picture.version == version && (version != was || !strcmp(before, name)) ? still + 1 : 0;
        version = f.picture.version;
        if (GetTickCount64() - from > 60000) { printf("%s: it never came\n", name); return 0; }
    }
    was = version; snprintf(before, sizeof before, "%s", name);
    CHECK(set_ranking_up() == (tag ? 1 : 2) && ovl_page_up() == !tag && f.picture.version >> 20 == 0x5EB);
    paint(&f);
    snprintf(path, sizeof path, "%s\\%s.bmp", folder, name);
    if (!save(path)) { printf("%s can't be written\n", path); return 0; }
    Sleep(400);
    for (int i = 0; i < 3; i++) { ovl_frame((float)W, (float)H, &f); if (f.picture.rgba) card_has(&f.picture); }
    CHECK(!set_ranking_up());                          /* (no longer said: it goes) */
    printf("%s: %d wrong\n", name, bad);
    return !bad;
}
/* The whole of it as gpu_set.c runs it, from the last picture of the fight to the fighter select, which is there after 4 s */
static int show_end_whole(const char *folder, const char *name, const SetBoard *b) {
    OvlFrame f = {0};
    NetSet was = net;
    int lost = b->over == 2, page = 0, bare = 0, asked = 0, ok;
    static const int AT[] = {900, 1500, 2600, 3900, 5600, 7000};
    unsigned shot = 0;
    set_board_end(1);
    set_fight_on(1);
    frame(&f);
    set_fight_on(0);
    memset(end_heard, 0, sizeof end_heard);
    net.id = 77; net.phase = RS_OVER; net.why = lost ? RS_WHY_LOST : RS_WHY_WON; net.wins = b->wins[0]; net.losses = b->wins[1]; net.mmr_was = b->end_was; net.mmr = b->end_now; net.theirs_new = (u32)b->rating[1] + b->end_was - b->end_now; net.heard_ms = 0;
    int due = set_ending_due(), begun = set_ending_begin(b);
    ULONGLONG from = GetTickCount64();
    while (set_ending() && GetTickCount64() - from < 40000) {
        int ms = (int)(GetTickCount64() - from);
        if (ms > 4000 && !asked) { asked = 1; set_search_on(0); }
        frame(&f);
        if (!set_between_held() && set_ending()) bare++;
        if (set_ending() ? !ovl_page_up() && ms > 40 : !f.n_quads) bare++;                     /* (the game is never seen meanwhile, but for its held picture getting dark) */
        page += set_board_there() == 2;
        if (shot < sizeof AT / sizeof *AT && ms >= AT[shot]) { char t[64]; snprintf(t, sizeof t, "%s_%u", name, ++shot); saved(folder, t, &f); }
    }
    int took = (int)(GetTickCount64() - from);
    for (int i = 0; i < 40; i++) frame(&f);
    ok = due == 1 && begun && !bare && page > 60 && took < 15000 && !set_between_held() && !set_board_up() && end_heard[END_SOUND_POINT] == 1 && end_heard[END_SOUND_LANDS] == 1 &&
         end_heard[END_SOUND_TICK] > 5 && end_heard[END_SOUND_UP] == !lost && end_heard[END_SOUND_DOWN] == lost;
    printf("%s: %s: %d ms, the page for %d frames, the game bare in %d; sounds %d %d %d %d %d; due %d begun %d held %d board %d\n", name, ok ? "well" : "WRONG", took, page, bare, end_heard[END_SOUND_POINT], end_heard[END_SOUND_LANDS],
           end_heard[END_SOUND_TICK], end_heard[END_SOUND_UP], end_heard[END_SOUND_DOWN], due, begun, set_between_held(), set_board_up());
    net = was;
    return ok;
}
static int show_end(const char *folder, const char *name, const SetBoard *b, const SetMark *m) {
    OvlFrame f = {0};
    int at = strstr(name, "_in") ? 200 : strstr(name, "_up") ? 1500 : strstr(name, "_point") ? -1 : 3000;
    set_board_end(1);
    for (ULONGLONG from = GetTickCount64(); ; ) {
        int due = set_board_band_due();
        set_board_show(b, m);
        set_board_band(due > at && at >= 0 ? at : due);
        frame(&f);
        if (at < 0 ? set_board_point() == 2 : due > at) break;
        if (set_board_state() < 0 || GetTickCount64() - from > 180000) { printf("%s: the page never came\n", name); return 0; }
    }
    set_board_band(-1);
    return saved(folder, name, &f);
}
static int show(const char *folder, const char *name) {
    if (!strncmp(name, "bottom_", 7)) return show_bottom(folder, name);
    if (!strncmp(name, "guide_", 6)) return show_guide(folder, name);
    if (!strncmp(name, "board_", 6)) return show_ranking(folder, name);
    if (!strncmp(name, "fight_", 6)) return show_fight(folder, name);
    if (!strncmp(name, "versus", 6)) return show_versus(folder, name);
    if (!strncmp(name, "corner_", 7)) return show_corner(folder, name);
    over.fight = 0;
    SetBoard b;
    SetMark m[SET_MARKS];
    char path[1024];
    OvlFrame f = {0};
    if (!state(name, &b, m)) { printf("no state %s\n", name); return 0; }
    net = (NetSet){.id = 7, .step = 1, .phase = b.again ? RS_PLAY : b.check ? RS_PICK : b.decided || b.game == 1 ? RS_STRIKE : RS_BAN, .game = b.game, .stage = -1};
    int still = 0;
    if (b.over) return strstr(name, "whole") ? show_end_whole(folder, name, &b) : show_end(folder, name, &b, m);
    if (b.point || b.again) set_board_end(1);          /* (a page of its own: both run from its coming on) */
    for (ULONGLONG from = GetTickCount64(); still < 40; Sleep(16)) {
        set_board_show(&b, m);
        ovl_frame((float)W, (float)H, &f);
        const OvlPicture *p = f.picture.rgba ? &f.picture : f.warm.rgba ? &f.warm : NULL;
        if (p) card_has(p);
        still = !b.point ? set_board_there() == 2 ? still + 1 : 0 : point_now(name) ? 40 : 0;
        if (set_board_state() < 0) { printf("%s: the page can't be drawn\n", name); return 0; }
        if (GetTickCount64() - from > 180000) { printf("%s: the page never came\n", name); return 0; }
    }
    paint(&f);
    snprintf(path, sizeof path, "%s\\%s.bmp", folder, name);
    if (!save(path)) { printf("%s can't be written\n", path); return 0; }
    printf("%s: %u, %u and %u triangles, picture %u x %u\n", name, f.n_under / 3, f.n_quads / 3, f.n_over / 3, f.picture.w, f.picture.h);
    return f.n_under && f.n_over && ovl_page_up();
}

static void check(void) {
    OvlFrame f;
    const OvlPart *part, mine = {2, 3, 4, 5}, out = {2, 3, 40, 5};
    static u8 px[32 * 32 * 4], other[4];
    sets = 0;
    CHECK(!ovl_on());
    CHECK(!ovl_frame(1920, 1080, &f) && !f.n_under && !f.n_quads && !f.n_over && !f.picture.rgba && !f.warm.rgba && !ovl_page_up());
    ovl_rect(1, 2, 3, 4, 0xFF112233); ovl_quad_soft((const float[8]){10, 0, 20, 0, 15, 10, 5, 10}, 0xFF0000FF);
    ovl_image(px, 32, 32, 5, 0, 0, 16, 16, 0, 0, 8, 8);
    ovl_image_tint(px, 32, 32, 5, 0, 0, 16, 16, 0, 0, 8, 8, 0x80FFFFFF, 1);
    ovl_image_tint(px, 32, 32, 5, 0, 0, 16, 16, 0, 0, 8, 8, 0x00FFFFFF, 1);   /* (nothing to see) */
    ovl_image(other, 1, 1, 6, 0, 0, 1, 1, 0, 0, 8, 8);                        /* (a second picture) */
    CHECK(!ovl_frame(1920, 1080, &f) && !f.n_quads && !f.n_under);           /* (what was said outside a frame is not kept) */
    OvlPicture p = {px, 32, 32, 9};
    ovl_image_changed(9, 8, &mine, 1);
    CHECK(ovl_changed(&p, 8, 32, 32, &part) == 1 && part->x == 2 && part->h == 5);
    CHECK(!ovl_changed(&p, 7, 32, 32, &part) && !ovl_changed(&p, 8, 32, 31, &part));
    ovl_image_changed(9, 8, &out, 1);
    CHECK(!ovl_changed(&p, 8, 32, 32, &part));                               /* (out of the picture) */
    CHECK(rs_count(RS_ALL) == RS_STAGES && (int)RS_STAGES == (int)SET_MARKS);
}
static int test_page(const char *folder) {   /* SSBU_SET_PAGE_TEST=1 */
    OvlFrame f;
    char path[1024];
    sets = 0;
    CHECK(ovl_on());
    for (int i = 0; i < 300; i++) {
        CHECK(ovl_frame((float)W, (float)H, &f) && f.n_quads && f.n_over && ovl_page_up());
        card_has(&f.picture);
    }
    CHECK(card.whole == 1 && !card.wrong);
    paint(&f);
    snprintf(path, sizeof path, "%s\\test_page.bmp", folder);
    CHECK(save(path));
    return !bad;
}
int main(int n, char **arg) {
    const char *high = getenv("SET_PAGE_HIGH");   /* (another size of the window) */
    if (high && atoi(high) > 100) { H = atoi(high); W = H * 16 / 9; }
    if (n > 1 && !strcmp(arg[1], "--check")) { check(); printf("%s\n", bad ? "FAILED" : "all well"); return bad != 0; }
    if (n < 3) return 2;
    if (!strcmp(arg[2], "test_page")) return !test_page(arg[1]);
    for (int i = 2; i < n; i++) if (!show(arg[1], arg[i])) bad++;
    printf("the picture went whole %lld times, and in %lld parts of %lld texels; %d wrong\n", card.whole, card.parts, card.texels, card.wrong);
    return bad || card.wrong;
}
