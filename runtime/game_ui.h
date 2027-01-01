/* The game's own menus, drawn from the player's own files (included by gpu_set_pictures.c): a layout archive's panes (.bflyt),
 * poses (.bflan) and pictures (.bntx), and the font of the game's menus, read out of data.arc while the game runs, and drawn into
 * a picture. Of the format as much as the two select screens need: pictures, windows, texts and parts; up to three pictures a
 * material, their transforms, and the two blendings. Colours are the layouts': linear, and blended so. Nothing of the
 * game is in here or kept on the disk. */

/* ---- colours: linear, 16 bits each ---- */
static u16 gui_linear[256];
static u8 gui_shown[4096];
static void gui_tables(void) {
    if (gui_linear[255]) return;
    for (int i = 0; i < 4096; i++) {
        float v = (float)i / 4095;
        gui_shown[i] = (u8)((v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - 0.055f) * 255 + 0.5f);
    }
    for (int i = 0; i < 256; i++) {
        float v = (float)i / 255;
        gui_linear[i] = (u16)((v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f)) * 65535 + 0.5f);
    }
}

/* ---- pictures ---- */
typedef struct { int w, h; u16 *px; } GuiTex;   /* linear RGBA, straight alpha */
static u32 gui_u16(const u8 *p) { return (u32)(p[0] | p[1] << 8); }
static float gui_float(const u8 *p) { float v; memcpy(&v, p, 4); return v; }

/* Picture `name` of a .bntx (NULL: its first). */
static int gui_picture(const u8 *b, u64 n, const char *name, GuiTex *out) {
    if (!b || n < 0x100 || memcmp(b, "BNTX", 4) || memcmp(b + 0x20, "NX  ", 4)) return 0;
    u64 table = arc_u64(b + 0x28);
    for (u32 i = 0, k = arc_u32(b + 0x24); i < k; i++) {
        if (table > n || table + 8 * (u64)i + 8 > n) return 0;
        u64 at = arc_u64(b + table + 8 * (u64)i);
        if (at > n || n - at < 0x80 || memcmp(b + at, "BRTI", 4)) return 0;
        u64 na = arc_u64(b + at + 0x60);
        if (na > n - 2 || gui_u16(b + na) > n - 2 - na) return 0;
        if (name && (gui_u16(b + na) != strlen(name) || memcmp(b + na + 2, name, strlen(name)))) continue;
        u32 form = arc_u32(b + at + 0x1C), block = arc_u32(b + at + 0x34) & 7;
        int w = (int)arc_u32(b + at + 0x24), h = (int)arc_u32(b + at + 0x28), wide = form >> 8 == 0x1D ? 8 : 16;
        static const struct { u8 kind; int nvn; } KIND[] = {{0x1C, 0x44}, {0x1D, 0x49}, {0x1E, 0x4B}, {0x20, 0x4D}};   /* (BC3, 4, 5, 7) */
        int nvn = 0;
        for (int j = 0; j < 4; j++) if (KIND[j].kind == form >> 8) nvn = KIND[j].nvn;
        u64 data = arc_u64(b + at + 0x70);
        if (!nvn || w < 1 || h < 1 || w > 4096 || h > 4096 || block > 5 || data > n - 8) return 0;
        data = arc_u64(b + data);
        int across = (w + 3) / 4 * wide, down = (h + 3) / 4;
        size_t dots = (size_t)w * (size_t)h;
        if (data > n || n - data < tex_bl_size(across, down, 1, (int)block, 0)) return 0;
        u8 *blocks = malloc((size_t)across * (size_t)down), *px = malloc(dots * 4);
        u16 *to = malloc(dots * 8);
        int ok = blocks && px && to;
        if (ok) {
            tex_bl_to_linear(blocks, b + data, across, down, 1, (int)block, 0);
            ok = !tex_decode_rgba8(nvn, blocks, w, h, px);
        }
        const u8 *from = b + at + 0x58;   /* (which channel each is: none, all, red, green, blue, alpha) */
        int curved = (form & 0xFF) == 6;
        for (size_t p = 0; ok && p < dots; p++)
            for (int c = 0; c < 4; c++) {
                int f = from[c], v = f == 0 ? 0 : f == 1 ? 255 : px[p * 4 + (size_t)(f - 2 & 3)];
                to[p * 4 + (size_t)c] = curved && c < 3 ? gui_linear[v] : (u16)(v * 257);
            }
        free(blocks); free(px);
        if (!ok) { free(to); return 0; }
        *out = (GuiTex){w, h, to};
        return 1;
    }
    return 0;
}

/* ---- a layout archive ---- */
typedef struct { char name[64]; GuiTex t; int tried; } GuiNamed;   /* (the game's names go up to 50) */
typedef struct { u8 *b; u64 n; GuiNamed tex[96]; int texes; } GuiArc;

static const u8 *gui_file(const GuiArc *a, const char *name, u64 *size) {   /* (SARC) */
    const u8 *b = a->b;
    if (!b || a->n < 0x20 || memcmp(b, "SARC", 4)) return NULL;
    u64 at = gui_u16(b + 4), files = arc_u32(b + 12), nodes;
    if (at + 12 > a->n || memcmp(b + at, "SFAT", 4)) return NULL;
    nodes = gui_u16(b + at + 6);
    u64 names = at + 12 + 16 * nodes + 8;
    if (names > a->n) return NULL;
    for (u64 i = 0; i < nodes; i++) {
        const u8 *e = b + at + 12 + 16 * i;
        u64 no = names + (u64)(arc_u32(e + 4) & 0xFFFFFF) * 4, from = files + arc_u32(e + 8), end = files + arc_u32(e + 12);
        size_t len = strlen(name) + 1;
        if (no > a->n || a->n - no < len || memcmp(b + no, name, len)) continue;
        if (from > end || end > a->n) return NULL;
        *size = end - from;
        return b + from;
    }
    return NULL;
}
static const GuiTex *gui_tex(GuiArc *a, const char *name) {
    for (int i = 0; i < a->texes; i++) if (!strcmp(a->tex[i].name, name)) return a->tex[i].t.px ? &a->tex[i].t : NULL;
    if (a->texes == (int)(sizeof a->tex / sizeof *a->tex) || strlen(name) >= sizeof a->tex[0].name) {   /* (a name cut short would never be found again) */
        static int said;
        if (!said++) os_log("[set] no room for the menus' picture %s: %d are kept\n", name, a->texes);
        return NULL;
    }
    GuiNamed *t = &a->tex[a->texes++];
    snprintf(t->name, sizeof t->name, "%s", name);
    u64 n = 0;
    const u8 *b = gui_file(a, "timg/__Combined.bntx", &n);
    return gui_picture(b, n, name, &t->t) ? &t->t : NULL;
}

/* ---- a layout ---- */
typedef struct {
    char name[29];
    u32 flags;
    float black[4], white[4];         /* 0..1 */
    int texes, pairs, add, srts;
    const GuiTex *tex[3];
    u8 wrap[3][2], cast[3];           /* cast: laid on the pane in its own size, from its middle, not by the pane's corners */
    float srt[3][5];                  /* moved, turned (degrees), scaled */
    u8 pair[3][2];                    /* how picture 2, 3 comes to those before: colour, alpha */
} GuiMat;
typedef struct {
    char name[25], kind;              /* kind: the first letter of pan1, pic1, wnd1, txt1, prt1, bnd1 */
    int shown, origin, parent, mat, uvs, frames, across, still;
    float t[3], turn, s[2], w, h, alpha, corner[4][4], uv[3][8], edge[4];
    int frame[4];
} GuiPane;
typedef struct { GuiArc *arc; int panes, mats; GuiPane *pane; GuiMat *mat; } GuiLay;

static void gui_free(GuiLay *l) { free(l->pane); free(l->mat); memset(l, 0, sizeof *l); }
static void gui_name(char *to, const u8 *from, size_t n) { memcpy(to, from, n); to[n] = 0; }

static int gui_mats(GuiLay *l, const u8 *s, u32 size, const u8 *names, u32 names_size) {
    u32 n = arc_u32(s + 8);
    if (n > 200 || 12 + 4 * n > size) return 0;
    l->mat = calloc(n + 1, sizeof *l->mat);
    if (!l->mat) return 0;
    l->mats = (int)n;
    for (u32 i = 0; i < n; i++) {
        GuiMat *m = &l->mat[i];
        u32 o = arc_u32(s + 12 + 4 * i);
        if (o > size || size - o < 44) return 0;
        gui_name(m->name, s + o, 28);
        m->flags = arc_u32(s + o + 28);
        for (int c = 0; c < 4; c++) { m->black[c] = (float)s[o + 36 + (u32)c] / 255; m->white[c] = (float)s[o + 40 + (u32)c] / 255; }
        m->texes = m->flags & 3; m->srts = m->flags >> 2 & 3; m->pairs = m->flags >> 6 & 7;
        u32 q = o + 44, end = q + 4 * (u32)m->texes + 20 * (u32)m->srts + 16 * (m->flags >> 4 & 3) + 4 * (u32)m->pairs + (m->flags >> 9 & 1 ? 8 : 0) + 4;
        if (end > size + 4) return 0;
        for (int t = 0; t < m->texes; t++, q += 4) {
            u32 k = gui_u16(s + q), at = names && k < arc_u32(names + 8) ? 12 + arc_u32(names + 12 + 4 * k) : 0;
            m->wrap[t][0] = s[q + 2] & 3; m->wrap[t][1] = s[q + 3] & 3;
            if (at && at < names_size && memchr(names + at, 0, names_size - at)) m->tex[t] = gui_tex(l->arc, (const char *)names + at);
        }
        for (int t = 0; t < 3; t++) m->srt[t][3] = m->srt[t][4] = 1;
        for (int t = 0; t < m->srts; t++) for (int j = 0; j < 5; j++, q += 4) m->srt[t][j] = gui_float(s + q);
        for (u32 t = 0; t < (m->flags >> 4 & 3); t++, q += 16) if (t < 3) m->cast[t] = s[q + 1] >= 3;
        for (int t = 0; t < m->pairs; t++, q += 4) if (t < 3) { m->pair[t][0] = s[q]; m->pair[t][1] = s[q + 1]; }
        if (m->flags >> 9 & 1) q += 8;
        if (m->flags >> 10 & 1 && q + 4 <= size) m->add = s[q] == 1 && s[q + 1] == 4 && s[q + 2] == 1;   /* (source alpha, and one) */
    }
    return 1;
}
static int gui_open(GuiLay *l, GuiArc *a, const char *name) {   /* 1: read */
    char path[80];
    u64 n = 0;
    memset(l, 0, sizeof *l);
    l->arc = a;
    snprintf(path, sizeof path, "blyt/%s.bflyt", name);
    const u8 *b = gui_file(a, path, &n), *names = NULL;
    if (!b || n < 0x14 || memcmp(b, "FLYT", 4)) return 0;
    u64 o = gui_u16(b + 6);
    int count = (int)gui_u16(b + 0x10), up = -1, last = -1, deep = 0, above[40];
    u32 names_size = 0;
    l->pane = calloc((size_t)count, sizeof *l->pane);
    for (int i = 0; l->pane && i < count; i++) {
        if (o + 8 > n) goto bad;
        const u8 *s = b + o;
        u32 size = arc_u32(s + 4);
        if (size < 8 || size > n - o) goto bad;
        o += size;
        if (!memcmp(s, "txl1", 4)) { names = s; names_size = size; }
        else if (!memcmp(s, "mat1", 4)) { if (!gui_mats(l, s, size, names, names_size)) goto bad; }
        else if (!memcmp(s, "pas1", 4)) { if (deep == 40) goto bad; above[deep++] = up; up = last; }
        else if (!memcmp(s, "pae1", 4)) { if (!deep) goto bad; last = up; up = above[--deep]; }
        else if (s[3] == '1' && size >= 84 && (!memcmp(s, "pan", 3) || !memcmp(s, "pic", 3) || !memcmp(s, "wnd", 3) || !memcmp(s, "txt", 3)
                                              || !memcmp(s, "prt", 3) || !memcmp(s, "bnd", 3))) {
            GuiPane *p = &l->pane[l->panes];
            p->kind = !memcmp(s, "pic", 3) ? 'i' : (char)s[0];
            p->shown = s[8] & 1; p->origin = s[9]; p->alpha = (float)s[10] / 255;
            gui_name(p->name, s + 12, 24);
            for (int j = 0; j < 3; j++) p->t[j] = gui_float(s + 44 + 4 * j);
            p->turn = gui_float(s + 64);
            p->s[0] = gui_float(s + 68); p->s[1] = gui_float(s + 72); p->w = gui_float(s + 76); p->h = gui_float(s + 80);
            p->parent = up; p->mat = -1;
            u32 c = 84;   /* (where its colours, material and places in its pictures are) */
            if (p->kind == 'w') {
                if (size < 112) goto bad;
                for (int j = 0; j < 4; j++) p->edge[j] = (float)gui_u16(s + 92 + 2 * j);
                p->frames = s[100]; p->across = (s[101] >> 2 & 3) == 2; p->still = s[101] >> 4 & 1;
                c = arc_u32(s + 104);
                u32 list = arc_u32(s + 108);
                if (p->frames > 4 || list > size || size - list < 4 * (u32)p->frames) goto bad;
                for (int j = 0; j < p->frames; j++) {
                    u32 f = arc_u32(s + list + 4 * (u32)j);
                    if (f > size - 4) goto bad;
                    p->frame[j] = (int)gui_u16(s + f);
                }
            }
            if (p->kind == 'w' || p->kind == 'i') {
                if (c > size || size - c < 20) goto bad;
                for (u32 j = 0; j < 16; j++) p->corner[j / 4][j % 4] = (float)s[c + j] / 255;
                p->mat = (int)gui_u16(s + c + 16);
                p->uvs = s[c + 18];
                if (p->uvs > 3 || size - c < 20 + 32 * (u32)p->uvs || p->mat >= l->mats) goto bad;
                for (int j = 0; j < 8 * p->uvs; j++) p->uv[j / 8][j % 8] = gui_float(s + c + 20 + 4 * j);
            }
            last = l->panes++;
        }
    }
    if (l->pane && l->panes) return 1;
bad:
    gui_free(l);
    return 0;
}
static GuiPane *gui_pane(GuiLay *l, const char *name) {
    static GuiPane none;
    for (int i = 0; i < l->panes; i++) if (!strcmp(l->pane[i].name, name)) return &l->pane[i];
    memset(&none, 0, sizeof none);
    return &none;
}
static GuiMat *gui_mat(GuiLay *l, const char *name) {
    static GuiMat none;
    for (int i = 0; i < l->mats; i++) if (!strcmp(l->mat[i].name, name)) return &l->mat[i];
    memset(&none, 0, sizeof none);
    return &none;
}

/* The layout as animation `name` has it at `frame`. */
static void gui_pose(GuiLay *l, const char *name, float frame) {
    char path[100];
    u64 n = 0;
    snprintf(path, sizeof path, "anim/%s.bflan", name);
    const u8 *b = gui_file(l->arc, path, &n);
    if (!b || n < 0x14 || memcmp(b, "FLAN", 4)) return;
    u64 o = gui_u16(b + 6);
    #define IN(at, size) ((u64)(at) <= n && n - (u64)(at) >= (u64)(size))
    for (u32 i = 0, k = gui_u16(b + 0x10); i < k && IN(o, 24); i++, o += arc_u32(b + o + 4)) {
        if (memcmp(b + o, "pai1", 4)) continue;
        u32 texes = gui_u16(b + o + 12), entries = gui_u16(b + o + 14);
        u64 list = o + arc_u32(b + o + 16);
        if (!IN(list, 4 * entries)) return;
        for (u32 e = 0; e < entries; e++) {
            u64 at = o + arc_u32(b + list + 4 * e);
            if (!IN(at, 32)) return;
            char who[29];
            gui_name(who, b + at, 28);
            GuiPane *p = b[at + 29] ? NULL : gui_pane(l, who);
            GuiMat *m = b[at + 29] ? gui_mat(l, who) : NULL;
            for (u32 t = 0; t < b[at + 28]; t++) {
                if (!IN(at + 32 + 4 * t, 4)) return;
                u64 tag = at + arc_u32(b + at + 32 + 4 * t);
                if (!IN(tag, 8) || !IN(tag + 8, 4 * b[tag + 4])) return;
                for (u32 c = 0; c < b[tag + 4]; c++) {
                    u64 cu = tag + arc_u32(b + tag + 8 + 4 * c);
                    if (!IN(cu, 12)) return;
                    int which = b[cu], target = b[cu + 1], soft = b[cu + 2] == 2;
                    u32 keys = gui_u16(b + cu + 4), size = soft ? 12 : 8;
                    u64 key = cu + arc_u32(b + cu + 8);
                    if (!keys || !IN(key, keys * size)) return;
                    u32 j = 0;
                    while (j + 1 < keys && gui_float(b + key + (j + 1) * size) <= frame) j++;
                    const u8 *x = b + key + j * size, *y = j + 1 < keys && frame > gui_float(x) ? x + size : NULL;
                    float v = soft ? gui_float(x + 4) : (float)gui_u16(x + 4);
                    if (soft && y) {   /* (Hermite's curve, by both keys' slopes) */
                        float d = gui_float(y) - gui_float(x), u = d > 0 ? (frame - gui_float(x)) / d : 1, r = u - 1;
                        v = v + (v - gui_float(y + 4)) * (2 * u - 3) * u * u + d * u * r * (r * gui_float(x + 8) + u * gui_float(y + 8));
                    }
                    if (p && !memcmp(b + tag, "FLPA", 4)) {
                        float *to[] = {&p->t[0], &p->t[1], &p->t[2], NULL, NULL, &p->turn, &p->s[0], &p->s[1], &p->w, &p->h};
                        if (target < 10 && to[target]) *to[target] = v;
                    } else if (p && !memcmp(b + tag, "FLVI", 4)) p->shown = v != 0;
                    else if (p && !memcmp(b + tag, "FLVC", 4)) {
                        if (target == 16) p->alpha = v / 255;
                        else if (target < 16) p->corner[target / 4][target % 4] = v / 255;
                    } else if (m && !memcmp(b + tag, "FLMC", 4)) {
                        if (target < 8) (target < 4 ? m->black : m->white)[target & 3] = v / 255;
                    } else if (m && !memcmp(b + tag, "FLTS", 4)) { if (which < 3 && target < 5) m->srt[which][target] = v; }
                    else if (m && !memcmp(b + tag, "FLTP", 4) && which < 3 && (u32)v < texes && IN(o + 20 + 4 * (u64)v, 4)) {
                        u64 na = o + 20 + arc_u32(b + o + 20 + 4 * (u64)v);
                        if (na < n && memchr(b + na, 0, n - na)) { const GuiTex *g = gui_tex(l->arc, (const char *)b + na); if (g) m->tex[which] = g; }
                    }
                }
            }
        }
    }
    #undef IN
}

/* ---- drawing ---- */
typedef struct { u16 *px; int w, h; } GuiCanvas;            /* linear RGBA, straight alpha */
typedef struct { float a, b, c, d, x, y; } GuiAt;           /* a pane's place: x' = a x + c y + x, y' = b x + d y + y (y down in the picture) */
static struct { const GuiTex *t; GuiAt in; float w, h; } gui_mask;   /* (t: what is drawn is cut out by it) */

static GuiAt gui_in(GuiAt m, float x, float y, float turn, float sx, float sy) {   /* a place within m */
    float r = turn * 0.01745329252f, c = cosf(r), s = sinf(r);
    float a = c * sx, b = s * sx, e = -s * sy, d = c * sy;
    return (GuiAt){m.a * a + m.c * b, m.b * a + m.d * b, m.a * e + m.c * d, m.b * e + m.d * d, m.a * x + m.c * y + m.x, m.b * x + m.d * y + m.y};
}
static GuiAt gui_back(GuiAt m) {
    float k = m.a * m.d - m.b * m.c;
    k = fabsf(k) < 1e-9f ? 0 : 1 / k;
    GuiAt r = {m.d * k, -m.b * k, -m.c * k, m.a * k, 0, 0};
    r.x = -(r.a * m.x + r.c * m.y); r.y = -(r.b * m.x + r.d * m.y);
    return r;
}
static int gui_wrap(int v, int n, int how) {
    if (how == 1) { v %= n; return v < 0 ? v + n : v; }
    if (how == 2) { v %= 2 * n; if (v < 0) v += 2 * n; return v < n ? v : 2 * n - 1 - v; }
    return v < 0 ? 0 : v >= n ? n - 1 : v;
}
static void gui_dot(const GuiTex *t, float u, float v, const u8 *wrap, float *out) {   /* between its four pixels there; out 0..1 */
    float x = u * (float)t->w - 0.5f, y = v * (float)t->h - 0.5f, fx = floorf(x), fy = floorf(y), ax = x - fx, ay = y - fy;
    if (!(fabsf(x) < 1e6f && fabsf(y) < 1e6f)) { out[0] = out[1] = out[2] = out[3] = 0; return; }
    int x0 = gui_wrap((int)fx, t->w, wrap[0]), x1 = gui_wrap((int)fx + 1, t->w, wrap[0]);
    int y0 = gui_wrap((int)fy, t->h, wrap[1]), y1 = gui_wrap((int)fy + 1, t->h, wrap[1]);
    const u16 *a = t->px + ((size_t)y0 * (size_t)t->w + (size_t)x0) * 4, *b = t->px + ((size_t)y0 * (size_t)t->w + (size_t)x1) * 4;
    const u16 *c = t->px + ((size_t)y1 * (size_t)t->w + (size_t)x0) * 4, *d = t->px + ((size_t)y1 * (size_t)t->w + (size_t)x1) * 4;
    float ka = (1 - ax) * (1 - ay) / 65535, kb = ax * (1 - ay) / 65535, kc = (1 - ax) * ay / 65535, kd = ax * ay / 65535;
    for (int i = 0; i < 4; i++) out[i] = (float)a[i] * ka + (float)b[i] * kb + (float)c[i] * kc + (float)d[i] * kd;
}
static void gui_put(u16 *to, const float *c, float a, int add) {
    if (a <= 0) return;
    if (a > 1) a = 1;
    float was = (float)to[3] / 65535;
    if (add) {
        for (int i = 0; i < 3; i++) { float v = (float)to[i] + c[i] * a * 65535; to[i] = (u16)(v > 65535 ? 65535 : v < 0 ? 0 : v); }
        float o = was + a * (1 - was);
        to[3] = (u16)(o * 65535);
        return;
    }
    float o = a + was * (1 - a), k = a / o;
    for (int i = 0; i < 3; i++) { float v = (float)to[i] + (c[i] * 65535 - (float)to[i]) * k; to[i] = (u16)(v > 65535 ? 65535 : v < 0 ? 0 : v); }
    to[3] = (u16)(o * 65535);
}

#define GUI_CORNERS (1u << 30)   /* (ours, in a material's flags: a window whose four corners have pictures of their own) */
#define GUI_HELD (1u << 29)      /* (ours too: a cast picture's middle is where the pane is held, not the pane's middle) */
/* A pane's rectangle (y up, from its middle) in material m; how: 0 its places in the pictures by uv, else a window's edge: the
 * first picture from the corners in, corner by corner (frames 4: its own material each), across: from the two sides alone. */
typedef struct { const GuiMat *m[4]; const float (*uv)[8]; int uvs, frame, across; float corner[4][4], box[4]; } GuiSkin;   /* box: the whole pane */
static void gui_quad(const GuiCanvas *k, GuiAt at, float x0, float y0, float x1, float y1, const GuiSkin *s, float alpha) {
    if (alpha <= 0.002f || x1 <= x0 || y1 <= y0) return;
    float px[4] = {x0, x1, x0, x1}, py[4] = {y0, y0, y1, y1}, l = 1e9f, r = -1e9f, t = 1e9f, b = -1e9f;
    for (int i = 0; i < 4; i++) {
        float x = at.a * px[i] + at.c * py[i] + at.x, y = at.b * px[i] + at.d * py[i] + at.y;
        if (x < l) l = x;
        if (x > r) r = x;
        if (y < t) t = y;
        if (y > b) b = y;
    }
    if (r < 0 || b < 0 || l > (float)k->w || t > (float)k->h) return;
    int ix0 = l < 0 ? 0 : (int)l, iy0 = t < 0 ? 0 : (int)t, ix1 = r > (float)k->w ? k->w : (int)ceilf(r), iy1 = b > (float)k->h ? k->h : (int)ceilf(b);
    GuiAt in = gui_back(at);
    float sx = sqrtf(at.a * at.a + at.b * at.b), sy = sqrtf(at.c * at.c + at.d * at.d), w = x1 - x0, h = y1 - y0;
    float turn[3][6];
    const GuiMat *m0 = s->m[0];
    for (int i = 0; i < 3; i++) {
        const float *q = m0->srt[i];
        float a = q[2] * 0.01745329252f, c = cosf(a), n = sinf(a), v[4] = {c * q[3], -n * q[4], n * q[3], c * q[4]};
        turn[i][0] = v[0]; turn[i][1] = v[1]; turn[i][2] = 0.5f + q[0] - 0.5f * (v[0] + v[1]);
        turn[i][3] = v[2]; turn[i][4] = v[3]; turn[i][5] = 0.5f + q[1] - 0.5f * (v[2] + v[3]);
    }
    int plain = 1;
    for (int i = 1; i < 16; i++) plain &= s->corner[i / 4][i % 4] == s->corner[0][i % 4];
    static const u8 HELD[2] = {0, 0};
    for (int y = iy0; y < iy1; y++) {
        u16 *to = k->px + ((size_t)y * (size_t)k->w + (size_t)ix0) * 4;
        for (int x = ix0; x < ix1; x++, to += 4) {
            float cx = (float)x + 0.5f, cy = (float)y + 0.5f, lx = in.a * cx + in.c * cy + in.x, ly = in.b * cx + in.d * cy + in.y;
            float dx = (lx - x0 < x1 - lx ? lx - x0 : x1 - lx) * sx + 0.5f, dy = (ly - y0 < y1 - ly ? ly - y0 : y1 - ly) * sy + 0.5f;
            if (dx <= 0 || dy <= 0) continue;
            float in_it = (dx < 1 ? dx : 1) * (dy < 1 ? dy : 1), u = (lx - x0) / w, v = (y1 - ly) / h, c[4] = {1, 1, 1, 1};
const GuiMat *m = m0, *ink = m0;   /* (ink: whose colours) */
            if (s->frame) {
                const float *q = s->box;
                int right = lx > (q[0] + q[2]) / 2, low = ly < (q[1] + q[3]) / 2;
                m = s->m[s->frame == 4 ? right + 2 * low : 0];
                if (!(m->flags >> 11 & 1)) ink = m;   /* (a picture alone: in the first corner's) */
                const GuiTex *g = m->tex[0];
                if (g) {
                    float ex = right ? q[2] - lx : lx - q[0], ey = low ? ly - q[1] : q[3] - ly, fu = ex / (float)g->w, fv = s->across ? v : ey / (float)g->h;
                    if (s->frame == 4 && m->flags & GUI_CORNERS) {   /* (each corner's own picture, as it is seen there) */
                        if (right) fu = 1 - (fu > 1 ? 1 : fu);
                        if (low) fv = 1 - (fv > 1 ? 1 : fv);
                    } else if (s->frame == 4 && (right != low)) fu = 1 - (fu > 1 ? 1 : fu);   /* (the right one's own picture, and it turned) */
                    gui_dot(g, fu > 1 ? 1 : fu, fv > 1 ? 1 : fv, HELD, c);
                }
            } else for (int i = 0; i < m->texes; i++) {
                float pu = u, pv = v, d[4];
                if (!m->tex[i]) continue;
                if (i < s->uvs) {
                    const float *q = s->uv[i];
                    pu = (q[0] + (q[2] - q[0]) * u) * (1 - v) + (q[4] + (q[6] - q[4]) * u) * v;
                    pv = (q[1] + (q[3] - q[1]) * u) * (1 - v) + (q[5] + (q[7] - q[5]) * u) * v;
                }
                if (m->cast[i]) {
                    int held = (m->flags & GUI_HELD) != 0;
                    pu = (held ? lx : lx - (s->box[0] + s->box[2]) / 2) / (float)m->tex[i]->w + 0.5f;
                    pv = 0.5f - (held ? ly : ly - (s->box[1] + s->box[3]) / 2) / (float)m->tex[i]->h;
                }
                gui_dot(m->tex[i], turn[i][0] * pu + turn[i][1] * pv + turn[i][2], turn[i][3] * pu + turn[i][4] * pv + turn[i][5], m->wrap[i], d);
                if (!i) { memcpy(c, d, sizeof c); continue; }
                int how = i <= m->pairs ? m->pair[i - 1][0] : 1, how_a = i <= m->pairs ? m->pair[i - 1][1] : 1;
                for (int j = 0; j < 3; j++) c[j] = how == 0 ? d[j] : how == 2 ? c[j] + d[j] : c[j] * d[j];
                c[3] = how_a == 0 ? d[3] : how_a == 2 ? c[3] + d[3] : c[3] * d[3];
            }
            for (int i = 0; i < 4; i++) {
                float e = plain ? s->corner[0][i] : (s->corner[0][i] * (1 - u) + s->corner[1][i] * u) * (1 - v) + (s->corner[2][i] * (1 - u) + s->corner[3][i] * u) * v;
                float o = c[i] > 1 ? 1 : c[i];
                c[i] = (ink->black[i] + (ink->white[i] - ink->black[i]) * o) * e;
            }
            if (gui_mask.t) {
                float gx = gui_mask.in.a * cx + gui_mask.in.c * cy + gui_mask.in.x, gy = gui_mask.in.b * cx + gui_mask.in.d * cy + gui_mask.in.y, g[4];
                float gu = gx / gui_mask.w + 0.5f, gv = 0.5f - gy / gui_mask.h;
                if (gu < 0 || gu > 1 || gv < 0 || gv > 1) continue;
                gui_dot(gui_mask.t, gu, gv, HELD, g);
                in_it *= g[3];
            }
            gui_put(to, c, c[3] * alpha * in_it, m->add);
        }
    }
}

static void gui_box(const GuiPane *p, float *x0, float *y0, float *x1, float *y1) {   /* (its middle, side or corner at its place) */
    int x = p->origin & 3, y = p->origin >> 2 & 3;
    *x0 = x == 1 ? 0 : x == 2 ? -p->w : -p->w / 2; *x1 = *x0 + p->w;
    *y1 = y == 1 ? 0 : y == 2 ? p->h : p->h / 2; *y0 = *y1 - p->h;
}
/* Pane `root` of the layout and those in it, at `at`. Texts and parts are not drawn: those who draw have the words. */
static void gui_draw(const GuiCanvas *k, GuiLay *l, const char *root, GuiAt at, float alpha) {
    int first = root ? (int)(gui_pane(l, root) - l->pane) : 0;
    if (first < 0 || first >= l->panes || l->panes > 400) return;
    static GuiAt place[400];
    static float fade[400];
    int masked = -1;
    for (int i = first; i < l->panes; i++) {
        const GuiPane *p = &l->pane[i];
        if (i != first) {
            int up = p->parent;
            for (; up > first; up = l->pane[up].parent) {}
            if (up != first) break;   /* (past the last in it) */
            place[i] = place[p->parent]; fade[i] = fade[p->parent];
        } else { place[i] = at; fade[i] = alpha; }
        fade[i] *= p->shown ? p->alpha : 0;
        place[i] = gui_in(place[i], p->t[0], p->t[1], p->turn, p->s[0], p->s[1]);
        if (masked >= 0) {
            int up = p->parent;
            for (; up > masked; up = l->pane[up].parent) {}
            if (up != masked) { masked = -1; gui_mask.t = NULL; }
        }
        if (p->mat < 0 || fade[i] <= 0) continue;
        const GuiMat *m = &l->mat[p->mat];
        float x0, y0, x1, y1;
        gui_box(p, &x0, &y0, &x1, &y1);
        GuiSkin s = {.m = {m}, .uv = p->uv, .uvs = p->uvs, .box = {x0, y0, x1, y1}};
        memcpy(s.corner, p->corner, sizeof s.corner);
        if (p->kind == 'i') {
            if (m->flags >> 18 & 1 && m->tex[0]) {   /* (it cuts out what is in it) */
                gui_mask.t = m->tex[0]; gui_mask.in = gui_back(place[i]); gui_mask.w = p->w; gui_mask.h = p->h; masked = i;
                continue;
            }
            gui_quad(k, place[i], x0, y0, x1, y1, &s, fade[i]);
            continue;
        }
        const float *e = p->edge;
        if (!p->still && !p->across) gui_quad(k, place[i], x0 + e[0] - 0.5f, y0 + e[3] - 0.5f, x1 - e[1] + 0.5f, y1 - e[2] + 0.5f, &s, fade[i]);
        if (!p->frames || p->frame[0] >= l->mats) continue;
        for (int j = 0; j < 4; j++) s.m[j] = &l->mat[p->frame[j < p->frames ? j : 0] < l->mats ? p->frame[j < p->frames ? j : 0] : 0];
        s.frame = p->frames == 4 ? 4 : 1; s.across = p->across;
        if (p->still || p->across) gui_quad(k, place[i], x0, y0, x1, y1, &s, fade[i]);
        else {   /* (round its middle: the four sides) */
            const float side[4][4] = {{x0, y1 - e[2], x1, y1}, {x0, y0, x1, y0 + e[3]}, {x0, y0 + e[3], x0 + e[0], y1 - e[2]}, {x1 - e[1], y0 + e[3], x1, y1 - e[2]}};
            for (int j = 0; j < 4; j++) gui_quad(k, place[i], side[j][0], side[j][1], side[j][2], side[j][3], &s, fade[i]);
        }
    }
    gui_mask.t = NULL;
}
static GuiAt gui_where(GuiLay *l, const char *name, GuiAt at) {   /* where pane `name` is */
    int chain[24], n = 0, i = (int)(gui_pane(l, name) - l->pane);
    if (i < 0 || i >= l->panes) return at;
    for (; i >= 0 && n < 24; i = l->pane[i].parent) chain[n++] = i;
    while (n--) { const GuiPane *p = &l->pane[chain[n]]; at = gui_in(at, p->t[0], p->t[1], p->turn, p->s[0], p->s[1]); }
    return at;
}
/* A picture over a rectangle of the page (its middle x, y), cut to its shape, `zoom` closer. */
static void gui_fill(const GuiCanvas *k, const GuiTex *t, GuiAt at, float w, float h, float zoom, float lift, float shade, float alpha) {
    static const GuiMat WHITE = {.white = {1, 1, 1, 1}, .texes = 1, .srt = {{0, 0, 0, 1, 1}}};
    GuiMat m = WHITE;
    m.tex[0] = t;
    float a = w / h, b = (float)t->w / (float)t->h, u = (a < b ? a / b : 1) / zoom / 2, v = (a < b ? 1 : b / a) / zoom / 2;
    const float uv[1][8] = {{0.5f - u, 0.5f - v - lift, 0.5f + u, 0.5f - v - lift, 0.5f - u, 0.5f + v - lift, 0.5f + u, 0.5f + v - lift}};
    GuiSkin s = {.m = {&m}, .uv = uv, .uvs = 1};
    for (int i = 0; i < 16; i++) s.corner[i / 4][i % 4] = i % 4 == 3 ? 1 : shade;
    gui_quad(k, at, -w / 2, -h / 2, w / 2, h / 2, &s, alpha);
}
static void gui_flat(const GuiCanvas *k, GuiAt at, float x0, float y0, float x1, float y1, float r, float g, float b, float alpha) {   /* one colour, linear */
    const GuiMat m = {.white = {1, 1, 1, 1}};
    GuiSkin s = {.m = {&m}};
    for (int i = 0; i < 4; i++) { s.corner[i][0] = r; s.corner[i][1] = g; s.corner[i][2] = b; s.corner[i][3] = 1; }
    gui_quad(k, at, x0, y0, x1, y1, &s, alpha);
}

/* ---- letters: outlines of the game's own font (CFF, in data.arc), and of others for what it hasn't got ---- */
typedef struct { u32 at, count, off, data, end; } CffList;
typedef struct {
    u8 *d; size_t n;
    u32 head, hhea, hmtx, loca, glyf, cmap, kern;
    int upem, advances, long_loca, glyphs, wide; float cap;
    CffList letters, shared, privates; u32 chosen;   /* (CFF: its letters, their shared parts, the private ones' places, which of those a letter has) */
} Face;
static u32 fu8(const Face *f, size_t at) { return at < f->n ? f->d[at] : 0; }
static u32 fu16(const Face *f, size_t at) { return fu8(f, at) << 8 | fu8(f, at + 1); }
static int fs16(const Face *f, size_t at) { return (i16)(u16)fu16(f, at); }
static u32 fu32(const Face *f, size_t at) { return fu16(f, at) << 16 | fu16(f, at + 2); }

#define FACE_POINTS 3000
typedef struct { float x, y; int on; } GlyphPoint;
static GlyphPoint gp[FACE_POINTS];
static int gp_n, gp_end[400], gp_ends;

static void glyph_at(const Face *f, int g, u32 *at, u32 *size) {
    u32 a = f->long_loca ? fu32(f, f->loca + 4u * (u32)g) : 2 * fu16(f, f->loca + 2u * (u32)g);
    u32 b = f->long_loca ? fu32(f, f->loca + 4u * (u32)g + 4) : 2 * fu16(f, f->loca + 2u * (u32)g + 2);
    *at = f->glyf + a;
    *size = g >= 0 && g < f->glyphs && b > a ? b - a : 0;
}

static CffList cff_list(const Face *f, u32 at) {
    CffList l = {.at = at, .count = fu16(f, at), .off = fu8(f, at + 2)};
    if (!l.count || l.off < 1 || l.off > 4) { l.count = 0; l.end = at + 2; return l; }
    l.data = at + 3 + (l.count + 1) * l.off - 1;
    u32 last = 0;
    for (u32 i = 0; i < l.off; i++) last = last << 8 | fu8(f, at + 3 + l.count * l.off + i);
    l.end = l.data + last;
    return l;
}
static int cff_item(const Face *f, const CffList *l, u32 i, u32 *from, u32 *to) {
    if (i >= l->count) return 0;
    u32 a = 0, b = 0;
    for (u32 k = 0; k < l->off; k++) { a = a << 8 | fu8(f, l->at + 3 + i * l->off + k); b = b << 8 | fu8(f, l->at + 3 + (i + 1) * l->off + k); }
    *from = l->data + a; *to = l->data + b;
    return a <= b && *to <= f->n;
}
static u32 cff_value(const Face *f, u32 at, u32 to, int op, int which) {   /* a dictionary's whole number (op: 1200 + n for 12 n); 0: not in it */
    long v[48] = {0};
    int n = 0;
    while (at < to) {
        u32 b = fu8(f, at++);
        if (b <= 21) {
            int o = b == 12 ? 1200 + (int)fu8(f, at++) : (int)b;
            if (o == op) return which < n ? (u32)v[which] : 0;
            n = 0;
            continue;
        }
        long x = 0;
        if (b == 28) { x = fs16(f, at); at += 2; }
        else if (b == 29) { x = (long)(i32)fu32(f, at); at += 4; }
        else if (b == 30) { while (at < to && (fu8(f, at) & 15) != 15 && fu8(f, at) >> 4 != 15) at++; at++; }
        else if (b >= 32 && b <= 246) x = (long)b - 139;
        else if (b >= 247 && b <= 250) x = ((long)b - 247) * 256 + (long)fu8(f, at++) + 108;
        else if (b >= 251 && b <= 254) x = -((long)b - 251) * 256 - (long)fu8(f, at++) - 108;
        if (n < 48) v[n++] = x;
    }
    return 0;
}

typedef struct { const Face *f; CffList own; float st[64], x, y; int n, stems, wide, open, done, steps; } CffRun;
static void cff_dot(CffRun *r, float dx, float dy) {
    r->x += dx; r->y += dy;
    if (gp_n < FACE_POINTS) gp[gp_n++] = (GlyphPoint){r->x, r->y, 1};
}
static void cff_shut(CffRun *r) {
    if (r->open && gp_ends < (int)(sizeof gp_end / sizeof *gp_end) && gp_n > (gp_ends ? gp_end[gp_ends - 1] + 1 : 0)) gp_end[gp_ends++] = gp_n - 1;
    r->open = 0;
}
static void cff_move(CffRun *r, float dx, float dy) { cff_shut(r); r->open = 1; cff_dot(r, dx, dy); }
static void cff_curve(CffRun *r, float a, float b, float c, float d, float e, float g) {
    float x0 = r->x, y0 = r->y, x1 = x0 + a, y1 = y0 + b, x2 = x1 + c, y2 = y1 + d, x3 = x2 + e, y3 = y2 + g;
    for (int i = 1; i <= 8; i++) {
        float t = (float)i / 8, u = 1 - t, k0 = u * u * u, k1 = 3 * u * u * t, k2 = 3 * u * t * t, k3 = t * t * t;
        if (gp_n < FACE_POINTS) gp[gp_n++] = (GlyphPoint){k0 * x0 + k1 * x1 + k2 * x2 + k3 * x3, k0 * y0 + k1 * y1 + k2 * y2 + k3 * y3, 1};
    }
    r->x = x3; r->y = y3;
}
static void cff_run(CffRun *r, u32 at, u32 to, int depth) {   /* a letter's program (Type 2) */
    const Face *f = r->f;
    float *s = r->st;
    while (at < to && !r->done && r->steps++ < 20000) {
        u32 b = fu8(f, at++);
        if (b >= 32 || b == 28) {
            float v;
            if (b == 28) { v = (float)fs16(f, at); at += 2; }
            else if (b < 247) v = (float)b - 139;
            else if (b < 251) v = ((float)b - 247) * 256 + (float)fu8(f, at++) + 108;
            else if (b < 255) v = -((float)b - 251) * 256 - (float)fu8(f, at++) - 108;
            else { v = (float)(i32)fu32(f, at) / 65536; at += 4; }
            if (r->n < 64) s[r->n++] = v;
            continue;
        }
        int n = r->n, i = 0;
        #define WIDTH(want) if (!r->wide) { r->wide = 1; if (n > (want)) i = 1; }   /* (the first may have its width before it) */
        switch (b) {
        case 1: case 3: case 18: case 23: r->wide = 1; r->stems += n / 2; break;
        case 19: case 20: r->wide = 1; r->stems += n / 2; at += (u32)(r->stems + 7) / 8; break;
        case 21: WIDTH(2) if (n - i >= 2) cff_move(r, s[i], s[i + 1]); break;
        case 22: WIDTH(1) if (n - i >= 1) cff_move(r, s[i], 0); break;
        case 4: WIDTH(1) if (n - i >= 1) cff_move(r, 0, s[i]); break;
        case 5: for (; i + 2 <= n; i += 2) cff_dot(r, s[i], s[i + 1]); break;
        case 6: case 7: for (int across = b == 6; i < n; i++, across = !across) cff_dot(r, across ? s[i] : 0, across ? 0 : s[i]); break;
        case 8: for (; i + 6 <= n; i += 6) cff_curve(r, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]); break;
        case 24: for (; i + 8 <= n; i += 6) cff_curve(r, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
            if (i + 2 <= n) cff_dot(r, s[i], s[i + 1]);
            break;
        case 25: for (; i + 8 <= n; i += 2) cff_dot(r, s[i], s[i + 1]);
            if (i + 6 <= n) cff_curve(r, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
            break;
        case 26: { float d = n & 1 ? s[i++] : 0; for (; i + 4 <= n; i += 4, d = 0) cff_curve(r, d, s[i], s[i + 1], s[i + 2], 0, s[i + 3]); break; }
        case 27: { float d = n & 1 ? s[i++] : 0; for (; i + 4 <= n; i += 4, d = 0) cff_curve(r, s[i], d, s[i + 1], s[i + 2], s[i + 3], 0); break; }
        case 30: case 31:
            for (int across = b == 31; i + 4 <= n; i += 4, across = !across) {
                float last = n - i == 5 ? s[i + 4] : 0;
                if (across) cff_curve(r, s[i], 0, s[i + 1], s[i + 2], last, s[i + 3]);
                else cff_curve(r, 0, s[i], s[i + 1], s[i + 2], s[i + 3], last);
            }
            break;
        case 10: case 29: {
            const CffList *l = b == 10 ? &r->own : &f->shared;
            u32 from, end;
            if (!n || depth > 9) { r->done = 1; break; }
            int k = (int)s[--r->n] + (l->count < 1240 ? 107 : l->count < 33900 ? 1131 : 32768);
            if (k >= 0 && cff_item(f, l, (u32)k, &from, &end)) cff_run(r, from, end, depth + 1);
            continue;
        }
        case 11: return;
        case 14: r->done = 1; break;
        case 12: {
            u32 o = fu8(f, at++);
            if (o == 35 && n >= 12) { cff_curve(r, s[0], s[1], s[2], s[3], s[4], s[5]); cff_curve(r, s[6], s[7], s[8], s[9], s[10], s[11]); }
            else if (o == 34 && n >= 7) { cff_curve(r, s[0], 0, s[1], s[2], s[3], 0); cff_curve(r, s[4], 0, s[5], -s[2], s[6], 0); }
            else if (o == 36 && n >= 9) { cff_curve(r, s[0], s[1], s[2], s[3], s[4], 0); cff_curve(r, s[5], 0, s[6], s[7], s[8], -(s[1] + s[3] + s[7])); }
            else if (o == 37 && n >= 11) {
                float dx = s[0] + s[2] + s[4] + s[6] + s[8], dy = s[1] + s[3] + s[5] + s[7] + s[9];
                int across = fabsf(dx) > fabsf(dy);
                cff_curve(r, s[0], s[1], s[2], s[3], s[4], s[5]);
                cff_curve(r, s[6], s[7], s[8], s[9], across ? s[10] : -dx, across ? -dy : s[10]);
            }
            break;
        }
        default: break;
        }
        #undef WIDTH
        r->n = 0;
    }
}
static void cff_points(const Face *f, int g) {
    u32 from, to, own = 0, a, b, kind = fu8(f, f->chosen);
    CffRun r = {.f = f};
    if (g < 0 || !cff_item(f, &f->letters, (u32)g, &from, &to)) return;
    if (kind == 0) own = fu8(f, f->chosen + 1 + (u32)g);
    else if (kind == 3) for (u32 i = 0, k = fu16(f, f->chosen + 1); i < k; i++) if ((u32)g >= fu16(f, f->chosen + 3 + 3 * i)) own = fu8(f, f->chosen + 5 + 3 * i);
    if (cff_item(f, &f->privates, own, &a, &b)) {   /* (its own dictionary, then the parts named in it) */
        u32 size = cff_value(f, a, b, 18, 0), at = f->glyf + cff_value(f, a, b, 18, 1), subs = size ? cff_value(f, at, at + size, 19, 0) : 0;
        if (subs) r.own = cff_list(f, at + subs);
    }
    cff_run(&r, from, to, 0);
    cff_shut(&r);
}
/* The points of glyph g, in the font's units, added to gp */
static void glyph_points(const Face *f, int g, float xx, float xy, float yx, float yy, float dx, float dy, int depth) {
    if (f->letters.count) { cff_points(f, g); return; }
    u32 at, size;
    glyph_at(f, g, &at, &size);
    if (size < 10 || depth > 4) return;
    int contours = fs16(f, at);
    size_t p = at + 10;
    if (contours < 0) {
        for (u32 flags = 0x20, k = 0; flags & 0x20 && k < 16; k++) {
            flags = fu16(f, p);
            int part = (int)fu16(f, p + 2);
            float a = 1, b = 0, c = 0, d = 1, ex = 0, ey = 0;
            p += 4;
            if (flags & 1) { ex = (float)fs16(f, p); ey = (float)fs16(f, p + 2); p += 4; }
            else { ex = (float)(int8_t)fu8(f, p); ey = (float)(int8_t)fu8(f, p + 1); p += 2; }
            if (!(flags & 2)) ex = ey = 0;   /* (points put on points: none of these letters) */
            if (flags & 8) { a = d = (float)fs16(f, p) / 16384; p += 2; }
            else if (flags & 0x40) { a = (float)fs16(f, p) / 16384; d = (float)fs16(f, p + 2) / 16384; p += 4; }
            else if (flags & 0x80) {
                a = (float)fs16(f, p) / 16384; b = (float)fs16(f, p + 2) / 16384;
                c = (float)fs16(f, p + 4) / 16384; d = (float)fs16(f, p + 6) / 16384; p += 8;
            }
            glyph_points(f, part, xx * a + yx * b, xy * a + yy * b, xx * c + yx * d, xy * c + yy * d, xx * ex + yx * ey + dx,
                         xy * ex + yy * ey + dy, depth + 1);
        }
        return;
    }
    if (!contours || gp_ends + contours > (int)(sizeof gp_end / sizeof *gp_end)) return;
    int n = (int)fu16(f, p + 2u * (u32)(contours - 1)) + 1, first = gp_n;
    if (first + n > FACE_POINTS) return;
    for (int i = 0; i < contours; i++) {
        int end = (int)fu16(f, p + 2u * (u32)i);
        gp_end[gp_ends + i] = first + (end < n ? end : n - 1);
    }
    p += 2u * (u32)contours;
    p += 2 + fu16(f, p);
    static u8 flag[FACE_POINTS];
    for (int i = 0; i < n;) {
        u8 v = (u8)fu8(f, p++);
        int again = v & 8 ? (int)fu8(f, p++) : 0;
        for (; again >= 0 && i < n; again--) flag[i++] = v;
    }
    int x = 0, y = 0;
    for (int i = 0; i < n; i++) {
        if (flag[i] & 2) { int v = (int)fu8(f, p++); x += flag[i] & 16 ? v : -v; }
        else if (!(flag[i] & 16)) { x += fs16(f, p); p += 2; }
        gp[first + i].x = (float)x;
        gp[first + i].on = flag[i] & 1;
    }
    for (int i = 0; i < n; i++) {
        if (flag[i] & 4) { int v = (int)fu8(f, p++); y += flag[i] & 32 ? v : -v; }
        else if (!(flag[i] & 32)) { y += fs16(f, p); p += 2; }
        float px = gp[first + i].x, py = (float)y;
        gp[first + i].x = xx * px + yx * py + dx;
        gp[first + i].y = xy * px + yy * py + dy;
    }
    gp_n += n;
    gp_ends += contours;
}

static int face_glyph(const Face *f, u32 c) {
    u32 at = f->cmap;
    if (f->wide) {
        u32 n = fu32(f, at + 12), lo = 0, hi = n < 100000 ? n : 0;
        while (lo < hi) {
            u32 mid = (lo + hi) / 2, g = at + 16 + 12 * mid;
            if (c > fu32(f, g + 4)) lo = mid + 1;
            else if (c < fu32(f, g)) hi = mid;
            else return (int)(fu32(f, g + 8) + c - fu32(f, g));
        }
        return 0;
    }
    if (c > 0xFFFF) return 0;
    u32 segs = fu16(f, at + 6) / 2, lo = 0, hi = segs;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (c > fu16(f, at + 14 + 2 * mid)) lo = mid + 1; else hi = mid;
    }
    if (lo >= segs) return 0;
    u32 start = fu16(f, at + 16 + 2 * segs + 2 * lo), delta = fu16(f, at + 16 + 4 * segs + 2 * lo), ro = at + 16 + 6 * segs + 2 * lo, r = fu16(f, ro);
    if (c < start) return 0;
    if (!r) return (int)((c + delta) & 0xFFFF);
    u32 g = fu16(f, ro + r + 2 * (c - start));
    return g ? (int)((g + delta) & 0xFFFF) : 0;
}
static float glyph_advance(const Face *f, int g) {
    int k = g < f->advances ? g : f->advances - 1;
    return (float)fu16(f, f->hmtx + 4u * (u32)(k < 0 ? 0 : k));
}
static float glyph_kern(const Face *f, int a, int b) {   /* (an old font's table, the first of it, in pairs) */
    if (!f->kern || fu16(f, f->kern + 2) < 1 || fu16(f, f->kern + 8) >> 8) return 0;
    u32 lo = 0, hi = fu16(f, f->kern + 10), want = (u32)a << 16 | (u32)b;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2, at = f->kern + 18 + 6 * mid, v = fu32(f, at);
        if (v == want) return (float)fs16(f, at + 4);
        if (v < want) lo = mid + 1; else hi = mid;
    }
    return 0;
}


static int face_read(Face *f, int hidden) {   /* f's d and n are a font file's: 1, or 0 and freed */
    if (hidden && f->n > 16) {   /* (as hle_pl.c firmware_font: XORed with a key out of its first word, 8 bytes before the font) */
        u32 key = fu32(f, 0) ^ 0x7F9A0218u;
        for (size_t k = 8; k + 4 <= f->n; k++) f->d[k] ^= (u8)(key >> (24 - 8 * (k & 3)));
        memmove(f->d, f->d + 8, f->n -= 8);
    }
    u32 o = fu32(f, 0) == 0x74746366u ? fu32(f, 12) : 0, maxp = 0, cmap = 0, cff = 0;   /* ("ttcf": the first of several) */
    for (u32 i = 0, k = fu16(f, o + 4); i < k; i++) {
        u32 e = o + 12 + 16 * i, at = fu32(f, e + 8);
        switch (fu32(f, e)) {
        case 0x68656164u: f->head = at; break;
        case 0x68686561u: f->hhea = at; break;
        case 0x686D7478u: f->hmtx = at; break;
        case 0x6C6F6361u: f->loca = at; break;
        case 0x676C7966u: f->glyf = at; break;
        case 0x6B65726Eu: f->kern = at; break;
        case 0x43464620u: cff = at; break;
        case 0x6D617870u: maxp = at; break;
        case 0x636D6170u: cmap = at; break;
        }
    }
    for (u32 i = 0, k = cmap ? fu16(f, cmap + 2) : 0; i < k; i++) {
        u32 at = cmap + fu32(f, cmap + 4 + 8 * i + 4), kind = fu16(f, at);
        if (kind == 12 || (kind == 4 && !f->cmap)) { f->cmap = at; f->wide = kind == 12; }
    }
    if (cff) {
        CffList names = cff_list(f, cff + fu8(f, cff + 2)), tops = cff_list(f, names.end), words = cff_list(f, tops.end);
        u32 a, b;
        if (cff_item(f, &tops, 0, &a, &b)) {
            f->shared = cff_list(f, words.end);
            f->letters = cff_list(f, cff + cff_value(f, a, b, 17, 0));
            f->privates = cff_list(f, cff + cff_value(f, a, b, 1236, 0));
            f->chosen = cff + cff_value(f, a, b, 1237, 0);
        }
        f->glyf = cff;
    }
    if (f->head && f->hhea && f->hmtx && maxp && f->cmap && (f->letters.count || (f->loca && f->glyf))) {
        f->upem = (int)fu16(f, f->head + 18);
        f->long_loca = fs16(f, f->head + 50) != 0;
        f->advances = (int)fu16(f, f->hhea + 34);
        f->glyphs = (int)fu16(f, maxp + 4);
        gp_n = gp_ends = 0;
        glyph_points(f, face_glyph(f, 'H'), 1, 0, 0, 1, 0, 0, 0);
        for (int i = 0; i < gp_n; i++) if (gp[i].y > f->cap) f->cap = gp[i].y;
        if (f->cap <= 0 && face_glyph(f, 0xE0E0)) f->cap = f->upem;   /* (the pads' buttons alone) */
        if (f->cap > 0 && f->upem) return 1;
    }
    free(f->d);
    memset(f, 0, sizeof *f);
    return 0;
}
enum { FACE_THICK, FACE_BOLD, FACE_ULTRA, FACE_KEYS, FACE_OTHER, FACES = FACE_OTHER + 5 };   /* the game's three; the pads' buttons; then the console's and Windows' for names in other letters */
static Face face[FACES];
static int face_state[FACES];   /* 0 not looked at yet, 1 there, -1 not */
static int face_file(Face *f, const char *path, int hidden) {
    FILE *in = fopen(path, "rb");
    long n = !in || fseek(in, 0, SEEK_END) ? -1 : ftell(in);
    if (n > 64 && n < 64 << 20 && !fseek(in, 0, SEEK_SET) && (f->d = malloc((size_t)n)) && fread(f->d, 1, (size_t)n, in) == (size_t)n) f->n = (size_t)n;
    if (in) fclose(in);
    return f->n && face_read(f, hidden);
}
static const Face *face_get(int i) {
    if (!face_state[i] && i >= FACE_KEYS) {
        char path[1100];
        const char *win = getenv("WINDIR");
        static const char *const OTHER[] = {"YuGothB.ttc", "msyhbd.ttc", "malgunbd.ttf", "seguisym.ttf"};
        int ok = 1;
        if (i == FACE_KEYS || i == FACE_OTHER) ok = arc_host_font(i == FACE_KEYS ? "nintendo_ext_003.ttf" : "nintendo_udsg-r_std_003.ttf", path, sizeof path);
        else snprintf(path, sizeof path, "%s/Fonts/%s", win ? win : ".", OTHER[i - FACE_OTHER - 1]);
        ok = ok && face_file(&face[i], path, 0);
        face_state[i] = ok ? 1 : -1;
    }
    return face_state[i] > 0 ? &face[i] : NULL;
}
static const Face *face_for(u32 c, int first, int *glyph) {
    const Face *f = face_get(first);
    if (f && (*glyph = face_glyph(f, c))) return f;
    for (int i = FACE_OTHER; i < FACES; i++) if (face_get(i) && (*glyph = face_glyph(&face[i], c))) return &face[i];
    if (f) *glyph = face_glyph(f, '?');
    return f;
}
/* Coverage of filled outlines: each line leaves its signed area in the pixels it crosses, their sum along a row is what is inside */
typedef struct { float *a; int w, h; } Ink;
static void ink_line(const Ink *k, float x0, float y0, float x1, float y1) {
    if (y0 == y1) return;
    float dir = 1;
    if (y0 > y1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dir = -1; }
    float dxdy = (x1 - x0) / (y1 - y0), x = x0;
    if (y0 < 0) { x -= y0 * dxdy; y0 = 0; }
    int last = (int)ceilf(y1) < k->h ? (int)ceilf(y1) : k->h;
    for (int y = (int)y0; y < last; y++) {
        float *row = k->a + (size_t)y * (size_t)(k->w + 2);
        float top = (float)y > y0 ? (float)y : y0, end = (float)(y + 1) < y1 ? (float)(y + 1) : y1, dy = end - top;
        float next = x + dxdy * dy, d = dy * dir, a = x < next ? x : next, b = x < next ? next : x;
        x = next;
        if (a < 0) a = 0;
        if (b < 0) b = 0;
        if (a > (float)k->w) a = (float)k->w;
        if (b > (float)k->w) b = (float)k->w;
        int i0 = (int)a, i1 = (int)ceilf(b);
        if (i1 <= i0 + 1) {
            float mid = 0.5f * (a + b) - (float)i0;
            row[i0] += d - d * mid;
            row[i0 + 1] += d * mid;
        } else {
            float s = 1 / (b - a), f0 = a - (float)i0, a0 = 0.5f * s * (1 - f0) * (1 - f0), f1 = b - (float)i1 + 1, am = 0.5f * s * f1 * f1;
            row[i0] += d * a0;
            if (i1 == i0 + 2) row[i0 + 1] += d * (1 - a0 - am);
            else {
                float a1 = s * (1.5f - f0);
                row[i0 + 1] += d * (a1 - a0);
                for (int i = i0 + 2; i < i1 - 1; i++) row[i] += d * s;
                float a2 = a1 + (float)(i1 - i0 - 3) * s;
                row[i1 - 1] += d * (1 - a2 - am);
            }
            row[i1] += d * am;
        }
    }
}
typedef struct { float xx, xy, yx, yy, dx, dy; } Placed;   /* the font's units to pixels */
static void ink_glyph(const Ink *k, const Placed *m) {
    for (int c = 0, first = 0; c < gp_ends; first = gp_end[c++] + 1) {
        int n = gp_end[c] - first + 1;
        if (n < 2) continue;
        #define PX(p) ((p).x * m->xx + (p).y * m->yx + m->dx)
        #define PY(p) ((p).x * m->xy + (p).y * m->yy + m->dy)
        GlyphPoint s = gp[first], l = gp[first + n - 1];
        if (!s.on) s = l.on ? l : (GlyphPoint){(s.x + l.x) / 2, (s.y + l.y) / 2, 1};
        float x = PX(s), y = PY(s), sx = x, sy = y, qx = 0, qy = 0;
        int curve = 0;
        for (int i = 0; i <= n; i++) {
            GlyphPoint p = i < n ? gp[first + i] : (GlyphPoint){0, 0, 1};
            float px = i < n ? PX(p) : sx, py = i < n ? PY(p) : sy;
            if (curve) {
                float ex = p.on ? px : (qx + px) / 2, ey = p.on ? py : (qy + py) / 2;
                float bend = fabsf(x - 2 * qx + ex) + fabsf(y - 2 * qy + ey);
                int steps = 1 + (int)sqrtf(bend * 1.5f);
                float ox = x, oy = y;
                for (int j = 1; j <= steps; j++) {
                    float t = (float)j / (float)steps, r = 1 - t, nx = r * r * x + 2 * r * t * qx + t * t * ex, ny = r * r * y + 2 * r * t * qy + t * t * ey;
                    ink_line(k, ox, oy, nx, ny);
                    ox = nx; oy = ny;
                }
                x = ex; y = ey;
            } else if (p.on) { ink_line(k, x, y, px, py); x = px; y = py; }
            curve = !p.on;
            qx = px; qy = py;
        }
    }
}


/* ---- a line of text, drawn: size is the font's em, as the layouts have it ---- */
enum { TEXT_LEFT, TEXT_MIDDLE, TEXT_RIGHT, TEXT_BOLD = 4, TEXT_EDGE = 8, TEXT_ULTRA = 16, TEXT_LIGHT = 32 };   /* together; BOLD: the thinnest of the game's, ULTRA: its thickest; EDGE: black round it, with LIGHT white */
static int text_face(int how) { return how & TEXT_BOLD ? FACE_BOLD : how & TEXT_ULTRA && face_get(FACE_ULTRA) ? FACE_ULTRA : FACE_THICK; }
static float line_run(const char *t, float size, float squeeze, int how, float x0, float base, const Ink *ink) {   /* its width; with ink, drawn */
    float x = 0;
    int last = 0;
    const Face *was = NULL;
    while (*t) {
        u32 c = ui_utf8_next(&t);
        int g;
        const Face *f = face_for(c, text_face(how), &g);
        if (!f) return 0;
        if ((c >= 0x300 && c <= 0x36F) || c == '\n' || c == '\r') continue;
        float k = size / (float)f->upem, across = k * squeeze;
        if (was == f) x += glyph_kern(f, last, g) * across;
        if (ink) {
            gp_n = gp_ends = 0;
            glyph_points(f, g, 1, 0, 0, 1, 0, 0, 0);
            Placed m = {across, 0, 0, -k, x0 + x, base};
            ink_glyph(ink, &m);
        }
        x += glyph_advance(f, g) * across;
        was = f; last = g;
    }
    return x;
}
/* One row or column of squared distances (Felzenszwalb and Huttenlocher's lower envelope of parabolas); v, z: room for n + 1 */
static void far_row(const float *f, float *d, int n, int *v, float *z) {
    int k = 0;
    v[0] = 0; z[0] = -1e20f; z[1] = 1e20f;
    for (int q = 1; q < n; q++) {
        float s;
        for (;;) {
            int p = v[k];
            s = ((f[q] + (float)q * (float)q) - (f[p] + (float)p * (float)p)) / (2 * (float)(q - p));
            if (s > z[k] || !k) break;
            k--;
        }
        if (s <= z[k]) { v[0] = q; continue; }
        v[++k] = q; z[k] = s; z[k + 1] = 1e20f;
    }
    k = 0;
    for (int q = 0; q < n; q++) {
        while (z[k + 1] < (float)q) k++;
        d[q] = (float)(q - v[k]) * (float)(q - v[k]) + f[v[k]];
    }
}
/* The letters' coverage, and that of what lies within `edge` pixels of them; from an ink of twice the size */
static int ink_out(const Ink *k, float edge, u8 *fill, u8 *line) {
    int n = k->w > k->h ? k->w : k->h;
    float *room = malloc((size_t)(n + 1) * (3 * sizeof(float) + sizeof(int)));
    if (!room) return 0;
    float *f = room, *d = f + n, *z = d + n;
    int *v = (int *)(void *)(z + n + 1);
    for (int y = 0; y < k->h; y++) {
        float *row = k->a + (size_t)y * (size_t)(k->w + 2), sum = 0;
        int any = 0;
        for (int x = 0; x < k->w; x++) {
            sum += row[x];
            float a = fabsf(sum), out = 1 - (a > 1 ? 1 : a);   /* (how far its edge is, for a pixel in part inside) */
            fill[(size_t)(y / 2) * (size_t)(k->w / 2) + (size_t)(x / 2)] += (u8)((a > 1 ? 1 : a) * (x & y & 1 ? 63 : 64) + 0.5f);   /* (rounded: a hair less than whole let light through black letters) */
            f[x] = a < 0.02f ? 1e9f : out * out;
            any |= a >= 0.02f;
        }
        if (any) { far_row(f, d, k->w, v, z); memcpy(row, d, (size_t)k->w * sizeof *d); }
        else for (int x = 0; x < k->w; x++) row[x] = 1e9f;
    }
    for (int x = 0; x < k->w && edge > 0; x++) {
        for (int y = 0; y < k->h; y++) f[y] = k->a[(size_t)y * (size_t)(k->w + 2) + (size_t)x];
        far_row(f, d, k->h, v, z);
        for (int y = 0; y < k->h; y++) {
            size_t at = (size_t)(y / 2) * (size_t)(k->w / 2) + (size_t)(x / 2);
            float part = x & y & 1 ? 63 : 64, away = d[y] < 1e6f ? sqrtf(d[y]) : 1e3f, b = (1.5f - away) / 2 + edge;
            line[at] = (u8)((float)line[at] + (b < 0 ? 0 : b > 1 ? 1 : b) * part);
        }
    }
    free(room);
    return 1;
}

static float gui_text_wide(const char *t, float size, int how) { return line_run(t, size, 1, how, 0, 0, NULL); }
/* t at x, y of `at` (the middle of its capitals' height); wider than room (> 0): narrower letters, to three fifths, then cut */
static void gui_text(const GuiCanvas *k, GuiAt at, float x, float y, float size, float room, int how, unsigned color, float alpha, const char *t) {
    const Face *f = face_get(text_face(how));
    float s = sqrtf(at.a * at.a + at.b * at.b), px = at.a * x + at.c * y + at.x, py = at.b * x + at.d * y + at.y;
    char cut[200];
    snprintf(cut, sizeof cut, "%s", t);
    if (!f || !cut[0] || s <= 0) return;
    size *= s; room *= s;
    float full = line_run(cut, size, 1, how, 0, 0, NULL), squeeze = room > 0 && full > room ? room / full : 1;
    if (squeeze < 0.6f) {
        squeeze = 0.6f;
        for (size_t n = strlen(cut); n > 1;) {
            do n--; while (n && ((u8)cut[n] & 0xC0) == 0x80);
            snprintf(cut + n, sizeof cut - n, "...");
            if (line_run(cut, size, 0.6f, how, 0, 0, NULL) <= room) break;
            cut[n] = 0;
        }
    }
    float wide = line_run(cut, size, squeeze, how, 0, 0, NULL), edge = how & TEXT_EDGE ? size * 0.085f + 0.7f : 0, pad = edge + size * 0.2f + 2;
    if (at.b == 0) { float low = size * f->cap / (float)f->upem / 2; py = floorf(py + low + 0.5f) - low; }   /* (they stand on a whole row: sharp feet) */
    px -= (how & 3) == TEXT_MIDDLE ? wide / 2 : (how & 3) == TEXT_RIGHT ? wide : 0;
    int left = (int)floorf(px - pad), top = (int)floorf(py - size * 0.8f - edge), w = (int)ceilf(wide + 2 * pad) + 1, h = (int)ceilf(size * 1.6f + 2 * edge) + 1;
    size_t n = (size_t)w * (size_t)h;
    Ink ink = {calloc((size_t)(2 * w + 2) * (size_t)(2 * h), sizeof(float)), 2 * w, 2 * h};
    u8 *fill = calloc(2, n);
    if (ink.a && fill) {
        line_run(cut, 2 * size, squeeze, how, 2 * (px - (float)left), 2 * (py + size * f->cap / (float)f->upem / 2 - (float)top), &ink);
        if (ink_out(&ink, edge, fill, fill + n)) {
            const float rim = how & TEXT_LIGHT ? 1.0f : 0.0f, black[3] = {rim, rim, rim}, ink_c[3] = {(float)gui_linear[color & 255] / 65535, (float)gui_linear[color >> 8 & 255] / 65535, (float)gui_linear[color >> 16 & 255] / 65535};
            int drop = edge > 0 && !(how & TEXT_LIGHT) ? (int)(size * 0.045f + 0.5f) : 0;   /* (and a little of a shadow, as the game's) */
            for (int pass = edge > 0 ? 0 : 2; pass < 3; pass++)
                for (int v = 0; v < h; v++)
                    for (int u = 0; u < w; u++) {
                        u8 a = pass == 2 ? fill[(size_t)v * (size_t)w + (size_t)u] : fill[n + (size_t)v * (size_t)w + (size_t)u];
                        int tx = left + u + (pass ? 0 : drop), ty = top + v + (pass ? 0 : drop);
                        if (a && tx >= 0 && ty >= 0 && tx < k->w && ty < k->h)
                            gui_put(k->px + ((size_t)ty * (size_t)k->w + (size_t)tx) * 4, pass == 2 ? ink_c : black, (float)a / 255 * alpha, 0);
                    }
        }
    }
    free(ink.a); free(fill);
}
/* A pad's button (U+E0E0 A, U+E0EF +), its middle at x, y, as large as a letter of this size; color: as gui_text's */
static void gui_key_in(const GuiCanvas *k, GuiAt at, float x, float y, float size, float alpha, u32 c, unsigned color) {
    const Face *f = face_get(FACE_KEYS);
    int g = f ? face_glyph(f, c) : 0;
    if (!g) return;
    float s = sqrtf(at.a * at.a + at.b * at.b) * size / (float)f->upem, px = at.a * x + at.c * y + at.x, py = at.b * x + at.d * y + at.y;
    gp_n = gp_ends = 0;
    glyph_points(f, g, 1, 0, 0, 1, 0, 0, 0);
    if (!gp_n) return;
    float x0 = gp[0].x, x1 = x0, y0 = gp[0].y, y1 = y0;
    for (int i = 1; i < gp_n; i++) { x0 = fminf(x0, gp[i].x); x1 = fmaxf(x1, gp[i].x); y0 = fminf(y0, gp[i].y); y1 = fmaxf(y1, gp[i].y); }
    float gw = (x1 - x0) * s, gh = (y1 - y0) * s;
    int left = (int)floorf(px - gw / 2) - 1, top = (int)floorf(py - gh / 2) - 1, w = (int)ceilf(gw) + 4, h = (int)ceilf(gh) + 4;
    if (w > 1000 || h > 1000) return;
    Ink ink = {calloc((size_t)(2 * w + 2) * (size_t)(2 * h), sizeof(float)), 2 * w, 2 * h};
    u8 *fill = calloc(2, (size_t)w * (size_t)h);
    if (ink.a && fill) {
        Placed m = {2 * s, 0, 0, -2 * s, 2 * (px - (float)left) - (x0 + x1) * s, 2 * (py - (float)top) + (y0 + y1) * s};
        ink_glyph(&ink, &m);
        if (ink_out(&ink, 0, fill, fill + (size_t)w * (size_t)h)) {
            const float ink_c[3] = {(float)gui_linear[color & 255] / 65535, (float)gui_linear[color >> 8 & 255] / 65535, (float)gui_linear[color >> 16 & 255] / 65535};
            for (int v = 0; v < h; v++) for (int u = 0; u < w; u++) {
                int tx = left + u, ty = top + v;
                u8 a = fill[(size_t)v * (size_t)w + (size_t)u];
                if (a && tx >= 0 && ty >= 0 && tx < k->w && ty < k->h) gui_put(k->px + ((size_t)ty * (size_t)k->w + (size_t)tx) * 4, ink_c, (float)a / 255 * alpha, 0);
            }
        }
    }
    free(ink.a); free(fill);
}
static void gui_key(const GuiCanvas *k, GuiAt at, float x, float y, float size, float alpha, u32 c) { gui_key_in(k, at, x, y, size, alpha, c, 0xFFFFFF); }
