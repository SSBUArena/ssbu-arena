/* What Ranked's pages draw in one presented picture (gpu_overlay.h), kept for the renderer (ovl_draw.h, nvn_vk_ovl.c). No graphics
 * card and no window in here: tests/set_page_test.c paints the same lists on the processor. Render thread only. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gpu_overlay.h"
#include "gpu_set.h"
#include "ranked_sets.h"

int os_log(const char *fmt, ...);                  /* (os_port.c) */

#define MAX_QUADS 8192
static struct { unsigned n; OvlVertex v[MAX_QUADS * 6]; } quads;
/* The one picture of a frame: its parts under the shapes, and those over them */
static struct { unsigned n, under; OvlPicture p; OvlVertex v[OVL_IMAGE_PARTS * 6], o[OVL_IMAGE_PARTS * 6]; } img;
static struct { unsigned version, from; int n; OvlPart part[OVL_IMAGE_CHANGES]; } img_change;
static OvlPicture warm_want;
static int page_up;

/* ---- shapes ---- */
static OvlVertex *quads_more(void) {
    if (quads.n + 6 > MAX_QUADS * 6) return NULL;
    quads.n += 6;
    return &quads.v[quads.n - 6];
}
static void corners(OvlVertex *o, OvlVertex a, OvlVertex b, OvlVertex c, OvlVertex d) {   /* in order around it */
    o[0] = a; o[1] = b; o[2] = d; o[3] = d; o[4] = b; o[5] = c;
}
#define AT(x, y, color) (OvlVertex){x, y, 0.5f, 0.5f, color}
void ovl_quad(const float p[8], unsigned color) {
    OvlVertex *o = quads_more();
    if (o) corners(o, AT(p[0], p[1], color), AT(p[2], p[3], color), AT(p[4], p[5], color), AT(p[6], p[7], color));
}
void ovl_rect(float x, float y, float w, float h, unsigned color) {
    ovl_quad((const float[8]){x, y, x + w, y, x + w, y + h, x, y + h}, color);
}
/* ovl_quad plus a one-pixel feather outside every slanted edge (colour fading to alpha 0): smooth slants. p: TL, TR, BR, BL. */
void ovl_quad_soft(const float p[8], unsigned color) {
    ovl_quad(p, color);
    unsigned clear = color & 0x00FFFFFFu;
    for (int i = 0; i < 4; i++) {
        float x0 = p[i * 2], y0 = p[i * 2 + 1], x1 = p[(i + 1) % 4 * 2], y1 = p[(i + 1) % 4 * 2 + 1];
        float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-3f || fabsf(dx) < 1e-3f || fabsf(dy) < 1e-3f) continue;
        float nx = dy / len, ny = -dx / len; /* (outward for the clockwise order on screen) */
        OvlVertex *o = quads_more();
        if (o) corners(o, AT(x0, y0, color), AT(x1, y1, color), AT(x1 + nx, y1 + ny, clear), AT(x0 + nx, y0 + ny, clear));
    }
}

/* ---- letters: none yet ---- */
float ovl_text_flat(float x, float y, float size, unsigned color, const char *s) {
    static int said;
    (void)x; (void)color;
    if (*s && !said++) os_log("[set] a plain screen is up, and its words can't be drawn yet: \"%s\"\n", s);
    for (; *s; s++) if (*s == '\n') y += size;
    return y + size;
}
float ovl_text(float x, float y, float size, unsigned color, const char *s) { return ovl_text_flat(x, y, size, color, s); }

/* ---- the picture's parts ---- */
void ovl_image_quad(const unsigned char *rgba, unsigned w, unsigned h, unsigned version, const float from[8], const float to[8], unsigned color, int over) {
    if (!rgba || !w || !h || img.n == OVL_IMAGE_PARTS || !(color >> 24)) return;
    if (img.n && (rgba != img.p.rgba || version != img.p.version)) return;   /* (another picture: not this frame) */
    img.p = (OvlPicture){rgba, w, h, version};
    OvlVertex p[4];
    for (int i = 0; i < 4; i++) p[i] = (OvlVertex){to[2 * i], to[2 * i + 1], from[2 * i] / (float)w, from[2 * i + 1] / (float)h, color};
    corners(over ? &img.o[(img.n - img.under) * 6] : &img.v[img.under++ * 6], p[0], p[1], p[2], p[3]);
    img.n++;
}
void ovl_image_tint(const unsigned char *rgba, unsigned w, unsigned h, unsigned version, float sx, float sy, float sw, float sh, float x,
                    float y, float dw, float dh, unsigned color, int over) {
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    const float from[8] = {sx, sy, sx + sw, sy, sx + sw, sy + sh, sx, sy + sh}, to[8] = {x, y, x + dw, y, x + dw, y + dh, x, y + dh};
    ovl_image_quad(rgba, w, h, version, from, to, color, over);
}
void ovl_image(const unsigned char *rgba, unsigned w, unsigned h, unsigned version, float sx, float sy, float sw, float sh, float x, float y,
               float dw, float dh) {
    ovl_image_tint(rgba, w, h, version, sx, sy, sw, sh, x, y, dw, dh, 0xFFFFFFFFu, 0);
}
void ovl_image_warm(const unsigned char *rgba, unsigned w, unsigned h, unsigned version) { warm_want = (OvlPicture){rgba, w, h, version}; }
void ovl_image_changed(unsigned version, unsigned from, const OvlPart *part, int n) {
    img_change.version = version; img_change.from = from;
    img_change.n = n > OVL_IMAGE_CHANGES || n < 0 ? 0 : n;
    if (img_change.n) memcpy(img_change.part, part, (size_t)img_change.n * sizeof *part);
}
int ovl_changed(const OvlPicture *q, unsigned has, unsigned has_w, unsigned has_h, const OvlPart **part) {
    if (img_change.version != q->version || img_change.from != has || q->w != has_w || q->h != has_h) return 0;
    for (int i = 0; i < img_change.n; i++) {
        const OvlPart *p = &img_change.part[i];
        if (!p->w || !p->h || p->x >= q->w || p->y >= q->h || p->w > q->w - p->x || p->h > q->h - p->y) return 0;
    }
    *part = img_change.part;
    return img_change.n;
}

/* ---- SSBU_SET_PAGE_TEST=1: a fixed page with no set, no lobby and nothing of the game's, to see that the renderer has it right.
 * What is to be seen: a dark ground with the game's picture through it; two slanted fields, red and blue, with smooth edges; a row of
 * eight greys from black to white; a chequered picture, over it the same half as bright; and at the right edge a bar that grows for
 * two seconds and starts again (only its part of the picture is sent, each frame) ---- */
static int page_test(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_SET_PAGE_TEST"); on = e && !strcmp(e, "1"); }
    return on;
}
enum { TEST_W = 320, TEST_H = 256, TEST_BAR = 32 };   /* the bar: the right TEST_BAR columns */
static void test_draw(float w, float h) {
    static unsigned char *px;
    static unsigned at, version = 0x7E570000u;
    float s = h / 1080;
    if (!px) {
        if (!(px = malloc(TEST_W * TEST_H * 4))) return;
        for (int y = 0; y < TEST_H; y++)
            for (int x = 0; x < TEST_W; x++) {
                unsigned char *p = px + (y * TEST_W + x) * 4;
                int on = (x / 32 + y / 32) & 1;
                p[0] = on ? 255 : 128; p[1] = on ? 184 : 128; p[2] = on ? 11 : 128; p[3] = x < 8 ? 128 : 255;
            }
    }
    unsigned row = at++ % 120 * TEST_H / 120, end = row + 3 < TEST_H ? row + 3 : TEST_H;
    OvlPart part = {TEST_W - TEST_BAR, row ? row : 0, TEST_BAR, row ? end - row : TEST_H};
    for (unsigned y = part.y; y < part.y + part.h; y++)
        for (int x = TEST_W - TEST_BAR; x < TEST_W; x++) {
            unsigned char *p = px + (y * TEST_W + (unsigned)x) * 4, v = y < end ? 255 : 0;
            p[0] = 0; p[1] = v; p[2] = 0; p[3] = 255;
        }
    version++;
    ovl_image_changed(version, version - 1, &part, 1);
    ovl_rect(0, 0, w, h, OVL_RGBA(13, 13, 13, 170));
    ovl_quad_soft((const float[8]){300 * s, 120 * s, 860 * s, 120 * s, 790 * s, 480 * s, 230 * s, 480 * s}, OVL_RGBA(255, 46, 46, 255));
    ovl_quad_soft((const float[8]){900 * s, 120 * s, 1460 * s, 120 * s, 1390 * s, 480 * s, 830 * s, 480 * s}, OVL_RGBA(46, 90, 255, 255));
    for (int i = 0; i < 8; i++) { unsigned v = (unsigned)i * 255 / 7; ovl_rect((200 + 150 * (float)i) * s, 540 * s, 150 * s, 120 * s, OVL_RGBA(v, v, v, 255)); }
    ovl_image_tint(px, TEST_W, TEST_H, version, 0, 0, TEST_W, TEST_H, 200 * s, 720 * s, TEST_W * s, TEST_H * s, 0xFFFFFFFFu, 1);
    ovl_image_tint(px, TEST_W, TEST_H, version, 0, 0, TEST_W, TEST_H, 600 * s, 720 * s, TEST_W * s, TEST_H * s, OVL_RGBA(128, 128, 128, 255), 1);
    ovl_image_tint(px, TEST_W, TEST_H, version, TEST_W - TEST_BAR, 0, TEST_BAR, TEST_H, 1700 * s, 120 * s, 64 * s, 860 * s, 0xFFFFFFFFu, 1);
}

/* ---- a frame ---- */
int ovl_on(void) { return page_test() || ranked_sets_on(); }
int ovl_frame(float w, float h, OvlFrame *f) {
    quads.n = img.n = img.under = 0;
    img_change.n = 0; img_change.version = img_change.from = 0;
    warm_want.rgba = img.p.rgba = NULL;
    if (page_test()) test_draw(w, h);
    else if (ranked_sets_on()) {
        set_screen_frame(0);   /* (the pad: set_screen_pad) */
        if (set_screen_up()) set_screen_draw(w, h);
        else if (set_line_shown() || set_stars_shown()) set_line_draw(w, h);
    }
    int full = page_test() || (ranked_sets_on() && (set_screen_up() || set_board_up() || set_versus_up() || set_between_shown(NULL) || set_cover_on() || set_ranking_up() == 2 || set_guide_up() == 2));
    page_up = full && (quads.n || img.n);
    *f = (OvlFrame){img.v, quads.v, img.o, img.under * 6, quads.n, (img.n - img.under) * 6, img.p, warm_want};
    return quads.n || img.n || warm_want.rgba;
}
int ovl_page_up(void) { return page_up; }
