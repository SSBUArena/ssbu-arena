/* How the stage page comes after a fight, a part of gpu_set_pictures.c.
 * It is drawn over the fight's last picture, which is held and goes darker (gpu_set.h set_between_*), and which goes once the page
 * covers it (enter_covers). The point for the game just won waits until the page stands still (enter_ms). In milliseconds since the
 * page's own picture was there.
 *   1  through black
 *   2  the page comes together: the two players' halves from the sides, then the stages from below, one after another */
enum { ENTER_NONE, ENTER_FADE, ENTER_PIECES };
enum { ENTER_MS = 1080, ENTER_BLACK_MS = 450, ENTER_LIGHT_MS = 500, ENTER_LIT_MS = 920, ENTER_COVER_MS = 480, ENTER_HALVES_MS = 360, ENTER_STAGES_MS = 230, ENTER_STAGE_MS = 340, ENTER_NEXT_MS = 45, ENTER_LOW_MS = 850 };
static int enter_ms(int how) { return how ? ENTER_MS : 0; }
static int enter_words_ms(int how) { return how == ENTER_FADE ? ENTER_LIT_MS : how ? ENTER_LOW_MS : 0; }   /* the words at the bottom, and a draw's, are all there */
static float enter_part(int ms, int from, int to) { return ms <= from ? 0 : ms >= to ? 1 : (float)(ms - from) / (float)(to - from); }
static float enter_soft(float t) { return t * t * (3 - 2 * t); }
static float enter_stop(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }   /* (fast at first) */

/* 1: how much of the black is over the held picture, or, once that is all, how light the page is */
static float enter_black(int ms) { return enter_soft(enter_part(ms, 0, ENTER_BLACK_MS)); }
static float enter_light(int ms) { return enter_soft(enter_part(ms, ENTER_LIGHT_MS, ENTER_LIT_MS)); }

/* 2: how far each part still is from its place (1920 x 1080), and how much of it is seen */
typedef struct { float ground, halves, glow, top, low, stage[RS_STAGES], seen[RS_STAGES]; } EnterParts;
static EnterParts enter_parts(int how, int ms) {
    EnterParts e = {.ground = 1, .low = 1};
    if (how == ENTER_PIECES && ms < ENTER_MS) {
        e.ground = enter_soft(enter_part(ms, 0, 330));
        e.halves = 1010 * (1 - enter_stop(enter_part(ms, 0, ENTER_HALVES_MS)));
        e.glow = enter_part(ms, 210, 270) * (1 - enter_part(ms, 270, 520));   /* (where they meet) */
        e.top = 60 * (1 - enter_stop(enter_part(ms, 300, 550)));
        e.low = enter_soft(enter_part(ms, 600, ENTER_LOW_MS));
    }
    for (int i = 0; i < RS_STAGES; i++) {
        float t = how == ENTER_PIECES ? enter_stop(enter_part(ms, ENTER_STAGES_MS + i * ENTER_NEXT_MS, ENTER_STAGES_MS + i * ENTER_NEXT_MS + ENTER_STAGE_MS)) : 1;
        e.stage[i] = 560 * (1 - t); e.seen[i] = t < 0.5f ? 2 * t : 1;
    }
    return e;
}
