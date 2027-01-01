/* A Ranked set's fight with the players' own names: on the two damage panels in the place of the fighter's name and "P2", and over the
 * fighters in the place of "P1" and "P2". Always with sets. Both names are the stage page's, cut to the ten characters a name of the
 * game's own has at most.
 *
 * Everything is the game's own: its panes get another text, place and color, so the names go wherever the game moves, hides
 * or covers them. This player is the game's first panel and tag on both PCs, whichever player rollback calls it.
 *   the panel     info_melee, part p1 or p2: "set_txt_00". A name too wide for it is squeezed by the game
 *   over the head info_playercursor, part set_cursor_p1 or _p2: "set_txt_name" on "name_bg", the game's own tag of a player
 *                 with a name: its see-through box is as wide as the name here, and the letters are white. Color is on the arrow alone
 *
 * Called for every layout before the game works out its places (hle_set_panels.c), in a fight's scene only, and never in a pass that the
 * rollback runs again: an animation that wrote one of these before is written over, and a text is only set when the pane has another one.
 *
 * Log: "[names] <mine> and <theirs>", then "[names] on the panels" and "[names] over the fighters", once a fight's layout. */
#include "os_port.h"
#include "hle_fight_names.h"
#include "net_set.h"
#include "ranked_set.h"

#define TEXT_SET GA(0x71037a1cc0ull)   /* (a text pane, UTF-16, -1, 0): the pane takes a copy, its text + 0xd8, its length + 0x112 */
#define MATERIAL GA(0x71000597e0ull)   /* (a pane) -> its first material or 0: black + 8, white + 0xc, four bytes each */

enum { NAME_ROOM = 40, NAME_MOST = 10 };   /* (ten: the game's own limit) */
#define TAG_WIDE 170.0f    /* a name wider than this is squeezed to it */
#define TAG_FONT 27.0f
#define TAG_SIDE 15.0f
#define TAG_TALL 38.0f     /* the box's height, and how dark it is: the game's */
#define TAG_DARK 160

static struct { u32 id; char say[2][NAME_ROOM]; u16 name[2][NAME_ROOM]; } now;

/* ---- how wide ---- a letter's step in thousandths of its size, ' ' to '~', in a font a little wider than the tags' */
static const u16 STEP[95] = {
    344, 398, 500, 688, 688, 1000, 758, 344, 398, 398, 500, 688, 344, 484, 344, 398, 688, 688, 688, 688, 688, 688, 688, 688,
    688, 688, 398, 398, 688, 688, 688, 688, 898, 750, 734, 734, 805, 688, 648, 789, 812, 375, 516, 727, 633, 953, 805, 812,
    711, 812, 734, 719, 633, 812, 734, 977, 680, 648, 695, 398, 398, 398, 688, 500, 398, 609, 672, 586, 672, 625, 383, 656,
    672, 320, 320, 594, 320, 938, 672, 664, 672, 672, 453, 578, 422, 672, 570, 844, 547, 602, 562, 398, 344, 398, 688,
};
static float wide(const u16 *s, float size) {
    int sum = 0;
    for (; *s; s++) sum += *s >= ' ' && *s <= '~' ? STEP[*s - ' '] : *s < 0x250 ? 750 : 1000;
    return (float)sum * size / 1000;
}
static int half(u16 u) { return u >= 0xDC00 && u < 0xE000; }   /* a letter of two: its second */
static void cut(u16 out[NAME_ROOM], const char *utf8) {   /* the last of ten characters is "…" if there are more */
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, (wchar_t *)out, NAME_ROOM - 1) - 1;
    if (n < 0) n = 0;
    out[n] = 0;
    for (int i = 0; i < n; i++) if (out[i] < ' ') out[i] = ' ';   /* (0xe and 0xf would begin one of the game's own tags) */
    int letters = 0, end = 0;   /* (where the tenth begins) */
    for (int i = 0; i < n; i++) if (!half(out[i]) && ++letters == NAME_MOST) end = i;
    if (letters <= NAME_MOST) return;
    while (end && out[end - 1] == ' ') end--;
    out[end] = 0x2026; out[end + 1] = 0;
}

/* ---- a pane ---- parent +0x18, children +0x28 (their links +8), place +0x30, scale +0x48, size +0x50, flags +0x58, alpha +0x59, name +0xb0;
 * a part's layout +0xe8, whose root is at +0x18 */
static u64 pane_in(u64 p, const char *name, int depth) {
    if (!p || depth > 24) return 0;
    if (!strncmp(P(char, p + 0xb0), name, 24)) return p;
    int n = 0;
    for (u64 link = ld64(p + 0x28); link && link != p + 0x20 && n < 512; link = ld64(link + 8), n++) {
        u64 hit = pane_in(link - 8, name, depth + 1);
        if (hit) return hit;
    }
    return 0;
}
static u64 child(u64 p, const char *name) {
    int n = 0;
    for (u64 link = ld64(p + 0x28); link && link != p + 0x20 && n < 512; link = ld64(link + 8), n++)
        if (!strncmp(P(char, link - 8 + 0xb0), name, 24)) return link - 8;
    return 0;
}
static u64 part_root(u64 p) { u64 layout = p ? ld64(p + 0xe8) : 0; return layout ? ld64(layout + 0x18) : 0; }
static void two(u64 p, u32 at, float a, float b) {
    if (ldf(p + at) == a && ldf(p + at + 4) == b) return;
    stf(p + at, a); stf(p + at + 4, b);
    st8(p + 0x58, ld8(p + 0x58) | 0x10);
}
static void seen(u64 p, int alpha) {
    if (!(ld8(p + 0x58) & 1)) st8(p + 0x58, ld8(p + 0x58) | 0x11);
    if (ld8(p + 0x59) != alpha) st8(p + 0x59, (u8)alpha);
}
static void unseen(u64 p) { if (p && ld8(p + 0x58) & 1) st8(p + 0x58, ld8(p + 0x58) & 0xFE); }
static void say(Cpu *c, u64 p, const u16 *text) {
    u64 has = ld64(p + 0xd8);
    size_t n = 0;
    while (text[n]) n++;
    if (has && ld16(p + 0x112) == n && !memcmp(P(u16, has), text, 2 * n)) return;
    Cpu saved = *c;
    c->x[0] = p; c->x[1] = H2G(text); c->x[2] = 0xffffffffu; c->x[3] = 0;
    rt_call(c, TEXT_SET);
    *c = saved;
}
static void white(Cpu *c, u64 p) {   /* (the game's letters have a little of the player's color) */
    Cpu saved = *c;
    c->x[0] = p;
    rt_call(c, MATERIAL);
    u64 m = c->x[0];
    *c = saved;
    if (m) { st32(m + 8, 0); st32(m + 0xc, 0xFFFFFFFFu); }
}

/* ---- the two ---- */
static int plate(Cpu *c, u64 part, int i) {
    u64 root = part_root(part), text = pane_in(root, "set_txt_00", 0), rage = pane_in(root, "demon", 0);
    if (!text || !pane_in(root, "set_info_alpha", 0)) return 0;   /* (another layout's p1) */
    say(c, text, now.name[i]);
    if (rage && (text = pane_in(part_root(rage), "set_txt_00", 0)) != 0) say(c, text, now.name[i]);   /* (Kazuya's, over it) */
    return 1;
}
static int tag(Cpu *c, u64 part, int i) {
    u64 root = part_root(part), text = pane_in(root, "set_txt_name", 0), back = pane_in(root, "name_bg", 0);
    if (!text || !back) return 0;
    float all = wide(now.name[i], TAG_FONT), part_of = all > TAG_WIDE ? TAG_WIDE / all : 1;
    float w = 2 * (float)(int)(all * part_of / 2 + 0.5f) + 2 * TAG_SIDE;   /* (even: its corners on whole pixels) */
    unseen(pane_in(root, "set_txt_num", 0));
    say(c, text, now.name[i]);
    seen(text, 255);
    two(text, 0x48, part_of, 1);
    two(text, 0x50, w / part_of, 37);
    white(c, text);
    seen(back, TAG_DARK);
    two(back, 0x50, w, TAG_TALL);
    return 1;
}

static int names_due(void) {   /* from the stage on; also once the set is over with this fight still there */
    NetSet s;
    if (!net_set_get(&s) || !s.id) { now.id = 0; return 0; }
    if (s.phase != RS_PLAY) return s.phase == RS_OVER && s.id == now.id;
    const char *mine = net_player_name(), *say[2] = {mine && *mine ? mine : "You", s.name[0] ? s.name : "Opponent"};
    if (now.id == s.id && !strncmp(now.say[0], say[0], NAME_ROOM - 1) && !strncmp(now.say[1], say[1], NAME_ROOM - 1)) return 1;
    now.id = s.id;
    for (int i = 0; i < 2; i++) {
        snprintf(now.say[i], NAME_ROOM, "%s", say[i]);
        cut(now.name[i], now.say[i]);
    }
    os_log("[names] %s and %s\n", now.say[0], now.say[1]);
    return 1;
}
void fight_names_frame(Cpu *c, u64 root) {
    static u64 told[2];
    u64 layer = child(root, "720p"), from = layer ? layer : root;
    u64 one = child(from, layer ? "set_cursor_p1" : "p1"), other = one ? child(from, layer ? "set_cursor_p2" : "p2") : 0;
    if (!other || !names_due()) return;
    int done = layer ? tag(c, one, 0) & tag(c, other, 1) : plate(c, one, 0) & plate(c, other, 1);
    if (done && told[!!layer] != root) { told[!!layer] = root; os_log("[names] %s\n", layer ? "over the fighters" : "on the panels"); }
}
