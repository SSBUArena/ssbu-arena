/* How dark the picture held between two games gets (gpu_set.c). As before (SOME of 255) while nothing else is
 * there; on to black, without a stop where it can, once the next page is drawn and only waits; that page comes when it has been
 * black for a moment. In milliseconds since the picture is held. tests/test_set_pictures.py */
#pragma once

enum { BLACK_MS = 400, BLACK_SOME = 120, BLACK_STAYS_MS = 100 };
static inline int black_way(int ms, int next) {   /* how far of BLACK_MS. next: since when the page waits, -1 it does not */
    const int some = BLACK_MS * 48 / 100;
    if (ms < 0) ms = 0;
    if (next < 0 || ms < next) return ms < some ? ms : some;
    return (next < some ? next : some) + ms - next;
}
static inline unsigned black_of(int ms, int next) {
    int way = black_way(ms, next);
    float t = way >= BLACK_MS ? 1 : (float)way / BLACK_MS;
    return (unsigned)(255 * t * t * (3 - 2 * t) + 0.5f);
}
static inline int black_stood(int ms, int next) { return next >= 0 && ms >= next && black_way(ms, next) >= BLACK_MS + BLACK_STAYS_MS; }
