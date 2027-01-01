/* The point for the game just won, on the stage page (gpu_set.h SetBoard.point), a part of gpu_set_pictures.c: the medal with the
 * new count comes up over the preview, flies to the winner's card and lands in the old one's place, with sparks. The medal is the
 * game's own; the rays, the ring and the sparks are drawn here. Its pieces are in the board's picture, beside the vote's window. */
enum { POINT_WAIT_MS = 120, POINT_UP_MS = 720, POINT_FLY_MS = 300, POINT_LAND_MS = POINT_WAIT_MS + POINT_UP_MS + POINT_FLY_MS, POINT_END_MS = POINT_LAND_MS + 750 };
enum { POINT_X = 960, POINT_Y = 262, POINT_SPARKS = 14 };
enum { POINT_SOON_MS = 80 };        /* (the sound of its landing is loudest so long after it begins) */
#define POINT_Z 2.2f                /* how much larger the medal is over the preview */
/* Where the medals are on the page, and how large they are to the 100 of the second look (new_player; gpu_set_slices.h half_player) */
typedef struct { float x[2], y, z; int stays; } PointPlace;   /* stays: the page has no medal there of its own */
static const PointPlace POINT_AT[2] = {{{124, 1796}, 125, 1}, {{862, 1058}, 262, 1.56f, 1}};

static void point_medal(const GuiCanvas *c, GuiAt at, int wins) {   /* about the origin, as new_player's */
    const GuiTex *medal = gui_tex(page_arc(ARC_BASE), "chara_select_base_lct_win_bg_s^u");
    char t[12];
    if (medal) { new_picture(c, at, -25, 0, 50, medal, -1, 1, 0); new_picture(c, at, 25, 0, 50, medal, -1, 1, 1); }
    snprintf(t, sizeof t, "%d", wins);
    gui_text(c, at, 0, -12, 40, 60, TEXT_MIDDLE | TEXT_ULTRA, 0, 1, t);
}
static void point_light(const GuiCanvas *c, int kind) {   /* light alone, by each dot's place: 0 rays, 1 a ring, 2 a spark */
    const Paint gold = paint(0xFFD23C), white = paint(0xFFFFFF);
    for (int y = 0; y < c->h; y++) for (int x = 0; x < c->w; x++) {
        float u = ((float)x + 0.5f) / (float)c->w * 2 - 1, v = ((float)y + 0.5f) / (float)c->h * 2 - 1, r = sqrtf(u * u + v * v), a = 0, hot = 0;
        if (r >= 1) continue;
        if (kind == 0) {
            float way = atan2f(v, u), beam = 0.5f + 0.5f * cosf(way * 12), thin = 0.5f + 0.5f * cosf(way * 20 + 1);
            a = (1 - r) * (0.3f + 1.3f * beam * beam * beam + 0.5f * thin * thin * thin);
            hot = (1 - r) * 0.7f;
        } else if (kind == 1) {
            float d = (r - 0.82f) / (r < 0.82f ? 0.16f : 0.07f);
            a = expf(-d * d); hot = a * a * 0.7f;
        } else {   /* (four points, long up and across) */
            float p = fabsf(u), q = fabsf(v), star = sqrtf(p) + sqrtf(q);
            a = star < 1 ? (1 - star) * 3.2f : 0;
            a += 0.5f * expf(-r * r * 14);
            hot = a > 0.5f ? 1 : a * 2;
            a *= 1 - r * r * r * r;
        }
        a = a > 1 ? 1 : a;
        const float dot[3] = {gold.r + (white.r - gold.r) * hot, gold.g + (white.g - gold.g) * hot, gold.b + (white.b - gold.b) * hot};
        gui_put(c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4, dot, a, 0);
    }
}
static int point_cell(const GuiCanvas *c, const SetBoard *n, int cell, float k) {
    if (!n->point) return 1;
    const BoardCell *own = n->look == 3 ? &CELL_3[cell] : &CELL_2[cell];
    float x = own->w / 2, y = own->h / 2, z = POINT_AT[n->look == 3].z;
    if (cell == NEW_RAYS) point_light(c, 0);
    else if (cell == NEW_RING) point_light(c, 1);
    else if (cell == NEW_SPARK) point_light(c, 2);
    else if (cell == NEW_WAS) point_medal(c, (GuiAt){k * z, 0, 0, k * z, x * k, y * k}, n->wins[n->point - 1] - (n->look != 3));   /* (the third look's place is empty until the medal has landed: this is what stays there) */
    else point_medal(c, (GuiAt){k * POINT_Z, 0, 0, k * POINT_Z, x * k, y * k}, n->wins[n->point - 1]);
    return 1;
}
/* A piece of it: `ms` since the page is there. put: draws one, its middle here */
typedef struct { int cell; float x, y, z, a; } PointPiece;
static int point_pieces(PointPiece *to, const PointPlace *at, int who, int ms) {   /* how many, at most POINT_SPARKS + 8 */
    int n = 0;
    float mx = at->x[who - 1], my = at->y, own = at->z;
    #define PUT(...) to[n++] = (PointPiece){__VA_ARGS__}
    if (ms >= POINT_END_MS) { if (at->stays) PUT(NEW_WAS, mx, my, 1, 1); return n; }
    if (ms < POINT_LAND_MS && !at->stays) PUT(NEW_WAS, mx, my, 1, 1);   /* (the card has the new count already) */
    int up = ms - POINT_WAIT_MS, fly = up - POINT_UP_MS, land = ms - POINT_LAND_MS;
    if (up >= 0 && fly < 0) {
        float t = up < 200 ? (float)up / 200 : 1, over = 1 - t, z = 1 + 0.9f * over * over * over - 0.12f * sinf(3.14159f * t) , light = up < 200 ? t : 1 - 0.25f * (float)(up - 200) / (POINT_UP_MS - 200);
        PUT(NEW_RAYS, POINT_X, POINT_Y, (0.8f + 0.9f * t) * (1 + 0.04f * sinf((float)up / 60)), light);
        if (up >= 120 && up < 520) PUT(NEW_RING, POINT_X, POINT_Y, 0.5f + 1.1f * (float)(up - 120) / 400, 1 - (float)(up - 120) / 400);
        PUT(NEW_POINT, POINT_X, POINT_Y, z, t);
        for (int i = 0; i < 5; i++) {   /* (they light up one after another on its edge) */
            static const float AT[5][2] = {{88, -70}, {-96, -34}, {70, 78}, {-62, 84}, {4, -112}};
            float age = (float)(up - 160 - i * 90) / 260;
            if (age > 0 && age < 1) PUT(NEW_SPARK, POINT_X + AT[i][0], POINT_Y + AT[i][1], 0.75f * sinf(3.14159f * age), 1);
        }
    } else if (fly >= 0 && land < 0) {
        for (int i = 4; i >= 0; i--) {   /* (behind it: sparks where it was) */
            float t = (float)(fly - i * 28) / POINT_FLY_MS;
            if (t < 0) continue;
            float q = t * t, x = POINT_X + (mx - POINT_X) * q, y = POINT_Y + (my - POINT_Y) * q - 70 * sinf(3.14159f * q);
            if (i) PUT(NEW_SPARK, x, y, 0.8f - 0.14f * (float)i, 0.8f - 0.15f * (float)i);
            else PUT(NEW_POINT, x, y, 1 + (own / POINT_Z - 1) * q, 1);
        }
    } else if (land >= 0) {
        float t = (float)land / (POINT_END_MS - POINT_LAND_MS), hit = land < 180 ? 1 - (float)land / 180 : 0, soft = 1 - (1 - t) * (1 - t) * (1 - t);
        if (t < 0.6f) PUT(NEW_RAYS, mx, my, 0.9f + 0.4f * t, 1 - t / 0.6f);
        PUT(NEW_POINT, mx, my, (1 + 0.45f * hit * hit) * own / POINT_Z, 1);
        if (land < 380) PUT(NEW_RING, mx, my, 0.35f + 1.2f * (float)land / 380, 1 - (float)land / 380);
        for (int i = 0; i < POINT_SPARKS; i++) {
            float way = 6.2831853f * ((float)i + (float)(i * 7 % 5) * 0.13f) / POINT_SPARKS, reach = 95 + (float)(i * 37 % 90), born = (float)(i % 3) * 0.06f, age = (t - born) / (1 - born);
            if (age <= 0) continue;
            float glint = 0.75f + 0.25f * sinf(age * 22 + (float)i);
            PUT(NEW_SPARK, mx + cosf(way) * reach * soft, my + sinf(way) * reach * soft + 26 * age * age, (0.45f + 0.09f * (float)(i % 4)) * (1 - age * age) * glint + 0.02f, 1 - age * age);
        }
    }
    #undef PUT
    return n;
}
