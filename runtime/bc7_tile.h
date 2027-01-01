/* Opaque pictures into the game's own textures (gpu_set_bottom.h): BC7 blocks of mode 6 (one line of colours, 16 steps), and where a block is
 * in a picture that is laid out in blocks of gobs ("block-linear"), as the game's files have them. */
#pragma once
#include <math.h>
#include <string.h>

static void tile_bits(u8 *to, int *at, unsigned v, int n) { for (int i = 0; i < n; i++, ++*at) to[*at >> 3] |= (u8)((v >> i & 1) << (*at & 7)); }

/* 16 dots, red green blue and one more byte each, into 16 bytes; what was there is written over */
static void tile_block(const u8 dot[64], u8 to[16]) {
    static const int STEP[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
    float mean[3] = {0}, way[3], spread[6] = {0};
    for (int i = 0; i < 16; i++) for (int c = 0; c < 3; c++) mean[c] += (float)dot[i * 4 + c] / 16;
    for (int i = 0; i < 16; i++) {
        const float r = (float)dot[i * 4] - mean[0], g = (float)dot[i * 4 + 1] - mean[1], b = (float)dot[i * 4 + 2] - mean[2];
        spread[0] += r * r; spread[1] += r * g; spread[2] += r * b; spread[3] += g * g; spread[4] += g * b; spread[5] += b * b;
    }
    /* along the line on which they differ most (its axis, by going over them a few times) */
    way[0] = spread[0] + fabsf(spread[1]) + 1; way[1] = spread[3] + 1; way[2] = spread[5] + 1;
    if (spread[1] < 0) way[1] = -way[1];
    if (spread[2] < 0) way[2] = -way[2];
    for (int n = 0; n < 6; n++) {
        const float r = way[0] * spread[0] + way[1] * spread[1] + way[2] * spread[2], g = way[0] * spread[1] + way[1] * spread[3] + way[2] * spread[4],
                    b = way[0] * spread[2] + way[1] * spread[4] + way[2] * spread[5], most = fmaxf(fabsf(r), fmaxf(fabsf(g), fabsf(b)));
        if (most < 1e-6f) break;
        way[0] = r / most; way[1] = g / most; way[2] = b / most;
    }
    const float long_ = way[0] * way[0] + way[1] * way[1] + way[2] * way[2];
    float low = 0, high = 0, best = 1e30f;
    for (int i = 0; i < 16; i++) {
        float t = 0;
        for (int c = 0; c < 3; c++) t += ((float)dot[i * 4 + c] - mean[c]) * way[c];
        t /= long_;
        if (t < low) low = t;
        if (t > high) high = t;
    }
    float a[3], b[3];
    int end[2][3] = {{0}}, step[16] = {0};
    for (int c = 0; c < 3; c++) { a[c] = mean[c] + way[c] * low; b[c] = mean[c] + way[c] * high; }
    for (int n = 0; n < 3; n++) {   /* the ends, each dot's step, then the ends that suit these steps better */
        int e[2][3], s[16];
        float off = 0, all[3] = {0}, half[2][3] = {{0}};
        for (int c = 0; c < 3; c++) for (int q = 0; q < 2; q++) {   /* (7 bits; the 8th is 1, as alpha 255 wants it) */
            const float v = ((q ? b : a)[c] - 1) / 2;
            e[q][c] = v < 0 ? 0 : v > 127 ? 127 : (int)(v + 0.5f);
        }
        const float line[3] = {(float)(e[1][0] - e[0][0]) * 2, (float)(e[1][1] - e[0][1]) * 2, (float)(e[1][2] - e[0][2]) * 2};
        const float square = line[0] * line[0] + line[1] * line[1] + line[2] * line[2];
        for (int i = 0; i < 16; i++) {
            float t = 0;
            for (int c = 0; c < 3; c++) t += ((float)dot[i * 4 + c] - (float)(e[0][c] * 2 + 1)) * line[c];
            t = square > 0 ? t / square * 15 : 0;
            s[i] = t < 0 ? 0 : t > 15 ? 15 : (int)(t + 0.5f);
            const float w = (float)STEP[s[i]] / 64;
            for (int c = 0; c < 3; c++) {
                const float is = (float)(e[0][c] * 2 + 1) * (1 - w) + (float)(e[1][c] * 2 + 1) * w - (float)dot[i * 4 + c];
                off += is * is;
                half[0][c] += (1 - w) * (float)dot[i * 4 + c]; half[1][c] += w * (float)dot[i * 4 + c];
            }
            all[0] += (1 - w) * (1 - w); all[1] += w * (1 - w); all[2] += w * w;
        }
        if (off < best) { best = off; memcpy(end, e, sizeof end); memcpy(step, s, sizeof step); }
        const float k = all[0] * all[2] - all[1] * all[1];
        if (off < 1 || k < 1e-3f) break;
        for (int c = 0; c < 3; c++) { a[c] = (half[0][c] * all[2] - half[1][c] * all[1]) / k; b[c] = (half[1][c] * all[0] - half[0][c] * all[1]) / k; }
    }
    if (step[0] > 7) {   /* (the first dot's step has a bit less) */
        for (int c = 0; c < 3; c++) { int v = end[0][c]; end[0][c] = end[1][c]; end[1][c] = v; }
        for (int i = 0; i < 16; i++) step[i] = 15 - step[i];
    }
    int at = 0;
    memset(to, 0, 16);
    tile_bits(to, &at, 0x40, 7);
    for (int c = 0; c < 3; c++) { tile_bits(to, &at, (unsigned)end[0][c], 7); tile_bits(to, &at, (unsigned)end[1][c], 7); }
    tile_bits(to, &at, 127, 7); tile_bits(to, &at, 127, 7); tile_bits(to, &at, 3, 2);
    for (int i = 0; i < 16; i++) tile_bits(to, &at, (unsigned)step[i], i ? 4 : 3);
}

/* Where the block `across`, `down` (16 bytes) of a picture `wide` blocks wide is; high: gobs in a block, as a power of two */
static size_t tile_place(int across, int down, int wide, int high) {
    const size_t x = (size_t)across * 16, y = (size_t)down, row = ((size_t)wide * 16 + 63) / 64, gobs = (size_t)1 << high;
    return (y / (8 * gobs) * row + x / 64) * gobs * 512 + (y / 8 % gobs) * 512 + (x % 64 / 32 << 8) + (y % 8 / 2 << 6) + (x % 32 / 16 << 5) + (y % 2 << 4);
}
